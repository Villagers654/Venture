// SPDX-License-Identifier: GPL-3.0-or-later
// Meta Spatial SDK links these six LIBHZOS_BASE entry points even when the
// headset has no Horizon audio service. Return an error before accessing any
// caller arguments. No stream is created and no audio is consumed here.
#define UNAVAILABLE(name) __attribute__((visibility("default"))) int name(void) { return -1; }

UNAVAILABLE(HzSpatialAudioStreamObject_create)
UNAVAILABLE(HzSpatialAudioStreamObject_executeParameters)
UNAVAILABLE(HzSpatialAudioStreamObject_destroy)
UNAVAILABLE(HzSpatialAudioStreamAmbisonic_create)
UNAVAILABLE(HzSpatialAudioStreamAmbisonic_executeParameters)
UNAVAILABLE(HzSpatialAudioStreamAmbisonic_destroy)
