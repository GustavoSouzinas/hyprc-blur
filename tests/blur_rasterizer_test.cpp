#include "../src/blur_rasterizer.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <iostream>
#include <utility>
#include <vector>

namespace {

std::uint8_t alphaAt(const hcb::BlurBitmap& image, int x, int y) {
    return image.bgra[static_cast<std::size_t>((y * image.width + x) * 4 + 3)];
}

static void testPreparedCursorCache() {
    const std::uint8_t pixel[] = {255, 0, 0, 255};
    hcb::PreparedCursorCache cache;
    const auto* firstPixels = cache.get(pixel, 1, 1, 2, 2).pixels.data();
    cache.get(pixel, 1, 1, 3, 3);
    cache.get(pixel, 1, 1, 4, 4);
    cache.get(pixel, 1, 1, 5, 5);
    assert(cache.size() == 4);
    assert(cache.get(pixel, 1, 1, 2, 2).pixels.data() == firstPixels);
    cache.get(pixel, 1, 1, 6, 6);
    assert(cache.size() == 4);
    assert(cache.get(pixel, 1, 1, 2, 2).pixels.data() == firstPixels);
    cache.clear();
    assert(cache.size() == 0);
    assert(cache.get(pixel, 1, 1, 2, 2).valid());
}

void testStationaryCursorGetsSpatialBlur() {
    constexpr int size = 9;
    std::vector<std::uint8_t> source(size * size * 4, 0);
    for (int y = 2; y <= 6; ++y) {
        for (int x = 2; x <= 6; ++x) {
            const auto i = static_cast<std::size_t>((y * size + x) * 4);
            source[i + 0] = 255;
            source[i + 1] = 255;
            source[i + 2] = 255;
            source[i + 3] = 255;
        }
    }

    const auto image = hcb::rasterizeMotionBlur(source.data(), size, size, size, size, 20, 20,
                                                 {{5.0, 5.0, 1.0}}, 1.0, 1.5);
    assert(alphaAt(image, 7, 7) > 0);
    assert(alphaAt(image, 6, 7) > alphaAt(image, 5, 7));
    assert(image.maxAlpha >= alphaAt(image, 7, 7));
}

void testLinearMotionProducesOneContinuousExposure() {
    constexpr int size = 5;
    std::vector<std::uint8_t> source(size * size * 4, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const auto i = static_cast<std::size_t>((y * size + x) * 4);
            source[i + 0] = 255;
            source[i + 1] = 255;
            source[i + 2] = 255;
            source[i + 3] = 255;
        }
    }

    std::vector<hcb::RasterPoint> path;
    constexpr int count = 80;
    for (int i = 0; i < count; ++i)
        path.push_back({2.0 + static_cast<double>(i) * 0.5, 5.0, 1.0 / count});

    const auto image = hcb::rasterizeMotionBlur(source.data(), size, size, size, size, 60, 15,
                                                 path, 1.0, 1.25);

    int firstVisible = -1;
    int lastVisible = -1;
    for (int x = 0; x < image.width; ++x) {
        if (alphaAt(image, x, 7) > 1) {
            if (firstVisible < 0)
                firstVisible = x;
            lastVisible = x;
        }
    }
    assert(firstVisible >= 0 && lastVisible > firstVisible + 20);
    for (int x = firstVisible; x <= lastVisible; ++x)
        assert(alphaAt(image, x, 7) > 0);
}

void testOutputRemainsPremultipliedForHyprlandBlend() {
    const std::vector<std::uint8_t> source{64, 0, 0, 64};
    const auto image = hcb::rasterizeMotionBlur(source.data(), 1, 1, 1, 1, 1, 1,
                                                 {{0.0, 0.0, 1.0}}, 1.0, 0.0);
    assert(image.width == 1 && image.height == 1);
    assert(image.bgra[0] == 0);
    assert(image.bgra[1] == 0);
    assert(image.bgra[2] >= 62 && image.bgra[2] <= 66);
    assert(image.bgra[3] == 64);
    assert(image.bgra[2] <= image.bgra[3]);
    assert(image.maxAlpha == 64);
}

