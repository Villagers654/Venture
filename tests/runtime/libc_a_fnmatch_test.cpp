#include <doctest/doctest.h>

#include <string>

#include "hle/libc/filename_match.h"

using venture::hle::libc::filename::match;

TEST_CASE("Android fnmatch option numbers and component boundaries") {
  // Exercise bionic's public bit values, independent of the host's fnmatch.h.
  constexpr int no_escape = 1, pathname = 2, period = 4, leading_dir = 8, case_fold = 16;
  CHECK(match("", "", 0) == 0);
  CHECK(match("*", "", pathname) == 0);
  CHECK(match("?", "", 0) == 1);
  CHECK(match("*.png", "images/atlas.png", 0) == 0);
  CHECK(match("*.png", "images/atlas.png", no_escape) == 0);
  CHECK(match("*.png", "images/atlas.png", pathname) == 1);
  CHECK(match("images/*.png", "images/ATLAS.PNG", case_fold | pathname) == 0);
  CHECK(match("images/*.png", "images/.tile.png", period | pathname) == 1);
  CHECK(match("images/*.png", "images/.tile.png", period) == 0);
  CHECK(match("images/.*", "images/.tile.png", period | pathname) == 0);
  CHECK(match("[.]prefs", ".prefs", period) == 1);
  CHECK(match(R"(\.prefs)", ".prefs", period) == 0);
  CHECK(match("icons", "icons/small", leading_dir) == 0);
  CHECK(match("icons", "icons-large/small", leading_dir) == 1);
  CHECK(match("icons/*", "icons/small/checked", leading_dir | pathname) == 0);
  CHECK(match("icons/*", "icons/small/checked", pathname) == 1);
  CHECK(match("images?tile", "images/tile", pathname) == 1);
  CHECK(match("a[/]b", "a/b", pathname) == 1);
  CHECK(match(R"(a\/b)", "a/b", pathname) == 0);
  CHECK(match(R"(a\*b)", "a*b", 0) == 0);
  CHECK(match(R"(a\*b)", "a*b", no_escape) == 1);
  CHECK(match(R"(a\*b)", R"(a\tileb)", no_escape) == 0);
  CHECK(match("a\\", "a\\", 0) == 0);
}

TEST_CASE("Android fnmatch bracket ranges, classes and literal delimiters") {
  CHECK(match("[a-c]?_[[:digit:]]", "bn_3", 0) == 0);
  CHECK(match("[!0-9]", "a", 0) == 0);
  CHECK(match("[^a-c]", "b", 0) == 1);
  CHECK(match("[A-z]", "_", 16) == 0);
  CHECK(match("[a-c]", "B", 16) == 0);
  CHECK(match("[[:upper:]]", "A", 0) == 0);
  CHECK(match("[[:lower:]]", "A", 0) == 1);
  CHECK(match("[[:upper:]]", "a", 16) == 0);
  CHECK(match("[[:upper:]]", "A", 16) == 1);
  CHECK(match("[[:alpha:][:digit:]]", "9", 0) == 0);
  CHECK(match("[![:alpha:]]", "2", 0) == 0);
  CHECK(match("[]-]", "]", 0) == 0);
  CHECK(match("[]-]", "-", 0) == 0);
  CHECK(match(R"([a\]])", "]", 0) == 0);
  CHECK(match("title[2", "title[2", 0) == 0);
  CHECK(match("a[z-a]", "am", 0) == 1);
  CHECK(match("??", "\xC3\xA9", 0) == 0);
  CHECK(match("?", "\xC3\xA9", 0) == 1);
}

TEST_CASE("Android fnmatch reuses only the most recent star in a component") {
  CHECK(match("*xy*ab", "xyxycab", 0) == 0);
  CHECK(match("*xyz*z?*.txt", "xyyxyzz1.txt", 0) == 0);
  CHECK(match("*[a-c]*/?*.txt", "zzb/app.txt", 2) == 0);
  CHECK(match("*[a-c]*/?*.txt", "zzz/b/app.txt", 2) == 1);
  CHECK(match("*.v[0-9]\\?", "skin.v2?", 0) == 0);
  CHECK(match("*.v[0-9]\\?", "v2?", 0) == 1);
  std::string file(4096, 'a');
  std::string pattern;
  for (int i = 0; i < 2048; ++i) pattern += "*a";
  CHECK(match(pattern.c_str(), file.c_str(), 0) == 0);
  pattern += "*b";
  CHECK(match(pattern.c_str(), file.c_str(), 0) == 1);
  file += 'b';
  CHECK(match(pattern.c_str(), file.c_str(), 0) == 0);
  CHECK(match(std::string(8192, '*').c_str(), file.c_str(), 0) == 0);
}
