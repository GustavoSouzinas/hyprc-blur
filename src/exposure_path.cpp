#include "exposure_path.hpp"

#include <algorithm>
#include <cmath>

namespace hcb {
namespace {
struct Segment {
    Vec2 head;
    Vec2 tail;
    double length;
    double duration;
    double age;
};
}

std::vector<RasterPoint> sampleExposurePath(const std::vector<MotionPoint>& history,
                                           double scale, double maxLength,
                                           double exposureSeconds, double fadeExponent) {
    std::vector<RasterPoint> result;
    if (history.size() < 2 || !std::isfinite(scale) || !std::isfinite(maxLength) ||
        !std::isfinite(exposureSeconds) || !std::isfinite(fadeExponent) ||
        scale <= 0 || maxLength <= 0 || exposureSeconds <= 0 || fadeExponent <= 0)
        return result;

    const auto end = history.back().time;
    const double maxJump = std::max(240.0, maxLength * 3.0) * scale;
    double remaining = std::max(1.0, maxLength * scale);
    double totalLength = 0;
    std::vector<Segment> segments;
    for (std::size_t i = history.size() - 1; i > 0; --i) {
        const auto& a = history[i - 1];
        const auto& b = history[i];
        const double duration = std::chrono::duration<double>(b.time - a.time).count();
        const Vec2 delta{(a.position.x - b.position.x) * scale, (a.position.y - b.position.y) * scale};
        const double length = std::hypot(delta.x, delta.y);
        if (!std::isfinite(length) || !std::isfinite(duration) || duration <= 0 || length <= 0.0001)
            continue;
        if (length > maxJump)
            break;
        const double fraction = std::min(1.0, remaining / length);
        const double kept = length * fraction;
        const Vec2 head{b.position.x * scale, b.position.y * scale};
        const Vec2 tail{head.x + delta.x * fraction, head.y + delta.y * fraction};
        const double age = std::max(0.0, std::chrono::duration<double>(end - b.time).count());
        segments.push_back({head, tail, kept, duration * fraction, age});
        totalLength += kept;
        remaining -= kept;
        if (fraction < 1 || remaining <= 0.001)
            break;
    }
    if (segments.empty() || !std::isfinite(totalLength) || totalLength <= 0)
        return result;

    const auto count = static_cast<std::size_t>(std::clamp(std::ceil(totalLength / 0.75), 1.0,
                                                         static_cast<double>(MAX_EXPOSURE_SAMPLES)));
    const double spacing = totalLength / static_cast<double>(count);
    result.reserve(count);
    std::size_t segmentIndex = 0;
    double segmentStart = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const double distance = (static_cast<double>(i) + 0.5) * spacing;
        while (segmentIndex + 1 < segments.size() &&
               distance > segmentStart + segments[segmentIndex].length) {
            segmentStart += segments[segmentIndex].length;
            ++segmentIndex;
        }
        const auto& segment = segments[segmentIndex];
        const double fraction = std::clamp((distance - segmentStart) / segment.length, 0.0, 1.0);
        const double age = segment.age + segment.duration * fraction;
        const double fade = std::pow(1.0 - std::clamp(age / exposureSeconds, 0.0, 1.0), fadeExponent);
        const double weight = spacing * segment.duration / segment.length * fade;
        if (weight <= 1e-7)
            continue;
        result.push_back({segment.head.x + (segment.tail.x - segment.head.x) * fraction,
                          segment.head.y + (segment.tail.y - segment.head.y) * fraction, weight});
    }
    std::reverse(result.begin(), result.end());
    return result;
}

} // namespace hcb
