<p align="center">
  <img src="docs/screenshots/banner.jpg" alt="BattleTech 3.0, Red Planet, BattleTech: Ultimate, the Mech Bay, Red Planet 4 and the TeslaTech console" width="100%">
</p>

<h1 align="center">battlepod</h1>

<p align="center">
  <b>Bring a Virtual World Entertainment pod centre back to life on ordinary PCs.</b><br>
  The 1990s BattleTech cockpits and the 2000s Tesla II pods: five games, their cockpits, and the centre around them.
</p>

<p align="center">
  <img alt="Games: 5" src="https://img.shields.io/badge/games-5-ff8c1e">
  <img alt="Emulator: 68020" src="https://img.shields.io/badge/emulator-68020%20%2B%20Musashi-555">
  <img alt="Renderer: Direct3D 11" src="https://img.shields.io/badge/renderer-Direct3D%2011-555">
  <img alt="Platform: Windows" src="https://img.shields.io/badge/platform-Windows-0078d4">
  <img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-2ea44f">
</p>

<p align="center">
  <a href="#the-games">The games</a> ·
  <a href="#whats-inside">What's inside</a> ·
  <a href="#the-centre">The centre</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="docs/PLAYING.md">How to play</a> ·
  <a href="#the-record">The record</a>
</p>

---

battlepod began as a bring-up harness for one board: the BattleTech cockpit's
68020, which had **no schematic and no emulator**. It still is that, and the
record of how that board was worked out is all here. But it has grown into
everything a centre needs around it: an emulator for the original pods' own
firmware, shims that run VWE's later Windows pod games on a modern PC, a
launcher with pilots and careers, firmware for new cockpit hardware, and
**TeslaTech**, the kiosk software that runs a real centre of up to 16 pods (four to start) and an
operator console.

