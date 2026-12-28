#include "launcher/ui/style.h"
#include "launcher/i18n/i18n.h"
#include "launcher/ui/path_label.h"
#include "launcher/ui/text_scripts.h"
#include "launcher/icon_font.h"
#include "common/file_ops.h"
#include "common/paths.h"
#include "common/system_fonts.h"
#ifdef __ANDROID__
#include "common/platform/android/jni.h"
#endif

#include <SDL3/SDL_clipboard.h>
#include <algorithm>
#include <optional>
#include <limits>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <imgui_freetype.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace venture::launcher::ui {
namespace {
float g_scale = 1;
Fonts g_fonts;
bool g_animating = false;
struct AnimState {
  float value;
  int frame;
};
struct SpringState {
  float value;
  float velocity;
  int frame;
};
struct SmoothScrollState {
  float pos = 0;
  float target = 0;
  float velocity = 0;
  float last_applied = 0;
  double last_wheel_time = -10;
  float last_wheel_dir = 0;
  float boost = 1.f;
  int last_frame = -10;
  bool initialized = false;
  bool active = false;
  bool precision_mode = false;
};
std::unordered_map<ImGuiID, AnimState> g_anim;
std::unordered_map<ImGuiID, SpringState> g_spring;
std::unordered_map<ImGuiID, SmoothScrollState> g_scroll;
float g_wheel_y = 0;
bool g_wheel_precision = false;
bool g_wheel_consumed = false;
double g_last_precision_time = -10;

struct TooltipReq {
  bool active = false;
  std::string text;
  std::string shortcut;
  ImVec2 anchor_min{};
  ImVec2 anchor_max{};
  TooltipSide side = TooltipSide::auto_place;
};
struct TooltipState {
  std::string text;
  std::string shortcut;
  ImVec2 anchor_min{};
  ImVec2 anchor_max{};
  TooltipSide side = TooltipSide::auto_place;
  double hover_start = 0.0;
  double last_visible = -10.0;
  float alpha = 0.f;
  bool shown = false;
  bool fading_out = false;
};
TooltipReq g_tip_req;
TooltipState g_tip;

// Analytic critically-damped spring (damping ratio = 1.0, Apple UIKit / SwiftUI standard).
void step_critically_damped(float& x, float& v, float target, float response, float dt) {
  const float omega = 2.0f / std::max(response, 0.005f);
  const float dx = x - target;
  const float e = std::exp(-omega * dt);
  const float next_dx = (dx + (v + omega * dx) * dt) * e;
  const float next_v = (v - omega * (v + omega * dx) * dt) * e;
  x = target + next_dx;
  v = next_v;
}

float native_wheel_pixels(float viewport_h) {
#ifdef _WIN32
  static UINT cached_lines = 3;
  static double checked_at = -10;
  const double now = wall_time();
  if (now - checked_at > 2.0) {
    checked_at = now;
    UINT lines = 3;
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0))
      cached_lines = lines;
  }
  if (cached_lines == WHEEL_PAGESCROLL) return std::max(s(120), viewport_h * 0.85f);
  const float lines = float(std::clamp<UINT>(cached_lines, 1u, 12u));
  return lines * s(36.f);
#else
  (void)viewport_h;
  return s(108.f);
#endif
}

// Walks from the hovered ImGui window up to the innermost scrollable ancestor
// without crossing out of a popup/modal root into a window behind it.
ImGuiWindow* wheel_target_window() {
  ImGuiContext& g = *GImGui;
  ImGuiWindow* w = g.HoveredWindow;
  while (w) {
    if (w->ScrollMax.y > 0.5f && !(w->Flags & ImGuiWindowFlags_NoScrollbar)) return w;
    if (!(w->Flags & ImGuiWindowFlags_ChildWindow)) break;
    w = w->ParentWindow;
  }
  return nullptr;
}

std::string encode(char32_t cp) {
  std::string out;
  if (cp < 0x80) {
    out += char(cp);
  } else if (cp < 0x800) {
    out += char(0xC0 | (cp >> 6));
    out += char(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += char(0xE0 | (cp >> 12));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  } else {
    out += char(0xF0 | (cp >> 18));
    out += char(0x80 | ((cp >> 12) & 0x3F));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  }
  return out;
}

#ifdef _WIN32
std::string first_existing(std::initializer_list<const char*> candidates) {
  for (const char* path : candidates) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return path;
  }
  return {};
}

constexpr const char* kFontDir = "C:/Windows/Fonts/";
#endif

std::vector<system_fonts::Face> g_fallbacks;  // merged after each base font: symbols, emoji
// No system icon font: the embedded one (Lucide icons at Segoe's code points).
constexpr const char* kEmbeddedIcons = "<embedded>";

// A font file mapped once and shared by every UI font that merges it; the atlas
// reads it in place, so only the pages of glyphs drawn are ever loaded.
const MappedFile* mapped_font(const std::filesystem::path& path) {
  static std::vector<std::pair<std::filesystem::path, std::unique_ptr<MappedFile>>> files;
  for (const auto& [file, view] : files)
    if (file == path) return view->data() ? view.get() : nullptr;
  auto& view = files.emplace_back(path, std::make_unique<MappedFile>(path)).second;
  return view->data() && view->size() <= size_t(INT_MAX) ? view.get() : nullptr;
}
// Merges a mapped system font (face `index`) into `font`.
bool merge_font(ImFont* font, const std::filesystem::path& path, int index, int flags) {
  const MappedFile* file = mapped_font(path);
  if (!file) return false;
  ImFontConfig merge;
  merge.MergeMode = true;
  merge.DstFont = font;
  merge.FontNo = index;
  merge.SizePixels = kBody;
  merge.FontData = const_cast<unsigned char*>(file->data());
  merge.FontDataSize = int(file->size());
  merge.FontDataOwnedByAtlas = false;
  merge.FontLoaderFlags = flags;
  return ImGui::GetIO().Fonts->AddFont(&merge) != nullptr;
}

ImFont* add_font(const std::string& path, const std::string& icon_path) {
  auto& io = ImGui::GetIO();
  if (path.empty()) return nullptr;
  ImFontConfig base;
  base.OversampleH = 2;
  base.OversampleV = 1;
  base.FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LightHinting;
  ImFont* font = io.Fonts->AddFontFromFileTTF(path.c_str(), kBody, &base);
  if (!font) return nullptr;
  if (!icon_path.empty()) {
    ImFontConfig merge;
    merge.MergeMode = true;
    merge.OversampleH = 2;
    merge.OversampleV = 2;
    merge.PixelSnapH = false;
    merge.FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LightHinting;
    if (icon_path == kEmbeddedIcons) {
      merge.FontDataOwnedByAtlas = false;
      io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(kIconFont), int(sizeof kIconFont), kBody, &merge);
    } else {
      io.Fonts->AddFontFromFileTTF(icon_path.c_str(), kBody, &merge);
    }
  }
  for (const auto& fallback : g_fallbacks)
    merge_font(font, fallback.file, fallback.index,
               ImGuiFreeTypeLoaderFlags_LightHinting | ImGuiFreeTypeLoaderFlags_LoadColor);
  return font;
}
}  // namespace

