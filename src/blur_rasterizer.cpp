#include "blur_rasterizer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace hcb {
namespace {

float clamp01(float value) {
    return std::clamp(value, 0.F, 1.F);
}

const std::array<float, 256>& srgbToLinearLUT() {
    static const auto lut = [] {
        std::array<float, 256> table{};
        for (int i = 0; i < 256; ++i) {
            const float value = static_cast<float>(i) / 255.F;
            table[static_cast<std::size_t>(i)] =
                value <= 0.04045F ? value / 12.92F : std::pow((value + 0.055F) / 1.055F, 2.4F);
        }
        return table;
    }();
    return lut;
}

float srgbToLinear(float value) {
    value = clamp01(value);
    return value <= 0.04045F ? value / 12.92F : std::pow((value + 0.055F) / 1.055F, 2.4F);
}

const std::array<float, 4097>& linearToSrgbLUT() {
    static const auto lut = [] {
        std::array<float, 4097> table{};
        for (std::size_t i = 0; i < table.size(); ++i) {
            const float v = static_cast<float>(i) / 4096.F;
            table[i] = v <= 0.0031308F ? v * 12.92F : 1.055F * std::pow(v, 1.F / 2.4F) - 0.055F;
        }
        return table;
    }();
    return lut;
}

inline float linearToSrgbFast(float value) {
    value = clamp01(value);
    const float scaled = value * 4096.F;
    const auto idx = static_cast<std::size_t>(scaled);
    const auto& lut = linearToSrgbLUT();
    if (idx >= 4096)
        return lut[4096];
    const float frac = scaled - static_cast<float>(idx);
    return lut[idx] + (lut[idx + 1] - lut[idx]) * frac;
}

void addPixel(PixelF& dst, const PixelF& src, float weight) {
    dst.r += src.r * weight;
    dst.g += src.g * weight;
    dst.b += src.b * weight;
    dst.a += src.a * weight;
}

void buildGaussianKernel(double sigma, std::vector<float>& kernel) {
    if (sigma <= 0.01) {
        kernel.assign(1, 1.F);
        return;
    }

    const int radius = std::clamp(static_cast<int>(std::ceil(sigma * 3.0)), 1, 48);
    kernel.resize(static_cast<std::size_t>(radius * 2 + 1));
    const double denominator = 2.0 * sigma * sigma;
    double sum = 0.0;

    for (int i = -radius; i <= radius; ++i) {
        const double value = std::exp(-(static_cast<double>(i * i)) / denominator);
        kernel[static_cast<std::size_t>(i + radius)] = static_cast<float>(value);
        sum += value;
    }

    const float invSum = static_cast<float>(1.0 / sum);
    for (auto& value : kernel)
        value *= invSum;
}

void gaussianBlur(std::vector<PixelF>& pixels, std::vector<PixelF>& temp,
                  int width, int height, const std::vector<float>& kernel) {
    if (kernel.size() <= 1 || width <= 0 || height <= 0)
        return;

    // Locate active bounding box so empty margins are skipped without changing
    // PR #11's clamped-source gather semantics.
    int minX = width;
    int maxX = -1;
    int minY = height;
    int maxY = -1;
    for (int y = 0; y < height; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        for (int x = 0; x < width; ++x) {
            if (pixels[row + static_cast<std::size_t>(x)].a > 0.F) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < 0)
        return;

    const int radius = static_cast<int>(kernel.size() / 2);
    const int x0 = std::max(0, minX - radius);
    const int x1 = std::min(width - 1, maxX + radius);
    const int y0 = std::max(0, minY - radius);
    const int y1 = std::min(height - 1, maxY + radius);

    temp.assign(pixels.size(), PixelF{});

    // Horizontal clamped-source gather (only non-empty rows and active X span).
    for (int y = minY; y <= maxY; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        for (int x = x0; x <= x1; ++x) {
            auto& dst = temp[row + static_cast<std::size_t>(x)];
            for (int k = -radius; k <= radius; ++k) {
                const auto& src = pixels[row + static_cast<std::size_t>(std::clamp(x + k, 0, width - 1))];
                if (src.a > 0.F)
                    addPixel(dst, src, kernel[static_cast<std::size_t>(k + radius)]);
            }
        }
    }

    // Clear only the original non-empty region; vertical pass overwrites [y0, y1] x [x0, x1].
    for (int y = minY; y <= maxY; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        std::fill(pixels.begin() + static_cast<std::ptrdiff_t>(row + minX),
                  pixels.begin() + static_cast<std::ptrdiff_t>(row + maxX + 1), PixelF{});
    }

    // Vertical clamped-source gather within active X span and expanded Y span.
    for (int y = y0; y <= y1; ++y) {
        const std::size_t dstRow = static_cast<std::size_t>(y) * width;
        for (int x = x0; x <= x1; ++x) {
            auto& dst = pixels[dstRow + static_cast<std::size_t>(x)];
            for (int k = -radius; k <= radius; ++k) {
                const int sy = std::clamp(y + k, 0, height - 1);
                if (sy < minY || sy > maxY)
                    continue;
                const auto& src = temp[static_cast<std::size_t>(sy) * width + static_cast<std::size_t>(x)];
                if (src.a > 0.F)
                    addPixel(dst, src, kernel[static_cast<std::size_t>(k + radius)]);
            }
        }
    }
}

PixelF sampleSource(const std::vector<PixelF>& source, int width, int height, double x, double y) {
    x = std::clamp(x, 0.0, static_cast<double>(width - 1));
    y = std::clamp(y, 0.0, static_cast<double>(height - 1));

    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const int x1 = std::min(x0 + 1, width - 1);
    const int y1 = std::min(y0 + 1, height - 1);
    const float fx = static_cast<float>(x - x0);
    const float fy = static_cast<float>(y - y0);

    const auto& p00 = source[static_cast<std::size_t>(y0 * width + x0)];
    const auto& p10 = source[static_cast<std::size_t>(y0 * width + x1)];
    const auto& p01 = source[static_cast<std::size_t>(y1 * width + x0)];
    const auto& p11 = source[static_cast<std::size_t>(y1 * width + x1)];

    PixelF out{};
    const float w00 = (1.F - fx) * (1.F - fy);
    const float w10 = fx * (1.F - fy);
    const float w01 = (1.F - fx) * fy;
    const float w11 = fx * fy;
    addPixel(out, p00, w00);
    addPixel(out, p10, w10);
    addPixel(out, p01, w01);
    addPixel(out, p11, w11);
    return out;
}

} // namespace

PreparedCursor prepareCursor(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                             int cursorWidth, int cursorHeight) {
    if (!sourceRGBA || sourceWidth <= 0 || sourceHeight <= 0 || cursorWidth <= 0 || cursorHeight <= 0)
        throw std::invalid_argument("invalid cursor dimensions or source buffer");

    if (sourceWidth > MAX_RASTER_DIMENSION || sourceHeight > MAX_RASTER_DIMENSION ||
        cursorWidth > MAX_RASTER_DIMENSION || cursorHeight > MAX_RASTER_DIMENSION)
        throw std::invalid_argument("cursor dimensions exceed the raster limit");

    const auto& lut = srgbToLinearLUT();
    std::vector<PixelF> source(static_cast<std::size_t>(sourceWidth) * static_cast<std::size_t>(sourceHeight));

    for (std::size_t idx = 0; idx < source.size(); ++idx) {
        const std::size_t offset = idx * 4;
        const std::uint8_t aByte = sourceRGBA[offset + 3];
        if (aByte == 0)
            continue;

        const float alpha = static_cast<float>(aByte) / 255.F;
        auto& pixel = source[idx];
        pixel.a = alpha;

        if (aByte == 255) {
            // Opaque pixel fast path: no division needed, direct LUT lookup.
            pixel.r = lut[sourceRGBA[offset + 0]];
            pixel.g = lut[sourceRGBA[offset + 1]];
            pixel.b = lut[sourceRGBA[offset + 2]];
        } else {
            // Wayland/Hyprland cursor textures are premultiplied-alpha images.
            // Undo premultiplication in encoded sRGB, convert straight color
            // to linear light, then premultiply once in linear space.
            const float invAlpha = 1.F / alpha;
            const auto decode = [invAlpha, alpha](std::uint8_t channel) {
                const float straight = clamp01((static_cast<float>(channel) / 255.F) * invAlpha);
                return srgbToLinear(straight) * alpha;
            };
            pixel.r = decode(sourceRGBA[offset + 0]);
            pixel.g = decode(sourceRGBA[offset + 1]);
            pixel.b = decode(sourceRGBA[offset + 2]);
        }
    }

    PreparedCursor prepared;
    prepared.width = cursorWidth;
    prepared.height = cursorHeight;

    auto buildConvexHull = [](std::vector<HullPoint>& pts) -> std::vector<HullPoint> {
        if (pts.size() <= 2)
            return pts;
        std::sort(pts.begin(), pts.end(), [](const HullPoint& a, const HullPoint& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });
        pts.erase(std::unique(pts.begin(), pts.end(), [](const HullPoint& a, const HullPoint& b) {
            return std::abs(a.x - b.x) < 1e-4F && std::abs(a.y - b.y) < 1e-4F;
        }), pts.end());
        if (pts.size() <= 2)
            return pts;

        auto cross = [](const HullPoint& o, const HullPoint& a, const HullPoint& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };

        std::vector<HullPoint> lower, upper;
        lower.reserve(pts.size());
        for (const auto& pt : pts) {
            while (lower.size() >= 2 && cross(lower[lower.size() - 2], lower.back(), pt) <= 0.F)
                lower.pop_back();
            lower.push_back(pt);
        }
        upper.reserve(pts.size());
        for (auto it = pts.rbegin(); it != pts.rend(); ++it) {
            while (upper.size() >= 2 && cross(upper[upper.size() - 2], upper.back(), *it) <= 0.F)
                upper.pop_back();
            upper.push_back(*it);
        }
        lower.pop_back();
        upper.pop_back();
        lower.insert(lower.end(), upper.begin(), upper.end());
        return lower;
    };

    auto buildActiveList = [&buildConvexHull](PreparedCursor& p) {
        p.activePixels.clear();
        p.activePixels.reserve(p.pixels.size() / 2);
        std::vector<HullPoint> hullCandidates;
        std::vector<HullPoint> hullFallback;
        const float cx = static_cast<float>(p.width) * 0.5F;
        const float cy = static_cast<float>(p.height) * 0.5F;

        for (int y = 0; y < p.height; ++y) {
            const std::size_t row = static_cast<std::size_t>(y * p.width);
            for (int x = 0; x < p.width; ++x) {
                const auto& c = p.pixels[row + static_cast<std::size_t>(x)];
                if (c.a > 0.F) {
                    p.activePixels.push_back({static_cast<std::uint16_t>(x),
                                              static_cast<std::uint16_t>(y), c});
                    const HullPoint hp{static_cast<float>(x) + 0.5F - cx,
                                       static_cast<float>(y) + 0.5F - cy};
                    if (c.a >= 0.25F)
                        hullCandidates.push_back(hp);
                    else
                        hullFallback.push_back(hp);
                }
            }
        }
        auto& chosen = (hullCandidates.size() >= 3) ? hullCandidates : hullFallback;
        if (chosen.size() >= 3) {
            p.hull = buildConvexHull(chosen);
            // Keep hull compact (<= 16 vertices) by subsampling evenly if needed.
            if (p.hull.size() > 16) {
                std::vector<HullPoint> compact;
                compact.reserve(16);
                for (int i = 0; i < 16; ++i) {
                    const std::size_t idx = static_cast<std::size_t>(
                        std::lround(static_cast<double>(i) * static_cast<double>(p.hull.size() - 1) / 15.0));
                    compact.push_back(p.hull[idx]);
                }
                p.hull = std::move(compact);
            }
        } else {
            p.hull.clear();
        }
    };

    if (sourceWidth == cursorWidth && sourceHeight == cursorHeight) {
        prepared.pixels = std::move(source);
        buildActiveList(prepared);
        return prepared;
    }

    prepared.pixels.resize(static_cast<std::size_t>(cursorWidth) * static_cast<std::size_t>(cursorHeight));
    for (int y = 0; y < cursorHeight; ++y) {
        const double sy = (static_cast<double>(y) + 0.5) * sourceHeight / cursorHeight - 0.5;
        const std::size_t dstRow = static_cast<std::size_t>(y * cursorWidth);
        for (int x = 0; x < cursorWidth; ++x) {
            const double sx = (static_cast<double>(x) + 0.5) * sourceWidth / cursorWidth - 0.5;
            prepared.pixels[dstRow + static_cast<std::size_t>(x)] = sampleSource(source, sourceWidth, sourceHeight, sx, sy);
        }
    }

    buildActiveList(prepared);
    return prepared;
}

const PreparedCursor& PreparedCursorCache::get(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                                                int cursorWidth, int cursorHeight) {
    auto it = std::find_if(m_entries.begin(), m_entries.end(), [=](const auto& cursor) {
        return cursor.width == cursorWidth && cursor.height == cursorHeight;
    });
    if (it != m_entries.end()) {
        std::rotate(it, it + 1, m_entries.end());
        return m_entries.back();
    }

    auto cursor = prepareCursor(sourceRGBA, sourceWidth, sourceHeight, cursorWidth, cursorHeight);
    if (m_entries.size() == MAX_ENTRIES)
        m_entries.erase(m_entries.begin());
    m_entries.push_back(std::move(cursor));
    return m_entries.back();
}

BlurBitmap rasterizeMotionBlur(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma,
                               RasterWorkspace* workspace) {
    if (!cursor.valid() || canvasWidth <= 0 || canvasHeight <= 0 || path.empty())
        throw std::invalid_argument("invalid motion-blur raster dimensions or input");
    if (canvasWidth > MAX_RASTER_DIMENSION || canvasHeight > MAX_RASTER_DIMENSION)
        throw std::invalid_argument("motion-blur canvas exceeds the safety limit");

    opacity = std::clamp(opacity, 0.0, 16.0);
    gaussianSigma = std::clamp(gaussianSigma, 0.0, 16.0);

    double weightSum = 0.0;
    for (const auto& point : path)
        weightSum += std::max(0.0, point.weight);
    if (weightSum <= 0.0)
        throw std::invalid_argument("motion-blur path has no positive exposure weight");

    RasterWorkspace localWorkspace;
    RasterWorkspace& ws = workspace ? *workspace : localWorkspace;

    const std::size_t pixelCount = static_cast<std::size_t>(canvasWidth) * static_cast<std::size_t>(canvasHeight);
    ws.accumulation.assign(pixelCount, PixelF{});

    const int cursorWidth = cursor.width;
    const int cursorHeight = cursor.height;
    const auto& scaledSource = cursor.pixels;
    auto& accumulation = ws.accumulation;

    // Integrate the moving cursor as one exposure image. Fractional placement
    // is bilinearly splatted, so adjacent time samples fuse smoothly instead of
    // forming separate cursor silhouettes.
    const double invWeightSum = 1.0 / weightSum;
    for (const auto& point : path) {
        const float temporalWeight = static_cast<float>(std::max(0.0, point.weight) * invWeightSum);
        if (temporalWeight <= 0.F)
            continue;

        const int baseX = static_cast<int>(std::floor(point.x));
        const int baseY = static_cast<int>(std::floor(point.y));
        const float fx = static_cast<float>(point.x - baseX);
        const float fy = static_cast<float>(point.y - baseY);
        const float w00 = temporalWeight * (1.F - fx) * (1.F - fy);
        const float w10 = temporalWeight * fx * (1.F - fy);
        const float w01 = temporalWeight * (1.F - fx) * fy;
        const float w11 = temporalWeight * fx * fy;

        const bool fullyInside = baseX >= 0 && baseY >= 0 &&
                                 baseX + cursorWidth < canvasWidth &&
                                 baseY + cursorHeight < canvasHeight;

        (void)scaledSource;
        const auto& active = cursor.activePixels;
        if (fullyInside) {
            for (const auto& ap : active) {
                const std::size_t dst0 = static_cast<std::size_t>((baseY + ap.y) * canvasWidth + baseX + ap.x);
                const std::size_t dst1 = dst0 + static_cast<std::size_t>(canvasWidth);
                addPixel(accumulation[dst0], ap.color, w00);
                addPixel(accumulation[dst0 + 1], ap.color, w10);
                addPixel(accumulation[dst1], ap.color, w01);
                addPixel(accumulation[dst1 + 1], ap.color, w11);
            }
        } else {
            const float cornerWeights[4] = {w00, w10, w01, w11};
            const int offsetX[4] = {0, 1, 0, 1};
            const int offsetY[4] = {0, 0, 1, 1};
            for (const auto& ap : active) {
                for (int corner = 0; corner < 4; ++corner) {
                    const int dx = baseX + ap.x + offsetX[corner];
                    const int dy = baseY + ap.y + offsetY[corner];
                    if (dx < 0 || dy < 0 || dx >= canvasWidth || dy >= canvasHeight)
                        continue;
                    addPixel(accumulation[static_cast<std::size_t>(dy * canvasWidth + dx)], ap.color,
                             cornerWeights[corner]);
                }
            }
        }
    }

    if (ws.kernel.empty() || std::abs(ws.cachedSigma - gaussianSigma) > 1e-6) {
        buildGaussianKernel(gaussianSigma, ws.kernel);
        ws.cachedSigma = gaussianSigma;
    }
    gaussianBlur(accumulation, ws.temp, canvasWidth, canvasHeight, ws.kernel);

    BlurBitmap result;
    result.width = canvasWidth;
    result.height = canvasHeight;
    result.bgra.assign(pixelCount * 4, 0);

    const float opacityF = static_cast<float>(opacity);
    std::uint8_t maxAlpha = 0;

    for (std::size_t i = 0; i < pixelCount; ++i) {
        const auto& pixel = accumulation[i];
        if (pixel.a <= 1e-6F)
            continue;

        const float alpha = clamp01(pixel.a * opacityF);
        const auto a = static_cast<std::uint8_t>(std::lround(alpha * 255.F));
        if (a == 0)
            continue;

        maxAlpha = std::max(maxAlpha, a);
        const float inverseAlpha = 1.F / pixel.a;

        // Hyprland's GL renderer blends textures with GL_ONE,
        // GL_ONE_MINUS_SRC_ALPHA. Convert the filtered linear-light straight
        // color back to sRGB, then premultiply it by the final output alpha.
        const float redStraight = linearToSrgbFast(pixel.r * inverseAlpha);
        const float greenStraight = linearToSrgbFast(pixel.g * inverseAlpha);
        const float blueStraight = linearToSrgbFast(pixel.b * inverseAlpha);

        const auto toPremultipliedByte = [alpha](float channel) {
            return static_cast<std::uint8_t>(std::lround(clamp01(channel * alpha) * 255.F));
        };

        const std::size_t offset = i * 4;
        result.bgra[offset + 0] = toPremultipliedByte(blueStraight);
        result.bgra[offset + 1] = toPremultipliedByte(greenStraight);
        result.bgra[offset + 2] = toPremultipliedByte(redStraight);
        result.bgra[offset + 3] = a;
    }

    result.maxAlpha = maxAlpha;
    return result;
}

static float sample1ChannelBilinear(const std::vector<float>& buf, int bw, int bh,
                                    int x, int y, int dstW, int dstH) {
    const float gx = (static_cast<float>(x) + 0.5F) * static_cast<float>(bw) / static_cast<float>(dstW) - 0.5F;
    const float gy = (static_cast<float>(y) + 0.5F) * static_cast<float>(bh) / static_cast<float>(dstH) - 0.5F;
    const float xc = std::clamp(gx, 0.F, static_cast<float>(bw - 1));
    const float yc = std::clamp(gy, 0.F, static_cast<float>(bh - 1));
    const int x0 = static_cast<int>(std::floor(xc));
    const int y0 = static_cast<int>(std::floor(yc));
    const int x1 = std::min(x0 + 1, bw - 1);
    const int y1 = std::min(y0 + 1, bh - 1);
    const float fx = xc - static_cast<float>(x0);
    const float fy = yc - static_cast<float>(y0);

    const float v00 = buf[static_cast<std::size_t>(y0 * bw + x0)];
    const float v10 = buf[static_cast<std::size_t>(y0 * bw + x1)];
    const float v01 = buf[static_cast<std::size_t>(y1 * bw + x0)];
    const float v11 = buf[static_cast<std::size_t>(y1 * bw + x1)];
    return (1.F - fx) * (1.F - fy) * v00 + fx * (1.F - fy) * v10 +
           (1.F - fx) * fy * v01 + fx * fy * v11;
}

// O(1)-per-pixel separable sliding-window box blur (independent of radius).
static void boxBlur1Channel(std::vector<float>& buf, std::vector<float>& temp, int w, int h, int radius) {
    if (radius <= 0 || w <= 1 || h <= 1)
        return;
    const int r = std::min(radius, std::max(w, h));
    const float inv = 1.F / static_cast<float>(2 * r + 1);
    temp.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));

    // Horizontal pass
    for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y * w);
        float sum = buf[row] * static_cast<float>(r + 1);
        for (int x = 1; x <= r; ++x)
            sum += buf[row + static_cast<std::size_t>(std::min(x, w - 1))];
        for (int x = 0; x < w; ++x) {
            temp[row + static_cast<std::size_t>(x)] = sum * inv;
            const int remIdx = std::max(0, x - r);
            const int addIdx = std::min(w - 1, x + r + 1);
            sum += buf[row + static_cast<std::size_t>(addIdx)] - buf[row + static_cast<std::size_t>(remIdx)];
        }
    }

    // Vertical pass
    for (int x = 0; x < w; ++x) {
        float sum = temp[static_cast<std::size_t>(x)] * static_cast<float>(r + 1);
        for (int y = 1; y <= r; ++y)
            sum += temp[static_cast<std::size_t>(std::min(y, h - 1) * w + x)];
        for (int y = 0; y < h; ++y) {
            buf[static_cast<std::size_t>(y * w + x)] = sum * inv;
            const int remY = std::max(0, y - r);
            const int addY = std::min(h - 1, y + r + 1);
            sum += temp[static_cast<std::size_t>(addY * w + x)] - temp[static_cast<std::size_t>(remY * w + x)];
        }
    }
}

