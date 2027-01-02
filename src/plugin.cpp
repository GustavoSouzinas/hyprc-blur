#include "motion_history.hpp"
#include "blur_rasterizer.hpp"
#include "exposure_path.hpp"

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopTimer.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>

#include <drm_fourcc.h>
#include <GLES3/gl32.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;

constexpr const char* PLUGIN_NAME = "hyprc-blur";
constexpr const char* PLUGIN_VERSION = "0.14.5-prs-merged";

// Config keys exposed under plugin:cursor_blur:* for Hyprland Lua config:
//   hl.config({ plugin = { cursor_blur = { ... } } })
namespace ConfigKeys {
constexpr const char* ENABLED = "plugin:cursor_blur:enabled";
constexpr const char* EXPOSURE_MS = "plugin:cursor_blur:exposure";
constexpr const char* FADE_TIME_MS = "plugin:cursor_blur:fade_time";
constexpr const char* MAX_LENGTH = "plugin:cursor_blur:max_length";
constexpr const char* GAUSSIAN_SIGMA = "plugin:cursor_blur:gaussian_sigma";
constexpr const char* OPACITY = "plugin:cursor_blur:opacity";
constexpr const char* MIN_SPEED = "plugin:cursor_blur:min_speed";
constexpr const char* FULL_SPEED = "plugin:cursor_blur:full_speed";
constexpr const char* TRAIL_FADE = "plugin:cursor_blur:trail_fade";
constexpr const char* HIDE_CURSOR_ON_MOTION = "plugin:cursor_blur:hide_cursor_on_motion";
constexpr const char* HIDE_SPEED = "plugin:cursor_blur:hide_speed";
constexpr const char* GLOW_ENABLED = "plugin:cursor_blur:glow_enabled";
constexpr const char* GLOW_COLOR = "plugin:cursor_blur:glow_color";
constexpr const char* GLOW_TAIL_COLOR = "plugin:cursor_blur:glow_tail_color";
constexpr const char* GLOW_SIGMA = "plugin:cursor_blur:glow_sigma";
constexpr const char* GLOW_OPACITY = "plugin:cursor_blur:glow_opacity";
constexpr const char* GLOW_BURN = "plugin:cursor_blur:glow_burn";
constexpr const char* GLOW_LENGTH = "plugin:cursor_blur:glow_length";
constexpr const char* GLOW_FADE_TIME = "plugin:cursor_blur:glow_fade_time";
constexpr const char* GLOW_MIN_SPEED = "plugin:cursor_blur:glow_min_speed";
constexpr const char* GLOW_FULL_SPEED = "plugin:cursor_blur:glow_full_speed";
constexpr const char* GLOW_RESOLUTION = "plugin:cursor_blur:glow_resolution";
constexpr const char* SPEED_DAMPING = "plugin:cursor_blur:damping";
constexpr const char* DEBUG = "plugin:cursor_blur:debug";
} // namespace ConfigKeys

// Native Hyprland 0.55+/0.57.2 V2 plugin configuration objects.
struct V2ConfigValues {
    SP<Config::Values::CBoolValue> enabled;
    SP<Config::Values::CIntValue> exposureMs;
    SP<Config::Values::CIntValue> fadeTimeMs;
    SP<Config::Values::CFloatValue> maxLength;
    SP<Config::Values::CFloatValue> gaussianSigma;
    SP<Config::Values::CFloatValue> opacity;
    SP<Config::Values::CFloatValue> minSpeed;
    SP<Config::Values::CFloatValue> fullSpeed;
    SP<Config::Values::CFloatValue> trailFade;
    SP<Config::Values::CBoolValue> hideCursorOnMotion;
    SP<Config::Values::CFloatValue> hideSpeed;
    SP<Config::Values::CBoolValue> glowEnabled;
    SP<Config::Values::CIntValue> glowColor;
    SP<Config::Values::CIntValue> glowTailColor;
    SP<Config::Values::CFloatValue> glowSigma;
    SP<Config::Values::CFloatValue> glowOpacity;
    SP<Config::Values::CFloatValue> glowBurn;
    SP<Config::Values::CFloatValue> glowLength;
    SP<Config::Values::CIntValue> glowFadeTimeMs;
    SP<Config::Values::CFloatValue> glowMinSpeed;
    SP<Config::Values::CFloatValue> glowFullSpeed;
    SP<Config::Values::CFloatValue> glowResolution;
    SP<Config::Values::CFloatValue> speedDampingMs;
    SP<Config::Values::CBoolValue> debug;
};

hcb::BlurConfig g_config{
    .samples = 16,
    .exposure = 10ms,
    .fadeTime = 18ms,
    .historyRetention = 85ms,
    .minSpeed = 800.0,
    .fullSpeed = 1400.0,
    .maxLength = 180.0,
    .opacity = 3.5,
    .oldSampleFade = 1.6,
    .stationaryEpsilon = 0.25,
    .gaussianSigma = 0.3,
};

bool g_enabled = true;
bool g_hideCursorOnMotion = true;
double g_hideSpeed = 830.0;
hcb::GlowOptions g_glow{
    .enabled = true,
    .colorRGB = 0xFFFF00,
    .coreColorRGB = 0xFFFFFF,
    .tailColorRGB = 0xFF00FF,
    .sigma = 0.9,
    .opacity = 1.0,
    .burn = 0.9,
    .trailEnabled = true,
    .trailWidth = 6.0,
    .speedFactor = 1.0,
    .resolution = 1.0,
};
double g_glowLength = 290.0;
std::chrono::milliseconds g_glowFadeTime{140};
double g_glowMinSpeed = 300.0;
double g_glowFullSpeed = 1400.0;
double g_speedDampingMs = 120.0;
bool g_debug = false;
V2ConfigValues g_cfg;

CFunctionHook* g_inputHook = nullptr;
CFunctionHook* g_absoluteInputHook = nullptr;
CFunctionHook* g_renderHook = nullptr;
CHyprSignalListener g_configReloadListener;
CHyprSignalListener g_monitorAddedListener;
CHyprSignalListener g_monitorRemovedListener;
CHyprSignalListener g_cursorChangedListener;
SP<CEventLoopTimer> g_fadeTimer;
hcb::MotionHistory g_history{g_config};
hcb::RasterWorkspace g_rasterWorkspace;
double g_dampedSpeed = 0.0;
hcb::TimePoint g_lastDampTime{};

// Each entry represents one software-cursor lock acquired by this plugin.
std::unordered_map<std::string, PHLMONITOR> g_cursorLocks;
bool g_pluginActive = false;
bool g_inputHookNotified = false;
bool g_motionCapturedNotified = false;
bool g_renderHookNotified = false;
bool g_blurSubmittedNotified = false;
std::unordered_set<std::string> g_reportedStages;
HANDLE g_pluginHandle = nullptr;
GLuint g_readbackFBO = 0;
std::unordered_map<std::string, CBox> g_lastBlurBoxes;

struct SourceCache {
    SP<Render::ITexture> texture;
    GLuint textureID = 0;
    int width = 0;
    int height = 0;
    std::uint32_t drmFormat = 0;
    int textureType = -1;
    std::uint64_t contentHash = 0;
    bool valid = false;
    std::uint8_t peakAlpha = 0;
    std::size_t alphaPixels = 0;
    hcb::TimePoint refreshed{};
    std::vector<std::uint8_t> rgbaTopDown;

    // LRU cache (max 4 entries) avoids re-scaling across mixed-DPI outputs.
    hcb::PreparedCursorCache prepared;
    bool dirty = false;

    void clear() noexcept {
        texture.reset();
        textureID = 0;
        width = 0;
        height = 0;
        drmFormat = 0;
        textureType = -1;
        contentHash = 0;
        valid = false;
        peakAlpha = 0;
        alphaPixels = 0;
        refreshed = {};
        rgbaTopDown.clear();
        prepared.clear();
        dirty = false;
    }
};

