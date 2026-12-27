# TeslaTech - design

TeslaTech is the software that runs the pod centre: four pod PCs and one console
PC. Each machine boots straight into it, like an arcade cabinet. The console is a
kiosk for choosing a game, seating pilots, setting up and launching matches,
watching them, and looking after the pods. It replaces the launcher (which stays
for development and single-PC testing) and the games' own console programs.

Agreed with the owner on 2026-12-14. The numbered decisions below are theirs;
everything marked *proposed* is open to change.

## 1. Decisions

1. **Five games**: Red Planet, Red Planet 4.0, BattleTech 3.0, BattleTech:
   Firestorm, BattleTech: Ultimate. One game runs across all the pods at a time.
2. **Machines**: four identical pod PCs and one console PC, on their own switch
   with fixed IP addresses. Each pod is set up once as pod 1, 2, 3 or 4. Only
   the console has internet access.
3. **Console PC**: mouse and keyboard, two monitors. The main monitor is the
   kiosk; the second shows the playing game's spectator camera. The console
   also runs each game's host or server, hidden behind the kiosk.
4. **Kiosk boot**: Windows logs in automatically and TeslaTech replaces the
   desktop; Explorer never starts. All five PCs share one power switch.
5. **No passwords** for the operator: it behaves like an arcade machine. (Pilots
   keep their own name and PIN for the Mech Bay on their phones.)
6. **Branding**: the software is called TeslaTech, but the console's screens
   carry no branding - only games, pods and settings.
7. **Pilots and garages**: a pilot account holds a garage for each game. Each
   garage has 5 configurable slots, one of them the primary; the pilot's stats
   for that game are shown with it. **Firestorm and Ultimate share one garage
   and one set of ranks.** Pilots manage their garages in the Mech Bay app on
   their phones.
8. **Seating**: the operator chooses which pilot sits in which pod, from the
   pilots on the server, with a searchable field. A seated pilot gets their
   primary for the selected game. Every auto-filled field (vehicle or Mech,
   colour, and so on) is a drop-down the operator can change, as in the
   launcher - the fallback when server data is wrong or missing.
9. **Operator setup**: full control of every game setting the native console
   apps offered, all inside TeslaTech; nothing else opens.
10. **The loop, the same for every game**: select a game -> set up a match ->
    prepare to launch -> launch when everyone is ready -> the match ends ->
    results go to the server, pods return to awaiting setup, and the operator
    can print any player's report -> set up the next match.
11. **During a match** the operator sees the countdown and a live scoreboard,
    can end the match early, and has the spectator camera on screen two.
