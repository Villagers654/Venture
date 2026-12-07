#pragma once
// Foveated rendering: games' eye passes shade fewer fragments away from where
// the user looks (eye-tracked) or away from the lens centre (fixed).
//
// The shape follows Meta's foveation (XR_FB_foveation_configuration, Quest's
// fixed and eye-tracked foveation): full resolution in the middle, half and
// then quarter resolution (2x2 fragments) towards the edges, with Low, Medium
// and High levels that shrink the full-resolution region. Venture defines the
// regions by angle from the centre (eccentricity), so they cover the same
// part of the view at any eye resolution and field of view. Eye-tracked
// regions are smaller: they follow the gaze, so only the gaze error and
// latency (about 50 ms on Quest Pro) need margin.
//
// This file holds the pattern only; gfx/foveation_vulkan.h applies it to the
// game's render passes as a shading-rate attachment (VK_KHR_fragment_shading_rate,
// desktop GPUs) or a fragment density map (VK_EXT_fragment_density_map, the
// Steam Frame's Adreno).
#include <cstdint>
#include <span>
#include <string_view>

namespace venture::gfx::foveation {
// VENTURE_FOVEATION = dynamic | fixed | off
//   dynamic (the launcher's "Foveated rendering" Dynamic, the default, also
//   when unset) is eye-tracked when the headset reports eye tracking, else off. fixed centres
//   the pattern on the lens; off renders everything at full resolution.
enum class Mode { dynamic, fixed, off };
Mode parse_mode(std::string_view value);
const char* mode_name(Mode mode);

// XR_FB_foveation_configuration's levels.
enum class Level : std::uint8_t { none, low, medium, high };
// The level Venture renders at, whatever the game asked for (XR_FB_foveation
// profiles, VrApi's foveation level): High while the gaze drives the pattern,
// whose regions follow the eye so the coarse ones stay where acuity is low
// (Meta's eye-tracked foveation runs at High), and Medium, Meta's recommended
// balance, for the fixed pattern around the lens centre, which the eye moves
// across. Foveation is Venture's own setting: a game's fixed foveation (often
// a Quest tuning) neither replaces Venture's eye-tracked or fixed pattern nor
// turns it off, and with the setting off nothing is foveated.
// VENTURE_FOVEATION_FIXED_LEVEL and VENTURE_FOVEATION_DYNAMIC_LEVEL = low |
// medium | high (the launcher's "Foveation strength" for each mode) replace
// those: the dynamic level while the gaze drives the pattern, the fixed level
// otherwise (Fixed, and Dynamic without a known gaze). none keeps the default.
Level effective_level(Level requested, bool eye_tracked, Level fixed = Level::none, Level dynamic = Level::none);
// none for anything else.
Level parse_level(std::string_view value);

// Fragment sizes the pattern uses: 1x1, 2x1 and 1x2 (radial), 2x2, 4x2 and
// 2x4 (radial), 4x4. Every GPU with shading-rate attachments takes up to 2x2
// (VK_KHR_fragment_shading_rate's required rates); where it lacks a larger one
// (many take no 4-pixel side, and multisampled passes often stop at 2x2) the
// GPU uses the largest it has that fits inside, so the same map works on all.
// A density map expresses them as densities 1, 0.5 and 0.25.
enum class Rate : std::uint8_t { full, half_x, half_y, quarter, eighth_x, eighth_y, sixteenth };

// One eye's projection, as XrFovf: angles in radians from the view axis,
// left and down negative.
struct Fov {
  float left = -0.8f, right = 0.8f, up = 0.8f, down = -0.8f;
};
// Where the pattern is centred, as a direction in the eye's view space (x
// right, y up, z forward is -1). Fixed foveation looks straight ahead.
struct Centre {
  float x = 0, y = 0, z = -1;
};

struct Pattern {
  Level level = Level::medium;
  bool eye_tracked = false;
  // XR_FB_foveation_configuration's verticalOffset: the fixed pattern's
  // centre moves up by this many degrees ("High Top" games keep the upper
  // view sharper). Ignored when eye-tracked.
  float vertical_offset_degrees = 0;
};
// Angles (degrees from the centre) where the half-, quarter-, eighth- and
// sixteenth-rate regions begin; 180 means never.
struct Regions {
  float half = 180, quarter = 180, eighth = 180, sixteenth = 180;
};
Regions regions(const Pattern& pattern);

// The rate at a point of the eye image: u and v in 0..1 from the image's top
// left, v down.
Rate rate_at(const Pattern& pattern, const Fov& fov, const Centre& centre, float u, float v);
// rate_at for many points of one view: the tangents, centre and region
// cosines worked out once, so a map refills every frame (a gaze-following
// map changes as often as the gaze) for a few microseconds per thousand texels.
class RateField {
 public:
  RateField(const Pattern& pattern, const Fov& fov, const Centre& centre);
  Rate at(float u, float v) const;

 private:
  bool none_ = true;
  float tl_ = 0, tr_ = 0, tu_ = 0, td_ = 0;
  float cx_ = 0, cy_ = 0, cz_ = -1;  // unit length
  float ox_ = 0, oy_ = 0;            // the centre on the z = -1 plane
  float half_cos_ = 1, quarter_cos_ = 1, eighth_cos_ = -1, sixteenth_cos_ = -1;
};

// VK_KHR_fragment_shading_rate's attachment encoding of a rate:
// (log2(width) << 2) | log2(height).
std::uint8_t shading_rate_value(Rate rate);
// The finer of two encoded rates on each axis: where views overlap, no axis
// gets coarser than either view asks.
constexpr std::uint8_t finer_rate(std::uint8_t a, std::uint8_t b) {
  const unsigned w = (a >> 2) < (b >> 2) ? (a >> 2) : (b >> 2), h = (a & 3) < (b & 3) ? (a & 3) : (b & 3);
  return std::uint8_t(w << 2 | h);
}
// VK_EXT_fragment_density_map's R8G8_UNORM density of a rate (x, y).
void density_value(Rate rate, std::uint8_t& x, std::uint8_t& y);
// The density (R8 UNORM) whose fragment size is 2^log2_size pixels.
std::uint8_t density_of(unsigned log2_size);

// Fills a width x height map whose texels each cover texel_width x
// texel_height pixels of a framebuffer_width x framebuffer_height eye image.
// Shading-rate maps take one byte per texel; density maps two (R8G8).
void fill_shading_rates(std::span<std::uint8_t> out, std::uint32_t width, std::uint32_t height,
                        std::uint32_t texel_width, std::uint32_t texel_height, std::uint32_t framebuffer_width,
                        std::uint32_t framebuffer_height, const Pattern& pattern, const Fov& fov,
                        const Centre& centre);
void fill_densities(std::span<std::uint8_t> out, std::uint32_t width, std::uint32_t height, const Pattern& pattern,
                    const Fov& fov, const Centre& centre);

// The share of the eye image's fragments a map shades (1 at full rate), for
// the log and tests.
float shaded_fraction(std::span<const std::uint8_t> shading_rates);
}  // namespace venture::gfx::foveation
