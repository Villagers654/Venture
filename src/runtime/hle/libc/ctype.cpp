#include <utf8proc.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "common/environment.h"
#include "core/hle_runtime.h"
#include "hle/libc/ctype_unicode.h"
#include "hle/libc/libc_a.h"
namespace venture::hle::libc {
namespace {
constexpr bool in(int c, int lo, int hi) { return c >= lo && c <= hi; }
constexpr int alpha(int c) { return in(c, 'a', 'z') || in(c, 'A', 'Z'); }
constexpr int digit(int c) { return in(c, '0', '9'); }
constexpr int alnum(int c) { return alpha(c) || digit(c); }
constexpr int blank(int c) { return c == ' ' || c == '\t'; }
constexpr int cntrl(int c) { return in(c, 0, 31) || c == 127; }
constexpr int graph(int c) { return in(c, 33, 126); }
constexpr int lower(int c) { return in(c, 'a', 'z'); }
constexpr int print(int c) { return in(c, 32, 126); }
constexpr int punct(int c) { return graph(c) && !alnum(c); }
constexpr int space(int c) { return c == ' ' || in(c, 9, 13); }
constexpr int upper(int c) { return in(c, 'A', 'Z'); }
constexpr int xdigit(int c) { return digit(c) || in(c, 'a', 'f') || in(c, 'A', 'F'); }
int tolower_impl(int c) { return upper(c) ? c + 32 : c; }
int toupper_impl(int c) { return lower(c) ? c - 32 : c; }
int tolower_unchecked(int c) { return c | 0x20; }
int toupper_unchecked(int c) { return c & ~0x20; }
int ascii(int c) { return in(c, 0, 127); }
int toascii_impl(int c) { return c & 127; }
constexpr std::array<const char*, 12> classes = {"alnum", "alpha", "blank", "cntrl", "digit", "graph",
                                                 "lower", "print", "punct", "space", "upper", "xdigit"};
constexpr std::array<int (*)(int), 12> narrow = {alnum, alpha, blank, cntrl, digit, graph,
                                                 lower, print, punct, space, upper, xdigit};

// One 128-bit row per ASCII predicate in wctype descriptor order.
constexpr auto ascii_masks = [] {
  std::array<std::array<std::uint32_t, 4>, narrow.size()> masks{};
  for (unsigned i = 0; i < narrow.size(); ++i)
    for (unsigned c = 0; c < 128; ++c)
      if (narrow[i](c)) masks[i][c / 32] |= 1u << (c % 32);
  return masks;
}();

using Words = std::vector<std::uint32_t>;
enum class NonAscii { compute, zero, unicode };

// The body includes its return and any constant data. An unsigned test
// keeps negative ints and WEOF out of the ASCII table. Branch to the
// registered Unicode thunk with both arguments and the caller's LR intact.
GuestAddr ctype_stub(const HleLibrary& lib, const std::string& name, const Words& body, NonAscii high, bool arm) {
  Words code;
  code.reserve(body.size() + 8);
  if (arm) {
    if (high == NonAscii::zero)
      code = {0xe3500080, 0x23a00000, 0x212fff1e}; // cmp r0,#128 / movhs r0,#0 / bxhs lr
    if (high == NonAscii::unicode)
      code = {0xe3500080, 0x259ff000u | std::uint32_t((body.size() - 1) * 4)}; // cmp r0,#128 / ldrhs pc,host
  } else {
    code = {0xd5033f5f}; // clrex as for an A64 HLE call
    if (high != NonAscii::compute) {
      // cmp w0,#128 / b.hs tail
      code.insert(code.end(), {0x7102001f, 0x54000002u | (std::uint32_t(body.size() + 1) << 5)});
    }
  }
  code.insert(code.end(), body.begin(), body.end());
  if (high == NonAscii::unicode) {
    const auto host = lib.hle_symbol(name);
    if (arm) {
      code.push_back(std::uint32_t(host));
      return arm_branch_stub(code, name, 1);
    }
    if (code.size() & 1) code.push_back(0xd503201f); // nop to align the literal
    code.insert(code.end(), {0x58000050, 0xd61f0200, // ldr x16,.+8 / br x16
                             std::uint32_t(host), std::uint32_t(host >> 32)});
  } else if (!arm && high == NonAscii::zero) {
    code.insert(code.end(), {0x2a1f03e0, 0xd65f03c0}); // mov w0,wzr / ret
  }
  return code_stub(code, name);
}

void register_guest_ctype(HleLibrary& lib, bool arm) {
  const auto add = [&](const std::string& name, const Words& body, NonAscii high, bool locale = true) {
    lib.add_function(name, ctype_stub(lib, name, body, high, arm));
    // The *_l aliases ignore locale on A64. Leave A32's diagnostic
    // bindings for aliases with an extra locale_t argument unchanged.
    if (locale && !arm) lib.add_function(name + "_l", ctype_stub(lib, name + "_l", body, high, arm));
  };

  // Extract bit c from the 16-byte row. ARM shifts use the low byte of Rs,
  // whereas A64 variable shifts already mask the shift count to five bits.
  const Words extract = arm ?
      Words{0xe7dcc1a0, 0xe2000007, // ldrb ip,[ip,r0,lsr #3] / and r0,r0,#7
            0xe1a0003c, 0xe2000001, 0xe12fff1e} : // lsr r0,ip,r0 / and r0,r0,#1 / bx lr
      Words{0x53057c09, 0xb8695949, // lsr w9,w0,#5 / ldr w9,[x10,w9,uxtw #2]
            0x1ac02520, 0x12000000, 0xd65f03c0}; // lsr w0,w9,w0 / and w0,w0,#1 / ret
  for (unsigned i = 0; i < classes.size(); ++i) {
    Words body{arm ? 0xe28fc010u : 0x100000cau}; // adr ip,row or adr x10,row
    body.insert(body.end(), extract.begin(), extract.end());
    body.insert(body.end(), ascii_masks[i].begin(), ascii_masks[i].end());
    add(std::string("is") + classes[i], body, NonAscii::zero);
    add(std::string("isw") + classes[i], body, NonAscii::unicode);
  }

  // iswctype takes a one-based wctype_t, 32 bits on ARM and 64 on A64.
  static_assert(ascii_masks.size() == 12);
  Words dynamic = arm ?
      Words{0xe2412001, 0xe352000c, // sub r2,r1,#1 / cmp r2,#12
            0x23a00000, 0x212fff1e, // movhs r0,#0 / bxhs lr
            0xe28fc014, 0xe08cc202} : // adr ip,rows / add ip,ip,r2,lsl #4
      Words{0xd1000429, 0xf100313f, 0x54000102, // sub x9,x1,#1 / cmp x9,#12 / b.hs zero
            0x1000012a, 0x8b09114a}; // adr x10,rows / add x10,x10,x9,lsl #4
  dynamic.insert(dynamic.end(), extract.begin(), extract.end());
  if (!arm) dynamic.insert(dynamic.end(), {0x2a1f03e0, 0xd65f03c0}); // zero: mov w0,wzr / ret
  for (const auto& mask : ascii_masks) dynamic.insert(dynamic.end(), mask.begin(), mask.end());
  add("iswctype", dynamic, NonAscii::unicode);

  // Flip bit five only in the source alphabet. Preserve sign extension
  // of negative int results on A64, including EOF and unchecked mappings.
  for (bool to_lower : {true, false}) {
    const Words body = arm ?
        Words{to_lower ? 0xe240c041u : 0xe240c061u, // sub ip,r0,#'A' or #'a'
              0xe35c001a, 0x32200020, 0xe12fff1e} : // cmp ip,#26 / eorlo r0,r0,#32 / bx lr
        Words{to_lower ? 0x51010409u : 0x51018409u, // sub w9,w0,#'A' or #'a'
              0x7100693f, 0x521b0009, // cmp w9,#26 / eor w9,w0,#32
              0x1a803120, 0x93407c00, 0xd65f03c0}; // csel w0,w9,w0,lo / sxtw x0,w0 / ret
    add(to_lower ? "tolower" : "toupper", body, NonAscii::compute);
    add(to_lower ? "towlower" : "towupper", body, NonAscii::unicode);
  }
  if (arm) {
    add("isascii", {0xe3500080, 0xe3a00000, 0x33a00001, 0xe12fff1e}, NonAscii::compute, false); // cmp / mov / movlo
    add("toascii", {0xe200007f, 0xe12fff1e}, NonAscii::compute, false); // and r0,r0,#127
    add("_tolower", {0xe3800020, 0xe12fff1e}, NonAscii::compute, false); // orr r0,r0,#32
    add("_toupper", {0xe3c00020, 0xe12fff1e}, NonAscii::compute, false); // bic r0,r0,#32
  } else {
    add("isascii", {0x7102001f, 0x1a9f27e0, 0xd65f03c0}, NonAscii::compute, false); // cmp w0,#128 / cset w0,lo
    add("toascii", {0x12001800, 0xd65f03c0}, NonAscii::compute, false); // and w0,w0,#127
    add("_tolower", {0x321b0000, 0x93407c00, 0xd65f03c0}, NonAscii::compute, false); // orr w0,w0,#32 / sxtw
    add("_toupper", {0x121a7800, 0x93407c00, 0xd65f03c0}, NonAscii::compute, false); // and w0,w0,#~32 / sxtw
  }
}

std::uint64_t wctype_impl(const char* name) {
  for (unsigned i = 0; i < classes.size(); ++i)
    if (!std::strcmp(name, classes[i])) return i + 1;
  return 0;
}
int iswctype_impl(std::uint32_t cp, std::uint64_t kind) {
  if (!kind || kind > 12) return 0;
  if (cp < 128) return narrow[kind - 1](cp);
  auto cat = utf8proc_category(static_cast<utf8proc_int32_t>(cp));
  // bionic/wctype.cpp selects ICU binary properties, including Other_*
  // characters that have no case mapping (utf8proc_isupper/islower differ).
  bool d = cat == UTF8PROC_CATEGORY_ND;
  bool s =
      cp == 0x85 || cat == UTF8PROC_CATEGORY_ZS || cat == UTF8PROC_CATEGORY_ZL || cat == UTF8PROC_CATEGORY_ZP;
  bool graphical =
      cat != UTF8PROC_CATEGORY_CN && cat != UTF8PROC_CATEGORY_CC && cat != UTF8PROC_CATEGORY_CS && !s;
  switch (kind) {
    case 1:
      if (d) return 1;
      [[fallthrough]];
    case 2:
      return (cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_LO) || cat == UTF8PROC_CATEGORY_NL ||
             unicode::contains(unicode::other_alphabetic, cp);
    case 3:
      return cat == UTF8PROC_CATEGORY_ZS;
    case 4:
      return cat == UTF8PROC_CATEGORY_CC;
    case 5:
      return d;
    case 6:
      return graphical;
    case 7:
      return cat == UTF8PROC_CATEGORY_LL || unicode::contains(unicode::other_lowercase, cp);
    case 8:
      return graphical || cat == UTF8PROC_CATEGORY_ZS;
    case 9:
      return cat >= UTF8PROC_CATEGORY_PC && cat <= UTF8PROC_CATEGORY_PO;
    case 10:
      return s;
    case 11:
      return cat == UTF8PROC_CATEGORY_LU || unicode::contains(unicode::other_uppercase, cp);
    case 12:
      return d || in(cp, 0xff21, 0xff26) || in(cp, 0xff41, 0xff46);
    default:
      return 0;
  }
}
// ARM passes wctype_t in a single register. All negative kinds are invalid,
// so no sign extension to the A64 width is needed.
int iswctype32(std::uint32_t cp, std::uint32_t kind) { return iswctype_impl(cp, kind); }
template <unsigned Kind>
int wide(std::uint32_t cp) {
  return iswctype_impl(cp, Kind);
}
std::uint32_t towlower_impl(std::uint32_t cp) { return static_cast<std::uint32_t>(utf8proc_tolower(cp)); }
std::uint32_t towupper_impl(std::uint32_t cp) { return static_cast<std::uint32_t>(utf8proc_toupper(cp)); }
std::uint64_t wctrans_impl(const char* name) {
  if (!std::strcmp(name, "tolower")) return 1;
  if (!std::strcmp(name, "toupper")) return 2;
  return 0;
}
std::uint32_t towctrans_impl(std::uint32_t cp, std::uint64_t op) {
  if (op == 1) return towlower_impl(cp);
  if (op == 2) return towupper_impl(cp);
  set_error(err::kEINVAL);
  return 0;
}
// bionic upstream-openbsd ctype_.c and tolower_.c: exported symbols are
// pointers to 257-entry tables. EOF is entry zero; table[c+1] indexes a byte.
std::array<std::uint8_t, 257> ctype_table{};
std::array<std::int16_t, 257> lower_table{}, upper_table{};
const std::uint8_t* ctype_ptr = ctype_table.data();
const std::int16_t* lower_ptr = lower_table.data();
const std::int16_t* upper_ptr = upper_table.data();
struct Locale {
  std::uint64_t mb_max;
};
std::atomic<bool> global_utf8{true};
thread_local GuestAddr local_locale = UINT64_MAX;
bool valid_locale(const char* n) {
  return n && (!*n || !std::strcmp(n, "C") || !std::strcmp(n, "POSIX") || !std::strcmp(n, "C.UTF-8") ||
               !std::strcmp(n, "en_US.UTF-8"));
}
std::uint64_t mb_max(GuestAddr locale) {
  return locale == UINT64_MAX ? (global_utf8.load() ? 4 : 1) : g2h<Locale>(locale)->mb_max;
}
std::uint64_t mb_cur_max() { return mb_max(local_locale); }
char* setlocale_impl(int category, const char* name) {
  if (category < 0 || category > 12) {
    set_error(err::kEINVAL);
    return nullptr;
  }
  if (name) {
    if (!valid_locale(name)) {
      set_error(err::kENOENT);
      return nullptr;
    }
    global_utf8.store(!*name || std::strstr(name, "UTF-8"));
  }
  return const_cast<char*>(global_utf8.load() ? "C.UTF-8" : "C");
}
char* setlocale32(int category, const char* name) {
  auto* text = setlocale_impl(category, name);
  return text ? const_cast<char*>(low_string(text)) : nullptr;
}
GuestAddr newlocale_impl(int mask, const char* name, GuestAddr) {
  if ((mask & ~0x1fbf) || !name) {
    set_error(err::kEINVAL);
    return 0;
  }
  if (!valid_locale(name)) {
    set_error(err::kENOENT);
    return 0;
  }
  auto l = static_cast<Locale*>(allocate(sizeof(Locale)));
  if (l) l->mb_max = !*name || std::strstr(name, "UTF-8") ? 4 : 1;
  return h2g(l);
}
GuestAddr uselocale_impl(GuestAddr locale) {
  auto old = local_locale;
  if (locale) local_locale = locale;
  return old;
}
GuestAddr duplocale_impl(GuestAddr locale) {
  auto p = static_cast<Locale*>(allocate(sizeof(Locale)));
  if (p) p->mb_max = mb_max(locale);
  return h2g(p);
}
// bionic/libc/include/locale.h: 10 pointers followed by 14 char values.
struct LConv {
  const char* strings[10];
  std::uint8_t fields[14];
};
// AArch64 Android's plain char is unsigned: guest CHAR_MAX is 255, not 127.
LConv* localeconv_impl() {
  static LConv value = [] {
    LConv l{};
    std::fill_n(l.strings, 10, "");
    l.strings[0] = ".";
    std::fill_n(l.fields, 14, 255);
    return l;
  }();
  return &value;
}
LConv* localeconv32() {
  // bionic locale.h ILP32: ten 4-byte pointers and fourteen unsigned chars.
  static const auto p = [] {
    struct Wire {
      std::uint32_t strings[10];
      std::uint8_t fields[14];
    } wire{};
    std::fill_n(wire.strings, 10, h2g32(low_string("")));
    wire.strings[0] = h2g32(low_string("."));
    std::fill_n(wire.fields, 14, 255);
    return low_data(std::as_bytes(std::span(&wire, 1)));
  }();
  return g2h<LConv>(p);  // already the guest wire layout; never dereferenced as host LConv
}
const char* langinfo_l(int item, GuestAddr locale) {
  static const char* values[] = {"",          "",         "%a %b %e %H:%M:%S %Y",
                                 "%m/%d/%y",  "%H:%M:%S", "%I:%M:%S %p",
                                 "AM",        "PM",       "Sunday",
                                 "Monday",    "Tuesday",  "Wednesday",
                                 "Thursday",  "Friday",   "Saturday",
                                 "Sun",       "Mon",      "Tue",
                                 "Wed",       "Thu",      "Fri",
                                 "Sat",       "January",  "February",
                                 "March",     "April",    "May",
                                 "June",      "July",     "August",
                                 "September", "October",  "November",
                                 "December",  "Jan",      "Feb",
                                 "Mar",       "Apr",      "May",
                                 "Jun",       "Jul",      "Aug",
                                 "Sep",       "Oct",      "Nov",
                                 "Dec"};
  if (item == 1) return mb_max(locale) == 4 ? "UTF-8" : "ANSI_X3.4-1968";
  if (item > 1 && item < 46) return values[item];
  if (item == 51) return ".";
  if (item == 53) return "^[yY]";
  if (item == 54) return "^[nN]";
  return "";
}
const char* langinfo(int item) { return langinfo_l(item, local_locale); }
const char* langinfo32(int item, GuestAddr locale) { return low_string(langinfo_l(item, locale)); }
const char* langinfo_current32(int item) { return langinfo32(item, local_locale); }
}  // namespace
void register_ctype_locale(HleLibrary& lib) {
  for (int c = -1; c < 256; ++c) {
    auto i = c + 1;
    lower_table[i] = static_cast<std::int16_t>(tolower_impl(c));
    upper_table[i] = static_cast<std::int16_t>(toupper_impl(c));
    ctype_table[i] = upper(c) * 1 | lower(c) * 2 | digit(c) * 4 | space(c) * 8 | punct(c) * 16 |
                     cntrl(c) * 32 | ((in(c, 'a', 'f') || in(c, 'A', 'F')) ? 64 : 0) | (c == ' ' ? 128 : 0);
  }
  if (process_config().isa() == GuestIsa::a32) {
    auto export_table = [&](const char* name, auto& table) {
      auto p = h2g32(g2h(low_data(std::as_bytes(std::span(table)))));
      lib.add_data(name, low_data(std::as_bytes(std::span(&p, 1))));
    };
    export_table("_ctype_", ctype_table);
    export_table("_tolower_tab_", lower_table);
    export_table("_toupper_tab_", upper_table);
  } else {
    lib.add_data("_ctype_", h2g(&ctype_ptr));
    lib.add_data("_tolower_tab_", h2g(&lower_ptr));
    lib.add_data("_toupper_tab_", h2g(&upper_ptr));
  }
  // Preserve per-call diagnostics. The wide fallbacks use only integer
  // arithmetic and immutable Unicode tables. No guest pointers or callbacks.
  const bool arm = process_config().isa() == GuestIsa::a32;
  const bool trace = census_enabled || (arm && environment::getenv("VENTURE_TRACE_A32_HLE"));
  const auto wide_call = trace ? Execution::RunLoop : Execution::InJit;
  const auto wide_locale = arm ? Execution::RunLoop : wide_call;
#define CLASS(n, i)                               \
  bind<&n>(lib, "is" #n);                         \
  bind<&n>(lib, "is" #n "_l");                    \
  bind<&wide<i>>(lib, "isw" #n, wide_call);       \
  bind<&wide<i>>(lib, "isw" #n "_l", wide_locale)
  CLASS(alnum, 1);
  CLASS(alpha, 2);
  CLASS(blank, 3);
  CLASS(cntrl, 4);
  CLASS(digit, 5);
  CLASS(graph, 6);
  CLASS(lower, 7);
  CLASS(print, 8);
  CLASS(punct, 9);
  CLASS(space, 10);
  CLASS(upper, 11);
  CLASS(xdigit, 12);
#undef CLASS
#define B(n, f) bind<&f>(lib, n)
  B("isascii", ascii);
  B("toascii", toascii_impl);
  B("tolower", tolower_impl);
  B("tolower_l", tolower_impl);
  B("toupper", toupper_impl);
  B("toupper_l", toupper_impl);
  B("_tolower", tolower_unchecked);
  B("_toupper", toupper_unchecked);
  B("wctype", wctype_impl);
  B("wctype_l", wctype_impl);
  bind_cursors<&iswctype_impl, &iswctype32>(lib, "iswctype", wide_call);
  bind<&iswctype_impl>(lib, "iswctype_l", wide_locale);
  B("wctrans", wctrans_impl);
  B("wctrans_l", wctrans_impl);
  B("towctrans", towctrans_impl);
  B("towctrans_l", towctrans_impl);
  bind<&towlower_impl>(lib, "towlower", wide_call);
  bind<&towlower_impl>(lib, "towlower_l", wide_locale);
  bind<&towupper_impl>(lib, "towupper", wide_call);
  bind<&towupper_impl>(lib, "towupper_l", wide_locale);
  B("newlocale", newlocale_impl);
  B("uselocale", uselocale_impl);
  B("freelocale", deallocate);
  B("duplocale", duplocale_impl);
  if (process_config().isa() == GuestIsa::a32) {
    B("setlocale", setlocale32);
    B("localeconv", localeconv32);
    B("nl_langinfo", langinfo_current32);
    B("nl_langinfo_l", langinfo32);
  } else {
    B("setlocale", setlocale_impl);
    B("localeconv", localeconv_impl);
    B("nl_langinfo", langinfo);
    B("nl_langinfo_l", langinfo_l);
  }
  B("__ctype_get_mb_cur_max", mb_cur_max);
#undef B
  extern void register_multibyte(HleLibrary&);
  register_multibyte(lib);
  if (!trace) register_guest_ctype(lib, arm);
}
}  // namespace venture::hle::libc
