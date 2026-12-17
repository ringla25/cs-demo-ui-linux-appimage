# cs-demo-ui-linux-appimage

[cs-demo-ui](https://github.com/kauffinger/cs-demo-ui) by kauffinger for the native Linux version of CS2, as **one
file**. Download the AppImage, make it executable, open it: if CS2 is installed through Steam, nothing else is needed.
No install script, no build, no packages to add, no root.

It plays a CS2 demo with cs-demo-ui's panel, which shows how fast the player you watch is moving, whether they
were slow enough to shoot accurately, and how each shot was timed against their counter-strafe. When CS2 closes, it
scores their first shots.

![CS2 playing a demo, with the cs-demo-ui panel at the right edge of the screen](docs/images/how-to-use/demo-with-panel.jpg)

The panel, the window and the summary are the original's. What is different on Linux is listed in
[Differences from the original](#differences-from-the-original). On Windows, use the original:
[kauffinger/cs-demo-ui releases](https://github.com/kauffinger/cs-demo-ui/releases/latest).

## Why an AppImage

- **One file does everything:** the window, the panel's plugin and Vulkan layer, the demo reader and the terminal
  commands are all inside `cs-demo-ui-x86_64.AppImage`.
- **Runs on any distribution CS2 runs on:** it carries its own libraries and needs only what CS2 itself needs
  (glibc 2.31 or newer, the graphics driver).
- **Portable:** keep it in your home folder, on another drive or a USB stick. Move it and open it once: the menu
  entry, the `.dem` association and the commands follow it. `--uninstall`, then delete it, and nothing of the
  program is left.
- **Your CS2 setup is kept:** the launch options you set for CS2 in Steam (`gamescope`, `gamemoderun`, MangoHud,
  `-vulkan`, …) are used, as when Steam starts CS2.
- **Updates are a download:** replace the file.

**[Download the AppImage](https://github.com/ringla25/cs-demo-ui-linux-appimage/releases/latest/download/cs-demo-ui-x86_64.AppImage)**
· [All releases](https://github.com/ringla25/cs-demo-ui-linux-appimage/releases) ·
[Guide to the panel](docs/how-to-use.md#read-the-panel) (written for Windows; the panel is the same)

## What you need

- A 64-bit Linux PC with CS2 installed through Steam: the native Linux version, not run through Proton.
- Steam running and signed in. Tested with the Steam package of the distribution; a Flatpak or Snap Steam is found,
  but untested.
- A CS2 demo (`.dem`): from your match history (CS2 saves those in its `replays` folder), FACEIT, HLTV or anywhere
  else. Unpack it first if it came as `.zip`, `.rar`, `.gz` or similar.

Nothing else. cs-demo-ui never
asks for your Steam password, root, or to turn anything off; something that does isn't this tool.

## Install

1. Download
   [`cs-demo-ui-x86_64.AppImage`](https://github.com/ringla25/cs-demo-ui-linux-appimage/releases/latest/download/cs-demo-ui-x86_64.AppImage)
   and put it where it can stay, e.g. `~/Applications`.
2. Make it executable: in the file manager, Properties → Permissions → "Is executable"; or in a terminal:

   ```bash
   chmod +x ~/Applications/cs-demo-ui-x86_64.AppImage
   ```

3. Optional, once: add it to the app menu, make it the app for `.dem` files, and add the terminal commands
   `cs-demo-ui` and `hud-launcher` to `~/.local/bin`:

   ```bash
   ~/Applications/cs-demo-ui-x86_64.AppImage --install
   ```

That's all. Double-click the AppImage, or open **cs-demo-ui** from the app menu.

- **Update:** download the new AppImage over the old one. If you keep the new one somewhere else, open it once: the
  menu entry, the `.dem` association and the commands follow it.
- **Remove:** `cs-demo-ui-x86_64.AppImage --uninstall`, then delete the file. Your scores, settings and recordings
  stay (see [What it keeps](#what-it-keeps)).
- **If it doesn't start:** AppImages need FUSE (`fusermount`), which almost every desktop has. Without it, run it as
  `cs-demo-ui-x86_64.AppImage --appimage-extract-and-run`, or install `fuse3` (or `fuse` on older distributions).
- **Check the download:** `SHA256SUMS.txt` on the release page has its SHA-256 (`sha256sum -c SHA256SUMS.txt`), and
  `gh attestation verify cs-demo-ui-x86_64.AppImage -R ringla25/cs-demo-ui-linux-appimage` shows it was built by this
  repository's [release workflow](.github/workflows/release-linux.yml).

## Watch a demo

1. Start Steam.
2. Open **cs-demo-ui** and drop the `.dem` file on its window, or click **Open demo…** (it opens in CS2's `replays`
   folder at first, later in the folder of the last demo). Double-clicking a `.dem` file works too after `--install`.
3. CS2 starts and plays the demo with the panel. Watch with CS2's own demo controls (Shift+F2).
4. Close CS2. The window removes the panel from CS2 and shows the score of the player's first shots, with one thing to
   practise. **Watch again** replays the demo, **Watch another** goes back.

The camera follows you when you played in the demo; **Camera follows** at the bottom of the window picks another
player or none. While CS2 runs, closing the window only minimizes it: it is still needed to clean up when CS2 closes.

CS2 starts with the launch options you set for it in Steam (Properties → General), as Steam would start it:
`%command%` stands for the game, so wrappers such as `gamescope -- %command%` or `gamemoderun %command%` work, and
options without it go to CS2. The window and `hud-launcher` say which ones they used. `hud-launcher --no-steam-options`,
or `steam_options = off` in `~/.config/cs-demo-ui/hud-launcher.ini`, leaves them out.

**VAC is off while you watch.** CS2 loads the panel only in `-insecure` mode, so cs-demo-ui starts it that way. In
that mode you can't join VAC-secured servers: to play, close CS2 and start it from Steam as usual.

How to read the panel, move it, turn its parts on and off, and step through duels, kills and deaths:
[the guide](docs/how-to-use.md#read-the-panel).

## How it works

cs-demo-ui doesn't change CS2's files for good, and needs no root:

1. It finds CS2 through Steam's library list, and adds a folder, `game/csgo/cs_demo_ui`, and one line in
   `game/csgo/gameinfo.gi` that loads the panel's plugin from it.
2. It starts CS2 through the Steam Linux Runtime, as Steam does, with your Steam launch options, `-insecure` and the
   demo. The panel is drawn by a Vulkan layer that only this CS2 start enables (not a wrapper such as gamescope).
3. While CS2 runs, `hud-history` reads the whole demo, for the steps between duels and the graph after a jump.
4. When CS2 closes, it removes the line and the folder, moves any `startmovie` recordings to your Videos folder, and
   scores the demo.

If the PC crashes or CS2 is killed during a session, the next start removes what was left. So does **Remove the HUD
from CS2** in the window's ⋯ menu.

## Differences from the original

| | Original (Windows) | This port (Linux) |
|---|---|---|
| Download | A zip to extract | One AppImage, for any distribution |
| CS2 demos | Yes | Yes, with the same panel, window and summary |
| CS:GO demos | Yes, in CS:GO Legacy | No: CS:GO Legacy has no Linux version the panel can load into |
| Drawing the panel | Direct3D 11 | Vulkan, through CS Demo Manager's layer |
| Starting CS2 | `cs2.exe` | Steam Linux Runtime and `cs2.sh` |
| Steam | Steam for Windows | Steam for Linux (a Flatpak or Snap Steam: untested) |
| Window | Win32 | SDL3 and OpenGL, the same drawing code |
| Your data | `%LOCALAPPDATA%\cs-demo-ui` | `~/.local/state/cs-demo-ui` |
| Recordings | `Videos\cs-demo-ui` | `cs-demo-ui` in your Videos folder (the one your desktop names) |
| Steam launch options | Not used | Used, wrappers included (`--no-steam-options` leaves them out) |

The Windows-only parts of the original's guide (Smart App Control, `.exe` signatures, CS:GO) don't apply here.

## What it keeps

- `~/.local/state/cs-demo-ui`: `progress.csv` (one row per demo and player: the scores over time), recent demos, the
  camera choice, the last few `hud-history` files, and `game.log`, what CS2 printed the last time the window started
  it. **Open data folder** in the ⋯ menu opens it.
- `cs-demo-ui` in your Videos folder: `startmovie` recordings.
- In CS2's folder: `game/csgo/cfg/csdm_settings.json` (the panel's settings, which **Panel settings** opens) and the
  plugin's log, `game/bin/linuxsteamrt64/csdm.log`. Neither loads anything.
- `~/.config/cs-demo-ui/hud-launcher.ini`, if you make one: `game = <CS2 folder>` when Steam can't find CS2,
  `player = off` or a SteamID64 for the camera, `recordings = <folder>` for the recordings, `steam_options = off`
  to leave out your Steam launch options.

## From a terminal

After `--install`, `cs-demo-ui` opens the window (`cs-demo-ui match.dem` with a demo), and `hud-launcher` does
everything the window does, without it:

```bash
hud-launcher match.dem
hud-launcher match.dem --player 76561198000000000 -- -sw -width 1600 -height 900
hud-launcher --restore
hud-launcher --help
```

Without `--install`, the same with the AppImage: `cs-demo-ui-x86_64.AppImage --launcher match.dem`. Keep the terminal
open while CS2 runs: it cleans up when CS2 closes. Options after `--` go to CS2.

## If something goes wrong

| What you see | What to do |
|---|---|
| "Waiting for Steam to start" | Start Steam; the window carries on by itself. |
| "Waiting for CS2 to close" | Close CS2: cs-demo-ui has to start it itself. |
| "isn't a CS2 demo" | Unpack the file first, or it is a CS:GO demo (not supported on Linux). |
| CS Demo Manager's plugin is in CS2 | Close CS2 from CS Demo Manager, which removes its plugin, then try again. |
| "The plugin didn't start" or "the panel wasn't drawn" | The message names the log to read: `csdm.log` (the plugin), `csdm-vulkan.log` (the Vulkan layer) or `game.log` (what CS2 printed). Open an issue with it. |
| CS2 doesn't start, or starts oddly | Try `hud-launcher --no-steam-options match.dem`: one of your Steam launch options may not work outside Steam. |
| "another cs-demo-ui session is running" | One session at a time: close the CS2 the other one started. |
| "CS2 isn't installed in any Steam library" | Put `game = /path/to/Counter-Strike Global Offensive` in `~/.config/cs-demo-ui/hud-launcher.ini`. |
| The panel stays in CS2 after a crash | ⋯ → **Remove the HUD from CS2**, or `--launcher --restore`. |

Problems with the port: [issues](https://github.com/ringla25/cs-demo-ui-linux-appimage/issues). Problems that also happen on
Windows belong to the [original](https://github.com/kauffinger/cs-demo-ui/issues).

## Build it yourself

No Docker. Install the tools once:

```bash
sudo pacman -S --needed base-devel git go sdl3 vulkan-headers pkgconf                          # Arch, CachyOS, Manjaro
sudo dnf install gcc-c++ make git golang SDL3-devel vulkan-headers pkgconf-pkg-config          # Fedora
sudo apt install build-essential git golang libsdl3-dev libvulkan-dev pkg-config               # Debian 13, Ubuntu 25.04
sudo zypper install gcc-c++ make git go SDL3-devel vulkan-headers pkgconf-pkg-config           # openSUSE Tumbleweed
```

Then:

```bash
git clone https://github.com/ringla25/cs-demo-ui-linux-appimage.git
cd cs-demo-ui-linux-appimage
tools/build-linux.sh --install
```

It fetches the plugin's libraries the first time, builds everything into `out/linux/cs-demo-ui`, adds **cs-demo-ui**
to the app menu, and links `cs-demo-ui` and `hud-launcher` into `~/.local/bin`. `tools/build-linux.sh --uninstall`
removes that again. To update: `git pull`, then the same command. A build from source runs on the PC it was built on;
for other PCs, use the AppImage.

How the port works inside, and the checks: [docs/linux-port.md](docs/linux-port.md).

## License

MIT ([LICENSE](LICENSE)), with the third-party notices in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The panel,
its measurements and the window are cs-demo-ui's, by kauffinger and its contributors; the plugin and the Vulkan layer
build on [CS Demo Manager](https://github.com/akiver/cs-demo-manager)'s. This port only makes them run on Linux.