void testPreparedCursorAndWorkspaceMatchDirectAPI() {
    constexpr int size = 6;
    std::vector<std::uint8_t> source(size * size * 4, 0);
    for (int y = 1; y < size - 1; ++y) {
        for (int x = 1; x < size - 1; ++x) {
            const auto i = static_cast<std::size_t>((y * size + x) * 4);
            source[i + 0] = 200;
            source[i + 1] = 120;
            source[i + 2] = 60;
            source[i + 3] = 255;
        }
    }

    const std::vector<hcb::RasterPoint> path{
        {2.0, 3.0, 0.2},
        {4.5, 3.5, 0.3},
        {7.2, 4.1, 0.5},
    };

    const auto direct = hcb::rasterizeMotionBlur(source.data(), size, size, 12, 12, 32, 32,
                                                  path, 0.9, 1.8);
    const auto prepared = hcb::prepareCursor(source.data(), size, size, 12, 12);
    assert(prepared.valid());

    hcb::RasterWorkspace ws;
    const auto cached1 = hcb::rasterizeMotionBlur(prepared, 32, 32, path, 0.9, 1.8, &ws);
    // Second run reuses ws.accumulation, ws.temp, and ws.kernel.
    const auto cached2 = hcb::rasterizeMotionBlur(prepared, 32, 32, path, 0.9, 1.8, &ws);

    assert(direct.bgra == cached1.bgra);
    assert(cached1.bgra == cached2.bgra);
    assert(direct.maxAlpha == cached1.maxAlpha);
    assert(cached1.maxAlpha == cached2.maxAlpha);
}

void testClippingAndZeroOpacity() {
    const std::vector<std::uint8_t> source{255, 255, 255, 255};
    const auto prepared = hcb::prepareCursor(source.data(), 1, 1, 4, 4);
    hcb::RasterWorkspace ws;

    // Partially out of bounds on top-left and bottom-right.
    const auto clipped = hcb::rasterizeMotionBlur(prepared, 6, 6, {{-2.0, -2.0, 0.5}, {4.5, 4.5, 0.5}}, 1.0, 0.5, &ws);
    assert(clipped.maxAlpha > 0);

    // Zero opacity yields fully transparent bitmap and maxAlpha == 0.
    const auto zero = hcb::rasterizeMotionBlur(prepared, 8, 8, {{2.0, 2.0, 1.0}}, 0.0, 1.0, &ws);
    assert(zero.maxAlpha == 0);
}

} // namespace


static void testAfterimageHeadOpacityAndOrientation() {
    // 4x4 asymmetric cursor: top row opaque red, bottom row opaque blue.
    std::vector<std::uint8_t> cursor(4 * 4 * 4, 0);
    for (int x = 0; x < 4; ++x) {
        const std::size_t top = static_cast<std::size_t>(x * 4);
        cursor[top + 0] = 255;
        cursor[top + 3] = 255;
        const std::size_t bot = static_cast<std::size_t>((3 * 4 + x) * 4);
        cursor[bot + 2] = 255;
        cursor[bot + 3] = 255;
    }

    const auto prepared = hcb::prepareCursor(cursor.data(), 4, 4, 4, 4);
    const std::vector<hcb::RasterPoint> shortPath = {
        {0.0, 0.0, 0.25},
        {8.0, 0.0, 1.0},
    };
    const std::vector<hcb::RasterPoint> longPath = {
        {0.0, 0.0, 0.10},
        {8.0, 0.0, 0.30},
        {16.0, 0.0, 0.55},
        {24.0, 0.0, 0.80},
        {32.0, 0.0, 1.0},
    };

    const auto bmpShort = hcb::rasterizeAfterimage(prepared, 16, 4, shortPath, 0.75, 0.0);
    const auto bmpLong = hcb::rasterizeAfterimage(prepared, 40, 4, longPath, 0.75, 0.0);

    // Head opacity must NOT dilute when the path gets longer.
    const std::uint8_t shortHeadA = bmpShort.bgra[static_cast<std::size_t>((0 * 16 + 8) * 4 + 3)];
    const std::uint8_t longHeadA = bmpLong.bgra[static_cast<std::size_t>((0 * 40 + 32) * 4 + 3)];
    assert(shortHeadA >= 185 && shortHeadA <= 198);
    assert(longHeadA >= 185 && longHeadA <= 198);

    // Tail must be strictly fainter than head.
    const std::uint8_t longTailA = bmpLong.bgra[static_cast<std::size_t>((0 * 40 + 0) * 4 + 3)];
    assert(longTailA < longHeadA / 4);

    // Orientation check (BGRA): top row stays red (R > B), bottom row stays blue (B > R).
    const std::size_t headTop = static_cast<std::size_t>((0 * 40 + 32) * 4);
    const std::size_t headBot = static_cast<std::size_t>((3 * 40 + 32) * 4);
    assert(bmpLong.bgra[headTop + 2] > bmpLong.bgra[headTop + 0]); // red
    assert(bmpLong.bgra[headBot + 0] > bmpLong.bgra[headBot + 2]); // blue
}

