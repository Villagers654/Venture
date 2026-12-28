#include "xr/sense_options.h"
#include <SDL3/SDL_hidapi.h>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace venture::xr {
SenseOptions::SenseOptions() : reader_([this](std::stop_token stop) {
  using namespace std::chrono_literals;
  if (SDL_hid_init() < 0) return;
  std::condition_variable_any retry;
  std::mutex mutex;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    if (auto* device = SDL_hid_open(0x054c, 0x0e46, nullptr)) {
      unsigned char report[128];
      auto last = std::chrono::steady_clock::now();
      while (!stop.stop_requested()) {
        const int count = SDL_hid_read_timeout(device, report, sizeof(report), 20);
        if (count < 0) break;
        const auto now = std::chrono::steady_clock::now();
        if (auto down = sense_options_button({report, static_cast<std::size_t>(count)})) {
          state_ = *down;
          last = now;
        } else if (now - last > 250ms) {
          break;
        }
      }
      state_ = -1;
      SDL_hid_close(device);
    }
    retry.wait_for(lock, stop, 2s, [] { return false; });
  }
  SDL_hid_exit();
}) {}
}  // namespace venture::xr
