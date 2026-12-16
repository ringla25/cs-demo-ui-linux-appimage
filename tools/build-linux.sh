#!/bin/sh
# Builds cs-demo-ui for Linux into out/linux/cs-demo-ui/ with this computer's own compiler: the plugin, the Vulkan
# layer, hud-history, hud-launcher and the window. The result runs on this computer; the AppImage on the releases page
# runs on any distribution.
#
#   tools/build-linux.sh              build
#   tools/build-linux.sh --install    build, add cs-demo-ui to the app menu as the app for .dem files, and link
#                                     ~/.local/bin/cs-demo-ui and ~/.local/bin/hud-launcher
#   tools/build-linux.sh --uninstall  remove what --install added
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/out/linux/cs-demo-ui"

if [ "${1:-}" = "--uninstall" ]; then
	rm -f "$HOME/.local/bin/cs-demo-ui" "$HOME/.local/bin/hud-launcher"
	exec "$root/tools/linux-desktop.sh" uninstall
fi

missing=""
for tool in git make g++ go pkg-config; do
	command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
done
if command -v pkg-config >/dev/null 2>&1 && ! pkg-config --exists sdl3; then
	missing="$missing SDL3"
fi
[ -e /usr/include/vulkan/vk_layer.h ] || missing="$missing vulkan-headers"
if [ -n "$missing" ]; then
	cat >&2 <<EOF
Missing:$missing. Install the build tools:
  Arch, CachyOS, Manjaro:  sudo pacman -S --needed base-devel git go sdl3 vulkan-headers pkgconf
  Fedora:                  sudo dnf install gcc-c++ make git golang SDL3-devel vulkan-headers pkgconf-pkg-config
  Debian 13, Ubuntu 25.04: sudo apt install build-essential git golang libsdl3-dev libvulkan-dev pkg-config
  openSUSE Tumbleweed:     sudo zypper install gcc-c++ make git go SDL3-devel vulkan-headers pkgconf-pkg-config
EOF
	exit 1
fi

# The plugin's libraries are git submodules, which a fresh clone doesn't have yet.
for dep in s2sdk imgui json easywsclient; do
	if [ ! -e "$root/plugin/cs2-server-plugin/deps/$dep/.git" ]; then
		echo "== fetching the plugin's libraries"
		git -C "$root" submodule update --init --depth 1 -- plugin/cs2-server-plugin/deps
		break
	fi
done

jobs=$(nproc 2>/dev/null || echo 4)

echo "== plugin and Vulkan layer"
make -C "$root/plugin/cs2-server-plugin" -j"$jobs" build

echo "== hud-history"
mkdir -p "$root/out/linux"
# GOTOOLCHAIN=auto: an older Go fetches the version tools/history/go.mod asks for.
(cd "$root/tools/history" && CGO_ENABLED=0 GOTOOLCHAIN=auto go build -trimpath -ldflags='-s -w' \
	-o "$root/out/linux/hud-history" .)

echo "== hud-launcher and the window"
make -C "$root/launcher/linux" package

echo "Built $out"

if [ "${1:-}" = "--install" ]; then
	mkdir -p "$HOME/.local/bin"
	ln -sf "$out/cs-demo-ui" "$HOME/.local/bin/cs-demo-ui"
	ln -sf "$out/hud-launcher" "$HOME/.local/bin/hud-launcher"
	"$root/tools/linux-desktop.sh" install "$out/cs-demo-ui" "$root/site/public/favicon.svg"
fi
