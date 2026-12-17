#!/bin/sh
# Runs hud-launcher from start to end without CS2: a made-up Steam, CS2 and Steam Linux Runtime in a temporary HOME.
# The fake CS2 checks what the real one would load (the gameinfo.gi line, the plugin, the Vulkan layer's manifest),
# writes the plugin's log line and a startmovie recording, and exits. The check then reads the window's events and
# that CS2's folder is back as it was.
#
#   tests/linux/launcher_check.sh [folder]   folder: where hud-launcher and the two libraries are
#                                            (default out/linux/cs-demo-ui)
#   tests/linux/launcher_check.sh out/cs-demo-ui-x86_64.AppImage   the same, on the AppImage's contents
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
source=$(realpath "${1:-$root/out/linux/cs-demo-ui}")
tmp=$(mktemp -d)
cleanup() {
	[ -n "${steam_pid:-}" ] && kill "$steam_pid" 2>/dev/null
	rm -rf "$tmp"
}
trap cleanup EXIT

if [ -f "$source" ]; then
	(cd "$tmp" && "$source" --appimage-extract >/dev/null)
	source="$tmp/squashfs-root/usr/bin"
fi
failed=0
fail() {
	echo "FAIL: $*"
	failed=1
}

# Only hud-launcher and the libraries: without hud-history the fake demo isn't parsed.
mkdir -p "$tmp/app"
cp "$source/hud-launcher" "$source/libserver.so" "$source/libcsdm_vulkan_layer.so" "$tmp/app/"

home="$tmp/home"
library="$tmp/library"
game="$library/steamapps/common/Counter-Strike Global Offensive"
csgo="$game/game/csgo"
mkdir -p "$home/.local/share/Steam/steamapps" "$home/.steam" "$csgo" "$game/game/bin/linuxsteamrt64" \
	"$library/steamapps/common/SteamLinuxRuntime_sniper"
cat > "$home/.local/share/Steam/steamapps/libraryfolders.vdf" <<EOF
"libraryfolders"
{
	"0"
	{
		"path"		"$library"
		"apps"
		{
			"730"		"1"
		}
	}
}
EOF
printf '"GameInfo"\n{\n\tFileSystem\n\t{\n\t\tSearchPaths\n\t\t{\n\t\t\tGame\tcsgo\n\t\t}\n\t}\n}\n' > "$csgo/gameinfo.gi"
cp "$csgo/gameinfo.gi" "$tmp/gameinfo.before"

# The runtime runs what follows "--", as the real one does.
cat > "$library/steamapps/common/SteamLinuxRuntime_sniper/_v2-entry-point" <<'EOF'
#!/bin/sh
while [ "$1" != "--" ]; do shift; done
shift
exec "$@"
EOF
cat > "$game/game/cs2.sh" <<'EOF'
#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd)
csgo="$here/csgo"
report="$here/../../../../../report"
{
	echo "args: $*"
	grep -q cs_demo_ui "$csgo/gameinfo.gi" && echo "gameinfo: line"
	[ -f "$csgo/cs_demo_ui/bin/linuxsteamrt64/libserver.so" ] && echo "plugin: there"
	manifest=${VK_ADD_IMPLICIT_LAYER_PATH%%:*}
	for file in "$manifest"/*.json; do
		layer=$(sed -n 's/.*"library_path": *"\([^"]*\)".*/\1/p' "$file")
		[ -f "$layer" ] && echo "layer: there"
	done
	echo "enable: ${ENABLE_CS_DEMO_UI_OVERLAY:-}"
	echo "follow: ${HUD_FOLLOW_PLAYER:-}"
	echo "wrapped: ${WRAPPED:-}"
} > "$report"
sleep 1
# The plugin deletes its log when it loads.
rm -f "$here/bin/linuxsteamrt64/csdm.log"
echo "First hooked frame" > "$here/bin/linuxsteamrt64/csdm.log"
echo "Overlay initialized, 1280x720, 3 images" >> "$here/bin/linuxsteamrt64/csdm-vulkan.log"
mkdir -p "$csgo/cs_demo_ui/movie"
echo recording > "$csgo/cs_demo_ui/movie/take.mp4"
sleep 2
EOF
chmod +x "$library/steamapps/common/SteamLinuxRuntime_sniper/_v2-entry-point" "$game/game/cs2.sh"

printf 'PBDEMS2\0' > "$tmp/match.dem"
head -c 4096 /dev/zero >> "$tmp/match.dem"
printf 'not a demo' > "$tmp/notes.dem"

# hud-launcher wants Steam running: a process named steam.
if ! pgrep -x steam >/dev/null; then
	cp "$(command -v sleep)" "$tmp/steam"
	"$tmp/steam" 60 &
	steam_pid=$!
