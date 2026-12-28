#include <utf8proc.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "hle/libc/libc_a.h"
namespace venture::hle::libc {
namespace {
bool ws(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
unsigned decimal(const char*& p) {
  std::uint64_t value = 0;
  while (*p >= '0' && *p <= '9') {
    value = std::min<std::uint64_t>(INT_MAX, value * 10 + *p - '0');
    ++p;
  }
  return static_cast<unsigned>(value);
}
bool length_modifier(char c) {
  return c == 'h' || c == 'l' || c == 'j' || c == 'z' || c == 't' || c == 'L' || c == 'q';
}
bool integer_conversion(char c) {
  return c == 'd' || c == 'i' || c == 'o' || c == 'u' || c == 'x' || c == 'X' || c == 'p';
}
void store_integer(void* out, std::string_view length, std::uint64_t value) {
  if (length == "hh")
    *static_cast<std::uint8_t*>(out) = static_cast<std::uint8_t>(value);
  else if (length == "h")
    *static_cast<std::uint16_t*>(out) = static_cast<std::uint16_t>(value);
  else if (length.empty())
    *static_cast<std::uint32_t*>(out) = static_cast<std::uint32_t>(value);
  else
    *static_cast<std::uint64_t*>(out) = value;
}
template <class Cursor>
int scan(const char* input, const char* format, Cursor args) {
  const char* start = input;
  int assigned = 0;
  // Keep previously read arguments for positional conversions without
  // allocating for the common case of just a few destinations.
  std::array<void*, 8> pointers;
  std::vector<void*> extra;
  unsigned fetched = 0;
  auto destination = [&](unsigned pos) -> void* {
    if (pos > 4096) {
      set_error(err::kEINVAL);
      return nullptr;
    }
    while (fetched < pos) {
      auto pointer = args.template next<void*>();
      if (fetched < pointers.size()) pointers[fetched] = pointer;
      else extra.push_back(pointer);
      ++fetched;
    }
    return pos <= pointers.size() ? pointers[pos - 1] : extra[pos - pointers.size() - 1];
  };
  unsigned sequential = 1;
  auto fail = [&](bool eof) { return eof && !assigned ? -1 : assigned; };
  auto store = [&](void* out, std::string_view length, std::uint64_t bits) {
    if constexpr (is_a32_cursor<Cursor>) {
      auto bytes = length == "hh" ? 1u : length == "h" ? 2u :
          length == "ll" || length == "q" || length == "j" ? 8u : 4u;
      a32::write_bytes(h2g(out), &bits, bytes);
    } else store_integer(out, length, bits);
  };
  auto store_pointer = [&](void* out, void* pointer) {
    if constexpr (is_a32_cursor<Cursor>) {
      auto word = a32::narrow_out({a32::Kind::OutPtr}, h2g(pointer));
      a32::write_bytes(h2g(out), &word, 4);
    } else *static_cast<void**>(out) = pointer;
  };
  std::string field;
  while (*format) {
    if (ws(*format)) {
      while (ws(*format)) ++format;
      while (ws(*input)) ++input;
      continue;
    }
    if (*format != '%') {
      if (*input != *format) return fail(!*input);
      ++format;
      ++input;
      continue;
    }
    ++format;
    if (*format == '%') {
      if (*input != '%') return fail(!*input);
      ++input;
      ++format;
      continue;
    }
    const auto before = format;
    unsigned pos = 0;
    bool suppress = false;
    std::uint64_t width = decimal(format);
    if (*format == '$' || (format == before && *format == '*')) {
      if (*format == '$') {
        pos = static_cast<unsigned>(width);
        ++format;
      }
      suppress = *format == '*';
      if (suppress) ++format;
      width = decimal(format);
    }
    bool alloc = *format == 'm';
    if (alloc) ++format;
    const char* modifier = format;
    if (length_modifier(*format)) {
      ++format;
      if ((*modifier == 'h' || *modifier == 'l') && *format == *modifier) ++format;
    }
    const std::string_view length(modifier, format);
    char conversion = *format++;
    if (!conversion) return assigned;
    std::array<bool, 256> accepted;
    bool inverse = false;
    if (conversion == '[') {
      accepted.fill(false);
      if (*format == '^') {
        inverse = true;
        ++format;
      }
      if (*format == ']') {
        accepted[']'] = true;
        ++format;
      }
      while (*format && *format != ']') {
        unsigned char a = *format++;
        accepted[a] = true;
        if (*format == '-' && format[1] && format[1] != ']') {
          ++format;
          unsigned char b = *format++;
          if (a <= b)
            for (unsigned c = a; c <= b; ++c) accepted[c] = true;
          else {
            accepted['-'] = true;
            accepted[b] = true;
          }
        }
      }
      if (*format != ']') {
        set_error(err::kEINVAL);
        return assigned;
      }
      ++format;
    }
    void* out = nullptr;
    if (!suppress) {
      out = destination(pos ? pos : sequential++);
      if (!out) return assigned;
    }
    if (conversion == 'n') {
      if (!suppress) store(out, length, input - start);
      continue;
    }
    if (conversion != 'c' && conversion != '[')
      while (ws(*input)) ++input;
    if (!*input) return fail(true);
    if (conversion == 'c' || conversion == 's' || conversion == '[') {
      if (!width) width = conversion == 'c' ? 1 : UINT64_MAX;
      std::vector<std::uint32_t> wide;
      auto p = input;
      std::uint64_t count = 0;
      while (count < width && *p) {
        if (conversion == 's' && ws(*p)) break;
        if (conversion == '[' && (accepted[static_cast<unsigned char>(*p)] == inverse)) break;
        if (length == "l") {
          utf8proc_int32_t cp;
          auto n = utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(p), -1, &cp);
          if (n <= 0) {
            set_error(err::kEILSEQ);
            return fail(true);
          }
          if (!suppress) wide.push_back(static_cast<std::uint32_t>(cp));
          p += n;
        } else
          ++p;
        ++count;
      }
      // bionic accepts a short final %c field when at least one byte was read.
      if (!count) return fail(!*p);
      if (!suppress) {
        if (length == "l") {
          if (conversion != 'c') wide.push_back(0);
          auto d = out;
          if (alloc) {
            d = allocate(wide.size() * 4);
            if (!d) return fail(false);
            store_pointer(out, d);
          }
          std::memcpy(d, wide.data(), wide.size() * 4);
        } else {
          auto d = out;
          if (alloc) {
            d = allocate(count + (conversion != 'c'));
            if (!d) return fail(false);
          }
          std::memmove(d, input, count);
          if (conversion != 'c') static_cast<char*>(d)[count] = 0;
          if (alloc) store_pointer(out, d);
        }
        ++assigned;
      }
      input = p;
      continue;
    }
    // The number parsers stop at the first nonmatching character. Copying
    // through whitespace here made walking a comma-separated list quadratic.
    // Only a width that cuts the field short needs a temporary terminator.
    const char* number = input;
    if (width) {
      std::size_t n = 0;
      while (n < width && input[n] && !ws(input[n])) ++n;
      if (n == width) {
        field.assign(input, n);
        number = field.c_str();
      }
    }
    char* end = nullptr;
    if (integer_conversion(conversion)) {
      int base = conversion == 'i'                                             ? 0
                 : conversion == 'o'                                           ? 8
                 : conversion == 'x' || conversion == 'X' || conversion == 'p' ? 16
                                                                               : 10;
      std::uint64_t value = conversion == 'd' || conversion == 'i'
                                ? static_cast<std::uint64_t>(parse_signed(number, &end, base))
                                : parse_unsigned(number, &end, base);
      if (end == number) return fail(false);
      if (!suppress) {
        store(out, conversion == 'p' ? "l" : length, value);
        ++assigned;
      }
    } else if (std::strchr("fFeEgGaA", conversion)) {
      if (length == "L" && !is_a32_cursor<Cursor>) {
        auto value = parse_quad(number, &end);
        if (end == number) return fail(false);
        if (!suppress) std::memcpy(out, &value, 16);
      } else if (length == "l" || (is_a32_cursor<Cursor> && length == "L")) {
        auto value = parse_double(number, &end);
        if (end == number) return fail(false);
        if (!suppress) *static_cast<double*>(out) = value;
      } else {
        auto value = parse_float(number, &end);
        if (end == number) return fail(false);
        if (!suppress) *static_cast<float*>(out) = value;
      }
      if (!suppress) ++assigned;
    } else {
      set_error(err::kEINVAL);
      return assigned;
    }
    input += end - number;
  }
  return assigned;
}
int sscanf_impl(const char* input, const char* format, VarArgs args) { return scan(input, format, args); }
int vsscanf_impl(const char* input, const char* format, VaList args) { return scan(input, format, args); }
}  // namespace
void register_scan(HleLibrary& lib) {
  bind_cursors<&sscanf_impl, &scan<a32::VarArgs32>>(lib, "sscanf");
  bind_cursors<&vsscanf_impl, &scan<a32::VaList32>>(lib, "vsscanf");
}
}  // namespace venture::hle::libc
