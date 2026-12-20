# The cockpit emulator, step by step

`battlepod.exe` and `cockpit.exe` from the ground up: getting the VWE release, building, booting a
cockpit, talking to its diagnostic monitor, the research tools, and every flag. This was the
project's README until the project grew around it; the overview is now [../README.md](../README.md).

Paths below are relative to the repository root.

## Getting Started

### Quick start

The easiest way in is the launcher in `firestorm/launcher` (its BattleTech 3.0
pages, [firestorm/docs/BATTLETECH3.md](../firestorm/docs/BATTLETECH3.md)): after
`make && make cockpit`, `python firestorm/launcher/fslauncher.py --page bt3`
(Setup leaves it as `Launcher.cmd`) and *Drop in*. The steps below set it up
from scratch.


1. Download the repository (the green *Code* button, *Download ZIP*) and
   unzip it, or clone it.
2. Get *VWE Release 13.1.8* from the Internet Archive:
   <https://archive.org/details/vwe-release-13.1.8>, and extract it with
   `unar` (or have the `.sit` to hand: setup extracts it if `unar` is there).
3. Run **`Setup.cmd`** on Windows, or **`./setup.sh`** elsewhere.

Setup checks the prerequisites below and asks before installing any that are
missing (MSYS2 on Windows, through `winget`), asks where your release is,
then runs exactly the commands in *Step by step*: `make deps`, `make`,
`make cockpit`, `make test`. It ends with a launcher, `Play.cmd` (or
`./play`), that starts a game. If it stops, it says what to do in one
sentence and keeps the details in `setup.log`; run it again and it carries
on. It never downloads or copies the VWE release: you point it at yours.

### Step by step

**Prerequisites**

- A C compiler: GCC 9+ or Clang 10+. On Windows, MSYS2's MINGW64 shell
  (`pacman -S mingw-w64-x86_64-gcc make`), not Git Bash, which has no
  compiler.
- GNU `make` 4+, `git`, and Python 3.8+ for `tools/` and `make deps`
- SDL2 2.0.10+ and `pkg-config`, for the cockpit's windows (`make cockpit`,
  `make view`, `make panel`); the emulator itself needs neither
