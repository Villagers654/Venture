#include "launcher/app.h"
#include "launcher/document_picker.h"
#include "common/library/import.h"
#include "launcher/assets/controller_art.h"
#include "launcher/store_link.h"
#include "launcher/i18n/i18n.h"
#include "launcher/ui/rich_text.h"
#include "launcher/ui/style.h"
#include "launcher/ui/text_scripts.h"
#include "launcher/window_style.h"
#include "common/controls.h"
#include "common/controls_file.h"
#include "common/environment.h"
#include "common/http/client.h"
#include "common/layoutlib_component.h"
#include "common/json.h"
#include "common/log.h"
#include "common/saves_migration.h"
#include "common/library/mods.h"
#include "common/search.h"
#include "common/paths.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <charconv>
#include <format>
#include <fstream>
#include <sstream>
#include <memory>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <type_traits>
#include <unordered_map>

namespace venture::launcher {
using namespace ui;
using namespace i18n::markers;
namespace {

std::string bytes(uint64_t n) {
  // i18n: File sizes; {0} is the number.
  if (n >= 1024ull * 1024 * 1024) return trf("{0:.1f} GB", double(n) / (1024.0 * 1024 * 1024));
  if (n >= 1024 * 1024) return trf("{0:.0f} MB", double(n) / (1024.0 * 1024));
  return trf("{0} KB", n / 1024);
}

// A free trial's play time left, or that it ended.
std::string trial_label(const library::TrialStatus &t) {
  // i18n: Library status of a game the account holds only a free trial of, once its play time is used up.
  if (t.ended) return tr("Free trial ended");
  // i18n: Library status of a game the account holds only a free trial of; {0} is the minutes of play left.
  return trf("Free trial \xC2\xB7 {0} min left", (t.seconds_left + 59) / 60);
}

// Remaining time the way the Quest store words it: "12 min left".
std::string time_left(uint64_t seconds) {
  // i18n: Time left of a download.
  if (seconds < 60) return tr("Less than a minute left");
  uint64_t minutes = (seconds + 30) / 60;
  // i18n: Time left of a download; {0} is minutes.
  if (minutes < 60) return trf("{0} min left", minutes);
  // i18n: Time left of a download; {0} is hours, {1} minutes.
  return minutes % 60 ? trf("{0} hr {1} min left", minutes / 60, minutes % 60)
                      // i18n: Time left of a download; {0} is hours.
                      : trf("{0} hr left", minutes / 60);
}

std::string format_date(uint64_t unix_sec, bool with_time = false) {
  if (!unix_sec) return {};
  const std::time_t tt = static_cast<std::time_t>(unix_sec);
  std::tm tm{};
#ifdef _WIN32
  if (localtime_s(&tm, &tt) != 0) return {};
#else
  if (!localtime_r(&tt, &tm)) return {};
#endif
  char buf[48]{};
  if (std::strftime(buf, sizeof(buf), with_time ? "%b %d, %Y  %H:%M:%S" : "%b %d, %Y", &tm) == 0) return {};
  // Trim leading zero from single-digit day ("Dec 04, 2026" -> "Dec 4, 2026").
  std::string out(buf);
  if (out.size() >= 6 && out[4] == '0') out.erase(4, 1);
  return out;
}

std::string format_recent(uint64_t unix_sec) {
  if (!unix_sec) return {};
  const auto now = static_cast<uint64_t>(std::time(nullptr));
  if (now <= unix_sec) return tr("Today");
  const uint64_t age = now - unix_sec;
  if (age < 86400ULL) return tr("Today");
  if (age < 2ULL * 86400ULL) return tr("Yesterday");
  if (age < 14ULL * 86400ULL)
    // i18n: Relative last-played time on a game card; {0} is how many days ago.
    return trf("{0} days ago", age / 86400ULL);
  return format_date(unix_sec);
}

// The UI's words for a download's state (download::label stays English for the CLI and logs).
const char* state_label(download::State s) {
  switch (s) {
    case download::State::queued: return tr("Queued");
    // i18n: Download state while Venture checks the account owns the game and picks its build.
    case download::State::checking: return tr("Checking ownership and build");
    case download::State::downloading: return tr("Downloading");
    case download::State::paused: return tr("Paused");
    case download::State::failed: return tr("Needs attention");
    case download::State::complete: return tr("Installed");
  }
  return "";
}

std::string lowercase(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

// The name Meta shows for the account: its display name, else its alias.
std::string account_name(const AccountView& a) {
  if (!a.display_name.empty()) return a.display_name;
  // i18n: Name shown for a Meta account that has no name or alias.
  return a.alias.empty() ? std::string(tr("Meta account")) : a.alias;
}

// Each account keeps one muted hue so several accounts stay distinguishable.
ImU32 account_tint(std::string_view key) {
  static constexpr ImU32 palette[] = {IM_COL32(56, 98, 166, 255),  IM_COL32(112, 84, 160, 255),
                                      IM_COL32(40, 128, 120, 255), IM_COL32(168, 92, 70, 255),
                                      IM_COL32(150, 70, 110, 255), IM_COL32(88, 124, 60, 255)};
  return palette[std::hash<std::string_view>{}(key) % std::size(palette)];
}

// Round initials avatar; `ring` marks the active account.
void avatar(ImDrawList* dl, ImVec2 c, float r, const AccountView* a, bool ring, float font_size) {
  std::string ini = a ? initials(account_name(*a)) : std::string();
  if (a && account_name(*a) == tr("Meta account")) ini.clear();
  ImFont* f = fonts().semibold;
  ImVec2 at{};
  if (!ini.empty()) {
    // Text sits on whole pixels, so its painted letters rarely centre exactly
    // on the circle; snap the text, then centre the (antialiased) circle on
    // the letters' painted box instead.
    const ImVec2 span = ink_span(f, font_size, ini);
    at = {std::round(c.x - (span.x + span.y) * 0.5f), text_y(f, font_size, c.y)};
    c = {at.x + (span.x + span.y) * 0.5f, cap_center(f, font_size, at.y)};
  }
  dl->AddCircleFilled(c, r, a ? account_tint(a->key) : color::surface_top, 0);
  if (ring) dl->AddCircle(c, r + s(3), color::selected, 0, s(2));
  if (!ini.empty())
    draw_text(dl, f, font_size, at, IM_COL32_WHITE, ini);
  else
    draw_glyph(dl, icons::account, font_size, c, color::text);
}

// Every page opens with a header row of this height; the title and any
// controls beside it share its center line.
constexpr float kTitlebarHeight = 40, kHeaderHeight = 40, kAfterHeader = 20, kChipHeight = 38;  // filter_chip's height
bool show_titlebar() {
#ifdef __ANDROID__
  return true;  // The headset shell owns window controls, Venture owns the brand and sidebar.
#else
  return client_side_decorations();
#endif
}
// The integrated titlebar lives in its own top strip above the page content,
// so page headers never collide with window controls.
float header_right_inset() { return 0; }
// List pages (downloads, settings, accounts) share one column width.
constexpr float kPageWidth = 860;
// Buttons and dropdowns in rows share one size: as wide as a settings
// dropdown (wider only for a longer label), and one control height.
constexpr float kControlW = 180, kControlH = 38;
float row_button_w(std::string_view label, char32_t glyph = 0) {
  return std::max(s(kControlW), button_width(label, glyph));
}
void page_title(std::string_view title) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(ImGui::GetWindowDrawList(), fonts().semibold, kDisplay,
            {std::round(p.x), text_y(fonts().semibold, kDisplay, p.y, s(kHeaderHeight))}, color::text, title);
  ImGui::Dummy({measure(fonts().semibold, kDisplay, title).x, s(kHeaderHeight)});
}
// Every page's first content (a row, a heading or a card) starts this far below
// the title's box; the Library's filter row set it.
constexpr float kTitleGap = kAfterHeader - 6;
// Call right after page_title.
void title_gap() { ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + s(kTitleGap)); }

// A rounded surface that grows with its content.
void begin_card(const char* id, float width, ImVec2 padding = {24, 22}, ImU32 bg = color::surface) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(padding.x), s(padding.y)});
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, s(12));
  ImGui::BeginChild(id, {width, 0}, ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  set_on_card(true);
}
void end_card() {
  set_on_card(false);
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
}

// A rule between rows; it takes no layout space of its own.
void divider() {
  ImVec2 p = ImGui::GetCursorScreenPos();
  hline(ImGui::GetWindowDrawList(), p.x, p.x + ImGui::GetContentRegionAvail().x, p.y);
}

// Meta gives new accounts a generated "user_<digits>" alias; it is noise next
// to a real name.
bool generated_alias(std::string_view alias) {
  if (!alias.starts_with("user_") || alias.size() == 5) return false;
  return std::ranges::all_of(alias.substr(5), [](char ch) { return ch >= '0' && ch <= '9'; });
}

// A text link at the cursor, flush with the text beside it.
bool link(const char* id_label, ImU32 col = color::text) {
  std::string_view label = id_label;
  label = label.substr(0, label.find("##"));
  ImFont* f = fonts().semibold;
  ImVec2 size = measure(f, kSmall, label);
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool clicked = ImGui::InvisibleButton(id_label, size);
  bool hov = ImGui::IsItemHovered();
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  draw_text(dl, f, kSmall, p, hov ? color::text : col, label);
  if (hov) hline(dl, p.x, p.x + size.x, p.y + size.y - s(1), color::text);
  return clicked;
}

// Centered empty state: glyph, headline, and a line of guidance when there is one.
void empty_state(char32_t glyph, std::string_view headline, std::string_view sub) {
  float w = ImGui::GetContentRegionAvail().x;
  ImVec2 p = ImGui::GetCursorScreenPos();
  float r = s(36);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddCircleFilled({p.x + w * 0.5f, p.y + r}, r, color::surface, 0);
  draw_glyph(dl, glyph, 26, {p.x + w * 0.5f, p.y + r}, color::text2);
  ImGui::Dummy({w, r * 2});
  gap(18);
  if (!headline.empty()) {
    ImVec2 hs = measure(fonts().semibold, kTitle, headline);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - hs.x) * 0.5f);
    text(fonts().semibold, kTitle, color::text, headline, false);
    gap(2);
  }
  if (sub.empty()) return;
  ImVec2 ss = measure(fonts().regular, kBody, sub);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - ss.x) * 0.5f));
  text(fonts().regular, kBody, color::text2, sub, false);
}

float g_row_end = -1;  // window y just below the last setting_row()
constexpr float kSettingPad = 12;
constexpr float kHelpIcon = 24;  // a setting's help icon button

// Settings-style row inside a card: a one-line title left, centred on the
// control right-aligned. `after_title` (a small icon button) sits right after
// the title. The description documents the row at its call site; rows are one
// line, so it is not drawn.
template <class Control, class AfterTitle = std::nullptr_t>
void setting_row(std::string_view title_text, std::string_view /*description*/, float control_w, float control_h,
                 Control control, AfterTitle after_title = nullptr) {
  float avail = ImGui::GetContentRegionAvail().x;
  float left = std::max(s(120), avail - control_w - s(24));
  float pad = s(kSettingPad), spacing = ImGui::GetStyle().ItemSpacing.y;
  ImVec2 start = ImGui::GetCursorPos(), screen = ImGui::GetCursorScreenPos();
  const auto title = ellipsize(fonts().regular, kBody, title_text, left);
  ImVec2 ts = measure(fonts().regular, kBody, title);
  float row_h = std::max({ts.y, control_h, s(38)});  // every row the same height
  draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
            {std::round(screen.x), text_y(fonts().regular, kBody, screen.y + pad, row_h)}, color::text, title);
  if constexpr (!std::is_same_v<AfterTitle, std::nullptr_t>) {
    ImGui::SetCursorPos({start.x + ts.x + s(6), start.y + pad + (row_h - s(kHelpIcon)) * 0.5f});
    after_title();
  }
  ImGui::SetCursorPos({start.x + avail - control_w, start.y + pad + (row_h - control_h) * 0.5f});
  ImGui::BeginGroup();
  control();
  ImGui::EndGroup();
  ImGui::SetCursorPos({start.x, start.y + pad + row_h + pad - spacing});
  ImGui::Dummy({0, 0});
  g_row_end = ImGui::GetCursorPosY();
}

// A secondary field with a variable width (for example the color picker).
template <class Control>
void detail_row(std::string_view title, std::string_view, float width, float height, Control control) {
  const float space = ImGui::GetContentRegionAvail().x - width - s(14);
  const auto label = ellipsize(fonts().regular, kSmall, title, std::max(0.f, space));
  setting_row("", "", width, height, [&] {
    const auto p = ImGui::GetCursorScreenPos();
    draw_text(ImGui::GetWindowDrawList(), fonts().regular, kSmall,
              {p.x - s(14) - measure(fonts().regular, kSmall, label).x, text_y(fonts().regular, kSmall, p.y, height)},
              color::text2, label);
    control();
  });
}

struct SettingField {
  std::string_view caption;
  std::function<void()> draw;
};

// Store descriptions, parsed once per text.
void description(std::string_view raw, float width) {
  static std::unordered_map<std::string, std::vector<Block>> parsed;
  auto it = parsed.find(std::string(raw));
  if (it == parsed.end()) it = parsed.emplace(std::string(raw), parse_description(raw)).first;
  draw_description(it->second, width);
}

// The community server, for help and news.
constexpr const char* kDiscord = "https://discord.gg/Ey9hHszvwa";
// Donations, also linked from the README and the website.
constexpr const char* kDonate = "https://ko-fi.com/Villagers654";
// Ko-fi's coral, for the heart under the pointer.
constexpr ImU32 kDonateHeart = IM_COL32(255, 94, 91, 255);

// A modal dialog in the house style; returns true while open. Every dialog is
// an optional icon, a title, a short message, optional rows or a progress bar
// (dialog_progress), and dialog_footer(). The card floats on the dimmed page
// with a hairline edge; nothing inside it is boxed or ruled off.
constexpr float kDialogPadding = 28;
float g_dialog_w = 0;  // content width of the open dialog
// Exactly `px` (unscaled) between the last item and the next, item spacing included.
void dialog_space(float px) {
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + s(px) - ImGui::GetStyle().ItemSpacing.y);
}
bool begin_dialog(const char* id, float width) {
  ImGui::SetNextWindowSize({s(width), 0}, ImGuiCond_Appearing);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(kDialogPadding), s(kDialogPadding)});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, s(20));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, std::max(1.f, std::round(s(1))));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, color::surface);
  ImGui::PushStyleColor(ImGuiCol_Border, color::stroke_hi);
  bool open = ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar);
  if (!open) {
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
  }
  g_dialog_w = s(width) - 2 * s(kDialogPadding);
  return open;
}
// The glyph before a dialog's title, in its tint: what kind of question this
// is at a glance (a zero glyph draws none).
struct DialogIcon {
  char32_t glyph = 0;
  ImU32 tint = color::accent_text;
};
namespace dialog_icon {
inline DialogIcon info(char32_t glyph = icons::info) { return {glyph, color::accent_text}; }
inline DialogIcon warning() { return {icons::warning, color::warning}; }
inline DialogIcon danger(char32_t glyph) { return {glyph, color::danger}; }
inline DialogIcon success() { return {icons::check, color::positive}; }
inline DialogIcon failure() { return {icons::error, color::danger}; }
}  // namespace dialog_icon
void dialog_text(std::string_view title, std::string_view message, DialogIcon icon = {}, float content_pad = 0) {
  // The glyph sits in front of the title's first line, centered on its capitals.
  const float indent = icon.glyph ? s(32) : 0;
  if (icon.glyph) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    draw_glyph(ImGui::GetWindowDrawList(), icon.glyph, 20,
               {p.x + s(10), std::round(cap_center(fonts().semibold, kTitle, p.y))}, icon.tint);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
  }
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + g_dialog_w - indent);
  text(fonts().semibold, kTitle, color::text, title);
  ImGui::PopTextWrapPos();
  // Match the top inset even when the first control has its own padding.
  dialog_space(kDialogPadding - content_pad);
  if (!message.empty()) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + g_dialog_w);
    text(fonts().regular, kBody, color::text2, message);
    ImGui::PopTextWrapPos();
  }
}
// A progress bar across the dialog with a caption under each end: what is
// happening at the left (with the percentage), how much at the right.
void dialog_progress(float fraction, bool indeterminate, std::string_view left, std::string_view right) {
  dialog_space(22);
  progress_bar(fraction, {g_dialog_w, s(6)}, indeterminate);
  dialog_space(10);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float h = s(18);
  draw_text(dl, fonts().semibold, kSmall, {p.x, text_y(fonts().semibold, kSmall, p.y, h)}, color::text, left);
  if (!right.empty()) {
    const float w = measure(fonts().regular, kSmall, right).x;
    draw_text(dl, fonts().regular, kSmall, {p.x + g_dialog_w - w, text_y(fonts().regular, kSmall, p.y, h)},
              color::text3, right);
  }
  ImGui::Dummy({g_dialog_w, h});
}
struct DialogButton {
  std::string_view label;
  Tone tone = Tone::secondary;
  bool enabled = true;
  char32_t glyph = 0;
};
// `extra` (a secondary action) at the left and the buttons at the right, the
// main one last, under the content. Returns the button clicked, or -1.
int dialog_footer(std::initializer_list<DialogButton> buttons, const std::function<void(float)>& extra = {}) {
  const float h = s(40);
  dialog_space(kDialogPadding - (ImGui::GetCursorPosY() == g_row_end ? kSettingPad : 0));  // a setting row brings its own padding
  const ImVec2 row = ImGui::GetCursorPos();
  if (extra) extra(h);
  float total = -s(10);
  for (const auto& b : buttons) total += std::max(s(96), button_width(b.label, b.glyph)) + s(10);
  ImGui::SetCursorPos({row.x + g_dialog_w - total, row.y});
  int clicked = -1, i = 0;
  for (const auto& b : buttons) {
    if (i) ImGui::SameLine(0, s(10));
    const float bw = std::max(s(96), button_width(b.label, b.glyph));
    if (button(std::format("{}##dialog{}", b.label, i).c_str(), b.glyph, b.tone, {bw, h}, b.enabled)) clicked = i;
    ++i;
  }
  ImGui::SetCursorPos({row.x, row.y + h});
  ImGui::Dummy({g_dialog_w, 0});
  return clicked;
}
void end_dialog() {
  ImGui::EndPopup();
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(3);
}

}  // namespace

// ---------------------------------------------------------------------------
void App::theme() {
  set_scale(scale_);
  apply_style();
}

void App::request_art(std::string_view id) {
  id = meta::base_app(id);
  if (!textures_->can_request(id)) return;
  // A linked import uses its store listing for the image URL but keeps its
  // package as the cache key. The library has already resolved these links.
  if (library_grid_.revision == library_revision_) {
    if (const auto* tile = library_grid_.find(id)) {
      textures_->request(tile->game, artwork_directory(id), !options_.offline, tile->store_id);
      return;
    }
  }
  // Downloads, imports and pinned versions can refer to an unlisted app.
  const auto store = store_id_of(id);
  if (const auto* listing = game(id)) {
    textures_->request(*listing, artwork_directory(id), !options_.offline, store);
  } else {
    meta::Game entry;
    entry.id = id;
    if (!store.empty() && store != id)
      if (const auto* linked = game(store)) entry.image = linked->image;
    textures_->request(entry, artwork_directory(id), !options_.offline, store);
  }
}

void App::art(std::string_view id, ImVec2 size, float rounding, float zoom, ImDrawFlags corners) {
  id = meta::base_app(id);  // a pinned version shows its game's artwork
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImVec2 q{p.x + size.x, p.y + size.y};
  if (!ImGui::IsRectVisible(p, q)) {
    ImGui::Dummy(size);
    return;
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float want = (q.x - p.x) * (1 + zoom);
  const float aspect = size.x / size.y;
  const float source = textures_->aspect(id, want);
  const bool icon = source < 1.25f && aspect > 1.5f;
  const float side = std::round((q.y - p.y) * 0.72f);
  // A wide banner uses only part of its width. Size the upload for the
  // visible crop, or just the square icon in the middle of its backdrop.
  const float width = icon ? side : want * std::max(1.f, source / aspect);
  const bool full_size = !selected_.empty() && id == meta::base_app(selected_);
  if (SDL_Texture* texture = source ? textures_->get(id, width, full_size) : nullptr) {
    if (icon) {
      dl->AddRectFilled(p, q, color::surface_hi, rounding, corners);
      if (SDL_Texture* ambient = textures_->ambient(id))
        draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(ambient)), p, q, {0.25f, 0.3f}, {0.75f, 0.7f},
                   color::alpha(IM_COL32_WHITE, 0.55f), rounding, corners);
      ImVec2 a{std::round((p.x + q.x - side) * 0.5f), std::round((p.y + q.y - side) * 0.5f)};
      draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(texture)), a, {a.x + side, a.y + side},
                 {0, 0}, {1, 1}, IM_COL32_WHITE, side * 0.18f);
      ImGui::Dummy(size);
      return;
    }
    ImVec2 uv0{0, 0}, uv1{1, 1};
    if (source > aspect) {
      float crop = aspect / source;
      uv0.x = (1 - crop) / 2;
      uv1.x = 1 - uv0.x;
    } else {
      float crop = source / aspect;
      uv0.y = (1 - crop) / 2;
      uv1.y = 1 - uv0.y;
    }
    if (zoom > 0) {  // crop towards the center
      float cx = (uv0.x + uv1.x) / 2, cy = (uv0.y + uv1.y) / 2;
      float hw = (uv1.x - uv0.x) / 2 / (1 + zoom), hh = (uv1.y - uv0.y) / 2 / (1 + zoom);
      uv0 = {cx - hw, cy - hh};
      uv1 = {cx + hw, cy + hh};
    }
    draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(texture)), p, q, uv0, uv1, IM_COL32_WHITE, rounding, corners);
  } else {
    request_art(id);
    // Placeholder until the cover arrives: a quiet tile with a game glyph.
    dl->AddRectFilled(p, q, color::surface_hi, rounding, corners);
    draw_glyph(dl, icons::game, std::clamp(size.y / scale_ * 0.22f, 14.f, 40.f), {(p.x + q.x) * 0.5f, (p.y + q.y) * 0.5f},
               color::text3);
  }
  ImGui::Dummy(size);
}

void App::draw_backdrop(std::string_view id, ImVec2 a, ImVec2 b, float strength) {
  id = meta::base_app(id);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (SDL_Texture* ambient = textures_->ambient(id)) {
    ImU32 tint = color::alpha(IM_COL32_WHITE, strength);
    draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(ambient)), a, b, {0.05f, 0.05f}, {0.95f, 0.95f}, tint);
  }
}

// ---------------------------------------------------------------------------
void App::draw() {
  // SDL's software renderer samples nearest half a texel off.
  begin_frame(std::string_view(SDL_GetRendererName(renderer_)) != SDL_SOFTWARE_RENDERER);
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::Begin("Venture shell", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  // Keep zero spacing between the integrated titlebar, sidebar, and content panes.
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});

  if (options_.launch_requested) {
    draw_update();
    ImGui::PopStyleVar();
    ImGui::End();
    return;
  }

  // The on-device smoke tour only visits pages. An installed title is
  // required for the three game tabs. No preferences are edited.
  const bool tour = options_.smoke_view == "standalone-tour";
  if (tour) {
    // Idle frames and a suspended Android window can skip timed steps.
    // Advance only after each requested page has actually drawn.
    smoke_pages_.title |= show_titlebar() && vp->WorkSize.x > vp->WorkSize.y;
    if (!smoke_pages_.game_settings) request_motion();
    if (!smoke_pages_.settings) page_ = 2;
    else if (!smoke_pages_.controls) page_ = 5;
    else if (!smoke_pages_.game_settings) {
      page_ = 0;
      if (selected_.empty()) {
        for (const auto& install : installs_) {
          if (!install.complete || install.plan.pinned || !game(install.id())) continue;
          select(install.id());
          break;
        }
      }
      game_tab_ = !smoke_pages_.mods ? GameTab::mods
                : !smoke_pages_.game_controls ? GameTab::controls : GameTab::settings;
    } else {
      page_ = 0;
      selected_.clear();
    }
  }
  const float top_h = show_titlebar() ? s(kTitlebarHeight) : 0.f;
  const float body_h = std::max(1.f, vp->WorkSize.y - top_h);
  if (show_titlebar()) draw_titlebar();

  const auto jobs = downloads_->snapshot();
  draw_sidebar(jobs);
  ImGui::SameLine(0, 0);

  const float content_w = std::max(1.f, vp->WorkSize.x - sidebar_width_);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(32), s(22)});
  ImGui::BeginChild("Content", {content_w, body_h}, ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {s(10), s(10)});
  if (!(page_ == 0 && selected_.empty())) smooth_scroll();

  // Detect view transitions (top-level page switches and Library <-> Game drill-in).
  const bool in_game = (page_ == 0 && !selected_.empty());
  const bool had_view = (last_view_page_ >= 0);
  if (had_view && (last_view_page_ != page_ || (page_ == 0 && last_view_selected_ != selected_))) {
    const bool was_library = (last_view_page_ == 0 && last_view_selected_.empty());
    const bool was_game = (last_view_page_ == 0 && !last_view_selected_.empty());
    if (was_library && in_game) {
      view_transition_ = ViewTransition::forward;
      game_tab_ = GameTab::about;
      game_tab_floor_h_ = 0.f;
      ImGui::SetScrollY(0.f);
    } else if (was_game && page_ == 0 && selected_.empty()) {
      view_transition_ = ViewTransition::back;
      game_tab_floor_h_ = 0.f;
    } else {
      view_transition_ = ViewTransition::page;
      if (in_game) {
        game_tab_ = GameTab::about;
        game_tab_floor_h_ = 0.f;
      }
      if (!(page_ == 0 && selected_.empty())) ImGui::SetScrollY(0.f);
    }
    view_transition_start_ = options_.screenshot.empty() ? wall_time() : -10.0;
  }
  last_view_page_ = page_;
  last_view_selected_ = selected_;

  float view_eased = 1.f;
  if (view_transition_ != ViewTransition::none && view_transition_start_ >= 0.0) {
    const double dur = view_transition_ == ViewTransition::back ? 0.13 : 0.155;
    const float raw = float((wall_time() - view_transition_start_) / dur);
    if (raw < 1.f) {
      view_eased = ease_out(raw);
      request_motion();
    } else {
      view_transition_ = ViewTransition::none;
    }
  }
  if (view_eased < 0.999f && view_transition_ != ViewTransition::back) {
    const float rise = (view_transition_ == ViewTransition::forward ? s(10) : s(7)) * (1.f - view_eased);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + rise);
  }
  const ImVec2 content_rect_min = ImGui::GetWindowPos();
  const ImVec2 content_rect_max{content_rect_min.x + ImGui::GetWindowWidth(),
                                content_rect_min.y + ImGui::GetWindowHeight()};

  // Reset banner dismissal if Steam synced or the pending reason changed.
  if (!steam_pending_ || steam_pending_reason_ != steam_banner_reason_) {
    steam_banner_dismissed_ = false;
    steam_banner_reason_ = steam_pending_reason_;
  }
  if (steam_pending_ && settings_.add_games_to_steam && page_ != 2 && !steam_banner_dismissed_) {
    begin_card("steam-pending", ImGui::GetContentRegionAvail().x, {16, 10});
    float y = ImGui::GetCursorPosY();
    float right = ImGui::GetWindowContentRegionMax().x;
    const float row_h = s(34);
    ImVec2 bp = ImGui::GetCursorScreenPos();
    ImDrawList* bdl = ImGui::GetWindowDrawList();
    float tx = bp.x;
    const float icon_sz = std::round(s(16));
    if (SDL_Texture* mark = steam_logo(int(icon_sz))) {
      const float cy = std::round(bp.y + row_h * 0.5f);
      draw_image(bdl, ImTextureID(reinterpret_cast<uintptr_t>(mark)), {std::round(tx), cy - icon_sz * 0.5f},
                 {std::round(tx) + icon_sz, cy + icon_sz * 0.5f}, {0, 0}, {1, 1}, color::text2);
      tx += icon_sz + s(12);
    }
    const std::string pending =
        steam_pending_games_ > 0
            // i18n: Banner shown while Steam is running and Venture has shortcuts waiting to sync; {0} is how many games.
            ? trn("{0} game will appear in Steam after it restarts.",
                  "{0} games will appear in Steam after it restarts.", steam_pending_games_)
            // i18n: Banner shown while Steam is running and removed shortcuts are waiting to clear.
            : std::string(tr("Steam shortcuts will update after Steam restarts."));
    const char* btn_text = steam_restart_ ? tr("Waiting for Steam to close") : tr("Restart Steam");
    const std::string label = std::string(btn_text) + "##pending";
    const float bw = std::max(s(144), button_width(btn_text));
    const float dismiss_w = s(30);
    const float right_screen = ImGui::GetWindowPos().x + right;
    const float text_max = std::max(s(100), right_screen - tx - bw - dismiss_w - s(24));
    draw_text(bdl, fonts().regular, kSmall + 0.5f,
              {std::round(tx), text_y(fonts().regular, kSmall + 0.5f, bp.y, row_h)}, color::text,
              ellipsize(fonts().regular, kSmall + 0.5f, pending, text_max));
    ImGui::SetCursorPos({right - bw - dismiss_w - s(8), y});
    if (button(label.c_str(), 0, Tone::secondary, {bw, row_h}, !steam_restart_)) restart_steam();
    ImGui::SetCursorPos({right - dismiss_w, y + (row_h - dismiss_w) * 0.5f});
    // i18n: Tooltip on the close button that hides the Steam restart banner for this session.
    if (icon_button("dismiss-steam-banner", icons::cancel, tr("Dismiss"), 30)) steam_banner_dismissed_ = true;
    end_card();
    gap(16);
  }

  if (page_ == 0 && !selected_.empty())
    draw_game_page(jobs);
  else
    switch (page_) {
      case 0: draw_library(jobs); break;
      case 1: draw_downloads(jobs); break;
      case 2: draw_settings(); smoke_pages_.settings |= tour; break;
      case 3: draw_account(); break;
      case 4: draw_import(); break;
      case 5: draw_controls(); smoke_pages_.controls |= tour; break;
    }
  if (!(page_ == 0 && selected_.empty())) {
    const float sy = ImGui::GetScrollY();
    if (sy > 1.f) {
      // In a child made after the page: ImGui draws a card's background into the
      // page's draw list but the card's rows into the card's own, which comes
      // later, so a fade on the page's list shaded the cards but not their controls.
      const ImVec2 wp = ImGui::GetWindowPos();
      const ImVec2 size{ImGui::GetWindowWidth(), s(21)};
      ImGui::SetCursorScreenPos(wp);
      ImGui::BeginChild("##scroll-fade", size, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoSavedSettings);
      ImDrawList* fade = ImGui::GetWindowDrawList();
      fade->PushClipRect(wp, {wp.x + size.x, wp.y + size.y}, false);
      scroll_edge_fade(fade, wp, size.x, sy, color::bg);
      fade->PopClipRect();
      ImGui::EndChild();  // at the top of the view: the page's size is unchanged
    }
  }
  draw_uninstall();
  draw_texture_warning();
  draw_android_2d();
  draw_experimental_switch();
  draw_flatpak_steamvr();
  draw_share_folder();
  draw_save_import();
  draw_save_backups();
  draw_save_export();
  draw_store_link();
  draw_cancel_download();
  draw_report();
  draw_headset_check();
  draw_update();
  draw_remove_account();
  draw_install_ask();
  draw_import_ask();
  ImGui::PopStyleVar();  // Content ItemSpacing
  ImGui::EndChild();
  if (view_eased < 0.995f && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    ImDrawList* fdl = ImGui::GetForegroundDrawList();
    fdl->PushClipRect(content_rect_min, content_rect_max, true);
    fdl->AddRectFilled(content_rect_min, content_rect_max, color::alpha(color::bg, (1.f - view_eased) * 0.88f));
    fdl->PopClipRect();
  }
  ImGui::PopStyleVar();  // Venture shell ItemSpacing
  ImGui::End();
  draw_toast();
  draw_chrome();
}

// Integrated desktop titlebar: sidebar collapse toggle, compact brand mark,
// subtle experimental tag on pre-releases, draggable caption, and window buttons.
void App::draw_titlebar() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const float bar_h = s(kTitlebarHeight);
  const float bar_w = vp->WorkSize.x;
  const bool maximized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;

  ImGui::PushStyleColor(ImGuiCol_ChildBg, color::bg);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
  ImGui::BeginChild("Titlebar", {bar_w, bar_h}, ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar(2);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetWindowPos();

  // Left cluster: sidebar collapse button centered cleanly over the sidebar icon rail,
  // followed by compact Venture logo + wordmark (+ amber EXPERIMENTAL pill on pre-releases).
  const float toggle_w = s(32), toggle_h = s(28);
  const ImVec2 toggle_pos{origin.x + s(15), origin.y + std::round((bar_h - toggle_h) * 0.5f)};
  ImGui::SetCursorScreenPos(toggle_pos);
  if (ImGui::InvisibleButton("##sidebar-toggle", {toggle_w, toggle_h})) toggle_sidebar();
  const bool tog_hov = ImGui::IsItemHovered();
  const bool tog_held = ImGui::IsItemActive();
  if (tog_hov) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    // i18n: Tooltip of the titlebar button that expands or collapses the left sidebar.
    tooltip(settings_.sidebar_collapsed ? tr("Expand sidebar") : tr("Collapse sidebar"), TooltipSide::bottom, "Ctrl+B");
  }
  const float tog_t = anim("tb-toggle-hov", tog_hov ? 1.f : 0.f, 22);
  const float tog_p = anim("tb-toggle-press", tog_held ? 1.f : 0.f, 34);
  if (tog_t > 0.01f || tog_p > 0.01f) {
    const float ins = s(0.6f) * tog_p;
    dl->AddRectFilled({toggle_pos.x + ins, toggle_pos.y + ins},
                      {toggle_pos.x + toggle_w - ins, toggle_pos.y + toggle_h - ins},
                      color::alpha(color::surface_hi, std::max(tog_t, tog_p)), toggle_h * 0.5f);
  }
  draw_sidebar_icon(dl, {toggle_pos.x + toggle_w * 0.5f, toggle_pos.y + toggle_h * 0.5f}, 15.f,
                    settings_.sidebar_collapsed, color::mix(color::text2, color::text, tog_t));

  // Track interactive bounds on the left so SDL_SetWindowHitTest never drags on them.
  float left_ctrl_end = (toggle_pos.x - origin.x) + toggle_w + s(4);

  // Subtle vertical separator aligned with the collapsed sidebar edge.
  const float sep_x = origin.x + std::round(s(62)) - std::max(1.f, std::round(s(1)));
  vline(dl, sep_x, origin.y + s(11), origin.y + bar_h - s(11), color::stroke);

  // Compact Venture logo + wordmark.
  const float mark_sz = std::round(s(18));
  const ImVec2 mark_pos{std::round(sep_x + s(12)), std::round(origin.y + (bar_h - mark_sz) * 0.5f)};
  if (SDL_Texture* mark = logo(int(mark_sz)))
    draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(mark)), mark_pos,
               {mark_pos.x + mark_sz, mark_pos.y + mark_sz});
  const float title_x = std::round(mark_pos.x + mark_sz + s(8));
  const float title_size = kSmall + 1.f;
  draw_text(dl, fonts().semibold, title_size, {title_x, text_y(fonts().semibold, title_size, origin.y, bar_h)},
            color::text, "Venture");

  if (update::prerelease(version_)) {
    // i18n: Tag beside the Venture name in the titlebar on a pre-release (experimental) build. Short, in capitals.
    const char* tag = tr("EXPERIMENTAL");
    const float tag_size = 10.5f;
    const ImVec2 title_sz = measure(fonts().semibold, title_size, "Venture");
    const ImVec2 tag_sz = measure(fonts().semibold, tag_size, tag);
    const float bh = std::round(s(18));
    const float bw = std::round(tag_sz.x + s(14));
    const ImVec2 b0{std::round(title_x + title_sz.x + s(9)), std::round(origin.y + (bar_h - bh) * 0.5f)};
    const ImVec2 b1{b0.x + bw, b0.y + bh};
    dl->AddRectFilled(b0, b1, color::warning, bh * 0.5f);
    draw_text(dl, fonts().semibold, tag_size,
              {std::round(b0.x + (bw - tag_sz.x) * 0.5f), caps_y(fonts().semibold, tag_size, b0.y, bh)},
              color::on_selected, tag);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(b0, b1))
      tooltip_for(b0, b1,
                  // i18n: Tooltip on the titlebar's EXPERIMENTAL tag. {0} is the version, such as 0.3.0-alpha.2.
                  trf("Experimental build {0}. Pre-releases bring new features first and may have bugs. Settings > "
                      "Updates chooses which releases Venture offers.",
                      version_),
                  TooltipSide::bottom);
  }

  if (!client_side_decorations()) {
    hline(dl, origin.x, origin.x + bar_w, origin.y + bar_h - std::max(1.f, std::round(s(1))), color::stroke);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    return;
  }
  // Right cluster: smooth native-feeling window controls (minimize, maximize/restore, close).
  const ImVec2 btn{s(46), bar_h};
  const float controls_x = origin.x + bar_w - 3 * btn.x;
  ImGui::SetCursorScreenPos({controls_x, origin.y});
  const float stroke_w = std::max(1.f, std::round(s(1.1f)));
  const float g = std::round(s(4.5f));
  auto window_button = [&](const char* id, ImU32 hover_bg, ImU32 hover_fg) {
    ImVec2 a = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, btn);
    bool hov = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    float t = anim(ImGui::GetItemID(), hov ? 1.f : 0.f, 26);
    float p = anim(ImGui::GetItemID() ^ 0x2F6E2B1u, held ? 1.f : 0.f, 36);
    if (t > 0.01f || p > 0.01f)
      dl->AddRectFilled(a, {a.x + btn.x, a.y + btn.y},
                        color::alpha(color::mix(hover_bg, IM_COL32(0, 0, 0, 255), 0.14f * p), std::max(t, p)));
    ImGui::SameLine(0, 0);
    ImU32 fg = color::mix(color::text2, hover_fg, t);
    return std::tuple{clicked, ImVec2{std::round(a.x + btn.x * 0.5f), std::round(a.y + btn.y * 0.5f)}, fg};
  };
  {
    auto [clicked, c, fg] = window_button("##minimize", color::surface_hi, color::text);
    dl->AddLine({c.x - g, c.y}, {c.x + g, c.y}, fg, stroke_w);
    if (clicked) SDL_MinimizeWindow(window_);
  }
  {
    auto [clicked, c, fg] = window_button("##maximize", color::surface_hi, color::text);
    if (maximized) {
      const float off = std::round(s(2));
      dl->AddRect({c.x - g + off, c.y - g}, {c.x + g, c.y + g - off}, fg, s(1), 0, stroke_w);
      dl->AddRectFilled({c.x - g, c.y - g + off}, {c.x + g - off, c.y + g}, color::bg, s(1));
      dl->AddRect({c.x - g, c.y - g + off}, {c.x + g - off, c.y + g}, fg, s(1), 0, stroke_w);
    } else {
      dl->AddRect({c.x - g, c.y - g}, {c.x + g, c.y + g}, fg, s(1.5f), 0, stroke_w);
    }
    if (clicked) maximized ? SDL_RestoreWindow(window_) : SDL_MaximizeWindow(window_);
  }
  {
    auto [clicked, c, fg] = window_button("##close", IM_COL32(196, 43, 28, 255), IM_COL32_WHITE);
    dl->AddLine({c.x - g, c.y - g}, {c.x + g, c.y + g}, fg, stroke_w);
    dl->AddLine({c.x - g, c.y + g}, {c.x + g, c.y - g}, fg, stroke_w);
    if (clicked) {
      SDL_Event close{};
      close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
      close.window.windowID = SDL_GetWindowID(window_);
      SDL_PushEvent(&close);
    }
  }

  hline(dl, origin.x, origin.x + bar_w, origin.y + bar_h - std::max(1.f, std::round(s(1))), color::stroke);
  ImGui::EndChild();
  ImGui::PopStyleColor();

  const ImVec2 size = ImGui::GetIO().DisplaySize;  // pixels, like the hit test's points
  const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
  titlebar_controls_ = {0.f, 0.f, left_ctrl_end, bar_h};
  chrome_ = {int(size.x), int(size.y), maximized, bar_h, s(6),
             {controls_x - vp->Pos.x, origin.y - vp->Pos.y, 3 * btn.x, btn.y}, any_popup};
}

// Chrome hit-test data is updated by draw_titlebar() directly inside the shell.
void App::draw_chrome() {}

// Notices appear as a toast at the bottom of the window and fade out after a
// few seconds unless the pointer rests on them.
void App::draw_toast() {
  double now = wall_time();
  if (notice_ != toast_) {
    toast_ = notice_;
    toast_since_ = now;
  }
  ImGuiViewport* vp = ImGui::GetMainViewport();
  float shown = spring("toast-visible", toast_.empty() ? 0.f : 1.f, 0.16f);
  if (shown < 0.01f && toast_.empty()) return;
  static std::string last;  // keeps the text while it fades out
  if (!toast_.empty()) last = toast_;
  float max_w = std::min(s(620), vp->WorkSize.x - sidebar_width_ - s(64));
  ImVec2 ts = measure(fonts().regular, kBody, last, max_w - s(84));
  ImVec2 size{std::min(max_w, ts.x + s(84)), ts.y + s(30)};
  ImVec2 pos{vp->WorkPos.x + sidebar_width_ + (vp->WorkSize.x - sidebar_width_ - size.x) * 0.5f,
             vp->WorkPos.y + vp->WorkSize.y - size.y - s(24) + (1 - shown) * s(18)};
  // The window also holds the shadow around the toast: drawn past a window
  // the size of the toast, the shadow was cut off at its edges and only showed
  // as dark square corners behind the rounded ones.
  const ImVec2 lo{s(16), s(8)}, hi{s(16), s(24)};
  ImGui::SetNextWindowPos({pos.x - lo.x, pos.y - lo.y});
  ImGui::SetNextWindowSize({size.x + lo.x + hi.x, size.y + lo.y + hi.y});
  ImGui::SetNextWindowBgAlpha(0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::Begin("##toast", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
  ImGui::PopStyleVar(2);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p{ImGui::GetWindowPos().x + lo.x, ImGui::GetWindowPos().y + lo.y};
  ImVec2 q{p.x + size.x, p.y + size.y};
  soft_shadow(dl, p, q, s(12), s(18), 0.65f * shown);
  dl->AddRectFilled(p, q, color::alpha(color::surface_top, shown), s(12));
  dl->AddRect(p, q, color::alpha(color::stroke, shown), s(12), 0, std::max(1.f, std::round(s(1))));
  draw_text(dl, fonts().regular, kBody, {std::round(p.x + s(20)), std::round(p.y + s(15))}, color::alpha(color::text, shown),
            last, max_w - s(84));
  ImGui::SetCursorScreenPos({q.x - s(44), p.y + (size.y - s(30)) * 0.5f});
  if (icon_button("dismiss-toast", icons::cancel, nullptr, 30)) notice_.clear();
  bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseHoveringRect(p, q);
  ImGui::End();
  if (hovered) toast_since_ = now;
  if (!toast_.empty() && now - toast_since_ > 7.0) notice_.clear();
}

void App::draw_sidebar(const std::vector<download::Job>& jobs) {
  constexpr float kExpandedW = 212.f, kCollapsedW = 62.f;
  const float w_unscaled = spring("sidebar-width", settings_.sidebar_collapsed ? kCollapsedW : kExpandedW, 0.14f);
  const float expand = std::clamp((w_unscaled - kCollapsedW) / (kExpandedW - kCollapsedW), 0.f, 1.f);
  const float text_alpha = std::clamp((expand - 0.18f) / 0.65f, 0.f, 1.f);
  const bool collapsed = settings_.sidebar_collapsed;
  sidebar_width_ = std::round(s(w_unscaled));

  const float top_h = show_titlebar() ? s(kTitlebarHeight) : 0.f;
  const float body_h = std::max(1.f, ImGui::GetMainViewport()->WorkSize.y - top_h);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, color::bg);
  // With the in-app titlebar the first row's label shares the page titles'
  // baseline (page_title in the content pane, whose top padding is 22),
  // worked out with the same rounding so they stay level at every scale.
  float rail_pad = s(10);
  if (show_titlebar()) {
    const float title_base = baseline(fonts().semibold, kDisplay, text_y(fonts().semibold, kDisplay, s(22), s(kHeaderHeight)));
    const float label_base = baseline(fonts().semibold, kBody, text_y(fonts().semibold, kBody, 0, s(40)));
    // A few pixels lower than the shared baseline reads as level beside the
    // titles' much larger type.
    rail_pad = std::round(title_base - label_base + s(3));
  }
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(10), rail_pad});
  ImGui::BeginChild("Sidebar", {sidebar_width_, body_h}, ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, s(4)});
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 win_pos = ImGui::GetWindowPos();
  const float win_h = ImGui::GetWindowHeight();

  // When the OS frames the window without an in-app titlebar,
  // keep the sidebar collapse toggle tucked cleanly at the top of the rail.
  if (!show_titlebar()) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = s(38);
    if (ImGui::InvisibleButton("##sidebar-toggle-rail", {w, h})) toggle_sidebar();
    const bool hov = ImGui::IsItemHovered();
    if (hov) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      tooltip(collapsed ? tr("Expand sidebar") : tr("Collapse sidebar"), TooltipSide::right, "Ctrl+B");
    }
    const float t = anim("rail-toggle-hov", hov ? 1.f : 0.f, 22);
    if (t > 0.01f) dl->AddRectFilled(p, {p.x + w, p.y + h}, color::alpha(color::surface, t), h * 0.5f);
    draw_sidebar_icon(dl, {p.x + s(21), p.y + h * 0.5f}, 15.f, collapsed, color::mix(color::text2, color::text, t));
    if (text_alpha > 0.02f)
      draw_text(dl, fonts().semibold, kBody, {std::round(p.x + s(44)), text_y(fonts().semibold, kBody, p.y, h)},
                color::alpha(color::text, text_alpha), "Venture");
    gap(6);
  }

  auto active = std::ranges::count_if(jobs, &download::Job::active);

  struct Nav {
    const char* label;
    char32_t glyph;
    int page;
  };
  // i18n: Sidebar pages.
  const Nav nav[] = {{tr("Library"), icons::library, 0},
                     {tr("Downloads"), icons::download, 1},
                     {tr("Import"), icons::package, 4},
                     {tr("Controls"), icons::game, 5},
                     {tr("Settings"), icons::settings, 2}};
  const float icon_offset = s(21);  // fixed center x so icons stay dead-still while collapsing
  for (const auto& item : nav) {
    if (item.page == 5 && !shows(Feature::controls)) continue;
    ImGui::PushID(item.page);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = s(40);
    if (ImGui::InvisibleButton("##nav", {w, h})) {
      page_ = item.page;
      if (item.page == 0) selected_.clear();
    }
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    // Only Downloads counts: the Library's Updates filter already says how many games have one.
    const size_t badge_count = item.page == 1 ? size_t(active) : 0;
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (collapsed) {
        if (badge_count)
          tooltip(std::string(item.label) + "  \xC2\xB7  " + std::to_string(badge_count), TooltipSide::right);
        else
          tooltip(item.label, TooltipSide::right);
      }
    } else if (collapsed && options_.smoke_view == "library-collapsed-tip" && item.page == 0) {
      tooltip(item.label, TooltipSide::right);
    }
    bool current = page_ == item.page;
    float t = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 22);
    float sel = anim(ImGui::GetID("selected"), current ? 1.f : 0.f, 20);
    float press = anim(ImGui::GetID("press"), held ? 1.f : 0.f, 34);
    const float ins = s(0.6f) * press;
    ImVec2 dp{p.x + ins, p.y + ins}, dq{p.x + w - ins, p.y + h - ins};
    const float pill_r = (dq.y - dp.y) * 0.5f;
    ImU32 rest = color::alpha(color::surface, t);
    if (t > 0.01f || sel > 0.01f)
      dl->AddRectFilled(dp, dq, color::mix(rest, color::selected, sel), pill_r);
    ImU32 fg = color::mix(color::mix(color::text2, color::text, t), color::on_selected, sel);
    draw_glyph(dl, item.glyph, kBody + 1, {p.x + icon_offset, p.y + h * 0.5f}, fg);
    if (text_alpha > 0.02f) {
      const float tx = std::round(p.x + s(fonts().icons ? 46 : 16));
      const float avail_text = std::max(0.f, p.x + w - tx - (badge_count ? s(38) : s(12)));
      if (avail_text > s(8)) {
        dl->PushClipRect({tx, p.y}, {p.x + w - s(8), p.y + h}, true);
        draw_text(dl, fonts().semibold, kBody, {tx, text_y(fonts().semibold, kBody, p.y, h)},
                  color::alpha(fg, text_alpha), ellipsize(fonts().semibold, kBody, item.label, avail_text));
        dl->PopClipRect();
      }
    }
    if (badge_count) {
      std::string count = std::to_string(badge_count);
      if (text_alpha > 0.2f) {
        ImVec2 cs = measure(fonts().semibold, kLabel, count);
        float bw = std::max(s(22), cs.x + s(12)), bh = s(22);
        ImVec2 b0{std::round(p.x + w - bw - s(10)), std::round(p.y + (h - bh) * 0.5f)};
        dl->AddRectFilled(b0, {b0.x + bw, b0.y + bh}, color::alpha(color::accent, text_alpha), bh * 0.5f);
        draw_text(dl, fonts().semibold, kLabel,
                  {std::round(b0.x + (bw - cs.x) * 0.5f), text_y(fonts().semibold, kLabel, b0.y, bh)},
                  color::alpha(IM_COL32_WHITE, text_alpha), count);
      }
      if (text_alpha < 0.8f) {
        const float mini_a = 1.f - text_alpha;
        const ImU32 ring = color::mix(color::bg, color::selected, sel);
        ImVec2 bc{p.x + icon_offset + s(9), p.y + s(10)};
        dl->AddCircleFilled(bc, s(4.5f), color::alpha(color::accent_hi, mini_a), 0);
        dl->AddCircle(bc, s(4.5f), color::alpha(ring, mini_a), 0, std::max(1.f, std::round(s(1.2f))));
      }
    }
    ImGui::PopID();
  }

  // Keep Donate and the account pinned when an update appears.
  const float block_h = s(56), row_h = s(40);
  const float rows_h = update_ ? 2 * row_h : row_h;
  const float bottom_y =
      std::max(ImGui::GetCursorPosY() + s(16), std::round(win_h - block_h - s(4) - rows_h - s(10)));
  ImGui::SetCursorPosY(bottom_y);
  const ImVec2 rule = ImGui::GetCursorScreenPos();
  hline(dl, std::round(rule.x + s(6)), std::round(rule.x + ImGui::GetContentRegionAvail().x - s(6)),
        std::round(rule.y));
  auto footer_row = [&](float y, bool is_update) {
    ImGui::SetCursorPosY(y);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = row_h;
    // i18n: Actions at the bottom of the sidebar.
    const char* label = is_update ? tr("Update available") : tr("Donate");
    if (ImGui::InvisibleButton(is_update ? "##update-available" : "##donate", {w, h})) {
      if (is_update)
        update_->show_dialog = true;
      else
        action([] { open_url(kDonate); });
    }
    const ImGuiID row_id = ImGui::GetItemID();
    bool hovered = ImGui::IsItemHovered();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      // i18n: Tooltip of the Donate row at the bottom of the sidebar.
      tooltip(is_update ? label : tr("Donate on Ko-fi"), TooltipSide::right);
    }
    float t = anim(row_id, hovered ? 1.f : 0.f, 22);
    if (t > 0.01f) dl->AddRectFilled(p, {p.x + w, p.y + h}, color::alpha(color::surface, t), h * 0.5f);
    ImU32 fg = color::mix(is_update ? color::accent_text : color::text2, color::text, t);
    ImVec2 c{p.x + icon_offset, std::round(p.y + h * 0.5f)};
    if (is_update) {
      draw_glyph(dl, icons::update, kBody + 1, c, fg);
    } else {
      float m = std::round(s(17));
      // The outlined heart reads right of centre beside the filled avatar.
      c.x -= s(1);
      if (SDL_Texture* mark = heart(int(m), true))
        draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(mark)), {c.x - m * 0.5f, c.y - m * 0.5f},
                   {c.x + m * 0.5f, c.y + m * 0.5f}, {0, 0}, {1, 1}, color::mix(fg, kDonateHeart, t));
    }
    if (text_alpha > 0.02f) {
      const float tx = std::round(p.x + s(46));
      const float avail_text = std::max(0.f, p.x + w - tx - s(10));
      if (avail_text > s(8))
        draw_text(dl, fonts().semibold, kBody, {tx, text_y(fonts().semibold, kBody, p.y, h)},
                  color::alpha(fg, text_alpha), ellipsize(fonts().semibold, kBody, label, avail_text));
    }
  };
  if (update_) footer_row(bottom_y + s(10), true);
  footer_row(bottom_y + s(10) + rows_h - row_h, false);
  ImGui::SetCursorPosY(bottom_y + s(10) + rows_h + s(4));
  {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = block_h;
    const AccountView* current = session_ ? account(account_key_) : nullptr;
    AccountView fallback{account_key_, session_ ? session_->alias : "", session_ ? session_->display_name : ""};
    const AccountView* shown = current ? current : session_ ? &fallback : nullptr;
    std::string name = shown ? account_name(*shown) : tr("Sign in");
    // i18n: Under the account name at the bottom of the sidebar.
    std::string state = !session_          ? tr("Connect your Meta account")
                        : options_.offline ? tr("Offline")
                        : accounts_.size() > 1 ? trn("{0} account", "{0} accounts", accounts_.size())
                                               : tr("Meta account");
    if (ImGui::InvisibleButton("##account", {w, h})) page_ = 3;
    bool hovered = ImGui::IsItemHovered();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (collapsed) tooltip(name + "\n" + state, TooltipSide::right);
    }
    const bool active_page = page_ == 3;
    float hov_t = anim(ImGui::GetID("account-hover"), hovered ? 1.f : 0.f, 22);
    float sel_t = anim(ImGui::GetID("account-sel"), active_page ? 1.f : 0.f, 20);
    // Expanded: subtle rounded surface row; collapsed: crisp white circular outline around the avatar.
    const float bg_a = std::max(hov_t, sel_t) * expand;
    if (bg_a > 0.01f) dl->AddRectFilled(p, {p.x + w, p.y + h}, color::alpha(color::surface, bg_a), s(14));
    ImVec2 c{p.x + icon_offset, p.y + h * 0.5f};
    const float av_r = s(16);
    avatar(dl, c, av_r, shown, false, kSmall);
    const float ring_a = std::max(sel_t, hov_t * 0.65f * (1.f - expand));
    if (ring_a > 0.01f)
      dl->AddCircle(c, av_r + s(3), color::alpha(color::selected, ring_a), 0, s(2));
    if (session_) {
      const ImU32 dot_col = (current && current->needs_reauth) ? color::warning
                            : options_.offline                 ? color::text3
                                                               : color::positive;
      const ImU32 halo = color::mix(color::bg, color::surface, bg_a);
      const ImVec2 dc{c.x + s(11.5f), c.y + s(11.5f)};
      dl->AddCircleFilled(dc, s(4.5f), halo, 0);
      status_dot(dl, dc, 3.0f, dot_col);
    }
    if (text_alpha > 0.02f) {
      const float tx = std::round(p.x + s(46));
      const float name_w = std::max(0.f, p.x + w - tx - s(10));
      if (name_w > s(8)) {
        dl->PushClipRect({tx, p.y}, {p.x + w - s(8), p.y + h}, true);
        draw_text(dl, fonts().semibold, kSmall + 1.f,
                  {tx, text_y(fonts().semibold, kSmall + 1.f, c.y - s(9))}, color::alpha(color::text, text_alpha),
                  ellipsize(fonts().semibold, kSmall + 1.f, name, name_w));
        draw_text(dl, fonts().regular, kLabel, {tx, text_y(fonts().regular, kLabel, c.y + s(9))},
                  color::alpha(color::text2, text_alpha), ellipsize(fonts().regular, kLabel, state, name_w));
        dl->PopClipRect();
      }
    }
  }
  // Crisp vertical hairline dividing the sidebar from the content canvas.
  vline(dl, win_pos.x + sidebar_width_ - std::max(1.f, std::round(s(1))), win_pos.y, win_pos.y + win_h, color::stroke);
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
App::LibraryGrid& App::library_grid() {
  if (library_grid_.revision == library_revision_) return library_grid_;
  // These values change on library events, never as a result of scrolling.
  // Keep indices into our own snapshot, not references into a mutable scan.
  LibraryGrid next;
  next.revision = library_revision_;
  next.active_id = library_grid_.active_id;
  struct Installed {
    const library::Install* install;
    uint64_t latest = 0;
  };
  std::unordered_map<std::string, Installed> installs;
  for (const auto& i : installs_) {
    auto [it, added] = installs.try_emplace(i.id(), Installed{&i});
    if (!added && !it->second.install->complete && i.complete) it->second.install = &i;
  }
  for (const auto& g : games_)
    if (auto it = installs.find(g.id); it != installs.end())
      it->second.latest = std::max(it->second.latest, number(Json(g.live_version_code)));
  auto games = visible_games();
  next.tiles.reserve(games.size());
  for (auto& g : games) {
    const bool is_hidden = hidden(g.id);
    const bool listed = !is_hidden || settings_.show_hidden;
    if (is_hidden) ++next.hidden;
    if (listed) ++next.listed;
    auto it = installs.find(g.id);
    const bool local = it != installs.end() && it->second.install->complete;
    const bool pinned = local && update_pinned(g.id);
    bool newer = false;
    if (local) {
      if (listed) ++next.installed;
      auto detail = details_.find(g.id);
      newer = library::newer_build(*it->second.install, detail == details_.end() ? nullptr : &detail->second,
                                   it->second.latest);
      if (listed && newer && !pinned) ++next.updates;
    }
    std::string store = it == installs.end() ? std::string() : it->second.install->plan.store_app_id;
    next.index.emplace(g.id, next.tiles.size());
    const auto* old = library_grid_.find(g.id);
    auto name = lowercase(g.name);
    next.tiles.push_back({std::move(g), std::move(name), std::move(store), is_hidden, local,
                          !local && it != installs.end(), newer, pinned, old ? old->position : GridCardPos{}});
  }
  library_grid_ = std::move(next);
  return library_grid_;
}

void App::draw_library(const std::vector<download::Job>& jobs) {
  auto& grid = library_grid();
  auto& all = grid.tiles;
  const auto hidden_count = grid.hidden;

  // Header: title left; search, sort and refresh at the end of the filter row.
  float top = ImGui::GetCursorPosY();
  page_title(tr("Library"));
  if (!warning_.empty()) {
    ImGui::SameLine(0, s(10));
    ImGui::SetCursorPosY(top + s(kHeaderHeight - 20) * 0.5f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy({s(20), s(20)});
    draw_glyph(ImGui::GetWindowDrawList(), icons::info, kBody, {p.x + s(10), p.y + s(10)}, color::text3);
    if (ImGui::IsItemHovered())
      // i18n: Tooltip of the warning icon beside the Library title; the reason follows.
      tooltip(tr("Meta didn't confirm your full library, so games confirmed earlier are kept. ") + warning_);
  }
  float after_title = top + s(kHeaderHeight);
  const float pad_x = ImGui::GetStyle().WindowPadding.x;
  const float stable_content_w = std::max(s(200), ImGui::GetWindowWidth() - pad_x * 2);
  const float stable_grid_w = std::max(s(200), stable_content_w - ImGui::GetStyle().ScrollbarSize);
  if (!all.empty() || !search_.empty() || hidden_count) {
    // At the end of the filter chips' row, aligned dead-flush with the rightmost
    // card edge (using explicit current-frame width to prevent resize lag).
    // i18n: Library sort orders, after "Sort by: ".
    const char* sorts[] = {tr("Name"), tr("Recently played")};
    const float sort_w = dropdown_width(tr("Sort by: "), sorts, 2);
    float content_w = stable_grid_w;
    float title_w = measure(fonts().semibold, kDisplay, tr("Library")).x + s(warning_.empty() ? 24 : 54);
    const bool can_refresh = refreshing_ || (session_ && !options_.offline);
    float fixed = s(10) + sort_w + (can_refresh ? s(10) + s(38) : 0);
    const bool chips = !all.empty() || hidden_count;
    const float chips_w = chips ? s(hidden_count ? 380 : 240) : title_w;
    bool beside = content_w - chips_w - fixed >= s(200);
    float search_w = std::min(s(260), (beside ? content_w - chips_w : content_w) - fixed);
    float toolbar_w = search_w + fixed;
    if (beside && !chips) search_w = std::max(s(120), search_w - s(header_right_inset())), toolbar_w = search_w + fixed;
    float x = pad_x + stable_grid_w - toolbar_w - (beside && !chips ? s(header_right_inset()) : 0);
    float y = !beside ? after_title + s(10)
              : chips ? after_title + s(kTitleGap) + (s(kChipHeight) - s(38)) * 0.5f
                      : top + s(kHeaderHeight - 38) * 0.5f;
    if (!beside) after_title = y + s(38);
    ImGui::SetCursorPos({beside ? x : pad_x, y});
    search_field("search", tr("Search"), &search_, search_w);
    ImGui::SameLine(0, s(10));
    // i18n: Label in front of the library's sort order ("Sort by: Name").
    dropdown("sort", tr("Sort by: "), sorts, 2, &sort_, sort_w);
    if (can_refresh) {
      ImGui::SameLine(0, s(10));
      if (refreshing_) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy({s(38), s(38)});
        ImGui::SetCursorScreenPos({p.x + s(10), p.y + s(10)});
        spinner(9, color::text2);
      } else if (icon_button("refresh", icons::refresh, nullptr, 38, true, true)) {
        refresh();
      }
    }
  }
  ImGui::SetCursorPosY(after_title + s(kTitleGap));

  // Filter chips; "Updates" appears when installed unpinned games have newer builds.
  size_t updates_count = grid.updates;
  // Match base_job's first base install per library id. Exclude active
  // downloads by walking the queue, even when every game has an update.
  std::unordered_map<std::string, const download::Job*> base_jobs;
  for (const auto& job : jobs) {
    if (!job.sku.empty() || !job.asset_id.empty()) continue;
    const auto id = job.pinned ? meta::version_id(job.app_id, job.binary_id) : job.app_id;
    if (!base_jobs.try_emplace(id, &job).second || !job.active()) continue;
    const auto* tile = grid.find(id);
    if (tile && tile->newer && !tile->pinned && (!tile->hidden || settings_.show_hidden)) --updates_count;
  }
  if (!updates_count) updates_only_ = false;
  if (!all.empty() || hidden_count) {
    // i18n: Library filter chips; {0} is how many games each shows.
    std::string all_label = trf("All  {0}", grid.listed) + "##all";
    std::string installed_label = trf("Installed  {0}", grid.installed) + "##installed";
    // The choice is remembered (settings.json libraryInstalledOnly).
    if (filter_chip(all_label.c_str(), !settings_.installed_only && !updates_only_)) {
      updates_only_ = false;
      action([&] { set_installed_only(false); });
    }
    ImGui::SameLine(0, s(8));
    if (filter_chip(installed_label.c_str(), settings_.installed_only && !updates_only_)) {
      updates_only_ = false;
      action([&] { set_installed_only(true); });
    }
    if (updates_count) {
      ImGui::SameLine(0, s(8));
      // i18n: Library filter chip showing installed games that have an update available; {0} is how many.
      std::string updates_label = trf("Updates  {0}", updates_count) + "##updates";
      if (filter_chip(updates_label.c_str(), updates_only_)) updates_only_ = !updates_only_;
    }
    if (hidden_count) {
      ImGui::SameLine(0, s(8));
      // i18n: Library filter chip that lists the games the player hid; {0} is how many.
      std::string hidden_label = trf("Show hidden  {0}", hidden_count) + "##hidden";
      if (filter_chip(hidden_label.c_str(), settings_.show_hidden))
        action([&] { set_show_hidden(!settings_.show_hidden); });
    }
    // The grid as far below the chips as the chips are below the title.
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + s(2));
  }

  auto& order = grid.order;
  const bool refilter = grid.search != search_ || grid.sort != sort_ ||
                        grid.installed_only != settings_.installed_only || grid.updates_only != updates_only_;
  if (refilter) {
    grid.search = search_;
    grid.sort = sort_;
    grid.installed_only = settings_.installed_only;
    grid.updates_only = updates_only_;
    order.clear();
    order.reserve(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
      const auto& tile = all[i];
      if (tile.hidden && !settings_.show_hidden) continue;
      if (updates_only_ ? !tile.newer || tile.pinned : settings_.installed_only && !tile.installed) continue;
      if (search_.empty() || search::matches(search_, tile.game.name)) order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](size_t left, size_t right) {
      const auto& a = all[left];
      const auto& b = all[right];
      if (sort_ && a.game.recent != b.game.recent) return a.game.recent > b.game.recent;
      // Installed games first when nothing was played yet, like the headset.
      if (sort_ && a.installed != b.installed) return a.installed;
      return a.sort_name < b.sort_name;
    });
    grid.active = SIZE_MAX;
    if (!grid.active_id.empty()) {
      auto it = std::ranges::find_if(order, [&](size_t i) { return all[i].game.id == grid.active_id; });
      if (it != order.end()) grid.active = size_t(it - order.begin());
    }
  }

  const float grid_w = stable_grid_w;
  const float gap_x = std::round(s(20)), gap_y = std::round(s(22));
  const float min_card = s(236);
  int columns = std::max(1, int((grid_w + gap_x) / (min_card + gap_x)));
  if (library_columns_ > 0 && std::abs(columns - library_columns_) == 1) {
    // Hysteresis prevents column-count oscillation right on a breakpoint during resize.
    const float boundary = std::max(columns, library_columns_) * (min_card + gap_x) - gap_x;
    if (std::abs(grid_w - boundary) < s(14)) columns = library_columns_;
  }
  const bool cols_changed = library_columns_ > 0 && library_columns_ != columns;
  library_columns_ = columns;
  const float step_x = (grid_w + gap_x) / float(columns);
  const float avg_card_w = (grid_w - gap_x * (columns - 1)) / float(columns);
  const float art_h = std::round(avg_card_w * 9.f / 16.f);
  const float card_h = art_h + std::round(s(58));
  const int rows = int((order.size() + columns - 1) / columns);
  const float pitch = card_h + gap_y;

  // The grid's padding only makes room for the hover ring and lift, so the
  // child starts that much further out and the tiles line up with the title.
  const float ring = s(8);
  const float grid_avail_h = std::max(1.f, ImGui::GetContentRegionAvail().y + ring);
  ImGui::SetCursorPos({pad_x - ring, ImGui::GetCursorPosY() - ring});
  // Supply the full height up front so ImGui clamps the scroll position in
  // this frame, even when a search or resize removes hundreds of rows.
  if (rows)
    ImGui::SetNextWindowContentSize({0, std::round(s(8)) + rows * pitch + s(12)});
  else if (refilter)
    ImGui::SetNextWindowScroll({-1, 0});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {ring, ring});
  ImGui::BeginChild("Game grid", {stable_content_w + ring * 2, grid_avail_h}, ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  smooth_scroll();

  if (order.empty()) {
    gap(80);
    if (refreshing_)
      empty_state(icons::library, tr("Finding your games\xE2\x80\xA6"), "");
    else if (!search_.empty())
      empty_state(icons::search, tr("No results"), "");
    else if (settings_.installed_only)
      empty_state(icons::download, tr("Nothing installed yet"), "");
    else if (hidden_count)
      // i18n: Library empty state when the player hid every game; "Show hidden" is the filter chip.
      empty_state(icons::hide, tr("All your games are hidden"), tr("Select Show hidden to see them."));
    else if (!session_)
      empty_state(icons::library, tr("No games yet"), tr("Sign in, or import a game."));
    else
      empty_state(icons::library, tr("No games yet"), refresh_error_);
    if (session_ && !refreshing_ && search_.empty() && !settings_.installed_only && !hidden_count && !options_.offline) {
      gap(22);
      float bw = s(200);
      ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - bw) * 0.5f + ImGui::GetCursorPosX());
      if (button(tr("Refresh library"), 0, Tone::primary, {bw, s(44)})) refresh();
    }
    if (!session_ && !refreshing_ && search_.empty()) {
      gap(22);
      float bw = s(200);
      ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - bw) * 0.5f + ImGui::GetCursorPosX());
      if (button(tr("Sign in with Meta"), 0, Tone::primary, {bw, s(44)})) {
        page_ = 3;
        sign_in();
      }
    }
  }

  ImVec2 start = ImGui::GetCursorScreenPos();
  // Room above the first row for a hovered card's lift and focus ring (3.5 + 3 px
  // plus the 2 px stroke), which the scroll region would otherwise clip.
  start = {std::round(start.x), std::round(start.y + s(8))};
  ImDrawList* gdl = ImGui::GetWindowDrawList();
  const int cur_frame = ImGui::GetFrameCount();
  const float dt = std::clamp(ImGui::GetIO().DeltaTime, 1.f / 1000.f, 1.f / 20.f);
  // Include a row on either side for the hover shadow and animated reflow.
  const int first_row = std::clamp(int((gdl->GetClipRectMin().y - start.y) / pitch) - 1, 0, rows);
  const int end_row = std::clamp(int((gdl->GetClipRectMax().y - start.y) / pitch) + 2, 0, rows);
  const size_t first = std::min(order.size(), size_t(first_row) * columns);
  const size_t end = std::min(order.size(), size_t(end_row) * columns);
  // An active pointer grab or popup must still see a release outside the viewport.
  const size_t active = std::exchange(grid.active, SIZE_MAX);
  grid.active_id.clear();
  const bool extra = active < order.size() && (active < first || active >= end);
  for (size_t slot = first; slot < end + extra; ++slot) {
    const size_t i = slot == end ? active : slot;
    auto& tile = all[order[i]];
    const auto& g = tile.game;
    const int col = int(i % size_t(columns)), row = int(i / size_t(columns));
    const float x0 = std::round(col * step_x);
    const float x1 = col == columns - 1 ? std::round(grid_w) : std::round((col + 1) * step_x - gap_x);
    const float card_w = std::max(s(80), x1 - x0);
    const float target_x = x0;
    const float target_y = float(row) * (card_h + gap_y);
    auto& cp = tile.position;
    const bool continuous = cur_frame - cp.last_frame <= 2 && std::abs(cp.y - target_y) < grid_avail_h;
    if (continuous && options_.screenshot.empty() && (cols_changed || cp.last_index != i)) {
      // Smoothly spring-glide cards into their new slots on column reflow, sort, or filter.
      cp.ox = cp.x - target_x;
      cp.oy = cp.y - target_y;
    } else if (!continuous || !options_.screenshot.empty()) {
      cp.ox = cp.oy = cp.vx = cp.vy = 0.f;
    }
    if (std::abs(cp.ox) > 0.2f || std::abs(cp.oy) > 0.2f || std::abs(cp.vx) > 2.f || std::abs(cp.vy) > 2.f) {
      constexpr float kReflowResponse = 0.135f;
      const float omega = 2.0f / kReflowResponse;
      const float e = std::exp(-omega * dt);
      const float nx = (cp.ox + (cp.vx + omega * cp.ox) * dt) * e;
      const float ny = (cp.oy + (cp.vy + omega * cp.oy) * dt) * e;
      cp.vx = (cp.vx - (cp.vx + omega * cp.ox) * omega * dt) * e;
      cp.vy = (cp.vy - (cp.vy + omega * cp.oy) * omega * dt) * e;
      cp.ox = nx;
      cp.oy = ny;
      request_motion();
    } else {
      cp.ox = cp.oy = cp.vx = cp.vy = 0.f;
    }
    cp.x = target_x + cp.ox;
    cp.y = target_y + cp.oy;
    cp.last_frame = cur_frame;
    cp.last_index = i;
    ImVec2 p{start.x + cp.x, start.y + cp.y};
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(g.id.c_str());
    bool clicked = ImGui::InvisibleButton("card", {card_w, card_h});
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    // Test the animated position, including the lifted shadow.
    const float margin = s(24);
    if (!held && !clicked && !ImGui::IsPopupOpen("card-menu") &&
        !ImGui::IsRectVisible({p.x - margin, p.y - margin}, {p.x + card_w + margin, p.y + card_h + margin})) {
      ImGui::PopID();
      continue;
    }
    // Right-click: hide the entry from the library, or bring a hidden one back.
    // --smoke-view library-menu opens it on the first card for screenshots,
    // library-menu-hidden on the first hidden one.
    const bool is_hidden = tile.hidden;
    // --smoke-view library-hover shows the first card hovered (its hide button),
    // library-hover-hidden the first hidden one (its Unhide button).
    static bool smoke_hover = options_.smoke_view.starts_with("library-hover");
    if (smoke_hover && (is_hidden || options_.smoke_view != "library-hover-hidden") &&
        std::exchange(smoke_hover, false))
      smoke_hovered_ = g.id;
    hovered |= smoke_hovered_ == g.id;
    static bool smoke_card_menu = options_.smoke_view.starts_with("library-menu");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
        (smoke_card_menu && (is_hidden || options_.smoke_view != "library-menu-hidden") &&
         std::exchange(smoke_card_menu, false))) {
      ImGui::OpenPopup("card-menu");
      // At the pointer; a smoke run's has no position, so the card's middle.
      card_menu_at_ = ImGui::IsMousePosValid() && ImGui::IsItemClicked(ImGuiMouseButton_Right)
                          ? ImGui::GetIO().MousePos
                          : ImVec2{p.x + card_w * 0.5f, p.y + card_h * 0.4f};
    }
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float t = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 18);
    float press = anim(ImGui::GetID("press"), held ? 1.f : 0.f, 34);
    const bool local = tile.installed;
    bool running = running_.contains(g.id) && running_[g.id].process.active();
    auto found = base_jobs.find(g.id);
    const auto* job = found == base_jobs.end() ? nullptr : found->second;
    bool downloading = job && job->active();
    // An installed game with a newer build: a prominent pill badge in the top-right
    // corner that updates it, plus Update in the right-click menu. Pinned games show
    // a quiet lock mark instead of nagging with update prompts.
    const bool pinned_upd = tile.pinned;
    const bool newer_build = !downloading && tile.newer;
    const bool update = newer_build && !pinned_upd;
    const bool can_update = update && !running && session_ && !options_.offline;

    // Art tile: smooth sub-pixel hover lift with subtle press settle, ambient
    // shadow, crisp resting hairline border, and Horizon-style focus ring.
    float lift = s(3.5f) * t - s(1.2f) * press;
    ImVec2 a0{p.x, p.y - lift}, a1{p.x + card_w, p.y + art_h - lift};
    float r = s(12);
    if (t > 0.01f) soft_shadow(gdl, a0, a1, r, s(20), 0.72f * t);
    ImGui::SetCursorScreenPos(a0);
    art(g.id, {card_w, art_h}, r, 0.035f * t);
    // Subtle hairline border keeps dark artwork crisply separated from the canvas.
    gdl->AddRect(a0, a1, color::alpha(IM_COL32_WHITE, 0.07f + 0.05f * t), r, 0, std::max(1.f, std::round(s(1))));
    if (!local && !downloading) gdl->AddRectFilled(a0, a1, color::alpha(color::bg, 0.40f * (1 - t * 0.6f)), r);
    if (is_hidden)  // shown with "Show hidden": dimmed, with the hidden mark (below)
      gdl->AddRectFilled(a0, a1, color::alpha(color::bg, 0.5f * (1 - t * 0.6f)), r);
    if (t > 0.01f && !downloading) {
      // Gentle bottom scrim on hover so quick-action buttons read cleanly over bright art.
      vertical_fade(gdl, {a0.x, a1.y - s(54)}, a1, IM_COL32(0, 0, 0, 0),
                    color::alpha(IM_COL32(8, 9, 12, 130), t));
    }
    // Top-left, across from the cloud badge: a hidden entry's mark, and on hover
    // the button that hides the entry, or on a hidden one brings it back.
    if (is_hidden || t > 0.01f) {
      ImVec2 c{a0.x + s(22), a0.y + s(22)};
      float cr = s(14);
      ImVec2 m = ImGui::GetIO().MousePos;
      bool over = t > 0.01f && (m.x - c.x) * (m.x - c.x) + (m.y - c.y) * (m.y - c.y) <= (cr + s(2)) * (cr + s(2));
      float ov = anim(ImGui::GetID("hide-over"), over ? 1.f : 0.f, 24);
      float shown = is_hidden ? 1.f : t;
      const float rad = cr + s(1.5f) * ov;
      gdl->AddCircleFilled(c, rad,
                           color::mix(color::alpha(IM_COL32(18, 19, 24, 200), shown), IM_COL32_WHITE, ov), 0);
      gdl->AddCircle(c, rad, color::alpha(color::stroke_hi, shown * (1.f - ov)), 0, std::max(1.f, std::round(s(1))));
      draw_glyph(gdl, is_hidden && t > 0.5f ? icons::view : icons::hide, kSmall, c,
                 color::mix(color::alpha(color::text, shown), color::on_selected, ov));
      if (over) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        tooltip_for({c.x - rad, c.y - rad}, {c.x + rad, c.y + rad},
                    is_hidden ? tr("Unhide") : tr("Hide from library"));
      }
      if (clicked && over) {
        clicked = false;
        action([&] { set_hidden(g.id, !is_hidden); });
      }
    }
    if (downloading) {
      vertical_fade(gdl, {a0.x, a1.y - s(44)}, a1, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 165));
      float frac = job->total ? float(double(job->done) / double(job->total)) : 0.f;
      ImGui::SetCursorScreenPos({a0.x + s(12), a1.y - s(14)});
      progress_bar(frac, {card_w - s(24), s(4)}, !job->total);
    }
    if (!local && !downloading) {  // cloud badge: available to install
      ImVec2 c{a1.x - s(22), a0.y + s(22)};
      gdl->AddCircleFilled(c, s(14), IM_COL32(18, 19, 24, 200), 0);
      gdl->AddCircle(c, s(14), color::stroke_hi, 0, std::max(1.f, std::round(s(1))));
      draw_glyph(gdl, icons::cloud, kSmall, c, color::text);
    }
    if (update) {
      const char* ulabel = tr("Update");
      const ImVec2 uls = measure(fonts().semibold, kLabel, ulabel);
      const float pill_h = s(26);
      const float icon_room = fonts().icons ? s(18) : 0.f;
      const float pill_w = std::round(uls.x + icon_room + s(18));
      const ImVec2 p0{a1.x - s(10) - pill_w, a0.y + s(10)};
      const ImVec2 p1{p0.x + pill_w, p0.y + pill_h};
      ImVec2 m = ImGui::GetIO().MousePos;
      bool over = can_update && t > 0.01f && m.x >= p0.x - s(2) && m.x <= p1.x + s(2) && m.y >= p0.y - s(2) &&
                  m.y <= p1.y + s(2);
      float ov = anim(ImGui::GetID("upd-over"), over ? 1.f : 0.f, 24);
      gdl->AddRectFilled({p0.x, p0.y + s(1.5f)}, {p1.x, p1.y + s(1.5f)}, IM_COL32(0, 0, 0, 95), pill_h * 0.5f);
      gdl->AddRectFilled(p0, p1, color::mix(color::accent, color::selected, ov), pill_h * 0.5f);
      const ImU32 ufg = color::mix(color::on_accent, color::on_selected, ov);
      float ux = p0.x + s(9);
      if (fonts().icons) {
        draw_glyph(gdl, icons::update, kLabel, {ux + s(6), (p0.y + p1.y) * 0.5f}, ufg);
        ux += s(17);
      }
      draw_text(gdl, fonts().semibold, kLabel, {std::round(ux), text_y(fonts().semibold, kLabel, p0.y, pill_h)}, ufg,
                ulabel);
      if (over) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        tooltip_for(p0, p1, tr("Update now"));
      } else if (t > 0.01f && m.x >= p0.x && m.x <= p1.x && m.y >= p0.y && m.y <= p1.y) {
        tooltip_for(p0, p1, tr("Update available"));
      }
      if (clicked && over) {
        clicked = false;
        action([&] { install_for_owner(g); });
      }
    } else if (pinned_upd && !downloading) {
      ImVec2 c{a1.x - s(22), a0.y + s(22)};
      gdl->AddCircleFilled(c, s(14), IM_COL32(18, 19, 24, 200), 0);
      gdl->AddCircle(c, s(14), color::stroke_hi, 0, std::max(1.f, std::round(s(1))));
      draw_glyph(gdl, icons::lock, kSmall, c, newer_build ? color::accent_text : color::text2);
      ImVec2 m = ImGui::GetIO().MousePos;
      if (t > 0.01f && (m.x - c.x) * (m.x - c.x) + (m.y - c.y) * (m.y - c.y) <= s(14) * s(14))
        tooltip_for({c.x - s(14), c.y - s(14)}, {c.x + s(14), c.y + s(14)},
                    newer_build ? tr("Updates pinned (newer version available)") : tr("Updates pinned"));
    }
    if (t > 0.01f) {
      gdl->AddRect({a0.x - s(3), a0.y - s(3)}, {a1.x + s(3), a1.y + s(3)}, color::alpha(color::selected, 0.92f * t),
                   r + s(3), 0, s(2));
      // Quick action: play an installed game, or install one.
      bool can_play = local && !running;
      bool can_install = !local && !downloading && session_ && !options_.offline;
      if (can_play || can_install) {
        ImVec2 c{a1.x - s(28), a1.y - s(28)};
        float cr = s(19);
        ImVec2 m = ImGui::GetIO().MousePos;
        bool over = (m.x - c.x) * (m.x - c.x) + (m.y - c.y) * (m.y - c.y) <= (cr + s(2)) * (cr + s(2));
        float ov = anim(ImGui::GetID("cta-over"), over ? 1.f : 0.f, 24);
        const float rad = cr + s(1.6f) * ov;
        gdl->AddCircleFilled({c.x, c.y + s(2)}, rad, color::alpha(IM_COL32(0, 0, 0, 90), t), 0);
        gdl->AddCircleFilled(c, rad,
                             color::alpha(color::mix(can_play ? color::accent : color::selected,
                                                     can_play ? color::accent_hi : IM_COL32_WHITE, ov),
                                          t), 0);
        draw_glyph(gdl, can_play ? icons::play : icons::download, kBody, {c.x + (can_play ? s(1) : 0), c.y},
                   color::alpha(can_play ? IM_COL32_WHITE : color::on_selected, t));
        if (clicked && over) {
          clicked = false;
          if (can_play)
            action([&] { request_play(g); });
          else
            action([&] { install_for_owner(g); });
        }
      }
    }

    // Caption: name, then one quiet status line (with live indicator dot for active states).
    float ty = std::round(p.y + art_h + std::round(s(12)));
    draw_text(gdl, fonts().semibold, kBody, {std::round(p.x), ty}, color::text,
              ellipsize(fonts().semibold, kBody, g.name, card_w));
    float sy = ty + std::round(s(22));
    std::string status;
    ImU32 status_col = color::text2;
    ImU32 dot_col = 0;
    if (running) {
      status = tr("Playing now");
      status_col = color::positive;
      dot_col = color::positive;
    } else {
      if (downloading) {
        status = job->state == download::State::downloading && job->total
                     // i18n: Status under a library entry; {0} is the percentage done.
                     ? trf("Downloading  {0:.0f}%", 100.0 * double(job->done) / double(job->total))
                     : std::string(state_label(job->state));
        status_col = color::accent_text;
        dot_col = color::accent_text;
      } else if (job && job->state == download::State::paused && !local)
        status = tr("Paused");
      else if (job && job->state == download::State::failed)
        status = tr("Needs attention"), status_col = color::warning, dot_col = color::warning;
      else if (!local)
        status = tile.partial ? tr("Partly downloaded") : tr("Not installed");
      // An update shows as the pill on the cover, not in this line.
      else if (const auto tr_s = g.trial_seconds ? trial(g.id) : library::TrialStatus{}; tr_s.trial)
        status = trial_label(tr_s), status_col = tr_s.ended ? color::warning : color::accent_text;
      else
        status = g.publisher;
      if (is_hidden) {
        // i18n: Status under a library entry the player hid, while hidden entries are shown.
        status = (status.empty() ? std::string() : status + "  \xC2\xB7  ") + tr("Hidden");
        status_col = color::text3;
        dot_col = 0;
      }
    }
    float sx = p.x;
    if (dot_col) {
      status_dot(gdl, {sx + s(4), cap_center(fonts().regular, kSmall, sy)}, 3.0f, dot_col);
      sx += s(12);
    }
    draw_text(gdl, fonts().regular, kSmall, {std::round(sx), sy}, status_col,
              ellipsize(fonts().regular, kSmall, status, card_w - (sx - p.x)));
    if (clicked) select(g.id);
    if (held || ImGui::IsPopupOpen("card-menu")) {
      grid.active = i;
      grid.active_id = g.id;
    }
    ImGui::SetNextWindowPos(card_menu_at_, ImGuiCond_Appearing);
    if (begin_menu("card-menu")) {
      if (update && menu_item(tr("Update"), icons::update, false, can_update))
        action([&] { install_for_owner(g); });
      if (local && meta::version_binary(g.id).empty() &&
          menu_item(pinned_upd ? tr("Unpin updates") : tr("Pin current version"), icons::lock))
        action([&] { set_update_pinned(g.id, !pinned_upd); });
      if (is_hidden ? menu_item(tr("Unhide"), icons::view) : menu_item(tr("Hide from library"), icons::hide))
        action([&] { set_hidden(g.id, !is_hidden); });
      end_menu();
    }
    ImGui::PopID();
  }
  if (!order.empty()) {
    // Fill the adjacent rows only after visible covers have had first choice
    // of the bounded decode queue. Keep them warm for direction changes.
    const float travel = ImGui::GetScrollY() - grid.last_scroll;
    grid.last_scroll = ImGui::GetScrollY();
    // At more than a row per frame, give large covers another two frames
    // to decode in the direction of travel.
    const size_t prefetch_first = size_t(std::max(0, first_row - (travel < -pitch ? 4 : 1))) * columns;
    const size_t prefetch_end = std::min(order.size(), size_t(end_row + (travel > pitch ? 4 : 1)) * columns);
    for (size_t i = prefetch_first; i < prefetch_end; ++i) request_art(all[order[i]].game.id);
    if (options_.smoke_view == "library-end") ImGui::SetScrollY(ImGui::GetScrollMaxY());
  }
  if (const float sy = ImGui::GetScrollY(); sy > 1.f) {
    const ImVec2 wp = ImGui::GetWindowPos();
    scroll_edge_fade(gdl, wp, ImGui::GetWindowWidth(), sy, color::bg);
  }
  ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// The game page's download block: percentage and time left over the bar,
// transferred size and speed under it. Paused progress is drawn muted.
void App::download_progress(const download::Job& job, float width) {
  using download::State;
  bool active = job.active();
  bool measured = job.total && job.state != State::queued && job.state != State::checking;
  float frac = job.total ? float(double(job.done) / double(job.total)) : 0.f;
  float shown = anim(ImGui::GetID(("progress-" + job.app_id).c_str()), frac, 6.f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  p = {std::round(p.x), std::round(p.y)};
  float right = p.x + width, row = s(30), y = p.y;
  // Percentage (or the queue state) with the time left on its line.
  ImFont* lead_font = fonts().semibold;
  float lead_size = measured ? kHeading + 4 : kBody;
  std::string lead = measured ? std::format("{:.0f}%", frac * 100)
                     : job.importing ? std::string(tr("Importing"))
                                     : std::string(state_label(job.state));
  float lead_top = text_y(lead_font, lead_size, y, row);
  draw_text(dl, lead_font, lead_size, {p.x, lead_top}, measured ? color::text : color::text2,
            ellipsize(lead_font, lead_size, lead, width));
  std::string note;
  ImU32 note_col = color::text2;
  // A paused download says so in the badge above.
  if (job.state == State::failed)
    note = tr("Needs attention"), note_col = color::warning;
  else if (job.state == State::downloading && job.bytes_per_second > 0 && job.total > job.done)
    note = time_left(uint64_t(double(job.total - job.done) / job.bytes_per_second));
  if (measured && !note.empty()) {
    // Centered on the percentage's cap height so both read as one line.
    float mid = cap_center(lead_font, lead_size, lead_top);
    float nw = measure(fonts().regular, kSmall, note).x;
    draw_text(dl, fonts().regular, kSmall,
              {std::round(right - nw), std::round(mid - cap_center(fonts().regular, kSmall, 0))}, note_col, note);
  }
  y += row + s(8);
  ImGui::SetCursorScreenPos({p.x, y});
  progress_bar(shown, {width, s(6)}, active && !measured, active ? 0 : color::text3);
  y += s(6);
  // Transferred size and speed under the bar.
  if (measured) {
    y += s(8);
    float h = s(18);
    float top = text_y(fonts().regular, kSmall, y, h);
    draw_text(dl, fonts().regular, kSmall, {p.x, top}, color::text3,
              // i18n: Download progress: {0} done of {1} in all, both sizes such as 1.2 GB.
              trf("{0} of {1}", bytes(job.done), bytes(job.total)));
    if (job.state == State::downloading && job.bytes_per_second > 0) {
      std::string speed = bytes(uint64_t(job.bytes_per_second)) + "/s";
      draw_text(dl, fonts().regular, kSmall, {std::round(right - measure(fonts().regular, kSmall, speed).x), top},
                color::text3, speed);
    }
    y += h;
  }
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, y - p.y});
  if (job.state == State::failed && !job.error.empty()) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    text(fonts().regular, kSmall, color::warning, job.error);
    ImGui::PopTextWrapPos();
  }
}

void App::draw_game_page(const std::vector<download::Job>& jobs) {
  const auto* tile = library_grid().find(selected_);
  if (!tile) {
    selected_.clear();
    return;
  }
  const auto& g = tile->game;
  const auto* local = installed(g.id);
  const auto* partial = installed(g.id, false);
  auto detail = details_.find(g.id);
  bool update = tile->newer && !tile->pinned;
  // --smoke-view running shows a running game's page for screenshots.
  bool running = (running_.contains(g.id) && running_[g.id].process.active()) || options_.smoke_view == "running";
  auto job = download::base_job(jobs, g.id);
  bool downloading = job && job->active();

  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 origin = ImGui::GetWindowPos();
  float win_w = ImGui::GetWindowWidth();
  float scroll = ImGui::GetScrollY();
  float appear = anim(ImGui::GetID(("page-" + g.id).c_str()), 1.f, 9.f);
  // The cover's colors wash softly into the top of the page.
  ImVec2 b0{origin.x, origin.y - scroll}, b1{origin.x + win_w, origin.y + s(520) - scroll};
  draw_backdrop(g.id, b0, b1, 0.30f * appear);
  vertical_fade(dl, b0, b1, color::alpha(color::bg, 0.35f), color::bg);

  {
    ImVec2 header = ImGui::GetCursorPos();
    // Its label shares the page titles' baseline, as the sidebar's rows do.
    const float title_base =
        baseline(fonts().semibold, kDisplay, text_y(fonts().semibold, kDisplay, 0, s(kHeaderHeight)));
    const float label_base = baseline(fonts().semibold, kBody, text_y(fonts().semibold, kBody, 0, s(34)));
    ImGui::SetCursorPos({header.x - s(12), header.y + std::round(title_base - label_base)});
    float bw = button_width(tr("Library"), icons::chevron_left) - s(16);
    if (button((std::string(tr("Library")) + "##back").c_str(), icons::chevron_left, Tone::ghost, {bw, s(34)})) {
      selected_.clear();
      return;
    }
    ImGui::SetCursorPos({header.x, header.y + s(kHeaderHeight)});
    gap(kTitleGap - ImGui::GetStyle().ItemSpacing.y / s(1));
  }

  // Media left, info card right (stacked on narrow windows). Wide windows center the page at a store-like width
  // instead of growing the art without limit. Reserve the scrollbar gutter consistently so switching between
  // short and tall tabs never shifts the hero art, card, or tab bar horizontally or vertically.
  const float stable_full =
      std::max(s(240), ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x * 2 - ImGui::GetStyle().ScrollbarSize);
  const float full = stable_full, avail = std::min(full, s(1360));
  const float pad = std::floor((full - avail) * 0.5f);
  if (pad > 0) ImGui::Indent(pad);
  bool stacked = avail < s(900);
  float card_w = stacked ? avail : std::clamp(avail * 0.38f, s(340), s(440));
  float media_w = stacked ? avail : avail - card_w - s(24);
  float media_h = std::round(media_w * 9 / 16);
  ImVec2 mp = ImGui::GetCursorScreenPos();
  soft_shadow(dl, mp, {mp.x + media_w, mp.y + media_h}, s(14), s(26), 0.72f);
  ImGui::SetCursorScreenPos(mp);
  art(g.id, {media_w, media_h}, s(14));
  dl->AddRect(mp, {mp.x + media_w, mp.y + media_h}, color::stroke_hi, s(14), 0, std::max(1.f, std::round(s(1))));
  float after_media = ImGui::GetCursorPosY();
  if (!stacked) {
    ImGui::SameLine(0, s(24));
  } else {
    gap(18);
  }

  begin_card("info", card_w, {24, 24});
  {
    float inner = ImGui::GetContentRegionAvail().x;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    text(fonts().semibold, kTitle + 2, color::text, g.name);
    ImGui::PopTextWrapPos();
    if (!g.publisher.empty()) text(fonts().regular, kBody, color::text2, g.publisher, false);
    gap(10);
    // State badges and the installed build.
    const bool pinned_upd = local && update_pinned(g.id);
    const bool newer_build = local && !downloading && newer_build_available(g.id);
    if (running)
      badge(tr("Playing now"), color::positive, color::alpha(color::positive, 0.16f));
    else if (local)
      badge(tr("Installed"), color::text, color::surface_top, icons::check);
    else if (downloading)
      badge(tr("Downloading"), color::accent_text, color::accent_wash, icons::download);
    else if (job && job->state == download::State::failed)
      badge(tr("Needs attention"), color::warning, color::alpha(color::warning, 0.14f));
    else if (partial || (job && job->state == download::State::paused && job->done))
      badge(tr("Paused"), color::text2, color::surface_hi);
    else
      badge(tr("Not installed"), color::text2, color::surface_hi, icons::cloud);
    if (update) {
      ImGui::SameLine(0, s(6));
      badge(tr("Update available"), color::accent_text, color::accent_wash, icons::update);
    } else if (pinned_upd) {
      ImGui::SameLine(0, s(6));
      // i18n: Badge on a game whose current build is pinned against automatic update prompts.
      badge(tr("Pinned"), color::text2, color::surface_hi, icons::lock);
    }
    if (const auto t = g.trial_seconds ? trial(g.id) : library::TrialStatus{}; t.trial) {
      ImGui::SameLine(0, s(6));
      if (t.ended)
        badge(trial_label(t), color::warning, color::alpha(color::warning, 0.14f));
      else
        badge(trial_label(t), color::accent_text, color::accent_wash);
    }
    if (hidden(g.id)) {
      ImGui::SameLine(0, s(6));
      badge(tr("Hidden"), color::text2, color::surface_hi, icons::hide);
    }
    if (local && !local->plan.assets_complete) {
      gap(10);
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
      text(fonts().regular, kSmall, color::warning,
           tr("Meta's asset catalog was unavailable when this was installed; some downloadable content may be missing."));
      ImGui::PopTextWrapPos();
    }
    gap(14);

    // Primary action row: [Play / Install] [Open folder] [More menu].
    auto owners = game_owners(g.id);
    std::string owner = owner_for(g.id);
    bool tools = partial && !downloading;
    // A version pinned beside the game's own install keeps its build.
    const bool pinned = !meta::version_binary(g.id).empty();
    // Any version of a store game can be installed beside the others.
    const bool versions = digits(g.id, 5) && !owners.empty() && !downloading;
    ImVec2 cta{inner - (tools ? s(52) * 2 : s(52)), s(46)}, more{};
    auto draw_folder = [&] {
      if (!tools) return;
      ImGui::SameLine(0, s(6));
      if (icon_button("folder", icons::folder, nullptr, 46, true, true))
        action([&] { open_folder(partial->directory); });
    };
    auto draw_more = [&] {
      ImGui::SameLine(0, s(6));
      more = ImGui::GetCursorScreenPos();
      // --smoke-view menu opens it once for screenshots.
      static bool smoke_menu = options_.smoke_view == "menu";
      // i18n: Tooltip on the overflow menu button beside Play on a game's page.
      if (icon_button("more", icons::more, tr("More options"), 46, true, true) || std::exchange(smoke_menu, false))
        ImGui::OpenPopup("game-menu");
    };
    // A running game always offers Quit, even when its install no longer counts as
    // complete (files changed or a catalog refresh listed new ones).
    if (local || running) {
      // An update halves the main button and sits beside it.
      if (update) cta.x = std::floor((cta.x - s(6)) / 2);
      if (launch_choice(g.id, play_key(g.id)).status == library::LaunchStatus::reconnect) {
        if (button((std::string(tr("Reconnect to play")) + "##play").c_str(), 0, Tone::primary, cta)) page_ = 3;
      } else if (running) {
        // Quits as the headset's menu would: the game gets its Android lifecycle and saves first.
        auto& r = running_[g.id];
        const bool armed = std::chrono::steady_clock::now() - r.started >= std::chrono::seconds(3);
        if (button((std::string(r.quitting ? tr("Quitting...") : tr("Quit game")) + "##play").c_str(), r.quitting ? 0 : icons::cancel,
                   Tone::secondary, cta, !r.quitting && armed))
          r.quitting = r.process.request_stop();
      } else if (button((std::string(tr("Play")) + "##play").c_str(), icons::play, Tone::primary, cta)) {
        action([&] { request_play(g); });
      }
      if (update) {
        ImGui::SameLine(0, s(6));
        const bool can_upd = session_ && !options_.offline && !downloading;
        std::string upd_label = std::string(tr("Update")) + "##update";
        if (detail != details_.end() && !detail->second.version.empty() && detail->second.version != local->plan.version) {
          // i18n: Update button on a game's page when the new version name is known; {0} is the version.
          std::string named = trf("Update to {0}", detail->second.version);
          if (button_width(named.c_str(), icons::update) <= cta.x) upd_label = named + "##update";
        }
        if (button(upd_label.c_str(), icons::update, Tone::secondary, cta, can_upd))
          action([&] { install(g); });
      }
      draw_folder();
      draw_more();
    } else if (downloading) {
      download_progress(*job, inner);
      gap(4);
      if (button((std::string(tr("Pause download")) + "##download").c_str(), icons::pause, Tone::secondary, {inner - s(52), s(46)}))
        downloads_->cancel(g.id);
      ImGui::SameLine(0, s(6));
      if (icon_button("show-downloads", icons::download, nullptr, 46, true, true)) page_ = 1;
    } else {
      // Downloads belong to the active account, so installing a game that only
      // another account owns switches to that account first.
      const AccountView* other = !owner.empty() && owner != account_key_ ? account(owner) : nullptr;
      bool usable = other ? other->signed_in && !other->needs_reauth : session_.has_value();
      std::string size_note;
      if (detail != details_.end() && detail->second.size) size_note = "  \xC2\xB7  " + bytes(detail->second.size);
      // Progress of a paused download: the live job, else what an earlier
      // session left on disk against its install plan.
      std::optional<download::Job> paused;
      if (job && (job->state == download::State::paused || job->state == download::State::failed) && job->done &&
          job->total)
        paused = job;
      else if (partial && partial->bytes && partial->plan.size() > partial->bytes)
        paused = download::Job{.app_id = g.id, .done = partial->bytes, .total = partial->plan.size()};
      bool resumable = paused.has_value();
      if (paused) {
        download_progress(*paused, inner);
        gap(4);
        size_note.clear();
      }
      std::string label = (resumable || partial ? tr("Resume download") : tr("Install")) + size_note + "##install";
      if (button(label.c_str(), icons::download, Tone::primary, cta, usable && !options_.offline))
        action([&] { request_install(g); });
      draw_folder();
      draw_more();
      if (!session_ && owners.empty()) {
        gap(8);
        text(fonts().regular, kSmall, color::text3, tr("Sign in to Meta to install this game."), false);
      }
    }

    // Concise at-a-glance details filling out the lower half of the info card.
    struct InfoRow {
      std::string label, value;
      ImU32 color = color::text2;
    };
    std::vector<InfoRow> info_rows;
    // Version and size live in the About tab's details, not here.
    if (local) {
      if (pinned_upd && newer_build)
        // i18n: Label and value in the game info card when updates are pinned and a newer build is available.
        info_rows.push_back({tr("Updates"), tr("Update held"), color::accent_text});
      if (const std::string played = format_recent(g.recent); !played.empty())
        // i18n: Label in the game info card for when the game was last played.
        info_rows.push_back({tr("Last played"), played, color::text2});
      if (shows(Feature::steam) && steam_sync_allowed_ && settings_.add_games_to_steam)
        // i18n: Label and status values in the game info card for Steam shortcut status.
        info_rows.push_back({"Steam", in_steam(g.id) ? tr("In Steam") : tr("Not in Steam"),
                             in_steam(g.id) ? color::text2 : color::text3});
      if (!local->replaced.empty())
        // i18n: Label and value in the game info card when modded/replaced files are present.
        info_rows.push_back({tr("Mods"), trn("{0} modified file", "{0} modified files", local->replaced.size()),
                             color::text2});
    } else if (const std::string played = format_recent(g.recent); !played.empty()) {
      info_rows.push_back({tr("Last played"), played, color::text2});
    }
    if (!info_rows.empty()) {
      gap(8);
      divider();
      gap(2);
      ImDrawList* cdl = ImGui::GetWindowDrawList();
      ImVec2 rp = ImGui::GetCursorScreenPos();
      const float row_h = s(24);
      for (size_t i = 0; i < info_rows.size(); ++i) {
        const float y = rp.y + float(i) * row_h;
        const ImVec2 ls = measure(fonts().regular, kSmall, info_rows[i].label);
        const float val_max = std::max(s(60), inner - ls.x - s(16));
        const std::string val = ellipsize(fonts().regular, kSmall, info_rows[i].value, val_max);
        const ImVec2 vs = measure(fonts().regular, kSmall, val);
        draw_text(cdl, fonts().regular, kSmall, {std::round(rp.x), text_y(fonts().regular, kSmall, y, row_h)},
                  color::text3, info_rows[i].label);
        draw_text(cdl, fonts().regular, kSmall,
                  {std::round(rp.x + inner - vs.x), text_y(fonts().regular, kSmall, y, row_h)}, info_rows[i].color,
                  val);
      }
      ImGui::Dummy({inner, float(info_rows.size()) * row_h});
    }
    // The account the game plays as (or installs with), under the rest; the
    // card ends with it, so the row has the same room above and below.
    bool owner_row = !owners.empty();
    if (owner_row) {
      ImVec2 at = ImGui::GetCursorScreenPos();
      at.y += s(6);
      ImGui::SetCursorScreenPos(at);
      // The account picker and Open folder share one width and height.
      float control_w = button_width(tr("Open folder"), icons::folder);
      if (const AccountView* a = account(owner_for(g.id)))
        control_w = std::max(control_w, std::min(s(220), s(70) + measure(fonts().semibold, kSmall, account_name(*a)).x));
      ImGui::BeginGroup();
      divider();
      // As much room between the rule and the row as between the row and the
      // card's bottom edge (the card's padding less the item spacing it drops).
      ImGui::Dummy({0, std::max(0.f, s(24) - 2 * ImGui::GetStyle().ItemSpacing.y)});
      draw_owner(g, local != nullptr, control_w);
      ImGui::EndGroup();
    }
    {
      ImGui::SetNextWindowPos({more.x + s(46), more.y + s(52)}, ImGuiCond_Appearing, {1, 0});
      if (begin_menu("game-menu")) {
        if (tools && !pinned && menu_item(tr("Check for updates"), icons::refresh, false, session_ && !options_.offline)) {
          details_.erase(g.id);
          ++library_revision_;
          select(g.id);
        }
        if (local && !pinned &&
            menu_item(pinned_upd ? tr("Unpin updates") : tr("Pin current version"), icons::lock))
          action([&] { set_update_pinned(g.id, !pinned_upd); });
        if (versions && menu_item(partial ? tr("Install another version\xE2\x80\xA6") : tr("Install a version\xE2\x80\xA6"),
                                  icons::download, false, session_ && !options_.offline))
          action([&] { request_versions(g); });
        if (tools && shows(Feature::steam) && steam_sync_allowed_ && settings_.add_games_to_steam) {
          bool in = in_steam(g.id);
          if (menu_item(in ? tr("Remove from Steam") : tr("Add to Steam"), 0, false, true,
                        ImTextureID(reinterpret_cast<uintptr_t>(steam_logo(int(std::round(s(16))))))))
            action([&] { set_in_steam(g.id, !in); });
        }
        // The game's data for the account it plays as: its private storage, where
        // saves live, and its shared storage (Android/data/<package>, in
        // external-data), where homebrew ports look for the game data the player
        // provides.
        auto open_data = [&](bool shared) {
          action([&, shared] {
            const auto key = launch_choice(g.id, play_key(g.id)).account_key;
            auto folder = account_data_dir(data_, key.empty() ? "local" : key, partial->plan.package,
                                           partial->plan.pinned ? partial->plan.folder() : std::string());
            if (shared) folder /= "external-data";
            fs::create_directories(folder);
            open_folder(folder);
          });
        };
        const bool data_folders = shows(Feature::game_data_folders);
        if (tools && data_folders && menu_item(tr("Show save data"), icons::folder, false, true)) open_data(false);
        if (tools && data_folders && menu_item(tr("Show game data"), icons::folder, false, true)) open_data(true);
        if (tools && data_folders && shows(Feature::import_folder) &&
            menu_item(tr("Share PC folder\xE2\x80\xA6"), icons::folder, false, !running))
          share_target_ = g.id;
        if (tools && !pinned && shows(Feature::save_transfer) &&
            menu_item(tr("Save backups"), icons::save, false, true))
          save_backup_target_ = g.id;
        // Save imports go to the game's own install.
        if (tools && !pinned && shows(Feature::save_transfer) &&
            menu_item(tr("Import save data"), icons::save, false, !running))
          save_import_target_ = g.id;
        // An import no signed-in account owns, keyed by its package: the store
        // listing it is names it and brings its art (found by package, or here).
        if (tools && !pinned && partial->plan.local && !digits(partial->plan.app_id, 5)) {
          if (partial->plan.store_app_id.empty()) {
            if (menu_item(tr("Link to store page\xE2\x80\xA6"), icons::globe, false, !options_.offline)) {
              store_link_target_ = g.id;
              store_link_text_.clear();
              store_link_check_ = {};
            }
          } else if (menu_item(tr("Remove store link"), 0, false, true)) {
            action([&] { remove_store_link(g.id); });
          }
        }
        // A view filter only: the game stays installed, playable and in Steam.
        if (hidden(g.id) ? menu_item(tr("Unhide"), icons::view) : menu_item(tr("Hide from library"), icons::hide))
          action([&] { set_hidden(g.id, !hidden(g.id)); });
        if (tools && menu_item(tr("Uninstall"), icons::trash, true, !running && !downloads_->busy()))
          uninstall_target_ = *partial;
        end_menu();
      }
    }
  }
  end_card();
  ImGui::SetCursorPosY(std::max(after_media, ImGui::GetCursorPosY()) + s(26));
  ImGui::Dummy({0, 0});

  // A runtime that stopped with an error explains itself; the log stays one
  // click away instead of always on screen.
  // A game that closed itself for a known reason (exit code 0) explains it too.
  // --smoke-view stopped shows it for screenshots; stopped-device-lost shows a
  // device loss with a capture tool injected into the game.
  if (options_.smoke_view == "stopped" || options_.smoke_view == "stopped-device-lost") {
    auto& r = running_[g.id];
    r.exit = 1;
    r.failure = options_.smoke_view == "stopped"
                    ? "Example: the game stopped with an error."
                    : library::runtime_failure("  1.000 1 W [modules] Injected modules: Medal\n"
                                               "  2.000 7 E [vulkan-fault] Native Vulkan device lost on guest tid "
                                               "4242; ending the app as a fatal error\n",
                                               1);
  }
  if (auto r = running_.find(g.id);
      r != running_.end() && r->second.exit && (*r->second.exit != 0 || !r->second.failure.empty())) {
    begin_card("stopped", avail, {22, 18}, color::alpha(color::danger, 0.12f));
    float right = ImGui::GetWindowContentRegionMax().x;
    float y = ImGui::GetCursorPosY();
    // i18n: Heading of the card shown after a game stopped; {0} is the game's name.
    text(fonts().semibold, kBody, color::text, *r->second.exit != 0 ? trf("{0} stopped unexpectedly", g.name) : trf("{0} closed", g.name),
         false);
    const std::string failure =
        // i18n: {0} is the game process's exit code.
        r->second.failure.empty() ? trf("Exit code {0}", *r->second.exit) : r->second.failure;
    ImGui::PushTextWrapPos(right - s(400));
    text(fonts().regular, kSmall, color::text2, failure);
    ImGui::PopTextWrapPos();
    const float block = ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y - y;
    const float row_h = std::max(block, s(kControlH));
    // The three buttons share one width.
    const float bw = std::max({button_width(tr("Report issue")), button_width(tr("Copy log")), button_width(tr("Hide log"))});
    const float by = y + (row_h - s(kControlH)) * 0.5f;
    bool open = log_open_.contains(g.id);
    const std::string toggle_label = std::string(open ? tr("Hide log") : tr("Show log")) + "##log";
    float x = right - bw;
    ImGui::SetCursorPos({x, by});
    if (button(toggle_label.c_str(), 0, Tone::secondary, {bw, s(kControlH)})) {
      if (open) log_open_.erase(g.id);
      else log_open_.insert(g.id);
    }
    x -= s(8) + bw;
    ImGui::SetCursorPos({x, by});
    if (button((std::string(tr("Copy log")) + "##copy").c_str(), 0, Tone::secondary, {bw, s(kControlH)})) ImGui::SetClipboardText(r->second.tail.c_str());
    x -= s(8) + bw;
    ImGui::SetCursorPos({x, by});
    if (button((std::string(tr("Report issue")) + "##issue").c_str(), 0, Tone::secondary, {bw, s(kControlH)})) share_report(g.id);
    ImGui::SetCursorPosY(y + row_h);
    ImGui::Dummy({0, 0});
    if (open) {
      gap(10);
      ImGui::PushStyleColor(ImGuiCol_ChildBg, color::alpha(color::bg, 0.85f));
      ImGui::PushStyleColor(ImGuiCol_Border, color::stroke);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(14), s(10)});
      ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, s(10));
      ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, std::max(1.f, std::round(s(1))));
      ImGui::BeginChild("Log", {0, s(220)}, ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoScrollWithMouse);
      smooth_scroll();
      text(fonts().regular, kSmall, color::text2, r->second.tail);
      if (ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(1.0f);
      ImGui::EndChild();
      ImGui::PopStyleVar(3);
      ImGui::PopStyleColor(2);
    }
    end_card();
    gap(22);
  }

  // Tabs: About, and Add-ons when the game has any. They and their content span
  // the cover's width, under it.
  const float section_w = stacked ? avail : media_w;
  bool checking_addons = addons_pending_.contains(g.id) || details_pending_.contains(g.id);
  // Add-ons belong to the game's own install, not a pinned version.
  auto addon_list = meta::version_binary(g.id).empty() ? addons(g.id) : std::vector<meta::Addon>{};
  bool has_addons = !addon_list.empty() || checking_addons;
  // i18n: Game page tab; {0} is how many add-ons the game has.
  std::string addon_tab = addon_list.empty() ? std::string(tr("Add-ons")) : trf("Add-ons  {0}", addon_list.size());
  // About, Add-ons when the game has any, and once it is installed Mods, Controls,
  // and its own Settings, which override global Settings for it.
  // Track the selected tab by semantic identity so async Add-ons arrival/removal
  // never shifts the user onto a different tab.
  const bool has_settings = partial != nullptr;
  const bool has_changelog = digits(store_id_of(g.id), 5);
  // i18n: Game page tabs.
  std::vector<const char*> tab_items{tr("About")};
  std::vector<GameTab> tab_kinds{GameTab::about};
  if (has_changelog) {
    // i18n: Game page tab showing Meta Store developer posts and patch notes.
    tab_items.push_back(tr("Changelog"));
    tab_kinds.push_back(GameTab::changelog);
  }
  if (has_addons) {
    tab_items.push_back(addon_tab.c_str());
    tab_kinds.push_back(GameTab::addons);
  }
  if (has_settings) {
    if (shows(Feature::game_mods)) {
      tab_items.push_back(tr("Mods"));
      tab_kinds.push_back(GameTab::mods);
    }
    if (shows(Feature::controls)) {
      tab_items.push_back(tr("Controls"));
      tab_kinds.push_back(GameTab::controls);
    }
    if (shows(Feature::game_settings)) {
      tab_items.push_back(tr("Settings"));
      tab_kinds.push_back(GameTab::settings);
    }
  }
  if (last_tab_game_ != g.id) {
    last_tab_game_ = g.id;
    last_game_tab_ = game_tab_;
    tab_transition_start_ = -10.0;
    game_tab_floor_h_ = 0.f;
  }
  // --smoke-view game-controls*, game-settings*, game-mods*, and game-changelog
  // keep those tabs open for screenshots (by name: Add-ons can come and go).
  {
    std::optional<GameTab> smoke_tab;
    if (options_.smoke_view.starts_with("game-controls")) smoke_tab = GameTab::controls;
    else if (options_.smoke_view.starts_with("game-settings")) smoke_tab = GameTab::settings;
    else if (options_.smoke_view.starts_with("game-mods")) smoke_tab = GameTab::mods;
    else if (options_.smoke_view.starts_with("game-changelog")) smoke_tab = GameTab::changelog;
    if (smoke_tab && std::ranges::contains(tab_kinds, *smoke_tab)) {
      // The first frames have no page height to scroll in yet, so this repeats
      // for a while; an -end view scrolls to the bottom instead.
      static int scroll_frames = 0;
      if (*smoke_tab != GameTab::changelog && scroll_frames++ < 60) {
        if (options_.smoke_view.ends_with("-end")) ImGui::SetScrollY(ImGui::GetScrollMaxY());
        else ImGui::SetScrollHereY(0.0f);
      }
      game_tab_ = *smoke_tab;
    }
  }
  int tab_index = 0;
  if (auto found = std::ranges::find(tab_kinds, game_tab_); found != tab_kinds.end())
    tab_index = int(found - tab_kinds.begin());
  else
    game_tab_ = GameTab::about;

  const int prev_index = tab_index;
  const float tabs_y = ImGui::GetCursorPosY();
  if (tab_items.size() > 1) {
    // A full-width tab (Controls) takes the bar's rule across with it.
    tabs("game-tabs", tab_items.data(), int(tab_items.size()), &tab_index,
         game_tab_ == GameTab::controls ? avail : section_w);
    gap(20);
  } else {
    text(fonts().semibold, kTitle, color::text, tr("About"), false);
    gap(8);
  }
  const float tab_body_top = ImGui::GetCursorPosY();
  const float tab_body_screen_y = ImGui::GetCursorScreenPos().y;
  const float keep_scroll_h =
      std::max(0.f, ImGui::GetScrollY() + ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - tab_body_top);
  if (tab_index != prev_index && tab_index >= 0 && tab_index < int(tab_kinds.size())) {
    tab_transition_dir_ = tab_index > prev_index ? 1.f : -1.f;
    tab_transition_start_ = options_.screenshot.empty() ? wall_time() : -10.0;
    game_tab_ = tab_kinds[size_t(tab_index)];
    last_game_tab_ = game_tab_;
    // Preserve scroll position across tab switches while scrolled down so the
    // tab bar stays pinned directly under the user's cursor.
    if (ImGui::GetScrollY() > 1.f) game_tab_floor_h_ = std::max(game_tab_floor_h_, keep_scroll_h);
  } else {
    // Release any temporary scroll floor cleanly as soon as the user scrolls up.
    game_tab_floor_h_ = std::min(game_tab_floor_h_, ImGui::GetScrollY() > 1.f ? keep_scroll_h : 0.f);
  }

  float tab_eased = 1.f;
  if (tab_transition_start_ >= 0.0) {
    const float raw = float((wall_time() - tab_transition_start_) / 0.135);
    if (raw < 1.f) {
      tab_eased = ease_out(raw);
      request_motion();
    } else {
      tab_transition_start_ = -10.0;
    }
  }
  const float tab_shift = tab_eased < 0.999f ? std::round((1.f - tab_eased) * tab_transition_dir_ * s(10)) : 0.f;
  if (tab_shift != 0.f) ImGui::Indent(tab_shift);

  const float body_w = section_w;
  // The details' heading shares the tab labels' baseline (tabs(): 44 high,
  // labels centred above the 3 px selection bar).
  float side_y = -1;
  if (tab_items.size() > 1) {
    ImFont* f = fonts().semibold;
    const float label_base = baseline(f, kBody, text_y(f, kBody, 0, s(44) - s(3)));
    side_y = tabs_y + label_base - baseline(f, kHeading, 0);
  }
  // Every tab but About (its own) and Controls (full width) keeps the details
  // in the right column, under the info card.
  const ImVec2 body_start = ImGui::GetCursorPos();
  // The right column's details line up with the info card's text above them.
  const float details_inset = s(24);
  switch (game_tab_) {
    case GameTab::changelog: draw_game_changelog(g, std::min(body_w, s(980))); break;
    case GameTab::mods: draw_game_mods(g, std::min(body_w, s(kPageWidth))); break;
    // Controls keep the page's full width: the bindings and the controller picture need it.
    case GameTab::controls: draw_game_controls(g, std::min(avail, s(1180))); break;
    case GameTab::settings: draw_game_settings(g, body_w); break;
    case GameTab::addons: draw_addons(g, std::min(body_w, s(980))); break;
    // About's details sit in the right column, under the info card.
    case GameTab::about: draw_about(g, body_w, stacked ? 0.f : media_w + s(24) + details_inset, card_w - 2 * details_inset, side_y); break;
  }
  if (options_.smoke_view == "standalone-tour") {
    smoke_pages_.mods |= game_tab_ == GameTab::mods;
    smoke_pages_.game_controls |= game_tab_ == GameTab::controls;
    smoke_pages_.game_settings |= game_tab_ == GameTab::settings;
  }
  if (!stacked && game_tab_ != GameTab::about && game_tab_ != GameTab::controls) {
    const float body_end = ImGui::GetCursorPosY();
    ImGui::SetCursorPos({body_start.x + media_w + s(24) + details_inset, side_y >= 0 ? side_y : body_start.y});
    ImGui::BeginGroup();
    draw_game_details(g, card_w - 2 * details_inset);
    ImGui::EndGroup();
    ImGui::SetCursorPos({body_start.x, std::max(body_end, ImGui::GetCursorPosY())});
    ImGui::Dummy({0, 0});
  }
  if (tab_shift != 0.f) ImGui::Unindent(tab_shift);
  const float body_drawn_h = ImGui::GetCursorPosY() - tab_body_top;
  if (body_drawn_h < game_tab_floor_h_) ImGui::Dummy({0, game_tab_floor_h_ - body_drawn_h});
  gap(30);
  if (pad > 0) ImGui::Unindent(pad);

  if (tab_eased < 0.995f && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    const float top_clip = std::max(origin.y, tab_body_screen_y);
    const ImVec2 veil_min{origin.x, top_clip};
    const ImVec2 veil_max{origin.x + win_w, origin.y + ImGui::GetWindowHeight()};
    if (veil_max.y > veil_min.y) {
      ImDrawList* fdl = ImGui::GetForegroundDrawList();
      fdl->PushClipRect(veil_min, veil_max, true);
      fdl->AddRectFilled(veil_min, veil_max, color::alpha(color::bg, (1.f - tab_eased) * 0.85f));
      fdl->PopClipRect();
    }
  }
}

// Public Meta Store developer posts (changelogs & update announcements) for a game.
void App::draw_game_changelog(const meta::Game& g, float width) {
  const std::string store_id = store_id_of(g.id);
  if (!digits(store_id, 5)) return;
  if (!options_.offline && !dev_posts_.contains(store_id) && !dev_posts_error_.contains(store_id))
    request_developer_posts(g.id);

  const bool loading = dev_posts_pending_.contains(store_id);
  const auto it = dev_posts_.find(store_id);
  const auto err = dev_posts_error_.find(store_id);
  ImFont* rf = fonts().regular;
  ImFont* sf = fonts().semibold;

  const float top = ImGui::GetCursorPosY();
  const float left_x = ImGui::GetCursorPosX();
  std::string summary;
  if (loading)
    // i18n: Summary line on a game's Changelog tab while fetching Meta Store developer posts.
    summary = tr("Loading developer posts\xE2\x80\xA6");
  else if (it != dev_posts_.end() && !it->second.empty())
    // i18n: Summary line on a game's Changelog tab; {0} is how many developer posts were found.
    summary = trn("{0} developer post", "{0} developer posts", it->second.size());
  else if (options_.offline)
    // i18n: Summary line on a game's Changelog tab in offline mode.
    summary = tr("Unavailable in offline mode");
  else
    // i18n: Summary line on a game's Changelog tab when no posts were published.
    summary = tr("No developer posts on Meta Store");

  {
    ImVec2 sp = ImGui::GetCursorScreenPos();
    draw_text(ImGui::GetWindowDrawList(), rf, kBody, {std::round(sp.x), text_y(rf, kBody, sp.y, s(36))}, color::text2,
              summary);
  }
  const float right = left_x + width;
  const std::string store_url = "https://www.meta.com/experiences/" + store_id + "/";
  if (loading) {
    ImGui::SetCursorPos({right - s(26), top + s(10)});
    spinner(8, color::text3);
  } else {
    ImGui::SetCursorPos({right - s(36), top});
    if (icon_button("refresh-changelog", icons::refresh, tr("Refresh"), 36, !options_.offline, true))
      request_developer_posts(g.id, true);
    // i18n: Button on a game's Changelog tab that opens the game's Meta Store page in a browser.
    const std::string store_btn = std::string(tr("Meta Store")) + "##changelog-store";
    const float bw = button_width(tr("Meta Store"), icons::globe);
    ImGui::SetCursorPos({right - s(36) - s(10) - bw, top});
    if (button(store_btn.c_str(), icons::globe, Tone::secondary, {bw, s(36)}))
      action([store_url] { open_url(store_url); });
  }
  ImGui::SetCursorPos({left_x, top + s(48)});

  if (loading && (it == dev_posts_.end() || it->second.empty())) return;
  if (err != dev_posts_error_.end() && (it == dev_posts_.end() || it->second.empty())) {
    begin_card("changelog-error", width);
    text(rf, kBody, color::warning, err->second);
    gap(12);
    if (button((std::string(tr("Try again")) + "##changelog-retry").c_str(), icons::refresh, Tone::secondary,
               {0, s(36)}, !options_.offline))
      request_developer_posts(g.id, true);
    end_card();
    return;
  }
  if (it == dev_posts_.end() || it->second.empty()) {
    begin_card("changelog-empty", width);
    // i18n: Shown on a game's Changelog tab when Meta Store lists no developer posts.
    text(rf, kBody, color::text2,
         options_.offline
             ? tr("Connect to the internet to load developer posts and patch notes from Meta Store.")
             : tr("The developer has not published any update posts on the Meta Store for this title yet."));
    end_card();
    return;
  }

  for (size_t i = 0; i < it->second.size(); ++i) {
    const auto& post = it->second[i];
    ImGui::PushID(post.id.c_str());
    begin_card("post", width, {24, 20});
    const float inner = ImGui::GetContentRegionAvail().x;
    const float header_y = ImGui::GetCursorPosY();
    const float open_w = button_width(tr("Open post"), icons::globe);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(s(140), inner - open_w - s(16)));
    text(sf, kHeading, color::text, post.title);
    ImGui::PopTextWrapPos();
    const float after_title_y = ImGui::GetCursorPosY();
    std::string meta_line = format_date(post.publish_time);
    if (!post.author.empty()) meta_line = meta_line.empty() ? post.author : post.author + "  \xC2\xB7  " + meta_line;
    if (!meta_line.empty()) text(rf, kSmall, color::text3, meta_line, false);
    const float after_meta_y = ImGui::GetCursorPosY();
    ImGui::SetCursorPos({ImGui::GetWindowContentRegionMax().x - open_w, header_y});
    // i18n: Button on a changelog post card that opens the developer post on meta.com.
    if (button((std::string(tr("Open post")) + "##open").c_str(), icons::globe, Tone::ghost, {open_w, s(34)}))
      action([url = post.url()] { open_url(url); });
    ImGui::SetCursorPosY(std::max(after_meta_y, std::max(after_title_y, header_y + s(38))));
    if (!post.body_markdown.empty()) {
      gap(10);
      divider();
      gap(14);
      constexpr size_t kPreviewLimit = 1400;
      const bool long_post = post.body_markdown.size() > kPreviewLimit;
      const bool expanded = i == 0 || !long_post || expanded_posts_.contains(post.id);
      if (expanded) {
        description(post.body_markdown, inner);
        if (long_post && i > 0) {
          gap(8);
          // i18n: Link collapsing a long developer post on the Changelog tab.
          if (link((std::string(tr("Show less")) + "##post").c_str(), color::accent_text)) expanded_posts_.erase(post.id);
        }
      } else {
        size_t cut = post.body_markdown.rfind('\n', kPreviewLimit);
        if (cut == std::string::npos || cut < 400) cut = post.body_markdown.rfind(' ', kPreviewLimit);
        if (cut == std::string::npos || cut < 400) cut = kPreviewLimit;
        while (cut > 0 && (static_cast<unsigned char>(post.body_markdown[cut]) & 0xC0) == 0x80) --cut;
        description(post.body_markdown.substr(0, cut) + "\xE2\x80\xA6", inner);
        gap(8);
        // i18n: Link expanding a long developer post on the Changelog tab.
        if (link((std::string(tr("Read full post")) + "##post").c_str(), color::accent_text)) expanded_posts_.insert(post.id);
      }
    }
    end_card();
    if (i + 1 < it->second.size()) gap(14);
    ImGui::PopID();
  }
}

// A game's Mods tab (common/library/mods.h): its mod loader, its installed mods
// (.qmod) with a switch and Remove each, and the files its mods took. Mods
// arrive by drag and drop or Add mods; the runtime puts the enabled ones where
// the loader reads them at the next launch.
void App::draw_game_mods(const meta::Game& g, float width) {
  const auto* install = installed(g.id);
  if (!install) return;
  const auto package = install->plan.package;
  const auto folder = mods_folder(*install);
  auto& v = mods_view_;
  const double now = wall_time();
  if (v.game != g.id || v.generation != mods_generation_ || now - v.read_at > 3) {
    v = {.game = g.id, .generation = mods_generation_, .read_at = now};
    try {
      v.mods = mods::list(folder);
      v.items = mods::items(folder);
      v.original_apk = !mods::original_apk(install->directory).empty();
      v.obbs = mods::obb_names(install->directory);
      const auto apk = std::ranges::find(install->plan.files, std::string("apk"), &meta::File::kind);
      if (shows(Feature::runtime_mod_loader)) v.overrides = mods::override_folder(folder);
      if (!v.overrides.empty()) {
        for (const auto& name : v.obbs) {
          const auto path = install->directory / paths::from_utf8(name);
          if (obb_source(path, v.overrides) != path) v.overridden_obbs.push_back(name);
        }
      }
      if (apk != install->plan.files.end()) {
        const auto installed = install->directory / paths::from_utf8(apk->name);
        const auto active = mods::override_apk(v.overrides, installed, package, number(Json(install->plan.version_code)));
        if (active != installed) v.original_apk = false;
        v.apk_loader = mods::apk_loader(active);
      }
      v.folder = mods::folder_mods_dir(game_storage(*install));
      if (!v.folder.empty()) v.folder_mods = mods::folder_mods(v.folder);
    } catch (const std::exception& e) {
      log::warn("mods", "Could not read the mods of {}: {}", package, e.what());
    }
  }
  // --smoke-view game-mods shows the tab with example mods for screenshots
  // (game-mods-obb scrolled to the expansion files); game-mods-empty shows the
  // game as it is.
  // A "-narrow" suffix shows any of them at the window's minimum width.
  std::string_view smoke_view = options_.smoke_view;
  if (smoke_view.ends_with("-narrow")) smoke_view.remove_suffix(7);
  const bool smoke_sample = smoke_view.starts_with("game-mods") && smoke_view != "game-mods-empty";
  static bool smoke_mods = smoke_sample;
  if (std::exchange(smoke_mods, false)) {
    mods::Installed hook{.manifest = {.id = "hook", .name = "beatsaber-hook", .author = "sc2ad", .version = "5.1.9", .library = true,
                                      .loader = mods::Loader::scotland2},
                         .dependency = true};
    mods::Installed songs{.manifest = {.id = "songloader", .name = "SongLoader", .author = "darknight1050", .version = "0.10.17",
                                       .description = "Loads custom songs", .package_version = "0.0.0",
                                       .loader = mods::Loader::scotland2,
                                       .dependencies = {{.id = "hook", .range = "^5.1.0"}, {.id = "custom-types", .range = "^0.17.0"}}}};
    mods::Installed sabers{.manifest = {.id = "qosmetics", .name = "Qosmetics Sabers", .author = "RedBrumbler", .version = "1.4.2",
                                        .loader = mods::Loader::scotland2},
                           .enabled = false};
    v.mods = {hook, sabers, songs};
    v.items = {{"qsaber", "Laser.qsaber", {}}};
    v.apk_loader = mods::Loader::scotland2;
    v.original_apk = true;
    v.obbs = {"main.7.com.example.moddable.obb", "patch.7.com.example.moddable.obb"};
    v.folder = "Mods";
    v.folder_mods = {{"BetterCombat", true}, {"Katana", true}};
    v.read_at = 1e12;  // kept while the smoke run shows it
  }
  static const std::vector<std::string> smoke_replaced{"main.7.com.example.moddable.obb"};
  const auto& replaced = smoke_sample ? smoke_replaced : install->replaced;
  const bool busy = mods_busy_.contains(package);
  const bool running = running_.contains(g.id) && running_[g.id].process.active();
  ImFont* rf = fonts().regular;

  // Every row on this tab: a title with one line under it, and its controls
  // right-aligned in one column (the rightmost first), all the same height and
  // inset as the Settings page's rows.
  constexpr float kRowH = 62, kControlH = 38, kControlGap = 12, kSectionGap = 20;
  struct Right {
    float x, cy, gap;
    // The top-left of the next control to the left, `w` wide and `h` high.
    ImVec2 next(float w, float h) {
      x -= w;
      ImVec2 at{std::round(x), std::round(cy - h * 0.5f)};
      x -= gap;
      return at;
    }
  };
  auto row = [&](const char* id, std::string_view title, std::string_view sub, ImU32 sub_color, float controls_w,
                 auto&& controls, bool last, std::string_view tag = {}) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = s(kRowH), text_w = w - controls_w - s(24);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = std::round(p.y + h * 0.5f);
    const float tag_space = tag.empty() ? 0 : s(10) + badge_width(tag);
    const auto shown_title = ellipsize(rf, kBody, title, text_w - tag_space);
    const auto shown_sub = ellipsize(rf, kSmall, sub, text_w);
    if (sub.empty()) {
      draw_text(dl, rf, kBody, {std::round(p.x), text_y(rf, kBody, p.y, h)}, color::text, shown_title);
      if (!tag.empty()) {
        const float end_x = p.x + measure(rf, kBody, shown_title).x;
        ImGui::SetCursorScreenPos({std::round(end_x + s(10)), cy - s(11)});
        badge(tag, color::accent_text, color::accent_wash);
      }
    } else {
      draw_text(dl, rf, kBody, {std::round(p.x), text_y(rf, kBody, cy - s(21), s(21))}, color::text, shown_title);
      draw_text(dl, rf, kSmall, {std::round(p.x), text_y(rf, kSmall, cy + s(1), s(19))}, sub_color, shown_sub);
    }
    Right right{p.x + w, cy, s(kControlGap)};
    controls(right);
    if (!last) hline(dl, p.x, p.x + w, p.y + h);
    ImGui::SetCursorScreenPos({p.x, p.y + h - ImGui::GetStyle().ItemSpacing.y});
    ImGui::Dummy({w, 0});
    ImGui::PopID();
  };
  auto card = [&](const char* id, std::string_view title, auto&& rows) {
    if (!title.empty()) heading(title);
    begin_card(id, width, {16, 2});
    rows();
    ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
    end_card();
    gap(kSectionGap);
  };
  const float trash_w = s(kControlH), toggle_w = s(44), toggle_h = s(24);

  // The game: its mods and its mod loader.
  if (smoke_view == "game-mods-empty") ImGui::SetScrollHereY(0.1f);
  if (!shows(Feature::runtime_mod_loader)) {
    card("mods-apk", {}, [&] {
      const std::string replace = tr("Replace APK");
      const std::string restore = tr("Restore original APK");
      row("apk", tr("Game APK"), {}, color::text3,
          button_width(replace, icons::folder), [&](Right& r) {
        const float w = button_width(replace, icons::folder);
        ImGui::SetCursorScreenPos(r.next(w, s(kControlH)));
        if (button(replace.c_str(), icons::folder, Tone::secondary, {w, s(kControlH)}, !running && !busy))
          choose_mod_file(g.id);
      }, !v.original_apk);
      if (v.original_apk) {
        const float w = button_width(restore);
        row("original", tr("Original APK"), {}, color::text3, w, [&](Right& r) {
          ImGui::SetCursorScreenPos(r.next(w, s(kControlH)));
          if (button(restore.c_str(), 0, Tone::secondary, {w, s(kControlH)}, !running && !busy))
            action([&] { restore_original_apk(g.id); });
        }, true);
      }
    });
  } else card("mods-game", {}, [&] {
    // Add mods and Restore original APK share one width, the wider of the two.
    const std::string add_label = tr("Add mods");
    const std::string restore = tr("Restore original APK");
    const float add_w = std::max(button_width(add_label, icons::add), v.original_apk ? button_width(restore) : 0.0f);
    const float restore_w = v.original_apk ? add_w : 0;
    row("mods", tr("Mods"), {}, color::text3, add_w, [&](Right& r) {
      ImGui::SetCursorScreenPos(r.next(add_w, s(kControlH)));
      if (button((add_label + "##mods-add").c_str(), icons::add, Tone::secondary, {add_w, s(kControlH)}, !busy))
        choose_mod_file(g.id);
    }, false);
    if (override_game_ != g.id) {
      override_game_ = g.id;
      override_path_ = paths::utf8(v.overrides);
    }
    const bool folders = shows(Feature::game_data_folders);
    const float path_w = std::min(s(380), width * 0.48f);
    row("overrides", tr("Mod folder"), {}, color::text3,
        path_w, [&](Right& r) {
          ImGui::SetCursorScreenPos(r.next(path_w, s(kControlH)));
          ImGui::BeginDisabled(busy || running);
          const auto field = location_field("##path", tr("Full folder path"), &override_path_, path_w);
          if (field.committed) {
            const auto requested = override_path_;
            override_path_ = paths::utf8(v.overrides);
            action([&] { set_mod_location(g.id, paths::from_utf8(requested)); });
          }
          if (field.browse) choose_location(g.id, LocationUse::mods, override_path_);
          ImGui::EndDisabled();
        }, !folders && !v.apk_loader && !v.original_apk);
    // A replacement APK can have a backup even without a loader tag.
    if (v.apk_loader || v.original_apk) {
      const std::string_view loader = v.apk_loader ? mods::loader_name(*v.apk_loader) : "";
      row("loader", v.apk_loader ? tr("Mod loader") : tr("Original APK"), {}, color::text3, restore_w, [&](Right& r) {
        if (!v.original_apk) return;
        ImGui::SetCursorScreenPos(r.next(restore_w, s(kControlH)));
        if (button((restore + "##mods-restore").c_str(), 0, Tone::secondary, {restore_w, s(kControlH)}, !running && !busy))
          action([&] { restore_original_apk(g.id); });
      }, !folders, loader);
    }
    if (folders) {
      // Where guides say to put files: Android/data/<package>, and the shared storage (/sdcard).
      // i18n: Buttons on a game's Mods tab opening its Android/data folder and its shared storage (/sdcard).
      const std::string data_label = tr("Game data"), storage_label = tr("Storage");
      const float data_w = button_width(data_label, icons::folder), storage_w = button_width(storage_label, icons::folder);
      // i18n: Row on a game's Mods tab with buttons opening the game's folders.
      row("folders", tr("Folders"), {}, color::text3, data_w + s(kControlGap) + storage_w, [&](Right& r) {
        auto open = [&](const std::string& label, float bw, bool shared) {
          ImGui::SetCursorScreenPos(r.next(bw, s(kControlH)));
          if (button((label + "##mods-folder").c_str(), icons::folder, Tone::secondary, {bw, s(kControlH)}))
            action([&, shared] {
              auto folder = game_storage(*install, shared);
              fs::create_directories(folder);
              open_folder(folder);
            });
        };
        open(storage_label, storage_w, true);
        open(data_label, data_w, false);
      }, true);
    }
  });

  if (!v.mods.empty())
    card("mods-list", tr("Installed mods"), [&] {
      for (std::size_t i = 0; i < v.mods.size(); ++i) {
        const auto& m = v.mods[i];
        // What keeps it from working, if anything.
        std::string sub;
        ImU32 tone = color::text3;
        if (m.enabled) {
          std::string needs;
          for (const auto& d : mods::missing_dependencies(v.mods, m.manifest))
            needs += (needs.empty() ? "" : ", ") + d.id + " " + d.range;
          if (!needs.empty()) sub = trf("Needs {0}", needs);
          else if (!m.manifest.package_version.empty() && !install->plan.version.empty() &&
                   m.manifest.package_version != install->plan.version)
            sub = trf("Made for game version {0}", m.manifest.package_version);
          if (!sub.empty()) tone = color::warning;
        }
        row(m.manifest.id.c_str(), m.manifest.name + "  " + m.manifest.version, sub, tone,
            trash_w + s(kControlGap) + toggle_w, [&](Right& r) {
              ImGui::SetCursorScreenPos(r.next(trash_w, trash_w));
              if (icon_button("remove", icons::trash, nullptr, kControlH, !busy, true))
                action([&, id = m.manifest.id] { remove_mod(g.id, id); });
              ImGui::SetCursorScreenPos(r.next(toggle_w, toggle_h));
              bool enabled = m.enabled;
              if (toggle("enabled", &enabled) && !busy) action([&, id = m.manifest.id] { set_mod_enabled(g.id, id, enabled); });
            }, i + 1 == v.mods.size());
      }
    });

  if (!v.items.empty())
    card("mods-items", tr("Files for mods"), [&] {
      for (std::size_t i = 0; i < v.items.size(); ++i) {
        const auto& item = v.items[i];
        row(item.name.c_str(), item.name, {}, color::text3, trash_w, [&](Right& r) {
          ImGui::SetCursorScreenPos(r.next(trash_w, trash_w));
          if (icon_button("remove-item", icons::trash, nullptr, kControlH, !busy, true))
            action([&, ext = item.extension, name = item.name] { remove_mod_item(g.id, ext, name); });
        }, i + 1 == v.items.size());
      }
    });

  // The Mods folder the game made: what is in it, each removable.
  if (!v.folder.empty() && !v.folder_mods.empty())
    // i18n: Heading of the list of mods in the Mods folder a game made (Blade & Sorcery Nomad, BONELAB, MelonLoader).
    card("mods-folder", tr("Mods folder"), [&] {
      for (std::size_t i = 0; i < v.folder_mods.size(); ++i) {
        const auto& m = v.folder_mods[i];
        row(m.name.c_str(), m.name, {}, color::text3, trash_w, [&](Right& r) {
          ImGui::SetCursorScreenPos(r.next(trash_w, trash_w));
          if (icon_button("remove-folder-mod", icons::trash, nullptr, kControlH, !busy && !running, true))
            action([&, name = m.name] { remove_folder_mod(g.id, name); });
        }, i + 1 == v.folder_mods.size());
      }
    });

  // Expansion files: each can be replaced by a modded one. The store's file is
  // not kept; Restore downloads it again.
  if (!v.obbs.empty()) {
    if (smoke_view == "game-mods-obb") ImGui::SetScrollHereY(0.1f);
    const bool restorable = smoke_sample || (!install->plan.local && !install->plan.pinned);
    const std::string replace_label = tr("Replace\xE2\x80\xA6"), restore_label = tr("Restore");
    const float replace_w = button_width(replace_label), restore_w = button_width(restore_label);
    card("mods-obbs", tr("Expansion files (OBB)"), [&] {
      for (std::size_t i = 0; i < v.obbs.size(); ++i) {
        const auto& name = v.obbs[i];
        const bool is_replaced = std::ranges::contains(replaced, name);
        const bool overridden = std::ranges::contains(v.overridden_obbs, name);
        const bool can_restore = is_replaced && restorable && !overridden;
        row(name.c_str(), name, is_replaced && !overridden ? std::string_view(tr("Replaced with your file"))
                                                            : std::string_view{},
            color::warning,
            replace_w + (can_restore ? s(kControlGap) + restore_w : 0), [&](Right& r) {
              ImGui::SetCursorScreenPos(r.next(replace_w, s(kControlH)));
              if (button((replace_label + "##obb-replace").c_str(), 0, Tone::secondary, {replace_w, s(kControlH)},
                         !running && !busy))
                choose_mod_file(g.id, name);
              if (!can_restore) return;
              ImGui::SetCursorScreenPos(r.next(restore_w, s(kControlH)));
              if (button((restore_label + "##obb-restore").c_str(), 0, Tone::secondary, {restore_w, s(kControlH)},
                         !running && !busy && session_ && !options_.offline))
                action([&, name] { restore_obb(g.id, name); });
            }, i + 1 == v.obbs.size());
      }
    });
  }
}

// Description plus the store's "Additional details" list.
void App::draw_about(const meta::Game& g, float width, float side_x, float side_column_w, float side_y) {
  // With a right column (side_x from the description's left), the details
  // go there; otherwise under the description.
  const bool two = side_x > 0;
  const float side_w = two ? side_column_w : width;
  const ImVec2 start = ImGui::GetCursorPos();
  ImGui::BeginGroup();
  description(g.description.empty() ? std::string(tr("A Quest game from your Meta library.")) : g.description, width);
  ImGui::EndGroup();
  const float description_end = ImGui::GetCursorPosY();
  if (two) ImGui::SetCursorPos({start.x + side_x, side_y >= 0 ? side_y : start.y});
  else gap(26);
  ImGui::BeginGroup();
  draw_game_details(g, side_w);
  ImGui::EndGroup();
  if (two) {
    ImGui::SetCursorPos({start.x, std::max(description_end, ImGui::GetCursorPosY())});
    ImGui::Dummy({0, 0});
  }
}

// The store's "Additional details": a key/value list `width` wide. About shows
// it beside the description; the other narrow tabs in the right column.
void App::draw_game_details(const meta::Game& g, float width) {
  const auto* local = installed(g.id);
  auto detail = details_.find(g.id);
  const float side_w = width;
  // --smoke-view game-about-details scrolls the list into view for screenshots.
  if (static int frames = 0; options_.smoke_view == "game-about-details" && frames++ < 60) ImGui::SetScrollHereY(0.3f);
  // i18n: Heading of the store details beside a game's description.
  heading(tr("Additional details"));
  gap(10);
  std::vector<std::pair<std::string, std::string>> rows;
  if (!g.publisher.empty()) rows.emplace_back(tr("Publisher"), g.publisher);
  if (local) {
    rows.emplace_back(tr("Installed version"), local->plan.version.empty() ? std::string(tr("Unknown")) : local->plan.version);
    rows.emplace_back(tr("Size on disk"), bytes(local->bytes));
  }
  if (detail != details_.end()) {
    if (!detail->second.version.empty()) rows.emplace_back(tr("Latest version"), detail->second.version);
    if (detail->second.size && !local) rows.emplace_back(tr("Download size"), bytes(detail->second.size));
  }
  auto owners = game_owners(g.id);
  if (!owners.empty()) {
    std::string names;
    for (auto& k : owners)
      if (auto* a = account(k)) names += (names.empty() ? "" : ", ") + account_name(*a);
    rows.emplace_back(owners.size() > 1 ? tr("Owned by") : tr("Owner"), names);
  }
  rows.emplace_back(tr("Platform"), "Meta Quest");
  float key_w = std::min(s(150), side_w * 0.42f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float y = p.y;
  for (size_t i = 0; i < rows.size(); ++i) {
    float wrap = side_w - key_w;
    ImVec2 vs = measure(fonts().regular, kBody, rows[i].second, wrap);
    float h = std::round(vs.y + s(24));
    draw_text(dl, fonts().regular, kBody, {std::round(p.x), std::round(y + s(12))}, color::text2, rows[i].first);
    // Values sit flush right, as in the info card beside the cover.
    draw_text(dl, fonts().regular, kBody, {std::round(p.x + side_w - vs.x), std::round(y + s(12))}, color::text,
              rows[i].second, wrap);
    y += h;
    if (i + 1 < rows.size()) hline(dl, p.x, p.x + side_w, y);
  }
  ImGui::Dummy({side_w, y - p.y});
  if (details_pending_.contains(g.id)) {
    gap(10);
    ImGui::BeginGroup();
    spinner(7, color::text3);
    ImGui::SameLine(0, s(8));
    text(fonts().regular, kSmall, color::text3, tr("Checking the latest release\xE2\x80\xA6"), false);
    ImGui::EndGroup();
  } else if (auto e = detail_errors_.find(g.id); e != detail_errors_.end()) {
    gap(10);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + side_w);
    text(fonts().regular, kSmall, color::warning, e->second);
    ImGui::PopTextWrapPos();
    gap(6);
    if (button((std::string(tr("Try again")) + "##details").c_str(), icons::refresh, Tone::secondary, {0, s(34)})) select(g.id);
  }
}

// "Playing as" / "Owned by" pill. With several owning accounts it opens a
// picker; the choice applies to this game only.
void App::draw_owner(const meta::Game& g, bool installed, float w) {
  auto owners = game_owners(g.id);
  std::string key = owner_for(g.id);
  const AccountView* a = account(key);
  if (!a) return;
  bool pick = owners.size() > 1;
  // i18n: Row label before the account a game plays as, installs with or is owned by.
  std::string lead = installed ? tr("Playing as") : pick ? tr("Installing with") : tr("Owned by");
  std::string name = account_name(*a);
  ImFont* rf = fonts().regular;
  ImFont* sf = fonts().semibold;
  float r = s(12), h = s(38);
  bool chev = pick && fonts().icons;
  ImVec2 p{};
  bool clicked = false;
  ImGui::PushID("owner");
  setting_row(lead, !installed && key != account_key_ ? "Installing switches to this account." : "", w, h, [&] {
    p = ImGui::GetCursorScreenPos();
    bool hovered = false;
    if (pick) {
      clicked = ImGui::InvisibleButton("##owner", {w, h});
      hovered = ImGui::IsItemHovered();
      if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    } else {
      ImGui::Dummy({w, h});
    }
    float t = anim(ImGui::GetID("hover"), hovered ? 1.f : 0.f, 18);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, {p.x + w, p.y + h}, color::mix(color::surface_hi, color::surface_top, t), h * 0.5f);
    const float inset = std::round(h * 0.5f - r);
    avatar(dl, {p.x + inset + r, p.y + h * 0.5f}, r, a, false, kLabel);
    const float left = inset + 2 * r + s(8);
    const auto shown = ellipsize(sf, kSmall, name, w - left - (pick ? left : s(14)));
    const float x = p.x + (pick ? (w - measure(sf, kSmall, shown).x) * 0.5f : left);
    draw_text(dl, sf, kSmall, {std::round(x), text_y(sf, kSmall, p.y, h)}, color::text, shown);
    if (chev) draw_glyph(dl, icons::chevron_down, kLabel, {p.x + w - s(18), p.y + h * 0.5f}, color::text2);
  });
  if (clicked) ImGui::OpenPopup("owner-picker");
  place_menu({p.x + w, p.y}, h, int(owners.size()) * s(52) + s(12));
  if (begin_menu("owner-picker")) {
    for (const auto& k : owners) {
      const AccountView* o = account(k);
      if (!o) continue;
      ImGui::PushID(k.c_str());
      ImVec2 q = ImGui::GetCursorScreenPos();
      float rw = s(300), rh = s(50);
      bool usable = o->signed_in && !o->needs_reauth;
      bool chosen = ImGui::InvisibleButton("##pick", {rw, rh});
      bool hov = ImGui::IsItemHovered();
      if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImDrawList* pdl = ImGui::GetWindowDrawList();
      if (hov) pdl->AddRectFilled(q, {q.x + rw, q.y + rh}, color::surface_top, s(8));
      avatar(pdl, {q.x + s(24), q.y + rh * 0.5f}, s(15), o, false, kLabel);
      float tx = q.x + s(50);
      draw_text(pdl, sf, kSmall + 1, {std::round(tx), text_y(sf, kSmall + 1, q.y + rh * 0.5f - s(9))}, color::text,
                ellipsize(sf, kSmall + 1, account_name(*o), rw - s(50) - s(34)));
      std::string state = !usable ? tr("Reconnect to play") : k == account_key_ ? tr("Active account") : tr("Signed in");
      draw_text(pdl, rf, kLabel + 0.5f, {std::round(tx), text_y(rf, kLabel + 0.5f, q.y + rh * 0.5f + s(9))},
                usable ? color::text3 : color::warning, state);
      if (k == key) draw_glyph(pdl, icons::check, kSmall, {q.x + rw - s(20), q.y + rh * 0.5f}, color::accent_text);
      if (chosen) {
        owner_pick_[g.id] = k;
        ImGui::CloseCurrentPopup();
      }
      ImGui::PopID();
    }
    end_menu();
  }
  ImGui::PopID();
}

// Add-ons, judged by the account that owns the game. Owned ones come first;
// the unowned catalog is collapsed because some games list dozens of SKUs.
void App::draw_addons(const meta::Game& g, float width) {
  auto list = addons(g.id);
  bool checking = addons_pending_.contains(g.id) || details_pending_.contains(g.id);
  const auto* local = installed(g.id);
  bool running = running_.contains(g.id) && running_[g.id].process.active();
  auto owners = game_owners(g.id);
  bool active_owns = std::ranges::find(owners, account_key_) != owners.end();
  std::ranges::sort(list, [](const meta::Addon& a, const meta::Addon& b) {
    if (a.owned != b.owned) return a.owned;
    return lowercase(a.name) < lowercase(b.name);
  });
  bool known = std::ranges::all_of(list, &meta::Addon::ownership_known);
  size_t owned = std::ranges::count(list, true, &meta::Addon::owned);
  size_t to_install = std::ranges::count_if(list, [](auto& a) { return a.owned && !a.installed && !a.downloading; });
  ImFont* rf = fonts().regular;
  ImFont* sf = fonts().semibold;

  // Summary line with refresh and bulk install on the right, all on the
  // 36 px control line.
  float top = ImGui::GetCursorPosY();
  float left_x = ImGui::GetCursorPosX();
  std::string summary = list.empty() ? std::string(tr("Checking what's available\xE2\x80\xA6"))
                        : !known ? trf("Add-ons  {0}", list.size())
                        // i18n: Add-ons summary: {0} add-ons the account owns, {1} add-ons the game has.
                        : owned      ? trf("{0} owned  \xC2\xB7  {1} available", owned, list.size())
                                     // i18n: Add-ons summary; {0} is how many add-ons the game has.
                                     : trf("{0} available  \xC2\xB7  none owned by this account", list.size());
  {
    ImVec2 sp = ImGui::GetCursorScreenPos();
    draw_text(ImGui::GetWindowDrawList(), rf, kBody, {std::round(sp.x), text_y(rf, kBody, sp.y, s(36))}, color::text2,
              summary);
  }
  float right = left_x + width;
  if (checking) {
    ImGui::SetCursorPos({right - s(26), top + s(10)});
    spinner(8, color::text3);
  } else {
    ImGui::SetCursorPos({right - s(36), top});
    if (icon_button("refresh-addons", icons::refresh, nullptr, 36, session_ && !options_.offline, true)) {
      if (!details_.contains(g.id)) {
        select(g.id);
      } else {
        addons_.erase(g.id);
        refresh_addons(g.id);
      }
    }
    if (to_install > 1 && local && active_owns) {
      // i18n: Button installing every add-on the account owns; {0} is how many.
      std::string bulk = trf("Install all owned ({0})", to_install);
      float bw = button_width(bulk, icons::download);
      ImGui::SetCursorPos({right - s(36) - s(10) - bw, top});
      if (button((bulk + "##addons").c_str(), icons::download, Tone::secondary, {bw, s(36)},
                 session_ && !options_.offline))
        action([&] { install_all_owned_addons(g.id); });
    }
  }
  ImGui::SetCursorPos({left_x, top + s(48)});

  if (!active_owns && !owners.empty()) {
    begin_card("addons-owner", width);
    text(rf, kBody, color::text2, tr("Add-ons are checked against the account that owns this game."));
    if (const AccountView* o = account(owner_for(g.id))) {
      gap(12);
      // i18n: Button switching to another account; {0} is its name.
      std::string label_text = trf("Switch to {0}", account_name(*o)) + "##addons-switch";
      if (button(label_text.c_str(), icons::swap, Tone::secondary, {0, s(38)}, o->signed_in && !o->needs_reauth))
        action([&, key = o->key] { switch_account(key); });
    }
    end_card();
    return;
  }
  if (list.empty()) return;
  std::string app_error;
  if (auto e = addon_errors_.find(g.id); e != addon_errors_.end()) {
    app_error = e->second;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    text(rf, kSmall, color::warning, app_error);
    ImGui::PopTextWrapPos();
    gap(10);
  }

  begin_card("addons", width, {20, 6});
  auto row = [&](const meta::Addon& a, bool last) {
    ImGui::PushID(a.sku.c_str());
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    bool own_error = !a.error.empty() && a.error != app_error;
    float h = s(own_error ? 82 : 64);
    float ctrl_w = s(200);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##row", {std::max(s(40), w - ctrl_w), h});
    float cy = std::round(p.y + s(32));
    draw_text(dl, sf, kBody, {std::round(p.x), text_y(sf, kBody, cy - s(10))}, a.owned ? color::text : color::text2,
              ellipsize(sf, kBody, a.name, w - ctrl_w - s(16)));
    std::string sub;
    if (a.downloading)
      // i18n: An add-on's download progress: {0} done of {1} in all.
      sub = a.total ? trf("Downloading  \xC2\xB7  {0} of {1}", bytes(a.done), bytes(a.total)) : std::string(tr("Queued"));
    else if (a.installed)
      sub = a.size ? tr("Installed") + std::string("  \xC2\xB7  ") + bytes(a.size) : std::string(tr("Installed"));
    else if (!a.ownership_known)
      sub = tr("Ownership unknown");
    else if (a.owned)
      // i18n: An add-on the account owns but has not installed.
      sub = a.size ? tr("Owned") + std::string("  \xC2\xB7  ") + bytes(a.size) : std::string(tr("Owned"));
    else
      // i18n: An add-on the account does not own; "Meta store" follows its price.
      sub = a.price_text.empty() ? std::string(tr("Available in the Meta store")) : a.price_text + "  \xC2\xB7  " + tr("Meta store");
    draw_text(dl, rf, kSmall, {std::round(p.x), text_y(rf, kSmall, cy + s(10))}, color::text3, sub);
    if (own_error)
      draw_text(dl, rf, kSmall, {std::round(p.x), text_y(rf, kSmall, cy + s(30))}, color::warning,
                ellipsize(rf, kSmall, a.error, w - ctrl_w - s(16)));

    float cx = p.x + w;
    if (a.installed) {
      ImGui::SetCursorScreenPos({cx - s(36), cy - s(18)});
      if (icon_button("remove", icons::trash, running ? tr("Close the game to remove add-ons") : nullptr, 36,
                      !running && !downloads_->busy()))
        action([&] { uninstall_addon(g.id, a.sku); });
      float bw = badge_width(tr("Installed"), icons::check);
      ImGui::SetCursorScreenPos({cx - s(36) - s(10) - bw, cy - s(11)});
      badge(tr("Installed"), color::text, color::surface_top, icons::check);
    } else if (a.downloading) {
      float bw = s(150);
      ImGui::SetCursorScreenPos({cx - bw, cy - s(2)});
      progress_bar(a.total ? float(double(a.done) / double(a.total)) : 0.f, {bw, s(4)}, !a.total);
    } else if (a.owned) {
      float bw = button_width(tr("Install"), icons::download);
      ImGui::SetCursorScreenPos({cx - bw, cy - s(18)});
      bool can = local && session_ && !options_.offline;
      if (button((std::string(tr("Install")) + "##addon").c_str(), icons::download, Tone::secondary, {bw, s(36)}, can))
        action([&] { install_addon(g.id, a.sku); });
      if (!local && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) tooltip(tr("Install the game first"));
    } else if (a.ownership_known) {
      float bw = badge_width(tr("Not owned"));
      ImGui::SetCursorScreenPos({cx - bw, cy - s(11)});
      badge(tr("Not owned"), color::text3, color::surface_hi);
    }
    if (!last) hline(dl, p.x, p.x + w, p.y + h);
    ImGui::SetCursorScreenPos({p.x, p.y + h + s(1)});
    ImGui::Dummy({w, 0});
    ImGui::PopID();
  };

  size_t unowned = list.size() - owned;
  size_t preview = !known ? list.size() : owned ? 0 : 3;
  bool expanded = addons_expanded_.contains(g.id);
  size_t shown = owned + (expanded ? unowned : std::min(unowned, preview));
  bool toggle_row = unowned > preview;
  for (size_t i = 0; i < shown; ++i) row(list[i], i + 1 == shown && !toggle_row);
  if (toggle_row) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = s(48);
    if (ImGui::InvisibleButton("##more-addons", {w, h})) {
      if (expanded) addons_expanded_.erase(g.id);
      else addons_expanded_.insert(g.id);
    }
    bool hov = ImGui::IsItemHovered();
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    size_t hidden = unowned - std::min(unowned, preview);
    std::string more = expanded ? std::string(tr("Show fewer"))
                                // i18n: Expands the list of add-ons the account does not own; {0} is how many.
                                : trn("Show {0} more add-on you don't own", "Show {0} more add-ons you don't own", hidden);
    ImVec2 ms = measure(sf, kSmall + 1, more);
    ImU32 col = hov ? color::text : color::accent_text;
    draw_text(dl, sf, kSmall + 1, {std::round(p.x), text_y(sf, kSmall + 1, p.y, h)}, col, more);
    draw_glyph(dl, expanded ? icons::chevron_up : icons::chevron_down, kLabel, {p.x + ms.x + s(14), p.y + h * 0.5f}, col);
  }
  end_card();
}

// ---------------------------------------------------------------------------
void App::draw_downloads(const std::vector<download::Job>& jobs) {
  const float after_title = ImGui::GetCursorPosY() + s(kHeaderHeight + kTitleGap);
  page_title(tr("Downloads"));
  ImGui::SetCursorPosY(std::round(after_title));
  if (jobs.empty()) {
    // Centred in the page below the title; the block's height comes from the last frame.
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID("empty-downloads");
    const float block = storage->GetFloat(id, s(260)), top = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(top + std::max(0.f, (ImGui::GetContentRegionAvail().y - block) * 0.5f - s(kHeaderHeight)));
    const float start = ImGui::GetCursorPosY();
    empty_state(icons::download, tr("No downloads"), "");
    gap(22);
    float bw = row_button_w(tr("Go to library"));
    ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - bw) * 0.5f + ImGui::GetCursorPosX());
    if (button(tr("Go to library"), 0, Tone::secondary, {bw, s(kControlH)})) page_ = 0;
    storage->SetFloat(id, ImGui::GetCursorPosY() - start);
    return;
  }
  float w = std::min(ImGui::GetContentRegionAvail().x, s(kPageWidth));
  begin_card("downloads", w, {20, 6});
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float row_w = ImGui::GetContentRegionAvail().x;
  const float spacing = ImGui::GetStyle().ItemSpacing.y;
  float y = origin.y;
  for (size_t index = 0; index < jobs.size(); ++index) {
    const auto& j = jobs[index];
    const ImVec2 p{origin.x, y};
    const float h = s(j.error.empty() ? 96 : 116);
    // Round the stride once. Truncating every screen position changes the
    // height of the queue as rows scroll above zero at fractional scales.
    y += std::round(h + s(1) + spacing);
    if (!ImGui::IsRectVisible(p, {p.x + row_w, y - spacing})) continue;
    ImGui::PushID(int(index));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float thumb_h = std::round(s(63)), thumb_w = std::round(s(112));
    const ImVec2 thumb_p{p.x, std::round(p.y + (h - thumb_h) * 0.5f)};
    ImGui::SetCursorScreenPos(thumb_p);
    art(j.app_id, {thumb_w, thumb_h}, s(8));
    dl->AddRect(thumb_p, {thumb_p.x + thumb_w, thumb_p.y + thumb_h}, color::stroke, s(8), 0,
                std::max(1.f, std::round(s(1))));
    float x = std::round(p.x + thumb_w + s(18));
    // Title, state and progress stack centered on the thumbnail.
    float mid = std::round(p.y + h * 0.5f) - (j.error.empty() ? 0 : s(10));
    float right = p.x + row_w;
    std::string title = j.asset_name.empty() ? j.name : j.name + "  \xC2\xB7  " + j.asset_name;
    draw_text(dl, fonts().semibold, kBody, {x, text_y(fonts().semibold, kBody, mid - s(18))}, color::text,
              ellipsize(fonts().semibold, kBody, title, right - x - s(170)));
    bool active = j.active();
    float fraction = j.total ? float(double(j.done) / double(j.total)) : 0.f;
    std::string state = j.importing && j.state == download::State::downloading ? tr("Importing") : state_label(j.state);
    if (j.state == download::State::downloading && j.total) state += std::format("  \xC2\xB7  {:.0f}%", fraction * 100);
    std::string detail = trf("{0} of {1}", bytes(j.done), j.total ? bytes(j.total) : std::string("\xE2\x80\xA6"));
    if (j.bytes_per_second > 0 && j.total > j.done && active) {
      auto seconds = uint64_t(double(j.total - j.done) / j.bytes_per_second);
      detail += std::format("  \xC2\xB7  {}/s  \xC2\xB7  {}", bytes(uint64_t(j.bytes_per_second)), time_left(seconds));
    }
    ImU32 state_col = j.state == download::State::complete ? color::text2
                      : !j.error.empty()                   ? color::warning
                                                           : color::text2;
    draw_text(dl, fonts().regular, kSmall, {x, text_y(fonts().regular, kSmall, mid + s(2))}, state_col,
              j.state == download::State::complete ? state : state + "  \xC2\xB7  " + detail);
    if (j.state != download::State::complete) {
      ImGui::SetCursorScreenPos({x, mid + s(18)});
      progress_bar(fraction, {right - x - s(170), s(4)}, active && !j.total);
    }
    if (!j.error.empty())
      draw_text(dl, fonts().regular, kSmall, {x, text_y(fonts().regular, kSmall, mid + s(36))}, color::warning,
                ellipsize(fonts().regular, kSmall, j.error, right - x - s(170)));
    // Queue order, pause or resume, and cancel, right to left.
    float by = p.y + (h - s(36)) * 0.5f;
    ImGui::SetCursorScreenPos({right - s(36), by});
    if (j.state == download::State::complete) {
      if (icon_button("clear", icons::cancel, nullptr, 36))
        action([&] { downloads_->remove(j, false); });
      draw_glyph(dl, icons::check, kBody + 2, {right - s(58), p.y + h * 0.5f}, color::positive);
    } else {
      if (icon_button("cancel", icons::cancel, nullptr, 36)) cancel_target_ = j;
      ImGui::SetCursorScreenPos({right - s(76), by});
      if (active) {
        if (icon_button("pause", icons::pause, nullptr, 36, true, true))
          downloads_->cancel(j.app_id);
      } else if (icon_button("resume", icons::resume, nullptr, 36, session_ && !options_.offline, true)) {
        action([&] { downloads_->resume(j, session_->access_token); });
      }
      ImGui::SetCursorScreenPos({right - s(116), by});
      if (icon_button("later", icons::chevron_down, nullptr, 36, index + 1 < jobs.size()))
        downloads_->move(j, 1);
      ImGui::SetCursorScreenPos({right - s(156), by});
      if (icon_button("sooner", icons::chevron_up, nullptr, 36, index > 0)) downloads_->move(j, -1);
    }
    if (index + 1 < jobs.size()) hline(dl, p.x, right, p.y + h);
    ImGui::PopID();
  }
  ImGui::SetCursorScreenPos({origin.x, y - spacing});
  ImGui::Dummy({row_w, 0});
  end_card();
}

// ---------------------------------------------------------------------------
enum class DisplayPage { overview, resolution, dynamic, foveation, rate, mirror };

// The current ImGui ID scope keeps navigation separate for each game.
static DisplayPage display_page(std::string_view view) {
  using enum DisplayPage;
  DisplayPage initial = overview;
  if (view == "display-menu" || view == "game-settings-menu") initial = resolution;
  if (view.ends_with("-dynamic-resolution")) initial = dynamic;
  if (view.starts_with("display-foveation")) initial = foveation;
  if (view == "display-rates") initial = rate;
  if (view.starts_with("display-mirror")) initial = mirror;
  return DisplayPage(ImGui::GetStateStorage()->GetInt(ImGui::GetID("display-page"), int(initial)));
}

// Changes apply as they are made; text fields save when editing ends.
void App::draw_settings() {
  page_title(tr("Settings"));
  title_gap();
  // Settings use the page's full width.
  float w = ImGui::GetContentRegionAvail().x;
  if (shows(Feature::display) && display_page(options_.smoke_view) != DisplayPage::overview) {
    draw_display_card(settings_.display, false, w);
    return;
  }
  const float field_w = std::min(s(380), w * 0.48f);
  auto input = [&](const char* id, std::string* value, const char* hint, LocationUse use) {
    return [=, this] {
      const auto field = location_field(id, hint, value, field_w);
      if (field.committed) action([&] { save_settings(); });
      if (field.browse) choose_location({}, use, *value);
    };
  };

  heading(tr("Appearance"));
  begin_card("appearance", w, {22, 2});
  {
    static const char* sizes[] = {"100%", "115%", "130%", "150%"};
    static constexpr int percents[] = {100, 115, 130, 150};
    int choice = int(std::ranges::find(percents, settings_.interface_size) - std::begin(percents));
    if (choice == 4) choice = 0;
    float dw = s(180);
    setting_row(tr("Interface size"), "Makes text and everything else in Venture larger.", dw, s(38), [&] {
      if (dropdown("interface-size", "", sizes, 4, &choice, dw))
        action([this, size = percents[choice]] {
          settings_.interface_size = size;
          save_settings();
          fit_window();
          theme();
        });
    });
  }
  divider();
  draw_language_row();
  ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
  end_card();
  gap(20);

  heading(tr("Library"));
  begin_card("library", w, {22, 2});
  // Each row the host supports (host_features.h), with a divider after it.
  if (shows(Feature::games_folder)) {
    setting_row(tr("Games folder"), "New downloads go here. Games already installed stay where they are.", field_w,
                s(38), input("##games", &settings_games_, "", LocationUse::games));
    divider();
  }
  if (shows(Feature::game_cache)) {
    setting_row(tr("Game cache folder"), "", field_w, s(38), [&] {
      const bool custom = !settings_.cache.empty();
      const auto field = location_field("##game-cache", tr("With each game"), &settings_cache_,
                                        field_w - (custom ? s(44) : 0));
      if (custom) {
        ImGui::SameLine(0, s(6));
        if (icon_button("reset-game-cache", icons::cancel, tr("Store caches with each game"), 38)) {
          action([&] { set_cache_location({}); });
          return;
        }
      }
      if (field.committed) {
        const auto requested = std::exchange(settings_cache_, paths::utf8(settings_.cache));
        action([&] { set_cache_location(paths::from_utf8(requested)); });
      }
      if (field.browse)
        choose_location({}, LocationUse::cache, settings_cache_.empty()
            ? paths::utf8(paths::launch_program().parent_path()) : settings_cache_);
    }, [&] {
      icon_button("game-cache-help", icons::info,
                  tr("Leave empty to store caches with each game, or choose one folder for all games. Changing this setting leaves previous caches in place."),
                  kHelpIcon);
    });
    divider();
  }
  if (shows(Feature::adb_location)) {
    setting_row(tr("Android platform-tools (adb)"),
                "Used to import games from a headset. Leave empty to find adb automatically.", field_w, s(38),
                input("##adb", &settings_adb_, tr("Found automatically"), LocationUse::adb));
    divider();
  }
  if (shows(Feature::steam)) {
    setting_row(tr("Add games to Steam"), "Installed games appear in Steam and SteamVR after Steam restarts.", s(44),
                s(24), [&] {
                  if (toggle("steam", &settings_.add_games_to_steam)) action([&] { save_settings(); });
                });
    if (settings_.add_games_to_steam) {
      detail_row(tr("Add new games to Steam"), "On by default. Each game's menu can add or remove it later.", s(44),
                  s(24), [&] {
                    if (toggle("steam-new", &settings_.steam_add_new)) action([&] { save_settings(); });
                  });
    }
    divider();
  }
  {
    // i18n: Choices for "Downloads at once".
    const char* counts[] = {tr("One at a time"), "2", "3", "4"};
    int choice = std::clamp(settings_.parallel_downloads, 1, 4) - 1;
    float dw = s(180);
    setting_row(tr("Downloads at once"),
                "More games download side by side on a fast connection. A game's own files and add-ons still "
                "download one after another.",
                dw, s(38), [&] {
      if (dropdown("parallel-downloads", "", counts, 4, &choice, dw))
        action([this, jobs = choice + 1] {
          settings_.parallel_downloads = jobs;
          save_settings();
        });
    });
  }
  divider();
  if (shows(Feature::install_ask)) {
    setting_row(tr("Ask when installing"),
                "Installing a new game asks which drive it goes to and whether it goes to Steam.", s(44), s(24), [&] {
                  if (toggle("install-ask", &settings_.install_ask)) action([&] { save_settings(); });
                });
    divider();
  }
  // The info button's tooltip is the row's one-line description.
  setting_row(tr("Look up imported games online"),
              "Finds the store page of an imported game no account owns on OculusDB. Only its package name is sent.",
              s(44), s(24), [&] {
                if (toggle("lookup-imports", &settings_.lookup_imports_online))
                  action([&] {
                    // Turned on: imports that found nothing are looked up again.
                    if (settings_.lookup_imports_online) {
                      store_link_tried_.clear();
                      std::error_code ec;
                      fs::remove(data_ / "cache" / "store-links.json", ec);
                    }
                    save_settings();
                  });
              }, [&] {
                icon_button("lookup-imports-help", icons::info,
                            tr("Finds an imported game's store page on OculusDB. Only its package name is sent."),
                            kHelpIcon);
              });
  if (shows(Feature::steam) && steam_pending_ && settings_.add_games_to_steam) {
    divider();
    float bw = row_button_w(steam_restart_ ? tr("Waiting for Steam to close") : tr("Restart Steam"));
    const std::string steam_row_label =
        steam_pending_games_ > 0
            // i18n: Settings row; {0} is how many games are waiting to sync to Steam.
            ? trn("{0} game is waiting for Steam", "{0} games are waiting for Steam", steam_pending_games_)
            // i18n: Settings row when removed shortcuts are waiting for Steam to restart.
            : std::string(tr("Steam shortcuts are waiting for Steam"));
    setting_row(steam_row_label, "Steam adds them the next time it starts.", bw, s(38), [&] {
      if (button(steam_restart_ ? tr("Waiting for Steam to close") : tr("Restart Steam"), 0, Tone::secondary,
                 {bw, s(38)}, !steam_restart_))
        restart_steam();
    });
  }
  ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
  end_card();
  gap(20);

  // --smoke-view display* scrolls the Display card into view for screenshots.
  if (shows(Feature::display)) {
    if (options_.smoke_view.starts_with("display")) ImGui::SetScrollHereY(0.0f);
    draw_display_card(settings_.display, false, w);
    gap(20);
  }

  // i18n: Settings card heading: the headset and controllers games are told they run on, and the headset the Meta store is told.
  heading(tr("Emulated headset"));
  // --smoke-view settings-device scrolls the card into view for screenshots.
  if (options_.smoke_view.starts_with("settings-device")) ImGui::SetScrollHereY(0.0f);
  begin_card("device", w, {22, 2});
  draw_device_rows(nullptr, false);
  ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
  end_card();
  gap(20);

#ifdef __ANDROID__
  if (const double now = wall_time(); now - layers_checked_ >= 5) {
    layers_checked_ = now;
    action([&] { layer_providers_ = headset::available_layers(); });
  }
  if (!layer_providers_.empty()) {
    heading(tr("OpenXR layers from installed apps"));
    begin_card("openxr-providers", w, {22, 14});
    text(fonts().regular, kBody, color::text2,
         tr("Only enable apps you trust. Their code runs inside compatible games. Changes apply the next time you play "
            "through Venture. Enable an app again after it updates."));
    for (const auto& provider : layer_providers_) {
      divider();
      ImGui::PushID(provider.package.c_str());
      const auto key = provider.key();
      bool enabled = settings_.approved_openxr_layers.contains(key);
      setting_row(provider.package + " " + provider.version, "", s(44), s(24), [&] {
        if (toggle("enabled", &enabled)) action([&] {
          if (enabled) settings_.approved_openxr_layers.insert(key);
          else settings_.approved_openxr_layers.erase(key);
          save_settings();
        });
      });
      ImGui::PopID();
    }
    ImGui::Dummy({0, 0});
    end_card();
    gap(20);
  }
#endif

  // Game language is available even when the OS chooses the XR runtime.
  {
    heading(tr("Runtime"));
    // --smoke-view settings-runtime(-texture-warning) shows the Runtime card at the top for screenshots.
    if (options_.smoke_view.starts_with("settings-runtime")) ImGui::SetScrollHereY(0.0f);
    begin_card("runtime", w, {22, 2});
  }
  if (shows(Feature::vr_runtime)) {
    // The OpenXR runtime games run on: the system's active one, or one the player
    // picks (a headset on SteamVR while another runtime is active, #161).
    if (const double now = wall_time(); now - xr_runtimes_checked_ >= 3) {
      xr_runtimes_checked_ = now;
      xr_runtimes_ = openxr_layers::installed_runtimes();
      // --smoke-view settings-runtime-xr: two runtimes for screenshots, the list open.
      if (options_.smoke_view == "settings-runtime-xr")
        xr_runtimes_ = {{"C:/Program Files/Virtual Desktop Streamer/OpenXR/virtualdesktop-openxr.json", "VirtualDesktopXR", true},
                        {"C:/Program Files (x86)/Steam/steamapps/common/SteamVR/steamxr_win64.json", "SteamVR", false}};
    }
    std::string active_name;
    for (const auto& r : xr_runtimes_)
      if (r.active) active_name = r.name;
    // i18n: Settings > VR runtime, the default choice: the system's active OpenXR runtime, its name after.
    std::string first = tr("Default");
    if (!active_name.empty()) first += " (" + active_name + ")";
    std::vector<std::string> names{first};
    std::vector<std::string> manifests{""};
    for (const auto& r : xr_runtimes_) {
      names.push_back(r.name);
      manifests.push_back(paths::utf8(r.manifest));
    }
    int choice = 0;
    if (!settings_.xr_runtime.empty()) {
      const auto chosen = paths::from_utf8(settings_.xr_runtime);
      std::error_code ec;
      for (size_t i = 1; i < manifests.size() && !choice; ++i)
        if (std::filesystem::equivalent(paths::from_utf8(manifests[i]), chosen, ec)) choice = int(i);
      if (!choice) {
        // i18n: Settings > VR runtime: a chosen runtime that is no longer installed.
        names.push_back(openxr_layers::runtime_name(chosen) + " (" + tr("not found") + ")");
        manifests.push_back(settings_.xr_runtime);
        choice = int(names.size()) - 1;
      }
    }
    std::vector<const char*> items;
    for (const auto& n : names) items.push_back(n.c_str());
    const float dw = std::clamp(dropdown_width("", items.data(), int(items.size())), s(180), s(320));
    // i18n: Settings row: which installed OpenXR runtime games run on.
    setting_row(tr("VR runtime"),
                // i18n: Settings > VR runtime, under the row's name.
                tr("The OpenXR runtime games run on. Pick your headset's runtime when another is active, such as "
                   "SteamVR for a Steam Frame while Virtual Desktop is active."),
                dw, s(38), [&] {
      static bool smoke_open = options_.smoke_view == "settings-runtime-xr";
      if (smoke_open) {
        ImGui::PushID("xr-runtime");
        ImGui::OpenPopup("##menu");
        ImGui::PopID();
        smoke_open = false;
      }
      if (dropdown("xr-runtime", "", items.data(), int(items.size()), &choice, dw))
        action([this, manifest = manifests[size_t(choice)]] {
          settings_.xr_runtime = manifest;
          save_settings();
        });
    });
    divider();
  }
  if (shows(Feature::passthrough)) {
    // Automatic picks what the VR runtime or headset offers; Color key is the
    // user's choice for a streaming tool that keys a color (never automatic).
    // i18n: Choices for "Passthrough (mixed reality)": Color key shows a chosen color as see-through.
    const char* modes[] = {tr("Automatic"), tr("Color key"), tr("Off")};
    int mode = !settings_.passthrough ? 2 : settings_.color_key ? 1 : 0;
    float dw = s(180);
    setting_row(tr("Passthrough (mixed reality)"), "", dw, s(38), [&] {
      if (dropdown("passthrough", "", modes, 3, &mode, dw))
        action([this, mode] {
          settings_.passthrough = mode != 2;
          settings_.color_key = mode == 1;
          save_settings();
        });
    }, [&] {
      if (icon_button("passthrough-help", icons::info, tr("Mixed reality setups (opens the Venture wiki)"), kHelpIcon))
        action([] { open_url("https://github.com/Villagers654/Venture/wiki/Mixed-Reality"); });
    });
    if (settings_.passthrough && settings_.color_key) {
      // The common defaults of keying tools, magenta first (rare in games).
      // i18n: Key colors for passthrough by color key.
      const char* names[] = {tr("Magenta"), tr("Green"), tr("Blue"), tr("Black"), tr("Custom")};
      static const char* hexes[] = {"FF00FF", "00FF00", "0000FF", "000000"};
      const auto upper = [](std::string text) {
        for (auto& c : text) c = char(std::toupper(static_cast<unsigned char>(c)));
        return text;
      };
      int preset = 4;
      for (int i = 0; i < 4; ++i)
        if (upper(settings_.key_color) == hexes[i]) preset = i;
      if (key_custom_) preset = 4;
      const bool custom = preset == 4;
      const float sw = s(38), hw = s(120), gapw = s(10);
      const float cw = sw + gapw + (custom ? hw + gapw : 0) + dw;
      detail_row(tr("Key color"), "", cw, s(38), [&] {
        const auto rgb = environment::parse_color_key(settings_.key_color).value_or(std::array<std::uint8_t, 3>{255, 0, 255});
        const ImVec2 at = ImGui::GetCursorScreenPos();
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(at, {at.x + sw, at.y + sw}, IM_COL32(rgb[0], rgb[1], rgb[2], 255), s(10));
        draw->AddRect(at, {at.x + sw, at.y + sw}, color::stroke_hi, s(10));
        ImGui::Dummy({sw, sw});
        ImGui::SameLine(0, gapw);
        if (custom) {
          if (text_field("##key-hex", "RRGGBB", &settings_key_hex_, hw, ImGuiInputTextFlags_CharsHexadecimal)
                  .committed) {
            if (environment::parse_color_key(settings_key_hex_))
              action([this, hex = upper(settings_key_hex_)] { settings_.key_color = hex; save_settings(); });
            else
              settings_key_hex_ = settings_.key_color;
          }
          ImGui::SameLine(0, gapw);
        }
        int choice = preset;
        if (dropdown("key-color", "", names, 5, &choice, dw))
          action([this, choice] {
            key_custom_ = choice == 4;
            if (choice < 4) settings_.key_color = hexes[choice];
            settings_key_hex_ = settings_.key_color;
            save_settings();
          });
      });
    }
    divider();
  }
  if (shows(Feature::runtime_console)) {
    setting_row(tr("Show runtime console"), "Opens a console window with live output when a game starts.", s(44), s(24),
                [&] {
                  if (toggle("console", &settings_.console)) action([&] { save_settings(); });
                });
    divider();
  }
  if (shows(Feature::game_language)) {
    // i18n: Choices for "Game language": the language games see.
    const char* names[] = {tr("System language"), tr("English (US)"), tr("English (UK)"), tr("German"), tr("French"),
                           tr("Spanish"), tr("Italian"), tr("Portuguese (Brazil)"), tr("Dutch"), tr("Polish"), tr("Russian"),
                           tr("Swedish"), tr("Turkish"), tr("Japanese"), tr("Korean"), tr("Chinese (Simplified)"),
                           tr("Chinese (Traditional)")};
    static const char* tags[] = {"", "en-US", "en-GB", "de-DE", "fr-FR", "es-ES", "it-IT", "pt-BR", "nl-NL",
                                 "pl-PL", "ru-RU", "sv-SE", "tr-TR", "ja-JP", "ko-KR", "zh-Hans-CN", "zh-Hant-TW"};
    constexpr int count = int(std::size(tags));
    int choice = int(std::ranges::find(tags, settings_.game_language) - std::begin(tags));
    if (choice == count) choice = 0;
    float dw = s(180);
    setting_row(tr("Game language"),
                "The language games see as the system language. Most games also have their own language "
                "option; this one is for games that only follow the system.",
                dw, s(38), [&] {
      if (dropdown("language", "", names, count, &choice, dw)) {
        settings_.game_language = tags[choice];
        action([&] { save_settings(); });
      }
    });
    if (shows(Feature::texture_compression) || shows(Feature::translated_code)) divider();
  }
  if (shows(Feature::texture_compression)) {
    // i18n: Choices for "Compress textures".
    const char* modes[] = {tr("Always"), tr("Automatic"), tr("Off")};
    float dw = s(180);
    // i18n: Settings row: store game textures compressed, in less GPU memory.
    setting_row(tr("Compress textures"),
                "Stores game textures at a quarter of the GPU memory, with a small loss of detail. Automatic: "
                "only once the GPU memory in use passes a threshold.",
                dw, s(38), [&] {
      int mode = settings_.texture_compression;
      if (dropdown("textures", "", modes, 3, &mode, dw)) {
        auto apply = [this, mode] {
          settings_.texture_compression = mode;
          save_settings();
        };
        // Down from Always asks first.
        if (settings_.texture_compression_warns(library::texture_compression_modes[settings_.texture_compression],
                                                library::texture_compression_modes[mode]))
          texture_warning_ = apply;
        else action(apply);
      }
    });
  }
  if (shows(Feature::texture_compression) && settings_.texture_compression == 1) {
    static const char* shares[] = {"25%", "50%", "75%", "90%"};
    static constexpr int percents[] = {25, 50, 75, 90};
    int choice = int(std::ranges::find(percents, settings_.texture_compression_threshold) - std::begin(percents));
    if (choice == 4) choice = 1;
    float dw = s(180);
    // i18n: Settings row: GPU memory in use before new textures are compressed.
    detail_row(tr("Compression threshold"),
                "GPU memory in use before new textures are compressed. Lower leaves room for larger games.", dw,
                s(38), [&] {
      if (dropdown("texture-threshold", "", shares, 4, &choice, dw))
        action([this, percent = percents[choice]] {
          settings_.texture_compression_threshold = percent;
          save_settings();
        });
    });
  }
  if (shows(Feature::texture_compression)) divider();
  if (shows(Feature::translated_code)) {
    setting_row(tr("Keep translated code"),
                "Saves the game code Venture translates, so later launches start sooner and load new areas without "
                "stutter. Uses up to about 1 GB of disk per game.",
                s(44), s(24), [&] {
      if (toggle("translated-code", &settings_.keep_translated_code)) action([&] { save_settings(); });
    });
  }
  {
    ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
    end_card();
    gap(20);
  }

  // Venture's own updates, everywhere: the channel applies to the APK too.
  if (options_.smoke_view.starts_with("settings-updates")) ImGui::SetScrollHereY(0.0f);
  // i18n: Settings section: checking for new Venture versions and which kind it offers.
  heading(tr("Updates"));
  begin_card("updates", w, {22, 2});
  // i18n: Settings row: Venture looks for a newer version when it starts.
  setting_row(tr("Check for updates"), "Venture tells you when a new version is out.", s(44), s(24), [&] {
    if (toggle("updates", &settings_.check_updates)) action([&] { save_settings(); });
  });
  if (shows(Feature::steam) && !venture::environment::getenv("FLATPAK_ID")) {
    divider();
    setting_row(tr("Show Venture updates when launching from shortcuts"), "", s(44), s(24), [&] {
      if (toggle("shortcut-updates", &settings_.shortcut_updates)) action([&] { save_settings(); });
    });
  }
  divider();
  {
    // i18n: Update channels (Settings > Updates > Update channel): Stable offers full releases only, Experimental pre-releases too.
    const char* channels[] = {tr("Stable"), tr("Experimental")};
    int choice = settings_.experimental_updates ? 1 : 0;
    const float dw = s(kControlW);
    // i18n: Settings row: which kind of release Venture offers as an update.
    setting_row(tr("Update channel"), "", dw, s(38), [&] {
      if (dropdown("update-channel", "", channels, 2, &choice, dw) && choice != (settings_.experimental_updates ? 1 : 0)) {
        // Experimental asks first; Stable switches at once.
        if (choice == 1) experimental_switch_ = true;
        else action([this] { set_update_channel(false); });
      }
    });
  }
  ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
  end_card();
  gap(20);

  heading(tr("Troubleshooting"));
  begin_card("diagnostics", w, {22, 2});
  {
    // i18n: Choices for "Log detail", from the most detail to the least.
    const char* levels[] = {tr("Trace"), tr("Debug"), tr("Info"), tr("Warnings"), tr("Errors")};
    float dw = s(180);
    setting_row(tr("Log detail"), "More detail helps when reporting a problem.", dw, s(38), [&] {
      if (dropdown("log", "", levels, 5, &settings_.log_level, dw)) action([&] { save_settings(); });
    });
  }
  divider();
  if (shows(Feature::logs_folder)) {
    float bw = row_button_w(tr("Open logs"), icons::folder);
    setting_row(tr("Logs"), "Launcher and game logs are kept on this PC.", bw, s(38), [&] {
      if (button(tr("Open logs"), icons::folder, Tone::secondary, {bw, s(38)}))
        action([&] { open_folder(data_ / "logs"); });
    });
    divider();
  }
  {
    float bw = row_button_w(tr("Upload debug report"));
    setting_row(tr("Debug report"),
                "Uploads the last game launch's logs and this PC's setup and gives you a link to put in a bug "
                "report. Your name, folders and account details are left out.",
                bw, s(38), [&] {
                  if (button(tr("Upload debug report"), 0, Tone::secondary, {bw, s(38)})) share_report({});
                });
  }
#if VENTURE_HEADSET_CHECK
  divider();
  {
    float bw = row_button_w(tr("Check this headset"));
    setting_row(tr("Headset check"),
                "What this headset offers and how each installed game runs on it. The debug report includes it.", bw,
                s(38), [&] {
                  if (button(tr("Check this headset"), 0, Tone::secondary, {bw, s(38)})) {
#ifdef __ANDROID__
                    action([&] {
                      headset_check_ = headset_check().text;
                      headset_check_copied_ = false;
                    });
#else
                    // The runtime's check can take seconds (an OpenXR instance): off the UI thread.
                    headset_check_ = std::string(tr("Checking...")) + "\n";
                    headset_check_copied_ = false;
                    worker_->submit([this, runtime = settings_.runtime,
                                     environment = library::launch_environment(settings_, {}, options_.automation),
                                     data = data_](std::stop_token) -> Worker::Completion {
                      auto text = headset::check_linux(runtime, environment, data).text;
                      return [this, text = std::move(text)] {
                        if (headset_check_) headset_check_ = text;  // still open
                      };
                    });
#endif
                  }
                });
  }
#endif
  ImGui::Dummy({0, 0});  // the last row keeps its bottom padding
  end_card();
  gap(20);

  heading(tr("About"));
  begin_card("about", w, {22, 18});
  {
    ImVec2 p = ImGui::GetCursorScreenPos();
    p = {std::round(p.x), std::round(p.y)};
    float m = std::round(s(44));
    ImDrawList* adl = ImGui::GetWindowDrawList();
    if (SDL_Texture* mark = logo(int(m)))
      draw_image(adl, ImTextureID(reinterpret_cast<uintptr_t>(mark)), p, {p.x + m, p.y + m});
    float tx = std::round(p.x + m + s(16)), cy = p.y + m * 0.5f;
    draw_text(adl, fonts().semibold, kBody, {tx, text_y(fonts().semibold, kBody, cy - s(10))}, color::text, "Venture");
    draw_text(adl, fonts().regular, kSmall, {tx, text_y(fonts().regular, kSmall, cy + s(10))}, color::text2,
              trf("Version {0}", version_));
    float bw = row_button_w(tr("Join our Discord"), icons::people);
    // i18n: Button in Settings > About that opens the Ko-fi donation page.
    const char* donate = tr("Donate on Ko-fi");
    float dw = row_button_w(donate, icons::people);
    ImGui::Dummy({m, m});
    float right = p.x + ImGui::GetContentRegionAvail().x;
    // Side by side when they fit beside the version, else the donate button under Discord's.
    float text_right = tx + std::max(measure(fonts().semibold, kBody, "Venture").x,
                                     measure(fonts().regular, kSmall, trf("Version {0}", VENTURE_VERSION)).x);
    bool beside = right - bw - s(10) - dw >= text_right + s(16);
    float top = cy - s(19), bottom = p.y + m;
    ImGui::SetCursorScreenPos(beside ? ImVec2{right - bw - s(10) - dw, top} : ImVec2{right - dw, top + s(46)});
    ImGui::PushID("donate");
    if (button(donate, icons::people, Tone::secondary, {dw, s(38)}, true,
               ImTextureID(reinterpret_cast<uintptr_t>(heart(int(std::round(s(16))))))))
      action([] { open_url(kDonate); });
    ImGui::PopID();
    if (!beside) bottom = std::max(bottom, top + s(46) + s(38));
    ImGui::SetCursorScreenPos({right - bw, top});
    if (button((std::string(tr("Join our Discord")) + "##discord").c_str(), icons::people, Tone::secondary, {bw, s(38)}, true,
               ImTextureID(reinterpret_cast<uintptr_t>(discord_logo(int(std::round(s(16))))))))
      action([] { open_url(kDiscord); });
    ImGui::SetCursorScreenPos({p.x, bottom});
    ImGui::Dummy({0, 0});
  }
  end_card();
  gap(30);
  // --smoke-view settings-end (-narrow) shows the bottom for screenshots.
  if (options_.smoke_view.starts_with("settings-end")) ImGui::SetScrollHereY(1.0f);
}

// Settings > Appearance > Language: Automatic (the system's language), English
// and each compiled-in translation by its own name. Applies at once.
void App::draw_language_row() {
  std::vector<std::string_view> codes{"", "en"};
  std::vector<const char*> names{tr("Automatic"), "English"};
  for (const auto& language : i18n::languages()) {
    codes.push_back(language.code);
    names.push_back(language.name.data());
  }
  int choice = int(std::ranges::find(codes, settings_.interface_language) - codes.begin());
  if (choice == int(codes.size())) choice = 0;
  float dw = s(180);
  setting_row(tr("Language"), {}, dw, s(38), [&] {
    if (dropdown("interface-language", "", names.data(), int(names.size()), &choice, dw))
      action([this, code = std::string(codes[choice])] {
        settings_.interface_language = code;
        i18n::set_language(code);
        save_settings();
      });
  });
}

// ---------------------------------------------------------------------------
// Display overrides: resolution and frame rate, in Settings for every game and
// in each game's Settings tab, where "Use global setting" follows Settings.
namespace {
// Display settings (library/display.h): the dropdowns list the choices in this
// order, a game's after "Use global setting".
std::vector<std::string> resolution_ids() {
  std::vector<std::string> ids{"runtime"};
  for (const auto& p : library::headset_presets) ids.emplace_back(p.id);
  ids.emplace_back("percent");
  ids.emplace_back("custom");
  return ids;
}
std::vector<std::string> resolution_names() {
  // i18n: Choices for "Resolution per eye": the VR runtime's own size, headset sizes, a share of the runtime's size, or a typed size.
  std::vector<std::string> names{tr("Runtime default")};
  for (const auto& p : library::headset_presets) names.emplace_back(p.name);
  names.emplace_back(tr("Percent of runtime"));
  names.emplace_back(tr("Custom size"));
  return names;
}
std::vector<std::string> rate_ids() {
  std::vector<std::string> ids{"runtime"};
  for (int hz : library::frame_rates) ids.push_back(std::to_string(hz));
  ids.emplace_back("custom");
  return ids;
}
std::vector<std::string> rate_names() {
  // i18n: Choices for "Frame rate": the VR runtime's own rate, fixed rates, or a typed rate.
  std::vector<std::string> names{tr("Runtime default")};
  for (int hz : library::frame_rates) names.push_back(std::format("{} Hz", hz));
  names.emplace_back(tr("Custom"));
  return names;
}
// A whole-number field drawn as a pill like the dropdowns, its value centered
// in both directions; `suffix` (such as "Hz") follows the value inside the
// pill. Returns true when an edit within [low, high] is committed to `value`.
bool number_field(const char* id, int* value, int low, int high, float width, std::string_view suffix = {},
                  bool show_zero = false, std::string_view zero_text = {}) {
  static std::unordered_map<ImGuiID, std::string> buffers;
  const ImGuiID key = ImGui::GetID(id);
  auto& text = buffers[key];
  if (ImGui::GetActiveID() != key) text = *value || show_zero ? std::to_string(*value) : std::string();
  ImFont* font = fonts().semibold;
  constexpr float size = kSmall + 1;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = s(38);
  const bool hot = ImGui::IsMouseHoveringRect(p, {p.x + width, p.y + h}) || ImGui::GetActiveID() == key;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + width, p.y + h}, color::mix(color::surface_hi, color::surface_top, hot ? 1.f : 0.f),
                    h * 0.5f);
  // Zero shown as a word ("Auto", "Off") while the field is not being typed in.
  if (!zero_text.empty() && text.empty() && ImGui::GetActiveID() != key) {
    suffix = {};
    draw_text(dl, fonts().regular, size,
              {std::round(p.x + (width - measure(fonts().regular, size, zero_text).x) * 0.5f),
               p.y + text_y(fonts().regular, size, 0, h)},
              color::text2, zero_text);
  }
  const float tw = measure(font, size, text).x;
  const float sw = suffix.empty() ? 0 : measure(fonts().regular, size, suffix).x + s(5);
  const float left = std::max(s(8), (width - tw - sw) * 0.5f);
  if (!suffix.empty())
    draw_text(dl, fonts().regular, size, {std::round(p.x + left + tw + s(5)), p.y + text_y(fonts().regular, size, 0, h)},
              color::text2, suffix);
  ImGui::PushFont(font, size);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {left, text_y(font, size, 0, h)});
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
  ImGui::SetNextItemWidth(width - sw);
  ImGui::InputText(id, &text, ImGuiInputTextFlags_CharsDecimal);
  const bool committed = ImGui::IsItemDeactivatedAfterEdit();
  ImGui::PopStyleColor(3);
  ImGui::PopStyleVar();
  ImGui::PopFont();
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, h});
  if (!committed) return false;
  int parsed = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (ec != std::errc{} || end != text.data() + text.size() || parsed < low || parsed > high) return false;
  *value = parsed;
  return true;
}
}  // namespace

const library::HostDisplay* App::host_display() {
  // The runtime rewrites the file while a game starts; a glance every 2 s is plenty.
  const double now = wall_time();
  if (now - host_display_checked_ >= 2) {
    host_display_checked_ = now;
    std::error_code ec;
    const auto file = data_ / "host-display.json";
    const auto time = fs::last_write_time(file, ec);
    if (ec) host_display_.reset();
    else if (time != host_display_time_ || !host_display_) host_display_ = library::load_host_display(data_);
    host_display_time_ = ec ? fs::file_time_type{} : time;
  }
  return host_display_ ? &*host_display_ : nullptr;
}

static void restart_note();

void App::draw_display_card(library::DisplaySettings& d, bool per_game, float width) {
  using enum DisplayPage;
  const char* titles[] = {tr("Display"), tr("Resolution per eye"), tr("Dynamic resolution"),
                          tr("Foveated rendering"), tr("Frame rate"), tr("Desktop mirror")};
  const float top = ImGui::GetCursorPosY();
  const auto key = ImGui::GetID("display-page");
  auto* storage = ImGui::GetStateStorage();
  const auto page = display_page(options_.smoke_view);
  const auto scroll_key = ImGui::GetID("display-return-scroll");
  if (page != overview) {
    // ImGui can dismiss the dropdown in NewFrame, before this handler runs.
    // Let that Escape press close only the dropdown.
    const auto popup_key = ImGui::GetID("display-popup-frame");
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (popup) storage->SetInt(popup_key, ImGui::GetFrameCount());
    const bool back = storage->GetInt(popup_key, -2) < ImGui::GetFrameCount() - 1 &&
                      ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    // Align the back button with the heading as on the Library detail page.
    const auto header = ImGui::GetCursorPos();
    const float bw = button_width(tr("Display"), icons::chevron_left) - s(16);
    const float label_base = baseline(fonts().semibold, kBody, text_y(fonts().semibold, kBody, 0, s(34)));
    const float title_base = baseline(fonts().semibold, kHeading, 0);
    ImGui::SetCursorPos({header.x - s(12), header.y + std::round(title_base - label_base)});
    if (button(tr("Display"), icons::chevron_left, Tone::ghost, {bw, s(34)}) || back)
      storage->SetInt(key, int(overview));
    ImGui::SetCursorPos({header.x + bw, header.y});
  }
  heading(titles[int(page)]);
  begin_card(per_game ? "game-display" : "display", width, {22, 2});
  auto link = [&](DisplayPage target, std::string_view value) {
    const auto row = ImGui::GetCursorScreenPos();
    const ImVec2 bounds{ImGui::GetContentRegionAvail().x, s(kControlH + 2 * kSettingPad)};
    const ImVec2 size{s(kControlW), s(kControlH)};
    setting_row(titles[int(target)], "", size.x, size.y, [&] {
      if (submenu_button(titles[int(target)], value, size, row, bounds)) storage->SetInt(key, int(target));
    });
  };
  auto fields = [&](std::initializer_list<SettingField> rows) {
    bool first = true;
    for (const auto& row : rows) {
      if (row.caption.empty()) continue;
      if (!first) divider();
      setting_row(row.caption, "", s(kControlW), s(kControlH), row.draw);
      first = false;
    }
  };
  const float dw = s(kControlW);
  const auto* host = host_display();
  // A game's dropdowns lead with "Use global setting" (an empty choice).
  auto res_ids = resolution_ids(), res_names = resolution_names(), hz_ids = rate_ids(), hz_names = rate_names();
  if (per_game) {
    res_ids.insert(res_ids.begin(), "");
    res_names.insert(res_names.begin(), tr("Use global setting"));
    hz_ids.insert(hz_ids.begin(), "");
    hz_names.insert(hz_names.begin(), tr("Use global setting"));
  }
  auto pointers = [](const std::vector<std::string>& v) {
    std::vector<const char*> out;
    for (const auto& item : v) out.push_back(item.c_str());
    return out;
  };
  const auto res_items = pointers(res_names), hz_items = pointers(hz_names);
  auto index = [](const std::vector<std::string>& ids, const std::string& value) {
    return int(std::ranges::find(ids, value) - ids.begin()) % int(ids.size());
  };
  // A host that lists its refresh rates switches only to those; the others are dimmed.
  std::unique_ptr<bool[]> dim(new bool[hz_ids.size()]{});
  if (host && !host->rates.empty())
    for (std::size_t i = 0; i < hz_ids.size(); ++i) {
      int hz = 0;
      if (std::from_chars(hz_ids[i].data(), hz_ids[i].data() + hz_ids[i].size(), hz).ec == std::errc{} && hz)
        dim[i] = std::ranges::none_of(host->rates, [&](double r) { return std::abs(r - hz) < 0.5; });
    }
  bool changed = false;
  // --smoke-view display-menu / game-settings-menu / display-rates opens a list once.
  static bool smoke_menu = options_.smoke_view == "display-menu" || options_.smoke_view == "game-settings-menu";
  static bool smoke_rates = options_.smoke_view == "display-rates";
  if (page == resolution) {
    setting_row(tr("Resolution per eye"), "", dw, s(38), [&] {
      if (std::exchange(smoke_menu, false)) {
        ImGui::PushID("resolution");
        ImGui::OpenPopup("##menu");
        ImGui::PopID();
      }
      int choice = index(res_ids, d.resolution);
      if (dropdown("resolution", "", res_items.data(), int(res_items.size()), &choice, dw)) {
        d.resolution = res_ids[choice];
        if (std::ranges::find(library::resolution_percents, d.percent) == std::end(library::resolution_percents))
          d.percent = library::DisplaySettings{}.percent;
        // A new custom size starts at the runtime's size, or Quest 3's.
        if (d.resolution == "custom" && !d.width) {
          d.width = host ? host->width : library::headset_presets[0].width;
          d.height = host ? host->height : library::headset_presets[0].height;
        }
        changed = true;
      }
    });
    if (d.resolution == "percent") {
      std::vector<std::string> names;
      for (int p : library::resolution_percents) names.push_back(std::format("{}%", p));
      const auto items = pointers(names);
      int choice = int(std::ranges::find(library::resolution_percents, d.percent) - std::begin(library::resolution_percents));
      if (choice >= int(items.size())) choice = 0;
      // The size this gives on the runtime of the last game launch, in gray left of the percent.
      std::string result;
      if (host) {
        const auto [w, h] = library::percent_size(*host, library::resolution_percents[choice]);
        result = std::format("{} x {}", w, h);
      }
      const float rw = result.empty() ? 0 : measure(fonts().regular, kSmall + 1, result).x + s(16);
      divider();
      setting_row(tr("Percent of runtime size"), "", dw + rw, s(38), [&] {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (!result.empty())
          draw_text(ImGui::GetWindowDrawList(), fonts().regular, kSmall + 1,
                    {std::round(p.x), p.y + text_y(fonts().regular, kSmall + 1, 0, s(38))}, color::text3, result);
        ImGui::SetCursorScreenPos({p.x + rw, p.y});
        if (dropdown("percent", "", items.data(), int(items.size()), &choice, dw)) {
          d.percent = library::resolution_percents[choice];
          changed = true;
        }
      });
    }
    if (d.resolution == "custom") {
      const float fw = (dw - s(28)) * 0.5f;
      divider();
      setting_row(tr("Size per eye"), "", dw, s(38), [&] {
        changed |= number_field("##width", &d.width, library::min_custom_side, library::max_custom_side, fw);
        ImGui::SameLine(0, 0);
        ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 xs = measure(fonts().regular, kBody, "x");
        draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
                  {std::round(p.x + (s(28) - xs.x) * 0.5f), text_y(fonts().regular, kBody, p.y, s(38))},
                  color::text2, "x");
        ImGui::Dummy({s(28), s(38)});
        ImGui::SameLine(0, 0);
        changed |= number_field("##height", &d.height, library::min_custom_side, library::max_custom_side, fw);
      });
    }
  }
  if (page == overview) {
    link(resolution, res_names[index(res_ids, d.resolution)]);
    divider();
    // Games that multiply the eye size they are told (most Unity and Unreal
    // titles do on a Quest) are asked for less, so they render at the
    // resolution above. --smoke-view display-match opens its list once.
    static bool smoke_match = options_.smoke_view == "display-match";
    // i18n: Settings row: make games render at the resolution above although they scale it up themselves.
    setting_row(tr("Match game resolution"), "", dw, s(38), [&] {
      if (std::exchange(smoke_match, false)) {
        ImGui::PushID("match-resolution");
        ImGui::OpenPopup("##menu");
        ImGui::PopID();
      }
      std::vector<std::string> ids{"auto", "off"};
      // i18n: Choices for "Match game resolution".
      std::vector<std::string> names{tr("Automatic"), tr("Off")};
      if (per_game) {
        ids.insert(ids.begin(), "");
        names.insert(names.begin(), tr("Use global setting"));
      }
      const auto items = pointers(names);
      int choice = index(ids, d.match_resolution);
      if (dropdown("match-resolution", "", items.data(), int(items.size()), &choice, dw)) {
        d.match_resolution = ids[choice];
        changed = true;
      }
    }, [&] {
      // i18n: Tooltip of "Match game resolution".
      icon_button("match-resolution-help", icons::info,
                  tr("Many Quest games render larger than asked. Automatic learns by how much and asks for less, "
                     "saving GPU time."),
                  kHelpIcon);
    });
    divider();
  }
  if (shows(Feature::graphics_interception)) {
    static bool smoke_dynamic = options_.smoke_view == "display-dynamic-resolution" ||
                                options_.smoke_view == "game-settings-dynamic-resolution";
    const bool custom_dynamic = d.dynamic_resolution == "custom";
    if (page == overview || page == dynamic) {
      std::vector<std::string> ids{"auto", "custom", "off"};
      std::vector<std::string> names{tr("Automatic"), tr("Custom"), tr("Off")};
      if (per_game) {
        ids.insert(ids.begin(), "");
        names.insert(names.begin(), tr("Use global setting"));
      }
      if (page == overview) link(dynamic, names[index(ids, d.dynamic_resolution)]);
      if (page == dynamic) fields({
          {tr("Mode"), [&] {
            if (std::exchange(smoke_dynamic, false)) {
              ImGui::PushID("dynamic-resolution");
              ImGui::OpenPopup("##menu");
              ImGui::PopID();
            }
            const auto items = pointers(names);
            int choice = index(ids, d.dynamic_resolution);
            if (dropdown("dynamic-resolution", "", items.data(), int(items.size()), &choice, dw)) {
              if (d.dynamic_resolution.empty() && ids[choice] == "custom" && settings_.display.dynamic_resolution == "custom")
                d.dynamic_custom = settings_.display.dynamic_custom;
              d.dynamic_resolution = ids[choice];
              if (d.dynamic_resolution.empty()) d.dynamic_custom = {};
              changed = true;
            }
          }},
          {custom_dynamic ? tr("Minimum scale") : "", [&] {
            auto& tuning = d.dynamic_custom;
            std::vector<std::string> names;
            for (int p = DynamicResolution::lowest; p <= DynamicResolution::highest; p += DynamicResolution::step)
              names.push_back(std::format("{}%", p));
            const auto items = pointers(names);
            int choice = (tuning.minimum - DynamicResolution::lowest) / DynamicResolution::step;
            if (dropdown("dynamic-minimum", "", items.data(), int(items.size()), &choice, dw)) {
              tuning.minimum = DynamicResolution::lowest + choice * DynamicResolution::step;
              changed = true;
            }
          }},
          {custom_dynamic ? tr("Response speed") : "", [&] {
            auto& tuning = d.dynamic_custom;
            static const std::vector<std::string> ids{"slow", "normal", "fast"};
            const char* names[]{tr("Slow"), tr("Normal"), tr("Fast")};
            int choice = index(ids, tuning.speed());
            if (dropdown("dynamic-response", "", names, int(ids.size()), &choice, dw)) {
              tuning.set_speed(ids[choice]);
              changed = true;
            }
          }},
      });
    }
    if (page == overview) {
      divider();
      // Sharper textures at a distance (runtime gfx/anisotropy.h), 16x by default.
      // --smoke-view display-anisotropy opens its list once.
      static bool smoke_anisotropy = options_.smoke_view == "display-anisotropy";
      // i18n: Settings row: texture filtering that keeps textures sharp at a distance.
      setting_row(tr("Anisotropic filtering"), "", dw, s(38), [&] {
        if (std::exchange(smoke_anisotropy, false)) {
          ImGui::PushID("anisotropy");
          ImGui::OpenPopup("##menu");
          ImGui::PopID();
        }
        std::vector<std::string> ids{"off", "2", "4", "8", "16"};
        // i18n: Choice for "Anisotropic filtering": the game's own filtering.
        std::vector<std::string> names{tr("Off"), "2x", "4x", "8x", "16x"};
        if (per_game) {
          ids.insert(ids.begin(), "");
          names.insert(names.begin(), tr("Use global setting"));
        }
        const auto items = pointers(names);
        int choice = index(ids, d.anisotropy);
        if (dropdown("anisotropy", "", items.data(), int(items.size()), &choice, dw)) {
          d.anisotropy = ids[choice];
          changed = true;
        }
      });
      divider();
    }
    // Foveated rendering (runtime gfx/foveation.h): Dynamic follows the gaze on
    // a headset with eye tracking and is off otherwise; Fixed centres on the
    // lens. --smoke-view display-foveation opens its list once.
    static bool smoke_foveation = options_.smoke_view == "display-foveation";
    // i18n: Settings row: render the edges of the view at lower resolution.
    const std::string& fov_mode = per_game && d.foveation.empty() ? settings_.display.foveation : d.foveation;
    if (page == overview || page == foveation) {
      std::vector<std::string> ids{"dynamic", "fixed", "off"};
      // i18n: Choices for "Foveated rendering".
      std::vector<std::string> names{tr("Dynamic"), tr("Fixed"), tr("Off")};
      if (per_game) {
        ids.insert(ids.begin(), "");
        names.insert(names.begin(), tr("Use global setting"));
      }
      if (page == overview) link(foveation, names[index(ids, d.foveation)]);
      if (page == foveation) fields({
          {tr("Mode"), [&] {
            if (std::exchange(smoke_foveation, false)) {
              ImGui::PushID("foveation");
              ImGui::OpenPopup("##menu");
              ImGui::PopID();
            }
            const auto items = pointers(names);
            int choice = index(ids, d.foveation);
            if (dropdown("foveation", "", items.data(), int(items.size()), &choice, dw)) {
              d.foveation = ids[choice];
              changed = true;
            }
          }},
          {fov_mode != "off" ? tr("Strength") : "", [&] {
            std::string& level = fov_mode == "fixed" ? d.foveation_fixed_level : d.foveation_dynamic_level;
            static bool smoke_strength = options_.smoke_view == "display-foveation-strength";
            if (std::exchange(smoke_strength, false)) {
              ImGui::PushID("foveation-level");
              ImGui::OpenPopup("##menu");
              ImGui::PopID();
            }
            std::vector<std::string> ids{"low", "medium", "high"};
            // i18n: Choices for "Foveation strength".
            std::vector<std::string> names{tr("Low"), tr("Medium"), tr("High")};
            if (per_game) {
              ids.insert(ids.begin(), "");
              names.insert(names.begin(), tr("Use global setting"));
            }
            const auto items = pointers(names);
            int choice = index(ids, level);
            if (dropdown("foveation-level", "", items.data(), int(items.size()), &choice, dw)) {
              level = ids[choice];
              changed = true;
            }
          }},
      });
    }
    if (page == overview) divider();
  }
  if (page == overview) link(rate, hz_names[index(hz_ids, d.rate)]);
  if (page == rate) fields({
      {tr("Mode"), [&] {
        if (std::exchange(smoke_rates, false)) {
          ImGui::PushID("rate");
          ImGui::OpenPopup("##menu");
          ImGui::PopID();
        }
        int choice = index(hz_ids, d.rate);
        if (dropdown("rate", "", hz_items.data(), int(hz_items.size()), &choice, dw, dim.get())) {
          d.rate = hz_ids[choice];
          changed = true;
        }
      }},
      {d.rate == "custom" ? tr("Custom frame rate") : "", [&] {
        changed |= number_field("##custom-rate", &d.custom_rate, library::min_custom_rate, library::max_custom_rate, dw, "Hz");
      }},
  });
  if (shows(Feature::desktop_mirror)) {
    if (page == overview) divider();
    // --smoke-view display-mirror opens the mirror list once.
    static bool smoke_mirror = options_.smoke_view == "display-mirror";
    const bool mirror_on = library::mirror_environment(per_game && d.mirror.empty() ? settings_.display : d) != "off";
    if (page == overview || page == mirror) {
      // i18n: Choices for "Desktop mirror": the eye's picture cropped to the window, or the whole eye.
      std::vector<std::string> ids{"cropped", "full", "off"}, names{tr("Cropped"), tr("Whole eye"), tr("Off")};
      if (per_game) {
        ids.insert(ids.begin(), "");
        names.insert(names.begin(), tr("Use global setting"));
      } else {
        // Off on a standalone headset, which has no monitor (common/standalone.h).
        ids.insert(ids.begin(), "auto");
        names.insert(names.begin(), tr("Automatic"));
      }
      if (page == overview) link(mirror, names[index(ids, d.mirror)]);
      if (page == mirror) fields({
          {tr("Mode"), [&] {
            if (std::exchange(smoke_mirror, false)) {
              ImGui::PushID("mirror");
              ImGui::OpenPopup("##menu");
              ImGui::PopID();
            }
            const auto items = pointers(names);
            int choice = index(ids, d.mirror);
            if (dropdown("mirror", "", items.data(), int(items.size()), &choice, dw)) {
              d.mirror = ids[choice];
              changed = true;
            }
          }},
          {mirror_on ? tr("Eye") : "", [&] {
            static bool smoke_eye = options_.smoke_view == "display-mirror-eye";
            if (std::exchange(smoke_eye, false)) {
              ImGui::PushID("mirror-eye");
              ImGui::OpenPopup("##menu");
              ImGui::PopID();
            }
            // i18n: Choices for "Mirror eye".
            std::vector<std::string> ids{"left", "right"}, names{trc("eye", "Left"), trc("eye", "Right")};
            if (per_game) {
              ids.insert(ids.begin(), "");
              names.insert(names.begin(), tr("Use global setting"));
            }
            const auto items = pointers(names);
            int choice = index(ids, d.mirror_eye);
            if (dropdown("mirror-eye", "", items.data(), int(items.size()), &choice, dw)) {
              d.mirror_eye = ids[choice];
              changed = true;
            }
          }},
          {mirror_on ? tr("Fullscreen") : "", [&] {
            // i18n: Choices for "Mirror fullscreen".
            std::vector<std::string> ids{"off", "on"}, names{tr("Off (F11 switches)"), tr("On (F11 switches)")};
            if (per_game) {
              ids.insert(ids.begin(), "");
              names.insert(names.begin(), tr("Use global setting"));
            }
            const auto items = pointers(names);
            int choice = index(ids, d.mirror_fullscreen);
            if (dropdown("mirror-fullscreen", "", items.data(), int(items.size()), &choice, dw)) {
              d.mirror_fullscreen = ids[choice];
              changed = true;
            }
          }},
      });
    }
  }
  if (page == overview) {
    if (shows(Feature::audio_mirror)) {
      divider();
      // The game's sound also on the PC's own output, beside the headset (off by
      // default). --smoke-view display-pc-audio opens its list once.
      static bool smoke_pc_audio = options_.smoke_view == "display-pc-audio";
      // i18n: Settings row: also play the game's sound on the PC's speakers or headphones.
      setting_row(tr("Audio on PC too"), "", dw, s(38), [&] {
        if (std::exchange(smoke_pc_audio, false)) {
          ImGui::PushID("pc-audio");
          ImGui::OpenPopup("##menu");
          ImGui::PopID();
        }
        std::vector<std::string> ids{"off", "on"};
        // i18n: Choices for "Audio on PC too".
        std::vector<std::string> names{tr("Off"), tr("On")};
        if (per_game) {
          ids.insert(ids.begin(), "");
          names.insert(names.begin(), tr("Use global setting"));
        }
        const auto items = pointers(names);
        int choice = index(ids, d.pc_audio);
        if (dropdown("pc-audio", "", items.data(), int(items.size()), &choice, dw)) {
          d.pc_audio = ids[choice];
          changed = true;
        }
      });
    }
    if (shows(Feature::microphone_routing) && !per_game) {
      divider();
      // The input device games record from: the system default unless chosen
      // (VENTURE_MICROPHONE). Recording devices are listed through SDL, whose
      // names match the runtime's audio backend; a chosen device that is gone
      // stays listed so the choice is visible.
      static std::vector<std::string> inputs;
      static double listed_at = -10;
      if (ImGui::GetTime() - listed_at > 2) {
        listed_at = ImGui::GetTime();
        inputs.clear();
        if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
          int count = 0;
          if (SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count)) {
            for (int i = 0; i < count; ++i)
              if (const char* name = SDL_GetAudioDeviceName(devices[i]); name && *name) inputs.emplace_back(name);
            SDL_free(devices);
          }
        }
      }
      // i18n: Settings row: the microphone games use.
      setting_row(tr("Microphone"), "", dw, s(38), [&] {
        // i18n: Choices for "Microphone": the PC's default input, and the headset's own microphone.
        std::vector<std::string> ids{"default", "headset"}, names{tr("System default"), tr("Headset")};
        for (const auto& name : inputs)
          if (name != "default" && name != "headset") {
            ids.push_back(name);
            names.push_back(name);
          }
        if (std::find(ids.begin(), ids.end(), d.microphone) == ids.end()) {
          ids.push_back(d.microphone);
          names.push_back(d.microphone);
        }
        const auto items = pointers(names);
        int choice = index(ids, d.microphone);
        if (dropdown("microphone", "", items.data(), int(items.size()), &choice, dw)) {
          d.microphone = ids[choice];
          changed = true;
        }
      });
    }
    if (shows(Feature::performance_overlay)) {
      divider();
      // The in-headset performance overlay (src/runtime/xr/stats_overlay.h), off by
      // default. --smoke-view display-overlay opens its list once.
      static bool smoke_overlay = options_.smoke_view == "display-overlay";
      // i18n: Settings row: show the frame rate, frame times and the game's CPU, GPU and memory use in the headset while playing.
      setting_row(tr("Performance overlay"), "", dw, s(38), [&] {
        if (std::exchange(smoke_overlay, false)) {
          ImGui::PushID("overlay");
          ImGui::OpenPopup("##menu");
          ImGui::PopID();
        }
        std::vector<std::string> ids{"off", "on"};
        // i18n: Choices for "Performance overlay".
        std::vector<std::string> names{tr("Off"), tr("On")};
        if (per_game) {
          ids.insert(ids.begin(), "");
          names.insert(names.begin(), tr("Use global setting"));
        }
        const auto items = pointers(names);
        int choice = index(ids, d.overlay);
        if (dropdown("overlay", "", items.data(), int(items.size()), &choice, dw)) {
          d.overlay = ids[choice];
          changed = true;
        }
      });
    }
  }
  // A game that is running keeps the settings it started with; after a change
  // the card says so until no game runs. --smoke-view display-restart shows it.
  bool playing = options_.smoke_view == "display-restart";
  for (const auto& [game, run] : running_) playing |= run.process.active();
  if (changed && playing) display_restart_note_ = true;
  if (!playing) display_restart_note_ = false;
  if (display_restart_note_ || options_.smoke_view == "display-restart") restart_note();
  ImGui::Dummy({0, 0});
  end_card();
  if (page == overview) {
    if (display_page(options_.smoke_view) != overview) {
      storage->SetFloat(scroll_key, ImGui::GetScrollY());
      ImGui::SetScrollY(per_game ? std::min(ImGui::GetScrollY(), std::max(0.f, top - s(16))) : 0.f);
    } else if (const float saved = storage->GetFloat(scroll_key, -1.f); saved >= 0.f) {
      // Wait for the full list to be laid out before restoring its scroll range.
      ImGui::SetScrollY(saved);
      storage->SetFloat(scroll_key, -1.f);
    }
  }
  if (changed) action([this] { save_settings(); });
}

static void restart_note() {
  divider();
  ImGui::Dummy({0, s(10)});
  text(fonts().regular, kBody, color::text2, tr("Restart the game to apply these changes."), false);
  ImGui::Dummy({0, s(2)});
}

void App::draw_game_settings(const meta::Game& g, float width) {
  // A game without its own entry shows "Use global setting"; an entry back at
  // that is dropped when settings are saved.
  auto it = settings_.game_display.try_emplace(g.id, library::game_display_defaults()).first;
  ImGui::PushID(g.id.c_str());
  const bool submenu = display_page(options_.smoke_view) != DisplayPage::overview;
  draw_display_card(it->second, true, width);
  ImGui::PopID();
  if (submenu) return;
  gap(20);
  if (shows(Feature::texture_compression)) {
    heading(tr("Runtime"));
    begin_card("game-runtime", width, {22, 2});
    draw_game_runtime_rows(g.id);
    ImGui::Dummy({0, 0});
    end_card();
    gap(20);
  }
  heading(tr("Emulated headset"));
  begin_card("game-device", width, {22, 2});
  draw_device_rows(&g, gear_vr_game(g));
  ImGui::Dummy({0, 0});
  end_card();
  if (shows(Feature::vulkan_translation)) draw_game_advanced(g.id, width);
  if (options_.smoke_view == "game-settings-override-end") ImGui::SetScrollHereY(1.0f);
}

// A game's troubleshooting switches (library::advanced_switches). Out of the
// way on purpose: a faint link under the game's settings opens a dialog that
// first warns, then shows the switches. A game with a changed switch shows the
// link as a notice and opens the switches directly.
// --smoke-view game-settings-advanced scrolls to the link; -warning and -open
// open the dialog at each step; -changed has one switch turned off.
void App::draw_game_advanced(const std::string& id, float width) {
  auto entry = [this, id]() -> library::DisplaySettings& {
    return settings_.game_display.try_emplace(id, library::game_display_defaults()).first->second;
  };
  auto& d = entry();
  ImGui::PushID("game-advanced");
  const bool changed_any = !d.advanced.empty();
  static bool smoke_warning = options_.smoke_view == "game-settings-advanced-warning";
  static bool smoke_open = options_.smoke_view == "game-settings-advanced-open" ||
                           options_.smoke_view == "game-settings-advanced-changed";
  bool open_dialog = false;
  if (std::exchange(smoke_warning, false)) open_dialog = true;
  if (std::exchange(smoke_open, false)) {
    open_dialog = true;
    advanced_confirmed_ = true;
  }
  gap(18);
  // i18n: Faint link under a game's settings that opens its troubleshooting switches.
  const char* label = changed_any ? tr("Troubleshooting settings changed") : tr("Troubleshooting");
  if (link(std::format("{}##advanced", label).c_str(), changed_any ? color::text2 : color::text3)) {
    open_dialog = true;
    advanced_confirmed_ = changed_any;
  }
  gap(8);
  if (options_.smoke_view.starts_with("game-settings-advanced")) ImGui::SetScrollHereY(1.0f);
  (void)width;
  const char* dialog_id = "Troubleshooting##advanced-dialog";
  if (open_dialog) ImGui::OpenPopup(dialog_id);
  if (begin_dialog(dialog_id, 640)) {
    if (!advanced_confirmed_) {
      // i18n: Warning before a game's troubleshooting switches are shown.
      dialog_text(tr("Troubleshooting settings"),
                  tr("Change these only when asked. They can cause glitches or crashes."),
                  dialog_icon::warning());
      // Cancel is the default (the main button, last), and Enter and Escape choose it.
      // Show them sits at the left, away from Cancel.
      bool show = false;
      int clicked = dialog_footer({{tr("Cancel"), Tone::primary}}, [&](float h) {
        show = button((std::string(tr("Show them")) + "##advanced").c_str(), 0, Tone::secondary,
                      {std::max(s(96), button_width(tr("Show them"))), h});
      });
      if (clicked < 0 && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) ||
                          ImGui::IsKeyPressed(ImGuiKey_Escape)))
        clicked = 0;
      if (show) advanced_confirmed_ = true;
      else if (clicked == 0) ImGui::CloseCurrentPopup();
    } else {
      // i18n: Title of a game's troubleshooting switches.
      dialog_text(tr("Troubleshooting settings"), "", dialog_icon::info(icons::settings), kSettingPad);
    struct Labels {
        const char *title, *help, *default_choice;
      };
      // In the order of library::advanced_switches.
      const Labels labels[] = {
          // i18n: Advanced setting: the GPU checks that a game's reads stay inside its buffers and images.
          {tr("GPU bounds checks"),
           tr("Stops out-of-range GPU reads, which crash PC graphics drivers. Off can fix effects that look wrong, "
              "but the game may crash."),
           tr("Default (On)")},
          // i18n: Advanced setting: new descriptor sets start with empty descriptors.
          {tr("Start new resource slots empty"),
           tr("Fills the shader resource slots a game has not written yet with empty ones, as a Quest does. Prevents "
              "GPU crashes on AMD graphics cards."),
           tr("Default (On)")},
          // i18n: Advanced setting: games may bind empty (null) shader resources.
          {tr("Allow empty resources"),
           tr("Lets a game use empty shader resources, as a Quest does. Turn off only to test a graphics driver "
              "problem."),
           tr("Default (On)")},
          // i18n: Advanced setting: shader variables start at zero.
          {tr("Zero shader variables"),
           tr("Starts shader variables at zero, as a Quest's driver does. Prevents speckles or flicker in games that "
              "read a variable before setting it."),
           tr("Default (On)")},
          // i18n: Advanced setting: render pass inputs are read as ordinary images, one layer per eye.
          {tr("Read pass inputs as images"),
           tr("Reads render pass inputs as plain images, one layer per eye. Automatic turns it on for AMD GPUs, "
              "which otherwise show the left eye in the right eye."),
           tr("Default (Automatic)")},
          // i18n: Advanced setting: games are offered the Quest's foveated rendering interface.
          {tr("Foveation support"),
           tr("Offers games the Quest's foveated rendering interface. A game's chosen level sets the strength. Off "
              "can help a game that shows nothing or flickers."),
           tr("Default (On)")},
      };
      static_assert(std::size(labels) == std::size(library::advanced_switches));
      const float dw = s(kControlW);
      bool changed = false;
      for (std::size_t i = 0; i < std::size(labels); ++i) {
        const auto& sw = library::advanced_switches[i];
        if (i) divider();
        ImGui::PushID(sw.id);
        const char* ids[] = {"", "on", "off"};
        // i18n: Choices of a troubleshooting setting, after its default.
        const char* names[] = {labels[i].default_choice, tr("On"), tr("Off")};
        const auto it = d.advanced.find(sw.id);
        int choice = it == d.advanced.end() ? 0 : it->second == "on" ? 1 : 2;
        setting_row(labels[i].title, "", dw, s(38), [&] {
          if (dropdown("value", "", names, 3, &choice, dw)) {
            if (choice == 0) d.advanced.erase(sw.id);
            else d.advanced[sw.id] = ids[choice];
            changed = true;
          }
        }, [&] { icon_button("help", icons::info, labels[i].help, kHelpIcon); });
        ImGui::PopID();
      }
      const bool any = !d.advanced.empty();
      // Reset to defaults sits at the left; Done closes (Escape too).
      int clicked = dialog_footer({{tr("Done"), Tone::primary}}, [&](float h) {
        if (button(std::format("{}##reset", tr("Reset to defaults")).c_str(), 0, Tone::secondary,
                   {button_width(tr("Reset to defaults")), h}, any)) {
          d.advanced.clear();
          changed = true;
        }
      });
      if (clicked < 0 && ImGui::IsKeyPressed(ImGuiKey_Escape)) clicked = 0;
      if (changed) action([this] { save_settings(); });
      if (clicked == 0) {
        advanced_confirmed_ = false;
        ImGui::CloseCurrentPopup();
      }
    }
    end_dialog();
  }
  ImGui::PopID();
}

void App::draw_game_runtime_rows(const std::string& id) {
  ImGui::PushID("game-runtime");
  const float dw = s(kControlW);
  // The first choice inherits the global setting. Build the dropdown from
  // the same mode order as the global row, without allocating each frame.
  constexpr auto& ids = library::texture_compression_modes;
  const char* modes[] = {tr("Use global setting"), tr("Always"), tr("Automatic"), tr("Off")};
  static_assert(std::size(modes) == std::size(ids) + 1);
  int choice = 0, threshold = 0;
  if (auto it = settings_.game_display.find(id); it != settings_.game_display.end()) {
    const auto& game = it->second;
    auto mode = std::ranges::find(ids, game.texture_compression);
    if (mode != std::end(ids)) choice = 1 + int(mode - std::begin(ids));
    threshold = game.texture_compression_threshold;
  }
  const int previous = choice;
  setting_row(tr("Compress textures"), "", dw, s(38), [&] {
    dropdown("textures", "", modes, int(std::size(modes)), &choice, dw);
  });
  bool changed = choice != previous;
  if (!changed && choice && std::string_view(ids[choice - 1]) == "auto") {
    static constexpr int percents[] = {0, 25, 50, 75, 90};
    const char* shares[] = {tr("Use global setting"), "25%", "50%", "75%", "90%"};
    int selected = int(std::ranges::find(percents, threshold) - std::begin(percents));
    if (selected == int(std::size(percents))) selected = 0;
    detail_row(tr("Compression threshold"), "", dw, s(38), [&] {
      if (dropdown("texture-threshold", "", shares, int(std::size(shares)), &selected, dw)) {
        threshold = percents[selected];
        changed = true;
      }
    });
  }
  if (auto run = running_.find(id); run != running_.end() && !display_restart_note_
      && run->second.process.active() && run->second.texture_compression != settings_.texture_compression_for(id))
    restart_note();
  ImGui::PopID();
  if (!changed) return;

  // Saving replaces settings_. Finish reading the rows first, then look up
  // the game again when the change is accepted, possibly in a later frame.
  const char* next = choice ? ids[choice - 1] : "";
  auto apply = [this, id, next, threshold] {
    auto& game = settings_.game_display.try_emplace(id, library::game_display_defaults()).first->second;
    game.texture_compression = next;
    game.texture_compression_threshold = game.texture_compression == "auto" ? threshold : 0;
    save_settings();
  };
  const auto global = library::texture_compression_environment(settings_.texture_compression, 0, nullptr).first;
  if (settings_.texture_compression_warns(previous ? ids[previous - 1] : global, choice ? next : global))
    texture_warning_ = apply;
  else action(apply);
}

// Signing in from any browser: Meta's link to open there. Its Continue button
// opens an oculus:// address, which comes back by itself while Venture opens
// those links, and is pasted back otherwise.
void App::manual_sign_in() {
  ImFont* rf = fonts().regular;
  ImFont* sf = fonts().semibold;
  gap(6);
  if (!auth_manual_) {
    gap(4);
    if (link((std::string(tr("Sign in manually")) + "##manual").c_str(), color::text2)) auth_manual_ = true;
    return;
  }
  const float w = ImGui::GetContentRegionAvail().x;
  const bool paste = link_handler_ != 1 || auth_paste_open_;
  // i18n: Manual sign-in steps; step 2 pastes the address back into Venture.
  text(sf, kSmall, color::text, paste ? tr("1. Open this link in any browser and sign in to Meta.")
                                      : tr("Open this link in any browser and sign in to Meta. When it asks, let it open Venture."));
  gap(8);
  const float copy_w = button_width(tr("Copy link")), open_w = button_width(tr("Open"));
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float field_w = w - copy_w - open_w - s(20), h = s(34);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + field_w, p.y + h}, color::surface_hi, h * 0.5f);
  draw_text(dl, rf, kSmall, {p.x + s(16), text_y(rf, kSmall, p.y, h)}, color::text2,
            ellipsize(rf, kSmall, auth_url_, field_w - s(32)));
  ImGui::Dummy({field_w, h});
  ImGui::SameLine(0, s(10));
  ImGui::SetCursorScreenPos({p.x + field_w + s(10), p.y - (s(40) - h) * 0.5f});
  if (button((std::string(tr("Open")) + "##manual-open").c_str(), 0, Tone::secondary, {open_w, s(40)})) {
    try {
      open_url(auth_url_);
    } catch (const std::exception &) {
      auth_paste_error_ = tr("No browser opened. Copy the link instead.");
    }
  }
  ImGui::SetCursorScreenPos({p.x + field_w + open_w + s(20), p.y - (s(40) - h) * 0.5f});
  if (button((std::string(tr("Copy link")) + "##manual-copy").c_str(), 0, Tone::secondary, {copy_w, s(40)})) {
    ImGui::SetClipboardText(auth_url_.c_str());
    auth_paste_error_ = tr("Link copied.");
  }
  ImGui::SetCursorScreenPos({p.x, p.y + h});
  if (!paste) {
    gap(12);
    if (link((std::string(tr("Paste the address instead")) + "##manual-paste-open").c_str(), color::text2)) auth_paste_open_ = true;
  } else {
    gap(14);
    text(sf, kSmall, color::text, tr("2. Paste the oculus:// address that Meta's Continue button tries to open."));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - s(5));  // the hint belongs to step 2
    text(rf, kSmall, color::text2, tr("In Firefox, press Ctrl+Shift+K before Continue, then copy the message it shows."));
    gap(2);
    if (submit_field("manual-paste", "oculus://\xE2\x80\xA6", &auth_paste_, w, icons::lock)) {
      paste_sign_in(auth_paste_);
      if (verifying_) auth_paste_.clear();
    }
    gap(8);
  }
  if (!auth_paste_error_.empty()) {
    text(rf, kSmall, auth_paste_error_ == tr("Link copied.") ? color::text2 : color::warning, auth_paste_error_);
    gap(4);
  }
}

// ---------------------------------------------------------------------------
void App::draw_account() {
  page_title(tr("Accounts"));
  title_gap();
  float w = std::min(ImGui::GetContentRegionAvail().x, s(kPageWidth));
  ImFont* rf = fonts().regular;
  ImFont* sf = fonts().semibold;
  if (accounts_.empty()) {
    begin_card("connect", w, {28, 28});
    text(sf, kTitle, color::text, tr("Connect your Meta account"), false);
    gap(8);
    if (button((std::string(signing_in_ ? tr("Waiting for Meta\xE2\x80\xA6") : tr("Sign in with Meta")) + "##signin").c_str(), 0, Tone::primary,
               {s(220), s(46)}, !signing_in_))
      sign_in();
  } else {
    begin_card("accounts", w, {20, 8});
    // Active account first, then the others in the order they were added.
    std::vector<const AccountView*> rows;
    for (auto& a : accounts_)
      if (a.key == account_key_) rows.insert(rows.begin(), &a);
      else rows.push_back(&a);
    for (size_t i = 0; i < rows.size(); ++i) {
      const AccountView& a = *rows[i];
      bool active = a.key == account_key_ && session_;
      bool usable = a.signed_in && !a.needs_reauth;
      ImGui::PushID(a.key.c_str());
      ImVec2 p = ImGui::GetCursorScreenPos();
      float row_w = ImGui::GetContentRegionAvail().x, row_h = s(76);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      float r = s(22);
      avatar(dl, {p.x + r + s(3), p.y + row_h * 0.5f}, r, &a, active, kBody);
      float tx = p.x + r * 2 + s(22);

      // Controls from the right edge inwards: overflow menu, then the action.
      float x = p.x + row_w, cy = p.y + row_h * 0.5f;
      x -= s(36);
      ImGui::SetCursorScreenPos({x, cy - s(18)});
      if (icon_button("more", icons::more, nullptr, 36)) ImGui::OpenPopup("account-menu");
      place_menu({x + s(36), cy - s(18)}, s(36), menu_height(4));
      if (begin_menu("account-menu")) {
        if (active && menu_item(tr("Refresh library"), icons::refresh, false, !refreshing_ && !options_.offline)) refresh();
        if (usable && !a.primary && accounts_.size() > 1 && menu_item(tr("Open at startup"), icons::star))
          action([&, key = a.key] { mark_primary(key); });
        if (a.signed_in && menu_item(tr("Sign out"), icons::signout)) action([&, key = a.key] { sign_out_account(key); });
        if (menu_item(tr("Remove from Venture"), icons::trash, true)) {
          remove_account_ = a.key;
          remove_saves_ = false;
        }
        end_menu();
      }
      x -= s(10);
      const char* cta = nullptr;
      if (!usable) cta = a.needs_reauth ? tr("Reconnect") : tr("Sign in");
      // i18n: Button making another signed-in account the active one.
      else if (!active) cta = tr("Switch");
      if (cta) {
        float bw = button_width(cta);
        x -= bw;
        ImGui::SetCursorScreenPos({x, cy - s(18)});
        bool enabled = !signing_in_ && !options_.offline;
        if (button((std::string(cta) + "##cta").c_str(), 0, usable ? Tone::secondary : Tone::primary, {bw, s(36)},
                   enabled)) {
          if (usable) action([&, key = a.key] { switch_account(key); });
          else sign_in();  // Meta returns the same account id, so the vault reuses this slot
        }
        x -= s(10);
      } else if (active && refreshing_) {
        x -= s(20);
        ImGui::SetCursorScreenPos({x, cy - s(9)});
        spinner(9, color::text2);
      }

      float text_w = x - tx - s(8);
      draw_text(dl, sf, kBody + 1, {std::round(tx), text_y(sf, kBody + 1, cy - s(10))}, color::text,
                ellipsize(sf, kBody + 1, account_name(a), text_w));
      // i18n: State under an account's name on the Accounts page.
      std::string state = active          ? (options_.offline ? tr("Active  \xC2\xB7  offline") : tr("Active"))
                          : a.needs_reauth ? tr("Sign-in expired")
                          : a.signed_in    ? tr("Signed in")
                                           : tr("Signed out  \xC2\xB7  games and saves are kept");
      if (a.primary && accounts_.size() > 1) state += std::string("  \xC2\xB7  ") + tr("Opens at startup");
      if (!a.alias.empty() && !a.display_name.empty() && a.alias != a.display_name && !generated_alias(a.alias))
        state = "@" + a.alias + "  \xC2\xB7  " + state;
      draw_text(dl, rf, kSmall, {std::round(tx), text_y(rf, kSmall, cy + s(11))}, a.needs_reauth ? color::warning : color::text2,
                ellipsize(rf, kSmall, state, text_w));
      hline(dl, p.x, p.x + row_w, p.y + row_h);
      ImGui::SetCursorScreenPos({p.x, p.y + row_h + s(1)});
      ImGui::Dummy({row_w, 0});
      ImGui::PopID();
    }
    // Add account row.
    {
      size_t signed_in = std::ranges::count(accounts_, true, &AccountView::signed_in);
      bool room = signed_in < 4;
      bool enabled = room && !signing_in_ && !options_.offline;
      ImVec2 p = ImGui::GetCursorScreenPos();
      float row_w = ImGui::GetContentRegionAvail().x, row_h = s(68);
      ImGui::BeginDisabled(!enabled);
      bool clicked = ImGui::InvisibleButton("##add-account", {row_w, row_h});
      ImGui::EndDisabled();
      bool hov = enabled && ImGui::IsItemHovered();
      if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      float t = anim("add-account-hov", hov ? 1.f : 0.f, 22);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      if (t > 0.01f)
        dl->AddRectFilled({p.x - s(8), p.y + s(6)}, {p.x + row_w + s(8), p.y + row_h - s(6)},
                          color::alpha(color::surface_hi, 0.7f * t), s(10));
      float r = s(22);
      ImVec2 c{p.x + r + s(3), p.y + row_h * 0.5f};
      dl->AddCircleFilled(c, r, color::mix(color::surface_hi, color::surface_top, t), 0);
      dl->AddCircle(c, r, color::mix(color::stroke, color::stroke_hi, t), 0, std::max(1.f, std::round(s(1))));
      draw_glyph(dl, icons::add, kBody, c, enabled ? color::text : color::text3);
      std::string label = signing_in_ ? tr("Waiting for Meta\xE2\x80\xA6") : tr("Add account");
      draw_text(dl, sf, kBody, {std::round(p.x + r * 2 + s(22)), text_y(sf, kBody, p.y, row_h)},
                enabled ? color::text : color::text3, label);
      if (!room && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        tooltip(tr("Up to four accounts can be signed in. Sign one out to add another."));
      if (clicked) action([&] { add_account(); });
    }
  }
  if (signing_in_ || !auth_status_.empty()) {
    gap(4);
    // Spinner, status and Cancel share one line, centred on the text.
    ImVec2 row = ImGui::GetCursorScreenPos();
    const float line = measure(rf, kSmall, "Ag").y;
    float x = row.x;
    if (signing_in_) {
      ImGui::SetCursorScreenPos({x, row.y + (line - s(14)) * 0.5f});
      spinner(7, color::text2);
      x += s(14) + s(10);
    }
    ImGui::SetCursorScreenPos({x, row.y});
    text(rf, kSmall, color::text2, auth_status_, false);
    if (signing_in_) {
      ImGui::SetCursorScreenPos({x + measure(rf, kSmall, auth_status_).x + s(14), row.y});
      if (link((std::string(tr("Cancel")) + "##signin-cancel").c_str(), color::text2)) cancel_sign_in();
    }
    ImGui::SetCursorScreenPos({row.x, row.y + line});
    ImGui::Dummy({0, 0});
    if (signing_in_ && !verifying_ && !auth_url_.empty()) manual_sign_in();
  }
  end_card();
}

void App::draw_remove_account() {
  if (remove_account_ && !ImGui::IsPopupOpen("Remove account?")) ImGui::OpenPopup("Remove account?");
  if (begin_dialog("Remove account?", 460)) {
    const AccountView* a = remove_account_ ? account(*remove_account_) : nullptr;
    // i18n: Title of the dialog removing an account; {0} is its name.
    dialog_text(a ? trf("Remove {0}?", account_name(*a)) : std::string(tr("Remove this account?")),
                tr("Installed games stay. You can add this account again."),
                dialog_icon::danger(icons::signout));
    gap(10);
    divider();
    setting_row(tr("Also delete its saves"), "Saves can't be recovered once deleted.", s(44), s(24),
                [&] { toggle("remove-saves", &remove_saves_); });
    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Remove"), Tone::danger}});
    if (clicked == 1 && remove_account_)
      action([&, key = *remove_account_, saves = remove_saves_] { remove_account(key, saves); });
    if (clicked >= 0) {
      remove_account_.reset();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Import: games installed on a headset, or saved on this computer, become
// library installs of their own files.
void App::draw_import_items(ImportScan& scan, bool device, float width) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  size_t ready = 0;
  uint64_t ready_bytes = 0;
  // A headset can hold many games: a search narrows its list, and long folder lists. Hidden picks stay picked.
  if ((device && !scan.items.empty()) || scan.items.size() > 6 || !scan.search.empty()) {
    gap(6);
    search_field(device ? "import-search##device" : "import-search##local", tr("Search games"), &scan.search,
                 std::min(s(320), width));
    gap(10);
  }
  for (size_t index = 0; index < scan.items.size(); ++index) {
    auto& item = scan.items[index];
    auto match = import_match(item);
    if (!match.importable) item.selected = false;
    ready += item.selected;
    if (item.selected && !installed_package(item.package)) ready_bytes += item.bytes;
    if (!search::matches(scan.search, match.game ? match.game->name : item.label) &&
        !search::matches(scan.search, item.package))
      continue;
    ImGui::PushID(int(index));
    divider();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = s(72), right = p.x + width;
    // Selection box.
    float box = s(22);
    ImVec2 b0{std::round(p.x), std::round(p.y + (h - box) * 0.5f)};
    ImGui::SetCursorScreenPos(b0);
    if (ImGui::InvisibleButton("##pick", {box, box}) && match.importable) item.selected = !item.selected;
    bool hovered = ImGui::IsItemHovered() && match.importable;
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (item.selected) {
      dl->AddRectFilled(b0, {b0.x + box, b0.y + box}, color::accent, s(6));
      draw_glyph(dl, icons::check, kSmall, {b0.x + box * 0.5f, b0.y + box * 0.5f}, color::on_accent);
    } else {
      dl->AddRect(b0, {b0.x + box, b0.y + box},
                  match.importable ? (hovered ? color::text2 : color::text3) : color::stroke, s(6), 0, s(1.5f));
    }
    // Cover of the matched game, else a placeholder.
    float thumb_h = std::round(s(45)), thumb_w = std::round(s(80));
    float tx = std::round(b0.x + box + s(16));
    ImGui::SetCursorScreenPos({tx, std::round(p.y + (h - thumb_h) * 0.5f)});
    if (match.game) {
      art(match.game->id, {thumb_w, thumb_h}, s(6));
    } else {
      ImVec2 t0 = ImGui::GetCursorScreenPos();
      dl->AddRectFilled(t0, {t0.x + thumb_w, t0.y + thumb_h}, color::surface_hi, s(6));
      draw_glyph(dl, icons::package, kHeading, {t0.x + thumb_w * 0.5f, t0.y + thumb_h * 0.5f}, color::text3);
    }
    // Name, then package, version and size.
    float x = std::round(tx + thumb_w + s(16)), mid = std::round(p.y + h * 0.5f);
    ImU32 badge_fg = match.importable ? color::positive : match.game ? color::text2 : color::warning;
    float bw = badge_width(match.status);
    float text_right = right - bw - s(16);
    std::string title = match.game ? match.game->name : item.label.empty() ? item.package : item.label;
    draw_text(dl, fonts().semibold, kBody, {x, text_y(fonts().semibold, kBody, mid - s(10))}, color::text,
              ellipsize(fonts().semibold, kBody, title, text_right - x));
    // i18n: An import's version: {0} is the version name, {1} the version code (a number).
    std::string version = item.version_name.empty() ? trf("Version {0}", item.version_code)
                                                    : trf("Version {0} ({1})", item.version_name, item.version_code);
    // i18n: An import's size: {1} is the size, such as 1.2 GB, {0} how many files.
    std::string detail = version + "  \xC2\xB7  " + trn("{1} in {0} file", "{1} in {0} files", item.files, bytes(item.bytes));
    if (match.game || !item.label.empty()) detail = item.package +"  \xC2\xB7  " + detail;
    // i18n: Size of an import's save data.
    if (item.saves) detail += "  \xC2\xB7  " + trf("saves {0}", bytes(item.save_bytes));
    // i18n: How many of an import's files could not be read.
    if (item.skipped) detail += "  \xC2\xB7  " + trf("{0} skipped", item.skipped);
    draw_text(dl, fonts().regular, kSmall, {x, text_y(fonts().regular, kSmall, mid + s(11))}, color::text2,
              ellipsize(fonts().regular, kSmall, detail, text_right - x));
    ImGui::SetCursorScreenPos({right - bw, mid - s(12)});
    badge(match.status, badge_fg, color::alpha(badge_fg, 0.14f));
    ImGui::SetCursorScreenPos({p.x, p.y + h});
    ImGui::Dummy({width, 0});
    ImGui::PopID();
  }
  if (scan.items.empty()) return;
  divider();
  gap(14);
  // What is picked, and the Import button; where the games go is asked next.
  float bw = s(190);
  ImVec2 row = ImGui::GetCursorScreenPos();
  if (ready)
    draw_text(dl, fonts().regular, kSmall, {row.x, text_y(fonts().regular, kSmall, row.y, s(40))}, color::text2,
              trn("{0} game selected", "{0} games selected", ready) +
                  (ready_bytes ? "  \xC2\xB7  " + bytes(ready_bytes) : std::string()));
  ImGui::SetCursorScreenPos({row.x + width - bw, row.y});
  std::string label = ready == 0 ? std::string(tr("Import")) : trn("Import {0} game", "Import {0} games", ready);
  label += device ? "##device" : "##local";
  if (button(label.c_str(), icons::download, Tone::primary, {bw, s(40)}, ready > 0))
    action([&, device] { request_import(device); });
  ImGui::SetCursorScreenPos({row.x, row.y + s(40)});
  ImGui::Dummy({width, 0});
  gap(4);
}

void App::draw_import() {
  // --smoke-view import-ask: the dialog the Import button opens, for the scanned games.
  static bool smoke_ask = options_.smoke_view == "import-ask";
  if (smoke_ask && !import_local_.busy && !import_local_.items.empty() && !refreshing_ && !scanning_) {
    smoke_ask = false;
    request_import(false);
  }
  page_title(tr("Import"));
  title_gap();
  float w = std::min(ImGui::GetContentRegionAvail().x, s(kPageWidth));

  // Another headset over adb, where Venture can run adb (host_features.h).
  if (shows(Feature::import_device)) {
    heading(tr("From a headset"));
    begin_card("import-headset", w, {22, 18});
    {
      float inner = ImGui::GetContentRegionAvail().x;
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImDrawList* dl = ImGui::GetWindowDrawList();
      float h = s(40);
      std::string headline = tr("No headset connected");
      auto device = std::ranges::find(import_devices_, import_serial_, &android::adb::Device::serial);
      if (device != import_devices_.end() && device->ready())
        // i18n: A connected headset: {0} is its model, {1} how many games it has.
        headline = trf("{0}  \xC2\xB7  {1} games", device->model.empty() ? std::string(tr("Headset")) : device->model,
                       import_device_.items.size());
      else if (import_device_.busy)
        headline = tr("Looking for a headset");
      dl->AddCircleFilled({p.x + h * 0.5f, p.y + h * 0.5f}, h * 0.5f, color::surface_hi, 0);
      draw_glyph(dl, icons::game, kHeading, {p.x + h * 0.5f, p.y + h * 0.5f}, color::text2);
      float tx = std::round(p.x + h + s(14));
      draw_text(dl, fonts().semibold, kBody, {tx, text_y(fonts().semibold, kBody, p.y, h)}, color::text,
                ellipsize(fonts().semibold, kBody, headline, inner - h - s(200)));
      if (ImGui::IsMouseHoveringRect({tx, p.y}, {p.x + inner - s(200), p.y + h}))
        tooltip(tr("Connect a Quest with USB and allow debugging on the headset, then scan."));
      float bw = row_button_w(tr("Scan headset"), icons::refresh);
      ImGui::SetCursorScreenPos({p.x + inner - bw, p.y + (h - s(kControlH)) * 0.5f});
      if (import_device_.busy) {
        ImVec2 sp = ImGui::GetCursorScreenPos();
        ImGui::Dummy({bw, h});
        ImGui::SetCursorScreenPos({sp.x + bw - s(28), sp.y + s(11)});
        spinner(9, color::text2);
      } else if (button(tr("Scan headset"), icons::refresh, Tone::secondary, {bw, s(kControlH)})) {
        scan_headset();
      }
      ImGui::SetCursorScreenPos({p.x, p.y + h + s(14)});
      ImGui::Dummy({inner, 0});
      // Several headsets (or one over USB and Wi-Fi): pick the one to list.
      if (import_devices_.size() > 1) {
        for (size_t i = 0; i < import_devices_.size(); ++i) {
          const auto& d = import_devices_[i];
          auto label = (d.model.empty() ? d.serial : d.model + "  " + d.serial) + (d.ready() ? "" : "  (" + d.state + ")");
          label += "##headset" + std::to_string(i);
          if (i) ImGui::SameLine(0, s(8));
          if (filter_chip(label.c_str(), d.serial == import_serial_) && !import_device_.busy && d.serial != import_serial_) {
            import_serial_ = d.serial;
            scan_headset();
          }
        }
        gap(12);
      }
      if (!import_device_.error.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
        text(fonts().regular, kSmall, color::warning, import_device_.error);
        ImGui::PopTextWrapPos();
        gap(6);
      }
      draw_import_items(import_device_, true, inner);
      // Wi-Fi debugging: adb connect to the headset's address.
      {
        float cw = row_button_w(tr("Connect"), icons::refresh), fw = std::min(s(240), inner * 0.4f);
        ImVec2 row = ImGui::GetCursorPos();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
                  {std::round(at.x), text_y(fonts().regular, kBody, at.y, s(38))}, color::text, tr("Over Wi-Fi"));
        ImGui::SetCursorPos({row.x + inner - cw - fw - s(10), row.y});
        bool enter = text_field("##address", "192.168.1.20:5555", &import_address_, fw,
                                ImGuiInputTextFlags_EnterReturnsTrue).entered;
        ImGui::SameLine(0, s(10));
        if ((button((std::string(tr("Connect")) + "##wifi").c_str(), icons::refresh, Tone::secondary, {cw, s(kControlH)},
                    !import_device_.busy && !import_address_.empty()) ||
             enter) &&
            !import_address_.empty())
          connect_headset();
      }
    }
    end_card();
    gap(20);
  }

  heading(host_.runtime ? tr("From this computer")
                        // i18n: Import page section where games run as the headset's own apps: files on the headset.
                        : tr("From files on this headset"));
  begin_card("import-local", w, {22, 18});
  {
    float inner = ImGui::GetContentRegionAvail().x;
    const bool folders = shows(Feature::import_folder);
    // The system picker takes an APK and its expansion files together.
    const char* files_label = host_.runtime ? tr("Choose APK or ZIP") : tr("Choose files");
    float fw = folders ? row_button_w(tr("Choose folder"), icons::folder) : 0,
          aw = row_button_w(files_label, icons::package);
    ImVec2 start = ImGui::GetCursorPos();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const char* label = tr("A game's APK with its data");
    draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
              {std::round(at.x), text_y(fonts().regular, kBody, at.y, s(kControlH))}, color::text, label);
    float after = start.y;
    ImGui::SetCursorPos({start.x + inner - fw - aw - (folders ? s(10) : 0), start.y});
    if (folders) {
      if (button(tr("Choose folder"), icons::folder, Tone::secondary, {fw, s(kControlH)})) choose_import(true);
      ImGui::SameLine(0, s(10));
    }
    if (button(files_label, icons::package, Tone::secondary, {aw, s(kControlH)})) choose_import(false);
    const bool listing = import_local_.busy || !import_local_.error.empty() || !import_local_.items.empty();
    ImGui::SetCursorPosY(std::max(after, start.y + s(kControlH)) + (listing ? s(12) : 0));
    ImGui::Dummy({inner, 0});
    if (import_local_.busy) {
      ImVec2 sp = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos({sp.x + s(9), sp.y + s(9)});
      spinner(9, color::text2);
      draw_text(ImGui::GetWindowDrawList(), fonts().regular, kSmall,
                {sp.x + s(30), text_y(fonts().regular, kSmall, sp.y, s(18))}, color::text2, tr("Reading the game files..."));
      ImGui::SetCursorScreenPos({sp.x, sp.y + s(26)});
      ImGui::Dummy({inner, 0});
    }
    if (!import_local_.error.empty()) {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
      text(fonts().regular, kSmall, color::warning, import_local_.error);
      ImGui::PopTextWrapPos();
      gap(6);
    }
    draw_import_items(import_local_, false, inner);
  }
  end_card();
  gap(20);

  // A game the account owns that its library did not list, checked on the
  // game's own store listing. --smoke-view import-link shows it offline.
  if ((session_ && !options_.offline) || options_.smoke_view == "import-link") {
    heading(tr("From your Meta account"));
    begin_card("import-owned", w, {22, 18});
    {
      float inner = ImGui::GetContentRegionAvail().x;
      const float fw = std::min(s(420), inner * 0.6f);
      ImVec2 start = ImGui::GetCursorPos();
      const ImVec2 at = ImGui::GetCursorScreenPos();
      draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
                {std::round(at.x), text_y(fonts().regular, kBody, at.y, s(kControlH))}, color::text,
                ellipsize(fonts().regular, kBody, tr("A game you own, by its store link"), inner - fw - s(16)));
      ImGui::SetCursorPos({start.x + inner - fw, start.y + (s(kControlH) - s(34)) * 0.5f});  // submit_field is 34 tall
      if (submit_field("owned-link", "meta.com/experiences/\xE2\x80\xA6", &owned_link_, fw, icons::add, !adding_))
        add_owned();
      ImGui::SetCursorPos({start.x, start.y + s(kControlH)});
      ImGui::Dummy({inner, 0});
    }
    end_card();
    gap(20);
  }

  // Saves for an installed game, from a headset or a copy of its Android/data folder,
  // for Venture's runtime: a game that is the device's own app keeps its own.
  if (shows(Feature::save_transfer)) {
    heading(tr("Save data"));
    begin_card("import-saves", w, {22, 18});
    {
      float inner = ImGui::GetContentRegionAvail().x;
      auto& grid = library_grid();
      if (!grid.saves) {
        auto& picker = grid.saves.emplace(LibraryGrid::SavePicker{});
        for (size_t i = 0; i < grid.tiles.size(); ++i)
          if (grid.tiles[i].installed) picker.order.push_back(i);
        std::sort(picker.order.begin(), picker.order.end(), [&](size_t a, size_t b) {
          return grid.tiles[a].sort_name < grid.tiles[b].sort_name;
        });
        for (size_t i : picker.order) {
          const auto& g = grid.tiles[i].game;
          if (g.id == save_game_) picker.selected = int(picker.names.size());
          picker.names.push_back(g.name.c_str());
        }
      }
      auto& picker = *grid.saves;
      if (picker.order.empty()) {
        text(fonts().regular, kSmall, color::text3, tr("Install or import a game first."), false);
      } else {
        float fw = row_button_w(tr("From a folder"), icons::folder), hw = row_button_w(tr("From headset"), icons::download),
              tw = row_button_w(tr("To headset"), icons::save);
        ImVec2 row = ImGui::GetCursorPos();
        ImGui::SetCursorPos(row);
        dropdown("save-game", "", picker.names.data(), int(picker.names.size()), &picker.selected,
                 std::min(s(360), inner - fw - hw - tw - s(30)));
        save_game_ = grid.tiles[picker.order[picker.selected]].game.id;
        const bool running = running_.contains(save_game_) && running_[save_game_].process.active();
        ImGui::SetCursorPos({row.x + inner - fw - hw - tw - s(20), row.y});
        if (button((std::string(tr("From a folder")) + "##saves-page").c_str(), icons::folder, Tone::secondary, {fw, s(kControlH)}, !running))
          choose_location(save_game_, LocationUse::saves);
        ImGui::SameLine(0, s(10));
        if (button((std::string(tr("From headset")) + "##saves-page").c_str(), icons::download, Tone::primary, {hw, s(kControlH)}, !running))
          action([id = save_game_, this] { import_saves_later(id, {}); });
        ImGui::SameLine(0, s(10));
        if (button((std::string(tr("To headset")) + "##saves-page").c_str(), icons::save, Tone::secondary, {tw, s(kControlH)}, !running))
          save_export_target_ = save_game_;
        if (ImGui::IsItemHovered())
          tooltip(tr("Replaces the game's saves on the headset and closes it there; the headset's current saves are "
                     "kept in a backup on this computer."));
        ImGui::SetCursorPos({row.x, row.y + s(kControlH)});
        ImGui::Dummy({inner, 0});
      }
    }
    end_card();
  }
  gap(30);
  if (options_.smoke_view == "import-end") ImGui::SetScrollHereY(1.0f);
}

void App::request_import(bool device) {
  const bool steam = settings_.add_games_to_steam && (steam_sync_allowed_ || options_.smoke_view == "import-ask");
  import_choices_.clear();  // free space changes between imports
  // Drives and folders to pick from, where the host lets games go elsewhere (host_features.h).
  if (shows(Feature::install_location))
    for (auto& location : launcher::install_locations(settings_, launcher::local_volumes()))
      import_choices_.emplace_back(location, launcher::free_space(location.folder));
  if (!settings_.install_ask || (!steam && import_choices_.size() < 2)) return start_import(device);
  import_choice_ = 0;
  import_steam_ = settings_.steam_add_new;
  import_remember_ = false;
  import_ask_ = device;
}

void App::draw_import_ask() {
  if (import_ask_ && !ImGui::IsPopupOpen("Import games")) ImGui::OpenPopup("Import games");
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {s(10), 0});
  if (begin_dialog("Import games", 480)) {
    const bool device = import_ask_.value_or(false);
    auto& scan = device ? import_device_ : import_local_;
    const float w = s(424);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The picked games: new ones need space, installed ones update in place.
    std::vector<std::pair<const ImportItem*, ImportMatch>> picked;
    uint64_t new_bytes = 0, total = 0;
    size_t updates = 0;
    for (const auto& item : scan.items) {
      if (!item.selected) continue;
      auto match = import_match(item);
      if (!match.importable) continue;
      if (installed_package(item.package)) ++updates;
      else new_bytes += item.bytes;
      total += item.bytes;
      picked.emplace_back(&item, match);
    }

    dialog_text(tr("Import games"), "", dialog_icon::info(icons::package));
    // One game: its cover and name, as when installing. Several: how many.
    {
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const float tw = std::round(s(96)), th = std::round(s(54)), x = at.x + tw + s(14);
      const auto* game = picked.size() == 1 ? picked.front().second.game : nullptr;
      if (game) {
        art(game->id, {tw, th}, s(8));
      } else {
        dl->AddRectFilled(at, {at.x + tw, at.y + th}, color::surface_hi, s(8));
        draw_glyph(dl, picked.size() == 1 ? icons::package : icons::game, kHeading,
                   {at.x + tw * 0.5f, at.y + th * 0.5f}, color::text3);
      }
      // i18n: Import dialog heading when several games are picked; {0} is how many.
      std::string name = trf("{0} games", picked.size());
      if (picked.size() == 1) {
        const auto& item = *picked.front().first;
        name = game ? game->name : item.label.empty() ? item.package : item.label;
      }
      draw_text(dl, fonts().semibold, kHeading, {x, text_y(fonts().semibold, kHeading, at.y + th * 0.5f - s(20), s(22))},
                color::text, ellipsize(fonts().semibold, kHeading, name, at.x + w - x));
      draw_text(dl, fonts().regular, kSmall, {x, text_y(fonts().regular, kSmall, at.y + th * 0.5f + s(2), s(18))},
                color::text2, bytes(total));
      ImGui::SetCursorScreenPos({at.x, at.y + th});
      ImGui::Dummy({w, 0});
    }
    gap(14);

    // Where new games go (each library folder, or a new one on another drive) and Steam.
    bool fits = true;
    const bool any_new = updates < picked.size();
    if (import_choices_.size() > 1 && any_new) {
      std::vector<std::string> labels;
      for (auto& [location, free] : import_choices_) {
        // Two folders on one drive are told apart by their names.
        const bool shared = std::ranges::count_if(import_choices_, [&](auto& other) {
                              return other.first.drive == location.drive;
                            }) > 1;
        const auto drive = shared ? location.drive + "  \xC2\xB7  " + paths::utf8(location.folder.filename())
                                  : location.drive;
        // i18n: A drive to install to: {0} is its name, {1} its free space.
        labels.push_back(free ? trf("{0}  \xC2\xB7  {1} free", drive, bytes(free)) : drive);
      }
      std::vector<const char*> items;
      for (auto& label : labels) items.push_back(label.c_str());
      import_choice_ = std::clamp(import_choice_, 0, int(items.size()) - 1);
      const auto& [location, free] = import_choices_[import_choice_];
      fits = !free || free > new_bytes;
      const float dw = w - s(130);
      divider();
      setting_row(tr("Install to"), "", dw, s(38), [&] {
        location_dropdown("import-to", items.data(), int(items.size()), &import_choice_, dw);
      });
      if (!fits)
        text(fonts().regular, kSmall, color::danger,
             trf("Not enough space: the new games need {0}.", bytes(new_bytes)), false);
    }
    const bool steam = settings_.add_games_to_steam && (steam_sync_allowed_ || options_.smoke_view == "import-ask");
    if (steam && any_new) {
      divider();
      setting_row(tr("Add to Steam"), "Appears in your Steam library and launches in SteamVR.", s(44), s(24),
                  [&] { toggle("import-steam", &import_steam_); });
    }
    if (updates) {
      gap(10);
      text(fonts().regular, kSmall, color::text3,
           updates == 1 && picked.size() == 1 ? std::string(tr("Updates in place."))
           : updates == picked.size()          ? std::string(tr("Updates in place."))
                                               : trn("{0} installed game updates where it is.",
                                                     "{0} installed games update where they are.", updates),
           false);
    }

    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Import"), Tone::primary, fits && !picked.empty(), icons::download}},
                                      [&](float h) {
      const ImVec2 row = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos({row.x, row.y + (h - s(16)) * 0.5f});
      checkbox("import-remember", tr("Don't ask again"), &import_remember_, {}, true);
    });
    if (clicked == 1) {
      const auto folder = import_choices_.size() > 1 ? import_choices_[import_choice_].first.folder : fs::path{};
      action([&, device, folder, add = import_steam_, remember = import_remember_, steam] {
        if (remember) {
          // The chosen drive becomes the games folder; the old one stays a library folder.
          auto next = settings_;
          next.install_ask = false;
          next.steam_add_new = add;
          if (!folder.empty()) next.games = folder;
          apply_settings(std::move(next), false);
          settings_games_ = paths::utf8(settings_.games);
        }
        start_import(device, folder, steam ? std::optional<bool>(add) : std::nullopt);
      });
    }
    if (clicked >= 0) {
      import_ask_.reset();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
  ImGui::PopStyleVar();
}

void App::request_install(const meta::Game& g) {
  // A pinned version's download resumes into its own folder.
  if (const auto binary = meta::version_binary(g.id); !binary.empty()) {
    const auto* i = installed(g.id, false);
    const auto* base = game(meta::base_app(g.id));
    if (!i || !base) throw std::runtime_error(tr("This game is no longer in your library."));
    install_versions(*base, {meta::Build{std::string(binary), i->plan.version, i->plan.version_code}}, root_of(*i));
    return;
  }
  const bool steam = settings_.add_games_to_steam && (steam_sync_allowed_ || options_.smoke_view == "install");
  if (installed(g.id, false) || !settings_.install_ask) return install_for_owner(g);
  install_choices_.clear();
  // Drives and folders to pick from, where the host lets games go elsewhere (host_features.h).
  if (shows(Feature::install_location))
    for (auto& location : launcher::install_locations(settings_, launcher::local_volumes()))
      install_choices_.emplace_back(location, launcher::free_space(location.folder));
  if (!steam && install_choices_.size() < 2) return install_for_owner(g);
  install_choice_ = 0;
  install_steam_ = in_steam(g.id) && settings_.steam_add_new;
  install_remember_ = false;
  install_versions_ = false;
  install_ask_ = {g.id, g.name};
}
void App::request_versions(const meta::Game& g) {
  request_builds(g.id);
  install_choices_.clear();
  // Drives and folders to pick from, where the host lets games go elsewhere (host_features.h).
  if (shows(Feature::install_location))
    for (auto& location : launcher::install_locations(settings_, launcher::local_volumes()))
      install_choices_.emplace_back(location, launcher::free_space(location.folder));
  install_choice_ = 0;
  version_choice_ = -1;
  install_versions_ = true;
  install_ask_ = {g.id, g.name};
}

void App::draw_install_ask() {
  if (install_ask_ && !ImGui::IsPopupOpen("Install game")) ImGui::OpenPopup("Install game");
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {s(10), 0});
  if (begin_dialog("Install game", 480)) {
    const std::string id = install_ask_ ? install_ask_->first : std::string();
    const std::string name = install_ask_ ? install_ask_->second : std::string(tr("This game"));
    const float w = s(424);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto detail = details_.find(id);
    // Another version's size is unknown until it downloads.
    const uint64_t size = detail != details_.end() && !install_versions_ ? detail->second.size : 0;

    dialog_text(tr("Install game"), "", dialog_icon::info(icons::download));
    // The game: a small cover beside its name and download size.
    {
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const float tw = std::round(s(96)), th = std::round(s(54)), x = at.x + tw + s(14);
      art(id, {tw, th}, s(8));
      const float name_y = size ? at.y + th * 0.5f - s(20) : at.y + th * 0.5f - s(11);
      draw_text(dl, fonts().semibold, kHeading, {x, text_y(fonts().semibold, kHeading, name_y, s(22))}, color::text,
                ellipsize(fonts().semibold, kHeading, name, at.x + w - x));
      if (size)
        draw_text(dl, fonts().regular, kSmall, {x, text_y(fonts().regular, kSmall, at.y + th * 0.5f + s(2), s(18))},
                  color::text2, bytes(size));
      ImGui::SetCursorScreenPos({at.x, at.y + th});
      ImGui::Dummy({w, 0});
    }
    gap(14);

    // Which version (each one Meta published, newest first), or all of them.
    const auto versions = builds_.find(id);
    const bool versions_ready = !install_versions_ || versions != builds_.end();
    if (install_versions_) {
      const float dw = w - s(130);
      divider();
      setting_row(tr("Version"), "", dw, s(38), [&] {
        if (versions != builds_.end()) {
          const auto& list = versions->second;
          std::vector<std::string> labels;
          for (auto& b : list) {
            // Builds that share a version name are told apart by their version codes.
            std::string label = std::ranges::count(list, b.version, &meta::Build::version) > 1 ? b.label() : b.version;
            // i18n: After a version in the version list: the newest release.
            if (b.live) label += std::string("  \xC2\xB7  ") + trc("version", "latest");
            else if (!b.channels.empty() && b.channels.front() != "LIVE") label += "  \xC2\xB7  " + lowercase(b.channels.front());
            // i18n: After a version in the version list: this version is installed.
            if (installed_build(id, b.binary_id)) label += std::string("  \xC2\xB7  ") + trc("version", "installed");
            labels.push_back(std::move(label));
          }
          // i18n: Last choice of the version list: install every version; {0} is how many.
          labels.push_back(trf("All versions ({0})", list.size()));
          std::vector<const char*> items;
          for (auto& label : labels) items.push_back(label.c_str());
          // It starts on the latest build.
          if (version_choice_ < 0) {
            const auto live = std::ranges::find_if(list, &meta::Build::live);
            version_choice_ = live == list.end() ? 0 : int(live - list.begin());
          }
          version_choice_ = std::clamp(version_choice_, 0, int(items.size()) - 1);
          dropdown("version", "", items.data(), int(items.size()), &version_choice_, dw);
        } else if (auto e = builds_error_.find(id); e != builds_error_.end()) {
          text(fonts().regular, kSmall, color::danger, e->second, false);
        } else {
          const ImVec2 at = ImGui::GetCursorScreenPos();
          ImGui::SetCursorScreenPos({at.x + dw - s(18), at.y + s(12)});
          spinner(7, color::text2);
        }
      });
    }

    // Where it goes (each library folder, or a new one on another drive) and Steam.
    bool fits = true;
    if (install_choices_.size() > 1) {
      std::vector<std::string> labels;
      for (auto& [location, free] : install_choices_) {
        // Two folders on one drive are told apart by their names.
        const bool shared = std::ranges::count_if(install_choices_, [&](auto& other) {
                              return other.first.drive == location.drive;
                            }) > 1;
        const auto drive = shared ? location.drive + "  \xC2\xB7  " + paths::utf8(location.folder.filename())
                                  : location.drive;
        // i18n: A drive to install to: {0} is its name, {1} its free space.
        labels.push_back(free ? trf("{0}  \xC2\xB7  {1} free", drive, bytes(free)) : drive);
      }
      std::vector<const char*> items;
      for (auto& label : labels) items.push_back(label.c_str());
      install_choice_ = std::clamp(install_choice_, 0, int(items.size()) - 1);
      const auto& [location, free] = install_choices_[install_choice_];
      fits = !size || !free || free > size;
      const float dw = w - s(130);
      divider();
      setting_row(tr("Install to"), "", dw,
                  s(38), [&] {
                    location_dropdown("install-to", items.data(), int(items.size()), &install_choice_, dw);
                  });
      if (!fits) text(fonts().regular, kSmall, color::danger, trf("Not enough space: the game needs {0}.", bytes(size)), false);
    }
    if (!install_versions_ && settings_.add_games_to_steam && (steam_sync_allowed_ || options_.smoke_view == "install")) {
      divider();
      setting_row(tr("Add to Steam"), "Appears in your Steam library and launches in SteamVR.", s(44), s(24),
                  [&] { toggle("steam-add", &install_steam_); });
    }

    // A quiet "don't ask again" at the left of the buttons.
    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Install"), Tone::primary, fits && versions_ready, icons::download}},
                                      [&](float h) {
      if (install_versions_) return;
      const ImVec2 row = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos({row.x, row.y + (h - s(16)) * 0.5f});
      checkbox("install-remember", tr("Don't ask again"), &install_remember_, {}, true);
    });
    if (clicked == 1 && install_versions_ && versions != builds_.end()) {
      const auto folder = install_choices_.empty() ? settings_.games : install_choices_[install_choice_].first.folder;
      const auto& list = versions->second;
      std::vector<meta::Build> chosen;
      if (version_choice_ >= int(list.size())) chosen = list;
      else chosen.push_back(list[size_t(version_choice_)]);
      action([&, id, folder, chosen] {
        const auto* g = game(id);
        if (!g) throw std::runtime_error(tr("This game is no longer in your library."));
        const auto copy = *g;
        const auto queued = install_versions(copy, chosen, folder);
        // i18n: {0} is how many versions (more than one).
        if (queued > 1) notice_ = trf("{0} versions are downloading.", queued);
        else if (queued) notice_ = tr("The version is downloading.");
        else notice_ = chosen.size() == 1 ? tr("That version is installed already.") : tr("Every version is installed already.");
      });
    } else if (clicked == 1) {
      const auto folder = install_choices_.empty() ? settings_.games : install_choices_[install_choice_].first.folder;
      action([&, id, folder, add = install_steam_, remember = install_remember_] {
        const auto* g = game(id);
        if (!g) throw std::runtime_error(tr("This game is no longer in your library."));
        const auto copy = *g;
        if (remember) {
          // The chosen drive becomes the games folder; the old one stays a library folder.
          auto next = settings_;
          next.install_ask = false;
          next.steam_add_new = add;
          next.games = folder;
          apply_settings(std::move(next), false);
          settings_games_ = paths::utf8(settings_.games);
        }
        install_for_owner(copy, folder);
        if (settings_.add_games_to_steam && steam_sync_allowed_) set_in_steam(id, add);
      });
    }
    if (clicked >= 0) {
      install_ask_.reset();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
  ImGui::PopStyleVar();
}

void App::draw_uninstall() {
  if (uninstall_target_ && !ImGui::IsPopupOpen("Uninstall game?")) ImGui::OpenPopup("Uninstall game?");
  if (begin_dialog("Uninstall game?", 460)) {
    const meta::Game* g = uninstall_target_ ? game(uninstall_target_->plan.app_id) : nullptr;
    const std::string version =
        g && uninstall_target_->plan.pinned ? " (" + uninstall_target_->plan.version + ")" : std::string();
    dialog_text(g ? trf("Uninstall {0}?", g->name + version) : std::string(tr("Uninstall this game?")),
                host_.runtime
                    ? tr("Removes the game from this PC. Keeps your saves.")
                    // i18n: Uninstall dialog where each game is the headset's own app: Venture removes only its copy.
                    : tr("Removes only Venture's copy. Headset games and saves stay."),
                dialog_icon::danger(icons::trash));
    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Uninstall"), Tone::danger}});
    if (clicked == 1 && uninstall_target_) {
      action([&] { uninstall(*uninstall_target_); });
      selected_.clear();
    }
    if (clicked >= 0) {
      uninstall_target_.reset();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

void App::request_play(const meta::Game& g) {
  if (const auto size = android_2d_download(g.id)) {
    android_2d_ask_ = Android2dAsk{g.id, play_key(g.id), g.name, *size};
    return;
  }
  play(g);
}

void App::draw_android_2d() {
  // Screenshots of the question and of the transfer (--smoke-view android-2d, android-2d-downloading).
  static bool smoke = options_.smoke_view.starts_with("android-2d");
  if (smoke) {
    smoke = false;
    android_2d_ask_ = Android2dAsk{"0", {}, "CitraVR", 135u << 20};
    if (options_.smoke_view == "android-2d-downloading" || options_.smoke_view == "android-2d-failed") {
      android_2d_ask_->transfer = std::make_shared<Android2dAsk::Transfer>();
      android_2d_ask_->transfer->done = 52u << 20;
      android_2d_ask_->transfer->total = 135u << 20;
      if (options_.smoke_view == "android-2d-failed") {
        android_2d_ask_->transfer->error = "The connection timed out.";
        android_2d_ask_->transfer->finished = true;
      }
    }
  }
  if (android_2d_ask_ && !ImGui::IsPopupOpen("Android 2D support")) ImGui::OpenPopup("Android 2D support");
  if (!begin_dialog("Android 2D support", 480)) return;
  auto& ask = *android_2d_ask_;
  auto* transfer = ask.transfer.get();
  std::string error;
  if (transfer && transfer->finished) {
    std::lock_guard lock(transfer->mutex);
    error = transfer->error;
  }
  int clicked = -1;
  if (transfer && !transfer->finished) {
    // i18n: The Android 2D component downloading, before a 2D app starts.
    dialog_text(tr("Downloading Android 2D support"),
                trf("{0} starts after the download.", ask.name), dialog_icon::info(icons::download));
    const auto done = transfer->done.load(), total = transfer->total.load();
    dialog_progress(total ? float(double(done) / double(total)) : 0.f, !total,
                    total ? trf("Downloading\xE2\x80\xA6 {0}%", done * 100 / total)
                          : std::string(tr("Downloading\xE2\x80\xA6")),
                    trf("{0} of {1}", bytes(done), bytes(total ? total : ask.size)));
    clicked = dialog_footer({{tr("Cancel")}});
    if (clicked == 0) clicked = 2;  // stop and close
  } else if (transfer && error.empty()) {
    // Finished: start the game the player asked for.
    const auto id = ask.id, key = ask.key;
    android_2d_ask_.reset();
    ImGui::CloseCurrentPopup();
    end_dialog();
    action([&] { play_as(id, key); });
    return;
  } else {
    // i18n: Asked when Play is chosen on an app that uses Android's 2D interface (a flat window, or menus inside a VR app) before its support is downloaded.
    dialog_text(error.empty() ? tr("This game needs Android 2D support") : tr("The download failed"),
                error.empty()
                    ? trf("{0} needs a one-time download ({1}).", ask.name, bytes(ask.size))
                    : error,
                error.empty() ? dialog_icon::info(icons::download) : dialog_icon::failure());
    clicked = dialog_footer({{tr("Cancel")}, {error.empty() ? tr("Download and play") : tr("Try again"), Tone::primary,
                                              true, icons::download}});
    if (clicked == 1) {
      auto next = std::make_shared<Android2dAsk::Transfer>();
      next->total = ask.size;
      const auto data = data_;
      next->thread = std::jthread([next = next.get(), data](std::stop_token stop) {
        try {
          layoutlib_component::ensure(paths::executable().parent_path(), data, stop,
                                      [next](std::uint64_t done, std::uint64_t total) {
                                        next->done = done;
                                        if (total) next->total = total;
                                      });
        } catch (const std::exception& e) {
          std::lock_guard lock(next->mutex);
          next->error = e.what();
          if (next->error.empty()) next->error = tr("The download failed.");
        }
        next->finished = true;
      });
      ask.transfer = std::move(next);
      clicked = -1;  // stays open with the progress
    }
  }
  if (clicked == 0 || clicked == 2) {
    if (ask.transfer) ask.transfer->thread.request_stop();
    // The transfer's thread joins as the dialog's state goes (a stopped download stops promptly).
    android_2d_ask_.reset();
    ImGui::CloseCurrentPopup();
  }
  end_dialog();
}

void App::draw_texture_warning() {
  if (texture_warning_ && !ImGui::IsPopupOpen("Disable texture compression?"))
    ImGui::OpenPopup("Disable texture compression?");
  if (begin_dialog("Disable texture compression?", 460)) {
    // i18n: Warning when Compress textures changes from Always to Automatic or Off.
    dialog_text(tr("Disable texture compression?"),
                tr("May quadruple video memory use. Avoid on GPUs under 20 GB."),
                dialog_icon::warning());
    // Cancel is the default (the main button, last), and Enter and Escape choose it.
    // Change anyway sits at the left, away from Cancel.
    bool change = false;
    int clicked = dialog_footer({{tr("Cancel"), Tone::primary}}, [&](float h) {
      change = button((std::string(tr("Change anyway")) + "##texture").c_str(), 0, Tone::secondary,
                      {std::max(s(96), button_width(tr("Change anyway"))), h});
    });
    if (clicked < 0 && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) ||
                        ImGui::IsKeyPressed(ImGuiKey_Escape)))
      clicked = 0;
    if (change) clicked = 1;
    // Change anyway: the change. The warning comes back with the next change down from Always.
    if (clicked == 1 && texture_warning_) action(texture_warning_);
    if (clicked >= 0) {
      texture_warning_ = nullptr;
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

// The command wraps for display only. Copy the original shell quoting and spaces.
static void flatpak_command_panel(const std::string& command) {
  // Break at argument boundaries, outside the quoted folder (which can itself contain spaces).
  std::string preview = command;
  for (auto pos : {command.rfind(' '), command.find(" --filesystem=")})
    if (pos != std::string::npos) preview.replace(pos, 1, " \\\n  ");
  const auto p = ImGui::GetCursorScreenPos();
  const float pad = s(16), copy_size = s(44), wrap = g_dialog_w - pad - copy_size;
  const float height = 2 * pad + measure(fonts().mono, kSmall, preview, wrap).y;
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + g_dialog_w, p.y + height}, color::bg, s(10));
  draw_text(dl, fonts().mono, kSmall, {p.x + pad, p.y + pad}, color::text, preview, wrap);
  ImGui::SetCursorScreenPos({p.x + g_dialog_w - copy_size, p.y + (height - copy_size) * 0.5f});
  copy_button("##copy-command", command, tr("Copy command"), copy_size);
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({g_dialog_w, height});
}

void App::draw_flatpak_steamvr() {
  static bool checked = false;
  if (!checked) {
    checked = true;
    const auto state = environment::flatpak_steamvr_state();
    flatpak_steamvr_warning_ = (state.steamvr && !state.visible) || options_.smoke_view == "flatpak-steamvr";
    flatpak_steamvr_folder_ = state.hidden_folder;
  }
  if (flatpak_steamvr_warning_ && !ImGui::IsPopupOpen("SteamVR and Flatpak")) ImGui::OpenPopup("SteamVR and Flatpak");
  if (begin_dialog("SteamVR and Flatpak", flatpak_steamvr_folder_.empty() ? 520 : 640)) {
    const bool named = !flatpak_steamvr_folder_.empty();
    const std::string command = named ? environment::flatpak_override_command(flatpak_steamvr_folder_) : "";
    // i18n: Shown at start in the Linux Flatpak when SteamVR is the active OpenXR runtime but its folder (for
    // example a Steam library on another drive) is outside the Flatpak's permissions.
    dialog_text(tr("Flatpak can’t access SteamVR"),
                named ? tr("Run this command in a terminal to allow read-only access, then restart Venture.")
                      : tr("Use the AppImage, tarball or your distribution's package to access SteamVR."),
                dialog_icon::warning());
    if (named) {
      dialog_space(16);
      path_display("steamvr-path", flatpak_steamvr_folder_, g_dialog_w);
      dialog_space(12);
      flatpak_command_panel(command);
    }
    const int clicked = dialog_footer({{tr("OK"), named ? Tone::secondary : Tone::primary}});
    if (clicked >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        (!ImGui::IsAnyItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))) {
      flatpak_steamvr_warning_ = false;
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

void App::draw_save_backups() {
  if (save_backup_target_.empty()) return;
  const auto& id = save_backup_target_;
  const auto* install = installed(id, false);
  if (!install || install->plan.pinned) {
    save_backup_target_.clear();
    return;
  }
  if (!ImGui::IsPopupOpen("Save backups")) ImGui::OpenPopup("Save backups");
  if (!begin_dialog("Save backups", 540)) return;
  const auto& package = install->plan.package;
  auto key = launch_choice(id, play_key(id)).account_key;
  if (key.empty()) key = "local";
  const auto name = key + "/" + package;
  const auto* g = game(id);
  const bool running = running_.contains(id) && !running_.at(id).exit;
  if (ImGui::IsWindowAppearing() || backup_owner_ != name) {
    backup_owner_ = name;
    restore_choice_.reset();
    backup_history_.clear();
    backup_list_error_.clear();
    try {
      backup_history_ = saves::list_backups(data_, key, package);
      if (options_.smoke_view == "save-restore" && !backup_history_.empty()) restore_choice_ = backup_history_.front();
    } catch (...) {
      backup_list_error_ = exception_text();
    }
  }
  auto when = [](const saves::Backup& copy) {
    auto label = format_date(copy.created, true);
    if (copy.sequence > 1) label += std::format(" ({})", copy.sequence);
    return label;
  };
  if (restore_choice_) {
    dialog_text(trf("Restore saves for {0}?", g ? g->name : package),
                trf("Backup from {0}. Replaced saves are kept under Before restore.", when(*restore_choice_)),
                dialog_icon::info(icons::refresh));
    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Restore"), Tone::primary, !running, icons::refresh}});
    if (clicked == 1) {
      action([&] { restore_saves_later(key, package, restore_choice_->folder); });
      save_backup_target_.clear();
      ImGui::CloseCurrentPopup();
    } else if (clicked == 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      restore_choice_.reset();
    }
    end_dialog();
    return;
  }
  // i18n: {0} is the game's name.
  dialog_text(trf("Save backups for {0}", g ? g->name : package), "", dialog_icon::info(icons::save), kSettingPad);
  const char* choices[] = {tr("Off"), tr("After every session"), tr("Daily"), tr("Weekly")};
  const int days[] = {-1, 0, 1, 7};
  auto schedule = settings_.save_backup_days.find(name);
  int index = schedule == settings_.save_backup_days.end() ? 0 : schedule->second == 0 ? 1 : schedule->second == 1 ? 2 : 3;
  const float width = s(kControlW);
  setting_row(tr("Automatic backups"), "", width, s(kControlH), [&] {
    static bool smoke_menu = options_.smoke_view == "save-backups-menu";
    if (std::exchange(smoke_menu, false)) {
      ImGui::PushID("backup-frequency");
      ImGui::OpenPopup("##menu");
      ImGui::PopID();
    }
    if (!dropdown("backup-frequency", "", choices, 4, &index, width)) return;
    action([&] {
      auto next = settings_;
      if (index) next.save_backup_days[name] = days[index];
      else next.save_backup_days.erase(name);
      next.save(data_);
      settings_ = std::move(next);
    });
  });
  divider();
  if (backup_history_.empty()) {
    dialog_space(18);
    if (backup_list_error_.empty()) text(fonts().regular, kBody, color::text3, tr("No backups yet."));
    else text(fonts().regular, kSmall, color::danger, backup_list_error_);
  } else {
    const float row_h = s(58);
    const float height = std::min(row_h * std::min<size_t>(backup_history_.size(), 5), ImGui::GetIO().DisplaySize.y * 0.4f);
    if (ImGui::BeginChild("backup-history", {g_dialog_w, height}, 0, ImGuiWindowFlags_NoScrollWithMouse)) {
      smooth_scroll();
      ImGuiListClipper rows;
      rows.Begin(int(backup_history_.size()), row_h);
      while (rows.Step()) {
        for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
          ImGui::PushID(i);
          const auto& copy = backup_history_[i];
          const auto label = copy.kind == saves::BackupKind::automatic ? tr("Automatic")
                           : copy.kind == saves::BackupKind::before_restore ? tr("Before restore")
                           : copy.kind == saves::BackupKind::before_import ? tr("Before import") : tr("Manual");
          const auto start = ImGui::GetCursorScreenPos();
          const auto w = ImGui::GetContentRegionAvail().x;
          if (i) divider();
          const float bw = std::max(s(92), button_width(tr("Restore")));
          const float tag = badge_width(label);
          const auto date = ellipsize(fonts().regular, kBody, when(copy), w - bw - tag - s(32));
          draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
                    {start.x, text_y(fonts().regular, kBody, start.y, row_h)}, color::text, date);
          ImGui::SetCursorScreenPos({start.x + measure(fonts().regular, kBody, date).x + s(12), start.y + s(18)});
          const bool manual = copy.kind == saves::BackupKind::manual;
          badge(label, manual ? color::accent_text : color::text2, manual ? color::accent_wash : color::surface_hi);
          ImGui::SetCursorScreenPos({start.x + w - bw, start.y + s(12)});
          if (button(tr("Restore"), 0, Tone::secondary, {bw, s(34)}, !running)) restore_choice_ = copy;
          ImGui::SetCursorScreenPos({start.x, start.y + row_h - ImGui::GetStyle().ItemSpacing.y});
          ImGui::Dummy({0, 0});
          ImGui::PopID();
        }
      }
    }
    ImGui::EndChild();
    divider();
  }
  if (running) text(fonts().regular, kSmall, color::text2, tr("Close the game to back up or restore saves."));
  const int clicked = dialog_footer({{tr("Done")}, {tr("Back up now"), Tone::primary, !running, icons::save}}, [&](float) {
    if (icon_button("backup-folder", icons::folder, nullptr, 40, true, true))
      action([&] {
        const auto folder = saves::backups_dir(data_, key, package);
        fs::create_directories(folder);
        open_folder(folder);
      });
  });
  if (clicked == 1) action([&] { backup_saves_later(key, package); });
  if (clicked >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    save_backup_target_.clear();
    ImGui::CloseCurrentPopup();
  }
  end_dialog();
}

void App::draw_share_folder() {
  if (share_target_.empty()) return;
  if (!ImGui::IsPopupOpen("Share PC folder")) ImGui::OpenPopup("Share PC folder");
  if (!begin_dialog("Share PC folder", 520)) return;
  const auto* g = game(share_target_);
  const auto current = settings_.shared_folders.find(share_target_);
  const bool shared = current != settings_.shared_folders.end();
  std::string message = tr("The app can read, change and delete files in this folder and its subfolders. "
                           "Look for the folder under removable storage the next time you launch the app.");
  dialog_text(g ? trf("Share a PC folder with {0}", g->name) : std::string(tr("Share PC folder")),
              message, dialog_icon::info(icons::folder));
  if (shared) {
    dialog_space(16);
    path_display("shared-path", current->second, g_dialog_w);
  }
  bool stop = false;
  const int clicked = dialog_footer({{tr("Cancel")}, {shared ? tr("Change folder") : tr("Choose folder"),
                                                     Tone::primary, true, icons::folder}}, [&](float h) {
    if (shared) stop = button(tr("Stop sharing"), 0, Tone::danger, {button_width(tr("Stop sharing")), h});
  });
  if (clicked == 1) choose_location(share_target_, LocationUse::share);
  if (stop) action([&] {
    auto next = settings_;
    next.shared_folders.erase(share_target_);
    apply_settings(std::move(next), false);
    notice_ = tr("Folder sharing stopped.");
  });
  if (stop || clicked >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    share_target_.clear();
    ImGui::CloseCurrentPopup();
  }
  end_dialog();
}

void App::draw_save_import() {
  if (!save_import_target_.empty() && !ImGui::IsPopupOpen("Import save data")) ImGui::OpenPopup("Import save data");
  if (begin_dialog("Import save data", 480)) {
    const meta::Game* g = game(save_import_target_);
    // i18n: Title of the save import dialog; {0} is the game's name.
    dialog_text(g ? trf("Import saves for {0}", g->name) : std::string(tr("Import saves")),
                tr("Venture backs up the saves it replaces."), dialog_icon::info(icons::save));
    bool cancel = false;
    const int clicked = dialog_footer({{tr("From a folder"), Tone::secondary, true, icons::folder},
                                       {tr("From headset"), Tone::primary, true, icons::download}}, [&](float h) {
      cancel = button(tr("Cancel"), 0, Tone::secondary, {std::max(s(96), button_width(tr("Cancel"))), h});
    });
    if (clicked == 0) choose_location(save_import_target_, LocationUse::saves);
    if (clicked == 1) action([id = save_import_target_, this] { import_saves_later(id, {}); });
    if (cancel || clicked >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      save_import_target_.clear();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

void App::draw_save_export() {
  if (!save_export_target_.empty() && !ImGui::IsPopupOpen("Export save data")) ImGui::OpenPopup("Export save data");
  if (begin_dialog("Export save data", 460)) {
    const meta::Game* g = game(save_export_target_);
    dialog_text(g ? trf("Send the saves of {0} to the headset?", g->name)
                  : std::string(tr("Send this game's saves to the headset?")),
                tr("Closes the game and replaces headset saves after backing them up."),
                dialog_icon::info(icons::save));
    const int clicked = dialog_footer({{tr("Cancel")}, {tr("Send to headset"), Tone::primary, true, icons::save}});
    if (clicked == 1) action([id = save_export_target_, this] { export_saves_later(id); });
    if (clicked >= 0) {
      save_export_target_.clear();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

void App::draw_store_link() {
  // --smoke-view store-link opens the dialog for the first linkable import, for screenshots.
  // store-link-mismatch shows it answering with a listing for another package.
  static bool smoke = options_.smoke_view == "store-link" || options_.smoke_view == "store-link-mismatch";
  if (smoke && store_link_target_.empty())
    for (const auto& i : installs_)
      if (i.plan.local && !digits(i.plan.app_id, 5)) {
        store_link_target_ = i.id();
        smoke = false;
        if (options_.smoke_view == "store-link-mismatch") {
          store_link_text_ = "https://www.meta.com/experiences/1234567890123456/";
          store_link_check_ = {.target = i.id(), .id = "1234567890123456", .name = "Example Game",
                               .listing_package = "com.example.other", .mismatch = true};
        }
        break;
      }
  if (!store_link_target_.empty() && !ImGui::IsPopupOpen("Link to store page")) ImGui::OpenPopup("Link to store page");
  if (begin_dialog("Link to store page", 500)) {
    auto& c = store_link_check_;
    const auto* install = installed(store_link_target_, false);
    const std::string package = install ? install->plan.package : std::string();
    dialog_text(tr("Link to store page"),
                // i18n: {0} is an Android package name such as com.studio.game.
                trf("Paste the Meta store link or ID for {0}.",
                    package),
                dialog_icon::info(icons::globe));
    gap(16);
    const bool checking = c.busy && c.target == store_link_target_;
    set_on_card(true);  // the dialog is a surface like a card: the field takes the card fill
    bool submit = submit_field("store-link", "meta.com/experiences/\xE2\x80\xA6", &store_link_text_, g_dialog_w,
                               icons::globe, !checking);
    set_on_card(false);
    if (c.target == store_link_target_ && (!c.error.empty() || c.mismatch || checking)) {
      gap(10);
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + g_dialog_w);
      if (checking)
        text(fonts().regular, kSmall, color::text3, tr("Checking the store page\xE2\x80\xA6"));
      else if (!c.error.empty())
        text(fonts().regular, kSmall, color::danger, c.error);
      else
        text(fonts().regular, kSmall, color::warning,
             // i18n: {0} is a game's store name, {1} and {2} Android package names.
             trf("This store page is for {0} ({1}), not {2}. Link it anyway only for a modified build or another "
                 "edition of the same game.",
                 c.name.empty() ? c.id : c.name, c.listing_package.empty() ? std::string("?") : c.listing_package,
                 package));
      ImGui::PopTextWrapPos();
    }
    // Link anyway links the page that was checked, until the field names another.
    const bool mismatch = c.mismatch && c.target == store_link_target_ && !checking &&
                          store_link::id_from_link(store_link_text_) == c.id;
    int clicked = mismatch ? dialog_footer({{tr("Cancel")}, {tr("Link anyway"), Tone::primary}})
                           : dialog_footer({{tr("Cancel")}, {tr("Link"), Tone::primary, !checking && !store_link_text_.empty()}});
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) clicked = 0;
    if (clicked == 1 && mismatch)
      link_store_anyway();
    else if ((clicked == 1 || submit) && !checking)
      check_store_link(store_link_target_, store_link_text_);
    if (clicked == 0 || !install || (c.done && c.target == store_link_target_)) {
      store_link_target_.clear();
      store_link_check_ = {};
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

void App::draw_cancel_download() {
  if (cancel_target_ && !ImGui::IsPopupOpen("Cancel download?")) ImGui::OpenPopup("Cancel download?");
  if (begin_dialog("Cancel download?", 460)) {
    const auto& j = cancel_target_;
    // i18n: Title of the dialog cancelling a download; {0} is the game's name.
    dialog_text(j ? trf("Cancel {0}?", j->name) : std::string(tr("Cancel this download?")),
                tr("Deletes the download. Installed files stay."),
                dialog_icon::danger(icons::cancel));
    const int clicked = dialog_footer({{tr("Keep downloading")}, {tr("Cancel download"), Tone::danger}});
    if (clicked == 1 && cancel_target_) action([&] { downloads_->remove(*cancel_target_, true); });
    if (clicked >= 0) {
      cancel_target_.reset();
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

// Once per start: Flatpak updates itself, and offline launches ask no one.
void App::check_update() {
  if (update_checked_ || !worker_) return;
  update_checked_ = true;
  // The files a zip copy's last update replaced, once per start.
  static bool cleaned = false;
  if ((!options_.launch_requested || options_.after_update) && !std::exchange(cleaned, true) &&
      update::method() == update::Method::folder)
    worker_->submit([](std::stop_token) -> Worker::Completion {
      update::finish_folder_update(paths::executable().parent_path());
      return [] {};
    });
  if (!settings_.check_updates || options_.offline || venture::environment::getenv("FLATPAK_ID")) return;
  // Keep the release lookup independent of the install scan and game startup.
  Worker* lookup = worker_.get();
  if (options_.launch_requested) {
    if (options_.after_update || !settings_.shortcut_updates || !shows(Feature::steam)) return;
    update_worker_ = std::make_unique<Worker>([this] { wake(); });
    lookup = update_worker_.get();
    shortcut_update_.check(SDL_GetTicks());
  }
  const auto channel = settings_.experimental_updates ? update::Channel::experimental : update::Channel::stable;
  lookup->submit([this, channel](std::stop_token stop) -> Worker::Completion {
    std::string tag, url;
    Json release;
    try {
      if (channel == update::Channel::stable) {
        // GitHub's latest release: the newest that is neither a draft nor a pre-release.
        if (const auto r = http::get_latest_release(stop); r.status == 200) release = Json::parse(r.body);
      } else {
        // Every published release, newest first: the highest version of the
        // first page that has any, pre-release or not.
        for (int page = 1; page <= 3; ++page) {
          const auto r = http::get_releases(page, stop);
          if (r.status != 200) break;
          const auto list = Json::parse(r.body);
          if (const Json* newest = update::newest_release(list, channel)) {
            release = *newest;
            break;
          }
          if (!list.is_array() || list.size() < std::size_t(http::kReleasesPerPage)) break;
        }
      }
      if (release.is_object()) {
        tag = release.value("tag_name", "");
        url = release.value("html_url", "");
      }
    } catch (...) {
      log::info("launcher", "Update check failed: {}", exception_text());
    }
    return [this, tag, url, release, channel] {
      const std::string version = tag.starts_with('v') ? tag.substr(1) : tag;
      // Experimental: a later version. Stable: no pre-release; a later release,
      // or on a pre-release build the latest stable one even when older.
      // A check started before the channel changed is dropped.
      if (channel != (settings_.experimental_updates ? update::Channel::experimental : update::Channel::stable) ||
          !update::offered(tag, version_, channel) ||
          !url.starts_with("https://github.com/Villagers654/Venture/releases/")) {
        if (options_.launch_requested) shortcut_update_.checked(SDL_GetTicks(), false);
        return;
      }
      log::info("launcher", "Venture {} is available on the {} channel", version,
                channel == update::Channel::experimental ? "experimental" : "stable");
      update_ = Update{version, url};
      update_->show_dialog = version != settings_.dismissed_update;
      update_->method = update::method();
      update_->file = update::pick(release, update_->method);
      update_->sums = update::sums(release);
      if (!update_->file || !update_->sums) update_->method = update::Method::page;
      // Stable on a pre-release offers an older release; Android refuses an APK
      // with a lower version code over this one, so that goes by the release
      // page, and the dialog says why.
      if (update_->method == update::Method::apk && update::android_refuses(tag, version_)) {
        update_->method = update::Method::page;
        update_->android_downgrade = true;
      }
      // An older release's installer (Stable offered on a pre-release build) has no
      // unattended update mode: it shows its own pages.
      update_->unattended = update::newer_version(tag, version_);
      if (options_.launch_requested) shortcut_update_.checked(SDL_GetTicks(), update_->show_dialog);
    };
  });
}

// Once per start: the newest Meta VR OS SDK, which games are told the headset runs
// (games that check it ask for a system update below their minimum). The runtime
// keeps its own floor when this is offline or fails.
void App::check_os_sdk() {
  if (os_sdk_checked_ || !worker_) return;
  os_sdk_checked_ = true;
  if (!settings_.check_updates || options_.offline || options_.launch_requested) return;
  worker_->submit([data = data_](std::stop_token stop) -> Worker::Completion {
    try {
      if (const auto r = http::get_metavr_os_sdk(stop); r.status == 200)
        if (const int version = library::metavr_os_sdk_from_maven(r.body); version > 0) {
          library::cache_metavr_os_sdk(data, version);
          log::info("launcher", "Meta VR OS SDK {} is the newest", version);
        }
    } catch (...) {
      log::info("launcher", "Meta VR OS SDK check failed: {}", exception_text());
    }
    return [] {};
  });
}

// Downloads and checks the update off the UI thread; then starts it and quits.
void App::start_update() {
  if (!update_ || update_->downloading || update_->method == update::Method::page) return;
  // A game being prepared for launch has no entry in running_ yet.
  if (!launch_pending_.empty() || std::ranges::any_of(running_, [](const auto &r) { return !r.second.exit; })) {
    update_->error = tr("Close your game first, then update.");
    return;
  }
  // Check the entire queue. A filtered snapshot can omit another account.
  if (downloads_ && downloads_->busy()) {
    update_->error = tr("Finish or pause downloads before updating Venture.");
    return;
  }
  if (!update_worker_) update_worker_ = std::make_unique<Worker>([this] { wake(); });
  update_->downloading = true;
  update_->error.clear();
  update_->done->store(0);
  update_->total->store(update_->file->size);
  update_worker_->submit([this, file = *update_->file, sums = *update_->sums, method = update_->method,
                          unattended = update_->unattended, done = update_->done, total = update_->total,
                          launch = options_.launch_package, folder = data_ / "updates"](std::stop_token stop) -> Worker::Completion {
    try {
      auto path = update::fetch(file, sums, folder, stop, [done, total](uint64_t d, uint64_t t) {
        done->store(d);
        if (t) total->store(t);
      });
      if (method == update::Method::apk) {
        // Waits here for Android's confirmation; a completed install restarts Venture.
        (void)update::apply(method, path);
        return [this] {
          if (update_) update_->downloading = false;
        };
      }
      if (method == update::Method::folder) {
        // Extracts and swaps the files here, off the UI thread; then the new launcher starts.
        auto restart = update::apply(method, path, unattended, launch);
        return [this, path, restart = std::move(restart)]() mutable {
          restart_after_update = std::move(restart);
          log::info("launcher", "Updated Venture's files from {}; restarting", paths::utf8(path));
          exit_reason_ = "update";
          quit_ = true;
        };
      }
      return [this, method, path, unattended, launch] {
        try {
          restart_after_update = update::apply(method, path, unattended, launch);
          log::info("launcher", "Started the update from {}", paths::utf8(path));
          exit_reason_ = "update";
          quit_ = true;
        } catch (...) {
          if (update_) {
            update_->downloading = false;
            update_->error = exception_text();
          }
        }
      };
    } catch (...) {
      return [this, e = exception_text()] {
        log::warn("launcher", "Update download failed: {}", e);
        if (update_) {
          update_->downloading = false;
          update_->error = e;
        }
      };
    }
  });
}

void App::draw_update() {
  if (!options_.launch_requested) {
    check_update();
    check_os_sdk();
    if (update_worker_) update_worker_->drain();
  }
  // Waits for any other dialog, so it never stacks on one.
  if (update_ && update_->show_dialog && !ImGui::IsPopupOpen("Update available") &&
      !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    ImGui::OpenPopup("Update available");
  if (begin_dialog("Update available", 460)) {
    const std::string version = update_ ? update_->version : "";
    const bool in_place = update_ && update_->method != update::Method::page;
    const bool downloading = update_ && update_->downloading;
    if (downloading) {
      // The progress variant: no buttons, Venture restarts by itself when done.
      const auto done = update_->done->load(), total = update_->total->load();
      // i18n: Title of the update dialog while the update downloads and installs; {0} is the new version.
      dialog_text(trf("Updating to Venture {0}", version),
                  // i18n: Message of the update dialog while the update downloads and installs.
                  options_.launch_requested && (update_->method != update::Method::installer || update_->unattended)
                      ? tr("Your game starts after the update.")
                      : tr("Venture restarts after updating."),
                  dialog_icon::info(icons::update));
      if (total && done >= total)
        // i18n: Update progress once the download is complete and the files are being replaced.
        dialog_progress(1, true, tr("Installing\xE2\x80\xA6"), "");
      else
        // i18n: Update progress; {0} is the percentage downloaded.
        dialog_progress(total ? float(double(done) / double(total)) : 0.f, !total,
                        total ? trf("Downloading\xE2\x80\xA6 {0}%", done * 100 / total)
                              : std::string(tr("Downloading\xE2\x80\xA6")),
                        total ? trf("{0} of {1}", bytes(done), bytes(total)) : std::string());
      end_dialog();
      return;
    }
    std::string detail;
    if (options_.launch_requested) {
      detail = trf("Current version: {0}", version_);
    } else {
      // i18n: Update dialog: {0} is the installed version. More text follows on the same line.
      detail += trf("You're on {0}. ", version_);
      if (update_ && update_->android_downgrade)
        // i18n: Update dialog on a headset when Stable offers a release older than the installed pre-release.
        detail += tr("Downgrading requires uninstalling Venture, which deletes its data.");
      else if (!in_place)
        detail += tr("Download from the release page.");
      else if (update_->method == update::Method::installer && !update_->unattended)
        detail += tr("Venture closes to update. Games and saves stay.");
      else if (update_->method == update::Method::installer || update_->method == update::Method::folder)
        // i18n: Update dialog on Windows: Update now downloads, installs and starts the new version.
        detail += tr("Venture restarts after updating. Games and saves stay.");
      else if (update_->method == update::Method::apk)
        detail += tr("Confirm in Android to update and restart Venture.");
      else
        detail += tr("Venture replaces the AppImage and restarts.");
    }
    if (update::prerelease(version))
      // i18n: Update dialog when the offered version is a pre-release (experimental channel).
      detail += std::string("\n\n") + tr("Experimental release. May contain bugs.");
    // i18n: Title of the update dialog; {0} is the new version.
    dialog_text(trf("Venture {0} is available", version), detail, dialog_icon::info(icons::update));
    if (update_ && !update_->error.empty()) {
      dialog_space(12);
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + g_dialog_w);
      text(fonts().regular, kSmall, color::danger, update_->error);
      ImGui::PopTextWrapPos();
    }
    const bool shortcut = options_.launch_requested;
    if (shortcut && shortcut_update_.counting_down()) {
      const int seconds = shortcut_update_.seconds_left(SDL_GetTicks());
      // i18n: A game launched from a shortcut starts automatically after the countdown.
      dialog_progress(float(seconds) / ShortcutUpdate::countdown_seconds, false,
                      trf("Game starts in {0} s.", seconds), "");
    }
    bool skip = !settings_.shortcut_updates;
    bool skip_changed = false;
    bool news = false;
    const int clicked = dialog_footer(
        {{shortcut ? tr("Play now") : tr("Not now")},
         {in_place ? tr("Update now") : tr("Download"), Tone::primary, true, in_place ? icons::update : icons::download}},
        [&](float h) {
          if (shortcut) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (h - s(16)) * 0.5f);
            skip_changed = checkbox("skip-shortcut-updates", tr("Don't ask again"), &skip, {}, true);
          } else if (in_place)
            news = button((std::string(tr("What's new")) + "##update").c_str(), 0, Tone::secondary,
                          {button_width(tr("What's new")), h});
        });
    if (skip_changed) {
      try {
        // Preserve changes made in a separate launcher window since startup.
        auto latest = library::Settings::load(data_);
        latest.shortcut_updates = !skip;
        latest.save(data_);
        settings_.shortcut_updates = !skip;
      } catch (...) {
        update_->error = exception_text();
      }
    }
    if (news) action([url = update_->url] { open_url(url); });
    const bool back = shortcut && (ImGui::IsKeyPressed(ImGuiKey_Escape) ||
                                   ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight));
    if (clicked == 0 || back) {
      if (shortcut) {
        shortcut_update_.play();
      } else {
        settings_.dismissed_update = version;
        action([&] { save_settings(); });
      }
      update_->show_dialog = false;
      ImGui::CloseCurrentPopup();
    } else if (clicked == 1) {
      if (shortcut) shortcut_update_.update();
      if (in_place) {
        start_update();
      } else if (shortcut) {
        try {
          open_url(update_->url);
          exit_reason_ = "update";
          quit_ = true;
        } catch (...) {
          update_->error = exception_text();
        }
      } else {
        action([url = update_->url] { open_url(url); });
        update_->show_dialog = false;
        ImGui::CloseCurrentPopup();
      }
    }
    end_dialog();
  }
}

void App::set_update_channel(bool experimental) {
  settings_.experimental_updates = experimental;
  save_settings();
  // Ask again on the new channel; "Not now" still skips only the version it was pressed for.
  if (!update_ || !update_->downloading) {
    update_.reset();
    update_checked_ = false;
  }
}

// Settings > Updates > Update channel set to Experimental asks first. Stable
// switches at once; on a pre-release build its next check offers the latest
// stable release, older or not, through the usual update dialog.
void App::draw_experimental_switch() {
  if (experimental_switch_ && !ImGui::IsPopupOpen("Switch to experimental updates?"))
    ImGui::OpenPopup("Switch to experimental updates?");
  if (begin_dialog("Switch to experimental updates?", 480)) {
    // i18n: Title of the dialog shown when the update channel is set to Experimental.
    const char* title = tr("Switch to experimental updates?");
    // i18n: Message of the Switch to experimental updates? dialog.
    const char* body = tr("Early releases may have bugs. Switch back anytime.");
    dialog_text(title, body, dialog_icon::warning());
    // i18n: Main button of the Switch to experimental updates? dialog.
    const char* confirm = tr("Switch to experimental");
    int clicked = dialog_footer({{tr("Cancel")}, {confirm, Tone::primary}});
    if (clicked < 0 && ImGui::IsKeyPressed(ImGuiKey_Escape)) clicked = 0;
    if (clicked == 1) action([this] { set_update_channel(true); });
    if (clicked >= 0) {
      experimental_switch_ = false;
      ImGui::CloseCurrentPopup();
    }
    end_dialog();
  }
}

// The headset check (Settings > Troubleshooting, Android): the text the debug
// report's Headset section has, scrollable, with Copy.
void App::draw_headset_check() {
  if (headset_check_ && !ImGui::IsPopupOpen("Headset check")) ImGui::OpenPopup("Headset check");
  if (begin_dialog("Headset check", 640)) {
    dialog_text(tr("Headset check"), "", dialog_icon::info(icons::game));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, color::surface_hi);
    ImGui::PushStyleColor(ImGuiCol_Border, color::stroke);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, s(10));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, std::max(1.f, std::round(s(1))));
    ImGui::BeginChild("headset-check-text", {g_dialog_w, s(360)},
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollWithMouse);
    smooth_scroll();
    ImGui::PushTextWrapPos(0);
    if (headset_check_) text(fonts().regular, kBody, color::text, *headset_check_);
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    const int clicked =
        dialog_footer({{tr("Done")}, {headset_check_copied_ ? tr("Copied") : tr("Copy"), Tone::primary, bool(headset_check_)}});
    if (clicked == 0) {
      headset_check_.reset();
      ImGui::CloseCurrentPopup();
    } else if (clicked == 1 && headset_check_) {
      ImGui::SetClipboardText(headset_check_->c_str());
      headset_check_copied_ = true;
    }
    end_dialog();
  }
}

void App::share_report(std::string_view app_id) {
  action([&] {
    report_ = SharedReport{save_debug_report(app_id, version_)};
    upload_report();
  });
}

void App::upload_report() {
  report_->url.clear();
  report_->error.clear();
  share_debug_report(report_->file, [this, file = report_->file](std::string url, std::string error) {
    if (!report_ || report_->file != file) return;  // closed, or another report since
    report_->url = std::move(url);
    report_->error = std::move(error);
  });
}

void App::draw_report() {
  if (report_ && !ImGui::IsPopupOpen("Debug report")) ImGui::OpenPopup("Debug report");
  if (begin_dialog("Debug report", 480)) {
    const bool uploading = report_ && report_->url.empty() && report_->error.empty();
    const bool failed = report_ && !report_->error.empty();
    if (uploading) {
      dialog_text(tr("Uploading debug report\xE2\x80\xA6"),
                  tr("Excludes your name, folders and account details."),
                  dialog_icon::info(icons::cloud));
      dialog_progress(0, true, tr("Uploading\xE2\x80\xA6"), "");
    } else if (failed) {
      dialog_text(tr("Couldn't upload the debug report"),
                  // i18n: {0} is why the upload failed (a sentence), {1} the report's file name.
                  trf("{0} Saved as {1}.", report_->error, paths::utf8(report_->file.filename())),
                  dialog_icon::failure());
    } else {
      dialog_text(tr("Debug report uploaded"),
                  tr("Share this link on GitHub or Discord. It expires in 90 days."),
                  dialog_icon::success());
      // The link in a field, with its copy button at the end.
      dialog_space(20);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float h = s(48), bh = s(36);
      const bool copied = report_ && report_->copied;
      const char* copy = copied ? tr("Copied") : tr("Copy link");
      const float bw = button_width(copy, copied ? icons::check : 0);
      dl->AddRectFilled(p, {p.x + g_dialog_w, p.y + h}, color::surface_hi, h * 0.5f);
      if (report_)
        draw_text(dl, fonts().semibold, kBody, {p.x + s(20), text_y(fonts().semibold, kBody, p.y, h)},
                  color::accent_text, ellipsize(fonts().semibold, kBody, report_->url, g_dialog_w - s(40) - bw));
      ImGui::SetCursorScreenPos({p.x + g_dialog_w - bw - (h - bh) * 0.5f, p.y + (h - bh) * 0.5f});
      if (button((std::string(copy) + "##copy-report").c_str(), copied ? icons::check : 0, Tone::primary, {bw, bh}) &&
          report_) {
        ImGui::SetClipboardText(report_->url.c_str());
        report_->copied = true;
      }
      ImGui::SetCursorScreenPos({p.x, p.y + h});
      ImGui::Dummy({g_dialog_w, 0});
    }
#ifdef __ANDROID__
    if (report_ && !report_->export_message.empty()) {
      dialog_space(12);
      text(fonts().regular, kSmall, color::text, report_->export_message);
    }
    const char* label = tr("Save copy");
    const auto icon = icons::save;
#else
    const char* label = tr("Show file");
    const auto icon = icons::folder;
#endif
    bool show = false;
    const auto extra = [&](float h) {
      show = button((std::string(label) + "##report").c_str(), icon, Tone::secondary,
                    {button_width(label, icon), h});
    };
    int clicked = -1;
    if (uploading)
      clicked = dialog_footer({{tr("Cancel")}});
    else if (failed)
      clicked = dialog_footer({{tr("Done")}, {tr("Try again"), Tone::primary, true, icons::refresh}}, extra);
    else
      clicked = dialog_footer({{tr("Done")}}, extra);
#ifdef __ANDROID__
    // The original is app-private. Export only the requested report to the
    // app's USB-visible directory, without a file manager or storage permission.
    if (show && report_) {
      const char* root = SDL_GetAndroidExternalStoragePath();
      std::error_code ec;
      if (root && *root) {
        const auto folder = paths::from_utf8(root) / "reports";
        fs::create_directories(folder, ec);
        if (!ec && fs::copy_file(report_->file, folder / report_->file.filename(), fs::copy_options::overwrite_existing, ec))
          report_->export_message = trf("Saved a copy in {0}.", paths::utf8(folder));
        else
          report_->export_message = tr("Could not save a copy of the report.");
      } else {
        report_->export_message = tr("External storage is unavailable.");
      }
    }
#else
    if (show && report_) action([file = report_->file] { reveal_file(file); });
#endif
    if (clicked == 0) {
      report_.reset();
      ImGui::CloseCurrentPopup();
    } else if (clicked == 1 && report_) {
      upload_report();
    }
    end_dialog();
  }
}

// ---------------------------------------------------------------------------
// Controls (MOCKUP). Which host controller input each Quest input reaches, for
// the controller the VR runtime reported; both controllers side by side.
namespace {
using controls::kProfiles;
using controls::kQuestCount;
using controls::MenuMode;
using controls::Quest;

std::string_view host_path(const controls::Profile& p, int choice) {
  return choice > 0 && choice <= int(p.inputs.size()) ? p.inputs[choice - 1].path : std::string_view{};
}
int host_index(const controls::Profile& p, std::string_view path) {
  for (size_t i = 0; i < p.inputs.size(); ++i)
    if (p.inputs[i].path == path) return int(i) + 1;
  return 0;
}
// A row's host inputs as component paths, in its order.
std::vector<std::string_view> host_paths(const controls::Profile& p, const std::vector<int>& row) {
  std::vector<std::string_view> out;
  for (const int i : row)
    if (const auto path = host_path(p, i); !path.empty()) out.push_back(path);
  return out;
}
void reset_controls(ControlsEdit& e, int profile) {
  const auto& p = kProfiles[profile];
  const int n = int(p.inputs.size());
  e.profile = profile;
  for (int hand = 0; hand < 2; ++hand)
    for (int q = 0; q < kQuestCount; ++q) {
      const int i = host_index(p, p.defaults[hand][q]);
      e.host[hand][q] = i ? std::vector<int>{i} : std::vector<int>{};
    }
  e.menu_mode = int(MenuMode::automatic);
  // One button and hold start on the automatic input; two buttons on both stick clicks.
  const int stick_click = std::max(1, host_index(p, "/input/thumbstick/click"));
  e.menu_input = p.menu_path.empty() ? stick_click : std::max(1, host_index(p, p.menu_path));
  e.menu_first = stick_click;
  e.menu_second = n + stick_click;
  e.menu_hold_ms = controls::kHoldMs;
  e.menu_chord_ms = controls::kChordHoldMs;
  e.grip_toggle = controls::needs_grip_toggle(p);
  e.offsets = {};
  e.mirror = true;
  e.tuning = {};
  e.tuning_mirror = true;
  e.toggles = {};
  e.initialized = true;
}

// A hand-prefixed choice (1..2n, left first) from a hand-qualified host path, or 0.
int choice_index(const controls::Profile& p, std::string_view path) {
  for (int hand = 0; hand < 2; ++hand) {
    const auto root = controls::hand_root(hand);
    if (path.starts_with(root)) {
      const int i = host_index(p, path.substr(root.size()));
      return i ? hand * int(p.inputs.size()) + i : 0;
    }
  }
  return 0;
}
std::string choice_path(const controls::Profile& p, int index) {
  const int n = int(p.inputs.size());
  const int i = std::clamp(index, 1, 2 * n) - 1;
  return std::string(controls::hand_root(i / n)) + std::string(p.inputs[size_t(i % n)].path);
}
// The editor on `config`'s choices for one controller (the defaults where it has none).
void open_controls(ControlsEdit& e, int profile, const controls::Config& config) {
  const bool custom = e.custom;
  reset_controls(e, profile);
  e.custom = custom;
  const auto& p = kProfiles[profile];
  const auto it = config.find(p.path);
  if (it == config.end()) return;
  const auto& c = it->second;
  if (c.grip_toggle) e.grip_toggle = *c.grip_toggle;
  e.offsets = c.offsets;
  e.mirror = c.offsets[1] == controls::mirrored(c.offsets[0]);
  e.tuning = c.tuning;
  e.tuning_mirror = c.tuning[0] == c.tuning[1];
  e.toggles = c.toggles;
  for (int hand = 0; hand < 2; ++hand)
    for (int q = 0; q < kQuestCount; ++q)
      if (const auto& row = c.rows[size_t(hand)][size_t(q)]; row && q != int(Quest::menu)) {
        // Inputs this controller does not have are left out; none left keeps the default.
        std::vector<int> picked;
        for (const auto& path : *row)
          if (const int i = host_index(p, path); i && std::ranges::find(picked, i) == picked.end()) picked.push_back(i);
        if (row->empty() || !picked.empty()) e.host[size_t(hand)][size_t(q)] = std::move(picked);
      }
  const int first = choice_index(p, c.menu.first), second = choice_index(p, c.menu.second);
  if (first) e.menu_input = e.menu_first = first;
  if (second) e.menu_second = second;
  // Each mode keeps its own time; the other starts at its default.
  if (c.menu.mode == MenuMode::chord) e.menu_chord_ms = c.menu.hold_ms;
  else if (c.menu.mode == MenuMode::hold) e.menu_hold_ms = c.menu.hold_ms;
  const bool usable = c.menu.mode == MenuMode::chord ? first && second
                      : c.menu.mode == MenuMode::button || c.menu.mode == MenuMode::hold ? first != 0
                                                                                          : true;
  e.menu_mode = int(usable ? c.menu.mode : MenuMode::automatic);
}
controls::Choice edit_choice(const ControlsEdit& e);
// Not yet the Gear VR controller's controls (controls::gear_vr): a menu, or a row
// the Gear VR controller does not have with an input.
bool needs_gear_vr(const ControlsEdit& e) {
  if (MenuMode(e.menu_mode) != MenuMode::off) return true;
  for (const auto& rows : e.host)
    for (int q = 0; q < kQuestCount; ++q)
      if (!controls::gear_vr_row(Quest(q)) && !rows[size_t(q)].empty()) return true;
  return false;
}
// The editor's choices as the Gear VR controller's (controls::gear_vr_choice).
void gear_vr_controls(ControlsEdit& e) {
  const auto& p = kProfiles[e.profile];
  const auto quest = edit_choice(e);
  open_controls(e, e.profile, controls::Config{{std::string(p.path), controls::gear_vr_choice(p, &quest)}});
}
bool store_controls(const ControlsEdit& e, controls::Config& config);
// The editor on `gear`'s Gear VR controls for one controller, else `quest`'s
// Quest controls as the Gear VR controller.
void open_gear_controls(ControlsEdit& e, int profile, const controls::Config& gear, const controls::Config& quest) {
  open_controls(e, profile, gear.contains(kProfiles[profile].path) ? gear : quest);
  gear_vr_controls(e);
}
// Writes a Gear VR editor's choices into `gear` where they are not `quest`'s as
// the Gear VR controller (those follow the Quest controls); true when that changed it.
bool store_gear_controls(const ControlsEdit& e, controls::Config& gear, const controls::Config& quest) {
  ControlsEdit derived;
  open_gear_controls(derived, e.profile, {}, quest);
  if (edit_choice(e) == edit_choice(derived)) return gear.erase(std::string(kProfiles[e.profile].path)) > 0;
  return store_controls(e, gear);
}
// The editor's choices as saved: only what differs from the defaults.
controls::Choice edit_choice(const ControlsEdit& e) {
  const auto& p = kProfiles[e.profile];
  controls::Choice c;
  for (int hand = 0; hand < 2; ++hand)
    for (int q = 0; q < kQuestCount; ++q) {
      if (q == int(Quest::menu)) continue;
      controls::Inputs row;
      for (const auto path : host_paths(p, e.host[size_t(hand)][size_t(q)])) row.emplace_back(path);
      const auto fallback = p.defaults[size_t(hand)][size_t(q)];
      if (row != (fallback.empty() ? controls::Inputs{} : controls::Inputs{std::string(fallback)}))
        c.rows[size_t(hand)][size_t(q)] = std::move(row);
    }
  switch (MenuMode(e.menu_mode)) {
    case MenuMode::automatic: break;
    case MenuMode::off: c.menu.mode = MenuMode::off; break;
    case MenuMode::button: c.menu = {MenuMode::button, choice_path(p, e.menu_input), {}, controls::kHoldMs}; break;
    case MenuMode::hold: c.menu = {MenuMode::hold, choice_path(p, e.menu_input), {}, e.menu_hold_ms}; break;
    case MenuMode::chord:
      c.menu = {MenuMode::chord, choice_path(p, e.menu_first), choice_path(p, e.menu_second), e.menu_chord_ms};
      break;
  }
  // The controller's default is left unset, so it follows needs_grip_toggle.
  if (e.grip_toggle != controls::needs_grip_toggle(p)) c.grip_toggle = e.grip_toggle;
  c.offsets = e.offsets;
  c.tuning = e.tuning;
  for (int q = 0; q < kQuestCount; ++q)
    c.toggles[size_t(q)] = e.toggles[size_t(q)] && controls::can_toggle(Quest(q)) && q != int(Quest::grip);
  return c;
}
// Writes the editor's choices into `config`; true when that changed it.
bool store_controls(const ControlsEdit& e, controls::Config& config) {
  const auto choice = edit_choice(e);
  const std::string key(kProfiles[e.profile].path);
  const auto it = config.find(key);
  if (choice == controls::Choice{}) {
    if (it == config.end()) return false;
    config.erase(it);
    return true;
  }
  if (it != config.end() && it->second == choice) return false;
  config[key] = choice;
  return true;
}
int profile_index(std::string_view path) {
  for (int i = 0; i < int(std::size(kProfiles)); ++i)
    if (kProfiles[i].path == path) return i;
  return -1;
}

// A hand-prefixed menu choice (1..2n): its hand, input and label.
struct Choice {
  int hand = 0;
  const controls::HostInput* input = nullptr;
};
Choice menu_choice(const controls::Profile& p, int index) {
  const int n = int(p.inputs.size());
  const int i = std::clamp(index, 1, 2 * n) - 1;
  return {i / n, &p.inputs[size_t(i % n)]};
}
// Inputs that work as a button: clicks, presses, touches and trackpad halves.
bool is_button(const controls::HostInput& in) {
  return !in.reserved && (in.path.ends_with("/click") || in.path.ends_with("/force") || in.path.ends_with("/touch") ||
                          in.path.find("/dpad_") != std::string_view::npos);
}
bool is_button(const Choice& c) { return is_button(*c.input) && controls::on_hand(*c.input, c.hand); }
std::string choice_label(const Choice& c) {
  // i18n: A controller input on one hand, such as "Left Thumbstick click"; {0} is the input's name.
  return c.hand ? trf("Right {0}", c.input->label) : trf("Left {0}", c.input->label);
}
// "L stick", "R B": a choice short enough for two to share the menu pill.
std::string short_label(const Choice& c) {
  std::string l(c.input->label);
  if (l == "Thumbstick click") l = "stick";
  else if (l.starts_with("Thumbstick")) l = "stick" + l.substr(10);
  else if (l.starts_with("Trackpad ")) l = "pad " + l.substr(9);
  return std::format("{} {}", c.hand ? "R" : "L", l);
}
// The menu row's short line for a held button, and for two buttons; no hold reads as a plain press.

// The game's menu as the menu row resolves it: the pill's text and the host
// inputs it uses per hand.
struct MenuInput {
  std::string label;
  std::vector<std::pair<int, std::string_view>> at;  // hand, host input
};
MenuInput resolved_menu(const ControlsEdit& e) {
  const auto& p = kProfiles[e.profile];
  switch (MenuMode(e.menu_mode)) {
    case MenuMode::automatic: {
      // The controller's menu button where the runtime leaves it to the game, and
      // both stick clicks (the Stick click rows) on every runtime.
      // i18n: The game's menu button on the Controls page; {0} is the controller's own menu input.
      MenuInput m{p.menu_path.empty() ? std::string(tr("Both stick clicks")) : trf("{0} or both stick clicks", p.menu_label), {}};
      if (!p.menu_path.empty()) m.at.emplace_back(0, p.menu_path);
      const std::array clicks{host_paths(p, e.host[0][size_t(Quest::stick_click)]),
                              host_paths(p, e.host[1][size_t(Quest::stick_click)])};
      if (!clicks[0].empty() && !clicks[1].empty())
        for (int hand = 0; hand < 2; ++hand)
          for (const auto click : clicks[size_t(hand)]) m.at.emplace_back(hand, click);
      return m;
    }
    case MenuMode::button: {
      const auto c = menu_choice(p, e.menu_input);
      return {choice_label(c), {{c.hand, c.input->path}}};
    }
    case MenuMode::hold: {
      const auto c = menu_choice(p, e.menu_input);
      return {choice_label(c), {{c.hand, c.input->path}}};
    }
    case MenuMode::chord: {
      const auto a = menu_choice(p, e.menu_first), b = menu_choice(p, e.menu_second);
      std::string label;
      if (a.input == b.input && a.hand != b.hand) {
        std::string l(a.input->label);
        for (auto& ch : l) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (l.starts_with("thumbstick")) l.erase(0, 5);  // "stick click"
        // i18n: The same input pressed on both hands opens the game's menu; {0} is the input, made plural ("stick clicks").
        label = trf("Both {0}", l + (l.ends_with('s') ? "" : "s"));
      } else {
        label = std::format("{} + {}", short_label(a), short_label(b));  // "L stick + R B"
      }
      return {label, {{a.hand, a.input->path}, {b.hand, b.input->path}}};
    }
    case MenuMode::off: return {tr("Off"), {}};
  }
  return {};
}

// Screenshots of a row with two inputs: each Stick click also on the controller's
// first free button (a Steam Frame's bumper).
void add_second_stick_click(ControlsEdit& e) {
  const auto& p = kProfiles[e.profile];
  for (int hand = 0; hand < 2; ++hand) {
    auto& row = e.host[hand][size_t(Quest::stick_click)];
    if (const int bumper = host_index(p, "/input/bumper/click")) {
      row.push_back(bumper);
      continue;
    }
    for (int i = 1; i <= int(p.inputs.size()); ++i) {
      const auto& in = p.inputs[size_t(i - 1)];
      bool taken = false;
      for (const auto& other : e.host[hand]) taken |= std::ranges::contains(other, i);
      if (!taken && !in.reserved && controls::on_hand(in, hand) && in.path.ends_with("/click") && !controls::is_axes(in.path)) {
        row.push_back(i);
        break;
      }
    }
  }
}

// Case-insensitive: every word of `query` is in the profile's name or aliases.
bool profile_matches(const controls::Profile& p, std::string_view query) {
  auto lower = [](std::string_view s) {
    std::string out(s);
    for (auto& ch : out) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return out;
  };
  const std::string hay = lower(p.name) + " " + lower(p.aliases);
  std::string q = lower(query);
  for (size_t at = 0; at < q.size();) {
    size_t end = q.find(' ', at);
    if (end == q.npos) end = q.size();
    if (end > at && hay.find(q.substr(at, end - at)) == std::string::npos) return false;
    at = end + 1;
  }
  return true;
}

// A small pill tag such as "Connected".
float tag_width(std::string_view t) { return measure(fonts().semibold, kLabel - 1, t).x + s(16); }
void draw_tag(ImDrawList* dl, ImVec2 at, float h, std::string_view t, ImU32 tone) {
  const float w = tag_width(t);
  dl->AddRectFilled(at, {at.x + w, at.y + h}, color::alpha(tone, 0.16f), h * 0.5f);
  draw_text(dl, fonts().semibold, kLabel - 1, {std::round(at.x + s(8)), text_y(fonts().semibold, kLabel - 1, at.y, h)},
            tone, t);
}

// One joined control of choices: the chosen one filled, like a selected chip.
bool segmented(const char* id, const char* const* items, int count, int* current, float width, float height = 32) {
  ImGui::PushID(id);
  const float h = s(height), pad = s(3);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + width, p.y + h}, color::surface_hi, h * 0.5f);
  const float seg = (width - 2 * pad) / float(count);
  bool changed = false;
  for (int i = 0; i < count; ++i) {
    const ImVec2 a{p.x + pad + seg * float(i), p.y + pad}, b{a.x + seg, p.y + h - pad};
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(i);
    ImGui::InvisibleButton("##seg", {seg, b.y - a.y});
    ImGui::PopID();
    const bool on = *current == i, hot = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked() && !on) *current = i, changed = true;
    if (on) dl->AddRectFilled(a, b, color::selected, (b.y - a.y) * 0.5f);
    else if (hot) dl->AddRectFilled(a, b, color::surface_top, (b.y - a.y) * 0.5f);
    // At the toolbar's height, the toolbar's text size.
    const float size = height >= 38 ? kSmall + 1 : kSmall;
    const ImVec2 ts = measure(fonts().semibold, size, items[i]);
    draw_text(dl, fonts().semibold, size, {std::round(a.x + (seg - ts.x) * 0.5f), text_y(fonts().semibold, size, a.y, b.y - a.y)},
              on ? color::on_selected : color::text2, items[i]);
  }
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({width, h});
  ImGui::PopID();
  return changed;
}

// A small caption between groups of menu rows.
void menu_section(std::string_view t) {
  gap(4);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(ImGui::GetWindowDrawList(), fonts().semibold, kLabel - 1, {p.x + s(12), p.y}, color::text3, t);
  ImGui::Dummy({0, s(18)});
}
}  // namespace

// Sharing a controller's controls: Import reads a file (Venture's, or a SteamVR
// binding file for Venture; a .json dropped on the page reads too), Export saves one.
float App::controls_file_buttons_width() const { return s(38) * 2 + s(6); }
void App::draw_controls_file_buttons(const std::string& game) {
  const ImVec2 at = ImGui::GetCursorPos();
  // i18n: Controls page icon button tooltip: read controls from a file.
  if (icon_button("controls-import", icons::folder, tr("Import controls: a Venture controls file, or a SteamVR binding file for Venture"), 38, true, true))
    choose_controls_file(false, game);
  ImGui::SetCursorPos({at.x + s(38) + s(6), at.y});
  // i18n: Controls page icon button tooltip: save these controls to a file.
  if (icon_button("controls-export", icons::save, tr("Export this controller's controls to share them"), 38, true, true))
    choose_controls_file(true, game);
}

// The controller shown: a pill that opens a searchable list of every supported
// controller, where Connected (the runtime reports it now) and Last used are tagged.
void App::draw_controller_picker(ControlsEdit& e, float width, const controls::Config& config) {
  ImGui::PushID("picker");
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 size{width, s(38)};
  ImGui::InvisibleButton("##pill", size);
  const bool hovered = ImGui::IsItemHovered(), open = ImGui::IsPopupOpen("##list");
  if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  if (ImGui::IsItemClicked()) {
    controls_search_.clear();
    ImGui::OpenPopup("##list");
  }
  if (options_.smoke_view == "controls-search") {
    static int frames = 0;
    if (frames++ == 2) {
      controls_search_ = "vive";
      ImGui::OpenPopup("##list");
    }
  }
  const float ht = anim("##picker-hov", hovered ? 1.f : 0.f, 22);
  const float ot = anim("##picker-open", open ? 1.f : 0.f, 20);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + size.x, p.y + size.y},
                    color::mix(color::surface_hi, color::surface_top, std::max(ht, ot)), size.y * 0.5f);
  if (ot > 0.01f)
    dl->AddRect(p, {p.x + size.x, p.y + size.y}, color::alpha(color::selected, 0.55f * ot), size.y * 0.5f, 0, s(1.5f));
  auto tag_of = [&](int i) -> std::pair<std::string_view, ImU32> {
    // i18n: Tags beside a controller in the controller list.
    if (i == controls_connected_) return {tr("Connected"), color::positive};
    if (i == controls_last_used_) return {tr("Last used"), color::text2};
    return {{}, 0};
  };
  // The pill names the controller only; Connected and Last used show in the list.
  dropdown_label(p, size, kProfiles[e.profile].name, color::text);
  draw_glyph(dl, open ? icons::chevron_up : icons::chevron_down, kLabel, {p.x + size.x - s(20), p.y + size.y * 0.5f},
             color::mix(color::text2, color::text, std::max(ht, ot)));

  const float list_w = std::max(width, s(320));
  ImGui::SetNextWindowPos({p.x + width - list_w, p.y + size.y + s(6)});
  ImGui::SetNextWindowSize({list_w, 0});
  if (begin_menu("##list")) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(0);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));
    search_field("search", tr("Search controllers"), &controls_search_, list_w - s(12));
    ImGui::PopStyleColor();
    gap(4);
    int shown = 0, matches = 0;
    for (const auto& profile : kProfiles) matches += profile_matches(profile, controls_search_);
    ImGui::BeginChild("##rows", {0, std::min(s(40) * float(std::max(matches, 1)), s(360))}, 0,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    smooth_scroll();
    for (int i = 0; i < int(std::size(kProfiles)); ++i) {
      if (!profile_matches(kProfiles[i], controls_search_)) continue;
      ++shown;
      ImGui::PushID(i);
      const ImVec2 row = ImGui::GetCursorScreenPos();
      const float row_w = ImGui::GetContentRegionAvail().x;
      if (menu_item(kProfiles[i].name.data()) && i != e.profile) open_controls(e, i, config);
      ImDrawList* ml = ImGui::GetWindowDrawList();
      float right = row.x + row_w - s(12);
      if (i == e.profile) {
        draw_glyph(ml, icons::check, kSmall, {right - s(6), row.y + s(19)}, color::accent_text);
        right -= s(24);
      }
      if (const auto [t, c] = tag_of(i); !t.empty()) draw_tag(ml, {right - tag_width(t), row.y + s(9)}, s(20), t, c);
      ImGui::PopID();
    }
    if (!shown) {
      gap(8);
      ImGui::Indent(s(12));
      text(fonts().regular, kSmall, color::text3, tr("No controller matches."), false);
      ImGui::Unindent(s(12));
      gap(8);
    }
    ImGui::EndChild();
    end_menu();
  }
  ImGui::PopID();
}

// The controller the runtime reported (the runtime writes <data>/controllers.json
// when a game's controller changes): Connected while that game runs, else Last used.
void App::read_controller_report() {
  const double now = wall_time();
  if (now < controls_report_check_) return;
  controls_report_check_ = now + 1.0;
  if (options_.smoke_view.starts_with("controls") || options_.smoke_view.starts_with("game-controls")) {
    // Screenshots: as if an Index were connected and Touch Plus used before.
    controls_connected_ = options_.smoke_view == "controls-touch" ? -1 : 0;
    controls_last_used_ = 2;
    return;
  }
  std::error_code ec;
  const auto file = data_ / "controllers.json";
  const auto stamp = fs::last_write_time(file, ec);
  if (!ec && stamp != controls_report_stamp_) {
    controls_report_stamp_ = stamp;
    const Json report = Json::parse(paths::read(file, 1 << 14), nullptr, false);
    const auto left = report.is_object() ? str(report, "left") : std::string();
    const int index = profile_index(left.empty() && report.is_object() ? str(report, "right") : left);
    if (index >= 0) {
      controls_reported_ = index;
      controls_reported_at_ = report.is_object() ? std::int64_t(number(report, "time")) : 0;
    }
  }
  // Connected: a game that is running now reported it.
  bool live = false;
  const auto wall = std::chrono::system_clock::now();
  for (const auto& [id, run] : running_) {
    if (!run.process.active()) continue;
    const auto started = wall - (std::chrono::steady_clock::now() - run.started);
    const auto since = std::chrono::duration_cast<std::chrono::seconds>(started.time_since_epoch()).count();
    if (controls_reported_at_ + 2 >= since) live = true;
  }
  controls_connected_ = live ? controls_reported_ : -1;
  controls_last_used_ = live ? -1 : controls_reported_;
}

void App::draw_controls() {
  read_controller_report();
  controls_gear_ = false;
  if (!controls_.initialized) {
    // The page opens on the connected controller, else the last one used, else Touch.
    int profile = controls_connected_ >= 0 ? controls_connected_ : controls_last_used_ >= 0 ? controls_last_used_ : 1;
    for (int i = 0; i < int(std::size(kProfiles)); ++i) {
      const auto v = options_.smoke_view;
      if (((v == "controls" || v == "controls-index-list") && i == 0) ||
          ((v == "controls-frame" || v.starts_with("controls-multi")) && kProfiles[i].name == "Steam Frame") ||
          (v == "controls-psvr2" && kProfiles[i].name == "PlayStation VR2 Sense") ||
          (v == "controls-vive" && kProfiles[i].name == "HTC Vive wand") ||
          (v == "controls-wmr" && kProfiles[i].name == "Windows Mixed Reality") ||
          (v == "controls-neo3" && kProfiles[i].name == "Pico Neo 3") ||
          (v == "controls-touchpro" && kProfiles[i].name == "Meta Quest Touch Pro") ||
          (v == "controls-quest2" && kProfiles[i].name == "Meta Quest Touch") ||
          (v.starts_with("controls-pico") && kProfiles[i].name == "Pico 4") ||
          (v == "controls-turned-cosmos" && kProfiles[i].name == "HTC Vive Cosmos") ||
          (v.starts_with("controls-turned-index") && kProfiles[i].name == "Valve Index") ||
          (v.starts_with("controls-turned-touch") && kProfiles[i].name == "Meta Quest Touch Plus") ||
          (v.starts_with("controls-turned-psvr2") && kProfiles[i].name == "PlayStation VR2 Sense") ||
          (v == "controls-generic" && kProfiles[i].name == "Generic controller"))
        profile = i;
    }
    open_controls(controls_, profile, settings_.controls);
    if (options_.smoke_view.starts_with("controls-multi")) add_second_stick_click(controls_);
    // The left Stick click's second list open: its Remove and Add another input.
    if (options_.smoke_view == "controls-multi-add") controls_open_line_ = std::array{0, int(Quest::stick_click), 1};
    // The left Grip's list open, with grip toggle on or off.
    if (options_.smoke_view == "controls-grip-on" || options_.smoke_view == "controls-grip-off") {
      controls_.grip_toggle = options_.smoke_view == "controls-grip-on";
      controls_open_line_ = std::array{0, int(Quest::grip), 0};
    }
    // The right A list open: Index trackpad halves among its inputs.
    if (options_.smoke_view == "controls-index-list") controls_open_line_ = std::array{1, int(Quest::primary), 0};
    // The right Stick up list open: the buttons that can push the stick.
    if (options_.smoke_view == "controls-stick-list") controls_open_line_ = std::array{1, int(Quest::stick_up), 0};
  }
  // --smoke-view controls* --smoke-import <file>.json: the page reads it, as a dropped file.
  static bool smoke_file = options_.smoke_view.starts_with("controls") && options_.smoke_import.extension() == ".json";
  if (std::exchange(smoke_file, false)) import_controls(options_.smoke_import, {});
  const float w = std::min(ImGui::GetContentRegionAvail().x, s(1180));
  const float top = ImGui::GetCursorPosY();
  page_title(tr("Controls"));
  // Below the title, one row: the Quest / Gear VR switch at the start, the file
  // buttons, controller picker and Reset at the end, all 38 high.
  const float row_y = top + s(kHeaderHeight + kTitleGap);
  const float bw = button_width(tr("Reset to defaults"));
  const float hw = std::min(w, ImGui::GetContentRegionAvail().x - s(header_right_inset()));
  const float switch_w = s(320);
  const float pw = std::clamp(hw - bw - s(10) - controls_file_buttons_width() - s(10) - switch_w - s(24), s(180), s(300));
  ImGui::SetCursorPos({ImGui::GetCursorStartPos().x + hw - pw - bw - s(20) - controls_file_buttons_width(), row_y});
  draw_controls_file_buttons({});
  ImGui::SetCursorPos({ImGui::GetCursorStartPos().x + hw - pw - bw - s(10), row_y});
  draw_controller_picker(controls_, pw, settings_.controls);
  ImGui::SetCursorPos({ImGui::GetCursorStartPos().x + hw - bw, row_y});
  if (button((std::string(tr("Reset to defaults")) + "##controls").c_str(), 0, Tone::secondary, {bw, s(38)})) {
    if (controls_gear_tab_) {
      settings_.gear_controls.erase(std::string(kProfiles[controls_.profile].path));
      gear_edit_.initialized = false;
    } else {
      reset_controls(controls_, controls_.profile);
    }
  }
  ImGui::SetCursorPos({ImGui::GetCursorStartPos().x, row_y});
  // Quest games, or Gear VR and Go games, which know the Gear VR controller.
  if (options_.smoke_view.starts_with("controls-gear")) controls_gear_tab_ = true;
  // i18n: Controls page switch: the controls of Quest games, or of Gear VR and Go games.
  const char* kinds[]{tr("Quest games"), tr("Gear VR games")};
  int kind = controls_gear_tab_ ? 1 : 0;
  if (segmented("controls-kind", kinds, 2, &kind, switch_w, 38)) controls_gear_tab_ = kind == 1;
  // The editor as far below the row as the Library's grid is below its filters.
  ImGui::SetCursorPosY(row_y + s(38 + 20));
  controls_gear_ = controls_gear_tab_;
  if (controls_gear_) {
    // The Gear VR controls follow the Quest ones until changed here.
    if (!gear_edit_.initialized || gear_edit_.profile != controls_.profile || needs_gear_vr(gear_edit_))
      open_gear_controls(gear_edit_, controls_.profile, settings_.gear_controls, settings_.controls);
    draw_controls_editor(gear_edit_, nullptr, w, nullptr);
    if (options_.smoke_view.empty() && store_gear_controls(gear_edit_, settings_.gear_controls, settings_.controls))
      action([&] { settings_.save(data_); });
    return;
  }
  draw_controls_editor(controls_, nullptr, w, nullptr);
  // Saved as they change; the next launch passes them to the runtime.
  if (options_.smoke_view.empty() && store_controls(controls_, settings_.controls)) action([&] { settings_.save(data_); });
}

bool App::gear_vr_game(const meta::Game& g) {
  if (options_.smoke_view.starts_with("game-controls-gear")) return true;
  const double now = wall_time();
  auto [it, added] = gear_vr_games_.try_emplace(g.id, 0.0, false);
  auto& [next, gear] = it->second;
  if (now < next) return gear;
  next = now + 2.0;
  std::string text;
  const auto file = app_facts_file(g.id);
  if (std::error_code ec; fs::is_regular_file(file, ec)) try {
      text = paths::read(file, 1 << 12);
    } catch (const std::exception&) {
    }
  const Json facts = Json::parse(text, nullptr, false);
  const auto controller = facts.is_object() ? str(facts, "controller") : std::string();
  // The store lists Gear VR and Go apps as ANDROID (Quest apps: ANDROID_6DOF).
  gear = controller.empty() ? g.platform == "ANDROID" || g.platform == "ANDROID_3DOF" : controller == "gear_vr";
  return gear;
}
// A game's Controls tab: the player's controls, or the game's own.
void App::draw_game_controls(const meta::Game& g, float w) {
  read_controller_report();
  if (!controls_.initialized) {
    const int profile = controls_connected_ >= 0 ? controls_connected_ : controls_last_used_ >= 0 ? controls_last_used_ : 1;
    int shown = options_.smoke_view.starts_with("game-controls") ? 0 : profile;
    if (options_.smoke_view.starts_with("game-controls-multi")) shown = profile_index("/interaction_profiles/valve/frame_controller_valve");
    if (options_.smoke_view.starts_with("game-controls-gear-touch")) shown = profile_index("/interaction_profiles/meta/touch_controller_plus");
    open_controls(controls_, shown, settings_.controls);
  }
  // A Gear VR era game shows and keeps Gear VR controls (its own over the
  // player's); any other game Quest controls.
  controls_gear_ = gear_vr_game(g);
  const bool gear = controls_gear_;
  auto& own_map = gear ? settings_.game_gear_controls : settings_.game_controls;
  auto open_own = [&](int profile) {
    static const controls::Config none;
    const auto it = own_map.find(g.id);
    const auto& own = it == own_map.end() ? none : it->second;
    if (gear) open_gear_controls(game_controls_, profile, own, settings_.controls_for(g.id));
    else open_controls(game_controls_, profile, own);
  };
  if (!game_controls_.initialized || controls_game_ != g.id || controls_game_gear_ != gear) {
    controls_game_ = g.id;
    controls_game_gear_ = gear;
    game_controls_.custom = own_map.contains(g.id);
    open_own(controls_.profile);
    if (options_.smoke_view.starts_with("game-controls-gear")) {
      // Screenshots: a Gear VR game, with its own controls or (-player) the player's.
      game_controls_.custom = !options_.smoke_view.ends_with("-player");
    } else if (options_.smoke_view.starts_with("game-controls-player")) {
      game_controls_.custom = false;
    } else if (options_.smoke_view.starts_with("game-controls")) {
      // Screenshots: this game's own choices, with two conflicts to show.
      game_controls_.custom = true;
      game_controls_.menu_mode = int(controls::MenuMode::chord);
      if (options_.smoke_view.starts_with("game-controls-multi")) {
        game_controls_.menu_mode = int(controls::MenuMode::automatic);
        add_second_stick_click(game_controls_);
      } else {
        game_controls_.host[0][int(controls::Quest::secondary)] = game_controls_.host[0][int(controls::Quest::primary)];
      }
    }
  }
  // A file read in leaves the game's own Gear VR controls to be shaped again.
  if (gear && game_controls_.custom && needs_gear_vr(game_controls_)) open_own(game_controls_.profile);
  // Without its own, the tab edits a copy of the player's controls.
  if (!game_controls_.custom) {
    if (gear) open_gear_controls(player_view_, controls_.profile, settings_.gear_controls, settings_.controls);
    else player_view_ = controls_;
    player_view_.custom = false;
  }
  ControlsEdit& shown = game_controls_.custom ? game_controls_ : player_view_;
  const ControlsEdit before = shown;
  const bool was_custom = game_controls_.custom;
  draw_controls_editor(shown, &controls_, w, &g);
  // --smoke-view game-controls-player-edit (with VENTURE_DATA_DIR): a change to
  // the player's controls here, as a dropdown makes it, saved as the game's own.
  const bool smoke_edit = options_.smoke_view.starts_with("game-controls-player-edit");
  if (smoke_edit && !game_controls_.custom) {
    auto& trigger = shown.host[1][int(controls::Quest::trigger)];
    trigger = shown.host[1][int(controls::Quest::grip)];
  }
  if (!options_.smoke_view.empty() && !smoke_edit) return;
  bool changed = false;
  auto adopt_player = [&] { own_map[g.id] = gear ? settings_.gear_controls : settings_.controls; };
  if (game_controls_.custom && !was_custom) {
    // Turned on: the game's own controls start as a copy of the player's.
    adopt_player();
    open_own(controls_.profile);
    changed = true;
  } else if (!game_controls_.custom && was_custom) {
    changed = own_map.erase(g.id) > 0;
  } else if (!was_custom && shown.profile == before.profile && edit_choice(shown) != edit_choice(before)) {
    // A change to the player's controls here gives the game its own: the player's, with the change.
    adopt_player();
    game_controls_ = shown;
    game_controls_.custom = true;
    changed = true;
  } else if (was_custom && game_controls_.profile != before.profile) {
    open_own(game_controls_.profile);  // the picker showed another controller
  }
  if (game_controls_.custom) changed |= store_controls(game_controls_, own_map[g.id]);
  if (changed) action([&] { settings_.save(data_); });
}

// A controls file read into the Controls page (`game` empty) or a game's own
// controls, whose controllers it sets replace the ones there.
void App::import_controls(const fs::path& file, const std::string& game) {
  const auto source = import::open_document(file);
  std::ifstream in;
  if (source) in.open(*source, std::ios::binary);
  std::string text((1u << 20) + 1, '\0');
  if (in) in.read(text.data(), text.size());
  if (!in.eof() || in.bad() || in.gcount() == 0) {
    // i18n: notice after a controls file could not be read.
    error(std::format("{} {}", tr("Could not read controls file"), paths::utf8(file.filename())));
    return;
  }
  const bool for_game = !game.empty();
  if (for_game && controls_game_ != game) return;  // the tab has moved on
  // Gear VR controls: a Gear VR game's tab, or the Controls page's Gear VR games.
  const bool gear = for_game ? controls_game_gear_ : controls_gear_tab_;
  ControlsEdit& edit = for_game ? game_controls_ : gear ? gear_edit_ : controls_;
  text.resize(in.gcount());
  const auto imported = controls::import_file(text, kProfiles[edit.profile].path);
  if (!imported.error.empty()) {
    // i18n: notice; {} is why ("not a controls file").
    error(std::format("{}: {}", tr("Controls not imported"), imported.error));
    return;
  }
  auto& own_map = gear ? settings_.game_gear_controls : settings_.game_controls;
  if (for_game && !game_controls_.custom) {
    // A file read into a game's tab gives the game its own controls, from the player's.
    game_controls_.custom = true;
    own_map[game] = gear ? settings_.gear_controls : settings_.controls;
  }
  auto& config = for_game ? own_map[game] : gear ? settings_.gear_controls : settings_.controls;
  for (const auto& [profile, choice] : imported.config) {
    if (choice == controls::Choice{}) config.erase(profile);
    else config[profile] = choice;
  }
  const auto& first = imported.config.begin()->first;
  open_controls(edit, std::max(0, profile_index(first)), config);
  if (options_.smoke_view.empty()) action([&] { settings_.save(data_); });
  const auto name = kProfiles[edit.profile].name;
  if (imported.steamvr)
    // i18n: notice after a SteamVR binding file was read; {0} controller, {1} bindings taken, {2} left out.
    notice_ = imported.skipped ? trf("Imported SteamVR bindings for {0}: {1} used, {2} Venture can't use", name,
                                     imported.mapped, imported.skipped)
                               : trf("Imported SteamVR bindings for {0}: {1} used", name, imported.mapped);
  else
    // i18n: notice after a Venture controls file was read; {0} controller.
    notice_ = trf("Imported controls for {0}", name);
}
void App::export_controls(const fs::path& chosen, const std::string& game) {
  const bool in_game = !game.empty() && controls_game_ == game;
  const ControlsEdit& edit = in_game ? (game_controls_.custom ? game_controls_ : player_view_)
                             : controls_gear_tab_ ? gear_edit_
                                                  : controls_;
  const auto& p = kProfiles[edit.profile];
#ifdef __ANDROID__
  if (const auto uri = paths::utf8(chosen); uri.starts_with("content://")) {
    if (write_controls_document(uri, controls::export_file(p.path, edit_choice(edit))))
      notice_ = trf("Saved {0} controls", p.name);
    else error(tr("Could not save controls file"));
    return;
  }
#endif
  fs::path file = chosen;
  if (file.extension().empty()) file += ".json";
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << controls::export_file(p.path, edit_choice(edit));
  out.close();
  if (!out) {
    error(std::format("{} {}", tr("Could not save controls file"), paths::utf8(file.filename())));
    return;
  }
  // i18n: notice after controls were saved to a file; {0} controller, {1} file name.
  notice_ = trf("Saved {0} controls to {1}", p.name, paths::utf8(file.filename()));
}

// The picture of profile `p` for one hand: the user's installed render model,
// else the WebXR model of that controller (downloaded when first shown), else the
// unbranded generic controller, never another controller's picture. nullptr
// while the one it shows is still being drawn (or downloaded).
const art::Image* App::controller_image(const controls::Profile& p, int hand) {
  const char* side = hand ? "right" : "left";
  const art::Store store{data_ / "components/controllers", data_ / "cache/controllers"};
  const auto woken = [this] { wake(); };
  bool pending = false;
  if (const art::Image* image = art::installed_controller(p.render_model, p.art, side, store, woken, &pending))
    return image;
  if (pending) return nullptr;
  if (!p.art.empty())
    if (const art::Image* image = art::controller(p.art, side, store, woken, &pending); image || pending) return image;
  return art::controller("generic", side, store, woken);
}

void App::draw_controls_editor(ControlsEdit& e, const ControlsEdit* base, float w, const meta::Game* game) {
  const auto& p = kProfiles[e.profile];
  controls_drawn_frame_ = ImGui::GetFrameCount();
  controls_drawn_game_ = game ? game->id : std::string();
  const int n_inputs = int(p.inputs.size());
  // A game without its own controls shows the player's, which it takes as its own once changed.
  (void)base;
  const bool locked = false;
  const int hover = std::exchange(controls_hover_, -1);  // the row under the pointer last frame
  const int active = std::exchange(controls_active_, -1);  // the row being changed last frame
  // Turned models stand back up when the page opens again or shows another controller.
  const int frame = ImGui::GetFrameCount();
  if (controller_turns_frame_ < frame - 1 || controller_turns_profile_ != e.profile) controller_turns_.clear();
  controller_turns_frame_ = frame;
  controller_turns_profile_ = e.profile;
  // A row being changed or pointed at lights its callouts; the others step back.
  const int lit_row = active >= 0 ? active : hover;
  const bool panel_open = std::exchange(controls_menu_panel_, false);  // the menu popover, last frame
  const auto menu = resolved_menu(e);
  const auto mode = MenuMode(e.menu_mode);
  const bool gear = controls_gear_;
  auto quest_label = [gear](int hand, int q) {
    // A Gear VR era game's rows: the Gear VR controller's inputs.
    if (gear) switch (Quest(q)) {
        // i18n: Controls page row for a Gear VR game: the Gear VR controller's trigger.
        case Quest::trigger: return std::string_view{tr("Trigger")};
        // i18n: Controls page row for a Gear VR game: the Gear VR controller's touchpad (where the thumb rests).
        case Quest::stick: return std::string_view{tr("Touchpad")};
        // i18n: Controls page row for a Gear VR game: pressing the Gear VR controller's touchpad, these games' Select.
        case Quest::primary: return std::string_view{tr("Touchpad click")};
        // i18n: Controls page row for a Gear VR game: the Gear VR controller's Back button.
        case Quest::secondary: return std::string_view{tr("Back")};
        // i18n: Controls page row for a Gear VR game: buttons that put the thumb on the Gear VR touchpad.
        case Quest::stick_touch: return std::string_view{tr("Touchpad touch")};
        // i18n: Controls page row for a Gear VR game: buttons that touch the top of the Gear VR touchpad while held.
        case Quest::stick_up: return std::string_view{tr("Touchpad up")};
        // i18n: Controls page row for a Gear VR game: buttons that touch the bottom of the Gear VR touchpad while held.
        case Quest::stick_down: return std::string_view{tr("Touchpad down")};
        // i18n: Controls page row for a Gear VR game: buttons that touch the left of the Gear VR touchpad while held.
        case Quest::stick_left: return std::string_view{tr("Touchpad left")};
        // i18n: Controls page row for a Gear VR game: buttons that touch the right of the Gear VR touchpad while held.
        case Quest::stick_right: return std::string_view{tr("Touchpad right")};
        default: return std::string_view{};
      }
    // i18n: Controls page row: the game's menu button.
    if (q == int(Quest::menu)) return std::string_view{tr("Menu")};
    // The extra rows, after the Touch inputs: left and right labels.
    static const std::array<const char*, 2> kExtraRows[]{
        // i18n: Controls page row: buttons that touch the game's thumbstick, as a thumb resting on it would.
        {mark("Stick touch"), mark("Stick touch")},
        // i18n: Controls page row: buttons that push the game's thumbstick all the way up (forward) while held.
        {mark("Stick up"), mark("Stick up")},
        // i18n: Controls page row: buttons that push the game's thumbstick all the way down (back) while held.
        {mark("Stick down"), mark("Stick down")},
        // i18n: Controls page row: buttons that push the game's thumbstick all the way left while held.
        {mark("Stick left"), mark("Stick left")},
        // i18n: Controls page row: buttons that push the game's thumbstick all the way right while held.
        {mark("Stick right"), mark("Stick right")},
        // i18n: Controls page rows: buttons that touch the game's X (left) or A (right) button, as a resting thumb would.
        {mark("X touch"), mark("A touch")},
        // i18n: Controls page rows: buttons that touch the game's Y (left) or B (right) button, as a resting thumb would.
        {mark("Y touch"), mark("B touch")},
        // i18n: Controls page row: buttons that touch the game's trigger, as a resting finger would.
        {mark("Trigger touch"), mark("Trigger touch")},
        // i18n: Controls page row (Touch Pro and Touch Plus sensor): the thumb is near the controller's face.
        {mark("Thumb proximity"), mark("Thumb proximity")},
        // i18n: Controls page row (Touch Pro and Touch Plus sensor): the index finger is near the trigger.
        {mark("Trigger proximity"), mark("Trigger proximity")},
        // i18n: Controls page row (Touch Pro and Touch Plus sensor): how far the index finger curls around the trigger.
        {mark("Trigger curl"), mark("Trigger curl")},
        // i18n: Controls page row (Touch Pro and Touch Plus sensor): where the finger slides along the trigger.
        {mark("Trigger slide"), mark("Trigger slide")},
        // i18n: Controls page row (Touch Plus sensor): how hard the trigger is pressed past its end.
        {mark("Trigger force"), mark("Trigger force")},
        // i18n: Controls page row (Touch Pro sensor): how hard the thumb presses the thumb rest.
        {mark("Thumbrest force"), mark("Thumbrest force")},
        // i18n: Controls page row (Touch Pro sensor): how hard the stylus tip on the controller's base is pressed.
        {mark("Stylus force"), mark("Stylus force")},
        // i18n: Buttons on this controller push the opposite controller's stick.
        {mark("Right stick up"), mark("Left stick up")},
        {mark("Right stick down"), mark("Left stick down")},
        {mark("Right stick left"), mark("Left stick left")},
        {mark("Right stick right"), mark("Left stick right")}};
    static_assert(std::size(kExtraRows) == kQuestCount - int(Quest::stick_touch));
    if (controls::is_extra(Quest(q))) return std::string_view{translate(kExtraRows[q - int(Quest::stick_touch)][size_t(hand)])};
    return hand ? controls::kQuestInputs[q].right : controls::kQuestInputs[q].left;
  };
  // Stick touch and the directions are extras: a row shows while it has a button
  // or after "Add input" added it; the others always show (menu on the left only).
  auto is_extra = [](int q) { return controls::is_extra(Quest(q)); };
  auto row_shown = [&](int hand, int q) {
    if (gear && !controls::gear_vr_row(Quest(q))) return false;
    if (q == int(Quest::menu)) return hand == 0;
    if (quest_label(hand, q).empty()) return false;
    return !is_extra(q) || !e.host[hand][q].empty() || controls_extra_added_[size_t(hand)][size_t(q)];
  };
  auto can_add_extra = [&](int hand) {
    if (locked) return false;
    for (int q = int(Quest::stick_touch); q < kQuestCount; ++q)
      if (!row_shown(hand, q) && (!gear || controls::gear_vr_row(Quest(q)))) return true;
    return false;
  };
  // Rows that reach the same host input on one hand conflict. A held menu and a
  // two-button menu share on purpose: a press of one button still reaches the
  // game, only the hold or the pair opens the menu.
  auto reaches = [&](int hand, int q, std::string_view path) {
    if (path.empty()) return false;
    if (q != int(Quest::menu)) return std::ranges::contains(host_paths(p, e.host[hand][q]), path);
    return std::ranges::any_of(menu.at, [&](const auto& m) { return m.first == hand && m.second == path; });
  };
  std::array<std::array<int, kQuestCount>, 2> twin{};  // the other Quest row + 1
  for (int hand = 0; hand < 2; ++hand)
    for (int a = 0; a < kQuestCount; ++a)
      for (int b = 0; b < kQuestCount; ++b) {
        if (a == b || twin[hand][a]) continue;
        const bool menu_combo = mode == MenuMode::hold || menu.at.size() > 1;
        if (menu_combo && (a == int(Quest::menu) || b == int(Quest::menu))) continue;
        std::vector<std::string_view> paths;
        if (a == int(Quest::menu)) {
          for (const auto& [h, path] : menu.at)
            if (h == hand) paths.push_back(path);
        } else {
          paths = host_paths(p, e.host[hand][a]);
        }
        for (auto path : paths)
          if (reaches(hand, b, path)) twin[hand][a] = b + 1;
      }

  // Geometry: rows | picture | picture | rows, or one controller per card when
  // the window is too narrow for both.
  const float pad = s(22);
  const float inner = w - 2 * pad;
  // The label column also holds the hover + (and an extra input's x) beside the dropdown.
  // It widens, up to a limit, for a longer translated label, so the label keeps
  // its words beside the +.
  const float lw = [&] {
    float widest = 0;
    for (int hand = 0; hand < 2; ++hand)
      for (int q = 0; q < kQuestCount; ++q) widest = std::max(widest, measure(fonts().semibold, kBody, quest_label(hand, q)).x);
    return std::clamp(widest + s(6) + s(26) + s(4), s(100), s(130));
  }();
  const float row_h = s(50), head_h = s(28), mid = s(4), gutter = s(30), mark_w = s(14);
  const float half_wide = (inner - mid) * 0.5f;
  const float dw = std::clamp(half_wide * 0.32f, s(146), s(190));
  const float rows_w = lw + dw + mark_w + s(8);
  const bool stacked = half_wide - rows_w - gutter < s(150);
  const float half = stacked ? inner : half_wide;
  // A row with several host inputs stacks one dropdown per input; both sides as
  // tall as the longer list.
  const float line_h = s(44);
  auto row_lines = [&](int hand, int q) { return q == int(Quest::menu) ? 1 : std::max<int>(1, int(e.host[hand][q].size())); };
  // Under the lists, on one line for both hands, the quiet "Add input" while an
  // extra row is left to add.
  const float add_h = s(50);
  float list_h = 0;
  bool any_add = false;
  for (int hand = 0; hand < 2; ++hand) {
    float h = 0;
    for (int q = 0; q < kQuestCount; ++q)
      if (row_shown(hand, q)) h += row_h + line_h * float(row_lines(hand, q) - 1);
    list_h = std::max(list_h, h);
    any_add = any_add || can_add_extra(hand);
  }
  const float rows_h = head_h + list_h + (any_add ? add_h : 0.f);
  const std::array<const art::Image*, 2> images{controller_image(p, 0), controller_image(p, 1)};
  // One scale for the pair, so the two controllers read as a matched pair.
  const float pic_room = std::min(half - rows_w - gutter, s(460));
  float pic_scale = 1e9f;
  for (const auto* image : images)
    if (image)
      pic_scale = std::min({pic_scale, (rows_h - head_h * 0.5f) / float(image->height), pic_room / float(image->width)});

  // The per-game line: own controls, the controller shown, and reset.
  auto toolbar = [&] {
    if (!game) return;
    const ImVec2 row = ImGui::GetCursorPos();
    ImGui::SetCursorPos({row.x, row.y + (s(38) - s(24)) * 0.5f});
    toggle("game-controls-custom", &game_controls_.custom);
    const ImVec2 t0 = ImGui::GetItemRectMin(), t1 = ImGui::GetItemRectMax();
    draw_text(ImGui::GetWindowDrawList(), fonts().regular, kBody,
              {t1.x + s(12), text_y(fonts().regular, kBody, t0.y, t1.y - t0.y)}, color::text,
              tr("Custom controls for this game"));
    const float bw = button_width(tr("Reset to my defaults"));
    const float right = row.x + inner;
    // The picker and reset share the line when they fit beside the toggle, else take the next.
    const float label_end = t1.x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + s(12) +
                            measure(fonts().regular, kBody, tr("Custom controls for this game")).x + s(24);
    const float fw = controls_file_buttons_width() + s(10);
    const bool wrap = right - bw - s(10) - fw - s(220) < label_end;
    const float line = wrap ? row.y + s(38) + s(12) : row.y;
    const float pw = std::clamp(right - bw - s(10) - fw - (wrap ? row.x : label_end), s(180), s(300));
    ImGui::SetCursorPos({right - pw - bw - s(10) - fw, line});
    draw_controls_file_buttons(game->id);
    ImGui::SetCursorPos({right - pw - bw - s(10), line});
    auto& own_map = controls_gear_ ? settings_.game_gear_controls : settings_.game_controls;
    draw_controller_picker(game_controls_.custom ? game_controls_ : controls_, pw,
                           game_controls_.custom && game ? own_map[game->id] : settings_.controls);
    ImGui::SetCursorPos({right - bw, line});
    if (button(tr("Reset to my defaults"), 0, Tone::secondary, {bw, s(38)}, game_controls_.custom) && game) {
      // The game's own controls become the player's again (all controllers).
      if (controls_gear_) {
        own_map[game->id] = settings_.gear_controls;
        open_gear_controls(game_controls_, game_controls_.profile, settings_.gear_controls, settings_.controls_for(game->id));
      } else {
        own_map[game->id] = settings_.controls;
        open_controls(game_controls_, game_controls_.profile, settings_.controls);
      }
      if (options_.smoke_view.empty()) action([&] { settings_.save(data_); });
    }
    ImGui::SetCursorPos({row.x, line + s(38)});
    gap(14);
    divider();
    gap(18);
  };

  // Notes under each controller: a warning (a real conflict) or information.
  struct Note {
    std::string text;
    bool warning = true;
  };
  std::array<std::vector<Note>, 2> notes;
  // One controller: its caption, picture, rows and callouts. Returns its height.
  auto draw_hand = [&](int hand, ImVec2 at) {
    ImGui::PushID(hand);
    // i18n: Controls page note for a Gear VR game, which knew one controller.
    if (gear && hand == 0) notes[0].push_back({tr("Gear VR games see one controller, the last one you pressed."), false});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const art::Image* image = images[hand];
    // The input component a host path names ("/input/b/click" -> "b").
    auto component = [](std::string_view path) {
      auto key = path.substr(7);
      return key.substr(0, key.find('/'));
    };
    // Trackpad halves point at that half of the trackpad.
    auto half_dy = [&](std::string_view path) {
      return (path.ends_with("/dpad_up") ? -0.03f : path.ends_with("/dpad_down") ? 0.03f : 0.f) * float(image->height);
    };
    // Where the unturned picture shows an input (rows keep this order while it turns).
    auto spot_of = [&](std::string_view path) -> std::optional<ImVec2> {
      if (!image || !path.starts_with("/input/")) return std::nullopt;
      const auto key = component(path);
      for (const auto& sp : image->spots)
        if (key == sp.input) return ImVec2{sp.x, sp.y + half_dy(path)};
      return std::nullopt;
    };
    struct Row {
      int q;
      std::vector<std::string_view> paths;  // the menu can take two buttons
      std::optional<ImVec2> spot;
    };
    std::vector<Row> rows;
    for (int q = 0; q < kQuestCount; ++q) {
      if (!row_shown(hand, q)) continue;
      std::vector<std::string_view> paths;
      if (q == int(Quest::menu)) {
        for (const auto& [h, mp] : menu.at)
          if (h == hand) paths.push_back(mp);
      } else {
        paths = host_paths(p, e.host[hand][q]);
      }
      std::optional<ImVec2> spot;
      for (auto path : paths)
        if (auto sp = spot_of(path); sp && (!spot || sp->y < spot->y)) spot = sp;
      rows.push_back({q, std::move(paths), spot});
    }
    // Top to bottom as their inputs sit on the picture, so no callouts cross;
    // rows without a spot follow. The extra rows stay after them in their own
    // fixed order (touch, up, down, left, right), whatever they are given.
    const auto extras = std::ranges::find_if(rows, [&](const Row& r) { return is_extra(r.q); });
    std::stable_sort(rows.begin(), extras, [](const Row& a, const Row& b) {
      return (a.spot ? a.spot->y : 1e9f) < (b.spot ? b.spot->y : 1e9f);
    });

    const float x0 = at.x + (stacked ? 0 : hand * (half + mid));
    const float rows_x = hand ? x0 + half - rows_w : x0;
    const float k = image ? pic_scale : 0;
    const float pic_w = image ? float(image->width) * k : 0, pic_h = image ? float(image->height) * k : 0;
    // The pictures meet in the middle; both hands share one center line.
    const float room_x = hand ? x0 : x0 + rows_w + gutter;
    const float pic_x = hand ? room_x + std::max(0.f, (pic_room - pic_w)) * (stacked ? 0.5f : 0.2f)
                             : room_x + pic_room - pic_w - std::max(0.f, (pic_room - pic_w)) * (stacked ? 0.5f : 0.2f);
    const float pic_y = at.y + head_h + (rows_h - head_h - pic_h) * 0.5f;
    // The player turns a controller by dragging it; a double click stands it back
    // up. The turn lasts while the page shows this controller, per hand.
    const bool can_turn = image && art::turnable(*image);
    const ImVec2 room0{room_x, at.y + head_h}, room1{room_x + pic_room, at.y + rows_h};
    art::Turn turn;
    std::shared_ptr<const art::Shot> shot;
    if (can_turn) {
      art::prepare_turn(*image, [this] { wake(); });
      ImGui::SetCursorScreenPos(room0);
      ImGui::SetNextItemAllowOverlap();
      ImGui::InvisibleButton("##turn", {room1.x - room0.x, room1.y - room0.y});
      auto& stored = controller_turns_[image];
      if (ImGui::IsItemActive()) claim_touch();  // a finger turns it, never scrolls the page
      const bool dragging = ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.f);
      if (dragging) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        if (d.x != 0 || d.y != 0) stored.drag(d.x / s(1) * 0.5f, d.y / s(1) * 0.5f);
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
      } else if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) stored = {};
      // Screenshots: the left one turned toward the page, or ("-back") around to its far side.
      if (options_.smoke_view.starts_with("controls-turned") && hand == 0 && stored.identity())
        stored.drag(options_.smoke_view.ends_with("-back") ? 160.f : -70.f, 15.f);
      turn = stored;
      // The quick drawing while dragging, the smooth one when it rests; unturned,
      // the picture itself shows and the drawing only tells which inputs it hides.
      shot = art::turned(*image, turn, turn.identity() ? 0.5f : k, !dragging && !turn.identity(), [this] { wake(); });
    }
    const bool show_shot = shot && !turn.identity() && shot->width > 0;
    // Where an input is now, and whether the model hides it.
    // The drawing the page shows (a turned one, even a step behind the drag) or,
    // unturned, one of the still's own view: its depth decides what hides what.
    const bool shot_matches = shot && (show_shot || shot->turn == turn);
    struct Live {
      ImVec2 at;
      bool hidden = false;
      const art::Anchor* anchor = nullptr;  // with shot_matches: for covered_spans
    };
    auto live_of = [&](std::string_view path) -> std::optional<Live> {
      if (!image || !path.starts_with("/input/")) return std::nullopt;
      const auto key = component(path);
      const art::Anchor* anchor = nullptr;
      if (shot)
        for (const auto& a : shot->anchors)
          if (a.input == key) anchor = &a;
      const bool hidden = anchor && anchor->hidden && shot_matches;
      const art::Anchor* depth = shot_matches ? anchor : nullptr;
      if (show_shot) {
        if (!anchor) return std::nullopt;
        return Live{{anchor->x, anchor->y + half_dy(path)}, hidden, depth};
      }
      if (auto sp = spot_of(path)) return Live{*sp, hidden, depth};
      return std::nullopt;
    };
    if (image) {
      // A soft light behind the picture keeps black controllers apart from the card.
      const ImVec2 c{pic_x + pic_w * 0.5f, pic_y + pic_h * 0.5f};
      for (int ring = 16; ring >= 1; --ring)
        dl->AddCircleFilled(c, std::max(pic_w, pic_h) * 0.034f * float(ring), color::alpha(IM_COL32_WHITE, 0.0045f), 0);
    }
    if (SDL_Texture* texture = show_shot ? turned_texture(image, shot) : nullptr) {
      // A turned model may reach past the picture: it stays on its side of the card.
      const float out = stacked ? 0 : gutter * 0.5f;  // toward its rows, never the other controller
      dl->PushClipRect({room0.x - (hand ? 0 : out), room0.y - head_h}, {room1.x + (hand ? out : 0), room1.y}, true);
      draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(texture)), {pic_x + shot->x0 * k, pic_y + shot->y0 * k},
                 {pic_x + shot->x1 * k, pic_y + shot->y1 * k});
      dl->PopClipRect();
    } else if (SDL_Texture* still = controller_texture(image, int(std::lround(pic_w)), int(std::lround(pic_h)))) {
      // On whole pixels, so the scaled picture maps 1:1 to the screen.
      const ImVec2 p0{std::round(pic_x), std::round(pic_y)};
      draw_image(dl, ImTextureID(reinterpret_cast<uintptr_t>(still)), p0,
                 {p0.x + std::round(pic_w), p0.y + std::round(pic_h)});
    }
    draw_text(dl, fonts().semibold, kHeading,
              {std::round(hand ? rows_x + rows_w - measure(fonts().semibold, kHeading, tr("Right")).x : rows_x),
               text_y(fonts().semibold, kHeading, at.y, s(24))},
              // i18n: Headings over each hand's controls.
              color::text, hand ? tr("Right") : tr("Left"));

    // While the menu is being changed or pointed at, ring the buttons it uses
    // (on the right controller too, where its row has no callout).
    if (panel_open || lit_row == int(Quest::menu))
      for (const auto& [h, path] : menu.at)
        if (h == hand)
          if (auto live = live_of(path)) {
            const ImVec2 c{pic_x + live->at.x * k, pic_y + live->at.y * k};
            dl->AddCircleFilled(c, s(13), color::alpha(color::positive, live->hidden ? 0.12f : 0.25f), 0);
            dl->AddCircle(c, s(13), color::alpha(color::positive, live->hidden ? 0.5f : 1.f), 0, s(2.5f));
          }
    // Row columns, mirrored on the right: [label][input][mark] | [mark][input][label].
    const float label_x = hand ? rows_x + rows_w - lw : rows_x;
    const float drop_x = hand ? rows_x + mark_w + s(8) : rows_x + lw;
    const float mark_x = hand ? rows_x + mark_w * 0.5f : rows_x + rows_w - mark_w * 0.5f;
    const float edge = hand ? pic_x + pic_w + s(6) : pic_x - s(6);  // where callouts leave the picture
    const float dw_in = dw - s(8);
    float ry = at.y + head_h;
    for (size_t i = 0; i < rows.size(); ++i) {
      const int q = rows[i].q;
      ImGui::PushID(q);
      if (i) ry += row_h + line_h * float(row_lines(hand, rows[i - 1].q) - 1);
      const int lines = row_lines(hand, q);
      const float cy = ry + row_h * 0.5f;  // the first line; each further input one line_h lower
      if (i) hline(dl, rows_x, rows_x + rows_w, ry, color::alpha(color::stroke, 0.6f));
      ImGui::SetCursorScreenPos({rows_x, ry});
      ImGui::SetNextItemAllowOverlap();
      ImGui::InvisibleButton("##row", {rows_w, row_h + line_h * float(lines - 1)});
      // The row's dropdown sits on top of it: pointing at the dropdown lights the row too.
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem)) controls_hover_ = hand * kQuestCount + q;
      const bool lit_row_self = lit_row == hand * kQuestCount + q;
      const bool lit = lit_row_self;
      const bool dim = lit_row >= 0 && !lit;
      const ImU32 lit_tone = color::accent;
      const bool is_menu = q == int(Quest::menu);
      const bool lost = !is_menu && e.host[hand][q].empty();
      // A missing thumbrest only changes a hand pose, and the stick's button rows
      // are extras; neither is worth a warning.
      const bool quiet = lost && !twin[hand][q] && (q == int(Quest::thumbrest) || is_extra(q));
      const bool warn = twin[hand][q] || (lost && !quiet);
      const ImU32 tone = warn ? color::warning : is_menu ? color::positive : color::accent_text;
      // The callout: across from the input at its height to the picture's edge,
      // then to the row. Rows follow their spots' order, so lines never cross.
      // A changing row glows. Where the model stands in front of an input (by the
      // drawing's depth, live while it turns), its line goes on as faint dashes
      // from the silhouette in; an input the model hides gets an open dot.
      for (size_t pi = 0; pi < rows[i].paths.size(); ++pi) {
        const auto path = rows[i].paths[pi];
        // Each input's line ends at its own dropdown; the menu's all at its pill.
        const float cy = is_menu ? ry + row_h * 0.5f : ry + row_h * 0.5f + line_h * float(pi);
        const auto live = live_of(path);
        if (!live) continue;
        // Only the changing row's own lines glow. Another row's line to a button
        // the menu also uses stays as it is: it shows that row's binding, not the
        // menu's; the menu's buttons get their ring instead.
        const bool glow = lit_row_self;
        const bool faint = lit_row >= 0 && !glow;
        const ImVec2 a{pic_x + live->at.x * k, pic_y + live->at.y * k};
        const float rest = faint ? 0.28f : 0.6f;
        const ImU32 line = glow ? lit_tone : color::alpha(color::text2, live->hidden ? rest * 0.6f : rest);
        const float t = glow ? s(2.4f) : std::max(1.f, s(1.2f));
        const float end_x = mark_x + (hand ? -s(5) : s(5));
        const float bend = hand ? std::max(edge, a.x) : std::min(edge, a.x);
        const float foot = end_x + (hand ? -s(10) : s(10));
        const ImVec2 pts[4] = {a, {bend, a.y}, {foot, cy}, {end_x, cy}};
        const ImU32 behind = glow ? color::alpha(lit_tone, 0.45f) : color::alpha(color::text2, rest * 0.45f);
        auto lerp = [](ImVec2 p, ImVec2 q, float u) { return ImVec2{p.x + (q.x - p.x) * u, p.y + (q.y - p.y) * u}; };
        auto dashed = [&](ImVec2 from, ImVec2 to) {
          const float len = std::hypot(to.x - from.x, to.y - from.y), dash = s(3), space = s(4);
          for (float d0 = 0; d0 < len; d0 += dash + space)
            dl->AddLine(lerp(from, to, d0 / len), lerp(from, to, std::min(len, d0 + dash) / len), behind, t);
        };
        for (int seg = 0; seg < 3; ++seg) {
          const ImVec2 from = pts[seg], to = pts[seg + 1];
          // The spans the model covers, from the drawing's depth; without a drawing
          // of this view, a hidden input's line is covered as far as the picture.
          std::vector<std::pair<float, float>> covered;
          if (live->anchor)
            covered = art::covered_spans(*shot, *live->anchor, (from.x - pic_x) / k, (from.y - pic_y) / k,
                                         (to.x - pic_x) / k, (to.y - pic_y) / k);
          else if (live->hidden && seg < 2)
            covered = {{0.f, 1.f}};
          float u = 0;
          for (auto [c0, c1] : covered) {
            if (c0 > u) {
              if (glow) dl->AddLine(lerp(from, to, u), lerp(from, to, c0), color::alpha(lit_tone, 0.22f), t * 3.2f);
              dl->AddLine(lerp(from, to, u), lerp(from, to, c0), line, t);
            }
            dashed(lerp(from, to, c0), lerp(from, to, c1));
            u = c1;
          }
          if (u < 1) {
            if (glow) dl->AddLine(lerp(from, to, u), to, color::alpha(lit_tone, 0.22f), t * 3.2f);
            dl->AddLine(lerp(from, to, u), to, line, t);
          }
        }
        if (glow) dl->AddCircleFilled(a, s(10), color::alpha(lit_tone, live->hidden ? 0.14f : 0.28f), 0);
        dl->AddCircleFilled(a, s(5.5f), color::alpha(color::bg, live->hidden ? 0.6f : 0.9f), 0);
        if (live->hidden)
          dl->AddCircle(a, s(3.5f), glow ? lit_tone : color::alpha(IM_COL32_WHITE, faint ? 0.4f : 0.7f), 0, s(1.4f));
        else
          dl->AddCircleFilled(a, glow ? s(4.5f) : s(3.5f), glow ? lit_tone : color::alpha(IM_COL32_WHITE, faint ? 0.55f : 1.f), 0);
      }
      for (int line = 0; line < lines; ++line) {
        const float my = cy + line_h * float(line);
        if (lit) dl->AddCircleFilled({mark_x, my}, s(9), color::alpha(lit_tone, 0.25f), 0);
        dl->AddCircleFilled({mark_x, my}, s(5), lit ? lit_tone : warn || is_menu ? tone : color::alpha(color::text2, dim ? 0.45f : 0.8f), 0);
      }

      // The Quest input, and under it a warning only; the pill says the rest.
      std::string sub = is_menu         ? std::string()
                        // i18n: Under a Controls row whose button another row uses too; {0} is that row.
                        : twin[hand][q] ? trf("Shared with {0}", quest_label(hand, twin[hand][q] - 1))
                        : lost && !quiet ? std::string(tr("No button for it here"))
                                         : std::string();
      // A one-line row that can take another input keeps the + spot beside its
      // dropdown free (shown on hover): a long label is ellipsized short of it.
      // An extra row's first line keeps that spot for its remove x instead.
      bool can_add = is_extra(q) && !locked;
      if (!is_menu && !is_extra(q) && !locked && lines == 1)
        for (int i = 1; i <= n_inputs && !can_add; ++i) {
          const auto& in = p.inputs[size_t(i - 1)];
          can_add = !in.reserved && controls::on_hand(in, hand) && controls::is_axes(in.path) == (q == int(Quest::stick)) &&
                    !std::ranges::contains(e.host[hand][q], i);
        }
      const float label_room = lw - (can_add ? s(6) + s(26) + s(4) : 0.f);
      auto place = [&](ImFont* font, float size, std::string_view full, float y, ImU32 col) {
        const auto t = ellipsize(font, size, full, label_room);
        const float x = hand ? label_x + lw - measure(font, size, t).x : label_x;
        draw_text(dl, font, size, {std::round(x), y}, col, t);
      };
      const auto label = quest_label(hand, q);
      place(fonts().semibold, kBody, label, sub.empty() ? text_y(fonts().semibold, kBody, ry, row_h) : ry + s(7),
            color::text);
      if (!sub.empty()) place(fonts().regular, kLabel, sub, ry + s(28), color::warning);

      ImGui::SetCursorScreenPos({drop_x, ry + (row_h - s(38)) * 0.5f});
      if (is_menu) {
        // The menu row's own list holds every way to open the menu.
        const ImVec2 f = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##menu-pill", {dw_in, s(38)});
        const bool open = ImGui::IsPopupOpen("##menu-list");
        const bool pill_hover = ImGui::IsItemHovered();
        if (open || panel_open || ImGui::IsItemFocused()) controls_active_ = hand * kQuestCount + q;
        if (ImGui::IsItemClicked()) ImGui::OpenPopup("##menu-list");
        if (pill_hover && !open) tooltip(menu.label);
        if ((options_.smoke_view == "controls-menu" || options_.smoke_view == "controls-pico-menu") && !base) {
          static int frames = 0;
          if (frames++ == 3) ImGui::OpenPopup("##menu-list");
        }
        if (options_.smoke_view == "controls-hold" && !base) {
          static int frames = 0;
          if (frames++ == 3) {
            e.menu_mode = int(MenuMode::hold);
            e.menu_input = host_index(p, "/input/b/click");
            e.menu_hold_ms = 1000;
            controls_menu_detail_ = 1;
          }
        }
        // --smoke-view controls-shared: the menu on the left stick click alone,
        // which Stick click also uses, for the shared-button note.
        if (options_.smoke_view == "controls-shared" && !base) {
          static int frames = 0;
          if (frames++ == 3) {
            e.menu_mode = int(MenuMode::button);
            e.menu_input = host_index(p, "/input/thumbstick/click");
          }
        }
        if (options_.smoke_view.starts_with("controls-chord") && !base) {
          static int frames = 0;
          if (frames++ == 3) {
            e.menu_mode = int(MenuMode::chord);
            e.menu_first = host_index(p, "/input/thumbstick/click");
            e.menu_second = n_inputs + host_index(p, "/input/b/click");
            if (options_.smoke_view == "controls-chord") controls_menu_detail_ = 2;
          }
        }
        const bool automatic = mode == MenuMode::automatic;
        const ImU32 bg = automatic ? color::alpha(color::positive, pill_hover || open ? 0.22f : 0.14f)
                                   : (pill_hover || open ? color::surface_top : color::surface_hi);
        dl->AddRectFilled(f, {f.x + dw_in, f.y + s(38)}, bg, s(19));
        dropdown_label(f, {dw_in, s(38)}, menu.label,
                       automatic ? color::positive : mode == MenuMode::off ? color::text3 : color::text);
        draw_glyph(dl, icons::chevron_down, kLabel, {f.x + dw_in - s(20), f.y + s(19)},
                   automatic ? color::positive : color::text2);
        if (!locked) {
          // The list: Automatic, single buttons, hold, two buttons, off.
          ImGui::SetNextWindowPos({f.x + dw_in, f.y + s(44)}, ImGuiCond_Always, {1, 0});
          ImGui::SetNextWindowSize({std::max(dw_in, s(300)), 0});
          if (begin_menu("##menu-list")) {
            auto item = [&](const std::string& t, bool checked) {
              const ImVec2 r = ImGui::GetCursorScreenPos();
              const bool hit = menu_item(t.c_str());
              if (checked)
                draw_glyph(ImGui::GetWindowDrawList(), icons::check, kSmall,
                           {r.x + ImGui::GetContentRegionAvail().x - s(18), r.y + s(19)}, color::accent_text);
              return hit;
            };
            ControlsEdit automatic_edit = e;
            automatic_edit.menu_mode = int(MenuMode::automatic);
            // i18n: Menu button choice: what Automatic uses on this controller in parentheses.
            if (item(trf("Automatic ({0})", resolved_menu(automatic_edit).label) + "##auto", automatic))
              e.menu_mode = int(MenuMode::automatic);
            // i18n: Section of the menu button choices. In capitals.
            menu_section(tr("ONE BUTTON"));
            ImGui::BeginChild("##buttons", {0, std::min(s(40) * float(2 * n_inputs), s(240))}, 0,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
            smooth_scroll();
            for (int c = 1; c <= 2 * n_inputs; ++c) {
              const auto choice = menu_choice(p, c);
              if (!is_button(choice)) continue;
              ImGui::PushID(c);
              if (item(choice_label(choice), mode == MenuMode::button && e.menu_input == c)) {
                e.menu_mode = int(MenuMode::button);
                e.menu_input = c;
              }
              ImGui::PopID();
            }
            ImGui::EndChild();
            // i18n: Section of the menu button choices. In capitals.
            menu_section(tr("MORE"));
            if (item(std::string(tr("Hold a button...")) + "##hold", mode == MenuMode::hold)) {
              e.menu_mode = int(MenuMode::hold);
              controls_menu_detail_ = 1;
            }
            if (item(std::string(tr("Press two buttons together...")) + "##chord", mode == MenuMode::chord)) {
              e.menu_mode = int(MenuMode::chord);
              controls_menu_detail_ = 2;
            }
            if (item(std::string(tr("Off")) + "##off", mode == MenuMode::off)) e.menu_mode = int(MenuMode::off);
            end_menu();
          }
          // The compact picker for hold and two buttons.
          if (controls_menu_detail_) {
            ImGui::OpenPopup("##menu-detail");
            controls_menu_kind_ = controls_menu_detail_;
            controls_menu_detail_ = 0;
          }
          // A popover under the Menu pill: the button (or the pair) and the hold
          // time, applied as they change; a click outside closes it.
          ImGui::SetNextWindowPos({f.x + dw_in, f.y + s(44)}, ImGuiCond_Always, {1, 0});
          ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {s(14), s(12)});
          ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, s(12));
          ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, s(1));
          ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {s(8), 0});
          ImGui::PushStyleColor(ImGuiCol_PopupBg, color::surface);
          ImGui::PushStyleColor(ImGuiCol_Border, color::stroke_hi);
          if (ImGui::BeginPopup("##menu-detail")) {
            controls_menu_panel_ = true;
            const bool two = controls_menu_kind_ == 2;
            std::vector<std::string> names;
            std::vector<int> ids;
            for (int c = 1; c <= 2 * n_inputs; ++c)
              if (is_button(menu_choice(p, c))) names.push_back(choice_label(menu_choice(p, c))), ids.push_back(c);
            std::vector<const char*> items;
            for (auto& nm : names) items.push_back(nm.c_str());
            // As wide as the longest button name needs, within reason and the window;
            // a name still too long is ellipsized inside its pill.
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const float room = vp->WorkPos.x + vp->WorkSize.x - f.x - s(14) * 2 - s(16);
            const float fw = std::max(dw_in + s(12), std::min({dropdown_width("", items.data(), int(items.size())),
                                                               s(320), room}));
            text(fonts().semibold, kSmall, color::text, two ? tr("Press two buttons together") : tr("Hold a button"), false);
            gap(8);
            auto pick = [&](const char* id, int* value) {
              int at_i = int(std::ranges::find(ids, *value) - ids.begin());
              if (at_i >= int(ids.size())) at_i = 0;
              if (dropdown(id, "", items.data(), int(items.size()), &at_i, fw)) *value = ids[size_t(at_i)];
            };
            if (two) {
              pick("first", &e.menu_first);
              // The pair reads as one unit: [first] + [second].
              const ImVec2 at_plus = ImGui::GetCursorScreenPos();
              const float ph = s(24);
              draw_glyph(ImGui::GetWindowDrawList(), icons::add, kBody, {at_plus.x + fw * 0.5f, at_plus.y + ph * 0.5f},
                         color::text);
              ImGui::Dummy({fw, ph});
              pick("second", &e.menu_second);
            } else {
              pick("button", &e.menu_input);
            }
            gap(10);
            // i18n: Before the hold times (None, 0.5 s, 1 s, 2 s).
            text(fonts().regular, kLabel, color::text3, two ? tr("Hold both for") : tr("Hold for"), false);
            gap(4);
            // Two buttons may open at once ("None"); a held button needs a hold (0 is just one button).
            static constexpr int kChordHolds[] = {0, 500, 1000, 2000};
            // i18n: Hold times for the menu button: no hold, half a second, one and two seconds.
            const char* kChordHoldNames[] = {trc("hold time", "None"), tr("0.5 s"), "1 s", "2 s"};
            const int* holds = two ? kChordHolds : kChordHolds + 1;
            const char** hold_names = two ? kChordHoldNames : kChordHoldNames + 1;
            const int count = two ? 4 : 3;
            int& ms = two ? e.menu_chord_ms : e.menu_hold_ms;
            int hold = int(std::find(holds, holds + count, ms) - holds);
            if (segmented("hold", hold_names, count, &hold, fw)) ms = holds[std::min(hold, count - 1)];
            ImGui::EndPopup();
          }
          ImGui::PopStyleColor(2);
          ImGui::PopStyleVar(4);
        }
        if (twin[hand][q])
          // i18n: {0} is the Controls row sharing the menu's button, {1} the game's name (or "the game").
          notes[hand].push_back({trf("Menu and {0} share a button; {1} sees those presses too.",
                                     quest_label(hand, twin[hand][q] - 1),
                                     game ? std::string(game->name) : std::string(tr("the game")))});
        if (mode == MenuMode::off) notes[hand].push_back({tr("Games get no menu button."), false});
      } else {
        // One dropdown per host input of the row, stacked. Each lists the inputs this
        // row can take on this hand (a stick only on a stick or pad) that the row's
        // other dropdowns do not hold; the last one can add another input, and with
        // several each can remove its own (as does the x beside the extra ones).
        auto& row = e.host[hand][q];
        auto eligible = [&](int i) {
          const auto& in = p.inputs[size_t(i - 1)];
          return controls::on_hand(in, hand) && controls::is_axes(in.path) == (q == int(Quest::stick));
        };
        auto unused = [&]() {
          for (int i = 1; i <= n_inputs; ++i)
            if (eligible(i) && !p.inputs[size_t(i - 1)].reserved && !std::ranges::contains(row, i)) return i;
          return 0;
        };
        constexpr int kAdd = -1;
        ImGui::BeginDisabled(locked);
        std::optional<int> remove;  // a line taken out after the loop
        bool drop_row = false;      // an extra row taken away after the loop
        for (int line = 0; line < lines; ++line) {
          ImGui::PushID(line);
          const float ly = ry + (row_h - s(38)) * 0.5f + line_h * float(line);
          const int current = line < int(row.size()) ? row[size_t(line)] : 0;
          std::vector<std::string> names{lines > 1 ? tr("Remove") : tr("Not assigned")};
          std::vector<int> ids{0};
          for (int i = 1; i <= n_inputs; ++i) {
            if (!eligible(i) || (i != current && std::ranges::contains(row, i))) continue;
            const auto& in = p.inputs[size_t(i - 1)];
            names.emplace_back(in.reserved ? std::string_view(tr("System (kept by the runtime)")) : in.label);
            ids.push_back(i);
          }
          if (line == lines - 1 && current && unused()) {
            names.emplace_back(tr("Add another input"));
            ids.push_back(kAdd);
          }
          std::vector<const char*> items;
          for (auto& nm : names) items.push_back(nm.c_str());
          int pick = int(std::ranges::find(ids, current) - ids.begin());
          if (pick >= int(ids.size())) pick = 0;
          if (!locked && controls_open_line_ == std::array{hand, q, line}) {
            ImGui::PushID("host");
            ImGui::OpenPopup("##menu");
            ImGui::PopID();
            controls_open_line_.reset();
          }
          ImGui::SetCursorScreenPos({drop_x, ly});
          // The Grip lists end with grip toggle: one setting for both hands of this
          // controller, the same from either list.
          // i18n: Controls page, the last item of the Grip input's list. The grip is the controller's side button held to grab.
          const DropdownOption grip_option{tr("Grip toggle"),
                                           // i18n: Controls page, under "Grip toggle" in the Grip input's list.
                                           tr("Press once to hold, again to let go"), &e.grip_toggle};
          // The other buttons' lists end with their own toggle, the same for both hands.
          // i18n: Controls page, the last item of a button's input list (A/X, B/Y, stick click, trigger).
          const DropdownOption toggle_option{tr("Toggle"), tr("Press once to hold, again to let go"),
                                             &e.toggles[size_t(q)]};
          const DropdownOption* option = q == int(Quest::grip) ? &grip_option
                                         : controls::can_toggle(Quest(q)) ? &toggle_option : nullptr;
          if (dropdown("host", "", items.data(), int(items.size()), &pick, dw_in, nullptr, option)) {
            const int id = ids[size_t(pick)];
            if (id == kAdd) {
              // The next free input, its list opened for the player's pick.
              row.push_back(unused());
              controls_open_line_ = std::array{hand, q, int(row.size()) - 1};
            } else if (id == 0) {
              if (current) remove = line;
            } else if (!p.inputs[size_t(id - 1)].reserved) {
              if (current) row[size_t(line)] = id;
              else row.push_back(id);
            }
          }
          ImGui::PushID("host");
          const bool list_open = ImGui::IsPopupOpen("##menu");
          ImGui::PopID();
          if (list_open || ImGui::IsItemFocused()) controls_active_ = hand * kQuestCount + q;
          // Small buttons in the label column, outward from the dropdown: an extra
          // input's remove x, then on the row's last line the + while a free input is left.
          const float bs = 26;
          // The x and the + show only while the row is pointed at or being changed;
          // their spots stay reserved (the label never reaches them), so nothing moves on hover.
          int slot = 0;
          auto small_button = [&](const char* id, char32_t glyph, const char* tip, bool hover_shot, bool shown) {
            const float off = s(6) + float(slot++) * (s(bs) + s(4));
            const ImVec2 at_b{hand ? drop_x + dw_in + off : drop_x - off - s(bs), ly + (s(38) - s(bs)) * 0.5f};
            // Screenshots: the pointer on the left one.
            if (hover_shot && hand == 0) ImGui::GetIO().AddMousePosEvent(at_b.x + s(bs) * 0.5f, at_b.y + s(bs) * 0.5f);
            if (!shown) return false;
            ImGui::SetCursorScreenPos(at_b);
            const bool hit = icon_button(id, glyph, tip, bs);
            if (ImGui::IsItemHovered()) controls_hover_ = hand * kQuestCount + q;
            return hit;
          };
          // Both small buttons show only while the row is pointed at or being changed.
          const bool row_lit = hover == hand * kQuestCount + q || active == hand * kQuestCount + q;
          if (line > 0 && small_button("remove", icons::cancel, tr("Remove this input"),
                                       options_.smoke_view.ends_with("-remove-hover"), row_lit))
            remove = line;
          // An extra row's x takes the row away: its buttons cleared, the row hidden.
          // Its list's "Add another input" adds more, so its first line has no +.
          const bool extra_first = is_extra(q) && line == 0;
          if (extra_first && !locked &&
              small_button("remove-row", icons::cancel, tr("Remove this input"),
                           options_.smoke_view == "controls-extra-remove-hover" && q == int(Quest::stick_up), row_lit))
            drop_row = true;
          if (!extra_first && line == lines - 1 && !locked && unused() &&
              small_button("add", icons::add, tr("Add another input"),
                           (options_.smoke_view.ends_with("-plus-hover") && q == int(Quest::stick_click)) ||
                               (options_.smoke_view.ends_with("-plus-hover-thumbrest") && q == int(Quest::thumbrest)),
                           row_lit)) {
            row.push_back(unused());
            controls_open_line_ = std::array{hand, q, int(row.size()) - 1};
          }
          ImGui::PopID();
        }
        if (drop_row) {
          row.clear();
          controls_extra_added_[size_t(hand)][size_t(q)] = false;
        } else if (remove && *remove < int(row.size())) {
          row.erase(row.begin() + *remove);
        }
        if (options_.smoke_view == "controls-edit" && hand == 0 && q == int(Quest::secondary))
          controls_active_ = hand * kQuestCount + q;
        ImGui::EndDisabled();
      }
      ImGui::PopID();
    }
    // Under the lists, on the label side: "Add input" lists the extra rows not
    // shown; the one picked shows with its list open for a button.
    if (can_add_extra(hand)) {
      const float list_end = at.y + head_h + list_h;
      // i18n: Controls page, under each controller's rows: adds a row such as Stick touch or Stick up.
      const char* add_label = tr("Add input");
      const float bh = s(34), bw = button_width(add_label, icons::add);
      // Flush with the row labels on the outer side: the button's own padding
      // (button_width's 20 each side) hangs outside, so the + and the text line up.
      const float inset = s(20);
      const ImVec2 b{hand ? rows_x + rows_w - bw + inset : rows_x - inset, list_end + (add_h - bh) * 0.5f};
      ImGui::SetCursorScreenPos(b);
      if (button(std::format("{}##add-extra", add_label).c_str(), icons::add, Tone::ghost, {bw, bh}))
        ImGui::OpenPopup("##add-extra-list");
      // --smoke-view controls-add-menu: the left list open.
      if (options_.smoke_view == "controls-add-menu" && hand == 0) {
        static int frames = 0;
        if (frames++ == 3) ImGui::OpenPopup("##add-extra-list");
      }
      // In three groups, each in its fixed order; a group with nothing left to add is left out.
      struct Group {
        const char* name;
        Quest first, last;
      };
      const Group groups[]{
          // i18n: Controls page, a section of the Add input menu: rows for the thumbstick. Shown in capitals.
          {tr("STICK"), Quest::stick_touch, Quest::stick_right},
          // i18n: Buttons on this controller that move the opposite stick.
          {tr("OTHER STICK"), Quest::other_stick_up, Quest::other_stick_right},
          // i18n: Controls page, a section of the Add input menu: rows that touch a button or the trigger. Shown in capitals.
          {tr("BUTTON TOUCHES"), Quest::primary_touch, Quest::trigger_touch},
          // i18n: Controls page, a section of the Add input menu: sensors only Touch Pro and Touch Plus controllers have, which only OpenXR games read. Shown in capitals.
          {tr("TOUCH PRO AND PLUS"), Quest::thumb_proximity, Quest::stylus_force}};
      int hidden = 0, sections = 0;
      for (const auto& g : groups) {
        int left = 0;
        for (int q = int(g.first); q <= int(g.last); ++q) left += !row_shown(hand, q) && (!gear || controls::gear_vr_row(Quest(q)));
        hidden += left;
        sections += left > 0;
      }
      place_menu({b.x + bw, b.y}, bh, menu_height(hidden) + float(sections) * (s(4) + s(18)));
      if (begin_menu("##add-extra-list")) {
        for (const auto& g : groups) {
          bool header = false;
          for (int q = int(g.first); q <= int(g.last); ++q) {
            if (row_shown(hand, q) || (gear && !controls::gear_vr_row(Quest(q)))) continue;
            // i18n: Controls page, the Add input menu's section for a Gear VR game: the Gear VR touchpad's rows. Shown in capitals.
            if (!std::exchange(header, true)) menu_section(gear ? tr("TOUCHPAD") : g.name);
            ImGui::PushID(q);
            if (menu_item(std::string(quest_label(hand, q)).c_str())) {
              controls_extra_added_[size_t(hand)][size_t(q)] = true;
              controls_open_line_ = std::array{hand, q, 0};
            }
            ImGui::PopID();
          }
        }
        end_menu();
      }
    }
    ImGui::PopID();
    return std::max(rows_h, pic_y + pic_h - at.y);
  };
  auto draw_notes = [&](int hand, float x, float y) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < notes[hand].size(); ++i) {
      // Icon and text share one 20 px line, both centred on it.
      const float top = y + s(22) * float(i);
      const auto& note = notes[hand][i];
      draw_glyph(dl, note.warning ? icons::warning : icons::info, kSmall, {x + s(8), top + s(10)},
                 note.warning ? color::warning : color::text2);
      draw_text(dl, fonts().regular, kSmall, {x + s(24), text_y(fonts().regular, kSmall, top, s(20))}, color::text,
                note.text);
    }
    return notes[hand].empty() ? 0.f : s(12) + s(22) * float(notes[hand].size());
  };

  // Both cards below share one label column, so their fields line up.
  const float cards_label_w = [&] {
    float widest = 0;
    for (const char* label : {tr("Forward"), tr("Up"), tr("Right"), tr("Tilt up"), tr("Turn left"), tr("Roll left"),
                              tr("Stick dead zone"), tr("Invert stick left/right"), tr("Invert stick up/down"),
                              tr("Trigger press at"), tr("Grip press at"), tr("Vibration"),
                              tr("Invert touchpad left/right"), tr("Invert touchpad up/down")})
      widest = std::max(widest, measure(fonts().regular, kBody, label).x);
    return std::max(s(110), widest + s(16));
  }();
  // Where the game sees each controller in the hand: for games that hold a
  // weapon or hand at the wrong angle on this controller.
  auto offsets_card = [&] {
    // --smoke-view *-offsets: the card with a turned and shifted controller, scrolled to.
    static int smoke_offsets = options_.smoke_view.contains("-offsets") ? 30 : 0;
    if (smoke_offsets == 30 && !locked) {
      e.offsets[0] = {{0, 10, 25}, {-30, 0, 0}};
      e.offsets[1] = controls::mirrored(e.offsets[0]);
      e.mirror = !options_.smoke_view.ends_with("-split");
    }
    gap(20);
    begin_card("controller-offsets", w, {22, 20});
    // i18n: Controls page card heading: moving and turning where the game sees the controllers.
    heading(tr("Position in hand"));
    ImGui::BeginDisabled(locked);
    struct Field {
      const char* label;
      bool turn;
      int axis;
      float sign;  // the shown direction against the controller's axis
    };
    // Shown as a player reads them: forward is -z; tilt up, turn left and roll left are positive turns.
    const Field fields[]{
        // i18n: Controls page "Position in hand" rows (millimetres, then degrees).
        {tr("Forward"), false, 2, -1}, {tr("Up"), false, 1, 1},     {tr("Right"), false, 0, 1},
        {tr("Tilt up"), true, 0, 1},   {tr("Turn left"), true, 1, 1}, {tr("Roll left"), true, 2, 1},
    };
    const float label_w = cards_label_w, field_w = s(108), col_gap = s(14);
    const float col = field_w + col_gap;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // A little room under the heading.
    const ImVec2 at{ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + s(4)};
    // Mirrored, one column sets both hands; else a Left and a Right column under their names.
    const int hands = e.mirror ? 1 : 2;
    const float head = e.mirror ? 0.f : s(20);
    // Two blocks (shift, turn) side by side when they fit, else one under the other.
    const float block_w = label_w + float(hands) * col;
    const bool side = inner >= 2 * block_w + s(40);
    bool changed = false;
    for (int block = 0; block < 2; ++block) {
      const float bx = at.x + (side ? block * (block_w + s(40)) : 0);
      const float by = at.y + (side ? 0 : block * (head + 3 * s(46) + s(10)));
      for (int hand = 0; hand < hands && hands > 1; ++hand) {
        const char* name = hand ? tr("Right") : tr("Left");
        draw_text(dl, fonts().semibold, kSmall + 1,
                  {std::round(bx + label_w + hand * col + (field_w - measure(fonts().semibold, kSmall + 1, name).x) * 0.5f), by},
                  color::text2, name);
      }
      for (int r = 0; r < 3; ++r) {
        const auto& f = fields[block * 3 + r];
        const float ry = by + head + r * s(46);
        draw_text(dl, fonts().regular, kBody, {bx, text_y(fonts().regular, kBody, ry, s(38))}, color::text, f.label);
        for (int hand = 0; hand < hands; ++hand) {
          auto& o = e.offsets[size_t(hand)];
          float& v = f.turn ? o.rotation[size_t(f.axis)] : o.position[size_t(f.axis)];
          int shown = int(std::lround(v * f.sign));
          const int limit = int(f.turn ? controls::kMaxTurnDeg : controls::kMaxShiftMm);
          ImGui::SetCursorScreenPos({bx + label_w + hand * col, ry});
          ImGui::PushID(block * 3 + r);
          ImGui::PushID(hand);
          if (number_field("##offset", &shown, -limit, limit, field_w, f.turn ? "°" : "mm", true)) {
            v = float(shown) * f.sign;
            changed = true;
          }
          ImGui::PopID();
          ImGui::PopID();
        }
      }
    }
    const float rows_end = at.y + (side ? head + 3 * s(46) : 2 * (head + 3 * s(46)) + s(10));
    ImGui::SetCursorScreenPos({at.x, rows_end + s(14)});
    // i18n: Controls page checkbox under "Position in hand".
    if (checkbox("offsets-mirror", tr("Mirror for both hands"), &e.mirror, {}, true)) changed = true;
    if (changed && e.mirror) e.offsets[1] = controls::mirrored(e.offsets[0]);
    const float rw = button_width(tr("Reset position"));
    const ImVec2 cmin = ImGui::GetItemRectMin(), cmax = ImGui::GetItemRectMax();
    ImGui::SetCursorScreenPos({at.x + inner - rw, cmin.y + (cmax.y - cmin.y - s(34)) * 0.5f});
    // i18n: Controls page button: clears both hands' position offsets.
    if (button(tr("Reset position"), 0, Tone::secondary, {rw, s(34)},
               std::ranges::any_of(e.offsets, [](const auto& o) { return !o.zero(); }))) {
      e.offsets = {};
      e.mirror = true;
    }
    ImGui::EndDisabled();
    end_card();
    // Held for a few frames: the first frame does not know the page height yet.
    if (smoke_offsets > 0 && smoke_offsets--) ImGui::SetScrollHereY(1.0f);
  };

  // Sticks, press points and vibration per hand: what SteamVR's binding modes
  // tune (joystick dead zone and inversion, click thresholds, haptics).
  auto tuning_card = [&] {
    static int smoke_tuning = options_.smoke_view.contains("-tuning") ? 30 : 0;
    if (smoke_tuning == 30 && !locked) {
      e.tuning[0] = {15, false, true, 30, 0, true, 60};
      e.tuning[1] = e.tuning[0];
      e.tuning_mirror = !options_.smoke_view.ends_with("-split");
      if (!e.tuning_mirror) e.tuning[1].vibration = false;
    }
    gap(20);
    begin_card("controller-tuning", w, {22, 20});
    // i18n: Controls page card heading: stick dead zone and inversion, trigger and grip press points, vibration.
    // i18n: Controls page card heading for a Gear VR game: touchpad inversion and the trigger's press point.
    heading(gear ? tr("Touchpad and trigger") : tr("Sticks, triggers and vibration"));
    ImGui::BeginDisabled(locked);
    enum class Kind { percent, check };
    struct Field {
      const char* label;
      Kind kind;
    };
    const Field fields[]{
        // i18n: Controls page "Sticks, triggers and vibration" rows. Stick dead zone: how far the stick moves before the game sees it.
        {tr("Stick dead zone"), Kind::percent}, {tr("Invert stick left/right"), Kind::check},
        {tr("Invert stick up/down"), Kind::check},
        // i18n: Controls page rows: how far the trigger or grip is pulled before it counts as pressed.
        {tr("Trigger press at"), Kind::percent}, {tr("Grip press at"), Kind::percent}, {tr("Vibration"), Kind::percent},
    };
    // A Gear VR game: the touchpad's inversion and the trigger (the touchpad keeps
    // its centre, and the Gear VR controller had no grip or vibration).
    using Layout = std::array<std::array<int, 3>, 2>;
    const Layout layout = gear ? Layout{{{1, 2, -1}, {3, -1, -1}}} : Layout{{{0, 1, 2}, {3, 4, 5}}};
    const int rows = gear ? 2 : 3;
    const float label_w = cards_label_w;
    const float field_w = s(108), col_gap = s(14);
    const float col = field_w + col_gap;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 at{ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + s(4)};
    const int hands = e.tuning_mirror ? 1 : 2;
    const float head = e.tuning_mirror ? 0.f : s(20);
    const float block_w = label_w + float(hands) * col;
    const bool side = inner >= 2 * block_w + s(40);
    bool changed = false;
    for (int block = 0; block < 2; ++block) {
      const float bx = at.x + (side ? block * (block_w + s(40)) : 0);
      const float by = at.y + (side ? 0 : block * (head + float(rows) * s(46) + s(10)));
      for (int hand = 0; hand < hands && hands > 1; ++hand) {
        const char* name = hand ? tr("Right") : tr("Left");
        draw_text(dl, fonts().semibold, kSmall + 1,
                  {std::round(bx + label_w + hand * col + (field_w - measure(fonts().semibold, kSmall + 1, name).x) * 0.5f), by},
                  color::text2, name);
      }
      for (int r = 0; r < 3; ++r) {
        const int index = layout[size_t(block)][size_t(r)];
        if (index < 0) continue;
        const auto& f = fields[index];
        const float ry = by + head + r * s(46);
        // i18n: Controls page rows for a Gear VR game: turning the touchpad's left/right or up/down around.
        const char* label = gear && index == 1 ? tr("Invert touchpad left/right")
                            : gear && index == 2 ? tr("Invert touchpad up/down")
                                                 : f.label;
        draw_text(dl, fonts().regular, kBody, {bx, text_y(fonts().regular, kBody, ry, s(38))}, color::text, label);
        for (int hand = 0; hand < hands; ++hand) {
          auto& t = e.tuning[size_t(hand)];
          const float cx = bx + label_w + hand * col;
          ImGui::PushID(index);
          ImGui::PushID(hand);
          if (f.kind == Kind::check) {
            bool& v = index == 1 ? t.invert_x : t.invert_y;
            ImGui::SetCursorScreenPos({std::round(cx + (field_w - s(22)) * 0.5f), ry + s(8)});
            changed |= checkbox("##check", "", &v);
          } else {
            ImGui::SetCursorScreenPos({cx, ry});
            switch (index) {
              case 0: changed |= number_field("##deadzone", &t.deadzone, 0, controls::kMaxDeadzone, field_w, "%", true); break;
              case 3:
              case 4: {
                int& v = index == 3 ? t.trigger_press : t.grip_press;
                // i18n: Controls page: a trigger or grip press point left to the runtime.
                if (number_field("##press", &v, 0, controls::kMaxPress, field_w, "%", false, tr("Auto"))) {
                  if (v) v = std::max(v, controls::kMinPress);
                  changed = true;
                }
                break;
              }
              default: {
                int shown = t.vibration ? t.strength : 0;
                // i18n: Controls page: vibration turned off.
                if (number_field("##vibration", &shown, 0, 100, field_w, "%", false,
                                 // i18n: A vibration strength of zero, beside the Vibration row ("Vibrations" in French, feminine plural).
                                 trc("vibration", "Off"))) {
                  t.vibration = shown > 0;
                  t.strength = shown > 0 ? shown : 100;
                  changed = true;
                }
              }
            }
          }
          ImGui::PopID();
          ImGui::PopID();
        }
      }
    }
    const float rows_end = at.y + (side ? head + float(rows) * s(46) : 2 * (head + float(rows) * s(46)) + s(10));
    ImGui::SetCursorScreenPos({at.x, rows_end + s(14)});
    // i18n: Controls page checkbox under "Sticks, triggers and vibration".
    if (checkbox("tuning-mirror", tr("Same for both hands"), &e.tuning_mirror, {}, true)) changed = true;
    if (changed && e.tuning_mirror) e.tuning[1] = e.tuning[0];
    // i18n: Controls page button: puts the sticks, press points and vibration back to their defaults.
    const float rw = button_width(tr("Reset"));
    const ImVec2 cmin = ImGui::GetItemRectMin(), cmax = ImGui::GetItemRectMax();
    ImGui::SetCursorScreenPos({at.x + inner - rw, cmin.y + (cmax.y - cmin.y - s(34)) * 0.5f});
    if (button(tr("Reset"), 0, Tone::secondary, {rw, s(34)},
               std::ranges::any_of(e.tuning, [](const auto& t) { return t != controls::Tuning{}; }))) {
      e.tuning = {};
      e.tuning_mirror = true;
    }
    ImGui::EndDisabled();
    end_card();
    if (smoke_tuning > 0 && smoke_tuning--) ImGui::SetScrollHereY(1.0f);
  };

  if (!stacked) {
    begin_card("controllers", w, {22, 20});
    toolbar();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = std::max(draw_hand(0, at), draw_hand(1, at));
    const float nh = std::max(draw_notes(0, at.x, at.y + h + s(8)), draw_notes(1, at.x + half + mid, at.y + h + s(8)));
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy({inner, h + nh});
    end_card();
  } else {
    for (int hand = 0; hand < 2; ++hand) {
      if (hand) gap(20);
      begin_card(hand ? "controller-right" : "controller-left", w, {22, 20});
      if (!hand) toolbar();
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const float h = draw_hand(hand, at);
      const float nh = draw_notes(hand, at.x, at.y + h + s(8));
      ImGui::SetCursorScreenPos(at);
      ImGui::Dummy({inner, h + nh});
      end_card();
    }
  }
  offsets_card();
  tuning_card();
}

// The headset and controllers games are told they run on, as rows of a
// Settings card: the player's (Settings), or a game's own over them (the
// game's Settings tab, game set). Gear VR games know only the Gear VR
// controller. Settings also choose the headset the Meta store is told.
void App::draw_device_rows(const meta::Game* game, bool gear) {
  using Emulated = library::Settings::Emulated;
  Emulated* own = nullptr;
  if (game) {
    const auto it = settings_.game_emulated.find(game->id);
    static Emulated none;
    none = {};
    own = it == settings_.game_emulated.end() ? &none : &it->second;
  }
  Emulated chosen = own ? *own : settings_.emulated;
  bool changed = false, first = true;
  const float device_w = s(180);
  auto row = [&](const char* title, const char* id, std::vector<const char*> names, int& index) {
    if (!first) divider();
    first = false;
    bool picked = false;
    setting_row(title, "", device_w, s(38), [&] {
      picked = dropdown(id, "", names.data(), int(names.size()), &index, device_w);
    });
    return picked;
  };
  auto device_row = [&](const char* title, const char* id, std::span<const controls::Emulated> list, std::string& value) {
    std::vector<const char*> names;
    // i18n: Settings, "Emulated headset" card: a game's choice that follows the global setting.
    if (own) names.push_back(tr("Use global setting"));
    // i18n: Settings, "Emulated headset" card: the headset or controllers a Quest 3 would report.
    else names.push_back(tr("Automatic"));
    for (const auto& e : list) names.push_back(e.label.data());
    int index = 0;
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].name == value) index = int(i) + 1;
    if (row(title, id, std::move(names), index)) {
      value = index ? std::string(list[size_t(index - 1)].name) : std::string();
      changed = true;
    }
  };
  if (shows(Feature::game_settings)) {
    // i18n: Settings, "Emulated headset" card row: the headset games are told they run on.
    device_row(tr("Headset"), "emulated-headset", controls::kHeadsets, chosen.headset);
    // i18n: Settings, "Emulated headset" card row: the controllers games are told they have.
    if (!gear) device_row(tr("Controllers"), "emulated-controller", controls::kControllers, chosen.controller);
  }
  if (shows(Feature::game_settings) && shows(Feature::android_identity)) {
    static constexpr const char* kIdentities[] = {"headset", "device"};
    std::vector<const char*> names;
    // i18n: Settings, "Emulated headset" card: a game's choice that follows the global setting.
    if (own) names.push_back(tr("Use global setting"));
    // i18n: Settings, "Emulated headset" card, "Device name" row: the headset's name where it helps (Android XR, phones), the device's own on a Pico or Pimax.
    else names.push_back(tr("Automatic"));
    // i18n: Settings, "Emulated headset" card, "Device name" row: the game's Android names the headset chosen above.
    names.push_back(tr("The headset"));
    // i18n: Settings, "Emulated headset" card, "Device name" row: the game's Android names this device.
    names.push_back(tr("This device"));
    int index = 0;
    for (int i = 0; i < 2; ++i)
      if (chosen.identity == kIdentities[i]) index = i + 1;
    // i18n: Settings, "Emulated headset" card row: the make and model a game's Android reports (android.os.Build).
    if (row(tr("Device name"), "emulated-identity", std::move(names), index)) {
      chosen.identity = index ? kIdentities[index - 1] : "";
      changed = true;
    }
  }
  bool store_changed = false;
  if (!game) {
    std::vector<const char*> names;
    int index = 0;
    const std::string_view current = settings_.store_headset.empty() ? meta::kDefaultStoreHeadset : settings_.store_headset;
    for (size_t i = 0; i < std::size(meta::kStoreHeadsets); ++i) {
      names.push_back(meta::kStoreHeadsets[i].label.data());
      if (meta::kStoreHeadsets[i].hmd == current) index = int(i);
    }
    // i18n: Settings, "Emulated headset" card row: the headset Venture tells the Meta store it is, which picks the build Meta offers.
    if (row(tr("Meta store headset"), "store-headset", std::move(names), index)) {
      const auto hmd = meta::kStoreHeadsets[size_t(index)].hmd;
      settings_.store_headset = hmd == meta::kDefaultStoreHeadset ? std::string() : std::string(hmd);
      store_changed = true;
    }
  }
  if ((changed || store_changed) && options_.smoke_view.empty()) {
    if (changed) {
      if (!game) settings_.emulated = chosen;
      else if (chosen == Emulated{}) settings_.game_emulated.erase(game->id);
      else settings_.game_emulated[game->id] = chosen;
    }
    if (store_changed) meta::set_store_headset(settings_.store_headset);
    action([&] { settings_.save(data_); });
  }
}

}  // namespace venture::launcher
