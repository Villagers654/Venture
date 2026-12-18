#pragma once

#include "media/media.h"
#include "platform/cpu_affinity.h"
#include "platform/process_info.h"
#include <cstdint>
#include <fstream>
#include <memory>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace venture::test {
// Match runtime AVIO access. Reading the entire movie into a growing
// vector hides I/O stalls and can dwarf the decoder's memory footprint.
inline media::Input media_input(const char* path) {
  auto file = std::make_shared<std::ifstream>(path, std::ios::binary | std::ios::ate);
  if (!*file) return {};
  return {static_cast<std::int64_t>(file->tellg()),
          [file](void* dst, std::uint64_t size, std::int64_t offset) -> std::int64_t {
            file->clear();
            file->seekg(offset);
            file->read(static_cast<char*>(dst), static_cast<std::streamsize>(size));
            return file->bad() ? -1 : file->gcount();
          }};
}

inline std::uint64_t peak_resident_kib() {
  platform::ProcessResidentMemory memory;
  return platform::process_resident_memory(memory) ? memory.peak_resident_kib : 0;
}

inline double cpu_ms() {
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
  auto ticks = [](FILETIME t) { return (std::uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
  return (ticks(kernel) + ticks(user)) / 10000.;
#else
  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  return (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000. +
         (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000.;
#endif
}

// Process CPU time on Windows is quantized. Expose independent cycle
// counts for short runs without treating peak frequency as a clock.
inline std::uint64_t cpu_cycles() {
#ifdef _WIN32
  ULONG64 cycles{};
  if (QueryProcessCycleTime(GetCurrentProcess(), &cycles)) return cycles;
#endif
  return 0;
}
}  // namespace venture::test