- [The Unarchiver CLI](https://theunarchiver.com/command-line) (`unar`), to
  unpack the release - it is a StuffIt archive with Macintosh resource forks
- Optional: `ffmpeg` on `PATH`, for `--record`

The usual trip-ups: on Windows, `python` can be the Microsoft Store's alias,
which opens the Store instead of running anything - inside MSYS2 install
`mingw-w64-x86_64-python` (or turn the alias off under *App execution
aliases*). Tools installed while a terminal is open are not on its `PATH`
until you open a new one.

**1. Get the release.** `battlepod` ships no game data. Download
*VWE Release 13.1.8* from the Internet Archive:
<https://archive.org/details/vwe-release-13.1.8>

**2. Extract it.** Use a short destination path — the archive nests deeply
enough to hit Windows' 260-character path limit.

```
unar -k visible -o /path/to/vwe "VWE Release 13.1.8.sit"
```

Both `.sit` files in that item contain the same 85 entries; one is a StuffIt 4.5
re-stuff for compatibility. Either will do.

**3. Build.**

```
git clone <this repo> battlepod && cd battlepod
make deps      # clones Musashi into third_party/
make
make cockpit   # the emulator with its windows; needs SDL2
make test      # -> selftest OK (cpu runs, unmapped writes logged, pc tracked)
```

**4. Boot a cockpit.**

```
GF="/path/to/vwe/.../VWE Release 13.1.8/VWE Center Kit/Mac Files/2.5-3.0 Related Files/VWE Release 13.1.8/BattleTech 13.1.8/Console Files/Game Files"

./build/battlepod.exe "$GF/Full_Load_3_0" \
    --duart 11000 --rstub 3FF00000 --astub --set 40000100=1234567
```

Expected output, in the `console output` block:

```
BTS2--Up
...
TI Reset Sent
TI Reset Complete
Allocating 2000 RAM for resource map
Allocate handle 1, addr 10000000, error 0
Building resource map

Res Type 1 header found
11 12 13 14 15 16 17 18 19 22 24 27 30 31 32 ...
...
Giving load resource map command, size 1268
Load Resource Map, error 0
Freeing resource map RAM
Free, error 0

 main game loop (SecCom 674 bytes).
```

That text is the cockpit's own firmware narrating itself over its serial
console. Every line of it comes out of the pod, not out of this tool.

**5. Talk to it.** `ROM3_0` carries a complete diagnostic monitor, reached once
the game initialisation returns. Patch an `RTS` over that call to land in it
directly, and type at it:

```
./build/battlepod.exe "$GF/Full_Load_3_0"     --duart 11000 --set 2138A64=4E754E75 --duart-in 's
3
'
```

```
BattleTech 2 Test Program

a - Zero Real Time Clock
...
s - Test remote I/O devices
y - START TEST GAME (starts Secondary, TI and 68020 in tandem
z - Quit

s   s  ok!
1 - Display command
2 - Bar Graph command
3 - Lamp command
3Lamp number in hex (00 - 3b, 50 - 53 and 60)
```

The valid ranges in those prompts are the cockpit's device map, given up by the
firmware itself. Answer them and the packet reaches the wire:

```
remote i/o: 8 bytes sent on duart channel A
  0000  01 00 03 03 D3 05 01 D9
```

`01` start, node `00`, length `03`, header checksum `03`, then the payload
`D3 05 01` — lamp 5 at brightness 1 — and its checksum `D9`. The frames are
decoded back into cockpit panel state:

```
remote i/o: 1 frames decoded
  lamp 05 brightness 01
```

which is what a panel renderer consumes. See [RENDERING.md](RENDERING.md).

**6. Play it.**

```
VWE_GAME_FILES="$GF" tools/play.sh
```

The lamps, displays, bar graphs and main view open as four windows. Your Mech
drops in, and after a few seconds the main view shows BadLands with a Loki
150 metres ahead. W/S throttle, A/D stick, space fires, T targets, Esc quits;
or a gamepad - left stick throttle and steering, right trigger fires, A
targets. The panel windows light up as the game plays.

## Usage

Run with no arguments for the full option list. The ones that matter:

| flag | what it does |
|---|---|
| `--duart BASE` | model the MC68681 DUART at `BASE`; channel B is the console, captured and fed |
| `--duart-in TEXT` | type `TEXT` at the console receiver (`\r`, `\n` work) |
| `--rstub ADDR` | stub the TMS340 renderer: comm block at `ADDR`, acknowledge every command, log the queue, serve allocations |
| `--poke ADDR=HEX` | unmapped reads at `ADDR` return `HEX` |
| `--set ADDR=HEX` | write a longword into RAM after loading, for answers a device would have left there |
| `--tick ADDR` | unmapped long reads at `ADDR` return a rising counter — walks past a poll-until-it-changes handshake |
| `--clock ADDR[:N]` | free-running counter at `ADDR`, one tick per `N` instructions — the firmware's timebase, which its boot monitor maintained |
| `--vbr ADDR` | vector base register (default `02000000`, where the pod's monitor left it) |
| `--irq-level N` | interrupt level the DUART asserts |
| `--monitor [ADDR]` | install a stub boot-monitor service table (default `02000400`) and report which slots get called |
| `--packet HEX` | hand the firmware one received packet (body bytes, first is the opcode) |
| `--ram BASE:LEN` | declare a RAM region (hex); repeatable |
| `--trace N` | disassemble the first `N` instructions, marking unmapped accesses inline |
| `--dis ADDR[:N]` | disassemble `N` instructions at `ADDR` and exit |
| `--watch BASE:LEN` | also log accesses inside a mapped region, so a loaded resource shows which offsets get read and from where |
| `--csv FILE` | write the full unmapped-access table |
| `--cpu TYPE` | `68020` / `68030` / `68040` |
| `--realtime` | pace the pod's clock to the wall, as a real pod ran |
| `--headless` | open no windows (`cockpit.exe`); for RDP and CI |
| `--record FILE` | the pod's own frames as video, 25 a second of its clock, through `ffmpeg`; a `%d` becomes the pod's node |
| `--mech-dump FILE` | every Mech record of every display list, one line each, for finding what moves; `%d` as for `--record` |

Everything outside declared RAM is logged: address, width, read and write
counts, the PC that first touched it, and the last value written. That log is
how the device map in [DEVICES.md](DEVICES.md) was built.

**Disassemble the TMS340 renderer:**

```
python tools/tms340dis.py "$GF/Cockpit Software/R.BIN3_0" --skip 8 --base 0xFE000000
python tools/tms340dis.py "$GF/Cockpit Software/R.BIN3_0" --skip 8 --base 0xFE000000     --count 20000 --validate
```

98% of the code segment is recognised, and 963 of 971 call and branch targets
land inside the image, which is the check that it is in sync rather than
confidently wrong. `--segments` shows the scatter-load layout; `--code`
disassembles only the segment that holds code.

**Walk the resource archive:**

```
python tools/resmap.py "$GF/Cockpit Software/battletech_ti_res"
python tools/resmap.py "$GF/Cockpit Software/battletech_ti_res" --dump 11
```

**Read a 3D model.** A type 1 resource is not a mesh, it is a threaded program
of 45 opcodes; `model.py` runs it and collects the vertices, polygons and
materials it draws:

```
python tools/model.py "$GF/Cockpit Software/battletech_ti_res" --stats
python tools/model.py "$GF/Cockpit Software/battletech_ti_res" --id 24
python tools/model.py "$GF/Cockpit Software/battletech_ti_res" --id 24 --obj out/m24.obj
```

`--stats` runs all 130 and reports the checks the data itself provides — every
model carries a bounding box its vertices have to reproduce, which is what
makes a wrong decode fail loudly instead of quietly.

**Read the roster.** The cockpit ROM carries 38 vehicle records — the skeleton
each one is drawn on, its 21 hit locations with armour and sub-part ids, and
its twelve weapon bays — plus a table of 20 weapons:

```
python tools/vehicles.py "$GF/Cockpit Software/ROM3_0"
python tools/vehicles.py "$GF/Cockpit Software/ROM3_0" --id 8
python tools/vehicles.py "$GF/Cockpit Software/ROM3_0" --weapons
python tools/vehicles.py "$GF/Cockpit Software/ROM3_0" --check
```

`--check` decodes the three loadouts that a spreadsheet in the release also
writes out in English, and compares them weapon for weapon.

**Draw a whole map.** The release's scenario files place models by id, and the
grammar came from the operator console that parses them:

```
./build/battlepod.exe "$GF/Full_Load_3_0" --scene "$GF/Scenarios/BadLands-16" --scene-out out/map.rgb
./build/view.exe out/map.rgb
```

**Draw what the pod itself put on screen.** `--frame-out` takes the camera and
the placed models out of the last display list the firmware posted and draws
them. This one gives the pod a visibility range (`0xE5` `+0x44`/`+0x48`),
creates a Mech from vehicle record `+0x08` (0 is the MadCat Prime), and stands
the viewer 40 units off facing it:

```
E5="E5 $(printf '00 %.0s' $(seq 59))00 09 27 C0 00 00 00 00 00 00 01 F4 00 00 01 F4 $(printf '00 %.0s' $(seq 20))"
F8="F8 00 00 00 00 01 00 00 00 00 $(printf '00 %.0s' $(seq 86))"
./build/battlepod.exe "$GF/Full_Load_3_0" --duart 11000 --rstub 3FF00000 --rirq --astub \
    --monitor --clock 2000808 --set 40000100=1234567 \
    --set-at 02122154 21F99AE=00000001 --set-at 02122154 21F99D2=45FA0000 \
    --set-at 02122154 21F99D6=45F8C000 --set-at 02122154 21F9AC4=41F00000 \
    --set-at 02122154 21F9AA4=43340000 \
    --packet "$E5" --packet "$F8" --frame-out out/podframe.rgb --steps 250000000
./build/view.exe out/podframe.rgb
```

**Play it.** `make cockpit`, then:

```
tools/play.sh                      # BadLands-16, MadCat Prime
tools/play.sh Nazca-24 12          # another map, a Thor Prime
```

starts a game the way the operator console does - range, vehicles, map,
`PLAYER_LINK` - and opens the cockpit with the main view drawn from the pod's
own frames, its clock paced to the wall. W/S throttle, A/D stick, space fires,
T selects a target, L the searchlight, Esc quits. Your Mech drops in first and
ignores the controls until it lands. A Loki stands 150 metres ahead.

**Fly it with a gamepad.** Any controller SDL knows: the left stick's Y
moves the throttle lever (push to open, pull to close), either stick's X
steers, the right trigger fires, A selects a target, Y the searchlight, and
the D-pad opens and closes the throttle all the way.

**Hand the panel to other hardware.** `PLAY_ARGS="--rio-port 127.0.0.1:5180"`
streams the Remote I/O link - every lamp, display and bar graph the game
drives - over UDP, and takes button and analog reports back
([docs/api.md](api.md), *The cockpit's port*). `tools/riobridge.py`
prints the stream and sends what you type: `tap 04` selects the map display.

**A cockpit MFD, in software.** `Cockpit.cmd` (or `tools/cockpit.sh`)
starts `tools/bridge.py` and `tools/vmfd.py` beside the game, joined by
`--rio-port`: an eight-key MFD window whose keys light as the game lights them and whose
screen carries the message line, engine status and a weapon. It is the
first hardware milestone with the hardware simulated - the same protocol a
real RP2040 module will speak ([docs/MODULE_PROTOCOL.md](MODULE_PROTOCOL.md)).
The same bridge flies Firestorm under firestorm-shim:
`python tools/bridge.py --game firestorm`, and `vmfd.py --uid vmfd-1` to
`vmfd-5` for its five MFDs.

**Record it, without a window.** `--record` draws the pod's frames as
`--frame-out` does and pipes them to `ffmpeg`, timed by the pod's own clock,
so it works over RDP, on a test VM or in CI:

```
PLAY_PKT=out/play.pkt BIN=none tools/play.sh        # the start-of-game packets
./build/cockpit.exe "$GF/Full_Load_3_0" --duart 11000 --rstub 3FF00000 --rirq --astub \
    --monitor --clock 2000808 --set 40000100=1234567 --packet-file out/play.pkt \
    --live-pod --steps 400000000 --headless --record out/game.mp4
```

`battlepod.exe` takes `--record` too (with `--realtime`, or the pod's clock
runs about forty times fast).

**Run a centre.** `tools/hub.py` runs several pods at once - each a whole
emulated cockpit in its own process - joined over UDP, starts the game on all
of them as the operator console did, and flies the bots with CPU pilots that
use the panel controls like anyone else:

```
python tools/hub.py --bots 3 --arena --console          # watch three bots fight
python tools/hub.py --human --bots 2 --arena --console  # you, two bots, and the operator's view
```

`--console` is the operator's view from above (Z follows the fighting).
Pods' own output goes to `build/pod<N>.log`.

**Start a game from a scenario.** `tools/mapsend.py` turns a scenario file
into the `0xE4` packets the console sends for a map, and `--packet-file`
feeds them. Add a vehicle and a `PLAYER_LINK` and the pod flies it with
nothing patched; see scenario 4N in `tools/conformance.sh` for the full
sequence.

```
python tools/mapsend.py "$GF/Scenarios/BadLands-16" > out/badlands.pkt
```

**Run the whole cockpit.** `make cockpit` builds the emulator with its windows
- lamps, displays, bar graphs and the main view - in one process, drawing its
own geometry in C as the firmware runs:

```
./build/cockpit.exe "$GF/Full_Load_3_0" --duart 11000 --live --mesh 463
```

**Watch the main view.** `make view` draws the pod's 480x360 in a window:

```
python tools/render.py "$GF/Cockpit Software/battletech_ti_res" --mech 452 --raw out/madcat.rgb --spin 60
./build/view.exe out/madcat.rgb --fps 24
```

**See the cockpit panel.** `make panel` needs SDL2; nothing else here does.
It draws a Remote I/O capture - lamps, displays and bar graphs - in three
windows you can drag anywhere, and left/right scrub the stream a frame at a
time:

```
./build/battlepod.exe "$GF/Full_Load_3_0" --duart 11000     --set 2138A64=4E754E75 --duart-in 's
3
05
01
' --rio-dump out/one.rio
./build/panel.exe out/one.rio
```

**Stand a mech up.** The skeletons carry a rest pose and the parts hang on it:

```
python tools/render.py "$GF/Cockpit Software/battletech_ti_res" --mech 452 --out out/madcat.png
python tools/render.py "$GF/Cockpit Software/battletech_ti_res" --mechs
python tools/model.py "$GF/Cockpit Software/battletech_ti_res" --nodes
python tools/model.py "$GF/Cockpit Software/battletech_ti_res" --zones "$GF/Cockpit Software/ROM3_0"
```

**Draw one:**

```
python tools/render.py "$GF/Cockpit Software/battletech_ti_res" --id 30 --out out/mesa.png
```

Z-buffered flat-shaded triangles at the pod's own 480x360, written as a PNG
with nothing but the standard library. Model 30 comes out as one of the terrain
mesas that stand behind the mechs in the period footage. See
[RENDERING.md](RENDERING.md) for what the pod looked like and why flat shading
is the right target.

**Extract Macintosh resources** (the operator console's code lives in them):

```
python tools/macres.py "$GF/../Console 1.5.12.a01.rsrc" CODE
python tools/macres.py "$GF/../Console 1.5.12.a01.rsrc" CODE 1 out/code1.bin
```

**Recover the network protocol from an operator console log:**

```
python tools/logproto.py "$GF/../Console Log"            # message vocabulary
python tools/opscon.py "$GF/../../Console 1.5.12.a01.rsrc"   # and from the sender
python tools/opscon.py "$GF/../../Console 1.5.12.a01.rsrc" --formats
python tools/logproto.py "$GF/../Console Log" --sequence # one game start, in order
```

The console logged every message it exchanged with the pods by name. A
surviving log is a protocol specification written by the software itself.

**Find the code behind any console message:**

```
python tools/xref.py "$GF/Cockpit Software/ROM3_0" 020FFFE4 "TI Reset Complete"
#   TI Reset Complete    file 04CC59  addr 0214CC3D
#       0214CB04  pea (d16,PC)
./build/battlepod.exe "$GF/Full_Load_3_0" --dis 214CB04:20
```

The firmware is unusually talkative, so this is the fastest route into any
driver in it.

**Conformance:**

```
make conformance VWE_GAME_FILES="$GF"
```

Replays the boot and checks it still reaches every milestone it reached before,
reporting a pass count (currently 292/292). Skips with a clear message if no
release is present, since the corpus cannot be redistributed.

### A note on the CPU profile

The board is a 68020 with a 68881 FPU. Musashi only enables its FPU on the
68040 profile, so that is the default here and the tool says so on every run.
`--cpu 68020` is available and will take an F-line exception the moment the
firmware uses floating point.

## Building from source

```
make deps      # fetch Musashi
make           # build/battlepod.exe
make test      # self-check
make clean
```

`make cockpit`, `make view` and `make panel` add SDL2. A cross build names
its compiler, the build machine's compiler (for Musashi's table generator)
and its pkg-config: `make CC=x86_64-w64-mingw32-gcc HOSTCC=gcc
PKG_CONFIG=...`; `PYTHON=python3` where `python` is missing.

Day to day, builds and test runs go to
[netlab](https://github.com/sp00nznet/recomp-netlab) rather than a
workstation: its mingw builder cross-builds every exe in seconds, and its
Windows test VM runs the cockpit, plays a game and screenshots it. See
[docs/netlab.md](netlab.md) for the recipe and what it took.

No dependencies beyond a C compiler and Musashi, which is MIT-licensed and
fetched rather than vendored.

