# Linux port

cs-demo-ui for the native Linux version of CS2: the same window, HUD panel and summary as on Windows. CS:GO demos are
not ported.

## Build and install

Needs docker, make, g++ and SDL3.

```sh
tools/build-linux.sh --install
```

It builds into `out/linux/cs-demo-ui/`, adds cs-demo-ui to the app menu as the app for `.dem` files, and links
`~/.local/bin/cs-demo-ui` and `~/.local/bin/hud-launcher`. Open cs-demo-ui and drop a demo on it, or open a `.dem`
file. From a terminal, `hud-launcher <demo.dem>` does the same without the window (`hud-launcher --help`).
After a crash, the window's Clean up (or `hud-launcher --restore`, or the next start) removes the HUD.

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
  State lives in `$XDG_STATE_HOME/cs-demo-ui` (`~/.local/state/cs-demo-ui`), settings in
  `~/.config/cs-demo-ui/hud-launcher.ini`.
- **Runtime.** CS2 runs in Steam's sniper container (glibc 2.31), so the plugin and the layer build in the sniper SDK
  image (`make build-sniper`). A host build loads only if the host's glibc is as old.

## Checks

- `make -C tests`: the unit tests on Linux under ASan and UBSan (the Windows launcher's own tests stay out).
- `hud-launcher --events /etc/hostname` prints `refused` and exits: the window's whole path without CS2.
- `nm -u libserver.so` lists nothing beyond `libtier0.so` and the C++ runtime: a missing symbol fails at load, not
  at link.
- In game: the panel shows, and the plugin log (`game/bin/linuxsteamrt64/csdm.log`) and the layer log
  (`csdm-vulkan.log` next to it) have no errors.