// Lightweight 1-px separable tent filter (0.25, 0.5, 0.25) for sub-pixel edge AA.
static void edgeAntiAlias1Channel(std::vector<float>& buf, std::vector<float>& temp, int w, int h) {
    if (w < 3 || h < 3)
        return;
    temp.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y * w);
        temp[row] = buf[row] * 0.75F + buf[row + 1] * 0.25F;
        for (int x = 1; x < w - 1; ++x)
            temp[row + static_cast<std::size_t>(x)] =
                buf[row + static_cast<std::size_t>(x - 1)] * 0.25F +
                buf[row + static_cast<std::size_t>(x)] * 0.50F +
                buf[row + static_cast<std::size_t>(x + 1)] * 0.25F;
        temp[row + static_cast<std::size_t>(w - 1)] =
            buf[row + static_cast<std::size_t>(w - 2)] * 0.25F +
            buf[row + static_cast<std::size_t>(w - 1)] * 0.75F;
    }
    for (int x = 0; x < w; ++x) {
        buf[static_cast<std::size_t>(x)] =
            temp[static_cast<std::size_t>(x)] * 0.75F +
            temp[static_cast<std::size_t>(w + x)] * 0.25F;
        for (int y = 1; y < h - 1; ++y)
            buf[static_cast<std::size_t>(y * w + x)] =
                temp[static_cast<std::size_t>((y - 1) * w + x)] * 0.25F +
                temp[static_cast<std::size_t>(y * w + x)] * 0.50F +
                temp[static_cast<std::size_t>((y + 1) * w + x)] * 0.25F;
        buf[static_cast<std::size_t>((h - 1) * w + x)] =
            temp[static_cast<std::size_t>((h - 2) * w + x)] * 0.25F +
            temp[static_cast<std::size_t>((h - 1) * w + x)] * 0.75F;
    }
}

