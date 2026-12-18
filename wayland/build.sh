#!/bin/sh
# Builds fauxwm-shell.so, the Weston 13 shell plugin. Needs: g++, wayland-scanner, wayland-protocols and the
# development files of libweston-13, wayland, cairo (Debian/Ubuntu: libweston-13-dev libwayland-dev wayland-protocols libcairo2-dev).
set -e
cd "$(dirname "$0")"
PROT=$(pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null || echo /usr/share/wayland-protocols)
mkdir -p gen
S=wayland-scanner
$S server-header "$PROT/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml" gen/xdg-decoration-unstable-v1-server-protocol.h
$S private-code  "$PROT/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml" gen/xdg-decoration-unstable-v1-protocol.c
$S private-code  "$PROT/stable/xdg-shell/xdg-shell.xml" gen/xdg-shell-protocol.c
$S client-header "$PROT/stable/viewporter/viewporter.xml" gen/viewporter-client-protocol.h
$S private-code  "$PROT/stable/viewporter/viewporter.xml" gen/viewporter-protocol.c
[ -f fauxwm-shell.cpp ] && [ ! -f fw_a.inc ] || cat fw_a.inc fw_b.inc fw_c.inc fw_d.inc > fauxwm-shell.cpp
PKGS="weston libweston-13 wayland-server wayland-client wayland-cursor xcb cairo pixman-1"
for f in gen/*.c; do gcc -c -fPIC -O2 -o "${f%.c}.o" "$f"; done
g++ -shared -fPIC -std=c++17 -O2 -Wall -Wextra -Wno-narrowing -Wno-unused-parameter -Wno-missing-field-initializers -Wno-invalid-offsetof \
    -Igen $(pkg-config --cflags $PKGS) fauxwm-shell.cpp gen/*.o -o fauxwm-shell.so $(pkg-config --libs $PKGS) "$@"
echo "built fauxwm-shell.so"
