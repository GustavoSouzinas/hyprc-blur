# hypr-cursor-blur 0.6.1 — Overlay permanente + Config V2 (Hyprland 0.57.2)

Plugin nativo para **Hyprland 0.57.2** que renderiza um rastro real de motion blur (integração temporal + desfoque gaussiano em espaço linear) **sempre por cima** do cursor original.

## Compilar, testar e carregar

```bash
make clean
make test
make plugin
hyprctl plugin load "$(realpath build/hypr-cursor-blur.so)"
```

Para recarregar parâmetros após editar `~/.config/hypr/hyprland.lua`:

```bash
hyprctl reload
```

## Configuração em `hyprland.lua` (API V2)

Consulte `examples/hyprland.lua`. As chaves usam `HyprlandAPI::addConfigValueV2` (`CBoolValue`, `CIntValue`, `CFloatValue`) — compatível diretamente com `hyprland.lua`.

| Parâmetro (`plugin:cursor_blur:*`) | Tipo | Padrão | Efeito visual |
| --- | --- | --- | --- |
| `enabled` | bool | `true` | Ativa/desativa o rastro instantaneamente (limpa o rastro anterior ao desativar). |
| `exposure` | int (ms) | `60` | Janela temporal integrada no rastro. |
| `fade_time` | int (ms) | `120` | Duração do desaparecimento após o cursor parar (independente de `exposure`). |
| `max_length` | float (px) | `80.0` | Comprimento máximo do rastro em pixels lógicos. |
| `gaussian_sigma` | float (px) | `2.0` | Suavidade espacial das bordas do rastro. |
| `opacity` | float | `0.85` | Opacidade/ganho geral do rastro. |
| `min_speed` | float (px/s) | `120.0` | Velocidade mínima para iniciar o efeito. |
| `full_speed` | float (px/s) | `1600.0` | Velocidade na qual o efeito atinge intensidade máxima. |
| `trail_fade` | float | `1.6` | Expoente de decaimento da cauda (maior = ponta antiga some mais rápido). |

## Validação local recomendada no Arch Linux

Como os headers do Hyprland `0.57.2` e uma sessão gráfica real não estavam disponíveis no ambiente de build, valide localmente:

1. `make plugin` sem erros (verificando especialmente `readV2Value` com `BoolValue.hpp` / `IntValue.hpp` / `FloatValue.hpp`).
2. `hyprctl plugin load` e `hyprctl reload` após alterar `plugin.cursor_blur` em `hyprland.lua`.
3. Cursor original sempre visível e intacto com rastro por cima em movimentos lentos e rápidos.
4. Desaparecimento suave quando o cursor para (`fade_time > exposure`) e ausência de trabalho em repouso.
5. Desativação (`enabled = false`), reativação (`enabled = true`), múltiplos monitores e `hyprctl plugin unload`.