struct OutputTextureCache {
    SP<Render::ITexture> texture;
    int width = 0;
    int height = 0;
};

SourceCache g_sourceCache;
std::unordered_map<std::string, OutputTextureCache> g_outputTextures;
std::unordered_map<std::string, OutputTextureCache> g_outputGlowTextures;

using OnMouseMovedFn = void (*)(CInputManager*, IPointer::SMotionEvent);
using OnMouseWarpFn = void (*)(CInputManager*, IPointer::SMotionAbsoluteEvent);
using RenderSoftwareCursorsFn = void (*)(Pointer::CPointerManager*, Render::CRenderContext&, PHLMONITOR,
                                          const Time::steady_tp&, CRegion&, std::optional<Vector2D>, bool, bool);

double safeFiniteClamp(double value, double fallback, double lo, double hi) noexcept {
    return std::clamp(std::isfinite(value) ? value : fallback, lo, hi);
}

void resetDampedSpeed() noexcept {
    g_dampedSpeed = 0.0;
    g_lastDampTime = {};
}

double updateDampedSpeed(double rawSpeed, hcb::TimePoint now) {
    if (!std::isfinite(rawSpeed) || rawSpeed < 0.0)
        rawSpeed = 0.0;
    if (g_lastDampTime.time_since_epoch().count() == 0) {
        g_lastDampTime = now;
        g_dampedSpeed = rawSpeed;
        return g_dampedSpeed;
    }
    const double dtSec = std::clamp(std::chrono::duration<double>(now - g_lastDampTime).count(), 0.0, 0.025);
    g_lastDampTime = now;
    if (dtSec <= 0.0)
        return g_dampedSpeed;
    if (g_speedDampingMs <= 0.5) {
        g_dampedSpeed = rawSpeed;
        return g_dampedSpeed;
    }
    // Tunable asymmetric damping: crisp attack (35% of damping) + smooth release.
    const double releaseSec = g_speedDampingMs * 0.001;
    const double attackSec = std::max(0.002, releaseSec * 0.35);
    const double tau = rawSpeed > g_dampedSpeed ? attackSec : releaseSec;
    const double alpha = 1.0 - std::exp(-dtSec / tau);
    g_dampedSpeed += (rawSpeed - g_dampedSpeed) * alpha;
    if (g_dampedSpeed < 1.0 && rawSpeed <= 1.0)
        g_dampedSpeed = 0.0;
    return g_dampedSpeed;
}

double easeInOut(double t) noexcept {
    const double x = std::clamp(t, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

double dampedBlurIntensity(double speed, hcb::TimePoint now) {
    if (g_history.empty() || speed <= g_config.minSpeed)
        return 0.0;
    const double ageMs = std::max(0.0, std::chrono::duration<double, std::milli>(now - g_history.newestTime()).count());
    const double fadeMs = std::max(1.0, static_cast<double>(g_config.fadeTime.count()));
    const double freshness = easeInOut(1.0 - ageMs / fadeMs);
    if (freshness <= 0.0)
        return 0.0;
    const double span = std::max(1.0, g_config.fullSpeed - g_config.minSpeed);
    const double ramp = easeInOut((speed - g_config.minSpeed) / span);
    return ramp * freshness;
}

double computeGlowSpeedFactor(double speed, hcb::TimePoint now) {
    if (!g_glow.enabled || g_history.empty())
        return 0.0;
    const double span = std::max(1.0, g_glowFullSpeed - g_glowMinSpeed);
    const double rawSpeed = std::clamp((speed - g_glowMinSpeed) / span, 0.0, 1.0);
    const double smoothSpeed = easeInOut(rawSpeed);
    const double ageMs = std::max(0.0, std::chrono::duration<double, std::milli>(now - g_history.newestTime()).count());
    const double fadeMs = std::max(1.0, static_cast<double>(g_glowFadeTime.count()));
    const double fade = easeInOut(1.0 - ageMs / fadeMs);
    return smoothSpeed * fade;
}

std::uint64_t hashBytesFNV1a(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= static_cast<std::uint64_t>(data[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct PixelPackState {
    GLint alignment = 4;
    GLint rowLength = 0;
    GLint skipRows = 0;
    GLint skipPixels = 0;
    GLint pixelPackBuffer = 0;

    PixelPackState() {
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pixelPackBuffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    }

    ~PixelPackState() {
        glPixelStorei(GL_PACK_ALIGNMENT, alignment);
        glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
        glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
        glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pixelPackBuffer));
    }
};

struct PixelUnpackState {
    GLint alignment = 4;
    GLint rowLength = 0;
    GLint skipRows = 0;
    GLint skipPixels = 0;
    GLint pixelUnpackBuffer = 0;

    PixelUnpackState() {
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipRows);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipPixels);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pixelUnpackBuffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    }

    ~PixelUnpackState() {
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, skipRows);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, skipPixels);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(pixelUnpackBuffer));
    }
};

class ScopedFramebufferState {
  public:
    explicit ScopedFramebufferState(Render::GL::CHyprOpenGLImpl& backend) : m_backend(backend) {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_drawFramebuffer);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_readFramebuffer);
    }

    ~ScopedFramebufferState() {
        m_backend.bindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_drawFramebuffer));
        m_backend.bindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_readFramebuffer));
    }

    ScopedFramebufferState(const ScopedFramebufferState&) = delete;
    ScopedFramebufferState& operator=(const ScopedFramebufferState&) = delete;

  private:
    Render::GL::CHyprOpenGLImpl& m_backend;
    GLint m_drawFramebuffer = 0;
    GLint m_readFramebuffer = 0;
};

struct CursorPath {
    std::vector<hcb::RasterPoint> points;
    CBox bounds;
};

hcb::Vec2 toHcb(const Vector2D& value) {
    return {value.x, value.y};
}

void reportStageOnce(const std::string& key, const std::string& message,
                     const CHyprColor& color = CHyprColor{0.2, 0.65, 1.0, 1.0}) {
    if (!g_debug || !g_pluginHandle || !g_reportedStages.insert(key).second)
        return;
    HyprlandAPI::addNotification(g_pluginHandle, "[hyprc-blur] " + message, color, 6500);
}

void addClippedMonitorDamage(const PHLMONITOR& monitor, const CBox& box) {
    if (!monitor || box.empty())
        return;
    CBox monitorPixels{{0, 0}, monitor->m_size * monitor->m_scale};
    auto clipped = box.copy().intersection(monitorPixels);
    if (!clipped.empty()) {
        clipped.round();
        monitor->addDamage(clipped);
    }
}

void damageLastBlurBoxes() {
    if (!State::monitorState()) {
        g_lastBlurBoxes.clear();
        return;
    }
    for (const auto& monitor : State::monitorState()->monitors()) {
        if (!monitor)
            continue;
        const auto it = g_lastBlurBoxes.find(monitor->m_name);
        if (it != g_lastBlurBoxes.end())
            addClippedMonitorDamage(monitor, it->second);
    }
    g_lastBlurBoxes.clear();
}

