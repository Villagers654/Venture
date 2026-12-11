// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace venture::gfx {
namespace flat_varyings_detail {
inline bool blank(char c) { return c == ' ' || c == '\t'; }
inline bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
inline bool integer_type(std::string_view type) {
  if (type == "int" || type == "uint" || type == "bool") return true;
  return type.size() == 5 && (type[0] == 'i' || type[0] == 'u' || type[0] == 'b') &&
         type.substr(1, 3) == "vec" && type[4] >= '2' && type[4] <= '4';
}
// The range of `line` to replace with "flat " (empty, or covering a
// smooth/noperspective qualifier), or nothing when the line is not a global
// integer varying declaration with the given storage qualifier.
inline std::optional<std::pair<std::size_t, std::size_t>> qualifier_range(std::string_view line,
                                                                         std::string_view storage) {
  std::size_t p = 0;
  const auto skip = [&] { while (p < line.size() && blank(line[p])) ++p; };
  const auto word = [&] {
    const auto start = p;
    while (p < line.size() && word_char(line[p])) ++p;
    return line.substr(start, p - start);
  };
  skip();
  auto begin = p;
  auto token = word();
  if (token == "layout") {
    skip();
    if (p >= line.size() || line[p] != '(') return std::nullopt;
    const auto close = line.find(')', p);
    if (close == std::string_view::npos) return std::nullopt;
    p = close + 1;
    skip();
    begin = p;
    token = word();
  }
  if (token == "flat") return std::nullopt;
  if (token == "smooth" || token == "noperspective") {
    skip();
    token = word();
  }
  const auto end = p - token.size();
  if (token != storage || p >= line.size() || !blank(line[p])) return std::nullopt;
  skip();
  token = word();
  if (token == "lowp" || token == "mediump" || token == "highp") {
    if (p >= line.size() || !blank(line[p])) return std::nullopt;
    skip();
    token = word();
  }
  if (!integer_type(token) || p >= line.size() || !blank(line[p])) return std::nullopt;
  skip();
  if (p >= line.size() || std::isdigit(static_cast<unsigned char>(line[p])) || word().empty())
    return std::nullopt;
  skip();
  if (p < line.size() && line[p] == '[') {
    p = line.find(']', p);
    if (p == std::string_view::npos) return std::nullopt;
    ++p;
    skip();
  }
  if (p >= line.size() || line[p] != ';') return std::nullopt;
  return std::pair{begin, end};
}
}  // namespace flat_varyings_detail

