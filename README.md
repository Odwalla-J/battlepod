# battlepod

Software to run a Virtual World Entertainment pod centre again, from the 1990s
BattleTech cockpits to the 2000s Tesla II pods, on ordinary PCs.

It began as a bring-up harness for one board: the BattleTech cockpit's 68020,
which had no schematic and no emulator. It still is that, and the record of how
that board was worked out is all here. But it has grown into everything a
centre needs around it:

- **an emulator** that runs the original pods' own firmware, for BattleTech 3.0
  and Red Planet;
- **shims** that run VWE's later Windows pod games - Firestorm, and Red Planet 4
  - on a modern PC, with a Direct3D 11 renderer for an enhanced edition;
- **a launcher** for playing any of them on one PC, with pilot profiles,
  careers, a Mech Bay and the cockpit hardware;
- **firmware** for new cockpit hardware: MFD screens, the plasma sign, the
  throttle, stick and pedals;
- **TeslaTech**, the kiosk software for a real centre: four pods and an
  operator console that boot straight into the games.

No VWE or Microsoft code or data is in this repository. You supply your own
copies of the games; see [Provenance](#provenance).

## The games

| Game | Era | How it runs here | Multiplayer | Where |
|---|---|---|---|---|
| **BattleTech 3.0** | 1990s cockpit (VWE release 13.1.8) | the pod's own 68020 firmware on battlepod's emulator | pods over UDP through a hub, CPU pilots | `src/`, `tools/hub.py` |
| **Red Planet** | 1990s cockpit, the same ROM's other game | the same emulator | pods through the hub, CPU racers | `src/`, `tools/hub.py`, `tools/rpnav.py` |
| **Firestorm** | Tesla II pod (`MW4.exe` 5.07) | the game itself, under a DirectDraw shim | the game's own console and pods | `firestorm/` |
| **BattleTech: Ultimate** | Firestorm, enhanced | Firestorm with MechWarrior 4: Mercenaries arenas ported in from your own discs, a Direct3D 11 renderer and HD textures | as Firestorm | `firestorm/` (the porting tools are not in this repository) |
| **Red Planet 4** | Tesla pod, 2012 (`rpl4opt.exe` 4.11) | the game itself, with a `dinput8.dll` that stands in for the pod's controls board | the game's own network | `rp4/`, `firestorm/launcher/rp4.py` |

Martian Football, the cockpit ROM's third mode, is in the firmware but has no
content in the release ([docs/GAMES.md](docs/GAMES.md)).

## What it does

### The 1990s cockpit: BattleTech 3.0 and Red Planet

`battlepod.exe` runs the cockpit's own image set - its 68020 under Musashi, the
renderer, audio and Amiga boards stood in for - and starts a game the way the
operator console did. `cockpit.exe` is the same emulator with windows:

- **The main view, drawn from the pod's own display lists**: Mechs posed and
  walking in their paint, Red Planet's racers and tracks, terrain at the
  detail their distance picks, skies, day, dusk and night, searchlights,
  explosions, the drop bay and the race intro. Every model is decoded from the
  release's resource archive by running it, and checked against the bounding
  box it states for itself.
- **Sound** from the release's own samples (`src/sound.h`).
- **The panel**: the Remote I/O lamps, displays and bar graphs, and a strip
  under the view with the throttle, the weapons and their trigger groups, the
  message line and a radar.
- **The secondary display**, which on the pod was an Amiga: a radar window
  with SECTOR, MAP, DAMAGE (every hit location of your Mech and the armour it
  has left, read from the pod's own state) and CONTACTS pages, chosen by the
  pod's own buttons. The firmware's messages to the Amiga are taken off its
  ring as the Amiga took them.
- **Controls**: keyboard, gamepads and USB controllers as throttle, stick,
  pedals, triggers, torso and view.
- **A centre in one program**: `tools/hub.py` is the operator console and the
  network - several pods at once, on one PC or many, each a whole emulated
  cockpit - with CPU pilots (BattleTech) and CPU racers (Red Planet), the
  result of a match or a race over every cockpit's view, respawns, an
  adjustable damage level, and an operator's view from above.
- **Headless**: `--headless --record out.mp4` records the pod's own frames
  without a window; `--share-view` hands them to a spectator screen.

### Firestorm and BattleTech: Ultimate

`firestorm/` - [firestorm/README.md](firestorm/README.md) - runs `MW4.exe` on a
Windows PC without changing a game file: `ddraw.dll` stands in for the pod's
three graphics cards and `fsrun.exe` starts the game with it loaded.

- The main view, five MFDs and the radar, each windowed or on a screen of its
  own, at widescreen resolutions; a whole centre - operator console, pods -
  on one PC or several.
- **Direct3D 11** for Ultimate's main view: multisampling, shadows from the
  sun and from lights, bloom, ambient occlusion, HD textures, grass and water,
  an HD radar ([firestorm/docs/D3D11.md](firestorm/docs/D3D11.md)).
- **A new match console** that drives the game's own hidden console through
  its memory rather than its screen: pilots from the roster, maps and modes,
  bots in one click ([firestorm/docs/CONSOLE.md](firestorm/docs/CONSOLE.md)).
- The MFDs streamed to real MFD boards; the plasma sign; battle reports.

### The launcher

`firestorm/launcher` is one program for every game on one PC: start
Firestorm, Ultimate, BattleTech 3.0, Red Planet or Red Planet 4, set the
displays and the controls, run a test match, and see what is wrong before a
game starts. Around the games:

- **Pilots and careers**: profiles with a PIN, ranks, kill and death records,
  leaderboards, battle reports ([firestorm/docs/CAREERS.md](firestorm/docs/CAREERS.md)).
- **The Mech Bay**: each pilot's garage of five, painted 3D models of their
  Mechs and racers, and a phone page, served over the PC's own hotspot if
  wanted.
- **Cockpit hardware**: find, flash and number the MFD boards; drive the
  plasma sign; map any controller.

### Cockpit hardware

`firestorm/firmware/`:

| Board | What it is |
|---|---|
| `esp32-mfd` | an MFD on an Elecrow CrowPanel 7": the game's MFD picture streamed over USB, with its keys and lamps |
| `rp2040-plasma` | the pod's plasma sign, driven from an RP2040 |
| `rp2040-controls` | the throttle, stick and pedals as USB game controllers |

The protocols are in [docs/MFD_STREAMING_PROTOCOL.md](docs/MFD_STREAMING_PROTOCOL.md)
and [docs/MODULE_PROTOCOL.md](docs/MODULE_PROTOCOL.md).

### TeslaTech: a centre's kiosk

`teslatech/` - [teslatech/README.md](teslatech/README.md),
[docs/TESLATECH-DESIGN.md](docs/TESLATECH-DESIGN.md) - is what a real centre
runs instead of a desktop: four pod PCs and a console PC.

- The operator picks one of the five games, seats pilots from the roster,
  and launches; each pod shows where it is on its screens and its plasma
  sign, from idle to the final score.
- A spectator screen on the console's second monitor: the lineup, live
  standings, a map, and a pilot's own view.
- A pilots server: sign-in from a phone, a garage per game, stats and
  results, working offline and catching up later.
- Thermal-printer receipts, updates from a USB stick, volume, power, and each
  pod's health; Windows set up as a locked-down kiosk by
  `install/setup-kiosk.ps1`.

## Getting started

| To | Start with |
|---|---|
| learn how each game and the console are operated | [docs/PLAYING.md](docs/PLAYING.md) |
| play BattleTech 3.0 or Red Planet on one PC | `Setup.cmd` / `./setup.sh`, then the launcher - [docs/EMULATOR.md](docs/EMULATOR.md) |
| run Firestorm or Ultimate | [firestorm/README.md](firestorm/README.md) |
| run Red Planet 4 | the launcher's Red Planet 4 page; the shim is `make -C rp4` |
| set up a centre | [teslatech/README.md](teslatech/README.md) |
| study the cockpit | [docs/EMULATOR.md](docs/EMULATOR.md), then [docs/DEVICES.md](docs/DEVICES.md) |

Building needs MSYS2 on Windows: MINGW64 with SDL2 for the emulator (`make deps
&& make && make cockpit`), MINGW32 for the Firestorm shim (`make -C firestorm`).
The launcher and TeslaTech are Python 3; a packaged copy carries its own.

## The record

How each part was worked out is written down as it happened, wrong turns
included:

| Document | What it covers |
|---|---|
| [docs/PLAYING.md](docs/PLAYING.md) | how each game, the launcher, the Mech Bay and the console are operated, with screenshots |
| [docs/EMULATOR.md](docs/EMULATOR.md) | the emulator step by step: building, booting a cockpit, its monitor, the research tools, every flag |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | the programs, how they fit together, where they are going |
| [docs/DEVICES.md](docs/DEVICES.md) | the cockpit's hardware and firmware, measured: the memory map, the boards, the network protocol, the entity arena |
| [docs/RENDERING.md](docs/RENDERING.md) | the renderer, the models, the images, the secondary display |
| [docs/GAMES.md](docs/GAMES.md) | the game modes the ROM carries |
| [docs/COCKPIT_INTERFACE.md](docs/COCKPIT_INTERFACE.md), [docs/HARDWARE_MAPPING.md](docs/HARDWARE_MAPPING.md) | what a cockpit's controls and displays are, and what drives them |
| [docs/api.md](docs/api.md) | the emulator's network and Remote I/O ports |
| [docs/FALSE-TRAILS.md](docs/FALSE-TRAILS.md), [docs/UNRESOLVED.md](docs/UNRESOLVED.md) | what turned out to be wrong, and what is still assumed |
| [docs/SOURCES.md](docs/SOURCES.md) | every manual and patent checked, and what each does and does not say |
| [CHANGELOG.md](CHANGELOG.md), [ROADMAP.md](ROADMAP.md) | what changed, what is next |

## Screenshots

How each game and the console are operated, with many more of these, is in
[docs/PLAYING.md](docs/PLAYING.md).

| | |
|---|---|
| ![BattleTech 3.0](docs/screenshots/bt3-fight.jpg) | ![Red Planet](docs/screenshots/rp-race2.jpg) |
| **BattleTech 3.0** on the emulator: the pod's own view, and the strip of weapons, throttle and radar | **Red Planet** on the same emulator: racing a corridor, the racer's systems below |
| ![Firestorm](docs/screenshots/firestorm-view.jpg) | ![BattleTech: Ultimate](docs/screenshots/ultimate-view.jpg) |
| **Firestorm** under the shim | **BattleTech: Ultimate**: Mercenaries' arenas, drawn by Direct3D 11 |
| ![Red Planet 4](docs/screenshots/rp4-race.jpg) | ![The DAMAGE page](docs/screenshots/bt3-radar-damage.png) |
| **Red Planet 4** with the pod's MFDs, radar and plasma sign | BattleTech 3.0's secondary display: **DAMAGE** |
| ![The TeslaTech console](docs/screenshots/console-home.jpg) | ![Setting up a match](docs/screenshots/console-setup.jpg) |
| **The TeslaTech console**: the game, the pods, the next match | seating pilots for a match |
| ![The launcher](docs/screenshots/launcher-home.jpg) | ![The Mech Bay](docs/screenshots/mechbay.jpg) |
| **The launcher**: every game on one PC | **The Mech Bay**: a pilot's garage, painted |

## Prior art

[WarlockD/Battletech-VME-3.0-Decompile](https://github.com/WarlockD/Battletech-VME-3.0-Decompile)
(June 2024) is the only other public work on the cockpit hardware: a research
dossier of the release, board photographs and datasheets, which independently
reaches the same load map and names two parts this project had not
identified - the sound board's Analog Devices ADSP-21020 DSP and the SMC
COM90C66 ARCNET controller. Nothing is copied from it; part numbers are facts,
and are credited here.

## Provenance

The cockpit software this reads was published by the Battletech Pod
Preservation Project at <https://archive.org/details/vwe-release-13.1.8>.
Copyright in it, and in Firestorm and Red Planet 4, belongs to Virtual World
Entertainment LLC; BattleTech and MechWarrior are trademarks of The Topps
Company and Microsoft, licensed to VWE. This project is not affiliated with
any of them.

No VWE or Microsoft material is in this repository - no resources, extracted
assets or disassembly of theirs; the only images are screenshots of the games
being played, in `docs/screenshots/`. The tools ship; the data does not.
You supply your own copies, and what the tools make from them stays on your
PC.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md): evidence for every claim, no VWE material
in any form, and code that is yours or MIT-compatible.

## License

MIT - see [LICENSE](LICENSE). Applies to this project's own code only.