void pruneDisconnectedMonitors() {
    if (!State::monitorState())
        return;
    std::unordered_set<std::string> active;
    for (const auto& monitor : State::monitorState()->monitors()) {
        if (monitor)
            active.insert(monitor->m_name);
    }

    for (auto it = g_lastBlurBoxes.begin(); it != g_lastBlurBoxes.end();) {
        if (!active.contains(it->first))
            it = g_lastBlurBoxes.erase(it);
        else
            ++it;
    }

    if (Render::GL::g_pHyprOpenGL) {
        bool needEGL = false;
        for (const auto& [name, _] : g_outputTextures) {
            if (!active.contains(name)) {
                needEGL = true;
                break;
            }
        }
        if (!needEGL) {
            for (const auto& [name, _] : g_outputGlowTextures) {
                if (!active.contains(name)) {
                    needEGL = true;
                    break;
                }
            }
        }
        if (needEGL) {
            Render::GL::g_pHyprOpenGL->makeEGLCurrent();
            for (auto it = g_outputTextures.begin(); it != g_outputTextures.end();) {
                if (!active.contains(it->first))
                    it = g_outputTextures.erase(it);
                else
                    ++it;
            }
            for (auto it = g_outputGlowTextures.begin(); it != g_outputGlowTextures.end();) {
                if (!active.contains(it->first))
                    it = g_outputGlowTextures.erase(it);
                else
                    ++it;
            }
        }
    }
}

void lockCursorForMonitor(const PHLMONITOR& monitor) {
    if (!g_pluginActive || (!g_enabled && !g_glow.enabled) || !Pointer::mgr() || !monitor ||
        !monitor->m_enabled || !monitor->m_output || monitor->isMirror() ||
        g_cursorLocks.contains(monitor->m_name))
        return;

    Pointer::mgr()->lockSoftwareForMonitor(monitor);
    g_cursorLocks.emplace(monitor->m_name, monitor);
}

void unlockCursorForMonitor(const std::string& name) {
    const auto it = g_cursorLocks.find(name);
    if (it == g_cursorLocks.end())
        return;
    if (Pointer::mgr() && State::monitorState())
        Pointer::mgr()->unlockSoftwareForMonitor(it->second);
    g_cursorLocks.erase(it);
}

void unlockAllCursorMonitors() {
    while (!g_cursorLocks.empty())
        unlockCursorForMonitor(g_cursorLocks.begin()->first);
}

void syncCursorLocks() {
    if (!g_pluginActive || (!g_enabled && !g_glow.enabled)) {
        unlockAllCursorMonitors();
        return;
    }
    if (!State::monitorState())
        return;
    for (const auto& monitor : State::monitorState()->monitors())
        lockCursorForMonitor(monitor);
}

void registerConfig(HANDLE handle) {
    g_cfg.enabled = makeShared<Config::Values::CBoolValue>(
        ConfigKeys::ENABLED, "enable cursor motion blur overlay", g_enabled);
    g_cfg.exposureMs = makeShared<Config::Values::CIntValue>(
        ConfigKeys::EXPOSURE_MS, "motion integration window in ms",
        static_cast<int64_t>(g_config.exposure.count()));
    g_cfg.fadeTimeMs = makeShared<Config::Values::CIntValue>(
        ConfigKeys::FADE_TIME_MS, "trail fade-out duration in ms after stopping",
        static_cast<int64_t>(g_config.fadeTime.count()));
    g_cfg.maxLength = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::MAX_LENGTH, "maximum trail length in logical pixels",
        static_cast<float>(g_config.maxLength));
    g_cfg.gaussianSigma = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GAUSSIAN_SIGMA, "Gaussian blur sigma in output pixels",
        static_cast<float>(g_config.gaussianSigma));
    g_cfg.opacity = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::OPACITY, "overall trail opacity gain",
        static_cast<float>(g_config.opacity));
    g_cfg.minSpeed = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::MIN_SPEED, "minimum pointer speed in logical px/s to activate blur",
        static_cast<float>(g_config.minSpeed));
    g_cfg.fullSpeed = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::FULL_SPEED, "pointer speed in logical px/s for full blur intensity",
        static_cast<float>(g_config.fullSpeed));
    g_cfg.trailFade = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::TRAIL_FADE, "exponent controlling how quickly the tail fades",
        static_cast<float>(g_config.oldSampleFade));
    g_cfg.hideCursorOnMotion = makeShared<Config::Values::CBoolValue>(
        ConfigKeys::HIDE_CURSOR_ON_MOTION, "hide the original cursor while moving above hide_speed",
        g_hideCursorOnMotion);
    g_cfg.hideSpeed = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::HIDE_SPEED, "pointer speed in logical px/s above which the original cursor is hidden",
        static_cast<float>(g_hideSpeed));
    g_cfg.glowEnabled = makeShared<Config::Values::CBoolValue>(
        ConfigKeys::GLOW_ENABLED, "enable cursor trail glow halo", g_glow.enabled);
    g_cfg.glowColor = makeShared<Config::Values::CIntValue>(
        ConfigKeys::GLOW_COLOR, "glow main RGB color as 0xRRGGBB",
        static_cast<int64_t>(g_glow.colorRGB));
    g_cfg.glowTailColor = makeShared<Config::Values::CIntValue>(
        ConfigKeys::GLOW_TAIL_COLOR, "glow trail tip RGB color as 0xRRGGBB",
        static_cast<int64_t>(g_glow.tailColorRGB));
    g_cfg.glowSigma = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_SIGMA, "glow spread radius in output pixels",
        static_cast<float>(g_glow.sigma));
    g_cfg.glowOpacity = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_OPACITY, "glow brightness intensity",
        static_cast<float>(g_glow.opacity));
    g_cfg.glowBurn = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_BURN, "how strongly the core burns toward white with speed",
        static_cast<float>(g_glow.burn));
    g_cfg.glowLength = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_LENGTH, "independent glow trail max length in logical px",
        static_cast<float>(g_glowLength));
    g_cfg.glowFadeTimeMs = makeShared<Config::Values::CIntValue>(
        ConfigKeys::GLOW_FADE_TIME, "independent glow trail fade duration in ms",
        static_cast<int64_t>(g_glowFadeTime.count()));
    g_cfg.glowMinSpeed = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_MIN_SPEED, "independent speed in px/s where glow starts ramping up",
        static_cast<float>(g_glowMinSpeed));
    g_cfg.glowFullSpeed = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_FULL_SPEED, "independent speed in px/s where glow reaches full brightness",
        static_cast<float>(g_glowFullSpeed));
    g_cfg.glowResolution = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::GLOW_RESOLUTION, "glow output resolution scale (0.5 = fast half-res, 1.0 = full-res sharp)",
        static_cast<float>(g_glow.resolution));
    g_cfg.speedDampingMs = makeShared<Config::Values::CFloatValue>(
        ConfigKeys::SPEED_DAMPING, "release damping time constant in ms for smooth easing (0 = raw)",
        static_cast<float>(g_speedDampingMs));
    g_cfg.debug = makeShared<Config::Values::CBoolValue>(
        ConfigKeys::DEBUG, "enable diagnostic Hyprland notifications",
        g_debug);

    HyprlandAPI::addConfigValueV2(handle, g_cfg.enabled);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.exposureMs);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.fadeTimeMs);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.maxLength);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.gaussianSigma);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.opacity);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.minSpeed);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.fullSpeed);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.trailFade);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.hideCursorOnMotion);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.hideSpeed);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowEnabled);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowColor);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowTailColor);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowSigma);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowOpacity);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowBurn);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowLength);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowFadeTimeMs);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowMinSpeed);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowFullSpeed);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.glowResolution);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.speedDampingMs);
    HyprlandAPI::addConfigValueV2(handle, g_cfg.debug);
}

