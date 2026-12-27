# Playing: the games, the launcher and the console

How each game is played here, and how a centre is run: the launcher on one PC,
and TeslaTech's console for a centre of pods. For building and setting up, see
[../README.md](../README.md#getting-started).

- [The launcher](#the-launcher)
- [The Mech Bay](#the-mech-bay)
- [BattleTech 3.0](#battletech-30)
- [Red Planet](#red-planet)
- [Firestorm](#firestorm)
- [BattleTech: Ultimate](#battletech-ultimate)
- [Red Planet 4](#red-planet-4)
- [The TeslaTech console](#the-teslatech-console)

## The launcher

![The launcher's home page: the five games](screenshots/launcher-home.jpg)

The launcher (`Firestorm.exe` in a packaged copy, or
`python firestorm/launcher/fslauncher.py`) runs every game on one PC. **Home**
offers the five games; the menu down the left holds the rest:

| Menu | What is there |
|---|---|
| **Play** | a tab per game: Firestorm & Ultimate, the match console, BattleTech 3.0, Red Planet, Red Planet 4, and the pods of a centre |
| **Game settings** | resolution, graphics and the Direct3D 11 renderer, performance |
| **Cab & screens** | this PC's role, its screens, the cockpit controls, the MFD boards and the plasma sign |
| **Pilots & scores** | the roster, careers and leaderboards, and the Mech Bay server for phones |

A health check on Home lists anything that would stop a game before it starts -
a missing game folder, a controller unplugged, an MFD board on a port it has
moved from - each with the page that fixes it.

![Pilots: the roster, each pilot's primary 'Mech, and a new pilot's](screenshots/launcher-pilots.jpg)

**Pilots** is the roster everyone shares: pick a pilot, seat them in a pod, or
make a new one. **Leaderboards** ranks them across every game - kills,
deaths, wins, best match - with each pilot's rank and recent matches.

![Leaderboards: standings, recent matches and the ranks](screenshots/launcher-leaderboards.jpg)

## The Mech Bay

![The Mech Bay on a computer: the games, the 'Mech in 3D with its stats, the five slots, and the slot's settings](screenshots/mechbay.jpg)

Every pilot has a garage of five 'Mechs, signed into with their name and a PIN,
from the launcher or from a phone (the launcher serves the Mech Bay to the
centre's own network, or to the PC's hotspot). Each slot is a chassis, a
variant, a camo scheme, a unit emblem and an optional nickname; the 3D model is
painted as it will be in the game, and shows the loadout and how the 'Mech
compares. The slot with the yellow corner is the **primary**: when a pilot is seated, the
games and the console fill in that 'Mech by themselves. Red Planet's racers and
BattleTech 3.0's 'Mechs have garages of their own.

The launcher's Mech Bay (port 8765) holds the Firestorm & Ultimate garage only.
Every game's garage is on the TeslaTech pilots server, at
`http://<console PC>:8770/mechbay/`; while that server runs on the same PC,
the links and QR codes on the launcher's **Mech Bay server** tab point there
(and its **Fix firewall** opens both ports). After signing in, the buttons
along the top - **Firestorm & Ultimate**, **3.0**, **Red Planet**, **Red
Planet 4.0** - switch between them, on a computer and on a phone alike. In
another game's garage each slot is that game's own settings (a BattleTech 3.0
'Mech is a chassis, then its variant, then paint and trim), shown in 3D in the
colours chosen, with its stats and loadout; **Make primary** marks the one the
console seats the pilot in. The bay opens on the game last chosen in that
browser.

On a computer it is laid out as the operator's console, everything in sight at
once: the games down the left, the 'Mech in the middle with its stats and
loadout, and the slot's settings, skins and decals on the right. Under them are
the five slots, the pages - **Garage**, **Pilot & Stats** (the pilot's name,
career and highscores in the game chosen), **Change PIN**, **Sign Out** - and
**Save**, which keeps the changes. A bigger window shows it all larger; a narrow
one (under 1100 pixels) has the phone's layout and its menu.

<img src="screenshots/mechbay-phone.jpg" alt="The Mech Bay on a phone: signing in, a slot's 'Mech, its skin and decal, and the menu" width="820">

On a phone the bay is one screen at a time, in the console's look (on its side,
the 'Mech stays on the left and the rest is on the right). The games are
at the top and the five slots under them: tap a slot to open it, and the one
with the yellow corner is the primary. Drag the 'Mech to turn it; **Stats** lays
its stats and loadout over it. **Save** keeps a slot's changes, and **Make
Primary** and **Empty Slot** are above it. **Menu** has the slots with their
skins and decals, the pilot's name, career and highscores, **Change PIN** and
**Sign Out**.

In a phone's browser the first tap on a button takes the whole screen, without
the browser's bars. The phone's back gesture leaves it; **Full Screen** in the
menu has it either way, and the phone remembers. The page also offers to install
the Mech Bay, once, and in the menu after that: on Android it downloads
[the app](#the-mech-bay-on-an-android-phone), when the server has it; on an
iPhone it says how to put the page on the home screen, where it opens without
Safari's bars.

## BattleTech 3.0

![The launcher's BattleTech 3.0 page](screenshots/launcher-bt3.jpg)

The 1990s cockpit's game, run from its own firmware. On the launcher's
**BattleTech 3.0** tab, pick a pilot, a 'Mech and its paint, then the battle:

| Setting | |
|---|---|
| Map, time of day | the release's scenarios; day, dusk or night |
| Other PCs | cockpits on other PCs that join this battle |
| CPU pilots, their 'Mechs | up to seven computer-flown pods |
| Start | at the map's drop points, or in a ring on open ground |
| Destroyed | drop in again after 10 or 20 seconds, or out of the battle |
| Damage | each hit as the game made it, twice that (the default) or three times |
| CPU skill | rookie (stands and trades fire, slow to react), regular (the default: strafes, leads) or veteran (sharpest aim, quickest trigger) |
| Heat | off (the default), or on: the game's own heat - see below |
| Keypad | off (the default), or on: the number keys are the pod's keypad |
| Time limit | none, or a length; the match ends with its result on every screen |

**Drop in** starts it: your 'Mech drops from the bay, and the controls take
hold once it lands.

![BattleTech 3.0: the main view, with the strip of weapons below](screenshots/bt3-fight.jpg)

The main view is the pod's own. Under it, the **strip**: the message line, the
throttle, each weapon with its charge bar and which trigger groups fire it,
engine status, and a short-range radar.

**Aim with the crosshair.** When it lies on a 'Mech the reticle animates and
its range shows beside it; that 'Mech is your target. Lasers and the other
direct-fire weapons hit only a target under the crosshair - where on it (a
leg, an arm, the torso, front or rear) is where they land - and missiles home
on it. Fired at nothing, shots fly straight and fall short. A 'Mech behind
a building is not a target: the crosshair finds the wall first, so there is
no lock through it, and cover works for the CPU pilots and for you.

| Keyboard | Xbox controller | |
|---|---|---|
| W / S, X | left stick up: centred closed, all the way forward full | throttle up and down; X closes it |
| B | left stick down: as far as pulled, in reverse | reverse, held: the 'Mech walks backward |
| A / D | left / right trigger | the pedals: turn, as far as pressed |
| | right stick | the stick: across twists the torso, up and down tips it |
| Space, F, G | X, A, B | fire trigger group 1, 2, 3 (Enter: all three) |
| Q / E, C | D-pad left / right, right stick click | twist the torso left, right; C centres it |
| R / V | D-pad up / down | look up, down |
| Z, + / - | RB / LB | zoom in / out |
| T | Y | select a target |
| L | left stick click | searchlight |
| F1 F2 F3 F4 | Back: the next page | radar pages: sector, map, damage, contacts |
| 0-9 | Start: types it | the keypad, for the override code (with **Keypad** on) |

On the controller the right stick aims gently near the middle and quickly at
its ends; `[pad] stick_invert = 1` in `battletech.ini` turns its up and down
round. Start types the heat override code while a shutdown counts down.

Any USB controller can be bound instead on **BattleTech 3.0 > Controls**, and
the pod's own throttle, stick and pedals boards are found by name.

| | | |
|---|---|---|
| ![SECTOR](screenshots/bt3-radar-sector.png) | ![MAP](screenshots/bt3-radar-map.png) | ![DAMAGE](screenshots/bt3-radar-damage.png) |
| **SECTOR**: the radar round you, heading up, with every 'Mech named | **MAP**: the whole battlefield | **DAMAGE**: each hit location and the armour it has left - amber, red, GONE |

The **radar window** stands in for the pod's secondary screen, and its pages
are chosen as the pod's own buttons chose them (00 radar, 04 map, 08 damage).
PgUp and PgDn change the range. A 'Mech dies when its centre torso is gone,
and its pilot ejects: until they drop in again, the radar shows them as
**EJECTED**, dimmed. Meanwhile their screen shows the battle through another
pilot's eyes - whoever destroyed them, if still fighting, else the pilot with
the most kills - with **WATCHING ... DROPPING IN 7** over the top, counting
down; with *Destroyed* set to out of the battle, **OUT OF THE BATTLE -
WATCHING ...** until the match ends. If the 'Mech watched goes down too, the
view moves to one still fighting.

![BattleTech 3.0: a destroyed pilot watching through another's eyes until they drop in again](screenshots/bt3-spectate.jpg) With a time limit, the match ends with **MATCH OVER**, the
winner and every pilot's kills and deaths over the view.

**Heat** is a match option, off by default as the hub had always run it. On,
the game's own heat scale applies: fire too much and the heat climbs; past 12
the message line counts **SHUTDOWN IN n SECONDS** and the 'Mech stops until
**REACTOR RESTARTING**, and past 16 an ammunition bay can catch fire and take
the 'Mech with it. A shutdown can be stopped as on the pod: the message line's
display shows a four-digit **override code** (and the seconds left); type it on
the keypad before the count runs out and it is **SHUTDOWN AVOIDED**. With
**Keypad** on (the BattleTech 3.0 page, off by default) the number keys - the
top row or the number pad - are the pod's keypad. Heat builds after the
trigger is released - a volley keeps heating the 'Mech for some ten seconds -
so ease off early. With heat on, the CPU pilots watch their heat (their pods
report it to the centre): they hold their fire from 4 until it is back down to
1, and type their own override code when a shutdown starts anyway. The
operator's status line shows each 'Mech's heat (`h12`, `!` while a code is
pending).

**The CPU pilots** each pick a target - the nearest, a person counting as half
as far, one already hurt counting for more - and stay on it until it is
destroyed, gone from sight for three seconds or far out of reach. They close
to where every weapon reaches, and fire only when the target is within a
'Mech's half width of their line of fire and they have stopped swinging round.
They aim where the target will be - leading it by its speed - and tip the
torso up to put the crosshair on its torso, and hold fire while a building stands
between. They keep moving - circling
the target with the torso twisted onto it, firing as they go. They walk round a building
that keeps eating their shots, and break off - running and weaving for a few seconds - when they are
badly hurt and under heavy fire.

They also learn each map as it is fought on - the people's matches too: at
what distance each 'Mech lands the most hits, and where 'Mechs keep getting
destroyed (`battletech\learn\<map>.json`; delete it to make them forget).
Regulars and veterans circle their target at their 'Mech's best distance;
veterans steer clear of the deadly spots.

| | |
|---|---|
| ![At close range](screenshots/bt3-view.jpg) | ![The operator's view](screenshots/operator-view.png) |
| close in on a CPU pilot's 'Mech: small lasers and machine guns reach only 150 m | the operator's view from above (`tools/hub.py --console`): every 'Mech, who is down, the hits each has taken |

## Red Planet

![Red Planet: racing through a corridor behind two racers](screenshots/rp-race2.jpg)

Hover-racing on Mars on the same pod and firmware. The **Red Planet** tab picks
a pilot, a racer and its colour, a track, the CPU racers, the control mode and
a time limit. A race opens with the game's own intro - the drop down the mine
shaft - and then the track.

![The intro](screenshots/rp-intro.jpg)

The strip carries Red Planet's own panel: your colour and score, your place
(1ST ... 8TH), the throttle, and the racer's systems - CHUTE, DROP, REARVU,
SLIP and BOOST, with how many of each are left.

| Keyboard | Xbox controller | |
|---|---|---|
| W / S | left stick up | throttle |
| B | left stick down | reverse |
| A / D | triggers, right stick across | steer |
| Up / Down | right stick up and down | nose up and down |
| Space | X | trigger 1: **BOOST** |
| 1 2 3 | Back: the next one | camera views |
| F1 F2 F4 | | radar: sector, map, contacts |

Score comes from speed - the faster, the more - with a catch-up bonus for
whoever is far behind; a wreck costs 500 and wrecking someone earns 500.
Places follow score, then scoring zones passed, then distance.
Every bump costs points too, more the faster it is met.

**The red doors.** Big two-leaf doors stand across the way on every track. They
slide open and shut without a pause, ten seconds each way, the same for every
racer: shut, or nearly, they are a wall. Slow down and go through as they open.

**The CPU racers** follow a planned route through the scoring
zones, slow for bends, steps and doors, and keep to a speed they can stop in
short of the next wall - a bump costs points, and enough of them wreck a racer.
Racers from the Chigger to the Roadblock carry weapons, and the CPU racers use
them: rivet guns on a racer lined up ahead, drills charged and let go when a
racer is under the crosshair, the charge gun on one close behind. Wrecking a
racer earns 500 and costs it 500. Pick an armed racer and the CPU racers get
armed ones of the same weight - Chigger to Roach, Vole to Gator, Ripper to
Roadblock - so they fight back. Spice Rack, Noble Turn, Kiwi's Karma and Racers
Run have ledges only the medium or the heavy racers can jump: there the CPU
racers get those, whatever you drive.

| Weapon | Racers | |
|---|---|---|
| rivet guns (light, medium, heavy) | Chigger, Roach, Grunt, Gator, Spitter | hold the trigger: a burst every tenth of a second |
| drills | Skeeter, Vole, Battle Barge, Mantis, Roadblock | hold to charge (full at 4 s), let go with a racer under the crosshair |
| charge gun | Flea, Ripper | leaves a charge for 3 s that bursts on a racer within 10 m |

Every racer also carries two chutes (three on the Lepton), a brake for after a boost.

**The CPU racers drive a racing line.** For each track the center works out a
way round from the track's own walls, floors, ramps and decks, and rounds it off
into a line with a speed for every bend, for each racer's grip. They hug the
ground, where a racer is fastest, brake before a bend, time the doors to come
through with them open, jump a step or duck under a lintel, and ride up a slanted
wall to a ledge too high to jump. They keep to the right where the track runs both
ways, pass a slower racer on its free side, and
one that is wrecked comes back on the line near the place. The first race on a
track takes up to a minute longer to start while the line is worked out; it is kept
(`redplanet\lines`) for the next.

**They learn, too.** Every race - theirs and yours - is watched in 10 m patches,
and kept (`redplanet\learn\<track>.json`): where racers keep getting hurt, the
CPU racers from Regular up go slower. **CPU skill** sets how hard they drive:

| CPU skill | |
|---|---|
| Rookie | a slow, wandering drive - about a quarter of top speed, bends taken gently - and never fires; eases off when ahead of three quarters of the best person's score |
| Regular | under half of top speed, a little off the line; fires its weapons; eases off when just behind the best person |
| Veteran | three quarters of top speed and most of its grip; goes for people first |
| Extreme | flat out, all the grip it has; with a weapon it hunts a person near and ahead and fires on a looser line |

Delete a track's file in `learn` to make it forget.

| | | |
|---|---|---|
| ![SECTOR](screenshots/rp-radar-sector.png) | ![CONTACTS](screenshots/rp-radar-contacts.png) | ![RACE OVER](screenshots/rp-results.jpg) |
| the track round you and every racer, named | every racer, their vehicle, range and bearing | the result when the time runs out |

![Red Planet: the canals](screenshots/rp-race.jpg)

## Firestorm

![Firestorm's main view: a target in the reticle](screenshots/firestorm-view.jpg)

VWE's MechWarrior 4 build for the Tesla II pod, unchanged, with the shim
standing in for the pod's three graphics cards. A Tesla centre ran it from an
operator **console**; the pods joined the console's match. Here the console
and the pod can be one PC or several (**Cab & screens > This PC** sets the
role), and **Play > Firestorm** starts it; a **test match** runs one end to end
on this PC by itself.

The pod's main view, its five MFDs and the radar each get a window or a screen
of their own; the MFDs can go to real MFD boards and the pod's plasma sign to
its own. The controls are the pod's: its throttle, stick and pedals boards, or
anything mapped on **Cab & screens > Cockpit controls**.

![The match console](screenshots/launcher-match.jpg)

**Play > Match** replaces the operator's work on the game's own console:
choose pilots from the roster (their primary 'Mechs come with them), fill the
rest with bots in one click, choose the game mode, map and conditions, then
**LOAD** and **LAUNCH**. It drives the game's console underneath, which keeps
doing the networking.

## BattleTech: Ultimate

![Ultimate's main view, drawn by Direct3D 11](screenshots/ultimate-view.jpg)

Firestorm rebuilt: MechWarrior 4: Mercenaries' arenas ported in from
your own discs (47 missions to Firestorm's 29), and the main view drawn by
Direct3D 11 - sun and light shadows, ambient occlusion, bloom, HD textures,
grass and water, an HD radar. It is played exactly as Firestorm is, from
**Play > Firestorm & Ultimate**; the renderer's options are on **Game
settings**.

![Ultimate: a hit](screenshots/ultimate-combat.jpg)

![A whole centre on one PC: the game's console, the pod's view and its cockpit displays](screenshots/ultimate-centre.jpg)

*A test match on one PC: the game's own console (left), the pod's main view, and
its radar, heat and speed displays below.*

## Red Planet 4

![Red Planet 4: the race, with the pod's five MFDs, radar and plasma sign](screenshots/rp4-race.jpg)

VWE's 2012 Red Planet for the Tesla pods, run as itself with a `dinput8.dll`
that is the pod's controls board, answered from the keyboard and USB
controllers. The **Red Planet 4** tab picks a pilot, a racer, a colour and
badge, a track, the time of day and a time limit, and whether the pod's other
screens - the five MFDs, the radar and the plasma sign - open as windows.
**Race over the network** joins other PCs' races, or waits for a console's.

![The launcher's Red Planet 4 page](screenshots/launcher-rp4.jpg)

The MFDs are the racer's systems: LIFT CUT, SIDE SLIP, HORN, BOOST and CHUTE,
each with its count, and the control mode (NOV, STD, VET, EXP) on MFD 3.

**CPU racers.** The game has none of its own, so in a race from the TeslaTech
console each one is a pod of its own: a hidden copy of the game on the console's
PC, with no window, sound or picture, that a program drives round the track's
racing line. To the pods it is one more racer. Set **CPU racers** (up to seven,
eight racers in all) and **CPU skill** in the race's setup:

| CPU skill | |
|---|---|
| Rookie | up to 30 m/s, bends taken gently |
| Regular | up to 42 m/s |
| Veteran | up to 60 m/s |
| Extreme | flat out |

They slow for bends, ramps and doors, stay low where a racer is fastest, go round a
slower racer, and back off a wall. They drive the light racers, and they do not
fire or hunt anyone. They know eight of the ten tracks: not yet Brewer's Bane or
Paingod's Passage, and the console says so if one is chosen with CPU racers.

## The Mech Bay on an Android phone

<img src="screenshots/android-app.jpg" alt="The Mech Bay's Android app: searching, two bays found, and the sign-in" width="820">

The **Mech Bay** app ([building it](../android/README.md)) finds the bay by
itself. Join the center's Wi-Fi and open it: it asks every address on the
network, a few seconds, and opens the Mech Bay it finds; the next time it goes
straight there. If there are several - the console's, and a launcher's, marked
*Firestorm only* - choose one. **SEARCH** looks again, **Address** takes one
typed in, and the phone's back button leads from the bay to the search. The app
fills the screen: a swipe from the edge shows the phone's bars for a moment. The
sign-in is laid out as the search, with the radar in the same place.

Phones get it from the Mech Bay's own page, which offers it to an Android phone:
put `MechBay.apk` in `launcher/mechbay/` on the PC that serves the bay. Android
asks once to allow installing from the browser.

## The TeslaTech console

![The console: choosing a game, four pods awaiting setup](screenshots/console-home.jpg)

In a center, the console PC and four pod PCs boot straight into TeslaTech. The
operator works at the console and the pods follow it. The screens look like the
pod games' own operator console: steel plates, black wells, and at the bottom
the **Center information** box, which says what the console is doing and what a
button is for, beside the buttons for the other pages. The large striped button
is always the page's next step.

**1. Choose the game.** **Games** lists the five; one game runs across every
pod. Choose it and press **SELECT**, then **SET UP**. Choosing Firestorm or
Ultimate starts the game on every pod in service, behind its splash, and the
game's console with it - so choose the game first and then seat the pilots: the
match is ready a few seconds after it is sent, the first one after power-on
too. **No Game** puts the pods back to idle.

![Setting up a match](screenshots/console-setup.jpg)

**2. Set up the match.** A line per pod on the left. Type to find a pilot in
the roster - their primary 'Mech or racer fills in by itself - or type a
guest's name; every field can still be changed, and **R** picks a 'Mech or
racer at random (**Pick Mechs** / **Pick Racers** does it for everyone). An
empty seat's pod stays on its splash screen. In Firestorm and Ultimate the
skins and decals are the game's own, a team game gives each pilot a team
instead, and below the pods up to eight **bots** each have a skill and a 'Mech.
On the right, **Mission** has the map or track, the length and the conditions,
and **Options** the rest (heat, friendly fire, splash damage, limited ammo, or
the CPU pilots and racers of the hub games and Red Planet 4, and damage). **Default** puts the game's own settings
back; **Recall** brings back the last match's.

**3. Load it, and launch.** **LOAD** hands each pod its pilot; the pods load
the game and report in, and the button becomes **LAUNCH** once all are ready.
If a pod does not start, the box says which, and **TRY AGAIN** sends it again.

![A match running](screenshots/console-match.jpg)

During the match: the players, the time left and a log, and **END MATCH**,
which asks first. The hub games and Red Planet 4 show their scores live;
Firestorm's and Ultimate's come in when the match ends.

![The results](screenshots/console-results.jpg)

**4. Afterwards.** The results go to the pilots server (or wait for it, if it
is offline) and each pod's plasma sign keeps its pilot's place and score.
Choose a player to see their receipt, and **Print Receipt** prints it. **PLAY
AGAIN** loads the same match; **Change Setup** goes back to it first.

![The spectator screen](screenshots/console-spectator.jpg)

The console's second monitor is the **spectator screen**: the next game
between matches; the lineup, the countdown, live standings, a map from above
and a pilot's own view while one runs.

![The pods page](screenshots/console-pods.jpg)

**Pods** is each pod's health and its tools: identify it (its screens light
up), its status and volume, settings, test pictures on its screens, a live view
of its controls, its log, take it out of service, restart its program or its
PC. Anything that restarts asks first. There is no shut down: the pods are
switched off at the power, and start by themselves when it comes back. A pod's
settings include *Ultimate's look*: **Fast** (the default, for the pods' 1 GB
cards), **Sun shadows**, **Sun shadows and ambient occlusion**, **Full** (the
release's look at the screen's size: about 30-40 fps on the pods' cards), or
**Strong card** (the release's own, twice the size).

![The settings](screenshots/console-settings.jpg)

**Settings** holds the number of pods, the spectator camera, the pilots
server's state, the center's volume and each pod's, the receipt printer, and
updates, which come on a USB stick and are pushed to the pods. Ctrl+Alt+Shift+F12 opens the
service menu: restart the console, or exit to Windows.