// --- color --------------------------------------------------------------------
namespace color {
ImVec4 v(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
ImU32 alpha(ImU32 c, float a) {
  ImVec4 f = v(c);
  f.w *= std::clamp(a, 0.f, 1.f);
  return ImGui::ColorConvertFloat4ToU32(f);
}
ImU32 mix(ImU32 a, ImU32 b, float t) {
  ImVec4 x = v(a), y = v(b);
  t = std::clamp(t, 0.f, 1.f);
  return ImGui::ColorConvertFloat4ToU32(
      {x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t});
}
}  // namespace color

// --- fonts ----------------------------------------------------------------------
Fonts& fonts() { return g_fonts; }

void load_fonts() {
  auto& io = ImGui::GetIO();
#ifdef _WIN32
  std::string dir = kFontDir;
  std::string icons = first_existing({"C:/Windows/Fonts/SegoeIcons.ttf", "C:/Windows/Fonts/segmdl2.ttf"});
  std::string regular = first_existing({"C:/Windows/Fonts/segoeui.ttf"});
  std::string semilight = first_existing({"C:/Windows/Fonts/segoeuisl.ttf", "C:/Windows/Fonts/segoeui.ttf"});
  std::string semibold = first_existing({"C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/segoeuib.ttf"});
  std::string bold = first_existing({"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/seguisb.ttf"});
  std::string italic = first_existing({"C:/Windows/Fonts/segoeuii.ttf"});
#else
  // fontconfig's choice: Inter, then Noto Sans, then the desktop's sans-serif.
  std::string icons = kEmbeddedIcons;
  std::string regular = system_fonts::fontconfig_file("Inter,Noto Sans,sans-serif:style=Regular");
  std::string semilight = regular;
  std::string semibold = system_fonts::fontconfig_file("Inter,Noto Sans,sans-serif:weight=semibold");
  std::string bold = semibold;
  std::string italic = system_fonts::fontconfig_file("Inter,Noto Sans,sans-serif:slant=italic");
  // No fontconfig or fonts: the release's bundled DejaVu Sans (the JRE's fonts).
  if (regular.empty()) {
    std::error_code ec;
    auto fonts = paths::executable().parent_path() / "java/jdk/lib/fonts";
    if (fs::exists(fonts / "DejaVuSans.ttf", ec)) {
      regular = semilight = italic = (fonts / "DejaVuSans.ttf").string();
      semibold = bold = fs::exists(fonts / "DejaVuSans-Bold.ttf", ec)
          ? (fonts / "DejaVuSans-Bold.ttf").string() : regular;
    }
  }
#endif
  // Symbols and color emoji only when such a font is installed.
  for (const auto* query : {&system_fonts::scripts::symbols, &system_fonts::scripts::emoji})
    if (auto face = system_fonts::find(*query)) g_fallbacks.push_back(*face);
  if (icons.empty()) icons = kEmbeddedIcons;
  g_fonts.regular = add_font(regular, icons);
  if (!g_fonts.regular) {
    g_fonts.regular = io.Fonts->AddFontDefault();
    icons.clear();
  }
  g_fonts.semilight = add_font(semilight, icons);
  g_fonts.semibold = add_font(semibold, icons);
  g_fonts.bold = add_font(bold, icons);
  g_fonts.italic = add_font(italic, icons);
  if (!g_fonts.semilight) g_fonts.semilight = g_fonts.regular;
  if (!g_fonts.semibold) g_fonts.semibold = g_fonts.regular;
  if (!g_fonts.bold) g_fonts.bold = g_fonts.semibold;
  if (!g_fonts.italic) g_fonts.italic = g_fonts.regular;
  g_fonts.icons = !icons.empty();
  g_fonts.mono = g_fonts.regular;
#if defined(__linux__) && !defined(__ANDROID__)
  if (auto* mono = add_font(system_fonts::fontconfig_file("monospace"), {})) g_fonts.mono = mono;
#endif
  io.FontDefault = g_fonts.regular;
}

// Han, kana and hangul come from system fonts merged into every UI font after
// its own glyphs (the base fonts cover Latin, Greek and Cyrillic). They are
// merged whatever the UI language: Meta account names and store titles come in
// their owner's script. The language's own CJK font goes first, so Han
// characters take its forms; a later switch to another CJK language keeps the
// first order. The files are mapped, not read: glyphs rasterize on demand.
void load_script_fonts(std::string_view language) {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  std::vector<ImFont*> targets;
  for (ImFont* font : {g_fonts.regular, g_fonts.semilight, g_fonts.semibold, g_fonts.bold, g_fonts.italic, g_fonts.mono})
    if (font && std::ranges::find(targets, font) == targets.end()) targets.push_back(font);
  std::vector<system_fonts::Face> merged;
  for (const auto* query : script_font_queries(language)) {
    auto face = system_fonts::find(*query);
    if (!face || std::ranges::find(merged, *face) != merged.end()) continue;
    merged.push_back(*face);
    for (ImFont* font : targets) merge_font(font, face->file, face->index, ImGuiFreeTypeLoaderFlags_LightHinting);
  }
}


const char* icon(char32_t code_point) {
  static std::unordered_map<char32_t, std::string> cache;
  if (!g_fonts.icons || !code_point) return "";
  auto [it, inserted] = cache.try_emplace(code_point);
  if (inserted) it->second = encode(code_point);
  return it->second.c_str();
}

// --- scale & motion ----------------------------------------------------------
void set_scale(float value) { g_scale = value; }
float scale() { return g_scale; }

double wall_time() {
  static const auto t0 = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

void begin_motion_frame() {
  g_animating = false;
  g_wheel_consumed = false;
  g_tip_req.active = false;
}
void request_motion() { g_animating = true; }
bool is_animating() { return g_animating; }

float anim(ImGuiID id, float target, float speed) {
  int frame = ImGui::GetFrameCount();
  auto [it, inserted] = g_anim.try_emplace(id, AnimState{target, frame});
  if (!inserted && it->second.frame != frame) {
    float dt = std::clamp(ImGui::GetIO().DeltaTime, 1.f / 1000.f, 1.f / 20.f);
    float k = 1 - std::exp(-speed * dt);
    it->second.value += (target - it->second.value) * k;
    if (std::abs(target - it->second.value) < 0.0005f) {
      it->second.value = target;
    } else {
      g_animating = true;
    }
    it->second.frame = frame;
  } else if (std::abs(target - it->second.value) >= 0.0005f) {
    g_animating = true;
  }
  return it->second.value;
}
float anim(const char* key, float target, float speed) { return anim(ImGui::GetID(key), target, speed); }

float spring(ImGuiID id, float target, float response) {
  int frame = ImGui::GetFrameCount();
  auto [it, inserted] = g_spring.try_emplace(id, SpringState{target, 0.f, frame});
  const float val_eps = std::max(0.0005f, std::abs(target) * 1e-4f);
  const float vel_eps = std::max(0.005f, std::abs(target) * 1e-3f);
  if (!inserted && it->second.frame != frame) {
    float dt = std::clamp(ImGui::GetIO().DeltaTime, 1.f / 1000.f, 1.f / 20.f);
    step_critically_damped(it->second.value, it->second.velocity, target, response, dt);
    if (std::abs(target - it->second.value) < val_eps && std::abs(it->second.velocity) < vel_eps) {
      it->second.value = target;
      it->second.velocity = 0.f;
    } else {
      g_animating = true;
    }
    it->second.frame = frame;
  } else if (std::abs(target - it->second.value) >= val_eps || std::abs(it->second.velocity) >= vel_eps) {
    g_animating = true;
  }
  return it->second.value;
}
float spring(const char* key, float target, float response) { return spring(ImGui::GetID(key), target, response); }
float ease_out(float t) {
  t = std::clamp(t, 0.f, 1.f);
  return 1.f - std::pow(1.f - t, 3.5f);
}

// --- smooth scrolling --------------------------------------------------------
void begin_input_frame() {
  g_wheel_y = 0;
  g_wheel_precision = false;
}

void feed_wheel(float delta_y, float /*delta_x*/, bool precision) {
  g_wheel_y += delta_y;
  const double now = wall_time();
  if (precision) {
    g_wheel_precision = true;
    g_last_precision_time = now;
  } else if (now - g_last_precision_time < 0.25) {
    // Keep high-resolution touchpad swipes in precision mode even if a single
    // fast frame happens to land on an integer multiple of WHEEL_DELTA.
    g_wheel_precision = true;
  }
}

void smooth_scroll() {
  ImGuiWindow* win = ImGui::GetCurrentWindow();
  if (!win) return;
  const int frame = ImGui::GetFrameCount();
  const float max_y = win->ScrollMax.y;
  const float cur_y = win->Scroll.y;
  auto& st = g_scroll[win->ID];

  const bool dragging_bar = ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(win, ImGuiAxis_Y);
  const bool pending_programmatic = win->ScrollTarget.y < FLT_MAX;
  const float clamped_last = std::clamp(st.last_applied, 0.f, max_y);
  const bool external_jump =
      !st.initialized || (frame - st.last_frame > 2) || dragging_bar || std::abs(cur_y - clamped_last) > 1.5f;

  if (external_jump || pending_programmatic) {
    st.pos = st.target = cur_y;
    st.velocity = 0.f;
    st.active = false;
    st.initialized = true;
  }

  st.target = std::clamp(st.target, 0.f, max_y);
  if (st.pos > max_y) {
    st.pos = max_y;
    if (st.velocity > 0.f) st.velocity = 0.f;
  }

  if (!g_wheel_consumed && g_wheel_y != 0.f && max_y > 0.5f && wheel_target_window() == win) {
    g_wheel_consumed = true;
    const double now = wall_time();
    const float base_step = native_wheel_pixels(win->InnerRect.GetHeight());
    const float dir = g_wheel_y > 0.f ? -1.f : 1.f;
    if (g_wheel_precision) {
      // Precision touchpad / high-res wheel: track 1:1 with ultra-short bridge
      // smoothing to prevent 60Hz input judder on 120/144/240Hz displays.
      const float delta = -g_wheel_y * base_step;
      if ((delta < 0.f && st.target > st.pos) || (delta > 0.f && st.target < st.pos)) {
        st.target = st.pos;
        st.velocity *= 0.1f;
      }
      st.target = std::clamp(st.target + delta, 0.f, max_y);
      st.precision_mode = true;
      st.active = true;
    } else {
      // Discrete detented wheel: honor OS lines-per-notch with subtle
      // rapid-flick acceleration and instant direction reversal.
      if (dir == st.last_wheel_dir && (now - st.last_wheel_time) < 0.14)
        st.boost = std::min(1.65f, st.boost + 0.18f);
      else if (dir != st.last_wheel_dir || (now - st.last_wheel_time) > 0.22)
        st.boost = 1.f;
      st.last_wheel_time = now;
      st.last_wheel_dir = dir;

      const float delta = -g_wheel_y * base_step * st.boost;
      if ((delta < 0.f && st.target > st.pos) || (delta > 0.f && st.target < st.pos)) {
        st.target = st.pos;
        st.velocity *= 0.15f;
      }
      st.target = std::clamp(st.target + delta, 0.f, max_y);
      st.precision_mode = false;
      st.active = true;
    }
  }

  if (st.active && !pending_programmatic) {
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 1.f / 1000.f, 1.f / 20.f);
    // Critically damped spring: ~35ms response for precision touchpads (glued to finger),
    // ~115ms response for detented mice (silky, crisp native Windows/Chrome glide).
    const float response = st.precision_mode ? 0.032f : 0.115f;
    step_critically_damped(st.pos, st.velocity, st.target, response, dt);
    if (st.pos < 0.f) {
      st.pos = 0.f;
      st.velocity = 0.f;
    } else if (st.pos > max_y) {
      st.pos = max_y;
      st.velocity = 0.f;
    }
    if (std::abs(st.target - st.pos) < 0.15f && std::abs(st.velocity) < 1.5f) {
      st.pos = st.target;
      st.velocity = 0.f;
      st.active = false;
    } else {
      g_animating = true;
    }
    ImGui::SetScrollY(st.pos);
    st.last_applied = st.pos;
  } else {
    st.last_applied = cur_y;
  }
  st.last_frame = frame;
}

// --- touch scrolling ---------------------------------------------------------
namespace {
// The device's own numbers for a finger where it gives them, else AOSP's at the UI's scale.
TouchTuning touch_tuning() {
#ifdef __ANDROID__
  static const std::optional<android::TouchConfig> device = android::touch_config();
  if (device && device->slop > 0 && device->density > 0)
    return {device->slop, device->min_fling, device->max_fling, device->friction, device->density};
#endif
  return aosp_touch_defaults(scale());
}

TouchScroll g_touch;
}  // namespace

void feed_touch(TouchPhase phase, std::uint64_t finger, float x, float y, std::uint64_t t_ns) {
  g_touch.feed(phase, finger, x, y, double(t_ns) * 1e-9, touch_tuning());
  request_motion();
}

bool touch_scrolling() { return g_touch.scrolling(); }

void claim_touch() { g_touch.claim(); }

void touch_scroll() {
  if (g_touch.frame(wall_time())) request_motion();
}

void apply_style() {
  ImGuiStyle& st = ImGui::GetStyle();
  st = ImGuiStyle{};
  ImGui::StyleColorsDark(&st);
  st.WindowPadding = {28, 24};
  st.FramePadding = {14, 9};
  st.ItemSpacing = {10, 10};
  st.ItemInnerSpacing = {8, 6};
  st.CellPadding = {0, 0};
  st.IndentSpacing = 18;
  st.ScrollbarSize = 7;
  st.GrabMinSize = 28;
  st.WindowRounding = 0;
  st.ChildRounding = 12;
  st.FrameRounding = 10;
  st.PopupRounding = 12;
  st.ScrollbarRounding = 7;
  st.GrabRounding = 6;
  st.TabRounding = 8;
  st.WindowBorderSize = 0;
  st.ChildBorderSize = 0;
  st.PopupBorderSize = 1;
  st.FrameBorderSize = 0;
  st.SeparatorTextBorderSize = 1;
  st.DisabledAlpha = 0.42f;
  st.SelectableTextAlign = {0, 0.5f};
  ImVec4* c = st.Colors;
  using color::v;
  c[ImGuiCol_Text] = v(color::text);
  c[ImGuiCol_TextDisabled] = v(color::text3);
  c[ImGuiCol_WindowBg] = v(color::bg);
  c[ImGuiCol_ChildBg] = v(IM_COL32(0, 0, 0, 0));
  c[ImGuiCol_PopupBg] = v(color::surface_hi);
  c[ImGuiCol_Border] = v(color::stroke);
  c[ImGuiCol_BorderShadow] = v(IM_COL32(0, 0, 0, 0));
  c[ImGuiCol_FrameBg] = v(color::surface);
  c[ImGuiCol_FrameBgHovered] = v(color::surface_hi);
  c[ImGuiCol_FrameBgActive] = v(color::surface_hi);
  c[ImGuiCol_TitleBg] = v(color::bg);
  c[ImGuiCol_TitleBgActive] = v(color::bg);
  c[ImGuiCol_ScrollbarBg] = v(IM_COL32(0, 0, 0, 0));
  c[ImGuiCol_ScrollbarGrab] = v(IM_COL32(255, 255, 255, 24));
  c[ImGuiCol_ScrollbarGrabHovered] = v(IM_COL32(255, 255, 255, 62));
  c[ImGuiCol_ScrollbarGrabActive] = v(IM_COL32(255, 255, 255, 92));
  c[ImGuiCol_CheckMark] = v(color::accent_text);
  c[ImGuiCol_SliderGrab] = v(color::accent);
  c[ImGuiCol_SliderGrabActive] = v(color::accent_hi);
  c[ImGuiCol_Button] = v(color::surface_hi);
  c[ImGuiCol_ButtonHovered] = v(color::surface_top);
  c[ImGuiCol_ButtonActive] = v(color::surface_top);
  c[ImGuiCol_Header] = v(color::surface_top);
  c[ImGuiCol_HeaderHovered] = v(color::surface_top);
  c[ImGuiCol_HeaderActive] = v(color::surface_top);
  c[ImGuiCol_Separator] = v(color::stroke);
  c[ImGuiCol_SeparatorHovered] = v(color::stroke_hi);
  c[ImGuiCol_SeparatorActive] = v(color::accent);
  c[ImGuiCol_ResizeGrip] = v(IM_COL32(0, 0, 0, 0));
  c[ImGuiCol_TextSelectedBg] = v(color::alpha(color::accent, 0.45f));
  c[ImGuiCol_NavCursor] = v(color::selected);
  c[ImGuiCol_ModalWindowDimBg] = v(IM_COL32(10, 11, 13, 205));
  c[ImGuiCol_PlotHistogram] = v(color::accent);
  // Lines are drawn as geometry: the baked line textures need linear
  // sampling, and the atlas is sampled nearest (see begin_frame).
  st.AntiAliasedLinesUseTex = false;
  // Circles and rounded corners within a tenth of a pixel of round (ImGui's
  // default allows 0.3, which shows facets on rings and large pills).
  st.CircleTessellationMaxError = 0.1f;
  st.ScaleAllSizes(g_scale);
  st.FontScaleDpi = g_scale;
}

// --- drawing ---------------------------------------------------------------------
// Keep ImGui's bilinear sampler active for the oversampled FreeType atlas so
// 2x oversampled glyphs and icons downsample cleanly at any HiDPI scale
// (100%, 125%, 150%, 175%, 200%) without dropping pixels or clipping strokes.
namespace {
float font_px(float size) { return std::max(1.f, std::round(s(size))); }
}  // namespace

void begin_frame(bool /*crisp_glyphs*/) {}

void draw_image(ImDrawList* dl, ImTextureID texture, ImVec2 a, ImVec2 b, ImVec2 uv0, ImVec2 uv1, ImU32 col,
                float rounding, ImDrawFlags corners) {
  if (rounding > 0)
    dl->AddImageRounded(texture, a, b, uv0, uv1, col, rounding, corners);
  else
    dl->AddImage(texture, a, b, uv0, uv1, col);
}

void draw_text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, std::string_view text,
               float wrap_width) {
  dl->AddText(font, font_px(size), {pos.x, std::round(pos.y)}, col, text.data(), text.data() + text.size(), wrap_width);
}

