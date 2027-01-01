#pragma once

#include "blur_rasterizer.hpp"
#include "motion_history.hpp"

namespace hcb {

inline constexpr std::size_t MAX_EXPOSURE_SAMPLES = 192;

// Samples a chronological pointer history in output pixels, oldest first.
// The result is bounded even when the input contains many short segments.
std::vector<RasterPoint> sampleExposurePath(const std::vector<MotionPoint>& history,
                                           double scale, double maxLength,
                                           double exposureSeconds, double fadeExponent);

} // namespace hcb