void syncConfigFromHyprland() {
    const bool wasActive = g_enabled || g_glow.enabled;
    if (g_cfg.enabled)
        g_enabled = g_cfg.enabled->value();

    hcb::BlurConfig next = g_config;
    if (g_cfg.exposureMs)
        next.exposure = std::chrono::milliseconds{g_cfg.exposureMs->value()};
    if (g_cfg.fadeTimeMs)
        next.fadeTime = std::chrono::milliseconds{g_cfg.fadeTimeMs->value()};
    if (g_cfg.maxLength)
        next.maxLength = static_cast<double>(g_cfg.maxLength->value());
    if (g_cfg.gaussianSigma)
        next.gaussianSigma = static_cast<double>(g_cfg.gaussianSigma->value());
    if (g_cfg.opacity)
        next.opacity = static_cast<double>(g_cfg.opacity->value());
    if (g_cfg.minSpeed)
        next.minSpeed = static_cast<double>(g_cfg.minSpeed->value());
    if (g_cfg.fullSpeed)
        next.fullSpeed = static_cast<double>(g_cfg.fullSpeed->value());
    if (g_cfg.trailFade)
        next.oldSampleFade = static_cast<double>(g_cfg.trailFade->value());
    if (g_cfg.hideCursorOnMotion)
        g_hideCursorOnMotion = g_cfg.hideCursorOnMotion->value();
    if (g_cfg.hideSpeed)
        g_hideSpeed = safeFiniteClamp(static_cast<double>(g_cfg.hideSpeed->value()), 830.0, 0.0, 20000.0);
    if (g_cfg.glowEnabled)
        g_glow.enabled = g_cfg.glowEnabled->value();
    if (g_cfg.glowColor)
        g_glow.colorRGB = static_cast<std::uint32_t>(g_cfg.glowColor->value()) & 0xFFFFFFu;
    if (g_cfg.glowTailColor)
        g_glow.tailColorRGB = static_cast<std::uint32_t>(g_cfg.glowTailColor->value()) & 0xFFFFFFu;
    if (g_cfg.glowSigma)
        g_glow.sigma = safeFiniteClamp(static_cast<double>(g_cfg.glowSigma->value()), 8.0, 0.0, 32.0);
    if (g_cfg.glowOpacity)
        g_glow.opacity = safeFiniteClamp(static_cast<double>(g_cfg.glowOpacity->value()), 1.2, 0.0, 16.0);
    if (g_cfg.glowBurn)
        g_glow.burn = safeFiniteClamp(static_cast<double>(g_cfg.glowBurn->value()), 1.5, 0.0, 6.0);
    if (g_cfg.glowLength)
        g_glowLength = safeFiniteClamp(static_cast<double>(g_cfg.glowLength->value()), 220.0, 10.0, 1024.0);
    if (g_cfg.glowFadeTimeMs)
        g_glowFadeTime = std::chrono::milliseconds{std::clamp<int64_t>(g_cfg.glowFadeTimeMs->value(), 5, 500)};
    if (g_cfg.glowMinSpeed)
        g_glowMinSpeed = safeFiniteClamp(static_cast<double>(g_cfg.glowMinSpeed->value()), 200.0, 0.0, 20000.0);
    if (g_cfg.glowFullSpeed)
        g_glowFullSpeed = safeFiniteClamp(static_cast<double>(g_cfg.glowFullSpeed->value()), 1400.0, g_glowMinSpeed + 1.0, 40000.0);
    if (g_cfg.glowResolution)
        g_glow.resolution = safeFiniteClamp(static_cast<double>(g_cfg.glowResolution->value()), 0.5, 0.5, 1.0);
    if (g_cfg.speedDampingMs)
        g_speedDampingMs = safeFiniteClamp(static_cast<double>(g_cfg.speedDampingMs->value()), 18.0, 0.0, 120.0);
    if (g_cfg.debug)
        g_debug = g_cfg.debug->value();

    // Sanitize raw durations BEFORE computing historyRetention (PR #12).
    next.historyRetention = 3000ms;
    g_config = hcb::sanitizeBlurConfig(next);
    g_config.historyRetention = std::min(
        std::chrono::milliseconds{3000},
        std::max({g_config.exposure, g_config.fadeTime, g_glowFadeTime}) + 40ms);
    g_history.setConfig(g_config);

    syncCursorLocks();

    const bool isActive = g_enabled || g_glow.enabled;
    if (wasActive && !isActive) {
        damageLastBlurBoxes();
        g_history.clear();
        resetDampedSpeed();
        if (g_fadeTimer)
            g_fadeTimer->updateTimeout(std::nullopt);
    }
}

std::array<GLint, 4> readTextureSwizzle(GLuint textureID) {
    GLint previousBinding = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousBinding);
    glBindTexture(GL_TEXTURE_2D, textureID);

    std::array<GLint, 4> swizzle{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, &swizzle[0]);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, &swizzle[1]);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, &swizzle[2]);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, &swizzle[3]);

    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousBinding));
    return swizzle;
}

std::uint8_t applySwizzleComponent(const std::array<std::uint8_t, 4>& raw, GLint selector) {
    switch (selector) {
        case GL_RED:   return raw[0];
        case GL_GREEN: return raw[1];
        case GL_BLUE:  return raw[2];
        case GL_ALPHA: return raw[3];
        case GL_ZERO:  return 0;
        case GL_ONE:   return 255;
        default:       return 0;
    }
}

std::vector<std::uint8_t> readTextureRGBA(const SP<Render::ITexture>& texture) {
    auto& glBackend = Render::GL::g_pHyprOpenGL;
    if (!texture || !texture->m_texID || texture->m_type == Render::TEXTURE_EXTERNAL || !glBackend)
        return {};

    if (!std::isfinite(texture->m_size.x) || !std::isfinite(texture->m_size.y) ||
        texture->m_size.x < 0.5 || texture->m_size.y < 0.5 ||
        texture->m_size.x > 512 || texture->m_size.y > 512)
        return {};
    const int width = static_cast<int>(std::lround(texture->m_size.x));
    const int height = static_cast<int>(std::lround(texture->m_size.y));
    if (width <= 0 || height <= 0 || width > 512 || height > 512)
        return {};

    glBackend->makeEGLCurrent();
    const auto swizzle = readTextureSwizzle(texture->m_texID);
    ScopedFramebufferState framebufferState{*glBackend};
    PixelPackState packGuard;

    if (!g_readbackFBO)
        glGenFramebuffers(1, &g_readbackFBO);

    glBackend->bindFramebuffer(GL_FRAMEBUFFER, g_readbackFBO);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->m_texID, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        reportStageOnce("fbo-incomplete", "cursor readback FBO incomplete (status 0x" +
                        std::to_string(status) + ").", CHyprColor{1.0, 0.45, 0.1, 1.0});
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        return {};
    }

    while (glGetError() != GL_NO_ERROR) {
    }

    std::vector<std::uint8_t> bottomUp(static_cast<std::size_t>(width * height * 4));
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bottomUp.data());
    const GLenum readError = glGetError();
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);

    if (readError != GL_NO_ERROR) {
        reportStageOnce("readpixels-error", "glReadPixels failed (GL error 0x" +
                        std::to_string(readError) + ").", CHyprColor{1.0, 0.45, 0.1, 1.0});
        return {};
    }

    std::vector<std::uint8_t> topDown = std::move(bottomUp);

    const bool identitySwizzle = swizzle[0] == GL_RED && swizzle[1] == GL_GREEN &&
                                 swizzle[2] == GL_BLUE && swizzle[3] == GL_ALPHA;
    if (!identitySwizzle) {
        for (std::size_t i = 0; i < topDown.size(); i += 4) {
            const std::array<std::uint8_t, 4> raw{
                topDown[i + 0], topDown[i + 1], topDown[i + 2], topDown[i + 3]
            };
            topDown[i + 0] = applySwizzleComponent(raw, swizzle[0]);
            topDown[i + 1] = applySwizzleComponent(raw, swizzle[1]);
            topDown[i + 2] = applySwizzleComponent(raw, swizzle[2]);
            topDown[i + 3] = applySwizzleComponent(raw, swizzle[3]);
        }
    }
    return topDown;
}