// Fast smooth HDR tone-map approximating 1 - exp(-x) for x >= 0 without libm exp().
static inline float fastToneMap(float x) noexcept {
    if (x <= 0.F) return 0.F;
    const float x2 = x * x;
    return 1.F - 1.F / (1.F + x + 0.48F * x2 + 0.235F * x2 * x);
}

inline constexpr int MAX_GRAD_SEGMENTS = 16;

struct GradSegment {
    float ax = 0.F;
    float ay = 0.F;
    float dx = 0.F;
    float dy = 0.F;
    float invLenSq = 0.F;
    float sA = 0.F;
    float sB = 1.F;
};

struct PolylineGradParams {
    GradSegment segs[MAX_GRAD_SEGMENTS]{};
    int count = 0; // 0 => stationary fallback (prog = 1)
};

static PolylineGradParams buildPolylineGrad(const std::vector<RasterPoint>& path,
                                            float offsetX, float offsetY,
                                            float scaleX, float scaleY) {
    PolylineGradParams grad{};
    const std::size_t n = path.size();
    if (n < 2)
        return grad;

    const int maxPts = MAX_GRAD_SEGMENTS + 1;
    const int ptCount = static_cast<int>(std::min<std::size_t>(n, static_cast<std::size_t>(maxPts)));
    float px[MAX_GRAD_SEGMENTS + 1]{};
    float py[MAX_GRAD_SEGMENTS + 1]{};
    float arc[MAX_GRAD_SEGMENTS + 1]{};
    for (int i = 0; i < ptCount; ++i) {
        const std::size_t idx = (ptCount == static_cast<int>(n))
            ? static_cast<std::size_t>(i)
            : static_cast<std::size_t>(std::lround(static_cast<double>(i) * static_cast<double>(n - 1) / static_cast<double>(ptCount - 1)));
        px[i] = static_cast<float>(path[idx].x + offsetX) * scaleX;
        py[i] = static_cast<float>(path[idx].y + offsetY) * scaleY;
        if (i == 0) {
            arc[i] = 0.F;
        } else {
            arc[i] = arc[i - 1] + std::hypot(px[i] - px[i - 1], py[i] - py[i - 1]);
        }
    }

    const float totalLen = arc[ptCount - 1];
    if (totalLen <= 1e-3F)
        return grad;

    const float invTotal = 1.F / totalLen;
    for (int i = 0; i < ptCount - 1; ++i) {
        const float dx = px[i + 1] - px[i];
        const float dy = py[i + 1] - py[i];
        const float lenSq = dx * dx + dy * dy;
        if (lenSq <= 1e-6F)
            continue;
        auto& seg = grad.segs[grad.count++];
        seg.ax = px[i];
        seg.ay = py[i];
        seg.dx = dx;
        seg.dy = dy;
        seg.invLenSq = 1.F / lenSq;
        seg.sA = arc[i] * invTotal;
        seg.sB = arc[i + 1] * invTotal;
    }
    return grad;
}

