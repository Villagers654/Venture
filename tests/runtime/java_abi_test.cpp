#include <doctest/doctest.h>

#include <bit>
#include <thread>

#include "core/a32_types.h"
#include "fake_cpu.h"
#include "java/abi.h"
#include "java/internal.h"

using namespace venture;
using namespace venture::java;
TEST_CASE("JNI descriptors reject malformed input and preserve JVM widths") {
  auto d = Descriptor::parse("(ZBCSIJFDLjava/lang/Object;[[I)V");
  CHECK(d.parameters.size() == 10);
  CHECK(d.parameters[8] == Type::Object);
  CHECK(d.result == Type::Void);
  for (auto bad : {"", "V", "(V)V", "([V)V", "(I)", "()VV", "(L;)V", "(Ljava.lang.String;)V", "(I)Vx"})
    CHECK_THROWS_AS(Descriptor::parse(bad), std::invalid_argument);
  CHECK(Descriptor::parse("(JLandroid/view/MotionEvent;IIIIIJJIIIIIIFF)Z").parameters.size() == 17);
}
TEST_CASE("A @CriticalNative guest native gets its parameters without JNIEnv* and jclass") {
  // Host Win64 call of (II)I and (IJFD)V: JNIEnv*, jclass, then the parameters.
  HostArguments host;
  host.gp = {0x1000, 0x2000, 7, 9, 0, 0};
  const auto normal = native_arguments(Descriptor::parse("(II)I"), host, HostAbi::Win64, 0xe000);
  CHECK(normal.integers == std::vector<std::uint64_t>{0xe000, 0x2000, 7, 9});
  const auto critical = native_arguments(Descriptor::parse("(II)I"), host, HostAbi::Win64, 0xe000, true);
  CHECK(critical.integers == std::vector<std::uint64_t>{7, 9});
  std::uint64_t spill[]{std::bit_cast<std::uint64_t>(2.5)};
  host.gp = {0x1000, 0x2000, 3, 0, 0, 0};
  host.fp[3] = std::bit_cast<std::uint32_t>(1.5f);
  host.stack = spill;
  const auto mixed = native_arguments(Descriptor::parse("(IFD)V"), host, HostAbi::Win64, 0xe000, true);
  CHECK(mixed.integers == std::vector<std::uint64_t>{3});
  REQUIRE(mixed.doubles.size() == 2);
  CHECK(std::bit_cast<std::uint64_t>(mixed.doubles[0]) == std::bit_cast<std::uint32_t>(1.5f));
  CHECK(mixed.doubles[1] == 2.5);
}
TEST_CASE("AAPCS64 host natives take eight integer registers before the stack") {
  // (IIIIIIIJD)V from a Linux AArch64 JVM: JNIEnv*, jclass and six parameters in
  // x0-x7, the seventh and the long on the stack, the double in d0.
  HostArguments host;
  host.gp = {0x1000, 0x2000, 1, 2, 3, 4, 5, 6};
  host.fp[0] = std::bit_cast<std::uint64_t>(0.5);
  std::uint64_t spill[]{7, 0x1122334455667788ull};
  host.stack = spill;
  const auto d = Descriptor::parse("(IIIIIIIJD)V");
  const auto out = native_arguments(d, host, HostAbi::Aapcs64, 0xe000);
  CHECK(out.integers == std::vector<std::uint64_t>{0xe000, 0x2000, 1, 2, 3, 4, 5, 6});
  CHECK(out.stack == std::vector<std::uint64_t>{7, 0x1122334455667788ull});
  REQUIRE(out.doubles.size() == 1);
  CHECK(out.doubles[0] == 0.5);
  // System V reads the same call with six integer registers: x6/x7 are not arguments there.
  std::uint64_t sysv_spill[]{5, 6, 7, 0x1122334455667788ull};
  host.stack = sysv_spill;
  const auto sysv = native_arguments(d, host, HostAbi::SysV, 0xe000);
  CHECK(sysv.integers == out.integers);
  CHECK(sysv.stack == out.stack);
  CHECK(host_gp_registers(HostAbi::Aapcs64) == 8);
  CHECK(host_gp_registers(HostAbi::SysV) == 6);
}
TEST_CASE("JNI mangling round-trips escaped underscores, arrays, Unicode and empty overloads") {
  std::u16string owner = u"com/example/Cl_ass\u03bb";
  std::u16string name = u"foo_bar\U0001F600";
  std::u16string params = u"J[Ljava/lang/String;[[I";
  auto n = demangle(native_name(owner, name, params));
  CHECK(n.owner == owner);
  CHECK(n.method == name);
  CHECK(n.parameters == params);
  CHECK(demangle(native_name(owner, u"method")).parameters == std::nullopt);
  CHECK(demangle(native_name(owner, u"method", u"")).parameters == u"");
  auto leading = demangle(native_name(u"p/_Cls", u"_method", u"[I"));
  CHECK(leading.owner == u"p/_Cls");
  CHECK(leading.method == u"_method");
  CHECK(leading.parameters == u"[I");
  auto short_leading = demangle(native_name(u"p/_Cls", u"_method"));
  CHECK(short_leading.method == u"_method");
  CHECK(mangle(u"a_b/[;") == "a_1b__3_2");
  CHECK(from_modified_utf8(to_modified_utf8(name)) == name);
  CHECK_THROWS(demangle("Java_bad"));
  CHECK_THROWS(unescape("_0ab"));
}
TEST_CASE("JNI method metadata remains valid through repeated registration") {
  static int token;
  auto id = reinterpret_cast<jmethodID>(&token);
  CHECK_THROWS_AS(method_info(nullptr), std::invalid_argument);
  remember_method(id, "(IJ)V", false);
  auto original = method_info(id);
  remember_method(id, "()I", true);
  auto updated = method_info(id);
  CHECK(original->descriptor.parameters.size() == 2);
  CHECK(original->descriptor.result == Type::Void);
  CHECK_FALSE(original->is_static);
  CHECK(updated->descriptor.parameters.empty());
  CHECK(updated->descriptor.result == Type::Int);
  CHECK(updated->is_static);
}
TEST_CASE("JNI method updates reach warm threads and preserve in-flight metadata") {
  static std::uint64_t tokens[65];
  const auto id = reinterpret_cast<jmethodID>(&tokens[0]);
  const auto other = reinterpret_cast<jmethodID>(&tokens[64]);
  remember_method(id, "(Ljava/lang/String;)V", true);
  const auto original = method_info(id);
  REQUIRE(original->redirect == LoadRedirect::None);
  std::thread publisher([&] {
    remember_method(id, "(Ljava/lang/String;)V", true, LoadRedirect::Library);
  });
  publisher.join();
  const auto updated = method_info(id);
  CHECK(updated->redirect == LoadRedirect::Library);
  CHECK(original->redirect == LoadRedirect::None);
  remember_method(other, "()J", false);
  CHECK(method_info(other)->descriptor.result == Type::Long);
  CHECK(method_info(id)->redirect == LoadRedirect::Library);
  CHECK_THROWS_AS(remember_method(id, "(I)", false), std::invalid_argument);
  CHECK(method_info(id)->signature == "(Ljava/lang/String;)V");
  remember_method(id, "()I", false);
  CHECK(method_info(id)->descriptor.result == Type::Int);
  CHECK_FALSE(method_info(id)->is_static);
  CHECK(updated->descriptor.parameters.size() == 1);
  CHECK(updated->is_static);
}
TEST_CASE("JNI argument arrays are copied into caller-owned storage of the exact parameter count") {
  test::FakeCpu cpu;
  hle::FunctionInfo info;
  hle::CallContext ctx(cpu, info, {});
  hle::ArgCursor cursor(ctx);
  std::array<jvalue, 2> source{}, out{};
  source[0].j = 123;
  source[1].d = 4.5;
  cpu.xs[0] = h2g(source.data());
  const auto d = Descriptor::parse("(JD)V");
  CHECK_THROWS_AS(read_arguments(d, cursor, ArgumentForm::Array, {}), std::invalid_argument);
  read_arguments(d, cursor, ArgumentForm::Array, out);
  out[0].j = 999;
  CHECK(source[0].j == 123);
  CHECK(out[1].d == 4.5);
  CHECK_THROWS_AS(read_arguments(d, cursor, ArgumentForm::Array, out), std::invalid_argument);
  CHECK_NOTHROW(read_arguments(Descriptor::parse("()V"), cursor, ArgumentForm::Array, {}));
}
TEST_CASE("JNI AArch32 register arguments retain aligned pairs in caller-owned storage") {
  test::FakeCpu cpu;
  cpu.xs = {42, 999, 0x76543210, 0x12345678};
  hle::a32::ArgCursor32 cursor(cpu);
  const auto d = Descriptor::parse("(IJ)V");
  std::array<jvalue, 2> out;
  CHECK_THROWS_AS(read_arguments32(d, cursor, ArgumentForm::Ellipsis, {}), std::invalid_argument);
  read_arguments32(d, cursor, ArgumentForm::Ellipsis, out);
  CHECK(out[0].i == 42);
  CHECK(out[1].j == 0x1234567876543210);
}
TEST_CASE("JNI variadic decoder handles independent register exhaustion and ordered mixed spills") {
  test::FakeCpu cpu;
  // 3 fixed GPR args, then 10 pairs of long/float. Float is promoted to double.
  std::uint64_t stack[32]{};
  unsigned spilled = 0;
  for (unsigned i = 0; i < 10; ++i) {
    if (i < 5)
      cpu.xs[3 + i] = 100 + i;
    else
      stack[spilled++] = 100 + i;
    auto bits = std::bit_cast<std::uint64_t>(i + 0.25);
    if (i < 8)
      cpu.vs[i].lo = bits;
    else
      stack[spilled++] = bits;
  }
  cpu.use_stack(stack);
  hle::FunctionInfo info;
  hle::CallContext ctx(*reinterpret_cast<GuestThread*>(&cpu), cpu, info);
  hle::ArgCursor cursor(ctx);
  for (int i = 0; i < 3; ++i) cursor.next_gpr();
  std::array<jvalue, 20> values;
  read_arguments(Descriptor::parse("(JFJFJFJFJFJFJFJFJFJF)V"), cursor, ArgumentForm::Ellipsis, values);
  for (unsigned i = 0; i < 10; ++i) {
    CHECK(values[2 * i].j == 100 + i);
    CHECK(values[2 * i + 1].f == doctest::Approx(i + 0.25));
  }
}
TEST_CASE("JNI va_list uses signed offsets, 16-byte FP saves and shared spill cursor") {
  test::FakeCpu cpu;
  std::uint64_t gp[2] = {11, 12},
                vr[4] = {std::bit_cast<std::uint64_t>(1.25), 0, std::bit_cast<std::uint64_t>(2.25), 0};
  std::uint64_t stack[2] = {13, std::bit_cast<std::uint64_t>(3.25)};
  hle::GuestVaListStruct list{h2g(stack), h2g(gp + 2), h2g(vr + 4), -16, -32};
  cpu.xs[0] = h2g(&list);
  hle::FunctionInfo info;
  hle::CallContext ctx(*reinterpret_cast<GuestThread*>(&cpu), cpu, info);
  hle::ArgCursor cursor(ctx);
  std::array<jvalue, 6> values;
  read_arguments(Descriptor::parse("(JFJFJF)V"), cursor, ArgumentForm::VaList, values);
  for (int i = 0; i < 3; ++i) {
    CHECK(values[i * 2].j == 11 + i);
    CHECK(values[i * 2 + 1].f == doctest::Approx(i + 1.25));
  }
  CHECK(list.gr_offs == -16);
  CHECK(list.vr_offs == -32);
}
TEST_CASE("JNI argument cursors leave the already validated environment register alone") {
  struct CountingCpu : test::FakeCpu {
    mutable int env_reads = 0;
    std::uint64_t x(int i) const override {
      if (i == 0) ++env_reads;
      return FakeCpu::x(i);
    }
  } cpu;
  cpu.xs = {1, 2, 3, 4, 5, 6, 7, 8};
  cpu.vs[0].lo = std::bit_cast<std::uint64_t>(1.25);
  std::uint64_t stack[] = {9};
  cpu.use_stack(stack);
  hle::FunctionInfo info;
  hle::CallContext ctx(cpu, info, {});
  auto a64 = hle::ArgCursor::after_first_gpr(ctx);
  CHECK(a64.gprs_used() == 1);
  CHECK(a64.next_double() == 1.25);
  for (unsigned i = 2; i <= 9; ++i) CHECK(a64.next_gpr() == i);
  auto a32 = hle::a32::ArgCursor32::after_first_gpr(cpu);
  CHECK(a32.registers_used() == 1);
  CHECK(a32.word() == 2);
  CHECK(a32.pair() == (4ull << 32 | 3ull));
  CHECK(a32.stack_address() == cpu.sp());
  auto aligned = hle::a32::ArgCursor32::after_first_gpr(cpu);
  CHECK(aligned.pair() == (4ull << 32 | 3ull));
  CHECK(aligned.registers_used() == 4);
  CHECK(cpu.env_reads == 0);
}
