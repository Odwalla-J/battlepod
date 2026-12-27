# TeslaTech

The pod centre's software: four pod PCs and a console PC that boot straight into
it. Design: [docs/TESLATECH-DESIGN.md](../docs/TESLATECH-DESIGN.md).

## Layout

| Path | What |
|---|---|
| `boot.py` | What Windows starts instead of the desktop: `boot.py pod` or `boot.py console`, restarted if it stops |
| `pod/` | The pod program: splash screens on every screen, the plasma sign, health, commands from the console |
| `console/` | The console: `main.py` (finds the pods, keeps the centre's state, relays commands, serves the kiosk on 127.0.0.1:8896) and `web/` (the kiosk: games, setup, match, results, pods and settings, laid out at 960x540 and scaled to the screen; `metal/` is its steel, drawn by `tools/plates.py`) |
| `server/` | The pilots server: the Mech Bay (sign-in, PIN, the Firestorm garage) plus a garage per game, stats, the console's roster and results (port 8770; phones at `/mechbay/`). The console starts it on its own PC while `[server] url` is local |
| `common/` | Shared by both: the games, the network protocol, settings, system checks |
| `tools/ttctl.py` | Drives pods from a command line (the console's side of the protocol, for testing) |
| `tools/rp4maps.py` | Draws Red Planet 4's track maps from the game's own radar data, into `rp4\art\maps` |
| `games/rp4cpu.py`, `games/rp4lines/` | Red Planet 4's CPU racers: hidden copies of the game on the console's PC (`rp4\cpu\1`..`7`, made when first needed, their files linked to the game's), driven along each track's racing line |
| `tools/rp4lines.py` | Works those racing lines out from the tracks' own walls and floors |
| `tools/vendor.py` | Puts Pillow into `vendor/` for the bundled Python 3.13 |
| `install/setup-kiosk.ps1` | Makes a PC boot into TeslaTech (dry run unless `-Apply`; `-Undo` reverses it) |
| `install/install.ps1` | The whole install of a pod or the console on Windows 10: files to `C:\TeslaTech`, DirectPlay, Defender, Windows quietened (`tidy-windows.ps1`), pod number, name, kiosk, fixed address. `check-pc.ps1` reports on a PC. `install/kit/` is the set-up kit's double-click files - see [docs/INSTALL-CENTRE.md](../docs/INSTALL-CENTRE.md) |
| `tools/make-installer.sh`, `deploy.sh`, `add-key.sh` | Build the set-up kit from the release; install a PC over SSH from the development PC |

Each PC's own settings and logs go in `data\` beside `teslatech\` (never touched
by an update): `data\pod.ini`, `data\pod-state.json`, `data\logs\`.

## Running a pod in development

```
python teslatech/tools/vendor.py                       # once
..\FirestormPlay\python\python.exe teslatech\boot.py --child pod --windowed
python -m teslatech.tools.ttctl list
python -m teslatech.tools.ttctl number 127.0.0.1 2
python -m teslatech.tools.ttctl select rp4
python -m teslatech.tools.ttctl setup 2 Odwalla "Black Speck" Blue Flames
python -m teslatech.tools.ttctl end 2 2 4 1520
```

`--windowed` shows the pod's screens as ordinary windows side by side: the main
screen, the five MFDs, the radar and the plasma sign. Set `TESLATECH_NO_POWER=1`
so a test can't restart or shut down the PC.

## Running the console in development

```
..\FirestormPlay\python\python.exe teslatech\boot.py --child console --windowed
```

`--windowed` opens the kiosk as an ordinary Edge app window (its own profile in
`data\edge`); without it Edge runs in kiosk mode, full screen, and is reopened if
it is closed. A page address picks a screen for testing: `#pods`, `#settings`.
Ctrl+Alt+Shift+F12 shows the service settings (restart the console, exit to
Windows).

The pictures that are not ours to ship are read from the installed copy, and the
page does without any that is missing: the maps from `game\profiles\console\maps`,
the skins and decals from `game\profiles\mechbay\livery`, and a title card per
game from `console-art\<game id>.jpg` beside `teslatech\` (1044x520; without it,
the game's name). Red Planet 4's track maps, `rp4\art\maps`, are drawn from the
installed game's radar data by `tools/rp4maps.py`.

## Pod settings (`data\pod.ini`)

| Section | Keys |
|---|---|
| `[pod]` | `number` (1-16, set from the console), `name` |
| `[screens]` | `monitorN = main / mfd / radar / aux / off` (default: monitor 1 main, 1280x480 the MFD card, 640x480 the radar) |
| `[mfd]` | `tiles` - which head and channel each MFD is (`L:R,L:G,L:B,R:R,R:G`) |
| `[radar]` | `rotate` = 0, 90 or 270 |
| `[plasma]` | `port` = auto / COMn / 0, `kind` = auto / bitmap / rects, `baud`, `preview` |
| `[controls]` | `rio` - the RIO board's COM port, checked by the health report |
| `[graphics]` | `ultimate` = fast (default) / shadows / shadows_ao / full / strong - Ultimate's renderer on this pod, written into its `shim.ini` as `[d3d11.ctcl2]` when the game starts. fast, shadows and shadows_ao draw the game's own world; full is the release's look (the shim's world, sun shadows from its meshes to 1.5 km, ambient occlusion, 2x MSAA and FXAA at the screen's size); strong is the release's own (twice the size, 4x MSAA) for a strong card. On the pods' R5 430 at 1920x1080, unpaced: fast 66-74 fps (BigCity), shadows (sun shadows at half size) 59-61, shadows_ao (and ambient occlusion, 6 samples) 57-60; full 32 (BigCity), 40 (Alpine), 27-36 (Coliseum, Factory, Jungle, Grassland); strong 8-10 |

| `[preload]` | `on` = 1 (default) / 0 - the games' files read into memory after start-up (below); the console's `console.ini` has it too |

## Starting fast after power-on

The centre's PCs have 16 GB and mechanical disks. After start-up the pod reads the games' folders once
(`common/preload.py`, 5.5 GB in about 4.5 minutes on a pod; the console its MW4 copies, 4.3 GB), so
Windows keeps them in memory; it runs at the lowest I/O priority and waits whenever a game is starting
or running - on a mechanical disk even that priority costs a game a seek at every turn. Both programs
also start PowerShell once at start-up (`mw4.warm`): the launcher's process list asks it, and its first
start after power-on was most of the first setup's delay.

When the operator picks Firestorm or Ultimate, each pod in service starts its MW4 behind its splash, and
the console starts the game's console (hidden) for those pods once their MW4 is up - before the setup
rather than at it. The setup finds them running and keeps them; with other pods seated the game's
console starts again, as before. The game's console draws nothing anyone sees, so it runs without
Direct3D 11 (`[d3d11.ctcl1] enable = 0`). Measured on the first console and pod, Ultimate's first match
after power-on: the setup to ready 36.6 s before, 11.2 s with the pick 40 s ahead of it.

## The pilots server

```
..\FirestormPlay\python\python.exe teslatech\boot.py --child server
```

Pilots live in the Mech Bay's roster beside the game (`game\profiles\profiles.json`), so the
launcher and the pods' shims keep working; TeslaTech adds `garages` (BattleTech 3.0, Red Planet,
Red Planet 4.0 - Firestorm and Ultimate share the Mech Bay's own) and `stats` to each pilot.
Phones: `http://<console>:8770/mechbay/` - the Mech Bay's pages, with a bar of the games.
The console reads the roster from `[server] url` (default `http://127.0.0.1:8770`), keeps a copy
(`data\roster-cache.json`) for when the server does not answer, and queues each match's results
in `data\upload\` until it does.

## Updates

```
python teslatech\tools\vendor.py                     # once: Pillow into vendor\
python teslatech\tools\make-update.py E:\ 0.2.0 --notes "what changed"
```

puts `TeslaTech-update-0.2.0.zip` on the stick (E:). Plugged into the console, it shows in
Settings, Updates; Install sends it to every older pod (they fetch it from the console on TCP
8897, check it, unpack it and restart into it), then the console restarts into it. Each PC
keeps the version it replaced as `teslatech.old-<version>` (the last two) beside
`teslatech\`; `data\` is never touched. `boot.py` does the swap, before starting the program.

## Volume and each pod's settings

The centre's volume (Settings) times each pod's own level (its card on the Pods screen) sets
each pod's Windows volume; a pod restarted or late is set again. Each pod's card has
Settings: its name, what each monitor shows, the radar's turn, the MFDs on the card, the
plasma sign's port and kind, the RIO board's port, Ultimate's graphics - saved on the pod, which restarts its
program to use them. For testing on a PC in use: `TESLATECH_NO_AUDIO=1` (the pod records the
volume without setting it) and `TESLATECH_NO_POWER=1` (no restarts or shut-downs).

## A full house on one PC

```
..\FirestormPlay\python\python.exe teslatech\tools\simpods.py start 4
..\FirestormPlay\python\python.exe teslatech\tools\simpods.py stop
```

starts four simulated pods beside a console on this PC: the real pod program, each on its own
loopback address (127.0.0.11 to .14) with its own data folder (`%TEMP%\teslatech-sim\podN`,
numbered and named already), drawing no screens and starting a stand-in for the game (no audio,
no power commands). Everything the console does with four pods can be tried - seating, setup,
launch, end, results, settings, volume, a pod dropping out, the console restarted mid-match -
except the games themselves, which never join.
