# Architecture — v0.6.1 permanent overlay + Config V2

```text
CInputManager::onMouseMoved (hkOnMouseMoved)
        |
        +--> original(self, event) [EXACTLY ONCE, FIRST]
        +--> self->getMouseCoordsInternal()
        +--> MotionHistory: monotonic, bounded (512 pts)
        |      exposure, fade_time, max_length, min/full speed, trail_fade
        +--> if intensity > 0.001: damage old/new bounds + arm 16 ms fade timer
        +--> else if lastBlurBoxes not empty: damageLastBlurBoxes() (clear residue)
        |
        v
CPointerManager::renderSoftwareCursorsFor (hkRenderSoftwareCursorsFor)
        |
        +--> original(...) [EXACTLY ONCE, FIRST — NEVER suppressed]
        +--> if enabled && !screencopy && !forceRender && !overridePos:
               drawCursorBlurOverlay():
                 +--> SourceCache: identity + FNV-1a content hash invalidation
                 +--> PreparedCursor: cached linear-light premultiplied + scaled
                 +--> buildCursorPath(): anchored at newestTime(), trail_fade tapered
                 +--> rasterizeMotionBlur(): reusable RasterWorkspace + cached kernel
                 +--> uploadBlurTexture(): per-monitor GL texture reuse (glTexSubImage2D)
                 +--> addPassElement(CTexPassElement) in the same CRenderContext
```

## Native Hyprland 0.57.2 Config V2

Uses `HyprlandAPI::addConfigValueV2` with `Config::Values::CBoolValue`, `CIntValue`, and `CFloatValue` under `plugin:cursor_blur:*`, synced and clamped via `sanitizeBlurConfig()` on `PLUGIN_INIT` and `configReloaded`. The legacy `Hyprlang::CConfigValue` API is removed because it returns `false` on `hyprland.lua` configs.

## Lifecycle & multi-monitor

- `g_outputTextures` and `g_lastBlurBoxes` are keyed per `monitor->m_name`.
- Disconnected monitors are pruned on `configReloaded` and when the fade timer finishes.
- Disabling (`enabled = false`) immediately damages the last blur boxes, clears `MotionHistory`, and disarms the fade timer.
- `PLUGIN_EXIT` damages last blur boxes, unhooks both hooks, cancels the timer, clears caches, and deletes GL resources with EGL current.