ImVec2 measure(ImFont* font, float size, std::string_view text, float wrap_width) {
  // An empty view may have no data, and ImGui reads a null begin as a C string.
  if (text.empty()) text = "";
  return font->CalcTextSizeA(font_px(size), FLT_MAX, wrap_width, text.data(), text.data() + text.size());
}

std::string ellipsize(ImFont* font, float size, std::string_view text, float max_width) {
  if (measure(font, size, text).x <= max_width) return std::string(text);
  const std::string_view dots = "\xE2\x80\xA6";
  float dots_w = measure(font, size, dots).x;
  size_t lo = 0, hi = text.size();
  while (lo < hi) {
    size_t mid = (lo + hi + 1) / 2;
    while (mid < text.size() && (static_cast<unsigned char>(text[mid]) & 0xC0) == 0x80) ++mid;
    if (measure(font, size, text.substr(0, mid)).x + dots_w <= max_width) {
      lo = mid;
    } else {
      hi = mid - 1;
      while (hi > 0 && hi < text.size() && (static_cast<unsigned char>(text[hi]) & 0xC0) == 0x80) --hi;
    }
  }
  std::string out(text.substr(0, lo));
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out + std::string(dots);
}

void soft_shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float spread, float strength) {
  constexpr int kLayers = 8;
  for (int i = kLayers; i >= 1; --i) {
    float t = float(i) / kLayers;
    float grow = spread * t;
    int alpha = int(255 * strength * (1 - t) * (1 - t) * 0.5f);
    if (alpha <= 0) continue;
    dl->AddRectFilled({a.x - grow, a.y - grow * 0.5f}, {b.x + grow, b.y + grow * 1.5f}, IM_COL32(0, 0, 0, alpha),
                      rounding + grow);
  }
}

void vertical_fade(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 top, ImU32 bottom) {
  dl->AddRectFilledMultiColor(a, b, top, top, bottom, bottom);
}

void scroll_edge_fade(ImDrawList* dl, ImVec2 top_left, float width, float scroll_y, ImU32 bg_col) {
  const float alpha = std::clamp(scroll_y / s(20), 0.f, 1.f);
  if (alpha <= 0.01f) return;
  const float h = s(20);
  vertical_fade(dl, top_left, {top_left.x + width, top_left.y + h}, color::alpha(bg_col, 0.94f * alpha),
                color::alpha(bg_col, 0.f));
  hline(dl, top_left.x, top_left.x + width, top_left.y, color::alpha(color::stroke, alpha));
}

void draw_sidebar_icon(ImDrawList* dl, ImVec2 center, float size, bool collapsed, ImU32 col) {
  const float w = std::round(s(size));
  const float h = std::round(s(size * 0.80f));
  const float t = std::max(1.f, std::round(s(1.35f)));
  const ImVec2 a{std::round(center.x - w * 0.5f), std::round(center.y - h * 0.5f)};
  const ImVec2 b{a.x + w, a.y + h};
  const float r = s(3.f);
  const float split_x = std::round(a.x + w * 0.34f);
  if (!collapsed) {
    // Subtly fill the left pane when expanded so the icon immediately conveys open state.
    dl->AddRectFilled({a.x + t, a.y + t}, {split_x, b.y - t}, color::alpha(col, 0.22f), std::max(0.f, r - t),
                      ImDrawFlags_RoundCornersLeft);
  }
  dl->AddRect(a, b, col, r, 0, t);
  dl->AddRectFilled({split_x, a.y + t * 0.5f}, {split_x + t, b.y - t * 0.5f}, col);
}

void status_dot(ImDrawList* dl, ImVec2 center, float radius, ImU32 col) {
  dl->AddCircleFilled(center, s(radius), col, 0);
}

namespace {
bool g_on_card = false;
ImU32 field_bg(float t) {
  return g_on_card ? color::mix(color::surface_hi, color::surface_top, t) : color::mix(color::surface, color::surface_hi, t);
}
}  // namespace
void set_on_card(bool on_card) { g_on_card = on_card; }

void hline(ImDrawList* dl, float x0, float x1, float y, ImU32 col) {
  y = std::round(y);
  dl->AddRectFilled({x0, y}, {x1, y + std::max(1.f, std::round(s(1)))}, col);
}

void vline(ImDrawList* dl, float x, float y0, float y1, ImU32 col) {
  x = std::round(x);
  dl->AddRectFilled({x, y0}, {x + std::max(1.f, std::round(s(1))), y1}, col);
}

