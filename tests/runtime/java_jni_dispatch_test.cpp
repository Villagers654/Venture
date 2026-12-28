// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>

#include "core/linker.h"
#include "core/process.h"
#include "core/thread_runtime.h"
#include "hle/registry.h"
#include "java/internal.h"
#include "java/jni32.h"

#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <future>
#include <iterator>
#include <stdexcept>
#include <vector>

using namespace venture;
using namespace venture::java;

// Each benchmark runs in a fresh process, with a real JVM and guest tables.
static GuestAddr start_fixture(const char* symbol) {
  register_all_hle_libraries();
  register_jni_library();
  GuestThread::adopt_current();
  REQUIRE(Linker::get().open("libdl.so", kRtldNow | kRtldGlobal, nullptr));
  auto* library = Linker::get().open(VENTURE_TEST_JNI_INVOCATION_FIXTURE, kRtldNow, nullptr);
  REQUIRE_MESSAGE(library, Linker::get().take_error());
  const auto entry = library->find_symbol(symbol);
  REQUIRE(entry);
  JvmOptions options;
  options.java_home = VENTURE_TEST_JAVA_HOME;
  options.agent_path = VENTURE_TEST_JVM_AGENT;
  options.class_path = {VENTURE_TEST_BRIDGE_JAR, VENTURE_TEST_JAVA_CLASSES};
  std::string error;
  REQUIRE_MESSAGE(start_jvm(options, &error), error);
  return entry;
}

// Exercise the cost of guest frames independently of registry size. Keep
// the globals live and outside the timed section, as in a long-lived VM.
TEST_CASE("ARM32 guest JNI local frames" * doctest::skip()) {
  REQUIRE(process_config().isa() == GuestIsa::a32);
  const auto entry = start_fixture("vtest_jni_frames");
  auto& thread = GuestThread::adopt_current();
  const auto wrapper = guest_env(thread);
  auto* env = host_env();
  auto value = env->NewStringUTF("global");
  REQUIRE(value);
  std::vector<std::uint32_t> globals;
  for (const unsigned count : {0u, 256u, 4096u, 16384u}) {
    while (globals.size() < count) {
      auto ref = env->NewGlobalRef(value);
      REQUIRE(ref);
      globals.push_back(jni32::reference(ref, JNIGlobalRefType));
    }
    for (const unsigned locals : {0u, 4u}) {
      auto run = [&](unsigned frames) {
        return thread.call32(entry, hle::a32::CallBuilder32{}.pointer(wrapper).value(locals).value(frames)).i32();
      };
      REQUIRE(run(128) == 0);
      constexpr unsigned frames = 4096;
      const auto start = std::chrono::steady_clock::now();
      const auto result = run(frames);
      const auto elapsed = std::chrono::steady_clock::now() - start;
      REQUIRE(result == 0);
      std::printf("JNIFRAMES case=globals%u_locals%u frames=%u ns=%.3f\n", count, locals, frames,
                  std::chrono::duration<double, std::nano>(elapsed).count() / frames);
    }
    if (count) CHECK(env->IsSameObject(value, jni32::object(globals.front())));
  }
  for (const auto token : globals) jni32::delete_reference(token, JNIGlobalRefType);
  env->DeleteLocalRef(value);
  std::string error;
  REQUIRE_MESSAGE(stop_jvm(&error), error);
}

TEST_CASE("ARM32 guest JNI copies" * doctest::skip()) {
  REQUIRE(process_config().isa() == GuestIsa::a32);
  const auto entry = start_fixture("vtest_jni_copies");
  auto& thread = GuestThread::adopt_current();
  const auto wrapper = guest_env(thread);
  struct Case {
    const char* name;
    unsigned elements;
  };
  for (const auto& [name, elements] : {Case{"utf8", 0}, Case{"utf16", 1}, Case{"ints64B", 16},
                                       Case{"ints4096B", 1024}, Case{"ints4100B", 1025}, Case{"ints8192B", 2048},
                                       Case{"ints65536B", 16384}, Case{"ints65540B", 16385}}) {
    const auto run = [&](unsigned pairs) {
      return thread.call32(entry, hle::a32::CallBuilder32{}.pointer(wrapper).value(elements).value(pairs)).i32();
    };
    REQUIRE(run(64) == 0);
    constexpr unsigned pairs = 2048;
    const auto start = std::chrono::steady_clock::now();
    const auto result = run(pairs);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(result == 0);
    std::printf("JNICALLCOPY case=%s pairs=%u ns=%.3f\n", name, pairs,
                std::chrono::duration<double, std::nano>(elapsed).count() / pairs);
  }
  std::string error;
  REQUIRE_MESSAGE(stop_jvm(&error), error);
}

// Every worker warms the JIT and attaches to the VM before the timed loop.
TEST_CASE("Guest JNI method dispatch" * doctest::skip()) {
  const auto entry = start_fixture("vtest_jni_calls");
  std::string error;
  const bool a32 = process_config().isa() == GuestIsa::a32;
  const char* names[] = {"query", "integer", "object", "argument", "lookup", "field"};
  constexpr unsigned count = 32768;
  for (const unsigned workers : {1u, 4u}) {
    for (unsigned mode = 0; mode < std::size(names); ++mode) {
      using Clock = std::chrono::steady_clock;
      Clock::time_point start;
      // Use the same origin even when a worker is descheduled at release.
      std::barrier ready(workers, [&]() noexcept { start = Clock::now(); });
      std::vector<std::future<double>> results;
      results.reserve(workers);
      for (unsigned i = 0; i < workers; ++i) {
        results.push_back(std::async(std::launch::async, [&, mode] {
          bool warming = true;
          try {
            auto& thread = GuestThread::adopt_current();
            const auto wrapper = guest_env(thread);
            const auto run = [&](unsigned n) {
              return a32 ? thread.call32(entry, hle::a32::CallBuilder32{}.pointer(wrapper).value(mode).value(n)).i32()
                         : static_cast<int>(thread.call(entry, {wrapper, mode, n}));
            };
            if (run(1024)) throw std::runtime_error("JNI warmup failed");
            warming = false;
            ready.arrive_and_wait();
            if (run(count)) throw std::runtime_error("incorrect JNI dispatch result");
            return std::chrono::duration<double, std::nano>(Clock::now() - start).count();
          } catch (...) {
            if (warming) ready.arrive_and_drop();
            throw;
          }
        }));
      }
      double elapsed = 0;
      for (auto& result : results) elapsed = std::max(elapsed, result.get());
      std::printf("JNICALLS case=%s_%s_%u calls=%u ns=%.3f\n", a32 ? "a32" : "a64", names[mode], workers,
                  count * workers, elapsed / (count * workers));
    }
  }
  REQUIRE_MESSAGE(stop_jvm(&error), error);
}