12. **Unoccupied pods** stay on their splash screen for the whole match.
13. **Pod screens**: idle (no attract mode), game selected (that game's logo),
    setup received, launching, in game, end of game (the player's score and
    place stay on the plasma sign).
14. **Health**: online or offline; TeslaTech and the game running; controls
    connected; tests for the displays and inputs; error logs.
15. **Updates** arrive on a USB stick at the console, which pushes them to the
    pods.
16. **Settings**: volume, service settings, control calibration, display
    flashing (identify).
17. **The Mech Bay server** is to be built and grown. It will eventually run
    on a locally hosted server reached over the internet.
18. **Offline**: if the internet goes down, play goes on with the cached
    pilots and garages; new results, wins and ranks are queued and uploaded
    when the connection returns.
19. **Printing**: each game produces a player report for a **thermal receipt
    printer**, printed one player at a time when the operator asks.
20. **Look**: the console should feel impressive - animation and 3D models
    (the Mech Bay's painted three.js models already show the way).

## 2. The machines

```
                 internet (console only)
                        |
              Mech Bay server (later: locally hosted)
                        |
   +--------------------+---------------------+
   |               console PC                 |
   |  screen 1: kiosk     screen 2: spectator |
   |  game hosts, hidden; receipt printer     |
   +--------------------+---------------------+
                        |  centre switch, fixed IPs
        +---------+-----+----+---------+
      pod 1     pod 2      pod 3     pod 4
```

A centre takes up to **16 pods** (the system's limit; Firestorm's console also
takes 16 players): the console's Settings say how many this one has, 4 to
start, and every screen, setup and match follows that number.

*Proposed* addresses: console 10.10.0.10, pods 10.10.0.11-26 (pod N at .10+N), so a pod's
number also shows in its address. The pod number itself is set in TeslaTech's
pod settings at install time (it does not come from the address), so a pod can
be swapped by re-numbering it.

### Boot

- BIOS on all five: **Restore on AC power loss = Power On**, so the shared
  switch boots everything. (Wake-on-LAN is not needed.)
- Windows: automatic login for a local account; the account's shell is
  TeslaTech instead of Explorer. Windows 10 Home has no Shell Launcher, so the
  per-user `Winlogon\Shell` setting is used; it works on Home and Pro alike.
- Windows Update, notifications, sleep and the lock screen are turned off by
  TeslaTech's installer; restarts happen only when the console asks.
- **Getting out to Windows** without passwords: a key chord on the console's
  keyboard (*proposed* Ctrl+Alt+Shift+F12) opens the service menu, whose
  "Exit to Windows" starts Explorer for that session. A pod has no keyboard in
  normal use; the console's service menu can tell a pod to exit to Windows too.
- **Closing time**: the pods are switched off at the power, and start by
  themselves when it comes back; the console has no shut down, only restarts.

### Why Windows and not Linux

BattleTech 3.0 and Red Planet run on battlepod's own cockpit (SDL3) and could
move. Firestorm, Ultimate and Red Planet 4 cannot without Wine: they depend on
our Windows shims (ddraw.dll, dinput8.dll) that hook DirectDraw and Direct3D,
emulate the RIO board on serial ports and invent monitors. Under Wine each of
those becomes a new risk, serial timing on the real boards especially. Windows
stays.

## 3. Pod app

The pod side grows out of `launcher/podagent.py`, which already broadcasts a
beacon, answers the console's commands, shows a full-screen Ready screen on
every monitor, restarts a game that falls over, and restarts or shuts down the
PC on command.

### Pod states

| State | Main screen | MFDs, radar | Plasma sign |
|---|---|---|---|
| idle | pod number, nothing else | black | blank |
| game selected | the game's logo | the game's logo | game name |
| setup received | logo, pilot name, their vehicle or Mech | pilot, vehicle | pilot name |
| launching | "Launching" | - | pilot name |
| in game | the game | the game | the game |
| end of game | "Match over", score and place | black | score and place stay |

A pod with nobody seated stays in **game selected** while the others play. A
pod taken out of service stays **idle** whatever the console does. All
artwork is placeholders until the splash screens are designed.

### Health the pod reports

- online (beacon every 2 s; *offline* after 6 s of silence)
- TeslaTech version, state, the game running or not
- controls: stick, throttle, pedals, RIO board, MFD boards, plasma sign -
  connected or not
- error log: the last errors of TeslaTech, the shims and the game
- *proposed*: frame rate, CPU and GPU temperature, free disk space

### Tests the console can run on a pod

- **Display flash**: each screen in turn shows its name ("Pod 3 - MFD 2") -
  the existing identify, extended to every screen.
- **Input test**: a live view of every axis and button as the pod reads it.
- **Display test**: patterns on the main screen, the MFDs, the radar and the
  plasma sign.
- **Calibration**: throttle, stick and pedal ranges, saved on the pod.
- Restart TeslaTech, restart the game, reboot, exit to Windows.

## 4. Console app

### Screens

1. **Home** - the five games as large animated tiles (logo, a 3D model of a
   vehicle or Mech turning, a short description), and a strip showing the four
   pods' state at a glance. Choosing a game sends it to the pods (they show its
   logo) and opens the match setup.
2. **Match setup** - the game's settings, laid out per game but in one style:
   map, time and weather, length, teams, difficulty, and every other setting
   the native console offered. Under them, the four seats:
   - a searchable pilot picker (name, from the server or the cache)
   - auto-filled from the pilot's primary for this game: vehicle or Mech,
     colour, badge, camo - each a drop-down the operator can change
   - an empty seat stays empty (that pod stays on its splash)
   "Send setup" pushes it to the pods (they show their pilot). "Launch" is
   available once every seated pod reports ready.
3. **Match** - countdown, live scoreboard, End match. The spectator camera
   plays on screen two.
4. **Results** - places and scores; per player: Print report. Results upload
   to the server (or join the upload queue). "New match" returns to Match
   setup with the same game, pilots and settings filled in; "Change game"
   returns Home.
5. **Pods** - the health board: each pod's state, controls, errors; tests,
   calibration and actions (section 3).
6. **Settings** - volume (the whole centre and each pod), service settings,
   updates, printer, server connection and upload queue, closing time.

### Technology

- The interface is web technology (HTML, CSS, JavaScript),
  so the launcher's and the Mech Bay's existing code and models carry over.
- *Proposed*: it runs in a dedicated app window (Electron, or WebView2 from a
  small native host) rather than a browser: no browser frame, both monitors
  under its control, GPU-accelerated 3D and animation.
- The engine behind it is Python, like the launcher: it talks to the pods, the
  game hosts, the printer and the server.

## 5. Driving each game

Every game gets an adapter in the console with the same operations: settings
(and which values each takes), seat, send setup, launch, scoreboard, end,
results, and the spectator camera.

| Game | Host on the console | Pods | Spectator | What we have |
|---|---|---|---|---|
| Red Planet | battlepod hub | battlepod cockpit | console view | hub and cockpit (ours) |
| Red Planet 4.0 | the Tesla Console protocol (TCP 1501), from TeslaTech | `rpl4opt -net 1501` with the rp4 shim | to find: the game has a CameraShip | protocol decoded; a race runs end to end (`launcher/rp4net.py`) |
| BattleTech 3.0 | battlepod hub | battlepod cockpit | console view | hub and cockpit (ours) |
| Firestorm | MW4 console, hidden, driven from TeslaTech | MW4 with the shim (Launcher.exe) | MW4's camera ship | the launcher runs it today; the hidden-console approach is decided (see the launcher's Match tab) |
| Ultimate | as Firestorm, from game-combined | as Firestorm | as Firestorm | as Firestorm |