namespace {
// Ink bounds of a glyph relative to its text origin, in pixels.
bool ink(ImFont* font, float size, ImWchar cp, ImVec4* out) {
  const float px = font_px(size);
  ImFontBaked* baked = font->GetFontBaked(px);
  const ImFontGlyph* g = baked ? baked->FindGlyphNoFallback(cp) : nullptr;
  if (!g || !g->Visible) return false;
  float k = px / baked->Size;
  *out = {g->X0 * k, g->Y0 * k, g->X1 * k, g->Y1 * k};
  return true;
}

// The glyph's drawn pixels, which can sit off-center in the box ink() gives
// (the rasterizer's bitmap keeps empty rows and columns). Read from the font
// atlas; falls back to ink() when the atlas has no CPU copy.
bool painted_ink(ImFont* font, float size, ImWchar cp, ImVec4* out) {
  if (!ink(font, size, cp, out)) return false;
  ImFontBaked* baked = font->GetFontBaked(font_px(size));
  const ImFontGlyph* g = baked->FindGlyphNoFallback(cp);
  ImFontAtlas* atlas = font->OwnerAtlas;
  ImTextureData* tex = atlas ? atlas->TexData : nullptr;
  ImFontAtlasRect r;
  if (!tex || !tex->Pixels || g->PackId < 0 || !atlas->GetCustomRect(g->PackId, &r) || !r.w || !r.h) return true;
  // text_y runs for nearly every label each frame; scan each glyph once per
  // atlas texture.
  using Key = std::tuple<const ImFont*, float, ImWchar, int>;
  static std::map<Key, ImVec4> painted;
  const Key key{font, font_px(size), cp, tex->UniqueID};
  if (auto it = painted.find(key); it != painted.end()) {
    *out = it->second;
    return true;
  }
  const int alpha = tex->Format == ImTextureFormat_Alpha8 ? 0 : 3;
  int x0 = r.w, y0 = r.h, x1 = -1, y1 = -1;
  for (int y = 0; y < r.h; ++y)
    for (int x = 0; x < r.w; ++x)
      if (static_cast<const unsigned char*>(tex->GetPixelsAt(r.x + x, r.y + y))[alpha] >= 64) {
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
      }
  if (x1 >= 0) {
    const float sx = (out->z - out->x) / r.w, sy = (out->w - out->y) / r.h;
    *out = {out->x + x0 * sx, out->y + y0 * sy, out->x + (x1 + 1) * sx, out->y + (y1 + 1) * sy};
  }
  painted.emplace(key, *out);
  return true;
}
}  // namespace

ImVec2 ink_span(ImFont* font, float size, std::string_view text) {
  const ImVec2 box = measure(font, size, text);
  if (text.empty()) return {0, 0};
  const char *at = text.data(), *end = at + text.size(), *last_at = at;
  unsigned int first = 0, last = 0;
  at += ImTextCharFromUtf8(&first, at, end);
  last = first;
  while (at < end) {
    last_at = at;
    at += ImTextCharFromUtf8(&last, at, end);
  }
  ImVec4 a, b;
  if (!painted_ink(font, size, ImWchar(first), &a) || !painted_ink(font, size, ImWchar(last), &b)) return {0, box.x};
  const float before_last = measure(font, size, std::string_view(text.data(), size_t(last_at - text.data()))).x;
  return {a.x, before_last + b.z};
}

float caps_y(ImFont* font, float size, float top, float height) {
  ImVec4 h;
  if (!painted_ink(font, size, 'E', &h)) return text_y(font, size, top, height);
  return top + (height - (h.w - h.y)) * 0.5f - h.y;
}

float text_y(ImFont* font, float size, float top, float height) {
  // Center the cap height (the "H"), not the line box: Segoe UI's box has
  // more room above the caps than below the baseline, so box centering sits
  // text visibly low next to icons and inside pills. The glyph's bitmap box
  // keeps empty rows that differ by size, so measure the painted pixels.
  ImVec4 h;
  if (!painted_ink(font, size, 'H', &h)) return std::round(top + (height - s(size)) * 0.5f);
  // An odd leftover pixel goes below: text a hair high reads as centred.
  return std::ceil(top + (height - (h.w - h.y)) * 0.5f - h.y - 0.5f);
}

float baseline(ImFont* font, float size, float top) {
  ImVec4 h;
  if (!painted_ink(font, size, 'H', &h)) return std::round(top) + s(size);
  return std::round(top) + h.w;
}

float cap_center(ImFont* font, float size, float top) {
  ImVec4 h;
  if (!painted_ink(font, size, 'H', &h)) return std::round(top) + s(size) * 0.5f;
  return std::round(top) + (h.y + h.w) * 0.5f;
}

void draw_glyph(ImDrawList* dl, char32_t glyph, float size, ImVec2 center, ImU32 col) {
  const char* g = icon(glyph);
  if (!*g) return;
  // Icons are centered on their ink, which the icon font does not center in
  // its line box.
  ImVec4 k;
  ImVec2 pos;
  if (painted_ink(g_fonts.regular, size, ImWchar(glyph), &k)) {
    // A half-pixel tie goes up and left: std::round would put the ink a
    // pixel right of and below the center of the circle or pill around it.
    pos = {std::ceil(center.x - (k.x + k.z) * 0.5f - 0.5f), std::ceil(center.y - (k.y + k.w) * 0.5f - 0.5f)};
  } else {
    ImVec2 gs = measure(g_fonts.regular, size, g);
    pos = {std::round(center.x - gs.x * 0.5f), std::round(center.y - gs.y * 0.5f)};
  }
  draw_text(dl, g_fonts.regular, size, pos, col, g);
}

// --- controls ----------------------------------------------------------------------
namespace {
// Shared hover/press bookkeeping for custom-drawn widgets.
struct Interaction {
  bool clicked, hovered, held;
  float hover;
  float press;
};
Interaction interact(const char* id, ImVec2 size, bool enabled = true, ImGuiButtonFlags flags = 0) {
  ImGui::BeginDisabled(!enabled);
  bool clicked = ImGui::InvisibleButton(id, size, flags);
  ImGui::EndDisabled();
  bool hovered = enabled && ImGui::IsItemHovered();
  bool held = enabled && ImGui::IsItemActive();
  if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  const ImGuiID item_id = ImGui::GetItemID();
  float t = anim(item_id, hovered ? 1.f : 0.f, 22);
  float p = anim(item_id ^ 0x5A3C9E1Du, held ? 1.f : 0.f, 34);
  return {clicked && enabled, hovered, held, t, p};
}
std::string_view visible_label(const char* id_label) {
  std::string_view full(id_label);
  return full.substr(0, full.find("##"));
}
}  // namespace

void text(ImFont* font, float size, ImU32 col, std::string_view value, bool wrap) {
  ImGui::PushFont(font, size);
  ImGui::PushStyleColor(ImGuiCol_Text, col);
  if (wrap) {
    bool outer = ImGui::GetCurrentWindow()->DC.TextWrapPos >= 0;
    if (!outer) ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
    if (!outer) ImGui::PopTextWrapPos();
  } else {
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
  }
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

void heading(std::string_view value) { text(g_fonts.semibold, kHeading, color::text, value, false); }

void gap(float px) { ImGui::Dummy({0, s(px)}); }

float button_width(std::string_view label, char32_t glyph) {
  const char* g = icon(glyph);
  float w = measure(g_fonts.semibold, kBody, label).x;
  if (*g) w += measure(g_fonts.regular, kBody, g).x + (label.empty() ? 0 : s(8));
  return w + s(label.empty() ? 22 : 40);
}

bool button(const char* id_label, char32_t glyph, Tone tone, ImVec2 size, bool enabled, ImTextureID image) {
  std::string_view shown = visible_label(id_label);
  ImFont* font = g_fonts.semibold;
  const char* glyph_text = image ? "" : icon(glyph);
  ImVec2 text_size = measure(font, kBody, shown);
  ImVec2 glyph_size = image ? ImVec2{s(16), s(16)} : *glyph_text ? measure(g_fonts.regular, kBody, glyph_text) : ImVec2{0, 0};
  float spacing = ((image || *glyph_text) && !shown.empty()) ? s(8) : 0;
  float content = text_size.x + glyph_size.x + spacing;
  if (size.x <= 0) size.x = button_width(shown, glyph);
  if (size.y <= 0) size.y = s(40);
  ImGui::PushID(id_label);
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##button", size, enabled);
  float t = in.hover;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  // Subtle tactile press compression without disturbing surrounding layout.
  const float inset = s(0.9f) * in.press;
  ImVec2 dp{p.x + inset, p.y + inset * 0.7f};
  ImVec2 dq{p.x + size.x - inset, p.y + size.y - inset * 0.7f};
  float r = (dq.y - dp.y) * 0.5f;
  ImU32 bg = 0, fg = color::text;
  switch (tone) {
    case Tone::primary:
      bg = color::mix(color::mix(color::accent, color::accent_hi, t), color::accent_lo, in.press);
      fg = color::on_accent;
      break;
    case Tone::secondary:
      bg = color::mix(color::mix(color::surface_hi, color::surface_top, t), color::surface, in.press * 0.25f);
      break;
    case Tone::ghost:
      bg = color::alpha(color::surface_hi, std::max(in.press, t));
      fg = color::mix(color::text2, color::text, std::max(t, in.press));
      break;
    case Tone::danger:
      bg = color::mix(color::mix(color::danger, IM_COL32(255, 255, 255, 255), 0.08f * t),
                      color::mix(color::danger, IM_COL32(0, 0, 0, 255), 0.15f), in.press);
      fg = IM_COL32_WHITE;
      break;
    case Tone::light:
      bg = color::mix(color::mix(color::selected, IM_COL32_WHITE, t), IM_COL32(200, 203, 209, 255), in.press);
      fg = color::on_selected;
      break;
  }
  if (!enabled) {
    bg = color::alpha(bg, 0.4f);
    fg = color::alpha(fg, 0.45f);
  }
  dl->AddRectFilled(dp, dq, bg, r);
  float x = std::round(p.x + (size.x - content) * 0.5f);
  if (image) {
    float h = std::round(glyph_size.y * 0.5f), cy = std::round(p.y + size.y * 0.5f);
    draw_image(dl, image, {x, cy - h}, {x + glyph_size.x, cy + h}, {0, 0}, {1, 1}, fg);
    x += glyph_size.x + spacing;
  } else if (*glyph_text) {
    draw_glyph(dl, glyph, kBody, {x + glyph_size.x * 0.5f, p.y + size.y * 0.5f}, fg);
    x += glyph_size.x + spacing;
  }
  draw_text(dl, font, kBody, {x, text_y(font, kBody, p.y, size.y)}, fg, shown);
  ImGui::PopID();
  return in.clicked;
}

bool icon_button(const char* id, char32_t glyph, const char* tip, float size, bool enabled, bool filled) {
  ImGui::PushID(id);
  ImVec2 dim{s(size), s(size)};
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##icon", dim, enabled);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 c{p.x + dim.x * 0.5f, p.y + dim.y * 0.5f};
  float rest = filled ? 1.f : 0.f;
  float radius = dim.x * 0.5f - s(0.9f) * in.press;
  ImU32 bg = color::alpha(filled ? color::mix(color::surface_hi, color::surface_top, in.hover) : color::surface_hi,
                          std::max(rest, std::max(in.press, in.hover)));
  dl->AddCircleFilled(c, radius, bg, 0);
  ImU32 fg = enabled ? color::mix(color::text2, color::text, std::max(in.hover, rest * 0.6f))
                     : color::alpha(color::text3, 0.6f);
  if (*icon(glyph))
    draw_glyph(dl, glyph, size >= 40 ? kBody + 1 : kBody, c, fg);
  else
    draw_text(dl, g_fonts.semibold, kBody, {std::round(c.x - s(6)), text_y(g_fonts.semibold, kBody, p.y, dim.y)}, fg,
              "...");
  if (in.hovered && tip && *tip) tooltip(tip);
  ImGui::PopID();
  return in.clicked;
}

bool filter_chip(const char* id_label, bool selected) {
  std::string_view shown = visible_label(id_label);
  ImFont* font = g_fonts.semibold;
  // "Label  12": the count is drawn on its own, a tight gap after the label and
  // in a quieter tone, so it reads as part of the label instead of trailing it.
  std::string_view label = shown, count;
  if (const auto split = shown.rfind("  "); split != std::string_view::npos) {
    label = shown.substr(0, split);
    count = shown.substr(split + 2);
  }
  const float count_gap = count.empty() ? 0.f : std::round(s(6));
  const float label_w = measure(font, kSmall + 1, label).x;
  const float count_w = count.empty() ? 0.f : measure(font, kSmall + 1, count).x;
  ImVec2 size{std::round(label_w + count_gap + count_w + s(32)), s(38)};  // the search field's height
  ImGui::PushID(id_label);
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##chip", size);
  float sel = anim(ImGui::GetID("sel"), selected ? 1.f : 0.f, 22);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float inset = s(0.75f) * in.press;
  ImVec2 dp{p.x + inset, p.y + inset * 0.7f}, dq{p.x + size.x - inset, p.y + size.y - inset * 0.7f};
  const float r = (dq.y - dp.y) * 0.5f;
  ImU32 rest = color::mix(color::surface, color::surface_hi, in.hover);
  dl->AddRectFilled(dp, dq, color::mix(rest, color::selected, sel), r);
  ImU32 fg = color::mix(color::text, color::on_selected, sel);
  const float ty = text_y(font, kSmall + 1, p.y, size.y);
  const float tx = std::round(p.x + (size.x - (label_w + count_gap + count_w)) * 0.5f);
  draw_text(dl, font, kSmall + 1, {tx, ty}, fg, label);
  if (!count.empty())
    draw_text(dl, font, kSmall + 1, {std::round(tx + label_w + count_gap), ty},
              color::mix(color::mix(color::text2, color::text, 0.35f), color::mix(color::on_selected, color::text3, 0.4f), sel),
              count);
  ImGui::PopID();
  return in.clicked;
}

float badge_width(std::string_view value, char32_t glyph) {
  const char* g = icon(glyph);
  float w = measure(g_fonts.semibold, kLabel, value).x + s(18);
  if (*g) w += measure(g_fonts.regular, kLabel, g).x + s(5);
  return w;
}

void badge(std::string_view value, ImU32 fg, ImU32 bg, char32_t glyph) {
  const char* g = icon(glyph);
  ImVec2 size{badge_width(value, glyph), s(22)};
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + size.x, p.y + size.y}, bg, s(6));
  float x = p.x + s(9);
  if (*g) {
    ImVec2 gs = measure(g_fonts.regular, kLabel, g);
    draw_glyph(dl, glyph, kLabel, {x + gs.x * 0.5f, p.y + size.y * 0.5f}, fg);
    x += gs.x + s(5);
  }
  draw_text(dl, g_fonts.semibold, kLabel, {std::round(x), text_y(g_fonts.semibold, kLabel, p.y, size.y)}, fg, value);
  ImGui::Dummy(size);
}

