# Architecture

## Input and rendering

1. The `onMouseMoved` hook calls Hyprland's original input handler, then
   records the pointer position in a bounded, monotonic motion history.
2. The history estimates speed and fades intensity after movement stops.
   The plugin damages the old and new trail bounds and schedules a 16 ms
   fade timer while the effect is active.
3. The `renderSoftwareCursorsFor` hook renders the original cursor first in
   overlay mode. With `hide_cursor_on_motion` enabled and the speed above
   `hide_speed`, it attempts the replacement first and skips the original
   only if the trail was submitted. A failed submission falls back to the
   original. Screencopy, forced rendering and position overrides use the
   native path.
4. The plugin reads the cursor texture, prepares scaled linear-light
   premultiplied pixels and samples the exposure path. It rasterizes a
   continuous motion exposure with optional Gaussian filtering, uploads the
   result to a per-output texture and submits a render pass.

## Configuration and lifecycle

The plugin registers Hyprland V2 values under `plugin:cursor_blur:*` and
synchronizes them on initialization and configuration reload. Runtime
values are sanitized before use. The `debug` option controls diagnostic
notifications and defaults to false.

The plugin uses software cursors so the render hook can observe them.
Disabling the effect clears the previous trail and stops the fade timer.
Unloading disconnects listeners, removes hooks and the timer, clears caches
and releases the software cursor lock. Output
textures and damage bounds are tracked by monitor name and pruned when
monitors disconnect.

## Rendering constraints

The current implementation targets the Hyprland 0.57.2 plugin ABI and
OpenGL. Cursor textures must be readable as a 2D texture. Readback or upload
failures leave the native cursor available. The standalone tests cover
motion history and rasterization. Live checks are needed for cursor surfaces,
screen capture and multiple outputs.

## Mixed-scale cursor images

On Hyprland 0.57.2, the public cursor accessors (`getCurrentCursorTexture()`,
`cursorSizeLogical()`, and `hotspot()`) return only a representative cursor
image, whereas the native software-cursor renderer may select a different image
per output/scale.

A complete fix requires a per-output cursor accessor or another supported
compositor integration path. This note documents the limitation without
changing rendering behavior. When evaluating a future fix, test with distinct
cursor images at 1x and 2x scale.