Each adapter also produces the scoreboard, the results for the server and the
receipt.

## 6. Pilots, garages and the Mech Bay server

- **Account**: pilot name and PIN (unchanged), for the phone app.
- **Garages**: one per game - Red Planet, Red Planet 4.0, BattleTech 3.0, and
  one shared by Firestorm and Ultimate. Five slots each, one primary:
  - BattleTech games: Mech, camo, decal (and loadout where the game allows)
  - Red Planet games: vehicle, colour, badge
- **Stats**: per game - matches, wins, places, scores, kills and so on, rank
  (Firestorm and Ultimate share theirs), the career already kept for Firestorm.
- **Mech Bay app**: a garage per game, each with its 5 slots, primary, 3D model
  and stats. The existing phone pages (sign in, slots, camo and decal, name,
  PIN, high scores) grow a game switcher.
- **The server**: built now as a service with its own API (the Mech Bay's
  `mechbay_serve.py` is its start), so it can move later to the locally hosted
  server. The console keeps a full cache of the pilots and garages it needs.
- **Offline**: the console works from its cache; results, wins and ranks wait
  in a queue on the console and upload in order when the server answers again.
  The Settings screen shows the queue and the last successful sync.
- *To decide*: whether phones reach the server directly over the internet, or
  through the console's network (today's Wi-Fi hotspot).

## 7. Printing

One report per player, on a thermal receipt printer (*proposed*: 80 mm ESC/POS,
over USB on the console). Each game's adapter lays out its own report: pilot,
game, map, place, score, the game's own figures (kills and damage; laps and
boosts), date and time. Printed only when the operator presses Print for that
player.

## 8. Updates

A USB stick holds a TeslaTech update (a signed package, built the way
`tools/make-release.sh` builds the release today). Plugged into the console:

1. The console reads it, shows the version and what changed, and asks to
   install.
2. It installs on itself, then copies the update to each pod over the centre's
   network; each pod installs and restarts TeslaTech.
3. The Pods screen shows every machine's version; a pod that was off catches up
   when it comes back.

Pilot data and each machine's settings (pod number, calibration) are never
touched by an update.

