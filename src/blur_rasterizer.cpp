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
    if (kernel.size() <= 1)
        return;

    const int radius = static_cast<int>(kernel.size() / 2);
    temp.assign(pixels.size(), PixelF{});

    // Track the nonzero support of each column after the horizontal pass.
    // Keep the original kernel order and clamped source coordinates.
    std::vector<int> firstY(static_cast<std::size_t>(width), height);
    std::vector<int> lastY(static_cast<std::size_t>(width), -1);
    for (int y = 0; y < height; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        int first = width, last = -1;
        for (int x = 0; x < width; ++x) {
            if (pixels[row + static_cast<std::size_t>(x)].a > 0.F) {
                first = std::min(first, x);
                last = x;
            }
        }
        if (last < 0)
            continue;
        for (int x = std::max(0, first - radius); x <= std::min(width - 1, last + radius); ++x) {
            auto& dst = temp[row + static_cast<std::size_t>(x)];
            const int begin = first == 0 ? -radius : std::max(-radius, first - x);
            const int end = last == width - 1 ? radius : std::min(radius, last - x);
            for (int k = begin; k <= end; ++k) {
                const auto& src = pixels[row + static_cast<std::size_t>(std::clamp(x + k, 0, width - 1))];
                if (src.a > 0.F)
                    addPixel(dst, src, kernel[static_cast<std::size_t>(k + radius)]);
            }
            if (dst.a > 0.F) {
                firstY[static_cast<std::size_t>(x)] = std::min(firstY[static_cast<std::size_t>(x)], y);
                lastY[static_cast<std::size_t>(x)] = y;
            }
        }
    }

    pixels.assign(temp.size(), PixelF{});
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int first = firstY[static_cast<std::size_t>(x)];
            const int last = lastY[static_cast<std::size_t>(x)];
            if (last < 0 || y < first - radius || y > last + radius)
                continue;
            auto& dst = pixels[static_cast<std::size_t>(y) * width + x];
            const int begin = first == 0 ? -radius : std::max(-radius, first - y);
            const int end = last == height - 1 ? radius : std::min(radius, last - y);
            for (int k = begin; k <= end; ++k) {
                const auto& src = temp[static_cast<std::size_t>(std::clamp(y + k, 0, height - 1)) * width + x];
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

    auto buildActiveList = [](PreparedCursor& p) {
        p.activePixels.clear();
        p.activePixels.reserve(p.pixels.size() / 2);
        for (int y = 0; y < p.height; ++y) {
            const std::size_t row = static_cast<std::size_t>(y * p.width);
            for (int x = 0; x < p.width; ++x) {
                const auto& c = p.pixels[row + static_cast<std::size_t>(x)];
                if (c.a > 0.F) {
                    p.activePixels.push_back({static_cast<std::uint16_t>(x),
                                              static_cast<std::uint16_t>(y), c});
                }
            }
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
    if (canvasWidth > 2048 || canvasHeight > 2048)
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

BlurBitmap rasterizeAfterimage(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma,
                               RasterWorkspace* workspace) {
    if (!cursor.valid() || canvasWidth <= 0 || canvasHeight <= 0 || path.empty())
        throw std::invalid_argument("invalid afterimage raster dimensions or input");
    if (canvasWidth > 2048 || canvasHeight > 2048)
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