static BlurBitmap finishAdditiveGlow(int canvasWidth, int canvasHeight,
                                     int w2, int h2,
                                     const std::vector<float>& baseAlpha2,
                                     const PolylineGradParams& grad,
                                     const GlowOptions& glowOpts,
                                     double speedFactor,
                                     RasterWorkspace& ws) {
    (void)canvasHeight;
    const int w4 = std::max(1, (w2 + 1) / 2);
    const int h4 = std::max(1, (h2 + 1) / 2);
    const std::size_t count2 = static_cast<std::size_t>(w2) * static_cast<std::size_t>(h2);
    const std::size_t count4 = static_cast<std::size_t>(w4) * static_cast<std::size_t>(h4);

    // Reuse persistent workspace buffers (zero heap allocations per frame).
    ws.glowOct1.assign(baseAlpha2.begin(), baseAlpha2.end());
    const bool doBlur = glowOpts.sigma > 0.05;
    if (doBlur) {
        edgeAntiAlias1Channel(ws.glowOct1, ws.glowTemp, w2, h2);
        edgeAntiAlias1Channel(ws.glowOct1, ws.glowTemp, w2, h2);
    }
    ws.glowOct2.assign(baseAlpha2.begin(), baseAlpha2.end());
    ws.glowOct3.assign(count4, 0.F);
    auto& oct1 = ws.glowOct1;
    auto& oct2 = ws.glowOct2;
    auto& oct3 = ws.glowOct3;

    const double resScale = static_cast<double>(w2) / static_cast<double>(canvasWidth);
    const double resMul = resScale * 2.0;
    const double baseSigma = std::clamp(glowOpts.sigma, 0.05, 32.0);
    const int r1 = std::max(1, static_cast<int>(std::lround(std::min(baseSigma * 0.28 * resMul, 10.0))));
    const int r2 = std::max(1, static_cast<int>(std::lround(std::min(baseSigma * 0.48 * resMul, 18.0))));
    const int r3 = std::max(1, static_cast<int>(std::lround(std::min(baseSigma * 0.95 * resMul, 24.0))));

    if (doBlur) {
        for (int y = 0; y < h4; ++y) {
            const int sy0 = y * 2;
            const int sy1 = std::min(sy0 + 1, h2 - 1);
            const std::size_t r0 = static_cast<std::size_t>(sy0 * w2);
            const std::size_t r1Row = static_cast<std::size_t>(sy1 * w2);
            const std::size_t dstR = static_cast<std::size_t>(y * w4);
            for (int x = 0; x < w4; ++x) {
                const int sx0 = x * 2;
                const int sx1 = std::min(sx0 + 1, w2 - 1);
                oct3[dstR + static_cast<std::size_t>(x)] = 0.25F * (
                    baseAlpha2[r0 + static_cast<std::size_t>(sx0)] +
                    baseAlpha2[r0 + static_cast<std::size_t>(sx1)] +
                    baseAlpha2[r1Row + static_cast<std::size_t>(sx0)] +
                    baseAlpha2[r1Row + static_cast<std::size_t>(sx1)]);
            }
        }

        // O(1) 3-pass box blur converges smoothly to a true Gaussian at any sigma.
        boxBlur1Channel(oct1, ws.glowTemp, w2, h2, r1);
        boxBlur1Channel(oct1, ws.glowTemp, w2, h2, r1);

        boxBlur1Channel(oct2, ws.glowTemp, w2, h2, r2);
        boxBlur1Channel(oct2, ws.glowTemp, w2, h2, r2);
        boxBlur1Channel(oct2, ws.glowTemp, w2, h2, r2);

        boxBlur1Channel(oct3, ws.glowTemp4, w4, h4, r3);
        boxBlur1Channel(oct3, ws.glowTemp4, w4, h4, r3);
        boxBlur1Channel(oct3, ws.glowTemp4, w4, h4, r3);
    } else {
        // Sub-pixel edge anti-aliasing for crisp glow_sigma == 0.0 ribbon.
        edgeAntiAlias1Channel(oct1, ws.glowTemp, w2, h2);
        edgeAntiAlias1Channel(oct1, ws.glowTemp, w2, h2);
        ws.glowOct2.assign(oct1.begin(), oct1.end());
        for (int y = 0; y < h4; ++y) {
            const int sy0 = y * 2;
            const int sy1 = std::min(sy0 + 1, h2 - 1);
            const std::size_t r0 = static_cast<std::size_t>(sy0 * w2);
            const std::size_t r1Row = static_cast<std::size_t>(sy1 * w2);
            const std::size_t dstR = static_cast<std::size_t>(y * w4);
            for (int x = 0; x < w4; ++x) {
                const int sx0 = x * 2;
                const int sx1 = std::min(sx0 + 1, w2 - 1);
                oct3[dstR + static_cast<std::size_t>(x)] = 0.25F * (
                    oct1[r0 + static_cast<std::size_t>(sx0)] +
                    oct1[r0 + static_cast<std::size_t>(sx1)] +
                    oct1[r1Row + static_cast<std::size_t>(sx0)] +
                    oct1[r1Row + static_cast<std::size_t>(sx1)]);
            }
        }
    }

    float peakBase = 0.F;
    for (float v : baseAlpha2)
        if (v > peakBase) peakBase = v;
    const float normScale = peakBase > 1e-4F ? (1.F / std::max(peakBase, 0.30F)) : 1.F;

    const float tailR = static_cast<float>((glowOpts.tailColorRGB >> 16) & 0xFFu) / 255.F;
    const float tailG = static_cast<float>((glowOpts.tailColorRGB >> 8) & 0xFFu) / 255.F;
    const float tailB = static_cast<float>(glowOpts.tailColorRGB & 0xFFu) / 255.F;

    const float bodyR = static_cast<float>((glowOpts.colorRGB >> 16) & 0xFFu) / 255.F;
    const float bodyG = static_cast<float>((glowOpts.colorRGB >> 8) & 0xFFu) / 255.F;
    const float bodyB = static_cast<float>(glowOpts.colorRGB & 0xFFu) / 255.F;

    const float sf = static_cast<float>(std::clamp(speedFactor, 0.0, 1.0));
    const float gain = static_cast<float>(std::clamp(glowOpts.opacity, 0.0, 16.0)) * (0.12F + 0.88F * sf) * normScale;
    const float burn = static_cast<float>(std::clamp(glowOpts.burn, 0.0, 6.0)) * (0.20F + 1.15F * sf);
    const float toneK = 0.85F + burn * 0.55F;
    const float burnSpeedK = burn * (0.35F + 0.55F * sf) * 0.60F;
    const float rgbOutK = 1.15F + 0.35F * burn;

    const int outW = w2;
    const int outH = h2;
    const std::size_t outCount = static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH);

    BlurBitmap result;
    result.width = outW;
    result.height = outH;
    result.bgra.assign(outCount * 4, 0);

    (void)count2;
    std::uint8_t maxAlpha = 0;
    const int feather = doBlur ? std::clamp(static_cast<int>(std::ceil(glowOpts.sigma * 1.5 * resScale)), 2, 24) : 0;

    for (int y = 0; y < outH; ++y) {
        const std::size_t row2 = static_cast<std::size_t>(y * w2);
        const int distY = doBlur ? std::min(y, outH - 1 - y) : 999999;
        const float pyCenter = static_cast<float>(y) + 0.5F;
        for (int x = 0; x < outW; ++x) {
            const std::size_t idx2 = row2 + static_cast<std::size_t>(x);
            const float e1 = oct1[idx2];
            const float e2 = oct2[idx2];
            const float e3 = sample1ChannelBilinear(oct3, w4, h4, x, y, w2, h2);

            float energy = (e1 * 0.65F + e2 * 0.85F + e3 * 0.75F) * gain;
            if (energy <= 1e-4F)
                continue;

            // Smooth weighted polyline projection with temporal head priority (#3).
            // Kept branchless for GCC auto-vectorization over <= 16 segments.
            float prog = 1.F;
            if (grad.count > 0) {
                const float pxCenter = static_cast<float>(x) + 0.5F;
                float wSum = 0.F;
                float wpSum = 0.F;
                for (int s = 0; s < grad.count; ++s) {
                    const auto& seg = grad.segs[s];
                    const float t = clamp01(((pxCenter - seg.ax) * seg.dx + (pyCenter - seg.ay) * seg.dy) * seg.invLenSq);
                    const float cx = seg.ax + seg.dx * t;
                    const float cy = seg.ay + seg.dy * t;
                    const float ddx = pxCenter - cx;
                    const float ddy = pyCenter - cy;
                    const float d2 = ddx * ddx + ddy * ddy;
                    const float segProg = seg.sA + (seg.sB - seg.sA) * t;
                    const float invD = 1.F / (d2 + 8.F);
                    const float w = (1.F + 0.45F * segProg) * invD * invD;
                    wSum += w;
                    wpSum += w * segProg;
                }
                prog = wSum > 0.F ? clamp01(wpSum / wSum) : 1.F;
            }
            const float env = prog * prog * (3.F - 2.F * prog);
            energy *= env;
            if (energy <= 1e-4F)
                continue;

            if (doBlur && feather > 0) {
                const int distEdge = std::min(distY, std::min(x, outW - 1 - x));
                if (distEdge < feather) {
                    const float t = static_cast<float>(distEdge) / static_cast<float>(feather);
                    energy *= t * t * (3.F - 2.F * t);
                    if (energy <= 1e-4F)
                        continue;
                }
            }

            float rCol = tailR + (bodyR - tailR) * prog;
            float gCol = tailG + (bodyG - tailG) * prog;
            float bCol = tailB + (bodyB - tailB) * prog;

            const float emission = fastToneMap(energy * toneK);
            const float rawHeat = clamp01(energy * (0.55F + 0.60F * prog) - 0.16F);
            const float coreHeat = rawHeat * rawHeat * (3.F - 2.F * rawHeat);
            const float whiteHot = clamp01(coreHeat * burnSpeedK);
            rCol += (1.F - rCol) * whiteHot;
            gCol += (1.F - gCol) * whiteHot;
            bCol += (1.F - bCol) * whiteHot;

            const float edgeCov = doBlur ? 1.F : clamp01(energy * 2.6F);
            const float edgeAA = edgeCov * edgeCov * (3.F - 2.F * edgeCov);
            const float rgbScale = clamp01(emission * rgbOutK) * edgeAA;
            const float alphaOut = clamp01(emission * 0.24F) * edgeAA;
            const auto outR = static_cast<std::uint8_t>(std::lround(clamp01(rCol * rgbScale) * 255.F));
            const auto outG = static_cast<std::uint8_t>(std::lround(clamp01(gCol * rgbScale) * 255.F));
            const auto outB = static_cast<std::uint8_t>(std::lround(clamp01(bCol * rgbScale) * 255.F));
            const auto outA = static_cast<std::uint8_t>(std::lround(alphaOut * 255.F));

            if (outR == 0 && outG == 0 && outB == 0 && outA == 0)
                continue;

            const std::uint8_t peakChannel = std::max({outR, outG, outB, outA});
            if (peakChannel > maxAlpha) maxAlpha = peakChannel;
            const std::size_t offset = idx2 * 4;
            result.bgra[offset + 0] = outB;
            result.bgra[offset + 1] = outG;
            result.bgra[offset + 2] = outR;
            result.bgra[offset + 3] = outA;
        }
    }

    result.maxAlpha = maxAlpha;
    return result;
}