## 9. Building it - *proposed order*

1. **Pod app**: kiosk boot, pod number, the state machine and splash screens,
   health reports.
2. **Console shell**: Home with the five games, the pods strip, selection sent
   to the pods; the Pods screen with health.
3. **The loop for one game**, Red Planet 4.0 first (its console protocol is
   fully worked out), then Red Planet, BattleTech 3.0, Firestorm and Ultimate:
   settings, seats, send, launch, end, results.
4. **Match screen and results**: spectator on screen two, live scoreboard,
   countdown, end early, receipts.
5. **Pilots**: garages per game in the Mech Bay app; the server and the
   console's cache and upload queue.
6. **Service**: updates from USB, tests, calibration, volume, closing time,
   the kiosk lock-down.

## 10. Still open

- The splash screens' artwork (placeholders until then).
- Red Planet 4.0's spectator camera.
- How phones reach the Mech Bay server.
- The exact receipt printer.
- The Mech Bay server's hosting, accounts and backups.

## 11. Where it stands (2026-12-15)

Built in `teslatech/`, step by step, each tested on one PC (a pod and the
console side by side; the pod's screens as windows):

| Step | State |
|---|---|
| 1. Pod app | Done. Splash on every screen and the plasma sign, health, identify, display and input tests, pod number from the console, state kept across restarts. `install/setup-kiosk.ps1` (dry run unless `-Apply`). |
| 2. Console shell | Done. Edge in kiosk mode, in the style of the pod games' own console; the five games, the chosen game, the pods' health, settings; service panel behind Ctrl+Alt+Shift+F12. |
| 3. The loop, every game | Done for all five. Red Planet 4.0 by the Tesla Console's protocol; Red Planet and BattleTech 3.0 by battlepod's hub; Firestorm and Ultimate by the game's own console, hidden and driven through its natives. Results with each game's own numbers. |
| 4. Match screen and results | Done: countdown, live scoreboard, End match; the spectator's screen on the second monitor (the arena from above for the hub games); receipts (ESC/POS raster to a Windows printer, previewed first). Not yet: the games' own cameras (they know their hosts by address: a camera needs a PC of its own). |
| 5. Pilots | Done: the pilots server (the Mech Bay's roster file, so the launcher and the pods' shims keep working) with a garage per game, stats, the console's roster and results; the phone Mech Bay with a bar of the games; the console's copy for when the server is away, and the results queued for it. |
| 6. Service | Done: updates from a USB stick (console first copies, the pods update, then the console), the pods' volume (the centre's and each pod's share), each pod's own settings from the console, the kiosk lock-down, recovery from a console restarted mid-match. |

Decisions taken on the way:

- **The look** (owner, 2026-12-26): worn green steel and black wells, after the
  original BattleTech console and the MechWarrior 4 menus - the operator's
  console (`console/web/console.css`) and the Mech Bay on a phone
  (`firestorm/launcher/mechbay/mobile.css`) alike. It replaced the Windows 95
  look of 2026-12-15, which the spectator's screen still has.
- **The pilots server** stores pilots in the Mech Bay's roster file
  (`game\profiles\profiles.json`) for now, adding `garages` and `stats`;
  it runs on the console PC (the console starts it) until the centre has
  its own server: one setting (`[server] url`) moves it.
- **Firestorm's scores** come from each pod's match record, written as the
  match ends - only if something happened in it (a hit, a kill); during a
  match its scoreboard is the line-up.
- **A Firestorm pod's third mission in one run of MW4 crashed** (the
  shim's table of DirectDraw objects, 16, was never freed). Fixed in the
  shim with the owner's approval (2026-12-15): MW4 now runs match after
  match. `[mw4] restart_between = 1` in the console's settings restarts the
  pods' game and the game's console before each match after the first, as
  before the fix, should it be wanted.
- **The Black Speck** is left out of Red Planet 4.0: the Tesla Console
  lists it, the release has no such racer, and an egg with it crashes.

Still open: the splash screens' artwork; the games' own spectator cameras
(a second PC to try them); a thermal printer to try the receipts on; the
Mech Bay server's own hosting; the phone Mech Bay in the 1990s look, if
wanted.
