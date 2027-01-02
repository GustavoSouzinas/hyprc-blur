#include "motion_history.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace hcb {
namespace {

double length(Vec2 v) {
    return std::hypot(v.x, v.y);
}

Vec2 subtract(Vec2 a, Vec2 b) {
    return {a.x - b.x, a.y - b.y};
}

Vec2 add(Vec2 a, Vec2 b) {
    return {a.x + b.x, a.y + b.y};
}

Vec2 multiply(Vec2 v, double scalar) {
    return {v.x * scalar, v.y * scalar};
}

double clamp01(double value) {
    return std::clamp(value, 0.0, 1.0);
}

double safeFinite(double value, double fallback) {
    return std::isfinite(value) ? value : fallback;
}

} // namespace

BlurConfig sanitizeBlurConfig(BlurConfig config) noexcept {
    config.samples = std::clamp<std::size_t>(config.samples, 2, 64);

    if (config.exposure.count() < 1)
        config.exposure = std::chrono::milliseconds{1};
    else if (config.exposure.count() > 1000)
        config.exposure = std::chrono::milliseconds{1000};

    if (config.fadeTime.count() < 1)
        config.fadeTime = config.exposure;
    else if (config.fadeTime.count() > 2000)
        config.fadeTime = std::chrono::milliseconds{2000};

    const auto minRetention = std::max(config.exposure, config.fadeTime);
    if (config.historyRetention < minRetention)
        config.historyRetention = minRetention;
    if (config.historyRetention.count() > 3000)
        config.historyRetention = std::chrono::milliseconds{3000};

    config.minSpeed = std::clamp(safeFinite(config.minSpeed, 120.0), 0.0, 20000.0);
    config.fullSpeed = std::clamp(safeFinite(config.fullSpeed, 1600.0), config.minSpeed + 1.0, 40000.0);
    config.maxLength = std::clamp(safeFinite(config.maxLength, 80.0), 0.0, 512.0);
    config.opacity = std::clamp(safeFinite(config.opacity, 0.85), 0.0, 16.0);
    config.oldSampleFade = std::clamp(safeFinite(config.oldSampleFade, 1.6), 0.1, 8.0);
    config.stationaryEpsilon = std::clamp(safeFinite(config.stationaryEpsilon, 0.25), 0.0, 64.0);
    config.gaussianSigma = std::clamp(safeFinite(config.gaussianSigma, 2.0), 0.0, 16.0);
    return config;
}

MotionHistory::MotionHistory(BlurConfig config) {
    setConfig(config);
}

void MotionHistory::setConfig(const BlurConfig& config) {
    if (!std::isfinite(config.minSpeed) || !std::isfinite(config.fullSpeed) ||
        !std::isfinite(config.maxLength) || !std::isfinite(config.opacity) ||
        !std::isfinite(config.oldSampleFade) || !std::isfinite(config.stationaryEpsilon) ||
        !std::isfinite(config.gaussianSigma))
        throw std::invalid_argument("blur configuration values must be finite");
    if (config.samples < 2 || config.samples > 64)
        throw std::invalid_argument("samples must be between 2 and 64");
    if (config.exposure.count() <= 0 || config.fadeTime.count() <= 0)
        throw std::invalid_argument("exposure and fadeTime must be > 0");
    if (config.historyRetention < std::max(config.exposure, config.fadeTime))
        throw std::invalid_argument("historyRetention must be >= max(exposure, fadeTime)");
    if (config.minSpeed < 0.0 || config.fullSpeed <= config.minSpeed)
        throw std::invalid_argument("fullSpeed must be greater than minSpeed >= 0");
    if (config.maxLength < 0.0 || config.opacity < 0.0 || config.opacity > 16.0)
        throw std::invalid_argument("maxLength/opacity gain is out of range (opacity must be <= 16)");
    if (config.oldSampleFade <= 0.0 || config.stationaryEpsilon < 0.0 || config.gaussianSigma < 0.0 || config.gaussianSigma > 16.0)
        throw std::invalid_argument("fade, stationary epsilon, or Gaussian sigma is out of range");

    m_config = config;
    if (!m_points.empty())
        prune(m_points.back().time);
}

const BlurConfig& MotionHistory::config() const noexcept {
    return m_config;
}

void MotionHistory::push(Vec2 position, TimePoint time) {
    if (!std::isfinite(position.x) || !std::isfinite(position.y))
        return;

    // Input timestamps are expected to be monotonic. Ignore duplicate or older
    // timestamps rather than letting a bad sample poison velocity calculations.
    if (!m_points.empty() && time <= m_points.back().time)
        return;

    m_points.push_back({position, time});
    prune(time);
}

void MotionHistory::clear() noexcept {
    m_points.clear();
}

void MotionHistory::prune(TimePoint now) {
    const auto cutoff = now - m_config.historyRetention;
    while (m_points.size() > 2 && m_points[1].time < cutoff)
        m_points.pop_front();

    // Bound memory even if input events arrive at an unexpectedly high rate.
    constexpr std::size_t MAX_HISTORY_POINTS = 512;
    while (m_points.size() > MAX_HISTORY_POINTS)
        m_points.pop_front();
}

Vec2 MotionHistory::positionAt(TimePoint time) const {
    return interpolate(time);
}

