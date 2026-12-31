#!/usr/bin/env bash
set -u

section() { printf '\n===== %s =====\n' "$1"; }

section "Hyprland runtime"
if command -v hyprctl >/dev/null 2>&1; then
    hyprctl version 2>&1 | head -n 12
else
    echo "hyprctl not found in PATH"
fi

section "Installed Hyprland packages"
if command -v pacman >/dev/null 2>&1; then
    pacman -Q 2>/dev/null | grep -Ei '^(hyprland|hyprutils|hyprgraphics|aquamarine|hyprwayland-scanner|hyprpm)( |$)' || true
else
    echo "pacman not found"
fi

section "Hyprland pkg-config metadata"
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists hyprland; then
    printf 'version: '; pkg-config --modversion hyprland
    printf 'cflags:  '; pkg-config --cflags hyprland
    printf 'libs:    '; pkg-config --libs hyprland
else
    echo "pkg-config package 'hyprland' not found"
fi

section "Compiler"
if command -v c++ >/dev/null 2>&1; then
    c++ --version | head -n 1
else
    echo "c++ compiler not found"
fi

section "Architecture and graphics driver"
uname -m
if command -v lspci >/dev/null 2>&1; then
    lspci -k 2>/dev/null | grep -A3 -Ei 'VGA compatible controller|3D controller|Display controller' || true
fi
if command -v nvidia-smi >/dev/null 2>&1; then
    nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2>/dev/null || true
fi

section "Cursor configuration"
if command -v hyprctl >/dev/null 2>&1; then
    hyprctl getoption cursor:no_hardware_cursors 2>&1 | head -n 8 || true
    hyprctl getoption cursor:inactive_timeout 2>&1 | head -n 8 || true
fi

echo
echo "No environment variables, user files, or personal paths are collected by this script."
