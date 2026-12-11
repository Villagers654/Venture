#include "xr/clock.h"
#include "xr/clock_offset.h"
#include "core/wait.h"
#include <limits>
namespace venture::xr {
namespace {
ClockOffset clock_offset;
XrResult offset(std::int64_t *out) {
  return XrResult(clock_offset.get(monotonic_ns(), [](std::int64_t *time, std::int64_t *mono) {
    XrTime xr = 0;
    const auto r = clock_sample(&xr, mono);
    *time = xr;
    return int(r);
  }, out));
}
bool add(std::int64_t a, std::int64_t b, std::int64_t *out) {
  if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
      (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b))
    return false;
  *out = a + b;
  return true;
}
} // namespace
XrResult monotonic_to_time(std::int64_t ns, XrTime *out) {
  if (!out)
    return XR_ERROR_VALIDATION_FAILURE;
  std::int64_t off = 0;
  if (const auto result = offset(&off); XR_FAILED(result))
    return result;
  return add(ns, off, out) && *out > 0 ? XR_SUCCESS : XR_ERROR_TIME_INVALID;
}
XrResult time_to_monotonic(XrTime time, std::int64_t *out) {
  if (!out)
    return XR_ERROR_VALIDATION_FAILURE;
  if (time <= 0)
    return XR_ERROR_TIME_INVALID;
  std::int64_t off = 0;
  if (const auto result = offset(&off); XR_FAILED(result))
    return result;
  return add(time, -off, out) ? XR_SUCCESS : XR_ERROR_TIME_INVALID;
}
} // namespace venture::xr
