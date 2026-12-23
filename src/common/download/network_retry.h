// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/http/client.h"
#include <chrono>

namespace venture::download {
// Only for repeatable reads and resumable transfers. A headset may lose DNS
// and Wi-Fi briefly as it sleeps or wakes. Never retry a rejected request.
template <class Read, class Wait>
decltype(auto) with_network_retry(std::stop_token stop, Read read, Wait wait) {
  for (unsigned attempt = 0;; ++attempt) {
    try {
      return read();
    } catch (const http::NetworkInterrupted &) {
      if (stop.stop_requested() || attempt >= 12) throw;
      wait(std::chrono::seconds(attempt < 4 ? 2 << attempt : 30), stop);
      if (stop.stop_requested()) throw;
    }
  }
}
} // namespace venture::download
