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

struct HullPoint {
    float x = 0.F;
    float y = 0.F;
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
    // Convex hull vertices of the cursor silhouette centered around (width/2, height/2),
    // computed once in prepareCursor() for pure vector Minkowski-sweep glow trails.
    std::vector<HullPoint> hull;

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
    // Persistent single-channel buffers for glow blur, progress, and arc-length
    // (eliminates per-frame heap allocations on steady-state frames).
    std::vector<float> glowAlpha;
    std::vector<float> glowTemp;
    std::vector<float> glowKernel;
    double cachedGlowSigma = -1.0;
    std::vector<float> glowProgress; // 0 = tail tip, 1 = head (for color gradient)
    std::vector<float> glowOct1;
    std::vector<float> glowOct2;
    std::vector<float> glowOct3;
    std::vector<float> glowTemp4;
    std::vector<float> glowSmoothProg;
    std::vector<float> glowProgWeight;
    std::vector<float> glowArcProg;
    std::vector<RasterPoint> ribbonPts;

    void clear() noexcept {
        accumulation.clear();
        temp.clear();
        kernel.clear();
        cachedSigma = -1.0;
        glowAlpha.clear();
        glowTemp.clear();
        glowKernel.clear();
        cachedGlowSigma = -1.0;
        glowProgress.clear();
        glowOct1.clear();
        glowOct2.clear();
        glowOct3.clear();
        glowTemp4.clear();
        glowSmoothProg.clear();
        glowProgWeight.clear();
        glowArcProg.clear();
        ribbonPts.clear();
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

struct GlowOptions {
    bool enabled = false;
    std::uint32_t colorRGB = 0x00FF55;     // main body color (0xRRGGBB)
    std::uint32_t coreColorRGB = 0xFFFFFF; // hot core / head color (0xRRGGBB)
    std::uint32_t tailColorRGB = 0x6B1A8B; // fading tip color (0xRRGGBB)
    double sigma = 8.0;
    double opacity = 1.2;
    double burn = 1.5;                     // core/tip intensity multiplier
    bool trailEnabled = true;              // tapered comet trail ribbon
    double trailWidth = 6.0;               // head radius in output px (unused in silhouette mode)
    double speedFactor = 1.0;              // 0..1 smooth speed ramp from plugin
    double resolution = 0.5;               // 0.5 (half-res fast) to 1.0 (full-res sharp)
};

struct MotionEffectsResult {
    BlurBitmap blur; // populated when wantBlur == true
    BlurBitmap glow; // populated when glow.enabled == true
};

// Shared single-splat pipeline: splats the cursor path ONCE into workspace.accumulation
// (if wantBlur) and/or workspace.glowAlpha/glowProgress (if glowOpts.enabled).
// Uses the 0.12.11-glow-seamless continuous arc-length glow with zero per-frame
// workspace allocations on steady-state frames.
MotionEffectsResult rasterizeMotionEffects(const PreparedCursor& cursor, int canvasWidth, int canvasHeight,
                                           const std::vector<RasterPoint>& path,
                                           bool wantBlur, double blurOpacity, double blurSigma,
                                           const GlowOptions& glowOpts,
                                           RasterWorkspace* workspace = nullptr);

// Glow-only fast path with optional tapered comet trail (0 = tail -> 1 = head).
BlurBitmap rasterizeGlowTrail(int canvasWidth, int canvasHeight,
                              const std::vector<RasterPoint>& trailPoints,
                              const GlowOptions& glowOpts,
                              double speedFactor,
                              RasterWorkspace* workspace = nullptr);

// Cursor-shaped vector glow: sweeps the cursor's precomputed convex hull along
// the simplified polyline (Minkowski sweep) with smooth head-to-tail taper.
// Zero cursor-sprite stamping and zero internal seams.
BlurBitmap rasterizeGlowTrailHull(int canvasWidth, int canvasHeight,
                                  const std::vector<RasterPoint>& trailPoints,
                                  const PreparedCursor& cursor,
                                  const GlowOptions& glowOpts,
                                  double speedFactor,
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