std::vector<MotionPoint> MotionHistory::pointsBetween(TimePoint from, TimePoint to) const {
    std::vector<MotionPoint> result;
    if (m_points.empty() || to < from)
        return result;

    const TimePoint begin = std::max(from, m_points.front().time);
    const TimePoint end = std::max(begin, to);
    result.push_back({interpolate(begin), begin});

    for (const auto& point : m_points) {
        if (point.time > begin && point.time < end)
            result.push_back(point);
    }

    if (end > begin)
        result.push_back({interpolate(end), end});

    return result;
}

TimePoint MotionHistory::oldestTime() const noexcept {
    return m_points.empty() ? TimePoint{} : m_points.front().time;
}

TimePoint MotionHistory::newestTime() const noexcept {
    return m_points.empty() ? TimePoint{} : m_points.back().time;
}

bool MotionHistory::empty() const noexcept {
    return m_points.empty();
}

std::size_t MotionHistory::size() const noexcept {
    return m_points.size();
}

MotionState MotionHistory::state(TimePoint now) const {
    MotionState result{};
    if (m_points.size() < 2)
        return result;

    // Estimate velocity over a short 4 ms rolling window instead of a single
    // raw polling interval. This eliminates single-pixel 1000 Hz jitter/flicker
    // while keeping flick response snappy.
    const MotionPoint& current = m_points.back();
    const auto VELOCITY_WINDOW = std::min(m_config.exposure, std::chrono::milliseconds{4});
    const TimePoint windowStart = std::max(m_points.front().time, current.time - VELOCITY_WINDOW);

    auto anchor = m_points.rbegin();
    ++anchor;
    while (anchor != m_points.rend() && current.time - anchor->time <= Clock::duration::zero())
        ++anchor;
    if (anchor == m_points.rend())
        return result;

    auto oldest = anchor;
    for (auto it = anchor; it != m_points.rend(); ++it) {
        if (it->time < windowStart)
            break;
        oldest = it;
    }

    const double dt = std::chrono::duration<double>(current.time - oldest->time).count();
    if (dt <= 0.0)
        return result;

    const Vec2 delta = subtract(current.position, oldest->position);
    result.velocity = multiply(delta, 1.0 / dt);
    result.speed = length(result.velocity);

    const double ageSeconds = std::max(0.0, std::chrono::duration<double>(now - current.time).count());
    const double fadeSeconds = std::chrono::duration<double>(m_config.fadeTime).count();
    const double freshness = fadeSeconds > 0.0 ? clamp01(1.0 - ageSeconds / fadeSeconds) : 0.0;
    if (result.speed <= m_config.minSpeed || length(delta) <= m_config.stationaryEpsilon || freshness <= 0.0)
        return result;

    result.intensity = clamp01((result.speed - m_config.minSpeed) / (m_config.fullSpeed - m_config.minSpeed)) * freshness;
    result.trailLength = m_config.maxLength * result.intensity;
    return result;
}

Vec2 MotionHistory::interpolate(TimePoint time) const {
    if (m_points.empty())
        return {};
    if (time <= m_points.front().time)
        return m_points.front().position;
    if (time >= m_points.back().time)
        return m_points.back().position;

    for (std::size_t i = 1; i < m_points.size(); ++i) {
        const auto& right = m_points[i];
        const auto& left = m_points[i - 1];
        if (time > right.time)
            continue;

        const double span = std::chrono::duration<double>(right.time - left.time).count();
        if (span <= 0.0)
            return right.position;
        const double t = clamp01(std::chrono::duration<double>(time - left.time).count() / span);
        return add(left.position, multiply(subtract(right.position, left.position), t));
    }
    return m_points.back().position;
}

std::vector<TrailSample> MotionHistory::trail(TimePoint now) const {
    std::vector<TrailSample> result;
    const MotionState motion = state(now);
    if (motion.intensity <= 0.0 || m_points.size() < 2)
        return result;

    result.reserve(m_config.samples);
    const auto exposure = m_config.exposure;
    const auto endTime = newestTime();

    // Anchor samples to the last recorded movement so fadeTime can decay the
    // trail gracefully even when fadeTime > exposure.
    for (std::size_t i = 0; i < m_config.samples; ++i) {
        const double age = static_cast<double>(m_config.samples - i) /
                           static_cast<double>(m_config.samples);
        const auto sampleTime = endTime - std::chrono::duration_cast<Clock::duration>(exposure * age);
        const double fade = std::pow(1.0 - age, m_config.oldSampleFade);
        const double alpha = m_config.opacity * motion.intensity * fade /
                             static_cast<double>(m_config.samples);
        if (alpha <= 0.0005)
            continue;
        result.push_back({interpolate(sampleTime), alpha, age});
    }
    return result;
}

std::vector<Vec2> MotionHistory::damagePositions(TimePoint now) const {
    std::vector<Vec2> positions;
    const MotionState motion = state(now);
    if (motion.intensity <= 0.0)
        return positions;

    const auto samples = trail(now);
    positions.reserve(samples.size() + 1);
    for (const auto& sample : samples)
        positions.push_back(sample.position);
    if (!m_points.empty())
        positions.push_back(m_points.back().position);
    return positions;
}

} // namespace hcb
