// SPDX-License-Identifier: GPL-3.0-or-later
// The attributes a game's GLES context is made with, less KHR_no_error's
// (libventure_gles.so, gles/context.cpp): a plain function, so the host tests
// check it without EGL.
#pragma once

#include <cstdint>
#include <vector>

namespace venture::gles {

// EGL_CONTEXT_OPENGL_NO_ERROR_KHR (EGL_KHR_create_context_no_error) and EGL_NONE.
inline constexpr std::int32_t kNoErrorAttribute = 0x31B3;
inline constexpr std::int32_t kNone = 0x3038;

// `attribs`, an EGL attribute list ending at EGL_NONE (or null, no
// attributes), as `out` without the no-error pair. Whether it had one.
inline bool without_no_error(const std::int32_t* attribs, std::vector<std::int32_t>& out) {
  out.clear();
  bool had = false;
  for (const auto* a = attribs; a && a[0] != kNone; a += 2) {
    if (a[0] == kNoErrorAttribute) {
      had = true;
      continue;
    }
    out.push_back(a[0]);
    out.push_back(a[1]);
  }
  out.push_back(kNone);
  return had;
}

}  // namespace venture::gles
