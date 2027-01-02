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
constexpr const char* PLUGIN_VERSION = "0.7.1-exposure-fast";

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
constexpr const char* DEBUG = "plugin:cursor_blur:debug";
} // namespace ConfigKeys

// Native Hyprland 0.55+/0.57.2 V2 plugin configuration objects.
// Note: the legacy Hyprlang addConfigValue() overload is deprecated and
// returns false when Hyprland uses hyprland.lua (non-CONFIG_LEGACY).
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
    SP<Config::Values::CBoolValue> debug;
};

hcb::BlurConfig g_config{
    .samples = 16,
    .exposure = 10ms,
    .fadeTime = 18ms,
    .historyRetention = 60ms,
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
bool g_debug = false;
V2ConfigValues g_cfg;

CFunctionHook* g_inputHook = nullptr;
CFunctionHook* g_absoluteInputHook = nullptr;
CFunctionHook* g_renderHook = nullptr;
CHyprSignalListener g_configReloadListener;
CHyprSignalListener g_monitorAddedListener;
CHyprSignalListener g_monitorRemovedListener;
SP<CEventLoopTimer> g_fadeTimer;
hcb::MotionHistory g_history{g_config};
hcb::RasterWorkspace g_rasterWorkspace;

// Each entry represents one lock acquired by this plugin.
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

    // A bounded cache avoids re-scaling for every alternating output.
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
CHyprSignalListener g_cursorChangedListener;
std::unordered_map<std::string, OutputTextureCache> g_outputTextures;

using OnMouseMovedFn = void (*)(CInputManager*, IPointer::SMotionEvent);
using OnMouseWarpFn = void (*)(CInputManager*, IPointer::SMotionAbsoluteEvent);
using RenderSoftwareCursorsFn = void (*)(Pointer::CPointerManager*, Render::CRenderContext&, PHLMONITOR,
                                          const Time::steady_tp&, CRegion&, std::optional<Vector2D>, bool, bool);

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

// The 0.57.2 OpenGL backend is owned by a CUniquePointer, whereas
// CFramebufferBindingGuard expects a CWeakPointer. Save and restore both
// framebuffer bindings through the backend's cached-state API.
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
        if (needEGL) {
            Render::GL::g_pHyprOpenGL->makeEGLCurrent();
            for (auto it = g_outputTextures.begin(); it != g_outputTextures.end();) {
                if (!active.contains(it->first))
                    it = g_outputTextures.erase(it);
                else
                    ++it;
            }
        }
    }
}

