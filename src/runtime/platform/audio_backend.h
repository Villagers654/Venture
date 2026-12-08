#pragma once
#include <miniaudio.h>
#include <string>

namespace venture::platform {
// Selects the host audio stack for a miniaudio context. Windows keeps
// miniaudio's own backends (WASAPI). Elsewhere SDL3 audio serves as a custom
// backend: PipeWire, then PulseAudio, then ALSA, in SDL's order, with its
// default devices following the system default.
void configure_audio_context(ma_context_config& config);
// The opened output's volume and mute in the host mixer, for the log: on
// Windows the endpoint's master volume and Venture's own session slider
// ("output 32%, muted; Venture's mixer slider 100%"). Empty where unknown.
std::string output_volume_state(ma_device& device);
} // namespace venture::platform