BlurBitmap rasterizeGlowTrail(int canvasWidth, int canvasHeight,
                              const std::vector<RasterPoint>& trailPoints,
                              const GlowOptions& glowOpts,
                              double speedFactor,
                              RasterWorkspace* workspace) {
    BlurBitmap empty;
    if (!glowOpts.enabled || canvasWidth <= 0 || canvasHeight <= 0 || trailPoints.empty())
        return empty;
    if (canvasWidth > MAX_RASTER_DIMENSION || canvasHeight > MAX_RASTER_DIMENSION)
        return empty;

    RasterWorkspace localWorkspace;
    RasterWorkspace& ws = workspace ? *workspace : localWorkspace;

    const double glowResScale = std::clamp(glowOpts.resolution, 0.5, 1.0);
    const int w2 = std::max(1, static_cast<int>(std::lround(canvasWidth * glowResScale)));
    const int h2 = std::max(1, static_cast<int>(std::lround(canvasHeight * glowResScale)));
    const std::size_t count2 = static_cast<std::size_t>(w2) * static_cast<std::size_t>(h2);

    ws.glowAlpha.assign(count2, 0.F);

    const float scaleX = static_cast<float>(w2) / static_cast<float>(canvasWidth);
    const float scaleY = static_cast<float>(h2) / static_cast<float>(canvasHeight);
    const float headRadius = std::max(1.0F, static_cast<float>(glowOpts.trailWidth) * 0.5F * scaleX);
    const auto grad = buildPolylineGrad(trailPoints, 0.F, 0.F, scaleX, scaleY);

    // Pure analytical vector ribbon (signed-distance field to the simplified polyline).
    // ZERO cursor-sprite stamping: mathematically impossible to show repeated arrow silhouettes.
    if (grad.count > 0) {
        // Compute a tight bounding box around the polyline + headRadius + AA margin
        // so we skip empty pixels completely.
        float minX = 1e30F, minY = 1e30F, maxX = -1e30F, maxY = -1e30F;
        for (int s = 0; s < grad.count; ++s) {
            const auto& seg = grad.segs[s];
            const float bx = seg.ax + seg.dx;
            const float by = seg.ay + seg.dy;
            minX = std::min({minX, seg.ax, bx});
            minY = std::min({minY, seg.ay, by});
            maxX = std::max({maxX, seg.ax, bx});
            maxY = std::max({maxY, seg.ay, by});
        }
        const float margin = headRadius * 1.6F + 2.F;
        const int x0 = std::max(0, static_cast<int>(std::floor(minX - margin)));
        const int y0 = std::max(0, static_cast<int>(std::floor(minY - margin)));
        const int x1 = std::min(w2 - 1, static_cast<int>(std::ceil(maxX + margin)));
        const int y1 = std::min(h2 - 1, static_cast<int>(std::ceil(maxY + margin)));

        for (int y = y0; y <= y1; ++y) {
            const float py = static_cast<float>(y) + 0.5F;
            const std::size_t row = static_cast<std::size_t>(y * w2);
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F;
                float bestDistSq = 1e30F;
                float bestProg = 0.F;
                for (int s = 0; s < grad.count; ++s) {
                    const auto& seg = grad.segs[s];
                    const float t = clamp01(((px - seg.ax) * seg.dx + (py - seg.ay) * seg.dy) * seg.invLenSq);
                    const float cx = seg.ax + seg.dx * t;
                    const float cy = seg.ay + seg.dy * t;
                    const float ddx = px - cx;
                    const float ddy = py - cy;
                    const float d2 = ddx * ddx + ddy * ddy;
                    if (d2 < bestDistSq) {
                        bestDistSq = d2;
                        bestProg = seg.sA + (seg.sB - seg.sA) * t;
                    }
                }
                const float radius = headRadius * (0.12F + 0.88F * std::pow(bestProg, 0.65F));
                const float aaWidth = std::max(1.0F, radius * 0.45F);
                const float outer = radius + aaWidth * 0.5F;
                if (bestDistSq >= outer * outer)
                    continue;
                const float dist = std::sqrt(bestDistSq);
                const float cov = clamp01((outer - dist) / aaWidth);
                ws.glowAlpha[row + static_cast<std::size_t>(x)] = cov * cov * (3.F - 2.F * cov);
            }
        }
    } else {
        // Stationary fade fallback: smooth circular glow at the last point.
        const float cx = static_cast<float>(trailPoints.back().x) * scaleX;
        const float cy = static_cast<float>(trailPoints.back().y) * scaleY;
        const float aaWidth = std::max(1.0F, headRadius * 0.45F);
        const float outer = headRadius + aaWidth * 0.5F;
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - outer - 1.F)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - outer - 1.F)));
        const int x1 = std::min(w2 - 1, static_cast<int>(std::ceil(cx + outer + 1.F)));
        const int y1 = std::min(h2 - 1, static_cast<int>(std::ceil(cy + outer + 1.F)));
        for (int y = y0; y <= y1; ++y) {
            const float dy = static_cast<float>(y) + 0.5F - cy;
            const std::size_t row = static_cast<std::size_t>(y * w2);
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) + 0.5F - cx;
                const float dist = std::hypot(dx, dy);
                if (dist >= outer)
                    continue;
                const float cov = clamp01((outer - dist) / aaWidth);
                ws.glowAlpha[row + static_cast<std::size_t>(x)] = cov * cov * (3.F - 2.F * cov);
            }
        }
    }

    return finishAdditiveGlow(canvasWidth, canvasHeight, w2, h2, ws.glowAlpha, grad, glowOpts, speedFactor, ws);
}

