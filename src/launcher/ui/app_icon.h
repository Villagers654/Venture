// The application icon: the logo (assets/venture.svg) alone on a transparent background, as large as
// the icon allows. Shared by the window icon and the build tool that writes venture.exe's icon.
#pragma once
#include <string>
#include <string_view>

namespace venture::launcher::ui {
// An SVG document for the icon; `logo` is the source of assets/venture.svg (its viewBox is 28 29 200 200).
inline std::string app_icon_svg(std::string_view logo) {
  auto open = logo.find('>', logo.find("<svg"));
  auto close = logo.rfind("</svg>");
  std::string_view paths = open == std::string_view::npos || close == std::string_view::npos || close < open
                               ? std::string_view{}
                               : logo.substr(open + 1, close - open - 1);
  // The logo's drawn extent (x 40-216, y 59-199) scales 1.4 times about its center (128, 129)
  // onto the center of the 256-unit icon, leaving about 5 units at the sides.
  return std::string(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="0 0 256 256">)svg"
                     R"svg(<g transform="translate(-51.2 -52.6) scale(1.4)">)svg") +
         std::string(paths) + "</g></svg>";
}
}  // namespace venture::launcher::ui
