// Venture launcher design system: color tokens, type scale, icons, motion
// and the small set of custom-drawn controls the views are built from. The
// look follows Meta Horizon's dark theme: neutral greys (never pure black or
// white), one blue for primary actions, pill-shaped controls and light
// selected states.
#pragma once
#include "launcher/ui/touch_scroll.h"

#include <imgui.h>
#include <cstdint>
#include <string>
#include <string_view>

namespace venture::launcher::ui {

// --- Color tokens (sRGB) ----------------------------------------------------
namespace color {
inline constexpr ImU32 bg = IM_COL32(26, 27, 30, 255);           // app background
inline constexpr ImU32 surface = IM_COL32(37, 38, 42, 255);      // cards, fields
inline constexpr ImU32 surface_hi = IM_COL32(48, 50, 54, 255);   // hover / raised
inline constexpr ImU32 surface_top = IM_COL32(60, 62, 67, 255);  // pressed, menus
inline constexpr ImU32 stroke = IM_COL32(255, 255, 255, 22);
inline constexpr ImU32 stroke_hi = IM_COL32(255, 255, 255, 40);
inline constexpr ImU32 text = IM_COL32(228, 230, 235, 255);
inline constexpr ImU32 text2 = IM_COL32(168, 171, 178, 255);     // secondary
inline constexpr ImU32 text3 = IM_COL32(122, 126, 134, 255);     // hints, captions
inline constexpr ImU32 selected = IM_COL32(228, 230, 235, 255);  // selected nav item / chip
inline constexpr ImU32 on_selected = IM_COL32(24, 25, 28, 255);
inline constexpr ImU32 accent = IM_COL32(0, 100, 224, 255);      // primary actions
inline constexpr ImU32 accent_hi = IM_COL32(26, 119, 242, 255);
inline constexpr ImU32 accent_lo = IM_COL32(0, 84, 190, 255);
inline constexpr ImU32 accent_text = IM_COL32(77, 155, 255, 255);  // links, highlights on dark
inline constexpr ImU32 accent_wash = IM_COL32(77, 155, 255, 38);
inline constexpr ImU32 on_accent = IM_COL32(255, 255, 255, 255);
inline constexpr ImU32 positive = IM_COL32(69, 189, 98, 255);
inline constexpr ImU32 warning = IM_COL32(247, 185, 40, 255);
inline constexpr ImU32 danger = IM_COL32(243, 66, 95, 255);
inline constexpr ImU32 danger_wash = IM_COL32(243, 66, 95, 38);
ImVec4 v(ImU32 c);
ImU32 alpha(ImU32 c, float a);  // multiply alpha
ImU32 mix(ImU32 a, ImU32 b, float t);
}  // namespace color

// --- Type -------------------------------------------------------------------
struct Fonts {
  ImFont* regular = nullptr;
  ImFont* semilight = nullptr;
  ImFont* semibold = nullptr;
  ImFont* bold = nullptr;
  ImFont* italic = nullptr;
  ImFont* mono = nullptr;
  bool icons = false;
};
Fonts& fonts();
void load_fonts();
// Adds system fonts for Han, kana and hangul to every UI font, once, the UI
// language's own first (names show in any script); call between frames.
void load_script_fonts(std::string_view language);
// Type scale (unscaled px).
inline constexpr float kDisplay = 28, kTitle = 22, kHeading = 17, kBody = 15, kSmall = 14, kLabel = 13;

// --- Icons (Segoe Fluent Icons / MDL2 code points) ---------------------------
// Returns "" when no icon font is available, so callers can always prefix.
const char* icon(char32_t code_point);
namespace icons {
inline constexpr char32_t library = 0xE8F1, download = 0xE896, settings = 0xE713, account = 0xE77B,
                          play = 0xF5B0, search = 0xE721, refresh = 0xE72C, back = 0xE72B, folder = 0xE8B7,
                          trash = 0xE74D, more = 0xE712, cancel = 0xE711, pause = 0xE769, resume = 0xE768,
                          info = 0xE946, check = 0xE73E, update = 0xE895, warning = 0xE7BA, signout = 0xF3B1,
                          globe = 0xE774, chevron_right = 0xE76C, chevron_left = 0xE76B, sort = 0xE8CB,
                          lock = 0xE72E, chevron_down = 0xE70D, chevron_up = 0xE70E, add = 0xE710, star = 0xE734,
                          star_fill = 0xE735, swap = 0xE8AB, package = 0xE7B8, cloud = 0xE753, puzzle = 0xEA86,
                          error = 0xE783, game = 0xE7FC, people = 0xE716, save = 0xE74E,
                          hide = 0xED1A, view = 0xE890;
}

// --- Scale & motion ---------------------------------------------------------
void set_scale(float scale);
float scale();
inline float s(float v) { return v * scale(); }
// Monotonic wall-clock seconds (unaffected by zero-FPS idle sleep).
double wall_time();
// Per-frame motion tracking so the event loop runs at full host refresh rate
// while any animation, spring, spinner or smooth scroll is active, and sleeps
// cleanly when completely still.
void begin_motion_frame();
void request_motion();
bool is_animating();
// Smoothly approaches `target` (exponential ease-out), keyed by ImGui id.
float anim(ImGuiID id, float target, float speed = 16.f);
float anim(const char* key, float target, float speed = 16.f);
// Critically damped spring (Apple damping=1.0): velocity-continuous, zero overshoot.
float spring(ImGuiID id, float target, float response = 0.22f);
float spring(const char* key, float target, float response = 0.22f);
// Strong UI ease-out (matches cubic-bezier(0.23, 1, 0.32, 1)) for view transitions.
float ease_out(float t);

// --- Device-native smooth scrolling -----------------------------------------
// Call before polling SDL events each frame to clear per-frame wheel deltas.
void begin_input_frame();
// Call from the SDL event loop for each SDL_EVENT_MOUSE_WHEEL event.
// `precision` is true for high-resolution trackpad / free-spin fractional deltas.
void feed_wheel(float delta_y, float delta_x, bool precision);
// Apply smooth scrolling to the current ImGui window / child window (which should
// pass ImGuiWindowFlags_NoScrollWithMouse). Syncs cleanly with scrollbar drags,
// keyboard navigation, and programmatic SetScrollY / SetScrollHereY.
void smooth_scroll();

// --- Touch scrolling ----------------------------------------------------------
// A finger (a touchscreen, or a headset's pinch on a panel, which Android gives
// as a touch) drags whatever scrolls under it, and a flick carries on, as
// Android's own lists do, with the device's own numbers for a finger
// (ViewConfiguration; AOSP's defaults elsewhere).
// Call from the SDL event loop for each finger event, in render coordinates,
// before ImGui gets the mouse events SDL makes from it.
void feed_touch(TouchPhase phase, std::uint64_t finger, float x, float y, std::uint64_t t_ns);
// Whether a finger drags a list: the mouse events SDL makes from it are then
// kept from ImGui, so nothing under it is pressed or clicked.
bool touch_scrolling();
// Called while an item that takes its own drags is pressed (a picture turned by
// dragging it): the finger's drag stays the item's, no list takes it, as an
// Android view asks with requestDisallowInterceptTouchEvent.
void claim_touch();
// Call each frame after ImGui::NewFrame: moves what the finger drags, or
// carries a flick on.
void touch_scroll();

void apply_style();

// --- Drawing primitives -----------------------------------------------------
// Call once per frame before drawing; `crisp_glyphs` samples the glyph atlas
// nearest (off for renderers whose nearest sampling drops texel columns).
void begin_frame(bool crisp_glyphs);
// An image sampled linearly (artwork, logos).
void draw_image(ImDrawList* dl, ImTextureID texture, ImVec2 a, ImVec2 b, ImVec2 uv0 = {0, 0}, ImVec2 uv1 = {1, 1},
                ImU32 col = IM_COL32_WHITE, float rounding = 0, ImDrawFlags corners = 0);
// Text drawn directly into a draw list; `size` is unscaled.
void draw_text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, std::string_view text,
               float wrap_width = 0);