void progress_bar(float fraction, ImVec2 size, bool indeterminate, ImU32 fill_col) {
  if (!fill_col) fill_col = color::accent_text;
  ImVec2 p = ImGui::GetCursorScreenPos();
  if (size.x <= 0) size.x = ImGui::GetContentRegionAvail().x;
  ImVec2 q{p.x + size.x, p.y + size.y};
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float r = size.y * 0.5f;
  dl->AddRectFilled(p, q, color::surface_top, r);
  if (indeterminate) {
    request_motion();
    float raw = std::fmod(float(wall_time()) * 0.72f, 1.f);
    // Smooth ease-in-out sweep across the bar instead of a constant-speed jump.
    float t = 0.5f - 0.5f * std::cos(raw * IM_PI);
    float w = size.x * (0.22f + 0.12f * std::sin(raw * IM_PI));
    float x0 = p.x - w + (size.x + w) * t;
    dl->PushClipRect(p, q, true);
    dl->AddRectFilled({x0, p.y}, {x0 + w, q.y}, fill_col, r);
    dl->PopClipRect();
  } else {
    fraction = std::clamp(fraction, 0.f, 1.f);
    float fill = std::max(size.y, size.x * fraction);
    if (fraction > 0) dl->AddRectFilled(p, {p.x + fill, q.y}, fill_col, r);
  }
  ImGui::Dummy(size);
}

bool search_field(const char* id, const char* hint, std::string* value, float width) {
  ImGui::PushID(id);
  float height = s(38);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  bool focused = ImGui::GetID("##input") == ImGui::GetActiveID();
  bool hovered = ImGui::IsMouseHoveringRect(p, {p.x + width, p.y + height});
  float t = anim(ImGui::GetID("focus"), focused ? 1.f : 0.f, 18);
  float h = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 18);
  const float r = height * 0.5f;
  dl->AddRectFilled(p, {p.x + width, p.y + height}, field_bg(std::max(t, h * 0.6f)), r);
  if (t > 0.01f)
    dl->AddRect(p, {p.x + width, p.y + height}, color::alpha(color::selected, 0.55f * t), r, 0, s(1.5f));
  float left = s(16);
  if (const char* g = icon(icons::search); *g) {
    draw_glyph(dl, icons::search, kSmall + 1, {p.x + s(24), p.y + height * 0.5f},
               color::mix(color::text2, color::text, t));
    left = s(42);
  }
  bool clear = !value->empty();
  float right = clear ? s(36) : s(16);
  ImGui::SetCursorScreenPos({p.x + left, p.y});
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, color::text3);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, text_y(ImGui::GetFont(), kBody, 0, height)});
  ImGui::SetNextItemWidth(width - left - right);
  bool changed = ImGui::InputTextWithHint("##input", hint, value);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(4);
  if (clear) {
    ImGui::SetCursorScreenPos({p.x + width - s(34), p.y + (height - s(26)) * 0.5f});
    if (icon_button("clear", icons::cancel, nullptr, 26)) {
      value->clear();
      changed = true;
    }
  }
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, height});
  ImGui::PopID();
  return changed;
}

// Keep the destination prominent. Only shorten the display, never the editable
// string, folder picker argument or clipboard contents.
static void path_label(const std::string& path, ImVec2 p, float width, float height) {
  auto* dl = ImGui::GetWindowDrawList();
  const auto parent_width = [](std::string_view v) { return measure(g_fonts.regular, kBody, v).x; };
  const auto [parent, leaf] = path_parts(path, width, parent_width,
                                         [](std::string_view v) { return measure(g_fonts.semibold, kBody, v).x; });
  draw_text(dl, g_fonts.regular, kBody, {p.x, text_y(g_fonts.regular, kBody, p.y, height)}, color::text2, parent);
  draw_text(dl, g_fonts.semibold, kBody, {p.x + parent_width(parent), text_y(g_fonts.semibold, kBody, p.y, height)},
            color::text, leaf);
}

void copy_button(const char* id, const std::string& value, const char* hint, float size) {
  auto* dl = ImGui::GetWindowDrawList();
  const auto at = ImGui::GetCursorScreenPos();
  const auto in = interact(id, {size, size});
  auto* state = ImGui::GetStateStorage();
  const auto key = ImGui::GetID(id);
  if (in.clicked && SDL_SetClipboardText(value.c_str())) state->SetFloat(key, float(wall_time() + 1.6));
  const bool copied = state->GetFloat(key) > wall_time();
  const ImVec2 c{std::floor(at.x + size / 2), std::floor(at.y + size / 2)};
  if (copied) {
    draw_glyph(dl, icons::check, kBody, c, color::positive);
    request_motion();
  } else {
    const auto tint = color::mix(color::text2, color::accent_text, in.hover);
    dl->AddRect({c.x - s(3), c.y - s(3)}, {c.x + s(7), c.y + s(7)}, tint, s(2), s(1));
    const ImVec2 back[] = {{c.x - s(5), c.y + s(3)}, {c.x - s(7), c.y + s(3)},
                           {c.x - s(7), c.y - s(7)}, {c.x + s(3), c.y - s(7)}, {c.x + s(3), c.y - s(5)}};
    dl->AddPolyline(back, 5, tint, s(1));
  }
  if (in.hovered) tooltip(copied ? i18n::tr("Copied") : hint);
}

void path_display(const char* id, const std::string& path, float width) {
  ImGui::PushID(id);
  const auto p = ImGui::GetCursorScreenPos();
  const float h = s(44);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + width, p.y + h}, color::bg, s(10));
  draw_glyph(dl, icons::folder, kBody, {p.x + s(21), p.y + h / 2}, color::accent_text);
  path_label(path, {p.x + s(40), p.y}, width - s(44) - h, h);
  ImGui::Dummy({width - h, h});
  if (ImGui::IsItemHovered()) tooltip(path);
  ImGui::SetCursorScreenPos({p.x + width - h, p.y});
  copy_button("##copy-path", path, i18n::tr("Copy path"), h);
  ImGui::PopID();
}

