#!/bin/sh
# Adds cs-demo-ui to the app menu and makes it the app for .dem files, for this user only. Used by
# tools/build-linux.sh --install and by the AppImage's --install.
#
#   linux-desktop.sh install <program> <icon.svg>   <program>: the absolute path the menu entry runs
#   linux-desktop.sh uninstall
set -eu

data="${XDG_DATA_HOME:-$HOME/.local/share}"
apps="$data/applications"
mime="$data/mime"
icon="$data/icons/hicolor/scalable/apps/cs-demo-ui.svg"

refresh() {
	update-mime-database "$mime" >/dev/null 2>&1 || true
	update-desktop-database "$apps" >/dev/null 2>&1 || true
}

case "${1:-}" in
install)
	program=$2
	mkdir -p "$apps" "$mime/packages" "$(dirname "$icon")"
	cp "$3" "$icon"
	cat > "$mime/packages/cs-demo-ui.xml" <<EOF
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
Exec="$program" %f
Icon=cs-demo-ui
Terminal=false
Categories=Game;
MimeType=application/x-cs2-demo;
StartupWMClass=cs-demo-ui
EOF
	refresh
	xdg-mime default cs-demo-ui.desktop application/x-cs2-demo 2>/dev/null || true
	echo "Added cs-demo-ui to the app menu; .dem files open with it."
	;;
uninstall)
	rm -f "$apps/cs-demo-ui.desktop" "$mime/packages/cs-demo-ui.xml" "$icon"
	refresh
	echo "Removed cs-demo-ui from the app menu. Settings, recordings and progress.csv stay."
	;;
*)
	echo "usage: $0 install <program> <icon.svg> | uninstall" >&2
	exit 2
	;;
esac
