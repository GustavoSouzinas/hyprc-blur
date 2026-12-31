#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <vector>

namespace hcb {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

struct MotionPoint {
    Vec2 position;
    TimePoint time;
};

struct BlurConfig {
    std::size_t samples = 16;
    std::chrono::milliseconds exposure{60};          // temporal window integrated into the trail
    std::chrono::milliseconds fadeTime{120};         // duration for the trail to fade after stopping
    std::chrono::milliseconds historyRetention{220}; // kept >= max(exposure, fadeTime)
    double minSpeed = 120.0;                         // logical pixels per second
    double fullSpeed = 1600.0;                       // logical pixels per second
    double maxLength = 80.0;                         // logical pixels
    double opacity = 0.85;                           // output alpha gain [0, 16]
    double oldSampleFade = 1.6;                      // larger = older samples fade faster
    double stationaryEpsilon = 0.25;                 // minimum displacement to activate
    double gaussianSigma = 2.0;                      // spatial softness in output pixels
};

// Clamps arbitrary runtime config values (e.g. from hyprctl reload) into safe
// bounds without throwing, so bad user input can never crash the compositor.
BlurConfig sanitizeBlurConfig(BlurConfig config) noexcept;

struct TrailSample {
    Vec2 position;
    double alpha = 0.0;
    double age = 0.0; // 0 = current cursor position, 1 = oldest exposure sample
};

struct MotionState {
    Vec2 velocity;
    double speed = 0.0;
    double intensity = 0.0; // [0, 1]
    double trailLength = 0.0;
};

class MotionHistory {
  public:
    explicit MotionHistory(BlurConfig config = {});

    void setConfig(const BlurConfig& config);
    const BlurConfig& config() const noexcept;

    void push(Vec2 position, TimePoint time = Clock::now());
    void clear() noexcept;

    MotionState state(TimePoint now = Clock::now()) const;
    Vec2 positionAt(TimePoint time) const;
    std::vector<MotionPoint> pointsBetween(TimePoint from, TimePoint to) const;
    TimePoint oldestTime() const noexcept;
    TimePoint newestTime() const noexcept;
    bool empty() const noexcept;
    std::size_t size() const noexcept;
    std::vector<TrailSample> trail(TimePoint now = Clock::now()) const;
    std::vector<Vec2> damagePositions(TimePoint now = Clock::now()) const;

  private:
    Vec2 interpolate(TimePoint time) const;
    void prune(TimePoint now);

    BlurConfig m_config;
    std::deque<MotionPoint> m_points;
};

} // namespace hcb
