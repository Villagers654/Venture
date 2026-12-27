// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/http/client.h"
#include <chrono>

namespace venture::download {
// Only for repeatable reads and resumable transfers. A headset may lose DNS
// and Wi-Fi briefly as it sleeps or wakes. Never retry a rejected request.
// `waits` counts the waits; calls that share it share the limit of 12 (4.5 minutes).
template <class Read, class Wait>
decltype(auto) with_network_retry(std::stop_token stop, Read read, Wait wait, unsigned &waits) {
  for (;; ++waits) {
    try {
      return read();
    } catch (const http::NetworkInterrupted &) {
      if (stop.stop_requested() || waits >= 12) throw;
      wait(std::chrono::seconds(waits < 4 ? 2 << waits : 30), stop);
      if (stop.stop_requested()) throw;
    }
  }
}
template <class Read, class Wait>
decltype(auto) with_network_retry(std::stop_token stop, Read read, Wait wait) {
  unsigned waits = 0;
  return with_network_retry(stop, read, wait, waits);
}
} // namespace venture::download
