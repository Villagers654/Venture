#pragma once
#include "core/guest.h"

namespace venture::hle::libc {
enum class ClockQuery { time, resolution };
// Same nonblocking handlers and libc errno convention as the named imports.
int query_clock(GuestIsa isa, ClockQuery query, int id, GuestAddr output);
}
