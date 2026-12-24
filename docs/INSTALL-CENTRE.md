# Installing the centre: pods and console on Windows 10

The centre is its pods - up to 16, the system's limit; four to start - and the
console, on their own switch. Each
one runs Windows 10 and boots straight into TeslaTech, the centre's software
(`teslatech/`, see [TESLATECH-DESIGN.md](TESLATECH-DESIGN.md)). One set-up kit
installs any of them.

Putting a pod into service, screens and boards and a match of each game, is
the checklist in [HARDWARE-DAY.md](HARDWARE-DAY.md).

## The kit

Built on the development PC from the TeslaTech release:

```
bash tools/make-release.sh                      (in the FirestormPlay folder: the release, ..\TeslaTech)
bash teslatech/tools/make-installer.sh          (in battlepod: the kit, ..\TeslaTech-Setup)
```

```
TeslaTech-Setup\
  Install-Pod.cmd        a pod: asks its number (1-16), the account's password, the fixed address
  Install-Console.cmd    the console
  Check-PC.cmd           a report on the PC; changes nothing
  Uninstall.cmd          back to a normal desktop
  README.txt
  TeslaTech\             the release (about 4.6 GB): games, Python, TeslaTech
```

Both builds check every program and library in the release against a clean
Windows 10 (`tools/check-deps.py`): a DLL that is only on the development PC
because a compiler put it there stops the build. (`libiconv-2.dll`, which
SDL3 needs, was one; it ships beside `cockpit.exe` now.)

## Before installing, on each PC

1. **BIOS** (OptiPlex: F2 at power-on): *Power Management > AC Recovery* =
   **Power On**, so the centre's one switch starts everything. *Deep Sleep
   Control* off. No password.
2. **Windows 10 22H2**, 64-bit, Home or Pro, with a local account that will run
   TeslaTech (an administrator; a password is fine, the installer is given it
   for automatic sign-in).
3. **Drivers and updates while it still has internet**: run Windows Update
   until it finds nothing more (it brings the Intel HD graphics driver; for the
   pods' AMD cards later, AMD's driver for that card). A pod's updates are
   switched off by the install - pods have no internet on the centre's network.
4. **Screens and boards plugged in** as they will be used: a pod's main screen,
   the radar (1024x768), the five MFDs and the plasma sign (USB).
5. For installing over the network: Windows' **OpenSSH server**
   (Settings > Apps > Optional features > Add > *OpenSSH Server*, or in an
   administrator PowerShell
   `Add-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0;
   Set-Service sshd -StartupType Automatic; Start-Service sshd`).

## Installing from the kit (USB stick or a copied folder)

On the PC, signed in as the account that will run TeslaTech, double-click
`Install-Pod.cmd` or `Install-Console.cmd` and answer its questions. Then
restart: the PC comes up in TeslaTech.

`Check-PC.cmd` first is worth it: Windows build, graphics driver, every screen,
every serial port (the MFDs and the plasma sign show as USB-SERIAL CH340 and
the like), devices without drivers, network, and how far TeslaTech's set-up
has got.

## Installing over SSH, from the development PC

`teslatech/tools/deploy.sh` does the same from here. Once per PC, let this PC
in with a key (it asks the account's password once; run it with `!` in Claude
Code so the prompt reaches you):

```
bash teslatech/tools/add-key.sh admin@192.168.1.50
```

Then:

```
bash teslatech/tools/deploy.sh admin@192.168.1.50 check                 the PC's report
bash teslatech/tools/deploy.sh admin@192.168.1.50 send                  the kit to C:\TeslaTech-Setup (a tar stream, ~1 min on gigabit)
bash teslatech/tools/deploy.sh admin@192.168.1.50 pod 1                 a dry run: every step it would take
bash teslatech/tools/deploy.sh admin@192.168.1.50 pod 1 -Password pw -Apply
bash teslatech/tools/deploy.sh admin@192.168.1.50 console -Password pw -Apply -Restart
```

