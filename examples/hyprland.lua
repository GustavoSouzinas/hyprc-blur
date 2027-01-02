-- Load hyprc-blur with hyprpm before applying these settings.

local function is_plugin_loaded(name)
    for _, p in pairs(hl.get_loaded_plugins()) do
        if p.name == name then
            return true
        end
    end
    return false
end

if is_plugin_loaded("hyprc-blur") then
    hl.config({
        plugin = {
            cursor_blur = {
                enabled = true,
                exposure = 10,
                fade_time = 18,
                max_length = 180.0,
                gaussian_sigma = 0.3,
                opacity = 3.5,
                min_speed = 800.0,
                full_speed = 1400.0,
                trail_fade = 1.6,
                hide_cursor_on_motion = true,
                hide_speed = 830,

                -- Independent additive vector glow trail.
                glow_enabled = true,
                glow_color = 0xFFFF00,
                glow_tail_color = 0xFF00FF,
                glow_burn = 0.9,
                glow_sigma = 0.9,
                glow_opacity = 1.0,
                glow_length = 290.0,
                glow_fade_time = 140,
                glow_min_speed = 300,
                glow_full_speed = 1400.0,
                damping = 120.0,
                -- CPU cost per frame (380x240 trail, g++ -O2, 24x24 cursor):
                --   1.0 = full resolution (~6.05 ms/frame, sharpest edges)
                --   0.5 = half resolution (~1.58 ms/frame, ~4x faster; recommended for 144-240 Hz)
                glow_resolution = 1.0,
                debug = false,
            },
        },
    })
end
