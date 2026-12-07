# The Match page: a console of our own

The operator's console - "BattleTech Console V5.07" - is MW4.exe run as the console
(`-ctcltype 1`). It hosts the match the pods join. The launcher's **Play > Match** page replaces
its screen for the operator: the real console keeps running (it does the networking), and the
page sets it up and launches it through the console's own functions - never by clicking its
screen.

## Using it (the console PC)

- **Pilots** (left): the roster from the Mech Bay (`profiles\profiles.json`). Click a pilot to put
  them in the next free pod. Each flies their primary 'Mech; a pilot with several 'Mechs gets a
  dropdown to choose another of theirs.
- **Line-up** (middle): one line per pod, then the bots.
  - **+ Bot** adds one bot at the chosen skill, with a random 'Mech.
  - **Fill to N** adds bots until the match has N players.
  - Each bot's 'Mech can be changed with its dropdown; the dice picks another at random.
  - In team modes each line has a team, balanced as bots are added.
- **Game mode, Map, Conditions** (right): the modes that have maps, the maps of the chosen mode as
  thumbnails, and the conditions (time of day, time limit, visibility, weather, radar, heat,
  friendly fire, splash damage, limited ammo, the battle report).
- **LOAD**: sets the console up and loads the pods, then waits (the pods at their pre-match screens,
  the radar showing the turning 'Mech). **LAUNCH** then starts it; with nothing loaded, LAUNCH loads and
  launches in one. The bar shows how far it has got, then the time left. **End mission** ends it on
  every pod; while only loaded it is **Unload** - the console's own Unload order was "disabled for
  release", so as its operator did: Kill the pod's game (order 0) and Load it again (100), about 7 s.

The page remembers the mode, map, conditions and bots between visits.

### Its own window

In **BattleTech: Ultimate**, when the console starts, the launcher opens the match console full screen in a window of its own
(`match.html`, an Edge app window; the Match tab's **Open full screen** opens it too, and it closes
with the console). `[launcher] match_window = 0` in `launcher.ini` turns this off.

- **One PC (pod and console):** the match console is in front while the match is set up; LAUNCH
  brings the pod's game in front for the match; when the match is over it comes back (kept in
  front for 25 s while the pod's screens change). The console's own screen never takes the front
  from it, and the shim's `fill_console` clicks are turned off while it is in use.
- **A console PC of its own:** the window just stays up, with the time left and End mission.

### Editions

Firestorm stays as it shipped, widescreen aside: its console is the stock screen (no match window
of its own; the shim's `fill_console` slots as before - the Match tab still drives it if chosen), and `[d3d11]` in its `shim.ini` is `enable=0 radar=0`. The Direct3D 11
renderer, HD textures, lighting and the new radar are Ultimate's: each edition keeps its own `[d3d11]`
section (the launcher copies the other settings from Firestorm's, never that one). The shim's console
hook is only put in when a match command arrives, so Firestorm's console code is untouched unless the
Match tab is used on it.

Ultimate runs from its own folder (`game-combined`). Each start from Play makes that folder's shim
(`ddraw.dll`) Firestorm's - the installed one - setting the old one aside as
`ddraw.dll.before-sync-DATE`, and its `d3d11` folder (HD textures, detail, grass, water) is its own -
Firestorm has none. A console whose shim has no match API (older than 6 December) gets a message on the
page that says so, instead of "Connecting to the console...".

## How it works

The console's screen is a shell script (`resource\props.mw4`: `shellscripts\ConLobby.script`, and
`Multiplayer\ConLobbyMission.script` for the mission's options). Everything it does to the pods goes
through a few natives in MW4.exe, which the shim calls itself (`src/conapi.c`):

| Native | Address | Use |
|---|---|---|
| `CTCL_Get` | 0x40E680 | the pods: count, names, state |
| `CTCL_Set` | 0x40E7A0 | an order to a pod: launch, terminate, end the mission, shut down, reboot |
| `CTCL_DoMission` | 0x544410 | 0 a new setup, 1 load, 2 launch |
| `CTCL_AddPlayer` | 0x544970 | a player of the setup: pod or bot, name, 'Mech, skin or team, decal |
| `CTCL_GetMissionState` | 0x544A50 | loading or launching: 0 going on, < 0 failed, > 0 done |
| `SetNetworkMissionParamater` / `GetLocalNetworkMissionParamater` | 0x530DA0 / 0x5317F0 | the mission's options, by number (`NetParams.h`) |
| `SelectNetworkScenario` | 0x537AA0 | the map |
| `Shell_CallbackHandler` | 0x533790 | the shell's own time of day (`ShellSetTime`, 7) |

The setup they build is a table in MW4.exe at 0x774AF0 (0x72 bytes a player, the count at
0x775414). Only this MW4.exe: every native's first bytes are checked before it is called.

What it took to call them from outside the script:

- **Arguments**: every native is `int __stdcall f(int, int, void **args)`. The script engine passes a
  *literal* by value in `args[i]` and a *variable* by pointer, and each native reads its arguments
  the way the console's script writes them (`CTCL_Get`'s first is a literal, the pod a variable).
- **`CTCL_DoMission 0`** copies whole arrays: 16 team camos, 16 team decals, 37 free-for-all decals.
- **Context**: natives that allocate need the script engine's context - GameOS's current heap
  (0x77BB78) is null between modules, and a `new` there faulted. So the commands run inside
  `CTCL_DoReprint` (0x565510), which the console's screen calls every frame: its entry jumps to
  the shim, which runs the queued commands and then does what it did.
- **LOAD** first sets every mission option, as the console's own LOAD does.
- **Maps**: a map's number for a mode is its place among the maps that have that mode, in the
  `.nfo` files' A-Z order (the console's own list).
  The list is the running edition's folder: Ultimate has 47 missions (Firestorm 29).

### The console API

On the console's control port (UDP 127.0.0.1:9101), one command per datagram, answered there.
`tools/conctl.py` is its command line.

| Command | What |
|---|---|
| `con state` | JSON: the pods, the setup's players, the mission's options |
| `con new [PRINT REVIEW]` | a new setup |
| `con add SLOT MECH SKIN DECAL MECHNAME\|PILOT` | a player: SLOT the pod (0...), or -k for a bot of skill k (1 Target Practice ... 9 Expert); MECH the console's 'Mech list index (0-based) |
| `con load`, `con launch` | `CTCL_DoMission` 1, 2 |
| `con progress 3\|5` | loading / launching |
| `con order POD ORDER` | 0 terminate, 1 end mission, 100 launch, 101 shut down, 102 reboot |
| `con param ID VALUE`, `con get ID` | a mission option |
| `con map N`, `con time 0\|1` | the map; day or night |

The launcher's side is `launcher/console.py` (catalog, the line-up's plan, the run) and the
`/api/match` routes in `fslauncher.py`; the page is `web/match.js` and `web/match.css`.

## Later

- The roster syncing with an online copy (it is `profiles.json` today, shared with the Mech Bay).
- A 3D preview of the maps.
