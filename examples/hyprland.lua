-- Configuração do hypr-cursor-blur 0.7.1-exposure-fast
-- Valores padrão já compilados no plugin (pode alterar ao vivo com `hyprctl reload`).

local function is_plugin_loaded(name)
    for _, p in pairs(hl.get_loaded_plugins()) do
        if p.name == name then
            return true
        end
    end
    return false
end

if is_plugin_loaded("hypr-cursor-blur") then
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
            },
        },
    })
end