static FieldResult draw_field(const char* id, const char* hint, std::string* value, float width, int flags,
                              bool* browse) {
  const float height = s(38), pad = s(14), r = s(10);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushID(id);
  const bool focused = ImGui::GetID(id) == ImGui::GetActiveID();
  const bool hovered = ImGui::IsMouseHoveringRect(p, {p.x + width, p.y + height});
  const float t = anim(ImGui::GetID("focus"), focused ? 1.f : 0.f, 18);
  const float h = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 18);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  // The box is drawn here and the input sits inside its padding, so ImGui clips
  // the text there (it clips at its own frame, which has no right inset).
  dl->AddRectFilled(p, {p.x + width, p.y + height}, field_bg(std::max(t, h * 0.6f)), r);
  if (t > 0.01f)
    dl->AddRect(p, {p.x + width, p.y + height}, color::alpha(color::selected, 0.55f * t), r, 0, s(1.5f));
  ImGui::SetCursorScreenPos({p.x + pad, p.y});
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, text_y(ImGui::GetFont(), kBody, 0, height)});
  const float browse_w = browse ? s(44) : 0;
  const float copy_w = browse && !value->empty() ? height : 0;
  const float input_w = width - 2 * pad - browse_w - copy_w;
  const bool preview = copy_w && !focused;
  if (preview) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 0, 0, 0));
  ImGui::SetNextItemWidth(input_w);
  FieldResult r_out;
  r_out.entered = ImGui::InputTextWithHint(id, hint, value, flags) && (flags & ImGuiInputTextFlags_EnterReturnsTrue);
  r_out.committed = ImGui::IsItemDeactivatedAfterEdit();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(preview ? 4 : 3);
  if (preview) {
    path_label(*value, {p.x + pad, p.y}, input_w, height);
    if (ImGui::IsItemHovered()) tooltip(*value);
  }
  if (copy_w) {
    ImGui::SetCursorScreenPos({p.x + width - browse_w - copy_w, p.y});
    copy_button("##copy-path", *value, i18n::tr("Copy path"), copy_w);
  }
  if (browse) {
    const ImVec2 at{p.x + width - browse_w, p.y};
    ImGui::SetCursorScreenPos(at);
    const auto button = interact("##browse", {browse_w, height});
    *browse = button.clicked;
    dl->AddRectFilled(at, {p.x + width, p.y + height},
                      color::alpha(color::stroke_hi, button.hover * 0.6f), r, ImDrawFlags_RoundCornersRight);
    dl->AddLine({at.x, at.y + s(9)}, {at.x, at.y + height - s(9)}, color::stroke_hi);
    draw_glyph(dl, icons::folder, kBody, {at.x + browse_w * 0.5f, at.y + height * 0.5f},
               color::mix(color::text, color::accent_text, button.hover));
  }
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, height});
  ImGui::PopID();
  return r_out;
}

FieldResult text_field(const char* id, const char* hint, std::string* value, float width, int flags) {
  return draw_field(id, hint, value, width, flags, nullptr);
}

LocationResult location_field(const char* id, const char* hint, std::string* value, float width) {
  bool browse = false;
  const auto field = draw_field(id, hint, value, width, 0, &browse);
  return {field.committed, browse};
}

bool submit_field(const char* id, const char* hint, std::string* value, float width, char32_t glyph,
                  bool enabled) {
  ImGui::PushID(id);
  const float height = s(34);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  bool focused = ImGui::GetID("##input") == ImGui::GetActiveID();
  bool hovered = ImGui::IsMouseHoveringRect(p, {p.x + width, p.y + height});
  float t = anim(ImGui::GetID("focus"), focused ? 1.f : 0.f, 18);
  float h = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 18);
  const float r = height * 0.5f;
  dl->AddRectFilled(p, {p.x + width, p.y + height}, field_bg(std::max(t, h * 0.6f)), r);
  if (t > 0.01f)
    dl->AddRect(p, {p.x + width, p.y + height}, color::alpha(color::selected, 0.55f * t), r, 0, s(1.5f));
  // Without an icon font the text starts where the glyph would be.
  if (g_fonts.icons)
    draw_glyph(dl, glyph, kSmall, {p.x + s(20), p.y + height * 0.5f},
               color::mix(color::text2, color::text, t));
  const float left = g_fonts.icons ? s(36) : s(16), right = s(36);
  ImGui::SetCursorScreenPos({p.x + left, p.y});
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, color::text3);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, text_y(ImGui::GetFont(), kSmall, 0, height)});
  ImGui::PushFont(g_fonts.regular, kSmall);
  ImGui::SetNextItemWidth(width - left - right);
  bool submit = ImGui::InputTextWithHint("##input", hint, value, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::PopFont();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(4);
  if (!value->empty()) {
    ImGui::SetCursorScreenPos({p.x + width - s(31), p.y + (height - s(26)) * 0.5f});
    submit |= icon_button("submit", icons::check, nullptr, 26, enabled);
  }
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, height});
  ImGui::PopID();
  return submit && enabled && !value->empty();
}

float menu_height(int rows) { return rows * s(38) + std::max(0, rows - 1) * s(2) + s(12); }

float place_menu(ImVec2 at, float control_h, float menu_h) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float gap = s(6), margin = s(12);
  const float below = vp->WorkPos.y + vp->WorkSize.y - margin - (at.y + control_h + gap);
  const float above = at.y - gap - (vp->WorkPos.y + margin);
  const bool up = menu_h > below && above > below;
  if (up)
    ImGui::SetNextWindowPos({at.x, at.y - gap}, ImGuiCond_Always, {1, 1});
  else
    ImGui::SetNextWindowPos({at.x, at.y + control_h + gap}, ImGuiCond_Always, {1, 0});
  const float room = std::max(s(80), up ? above : below);
  ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, room});
  return room;
}

bool begin_menu(const char* id) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(6), s(6)});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, s(2)});
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, s(12));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.f, std::round(s(1))));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, color::surface_hi);
  ImGui::PushStyleColor(ImGuiCol_Border, color::stroke_hi);
  bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_NoScrollWithMouse);
  if (!open) {
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
  } else {
    smooth_scroll();
  }
  return open;
}

void end_menu() {
  ImGui::EndPopup();
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(4);
}

bool menu_item(const char* label, char32_t glyph, bool danger, bool enabled, ImTextureID image, bool dim, bool centered) {
  std::string_view shown = visible_label(label);
  ImGui::PushID(label);
  float w = std::max(s(220), measure(g_fonts.regular, kBody, shown).x + s(64));
  w = std::max(w, ImGui::GetContentRegionAvail().x);
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##item", {w, s(38)}, enabled);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (in.hover > 0.01f)
    dl->AddRectFilled(p, {p.x + w, p.y + s(38)},
                      color::alpha(danger ? color::danger_wash : color::surface_top, in.hover), s(8));
  ImU32 fg = !enabled || dim ? color::text3 : danger ? color::danger : color::text;
  float x = p.x + (centered ? (w - measure(g_fonts.regular, kBody, shown).x) / 2 : s(12));
  if (image) {
    float h = std::round(s(8));
    ImVec2 c{std::round(x + s(8)), std::round(p.y + s(19))};
    draw_image(dl, image, {c.x - h, c.y - h}, {c.x + h, c.y + h}, {0, 0}, {1, 1}, enabled ? color::text2 : color::text3);
    x += s(28);
  } else if (*icon(glyph)) {
    draw_glyph(dl, glyph, kBody, {x + s(8), p.y + s(19)}, danger && enabled ? color::danger : color::text2);
    x += s(28);
  }
  draw_text(dl, g_fonts.regular, kBody, {std::round(x), text_y(g_fonts.regular, kBody, p.y, s(38))}, fg, shown);
  ImGui::PopID();
  if (in.clicked) ImGui::CloseCurrentPopup();
  return in.clicked;
}

// Reserve the chevron's space on both sides so long labels stay centered too.
static float dropdown_padding() {
  return *icon(icons::chevron_down) ? s(68) : s(30);
}

void dropdown_label(ImVec2 p, ImVec2 size, std::string_view label, ImU32 tint) {
  auto* font = g_fonts.semibold;
  const auto shown = ellipsize(font, kSmall + 1, label, size.x - dropdown_padding());
  const float x = p.x + (size.x - measure(font, kSmall + 1, shown).x) * 0.5f;
  draw_text(ImGui::GetWindowDrawList(), font, kSmall + 1,
            {std::round(x), text_y(font, kSmall + 1, p.y, size.y)}, tint, shown);
}

float dropdown_width(const char* prefix, const char* const* items, int count) {
  float widest = 0;
  for (int i = 0; i < count; ++i)
    widest = std::max(widest, measure(g_fonts.semibold, kSmall + 1, std::string(prefix) + items[i]).x);
  return widest + dropdown_padding();
}

// A submenu and a dropdown differ only in the direction of their chevron.
static void choice_field(ImVec2 p, ImVec2 size, std::string_view shown, const Interaction& in,
                         char32_t chevron, float open_t = 0) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float inset = s(0.75f) * in.press;
  ImVec2 dp{p.x + inset, p.y + inset * 0.7f}, dq{p.x + size.x - inset, p.y + size.y - inset * 0.7f};
  const float r = (dq.y - dp.y) * 0.5f;
  dl->AddRectFilled(dp, dq, field_bg(std::max(in.hover, open_t)), r);
  if (open_t > 0.01f)
    dl->AddRect(dp, dq, color::alpha(color::selected, 0.55f * open_t), r, 0, s(1.5f));
  dropdown_label(p, size, shown, color::text);
  if (*icon(chevron))
    draw_glyph(dl, chevron, kLabel, {p.x + size.x - s(20), p.y + size.y * 0.5f},
               color::mix(color::text2, color::text, std::max(in.hover, open_t)));
}

bool submenu_button(const char* id, std::string_view value, ImVec2 size, ImVec2 row, ImVec2 row_size) {
  const auto p = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(row);
  const auto in = interact(id, row_size, true, ImGuiButtonFlags_EnableNav);
  choice_field(p, size, value, in, icons::chevron_right);
  return in.clicked;
}

