#!/bin/sh
# Builds out/cs-demo-ui-x86_64.AppImage: the window, hud-launcher, hud-history, the plugin and the Vulkan layer in one
# file. Runs in the Steam Runtime sniper SDK image (CS2's own runtime, glibc 2.31), so the AppImage runs on any
# distribution CS2 runs on; .github/workflows/release-linux.yml does that. By hand, from the repository's folder:
#
#   docker run --rm -v "$PWD:/w" -w /w registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest \
#     sh -c 'apt-get update && apt-get install -y libvulkan-dev && tools/appimage.sh 1.17.2-linux.1'
#
# Needs cmake, curl and go (or HUD_HISTORY: a hud-history already built). SDL3, appimagetool and the AppImage runtime
# are downloaded into out/appimage-deps, at the versions and hashes in tools/pins.txt.
set -eu

version=${1:?usage: tools/appimage.sh <version>}
root=$(cd "$(dirname "$0")/.." && pwd)
work="$root/out/appimage"
app="$work/AppDir"
jobs=$(nproc 2>/dev/null || echo 4)
# Nothing from the C++ runtime may come from the user's system: it can be older than the compiler's.
static="-static-libstdc++ -static-libgcc"

deps="$root/out/appimage-deps"

pin() {
	sed -n "s/^$1 *= *//p" "$root/tools/pins.txt"
}

# fetch <url> <file> <pin>: downloads <file> into $deps unless there, and checks it against <pin>_sha256 in pins.txt.
fetch() {
	if [ ! -f "$deps/$2" ]; then
		curl -fsSL --retry 3 -o "$deps/$2.part" "$1"
		mv "$deps/$2.part" "$deps/$2"
	fi
	echo "$(pin "$3_sha256")  $deps/$2" | sha256sum -c - >/dev/null || {
		echo "$2 doesn't match its hash in tools/pins.txt" >&2
		rm -f "$deps/$2"
		exit 1
	}
}

rm -rf "$work"
mkdir -p "$app/usr/bin" "$app/usr/share/doc/cs-demo-ui" "$deps"

sdl_version=$(pin sdl3)
fetch "https://github.com/libsdl-org/SDL/releases/download/release-$sdl_version/SDL3-$sdl_version.tar.gz" \
	"SDL3-$sdl_version.tar.gz" sdl3
fetch "https://github.com/AppImage/appimagetool/releases/download/$(pin appimagetool)/appimagetool-x86_64.AppImage" \
	appimagetool-x86_64.AppImage appimagetool
fetch "https://github.com/AppImage/type2-runtime/releases/download/$(pin appimage_runtime)/runtime-x86_64" \
	runtime-x86_64 appimage_runtime
chmod +x "$deps/appimagetool-x86_64.AppImage"

echo "== SDL3"
# Static, and loading X11, Wayland and D-Bus (the file dialog) only when the window opens, so the AppImage needs none
# of them installed. The window uses no sound, camera or controllers.
sdl="$deps/sdl3-$sdl_version"
if [ ! -f "$sdl/lib/pkgconfig/sdl3.pc" ]; then
	rm -rf "$deps/SDL3-$sdl_version" "$deps/sdl3-build"
	tar -xzf "$deps/SDL3-$sdl_version.tar.gz" -C "$deps"
	cmake -S "$deps/SDL3-$sdl_version" -B "$deps/sdl3-build" -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_INSTALL_PREFIX="$sdl" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
		-DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_DEPS_SHARED=ON -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
		-DSDL_AUDIO=OFF -DSDL_CAMERA=OFF -DSDL_JOYSTICK=OFF -DSDL_HAPTIC=OFF -DSDL_HIDAPI=OFF -DSDL_SENSOR=OFF \
		-DSDL_GPU=OFF -DSDL_VULKAN=OFF >/dev/null
	cmake --build "$deps/sdl3-build" -j"$jobs" >/dev/null
	cmake --install "$deps/sdl3-build" >/dev/null
fi

echo "== plugin and Vulkan layer"
make -C "$root/plugin/cs2-server-plugin" -j"$jobs" build OBJ_DIR=obj-sniper
cp "$root/static/cs2/libserver.so" "$root/static/cs2/libcsdm_vulkan_layer.so" "$app/usr/bin/"

echo "== hud-launcher and the window"
make -C "$root/launcher/linux" TARGET="$app/usr/bin/hud-launcher" VERSION="$version" LDFLAGS="$static"
PKG_CONFIG_PATH="$sdl/lib/pkgconfig" make -C "$root/launcher/window" TARGET="$app/usr/bin/cs-demo-ui" \
	VERSION="$version" LDFLAGS="$static" SDL_LIBS="$(PKG_CONFIG_PATH="$sdl/lib/pkgconfig" pkg-config --static --libs sdl3)"

echo "== hud-history"
if [ -n "${HUD_HISTORY:-}" ]; then
	cp "$HUD_HISTORY" "$app/usr/bin/hud-history"
