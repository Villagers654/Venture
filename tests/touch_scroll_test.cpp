// SPDX-License-Identifier: GPL-3.0-or-later
// A finger on the launcher's lists against a real ImGui context, fed as the
// launcher's event loop feeds it (App::run): each finger event first, then the
// mouse event SDL makes from it, kept from ImGui while the finger drags.
#include "launcher/ui/touch_scroll.h"

#include <doctest/doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <string>

using namespace venture::launcher::ui;

namespace {
const TouchTuning kTuning = aosp_touch_defaults(1.f);  // slop 8 px

struct Seen {
  int clicked = -1;
  ImGuiID list = 0, outer = 0;
  ImRect list_rect, outer_rect;
  float list_scroll = 0, outer_scroll = 0;
};

// The launcher's window: a list of rows, alone or nested in a list of its own.
struct Ui {
  TouchScroll touch;
  double now = 0;
  bool nested = false;
  Seen seen;

  Ui() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.f / 60.f;
    io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
  }
  ~Ui() { ImGui::DestroyContext(); }

  void rows() {
    for (int i = 0; i < 60; ++i)
      if (ImGui::Selectable(("row " + std::to_string(i)).c_str())) seen.clicked = i;
  }
  void frame() {
    now += 1.0 / 60.0;
    ImGui::NewFrame();
    touch.frame(now);
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    if (nested) {
      ImGui::BeginChild("outer", ImVec2(400, 400));
      seen.outer = ImGui::GetCurrentWindow()->ID;
      seen.outer_rect = ImGui::GetCurrentWindow()->InnerRect;
      seen.outer_scroll = ImGui::GetScrollY();
      ImGui::Dummy(ImVec2(10, 100));
    }
    ImGui::BeginChild("list", ImVec2(300, 200));
    seen.list = ImGui::GetCurrentWindow()->ID;
    seen.list_rect = ImGui::GetCurrentWindow()->InnerRect;
    seen.list_scroll = ImGui::GetScrollY();
    rows();
    ImGui::EndChild();
    if (nested) {
      ImGui::Dummy(ImVec2(10, 800));
      ImGui::EndChild();
    }
    ImGui::End();
    ImGui::Render();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i) frame();
  }

  // A finger event as App::run hands it on: to the gesture, then SDL's mouse
  // event for it to ImGui unless the finger drags a list.
  void finger(TouchPhase phase, float x, float y) {
    touch.feed(phase, 1, x, y, now, kTuning);
    if (touch.scrolling()) return;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    if (phase == TouchPhase::down) io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    if (phase == TouchPhase::up) io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  }
};
}  // namespace

TEST_CASE("a tap on a row still clicks it") {
  Ui ui;
  ui.frames(2);
  const ImVec2 row(ui.seen.list_rect.Min.x + 20, ui.seen.list_rect.Min.y + 50);
  ui.finger(TouchPhase::down, row.x, row.y);
  ui.frames(1);
  ui.finger(TouchPhase::up, row.x, row.y);
  ui.frames(3);
  CHECK(ui.seen.clicked >= 0);
  CHECK(ui.seen.list_scroll == 0.f);
}

TEST_CASE("a flick whose down, moves and up arrive before one frame scrolls the list and clicks nothing") {
  Ui ui;
  ui.frames(2);
  const float x = ui.seen.list_rect.Min.x + 20, y = ui.seen.list_rect.Max.y - 20;
  // All four before the next frame, 16 ms apart: a quick flick up.
  ui.finger(TouchPhase::down, x, y);
  ui.now += 0.016;
  ui.finger(TouchPhase::move, x, y - 60);
  ui.now += 0.016;
  ui.finger(TouchPhase::move, x, y - 120);
  ui.now += 0.016;
  ui.finger(TouchPhase::up, x, y - 120);
  ui.frames(60);
  CHECK(ui.seen.list_scroll > 112.f);  // the drag past the slop, and the flick on top
  CHECK(ui.seen.clicked == -1);
}

TEST_CASE("a press near a nested list's edge that drifts into its parent drags the nested list") {
  Ui ui;
  ui.nested = true;
  ui.frames(2);
  REQUIRE(ui.seen.list_rect.Min.y > ui.seen.outer_rect.Min.y + 20);
  const float x = ui.seen.list_rect.Min.x + 20, y = ui.seen.list_rect.Min.y + 3;
  ui.finger(TouchPhase::down, x, y);
  ui.frames(1);
  // Below the slop, out of the nested list and over its parent: a frame there.
  ui.finger(TouchPhase::move, x, y - 6);
  ui.frames(1);
  ui.finger(TouchPhase::move, x, y - 40);
  ui.frames(1);
  ui.finger(TouchPhase::move, x, y - 80);
  ui.frames(1);
  ui.now += 0.2;  // it stops before letting go: no flick
  ui.finger(TouchPhase::up, x, y - 80);
  ui.frames(3);
  CHECK(ui.seen.list_scroll == doctest::Approx(80.f - kTuning.slop).epsilon(0.02));
  CHECK(ui.seen.outer_scroll == 0.f);
  CHECK(ui.seen.clicked == -1);
}

TEST_CASE("a finger down where nothing scrolls drags nothing") {
  Ui ui;
  ui.frames(2);
  const float x = ui.seen.list_rect.Max.x + 100, y = ui.seen.list_rect.Max.y - 20;
  ui.finger(TouchPhase::down, x, y);
  ui.finger(TouchPhase::move, x, y - 120);
  CHECK_FALSE(ui.touch.scrolling());
  ui.finger(TouchPhase::up, x, y - 120);
  ui.frames(3);
  CHECK(ui.seen.list_scroll == 0.f);
}