bool dropdown(const char* id, const char* prefix, const char* const* items, int count, int* current, float width,
              const bool* dim, const DropdownOption* option, bool center_rows) {
  ImGui::PushID(id);
  std::string shown = std::string(prefix) + items[*current];
  if (width <= 0) width = measure(g_fonts.semibold, kSmall + 1, shown).x + dropdown_padding();
  ImVec2 size{width, s(38)};
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##dropdown", size);
  bool open = ImGui::IsPopupOpen("##menu");
  float open_t = anim(ImGui::GetID("open"), open ? 1.f : 0.f, 20);
  choice_field(p, size, shown, in, open ? icons::chevron_up : icons::chevron_down, open_t);
  if (in.clicked) ImGui::OpenPopup("##menu");
  bool changed = false;
  const float option_h = s(56), divider_h = s(11);
  const float room = place_menu({p.x + size.x, p.y}, size.y, menu_height(count) + (option ? divider_h + option_h : 0));
  if (center_rows) ImGui::SetNextWindowSizeConstraints({size.x, 0}, {FLT_MAX, room});
  if (begin_menu("##menu")) {
    // With an option and too little room, the choices scroll and the option stays
    // in view under them.
    const bool scroll = option && menu_height(count) + divider_h + option_h > room;
    if (scroll) {
      // As wide as the widest row (menu_item's width rule), with room for the scrollbar.
      float wide = std::max({s(220), measure(g_fonts.regular, kBody, option->label).x + s(64),
                             measure(g_fonts.regular, kLabel, option->hint).x + s(64)});
      for (int i = 0; i < count; ++i)
        wide = std::max(wide, measure(g_fonts.regular, kBody, visible_label(items[i])).x + s(64));
      ImGui::BeginChild("##choices",
                        {wide + ImGui::GetStyle().ScrollbarSize, std::max(s(76), room - s(12) - divider_h - option_h - s(4))},
                        0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
      smooth_scroll();
    }
    auto check = [](ImVec2 row, float h) {
      draw_glyph(ImGui::GetWindowDrawList(), icons::check, kSmall,
                 {row.x + ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x - s(18),
                  row.y + h * 0.5f},
                 color::accent_text);
    };
    for (int i = 0; i < count; ++i) {
      ImGui::PushID(i);
      ImVec2 row = ImGui::GetCursorScreenPos();
      if (menu_item(items[i], 0, false, true, {}, dim && dim[i], center_rows)) {
        changed = *current != i;
        *current = i;
      }
      if (i == *current) {
        check(row, s(38));
        if (scroll && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();  // the current choice in view
      }
      ImGui::PopID();
    }
    if (scroll) ImGui::EndChild();
    if (option) {
      // A divider sets the option apart from the choices above it.
      const ImVec2 d = ImGui::GetCursorScreenPos();
      const float full = ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x;
      hline(ImGui::GetWindowDrawList(), d.x + s(8), d.x + full - s(8), d.y + divider_h * 0.5f - s(1),
            color::alpha(color::stroke, 0.8f));
      ImGui::Dummy({0, divider_h - s(4)});  // with the item spacing above and below
      // Its label and hint, the check at the right like the choices'.
      const ImVec2 row = ImGui::GetCursorScreenPos();
      const float w = std::max({s(220), measure(g_fonts.regular, kBody, option->label).x + s(64),
                                measure(g_fonts.regular, kLabel, option->hint).x + s(64), full});
      auto opt_in = interact("##option", {w, option_h});
      ImDrawList* odl = ImGui::GetWindowDrawList();
      if (opt_in.hover > 0.01f)
        odl->AddRectFilled(row, {row.x + w, row.y + option_h}, color::alpha(color::surface_top, opt_in.hover), s(8));
      draw_text(odl, g_fonts.regular, kBody, {std::round(row.x + s(12)), text_y(g_fonts.regular, kBody, row.y + s(6), s(24))},
                color::text, option->label);
      draw_text(odl, g_fonts.regular, kLabel,
                {std::round(row.x + s(12)), text_y(g_fonts.regular, kLabel, row.y + s(29), s(18))}, color::text3,
                option->hint);
      if (*option->value) check(row, option_h);
      if (opt_in.clicked) {
        *option->value = !*option->value;
        ImGui::CloseCurrentPopup();
      }
    }
    end_menu();
  }
  ImGui::PopID();
  return changed;
}

bool tabs(const char* id, const char* const* items, int count, int* current, float width) {
  ImGui::PushID(id);
  ImFont* font = g_fonts.semibold;
  float height = s(44);
  ImVec2 p = ImGui::GetCursorScreenPos();
  float full = width > 0 ? width : ImGui::GetContentRegionAvail().x;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  hline(dl, p.x, p.x + full, p.y + height - s(1));
  bool changed = false;
  float x = p.x, sel_x = 0, sel_w = 0;
  for (int i = 0; i < count; ++i) {
    ImVec2 ts = measure(font, kBody, items[i]);
    float w = ts.x + s(8);
    ImGui::SetCursorScreenPos({x, p.y});
    ImGui::PushID(i);
    auto in = interact("##tab", {w, height});
    ImGui::PopID();
    if (in.clicked && *current != i) {
      *current = i;
      changed = true;
    }
    bool on = *current == i;
    ImU32 fg = on ? color::text : color::mix(color::text2, color::text, in.hover);
    draw_text(dl, font, kBody, {std::round(x + s(4)), text_y(font, kBody, p.y, height - s(3))}, fg, items[i]);
    if (on) {
      sel_x = x - p.x;
      sel_w = w;
    }
    x += w + s(24);
  }
  float ax = spring(ImGui::GetID("x"), sel_x, 0.14f), aw = spring(ImGui::GetID("w"), sel_w, 0.14f);
  dl->AddRectFilled({p.x + ax, p.y + height - s(3)}, {p.x + ax + aw, p.y + height}, color::selected, s(1.5f));
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({full, height});
  ImGui::PopID();
  return changed;
}

void spinner(float radius, ImU32 col) {
  request_motion();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float r = s(radius);
  ImVec2 c{p.x + r, p.y + r};
  float t = float(wall_time()) * 6.2f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddCircle(c, r - s(1.5f), color::alpha(col, 0.18f), 0, s(2.25f));
  dl->PathClear();
  dl->PathArcTo(c, r - s(1.5f), t, t + IM_PI * 1.35f, 32);
  dl->PathStroke(col, 0, s(2.25f));
  ImGui::Dummy({r * 2, r * 2});
}

bool toggle(const char* id, bool* value) {
  ImGui::PushID(id);
  ImVec2 size{s(44), s(24)};
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##toggle", size);
  if (in.clicked) *value = !*value;
  float t = spring(ImGui::GetID("on"), *value ? 1.f : 0.f, 0.12f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 q{p.x + size.x, p.y + size.y};
  float r = size.y * 0.5f;
  ImU32 off = color::mix(color::surface_top, IM_COL32(72, 74, 80, 255), in.hover);
  dl->AddRectFilled(p, q, color::mix(off, color::mix(color::accent, color::accent_hi, in.hover), t), r);
  // Subtle physical knob elongation when held (iOS / Meta Horizon switch feel).
  const float knob_r = r - s(3);
  const float stretch = s(2.5f) * in.press;
  const float cx = p.x + r + (size.x - 2 * r) * t;
  const float left_k = std::max(p.x + s(3), cx - knob_r - stretch * t);
  const float right_k = std::min(q.x - s(3), cx + knob_r + stretch * (1.f - t));
  dl->AddRectFilled({left_k, p.y + s(3) + s(1)}, {right_k, q.y - s(3) + s(1)}, IM_COL32(0, 0, 0, 48), knob_r);
  dl->AddRectFilled({left_k, p.y + s(3)}, {right_k, q.y - s(3)}, IM_COL32_WHITE, knob_r);
  ImGui::PopID();
  return in.clicked;
}

bool checkbox(const char* id, std::string_view label, bool* value, std::string_view hint, bool small,
              ImTextureID image) {
  ImGui::PushID(id);
  const float box = s(small ? 16 : 22), pad = s(small ? 9 : 12), mark = image ? std::round(s(20)) : 0;
  const float size_text = small ? kSmall : kBody, lead = mark ? mark + s(9) : 0;
  ImVec2 lw = measure(g_fonts.regular, size_text, label),
         hw = hint.empty() ? ImVec2{} : measure(g_fonts.regular, kSmall, hint);
  ImVec2 size{box + pad + std::max(lead + lw.x, hw.x), hint.empty() ? box : box + s(20)};
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto in = interact("##checkbox", size);
  if (in.clicked) *value = !*value;
  float t = anim(ImGui::GetID("on"), *value ? 1.f : 0.f, 20);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float inset = s(0.75f) * in.press;
  ImVec2 dp{p.x + inset, p.y + inset}, dq{p.x + box - inset, p.y + box - inset};
  ImU32 off = color::mix(color::surface_top, IM_COL32(72, 74, 80, 255), in.hover);
  const float round = s(small ? 4 : 6);
  dl->AddRectFilled(dp, dq, color::mix(off, color::mix(color::accent, color::accent_hi, in.hover), t), round);
  if (t < 1) dl->AddRect(dp, dq, color::alpha(color::mix(IM_COL32(142, 145, 152, 255), color::text2, in.hover), 1 - t), round, 0, s(1.35f));
  if (t > 0.01f)
    draw_glyph(dl, icons::check, small ? kLabel - 2 : kSmall, {p.x + box * 0.5f, p.y + box * 0.5f},
               color::alpha(IM_COL32_WHITE, t));
  float x = p.x + box + pad;
  if (mark) {
    float y = std::round(p.y + (box - mark) * 0.5f);
    draw_image(dl, image, {std::round(x), y}, {std::round(x) + mark, y + mark});
  }
  draw_text(dl, g_fonts.regular, size_text, {std::round(x + lead), text_y(g_fonts.regular, size_text, p.y, box)},
            small ? color::text2 : color::text, label);
  if (!hint.empty())
    draw_text(dl, g_fonts.regular, kSmall, {x, text_y(g_fonts.regular, kSmall, p.y + box + s(10))}, color::text3, hint);
  ImGui::PopID();
  return in.clicked;
}

void tooltip_for(ImVec2 anchor_min, ImVec2 anchor_max, std::string_view value, TooltipSide side,
                 std::string_view shortcut) {
  if (value.empty()) return;
  g_tip_req.active = true;
  g_tip_req.text.assign(value);
  g_tip_req.shortcut.assign(shortcut);
  g_tip_req.anchor_min = anchor_min;
  g_tip_req.anchor_max = anchor_max;
  g_tip_req.side = side;
}

void tooltip(std::string_view value, TooltipSide side, std::string_view shortcut) {
  if (value.empty()) return;
  ImVec2 amin = ImGui::GetItemRectMin();
  ImVec2 amax = ImGui::GetItemRectMax();
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const float pad = s(6);
  const bool valid_rect = amax.x > amin.x && amax.y > amin.y;
  const bool near_item = valid_rect &&
                         (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) ||
                          (mouse.x >= amin.x - pad && mouse.x <= amax.x + pad &&
                           mouse.y >= amin.y - pad && mouse.y <= amax.y + pad));
  if (!near_item && !valid_rect) {
    amin = {mouse.x - s(4), mouse.y - s(4)};
    amax = {mouse.x + s(4), mouse.y + s(14)};
  } else if (!near_item && side == TooltipSide::auto_place) {
    amin = {mouse.x - s(4), mouse.y - s(4)};
    amax = {mouse.x + s(4), mouse.y + s(14)};
  }
  tooltip_for(amin, amax, value, side, shortcut);
}

void draw_tooltip() {
  const double now = wall_time();
  const float dt = std::clamp(ImGui::GetIO().DeltaTime, 1.f / 1000.f, 1.f / 20.f);
  if (g_tip_req.active) {
    const bool changed = g_tip_req.text != g_tip.text || g_tip_req.shortcut != g_tip.shortcut;
    if (changed) {
      g_tip.text = g_tip_req.text;
      g_tip.shortcut = g_tip_req.shortcut;
      g_tip.anchor_min = g_tip_req.anchor_min;
      g_tip.anchor_max = g_tip_req.anchor_max;
      g_tip.side = g_tip_req.side;
      g_tip.fading_out = false;
      if (g_tip.shown || (now - g_tip.last_visible) < 0.35) {
        // Warm handoff: switching directly between icons shows immediately.
        g_tip.shown = true;
        g_tip.alpha = std::max(g_tip.alpha, 0.35f);
      } else {
        g_tip.shown = false;
        g_tip.hover_start = now;
        g_tip.alpha = 0.f;
      }
    } else {
      g_tip.anchor_min = g_tip_req.anchor_min;
      g_tip.anchor_max = g_tip_req.anchor_max;
      g_tip.side = g_tip_req.side;
      g_tip.fading_out = false;
    }
    if (!g_tip.shown) {
      if (now - g_tip.hover_start >= 0.16) {
        g_tip.shown = true;
      } else {
        request_motion();
        return;
      }
    }
    g_tip.last_visible = now;
    g_tip.alpha = std::min(1.f, g_tip.alpha + dt / 0.105f);
    if (g_tip.alpha < 0.999f) request_motion();
  } else {
    if (g_tip.shown || g_tip.alpha > 0.01f) {
      g_tip.shown = false;
      g_tip.fading_out = true;
      g_tip.alpha = std::max(0.f, g_tip.alpha - dt / 0.075f);
      if (g_tip.alpha > 0.01f) {
        request_motion();
      } else {
        g_tip.fading_out = false;
        g_tip.text.clear();
        g_tip.shortcut.clear();
        return;
      }
    } else {
      return;
    }
  }
  if (g_tip.text.empty() || g_tip.alpha <= 0.01f) return;

  ImFont* rf = g_fonts.regular;
  ImFont* sf = g_fonts.semibold;
  if (!rf || !sf) return;

  const std::string_view full = g_tip.text;
  const size_t nl = full.find('\n');
  const float max_pill_w = s(280);
  const float max_wrap_w = s(310);

  enum class Layout { pill, two_part, paragraph };
  Layout layout = Layout::paragraph;
  std::string_view head, body;
  float body_sz = kSmall;
  ImVec2 head_sz{}, body_dim{};
  ImVec2 key_sz{};
  float key_w = 0.f, key_h = s(20), key_gap = s(8);
  const bool has_key = !g_tip.shortcut.empty();
  if (has_key) {
    key_sz = measure(sf, kLabel, g_tip.shortcut);
    key_w = std::round(key_sz.x + s(11));
  }

  float box_w = 0.f, box_h = 0.f, pad_x = s(13), pad_y = s(9), rounding = s(11);
  if (nl == std::string_view::npos && measure(sf, kSmall, full).x <= max_pill_w) {
    layout = Layout::pill;
    head = full;
    head_sz = measure(sf, kSmall, head);
    pad_x = s(13);
    box_h = std::round(std::max(head_sz.y + s(13), s(30)));
    box_w = std::round(pad_x + head_sz.x + (has_key ? key_gap + key_w + s(8) : pad_x));
    rounding = box_h * 0.5f;
  } else if (nl != std::string_view::npos && measure(sf, kSmall, full.substr(0, nl)).x <= max_wrap_w) {
    layout = Layout::two_part;
    head = full.substr(0, nl);
    body = full.substr(nl + 1);
    while (!body.empty() && body.front() == '\n') body.remove_prefix(1);
    head_sz = measure(sf, kSmall, head);
    const bool short_sub = body.find('\n') == std::string_view::npos && measure(rf, kLabel, body).x <= max_pill_w;
    body_sz = short_sub ? kLabel : kSmall;
    body_dim = body.empty() ? ImVec2{0, 0} : measure(rf, body_sz, body, max_wrap_w);
    pad_x = s(13);
    pad_y = s(9);
    const float line_gap = body.empty() ? 0.f : s(3);
    box_w = std::round(std::max(head_sz.x + (has_key ? key_gap + key_w : 0.f), body_dim.x) + pad_x * 2.f);
    box_h = std::round(head_sz.y + line_gap + body_dim.y + pad_y * 2.f);
    rounding = s(11);
  } else {
    layout = Layout::paragraph;
    body = full;
    body_dim = measure(rf, kSmall, body, max_wrap_w);
    pad_x = s(13);
    pad_y = s(9);
    box_w = std::round(body_dim.x + pad_x * 2.f);
    box_h = std::round(body_dim.y + pad_y * 2.f);
    rounding = s(11);
  }

  const ImVec2 vp = ImGui::GetIO().DisplaySize;
  const float margin = s(10);
  const float gap_px = s(9);
  TooltipSide eff = g_tip.side;
  if (eff == TooltipSide::auto_place)
    eff = (g_tip.anchor_min.y - gap_px - box_h >= s(46)) ? TooltipSide::top : TooltipSide::bottom;

  const float eased = ease_out(g_tip.alpha);
  const float slide = g_tip.fading_out ? 0.f : (1.f - eased) * s(4.f);
  float x = 0.f, y = 0.f, sx = 0.f, sy = 0.f;
  if (eff == TooltipSide::right) {
    x = g_tip.anchor_max.x + gap_px;
    y = (g_tip.anchor_min.y + g_tip.anchor_max.y) * 0.5f - box_h * 0.5f;
    sx = -slide;
    if (x + box_w > vp.x - margin) {
      x = g_tip.anchor_min.x - gap_px - box_w;
      sx = slide;
    }
  } else if (eff == TooltipSide::bottom) {
    x = (g_tip.anchor_min.x + g_tip.anchor_max.x) * 0.5f - box_w * 0.5f;
    y = g_tip.anchor_max.y + gap_px;
    sy = -slide;
    if (y + box_h > vp.y - margin) {
      y = g_tip.anchor_min.y - gap_px - box_h;
      sy = slide;
    }
  } else {
    x = (g_tip.anchor_min.x + g_tip.anchor_max.x) * 0.5f - box_w * 0.5f;
    y = g_tip.anchor_min.y - gap_px - box_h;
    sy = slide;
    if (y < margin) {
      y = g_tip.anchor_max.y + gap_px;
      sy = -slide;
    }
  }
  x = std::clamp(x, margin, std::max(margin, vp.x - margin - box_w));
  y = std::clamp(y, margin, std::max(margin, vp.y - margin - box_h));

  const ImVec2 b0{std::round(x + sx), std::round(y + sy)};
  const ImVec2 b1{b0.x + box_w, b0.y + box_h};
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  // Ambient elevation shadow + Oculus elevated charcoal surface + crisp hairline rim.
  dl->AddRectFilled({b0.x - s(2), b0.y + s(3)}, {b1.x + s(2), b1.y + s(7)},
                    IM_COL32(0, 0, 0, int(46 * eased)), rounding + s(2));
  dl->AddRectFilled({b0.x - s(0.5f), b0.y + s(1.5f)}, {b1.x + s(0.5f), b1.y + s(3.5f)},
                    IM_COL32(0, 0, 0, int(76 * eased)), rounding + s(1));
  dl->AddRectFilled(b0, b1, IM_COL32(42, 44, 50, int(248 * eased)), rounding);
  dl->AddRect(b0, b1, IM_COL32(255, 255, 255, int(30 * eased)), rounding, 0, 1.f);

  const ImU32 fg = color::alpha(color::text, eased);
  const ImU32 fg2 = color::alpha(color::text2, eased);
  if (layout == Layout::pill) {
    draw_text(dl, sf, kSmall, {b0.x + pad_x, text_y(sf, kSmall, b0.y, box_h)}, fg, head);
    if (has_key) {
      const ImVec2 k0{std::round(b1.x - s(8) - key_w), std::round(b0.y + (box_h - key_h) * 0.5f)};
      const ImVec2 k1{k0.x + key_w, k0.y + key_h};
      dl->AddRectFilled(k0, k1, IM_COL32(255, 255, 255, int(18 * eased)), key_h * 0.5f);
      dl->AddRect(k0, k1, IM_COL32(255, 255, 255, int(24 * eased)), key_h * 0.5f, 0, 1.f);
      draw_text(dl, sf, kLabel,
                {std::round(k0.x + (key_w - key_sz.x) * 0.5f), text_y(sf, kLabel, k0.y, key_h)}, fg2,
                g_tip.shortcut);
    }
  } else if (layout == Layout::two_part) {
    draw_text(dl, sf, kSmall, {b0.x + pad_x, b0.y + pad_y}, fg, head);
    if (!body.empty())
      draw_text(dl, rf, body_sz, {b0.x + pad_x, b0.y + pad_y + head_sz.y + s(3)}, fg2, body, max_wrap_w);
  } else {
    draw_text(dl, rf, kSmall, {b0.x + pad_x, b0.y + pad_y}, fg, body, max_wrap_w);
  }
}

}  // namespace venture::launcher::ui