static void testGaussianClampedEdges() {
    constexpr double sigma = 1.25;
    constexpr int radius = 4;
    double kernel[2 * radius + 1]{};
    double sum = 0.0;
    for (int k = -radius; k <= radius; ++k) {
        kernel[k + radius] = std::exp(-(k * k) / (2.0 * sigma * sigma));
        sum += kernel[k + radius];
    }
    for (double& value : kernel)
        value /= sum;

    for (const auto& [width, height] : {std::pair{5, 3}, std::pair{1, 4}, std::pair{3, 1}}) {
        std::vector<std::uint8_t> source(static_cast<std::size_t>(width * height * 4));
        for (int i = 0; i < width * height; ++i) {
            const auto alpha = static_cast<std::uint8_t>((i * 53 + 41) % 256);
            for (int c = 0; c < 4; ++c)
                source[static_cast<std::size_t>(i * 4 + c)] = alpha;
        }
        const auto cursor = hcb::prepareCursor(source.data(), width, height, width, height);
        const auto image = hcb::rasterizeMotionBlur(cursor, width, height, {{0, 0, 1}}, 0.5, sigma);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                double expected = 0.0;
                for (int ky = -radius; ky <= radius; ++ky) {
                    for (int kx = -radius; kx <= radius; ++kx) {
                        const int sx = std::clamp(x + kx, 0, width - 1);
                        const int sy = std::clamp(y + ky, 0, height - 1);
                        expected += source[static_cast<std::size_t>((sy * width + sx) * 4 + 3)] *
                            kernel[kx + radius] * kernel[ky + radius] * 0.5;
                    }
                }
                assert(std::abs(static_cast<double>(alphaAt(image, x, y)) - expected) <= 1.0);
            }
        }
    }
}


static void testGlowResolutionSigmaZeroAndBurn() {
    std::vector<std::uint8_t> cursor(8 * 8 * 4, 0);
    for (int y = 2; y <= 5; ++y) {
        for (int x = 2; x <= 5; ++x) {
            const auto i = static_cast<std::size_t>((y * 8 + x) * 4);
            cursor[i + 0] = 255;
            cursor[i + 1] = 255;
            cursor[i + 2] = 255;
            cursor[i + 3] = 255;
        }
    }
    const auto prepared = hcb::prepareCursor(cursor.data(), 8, 8, 8, 8);

    std::vector<hcb::RasterPoint> path;
    for (int i = 0; i < 20; ++i)
        path.push_back({4.0 + i * 3.0, 20.0, (i + 1.0) / 20.0});

    hcb::RasterWorkspace ws;

    // 1. Half-res glow (0.5)
    hcb::GlowOptions halfOpts;
    halfOpts.enabled = true;
    halfOpts.sigma = 8.0;
    halfOpts.opacity = 1.2;
    halfOpts.burn = 1.5;
    halfOpts.resolution = 0.5;
    halfOpts.speedFactor = 1.0;
    const auto halfRes = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, halfOpts, &ws);
    assert(halfRes.blur.bgra.empty());
    assert(halfRes.glow.width == 50 && halfRes.glow.height == 30);
    assert(halfRes.glow.maxAlpha > 20);

    // 2. Full-res glow (1.0)
    hcb::GlowOptions fullOpts = halfOpts;
    fullOpts.resolution = 1.0;
    const auto fullRes = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, fullOpts, &ws);
    assert(fullRes.glow.width == 100 && fullRes.glow.height == 60);
    assert(fullRes.glow.maxAlpha > 20);

    // 3. Zero-alloc steady state: second run keeps exact workspace buffer pointers
    const auto* oct1Ptr = ws.glowOct1.data();
    const auto* alphaPtr = ws.glowAlpha.data();
    const auto fullRes2 = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, fullOpts, &ws);
    assert(ws.glowOct1.data() == oct1Ptr);
    assert(ws.glowAlpha.data() == alphaPtr);
    assert(fullRes.glow.bgra == fullRes2.glow.bgra);

    // 4. glow_sigma = 0.0 produces crisp non-empty anti-aliased glow ribbon
    hcb::GlowOptions crispOpts = halfOpts;
    crispOpts.sigma = 0.0;
    const auto crispRes = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, crispOpts, &ws);
    assert(crispRes.glow.maxAlpha > 20);

    // 5. Higher burn brightens peak channel
    hcb::GlowOptions lowBurn = halfOpts;
    lowBurn.burn = 0.0;
    hcb::GlowOptions highBurn = halfOpts;
    highBurn.burn = 3.0;
    const auto lowRes = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, lowBurn, &ws);
    const auto highRes = hcb::rasterizeMotionEffects(prepared, 100, 60, path, false, 0.0, 0.0, highBurn, &ws);
    assert(highRes.glow.maxAlpha >= lowRes.glow.maxAlpha);

    // 6. Blur + glow combined produces both bitmaps
    const auto both = hcb::rasterizeMotionEffects(prepared, 100, 60, path, true, 3.5, 0.3, halfOpts, &ws);
    assert(both.blur.maxAlpha > 0 && both.blur.width == 100 && both.blur.height == 60);
    assert(both.glow.maxAlpha > 0 && both.glow.width == 50 && both.glow.height == 30);

    // 7. Blur-only in rasterizeMotionEffects matches rasterizeMotionBlur byte-for-byte
    hcb::GlowOptions noGlow;
    noGlow.enabled = false;
    const auto blurRef = hcb::rasterizeMotionBlur(prepared, 100, 60, path, 3.5, 0.3, &ws);
    const auto blurFx = hcb::rasterizeMotionEffects(prepared, 100, 60, path, true, 3.5, 0.3, noGlow, &ws);
    assert(blurRef.bgra == blurFx.blur.bgra);
    assert(blurRef.maxAlpha == blurFx.blur.maxAlpha);
}