// GLSL ES 3.00 sections 4.3.4 and 4.3.6: vertex outputs and fragment inputs of
// integer type must be qualified `flat`. Some shipped shaders omit it; mobile
// drivers accept them anyway, ANGLE rejects them. Add `flat` to whole-line
// global declarations of integer (and bool) varyings, and leave parameters,
// vertex inputs and fragment outputs untouched.
inline std::string flat_integer_varyings(std::string_view source, bool vertex) {
  const std::string_view storage = vertex ? "out" : "in";
  std::string result;
  std::size_t copied = 0;
  bool changed = false;
  for (std::size_t line = 0; line < source.size();) {
    auto end = source.find('\n', line);
    if (end == std::string_view::npos) end = source.size();
    if (const auto range = flat_varyings_detail::qualifier_range(source.substr(line, end - line), storage)) {
      result.append(source.substr(copied, line + range->first - copied));
      result += "flat ";
      copied = line + range->second;
      changed = true;
    }
    line = end + 1;
  }
  if (!changed) return std::string(source);
  result.append(source.substr(copied));
  return result;
}
// GLSL ES 3.00 section 3.4 requires #version on the first line; Quest's
// Adreno compiler also accepts it after blank lines and ANGLE does not
// (Skybox VR's player shaders start with a newline, #198). The version line
// moves to the top and the blank lines follow it, so every later line keeps
// its number in compile errors. Other sources are returned unchanged.
inline std::string version_first_line(std::string_view source) {
  std::size_t start = 0;
  while (start < source.size() && (flat_varyings_detail::blank(source[start]) || source[start] == '\r' ||
                                   source[start] == '\n'))
    ++start;
  const auto leading = source.substr(0, start);
  if (leading.find('\n') == std::string_view::npos || source.substr(start, 8) != "#version")
    return std::string(source);
  auto end = source.find('\n', start);
  if (end == std::string_view::npos) end = source.size();
  std::string result(source.substr(start, end - start));
  result += '\n';
  // Keep only the leading line breaks: they hold the later lines' numbers.
  for (const char c : leading)
    if (c == '\n') result += '\n';
  result.pop_back();  // The version line's own break replaces one of them.
  if (end < source.size()) result.append(source.substr(end));
  return result;
}
// Two more Adreno leniencies (Skybox VR's video shaders, #198), for a source
// whose first line is #version:
// - ESSL 3.00 section 3.5 puts #extension before any non-preprocessor token.
//   Unconditional #extension lines found after code move up below #version,
//   and a #line directive keeps the later lines' numbers.
// - Explicit uniform locations (layout(location = N) uniform) are ESSL 3.10.
//   With supports_310 (a 3.1 or later context), "#version 300 es" becomes
//   "#version 310 es" when the source declares one.
inline std::string adreno_glsl_leniencies(std::string_view source, bool supports_310) {
  using flat_varyings_detail::blank;
  auto trim = [](std::string_view line) {
    while (!line.empty() && (blank(line.front()))) line.remove_prefix(1);
    while (!line.empty() && (blank(line.back()) || line.back() == '\r')) line.remove_suffix(1);
    return line;
  };
  if (!source.starts_with("#version")) return std::string(source);
  auto first_end = source.find('\n');
  if (first_end == std::string_view::npos) return std::string(source);
  std::string version(source.substr(0, first_end));
  const bool crlf = !version.empty() && version.back() == '\r';
  if (crlf) version.pop_back();
  std::string body, moved;
  bool code = false, raise = false;
  int depth = 0;
  for (std::size_t line = first_end + 1; line <= source.size();) {
    auto end = source.find('\n', line);
    const bool last = end == std::string_view::npos;
    if (last) end = source.size();
    const auto text = source.substr(line, end - line);
    const auto t = trim(text);
    bool keep = true;
    if (t.starts_with("#")) {
      auto directive = trim(t.substr(1));
      if (directive.starts_with("if")) ++depth;
      else if (directive.starts_with("endif") && depth > 0) --depth;
      else if (directive.starts_with("extension") && code && depth == 0) {
        moved.append(t);
        moved += crlf ? "\r\n" : "\n";
        keep = false;
      }
    } else if (!t.empty() && !t.starts_with("//")) {
      code = true;
      if (t.starts_with("layout") && t.find("location") != std::string_view::npos) {
        const auto close = t.find(')');
        if (close != std::string_view::npos && trim(t.substr(close + 1)).starts_with("uniform")) raise = true;
      }
    }
    if (!keep && text.ends_with('\r')) body += '\r';
    else if (keep) body.append(text);
    if (!last) body += '\n';
    line = end + 1;
  }
  raise = raise && supports_310 && trim(version) == "#version 300 es";
  if (moved.empty() && !raise) return std::string(source);
  std::string result = raise ? std::string("#version 310 es") : version;
  result += crlf ? "\r\n" : "\n";
  if (!moved.empty()) {
    result += moved;
    result += crlf ? "#line 2\r\n" : "#line 2\n";
  }
  result += body;
  return result;
}
// ESSL 1.00 and 3.00 section 4.5.3: fragment shaders have no default float
// precision, and Adreno compiles them anyway (Skybox VR's subtitle and image
// shaders, #198). A fragment source with no float precision statement gets
// "precision highp float;" at the start of its first unconditional code line,
// so every line keeps its number. Desktop GPUs run float at full precision
// whatever the qualifier says. Other sources are returned unchanged.
inline std::string default_float_precision(std::string_view source) {
  using flat_varyings_detail::blank;
  std::optional<std::size_t> insert;
  int depth = 0;
  for (std::size_t line = 0; line < source.size();) {
    auto end = source.find('\n', line);
    if (end == std::string_view::npos) end = source.size();
    auto t = source.substr(line, end - line);
    std::size_t indent = 0;
    while (indent < t.size() && blank(t[indent])) ++indent;
    t.remove_prefix(indent);
    if (t.starts_with("precision") && t.find("float") != std::string_view::npos) return std::string(source);
    if (t.starts_with("#")) {
      auto directive = t.substr(1);
      while (!directive.empty() && blank(directive.front())) directive.remove_prefix(1);
      if (directive.starts_with("if")) ++depth;
      else if (directive.starts_with("endif") && depth > 0) --depth;
    } else if (!insert && depth == 0 && !t.empty() && t != "\r" && !t.starts_with("//") && !t.starts_with("/*")) {
      insert = line + indent;
    }
    line = end + 1;
  }
  if (!insert) return std::string(source);
  std::string result(source.substr(0, *insert));
  result += "precision highp float; ";
  result.append(source.substr(*insert));
  return result;
}
}  // namespace venture::gfx
