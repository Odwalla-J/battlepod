# Hardware day: one pod, from bare PC to a match

A checklist for putting a pod PC (and the console) into service, in the order
it is easiest to do. Installing the software is [INSTALL-CENTRE.md](INSTALL-CENTRE.md);
playing is [PLAYING.md](PLAYING.md). Tick as you go.

## Decide first: which way up is the radar monitor?

The pod's radar monitor (1024x768, 4:3) stood on its side in the original
pods, and the games do not all agree:

| | Landscape, 1024x768 | On its side, 768x1024 |
|---|---|---|
| BattleTech 3.0, Red Planet | fills it (4:3 page) | fills it (portrait page) |
| Firestorm, Ultimate | upright with bars at the sides, or sideways full size | fills it - drawn for this |
| Red Planet 4 | fills it | letterboxed |

On its side, set Windows' orientation for that monitor to *Portrait*
(Settings > System > Display) and keep the shim's `[radar] rotate = 90`.
Landscape, leave Windows as it is; for Firestorm and Ultimate choose between
`rotate = 90` (upright, bars) and `rotate = 0` (full size, the labels sideways).

## Each pod PC

**The PC**

- [ ] BIOS (F2): *AC Recovery* = Power On, *Deep Sleep Control* off, no password
- [ ] Windows 10 22H2 installed and updated (Windows Update until it finds nothing; it brings the Intel graphics driver; the AMD card's own driver when the card is in)
- [ ] OpenSSH server on, for installing from the development PC (INSTALL-CENTRE.md)

**Plugged in, before installing** - so the report and the pod see it all

- [ ] Main screen on the graphics card's (or Intel's) first output
- [ ] Radar monitor on the second, turned as decided above
- [ ] The five MFD boards and the plasma sign on USB (each shows as a USB-SERIAL CH340 or similar port)
- [ ] The RIO board / controls, the throttle, pedals and stick
- [ ] Speakers or the cockpit's amplifier

**Check, then install**

- [ ] `Check-PC.cmd` (or `deploy.sh HOST check`): Windows build, the graphics driver, two screens at the right sizes, a COM port for each MFD, the sign and the RIO board, no device without a driver
- [ ] `Install-Pod.cmd` - its number (1-16) - or `deploy.sh HOST pod N -Password ... -Apply`
- [ ] Restart: it comes up in the pod's program, no desktop

**MFDs** (the launcher's *Cab & screens* page, on a PC with the launcher; firestorm/README.md)

- [ ] A board fresh from the maker shows as *New board*: *Flash* it with the MFD firmware
- [ ] Tell each board which MFD it is (1-5); it keeps its number through flashing again and through COM port changes
- [ ] Loop the test picture: each MFD shows its own page in its place

**From the console** (Pods screen, that pod's card)

- [ ] The pod is listed with its number and *Online*; no warnings
- [ ] *Identify*: its screens light up - the right pod
- [ ] *Display test*: main screen, radar and MFDs each show their test, the plasma sign its pattern
- [ ] *Input test*: every button and axis registers - throttle, both pedals, stick, triggers, the panel's buttons
- [ ] *Settings*: the plasma sign's port and kind, the RIO board's port, which monitor is which, if not found by themselves
- [ ] Volume: the centre's level and the pod's own

**Calibration** - the games calibrate from what they see each match or race:

- [ ] Red Planet: at the start of a race, move the throttle, pedals and stick through their whole travel once (the racer calibrates each axis from its lowest and highest reading)
- [ ] Firestorm and Ultimate: nothing to do (the shim shows the game the controls at rest as each mission starts); leave the lever closed and feet off the pedals then
- [ ] BattleTech 3.0: to confirm on the day

**A match of each game** (from the console, this pod seated, CPU opponents)

- [ ] BattleTech 3.0: drop in, walk, fire each trigger group, the radar's four pages (SECTOR, MAP, DAMAGE, CONTACTS)
- [ ] Red Planet: the intro, a race, boost, the result
- [ ] Red Planet 4: a race to the end
- [ ] Firestorm: a mission; the MFDs, radar and sign during it, the result
- [ ] Ultimate: the same
- [ ] The pod's plasma sign shows its pilot's place and score at the end; the receipt prints at the console

Write down anything odd: the console's *Log* for that pod, and
`C:\TeslaTech\data\logs` on the pod, hold what it saw.

## The console PC

- [ ] BIOS, Windows and drivers as for a pod
- [ ] Two screens: the console's (touch, if it has one) and the spectator screen
- [ ] The network adapter to the pods' switch named; internet on the other adapter, if any
- [ ] `Install-Console.cmd`, or `deploy.sh HOST console ... -Apply`
- [ ] Settings: how many pods the centre has, the receipt printer, the pilots server
- [ ] A test receipt prints
- [ ] Every pod shows on the Pods screen