static void testVectorHullGlowTrail() {
    // 16x16 asymmetric triangle arrow cursor
    std::vector<std::uint8_t> arrow(16 * 16 * 4, 0);
    for (int y = 0; y < 14; ++y) {
        for (int x = 0; x <= y && x < 10; ++x) {
            const auto i = static_cast<std::size_t>((y * 16 + x) * 4);
            arrow[i + 0] = 255;
            arrow[i + 1] = 255;
            arrow[i + 2] = 255;
            arrow[i + 3] = 255;
        }
    }
    const auto prepared = hcb::prepareCursor(arrow.data(), 16, 16, 16, 16);
    assert(prepared.hull.size() >= 3 && prepared.hull.size() <= 16);

    std::vector<hcb::RasterPoint> path;
    for (int i = 0; i < 30; ++i)
        path.push_back({20.0 + i * 4.0, 40.0 + std::sin(i * 0.2) * 10.0, (i + 1.0) / 30.0});

    hcb::GlowOptions opts;
    opts.enabled = true;
    opts.sigma = 8.0;
    opts.opacity = 1.2;
    opts.burn = 1.5;
    opts.resolution = 0.5;
    hcb::RasterWorkspace ws;
    const auto bmp = hcb::rasterizeGlowTrailHull(180, 100, path, prepared, opts, 1.0, &ws);
    assert(bmp.width == 90 && bmp.height == 50);
    assert(bmp.maxAlpha > 30);
}

static void testOversizedCursorRejected() {
    const std::uint8_t pixel[] = {255, 255, 255, 255};
    for (const auto dimensions : {std::array{1, 1, 2049, 1}, std::array{1, 1, 1, 2049},
                                  std::array{2049, 1, 1, 1}, std::array{1, 2049, 1, 1}}) {
        bool rejected = false;
        try {
            hcb::prepareCursor(pixel, dimensions[0], dimensions[1], dimensions[2], dimensions[3]);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        assert(rejected);
    }
}

int main() {
    testOversizedCursorRejected();
    testGaussianClampedEdges();
    testStationaryCursorGetsSpatialBlur();
    testLinearMotionProducesOneContinuousExposure();
    testOutputRemainsPremultipliedForHyprlandBlend();
    testPreparedCursorAndWorkspaceMatchDirectAPI();
    testClippingAndZeroOpacity();

    {
        const std::uint8_t opaqueCursor[] = {255, 255, 255, 255};
        const std::vector<hcb::RasterPoint> onePoint{{0.0, 0.0, 1.0}};
        const auto normal = hcb::rasterizeMotionBlur(opaqueCursor, 1, 1, 1, 1, 3, 3, onePoint, 1.0, 0.0);
        const auto boosted = hcb::rasterizeMotionBlur(opaqueCursor, 1, 1, 1, 1, 3, 3, onePoint, 4.0, 0.0);
        assert(boosted.maxAlpha >= normal.maxAlpha);
        assert(boosted.maxAlpha <= 255);
    }

    testAfterimageHeadOpacityAndOrientation();
    testPreparedCursorCache();
    testGlowResolutionSigmaZeroAndBurn();
    testVectorHullGlowTrail();
    std::cout << "blur_rasterizer: all tests passed\n";
    return 0;
}
