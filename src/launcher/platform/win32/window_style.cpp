#include "launcher/window_style.h"

#include "common/environment.h"

#include <string_view>

#include <SDL3/SDL.h>
#include <dwmapi.h>
#include <windows.h>

namespace venture::launcher {
void style_native_window(SDL_Window* window, unsigned char r, unsigned char g, unsigned char b) {
  auto hwnd = static_cast<HWND>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  if (!hwnd) return;
  // Attribute ids are stable Windows 11 values; older systems ignore them.
  constexpr DWORD kImmersiveDarkMode = 20, kCornerPreference = 33, kBorderColor = 34, kCaptionColor = 35,
                  kTextColor = 36;
  constexpr DWORD kCornerRound = 2;  // DWMWCP_ROUND
  BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd, kImmersiveDarkMode, &dark, sizeof(dark));
  DwmSetWindowAttribute(hwnd, kCornerPreference, &kCornerRound, sizeof(kCornerRound));
  COLORREF caption = RGB(r, g, b), text = RGB(200, 206, 216), border = RGB(48, 50, 54);
  DwmSetWindowAttribute(hwnd, kCaptionColor, &caption, sizeof(caption));
  DwmSetWindowAttribute(hwnd, kBorderColor, &border, sizeof(border));
  DwmSetWindowAttribute(hwnd, kTextColor, &text, sizeof(text));
  if (client_side_decorations()) {
    // A 1px top sheet extension activates the native DWM drop shadow and
    // rounded frame composition on borderless WM_NCCALCSIZE=0 windows.
    const MARGINS shadow{0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(hwnd, &shadow);
  }
}
void prefer_native_video_driver() {}  // SDL's default is the native one
// Integrated titlebar on Windows by default; VENTURE_CLIENT_SIDE_DECORATIONS=0 restores the OS frame.
bool client_side_decorations() {
  static const bool enabled = [] {
    const char* value = environment::getenv("VENTURE_CLIENT_SIDE_DECORATIONS");
    return !(value && std::string_view(value) == "0");
  }();
  return enabled;
}
const char* video_unavailable_message() { return "Could not initialize SDL video."; }
}  // namespace venture::launcher