> **No VWE or Microsoft code or data is in this repository.** You supply your
> own copies of the games. See [Provenance](#provenance).

## The games

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/screenshots/bt3-fight.jpg" alt="BattleTech 3.0">
      <h3>BattleTech 3.0</h3>
      <sub>1990s cockpit · VWE release 13.1.8</sub><br><br>
      The original pod's own 68020 firmware on battlepod's emulator: its
      display lists drawn, its panel lit, its secondary display stood in for.
      Pods fight over UDP; CPU pilots fill the field.
    </td>
    <td width="50%" valign="top">
      <img src="docs/screenshots/rp-race2.jpg" alt="Red Planet">
      <h3>Red Planet</h3>
      <sub>1990s cockpit · the same ROM's other game</sub><br><br>
      Hover-racing on Mars on the same pod and the same emulator - the mine
      shaft intro, the canals, CHUTE, SLIP and BOOST - against CPU racers that
      drive a racing line round every track.
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/screenshots/firestorm-view.jpg" alt="Firestorm">
      <h3>Firestorm</h3>
      <sub>Tesla II pod · MW4.exe 5.07</sub><br><br>
      VWE's MechWarrior 4 for the pods, unchanged, under a DirectDraw shim
      that stands in for the pod's three graphics cards: the main view, five
      MFDs and the radar, a console and its pods on one PC or many.
    </td>
    <td width="50%" valign="top">
      <img src="docs/screenshots/ultimate-view.jpg" alt="BattleTech: Ultimate">
      <h3>BattleTech: Ultimate</h3>
      <sub>Firestorm, rebuilt</sub><br><br>
      MechWarrior 4: Mercenaries' arenas ported in from your own discs, and the
      main view drawn by Direct3D 11 - sun and light shadows, ambient
      occlusion, bloom, HD textures, grass and water.
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/screenshots/rp4-race.jpg" alt="Red Planet 4">
      <h3>Red Planet 4</h3>
      <sub>Tesla pod · rpl4opt.exe 4.11, 2012</sub><br><br>
      VWE's last Red Planet, run as itself, with a <code>dinput8.dll</code>
      that is the pod's controls board and the pod's five MFDs, radar and
      plasma sign in windows of their own - and with CPU racers, which the
      game never had.
    </td>
    <td width="50%" valign="top">
      <img src="docs/screenshots/console-home.jpg" alt="Choosing a game on the console">
      <h3>One centre, five games</h3>
      <sub>TeslaTech</sub><br><br>
      Every game runs on the same four pods and the same console. The operator
      picks one, seats the pilots, and launches - the pods do the rest.
      <a href="#the-centre">More below.</a>
    </td>
  </tr>
</table>

## What's inside

```mermaid
flowchart LR
  subgraph Pod["A pod PC"]
    EMU["battlepod emulator<br/>BattleTech 3.0 · Red Planet"]
    SHIM["Firestorm shim<br/>Firestorm · Ultimate"]
    RP4["dinput8 shim<br/>Red Planet 4"]
    HW["MFD boards · plasma sign<br/>throttle · stick · pedals"]
  end
  subgraph Console["The console PC"]
    TT["TeslaTech console<br/>kiosk · spectator screen"]
    HUB["hub.py<br/>network · CPU pilots"]
    SRV["pilots server<br/>Mech Bay · stats"]
  end
  PHONE["Phones"] --> SRV
  TT --> HUB --> EMU
  TT --> SHIM
  TT --> RP4
  EMU --> HW
  SHIM --> HW
  RP4 --> HW
  TT --> SRV
```

### 🕹️ The cockpit emulator

<img src="docs/screenshots/bt3-radar-damage.png" alt="The DAMAGE page" width="260" align="right">

`battlepod.exe` runs the 1990s cockpit's own image set - its 68020 under
Musashi, the renderer, audio and Amiga boards stood in for - and starts a game
the way the operator console did. `cockpit.exe` is the same emulator with
windows.

- **The main view from the pod's own display lists** - 'Mechs walking in their
  paint, racers and tracks, skies from day to night, searchlights,
  explosions. Every model is decoded by running it, and checked against the
  bounding box it states for itself.
- **The crosshair answered**: the renderer's pick queries - what lies under
  the crosshair, and where on it - answered as the pod's TI board did, so a
  pilot has a target: lasers land on the location aimed at and missiles home.
  A building or the land between hides a 'Mech from it, as the board's
  picture did: no target through a wall.
- **Watching when down**: a pilot whose 'Mech is destroyed sees the battle
  through another pilot's eyes until they drop in again - that pod's view,
  passed on by the hub.
- **Sound** from the release's own samples.
- **The panel**: lamps, displays and bar graphs, and a strip of throttle,
  weapons and trigger groups, the message line and a radar.
- **The secondary display**: SECTOR, MAP, **DAMAGE** (every hit location of
  your 'Mech, read from the pod's own state) and CONTACTS, chosen by the
  pod's own buttons.
- **`tools/hub.py`, a centre in one program** - several pods on one PC or
  many; CPU pilots at three skill levels that hold a target, circle it with
  the torso twisted onto it and fire on the move, lead their shots, break off when badly hurt and manage their
  heat; CPU racers on a racing line worked out from the track's own walls -
  braking for bends, timing the doors, jumping steps, riding walls up to high
  ledges - that fire their weapons and come in four skill levels; results over every cockpit, respawns, an adjustable
  damage level, the game's own heat as an option - its shutdowns stopped with
  the override code on the keypad - and an operator's view from above.
- **Headless**: `--headless --record out.mp4`, and `--share-view` for a
  spectator screen.

<br clear="right">

### 🔥 Firestorm and BattleTech: Ultimate

<img src="docs/screenshots/ultimate-combat.jpg" alt="Ultimate in combat" width="380" align="right">

[`firestorm/`](firestorm/README.md) runs `MW4.exe` on a Windows PC without
changing a game file: `ddraw.dll` stands in for the pod's graphics cards and
`fsrun.exe` starts the game with it loaded.

- The main view, five MFDs and the radar - windowed, on screens of their own,
  or on real MFD boards - at widescreen resolutions.
- **Direct3D 11** for Ultimate's main view: multisampling, shadows, bloom,
  ambient occlusion, HD textures, an HD radar
  ([D3D11.md](firestorm/docs/D3D11.md)).
- **A new match console** that drives the game's own hidden console through
  its memory: pilots from the roster, maps and modes, bots in one click
  ([CONSOLE.md](firestorm/docs/CONSOLE.md)).

<br clear="right">

### 🚀 The launcher and the Mech Bay

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/launcher-home.jpg" alt="The launcher"></td>
    <td width="50%"><img src="docs/screenshots/mechbay.jpg" alt="The Mech Bay"></td>
  </tr>
  <tr>
    <td valign="top"><b>The launcher</b> - every game on one PC: displays,
    controls, test matches, a health check, pilots, careers and leaderboards
    (<a href="firestorm/docs/CAREERS.md">CAREERS.md</a>).</td>
    <td valign="top"><b>The Mech Bay</b> - each pilot's garage of five, painted
    3D models, a primary 'Mech the games fill in by themselves, a garage for
    every game, each pilot's career and the highscores: one page for
    computers and phones, served on the center's own network.</td>
  </tr>
  <tr>
    <td colspan="2"><img src="docs/screenshots/mechbay-phone.jpg" alt="The Mech Bay on a phone"></td>
  </tr>
  <tr>
    <td colspan="2"><b>On a phone</b> - the Mech Bay in the console's worn green
    steel: sign in, pick a slot, turn the 'Mech, choose its skin and decal.</td>
  </tr>
</table>

### 🔌 Cockpit hardware

Firmware for new hardware in a real pod, in [`firestorm/firmware/`](firestorm/firmware):

| Board | |
|---|---|
| **`esp32-mfd`** | an MFD on an Elecrow CrowPanel 7": the game's MFD picture streamed over USB, with its keys and lamps - flashed and numbered from the launcher |
| **`rp2040-plasma`** | the pod's plasma sign, on an RP2040 |
| **`rp2040-controls`** | the throttle, stick and pedals, as USB game controllers |

Protocols: [MFD_STREAMING_PROTOCOL.md](docs/MFD_STREAMING_PROTOCOL.md) ·
[MODULE_PROTOCOL.md](docs/MODULE_PROTOCOL.md)

## The centre

<p align="center">
  <img src="docs/screenshots/console-setup.jpg" alt="The TeslaTech console: setting up a match" width="100%">
</p>

[`teslatech/`](teslatech/README.md) is what a real centre runs instead of a
desktop: **four pod PCs and a console PC** that boot straight into it
([design](docs/TESLATECH-DESIGN.md)).

<table>
  <tr>
    <td width="33%"><img src="docs/screenshots/console-match.jpg" alt="A match running"></td>
    <td width="33%"><img src="docs/screenshots/console-spectator.jpg" alt="The spectator screen"></td>
    <td width="33%"><img src="docs/screenshots/console-pods.jpg" alt="The pods page"></td>
  </tr>
  <tr>
    <td valign="top"><b>The match</b> - seat pilots from the roster and bots beside them, load the pods, launch; then the players, the clock and the results.</td>
    <td valign="top"><b>The spectator screen</b> - on the console's second monitor: the lineup, live standings, a map and a pilot's own view.</td>
    <td valign="top"><b>The pods</b> - each pod's health, settings, display and input tests, volume, log, service, restart.</td>
  </tr>
</table>

A **pilots server** handles sign-in from phones - in the browser, or with the
[Android app](android/README.md) that finds it by itself - a garage per game, stats and
results - and keeps working offline. Receipts print on a thermal printer,
updates come on a USB stick, and a set-up kit installs each pod and the console
on Windows 10 - from a USB stick or over SSH - so it boots straight into
TeslaTech with Windows quietened down and nothing of it on screen
([installing the centre](docs/INSTALL-CENTRE.md)).

## Getting started

| I want to... | Start with |
|---|---|
| 🎮 **learn how each game and the console are operated** | [docs/PLAYING.md](docs/PLAYING.md) |
| 🤖 **play BattleTech 3.0 or Red Planet on one PC** | `Setup.cmd` / `./setup.sh`, then the launcher - [docs/EMULATOR.md](docs/EMULATOR.md) |
| 🔥 **run Firestorm or Ultimate** | [firestorm/README.md](firestorm/README.md) |
| 🏁 **run Red Planet 4** | the launcher's Red Planet 4 page; the shim is `make -C rp4` |
| 🏢 **set up a centre** | [docs/INSTALL-CENTRE.md](docs/INSTALL-CENTRE.md), [docs/HARDWARE-DAY.md](docs/HARDWARE-DAY.md), then [teslatech/README.md](teslatech/README.md) |
| 🔬 **study the cockpit** | [docs/EMULATOR.md](docs/EMULATOR.md), then [docs/DEVICES.md](docs/DEVICES.md) |

**Building** needs MSYS2 on Windows: MINGW64 with SDL2 for the emulator
(`make deps && make && make cockpit`), MINGW32 for the Firestorm shim
(`make -C firestorm`). The launcher and TeslaTech are Python 3; a packaged copy
carries its own.

<details>
<summary><b>The repository at a glance</b></summary>

| Path | What |
|---|---|
| `src/` | the cockpit emulator: `battlepod.c`, the mesh decoder, the rasteriser, the radar, the panel, sound |
| `tools/` | `hub.py` (the centre), research tools - the model, image, resource, vehicle and mission readers, the TMS340 disassembler, the MFD bridge |
| `firestorm/` | the Firestorm shim (`src/`), its tools, the launcher (`launcher/`), the cockpit firmware (`firmware/`) |
| `rp4/` | Red Planet 4's `dinput8.dll` |
| `teslatech/` | the centre's kiosk: `pod/`, `console/`, `server/`, `games/`, `install/` |
| `android/` | the Mech Bay's Android app: finds the bay on the Wi-Fi and opens it |
| `docs/` | the record - see below |

</details>

## The record

How each part was worked out is written down as it happened, wrong turns
included.

| | |
|---|---|
| 📖 [PLAYING.md](docs/PLAYING.md) | how each game, the launcher, the Mech Bay and the console are operated |
| 🛠️ [EMULATOR.md](docs/EMULATOR.md) | the emulator step by step: building, booting a cockpit, its monitor, the research tools, every flag |
| 🧭 [ARCHITECTURE.md](docs/ARCHITECTURE.md) | the programs, how they fit together, where they are going |
| 🔩 [DEVICES.md](docs/DEVICES.md) | the cockpit's hardware and firmware, measured: memory map, boards, network protocol, entity arena |
| 🎨 [RENDERING.md](docs/RENDERING.md) | the renderer, the models, the images, the secondary display |
| 🎲 [GAMES.md](docs/GAMES.md) | the game modes the ROM carries |
| 🎛️ [COCKPIT_INTERFACE.md](docs/COCKPIT_INTERFACE.md) · [HARDWARE_MAPPING.md](docs/HARDWARE_MAPPING.md) | a cockpit's controls and displays, and what drives them |
| 🔗 [api.md](docs/api.md) | the emulator's network and Remote I/O ports |
| 🪤 [FALSE-TRAILS.md](docs/FALSE-TRAILS.md) · [UNRESOLVED.md](docs/UNRESOLVED.md) | what turned out to be wrong, and what is still assumed |
| 📚 [SOURCES.md](docs/SOURCES.md) | every manual and patent checked, and what each does and does not say |
| 📝 [CHANGELOG.md](CHANGELOG.md) · [ROADMAP.md](ROADMAP.md) | what changed, what is next |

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
being played, in `docs/screenshots/`. The tools ship; the data does not. You
supply your own copies, and what the tools make from them stays on your PC.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md): evidence for every claim, no VWE material
in any form, and code that is yours or MIT-compatible.

## License

MIT - see [LICENSE](LICENSE). Applies to this project's own code only.