fi
if pgrep -x cs2 >/dev/null; then
	echo "Close CS2 first: hud-launcher refuses to start while it runs." >&2
	exit 1
fi

run() {
	env -i PATH="$PATH" HOME="$home" XDG_STATE_HOME="$home/.local/state" XDG_CONFIG_HOME="$home/.config" \
		"$tmp/app/hud-launcher" "$@" </dev/null
}

echo "== a session"
run --events "$tmp/match.dem" > "$tmp/events" 2>&1 || fail "the session ended with $?"
kinds=$(cut -f1 "$tmp/events" | grep -vx step | tr '\n' ' ')
expected="installed history-off running hud closed recordings clean "
[ "$kinds" = "$expected" ] || fail "events: '$kinds', expected '$expected'"
grep -q '^args: -insecure -novid +playdemo .*/match.dem' "$tmp/report" || fail "CS2's options: $(head -1 "$tmp/report")"
grep -q '^gameinfo: line' "$tmp/report" || fail "CS2 didn't see the gameinfo.gi line"
grep -q '^plugin: there' "$tmp/report" || fail "CS2 didn't see the plugin"
grep -q '^layer: there' "$tmp/report" || fail "the Vulkan loader wouldn't find the layer"
grep -q '^enable: 1' "$tmp/report" || fail "the layer isn't enabled"
cmp -s "$csgo/gameinfo.gi" "$tmp/gameinfo.before" || fail "gameinfo.gi isn't as it was"
[ ! -e "$csgo/cs_demo_ui" ] || fail "cs_demo_ui is still in CS2's folder"
[ -f "$home/Videos/cs-demo-ui/take.mp4" ] || fail "the recording wasn't saved to Videos/cs-demo-ui"

echo "== leftovers after a crash, then --restore"
mkdir -p "$csgo/cs_demo_ui/movie"
echo again > "$csgo/cs_demo_ui/movie/take.mp4"
printf '\t\t\tGame\tcsgo/cs_demo_ui\n' >> "$csgo/gameinfo.gi"
run --events --restore > "$tmp/events" 2>&1 || fail "--restore ended with $?"
grep -q '^clean' "$tmp/events" || fail "--restore: $(cat "$tmp/events")"
[ ! -e "$csgo/cs_demo_ui" ] || fail "--restore left cs_demo_ui"
[ -f "$home/Videos/cs-demo-ui/take (2).mp4" ] || fail "--restore didn't keep the second recording apart"

echo "== the launch options set in Steam"
mkdir -p "$home/.local/share/Steam/userdata/1/config"
printf '"Registry"\n{\n"HKCU"\n{\n"Software"\n{\n"Valve"\n{\n"Steam"\n{\n"ActiveProcess"\n{\n"ActiveUser"\t"1"\n}\n}\n}\n}\n}\n}\n' \
	> "$home/.steam/registry.vdf"
printf '"UserLocalConfigStore"\n{\n"Software"\n{\n"Valve"\n{\n"Steam"\n{\n"apps"\n{\n"730"\n{\n"LaunchOptions"\t"WRAPPED=yes %%command%% -extra"\n}\n}\n}\n}\n}\n}\n' \
	> "$home/.local/share/Steam/userdata/1/config/localconfig.vdf"
run --events "$tmp/match.dem" > "$tmp/events" 2>&1 || fail "the session with launch options ended with $?"
grep -q '^args: -insecure -novid +playdemo .*/match.dem -extra$' "$tmp/report" || fail "with launch options: $(head -1 "$tmp/report")"
grep -q '^wrapped: yes' "$tmp/report" || fail "the launch options' wrapper didn't run"
grep -q '^enable: 1' "$tmp/report" || fail "the layer isn't enabled inside the wrapper"
grep -q '^warning' "$tmp/events" && fail "warnings: $(grep '^warning' "$tmp/events")"
run --events --no-steam-options "$tmp/match.dem" > "$tmp/events" 2>&1 || fail "--no-steam-options ended with $?"
grep -q '^wrapped: $' "$tmp/report" || fail "--no-steam-options still used them"

echo "== refusals"
run --events "$tmp/notes.dem" > "$tmp/events" 2>&1 && fail "a file that isn't a demo was played"
grep -q "^refused.*isn't a CS2 demo" "$tmp/events" || fail "not a demo: $(cat "$tmp/events")"
run --events --nonsense > "$tmp/events" 2>&1 && fail "an unknown option was taken"
grep -q '^refused' "$tmp/events" || fail "unknown option: $(cat "$tmp/events")"
[ "$(run --game-folder)" = "$game" ] || fail "--game-folder: $(run --game-folder)"

if [ "$failed" = 0 ]; then
	echo "All checks passed."
fi
exit "$failed"
