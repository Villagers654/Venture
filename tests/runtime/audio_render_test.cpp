#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>
#include <future>
#include <iostream>
#include <chrono>
#include <cstdio>
#include <thread>

#include "audio/audio.h"
#include "hle/opensles/abi.h"
#include "hle/ovrplatform/microphone.h"
#include "core/hle.h"
#include "core/linker.h"
#include "core/thread.h"
#include "core/signals.h"
#include "audio_test_support.h"
#include "platform/audio_timer.h"
#include "platform/thread_priority.h"
#ifdef __linux__
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif

#include "../async_wait.h"

using namespace venture;
using namespace venture::test::audio_core;
namespace venture::audio {
struct StreamTestAccess {
  static void refill(Stream& stream, const std::function<void(Stream&)>& work) {
    stream.refill_worker(work);
  }
  static unsigned waiters(Stream& stream) { return stream.event_waiters_.load(); }
};
}
namespace {
void setup() {
  static bool ready = [] {
    auto result = audio::Backend::get().use_null_device(false);
    if (!result) throw std::runtime_error("backend initialized");
    audio::register_libraries();
    return true;
  }();
  (void)ready;
}
std::int64_t aa(std::string_view name,
                std::initializer_list<std::uint64_t> args) {
  return call(symbol("libaaudio.so", name), args);
}
GuestAddr open(bool input, int format, int rate, int channels) {
  GuestAddr builder = 0, stream = 0;
  CHECK(aa("AAudio_createStreamBuilder", {h2g(&builder)}) == 0);
  aa("AAudioStreamBuilder_setDirection", {builder, input ? 1u : 0u});
  aa("AAudioStreamBuilder_setFormat", {builder, std::uint64_t(format)});
  aa("AAudioStreamBuilder_setSampleRate", {builder, std::uint64_t(rate)});
  aa("AAudioStreamBuilder_setChannelCount", {builder, std::uint64_t(channels)});
  CHECK(aa("AAudioStreamBuilder_openStream", {builder, h2g(&stream)}) == 0);
  aa("AAudioStreamBuilder_delete", {builder});
  return stream;
}
}  // namespace
namespace {
auto mix_stream(audio::Direction direction, int channels, int capacity, int rate = 48000) {
  audio::Config config;
  config.direction = direction;
  config.format = audio::Format::f32;
  config.channels = channels;
  config.rate = rate;
  config.capacity = capacity;
  config.callback_frames = 1;
  config.burst_frames = (capacity + 1) / 2;
  std::int32_t result = 0;
  auto stream = audio::Stream::create(config, &result);
  REQUIRE(result == 0);
  REQUIRE(stream);
  return stream;
}
}  // namespace

TEST_CASE("audio mixer: sparse slots, reused directions and the final slot") {
  setup();
  auto& backend = audio::Backend::get();
  constexpr auto playback = audio::Direction::output;
  constexpr auto capture = audio::Direction::input;
  std::array<std::shared_ptr<audio::Stream>, 64> streams;
  for (auto& stream : streams) stream = mix_stream(playback, 2, 17);
  CHECK_FALSE(backend.output_active());
  auto& high = streams.back();
  REQUIRE(high->start() == 0);
  CHECK(backend.output_active());
  std::array<float, 34> signal{}, output{};
  for (unsigned i = 0; i < signal.size(); ++i) signal[i] = (int(i) - 17) / 32.f;
  REQUIRE(high->write(signal.data(), 17) == 17);
  backend.process(playback, output.data(), nullptr, 17);
  CHECK(output == signal);
  CHECK(high->frames_read.load() == 17);
  REQUIRE(high->close() == 0);
  CHECK_FALSE(backend.output_active());
  high = mix_stream(capture, 2, 17);
  REQUIRE(high->start() == 0);
  for (unsigned i = 0; i < 63; ++i) {
    if (i != 0 && i != 31 && i != 32 && i != 62) {
      REQUIRE(streams[i]->close() == 0);
      continue;
    }
    streams[i]->gain_left.store(.25f);
    streams[i]->gain_right.store(.125f);
    REQUIRE(streams[i]->start() == 0);
    REQUIRE(streams[i]->write(signal.data(), 17) == 17);
  }
  CHECK(backend.output_active());
  backend.process(playback, output.data(), nullptr, 17);
  for (unsigned i = 0; i < output.size(); ++i)
    CHECK(output[i] == signal[i] * (i % 2 ? .5f : 1.f));
  CHECK(high->frames_written.load() == 0);
  backend.process(capture, nullptr, signal.data(), 17);
  output.fill(0);
  REQUIRE(high->read(output.data(), 17) == 17);
  CHECK(output == signal);
  for (auto& stream : streams) stream->close();
  CHECK_FALSE(backend.output_active());
}