const hcb::PreparedCursor* preparedCursorFor(const SP<Render::ITexture>& texture,
                                             int cursorWidth, int cursorHeight, hcb::TimePoint now) {
    if (!texture || cursorWidth <= 0 || cursorHeight <= 0)
        return nullptr;

    if (!std::isfinite(texture->m_size.x) || !std::isfinite(texture->m_size.y) ||
        texture->m_size.x < 0.5 || texture->m_size.y < 0.5 ||
        texture->m_size.x > 512 || texture->m_size.y > 512)
        return nullptr;
    const int width = static_cast<int>(std::lround(texture->m_size.x));
    const int height = static_cast<int>(std::lround(texture->m_size.y));
    const std::uint32_t drmFormat = texture->m_drmFormat;
    const int textureType = static_cast<int>(texture->m_type);
    const bool identityChanged = g_sourceCache.texture.get() != texture.get() ||
                                 g_sourceCache.textureID != texture->m_texID ||
                                 g_sourceCache.width != width ||
                                 g_sourceCache.height != height ||
                                 g_sourceCache.drmFormat != drmFormat ||
                                 g_sourceCache.textureType != textureType;
    const bool periodicRefresh = g_sourceCache.dirty || g_sourceCache.rgbaTopDown.empty() ||
                                 now - g_sourceCache.refreshed > 500ms;

    if (identityChanged || periodicRefresh) {
        auto pixels = readTextureRGBA(texture);
        if (pixels.empty() || pixels.size() < 4 || pixels.size() % 4 != 0) {
            g_sourceCache.clear();
            return nullptr;
        }

        const std::uint64_t newHash = hashBytesFNV1a(pixels.data(), pixels.size());
        const bool contentUnchanged = !identityChanged &&
                                      g_sourceCache.contentHash == newHash &&
                                      g_sourceCache.rgbaTopDown.size() == pixels.size();

        g_sourceCache.texture = texture;
        g_sourceCache.textureID = texture->m_texID;
        g_sourceCache.width = width;
        g_sourceCache.height = height;
        g_sourceCache.drmFormat = drmFormat;
        g_sourceCache.textureType = textureType;
        g_sourceCache.refreshed = now;
        g_sourceCache.dirty = false;

        if (!contentUnchanged) {
            std::uint8_t peakAlpha = 0;
            std::size_t alphaPixels = 0;
            for (std::size_t i = 3; i < pixels.size(); i += 4) {
                const auto alpha = pixels[i];
                peakAlpha = std::max(peakAlpha, alpha);
                if (alpha >= 16)
                    ++alphaPixels;
            }

            g_sourceCache.contentHash = newHash;
            g_sourceCache.peakAlpha = peakAlpha;
            g_sourceCache.alphaPixels = alphaPixels;
            g_sourceCache.valid = (peakAlpha >= 64 && alphaPixels >= 4);
            g_sourceCache.rgbaTopDown = std::move(pixels);
            g_sourceCache.prepared.clear();

            if (!g_sourceCache.valid) {
                reportStageOnce("source-alpha-invalid",
                                "cursor readback is not trustworthy (peak alpha " +
                                std::to_string(peakAlpha) + "/255); keeping original cursor only.",
                                CHyprColor{1.0, 0.25, 0.15, 1.0});
                return nullptr;
            }
        }
    }

    if (!g_sourceCache.valid)
        return nullptr;

    try {
        return &g_sourceCache.prepared.get(g_sourceCache.rgbaTopDown.data(), g_sourceCache.width,
                                           g_sourceCache.height, cursorWidth, cursorHeight);
    } catch (const std::exception& e) {
        reportStageOnce("prepare-cursor-failed", std::string("cursor preparation failed: ") + e.what(),
                        CHyprColor{1.0, 0.2, 0.2, 1.0});
        return nullptr;
    }
}

std::optional<std::pair<int, int>> cursorPixelSize(Pointer::CPointerManager* pointer, const PHLMONITOR& monitor) {
    if (!pointer || !monitor)
        return std::nullopt;
    const auto logical = pointer->cursorSizeLogical();
    const double width = logical.x * monitor->m_scale;
    const double height = logical.y * monitor->m_scale;
    if (!std::isfinite(width) || !std::isfinite(height) || width < 0.5 || height < 0.5 ||
        width > hcb::MAX_RASTER_DIMENSION || height > hcb::MAX_RASTER_DIMENSION)
        return std::nullopt;
    return std::pair{static_cast<int>(std::lround(width)), static_cast<int>(std::lround(height))};
}

CursorPath buildCursorPathWith(Pointer::CPointerManager* pointer, const PHLMONITOR& monitor,
                               int cursorWidth, int cursorHeight,
                               std::chrono::milliseconds windowMs, double maxLengthLogical,
                               double fadeExponent, int padding) {
    CursorPath result;
    if (!pointer || !monitor || g_history.empty() || cursorWidth <= 0 || cursorHeight <= 0 ||
        maxLengthLogical <= 0.5 || windowMs.count() <= 0)
        return result;

    const auto endTime = g_history.newestTime();
    const auto fromTime = endTime - windowMs;
    const auto history = g_history.pointsBetween(fromTime, endTime);
    if (history.size() < 2)
        return result;

    const double scale = monitor->m_scale;
    const Vector2D offset = (pointer->hotspot() + monitor->m_position) * scale;
    const double exposureSeconds = std::max(1e-4, std::chrono::duration<double>(windowMs).count());
    auto sampledPath = hcb::sampleExposurePath(history, scale, maxLengthLogical, exposureSeconds, fadeExponent);
    if (sampledPath.empty())
        return result;

    double includedWeight = 0.0;
    for (auto& point : sampledPath) {
        point.x -= offset.x;
        point.y -= offset.y;
        includedWeight += point.weight;
    }
    if (includedWeight <= 0.0)
        return result;

    double minX = std::numeric_limits<double>::max();
    double minY = std::numeric_limits<double>::max();
    double maxX = std::numeric_limits<double>::lowest();
    double maxY = std::numeric_limits<double>::lowest();
    for (const auto& point : sampledPath) {
        minX = std::min(minX, point.x);
        minY = std::min(minY, point.y);
        maxX = std::max(maxX, point.x + cursorWidth);
        maxY = std::max(maxY, point.y + cursorHeight);
    }

    const int left = static_cast<int>(std::floor(minX)) - padding;
    const int top = static_cast<int>(std::floor(minY)) - padding;
    const int right = static_cast<int>(std::ceil(maxX)) + padding;
    const int bottom = static_cast<int>(std::ceil(maxY)) + padding;
    const int width = right - left;
    const int height = bottom - top;
    if (width <= 0 || height <= 0 || width > hcb::MAX_RASTER_DIMENSION || height > hcb::MAX_RASTER_DIMENSION)
        return result;

    result.bounds = CBox{static_cast<double>(left), static_cast<double>(top),
                         static_cast<double>(width), static_cast<double>(height)};
    result.points.reserve(sampledPath.size());
    const double invWeight = 1.0 / includedWeight;
    for (auto point : sampledPath) {
        point.x -= left;
        point.y -= top;
        point.weight *= invWeight;
        result.points.push_back(point);
    }
    return result;
}

int blurPaddingPx() {
    return g_config.gaussianSigma > 0.01 ? static_cast<int>(std::ceil(g_config.gaussianSigma * 3.0)) + 2 : 2;
}

int glowPaddingPx() {
    if (g_glow.sigma <= 0.05)
        return 12;
    // Full-res reach of oct3 3-pass box blur + soft feather margin.
    const double s3 = std::min(g_glow.sigma * 1.15, 16.0);
    const double rFull = std::ceil(s3 * 3.0) * 4.0 + 16.0;
    return std::clamp(static_cast<int>(rFull), 16, 256);
}

