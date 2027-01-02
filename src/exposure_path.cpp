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

struct Bin {
    double weight = 0;
    Vec2 weightedPosition;
};

// Integrate the shutter curve over a time interval measured from the newest
// event. This retains the weight of slow and stationary portions of the path.
double exposureWeight(double age0, double age1, double exposure, double exponent) {
    const double a = 1.0 - std::clamp(age0 / exposure, 0.0, 1.0);
    const double b = 1.0 - std::clamp(age1 / exposure, 0.0, 1.0);
    return exposure / (exponent + 1.0) *
           (std::pow(a, exponent + 1.0) - std::pow(b, exponent + 1.0));
}

void addContribution(Bin& bin, const Segment& segment, double from, double to,
                     double exposure, double exponent) {
    const double weight = exposureWeight(segment.age + segment.duration * from,
                                         segment.age + segment.duration * to, exposure, exponent);
    if (weight <= 0)
        return;
    const double midpoint = (from + to) * 0.5;
    bin.weight += weight;
    bin.weightedPosition.x += weight * (segment.head.x + (segment.tail.x - segment.head.x) * midpoint);
    bin.weightedPosition.y += weight * (segment.head.y + (segment.tail.y - segment.head.y) * midpoint);
}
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
        if (!std::isfinite(length) || !std::isfinite(duration) || duration <= 0)
            continue;
        if (length > maxJump)
            break;
        const double fraction = length > 0 ? std::min(1.0, remaining / length) : 1.0;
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
    std::vector<Bin> bins(count);
    double start = 0;
    for (const auto& segment : segments) {
        if (segment.length <= 1e-12) {
            const auto index = std::min(count - 1, static_cast<std::size_t>(start / spacing));
            addContribution(bins[index], segment, 0, 1, exposureSeconds, fadeExponent);
            continue;
        }
        const double finish = start + segment.length;
        const auto first = std::min(count - 1, static_cast<std::size_t>(start / spacing));
        const auto last = std::min(count - 1, static_cast<std::size_t>(finish / spacing));
        for (std::size_t i = first; i <= last; ++i) {
            const double lo = std::clamp((i * spacing - start) / segment.length, 0.0, 1.0);
            const double hi = std::clamp(((i + 1) * spacing - start) / segment.length, 0.0, 1.0);
            if (hi > lo)
                addContribution(bins[i], segment, lo, hi, exposureSeconds, fadeExponent);
        }
        start = finish;
    }

    result.reserve(count);
    // Bins are measured from the head. Return the oldest first.
    for (auto it = bins.rbegin(); it != bins.rend(); ++it) {
        if (it->weight > 0)
            result.push_back({it->weightedPosition.x / it->weight, it->weightedPosition.y / it->weight, it->weight});
    }
    return result;
}

} // namespace hcb