else
	(cd "$root/tools/history" && CGO_ENABLED=0 go build -trimpath -ldflags='-s -w' -o "$app/usr/bin/hud-history" .)
fi

echo "== checks"
# CS2's runtime and the oldest distributions it supports have glibc 2.31.
for file in "$app"/usr/bin/*; do
	newest=$(objdump -T "$file" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1)
	if [ -n "$newest" ] && [ "$(printf '%s\nGLIBC_2.31\n' "$newest" | sort -V | tail -1)" != GLIBC_2.31 ]; then
		echo "$file needs $newest, newer than 2.31" >&2
		exit 1
	fi
done
# The window may need only what every desktop has.
extra=$(readelf -d "$app/usr/bin/cs-demo-ui" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p' |
	grep -vxE 'lib(c|m|dl|pthread|rt|GL)\.so\.[0-9]+|ld-linux-x86-64\.so\.2' || true)
if [ -n "$extra" ]; then
	echo "the window needs libraries a system may not have: $extra" >&2
	exit 1
fi

echo "== AppDir"
cp "$root/tools/linux-desktop.sh" "$app/usr/bin/"
cp "$root/LICENSE" "$root/THIRD-PARTY-NOTICES.md" "$app/usr/share/doc/cs-demo-ui/"
cp "$deps/SDL3-$sdl_version/LICENSE.txt" "$app/usr/share/doc/cs-demo-ui/SDL3-LICENSE.txt"
cp "$root/site/public/favicon.svg" "$app/cs-demo-ui.svg"
ln -s cs-demo-ui.svg "$app/.DirIcon"
cat > "$app/cs-demo-ui.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=cs-demo-ui
Comment=Play a CS2 demo with the cs-demo-ui HUD
Exec=cs-demo-ui %f
Icon=cs-demo-ui
Terminal=false
Categories=Game;
MimeType=application/x-cs2-demo;
StartupWMClass=cs-demo-ui
EOF
cat > "$app/AppRun" <<'EOF'
#!/bin/sh
# --install: add cs-demo-ui to the app menu as the app for .dem files, and the commands cs-demo-ui (the window) and
#            hud-launcher (the terminal version) to ~/.local/bin. --uninstall removes them.
# --launcher ARGS: run hud-launcher (--launcher --help).
# Anything else opens the window.
here=$(dirname "$(readlink -f "$0")")
bin="$HOME/.local/bin"
marker="# cs-demo-ui AppImage"

add() {
	"$here/usr/bin/linux-desktop.sh" install "$APPIMAGE" "$here/cs-demo-ui.svg" || return 1
	mkdir -p "$bin"
	ln -sfn "$APPIMAGE" "$bin/cs-demo-ui"
	printf '#!/bin/sh\n%s\nexec "%s" --launcher "$@"\n' "$marker" "$APPIMAGE" > "$bin/hud-launcher"
	chmod +x "$bin/hud-launcher"
	echo "Added the commands cs-demo-ui and hud-launcher to $bin."
	case ":$PATH:" in
	*":$bin:"*) ;;
	*) echo "$bin isn't in your PATH yet: log out and in, or add it to PATH, to type them in a terminal." ;;
	esac
}

# Only what an AppImage's --install made: a build from source links its own.
remove() {
	case "$(readlink "$bin/cs-demo-ui" 2>/dev/null)" in
	*.AppImage) rm -f "$bin/cs-demo-ui" ;;
	esac
	if grep -qxF "$marker" "$bin/hud-launcher" 2>/dev/null; then
		rm -f "$bin/hud-launcher"
	fi
	"$here/usr/bin/linux-desktop.sh" uninstall
}

case "${1:-}" in
--install)
	[ -n "${APPIMAGE:-}" ] || { echo "Run the .AppImage file itself with --install." >&2; exit 1; }
	add
	exit
	;;
--uninstall)
	remove
	exit
	;;
--launcher)
	shift
	exec "$here/usr/bin/hud-launcher" "$@"
	;;
esac
# Installed from an AppImage that moved or was replaced by a newer one: the menu and the commands follow this one.
desktop="${XDG_DATA_HOME:-$HOME/.local/share}/applications/cs-demo-ui.desktop"
if [ -n "${APPIMAGE:-}" ] && grep -q '^Exec=".*\.AppImage"' "$desktop" 2>/dev/null &&
	! grep -qF "Exec=\"$APPIMAGE\"" "$desktop"; then
	add >/dev/null
fi
exec "$here/usr/bin/cs-demo-ui" "$@"
EOF
chmod +x "$app/AppRun"

echo "== AppImage"
# No FUSE in a container: appimagetool, an AppImage itself, extracts itself and runs.
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 VERSION="$version" "$deps/appimagetool-x86_64.AppImage" --no-appstream \
	--runtime-file "$deps/runtime-x86_64" "$app" "$root/out/cs-demo-ui-x86_64.AppImage"
echo "Built $root/out/cs-demo-ui-x86_64.AppImage"