static int computeConvexHullStack(const HullPoint* inPts, int inCount, HullPoint* outPts) {
    if (inCount <= 2) {
        for (int i = 0; i < inCount; ++i) outPts[i] = inPts[i];
        return inCount;
    }
    HullPoint sorted[64];
    const int n = std::min(inCount, 64);
    for (int i = 0; i < n; ++i) sorted[i] = inPts[i];
    std::sort(sorted, sorted + n, [](const HullPoint& a, const HullPoint& b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });

    auto cross = [](const HullPoint& o, const HullPoint& a, const HullPoint& b) {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    };

    HullPoint lower[64];
    int lCount = 0;
    for (int i = 0; i < n; ++i) {
        if (i > 0 && std::abs(sorted[i].x - sorted[i - 1].x) < 1e-4F &&
            std::abs(sorted[i].y - sorted[i - 1].y) < 1e-4F)
            continue;
        while (lCount >= 2 && cross(lower[lCount - 2], lower[lCount - 1], sorted[i]) <= 0.F)
            --lCount;
        lower[lCount++] = sorted[i];
    }

    HullPoint upper[64];
    int uCount = 0;
    for (int i = n - 1; i >= 0; --i) {
        if (i < n - 1 && std::abs(sorted[i].x - sorted[i + 1].x) < 1e-4F &&
            std::abs(sorted[i].y - sorted[i + 1].y) < 1e-4F)
            continue;
        while (uCount >= 2 && cross(upper[uCount - 2], upper[uCount - 1], sorted[i]) <= 0.F)
            --uCount;
        upper[uCount++] = sorted[i];
    }

    int outCount = 0;
    for (int i = 0; i < lCount - 1 && outCount < 64; ++i) outPts[outCount++] = lower[i];
    for (int i = 0; i < uCount - 1 && outCount < 64; ++i) outPts[outCount++] = upper[i];
    return outCount;
}

BlurBitmap rasterizeGlowTrailHull(int canvasWidth, int canvasHeight,
                                  const std::vector<RasterPoint>& trailPoints,
                                  const PreparedCursor& cursor,
                                  const GlowOptions& glowOpts,
                                  double speedFactor,
                                  RasterWorkspace* workspace) {
    if (cursor.hull.size() < 3)
        return rasterizeGlowTrail(canvasWidth, canvasHeight, trailPoints, glowOpts, speedFactor, workspace);

    BlurBitmap empty;
    if (!glowOpts.enabled || canvasWidth <= 0 || canvasHeight <= 0 || trailPoints.empty())
        return empty;
    if (canvasWidth > MAX_RASTER_DIMENSION || canvasHeight > MAX_RASTER_DIMENSION)
        return empty;

    RasterWorkspace localWorkspace;
    RasterWorkspace& ws = workspace ? *workspace : localWorkspace;

    const double glowResScale = std::clamp(glowOpts.resolution, 0.5, 1.0);
    const int w2 = std::max(1, static_cast<int>(std::lround(canvasWidth * glowResScale)));
    const int h2 = std::max(1, static_cast<int>(std::lround(canvasHeight * glowResScale)));
    const std::size_t count2 = static_cast<std::size_t>(w2) * static_cast<std::size_t>(h2);

    ws.glowAlpha.assign(count2, 0.F);

    const float scaleX = static_cast<float>(w2) / static_cast<float>(canvasWidth);
    const float scaleY = static_cast<float>(h2) / static_cast<float>(canvasHeight);
    const auto grad = buildPolylineGrad(trailPoints, 0.F, 0.F, scaleX, scaleY);

    const int hCount = static_cast<int>(std::min<std::size_t>(cursor.hull.size(), 16));
    HullPoint scaledHull[16]{};
    for (int i = 0; i < hCount; ++i) {
        scaledHull[i] = {cursor.hull[static_cast<std::size_t>(i)].x * scaleX,
                         cursor.hull[static_cast<std::size_t>(i)].y * scaleY};
    }

    auto rasterizeConvexPoly = [&](const HullPoint* poly, int pCount) {
        if (pCount < 3)
            return;
        // Outward unit normals for CCW convex polygon.
        float nx[64]{}, ny[64]{};
        float minX = 1e30F, minY = 1e30F, maxX = -1e30F, maxY = -1e30F;
        for (int i = 0; i < pCount; ++i) {
            const auto& a = poly[i];
            const auto& b = poly[(i + 1) % pCount];
            minX = std::min(minX, a.x);
            minY = std::min(minY, a.y);
            maxX = std::max(maxX, a.x);
            maxY = std::max(maxY, a.y);
            const float ex = b.x - a.x;
            const float ey = b.y - a.y;
            const float len = std::hypot(ex, ey);
            if (len > 1e-5F) {
                // CCW edge tangent (ex, ey) => outward right-hand normal (ey, -ex).
                nx[i] = ey / len;
                ny[i] = -ex / len;
            }
        }
        constexpr float aaWidth = 1.25F;
        const int x0 = std::max(0, static_cast<int>(std::floor(minX - aaWidth)));
        const int y0 = std::max(0, static_cast<int>(std::floor(minY - aaWidth)));
        const int x1 = std::min(w2 - 1, static_cast<int>(std::ceil(maxX + aaWidth)));
        const int y1 = std::min(h2 - 1, static_cast<int>(std::ceil(maxY + aaWidth)));
        for (int y = y0; y <= y1; ++y) {
            const float py = static_cast<float>(y) + 0.5F;
            const std::size_t row = static_cast<std::size_t>(y * w2);
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F;
                float maxDist = -1e30F;
                for (int i = 0; i < pCount; ++i) {
                    const float d = (px - poly[i].x) * nx[i] + (py - poly[i].y) * ny[i];
                    if (d > maxDist) maxDist = d;
                    if (maxDist >= aaWidth) break;
                }
                if (maxDist >= aaWidth)
                    continue;
                const float cov = maxDist <= 0.F ? 1.F : clamp01(1.F - maxDist / aaWidth);
                const float aa = cov * cov * (3.F - 2.F * cov);
                float& dst = ws.glowAlpha[row + static_cast<std::size_t>(x)];
                if (aa > dst) dst = aa;
            }
        }
    };

    if (grad.count > 0) {
        HullPoint combined[32]{};
        HullPoint swept[64]{};
        for (int s = 0; s < grad.count; ++s) {
            const auto& seg = grad.segs[s];
            const float sA = 0.14F + 0.86F * std::pow(seg.sA, 0.65F);
            const float sB = 0.14F + 0.86F * std::pow(seg.sB, 0.65F);
            const float bx = seg.ax + seg.dx;
            const float by = seg.ay + seg.dy;
            for (int i = 0; i < hCount; ++i) {
                combined[i] = {seg.ax + scaledHull[i].x * sA, seg.ay + scaledHull[i].y * sA};
                combined[hCount + i] = {bx + scaledHull[i].x * sB, by + scaledHull[i].y * sB};
            }
            const int sweptCount = computeConvexHullStack(combined, hCount * 2, swept);
            rasterizeConvexPoly(swept, sweptCount);
        }
    } else {
        const float cx = static_cast<float>(trailPoints.back().x) * scaleX;
        const float cy = static_cast<float>(trailPoints.back().y) * scaleY;
        HullPoint poly[16]{};
        for (int i = 0; i < hCount; ++i)
            poly[i] = {cx + scaledHull[i].x, cy + scaledHull[i].y};
        rasterizeConvexPoly(poly, hCount);
    }

    return finishAdditiveGlow(canvasWidth, canvasHeight, w2, h2, ws.glowAlpha, grad, glowOpts, speedFactor, ws);
}

