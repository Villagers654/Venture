#pragma once
#include "xr/api.h"
#include <cmath>
namespace venture::xr {
inline XrQuaternionf multiply(XrQuaternionf a, XrQuaternionf b) {
  return {
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline XrQuaternionf inverse(XrQuaternionf q) { return {-q.x, -q.y, -q.z, q.w}; }
inline XrVector3f rotate(XrQuaternionf q, XrVector3f v) {
  // Expand q * (v, 0) * conjugate(q) without the zero products. Keep the
  // order of the two multiplications and the scale of non-unit quaternions.
  const float x = q.w * v.x + q.y * v.z - q.z * v.y;
  const float y = q.w * v.y - q.x * v.z + q.z * v.x;
  const float z = q.w * v.z + q.x * v.y - q.y * v.x;
  const float dot = q.x * v.x + q.y * v.y + q.z * v.z;
  return {dot * q.x + x * q.w - y * q.z + z * q.y,
          dot * q.y + x * q.z + y * q.w - z * q.x,
          dot * q.z - x * q.y + y * q.x + z * q.w};
}
inline XrPosef compose(XrPosef a, XrPosef b) {
  auto p = rotate(a.orientation, b.position);
  return {multiply(a.orientation, b.orientation),
          {a.position.x + p.x, a.position.y + p.y, a.position.z + p.z}};
}
inline XrPosef inverse(XrPosef p) {
  auto q = inverse(p.orientation);
  return {q, rotate(q, {-p.position.x, -p.position.y, -p.position.z})};
}
inline float length(XrVector3f v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
} // namespace venture::xr
