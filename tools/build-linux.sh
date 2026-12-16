#!/bin/sh
# Builds cs-demo-ui for Linux into out/linux/cs-demo-ui/: the plugin and the Vulkan layer inside the Steam Runtime
# sniper image (so they load in CS2's container), hud-history in a Go image, hud-launcher and the window.
# Needs docker, make, g++ and SDL3. Usage: tools/build-linux.sh [--install]
#   --install  also adds cs-demo-ui to the app menu, as the app for .dem files, and links ~/.local/bin/cs-demo-ui and
#              ~/.local/bin/hud-launcher.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/out/linux/cs-demo-ui"

echo "== plugin and Vulkan layer (Steam Runtime sniper)"
make -C "$root/plugin/cs2-server-plugin" build-sniper

echo "== hud-history"
mkdir -p "$root/out/linux"
docker run --rm -v "$root/tools/history:/src" -v "$root/out/linux:/out" -w /src \
	-e CGO_ENABLED=0 -e GOFLAGS=-trimpath golang:1.27 \
	sh -c "go build -ldflags='-s -w' -o /out/hud-history . && chown $(id -u):$(id -g) /out/hud-history"

echo "== hud-launcher and the window"
make -C "$root/launcher/linux" package

echo "Built $out"

if [ "${1:-}" = "--install" ]; then
	apps="$HOME/.local/share/applications"
	mkdir -p "$HOME/.local/bin" "$apps" "$HOME/.local/share/mime/packages"
	ln -sf "$out/cs-demo-ui" "$HOME/.local/bin/cs-demo-ui"
	ln -sf "$out/hud-launcher" "$HOME/.local/bin/hud-launcher"
	cat > "$HOME/.local/share/mime/packages/cs-demo-ui.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-cs2-demo">
    <comment>CS2 demo</comment>
    <glob pattern="*.dem"/>
  </mime-type>
</mime-info>
EOF
	cat > "$apps/cs-demo-ui.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=cs-demo-ui
Comment=Play a CS2 demo with the cs-demo-ui HUD
Exec="$out/cs-demo-ui" %f
Icon=applications-games
Terminal=false
Categories=Game;
MimeType=application/x-cs2-demo;
StartupWMClass=cs-demo-ui
EOF
	update-mime-database "$HOME/.local/share/mime" 2>/dev/null || true
	update-desktop-database "$apps" 2>/dev/null || true
	xdg-mime default cs-demo-ui.desktop application/x-cs2-demo 2>/dev/null || true
	echo "Installed: open cs-demo-ui from the app menu, or open a .dem file."
fi