ImVec2 measure(ImFont* font, float size, std::string_view text, float wrap_width = 0);
std::string ellipsize(ImFont* font, float size, std::string_view text, float max_width);
void soft_shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float spread, float strength);
void vertical_fade(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 top, ImU32 bottom);
// Soft top-edge gradient under a sticky header that fades in once scrolled.
void scroll_edge_fade(ImDrawList* dl, ImVec2 top_left, float width, float scroll_y, ImU32 bg_col = color::bg);
// Crisp vector panel-left icon for toggling the sidebar (platform-independent).
void draw_sidebar_icon(ImDrawList* dl, ImVec2 center, float size, bool collapsed, ImU32 col);
// Small crisp status indicator dot.
void status_dot(ImDrawList* dl, ImVec2 center, float radius, ImU32 col);
// Top of a line of text whose cap height is centered in [top, top+height];
// with height 0 the caps center on `top`.
float text_y(ImFont* font, float size, float top, float height = 0);
// The drawn (painted) horizontal extent of `text` from its origin: the first
// glyph's left edge and the last glyph's right edge, in pixels.
ImVec2 ink_span(ImFont* font, float size, std::string_view text);
// The y that centers capital letters' painted height ("E") in [top, top + height],
// unrounded, for small text in tight pills.
float caps_y(ImFont* font, float size, float top, float height);
// The cap-height center of text whose line box starts at `top`.
float cap_center(ImFont* font, float size, float top);
// The baseline (the bottom of an "H") of text whose line box starts at `top`.
float baseline(ImFont* font, float size, float top);
// A glyph whose ink is centered on `center`.
void draw_glyph(ImDrawList* dl, char32_t glyph, float size, ImVec2 center, ImU32 col);
// A one-pixel horizontal rule (filled, so every renderer draws it evenly).
void hline(ImDrawList* dl, float x0, float x1, float y, ImU32 col = color::stroke);
// A one-pixel vertical rule (filled, so every renderer draws it evenly).
void vline(ImDrawList* dl, float x, float y0, float y1, ImU32 col = color::stroke);
// Controls drawn on a card use one step lighter fills than on the page.
void set_on_card(bool on_card);