MotionEffectsResult rasterizeMotionEffects(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                                           const std::vector<RasterPoint>& path,
                                           bool wantBlur, double blurOpacity, double blurSigma,
                                           const GlowOptions& glowOpts,
                                           RasterWorkspace* workspace) {
    MotionEffectsResult effects;
    if (!wantBlur && !glowOpts.enabled)
        return effects;
    if (!cursor.valid() || canvasWidth <= 0 || canvasHeight <= 0 || path.empty())
        throw std::invalid_argument("invalid motion-effects raster dimensions or input");
    if (canvasWidth > MAX_RASTER_DIMENSION || canvasHeight > MAX_RASTER_DIMENSION)
        throw std::invalid_argument("motion-effects canvas exceeds the safety limit");

    blurOpacity = std::clamp(blurOpacity, 0.0, 16.0);
    blurSigma = std::clamp(blurSigma, 0.0, 16.0);

    double weightSum = 0.0;
    for (const auto& point : path)
        weightSum += std::max(0.0, point.weight);
    if (weightSum <= 0.0)
        throw std::invalid_argument("motion-effects path has no positive exposure weight");

    RasterWorkspace localWorkspace;
    RasterWorkspace& ws = workspace ? *workspace : localWorkspace;

    const std::size_t pixelCount = static_cast<std::size_t>(canvasWidth) * static_cast<std::size_t>(canvasHeight);
    if (wantBlur)
        ws.accumulation.assign(pixelCount, PixelF{});
    auto& accumulation = ws.accumulation;

    const int cursorWidth = cursor.width;
    const int cursorHeight = cursor.height;
    const auto& active = cursor.activePixels;
    const double invWeightSum = 1.0 / weightSum;

    const double glowResScale = std::clamp(glowOpts.resolution, 0.5, 1.0);
    const int gw2 = std::max(1, static_cast<int>(std::lround(canvasWidth * glowResScale)));
    const int gh2 = std::max(1, static_cast<int>(std::lround(canvasHeight * glowResScale)));
    const float gScaleX = static_cast<float>(gw2) / static_cast<float>(canvasWidth);
    const float gScaleY = static_cast<float>(gh2) / static_cast<float>(canvasHeight);
    if (glowOpts.enabled) {
        const std::size_t gcount = static_cast<std::size_t>(gw2) * static_cast<std::size_t>(gh2);
        ws.glowAlpha.assign(gcount, 0.F);
    }
    const std::size_t pathCount = path.size();

    // Single shared splat pass for blur and/or glow.
    for (std::size_t pIdx = 0; pIdx < pathCount; ++pIdx) {
        const auto& point = path[pIdx];
        const float temporalWeight = static_cast<float>(std::max(0.0, point.weight) * invWeightSum);
        if (temporalWeight <= 0.F)
            continue;

        const int baseX = static_cast<int>(std::floor(point.x));
        const int baseY = static_cast<int>(std::floor(point.y));
        const float fx = static_cast<float>(point.x - baseX);
        const float fy = static_cast<float>(point.y - baseY);
        const float w00 = temporalWeight * (1.F - fx) * (1.F - fy);
        const float w10 = temporalWeight * fx * (1.F - fy);
        const float w01 = temporalWeight * (1.F - fx) * fy;
        const float w11 = temporalWeight * fx * fy;

        if (wantBlur) {
            const bool fullyInside = baseX >= 0 && baseY >= 0 &&
                                     baseX + cursorWidth < canvasWidth &&
                                     baseY + cursorHeight < canvasHeight;

            if (fullyInside) {
                for (const auto& ap : active) {
                    const std::size_t dst0 = static_cast<std::size_t>((baseY + ap.y) * canvasWidth + baseX + ap.x);
                    const std::size_t dst1 = dst0 + static_cast<std::size_t>(canvasWidth);
                    addPixel(accumulation[dst0], ap.color, w00);
                    addPixel(accumulation[dst0 + 1], ap.color, w10);
                    addPixel(accumulation[dst1], ap.color, w01);
                    addPixel(accumulation[dst1 + 1], ap.color, w11);
                }
            } else {
                const float cornerWeights[4] = {w00, w10, w01, w11};
                const int offsetX[4] = {0, 1, 0, 1};
                const int offsetY[4] = {0, 0, 1, 1};
                for (const auto& ap : active) {
                    for (int corner = 0; corner < 4; ++corner) {
                        const int dx = baseX + ap.x + offsetX[corner];
                        const int dy = baseY + ap.y + offsetY[corner];
                        if (dx < 0 || dy < 0 || dx >= canvasWidth || dy >= canvasHeight)
                            continue;
                        addPixel(accumulation[static_cast<std::size_t>(dy * canvasWidth + dx)], ap.color,
                                 cornerWeights[corner]);
                    }
                }
            }
        }

        if (glowOpts.enabled) {
            // Pure flat silhouette splat (no per-copy env, no per-copy progress).
            // Overlapping cursor copies collapse to a single uniform ribbon with zero seams.
            const float minGx = static_cast<float>(point.x) * gScaleX;
            const float minGy = static_cast<float>(point.y) * gScaleY;
            const float maxGx = static_cast<float>(point.x + cursorWidth) * gScaleX;
            const float maxGy = static_cast<float>(point.y + cursorHeight) * gScaleY;
            const bool glowInside = minGx >= 0.F && minGy >= 0.F &&
                                    static_cast<int>(std::floor(maxGx)) + 1 < gw2 &&
                                    static_cast<int>(std::floor(maxGy)) + 1 < gh2;

            if (glowInside) {
                for (const auto& ap : active) {
                    const float sx = static_cast<float>(point.x + ap.x) * gScaleX;
                    const float sy = static_cast<float>(point.y + ap.y) * gScaleY;
                    const int gx = static_cast<int>(sx);
                    const int gy = static_cast<int>(sy);
                    const float gfx = sx - static_cast<float>(gx);
                    const float gfy = sy - static_cast<float>(gy);
                    const float baseA = ap.color.a;
                    const float gw00 = baseA * (1.F - gfx) * (1.F - gfy);
                    const float gw10 = baseA * gfx * (1.F - gfy);
                    const float gw01 = baseA * (1.F - gfx) * gfy;
                    const float gw11 = baseA * gfx * gfy;
                    const std::size_t i00 = static_cast<std::size_t>(gy * gw2 + gx);
                    const std::size_t i10 = i00 + 1;
                    const std::size_t i01 = i00 + static_cast<std::size_t>(gw2);
                    const std::size_t i11 = i01 + 1;
                    if (gw00 > ws.glowAlpha[i00]) ws.glowAlpha[i00] = gw00;
                    if (gw10 > ws.glowAlpha[i10]) ws.glowAlpha[i10] = gw10;
                    if (gw01 > ws.glowAlpha[i01]) ws.glowAlpha[i01] = gw01;
                    if (gw11 > ws.glowAlpha[i11]) ws.glowAlpha[i11] = gw11;
                }
            } else {
                for (const auto& ap : active) {
                    const float sx = static_cast<float>(point.x + ap.x) * gScaleX;
                    const float sy = static_cast<float>(point.y + ap.y) * gScaleY;
                    const int gx = static_cast<int>(std::floor(sx));
                    const int gy = static_cast<int>(std::floor(sy));
                    const float gfx = sx - static_cast<float>(gx);
                    const float gfy = sy - static_cast<float>(gy);
                    const float baseA = ap.color.a;
                    if (gx >= 0 && gy >= 0 && gx + 1 < gw2 && gy + 1 < gh2) {
                        const float gw00 = baseA * (1.F - gfx) * (1.F - gfy);
                        const float gw10 = baseA * gfx * (1.F - gfy);
                        const float gw01 = baseA * (1.F - gfx) * gfy;
                        const float gw11 = baseA * gfx * gfy;
                        const std::size_t i00 = static_cast<std::size_t>(gy * gw2 + gx);
                        const std::size_t i10 = i00 + 1;
                        const std::size_t i01 = i00 + static_cast<std::size_t>(gw2);
                        const std::size_t i11 = i01 + 1;
                        if (gw00 > ws.glowAlpha[i00]) ws.glowAlpha[i00] = gw00;
                        if (gw10 > ws.glowAlpha[i10]) ws.glowAlpha[i10] = gw10;
                        if (gw01 > ws.glowAlpha[i01]) ws.glowAlpha[i01] = gw01;
                        if (gw11 > ws.glowAlpha[i11]) ws.glowAlpha[i11] = gw11;
                    } else if (gx >= 0 && gy >= 0 && gx < gw2 && gy < gh2) {
                        const std::size_t idx = static_cast<std::size_t>(gy * gw2 + gx);
                        if (baseA > ws.glowAlpha[idx]) ws.glowAlpha[idx] = baseA;
                    }
                }
            }
        }
    }

    if (glowOpts.enabled) {
        const auto grad = buildPolylineGrad(path,
                                            static_cast<float>(cursorWidth) * 0.5F,
                                            static_cast<float>(cursorHeight) * 0.5F,
                                            gScaleX, gScaleY);
        effects.glow = finishAdditiveGlow(canvasWidth, canvasHeight, gw2, gh2,
                                          ws.glowAlpha, grad,
                                          glowOpts, glowOpts.speedFactor, ws);
    }

    if (wantBlur) {
        if (ws.kernel.empty() || std::abs(ws.cachedSigma - blurSigma) > 1e-6) {
            buildGaussianKernel(blurSigma, ws.kernel);
            ws.cachedSigma = blurSigma;
        }
        gaussianBlur(accumulation, ws.temp, canvasWidth, canvasHeight, ws.kernel);

        effects.blur.width = canvasWidth;
        effects.blur.height = canvasHeight;
        effects.blur.bgra.assign(pixelCount * 4, 0);

        const float opacityF = static_cast<float>(blurOpacity);
        std::uint8_t maxAlpha = 0;
        for (std::size_t i = 0; i < pixelCount; ++i) {
            const auto& pixel = accumulation[i];
            if (pixel.a <= 1e-6F)
                continue;

            const float alpha = clamp01(pixel.a * opacityF);
            const auto a = static_cast<std::uint8_t>(std::lround(alpha * 255.F));
            if (a == 0)
                continue;

            maxAlpha = std::max(maxAlpha, a);
            const float inverseAlpha = 1.F / pixel.a;

            const float redStraight = linearToSrgbFast(pixel.r * inverseAlpha);
            const float greenStraight = linearToSrgbFast(pixel.g * inverseAlpha);
            const float blueStraight = linearToSrgbFast(pixel.b * inverseAlpha);

            const auto toPremultipliedByte = [alpha](float channel) {
                return static_cast<std::uint8_t>(std::lround(clamp01(channel * alpha) * 255.F));
            };

            const std::size_t offset = i * 4;
            effects.blur.bgra[offset + 0] = toPremultipliedByte(blueStraight);
            effects.blur.bgra[offset + 1] = toPremultipliedByte(greenStraight);
            effects.blur.bgra[offset + 2] = toPremultipliedByte(redStraight);
            effects.blur.bgra[offset + 3] = a;
        }
        effects.blur.maxAlpha = maxAlpha;
    }

    return effects;
}