CBox unionBoxes(const CBox& a, const CBox& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const double l = std::min(a.x, b.x);
    const double t = std::min(a.y, b.y);
    const double r = std::max(a.x + a.w, b.x + b.w);
    const double bot = std::max(a.y + a.h, b.y + b.h);
    return CBox{l, t, r - l, bot - t};
}

SP<Render::ITexture> uploadBitmapTexture(std::unordered_map<std::string, OutputTextureCache>& cacheMap,
                                         const std::string& monitorName, const hcb::BlurBitmap& bitmap,
                                         const SP<Render::ITexture>& sourceTexture) {
    if (!g_pHyprRenderer || g_pHyprRenderer->type() != Render::IHyprRenderer::RT_GL ||
        !Render::GL::g_pHyprOpenGL || bitmap.width <= 0 || bitmap.height <= 0 || bitmap.bgra.empty())
        return nullptr;

    auto& backend = Render::GL::g_pHyprOpenGL;
    backend->makeEGLCurrent();

    auto& cache = cacheMap[monitorName];
    auto* pixels = const_cast<unsigned char*>(bitmap.bgra.data());

    if (!cache.texture || !cache.texture->ok() || cache.width != bitmap.width || cache.height != bitmap.height) {
        cache.texture = g_pHyprRenderer->createTexture(bitmap.width, bitmap.height, pixels);
        if (!cache.texture || !cache.texture->ok()) {
            cache.texture.reset();
            cache.width = 0;
            cache.height = 0;
            return nullptr;
        }
        cache.texture->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        cache.texture->setTexParameter(GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        cache.texture->setTexParameter(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        cache.texture->setTexParameter(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        cache.width = bitmap.width;
        cache.height = bitmap.height;
    } else {
        while (glGetError() != GL_NO_ERROR) {
        }
        GLint previousBinding = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousBinding);
        PixelUnpackState unpackGuard;
        glBindTexture(GL_TEXTURE_2D, cache.texture->m_texID);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, bitmap.width, bitmap.height,
                        GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousBinding));
        const GLenum uploadError = glGetError();
        if (uploadError != GL_NO_ERROR) {
            reportStageOnce("texture-update-failed", "OpenGL failed to update the cached overlay texture (error 0x" +
                            std::to_string(uploadError) + ").", CHyprColor{1.0, 0.2, 0.2, 1.0});
            return nullptr;
        }
    }

    if (sourceTexture) {
        cache.texture->m_imageDescription = sourceTexture->m_imageDescription;
        cache.texture->m_transform = sourceTexture->m_transform;
    }
    return cache.texture;
}

void damageTrailOnMonitor(Pointer::CPointerManager* pointer, const PHLMONITOR& monitor) {
    if (!pointer || !monitor || !monitor->m_enabled || !monitor->m_output || monitor->isMirror())
        return;

    const auto previous = g_lastBlurBoxes.find(monitor->m_name);
    if (previous != g_lastBlurBoxes.end())
        addClippedMonitorDamage(monitor, previous->second);

    const auto size = cursorPixelSize(pointer, monitor);
    if (!size) {
        g_lastBlurBoxes.erase(monitor->m_name);
        return;
    }
    const int width = size->first;
    const int height = size->second;
    CBox bounds;
    if (g_enabled && g_config.maxLength > 0.5) {
        const auto blurPath = buildCursorPathWith(pointer, monitor, width, height,
                                                  g_config.exposure, g_config.maxLength,
                                                  g_config.oldSampleFade, blurPaddingPx());
        bounds = unionBoxes(bounds, blurPath.bounds);
    }
    if (g_glow.enabled && g_glowLength > 0.5) {
        const auto glowPath = buildCursorPathWith(pointer, monitor, width, height,
                                                  g_glowFadeTime, g_glowLength, 1.0, glowPaddingPx());
        bounds = unionBoxes(bounds, glowPath.bounds);
    }
    if (bounds.empty()) {
        g_lastBlurBoxes.erase(monitor->m_name);
        return;
    }

    addClippedMonitorDamage(monitor, bounds);
    g_lastBlurBoxes[monitor->m_name] = bounds;
}

void addDamageForTrail() {
    if (!g_pluginActive || (!g_enabled && !g_glow.enabled) || !Pointer::mgr() || !State::monitorState())
        return;
    auto* pointer = Pointer::mgr().get();
    if (!pointer)
        return;

    for (const auto& monitor : State::monitorState()->monitors())
        damageTrailOnMonitor(pointer, monitor);
}

void armFadeTimer() {
    if (!g_pEventLoopManager)
        return;

    if (!g_fadeTimer) {
        g_fadeTimer = makeShared<CEventLoopTimer>(
            std::nullopt,
            [](SP<CEventLoopTimer> timer, void*) {
                if (!g_pluginActive || (!g_enabled && !g_glow.enabled)) {
                    damageLastBlurBoxes();
                    resetDampedSpeed();
                    timer->updateTimeout(std::nullopt);
                    return;
                }

                const auto now = hcb::Clock::now();
                const auto tState = g_history.state(now);
                const double speed = updateDampedSpeed(tState.speed, now);
                const bool tBlur = g_enabled && dampedBlurIntensity(speed, now) > 0.001;
                const bool tGlow = g_glow.enabled && computeGlowSpeedFactor(speed, now) > 0.001;
                if (tBlur || tGlow) {
                    addDamageForTrail();
                    timer->updateTimeout(8ms);
                } else {
                    damageLastBlurBoxes();
                    pruneDisconnectedMonitors();
                    timer->updateTimeout(std::nullopt);
                    resetDampedSpeed();
                    g_history.clear();
                }
            },
            nullptr);
        g_pEventLoopManager->addTimer(g_fadeTimer);
    }

    g_fadeTimer->updateTimeout(8ms);
}

// Acknowledges Wayland surface frame callbacks when suppressing the native
// software-cursor pass so animated client cursors do not stall (PR #9).
void sendCursorSurfaceFeedback(Pointer::CPointerManager* pointer, Render::CRenderContext& ctx,
                               const PHLMONITOR& monitor, const Time::steady_tp& now) {
    auto box = pointer->getCursorBoxGlobal().copy().translate(-monitor->m_position);
    if (box.intersection(CBox{{}, monitor->m_size}).empty())
        return;

    const auto surface = pointer->currentCursorImage().surface.lock();
    if (surface && surface->resource() && !ctx.m_blockSurfaceFeedback)
        surface->resource()->frame(now);
}

struct PreparedEffectPasses {
    SP<Render::ITexture> sourceTex;
    SP<Render::ITexture> glowTex;
    CBox glowBox;
    SP<Render::ITexture> blurTex;
    CBox box;
    double dampedSpeed = 0.0;
    bool hasAny() const noexcept { return (glowTex && glowTex->ok()) || (blurTex && blurTex->ok()); }
};

void submitPassTexture(Render::CRenderContext& ctx, SP<Render::ITexture> tex, const CBox& box) {
    if (!tex || !tex->ok() || !g_pHyprRenderer)
        return;
    CTexPassElement::SRenderData data;
    data.tex = std::move(tex);
    auto renderBox = box.copy();
    renderBox.round();
    data.box = renderBox;
    data.a = 1.F;
    g_pHyprRenderer->addPassElement(ctx, makeUnique<CTexPassElement>(std::move(data)));
}

