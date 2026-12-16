// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/ui/touch_scroll.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

#include <imgui_internal.h>

namespace venture::launcher::ui {
namespace {
// The innermost window under `w` that scrolls vertically.
ImGuiWindow* scrollable(ImGuiWindow* w) {
  for (; w; w = w->ParentWindow)
    if (w->ScrollMax.y > 0.5f) return w;
  return nullptr;
}
void scroll_to(ImGuiWindow* w, float y) { w->Scroll.y = std::clamp(y, 0.f, w->ScrollMax.y); }
}  // namespace

void TouchScroll::feed(TouchPhase phase, std::uint64_t finger, float x, float y, double now, const TouchTuning& tuning) {
  switch (phase) {
    case TouchPhase::down: {
      if (down_) return;
      *this = TouchScroll{};
      down_ = true;
      finger_ = finger;
      start_y_ = last_y_ = y;
      samples_.emplace_back(now, y);
      ImGuiWindow* under = nullptr;
      if (ImGui::GetCurrentContext()) ImGui::FindHoveredWindowEx(ImVec2(x, y), true, &under, nullptr);
      if (ImGuiWindow* w = scrollable(under)) list_ = w->ID;
      break;
    }
    case TouchPhase::move:
      if (!down_ || finger != finger_) return;
      samples_.emplace_back(now, y);
      while (samples_.size() > 2 && now - samples_.front().first > 0.2) samples_.pop_front();
      if (!scrolling_ && !claimed_ && list_ && std::abs(y - start_y_) > tuning.slop) {
        // A drag, not a tap: the content starts with the finger past the slop (as
        // Android's ScrollView does), and what it pressed is let go unclicked.
        scrolling_ = true;
        pending_ = y - start_y_ - std::copysign(tuning.slop, y - start_y_);
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      } else if (scrolling_) {
        pending_ += y - last_y_;
      }
      last_y_ = y;
      break;
    case TouchPhase::up:
    case TouchPhase::cancel:
      if (!down_ || finger != finger_) return;
      // The finger's speed down the screen moves the content up.
      if (scrolling_ && phase == TouchPhase::up) {
        const std::vector<std::pair<double, float>> samples(samples_.begin(), samples_.end());
        if (auto f = fling(-release_velocity(samples, now), tuning)) carry_ = Carry{list_, *f};
      }
      down_ = false;
      scrolling_ = false;
      break;
  }
}

void TouchScroll::claim() {
  if (down_ && !scrolling_) claimed_ = true;
}

bool TouchScroll::frame(double now) {
  ImGuiWindow* list = list_ ? ImGui::FindWindowByID(list_) : nullptr;
  // A finger on the list's scrollbar drags the scrollbar.
  if (down_ && !scrolling_ && list && ImGui::GetActiveID() &&
      ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(list, ImGuiAxis_Y))
    claimed_ = true;
  if (scrolling_) ImGui::ClearActiveID();
  bool more = false;
  // What the finger moved since the last frame, even the last moves before it left.
  if (pending_ != 0.f && list) {
    scroll_to(list, list->Scroll.y - pending_);
    more = true;
  }
  pending_ = 0;
  if (auto& c = carry_) {
    ImGuiWindow* w = ImGui::FindWindowByID(c->window);
    if (!w || down_) {
      c.reset();
      return more;
    }
    if (!c->started) c->started = true, c->start = w->Scroll.y, c->began = now;
    const double frac = c->fling.duration > 0 ? (now - c->began) / c->fling.duration : 1.0;
    const float y = c->start + fling_progress(frac) * c->fling.distance;
    scroll_to(w, y);
    if (frac >= 1.0 || w->Scroll.y != y)
      c.reset();
    else
      more = true;
  }
  return more;
}
}  // namespace venture::launcher::ui
