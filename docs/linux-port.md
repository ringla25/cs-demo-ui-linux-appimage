# Linux port

cs-demo-ui for the native Linux version of CS2: the same window, HUD panel and summary as on Windows. CS:GO demos are
not ported.

## Build and install

Users take the AppImage from the releases page ([README](../README.md#install)). From source, with the compiler, Go,
SDL3 and the Vulkan headers of the system (the README lists the packages), no Docker:

```sh
tools/build-linux.sh --install
```

It builds into `out/linux/cs-demo-ui/`, adds cs-demo-ui to the app menu as the app for `.dem` files
(`tools/linux-desktop.sh`), and links `~/.local/bin/cs-demo-ui` and `~/.local/bin/hud-launcher`. `--uninstall` removes
that.

The AppImage: `tools/appimage.sh <version>` in the Steam Runtime sniper SDK image (the command is in the script).
`release-linux.yml` runs it on a `linux-v*` tag, checks the result with `tests/linux/launcher_check.sh`, and publishes
it with `SHA256SUMS.txt` and a build attestation.

## How it works

- **Plugin.** The HUD (`hud_*.cpp`) builds into upstream's Linux `libserver.so` with `HUD_MINIMAL=1`, as `hud.props`
  does on Windows. The Windows-only pieces have Linux versions: `hud_fonts_linux.cpp` (fonts built in with
  `.incbin`), `hud_memory_probe_linux.cpp` (`process_vm_readv`), `shared/posix_files.cpp` (for `win_files.h`).
- **Drawing.** Linux CS2 renders with Vulkan, so the Vulkan layer draws the panels. The plugin registers
  `CsdmOverlaySetHud` with the layer, and the layer calls it back in its frame with its ImGui context: the HUD then
  runs the same `hud_overlay.cpp` and `hud_panel.cpp` as on Windows, with the plugin's own copy of the same ImGui
  (checked by version and struct sizes). Mouse input comes from upstream's SDL event filter (`overlay_linux.cpp`).
- **Window** (`launcher/window/main_linux.cpp`). `window_ui.cpp` from Windows, drawn with SDL3 and OpenGL. It runs
  `hud-launcher --events` and shows its tagged lines, as `cs-demo-ui.exe` does with `hud-launcher.exe`. A second
  cs-demo-ui hands its demo to the open window through an abstract Unix socket.
- **hud-launcher** (`launcher/linux/main.cpp`). Finds CS2 through Steam's `libraryfolders.vdf`, writes a journal, then
  installs `game/csgo/cs_demo_ui/` (plugin, layer and its manifest) and one line in `gameinfo.gi`. It starts CS2
  through `SteamLinuxRuntime_sniper/_v2-entry-point` with `-insecure`, with the variables that make the Vulkan loader
  enable the layer (as CS Demo Manager does), waits for CS2 to close, removes everything and prints the summary.
  The Steam launch options for CS2 (`localconfig.vdf`) wrap that command through `/bin/sh`, `%command%` as in Steam;
  the layer's enable variable is set inside them with `env`, so a Vulkan wrapper such as gamescope doesn't load it.
  The demo's folder goes in `STEAM_COMPAT_MOUNTS`. A `flock` on `session.lock` keeps sessions to one. After CS2
  closes it warns when the plugin's log never showed a frame, or the layer's log no `Overlay initialized`; from the
  window, CS2's output is in `game.log`.
  State lives in `$XDG_STATE_HOME/cs-demo-ui` (`~/.local/state/cs-demo-ui`), settings in
  `~/.config/cs-demo-ui/hud-launcher.ini`.
- **Runtime.** CS2 runs in Steam's sniper container. Its libraries are sniper's (glibc 2.31) unless the host has
  newer ones, which it then takes from the host: so a build with the host's compiler loads on that host, and the
  AppImage, built in the sniper SDK image, everywhere. `tools/appimage.sh` refuses a binary that needs a glibc newer
  than 2.31, links the C++ runtime statically, and builds SDL3 into the window so that it loads X11, Wayland and
  D-Bus only when it opens: the window needs nothing from the system beyond libc and libGL.
- **AppImage.** One file holds the window, hud-launcher, hud-history, the plugin and the layer. `AppRun` opens the
  window, or takes `--install`/`--uninstall` (the menu entry, the `.dem` association and the `cs-demo-ui` and `hud-launcher`
  commands in `~/.local/bin`) and `--launcher <options>`
  (hud-launcher). hud-launcher copies the plugin and the layer into CS2's folder, so CS2 never loads anything from
  the AppImage's mount.
- **Recordings.** `startmovie` writes into `cs_demo_ui/movie`, which the cleanup removes: hud-launcher first moves
  them to `recordings` in hud-launcher.ini or the XDG Videos folder's `cs-demo-ui`, as on Windows
  (`LinuxRecordingsFolder`), copying across drives.

## Checks

- `make -C tests`: the unit tests on Linux under ASan and UBSan (the Windows launcher's own tests stay out).
- `tests/linux/launcher_check.sh [folder or AppImage]`: hud-launcher from start to end without CS2, on a made-up
  Steam, CS2 and Steam Linux Runtime: the events the window gets, what CS2 would load, the cleanup, recordings,
  leftovers after a crash and refusals. A few seconds.
- `nm -u libserver.so` lists nothing beyond `libtier0.so` and the C++ runtime: a missing symbol fails at load, not
  at link.
- In game: the panel shows, and the plugin log (`game/bin/linuxsteamrt64/csdm.log`) and the layer log
  (`csdm-vulkan.log` next to it) have no errors.