PreparedEffectPasses prepareMotionEffectPasses(Pointer::CPointerManager* pointer, const PHLMONITOR& monitor) {
    PreparedEffectPasses out;
    if (!pointer || !monitor || !g_pHyprRenderer || !g_pHyprRenderer->shouldRenderCursor())
        return out;

    const bool wantBlur = g_enabled && g_config.opacity > 0.001 && g_config.maxLength > 0.5;
    const bool wantGlow = g_glow.enabled && g_glow.opacity > 0.001 && g_glowLength > 0.5;
    if (!wantBlur && !wantGlow)
        return out;

    const auto now = hcb::Clock::now();
    const auto motion = g_history.state(now);
    const double speed = updateDampedSpeed(motion.speed, now);
    out.dampedSpeed = speed;
    const double blurIntensity = wantBlur ? dampedBlurIntensity(speed, now) : 0.0;
    const double glowSpeedFactor = wantGlow ? computeGlowSpeedFactor(speed, now) : 0.0;
    const bool drawBlur = wantBlur && blurIntensity > 0.001;
    const bool drawGlow = wantGlow && glowSpeedFactor > 0.001;
    if (!drawBlur && !drawGlow)
        return out;

    auto sourceTexture = pointer->getCurrentCursorTexture();
    if (!sourceTexture || !sourceTexture->ok()) {
        reportStageOnce("no-source-texture", "no usable source cursor texture was returned.",
                        CHyprColor{1.0, 0.45, 0.1, 1.0});
        return out;
    }

    const auto size = cursorPixelSize(pointer, monitor);
    if (!size)
        return out;
    const int cursorWidth = size->first;
    const int cursorHeight = size->second;

    CursorPath glowPath;
    if (drawGlow) {
        glowPath = buildCursorPathWith(pointer, monitor, cursorWidth, cursorHeight,
                                       g_glowFadeTime, g_glowLength, 1.0, glowPaddingPx());
    }
    CursorPath blurPath;
    if (drawBlur) {
        blurPath = buildCursorPathWith(pointer, monitor, cursorWidth, cursorHeight,
                                       g_config.exposure, g_config.maxLength,
                                       g_config.oldSampleFade, blurPaddingPx());
    }
    const bool hasGlowPath = drawGlow && !glowPath.points.empty() && !glowPath.bounds.empty();
    const bool hasBlurPath = drawBlur && !blurPath.points.empty() && !blurPath.bounds.empty();
    if (!hasGlowPath && !hasBlurPath)
        return out;

    const auto* prepared = preparedCursorFor(sourceTexture, cursorWidth, cursorHeight, now);
    if (!prepared)
        return out;

    out.sourceTex = sourceTexture;

    if (hasGlowPath) {
        if (!glowPath.points.empty() && !glowPath.bounds.empty()) {
            hcb::GlowOptions frameGlow = g_glow;
            frameGlow.enabled = true;
            frameGlow.speedFactor = glowSpeedFactor;
            // Scale ribbon thickness to the active cursor dimensions on this monitor.
            frameGlow.trailWidth = std::clamp(std::min(cursorWidth, cursorHeight) * 0.55, 6.0, 48.0);
            try {
                const auto gw = static_cast<int>(std::lround(glowPath.bounds.w));
                const auto gh = static_cast<int>(std::lround(glowPath.bounds.h));
                // Center the vector ribbon along the middle of the cursor silhouette.
                auto& ribbonPts = g_rasterWorkspace.ribbonPts;
                ribbonPts.clear();
                ribbonPts.reserve(glowPath.points.size());
                const double halfW = static_cast<double>(cursorWidth) * 0.5;
                const double halfH = static_cast<double>(cursorHeight) * 0.5;
                for (const auto& pt : glowPath.points)
                    ribbonPts.push_back({pt.x + halfW, pt.y + halfH, pt.weight});
                auto glowBmp = hcb::rasterizeGlowTrailHull(gw, gh, ribbonPts, *prepared, frameGlow, glowSpeedFactor, &g_rasterWorkspace);
                if (glowBmp.maxAlpha >= 4) {
                    out.glowBox = glowPath.bounds;
                    out.glowTex = uploadBitmapTexture(g_outputGlowTextures, monitor->m_name, glowBmp, sourceTexture);
                }
            } catch (const std::exception& e) {
                reportStageOnce("glow-rasterizer-failed", std::string("glow rasterizer failed: ") + e.what(),
                                CHyprColor{1.0, 0.2, 0.2, 1.0});
            }
        }
    }

    if (hasBlurPath) {
        if (!blurPath.points.empty() && !blurPath.bounds.empty()) {
            hcb::GlowOptions noGlow;
            noGlow.enabled = false;
            try {
                const auto bw = static_cast<int>(std::lround(blurPath.bounds.w));
                const auto bh = static_cast<int>(std::lround(blurPath.bounds.h));
                auto res = hcb::rasterizeMotionEffects(*prepared, bw, bh, blurPath.points,
                                                       true, g_config.opacity * blurIntensity,
                                                       g_config.gaussianSigma, noGlow, &g_rasterWorkspace);
                if (res.blur.maxAlpha >= 4) {
                    out.box = blurPath.bounds;
                    out.blurTex = uploadBitmapTexture(g_outputTextures, monitor->m_name, res.blur, sourceTexture);
                }
            } catch (const std::exception& e) {
                reportStageOnce("blur-rasterizer-failed", std::string("blur rasterizer failed: ") + e.what(),
                                CHyprColor{1.0, 0.2, 0.2, 1.0});
            }
        }
    }

    if (out.hasAny()) {
        const CBox rendered = unionBoxes(out.box, out.glowBox);
        auto& last = g_lastBlurBoxes[monitor->m_name];
        last = unionBoxes(last, rendered);
    }
    return out;
}

void handlePointerMotion() {
    if (!g_pluginActive || (!g_enabled && !g_glow.enabled) || !Pointer::mgr())
        return;

    if (g_debug && !g_inputHookNotified) {
        g_inputHookNotified = true;
        reportStageOnce("input-hook", "input motion hook reached.");
    }

    const auto now = hcb::Clock::now();
    // Native software cursor placement uses the untransformed position.
    // getMouseCoordsInternal() applies pointer transformers in Hyprland 0.57.2 (PR #24).
    const Vector2D pos = Pointer::mgr()->untransformedPosition();
    g_history.push(toHcb(pos), now);

    if (g_debug && !g_motionCapturedNotified && g_history.size() >= 2) {
        g_motionCapturedNotified = true;
        reportStageOnce("motion-captured", "pointer motion history captured.");
    }

    const auto mState = g_history.state(now);
    const double speed = updateDampedSpeed(mState.speed, now);
    const bool blurActive = g_enabled && dampedBlurIntensity(speed, now) > 0.001;
    const bool glowActive = g_glow.enabled && computeGlowSpeedFactor(speed, now) > 0.001;
    if (blurActive || glowActive) {
        addDamageForTrail();
        armFadeTimer();
    } else if (!g_lastBlurBoxes.empty()) {
        damageLastBlurBoxes();
    }
}

void hkOnMouseMoved(CInputManager* self, IPointer::SMotionEvent event) {
    const auto original = reinterpret_cast<OnMouseMovedFn>(g_inputHook->m_original);
    original(self, event);
    handlePointerMotion();
}

void hkOnMouseWarp(CInputManager* self, IPointer::SMotionAbsoluteEvent event) {
    const auto original = reinterpret_cast<OnMouseWarpFn>(g_absoluteInputHook->m_original);
    original(self, event);
    handlePointerMotion();
}

