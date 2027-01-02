# hyprc-blur

<p align="center">
  <img src="assets/demo.gif" width="800" alt="hyprc-blur in action">
</p>

(NEW)With glow trail!!

<p align="center">
  <img src="assets/demo_glow.gif" width="800" alt="hyprc-blur in action">
</p>

A motion blur plugin for [Hyprland](https://github.com/hyprwm/Hyprland) that gives your cursor a customizable blur and glow trail.

The blur trail uses temporal motion integration and optional Gaussian blur. Length, fade, opacity and speed response are configurable.
The glow trail uses a vector trail that take shape of your cursor, with glow, color brun etc.

## Installation

Install directly through `hyprpm`:

```bash
hyprpm add https://github.com/GustavoSouzinas/hyprc-blur
hyprpm enable hyprc-blur
hyprpm reload
```

To update:

```bash
hyprpm update
hyprpm reload
```

## Configuration

Configure the plugin in your `hyprland.lua` under `plugin.cursor_blur`.

See [`examples/hyprland.lua`](examples/hyprland.lua) for a configuration example. It applies settings only after the plugin has been loaded through `hyprpm` or another Hyprland plugin-loading method.

Changes can be applied with `hyprctl reload`.

| Option | Type | Default | Description |
|---|---|---:|---|
| `enabled` | bool | `true` | Enables or disables the effect. |
| `exposure` | int (ms) | `10` | Temporal integration window. |
| `fade_time` | int (ms) | `18` | Trail fade-out duration after movement stops. |
| `max_length` | float (px) | `180.0` | Maximum trail length in logical pixels. |
| `gaussian_sigma` | float (px) | `0.3` | Gaussian blur softness. |
| `opacity` | float | `3.5` | Overall trail intensity. |
| `min_speed` | float (px/s) | `800.0` | Minimum speed required to activate the effect. |
| `full_speed` | float (px/s) | `1400.0` | Speed at which the effect reaches maximum intensity. |
| `trail_fade` | float | `1.6` | Controls how quickly older trail samples fade. |
| `hide_cursor_on_motion` | bool | `true` | Hides the original cursor during sufficiently fast movement. |
| `hide_speed` | float (px/s) | `830.0` | Speed threshold for hiding the original cursor. |
| `glow_enabled` | bool | `true` | Enables or disables the additive vector glow trail. |
| `glow_color` | int (RGB) | `0xFFFF00` | Glow head color as `0xRRGGBB`. |
| `glow_tail_color` | int (RGB) | `0xFF00FF` | Glow tail color as `0xRRGGBB`. |
| `glow_burn` | float | `0.9` | Core brightness/burn intensity of the glow. |
| `glow_sigma` | float (px) | `0.9` | Glow halo blur softness. |
| `glow_opacity` | float | `1.0` | Overall glow intensity. |
| `glow_length` | float (px) | `290.0` | Maximum glow trail length in logical pixels. |
| `glow_fade_time` | int (ms) | `140` | Glow trail fade-out duration after movement stops. |
| `glow_min_speed` | float (px/s) | `300.0` | Minimum speed required to activate the glow. |
| `glow_full_speed` | float (px/s) | `1400.0` | Speed at which the glow reaches maximum intensity. |
| `damping` | float (ms) | `120.0` | Exponential smoothing window for cursor speed. |
| `glow_resolution` | float | `1.0` | Glow rasterization scale (`1.0` ≈ 6.05 ms/frame, `0.5` ≈ 1.58 ms/frame). |
| `debug` | bool | `false` | Enables diagnostic notifications. |

## Building

```bash
make clean
make test
make plugin
```

Plugin builds require matching Hyprland 0.57.2 development headers, `pkg-config` and a C++23 compiler. The standalone tests use C++20 and do not require Hyprland. Run `scripts/validate-local.sh` in a Hyprland environment for a local build check. It does not load the plugin.


## Name proposal

`hyprland-cursor-trail` makes the scope explicit and describes the visible
motion trail. `hyprcursor-blur` is a shorter alternative if blur is the
preferred emphasis. The current repository, hyprpm package, binary and
`plugin.cursor_blur` configuration names remain unchanged. A future rename
would need a migration plan for existing installations and configuration.