Over SSH the install runs as the SSH account, so connect as the account that
will run TeslaTech. Leave out `-Address` while the PCs are on another network
(it gives the centre's adapter a fixed address and ends an SSH session on it).

## What the install does

`teslatech/install/install.ps1` (a dry run unless `-Apply`; a log of each run in
`C:\TeslaTech\data\logs\install-*.log`):

| Step | |
|---|---|
| Checks | administrator, 64-bit Windows 10 1809 or later, 8 GB free, a pod's number |
| Files | the release to `C:\TeslaTech`. Installing again keeps the machine's `data\` and the pilots' profiles, reports and stats |
| DirectPlay | Windows' optional DirectPlay, which Firestorm and Ultimate's MW4 loads |
| Defender | leaves `C:\TeslaTech` alone: the shims hook DirectDraw and DirectInput, and a scan mid-match stutters a game |
| HD pictures (pods) | Ultimate's HD texture pack compressed for the card - `game-combined\d3d11\textures-bc`, BC1/BC3 with mips, a sixth of the card's memory (`texbc.exe`; about 2.5 minutes on an i5-4590 the first time, seconds after) |
| Windows quietened | `tidy-windows.ps1`, below |
| Time zone | `-TimeZone`, Windows' name for it (default `Eastern Standard Time`; `tzutil /l` lists them, `""` leaves it) |
| Pod number | `data\pod.ini`; the console can change it later |
| Kiosk | `setup-kiosk.ps1`: automatic sign-in, TeslaTech as the account's shell (no desktop, no taskbar), no sleep or screen-off, USB and PCIe power saving off, TeslaTech's firewall rules (local subnet only) - its own ports, and each game's programs whatever port they use (the BattleTech 3.0 and Red Planet hubs, Red Planet 4's `rpl4opt`, MW4 and DirectPlay), no Task Manager, Ctrl+Alt+Del with only restart and shut down; nothing of Windows on screen at power-on or off - no boot logo or spinner, no "Welcome", account name or "Shutting down", a black sign-in screen (the PC's own logo, before Windows, is the BIOS's) |
| Name | TT-POD1..16 or TT-CONSOLE (`-KeepName` to leave it) |
| Address | with `-Address auto`: 10.10.0.10 for the console, 10.10.0.(10+N) for pod N - .11 to .26 - no gateway, the network Private (`-Adapter` names the console's centre adapter) |

`tidy-windows.ps1` - every value and service it touches is journalled first
(`data\tidy-undo.json`) so `-Undo` puts it back:

- no Game Bar, game recording or full-screen optimisations (the old DirectDraw
  games run as on Windows 7)
- no crash dialogs left waiting for a click; no system error pop-ups
- no tips, suggestions, Spotlight, suggested apps, first sign-in animation,
  Cortana or web search, notification centre, AutoPlay, system sounds (a USB
  board reconnecting would chime), background apps
- no automatic maintenance, Store updates or delivery-optimisation uploads;
  Windows Update downloads nothing by itself and never restarts while signed
  in (pods: off)
- High performance power plan, no fast startup; 100% display scaling
- stopped: telemetry, indexing, SysMain (kept on a mechanical system disk,
  where its ReadyBoot shortens every start), Xbox services, maps, retail demo,
  geolocation, media sharing, fax, Insider; on pods also printing and Edge's
  updater
- OneDrive removed; Windows' OpenSSH server (if installed) starts with Windows,
  reachable from the local subnet only

## Afterwards

- **Getting to Windows**: on the console, Ctrl+Alt+Shift+F12 opens the service
  menu; "Exit to Windows" starts the desktop for that session. The console's
  service menu does the same for a pod.
- **Undo**: `Uninstall.cmd`, or `install.ps1 -Undo -Apply`: the desktop, the
  settings and services as they were (OneDrive is not reinstalled).
  `C:\TeslaTech` stays.
- **Updates**: a USB stick at the console (TeslaTech's own updates, see the
  design); installing the kit again also works and keeps each PC's data.
- **Graphics card later**: fit it, install its driver; nothing in TeslaTech
  changes. Until then the pods run on the processor's Intel HD graphics:
  Ultimate's D3D11 renderer is the heaviest game there.
