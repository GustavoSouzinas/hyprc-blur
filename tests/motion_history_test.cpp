#include "../src/motion_history.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace std::chrono_literals;

static void testEmptyHistory() {
    hcb::MotionHistory history;
    assert(history.empty());
    assert(history.size() == 0);
    const auto now = hcb::TimePoint{} + 1s;
    assert(history.state(now).intensity == 0.0);
    assert(history.trail(now).empty());
    assert(history.pointsBetween(now - 60ms, now).empty());
    assert(history.damagePositions(now).empty());
}

static void testFadeGreaterThanExposure() {
    const auto t0 = hcb::TimePoint{} + 5s;
    hcb::BlurConfig config;
    config.exposure = 40ms;
    config.fadeTime = 160ms;
    config.historyRetention = 220ms;
    config.minSpeed = 50.0;
    config.fullSpeed = 1000.0;
    config.maxLength = 60.0;

    hcb::MotionHistory history(config);
    history.push({0, 0}, t0);
    history.push({20, 0}, t0 + 10ms); // 2000 px/s

    // After exposure (40ms) has elapsed, fadeTime (160ms) keeps intensity > 0
    // and anchoring at newestTime() keeps >= 2 points for the fade-out.
    const auto midFade = t0 + 90ms; // 80ms after newestTime
    assert(history.state(midFade).intensity > 0.45);
    assert(history.pointsBetween(history.newestTime() - config.exposure, history.newestTime()).size() >= 2);
    assert(!history.trail(midFade).empty());

    // Just before fade completes: still visible (weak).
    assert(history.state(t0 + 165ms).intensity > 0.0);
    // At/after fadeTime: completely gone.
    assert(history.state(t0 + 170ms).intensity == 0.0);
    assert(history.trail(t0 + 170ms).empty());
}

static void testFadeLessThanExposure() {
    const auto t0 = hcb::TimePoint{} + 6s;
    hcb::BlurConfig config;
    config.exposure = 120ms;
    config.fadeTime = 40ms;
    config.historyRetention = 180ms;
    config.minSpeed = 50.0;
    config.fullSpeed = 1000.0;
    config.maxLength = 60.0;

    hcb::MotionHistory history(config);
    history.push({0, 0}, t0);
    history.push({20, 0}, t0 + 10ms);

    // Mid-fade (20ms after stop): still visible.
    assert(history.state(t0 + 30ms).intensity > 0.45);
    assert(!history.trail(t0 + 30ms).empty());

    // After fadeTime (40ms), gone even though exposure (120ms) has not elapsed.
    assert(history.state(t0 + 50ms).intensity == 0.0);
    assert(history.trail(t0 + 50ms).empty());
}

static void testFadeEqualToExposure() {
    const auto t0 = hcb::TimePoint{} + 7s;
    hcb::BlurConfig config;
    config.exposure = 80ms;
    config.fadeTime = 80ms;
    config.historyRetention = 160ms;
    config.minSpeed = 50.0;
    config.fullSpeed = 1000.0;
    config.maxLength = 60.0;

    hcb::MotionHistory history(config);
    history.push({0, 0}, t0);
    history.push({20, 0}, t0 + 10ms);

    assert(history.state(t0 + 50ms).intensity > 0.45);
    assert(!history.trail(t0 + 50ms).empty());
    assert(history.state(t0 + 90ms).intensity == 0.0);
    assert(history.trail(t0 + 90ms).empty());
}

static void testFadeZeroContract() {
    hcb::BlurConfig zeroCfg;
    zeroCfg.exposure = 60ms;
    zeroCfg.fadeTime = 0ms;
    zeroCfg.historyRetention = 120ms;

    // setConfig() must reject fadeTime == 0.
    bool threw = false;
    try {
        hcb::MotionHistory history(zeroCfg);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw);

    // sanitizeBlurConfig() must clamp fadeTime == 0 safely to exposure.
    const auto clean = hcb::sanitizeBlurConfig(zeroCfg);
    assert(clean.fadeTime == clean.exposure);
    assert(clean.historyRetention >= clean.fadeTime);
}

static void testMotionResumedDuringFade() {
    const auto t0 = hcb::TimePoint{} + 8s;
    hcb::BlurConfig config;
    config.exposure = 40ms;
    config.fadeTime = 120ms;
    config.historyRetention = 200ms;
    config.minSpeed = 50.0;
    config.fullSpeed = 1000.0;
    config.maxLength = 60.0;

    hcb::MotionHistory history(config);
    history.push({0, 0}, t0);
    history.push({20, 0}, t0 + 10ms);

    // Decay partway through fade.
    const auto decaying = history.state(t0 + 70ms).intensity;
    assert(decaying > 0.2 && decaying < 0.7);

    // Resume fast motion during fade.
    history.push({40, 0}, t0 + 80ms);
    history.push({65, 0}, t0 + 90ms); // 2500 px/s
    const auto resumed = history.state(t0 + 90ms);
    assert(resumed.intensity > 0.99);
    assert(history.newestTime() == t0 + 90ms);

    // Old fade deadline (t0 + 130ms) must NOT kill the resumed motion.
    assert(history.state(t0 + 130ms).intensity > 0.5);
    // New fade deadline (t0 + 90ms + 120ms = t0 + 210ms) clears it.
    assert(history.state(t0 + 210ms).intensity == 0.0);
}

