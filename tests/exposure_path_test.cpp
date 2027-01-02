#include "../src/exposure_path.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>

using namespace std::chrono_literals;

int main() {
    const auto start = hcb::TimePoint{} + 1s;
    std::vector<hcb::MotionPoint> history;
    for (int i = 0; i <= 500; ++i)
        history.push_back({{i * 2.0, 10.0 * std::sin(i * 0.1)}, start + i * 1ms});
    const auto path = hcb::sampleExposurePath(history, 2.0, 500.0, 1.0, 1.6);
    assert(!path.empty() && path.size() <= hcb::MAX_EXPOSURE_SAMPLES);
    assert(path.front().x < path.back().x);
    assert(path.back().x <= 2000.0 && path.back().x > 1990.0);
    assert(path.front().x >= 1000.0);
    for (const auto& point : path)
        assert(std::isfinite(point.weight) && point.weight > 0);

    history = {{{0, 0}, start}, {{1000, 0}, start + 1ms}};
    assert(hcb::sampleExposurePath(history, 1, 20, 0.01, 1.6).empty());
    history = {{{0, 0}, start}, {{10, 0}, start + 1ms}};
    const auto shortPath = hcb::sampleExposurePath(history, 1, 20, 0.01, 1.6);
    assert(shortPath.size() > 1 && shortPath.front().x < shortPath.back().x);
    assert(hcb::sampleExposurePath(history, 0, 20, 0.01, 1.6).empty());
    // A short spatial segment can occupy most of the shutter time.
    history = {{{0, 0}, start}, {{0.1, 0}, start + 9ms}, {{100.1, 0}, start + 10ms}};
    const auto variable = hcb::sampleExposurePath(history, 1, 180, 0.010, 1);
    double weight = 0, tailWeight = 0;
    for (const auto& point : variable) {
        weight += point.weight;
        if (point.x < 1)
            tailWeight += point.weight;
    }
    assert(std::abs(weight - 0.005) < 1e-9);
    assert(tailWeight > 0.004);

    // Stationary time contributes at the position where the cursor paused.
    history = {{{0, 0}, start}, {{0, 0}, start + 9ms}, {{100, 0}, start + 10ms}};
    const auto paused = hcb::sampleExposurePath(history, 1, 180, 0.010, 1);
    weight = 0;
    for (const auto& point : paused)
        weight += point.weight;
    assert(std::abs(weight - 0.005) < 1e-9);
    assert(paused.size() <= hcb::MAX_EXPOSURE_SAMPLES);

    std::cout << "exposure_path: all tests passed\n";
}