BlurBitmap rasterizeAfterimage(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma,
                               RasterWorkspace* workspace) {
    if (!cursor.valid() || canvasWidth <= 0 || canvasHeight <= 0 || path.empty())
        throw std::invalid_argument("invalid afterimage raster dimensions or input");
    if (canvasWidth > MAX_RASTER_DIMENSION || canvasHeight > MAX_RASTER_DIMENSION)
        throw std::invalid_argument("afterimage canvas exceeds the safety limit");

    opacity = std::clamp(opacity, 0.0, 2.0);
    gaussianSigma = std::clamp(gaussianSigma, 0.0, 16.0);

    RasterWorkspace localWorkspace;
    RasterWorkspace& ws = workspace ? *workspace : localWorkspace;

    const std::size_t pixelCount = static_cast<std::size_t>(canvasWidth) * static_cast<std::size_t>(canvasHeight);
    ws.accumulation.assign(pixelCount, PixelF{});

    const int cursorWidth = cursor.width;
    const int cursorHeight = cursor.height;
    const auto& scaledSource = cursor.pixels;
    auto& accumulation = ws.accumulation;

    auto blendOver = [](PixelF& dst, const PixelF& src, float factor) {
        const float srcA = src.a * factor;
        if (srcA <= 1e-6F)
            return;
        const float inv = 1.F - srcA;
        dst.r = src.r * factor + dst.r * inv;
        dst.g = src.g * factor + dst.g * inv;
        dst.b = src.b * factor + dst.b * inv;
        dst.a = srcA + dst.a * inv;
    };

    const float opacityF = static_cast<float>(opacity);
    // Composite oldest (tail) to newest (head) so newer afterimages naturally
    // sit on top and keep full head opacity regardless of trail length.
    for (const auto& point : path) {
        const float copyOpacity = clamp01(static_cast<float>(std::max(0.0, point.weight)) * opacityF);
        if (copyOpacity <= 1e-4F)
            continue;

        const int baseX = static_cast<int>(std::floor(point.x));
        const int baseY = static_cast<int>(std::floor(point.y));
        const float fx = static_cast<float>(point.x - baseX);
        const float fy = static_cast<float>(point.y - baseY);

        // Snap near-integer positions directly for crisp silhouettes; otherwise
        // sample at sub-pixel offset without smearing across 4 pixels.
        const bool snap = (fx <= 0.15F || fx >= 0.85F) && (fy <= 0.15F || fy >= 0.85F);
        const int dstX = baseX + (fx >= 0.5F ? 1 : 0);
        const int dstY = baseY + (fy >= 0.5F ? 1 : 0);

        if (snap) {
            const int sxStart = std::max(0, -dstX);
            const int syStart = std::max(0, -dstY);
            const int sxEnd = std::min(cursorWidth, canvasWidth - dstX);
            const int syEnd = std::min(cursorHeight, canvasHeight - dstY);
            for (int sy = syStart; sy < syEnd; ++sy) {
                const std::size_t srcRow = static_cast<std::size_t>(sy * cursorWidth);
                const std::size_t dstRow = static_cast<std::size_t>((dstY + sy) * canvasWidth + dstX);
                for (int sx = sxStart; sx < sxEnd; ++sx) {
                    const auto& sample = scaledSource[srcRow + static_cast<std::size_t>(sx)];
                    if (sample.a <= 0.F)
                        continue;
                    blendOver(accumulation[dstRow + static_cast<std::size_t>(sx)], sample, copyOpacity);
                }
            }
        } else {
            const int sxStart = std::max(0, -baseX - 1);
            const int syStart = std::max(0, -baseY - 1);
            const int sxEnd = std::min(cursorWidth, canvasWidth - baseX);
            const int syEnd = std::min(cursorHeight, canvasHeight - baseY);
            const float w00 = (1.F - fx) * (1.F - fy);
            const float w10 = fx * (1.F - fy);
            const float w01 = (1.F - fx) * fy;
            const float w11 = fx * fy;
            for (int sy = syStart; sy < syEnd; ++sy) {
                const int dy = baseY + sy;
                for (int sx = sxStart; sx < sxEnd; ++sx) {
                    const int dx = baseX + sx;
                    const float rx = static_cast<float>(dx) - static_cast<float>(point.x);
                    const float ry = static_cast<float>(dy) - static_cast<float>(point.y);
                    (void)rx; (void)ry;
                    PixelF sample{};
                    auto accumulateSrc = [&](int ox, int oy, float w) {
                        const int px = sx - ox;
                        const int py = sy - oy;
                        if (px < 0 || py < 0 || px >= cursorWidth || py >= cursorHeight)
                            return;
                        addPixel(sample, scaledSource[static_cast<std::size_t>(py * cursorWidth + px)], w);
                    };
                    accumulateSrc(0, 0, w00);
                    accumulateSrc(1, 0, w10);
                    accumulateSrc(0, 1, w01);
                    accumulateSrc(1, 1, w11);
                    if (sample.a <= 0.F)
                        continue;
                    blendOver(accumulation[static_cast<std::size_t>(dy * canvasWidth + dx)], sample, copyOpacity);
                }
            }
        }
    }

    if (gaussianSigma > 0.01) {
        if (ws.kernel.empty() || std::abs(ws.cachedSigma - gaussianSigma) > 1e-6) {
            buildGaussianKernel(gaussianSigma, ws.kernel);
            ws.cachedSigma = gaussianSigma;
        }
        gaussianBlur(accumulation, ws.temp, canvasWidth, canvasHeight, ws.kernel);
    }

    BlurBitmap result;
    result.width = canvasWidth;
    result.height = canvasHeight;
    result.bgra.assign(pixelCount * 4, 0);

    std::uint8_t maxAlpha = 0;
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const auto& pixel = accumulation[i];
        if (pixel.a <= 1e-6F)
            continue;

        const float alpha = clamp01(pixel.a);
        const auto a = static_cast<std::uint8_t>(std::lround(alpha * 255.F));
        if (a == 0)
            continue;

        maxAlpha = std::max(maxAlpha, a);
        const float inverseAlpha = 1.F / pixel.a;

        const float redStraight = linearToSrgbFast(pixel.r * inverseAlpha);
        const float greenStraight = linearToSrgbFast(pixel.g * inverseAlpha);
        const float blueStraight = linearToSrgbFast(pixel.b * inverseAlpha);

        const auto toPremultipliedByte = [alpha](float channel) {
            return static_cast<std::uint8_t>(std::lround(clamp01(channel * alpha) * 255.F));
        };

        const std::size_t offset = i * 4;
        result.bgra[offset + 0] = toPremultipliedByte(blueStraight);
        result.bgra[offset + 1] = toPremultipliedByte(greenStraight);
        result.bgra[offset + 2] = toPremultipliedByte(redStraight);
        result.bgra[offset + 3] = a;
    }

    result.maxAlpha = maxAlpha;
    return result;
}

BlurBitmap rasterizeMotionBlur(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                               int cursorWidth, int cursorHeight, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma) {
    const auto prepared = prepareCursor(sourceRGBA, sourceWidth, sourceHeight, cursorWidth, cursorHeight);
    return rasterizeMotionBlur(prepared, canvasWidth, canvasHeight, path, opacity, gaussianSigma, nullptr);
}

} // namespace hcb
