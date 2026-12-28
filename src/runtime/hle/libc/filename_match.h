#pragma once

#include <cstring>
#include <string_view>

namespace venture::hle::libc::filename {

// Android's fnmatch.h assigns the first two bits in the opposite order to glibc.
enum Flag { no_escape = 1, pathname = 2, period = 4, leading_dir = 8, case_fold = 16 };

inline unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

// The C locale used by bionic. Return -1 for a name that is not a class.
inline int char_class(std::string_view name, unsigned c, int flags) {
  bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'), digit = c >= '0' && c <= '9',
       space = c == ' ' || (c >= 9 && c <= 13);
  if (name == "alnum") return alpha || digit;
  if (name == "alpha") return alpha;
  if (name == "digit") return digit;
  if (name == "space") return space;
  if (name == "blank") return c == ' ' || c == '\t';
  if (name == "lower") return c >= 'a' && c <= 'z';
  // bionic's classmatch substitutes the lower class for upper under CASEFOLD.
  if (name == "upper") return (flags & case_fold) ? c >= 'a' && c <= 'z' : c >= 'A' && c <= 'Z';
  if (name == "xdigit") return digit || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  if (name == "cntrl") return c < 32 || c == 127;
  if (name == "print") return c >= 32 && c < 127;
  if (name == "graph") return c > 32 && c < 127;
  if (name == "punct") return c > 32 && c < 127 && !alpha && !digit;
  return -1;
}

// p starts after '['. Leave it there when the bracket expression is
// incomplete, so the '[' itself is matched as an ordinary character.
inline bool bracket(const char*& p, unsigned c, int flags) {
  const char* it = p;
  const bool inverted = *it == '!' || *it == '^';
  if (inverted) ++it;
  bool hit = false;
  const char* first = it;
  while (*it) {
    if (*it == ']' && it != first) {
      p = it + 1;
      return hit != inverted;
    }
    if (*it == '\\' && !(flags & no_escape)) ++it;
    if (!*it || (*it == '/' && (flags & pathname))) break;
    if (it[0] == '[' && it[1] == ':') {
      const char* name = it + 2;
      const char* end = name;
      while (end - name < 6 && *end && *end != ':') ++end;
      if (end[0] == ':' && end[1] == ']') {
        int result = char_class({name, static_cast<std::size_t>(end - name)}, c, flags);
        if (result >= 0) {
          hit |= result != 0;
          it = end + 2;
          continue;
        }
      }
    }
    unsigned from = static_cast<unsigned char>(*it++), to = from;
    if (it[0] == '-' && it[1] != ']') {
      ++it;
      if (*it == '\\' && !(flags & no_escape)) ++it;
      if (!*it || (*it == '/' && (flags & pathname))) break;
      to = static_cast<unsigned char>(*it++);
    }
    hit |= from <= c && c <= to;
    if (flags & case_fold) hit |= lower(from) <= lower(c) && lower(c) <= lower(to);
  }
  return c == '[';
}

inline bool separator(const char* p, int flags) {
  return (flags & pathname) && (*p == '/' || (*p == '\\' && !(flags & no_escape) && p[1] == '/'));
}

// A final fixed-width run after '*' must end at the current component
// boundary. Count a quoted byte or a complete bracket expression only once.
inline bool suffix(const char* p, int flags, std::size_t& width) {
  width = 0;
  while (*p && !separator(p, flags)) {
    if (*p == '*') return false;
    char token = *p++;
    if (token == '[') bracket(p, 0, flags);
    if (token == '\\' && !(flags & no_escape) && *p) ++p;
    ++width;
  }
  return true;
}

inline int match(const char* pattern, const char* text, int flags) {
  const char* p = pattern;
  const char* s = text;
  const char* retry = nullptr;
  const char* more = nullptr;
  const bool path = flags & pathname;
  bool first = true;
  if (!*p) return *s ? 1 : 0;
  for (;;) {
    if (!*p) {
      if (!*s || ((flags & leading_dir) && *s == '/')) return 0;
    } else {
      if (first && (flags & period) && *s == '.' && *p != '.'
          && !(*p == '\\' && !(flags & no_escape) && p[1] == '.')) return 1;
      first = false;
      unsigned token = static_cast<unsigned char>(*p++);
      if (token == '*') {
        while (*p == '*') ++p;
        if (!*p) return !path || (flags & leading_dir) || !std::strchr(s, '/') ? 0 : 1;
        std::size_t width;
        if (suffix(p, flags, width)) {
          const char* end = path ? std::strchr(s, '/') : nullptr;
          if (!end) end = s + std::strlen(s);
          if (static_cast<std::size_t>(end - s) < width) return 1;
          s = end - width;
          retry = nullptr;
        } else {
          // Only the last star can need a longer match. No recursion or
          // table of (pattern, filename) positions is necessary.
          retry = p;
          more = s;
        }
        continue;
      }
      if (*s) {
        unsigned c = static_cast<unsigned char>(*s);
        bool hit;
        if (token == '[' || token == '?') {
          hit = (!path || c != '/') && (token == '?' || bracket(p, c, flags));
        } else {
          if (token == '\\' && !(flags & no_escape) && *p) token = static_cast<unsigned char>(*p++);
          hit = token == c || ((flags & case_fold) && lower(token) == lower(c));
        }
        if (hit) {
          ++s;
          if (path && c == '/') {
            first = true;
            retry = nullptr;
          }
          continue;
        }
      }
    }
    if (!retry || !*more || (path && *more == '/')) return 1;
    p = retry;
    s = ++more;
  }
}
}  // namespace venture::hle::libc::filename
