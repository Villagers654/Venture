#pragma once
#include "hle/vrapi/abi.h"

namespace venture::hle::vrapi::remote_emulation {
// Once per submitted frame, outside VrApi's lock: turns the controllers into a
// Gear VR headset's touchpad taps and swipes and back key, for apps built
// before Quest support that left remote emulation on.
void frame(abi::Mobile *mobile);
} // namespace venture::hle::vrapi::remote_emulation
