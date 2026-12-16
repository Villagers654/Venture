// SPDX-License-Identifier: GPL-3.0-or-later
// std::bad_array_length, which libc++abi dropped with the C++14 proposal it
// belonged to. Older libOVRPlugin builds (Resident Evil 4's) still import its
// destructor, type info and vtable from libvrapi.so, as Meta's exported them,
// and the linker refuses the whole plugin over one missing symbol. Defined as
// libc++abi defined it: a bad_alloc that names itself.
#include <new>

namespace std {
class __attribute__((visibility("default"))) bad_array_length : public bad_alloc {
 public:
  bad_array_length() noexcept;
  ~bad_array_length() override;
  const char* what() const noexcept override;
};
bad_array_length::bad_array_length() noexcept = default;
bad_array_length::~bad_array_length() = default;
const char* bad_array_length::what() const noexcept { return "bad_array_length"; }
}  // namespace std