void lockCursorForMonitor(const PHLMONITOR& monitor) {
    if (!g_pluginActive || !g_enabled || !Pointer::mgr() || !monitor ||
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
    if (!g_pluginActive || !g_enabled) {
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
    HyprlandAPI::addConfigValueV2(handle, g_cfg.debug);
}

void syncConfigFromHyprland() {
    const bool wasEnabled = g_enabled;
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
    if (g_cfg.hideSpeed) {
        const double speed = static_cast<double>(g_cfg.hideSpeed->value());
        g_hideSpeed = std::isfinite(speed) ? std::clamp(speed, 0.0, 20000.0) : 830.0;
    }
    if (g_cfg.debug)
        g_debug = g_cfg.debug->value();

    // Sanitize raw durations before adding the retention margin.
    next.historyRetention = 3000ms;
    g_config = hcb::sanitizeBlurConfig(next);
    g_config.historyRetention = std::max(g_config.exposure, g_config.fadeTime) + 40ms;
    g_history.setConfig(g_config);

    syncCursorLocks();

    if (wasEnabled && !g_enabled) {
        damageLastBlurBoxes();
        g_history.clear();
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

    // Hyprland uploads cursor textures with row 0 at GL texel y = 0 (top row),
    // so glReadPixels already returns top-down rows. Flipping here inverted the trail.
    std::vector<std::uint8_t> topDown = std::move(bottomUp);

    // glReadPixels ignores GL_TEXTURE_SWIZZLE state; apply it on CPU so the
    // rasterizer sees the same RGBA order Hyprland samples on screen.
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
            // Invalidate PreparedCursor whenever texture identity OR content changes,
            // even when dimensions stay identical.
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

CursorPath buildCursorPath(Pointer::CPointerManager* pointer, const PHLMONITOR& monitor,
                           int cursorWidth, int cursorHeight) {
    CursorPath result;
    if (!pointer || !monitor || g_history.empty() || cursorWidth <= 0 || cursorHeight <= 0)
        return result;

    // Anchor the integration window to the newest recorded pointer event so
    // fade_time can decay the trail cleanly even when fade_time > exposure.
    const auto endTime = g_history.newestTime();
    const auto fromTime = endTime - g_config.exposure;
    const auto history = g_history.pointsBetween(fromTime, endTime);
    if (history.size() < 2)
        return result;

    const double scale = monitor->m_scale;
    const Vector2D offset = (pointer->hotspot() + monitor->m_position) * scale;
    auto reversePath = hcb::sampleExposurePath(history, scale, g_config.maxLength,
        std::chrono::duration<double>(g_config.exposure).count(), g_config.oldSampleFade);
    if (reversePath.empty())
        return result;

    double includedWeight = 0;
    for (auto& point : reversePath) {
        point.x -= offset.x;
        point.y -= offset.y;
        includedWeight += point.weight;
    }
    if (includedWeight <= 0)
        return result;

    double minX = std::numeric_limits<double>::max();
    double minY = std::numeric_limits<double>::max();
    double maxX = std::numeric_limits<double>::lowest();
    double maxY = std::numeric_limits<double>::lowest();
    for (const auto& point : reversePath) {
        minX = std::min(minX, point.x);
        minY = std::min(minY, point.y);
        maxX = std::max(maxX, point.x + cursorWidth);
        maxY = std::max(maxY, point.y + cursorHeight);
    }

    const int padding = g_config.gaussianSigma > 0.01
        ? static_cast<int>(std::ceil(g_config.gaussianSigma * 3.0)) + 2
        : 2;
    const int left = static_cast<int>(std::floor(minX)) - padding;
    const int top = static_cast<int>(std::floor(minY)) - padding;
    const int right = static_cast<int>(std::ceil(maxX)) + padding;
    const int bottom = static_cast<int>(std::ceil(maxY)) + padding;
    const int width = right - left;
    const int height = bottom - top;
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048)
        return result;

    result.bounds = CBox{static_cast<double>(left), static_cast<double>(top),
                         static_cast<double>(width), static_cast<double>(height)};
    result.points.reserve(reversePath.size());
    const double invWeight = 1.0 / includedWeight;
    for (auto point : reversePath) {
        point.x -= left;
        point.y -= top;
        point.weight *= invWeight;
        result.points.push_back(point);
    }
    return result;
}

SP<Render::ITexture> uploadBlurTexture(const std::string& monitorName, const hcb::BlurBitmap& bitmap,
                                       const SP<Render::ITexture>& sourceTexture) {
    if (!g_pHyprRenderer || g_pHyprRenderer->type() != Render::IHyprRenderer::RT_GL ||
        !Render::GL::g_pHyprOpenGL || bitmap.width <= 0 || bitmap.height <= 0 || bitmap.bgra.empty())
        return nullptr;

    auto& backend = Render::GL::g_pHyprOpenGL;
    backend->makeEGLCurrent();

    auto& cache = g_outputTextures[monitorName];
    auto* pixels = const_cast<unsigned char*>(bitmap.bgra.data());

    if (!cache.texture || !cache.texture->ok() || cache.width != bitmap.width || cache.height != bitmap.height) {
        // Same Hyprland overload validated by the 0.4.10/0.4.11 color probe:
        // expects BGRA bytes and sets the R/B texture swizzle internally.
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
            reportStageOnce("texture-update-failed", "OpenGL failed to update the cached blur texture (error 0x" +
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

    // Preserve validated old/new damage tracking.
    const auto previous = g_lastBlurBoxes.find(monitor->m_name);
    if (previous != g_lastBlurBoxes.end())
        addClippedMonitorDamage(monitor, previous->second);

    const Vector2D cursorSize = pointer->cursorSizeLogical();
    const int width = static_cast<int>(std::lround(cursorSize.x * monitor->m_scale));
    const int height = static_cast<int>(std::lround(cursorSize.y * monitor->m_scale));
    const auto path = buildCursorPath(pointer, monitor, width, height);
    if (path.bounds.empty()) {
        g_lastBlurBoxes.erase(monitor->m_name);
        return;
    }

    addClippedMonitorDamage(monitor, path.bounds);
    g_lastBlurBoxes[monitor->m_name] = path.bounds;
}

void addDamageForTrail() {
    if (!g_pluginActive || !g_enabled || !Pointer::mgr() || !State::monitorState())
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
                if (!g_pluginActive || !g_enabled) {
                    damageLastBlurBoxes();
                    timer->updateTimeout(std::nullopt);
                    return;
                }

                const auto now = hcb::Clock::now();
                if (g_history.state(now).intensity > 0.001) {
                    addDamageForTrail();
                    timer->updateTimeout(16ms);
                } else {
                    damageLastBlurBoxes();
                    pruneDisconnectedMonitors();
                    timer->updateTimeout(std::nullopt);
                    g_history.clear();
                }
            },
            nullptr);
        g_pEventLoopManager->addTimer(g_fadeTimer);
    }

    g_fadeTimer->updateTimeout(16ms);
}

// The native renderer also acknowledges cursor-surface frames. When replacing
// its pass, submit an opaque head at the actual cursor position so the pointer
// remains visible throughout the trail fade.
void submitReplacementCursor(Pointer::CPointerManager* pointer, Render::CRenderContext& ctx,
                             const PHLMONITOR& monitor, const SP<Render::ITexture>& texture,
                             const Time::steady_tp& now) {
    auto box = pointer->getCursorBoxGlobal().copy().translate(-monitor->m_position);
    if (box.intersection(CBox{{}, monitor->m_size}).empty())
        return;

    CTexPassElement::SRenderData data;
    data.tex = texture;
    data.box = box.scale(monitor->m_scale).round();
    g_pHyprRenderer->addPassElement(ctx, makeUnique<CTexPassElement>(std::move(data)));

    const auto surface = pointer->currentCursorImage().surface.lock();
    if (surface && surface->resource() && !ctx.m_blockSurfaceFeedback)
        surface->resource()->frame(now);
}

// Draws the afterimage motion-blur trail pass. Returns true only when a valid
// blur texture was actually submitted for this frame.
bool drawCursorBlurOverlay(Pointer::CPointerManager* pointer, Render::CRenderContext& ctx, const PHLMONITOR& monitor,
                           const Time::steady_tp* replacementFrameTime = nullptr) {
    if (!pointer || !monitor || !g_pHyprRenderer || !g_pHyprRenderer->shouldRenderCursor())
        return false;

    const auto now = hcb::Clock::now();
    const auto motion = g_history.state(now);
    if (motion.intensity <= 0.001 || g_config.opacity <= 0.001 || g_config.maxLength <= 0.5)
        return false;

    auto sourceTexture = pointer->getCurrentCursorTexture();
    if (!sourceTexture || !sourceTexture->ok()) {
        reportStageOnce("no-source-texture", "no usable source cursor texture was returned.",
                        CHyprColor{1.0, 0.45, 0.1, 1.0});
        return false;
    }

    const Vector2D cursorSize = pointer->cursorSizeLogical();
    const int cursorWidth = static_cast<int>(std::lround(cursorSize.x * monitor->m_scale));
    const int cursorHeight = static_cast<int>(std::lround(cursorSize.y * monitor->m_scale));
    if (cursorWidth <= 0 || cursorHeight <= 0)
        return false;

    const auto* prepared = preparedCursorFor(sourceTexture, cursorWidth, cursorHeight, now);
    if (!prepared)
        return false;

    const auto path = buildCursorPath(pointer, monitor, cursorWidth, cursorHeight);
    if (path.points.empty() || path.bounds.empty())
        return false;

    const int canvasWidth = static_cast<int>(std::lround(path.bounds.w));
    const int canvasHeight = static_cast<int>(std::lround(path.bounds.h));
    hcb::BlurBitmap bitmap;
    try {
        bitmap = hcb::rasterizeMotionBlur(*prepared, canvasWidth, canvasHeight, path.points,
                                          g_config.opacity * motion.intensity, g_config.gaussianSigma,
                                          &g_rasterWorkspace);
    } catch (const std::exception& e) {
        reportStageOnce("rasterizer-failed", std::string("afterimage rasterizer failed: ") + e.what(),
                        CHyprColor{1.0, 0.2, 0.2, 1.0});
        return false;
    }

    if (bitmap.maxAlpha < 4)
        return false;

    auto blurTexture = uploadBlurTexture(monitor->m_name, bitmap, sourceTexture);
    if (!blurTexture || !blurTexture->ok()) {
        reportStageOnce("texture-upload-failed", "could not upload the rasterized afterimage texture to OpenGL.",
                        CHyprColor{1.0, 0.2, 0.2, 1.0});
        return false;
    }

    CTexPassElement::SRenderData data;
    data.tex = std::move(blurTexture);
    auto renderBox = path.bounds.copy();
    renderBox.round();
    data.box = renderBox;
    data.a = 1.F;

    g_pHyprRenderer->addPassElement(ctx, makeUnique<CTexPassElement>(std::move(data)));
    if (g_debug && !g_blurSubmittedNotified) {
        g_blurSubmittedNotified = true;
        reportStageOnce("blur-submitted", "afterimage motion blur submitted.",
                        CHyprColor{0.1, 0.75, 0.35, 1.0});
    }
    if (replacementFrameTime)
        submitReplacementCursor(pointer, ctx, monitor, sourceTexture, *replacementFrameTime);
    return true;
}

void hkOnMouseMoved(CInputManager* self, IPointer::SMotionEvent event) {
    const auto original = reinterpret_cast<OnMouseMovedFn>(g_inputHook->m_original);
    original(self, event);

    if (!g_pluginActive || !g_enabled || !self)
        return;

    if (g_debug && !g_inputHookNotified) {
        g_inputHookNotified = true;
        reportStageOnce("input-hook", "input motion hook reached.");
    }

    const auto now = hcb::Clock::now();
    const Vector2D pos = self->getMouseCoordsInternal();
    g_history.push(toHcb(pos), now);

    if (g_debug && !g_motionCapturedNotified && g_history.size() >= 2) {
        g_motionCapturedNotified = true;
        reportStageOnce("motion-captured", "pointer motion history captured.");
    }

    if (g_history.state(now).intensity > 0.001) {
        addDamageForTrail();
        armFadeTimer();
    } else if (!g_lastBlurBoxes.empty()) {
        // Clear any leftover trail box if speed dropped below minSpeed directly.
        damageLastBlurBoxes();
    }
}

void hkOnMouseWarp(CInputManager* self, IPointer::SMotionAbsoluteEvent event) {
    const auto original = reinterpret_cast<OnMouseWarpFn>(g_absoluteInputHook->m_original);
    original(self, event);
    if (!g_pluginActive || !g_enabled || !Pointer::mgr())
        return;

    const auto now = hcb::Clock::now();
    g_history.push(toHcb(Pointer::mgr()->untransformedPosition()), now);
    if (g_debug && !g_inputHookNotified) {
        g_inputHookNotified = true;
        reportStageOnce("input-hook", "input motion hook reached.");
    }
    if (g_debug && !g_motionCapturedNotified && g_history.size() >= 2) {
        g_motionCapturedNotified = true;
        reportStageOnce("motion-captured", "pointer motion history captured.");
    }
    if (g_history.state(now).intensity > 0.001) {
        addDamageForTrail();
        armFadeTimer();
    } else if (!g_lastBlurBoxes.empty()) {
        damageLastBlurBoxes();
    }
}

// In hide-on-motion mode the replacement includes a full-opacity cursor head
// and sends surface feedback. Failed submissions use the native renderer.
void hkRenderSoftwareCursorsFor(Pointer::CPointerManager* self, Render::CRenderContext& ctx, PHLMONITOR monitor,
                                const Time::steady_tp& now, CRegion& damage, std::optional<Vector2D> overridePos,
                                bool screencopy, bool forceRender) {
    const auto original = reinterpret_cast<RenderSoftwareCursorsFn>(g_renderHook->m_original);
    const bool canDraw = g_pluginActive && g_enabled && !screencopy && !forceRender && !overridePos;

    if (canDraw && g_hideCursorOnMotion) {
        const auto motion = g_history.state(hcb::Clock::now());
        if (motion.speed >= g_hideSpeed && motion.intensity > 0.001) {
            if (g_debug && !g_renderHookNotified) {
                g_renderHookNotified = true;
                reportStageOnce("render-hook", "software-cursor render hook reached (hide-on-motion mode).");
            }
            if (drawCursorBlurOverlay(self, ctx, monitor, &now))
                return;
        }
    }

    original(self, ctx, monitor, now, damage, std::move(overridePos), screencopy, forceRender);

    if (canDraw) {
        if (g_debug && !g_renderHookNotified) {
            g_renderHookNotified = true;
            reportStageOnce("render-hook", "software-cursor render hook reached (overlay mode).");
        }
        drawCursorBlurOverlay(self, ctx, monitor);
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
    g_rasterWorkspace.clear();

    if (g_renderHook)
        g_renderHook->unhook();
    if (g_absoluteInputHook)
        g_absoluteInputHook->unhook();
    if (g_inputHook)
        g_inputHook->unhook();
    g_renderHook = nullptr;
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
        if (g_readbackFBO) {
            glDeleteFramebuffers(1, &g_readbackFBO);
            g_readbackFBO = 0;
        }
    } else {
        g_outputTextures.clear();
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
        g_rasterWorkspace.clear();
        g_sourceCache.clear();
        g_outputTextures.clear();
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
                                     "[hyprc-blur] v0.7.1 loaded (optimized exposure blur, V2 config plugin:cursor_blur:*).",
                                     CHyprColor{0.1, 0.75, 0.35, 1.0}, 5000);
    }
    return {PLUGIN_NAME, "Native hyprpm motion blur plugin for the cursor", "GustavoSouzinas", PLUGIN_VERSION};
}

APICALL EXPORT void PLUGIN_EXIT() {
    cleanup();
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}
