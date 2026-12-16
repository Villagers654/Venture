// SPDX-License-Identifier: GPL-3.0-or-later
// A finger on the launcher's windows, as Android's lists take it: which list it
// drags, from when, and the flick after it lets go (touch_fling). The launcher
// (ui::feed_touch, ui::touch_scroll) feeds it SDL's finger events and runs it
// each frame; the tests drive it against a real ImGui context.
#pragma once
#include "launcher/ui/touch_fling.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <utility>

#include <imgui.h>

namespace venture::launcher::ui {
enum class TouchPhase { down, move, up, cancel };

class TouchScroll {
 public:
  // A finger event at (x, y) in ImGui's coordinates and `now` (s). The list it
  // can drag is the one under it where it went down, kept for the whole
  // gesture: a press near a nested list's edge that drifts into its parent
  // before it drags still drags the nested list. It is found at once, in the
  // last frame's windows: a quick flick's down, moves and up can all arrive
  // before the next frame.
  void feed(TouchPhase phase, std::uint64_t finger, float x, float y, double now, const TouchTuning& tuning);
  // Whether the finger drags a list: the mouse events SDL makes from it are
  // then kept from ImGui, so nothing under it is clicked.
  bool scrolling() const { return scrolling_; }
  // An item that takes its own drags is pressed: the gesture stays its own.
  void claim();
  // After ImGui::NewFrame: moves what the finger dragged since the last frame,
  // or carries a flick on. True while it still needs frames.
  bool frame(double now);

 private:
  bool down_ = false, scrolling_ = false;
  // Something under the finger takes its drags itself (claim, a scrollbar): no list scrolls then.
  bool claimed_ = false;
  std::uint64_t finger_ = 0;
  float start_y_ = 0, last_y_ = 0, pending_ = 0;
  ImGuiID list_ = 0;
  std::deque<std::pair<double, float>> samples_;
  struct Carry {
    ImGuiID window = 0;
    Fling fling;
    bool started = false;  // where and when: the first frame after the finger left
    float start = 0;
    double began = 0;
  };
  std::optional<Carry> carry_;
};
}  // namespace venture::launcher::ui
