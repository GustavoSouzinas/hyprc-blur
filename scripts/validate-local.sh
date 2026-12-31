#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

echo "=== hypr-cursor-blur local validation ==="
echo "Project: $ROOT_DIR"

if ! command -v hyprctl >/dev/null 2>&1; then
    echo "ERROR: hyprctl not found in PATH." >&2
    exit 1
fi
hyprctl version | head -n 6

if ! command -v pkg-config >/dev/null 2>&1 || ! pkg-config --exists hyprland; then
    echo "ERROR: pkg-config package 'hyprland' not found." >&2
    exit 1
fi
echo "hyprland headers: $(pkg-config --modversion hyprland)"

if command -v c++ >/dev/null 2>&1; then
    echo "compiler: $(c++ --version | head -n 1)"
fi

echo
echo "--- Cleaning and running unit tests ---"
make clean
make test

echo
echo "--- Building plugin (not loaded automatically) ---"
make plugin

PLUGIN_PATH="$(realpath build/hypr-cursor-blur.so)"
echo
echo "SUCCESS: built $PLUGIN_PATH"
echo "The plugin was NOT loaded automatically."
echo
echo "To load manually:"
echo "  hyprctl plugin load \"$PLUGIN_PATH\""
echo "To reload config after editing ~/.config/hypr/hyprland.lua:"
echo "  hyprctl reload"
echo "To unload:"
echo "  hyprctl plugin unload \"$PLUGIN_PATH\""