// --- Controls ---------------------------------------------------------------
// Text laid out with the cursor (wraps to the available width).
void text(ImFont* font, float size, ImU32 col, std::string_view text, bool wrap = true);
void heading(std::string_view text);  // section heading
void gap(float px);
enum class Tone { primary, secondary, ghost, danger, light };
// Pill button; a zero size fits the label at the standard 40 px height. A white `image` (16 px) replaces the glyph.
bool button(const char* id_label, char32_t glyph, Tone tone, ImVec2 size = {0, 0}, bool enabled = true,
            ImTextureID image = 0);
float button_width(std::string_view label, char32_t glyph = 0);
// Round icon button; `filled` draws its resting background.
bool icon_button(const char* id, char32_t glyph, const char* tooltip, float size = 36, bool enabled = true,
                 bool filled = false);
// Filter chip: light fill when selected. Returns true when clicked.
bool filter_chip(const char* id_label, bool selected);
// Small static pill for states such as "Update available".
void badge(std::string_view text, ImU32 fg, ImU32 bg, char32_t glyph = 0);
float badge_width(std::string_view text, char32_t glyph = 0);
// A zero `fill` uses the accent; paused progress passes a muted color.
void progress_bar(float fraction, ImVec2 size, bool indeterminate = false, ImU32 fill = 0);
bool search_field(const char* id, const char* hint, std::string* value, float width);
// A settings text field, 38 high. Long text is clipped inside the padding on
// both sides, not at the right edge of the box.
struct FieldResult {
  bool entered = false;    // Enter was pressed (with ImGuiInputTextFlags_EnterReturnsTrue)
  bool committed = false;  // editing ended after a change
};
FieldResult text_field(const char* id, const char* hint, std::string* value, float width, int flags = 0);
struct LocationResult {
  bool committed;
  bool browse;
};
void copy_button(const char* id, const std::string& value, const char* hint, float size);
void path_display(const char* id, const std::string& path, float width);
LocationResult location_field(const char* id, const char* hint, std::string* value, float width);
// A chip-high pill field that submits: true on Enter or its check button.
bool submit_field(const char* id, const char* hint, std::string* value, float width, char32_t glyph,
                  bool enabled = true);
// Pill showing "<prefix><current item>" that opens a menu of `items`; items
// marked in `dim` are listed in gray (still selectable). The label is centered.
// A label wider than a fixed `width` is ellipsized inside the pill's padding.
// `option`, when set, ends the list with a setting of its own under a divider:
// its label and hint, checked while *value is true; choosing it flips *value
// (and closes the list) without changing the selection.
struct DropdownOption {
  const char* label;
  const char* hint;
  bool* value;
};
bool dropdown(const char* id, const char* prefix, const char* const* items, int count, int* current,
              float width = 0, const bool* dim = nullptr, const DropdownOption* option = nullptr,
              bool center_rows = false);
// The width that fits the widest of `items` (with `prefix`), its padding and chevron.
float dropdown_width(const char* prefix, const char* const* items, int count);
// Draw the current value at the cursor, with the entire settings row as the hit area.
bool submenu_button(const char* id, std::string_view value, ImVec2 size, ImVec2 row, ImVec2 row_size);
void dropdown_label(ImVec2 p, ImVec2 size, std::string_view label, ImU32 tint);
// Install and import share the same centered location picker.
inline bool location_dropdown(const char* id, const char* const* items, int count, int* current, float width) {
  return dropdown(id, "", items, count, current, width, nullptr, nullptr, true);
}
// Underlined tabs; returns true when the selection changed.
bool tabs(const char* id, const char* const* items, int count, int* current, float width = 0);
// Menu popups and their rows.
// Aligns the menu to the control’s top-right corner, below or above it when the window
// has more room there; a menu taller than the room scrolls.
// Returns the most height the menu gets there.
float place_menu(ImVec2 at, float control_h, float menu_h);
// The height of a menu of `rows` standard menu_item() rows.
float menu_height(int rows);
bool begin_menu(const char* id);
void end_menu();
// `image` (a white logo, tinted like the glyphs) replaces the glyph when set.
bool menu_item(const char* label, char32_t glyph = 0, bool danger = false, bool enabled = true,
               ImTextureID image = {}, bool dim = false, bool centered = false);
void spinner(float radius, ImU32 col);
bool toggle(const char* id, bool* value);
// A checkbox with its label (and an optional line under it); the whole row clicks.
// `small` is the compact form for secondary choices; `image` (a white logo)
// sits before the label.
bool checkbox(const char* id, std::string_view label, bool* value, std::string_view hint = {}, bool small = false,
              ImTextureID image = {});
enum class TooltipSide { auto_place, right, bottom, top };
// Floating Oculus-style pill/card tooltip rendered on the foreground draw list.
void tooltip(std::string_view text, TooltipSide side = TooltipSide::auto_place, std::string_view shortcut = {});
void tooltip_for(ImVec2 anchor_min, ImVec2 anchor_max, std::string_view text,
                 TooltipSide side = TooltipSide::auto_place, std::string_view shortcut = {});
void draw_tooltip();

}  // namespace venture::launcher::ui
