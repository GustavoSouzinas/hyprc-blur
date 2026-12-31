# hyprc-blur - cursor but blurry (and cooler)

<p align="center">
  <img src="assets/demo.gif" width="800" alt="hyprc-blur in action">
</p>

A motion blur plugin for [Hyprland](https://github.com/hyprwm/Hyprland) that gives your cursor a customizable blur trail.

Built around temporal motion integration and Gaussian blur, with configurable trail length, fade, opacity and speed response(ooh shiny).

I vibecoded this slop for myself, but maybe you'll find it useful too.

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

Check out [`examples/hyprland.lua`](examples/hyprland.lua) for a configuration example.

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

## Building

```bash
make clean
make test
make plugin
```

Requires Hyprland 0.57.2 development headers and a C++23 compiler.