static void testNonMonotonicTimestampsAndCap() {
    const auto t0 = hcb::TimePoint{} + 10s;
    hcb::BlurConfig config;
    config.exposure = 60ms;
    config.fadeTime = 120ms;
    config.historyRetention = 1000ms;

    hcb::MotionHistory history(config);
    history.push({0, 0}, t0);
    history.push({10, 0}, t0 + 10ms);
    assert(history.size() == 2);

    // Duplicate timestamp must be ignored.
    history.push({99, 99}, t0 + 10ms);
    assert(history.size() == 2);
    assert(history.newestTime() == t0 + 10ms);

    // Earlier timestamp must be ignored.
    history.push({99, 99}, t0 + 5ms);
    assert(history.size() == 2);
    assert(std::abs(history.positionAt(t0 + 10ms).x - 10.0) < 0.001);

    // Memory cap at 512 points.
    for (int i = 1; i <= 1000; ++i)
        history.push({static_cast<double>(i), 0.0}, t0 + 10ms + std::chrono::microseconds{i * 500});
    assert(history.size() <= 512);
}

static void testInvalidNumbers() {
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    for (double hcb::BlurConfig::* field : {&hcb::BlurConfig::minSpeed, &hcb::BlurConfig::fullSpeed,
             &hcb::BlurConfig::maxLength, &hcb::BlurConfig::opacity, &hcb::BlurConfig::oldSampleFade,
             &hcb::BlurConfig::stationaryEpsilon, &hcb::BlurConfig::gaussianSigma}) {
        for (double value : {nan, inf, -inf}) {
            hcb::BlurConfig config;
            config.*field = value;
            bool threw = false;
            try {
                hcb::MotionHistory history(config);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            assert(threw);
            hcb::MotionHistory clean(hcb::sanitizeBlurConfig(config));
            assert(std::isfinite(clean.config().*field));
        }
    }
    hcb::BlurConfig extreme;
    extreme.exposure = std::chrono::milliseconds::max();
    extreme.fadeTime = std::chrono::milliseconds::min();
    extreme.historyRetention = std::chrono::milliseconds::max();
    const auto clean = hcb::sanitizeBlurConfig(extreme);
    assert(clean.exposure == 1000ms && clean.fadeTime == clean.exposure);
    assert(clean.historyRetention <= 3000ms);

    hcb::MotionHistory history;
    const auto t0 = hcb::TimePoint{} + 1s;
    history.push({0, 0}, t0);
    history.push({nan, 1}, t0 + 1ms);
    history.push({1, inf}, t0 + 2ms);
    assert(history.size() == 1);
    history.push({10, 0}, t0 + 3ms);
    assert(history.size() == 2 && std::isfinite(history.state(t0 + 3ms).speed));
}

static void testHighPollingRates() {
    hcb::BlurConfig config;
    config.minSpeed = 800;
    config.fullSpeed = 1400;
    config.exposure = 10ms;
    config.fadeTime = 18ms;
    const auto start = hcb::TimePoint{} + 1s;
    for (const int rate : {1000, 4000, 8000}) {
        hcb::MotionHistory history(config);
        for (int i = 0; i <= rate / 100; ++i)
            history.push({1200.0 * i / rate, 0}, start + std::chrono::nanoseconds{1000000000LL * i / rate});
        const auto motion = history.state(start + 10ms);
        assert(std::abs(motion.speed - 1200.0) < 0.01);
        assert(std::abs(motion.intensity - 2.0 / 3.0) < 0.001);
        assert(history.state(start + 28ms).intensity == 0.0);

        for (int i = 1; i <= rate / 100; ++i)
            history.push({12.0, 0}, start + 10ms + std::chrono::nanoseconds{1000000000LL * i / rate});
        assert(history.state(start + 20ms).intensity == 0.0);
    }
}

int main() {
    testHighPollingRates();
    testInvalidNumbers();
    testEmptyHistory();
    testFadeGreaterThanExposure();
    testFadeLessThanExposure();
    testFadeEqualToExposure();
    testFadeZeroContract();
    testMotionResumedDuringFade();
    testNonMonotonicTimestampsAndCap();
    std::cout << "motion_history: all tests passed\n";
    return 0;
}
