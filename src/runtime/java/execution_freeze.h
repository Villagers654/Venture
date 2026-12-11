#pragma once
#include <chrono>
#include <memory>
#include <optional>
#include <filesystem>
#include <string>

namespace venture::java {
// Uses HotSpot's JVMTI suspension, not host-thread suspension. The caller is a
// host-only monitor, and no guest/JVM work may be required by subsequent native
// cleanup. Retain until kernel termination; destruction resumes for fixtures or
// a rejected transition. Native guest calls must already have unwound.
class ExecutionFreeze {
 public:
  static constexpr std::chrono::nanoseconds default_cpu_window = std::chrono::seconds(1);
  ExecutionFreeze();
  // cpu_window: the window idle_by_cpu judges a thread's CPU share over (tests shorten it).
  explicit ExecutionFreeze(std::chrono::nanoseconds cpu_window);
  ~ExecutionFreeze();
  bool freeze(std::string* error);
  // Read the already resolved volatile field, including after suspension;
  // never invoke Java/class loading once execution is stopped.
  std::optional<int> recorded_failure() const;
  // `saving` (optional): set when the only runnable application threads are
  // inside JDK file natives (write, fsync), i.e. a save is completing.
  bool application_quiet(std::string* error, bool* saving = nullptr);
  bool save_work_quiet(const std::filesystem::path&, std::string* error);
 private:
  // A runnable application thread that used under 20% of a CPU over its last
  // CPU window (one second by default): a poller between sleeps, not a save.
  bool idle_by_cpu(void* thread);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace venture::java