TEST_CASE("audio mixer: 48 kHz output wraps, mixes with gain and counts short pulls") {
  setup();
  auto& backend = audio::Backend::get();
  for (int channels : {1, 2}) {
    CAPTURE(channels);
    auto stream = mix_stream(audio::Direction::output, channels, 2053);
    stream->gain_left.store(.75f);
    stream->gain_right.store(.5f);
    REQUIRE(stream->start() == 0);
    std::vector<float> input(2053 * channels), output(2 * 2055);
    for (unsigned i = 0; i < input.size(); ++i) input[i] = (int(i % 97) - 48) / 64.f;
    for (unsigned frames : {7u, 2053u, 1025u, 2u, 2053u}) {
      REQUIRE(stream->write(input.data(), frames) == frames);
      std::fill(output.begin(), output.end(), 42.f);
      backend.process(audio::Direction::output, output.data(), nullptr, frames);
      for (unsigned i = 0; i < frames; ++i) {
        REQUIRE(output[2 * i] == input[channels * i] * .75f);
        REQUIRE(output[2 * i + 1] == input[channels * i + channels - 1] * .5f);
      }
      CHECK(output[2 * frames] == 42.f);
      CHECK(stream->ring.readable() == 0);
      CHECK(stream->xruns.load() == 0);
    }
    REQUIRE(stream->write(input.data(), 1) == 1);
    backend.process(audio::Direction::output, output.data(), nullptr, 17);
    CHECK(stream->missing_frames.load() == 16);
    CHECK(stream->xruns.load() == 1);
    CHECK(std::all_of(output.begin() + 2, output.begin() + 34, [](float v) { return v == 0; }));
    CHECK(stream->frames_written.load() == stream->frames_read.load());
    stream->close();
  }
}

TEST_CASE("audio mixer: clipping, peak, audible count and energy match a scalar mix") {
  setup();
  auto& backend = audio::Backend::get();
  constexpr auto playback = audio::Direction::output;
  auto check = [&](unsigned frames, bool silent) {
    CAPTURE(frames);
    auto before = backend.mixer_stats();
    const auto energy_before = mix_energy();
    auto stream = mix_stream(playback, 2, 513);
    stream->gain_left.store(.75f);
    stream->gain_right.store(1.25f);
    REQUIRE(stream->start() == 0);
    alignas(16) std::array<float, 1028> storage;
    storage.fill(42.f);
    auto* output = storage.data() + 1;
    std::array<float, 1026> source{};
    if (!silent) {
      for (unsigned i = 0; i < source.size(); ++i)
        if (i % 7) source[i] = (int(i * 613 % 1009) - 504) / 317.f;
    }
    REQUIRE(stream->write(source.data(), frames) == frames);
    backend.process(playback, output, nullptr, frames);
    CHECK(output[-1] == 42.f);
    CHECK(output[2 * frames] == 42.f);
    double energy = 0;
    for (unsigned i = 0; i < 2 * frames; ++i) {
      const auto v = std::clamp(source[i] * (i % 2 ? 1.25f : .75f), -1.f, 1.f);
      REQUIRE(output[i] == v);
      energy += double(v) * v;
      before.peak = std::max(before.peak, std::abs(v));
      before.non_silent_samples += std::abs(v) > 0;
    }
    const auto after = backend.mixer_stats();
    CHECK(after.output_frames == before.output_frames + frames);
    CHECK(after.non_silent_samples == before.non_silent_samples);
    CHECK(after.peak == before.peak);
    CHECK(mix_energy() == energy_before + energy);
    REQUIRE(stream->close() == 0);
  };
  for (unsigned frames : {1u, 2u, 3u, 16u, 17u, 513u}) {
    check(frames, false);
    check(frames, true);
  }
}