void hkRenderSoftwareCursorsFor(Pointer::CPointerManager* self, Render::CRenderContext& ctx, PHLMONITOR monitor,
                                const Time::steady_tp& now, CRegion& damage, std::optional<Vector2D> overridePos,
                                bool screencopy, bool forceRender) {
    const auto original = reinterpret_cast<RenderSoftwareCursorsFn>(g_renderHook->m_original);
    const bool canDraw = g_pluginActive && (g_enabled || g_glow.enabled) && !screencopy && !forceRender && !overridePos;

    if (!canDraw) {
        original(self, ctx, monitor, now, damage, std::move(overridePos), screencopy, forceRender);
        return;
    }

    auto passes = prepareMotionEffectPasses(self, monitor);
    const bool hasAny = passes.hasAny();

    // 1. Glow goes BELOW the cursor so the halo surrounds it cleanly.
    if (passes.glowTex && passes.glowTex->ok())
        submitPassTexture(ctx, std::move(passes.glowTex), passes.glowBox);

    // 2. Cursor head: in hide_cursor_on_motion mode with a valid pass and damped
    //    speed >= hide_speed, hide the cursor while keeping Wayland frame
    //    feedback alive so animated client cursors do not stall (PR #9).
    const bool hideCursor = g_hideCursorOnMotion && hasAny && passes.dampedSpeed >= g_hideSpeed;

    if (hideCursor) {
        if (g_debug && !g_renderHookNotified) {
            g_renderHookNotified = true;
            reportStageOnce("render-hook", "software-cursor render hook reached (hide-on-motion mode).");
        }
        sendCursorSurfaceFeedback(self, ctx, monitor, now);
    } else {
        if (g_debug && !g_renderHookNotified && hasAny) {
            g_renderHookNotified = true;
            reportStageOnce("render-hook", "software-cursor render hook reached (overlay mode).");
        }
        original(self, ctx, monitor, now, damage, std::move(overridePos), screencopy, forceRender);
    }

    // 3. Motion blur goes ABOVE the cursor.
    if (passes.blurTex && passes.blurTex->ok())
        submitPassTexture(ctx, std::move(passes.blurTex), passes.box);

    if (g_debug && !g_blurSubmittedNotified && hasAny) {
        g_blurSubmittedNotified = true;
        reportStageOnce("blur-submitted", "motion blur / glow pass submitted.",
                        CHyprColor{0.1, 0.75, 0.35, 1.0});
    }
}

CFunctionHook* createHook(HANDLE handle, const std::string& symbolName, const std::string& demangledNeedle, void* destination) {
    const auto matches = HyprlandAPI::findFunctionsByName(handle, symbolName);
    std::vector<SFunctionMatch> candidates;
    for (const auto& match : matches) {
        if (match.address && match.demangled.find(demangledNeedle) != std::string::npos)
            candidates.push_back(match);
    }

    if (candidates.size() != 1) {
        throw std::runtime_error("expected exactly one symbol containing '" + demangledNeedle + "', found " +
                                 std::to_string(candidates.size()));
    }

    auto* hook = HyprlandAPI::createFunctionHook(handle, candidates.front().address, destination);
    if (!hook)
        throw std::runtime_error("createFunctionHook failed for " + demangledNeedle);
    if (!hook->hook())
        throw std::runtime_error("hook() failed for " + demangledNeedle);
    return hook;
}

void cleanup() {
    damageLastBlurBoxes();
    g_pluginActive = false;
    g_configReloadListener = {};
    g_monitorAddedListener = {};
    g_monitorRemovedListener = {};

    if (g_fadeTimer) {
        g_fadeTimer->cancel();
        if (g_pEventLoopManager)
            g_pEventLoopManager->removeTimer(g_fadeTimer);
        g_fadeTimer.reset();
    }

    g_history.clear();
    resetDampedSpeed();
    g_rasterWorkspace.clear();

    if (g_renderHook)
        g_renderHook->unhook();
    if (g_absoluteInputHook)
        g_absoluteInputHook->unhook();
    if (g_inputHook)
        g_inputHook->unhook();
    g_renderHook = nullptr;
    g_absoluteInputHook = nullptr;
    g_inputHook = nullptr;

    g_cursorChangedListener = {};
    g_sourceCache.clear();
    g_cfg = {};
    g_inputHookNotified = false;
    g_motionCapturedNotified = false;
    g_renderHookNotified = false;
    g_blurSubmittedNotified = false;
    g_reportedStages.clear();

    if (Render::GL::g_pHyprOpenGL) {
        Render::GL::g_pHyprOpenGL->makeEGLCurrent();
        g_outputTextures.clear();
        g_outputGlowTextures.clear();
        if (g_readbackFBO) {
            glDeleteFramebuffers(1, &g_readbackFBO);
            g_readbackFBO = 0;
        }
    } else {
        g_outputTextures.clear();
        g_outputGlowTextures.clear();
        g_readbackFBO = 0;
    }

    unlockAllCursorMonitors();
}

} // namespace

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_pluginHandle = handle;
    const std::string compositorHash = __hyprland_api_get_hash();
    const std::string clientHash = __hyprland_api_get_client_hash();
    if (compositorHash != clientHash) {
        if (g_debug) {
            HyprlandAPI::addNotification(handle,
                                         "[hyprc-blur] Hyprland header mismatch; plugin refused to load.",
                                         CHyprColor{1.0, 0.2, 0.2, 1.0}, 7000);
        }
        throw std::runtime_error("hyprc-blur: Hyprland header hash mismatch");
    }

    try {
        if (!Pointer::mgr())
            throw std::runtime_error("Pointer::mgr() is unavailable");

        g_cursorChangedListener = Pointer::mgr()->m_events.cursorChanged.listen([] {
            g_sourceCache.dirty = true;
        });

        registerConfig(handle);
        syncConfigFromHyprland();

        if (Event::bus()) {
            g_configReloadListener = Event::bus()->m_events.config.reloaded.listen([] {
                syncConfigFromHyprland();
            });
            g_monitorAddedListener = Event::bus()->m_events.monitor.added.listen([](PHLMONITOR monitor) {
                lockCursorForMonitor(monitor);
            });
            g_monitorRemovedListener = Event::bus()->m_events.monitor.removed.listen([](PHLMONITOR monitor) {
                if (monitor)
                    unlockCursorForMonitor(monitor->m_name);
                pruneDisconnectedMonitors();
            });
        }

        g_history.clear();
        resetDampedSpeed();
        g_rasterWorkspace.clear();
        g_sourceCache.clear();
        g_outputTextures.clear();
        g_outputGlowTextures.clear();
        g_lastBlurBoxes.clear();
        g_inputHookNotified = false;
        g_motionCapturedNotified = false;
        g_renderHookNotified = false;
        g_blurSubmittedNotified = false;
        g_reportedStages.clear();

        g_inputHook = createHook(handle, "onMouseMoved", "CInputManager::onMouseMoved(",
                                 reinterpret_cast<void*>(&hkOnMouseMoved));
        g_absoluteInputHook = createHook(handle, "onMouseWarp", "CInputManager::onMouseWarp(",
                                         reinterpret_cast<void*>(&hkOnMouseWarp));
        g_renderHook = createHook(handle, "renderSoftwareCursorsFor", "Pointer::CPointerManager::renderSoftwareCursorsFor(",
                                  reinterpret_cast<void*>(&hkRenderSoftwareCursorsFor));
        g_pluginActive = true;
        syncCursorLocks();
    } catch (const std::exception& e) {
        cleanup();
        if (g_debug) {
            HyprlandAPI::addNotification(handle,
                                         std::string("[hyprc-blur] Initialization failed: ") + e.what(),
                                         CHyprColor{1.0, 0.2, 0.2, 1.0}, 9000);
        }
        throw;
    }

    if (g_debug) {
        HyprlandAPI::addNotification(handle,
                                     "[hyprc-blur] v0.14.2-vector-hull-clean loaded (merged PRs #9-#18 + 0.12.11-glow-seamless, V2 config plugin:cursor_blur:*).",
                                     CHyprColor{0.1, 0.75, 0.35, 1.0}, 5000);
    }
    return {PLUGIN_NAME, "Native hyprpm motion blur & additive glow plugin for the cursor", "GustavoSouzinas", PLUGIN_VERSION};
}

APICALL EXPORT void PLUGIN_EXIT() {
    cleanup();
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}
