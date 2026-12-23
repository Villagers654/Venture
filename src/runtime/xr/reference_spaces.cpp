#include "xr/reference_spaces.h"
#include "common/log.h"
#include "xr/clock.h"
#include "xr/math.h"
#include <cmath>
#include <map>
#include <mutex>
#include <optional>

namespace venture::xr {
namespace {
// A gravity-aligned space's up axis has at least this much of STAGE's.
constexpr float kUprightMinUpY = 0.99f;
// A LOCAL origin further than this below the head is on the floor, not at the head.
constexpr float kLocalAtHeadMaxDropM = 0.5f;

std::mutex mutex;
// Per session, once a sample has settled it: nullopt when the host's own LOCAL and
// LOCAL_FLOOR are used, else the LOCAL origin in STAGE that replaces both (LOCAL_FLOOR
// is the floor below it). A session without an entry is measured on its next request.
std::map<XrSession, std::optional<XrPosef>> origins;
// What one sample of the host's spaces says. Not settled: it could not tell (no clock,
// LOCAL not placed against STAGE, or upright spaces while the head is not tracked, so
// LOCAL's height above the floor is unknown). That request gets the host's space and
// the next one measures again: a LOCAL_FLOOR asked for before tracking starts must not
// decide for the session that LOCAL needs no correction.
struct Sample {
  bool settled = false;
  std::optional<XrPosef> origin;
};

XrSpace create(XrSession session, XrReferenceSpaceType type, XrResult* status = nullptr) {
  XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  const auto result = xrCreateReferenceSpace(session, &info, &space);
  if (status) *status = result;
  return XR_SUCCEEDED(result) ? space : XR_NULL_HANDLE;
}

bool locate(XrSpace space, XrSpace base, XrTime time, XrSpaceLocationFlags needed, XrPosef& pose) {
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  if (!space || !base || XR_FAILED(xrLocateSpace(space, base, time, &location)) ||
      (location.locationFlags & needed) != needed)
    return false;
  pose = location.pose;
  return true;
}

// Both spaces are measured together, on the first request for either: they share
// one origin, and a host that needs one replaced is not trusted with the other.
Sample measure(XrSession session) {
  XrTime now{};
  std::int64_t monotonic{};
  if (XR_FAILED(clock_sample(&now, &monotonic))) return {};
  // LOCAL_FLOOR is absent on a host without XR_EXT_local_floor.
  XrResult stage_result{};
  const auto local = create(session, XR_REFERENCE_SPACE_TYPE_LOCAL),
             floor = create(session, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR),
             stage = create(session, XR_REFERENCE_SPACE_TYPE_STAGE, &stage_result),
             view = create(session, XR_REFERENCE_SPACE_TYPE_VIEW);
  // A host without STAGE has nothing to measure against. Other failures,
  // such as a temporary space limit, leave the next request free to retry.
  Sample sample{.settled = stage_result == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED};
  auto& origin = sample.origin;
  XrPosef local_at{}, floor_at{}, head{};
  constexpr auto placed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  // A space the host cannot place against STAGE is left as it is for this request.
  const bool has_local = locate(local, stage, now, placed, local_at),
             has_floor = locate(floor, stage, now, placed, floor_at);
  const bool tracked = locate(view, stage, now, placed, head);
  const auto up_of = [](const XrPosef& pose) { return rotate(pose.orientation, {0, 1, 0}); };
  const bool local_turned = has_local && up_of(local_at).y < kUprightMinUpY;
  if (local_turned || (has_floor && up_of(floor_at).y < kUprightMinUpY)) {
    // Settled with or without the head: this request needs an upright space now, and
    // the session's later spaces share its origin.
    sample.settled = true;
    const auto type = local_turned ? XR_REFERENCE_SPACE_TYPE_LOCAL : XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
    const auto& where = local_turned ? local_at : floor_at;
    const auto up = up_of(where);
    // Head position and heading when tracked, else the host origin's place.
    origin = tracked ? XrPosef{yaw_only(head.orientation), head.position} : XrPosef{{0, 0, 0, 1}, where.position};
    log::warn("xr", "Host reference space {} is not upright (up [{:+.2f},{:+.2f},{:+.2f}] in STAGE); the game gets "
              "STAGE at [{:.2f},{:.2f},{:.2f}] instead, and the floor below it for LOCAL_FLOOR", int(type), up.x, up.y,
              up.z, origin->position.x, origin->position.y, origin->position.z);
  } else if (has_local && tracked) {
    // Upright, and the head is seen: LOCAL's height above the floor is known.
    sample.settled = true;
    if (head.position.y - local_at.position.y > kLocalAtHeadMaxDropM) {
      // LOCAL starts at the head on a Quest. SteamVR puts it on the floor, at STAGE's origin, while
      // its seated origin is the standing one (a WMR headset; Virtual Desktop's driver with no
      // guardian), and Batman: Arkham Shadow's camera turned NaN. Such a host's LOCAL_FLOOR is
      // replaced too: SteamVR started by the game turned both over seconds after they measured
      // upright, and BodyCombat's floor-level view with them.
      origin = XrPosef{yaw_only(head.orientation), head.position};
      log::warn("xr", "Host LOCAL space is {:.2f} m below the head; the game gets STAGE at [{:.2f},{:.2f},{:.2f}] "
                "instead, and the floor below it for LOCAL_FLOOR", head.position.y - local_at.position.y,
                origin->position.x, origin->position.y, origin->position.z);
    }
  }
  for (auto s : {local, floor, stage, view})
    if (s) xrDestroySpace(s);
  return sample;
}
}  // namespace

XrQuaternionf yaw_only(XrQuaternionf q) {
  const auto forward = rotate(q, {0, 0, -1});
  const auto yaw = std::atan2(-forward.x, -forward.z);
  // Looking straight up or down has no heading; atan2(0, 0) keeps it at zero.
  return {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
}

XrReferenceSpaceCreateInfo upright_reference_space(XrSession session, XrReferenceSpaceCreateInfo info) {
  if (info.referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL &&
      info.referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR)
    return info;
  std::optional<XrPosef> origin;
  {
    std::lock_guard lock(mutex);
    if (const auto it = origins.find(session); it != origins.end()) origin = it->second;
    else if (const auto sample = measure(session); sample.settled) origin = origins.emplace(session, sample.origin).first->second;
  }
  if (origin) {
    if (info.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR) origin->position.y = 0;
    info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    info.poseInReferenceSpace = compose(*origin, info.poseInReferenceSpace);
  }
  return info;
}

void forget_reference_spaces(XrSession session) {
  std::lock_guard lock(mutex);
  origins.erase(session);
}
} // namespace venture::xr
