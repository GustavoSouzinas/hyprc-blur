## 0.7.1-exposure-fast

- Set compiled-in defaults to the user's tuned exposure preset:
  `exposure = 10ms`, `fade_time = 18ms`, `max_length = 180.0`,
  `gaussian_sigma = 0.3`, `opacity = 3.5`, `min_speed = 800.0`,
  `full_speed = 1400.0`, `trail_fade = 1.6`, `hide_cursor_on_motion = true`,
  `hide_speed = 830.0`.
- Pre-compacted non-transparent cursor pixels (`PreparedCursor::activePixels`)
  to skip ~60-80% transparent cursor pixels during every splat.
- Replaced per-pixel `std::pow()` in `linearToSrgb()` output encoding with a
  4097-entry interpolated lookup table (`linearToSrgbFast()`).
- Made separable `gaussianBlur()` sparse (skips zero-alpha rows and pixels)
  while keeping identical boundary clamping and output.
- Tuned sub-pixel step spacing in `buildCursorPath()` from `0.5 px` (cap 256)
  to `0.75 px` (cap 192), preserving seamless bilinear overlap with fewer splats.

## 0.7.0-afterimage

- Fixed upside-down trail bug: removed redundant vertical flip in
  `readTextureRGBA()` (Hyprland cursor textures already have row 0 at GL y = 0).
- Added Windhawk-style `rasterizeAfterimage()` with premultiplied Porter-Duff
  OVER compositing of spaced cursor copies (oldest tail -> newest head) without
  normalizing away head opacity on long fast flicks.
- Added anti-warp jump cutoff in `buildCursorPath()` so sudden teleports never
  leave a streak across the screen.
- Added configurable V2 options `plugin:cursor_blur:hide_cursor_on_motion`
  (default `false`) and `plugin:cursor_blur:hide_speed` (default `900.0` px/s).
  Original cursor is only suppressed when enabled, moving >= `hide_speed`, and
  a valid afterimage texture was submitted; any failure falls back safely.

## 0.6.4-safe-init

- Null-guarded `State::monitorState()` in `damageLastBlurBoxes()`,
  `pruneDisconnectedMonitors()`, and `addDamageForTrail()` so cold-boot
  loading or `cleanup()` cannot dereference a null monitor state.
- Removed `pruneDisconnectedMonitors()` from `syncConfigFromHyprland()`
  so `PLUGIN_INIT` and config reloads never touch monitor/EGL caches
  before outputs are ready (`monitor.removed` and fade completion still prune).
- Null-guarded `Event::bus()` before registering listeners in `PLUGIN_INIT`.

## 0.6.3-eventbus

- Migrated `configReloaded` and `monitorRemoved` subscriptions from the deprecated
  `HyprlandAPI::registerCallbackDynamic` / removed `SCallbackInfo` API to Hyprland
  0.57.2's typed `Event::bus()` API (`CHyprSignalListener`, `<hyprland/src/event/EventBus.hpp>`).
- Updated `cleanup()` to disconnect both listeners via move-assignment (`= {}`).

# Changelog

## 0.6.2-prevalidation

- Removed the generic `readV2Value<T>()` helper in `src/plugin.cpp`; typed `SP<Config::Values::CBoolValue>`, `CIntValue`, and `CFloatValue` handles are now retained and read directly via `->value()`.
- Added `drmFormat` and `textureType` to `SourceCache`'s identity key alongside `texture`, `textureID`, `width`, `height`, and FNV-1a `contentHash` (hashed only on identity change or 500 ms periodic refresh, never every frame).
- Registered a dynamic `"monitorRemoved"` callback via `HyprlandAPI::registerCallbackDynamic` to prune disconnected monitor textures and damage boxes on event (in addition to `configReloaded` and fade completion).
- Expanded `tests/motion_history_test.cpp` to cover `fade_time > exposure`, `fade_time < exposure`, `fade_time == exposure`, `fade_time == 0` (both `setConfig` rejection and `sanitizeBlurConfig` clamping), motion resumed during fade, empty history, and non-monotonic timestamps.
- Added executable `scripts/validate-local.sh` to verify the Arch Linux / Hyprland environment, run unit tests, and build `build/hypr-cursor-blur.so` without auto-loading it.
- Refined `examples/hyprland.lua` to load the plugin only when absent and reapply `plugin.cursor_blur` on every reload.

## 0.6.1-overlay-v2config

- Migrated plugin configuration to `HyprlandAPI::addConfigValueV2` (`CBoolValue`, `CIntValue`, `CFloatValue`).
- Enforced permanent overlay mode (`original()` always called first, never suppressed).
- Added `MotionHistory::newestTime()` and anchored `buildCursorPath()` / `MotionHistory::trail()` so `fade_time > exposure` fades cleanly.
- Added FNV-1a content hashing in `SourceCache`.
- Added residue cleanup in `hkOnMouseMoved` when speed drops straight below `min_speed`.