TEST_CASE("audio mixer: a device pull can race stream teardown and slot reuse") {
  setup();
  auto& backend = audio::Backend::get();
  constexpr auto playback = audio::Direction::output;
  std::atomic<unsigned> pulls{0};
  std::atomic<bool> bad_sample{false};
  std::jthread device([&](std::stop_token stop) {
    std::array<float, 14> output{};
    while (!stop.stop_requested()) {
      backend.process(playback, output.data(), nullptr, 7);
      for (unsigned i = 0; i < output.size(); i += 2) {
        if ((output[i] != .25f && output[i] != 0) || output[i] != -output[i + 1])
          bad_sample.store(true);
      }
      backend.output_active();
      pulls.fetch_add(1);
      std::this_thread::yield();
    }
  });
  std::array<float, 62> signal{};
  for (unsigned i = 0; i < signal.size(); ++i) signal[i] = i % 2 ? -.25f : .25f;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (unsigned i = 0; i < 128; ++i) {
    auto stream = mix_stream(playback, 2, 31);
    REQUIRE(stream->write(signal.data(), 31) == 31);
    REQUIRE(stream->start() == 0);
    while (stream->frames_read.load() == 0 && std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    REQUIRE(stream->frames_read.load() > 0);
    stream->write(signal.data(), 31);
    REQUIRE(stream->close() == 0);
    CHECK_FALSE(backend.output_active());
  }
  device.request_stop();
  device.join();
  CHECK(pulls.load() >= 128);
  CHECK_FALSE(bad_sample.load());
}

TEST_CASE("audio mixer: benchmark device pulls" * doctest::skip()) {
  setup();
  auto& backend = audio::Backend::get();
  constexpr unsigned pulls = 8;
  const auto run = [&](audio::Direction direction, unsigned voices, int channels, unsigned frames) {
    const bool output = direction == audio::Direction::output;
    const unsigned total = pulls * frames;
    std::vector<float> samples(total * 2, 1.f / 128), mixed(samples.size()), recovered(samples.size());
    std::vector<std::shared_ptr<audio::Stream>> streams;
    for (unsigned i = 0; i < voices; ++i) {
      auto stream = mix_stream(direction, channels, int(total));
      REQUIRE(stream->start() == 0);
      streams.emplace_back(std::move(stream));
    }
    const unsigned batches = voices < 8 ? 160 : voices < 64 ? 40 : 12;
    std::int64_t cpu = 0;
    double time = 0;
    for (unsigned batch = 0; batch <= batches; ++batch) {
      if (output) for (const auto& s : streams) REQUIRE(s->write(samples.data(), total) == total);
      const auto begin = std::chrono::steady_clock::now();
      const auto before = platform::thread_cpu_time_ns();
      for (unsigned i = 0; i < total; i += frames)
        backend.process(direction, output ? mixed.data() + 2 * i : nullptr,
                        output ? nullptr : samples.data() + 2 * i, frames);
      const auto after = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      if (batch) {
        cpu = before >= 0 && after >= before && cpu >= 0 ? cpu + after - before : -1;
        time += std::chrono::duration<double, std::nano>(elapsed).count();
      }
      if (output) {
        REQUIRE(std::all_of(mixed.begin(), mixed.end(), [&](float y) { return y == float(voices) / 128; }));
      } else for (const auto& s : streams) {
        REQUIRE(s->read(recovered.data(), total) == total);
        REQUIRE(recovered == samples);
      }
    }
    for (auto& stream : streams) {
      REQUIRE(stream->frames_read.load() == std::int64_t(batches + 1) * total);
      REQUIRE(stream->frames_written.load() == stream->frames_read.load());
      REQUIRE(stream->xruns.load() == 0);
      stream->close();
    }
    const auto count = batches * pulls;
    std::printf("MIXER %s %u %d %u %u %.3f %.3f\n", output ? "out" : "in", voices, channels,
                frames, count, time / count, cpu < 0 ? -1. : double(cpu) / count);
  };
  for (unsigned frames : {64u, 240u, 480u}) {
    for (unsigned voices : {0u, 1u, 4u, 16u, 64u}) run(audio::Direction::output, voices, 2, frames);
    run(audio::Direction::output, 4, 1, frames);
    run(audio::Direction::input, 1, 2, frames);
  }
}

TEST_CASE("audio render: AAudio stop plays queued PCM before STOPPED and restarts monotonically") {
  setup();
  const auto stream = open(false, 2, 48000, 2);
  struct Close { GuestAddr stream; ~Close() { aa("AAudioStream_close", {stream}); } } close{stream};
  std::array<float, 480> pcm;
  std::array<float, 960> output;
  pcm.fill(.375f);
  REQUIRE(aa("AAudioStream_requestStart", {stream}) == 0);
  REQUIRE(aa("AAudioStream_write", {stream, h2g(pcm.data()), 240, 0}) == 240);
  const auto xruns = aa("AAudioStream_getXRunCount", {stream});
  REQUIRE(aa("AAudioStream_requestStop", {stream}) == 0);
  CHECK(aa("AAudioStream_getState", {stream}) == int(audio::State::stopping));
  CHECK(aa("AAudioStream_getFramesRead", {stream}) == 0);
  CHECK(aa("AAudioStream_requestStart", {stream}) == audio::invalid_state);
  CHECK(aa("AAudioStream_write", {stream, h2g(pcm.data()), 240, 0}) == audio::invalid_state);
  // No automatic null-device consumption: the real mixer must play the PCM.
  audio::Backend::get().process(audio::Direction::output, output.data(), nullptr, 480);
  CHECK(std::all_of(output.begin(), output.begin() + 480, [](float sample) { return std::abs(sample - .375f) < .0001f; }));
  CHECK(std::all_of(output.begin() + 480, output.end(), [](float sample) { return sample == 0; }));
  audio::State next{};
  CHECK(aa("AAudioStream_waitForStateChange", {stream, int(audio::State::stopping), h2g(&next), 5'000'000'000}) == 0);
  CHECK(next == audio::State::stopped);
  CHECK(aa("AAudioStream_getFramesRead", {stream}) == 240);
  CHECK(aa("AAudioStream_getFramesWritten", {stream}) == 240);
  CHECK(aa("AAudioStream_getXRunCount", {stream}) == xruns);
  pcm.fill(.125f);
  REQUIRE(aa("AAudioStream_write", {stream, h2g(pcm.data()), 240, 0}) == 240);
  REQUIRE(aa("AAudioStream_requestStart", {stream}) == 0);
  audio::Backend::get().process(audio::Direction::output, output.data(), nullptr, 240);
  CHECK(std::all_of(output.begin(), output.begin() + 480, [](float sample) { return std::abs(sample - .125f) < .0001f; }));
  CHECK(aa("AAudioStream_getFramesRead", {stream}) == 480);
  CHECK(aa("AAudioStream_getFramesWritten", {stream}) == 480);
}
TEST_CASE("audio render: AAudio close retains callback getters until the worker joins") {
  setup();
  std::promise<void> entered, release;
  auto began = entered.get_future();
  auto finish = release.get_future().share();
  std::atomic<std::int64_t> getter{audio::invalid_handle};
  std::atomic<bool> closed{false};
  GuestAddr builder{}, stream{};
  REQUIRE(aa("AAudio_createStreamBuilder", {h2g(&builder)}) == 0);
  const auto callback = add_callback([&](auto args) {
    entered.set_value();
    finish.wait();
    getter = aa("AAudioStream_getXRunCount", {args[0]});
    return 0;
  });
  aa("AAudioStreamBuilder_setDataCallback", {builder, callback, 0});
  REQUIRE(aa("AAudioStreamBuilder_openStream", {builder, h2g(&stream)}) == 0);
  aa("AAudioStreamBuilder_delete", {builder});
  bool released = false;
  std::thread closer;
  struct Cleanup {
    std::promise<void>& release; bool& released; std::thread& closer; GuestAddr stream;
    ~Cleanup() {
      if (!released) release.set_value();
      if (closer.joinable()) closer.join();
      else aa("AAudioStream_close", {stream});
    }
  } cleanup{release, released, closer, stream};
  REQUIRE(aa("AAudioStream_requestStart", {stream}) == 0);
  INFO("callback stream state=", aa("AAudioStream_getState", {stream}));
  REQUIRE(began.wait_for(venture::test::hang_timeout) == std::future_status::ready);
  closer = std::thread([&] {
    CHECK(aa("AAudioStream_close", {stream}) == 0);
    closed = true;
  });
  const auto until = std::chrono::steady_clock::now() + venture::test::hang_timeout;
  while (std::chrono::steady_clock::now() < until &&
         aa("AAudioStream_getState", {stream}) != int(audio::State::closed))
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(aa("AAudioStream_getState", {stream}) == int(audio::State::closed));
  CHECK_FALSE(closed.load());
  CHECK(aa("AAudioStream_close", {stream}) == audio::invalid_state);
  release.set_value(); released = true;
  closer.join();
  CHECK(closed.load());
  CHECK(getter.load() >= 0);
  CHECK(aa("AAudioStream_getXRunCount", {stream}) == audio::invalid_handle);
}
TEST_CASE("audio render: fixed AAudio callback blocks adapt to a smaller writable device buffer") {
  setup();
  std::atomic<unsigned> callbacks{0}, callback_frames{0};
  const auto cb = add_callback([&](std::span<const std::uint64_t> args) {
    callback_frames.store(unsigned(args[3]));
    std::fill_n(g2h<float>(args[2]), std::size_t(args[3]) * 2, 0.25f);
    callbacks.fetch_add(1);
    return 0;
  });
  GuestAddr builder = 0, handle = 0;
  REQUIRE(aa("AAudio_createStreamBuilder", {h2g(&builder)}) == 0);
  aa("AAudioStreamBuilder_setFormat", {builder, 2});
  aa("AAudioStreamBuilder_setFramesPerDataCallback", {builder, 960});
  aa("AAudioStreamBuilder_setBufferCapacityInFrames", {builder, 1920});
  aa("AAudioStreamBuilder_setDataCallback", {builder, cb, 0});
  REQUIRE(aa("AAudioStreamBuilder_openStream", {builder, h2g(&handle)}) == 0);
  REQUIRE(aa("AAudioStreamBuilder_delete", {builder}) == 0);
  struct Close { GuestAddr handle; ~Close() { aa("AAudioStream_close", {handle}); } } close{handle};
  CHECK(callbacks == 0);
  CHECK(aa("AAudioStream_getFramesPerDataCallback", {handle}) == 960);
  // The burst follows the device period: 5 ms on Windows, 10 ms on Linux.
  const auto burst = unsigned(aa("AAudioStream_getFramesPerBurst", {handle}));
  REQUIRE((burst == 240 || burst == 480));
  CHECK(aa("AAudioStream_getBufferCapacityInFrames", {handle}) == 1920);
  REQUIRE(aa("AAudioStream_setBufferSizeInFrames", {handle, 0}) == burst);
  REQUIRE(aa("AAudioStream_requestStart", {handle}) == 0);
  auto await = [&](std::int64_t written) {
    const auto end = std::chrono::steady_clock::now() + venture::test::hang_timeout;
    while (aa("AAudioStream_getFramesWritten", {handle}) < written && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto actual = aa("AAudioStream_getFramesWritten", {handle});
    if (actual < written) FAIL_CHECK("audio refill stalled: expected frames=", written, " actual=", actual,
                                   " state=", aa("AAudioStream_getState", {handle}));
    return actual >= written;
  };
  std::vector<float> output(burst * 2);
  for (unsigned chunk = 1; chunk <= 960 / burst; ++chunk) {
    REQUIRE(await(chunk * burst));
    CHECK(callbacks == 1); // retain the remainder, do not call the guest again
    audio::Backend::get().process(audio::Direction::output, output.data(), nullptr, burst);
    CHECK(std::all_of(output.begin(), output.end(), [](float v) { return v == 0.25f; }));
  }
  CHECK(callback_frames == 960);
  CHECK(aa("AAudioStream_getXRunCount", {handle}) == 0);
}
#ifdef __linux__
#endif
TEST_CASE(
    "audio render: AAudio samples reach the shared mixer and clip only after "
    "summing") {
  setup();
  auto a = open(false, 2, 48000, 2), b = open(false, 2, 48000, 2);
  std::array<float, 240 * 2> data;
  data.fill(0.75f);
  CHECK(aa("AAudioStream_write", {a, h2g(data.data()), 240, 0}) == 240);
  CHECK(aa("AAudioStream_write", {b, h2g(data.data()), 240, 0}) == 240);
  aa("AAudioStream_requestStart", {a});
  aa("AAudioStream_requestStart", {b});
  std::array<float, 240 * 2> output;
  const auto before = audio::Backend::get().mixer_stats();
  audio::Backend::get().process(audio::Direction::output, output.data(),
                                nullptr, 240);
  const auto after = audio::Backend::get().mixer_stats();
  CHECK(after.output_frames - before.output_frames == 240);
  CHECK(after.non_silent_samples - before.non_silent_samples == 480);
  CHECK(after.peak == 1);
  CHECK(std::all_of(output.begin(), output.end(),
                    [](float v) { return v == 1; }));
  CHECK(aa("AAudioStream_getFramesRead", {a}) == 240);
  CHECK(aa("AAudioStream_getFramesRead", {b}) == 240);
  aa("AAudioStream_close", {a});
  aa("AAudioStream_close", {b});
}
TEST_CASE(
    "audio render: guest 44.1 kHz mono converts into 48 kHz stereo with "
    "bounded frame accounting") {
  setup();
  auto s = open(false, 1, 44100, 1);
  CHECK(aa("AAudioStream_setBufferSizeInFrames", {s, 882}) == 882);
  std::vector<std::int16_t> pcm(882, 8192);
  CHECK(aa("AAudioStream_write", {s, h2g(pcm.data()), 882, 0}) == 882);
  aa("AAudioStream_requestStart", {s});
  std::vector<float> output(960 * 2);
  audio::Backend::get().process(audio::Direction::output, output.data(),
                                nullptr, 960);
  // Ignore the converter's filter startup; channel routing is still identical.
  for (unsigned i = 20; i < 950; i += 47) {
    CHECK(output[2 * i] == doctest::Approx(0.25).epsilon(0.002));
    CHECK(output[2 * i + 1] == output[2 * i]);
  }
  auto read = aa("AAudioStream_getFramesRead", {s});
  CHECK(read >= 880);
  CHECK(read <= 882);
  aa("AAudioStream_close", {s});
}
TEST_CASE(
    "audio render: packed I24 and I32 travel through HLE without byte-stride "
    "errors") {
  setup();
  for (int format : {3, 4}) {
    auto s = open(false, format, 48000, 2);
    auto f = audio::Format(format);
    auto bytes = audio::sample_bytes(f);
    std::vector<std::uint8_t> pcm(240 * 2 * bytes);
    for (unsigned i = 0; i < 240; ++i) {
      audio::encode_sample(pcm.data() + 2 * i * bytes, f, -0.5f);
      audio::encode_sample(pcm.data() + (2 * i + 1) * bytes, f, 0.25f);
    }
    CHECK(aa("AAudioStream_write", {s, h2g(pcm.data()), 240, 0}) == 240);
    aa("AAudioStream_requestStart", {s});
    std::array<float, 480> output;
    audio::Backend::get().process(audio::Direction::output, output.data(),
                                  nullptr, 240);
    CHECK(output[100] == -0.5f);
    CHECK(output[101] == 0.25f);
    aa("AAudioStream_close", {s});
  }
}
TEST_CASE("audio render: nonzero stereo capture converts to 16 kHz mono I16") {
  setup();
  auto s = open(true, 1, 16000, 1);
  aa("AAudioStream_requestStart", {s});
  std::array<float, 480 * 2> input;
  input.fill(0.5f);
  audio::Backend::get().process(audio::Direction::input, nullptr, input.data(),
                                480);
  std::array<std::int16_t, 160> captured{};
  auto frames = aa("AAudioStream_read", {s, h2g(captured.data()), 160, 0});
  CHECK(frames >= 155);
  CHECK(frames <= 160);
  CHECK(captured[100] == doctest::Approx(16384).epsilon(0.002));
  aa("AAudioStream_close", {s});
}

TEST_CASE("audio render: OpenSL releases copied buffers before host playback") {
  setup();
  unsigned rate = 48000, packet_frames = 480;
  SUBCASE("48 kHz ten-millisecond packet") {}
  SUBCASE("44.1 kHz ten-millisecond packet") { rate = 44100; packet_frames = 441; }
  namespace sl = venture::hle::opensles::abi;
  auto table = []<class T>(GuestAddr interface) -> const T& { return *g2h<T>(*g2h<GuestAddr>(interface)); };
  auto realize = [&](GuestAddr object) { REQUIRE(call(table.operator()<sl::ObjectTable>(object).Realize, {object, 0}) == 0); };
  auto get = [&](GuestAddr object, const char* name) {
    GuestAddr result = 0;
    REQUIRE(call(table.operator()<sl::ObjectTable>(object).GetInterface,
      {object, *g2h<GuestAddr>(symbol("libOpenSLES.so", name)), h2g(&result)}) == 0);
    return result;
  };
  GuestAddr engine = 0, mix = 0, player = 0;
  REQUIRE(call(symbol("libOpenSLES.so", "slCreateEngine"), {h2g(&engine), 0, 0, 0, 0, 0}) == 0);
  struct Destroy { GuestAddr object; ~Destroy() { call(g2h<sl::ObjectTable>(*g2h<GuestAddr>(object))->Destroy, {object}); } } destroy{engine};
  realize(engine);
  auto engine_itf = get(engine, "SL_IID_ENGINE");
  REQUIRE(call(table.operator()<sl::EngineTable>(engine_itf).CreateOutputMix, {engine_itf, h2g(&mix), 0, 0, 0}) == 0);
  realize(mix);
  sl::QueueLocator locator{0x800007bd, 1};
  sl::Pcm pcm{2, 2, rate * 1000, 16, 16, 3, 2};
  sl::OutputMixLocator output_mix{4, 0, mix};
  sl::Data source{h2g(&locator), h2g(&pcm)}, sink{h2g(&output_mix), 0};
  REQUIRE(call(table.operator()<sl::EngineTable>(engine_itf).CreateAudioPlayer,
    {engine_itf, h2g(&player), h2g(&source), h2g(&sink), 0, 0, 0}) == 0);
  realize(player);
  auto queue = get(player, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE"), play = get(player, "SL_IID_PLAY");
  auto completed = std::make_shared<std::atomic<unsigned>>(0);
  auto copied = std::make_shared<std::promise<void>>();
  auto copy_complete = copied->get_future();
  auto callback = add_callback([completed, copied](auto) {
    if (completed->fetch_add(1) == 0) copied->set_value();
    return 0;
  });
  REQUIRE(call(table.operator()<sl::BufferQueueTable>(queue).RegisterCallback, {queue, callback, 0}) == 0);
  std::vector<std::int16_t> samples(packet_frames * 2, 8192);
  REQUIRE(call(table.operator()<sl::BufferQueueTable>(queue).Enqueue, {queue, h2g(samples.data()), samples.size() * sizeof(samples[0])}) == 0);
  REQUIRE(call(table.operator()<sl::PlayTable>(play).SetPlayState, {play, 3}) == 0);
  const auto copied_status = copy_complete.wait_for(venture::test::hang_timeout);
  INFO("packet frames=", packet_frames, " rate=", rate, " callbacks=", completed->load(),
       " output active=", audio::Backend::get().output_active());
  REQUIRE(copied_status == std::future_status::ready);
  CHECK(completed->load() == 1);
  // No background device pulls: copying the entire packet and returning its
  // guest storage must leave the actual playback position at zero.
  std::uint32_t position = 123;
  REQUIRE(call(table.operator()<sl::PlayTable>(play).GetPosition, {play, h2g(&position)}) == 0);
  CHECK(position == 0);
  // Async STARTING may finish after the callback returns. Await renderability,
  // rather than making a manual pull race that worker state transition.
  const auto ready_deadline = std::chrono::steady_clock::now() + venture::test::hang_timeout;
  while (!audio::Backend::get().output_active() && std::chrono::steady_clock::now() < ready_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  REQUIRE(audio::Backend::get().output_active());
  // The guest may reuse the completed buffer immediately. Host PCM is owned.
  std::fill(samples.begin(), samples.end(), 24576);
  std::array<float, 480> output;
  audio::Backend::get().process(audio::Direction::output, output.data(), nullptr, 240);
  // The fractional-rate converter has an initial filter transient.
  CHECK(output[200] == doctest::Approx(0.25));
  CHECK(output.back() == doctest::Approx(0.25));
  if (rate == 48000) {
    REQUIRE(call(table.operator()<sl::PlayTable>(play).GetPosition, {play, h2g(&position)}) == 0);
    CHECK(position == 5);
    audio::Backend::get().process(audio::Direction::output, output.data(), nullptr, 240);
    REQUIRE(call(table.operator()<sl::PlayTable>(play).GetPosition, {play, h2g(&position)}) == 0);
    CHECK(position == 10);
    CHECK(std::all_of(output.begin(), output.end(), [](float value) { return value == doctest::Approx(0.25); }));
  }
}

TEST_CASE("audio render: OpenSL voice recorder captures the default input (issue 89)") {
  setup();
  namespace sl = venture::hle::opensles::abi;
  auto table = []<class T>(GuestAddr interface) -> const T& { return *g2h<T>(*g2h<GuestAddr>(interface)); };
  auto get = [&](GuestAddr object, const char* name) {
    GuestAddr result = 0;
    REQUIRE(call(table.operator()<sl::ObjectTable>(object).GetInterface,
      {object, *g2h<GuestAddr>(symbol("libOpenSLES.so", name)), h2g(&result)}) == 0);
    return result;
  };
  GuestAddr engine = 0, recorder = 0;
  REQUIRE(call(symbol("libOpenSLES.so", "slCreateEngine"), {h2g(&engine), 0, 0, 0, 0, 0}) == 0);
  struct Destroy { GuestAddr object; ~Destroy() { call(g2h<sl::ObjectTable>(*g2h<GuestAddr>(object))->Destroy, {object}); } } destroy{engine};
  REQUIRE(call(table.operator()<sl::ObjectTable>(engine).Realize, {engine, 0}) == 0);
  auto engine_itf = get(engine, "SL_IID_ENGINE");
  sl::IoLocator device{3, 1, 0xffffffffu, 0, 0};  // SL_DEFAULTDEVICEID_AUDIOINPUT
  sl::QueueLocator locator{0x800007bd, 2};
  sl::Pcm pcm{2, 1, 16000 * 1000, 16, 16, 4, 2};  // 16 kHz mono I16, front center
  sl::Data source{h2g(&device), 0}, sink{h2g(&locator), h2g(&pcm)};
  REQUIRE(call(table.operator()<sl::EngineTable>(engine_itf).CreateAudioRecorder,
    {engine_itf, h2g(&recorder), h2g(&source), h2g(&sink), 0, 0, 0}) == 0);
  // Voice chat asks for VOICE_COMMUNICATION before Realize. AOSP rejects only NONE.
  auto config = get(recorder, "SL_IID_ANDROIDCONFIGURATION");
  static const char key[] = "androidRecordingPreset";
  std::uint32_t preset = 0;
  CHECK(call(table.operator()<sl::AndroidConfigurationTable>(config).SetConfiguration,
    {config, h2g(key), h2g(&preset), 4}) == 2);  // SL_RESULT_PARAMETER_INVALID
  for (std::uint32_t value : {3u, 4u}) {
    preset = value;
    CHECK(call(table.operator()<sl::AndroidConfigurationTable>(config).SetConfiguration,
      {config, h2g(key), h2g(&preset), 4}) == 0);
  }
  std::uint32_t size = 4;
  preset = 0;
  REQUIRE(call(table.operator()<sl::AndroidConfigurationTable>(config).GetConfiguration,
    {config, h2g(key), h2g(&size), h2g(&preset)}) == 0);
  CHECK(preset == 4);
  REQUIRE(call(table.operator()<sl::ObjectTable>(recorder).Realize, {recorder, 0}) == 0);
  auto queue = get(recorder, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE"), record = get(recorder, "SL_IID_RECORD");
  auto filled = std::make_shared<std::promise<void>>();
  auto filled_future = filled->get_future();
  auto once = std::make_shared<std::atomic<bool>>(false);
  auto callback = add_callback([filled, once](auto) {
    if (!once->exchange(true)) filled->set_value();
    return 0;
  });
  REQUIRE(call(table.operator()<sl::BufferQueueTable>(queue).RegisterCallback, {queue, callback, 0}) == 0);
  std::vector<std::int16_t> captured(160, 0);
  REQUIRE(call(table.operator()<sl::BufferQueueTable>(queue).Enqueue,
    {queue, h2g(captured.data()), captured.size() * sizeof(captured[0])}) == 0);
  REQUIRE(call(table.operator()<sl::RecordTable>(record).SetRecordState, {record, 3}) == 0);  // RECORDING
  // The host microphone: 48 kHz stereo at half scale, 20 ms.
  std::array<float, 480 * 2> input;
  input.fill(0.5f);
  for (int i = 0; i < 2; ++i)
    audio::Backend::get().process(audio::Direction::input, nullptr, input.data(), 480);
  REQUIRE(filled_future.wait_for(venture::test::hang_timeout) == std::future_status::ready);
  // Past the 48 to 16 kHz converter's filter startup.
  CHECK(captured[100] == doctest::Approx(16384).epsilon(0.002));
  CHECK(captured.back() == doctest::Approx(16384).epsilon(0.002));
  REQUIRE(call(table.operator()<sl::RecordTable>(record).SetRecordState, {record, 1}) == 0);  // STOPPED
  call(table.operator()<sl::ObjectTable>(recorder).Destroy, {recorder});
}

TEST_CASE("audio render: the Platform SDK microphone records the default input at 48 kHz mono (issue 89)") {
  setup();
  static const bool registered = [] {
    auto library = std::make_shared<HleLibrary>("libovrmicrophone_test.so");
    for (const auto& entry : ovrplatform::microphone_exports())
      library->add_function(entry.name, hle::make_thunk(library->soname(), entry.name, entry.handler));
    Linker::get().register_hle_library(library);
    return true;
  }();
  (void)registered;
  auto mic = [](const char* name, std::initializer_list<std::uint64_t> args) {
    return call(symbol("libovrmicrophone_test.so", name), args);
  };
  const auto handle = mic("ovr_Microphone_Create", {});
  REQUIRE(handle != 0);
  CHECK(mic("ovr_Microphone_GetOutputBufferMaxSize", {std::uint64_t(handle)}) == 24000);
  std::vector<float> samples(2000, 9.0f);
  std::array<float, 480 * 2> input;
  input.fill(0.5f);
  // Nothing is recorded before Start.
  audio::Backend::get().process(audio::Direction::input, nullptr, input.data(), 480);
  CHECK(mic("ovr_Microphone_GetPCMFloat", {std::uint64_t(handle), h2g(samples.data()), samples.size()}) == 0);
  auto notified = std::make_shared<std::atomic<int>>(0);
  auto user = std::make_shared<std::int64_t>(handle);
  auto available = add_callback([notified, user](auto args) {
    if (args[0] == h2g(user.get())) notified->fetch_add(1);
    // Games read inside the callback; Destroy must not deadlock against it.
    call(symbol("libovrmicrophone_test.so", "ovr_Microphone_GetNumSamplesAvailable"), {std::uint64_t(*user)});
    return 0;
  });
  mic("ovr_Microphone_SetAudioDataAvailableCallback", {std::uint64_t(handle), available, h2g(user.get())});
  mic("ovr_Microphone_Start", {std::uint64_t(handle)});
  for (int i = 0; i < 3; ++i)
    audio::Backend::get().process(audio::Direction::input, nullptr, input.data(), 480);
  CHECK(mic("ovr_Microphone_GetNumSamplesAvailable", {std::uint64_t(handle)}) == 1440);
  // The data-available callback runs on the recording's worker with its user pointer.
  const auto callback_deadline = std::chrono::steady_clock::now() + venture::test::hang_timeout;
  while (!notified->load() && std::chrono::steady_clock::now() < callback_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(notified->load() >= 1);
  const auto read = mic("ovr_Microphone_GetPCMFloat", {std::uint64_t(handle), h2g(samples.data()), samples.size()});
  CHECK(read == 1440);
  CHECK(samples[1439] == doctest::Approx(0.5f));
  audio::Backend::get().process(audio::Direction::input, nullptr, input.data(), 480);
  std::array<std::int16_t, 480> pcm{};
  CHECK(mic("ovr_Microphone_GetPCM", {std::uint64_t(handle), h2g(pcm.data()), pcm.size()}) == 480);
  CHECK(pcm.back() == doctest::Approx(16384).epsilon(0.002));
  mic("ovr_Microphone_Stop", {std::uint64_t(handle)});
  audio::Backend::get().process(audio::Direction::input, nullptr, input.data(), 480);
  CHECK(mic("ovr_Microphone_GetPCMFloat", {std::uint64_t(handle), h2g(samples.data()), samples.size()}) == 0);
  mic("ovr_Microphone_Destroy", {std::uint64_t(handle)});
  CHECK(mic("ovr_Microphone_GetNumSamplesAvailable", {std::uint64_t(handle)}) == 0);
  CHECK(mic("ovr_Microphone_GetPCMFloat", {std::uint64_t(handle), h2g(samples.data()), samples.size()}) == 0);
}
TEST_CASE("audio render: the PC output plays the headset's own mix, sample for sample") {
  setup();
  const auto stream = open(false, 2, 48000, 2);
  struct Close { GuestAddr stream; ~Close() { aa("AAudioStream_close", {stream}); } } close{stream};
  auto& backend = audio::Backend::get();
  auto& mirror = backend.output_mirror();
  struct Off { audio::OutputMirror& mirror; ~Off() { mirror.deactivate(); } } off{mirror};
  mirror.activate(256);
  std::vector<float> pcm(2 * 960), mix(2 * 960), pc(2 * 256);
  for (std::size_t i = 0; i < pcm.size(); ++i) pcm[i] = float(i % 200) / 400 - .25f;
  REQUIRE(aa("AAudioStream_requestStart", {stream}) == 0);
  // One mix: the headset device's blocks, queued as they were handed to the headset.
  for (std::size_t at = 0; at < 960; at += 240) {
    REQUIRE(aa("AAudioStream_write", {stream, h2g(pcm.data() + 2 * at), 240, 0}) == 240);
    backend.process(audio::Direction::output, mix.data() + 2 * at, nullptr, 240);
  }
  CHECK(mirror.queued() == 960);
  CHECK(std::equal(mix.begin(), mix.end(), pcm.begin(), [](float a, float b) { return std::abs(a - b) < 1e-4f; }));
  // The PC output starts target (+ 3) frames before the newest and plays them unchanged.
  mirror.pull(pc.data(), 256);
  const std::size_t first = 960 - 256 - 3;
  for (std::size_t i = 0; i < pc.size(); ++i) CHECK(pc[i] == doctest::Approx(mix[2 * first + i]).epsilon(1e-5));
  // The microphone is never mirrored.
  std::vector<float> input(2 * 480, .5f);
  const auto queued = mirror.queued();
  backend.process(audio::Direction::input, nullptr, input.data(), 480);
  CHECK(mirror.queued() == queued);
}
