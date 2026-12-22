#pragma once
#include "xr/api.h"
namespace venture::xr {
// The host reference space to create for a LOCAL or LOCAL_FLOOR request. Both
// are gravity-aligned in OpenXR, as on every Quest; SteamVR without a room
// setup returns them upside down against STAGE (the head's up axis is -Y,
// Batman: Arkham Shadow's camera turned NaN). Such a host's LOCAL becomes STAGE
// at the head (yaw only) as measured on first use, LOCAL_FLOOR the floor below
// it. A host LOCAL on the floor (SteamVR on WMR, or with Virtual Desktop's
// driver) also becomes STAGE at the head, and its LOCAL_FLOOR the floor below:
// SteamVR turned both over after they had measured upright. One measurement
// decides for both types and the rest of the session; a request made while
// the host's spaces are upright but the head is not tracked yet gets the
// host's space, and the next request measures again.
// Other types and hosts are returned unchanged.
XrReferenceSpaceCreateInfo upright_reference_space(XrSession, XrReferenceSpaceCreateInfo);
void forget_reference_spaces(XrSession);
// The yaw-only, upright part of an orientation (its forward axis kept).
XrQuaternionf yaw_only(XrQuaternionf);
} // namespace venture::xr
