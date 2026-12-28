// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace venture::launcher::android_sign_in {
// The WebView runs on Android's UI thread. The launcher may be suspended
// behind it until the activity finishes. Check the return synchronously,
// then let the launcher do the exchange on its worker when it resumes.
class Pending {
public:
  void reset(std::function<bool(std::string_view)> accepts = {}) {
    std::lock_guard lock(mutex_);
    accepts_ = std::move(accepts);
    address_.clear();
  }

  bool offer(std::string address) {
    std::lock_guard lock(mutex_);
    if (!accepts_ || !accepts_(address)) return false;
    accepts_ = {};
    address_ = std::move(address);
    return true;
  }

  std::string take() {
    std::lock_guard lock(mutex_);
    return std::exchange(address_, {});
  }

private:
  std::mutex mutex_;
  std::function<bool(std::string_view)> accepts_;
  std::string address_;
};

inline Pending pending;
} // namespace venture::launcher::android_sign_in
