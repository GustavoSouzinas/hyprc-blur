#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>

namespace hcb {

inline constexpr int MAX_RASTER_DIMENSION = 2048;

struct RasterPoint {
    double x = 0.0;
    double y = 0.0;
    double weight = 0.0; // normalized shutter-time contribution
};

struct PixelF {
    float r = 0.F; // premultiplied linearized channel
    float g = 0.F;
    float b = 0.F;
    float a = 0.F;
};

struct ActiveCursorPixel {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    PixelF color{};
};

struct PreparedCursor {
    int width = 0;
    int height = 0;
    // Pre-decoded linear-light premultiplied RGBA pixels scaled to the target
    // cursor dimensions (cursorWidth x cursorHeight).
    std::vector<PixelF> pixels;
    // Compact list of non-transparent pixels (skips ~60-80% empty cursor pixels
    // on every splat without changing a single output value).
    std::vector<ActiveCursorPixel> activePixels;

    bool valid() const noexcept {
        return width > 0 && height > 0 &&
               pixels.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }
};

struct RasterWorkspace {
    std::vector<PixelF> accumulation;
    std::vector<PixelF> temp;
    std::vector<float> kernel;
    double cachedSigma = -1.0;

    void clear() noexcept {
        accumulation.clear();
        temp.clear();
        kernel.clear();
        cachedSigma = -1.0;
    }
};

struct BlurBitmap {
    int width = 0;
    int height = 0;
    std::uint8_t maxAlpha = 0; // computed inline while encoding BGRA
    // Little-endian DRM_FORMAT_ARGB8888 byte order: B, G, R, A.
    std::vector<std::uint8_t> bgra;
};

// Decodes premultiplied sRGB RGBA8 into linear-light premultiplied PixelF and
// bilinearly scales it to cursorWidth x cursorHeight. Call once when the cursor
// texture or monitor scale changes and reuse the result across frames.
PreparedCursor prepareCursor(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                             int cursorWidth, int cursorHeight);

// Holds up to four scaled copies of one source image. Clear it whenever the
// source pixels change. Returned pointers remain valid until the next cache
// mutation.
class PreparedCursorCache {
  public:
    const PreparedCursor& get(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                              int cursorWidth, int cursorHeight);
    void clear() noexcept { m_entries.clear(); }
    std::size_t size() const noexcept { return m_entries.size(); }

  private:
    static constexpr std::size_t MAX_ENTRIES = 4;
    std::vector<PreparedCursor> m_entries;
};

// Fast path using a cached PreparedCursor and optional reusable workspace buffers.
BlurBitmap rasterizeMotionBlur(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma,
                               RasterWorkspace* workspace = nullptr);

// Windhawk-style afterimage composition: draws each cursor copy along `path`
// (ordered oldest tail -> newest head) using premultiplied Porter-Duff OVER in
// linear light with direct per-copy opacity (`point.weight * opacity`, NOT
// normalized by total weight sum). This keeps the trail solid behind the
// pointer regardless of total flick length and fades smoothly to zero at the tail.
BlurBitmap rasterizeAfterimage(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma,
                               RasterWorkspace* workspace = nullptr);

// Convenience overload preserving backward compatibility with the original API.
// The source is tightly packed premultiplied RGBA8, top row first.
// Output pixels are premultiplied BGRA8 for DRM_FORMAT_ARGB8888 / Hyprland GL.
BlurBitmap rasterizeMotionBlur(const std::uint8_t* sourceRGBA, int sourceWidth, int sourceHeight,
                               int cursorWidth, int cursorHeight, int canvasWidth, int canvasHeight,
                               const std::vector<RasterPoint>& path, double opacity, double gaussianSigma);

} // namespace hcb
