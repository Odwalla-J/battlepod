#!/usr/bin/env python3
"""Firestorm launcher: set up a PC as a pod or the console, and start it.

One window for what was otherwise shim.ini, options.ini and ctcl.ini by hand:
which monitor shows what, the controls and their bindings, frame pacing,
the console's list of pods, and printing. It edits those files in place
(keeping their comments and any key it does not know) and starts the
programs a role needs, the way tools/start-centre.ps1 does.

The window is a small web page served on 127.0.0.1 and shown in an Edge
app window (Edge is part of Windows 10 and 11); nothing outside the
standard library is needed. The server stops when the window closes.

usage: fslauncher.py [--game DIR] [--port N] [--no-window] [--auto]

--auto is how Windows starts it on a centre's PCs (Start with Windows, set
by the first-time setup): the setup itself the first time; after that a pod
runs unattended with no window (podagent.py: the Ready screen, the console's
commands), and the console opens the launcher on its home screen.

--game is the Firestorm folder (MW4.exe, fsrun.exe and the shim's
ddraw.dll); by default the folder this file is in if MW4.exe is there, else
../firestorm-run/MW4 beside the repository.
"""
import argparse
import collections
import ctypes
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
from ctypes import wintypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)        # its own modules (mfdtest.py), in a packaged copy too
import career  # noqa: E402
import bt3  # noqa: E402
import rp  # noqa: E402
import rp4  # noqa: E402
import gpu  # noqa: E402
import podagent  # noqa: E402
import mechbay  # noqa: E402
import console  # noqa: E402
START = int(time.time())
# What the page may borrow from the game folder: its fonts and pictures.
GAME_FILES = re.compile(r"^(hsh/(Mechs/[^/\\]+\.bmp|radar/hud/[^/\\]+\.bmp|fonts/[^/\\]+\.ttf|logo\.bmp|mr_background\.bmp)"
                        r"|profiles/livery/(camo|unit)_\d\d\.png|profiles/portraits/[^/\\]+\.png)$", re.I)
# The console's camo and unit lists (its slot's two numbered lists). Their
# pictures are read off the console by tools/livery.py into profiles\livery.
CAMOS, UNITS = 16, 17
WEB = os.path.join(HERE, "web")
MODES = [(512, 384), (640, 480), (800, 600), (1024, 768), (1280, 1024), (1600, 1200)]
# The game knows only these (MW4.exe 0x426FC2); for any other size the shim
# makes the mission that size and widens the cockpit's view to fit it
# (docs/WIDESCREEN.md). These are offered too, with each monitor's own size.
WIDE = [(1280, 720), (1366, 768), (1600, 900), (1920, 1080), (1920, 1200), (2560, 1080), (2560, 1440)]
# The detail options.ini's [graphics options] holds that the Displays page
# offers: (setting, key, kind, default). As MW4.exe reads them: ShadowMode
# 0 none, 1 simple, 2 articulated (0x50AF20); EffectLOD a distance past
# which effects are not drawn, 0 none (0x4D3C00); the rest on/off.
GFX = [("gfx_shadows", "shadowmode", "int", "2"), ("gfx_effects", "effectlod", "float", "0"),
       ("gfx_culturals", "culturals", "bool", False), ("gfx_antialias", "antialias", "bool", False),
       ("gfx_detailtexture", "detailtexture", "bool", True), ("gfx_fancywater", "fancywater", "bool", True),
       ("gfx_lightmaps", "lightmaps", "bool", True), ("gfx_footsteps", "footsteps", "bool", True),
       ("gfx_movietextures", "movietextures", "bool", True)]


def gfx_get(opts):
    out = {}
    for name, key, kind, default in GFX:
        v = opts.get("graphics options", key, None)
        if kind == "bool":
            out[name] = default if v is None else v.strip().lower() in ("true", "1")
        elif kind == "float":
            try:
                out[name] = str(int(float(v))) if v is not None else default
            except ValueError:
                out[name] = default
        else:
            out[name] = v.strip() if v is not None else default
    return out


def gfx_set(opts, s):
    for name, key, kind, _ in GFX:
        if name not in s:
            continue
        v = s[name]
        if kind == "bool":
            opts.set("graphics options", key, "true" if v else "false")
        elif kind == "float":
            opts.set("graphics options", key, "%f" % float(v or 0))
        else:
            opts.set("graphics options", key, str(int(v)))


# The Renderer card: shim.ini [d3d11] (the shim's Direct3D 11 main view).
D3D11_QUALITY = {"ultra": ("2", "4"), "high": ("1", "4"), "fast": ("1", "1")}
# View distance: the cockpit's far clip (m) and the fog stretched to match ([d3d11] far_clip, fog_scale).
D3D11_VIEW = {"game": (None, None), "far": ("1500", "1.25"), "farther": ("2000", "1.5"), "max": ("3000", "2")}
D3D11_GRASS_RADIUS = ("80", "120", "160")


def ground_sharpen_get(shim):
    """[d3d11] ground_sharpen: 0-120 (percent), in steps of 10."""
    try:
        v = int(shim.get("d3d11", "ground_sharpen", "0"))
    except ValueError:
        v = 0
    return str(max(0, min(120, round(v / 10) * 10)))


def d3d11_get(shim):
    scale, msaa = shim.get("d3d11", "scale", "1"), shim.get("d3d11", "msaa", "4")
    quality = next((q for q, v in D3D11_QUALITY.items() if v == (scale, msaa)), "high")
    return {"d3d11_enable": shim.get("d3d11", "enable", "0") == "1", "d3d11_quality": quality,
            "d3d11_ssao": shim.get("d3d11", "ssao", "1") != "0",
            "d3d11_sun": shim.get("d3d11", "sun_shadows", "1") != "0",
            "d3d11_sunmap": shim.get("d3d11", "sun_method", "screen").strip().lower() == "map",
            "d3d11_bloom": shim.get("d3d11", "bloom", "") not in ("0", "0.0"),
            "d3d11_mlr": shim.get("d3d11", "mlr_replace", "0") == "1",
            "d3d11_grass": shim.get("d3d11", "grass", "0") == "1",
            "d3d11_view": next((k for k, v in D3D11_VIEW.items()
                                if v[0] == (shim.get("d3d11", "far_clip", None) or None)), "game"),
            "d3d11_ground_sharpen": ground_sharpen_get(shim),
            "d3d11_grass_radius": shim.get("d3d11", "grass_radius", "80") if shim.get("d3d11", "grass_radius", "80")
            in D3D11_GRASS_RADIUS else "80",
            "d3d11_water": shim.get("d3d11", "water", "0") == "1",
            "d3d11_radar": shim.get("d3d11", "radar", "0") == "1"}


def d3d11_set(shim, s):
    if "d3d11_enable" not in s:
        return
    scale, msaa = D3D11_QUALITY.get(s.get("d3d11_quality"), D3D11_QUALITY["high"])
    shim.set("d3d11", "enable", "1" if s["d3d11_enable"] else "0")
    shim.set("d3d11", "scale", scale)
    shim.set("d3d11", "msaa", msaa)
    shim.set("d3d11", "d3d7_draws", "0")
    shim.set("d3d11", "ssao", None if s.get("d3d11_ssao", True) else "0")
    shim.set("d3d11", "sun_shadows", None if s.get("d3d11_sun", True) else "0")
    shim.set("d3d11", "sun_method", "map" if s.get("d3d11_sunmap") else None)
    shim.set("d3d11", "bloom", None if s.get("d3d11_bloom", True) else "0")
    # Experimental: the world (MLR's meshes) drawn by the renderer itself, its shadows from them.
    mlr = "1" if s.get("d3d11_mlr") else None
    for key in ("mlr_replace", "mlr_shadows", "mlr_gbuffer"):
        shim.set("d3d11", key, mlr)
    # Grass (new geometry on green ground): needs the world drawn by the renderer.
    shim.set("d3d11", "grass", "1" if mlr and s.get("d3d11_grass") else None)
    # Water (ripples, the ground under it, reflections): with the world drawn by the renderer.
    shim.set("d3d11", "water", "1" if mlr and s.get("d3d11_water") else None)
    # The radar drawn by the renderer too: sharper, smooth lines (its own window).
    shim.set("d3d11", "radar", "1" if s.get("d3d11_radar") else None)
    far, fog = D3D11_VIEW.get(s.get("d3d11_view"), (None, None))
    shim.set("d3d11", "far_clip", far)
    shim.set("d3d11", "fog_scale", fog)
    try:
        gs = max(0, min(120, round(int(s.get("d3d11_ground_sharpen") or 0) / 10) * 10))
    except ValueError:
        gs = 0
    shim.set("d3d11", "ground_sharpen", str(gs) if gs else None)
    r = s.get("d3d11_grass_radius")
    shim.set("d3d11", "grass_radius", r if r in D3D11_GRASS_RADIUS and r != "80" else None)


# The Lighting & effects card: the renderer's own settings ([d3d11] in Ultimate's shim.ini), each written only
# when it differs from the shim's default (r11.c), so a default the shim changes later still reaches it.
# (field, key, kind, the shim's default, the values a list offers)
D3D11_FX = (
    ("fx_scene_lights", "scene_lights", "check", "1", None),
    ("fx_ground_lights", "ground_lights", "check", "1", None),
    ("fx_lookup_shadows", "lookup_shadows", "check", "2", None),   # (2: on, as the shim has it; 3 is a debug tint)
    ("fx_sun_far", "sun_far_range", "list", "1500", ("0", "1000", "1500", "2500")),
    ("fx_searchlight_shadows", "searchlight_shadows", "check", "1", None),
    ("fx_searchlight_count", "searchlight_shadow_count", "list", "4", ("1", "2", "3", "4")),
    ("fx_point_shadows", "point_shadows", "check", "1", None),
    ("fx_blob_shadows", "blob_shadows", "check", "1", None),
    ("fx_street_lamps", "street_lamps", "check", "1", None),
    ("fx_soft_particles", "soft_particles", "list", "3", ("0", "1.5", "3", "6")),
    ("fx_weapon_glow", "weapon_glow", "range", "1.5", (0, 3)),
    ("fx_lod_boost", "lod_boost", "list", "150", ("0", "75", "150", "300")),
    ("fx_sky_ambient", "sky_ambient", "range", "0", (0, 60)),
    ("fx_beams", "beams", "range", "0", (0, 1000)),
    ("fx_lit_windows", "lit_windows", "range", "0", (0, 100)),
)


def _num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def d3d11_fx_get(shim):
    out = {}
    for field, key, kind, default, vals in D3D11_FX:
        v = shim.get("d3d11", key, default)
        if kind == "check":
            out[field] = v.strip() != "0"
        elif kind == "list":
            n = _num(v)
            out[field] = next((x for x in vals if n is not None and float(x) == n), default)
        else:
            n = _num(v)
            n = float(default) if n is None else max(vals[0], min(vals[1], n))
            out[field] = ("%g" % n)
    return out


def d3d11_fx_set(shim, s):
    for field, key, kind, default, vals in D3D11_FX:
        if field not in s:
            continue
        v = s[field]
        if kind == "check":
            v = (default if default != "0" else "1") if v else "0"
        elif kind == "list":
            v = str(v) if str(v) in vals else default
        else:
            n = _num(v)
            v = default if n is None else "%g" % max(vals[0], min(vals[1], n))
        shim.set("d3d11", key, None if _num(v) == _num(default) else v)


def mode_list(monitors, current):
    """[value, label] for the Resolution list: the game's sizes, then wide ones."""
    sizes = list(MODES) + [m for m in WIDE if m not in MODES]
    for m in monitors:
        if (m["w"], m["h"]) not in sizes and 640 <= m["w"] <= 4096 and 480 <= m["h"] <= 4096:
            sizes.append((m["w"], m["h"]))
    try:
        cw, ch = (int(v) for v in current.split("x"))
        if (cw, ch) not in sizes:
            sizes.append((cw, ch))
    except ValueError:
        pass
    native = {(m["w"], m["h"]) for m in monitors}
    out = []
    for w, h in sorted(sizes, key=lambda s: ((s[0], s[1]) not in MODES, s[0], s[1])):
        shape = next((n for n, r in (("4:3", 4 / 3), ("5:4", 1.25), ("16:9", 16 / 9), ("16:10", 1.6),
                                     ("21:9", 2560 / 1080)) if abs(w / h - r) < 0.02), "%.2f:1" % (w / h))
        out.append(["%dx%d" % (w, h), "%d x %d  %s%s" % (w, h, shape, ", monitor" if (w, h) in native else "")])
    return out

# The pod's analog controls a USB controller's axis can be ([joy] in shim.ini),
# with the shim's defaults: the cockpit's own controllers (firmware/rp2040-controls).
JOY_AXES = {"throttle": "Firestorm Throttle.X", "pedal_left": "Firestorm Pedals.X", "pedal_right": "Firestorm Pedals.Y",
            "stick_x": "Firestorm Stick.X", "stick_y": "Firestorm Stick.Y"}
JOY_BINDS = {"fire1": "Firestorm Stick.B1", "fire2": "Firestorm Stick.B2", "fire3": "Firestorm Stick.B3",
             "button4": "Firestorm Stick.B4", "hat_up": "Firestorm Stick.HatUp", "hat_down": "Firestorm Stick.HatDown",
             "hat_left": "Firestorm Stick.HatLeft", "hat_right": "Firestorm Stick.HatRight",
             "throttle_button": "Firestorm Throttle.B1", "panic": "Firestorm Throttle.B2"}


def joy_get(shim, key, default):
    v = shim.get("joy", key, default)
    return "" if v.strip().lower() == "none" else v


def joy_set(shim, key, value, default):
    """None when it is the default (the key goes), "none" to turn a default off."""
    value = (value or "").strip()
    shim.set("joy", key, None if value == default else value or "none")

# Cockpit actions the shim binds ([keys] / [pad] / [joy]), with its defaults.
ACTIONS = [
    ("throttle_up", "Throttle up", "R", "none"),
    ("throttle_down", "Throttle down", "F", "none"),
    ("throttle_full", "Throttle full", "none", "DUp"),
    ("throttle_zero", "Throttle stop", "none", "DDown"),
    ("pedal_left", "Turn left (pedal)", "A", "none"),
    ("pedal_right", "Turn right (pedal)", "D", "none"),
    ("twist_left", "Torso twist left", "J", "none"),
    ("twist_right", "Torso twist right", "L", "none"),
    ("aim_up", "Aim up", "I", "none"),
    ("aim_down", "Aim down", "K", "none"),
    ("fire1", "Fire group 1", "Space 1", "RT"),
    ("fire2", "Fire group 2", "2", "LT"),
    ("fire3", "Fire group 3", "3", "RB"),
    ("fire_all", "Fire all groups", "4 Backslash", "A"),
    ("throttle_button", "Throttle button", "F11", "LB"),
    ("panic", "Panic button", "F12", "none"),
    ("mfd_prev", "Select previous MFD", "F9", "DLeft"),
    ("mfd_next", "Select next MFD", "F10", "DRight"),
    ("mouse", "Free / capture mouse", "ScrollLock", "none"),
    ("hat_up", "Hat forward (look down)", "Up", "none"),
    ("hat_down", "Hat back (look behind)", "Down", "none"),
    ("hat_left", "Hat left (look left)", "Left", "none"),
    ("hat_right", "Hat right (look right)", "Right", "none"),
    ("button4", "Stick button 4 (unused by the game)", "none", "none"),
]
PAD_BUTTONS = ["none", "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start",
               "LS", "RS", "DUp", "DDown", "DLeft", "DRight"]
# The cockpit's windows: shim.ini section, title, the game's own size.
WINDOWS = [("mfd1", "MFD 1", 320, 240), ("mfd2", "MFD 2", 320, 240), ("mfd3", "MFD 3", 320, 240),
           ("mfd4", "MFD 4", 320, 240), ("mfd5", "MFD 5", 320, 240), ("radar", "Radar", 640, 480),
           ("plasma", "Plasma sign", 768, 192), ("mfd_wall", "MFD wall", 1600, 240)]
MFD_WINDOWS = ("mfd1", "mfd2", "mfd3", "mfd4", "mfd5", "mfd_wall")
PLASMA_WIDTHS = ("112", "128")  # the sign's dots across: the game's own, an LED matrix's (shim.ini [plasma] width)
PLASMA_ID = (0x1209, 0x0004)    # the LED sign's board, firmware/rp2040-plasma (shim.ini [plasma] device)


# ------------------------------------------------------------ ini files
class Ini:
    """An ini file edited in place: lines kept, keys updated or added."""

    def __init__(self, path):
        self.path = path
        self.lines = []
        if os.path.exists(path):
            with open(path, encoding="latin-1") as f:
                self.lines = f.read().splitlines()

    def _find(self, sec):
        """(header index, end index) of the first [sec], or None."""
        start = None
        for i, l in enumerate(self.lines):
            m = re.match(r"\s*\[(.+?)\]", l)
            if m:
                if start is not None:
                    return start, i
                if m.group(1).strip().lower() == sec.lower():
                    start = i
        return (start, len(self.lines)) if start is not None else None

    def get(self, sec, key, default=None):
        r = self._find(sec)
        if not r:
            return default
        for l in self.lines[r[0] + 1:r[1]]:
            m = re.match(r"\s*([^;#=\s][^=]*?)\s*=\s*(.*)$", l)
            if m and m.group(1).lower() == key.lower():
                return m.group(2).strip()
        return default

    def items(self, sec):
        r = self._find(sec)
        out = []
        if r:
            for l in self.lines[r[0] + 1:r[1]]:
                m = re.match(r"\s*([^;#=\s][^=]*?)\s*=\s*(.*)$", l)
                if m:
                    out.append((m.group(1), m.group(2).strip()))
        return out

    def set(self, sec, key, value):
        """Set sec.key; value None removes it."""
        r = self._find(sec)
        if not r:
            if value is None:
                return
            if self.lines and self.lines[-1].strip():
                self.lines.append("")
            self.lines += ["[%s]" % sec, "%s=%s" % (key, value)]
            return
        for i in range(r[0] + 1, r[1]):
            m = re.match(r"\s*([^;#=\s][^=]*?)\s*=", self.lines[i])
            if m and m.group(1).lower() == key.lower():
                if value is None:
                    del self.lines[i]
                else:
                    self.lines[i] = "%s=%s" % (key, value)
                return
        if value is None:
            return
        end = r[1]
        while end > r[0] + 1 and not self.lines[end - 1].strip():
            end -= 1
        self.lines.insert(end, "%s=%s" % (key, value))

    def replace_section(self, sec, pairs):
        r = self._find(sec)
        body = ["%s=%s" % kv for kv in pairs]
        if r:
            self.lines[r[0] + 1:r[1]] = body + ([""] if r[1] < len(self.lines) else [])
        else:
            self.lines += ["[%s]" % sec] + body

    def save(self):
        if os.path.exists(self.path):
            shutil.copyfile(self.path, self.path + ".bak")
        with open(self.path, "w", encoding="latin-1", newline="\r\n") as f:
            f.write("\n".join(self.lines).rstrip("\n") + "\n")


# ------------------------------------------------------------ the PC
def monitors():
    """Monitors as the shim numbers them: 1 the primary, then the rest."""
    user32 = ctypes.windll.user32

    class MONITORINFOEX(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT), ("rcWork", wintypes.RECT),
                    ("dwFlags", wintypes.DWORD), ("szDevice", ctypes.c_wchar * 32)]

    found = []
    PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMONITOR, wintypes.HDC,
                              ctypes.POINTER(wintypes.RECT), wintypes.LPARAM)

    def cb(hm, dc, r, lp):
        mi = MONITORINFOEX()
        mi.cbSize = ctypes.sizeof(mi)
        user32.GetMonitorInfoW(wintypes.HMONITOR(hm), ctypes.byref(mi))  # a handle may not fit a C int
        m, w = mi.rcMonitor, mi.rcWork
        found.append({"primary": bool(mi.dwFlags & 1), "device": mi.szDevice,
                      "x": m.left, "y": m.top, "w": m.right - m.left, "h": m.bottom - m.top,
                      "work": [w.left, w.top, w.right - w.left, w.bottom - w.top]})
        return True

    user32.SetProcessDPIAware()
    user32.EnumDisplayMonitors(None, None, PROC(cb), 0)
    found.sort(key=lambda m: not m["primary"])          # stable: the rest keep Windows' order
    for i, m in enumerate(found):
        m["n"] = i + 1
    return found


def pads():
    """Which XInput pads are connected."""
    for dll in ("xinput1_4", "xinput1_3", "xinput9_1_0"):
        try:
            x = getattr(ctypes.windll, dll)
            break
        except OSError:
            x = None
    if not x:
        return []
    state = (ctypes.c_byte * 16)()
    return [i for i in range(4) if x.XInputGetState(i, ctypes.byref(state)) == 0]


class JOYCAPSA(ctypes.Structure):
    _fields_ = [("wMid", wintypes.WORD), ("wPid", wintypes.WORD), ("szPname", ctypes.c_char * 32)] + \
               [(n, wintypes.UINT) for n in ("wXmin", "wXmax", "wYmin", "wYmax", "wZmin", "wZmax", "wNumButtons",
                                             "wPeriodMin", "wPeriodMax", "wRmin", "wRmax", "wUmin", "wUmax",
                                             "wVmin", "wVmax", "wCaps", "wMaxAxes", "wNumAxes", "wMaxButtons")] + \
               [("szRegKey", ctypes.c_char * 32), ("szOEMVxD", ctypes.c_char * 260)]


class JOYINFOEX(ctypes.Structure):
    _fields_ = [(n, wintypes.DWORD) for n in ("dwSize", "dwFlags", "dwXpos", "dwYpos", "dwZpos", "dwRpos",
                                              "dwUpos", "dwVpos", "dwButtons", "dwButtonNumber", "dwPOV",
                                              "dwReserved1", "dwReserved2")]


def joy_name(vid, pid, n):
    """The name Windows shows for a controller (its OEMName), as the shim reads it."""
    import winreg
    key = r"System\CurrentControlSet\Control\MediaProperties\PrivateProperties\Joystick\OEM\VID_%04X&PID_%04X" % (vid, pid)
    for root in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
        try:
            with winreg.OpenKey(root, key) as k:
                return winreg.QueryValueEx(k, "OEMName")[0]
        except OSError:
            pass
    return "controller %d" % n


def joysticks():
    """USB controllers as the shim's [joy] sees them (winmm): number, USB ids,
    name, and each axis from 0 to 1000, the buttons held, the hat."""
    try:
        w = ctypes.windll.winmm
    except OSError:
        return []
    out = []
    for i in range(min(w.joyGetNumDevs(), 16)):
        c, st = JOYCAPSA(), JOYINFOEX()
        st.dwSize, st.dwFlags = ctypes.sizeof(st), 0xFF          # JOY_RETURNALL
        if w.joyGetDevCapsA(i, ctypes.byref(c), ctypes.sizeof(c)) or w.joyGetPosEx(i, ctypes.byref(st)):
            continue
        axes = {}
        for n, lo, hi, v in (("X", c.wXmin, c.wXmax, st.dwXpos), ("Y", c.wYmin, c.wYmax, st.dwYpos),
                             ("Z", c.wZmin, c.wZmax, st.dwZpos), ("R", c.wRmin, c.wRmax, st.dwRpos),
                             ("U", c.wUmin, c.wUmax, st.dwUpos), ("V", c.wVmin, c.wVmax, st.dwVpos)):
            if len(axes) < c.wNumAxes and hi > lo:
                axes[n] = max(0, min(1000, (v - lo) * 1000 // (hi - lo)))
        out.append({"n": i, "ids": "%04X:%04X" % (c.wMid, c.wPid), "name": joy_name(c.wMid, c.wPid, i),
                    "axes": axes, "buttons": [b + 1 for b in range(min(c.wNumButtons, 32)) if st.dwButtons >> b & 1],
                    "nbuttons": c.wNumButtons, "hat": st.dwPOV if (c.wCaps & 0x10) and st.dwPOV < 36000 else None,
                    "has_hat": bool(c.wCaps & 0x10)})
    return out


def local_addresses():
    try:
        return sorted({a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)})
    except OSError:
        return []


# The pod on a PC that is also the console. MW4 and Launcher.exe skip a
# [teslas] entry at the PC's own address (that is "me", not a pod) and refuse
# 127.0.0.1, so with only that entry they stop on "no valid tesla infos!!!".
# Another loopback address still reaches this PC's pod and is neither.
LOCAL_POD = "127.0.0.2"


def on_this_pc(ip):
    return ip.startswith("127.") or ip.lower() == "localhost" or ip in local_addresses()


def heal_teslas(ctcl, both):
    """Put [teslas] in the form MW4 reads, in place; what it changed.

    Each entry becomes ip=name, ip (a bare address or one without its name
    counts for nothing to the game), and on a PC that is both console and
    pod, this PC's own pod goes under LOCAL_POD whatever address it was
    listed by - once."""
    r = ctcl._find("teslas")
    if not r:
        return []
    fixed, seen, n = [], set(), 0
    out = []
    for l in ctcl.lines[r[0] + 1:r[1]]:
        m = re.match(r"\s*([#*]?)\s*([0-9A-Za-z_.-]+)\s*(?:=(.*))?$", l)
        if not m:                                 # blank lines and ; comments
            out.append(l)
            continue
        mark, ip, val = m.group(1), m.group(2), m.group(3)
        n += 1
        name = (val or "").split(",")[0].strip()
        moved = both and on_this_pc(ip) and ip != LOCAL_POD
        if moved:
            fixed.append("this PC's pod (%s, was %s)" % (LOCAL_POD, ip))
            ip = LOCAL_POD
        if ip in seen:
            fixed.append("a second entry for %s (dropped)" % ip)
            continue
        seen.add(ip)
        broken = val is None or "," not in val or not name
        if broken:
            fixed.append("the entry for %s (it needs name, address)" % ip)
        out.append("%s%s=%s, %s" % (mark, ip, name or "Pilot%d" % n, ip) if moved or broken else l)
    if fixed:
        ctcl.lines[r[0] + 1:r[1]] = out
    return fixed


def game_teslas(ctcl):
    """The [teslas] entries the console's MW4 will take, as it judges them:
    on, an address, not 127.0.0.1, not this PC's (gethostbyname's, its "me")
    and with a name and an address after the =."""
    try:
        me = socket.gethostbyname(socket.gethostname())
    except OSError:
        me = "127.0.0.1"
    out = []
    for k, v in ctcl.items("teslas"):
        ip, name = k.lstrip("*"), v.split(",")[0].strip()
        if k.startswith("#") or ip in ("0.0.0.0", "127.0.0.1", "255.255.255.255", me) or "," not in v or not name:
            continue
        try:
            socket.inet_aton(ip)
        except OSError:
            continue
        if v.split(",", 1)[1].strip():
            out.append(ip)
    return out


_procs = {"at": 0.0, "list": []}
_procs_lock = threading.Lock()


def processes(fresh=False):
    """The centre's programs that are running, with their command lines - asked of Windows at most every
    1.5 s (each asking starts PowerShell for a third of a second, and several pollers ask while the
    game runs on the same PC)."""
    with _procs_lock:
        if not fresh and time.time() - _procs["at"] < 1.5:
            return [dict(p) for p in _procs["list"]]
        out = _processes()
        _procs["at"], _procs["list"] = time.time(), out
        return [dict(p) for p in out]


def _processes():
    ps = ("Get-CimInstance Win32_Process -Filter \"Name='MW4.exe' or Name='Launcher.exe' or "
          "Name='mw4print.exe' or ((Name='python.exe' or Name='pythonw.exe') and CommandLine like '%bridge.py%')\" | Select-Object ProcessId,Name,CommandLine | "
          "ConvertTo-Json -Compress")
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                             timeout=15, creationflags=0x08000000).stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        return []
    if not out:
        return []
    data = json.loads(out)
    data = data if isinstance(data, list) else [data]
    res = []
    for p in data:
        cl = p.get("CommandLine") or ""
        role = {"Launcher.exe": "pod launcher", "mw4print.exe": "report printer", "fsrun.exe": "starter"}.get(p["Name"])
        if p["Name"].lower().startswith("python"):
            role = "MFD bridge"
        if p["Name"] == "MW4.exe":
            m = re.search(r"-ctcltype (\d)", cl)
            role = {"1": "console", "2": "pod", "3": "camera"}.get(m.group(1) if m else "", "game")
        res.append({"pid": p["ProcessId"], "name": p["Name"], "role": role})
    return res


def startup_link():
    return os.path.join(os.environ.get("APPDATA", HERE), "Microsoft", "Windows", "Start Menu", "Programs",
                        "Startup", "BattleTech Centre.lnk")


def arrange_windows(mon, layout, rotate, sign_w=128):
    """The cockpit's screens on one monitor, as the Displays page's Arrange
    does (app.js arrange()): the five MFDs (or the wall) along the top, the
    radar below, the plasma sign beside it. Borderless."""
    x, y, w, h = mon["work"] if mon.get("work") else (mon["x"], mon["y"], mon["w"], mon["h"])
    out = {}
    cw = w // 5
    ch = cw * 3 // 4
    if ch > h / 2:
        ch = h // 2
        cw = ch * 4 // 3
    if layout == "wall":
        out["mfd_wall"] = {"x": x, "y": y, "w": cw * 5, "h": ch, "borderless": "1"}
    else:
        for i in range(5):
            out["mfd%d" % (i + 1)] = {"x": x + i * cw, "y": y, "w": cw, "h": ch, "borderless": "1"}
    rh = h - ch
    if rotate in ("90", "270"):
        rw, rhh = rh * 3 // 4, rh
    else:
        rhh, rw = rh, rh * 4 // 3
        if rw > w / 2:
            rw = w // 2
            rhh = rw * 3 // 4
    out["radar"] = {"x": x, "y": y + ch, "w": rw, "h": rhh, "borderless": "1"}
    pw = min(w - rw, 1344)
    out["plasma"] = {"x": x + rw, "y": y + ch, "w": pw, "h": pw * 32 // sign_w, "borderless": "1"}
    return {k: {kk: str(vv) for kk, vv in v.items()} for k, v in out.items()}


def process_alive(pid):
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x00100000, False, pid)          # SYNCHRONIZE
    if not h:
        return False
    try:
        return k.WaitForSingleObject(h, 0) == 0x102     # WAIT_TIMEOUT: still running
    finally:
        k.CloseHandle(h)


def wait_process(pid):
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x00100000, False, pid)
    if h:
        k.WaitForSingleObject(h, 0xFFFFFFFF)
        k.CloseHandle(h)


# The console's shim closes on WM_CLOSE with this, without asking its
# operator first (ddraw.c, CONSOLE_CLOSE_NOW).
CONSOLE_CLOSE_NOW = 0x4346


def serving(pod):
    """A pod (as PodDirectory lists it) in service: it plays the console's game."""
    return podagent.pod_mode(pod.get("mode")) == "auto"


def close_process(pid, grace=6, wparam=0):
    """Ask a program's windows to close, as their own close button would,
    and end it if it has not after a few seconds."""
    u = ctypes.windll.user32
    proto = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cb(hw, lp):
        p = wintypes.DWORD()
        u.GetWindowThreadProcessId(hw, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(hw):
            u.PostMessageW(hw, 0x0010, wparam, 0)       # WM_CLOSE
        return True
    u.EnumWindows(proto(cb), 0)
    until = time.time() + grace
    while time.time() < until and process_alive(pid):
        time.sleep(0.25)
    if process_alive(pid):
        subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True, creationflags=0x08000000)


def bring_forward(title):
    """The launcher's window in front again (Edge's, by its page's title)."""
    u = ctypes.windll.user32
    proto = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    found = []

    def cb(hw, lp):
        n = u.GetWindowTextLengthW(hw)
        if n and u.IsWindowVisible(hw):
            b = ctypes.create_unicode_buffer(n + 1)
            u.GetWindowTextW(hw, b, n + 1)
            if b.value.startswith(title):
                found.append(hw)
        return True
    u.EnumWindows(proto(cb), 0)
    for hw in found[:1]:
        u.keybd_event(0x12, 0, 0, 0)                     # an Alt tap: Windows then lets this take the front
        u.keybd_event(0x12, 0, 2, 0)
        if u.IsIconic(hw):
            u.ShowWindow(hw, 9)                         # SW_RESTORE
        u.SetForegroundWindow(hw)


def main_window(pid):
    """A process's largest visible top-level window and its rect, or (None, None)."""
    u = ctypes.windll.user32
    proto = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    best = [None, None, 0]

    def cb(hw, lp):
        owner = wintypes.DWORD()
        u.GetWindowThreadProcessId(hw, ctypes.byref(owner))
        if owner.value == pid and u.IsWindowVisible(hw):
            r = wintypes.RECT()
            u.GetWindowRect(hw, ctypes.byref(r))
            area = max(0, r.right - r.left) * max(0, r.bottom - r.top)
            if area > best[2]:
                best[:] = [hw, (r.left, r.top, r.right, r.bottom), area]
        return True
    u.EnumWindows(proto(cb), 0)
    return best[0], best[1]


def fg_pid():
    """The process whose window is in front."""
    p = wintypes.DWORD()
    ctypes.windll.user32.GetWindowThreadProcessId(ctypes.windll.user32.GetForegroundWindow(), ctypes.byref(p))
    return p.value


def topmost(hw):
    return bool(ctypes.windll.user32.GetWindowLongW(hw, -20) & 0x8)   # GWL_EXSTYLE, WS_EX_TOPMOST


def window_in_front(hw, behind=None):
    """hw in front and focused; `behind` (a full-screen window, perhaps
    topmost) sent to the back first so it cannot cover hw."""
    u = ctypes.windll.user32
    u.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                               ctypes.c_int, wintypes.UINT]
    flags = 0x0001 | 0x0002 | 0x0010                    # SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE
    if behind:
        u.SetWindowPos(behind, wintypes.HWND(-2), 0, 0, 0, 0, flags)   # HWND_NOTOPMOST
        u.SetWindowPos(behind, wintypes.HWND(1), 0, 0, 0, 0, flags)    # HWND_BOTTOM
    if u.IsIconic(hw):
        u.ShowWindow(hw, 9)                              # SW_RESTORE
    # Windows lets a background process take the front only while Alt is
    # held: hold it (by scan code, as tools\desk.py does) across the call.
    u.keybd_event(0x12, 0x38, 0, 0)
    u.SetWindowPos(hw, wintypes.HWND(0), 0, 0, 0, 0, 0x0001 | 0x0002)  # HWND_TOP
    u.BringWindowToTop(hw)
    u.SetForegroundWindow(hw)
    u.keybd_event(0x12, 0x38, 2, 0)


def clicked_in(hw, box):
    """A left click (button down now, up last time asked) inside box - client
    coordinates of hw, scaled from the game's 800x600 - is under way."""
    u = ctypes.windll.user32
    if not u.GetAsyncKeyState(0x01) & 0x8000:            # VK_LBUTTON
        return False
    pt, r = wintypes.POINT(), wintypes.RECT()
    u.GetCursorPos(ctypes.byref(pt))
    u.ScreenToClient(hw, ctypes.byref(pt))
    u.GetClientRect(hw, ctypes.byref(r))
    if r.right <= 0 or r.bottom <= 0:
        return False
    x, y = pt.x * 800 / r.right, pt.y * 600 / r.bottom
    return box[0] <= x <= box[2] and box[1] <= y <= box[3]


def overlaps(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


# ------------------------------------------------------------ editions
# BattleTech: Firestorm is the game folder this launcher runs from. BattleTech:
# Ultimate is the same game with the MechWarrior 4: Mercenaries arenas ported
# in (tools\mw4res\port_arenas.py), kept in a copy of the game folder -
# game-combined beside it, or launcher.ini [ultimate] folder=. Both run the
# same way. Settings, pilots and records stay in the Firestorm folder: before
# Ultimate starts, the settings files are copied over (prepare_edition) and
# its pilots, match records, reports and stats folders are links to
# Firestorm's, so careers and leaderboards cover both.
EDITIONS = {"firestorm": "BattleTech: Firestorm", "ultimate": "BattleTech: Ultimate"}
# shim.ini sections each edition keeps for itself (not copied from Firestorm's): the Direct3D 11
# renderer - HD textures, lighting, shadows, the new radar - is Ultimate's; Firestorm stays as it shipped.
EDITION_SECTIONS = ("d3d11",)
SHARED_DIRS = ("profiles", "mw4files", "reports", "stats")    # (d3d11 - HD textures, detail, grass, water - is Ultimate's own)


# ------------------------------------------------------------ the launcher
class Launcher:
    def __init__(self, game):
        self.game = game
        self.lock = threading.Lock()
        self.last_ping = None
        self.bye = None                 # the window said it was closing (/api/bye)
        self.message = ""
        self.pilots = Pilots(game)
        self.mechbay = mechbay.MechBay(game, self.pilots.mechs, CHASSIS,
                                       lambda c, v: bool(self.pilots.index_of(c, v)), self._mechbay_changed,
                                       self.pilots.lock,
                                       careers=lambda roster: self.careers.summary(roster))
        self.careers = career.Careers(game)
        # the match console (console.py): the operator's match, run on the console by its own natives
        self.match = console.Console(lambda: self.edition_folder(self.edition), lambda: mech_table(self.game),
                                     seat=self._match_seat)       # (the maps: the edition's own folder)
        self.bt3 = bt3.BT3(os.path.dirname(os.path.dirname(game)))
        self.rp = rp.RP(os.path.dirname(os.path.dirname(game)))
        self.rp4 = rp4.RP4()            # Red Planet 4.11 (rp4\game), the 2012 Tesla release
        self.mfd_boards = []
        self.mfd_new = []               # CH340 ports with no MFD firmware answering: boards to flash
        self.mfd_tester = None
        self.mfd_flasher = None
        self.mfd_numbers = {}           # port -> the MFD a board being flashed becomes after
        self.url = None                # this launcher's page
        self.match_proc = None          # the match console's window (match.html)
        self.match_over = False         # its match over: the pod no longer brought forward
        self.agent = None               # podagent.PodAgent: a pod run from the console
        self.pods = None                # podagent.PodDirectory: the console's pods
        self.window = None              # the Edge window this launcher opened
        self.console_pid = None         # the console's MW4, while the launcher watches it
        self.gpu = {}                   # gpu_setup(): the discrete card, if any, and the game's preference for it
        self.fs_live = False            # the console is up (or starting): the pods run Firestorm
        self.edition = self.ini("launcher.ini").get("launcher", "edition", "firestorm")
        if self.edition not in EDITIONS:
            self.edition = "firestorm"
        for ed in EDITIONS:                     # a test match's pod window left behind: the pod's own setting back
            try:
                self.test_window_restore(self.edition_folder(ed))
            except OSError:
                pass

    # ---- pilots: kept on the console; a pod asks the console's launcher
    def role(self):
        return self.ini("launcher.ini").get("launcher", "role", "pod")

    def console_addr(self):
        a = self.ini("launcher.ini").get("launcher", "console", "")
        if a and ":" not in a:
            a += ":%d" % POD_PORT
        return a

    def remote(self, path, body=None):
        import urllib.request
        addr = self.console_addr()
        if not addr:
            raise ValueError("this pod does not know the console's address yet (Cab & screens, This PC)")
        req = urllib.request.Request("http://%s%s" % (addr, path), method="POST" if body is not None else "GET",
                                     data=json.dumps(body).encode() if body is not None else None,
                                     headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=4) as r:
                return json.loads(r.read())
        except urllib.error.HTTPError as e:
            raise ValueError(json.loads(e.read() or b"{}").get("error", str(e)))
        except OSError as e:
            raise ValueError("cannot reach the console's launcher at %s (%s)" % (addr, getattr(e, "reason", e)))

    # ---- the Mech Bay for phones (make_bay_handler): its own server on the network,
    # run and set from the Pilots menu's Mech Bay server tab.
    def bay_settings(self):
        """[launcher] mechbay (0: off), mechbay_port, mechbay_public (the firewall rule on public networks too)."""
        ini = self.ini("launcher.ini")
        try:
            port = int(ini.get("launcher", "mechbay_port", str(MECHBAY_PORT)) or 0)
        except ValueError:
            port = MECHBAY_PORT
        on = ini.get("launcher", "mechbay", "1") != "0" and port > 0    # (mechbay_port=0 was the old off)
        return {"enabled": on, "port": port if 0 < port < 65536 else MECHBAY_PORT,
                "public": ini.get("launcher", "mechbay_public", "0") == "1",
                "hotspot": ini.get("launcher", "mechbay_hotspot", "0") == "1"}

    def _bay_init(self):
        if not hasattr(self, "bay_log"):
            self.bay_log = collections.deque(maxlen=150)    # (time, ip, method, path, code)
            self.bay_clients = {}                           # ip -> {first, last, hits, agent}
            self.bay_lock = threading.Lock()

    def bay_start(self):
        """The Mech Bay served to the network for phones (make_bay_handler)."""
        self._bay_init()
        self.bay_srv, self.bay_port, self.bay_error, self.bay_since = None, 0, "", 0
        s = self.bay_settings()
        if not s["enabled"]:
            print("Mech Bay for phones: off", flush=True)
            return
        try:
            srv = Server(("0.0.0.0", s["port"]), make_bay_handler(self))
        except OSError as e:
            self.bay_error = "port %d is taken by another program (%s)" % (s["port"], e.strerror or e)
            print("Mech Bay for phones: port %d not free (%s)" % (s["port"], e), flush=True)
            return
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.bay_srv, self.bay_port, self.bay_since = srv, s["port"], time.time()
        print("Mech Bay for phones: %s" % ", ".join(self.bay_urls()), flush=True)

    def bay_stop(self):
        srv, self.bay_srv, self.bay_port = getattr(self, "bay_srv", None), None, 0
        if srv:
            srv.shutdown()
            srv.server_close()
            print("Mech Bay for phones: stopped", flush=True)

    def bay_save(self, b):
        """The tab's settings saved, and the server restarted with them."""
        port = int(b.get("port") or 0)
        if not 1024 <= port <= 65535:
            raise ValueError("the port is a number from 1024 to 65535")
        if port in (POD_PORT, podagent.AGENT_PORT):
            raise ValueError("port %d is the pods' own" % port)
        ini = self.ini("launcher.ini")
        ini.set("launcher", "mechbay", "1" if b.get("enabled") else "0")
        ini.set("launcher", "mechbay_port", str(port))
        ini.set("launcher", "mechbay_public", "1" if b.get("public") else "0")
        if "hotspot" in b:
            ini.set("launcher", "mechbay_hotspot", "1" if b.get("hotspot") else "0")
        ini.save()
        self.bay_stop()
        self.bay_start()

    def bay_addresses(self):
        """This PC's network addresses a phone could use: not loopback, not self-assigned (169.254)."""
        return [a for a in local_addresses() if not a.startswith(("127.", "169.254."))]

    def bay_pilots(self):
        """Whether the TeslaTech pilots server answers on this PC (teslatech/server, PILOTS_PORT): its Mech
        Bay has a garage for each of the four games, so the phones are sent there. Asked at most every 5 s."""
        t, up = getattr(self, "bay_pilots_seen", (0, False))
        if time.time() - t > 5:
            import urllib.request
            try:
                with urllib.request.urlopen("http://127.0.0.1:%d/mechbay/api/games" % PILOTS_PORT, timeout=1) as r:
                    up = "games" in json.loads(r.read() or b"{}")
            except (OSError, ValueError):
                up = False
            self.bay_pilots_seen = (time.time(), up)
        return up

    def bay_share_port(self):
        """The port the phones' links and QR codes give: the pilots server's when it runs, else this bay's."""
        return PILOTS_PORT if self.bay_pilots() else getattr(self, "bay_port", 0)

    def bay_ports(self):
        """The ports phones come in on, for the firewall: this bay's and the pilots server's."""
        return sorted({p for p in (getattr(self, "bay_port", 0), self.bay_share_port()) if p})

    def bay_urls(self):
        """Where a phone on the network finds the Mech Bay."""
        port = self.bay_share_port()
        if not port:
            return []
        return ["http://%s:%d/mechbay/" % (a, port) for a in self.bay_addresses()]

    def bay_seen(self, ip, method, path, code, agent):
        """A request from the network, for the tab's activity list."""
        now = time.time()
        with self.bay_lock:
            c = self.bay_clients.setdefault(ip, {"first": now, "hits": 0})
            c.update(last=now, hits=c["hits"] + 1, agent=agent[:200] or c.get("agent", ""))
            if not path.startswith(("/mechbay/models/", "/mechbay/livery", "/mechbay/vendor/", "/game/")):
                self.bay_log.append((now, ip, method, path, code))

    def bay_networks(self):
        """The PC's connected networks and whether Windows calls each Private or Public."""
        try:
            r = subprocess.run(["powershell", "-NoProfile", "-Command",
                                "Get-NetConnectionProfile | ForEach-Object { '{0}|{1}|{2}' -f "
                                "$_.InterfaceAlias, $_.Name, $_.NetworkCategory }"],
                               capture_output=True, text=True, timeout=15, creationflags=0x08000000)
        except (OSError, subprocess.SubprocessError):
            return None
        out = []
        for line in r.stdout.splitlines():
            p = line.strip().split("|")
            if len(p) == 3:
                out.append({"adapter": p[0], "name": p[1], "category": p[2]})
        return out

    def bay_firewall_rule(self):
        """The bay's Windows Firewall rule: {port, profiles, enabled} or None when there is none."""
        try:
            r = subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", "name=" + BAY_RULE, "verbose"],
                               capture_output=True, text=True, timeout=10, creationflags=0x08000000)
        except (OSError, subprocess.SubprocessError):
            return {"unknown": True}
        if r.returncode:
            return None
        rule = {"ports": set(), "profiles": set(), "enabled": False}
        for block in r.stdout.split("Rule Name:")[1:]:          # (several rules may share the name)
            if not re.search(r"Action:\s*Allow", block) or not re.search(r"Enabled:\s*Yes", block):
                continue
            rule["enabled"] = True
            m = re.search(r"LocalPort:\s*(\S+)", block)
            if m:
                rule["ports"] |= set(m.group(1).split(","))
            m = re.search(r"Profiles:\s*(\S+)", block)
            if m:
                rule["profiles"] |= {x.lower() for x in m.group(1).split(",")}
        return {"ports": sorted(rule["ports"]), "profiles": sorted(rule["profiles"]), "enabled": rule["enabled"]}

    def bay_firewall(self, networks=None):
        """Whether Windows Firewall lets phones in to the bay's ports: True, False, or None (unknown)."""
        ports = self.bay_ports()
        if not ports:
            return None
        rule = self.bay_firewall_rule()
        if rule is None:
            return False
        if rule.get("unknown"):
            return None
        if not rule["enabled"] or "any" not in [p.lower() for p in rule["ports"]] and                 any(str(p) not in rule["ports"] for p in ports):
            return False
        if {"all", "any"} & set(rule["profiles"]):
            return True
        cats = {n["category"].lower() for n in (networks if networks is not None else self.bay_networks() or [])}
        return not cats or bool(cats & set(rule["profiles"]))

    def _elevated(self, lines, what):
        """Commands run as administrator (Windows asks first, UAC); False if permission was not given."""
        ok = self.path("profiles", "bay-admin.ok")
        try:
            os.remove(ok)
        except OSError:
            pass
        os.makedirs(os.path.dirname(ok), exist_ok=True)
        cmd = os.path.join(os.environ.get("TEMP", HERE), "battletech-%s.cmd" % what)
        with open(cmd, "w", encoding="mbcs", newline="\r\n") as f:
            f.write("\n".join(["@echo off"] + lines + ['echo done> "%s"' % ok]) + "\n")
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        "Start-Process -FilePath cmd.exe -ArgumentList '/c','\"%s\"' -Verb RunAs -Wait -WindowStyle Hidden"
                        % cmd.replace("'", "''")], capture_output=True, timeout=120, creationflags=0x08000000)
        return os.path.exists(ok)

    def bay_firewall_allow(self):
        """The bay's rule made anew for its ports (bay_ports), as an administrator (Windows asks first, UAC).
        Inbound TCP on those ports alone; private networks, and public ones too if the tab says so."""
        ports = self.bay_ports()
        if not ports:
            return {"error": "the Mech Bay server is not running"}
        port = ",".join(map(str, ports))
        prof = "private,public" if self.bay_settings()["public"] else "private"
        if not self._elevated(['netsh advfirewall firewall delete rule name="%s" >nul 2>&1' % BAY_RULE,
                               'netsh advfirewall firewall add rule name="%s" dir=in action=allow protocol=TCP '
                               'localport=%s profile=%s' % (BAY_RULE, port, prof),
                               # the hotspot's own network has no profile of its own (Windows counts it public):
                               # its rule is for the hotspot's address alone, which exists only while it is on
                               'netsh advfirewall firewall delete rule name="%s" >nul 2>&1' % BAY_HOTSPOT_RULE,
                               'netsh advfirewall firewall add rule name="%s" dir=in action=allow protocol=TCP '
                               'localport=%s localip=%s profile=any' % (BAY_HOTSPOT_RULE, port, HOTSPOT_ADDR)],
                              "mechbay-firewall"):
            return {"error": "Windows Firewall was not changed (the administrator's permission was not given)"}
        return {"ok": bool(self.bay_firewall())}

    def bay_hotspot(self, do="state", ssid=None, passphrase=None):
        """Windows Mobile Hotspot (hotspot.ps1): this PC's own Wi-Fi network, for phones the building's
        network keeps out. state/on/off/config -> {state, ssid, passphrase, count, max, clients, capability}."""
        env = dict(os.environ)
        env.pop("HS_SSID", None)
        env.pop("HS_PASS", None)
        if ssid:
            env["HS_SSID"] = ssid
        if passphrase:
            env["HS_PASS"] = passphrase
        try:
            r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                                os.path.join(HERE, "hotspot.ps1"), do],
                               capture_output=True, text=True, timeout=60, env=env, creationflags=0x08000000)
        except (OSError, subprocess.SubprocessError) as e:
            return {"error": "could not ask Windows (%s)" % e}
        try:
            return json.loads(r.stdout.strip().splitlines()[-1])
        except (ValueError, IndexError):
            return {"error": (r.stderr or r.stdout or "no answer from Windows").strip()[:300]}

    def bay_hotspot_set(self, b):
        """The tab's hotspot switch, name and password, and whether it comes on with the launcher."""
        if "auto" in b:
            ini = self.ini("launcher.ini")
            ini.set("launcher", "mechbay_hotspot", "1" if b["auto"] else "0")
            ini.save()
        do = b.get("do")
        if do in ("on", "off"):
            out = self.bay_hotspot(do)
            if do == "on" and out.get("result") == "Success":
                print("Mech Bay hotspot: on (%s)" % out.get("ssid"), flush=True)
        elif do == "config":
            ssid, pw = (b.get("ssid") or "").strip(), b.get("passphrase") or ""
            if not 1 <= len(ssid) <= 32 or not re.match(r"^[ -~]+$", ssid):
                raise ValueError("the network name is 1 to 32 plain letters, digits and punctuation")
            if not 8 <= len(pw) <= 63 or not re.match(r"^[ -~]+$", pw):
                raise ValueError("the password is 8 to 63 plain letters, digits and punctuation")
            out = self.bay_hotspot("config", ssid, pw)
        else:
            out = self.bay_hotspot()
        if out.get("result") not in (None, "Success") and not out.get("error"):
            out["error"] = HOTSPOT_ERRORS.get(out["result"], out["result"]) + (
                ": " + out["message"] if out.get("message") else "")
        return out

    def bay_hotspot_rule(self):
        """Whether the hotspot's firewall rule lets devices in on the bay's ports."""
        try:
            r = subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", "name=" + BAY_HOTSPOT_RULE, "verbose"],
                               capture_output=True, text=True, timeout=10, creationflags=0x08000000)
        except (OSError, subprocess.SubprocessError):
            return None
        if r.returncode:
            return False
        m = re.search(r"LocalPort:\s*(\S+)", r.stdout)
        have = m.group(1).split(",") if m else []
        return all(str(p) in have for p in self.bay_ports()) and bool(re.search(r"Action:\s*Allow", r.stdout))

    def bay_make_private(self, adapter):
        """A network Windows calls Public marked Private (home or work), as an administrator."""
        if not re.match(r"^[\w .*()#-]+$", adapter or ""):
            return {"error": "no such network adapter"}
        if not self._elevated(['powershell -NoProfile -Command "Set-NetConnectionProfile -InterfaceAlias \'%s\' '
                               '-NetworkCategory Private"' % adapter], "mechbay-network"):
            return {"error": "the network was not changed (the administrator's permission was not given)"}
        return {"ok": True}

    def bay_selftest(self):
        """Each address asked for the bay's page, as a phone would. (From this PC, so it proves the server
        answers there, not that the firewall or the Wi-Fi lets others in.)"""
        import urllib.request
        out = []
        for u in self.bay_urls():
            t = time.time()
            try:
                with urllib.request.urlopen(u, timeout=4) as r:
                    out.append({"url": u, "ok": r.status == 200, "ms": int((time.time() - t) * 1000)})
            except OSError as e:
                out.append({"url": u, "ok": False, "error": str(getattr(e, "reason", e))})
        return out

    def bay_address_note(self, addrs):
        """The addresses remembered between runs: when they change, links and QR codes people saved go stale."""
        f = self.path("profiles", "mechbay-server.json")
        try:
            with open(f, encoding="utf-8") as fh:
                rec = json.load(fh)
        except (OSError, ValueError):
            rec = {}
        if addrs and sorted(addrs) != sorted(rec.get("addresses", [])):
            if rec.get("addresses"):
                rec["previous"], rec["changed"] = rec["addresses"], time.time()
            rec["addresses"] = sorted(addrs)
            try:
                os.makedirs(os.path.dirname(f), exist_ok=True)
                with open(f, "w", encoding="utf-8") as fh:
                    json.dump(rec, fh)
            except OSError:
                pass
        return rec

    def bay_view(self, quick=False):
        """The tab's picture; quick (its few-second refresh) leaves out the slow network and firewall checks."""
        self._bay_init()
        s = self.bay_settings()
        networks = None if quick else self.bay_networks()
        addrs = self.bay_addresses()
        rec = self.bay_address_note([x for x in addrs if x != HOTSPOT_ADDR])   # (the hotspot's comes and goes)
        now = time.time()
        with self.mechbay.lock:
            names = {p["id"]: p.get("name", "?") for p in self.mechbay._read()}
        sessions = [{"pilot": names.get(pid, "?"), "until": int(exp)}
                    for pid, exp in list(self.mechbay.sessions.values()) if exp > now]
        with self.bay_lock:
            clients = [dict(c, ip=ip) for ip, c in self.bay_clients.items()]
            log = [{"t": t, "ip": ip, "method": m, "path": p, "code": c} for t, ip, m, p, c in self.bay_log]
        changed = rec.get("changed", 0)
        return {"settings": s, "running": bool(getattr(self, "bay_srv", None)), "port": getattr(self, "bay_port", 0),
                "error": getattr(self, "bay_error", ""), "since": getattr(self, "bay_since", 0), "now": now,
                "urls": self.bay_urls(), "share_port": self.bay_share_port(), "pilots": self.bay_pilots(),
                "addresses": addrs, "hostname": socket.gethostname(),
                "previous": rec.get("previous", []) if now - changed < 14 * 86400 else [], "changed": changed,
                "hotspot": None if quick else self.bay_hotspot(),
                "hotspot_rule": None if quick else self.bay_hotspot_rule(), "hotspot_addr": HOTSPOT_ADDR,
                "quick": quick, "networks": networks, "rule": None if quick else self.bay_firewall_rule(),
                "firewall": None if quick else self.bay_firewall(networks),
                "sessions": sorted(sessions, key=lambda x: x["pilot"].lower()),
                "clients": sorted(clients, key=lambda c: -c["last"]), "log": log[::-1]}

    def bay_signout_all(self):
        n = len(self.mechbay.sessions)
        self.mechbay.sessions = {}
        return {"ok": True, "ended": n}

    def _mechbay_changed(self, prof):
        """A pilot's primary 'Mech or name changed in the Mech Bay: a pod they sit in flies it next match."""
        with self.pilots.lock:
            for ip, s in self.pilots.seats().items():
                if s["profile"] == prof["id"]:
                    self.pilots._seat(ip, prof)

    def pilots_view(self):
        if self.role() == "pod":
            v = self.remote("/pod/roster")
            v.update(local=False, console=self.console_addr())
            return v
        teslas = [t for t in self.state_teslas()]
        roster = [dict({k: v for k, v in x.items() if k != "pin"}, has_pin=bool(x.get("pin")))   # (a PIN's hash stays here)
                  for x in self.pilots.roster()]
        return {"local": True, "roster": roster, "seats": self.pilots.seats(),
                "mechs": self.pilots.mechs(), "pods": teslas, "you": None, "careers": self.career_of(roster),
                "bay_urls": self.bay_urls(), "bay_firewall": self.bay_firewall()}

    # ---- careers (career.py): each match's record, from the pod that flew it,
    # kept on the console and summed into ranks and leaderboards.
    def career_of(self, roster):
        """Each profile's career, by its id."""
        return {c["profile"]: c for c in self.careers.summary(roster) if c["profile"]}

    def career_view(self, since=None, game=None):
        if self.role() == "pod":
            q = "&".join(k + "=" + v for k, v in (("since", since), ("game", game)) if v)
            return self.remote("/pod/career" + ("?" + q if q else ""))
        roster = self.pilots.roster()
        return {"pilots": self.careers.summary(roster, since, game), "recent": self.careers.recent(game=game),
                "ranks": career.rank_table(), "since": since or "", "game": game or ""}

    def bt3_report(self):
        """A finished 3.0 battle or Red Planet race into the careers, once
        each (career.add ignores it again)."""
        for key, game in (("bt3", self.bt3), ("rp", getattr(self, "rp", None))):
            try:
                lines = game.career_entries() if game and game.available else []
            except (OSError, ValueError):
                lines = []
            if not lines or getattr(self, "_reported_" + key, None) == lines[0]["match"]:
                continue
            try:
                for e in lines:
                    if self.role() == "pod":
                        self.remote("/pod/career", e)
                    else:
                        self.careers.add(e, self.my_pod(), self.pilots.roster())
                setattr(self, "_reported_" + key, lines[0]["match"])
            except ValueError:
                pass

    def pod_records(self):
        """Where this pod's MW4 writes its match records (c:\\mw4files, as the shim has it)."""
        return self.path("mw4files", self.ini("shim.ini").get("shim", "pod_files", "ctcl2") or "ctcl2")

    def career_sync(self):
        """Report this pod's finished matches to the console, each once, and
        bring back everyone's rank for the plasma sign. Records left from
        before - or from while this launcher was closed - go too."""
        self.bt3_report()
        if self.role() not in ("pod", "both"):
            return
        sent_path = self.path("profiles", "career-sent.txt")
        try:
            with open(sent_path, encoding="utf-8") as f:
                sent = set(l.strip() for l in f if l.strip())
        except OSError:
            sent = set()
        folder = self.pod_records()
        try:
            names = sorted(n for n in os.listdir(folder) if n.lower().endswith(".pr"))
        except OSError:
            names = []
        done = []
        for n in names:
            mid = os.path.splitext(n)[0]
            f = os.path.join(folder, n)
            if mid in sent or time.time() - os.path.getmtime(f) < 15:      # still being written
                continue
            try:
                rec = career.read_record(f)
            except OSError:
                continue
            e = career.entry_of(rec) if rec else None
            if e:
                try:
                    if self.role() == "pod":
                        self.remote("/pod/career", e)
                    else:
                        self.careers.add(e, self.my_pod(), self.pilots.roster())
                except ValueError:
                    break                       # the console is away: the rest next time
            done.append(mid)
        if done:
            os.makedirs(os.path.dirname(sent_path), exist_ok=True)
            with open(sent_path, "a", encoding="utf-8") as f:
                f.writelines(m + "\n" for m in done)
        try:
            text = self.remote("/pod/ranks")["ini"] if self.role() == "pod" else \
                self.careers.ranks_ini(self.pilots.roster())
            career.write_if_changed(self.path("profiles", "ranks.ini"), text)
        except (ValueError, KeyError, OSError):
            pass

    def career_loop(self):
        while True:
            try:
                self.career_sync()
            except Exception as e:              # never the launcher's end
                print("careers: %s" % e, flush=True)
            time.sleep(15)

    def my_pod(self):
        mine = [t["ip"] for t in self.state_teslas() if on_this_pc(t["ip"])]
        return mine[0] if mine else "127.0.0.1"

    def state_teslas(self):
        ctcl = self.ini("ctcl.ini")
        r = ctcl._find("teslas")
        out = []
        for l in (ctcl.lines[r[0] + 1:r[1]] if r else []):
            m = re.match(r"\s*([#*]?)\s*([0-9A-Za-z_.-]+)\s*=\s*([^,]*)", l)
            if m and m.group(1) != "#":
                out.append({"ip": m.group(2), "slot": m.group(3).strip()})
        return out

    def _match_seat(self, pod, pid):
        """A pilot the match console put in a pod: seated there, as the Pilots page would."""
        teslas = self.state_teslas()
        if 0 <= pod.get("i", -1) < len(teslas):
            self.pilots.seat(teslas[pod["i"]]["ip"], pid)

    def match_view(self):
        """The match console's page: what can be chosen, and who."""
        roster = [{k: v for k, v in x.items() if k in ("id", "name", "chassis", "variant", "camo", "unit", "mechs",
                                                        "primary", "matches")}
                  for x in self.pilots.roster()]
        return {"catalog": self.match.catalog(), "roster": roster, "images": mech_images(self.game),
                "careers": {k: {"rank": v.get("rank"), "kills": v.get("kills"), "matches": v.get("matches")}
                            for k, v in self.career_of(self.pilots.roster()).items()},
                "pods": self.state_teslas(), "seats": self.pilots.seats()}

    def pilot_save(self, body):
        if self.role() == "pod":
            return self.remote("/pod/profile", body)
        prof = self.pilots.save_profile(body)
        return {"profile": {k: v for k, v in prof.items() if k != "pin"}}

    def pilot_pin_reset(self, body):
        """A pilot forgot their Mech Bay PIN: the next one they sign in with is theirs."""
        if self.role() == "pod":
            raise ValueError("PINs are reset at the console")
        with self.pilots.lock:
            r = self.pilots.roster()
            p = next((x for x in r if x["id"] == body.get("id")), None)
            if not p:
                raise ValueError("no such pilot")
            p.pop("pin", None)
            self.pilots._write_roster(r)
        self.mechbay.sessions = {t: v for t, v in self.mechbay.sessions.items() if v[0] != p["id"]}
        return {"message": "%s's PIN is cleared: the next PIN they sign in to the Mech Bay with is theirs." % p["name"]}

    def pilot_delete(self, body):
        if self.role() == "pod":
            raise ValueError("pilots are removed at the console")
        self.pilots.delete_profile(body["id"])
        return {}

    def pilot_seat(self, body):
        if self.role() == "pod":                       # the console seats whoever asks, by their address
            return self.remote("/pod/seat", {"id": body.get("id")})
        return {"profile": self.pilots.seat(body["pod"], body.get("id"))}

    def path(self, *p):
        return os.path.join(self.game, *p)

    # ---- editions
    def edition_folder(self, edition):
        """The game folder an edition runs from."""
        if edition == "ultimate":
            folder = self.ini("launcher.ini").get("ultimate", "folder", "")
            return folder or os.path.join(os.path.dirname(self.game), "game-combined")
        return self.game

    def renderer_ini(self):
        """The shim.ini the Renderer and Lighting cards edit: Ultimate's, whose [d3d11] the launcher keeps for it
        (EDITION_SECTIONS) - the renderer is Ultimate's alone. Firestorm's own when Ultimate is not installed."""
        if self.edition_available("ultimate"):
            return Ini(os.path.join(self.edition_folder("ultimate"), "shim.ini"))
        return self.ini("shim.ini")

    def edition_available(self, edition):
        f = self.edition_folder(edition)
        return all(os.path.exists(os.path.join(f, n)) for n in ("MW4.exe", "fsrun.exe", "ddraw.dll"))

    def run_path(self, *p):
        """A path in the folder of the edition last started (its logs)."""
        return os.path.join(self.edition_folder(self.edition), *p)

    def prepare_edition(self, edition):
        """Make an edition's folder run with this launcher's settings, pilots
        and records. Firestorm's is this launcher's own folder: nothing to do.
        Ultimate's: the settings files (*.ini) copied from Firestorm's (its
        ctcl.ini starting the pod from Ultimate's folder), the shim (ddraw.dll)
        too - the one there set aside as ddraw.dll.before-sync-DATE - and its
        profiles, mw4files, reports and stats folders made links to
        Firestorm's (its d3d11 folder is its own) - a folder already there is kept beside it as
        NAME.before-ultimate.
        Returns an error, or ""."""
        if edition == "firestorm":
            return ""
        folder = self.edition_folder(edition)
        if not self.edition_available(edition):
            return "%s is not installed: no MW4.exe, fsrun.exe and ddraw.dll in %s." % (EDITIONS[edition], folder)
        same = os.path.normcase(os.path.abspath(folder)) == os.path.normcase(os.path.abspath(self.game))
        if same:
            return ""
        for name in os.listdir(self.game):
            src = os.path.join(self.game, name)
            if name.lower().endswith(".ini") and os.path.isfile(src):
                with open(src, "rb") as f:
                    data = f.read()
                if name.lower() == "ctcl.ini":     # the pod's MW4 started from this edition's folder
                    new = folder.encode("latin-1")
                    data = re.sub(re.escape(self.game.encode("latin-1")), lambda m: new, data, flags=re.IGNORECASE)
                dst = os.path.join(folder, name)
                if name.lower() == "shim.ini":     # the renderer's settings are the edition's own
                    data = self.keep_sections(data, dst, EDITION_SECTIONS)
                try:
                    with open(dst, "rb") as f:
                        if f.read() == data:
                            continue
                except OSError:
                    pass
                with open(dst + ".tmp", "wb") as f:
                    f.write(data)
                os.replace(dst + ".tmp", dst)
        problem = self.sync_shim(folder)
        if problem:
            return problem
        for d in SHARED_DIRS:
            src, dst = os.path.join(self.game, d), os.path.join(folder, d)
            os.makedirs(src, exist_ok=True)
            if os.path.isjunction(dst) or os.path.islink(dst):
                if os.path.normcase(os.path.realpath(dst)) == os.path.normcase(os.path.realpath(src)):
                    continue
                os.rmdir(dst) if os.path.isjunction(dst) else os.unlink(dst)
            elif os.path.exists(dst):
                aside = dst + ".before-ultimate"
                n = 1
                while os.path.exists(aside):
                    n += 1
                    aside = "%s.before-ultimate%d" % (dst, n)
                os.rename(dst, aside)
            r = subprocess.run(["cmd", "/c", "mklink", "/J", dst, src], capture_output=True, text=True,
                               creationflags=0x08000000)
            if r.returncode:
                return "Could not link %s to %s: %s" % (dst, src, (r.stderr or r.stdout).strip())
        return ""

    @staticmethod
    def keep_sections(data, dst, sections):
        """DATA (an ini file's bytes) with the SECTIONS as they are in the file DST - each replaced, or
        added at the end; one DST does not have is left out of DATA."""
        try:
            with open(dst, "rb") as f:
                old = f.read()
        except OSError:
            old = b""

        def section(text, name):
            return re.search(rb"(?im)^\[" + re.escape(name.encode()) + rb"\][^\n]*\n(?:(?!\[)[^\n]*(?:\n|$))*", text)
        nl = b"\r\n" if b"\r\n" in data else b"\n"
        for name in sections:
            mine, theirs = section(data, name), section(old, name)
            body = theirs.group(0) if theirs else b""
            if body and not body.endswith(b"\n"):
                body += nl
            if mine:
                data = data[:mine.start()] + body + data[mine.end():]
            elif body:
                data = data.rstrip(b"\r\n") + nl + nl + body
        return data

    def sync_shim(self, folder):
        """The edition's ddraw.dll made Firestorm's, which is the one installed and qualified (Ultimate's
        had been left at 2 December's, with no console API: the Match page waited on it for ever). One in
        use (the game running from there) is renamed aside, which Windows allows. Returns an error, or ""."""
        src, dst = os.path.join(self.game, "ddraw.dll"), os.path.join(folder, "ddraw.dll")
        try:
            with open(src, "rb") as f:
                new = f.read()
        except OSError:
            return ""
        try:
            with open(dst, "rb") as f:
                if f.read() == new:
                    return ""
        except OSError:
            pass
        try:
            if os.path.exists(dst):
                aside = dst + time.strftime(".before-sync-%Y%m%d-%H%M%S")
                os.rename(dst, aside)
                print("edition: %s set aside as %s" % (dst, os.path.basename(aside)), flush=True)
            with open(dst + ".tmp", "wb") as f:
                f.write(new)
            os.replace(dst + ".tmp", dst)
            print("edition: %s now Firestorm's shim" % dst, flush=True)
        except OSError as e:
            return "Could not put the shim (ddraw.dll) into %s: %s" % (folder, e)
        return ""

    def ini(self, name):
        return Ini(self.path(name))

    def relocate(self):
        """Follow the game folder when it moves, and this PC when its address does.

        ctcl.ini names fsrun.exe by full path in [Games] 1=, and on a PC that
        is both console and pod, [teslas] names the pod; a copied folder
        leaves the path pointing nowhere. The pod goes under LOCAL_POD, which
        no DHCP lease moves (see heal_teslas)."""
        ctcl, fixed = self.ini("ctcl.ini"), []
        cmd = ctcl.get("Games", "1", "")
        m = re.match(r'\s*"?(.*?fsrun\.exe)"?(.*)$', cmd, re.I)
        if m and os.path.normcase(os.path.abspath(m.group(1))) != os.path.normcase(self.path("fsrun.exe")):
            ctcl.set("Games", "1", self.path("fsrun.exe") + m.group(2))
            fixed.append("the pod's path")
        both = self.role() == "both"
        r = ctcl._find("teslas")
        if both and r:
            # A lone pod at none of our addresses is this PC under an old lease.
            pods = [i for i in range(r[0] + 1, r[1]) if re.match(r"\s*[0-9.]+\s*=", ctcl.lines[i])]
            ips = [re.match(r"\s*([0-9.]+)", ctcl.lines[i]).group(1) for i in pods]
            if len(pods) == 1 and not on_this_pc(ips[0]):
                ctcl.lines[pods[0]] = ctcl.lines[pods[0]].replace(ips[0], LOCAL_POD)
                fixed.append("this PC's pod (%s, was %s)" % (LOCAL_POD, ips[0]))
        fixed += heal_teslas(ctcl, both)
        if fixed:
            ctcl.save()
            self.message = "ctcl.ini follows %s." % " and ".join(fixed)

    # ---- reading
    def state(self):
        shim, opts, ctcl, me = self.ini("shim.ini"), self.ini("options.ini"), self.ini("ctcl.ini"), self.ini("launcher.ini")
        rend = self.renderer_ini()
        role = me.get("launcher", "role", "pod")
        pod_sec = "main.ctcl2"

        def main(key, default):
            return shim.get(pod_sec, key, shim.get("main", key, default))

        wins = {}
        for sec, title, w, h in WINDOWS:
            wins[sec] = {k: shim.get(sec, k) for k in ("x", "y", "w", "h", "borderless")}
        binds = []
        for name, label, k, p in ACTIONS:
            binds.append({"name": name, "label": label, "keys": shim.get("keys", name, k),
                          "pad": shim.get("pad", name, p), "default_keys": k, "default_pad": p,
                          "joy": joy_get(shim, name, JOY_BINDS.get(name, ""))})
        teslas = []
        r = ctcl._find("teslas")
        for l in (ctcl.lines[r[0] + 1:r[1]] if r else []):
            # "#" turns a pod off; "*" marks a special station (cameraship, live camera).
            m = re.match(r"\s*([#*]?)\s*([0-9A-Za-z_.-]+)\s*=\s*([^,]*)", l)
            if m:
                teslas.append({"ip": m.group(2), "name": m.group(3).strip(),
                               "enabled": m.group(1) != "#", "mark": m.group(1)})
        games = ctcl.get("Games", "1", "")
        mons = monitors()
        return {
            "game": self.game,
            "found": os.path.exists(self.path("MW4.exe")),
            "shim_installed": os.path.exists(self.path("ddraw.dll")) and os.path.exists(self.path("fsrun.exe")),
            "role": role,
            "monitors": mons,
            "pads": pads(),
            "addresses": local_addresses(),
            "modes": mode_list(mons, "%sx%s" % (opts.get("graphics options", "screenwidth", "800"),
                                                     opts.get("graphics options", "screenheight", "600"))),
            "pad_buttons": PAD_BUTTONS,
            "joysticks": joysticks(),
            "windows_meta": [{"sec": s, "title": t, "w": w, "h": h} for s, t, w, h in WINDOWS],
            "settings": {
                "mode": "%sx%s" % (opts.get("graphics options", "screenwidth", "800"),
                                   opts.get("graphics options", "screenheight", "600")),
                "bitdepth": opts.get("graphics options", "bitdepth", "32"),
                **gfx_get(opts),
                **d3d11_get(rend),
                **d3d11_fx_get(rend),
                "main_fullscreen": main("fullscreen", "0") == "1",
                "main_monitor": int(main("monitor", "1") or 1),
                "main_x": main("x", "0"), "main_y": main("y", "0"),
                "main_w": main("w", ""), "main_h": main("h", ""),
                "keep_aspect": shim.get("main", "keep_aspect", "1") == "1",
                "mfd_layout": shim.get("mfd", "layout", "windows"),
                "mfd_tint": shim.get("mfd", "tint", "FFFFFF"),
                "show_surface": shim.get("mfd", "show_surface", "1") == "1",
                "wall_cols": shim.get("mfd_wall", "cols", "5"),
                "radar_rotate": shim.get("radar", "rotate", "0"),
                "mfd_windows": any(shim.get(s, "show", "1") != "0" for s in MFD_WINDOWS),
                "radar_monitor": "off" if shim.get("radar", "show", "1") == "0" else shim.get("radar", "monitor", ""),
                "plasma_window": shim.get("plasma", "show", "1") != "0",
                "plasma": shim.get("plasma", "enabled", "1") == "1",
                "plasma_ranks": shim.get("plasma", "ranks", "1") == "1",
                "plasma_width": shim.get("plasma", "width", "128"),
                "windows": wins,
                "pad_enabled": shim.get("pad", "enabled", "1") == "1",
                "pad_index": shim.get("pad", "index", "0"),
                "pad_deadzone": shim.get("pad", "deadzone", "7000"),
                "pad_invert_y": shim.get("pad", "invert_y", "0") == "1",
                "ramp_ms": shim.get("keys", "ramp_ms", "600"),
                "capture_mouse": shim.get("shim", "capture_mouse", ""),
                "binds": binds,
                "joy_enabled": shim.get("joy", "enabled", "1") == "1",
                "joy_deadzone": shim.get("joy", "deadzone", "4"),
                "joy_axes": {a: joy_get(shim, a, d) for a, d in JOY_AXES.items()},
                "vsync": shim.get("shim", "vsync", "1"),
                "max_fps": shim.get("shim", "max_fps", ""),
                "gpu_present": shim.get("main", "gpu_present", "1") == "1",
                "frame_stats": shim.get("shim", "frame_stats", "0") == "1",
                "print_to_file": shim.get("print", "to_file", ""),
                "print_folder": shim.get("print", "folder", "reports"),
                "start_printer": me.get("launcher", "start_printer", "1") == "1",
                "console_addr": me.get("launcher", "console", ""),
                "teslas": teslas,
                "pod_command": games,
            },
            "processes": processes(),
            "mechs": self.pilots.mechs(),
            "gpu": self.gpu,
            "message": self.message,
        }

    # ---- writing
    def save(self, s):
        tint = self.mfd_tint()
        shim, opts, ctcl, me = self.ini("shim.ini"), self.ini("options.ini"), self.ini("ctcl.ini"), self.ini("launcher.ini")
        if not shim.lines:
            shim.lines = ["; firestorm-shim settings for this machine, kept by the launcher (launcher/fslauncher.py).",
                          "; Sections can be specialised by role: [main.ctcl2] for a pod, [main.ctcl1] the console.", ""]
        me.set("launcher", "role", s["role"])
        me.set("launcher", "start_printer", "1" if s.get("start_printer", True) else "0")
        me.set("launcher", "console", (s.get("console_addr") or "").strip() or None)

        w, h = s["mode"].split("x")
        opts.set("graphics options", "screenwidth", w)
        opts.set("graphics options", "screenheight", h)
        opts.set("graphics options", "bitdepth", s.get("bitdepth", "32"))
        gfx_set(opts, s)

        pod = "main.ctcl2"
        if s["main_fullscreen"]:
            shim.set(pod, "fullscreen", "1")
            shim.set(pod, "monitor", str(s["main_monitor"]))
        else:
            shim.set(pod, "fullscreen", None)
            shim.set(pod, "monitor", None)
        for k in ("x", "y", "w", "h"):
            v = str(s.get("main_" + k, "")).strip()
            shim.set(pod, k, v if v else None)
        shim.set("main", "keep_aspect", None if s["keep_aspect"] else "0")
        shim.set("main", "gpu_present", None if s["gpu_present"] else "0")
        rend = self.renderer_ini()      # the renderer's settings: Ultimate's own (Firestorm stays as it shipped)
        if os.path.normcase(rend.path) == os.path.normcase(shim.path):
            rend = shim
        d3d11_set(rend, s)
        d3d11_fx_set(rend, s)
        if rend is not shim:
            rend.save()

        shim.set("mfd", "layout", "wall" if s["mfd_layout"] == "wall" else None)
        shim.set("mfd", "tint", s["mfd_tint"] if s["mfd_tint"].upper() != "FFFFFF" else None)
        shim.set("mfd", "show_surface", None if s["show_surface"] else "0")
        shim.set("mfd_wall", "cols", str(s["wall_cols"]) if s["mfd_layout"] == "wall" else None)
        shim.set("radar", "rotate", s["radar_rotate"] if s["radar_rotate"] in ("90", "270") else None)
        # Windows on screen or not ([sec] show), and the radar on a whole monitor ([radar] monitor).
        for sec in MFD_WINDOWS:
            shim.set(sec, "show", None if s.get("mfd_windows", True) else "0")
        rm = str(s.get("radar_monitor") or "")
        shim.set("radar", "show", "0" if rm == "off" else None)
        shim.set("radar", "monitor", rm if rm.isdigit() and rm != "0" else None)
        shim.set("plasma", "show", None if s.get("plasma_window", True) else "0")
        shim.set("plasma", "enabled", None if s["plasma"] else "0")
        shim.set("plasma", "ranks", None if s.get("plasma_ranks", True) else "0")
        pw = str(s.get("plasma_width") or "128")
        shim.set("plasma", "width", None if pw == "128" or pw not in PLASMA_WIDTHS else pw)
        for sec, win in s["windows"].items():
            for k in ("x", "y", "w", "h"):
                v = str(win.get(k) or "").strip()
                shim.set(sec, k, v if v else None)
            shim.set(sec, "borderless", "1" if win.get("borderless") in (True, "1", 1) else None)

        shim.set("pad", "enabled", None if s["pad_enabled"] else "0")
        shim.set("pad", "index", str(s["pad_index"]) if str(s["pad_index"]) != "0" else None)
        shim.set("pad", "deadzone", str(s["pad_deadzone"]) if str(s["pad_deadzone"]) != "7000" else None)
        shim.set("pad", "invert_y", "1" if s["pad_invert_y"] else None)
        shim.set("keys", "ramp_ms", str(s["ramp_ms"]) if str(s["ramp_ms"]) != "600" else None)
        shim.set("shim", "capture_mouse", s["capture_mouse"] if s["capture_mouse"] in ("0", "1") else None)
        for b in s["binds"]:
            shim.set("keys", b["name"], b["keys"] if b["keys"] != b["default_keys"] else None)
            shim.set("pad", b["name"], b["pad"] if b["pad"] != b["default_pad"] else None)
            joy_set(shim, b["name"], b.get("joy"), JOY_BINDS.get(b["name"], ""))
        shim.set("joy", "enabled", None if s.get("joy_enabled", True) else "0")
        shim.set("joy", "deadzone", str(s.get("joy_deadzone", "4")) if str(s.get("joy_deadzone", "4")) != "4" else None)
        for a, d in JOY_AXES.items():
            joy_set(shim, a, s.get("joy_axes", {}).get(a), d)

        shim.set("shim", "vsync", s["vsync"] if s["vsync"] != "1" else None)
        shim.set("shim", "max_fps", str(s["max_fps"]).strip() or None)
        shim.set("shim", "frame_stats", "1" if s["frame_stats"] else None)
        shim.set("print", "to_file", s["print_to_file"] if s["print_to_file"] in ("0", "1") else None)
        shim.set("print", "folder", s["print_folder"] if s["print_folder"] not in ("", "reports") else None)

        if s.get("teslas") is not None:
            ctcl.replace_section("teslas", [(("#" if not t["enabled"] else "*" if t.get("mark") == "*" else "") + t["ip"].strip(),
                                             "%s, %s" % (t["name"].strip() or "Pilot", t["ip"].strip()))
                                            for t in s["teslas"] if t["ip"].strip()])
        # The launcher starts the pod with ctcl.ini's [Games] 1=: through fsrun, from here.
        if s["role"] in ("pod", "both"):
            cmd = ctcl.get("Games", "1", "")
            want = '%s -mechview 1 -tmfds 1 -3dt -ctcltype 2 /gosnoblade' % self.path("fsrun.exe")
            if "fsrun.exe" not in cmd.lower():
                ctcl.set("Games", "1", want)
        heal_teslas(ctcl, s["role"] == "both")
        for f in (shim, opts, ctcl, me):
            f.save()
        self.message = "Saved."
        if self.mfd_tint() != tint:             # the boards show the MFD colour too
            failed = self.tint_boards()
            if failed:
                self.message += " %s did not take the MFD colour: flash the newer firmware on it (MFD boards)." % ", ".join(failed)
        return True

    # ---- running
    def start(self, what, args=None):
        args = args or {}
        self.bridge_note = ""
        if what in ("pod", "console", "both", "test"):
            edition = args.get("edition") or self.edition
            if edition not in EDITIONS:
                self.message = "No such game: %s." % edition
                return
            problem = self.prepare_edition(edition)
            if problem:
                self.message = problem
                return
            if edition != self.edition:
                self.edition = edition
                me = self.ini("launcher.ini")
                me.set("launcher", "edition", edition)
                me.save()
        game = self.edition_folder(self.edition)
        fsrun = os.path.join(game, "fsrun.exe")
        hidden = subprocess.STARTUPINFO()
        hidden.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        hidden.wShowWindow = 0

        def run(argv, show=False, minimised=False):
            si = None
            if not show:
                si = subprocess.STARTUPINFO()
                si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
                si.wShowWindow = 7 if minimised else 0
            subprocess.Popen(argv, cwd=game, startupinfo=si, creationflags=0x08000000)

        me = self.ini("launcher.ini")
        if what == "console_stop":
            self.console_stop()
            return
        if what == "stop":
            subprocess.run(["taskkill", "/F", "/IM", "MW4.exe", "/IM", "Launcher.exe", "/IM", "mw4print.exe",
                            "/IM", "fsrun.exe"], capture_output=True, creationflags=0x08000000)
            self.bridge_stop()
            self.message = "Stopped."
            return
        if not os.path.exists(fsrun):
            self.message = "fsrun.exe and ddraw.dll are not in %s: install the shim first (make install)." % game
            return
        self.gpu_setup()                        # a card plugged in (or a driver installed) since the launcher started
        # A second copy of a role would fight the first for its ports: start
        # each afresh. Only what is being started - a console started beside
        # a running pod leaves the pod alone.
        roles = {"pod": ("pod", "pod launcher", "MFD bridge"), "console": ("console", "report printer")}.get(
            what, ("pod", "pod launcher", "MFD bridge", "console", "report printer", "camera", "game"))
        old = [p["pid"] for p in processes(fresh=True) if p["role"] in roles]
        if old:
            subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p)] for p in old], []),
                           capture_output=True, creationflags=0x08000000)
            time.sleep(1.5)                     # until Windows lets go of ddraw.dll and the ports
        if what in ("pod", "both"):
            pod_log = os.path.join(game, "shim-ctcl2.log")
            pod_was = os.path.getmtime(pod_log) if os.path.exists(pod_log) else 0
            run([fsrun, "-exe", "Launcher.exe"])
            if self.bridge_wanted():
                self.bridge_start()
        if what in ("console", "both"):
            def console():
                if what == "both":              # the pod first, as start-centre.ps1 does: until it draws
                    until = time.time() + 30
                    while time.time() < until:
                        try:
                            if os.path.getmtime(pod_log) > pod_was:
                                with open(pod_log, encoding="latin-1", errors="replace") as f:
                                    if "main1: first frame" in f.read():
                                        break
                        except OSError:
                            pass
                        time.sleep(0.25)
                    time.sleep(1)
                self.bt3_off()                  # the pods play one game at a time
                self.sync_teslas()
                if not self.teslas_ready():
                    return
                self.prepare_edition(self.edition)  # the pod list just synced, into this edition's folder
                # Ultimate's match console does the slots itself: the shim's clicks filling the console's
                # screen (fill_console) would only take the front from it. Firestorm keeps its own console.
                for ed in EDITIONS:
                    if ed != "firestorm" and not self.edition_available(ed):
                        continue
                    shim = Ini(os.path.join(self.edition_folder(ed), "shim.ini"))
                    shim.set("profiles", "fill_console", "0" if self.uses_match_window(ed) else None)
                    shim.save()
                self.pods_firestorm(True, wait=True)
                if me.get("launcher", "start_printer", "1") == "1":
                    run([fsrun, "-exe", "mw4print.exe"], minimised=True)
                run([fsrun, "-ctcltype", "1", "/gosnoblade"])
                threading.Thread(target=self.console_watch, daemon=True).start()
            threading.Thread(target=console, daemon=True).start()
        if what == "test":
            if self.bridge_wanted():
                self.bridge_start()
            ps1 = os.path.join(os.path.dirname(HERE), "tools", "start-centre.ps1")
            argv = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", ps1, "-Game", game,
                    "-Mission", "-Pilot", args.get("pilot") or "Pilot"]
            if me.get("launcher", "start_printer", "1") != "1":
                argv.append("-NoPrint")
            self.test_window(game)
            proc = subprocess.Popen(argv, creationflags=0x08000000)
            threading.Thread(target=self.test_window_restore, args=(game, proc), daemon=True).start()
        self.message = {"pod": "Pod started: the launcher is waiting for the console.",
                        "console": "Starting the console...",
                        "both": "Pod started; the console follows once the pod is up (a few seconds).",
                        "test": "Starting a test match on this PC (about 35 s)..."}.get(what, "") + self.bridge_note
        if what in ("pod", "console", "both", "test") and self.edition != "firestorm":
            self.message = EDITIONS[self.edition] + ": " + self.message

    # ---- the test match's pod window
    # The test match clicks through the console's screen. A pod shown full
    # screen on the console's monitor (a one-PC centre) covers it, so for the
    # test the pod runs in a window beside the console; the pod's own setting
    # is kept in shim.ini.test-backup and put back when the test script ends
    # (or, should the launcher go first, when it next starts).
    TEST_BACKUP = "shim.ini.test-backup"

    def test_window(self, folder):
        shim_path = os.path.join(folder, "shim.ini")
        shim = Ini(shim_path)
        if shim.get("main.ctcl2", "fullscreen", "0") != "1":
            return                              # already a window: the console shows beside it
        mons = monitors()
        main = next((m for m in mons if m["primary"]), mons[0] if mons else {"x": 0, "y": 0, "w": 1920, "h": 1080})
        cx = int(shim.get("main.ctcl1", "x", "0") or 0)
        left = main["x"] + max(cx, 0) + 820             # right of the console's 806-wide window
        w = max(640, main["x"] + main["w"] - left)
        shutil.copyfile(shim_path, os.path.join(folder, self.TEST_BACKUP))
        shim.set("main.ctcl2", "fullscreen", None)
        shim.set("main.ctcl2", "monitor", None)
        for k, v in (("x", left), ("y", main["y"]), ("w", w), ("h", w * 9 // 16)):
            shim.set("main.ctcl2", k, str(v))
        shim.save()

    def test_window_restore(self, folder, proc=None):
        if proc is not None:
            proc.wait()                         # start-centre.ps1 has launched the match (or given up)
        backup = os.path.join(folder, self.TEST_BACKUP)
        if os.path.exists(backup):
            os.replace(backup, os.path.join(folder, "shim.ini"))

    # ---- a centre: the first-time setup, the console's pods, its way out
    def setup_done(self):
        return self.ini("launcher.ini").get("centre", "setup", "") == "done"

    def setup_view(self):
        me, shim = self.ini("launcher.ini"), self.ini("shim.ini")
        mons = monitors()
        primary = next((m["n"] for m in mons if m["primary"]), 1)
        main = int(shim.get("main.ctcl2", "monitor", "0") or 0) or primary
        cockpit = int(me.get("centre", "cockpit_monitor", "0") or 0) or next(
            (m["n"] for m in mons if m["n"] != main), 0)
        return {"done": self.setup_done(), "role": me.get("launcher", "role", "pod"),
                "name": me.get("pod", "name", ""), "number": me.get("pod", "number", ""),
                "host": socket.gethostname(), "addresses": local_addresses(), "monitors": mons,
                "main": main, "cockpit": cockpit, "radar_rotate": shim.get("radar", "rotate", "0"),
                "joysticks": joysticks(), "pads": pads(), "bt3": self.bt3.available,
                "autostart": os.path.exists(startup_link()), "console": me.get("launcher", "console", ""),
                "found": os.path.exists(self.path("MW4.exe")),
                "shim": os.path.exists(self.path("ddraw.dll")) and os.path.exists(self.path("fsrun.exe"))}

    def setup_save(self, body):
        """The first-time setup's answers into the launcher's settings, both
        games' screens, and Windows' start-up."""
        role = body.get("role")
        if role not in ("pod", "console"):
            raise ValueError("a pod or the console?")
        s = self.state()["settings"]
        s["role"] = role
        mons = {m["n"]: m for m in monitors()}
        main = int(body.get("main") or 1)
        cockpit = int(body.get("cockpit") or 0)
        if role == "pod":
            if main not in mons:
                raise ValueError("which monitor is the main view?")
            s["main_fullscreen"], s["main_monitor"] = True, main
            if cockpit in mons and cockpit != main:
                s["windows"].update(arrange_windows(mons[cockpit], s["mfd_layout"], s["radar_rotate"],
                                                    int(s.get("plasma_width") or 128)))
                s["show_surface"] = False
                if s["mfd_layout"] == "wall":
                    s["wall_cols"] = "5"
            if self.bt3.available:          # 3.0: the cockpit's view on the main monitor, its radar on the other
                b = self.bt3.ini()
                b.set("view", "fullscreen", "1")
                b.set("view", "monitor", str(main))
                if cockpit in mons and cockpit != main:
                    b.set("radar", "show", "1")
                    b.set("radar", "fullscreen", "1")
                    b.set("radar", "monitor", str(cockpit))
                b.save()
        self.save(s)
        me = self.ini("launcher.ini")
        me.set("centre", "setup", "done")
        me.set("centre", "cockpit_monitor", str(cockpit) if cockpit else None)
        if role == "pod":
            num = str(body.get("number") or "").strip()
            if num and not re.match(r"^\d{1,2}$", num):
                raise ValueError("the pod's number: 1 to 99")
            me.set("pod", "number", num or None)
            me.set("pod", "name", (str(body.get("name") or "").strip() or ("Pod " + num if num else None)))
        me.save()
        self.autostart(body.get("autostart", True))
        if role == "console":
            self.pods_start()
        self.message = "Set up as %s." % ("a pod" if role == "pod" else "the console")
        return {"role": role}

    def autostart(self, on):
        """Start with Windows: a shortcut in the user's Startup folder, to
        Firestorm.exe --auto in a packaged copy (or this script, from the
        repository)."""
        link = startup_link()
        if not on:
            if os.path.exists(link):
                os.remove(link)
            return
        top = os.path.dirname(HERE)
        starter = os.path.join(top, "Firestorm.exe")
        if os.path.exists(starter) and os.path.exists(os.path.join(top, "python", "pythonw.exe")):
            target, args, cwd = starter, "--auto", top
        else:
            py = sys.executable
            if os.path.basename(py).lower() == "python.exe" and os.path.exists(py[:-10] + "pythonw.exe"):
                py = py[:-10] + "pythonw.exe"
            target, args, cwd = py, '"%s" --game "%s" --auto' % (os.path.join(HERE, "fslauncher.py"), self.game), HERE
        q = lambda s: "'" + s.replace("'", "''") + "'"
        ps = ("$s = (New-Object -ComObject WScript.Shell).CreateShortcut(%s); $s.TargetPath = %s; $s.Arguments = %s; "
              "$s.WorkingDirectory = %s; $s.Description = 'BattleTech centre: this PC''s pod or console'; $s.Save()"
              % (q(link), q(target), q(args), q(cwd)))
        os.makedirs(os.path.dirname(link), exist_ok=True)
        r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                           timeout=30, creationflags=0x08000000)
        if r.returncode or not os.path.exists(link):
            raise ValueError("could not add it to Windows' start-up: %s" % (r.stderr.strip() or "no shortcut"))

    def firewall(self):
        """Let the centre's programs through Windows Firewall, once, as an
        administrator (Windows asks): the pods' beacons and commands, the
        3.0 battles, and the games themselves."""
        exes = [self.path(n) for n in ("MW4.exe", "Launcher.exe", "mw4print.exe")]
        if self.bt3.available:
            exes += [os.path.join(self.bt3.home[1], n) for n in ("cockpit.exe", "battlepod.exe")]
        if self.rp.available:
            exes += [os.path.join(self.rp.home[1], n) for n in ("cockpit.exe", "battlepod.exe")]
        lines = ["@echo off",
                 'netsh advfirewall firewall delete rule name="BattleTech centre" >nul 2>&1',
                 'netsh advfirewall firewall add rule name="BattleTech centre" dir=in action=allow protocol=UDP '
                 'localport=%d,%d,%d,%d profile=any' % (podagent.WHO_PORT, podagent.BEACON_PORT, bt3.HUB_PORT, rp.HUB_PORT),
                 'netsh advfirewall firewall add rule name="BattleTech centre" dir=in action=allow protocol=TCP '
                 'localport=%d,%d profile=any' % (POD_PORT, podagent.AGENT_PORT)]
        for e in exes:
            if os.path.exists(e):
                lines.append('netsh advfirewall firewall add rule name="BattleTech centre" dir=in action=allow '
                             'program="%s" profile=any' % e)
        lines.append("echo done> \"%s\"" % self.path("profiles", "firewall.ok"))
        cmd = os.path.join(os.environ.get("TEMP", HERE), "battletech-firewall.cmd")
        with open(cmd, "w", encoding="mbcs" if os.name == "nt" else "utf-8", newline="\r\n") as f:
            f.write("\n".join(lines) + "\n")
        ok = self.path("profiles", "firewall.ok")
        try:
            os.remove(ok)
        except OSError:
            pass
        os.makedirs(os.path.dirname(ok), exist_ok=True)
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        "Start-Process -FilePath cmd.exe -ArgumentList '/c','\"%s\"' -Verb RunAs -Wait -WindowStyle Hidden"
                        % cmd.replace("'", "''")], capture_output=True, timeout=120, creationflags=0x08000000)
        if not os.path.exists(ok):
            raise ValueError("Windows Firewall was not changed (the administrator's permission was not given)")
        return "Windows Firewall lets the centre's programs through."

    def pods_start(self):
        if self.pods is None:
            port = int(self.ini("launcher.ini").get("launcher", "pod_port", str(POD_PORT)))
            self.pods = podagent.PodDirectory(port, lambda: self.fs_live, lambda: self.edition)
            # A console already running (this launcher started after it): watch it as one it started.
            if any(p["role"] == "console" for p in processes()):
                self.fs_live = True
                threading.Thread(target=self.console_watch, daemon=True).start()

    def pods_view(self):
        listed = {t["ip"] for t in self.state_teslas()}
        pods = self.pods.list() if self.pods else []
        for p in pods:
            p["listed"] = p["ip"] in listed or (on_this_pc(p["ip"]) and LOCAL_POD in listed)
        return {"pods": pods, "console": self.console_running() or self.fs_live, "bt3": self.bt3.available,
                "battle": bool(self.bt3.running()) if self.bt3.available else False,
                "edition": self.edition, "editions": EDITIONS, "ultimate": self.edition_available("ultimate")}

    def pods_cmd(self, body):
        """A command to one pod or several ({"ips": [...]}), at once."""
        path = body.get("path")
        if path not in ("/mode", "/identify", "/settings", "/restart", "/power", "/bt3/leave"):
            raise ValueError("no such command")
        ips = body.get("ips") or ([body["ip"]] if body.get("ip") else [])
        if not ips:
            raise ValueError("which pod?")
        if not self.pods:
            raise ValueError("this PC is not the console")
        out, threads = {}, []

        def one(ip):
            try:
                out[ip] = self.pods.command(ip, path, body.get("body") or {})
            except ValueError as e:
                out[ip] = {"error": str(e)}
        for ip in ips:
            t = threading.Thread(target=one, args=(ip,))
            t.start()
            threads.append(t)
        for t in threads:
            t.join(10)
        bad = {ip: r["error"] for ip, r in out.items() if "error" in r}
        what = {"/mode": {"auto": "in service", "ready": "out of service"}.get(
                    (body.get("body") or {}).get("mode"), ""),
                "/identify": "identify", "/settings": "settings", "/restart": "restart",
                "/power": (body.get("body") or {}).get("action", ""), "/bt3/leave": "leave"}[path]
        msg = "%s: %s" % (what[:1].upper() + what[1:] if what else path, ", ".join(
            self.pod_name(ip) + (" - " + bad[ip] if ip in bad else "") for ip in ips))
        if path == "/mode" and (body.get("body") or {}).get("mode") == "auto" and self.console_running():
            new = [ip for ip in ips if ip not in {t["ip"] for t in self.state_teslas()}]
            if new:
                msg += ". Start the console again to add %s to its list." % ", ".join(self.pod_name(i) for i in new)
        self.message = msg
        return {"results": out, "message": msg}

    def pod_name(self, ip):
        for p in (self.pods.list() if self.pods else []):
            if p["ip"] == ip:
                return p.get("name") or ip
        return ip

    def teslas_all(self):
        """[teslas], each pod with its slot name and whether it is on."""
        ctcl = self.ini("ctcl.ini")
        r = ctcl._find("teslas")
        out = []
        for l in (ctcl.lines[r[0] + 1:r[1]] if r else []):
            m = re.match(r"\s*([#*]?)\s*([0-9A-Za-z_.-]+)\s*=\s*([^,]*)", l)
            if m:
                out.append({"ip": m.group(2), "name": m.group(3).strip(), "enabled": m.group(1) != "#",
                            "mark": m.group(1)})
        return out

    def gpu_setup(self):
        """With a discrete graphics card, the game's programs set to it in
        Windows (Settings > Display > Graphics: High performance). See gpu.py
        for what that does and does not move for a DirectDraw game."""
        try:
            card = gpu.discrete()
            exes = [self.path("MW4.exe")] if os.path.exists(self.path("MW4.exe")) else []
            changed = gpu.prefer_fast(exes) if card else []
        except OSError as e:
            self.gpu = {"error": str(e)}
            return
        self.gpu = {"discrete": card["name"] if card else None,
                    "preferred": bool(card) and all(gpu.preference(e) == gpu.HIGH_PERFORMANCE for e in exes)}
        if changed:
            print("graphics: %s set to %s" % (", ".join(os.path.basename(e) for e in changed), card["name"]), flush=True)

    def teslas_ready(self):
        """Before the console starts: [teslas] healed, and some pod in it the
        game will take - else say so here, not in MW4's "no valid tesla
        infos!!!" box that ends the console."""
        ctcl = self.ini("ctcl.ini")
        fixed = heal_teslas(ctcl, self.role() == "both")
        if fixed:
            ctcl.save()
            print("ctcl.ini: fixed %s" % ", ".join(fixed), flush=True)
        if game_teslas(ctcl):
            return True
        self.message = ("The console did not start: ctcl.ini lists no pod it can use. Add one under Cab & screens, Console "
                        "(or turn one on); this PC's own pod is %s." % LOCAL_POD)
        return False

    def sync_teslas(self):
        """The console's pod list ([teslas] in ctcl.ini) as the network has
        it: each pod found in service on, in pod-number order after those
        already listed; one found out of service off, until it is back. Pods typed in by hand, and found pods now silent, are left."""
        if not self.pods:
            return
        found = {p["ip"]: p for p in self.pods.list() if p["online"]}
        if not found:
            return
        both = self.role() == "both"
        if both:                                # our own pod answers from our address; it is listed as LOCAL_POD
            for ip in [ip for ip in found if on_this_pc(ip)]:
                found.setdefault(LOCAL_POD, found.pop(ip))
        ctcl = self.ini("ctcl.ini")
        cur = self.teslas_all()
        have = {t["ip"] for t in cur}
        changed = False
        for t in cur:
            p = found.get(t["ip"])
            if p:
                on = serving(p)
                if t["enabled"] != on:
                    t["enabled"], changed = on, True
        n = len(cur)
        for ip, p in sorted(found.items(), key=lambda kv: (kv[1].get("num") or 999, kv[0])):
            if ip not in have and serving(p):
                n += 1
                cur.append({"ip": ip, "name": "Pilot%d" % n, "enabled": True, "mark": ""})
                changed = True
        if changed:
            ctcl.replace_section("teslas", [(("#" if not t["enabled"] else "*" if t.get("mark") == "*" else "") + t["ip"],
                                             "%s, %s" % (t["name"] or "Pilot", t["ip"])) for t in cur])
        if heal_teslas(ctcl, both) or changed:
            ctcl.save()

    # ---- the console's way out: its own Exit (the shim's), or the launcher's
    def stop_pod(self):
        """The pod side only - its launcher, its MW4, the MFD bridge - and
        not a console on this same PC."""
        old = [p["pid"] for p in processes() if p["role"] in ("pod", "pod launcher", "MFD bridge")]
        if old:
            subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p)] for p in old], []),
                           capture_output=True, creationflags=0x08000000)
            time.sleep(1.5)
        self.bridge_stop()

    def pods_firestorm(self, run, wait=False):
        """The pods in service run Firestorm's pod side only while the
        console is up: started with it (afresh where a console has used it,
        as a pod's MW4 takes one console a run) - with wait, until they are
        drawing and listening - and back to Ready, no game, once it closes.
        The console's "who" says the same every few seconds, for a pod that
        missed this."""
        self.fs_live = run
        if not self.pods:
            return []
        ips = [p["ip"] for p in self.pods.list() if p["online"] and serving(p)]
        for ip in ips:
            try:
                self.pods.command(ip, "/firestorm", {"run": run, "fresh": run, "edition": self.edition})
            except ValueError:
                pass
        if run and wait and ips:
            self.message = "Starting the console: %d pod%s starting Firestorm first..." % (
                len(ips), "" if len(ips) == 1 else "s")
            time.sleep(3)
            until = time.time() + 60
            while time.time() < until:
                now = {p["ip"]: p for p in self.pods.list()}
                if all(ip not in now or not now[ip]["online"] or
                       (now[ip].get("game_up") and not now[ip].get("console_seen")
                        and now[ip].get("state") != "switching") for ip in ips):
                    break
                time.sleep(1)
            time.sleep(2)                       # its MW4 listening
        return ips

    def console_running(self):
        return bool(self.console_pid and process_alive(self.console_pid))

    def uses_match_window(self, edition=None):
        """The new match console replaces the stock one's screen in Ultimate only ([launcher] match_window,
        default on): Firestorm stays as it shipped."""
        return (edition or self.edition) == "ultimate" and \
            self.ini("launcher.ini").get("launcher", "match_window", "1") != "0"

    def match_window(self, force=False):
        """The match console's window: brought forward if it is open, else opened - when the console
        starts ([launcher] match_window, default on) or when asked (force)."""
        if not force and not self.uses_match_window():
            return {"opened": False}
        hw, _ = window_titled(MATCH_TITLE)
        if hw:
            window_in_front(hw)
            return {"opened": False, "forward": True}
        if not self.url:
            return {"opened": False}
        self.match_proc = open_match_window(self.url + "match.html")
        return {"opened": True}

    def match_window_close(self):
        hw, _ = window_titled(MATCH_TITLE)
        if hw:
            ctypes.windll.user32.PostMessageW(hw, 0x0010, 0, 0)     # WM_CLOSE

    def console_watch(self):
        """Find the console's MW4 once it is up; when it ends - however - the
        report printer goes too, and the launcher's window comes forward."""
        until = time.time() + 60
        pid = None
        while time.time() < until and not pid:
            time.sleep(2)
            pid = next((p["pid"] for p in processes() if p["role"] == "console"), None)
        if not pid:                             # it never came: the pods need not wait for it
            if not self.console_running():
                self.pods_firestorm(False)
            return
        self.console_pid = pid
        if self.role() != "pod":
            self.match_window()                 # the operator's match console, full screen
        threading.Thread(target=self.console_over_pod, args=(pid,), daemon=True).start()
        wait_process(pid)
        if self.console_pid != pid:
            return                              # a newer console's watcher has it
        self.console_pid = None
        subprocess.run(["taskkill", "/F", "/IM", "mw4print.exe"], capture_output=True, creationflags=0x08000000)
        self.message = "The console is closed. The pods leave Firestorm and show Ready."
        self.match_window_close()
        bring_forward("BattleTech Launcher")
        self.pods_firestorm(False)

    # The console's LOAD / LAUNCH button, in its 800x600 screen (tools\start-centre.ps1 clicks 672,580).
    LAUNCH_BUTTON = (600, 555, 760, 600)

    def console_over_pod(self, pid):
        """A pod on this PC shown full screen over the console's window (a
        one-monitor centre) hides the console's game setup. So: the console
        in front while it is being set up; the pod once it has loaded (its
        shim log's "RIO from game: 84" - it lights its panel) and LAUNCH is
        clicked on the console; the console again when the match is over (the
        pod resets its board, "RIO from game: 83", or waits for the console).
        Only on those changes, so switching windows by hand still works -
        except that the pod is not let stay always-on-top while the console
        is being set up. ("pod: in a mission" is no use: the pod says it as
        soon as it shows its idle cockpit, before any match.)"""
        log = os.path.join(self.edition_folder(self.edition), "shim-ctcl2.log")
        try:
            pos = os.path.getsize(log)
        except OSError:
            pos = 0
        state, shown, down, front = "setup", None, False, None
        asked, seen_live, reclaim = 0, False, 0  # (the match console's match: asked the console when; seen in one;
                                                 # its window kept in front until)
        pod_pid, looked = None, 0
        while process_alive(pid) and self.console_pid == pid:
            try:
                if os.path.getsize(log) < pos:
                    pos = 0                             # the pod restarted: a new log
                with open(log, encoding="latin-1", errors="replace") as f:
                    f.seek(pos)
                    for line in f.read().splitlines():
                        if "RIO from game: 84" in line and state == "setup":
                            state = "loaded"
                        elif "RIO from game: 83" in line or "pod: waiting for the console" in line:
                            state = "setup"
                    pos = f.tell()
            except OSError:
                pass
            if not (pod_pid and process_alive(pod_pid)) and time.time() - looked > 5:
                looked = time.time()
                pod_pid = next((p["pid"] for p in processes() if p["role"] == "pod"), None)
                shown = None
            con, con_rect = main_window(pid)
            mwin, mrect = window_titled(MATCH_TITLE)
            if mwin:                                    # the match console (match.html) stands in for the console's screen
                con, con_rect = mwin, mrect
            pod, pod_rect = main_window(pod_pid) if pod_pid else (None, None)
            if mwin:
                step = self.match.job.get("step")
                if step == "running" and state != "match" and not self.match_over:
                    state = "match"                     # launched from it: the pod comes forward
                if step != "running":
                    self.match_over = False
                if state == "match" and time.time() - asked > 2:
                    # the match over: no pod in one any more (the console says; the pod's log need not)
                    asked = time.time()
                    try:
                        live = any(p.get("game_state") in (2, 3) for p in self.match.link.state().get("pod", []))
                    except Exception:
                        live = True
                    if live:
                        seen_live = True
                    elif seen_live:
                        state, seen_live, self.match_over = "setup", False, True
                        reclaim = time.time() + 25     # the pod's screens change after a match, taking the front
            if con and pod and overlaps(con_rect, pod_rect):
                if state == "loaded" and not mwin:
                    now = clicked_in(con, self.LAUNCH_BUTTON) and ctypes.windll.user32.GetForegroundWindow() == con
                    if down and not now:                # released: LAUNCH pressed
                        state = "match"
                    down = now
                if state == "match":
                    if shown != "match":
                        window_in_front(pod)
                        shown = "match"
                        print("windows: the pod in front (the match is on)")
                elif shown != "setup" or topmost(pod) or front != con or (mwin and fg_pid() == pid) or                         (mwin and time.time() < reclaim and fg_pid() in (pid, pod_pid)):
                    # (the console's own screen in front while the match console stands in for it: never wanted)
                    window_in_front(con, behind=pod)    # (front: the match console's window may come after the console's)
                    shown, front = "setup", con
                    print("windows: the %s in front" % ("match console" if mwin else "console"))
            time.sleep(0.05 if state == "loaded" else 0.5)

    def console_stop(self):
        """Close the console - only the console: a pod on this same PC, and
        the pods on the network, are left as they are."""
        watched = self.console_pid
        pid = watched or next((p["pid"] for p in processes() if p["role"] == "console"), None)
        if pid:
            close_process(pid, wparam=CONSOLE_CLOSE_NOW)
        subprocess.run(["taskkill", "/F", "/IM", "mw4print.exe"], capture_output=True, creationflags=0x08000000)
        self.message = "The console is closed. The pods leave Firestorm and show Ready."
        if not watched:                         # else its watcher does this
            threading.Thread(target=self.pods_firestorm, args=(False,), daemon=True).start()

    def firestorm_off(self):
        """The console's Firestorm closed, and its pods back to Ready, at
        once - before a 3.0 battle takes the pods."""
        pid = self.console_pid or next((p["pid"] for p in processes() if p["role"] == "console"), None)
        self.console_pid = None                 # its watcher stands down
        if pid:
            self.message = "Closing the Firestorm console first..."
            close_process(pid, wparam=CONSOLE_CLOSE_NOW)
            subprocess.run(["taskkill", "/F", "/IM", "mw4print.exe"], capture_output=True, creationflags=0x08000000)
        if pid or self.fs_live:
            self.pods_firestorm(False)

    def bt3_off(self):
        """A 3.0 battle this PC runs ended, and its pods back to Ready -
        before the console's Firestorm takes them."""
        if self.bt3.available and (self.bt3.running() or getattr(self, "bt3_pods_in", [])):
            self.message = "Ending the 3.0 battle first..."
            self.bt3.stop()
            self.bt3_leave()

    # ---- 3.0 on a centre's console: its pods in service join the battle
    def bt3_pods(self):
        if not self.pods or self.role() == "pod":
            return None
        pods = [p for p in self.pods.list() if p["online"] and serving(p) and "bt3" in (p.get("games") or [])]
        return pods or None

    def bt3_start(self, body, human):
        if self.pods and self.role() != "pod":
            self.firestorm_off()                # the pods play one game at a time
        pods = self.bt3_pods()
        msg = self.bt3.start(body, human, pods)
        if pods:
            host = podagent.own_ip()
            names = self.bt3.ini()

            def send():
                time.sleep(1.5)                 # the hub up and listening
                for p, seat in zip(pods, self.bt3.seats):
                    try:
                        self.pods.command(p["ip"], "/bt3/join", {"host": host, "seat": seat, "name": p.get("name", "")})
                    except ValueError as e:
                        self.message = "%s did not join: %s" % (p.get("name") or p["ip"], e)
                self.bt3_pods_in = [p["ip"] for p in pods]
                threading.Thread(target=self.bt3_watch, daemon=True).start()
            threading.Thread(target=send, daemon=True).start()
        return msg

    def bt3_watch(self):
        """When the console's battle ends, its pods' cockpits go too."""
        proc = self.bt3.proc
        while proc and proc.poll() is None:
            time.sleep(1)
        self.bt3_leave()

    def bt3_leave(self):
        for ip in getattr(self, "bt3_pods_in", []):
            try:
                self.pods.command(ip, "/bt3/leave", {})
            except ValueError:
                pass
        self.bt3_pods_in = []

    # ---- MFD boards (mfdtest.py): find them, tell each which MFD it is, test pictures
    def mfd_mod(self):
        import mfdtest
        import mfdflash
        if self.mfd_tester is None:
            self.mfd_tester = mfdtest.Tester()
            self.mfd_flasher = mfdflash.Flasher()
        return mfdtest

    def mfd_tint(self):
        return (self.ini("shim.ini").get("mfd", "tint", "FFFFFF") or "FFFFFF").upper()

    def tint_boards(self, ports=None):
        """Give the MFD boards the MFD colour (the windows' [mfd] tint): they
        keep it, and show the game's grey picture through it. The bridge and
        the test pictures hold the ports, so they step aside meanwhile.
        Returns the ports that could not take it (older firmware, gone)."""
        mt = self.mfd_mod()
        if mt.serial is None or self.mfd_flasher.running:
            return []
        ports = ports if ports is not None else ([b["port"] for b in self.mfd_boards] or self.bridge_ports())
        if not ports:
            return []
        bridge, testing = self.bridge_running(), self.mfd_tester.running
        self.bridge_stop()
        self.mfd_tester.stop()
        rgb, failed = self.mfd_tint(), []
        for port in ports:
            try:
                d = mt.set_tint(port, rgb)
                if d["tint"] is None:
                    failed.append(port)
                for b in self.mfd_boards:
                    if b["port"] == port:
                        b.update(d)
            except (ValueError, OSError):
                failed.append(port)
        if testing:
            self.mfd_tester.start(self.mfd_boards, self.game)
        if bridge:
            self.bridge_start()
        return failed

    def mfd_state(self):
        mt = self.mfd_mod()
        import mfdflash
        shim = self.ini("shim.ini")
        me = self.ini("launcher.ini")
        return {"available": mt.serial is not None, "boards": self.mfd_boards,
                "testing": self.mfd_tester.running, "errors": self.mfd_tester.errors(),
                "recorded": mt.recorded(self.game), "stream": shim.get("stream", "enable", "0") == "1",
                "bridge": self.bridge_running(), "bridge_auto": me.get("mfd", "bridge", "1") == "1",
                "bridge_ports": self.bridge_ports(), "bridge_found": self.bridge_files() is not None,
                "bridge_log": self.bridge_log_tail(), "new": self.mfd_new,
                "flashing": self.mfd_flasher.running, "flash": self.mfd_flasher.state(),
                "firmware": mfdflash.firmware_version(), "firmware_found": mfdflash.firmware_dir() is not None,
                "tint": self.mfd_tint()}

    def mfd_scan(self):
        mt = self.mfd_mod()
        self.mfd_tester.stop()
        if mt.serial is None:
            raise ValueError("this launcher has no pyserial, which MFD boards need")
        self.mfd_not_flashing()
        self.bridge_stop()                      # it holds the boards' ports
        self.mfd_boards = mt.scan()
        import mfdflash
        self.mfd_new = mfdflash.candidates([b["port"] for b in self.mfd_boards])
        # Boards just flashed take the MFD chosen for them on the flash screen.
        numbered, failed = [], []
        for port, job in self.mfd_flasher.state().items():
            n = self.mfd_numbers.pop(port, None) if job["done"] else None
            if not n or job["error"]:
                continue
            if not any(b["port"] == port for b in self.mfd_boards):
                failed.append("%s (not answering as an MFD board)" % port)
                continue
            try:
                self.give_mfd(mt, port, n)
                numbered.append("%s is MFD %d" % (port, n))
            except (ValueError, OSError) as e:
                failed.append("%s: %s" % (port, e))
        self.mfd_flasher.clear()
        self.remember_boards()
        self.tint_boards([b["port"] for b in self.mfd_boards if b.get("tint") not in (None, self.mfd_tint())])
        self.message = "Found %d MFD board%s%s." % (
            len(self.mfd_boards), "" if len(self.mfd_boards) == 1 else "s",
            ", and %d without its firmware" % len(self.mfd_new) if self.mfd_new else "")
        if numbered:
            self.message += " " + ", ".join(numbered) + "."
        if failed:
            self.message += " Not given its MFD: " + "; ".join(failed) + "."
        return self.mfd_state()

    def mfd_refresh(self):
        """The saved MFD ports gone (another PC, a board in another USB socket):
        find the boards again, so the bridge opens where they are now. Boards
        keep their MFD number themselves, so nothing is swapped - only found.
        Returns a note for the page, or ""."""
        want = self.bridge_ports()
        if not want or (self.mfd_flasher is not None and self.mfd_flasher.running):
            return ""
        try:
            import mfdflash
            if mfdflash.serial is None:
                return ""
            here = {p["port"] for p in mfdflash.candidates()}
            if all(p in here for p in want):
                return ""
            self.mfd_mod()
            message = self.message
            self.mfd_scan()
            self.message = message
        except Exception as e:                  # noqa: BLE001 - the bridge starts on what it had
            return " The MFD boards were not on %s and finding them again failed: %s." % (", ".join(want), e)
        now = self.bridge_ports()
        return " The MFD boards had moved from %s: found them on %s." % (", ".join(want), ", ".join(now) or "no port")

    def plasma_ports(self):
        """The LED sign's boards on this PC (firmware/rp2040-plasma), or None
        without pyserial."""
        mt = self.mfd_mod()
        if mt.serial is None:
            return None
        return sorted(p.device for p in mt.serial.tools.list_ports.comports() if (p.vid, p.pid) == PLASMA_ID)

    def plasma_state(self):
        ports = self.plasma_ports()
        return {"available": ports is not None, "boards": ports or []}

    def plasma_send(self, body):
        """Bytes for the LED sign - the page builds them, as the game's: Try it's
        sign, or a test pattern - to every sign board on this PC."""
        mt = self.mfd_mod()
        ports = self.plasma_ports()
        if ports is None:
            raise ValueError("this launcher has no pyserial, which the LED sign needs")
        if not ports:
            raise ValueError("no LED sign on this PC: plug in its board (USB 1209:0004)")
        data = bytes(int(b) & 0xFF for b in body.get("bytes") or [])
        sent, busy = [], []
        for port in ports:
            try:
                with mt.serial.Serial(port, 9600, timeout=1, write_timeout=2) as s:
                    s.write(data)
                sent.append(port)
            except (mt.serial.SerialException, OSError):
                busy.append(port)
        if not sent:
            raise ValueError("the sign on %s is in use - the pod's game has it while it runs" % ", ".join(busy))
        return {"message": "On the sign (%s)." % ", ".join(sent), "boards": ports}

    def mfd_not_flashing(self):
        if self.mfd_flasher.running:
            raise ValueError("boards are being flashed: wait for them to finish")

    def mfd_flash(self, body):
        """Put the MFD firmware on the boards on these ports, in the background:
        the page follows it in mfd_state()["flash"] and finds the boards again after."""
        import mfdflash
        self.mfd_mod()
        ports = [p for p in body.get("ports") or [] if p]
        if not ports:
            raise ValueError("no boards to flash")
        if mfdflash.firmware_dir() is None:
            raise ValueError("the MFD firmware images are not with this launcher")
        known = {b["port"] for b in self.mfd_boards} | {d["port"] for d in self.mfd_new}
        if any(p not in known for p in ports):
            raise ValueError("Find boards first: %s is not a board found here" % ", ".join(p for p in ports if p not in known))
        numbers = {}                    # the MFD each board becomes once flashed, if the page chose one
        for p, n in (body.get("mfds") or {}).items():
            if p in ports and str(n) in ("1", "2", "3", "4", "5"):
                numbers[p] = int(n)
        if len(set(numbers.values())) < len(numbers):
            raise ValueError("two boards cannot both be the same MFD")
        self.mfd_tester.stop()
        self.bridge_stop()
        for p in ports:
            self.mfd_numbers.pop(p, None)
        self.mfd_numbers.update(numbers)
        self.mfd_flasher.start(ports)
        self.message = "Flashing %s with %s..." % (", ".join(ports), mfdflash.firmware_version())
        return self.mfd_state()

    def give_mfd(self, mt, port, n):
        """The board on port is MFD n (0: none); one that was MFD n before is no MFD."""
        for b in self.mfd_boards:
            if n and b["port"] != port and b["mfd"] == n:
                b.update(mt.assign(b["port"], 0))
        done = mt.assign(port, n)
        for b in self.mfd_boards:
            if b["port"] == port:
                b.update(done)

    def mfd_assign(self, body):
        """A board is MFD n now; one that was MFD n before is no MFD."""
        mt = self.mfd_mod()
        self.mfd_not_flashing()
        port, n = body["port"], int(body.get("mfd") or 0)
        testing = self.mfd_tester.running
        self.mfd_tester.stop()
        self.bridge_stop()
        self.give_mfd(mt, port, n)
        self.remember_boards()
        self.message = "%s is %s." % (port, "MFD %d" % n if n else "no MFD")
        if testing:
            self.mfd_tester.start(self.mfd_boards, self.game)
        return self.mfd_state()

    def mfd_test(self, body):
        self.mfd_mod()
        self.mfd_not_flashing()
        if body.get("on"):
            if not self.mfd_boards:
                raise ValueError("no MFD boards found yet: Find boards first")
            self.bridge_stop()
            self.mfd_tester.start(self.mfd_boards, self.game)
            self.message = "Test pictures on %d board%s." % (len(self.mfd_boards), "" if len(self.mfd_boards) == 1 else "s")
        else:
            self.mfd_tester.stop()
            self.message = "Test pictures stopped."
        return self.mfd_state()

    def mfd_record(self, body):
        mt = self.mfd_mod()
        self.mfd_not_flashing()
        port = int(self.ini("shim.ini").get("stream", "port", "9110") or 9110)
        again = self.bridge_running()           # the stream takes one client: the bridge steps aside
        self.bridge_stop()
        if again:
            time.sleep(0.5)                     # until the shim sees it go
        try:
            done = mt.record(self.game, float(body.get("seconds") or 4), port)
        finally:
            if again:
                self.bridge_start()
        self.message = "Recorded MFD %s from the game." % ", ".join(map(str, done))
        return self.mfd_state()

    def mfd_forget(self):
        mt = self.mfd_mod()
        for n in mt.recorded(self.game):
            os.remove(mt.rec_path(self.game, n))
        self.message = "Recordings deleted: the test pictures are drawn ones again."
        return self.mfd_state()

    def mfd_stream(self, body):
        """[stream] enable: the shim serves the MFD pictures, for the bridge (and recording)."""
        shim = self.ini("shim.ini")
        shim.set("stream", "enable", "1" if body.get("on") else None)
        shim.save()
        self.message = "The game streams its MFDs (from the next start)." if body.get("on") else "MFD streaming off."
        return self.mfd_state()

    # ---- the MFD bridge (battlepod's tools/bridge.py): the game's MFD
    # pictures, from its stream port, to the boards. Started with the pod
    # when boards are assigned; a program of its own, so it runs on when
    # this page closes, and is found again by its command line.
    bridge_note = ""

    def bridge_files(self, game="firestorm"):
        """(bridge.py, profile, layout) for a game - Firestorm's five MFDs,
        or BattleTech 3.0's panel (battlepod) - beside this launcher in a
        packaged copy, else in the battlepod tree round it."""
        top = os.path.normpath(os.path.join(HERE, "..", ".."))
        prof, lay = ("firestorm-5.07", "firestorm-mfds") if game == "firestorm" else ("battletech-13.1.8", "milestone-mfd")
        for script, profile, layout in (
                (os.path.join(HERE, "bridge.py"), os.path.join(HERE, prof), os.path.join(HERE, lay)),
                (os.path.join(top, "tools", "bridge.py"), os.path.join(top, "profiles", prof),
                 os.path.join(top, "layouts", lay))):
            if all(os.path.isfile(f) for f in (script, profile, layout)):
                return script, profile, layout
        return None

    def remember_boards(self):
        """The ports of the boards that are an MFD: what the bridge opens."""
        me = self.ini("launcher.ini")
        ports = [b["port"] for b in self.mfd_boards if b.get("mfd")]
        me.set("mfd", "ports", ",".join(ports) or None)
        me.save()

    def bridge_ports(self):
        return [p.strip() for p in self.ini("launcher.ini").get("mfd", "ports", "").split(",") if p.strip()]

    def bridge_wanted(self):
        return (self.ini("launcher.ini").get("mfd", "bridge", "1") == "1" and bool(self.bridge_ports())
                and self.bridge_files() is not None)

    def bridge_pids(self):
        return [p["pid"] for p in processes() if p["role"] == "MFD bridge"]

    def bridge_running(self):
        return bool(self.bridge_pids())

    def bridge_start(self, game="firestorm"):
        import mfdtest
        files = self.bridge_files(game)
        self.bridge_note = ""
        if files is None:
            raise ValueError("the MFD bridge (bridge.py) is not with this launcher")
        self.bridge_note = self.mfd_refresh()
        if not self.bridge_ports():
            raise ValueError("no board is an MFD yet: Find boards, then give each its MFD")
        self.bridge_stop()
        if self.mfd_tester is not None:
            self.mfd_tester.stop()              # the test pictures hold the same ports
        for port in self.bridge_ports():        # the MFD colour, which a console may have changed
            try:
                mfdtest.set_tint(port, self.mfd_tint())
            except (ValueError, OSError) as e:
                self.bridge_note += " The MFD colour did not reach %s: %s." % (port, e)
        script, profile, layout = files
        shim = self.ini("shim.ini")
        if game == "firestorm" and shim.get("stream", "enable", "0") != "1":
            self.bridge_note = " The game does not stream its MFDs (Cab & screens, MFD boards): the boards stay dark."
        argv = [sys.executable, script, "--game", game, "--profile", profile, "--layout", layout]
        if game == "firestorm":
            argv += ["--stream-port", shim.get("stream", "port", "9110") or "9110"]
        else:
            argv += ["--pod-port", str(BT3_RIO_PORT)]
        for port in self.bridge_ports():
            argv += ["--serial", "%s@%d" % (port, mfdtest.BAUD)]
        log = open(self.path("bridge.log"), "w", encoding="utf-8")
        # A process group of its own, no window: it outlives this launcher.
        subprocess.Popen(argv, cwd=os.path.dirname(script), stdout=log, stderr=subprocess.STDOUT,
                         stdin=subprocess.DEVNULL, creationflags=0x08000000 | 0x00000200)
        log.close()

    def bridge_stop(self):
        pids = self.bridge_pids()
        if pids:
            subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p)] for p in pids], []),
                           capture_output=True, creationflags=0x08000000)
            time.sleep(0.3)                     # until Windows lets go of its serial ports

    def bridge_log_tail(self, n=8):
        try:
            with open(self.path("bridge.log"), encoding="utf-8", errors="replace") as f:
                return [l.rstrip() for l in f.readlines()[-n:]]
        except OSError:
            return []

    def mfd_bridge(self, body):
        """Start or stop the bridge now; or whether it starts with the pod."""
        if "auto" in body:
            me = self.ini("launcher.ini")
            me.set("mfd", "bridge", None if body["auto"] else "0")
            me.save()
            self.message = "The bridge starts with the pod." if body["auto"] else "The bridge is started by hand."
        if "on" in body:
            if body["on"]:
                self.bridge_start()
                self.message = "MFD bridge started on %s.%s" % (", ".join(self.bridge_ports()), self.bridge_note)
            else:
                self.bridge_stop()
                self.message = "MFD bridge stopped."
        return self.mfd_state()

    def logs(self):
        out = {}
        p = self.path("bridge.log")
        if os.path.exists(p):
            out["bridge"] = self.bridge_log_tail(12)
        for role in ("ctcl2", "ctcl1", "launcher", "mw4print"):
            p = self.run_path("shim-%s.log" % role)
            if os.path.exists(p):
                with open(p, encoding="latin-1", errors="replace") as f:
                    out[role] = [l.rstrip() for l in f.readlines()[-12:]]
        return out

    # ---- the health check (the home screen): what would stop a match, or
    # spoil one, found before Start. Reads only: no port is opened, no file
    # written, so it is safe while the game runs.
    def health(self):
        checks = []

        def add(id, title, level, text, fix=None, fix_label=None):
            checks.append({"id": id, "title": title, "level": level, "text": text,
                           "fix": fix, "fix_label": fix_label})

        shim, opts, me = self.ini("shim.ini"), self.ini("options.ini"), self.ini("launcher.ini")
        role = me.get("launcher", "role", "pod")

        # The game and the shim.
        if not os.path.exists(self.path("MW4.exe")):
            add("game", "Game files", "bad", "No MW4.exe in %s." % self.game, "pc", "This PC")
        elif not (os.path.exists(self.path("ddraw.dll")) and os.path.exists(self.path("fsrun.exe"))):
            add("game", "Game files", "bad", "The shim (ddraw.dll and fsrun.exe) is not installed in the game folder.",
                "pc", "This PC")
        else:
            add("game", "Game files", "ok", "MW4.exe and the shim are in place.")

        # The pod list (the console), or the console's address (a pod).
        if role in ("console", "both"):
            ctcl = self.ini("ctcl.ini")
            fixable = heal_teslas(ctcl, role == "both")      # on this copy only: nothing is saved
            usable = game_teslas(ctcl)
            names = [t["name"] for t in self.teslas_all() if t["enabled"]]
            if not usable:
                add("pods", "Pod list", "bad", "ctcl.ini lists no pod the console can use: it would stop with "
                    "\"no valid tesla infos\". This PC's own pod is %s." % LOCAL_POD, "console", "Console")
            elif fixable:
                add("pods", "Pod list", "warn", "%d pod%s; Start will tidy ctcl.ini first (%s)." % (
                    len(usable), "" if len(usable) == 1 else "s", ", ".join(fixable)), "console", "Console")
            else:
                add("pods", "Pod list", "ok", "%d pod%s: %s." % (len(usable), "" if len(usable) == 1 else "s",
                                                               ", ".join(names[:6]) + (" ..." if len(names) > 6 else "")))
        if role == "pod":
            addr = self.console_addr()
            if not addr:
                add("console", "Console", "warn", "This pod does not know the console's address: no pilot roster "
                    "or rank on the sign.", "pc", "This PC")
            else:
                host, _, port = addr.partition(":")
                try:
                    socket.create_connection((host, int(port or POD_PORT)), timeout=1.5).close()
                    add("console", "Console", "ok", "The console's launcher answers at %s." % addr)
                except OSError:
                    add("console", "Console", "warn", "The console's launcher at %s does not answer: is it on, "
                        "with its launcher open?" % addr, "pc", "This PC")

        # Screens: every monitor the settings name is plugged in, every placed window on one.
        mons = monitors()
        nums = {m["n"] for m in mons}
        pod_main = lambda k, d: shim.get("main.ctcl2", k, shim.get("main", k, d))
        lost = []
        if pod_main("fullscreen", "0") == "1" and int(pod_main("monitor", "1") or 1) not in nums:
            lost.append("the main view's monitor %s" % pod_main("monitor", "1"))
        rm = shim.get("radar", "monitor", "")
        if rm.isdigit() and shim.get("radar", "show", "1") != "0" and int(rm) not in nums:
            lost.append("the radar's monitor %s" % rm)

        def on_screen(x, y):
            return any(m["x"] <= x < m["x"] + m["w"] and m["y"] <= y < m["y"] + m["h"] for m in mons)
        mfd_wins = shim.get("mfd", "layout", "windows") == "wall" and ("mfd_wall",) or MFD_WINDOWS[:5]
        shown = [s for s in mfd_wins if shim.get(s, "show", "1") != "0"]
        if shim.get("radar", "show", "1") != "0" and not rm.isdigit():
            shown.append("radar")
        if shim.get("plasma", "enabled", "1") == "1" and shim.get("plasma", "show", "1") != "0":
            shown.append("plasma")
        titles = {s: t for s, t, _, _ in WINDOWS}
        for sec in shown:
            x, y = shim.get(sec, "x", ""), shim.get(sec, "y", "")
            if re.match(r"^-?\d+$", x or "") and re.match(r"^-?\d+$", y or "") and not on_screen(int(x) + 8, int(y) + 8):
                lost.append(titles.get(sec, sec) + " window")
        w, h = opts.get("graphics options", "screenwidth", "800"), opts.get("graphics options", "screenheight", "600")
        if lost:
            add("screens", "Screens", "warn", "Off every monitor now: %s. A monitor unplugged, or the "
                "desktop rearranged?" % ", ".join(lost), "displays", "Screens")
        else:
            add("screens", "Screens", "ok", "%d monitor%s; the game at %s x %s, %s-bit." % (
                len(mons), "" if len(mons) == 1 else "s", w, h, opts.get("graphics options", "bitdepth", "32")))
        if opts.get("graphics options", "bitdepth", "32") == "32" and (w, h) == ("1600", "1200"):
            add("mode", "Resolution", "warn", "At 32-bit and 1600 x 1200 the MFDs go black: pick a wide size "
                "or 16-bit.", "graphics", "Graphics")

        # MFD boards: listed from USB, never opened (the bridge may hold them).
        mfd_windows = bool(shown and any(s in MFD_WINDOWS for s in shown))
        want = self.bridge_ports()
        try:
            import mfdflash
            here = [p["port"] for p in mfdflash.candidates()] if mfdflash.serial is not None else None
        except Exception:                       # pyserial missing or broken: the boards cannot be checked
            here = None
        if here is None:
            add("mfds", "MFD boards", "warn" if want else "info",
                "This launcher has no pyserial: the MFD boards cannot be reached.", "mfds", "MFD boards")
        elif want:
            gone = [p for p in want if p not in here]
            if gone:
                which = ("None of the %d MFD boards is plugged in (%s)." % (len(want), ", ".join(want))
                         if len(gone) == len(want) else
                         "Not plugged in: %s, of the %d MFD boards." % (", ".join(gone), len(want)))
                if mfd_windows:
                    add("mfds", "MFD boards", "warn", which + " The MFDs still show in their windows.",
                        "mfds", "MFD boards")
                else:
                    add("mfds", "MFD boards", "bad", which + " The MFD windows are off, so those MFDs show "
                        "nowhere: plug the boards in, or turn on MFD windows under Screens.", "displays", "Screens")
            elif shim.get("stream", "enable", "0") != "1":
                add("mfds", "MFD boards", "warn", "%d board%s on %s, but the game does not stream its MFDs to "
                    "them: they stay dark." % (len(want), "" if len(want) == 1 else "s", ", ".join(want)),
                    "mfds", "MFD boards")
            else:
                add("mfds", "MFD boards", "ok", "%d board%s on %s." % (len(want), "" if len(want) == 1 else "s",
                                                                     ", ".join(want)))
        elif mfd_windows:
            add("mfds", "MFD boards", "ok", "No boards set up: the MFDs show in windows on screen." +
                (" %d new board%s found on USB." % (len(here), "" if len(here) == 1 else "s") if here else ""))
        else:
            add("mfds", "MFD boards", "bad", "No MFD boards set up, and the MFD windows are off: the MFDs show "
                "nowhere.", "mfds", "MFD boards")

        # The cockpit's controls: the controllers the axes are bound to, connected.
        if role in ("pod", "both"):
            sticks = joysticks()

            def found(spec):
                spec = spec.lstrip("-").rsplit(".", 1)[0]
                if spec.startswith("#"):
                    return any(str(j["n"]) == spec[1:] for j in sticks)
                if re.match(r"^[0-9A-Fa-f]{4}:[0-9A-Fa-f]{4}$", spec):
                    return any(j["ids"].upper() == spec.upper() for j in sticks)
                return any(spec.lower() in j["name"].lower() for j in sticks)
            if shim.get("joy", "enabled", "1") == "1":
                bound = {}
                for a, d in JOY_AXES.items():
                    spec = joy_get(shim, a, d)
                    if spec:
                        bound.setdefault(spec.lstrip("-").rsplit(".", 1)[0], []).append(a)
                missing = [dev for dev in bound if not found(dev)]
                pad = shim.get("pad", "enabled", "1") == "1" and pads()
                if missing:
                    add("controls", "Controls", "warn", "Not connected: %s.%s" % (", ".join(missing),
                        " A gamepad and the keyboard still work." if pad else " The keyboard still works."),
                        "cabcontrols", "Cockpit controls")
                else:
                    add("controls", "Controls", "ok", ", ".join(j["name"] for j in sticks) + " connected."
                        if sticks else "Keyboard" + (" and gamepad." if pad else "."))
            else:
                add("controls", "Controls", "info", "USB controllers are off: keyboard%s." % (
                    " and gamepad" if pads() else ""), "cabcontrols", "Cockpit controls")

            # The LED sign, when its window is off: the sign is then the only place the name shows.
            if shim.get("plasma", "enabled", "1") == "1" and shim.get("plasma", "show", "1") == "0":
                signs = self.plasma_ports()
                if signs is not None and not signs:
                    add("plasma", "Plasma sign", "warn", "The sign's window is off and no LED sign is plugged in: "
                        "the pilot's name shows nowhere.", "plasma", "Plasma sign")

        # The graphics card.
        g = self.gpu or {}
        if g.get("error"):
            add("gpu", "Graphics card", "info", "Could not read the graphics cards: %s" % g["error"])
        elif g.get("discrete"):
            # gpu.py sets Windows' preference, but MW4 draws through DirectDraw /
            # Direct3D 7, which ignores it: the game stays on the card that drives the screen.
            add("gpu", "Graphics card", "info", "%s is set as the game's card in Windows, but the game draws "
                "through DirectDraw, which ignores that setting: it renders on the card that drives "
                "the screen." % g["discrete"])

        if self.edition_available("ultimate"):
            add("ultimate", EDITIONS["ultimate"], "ok", "Installed: Firestorm with the MechWarrior 4: Mercenaries arenas"
                " (%s)." % self.edition_folder("ultimate"))
        running = [p["role"] for p in processes()]
        level = "bad" if any(c["level"] == "bad" for c in checks) else \
            "warn" if any(c["level"] == "warn" for c in checks) else "ok"
        return {"level": level, "checks": checks, "running": running, "role": role,
                "bt3": self.bt3.available, "bt3_running": bool(self.bt3.available and self.bt3.running()),
                "rp": self.rp.available, "rp_running": bool(self.rp.available and self.rp.running()),
                "rp4": self.rp4.available, "rp4_running": bool(self.rp4.available and self.rp4.running()),
                "edition": self.edition, "editions": EDITIONS, "ultimate": self.edition_available("ultimate")}


# ------------------------------------------------------------ pilots
# The console's list of 'Mechs, which a pod goes by: every chassis in
# alphabetical order, each followed by its Resource\Variants files; a 'Mech's
# index is its place in it from 1 (read from a running console's memory, and
# rebuilt from these 65 chassis and the variant files exactly).
CHASSIS = [
    "Annihilator", "Archer", "Arctic Wolf", "Ares", "Argus", "AssassinII", "Atlas", "Avatar", "Awesome",
    "Battlemaster", "BattlemasterIIC", "Behemoth", "BehemothII", "Black Hawk", "Black Knight", "Black Lanner",
    "Brigand", "Bushwacker", "Catapult", "Cauldron-Born", "Chimera", "Commando", "Cougar", "Cyclops", "Daishi",
    "Deimos", "Dragon", "Fafnir", "Flea", "Gladiator", "Grizzly", "Hauptmann", "Hellhound", "Hellspawn",
    "Highlander", "HollanderII", "Hunchback", "Kodiak", "Loki", "Longbow", "Mad Cat", "Mad Cat MKII", "Masakari",
    "Mauler", "Nova Cat", "Osiris", "Owens", "Puma", "Raven", "Rifleman", "Ryoken", "Shadow Cat", "Solitaire",
    "Sunder", "Templar", "Thanatos", "Thor", "Uller", "Urbanmech", "Uziel", "Victor", "Vulture", "Warhammer",
    "Wolfhound", "Zeus",
]
NAME_MAX = 15            # the console's name box, and what fits the plasma sign large


def mech_table(game):
    """[(chassis, variant file name or "")] in the console's order."""
    d = os.path.join(game, "resource", "Variants")
    files = [f[:-4] for f in os.listdir(d) if f.lower().endswith(".mw4")] if os.path.isdir(d) else []
    ch = sorted(CHASSIS, key=str.lower)
    out = []
    for c in ch:
        out.append((c, ""))
        mine = [f for f in files if f.lower().startswith(c.lower() + " ") and
                max((c2 for c2 in ch if f.lower().startswith(c2.lower() + " ")), key=len) == c]
        out += [(c, f) for f in sorted(mine, key=str.lower)]
    return out


def mech_images(game):
    """chassis -> its picture in the game's hsh\\Mechs (the battle report's
    portraits), matched loosely: "Arctic Wolf" is arctic wolf.bmp, "Mad Cat
    MKII" mad cat mk.ii.bmp. Behemoth, Behemoth II, Longbow and Victor have
    none."""
    norm = lambda s: re.sub(r"[^a-z0-9]", "", s.lower())
    out = {}
    d = os.path.join(game, "hsh", "Mechs")
    if os.path.isdir(d):
        files = {norm(f[:-4]): f for f in os.listdir(d) if f.lower().endswith(".bmp")}
        out = {c: "hsh/Mechs/" + files[norm(c)] for c in CHASSIS if norm(c) in files}
    # The ones it has none of, from the radar's turning model by
    # tools/mechbust.py (profiles\portraits\<chassis>.png).
    d = os.path.join(game, "profiles", "portraits")
    if os.path.isdir(d):
        files = {norm(f[:-4]): f for f in os.listdir(d) if f.lower().endswith(".png")}
        out.update({c: "profiles/portraits/" + files[norm(c)] for c in CHASSIS
                    if c not in out and norm(c) in files})
    return out


def mech_schematics(game):
    """chassis -> the radar's damage diagram of it (hsh\\radar\\hud), for a
    'Mech with no portrait: the game drew Longbow and Victor that way and
    nowhere else. The Behemoths have neither."""
    d = os.path.join(game, "hsh", "radar", "hud")
    if not os.path.isdir(d):
        return {}
    norm = lambda s: re.sub(r"[^a-z0-9]", "", s.lower())
    have = mech_images(game)
    files = {norm(f[:-4]): f for f in os.listdir(d) if f.lower().endswith(".bmp")}
    return {c: "hsh/radar/hud/" + files[norm(c)] for c in CHASSIS if c not in have and norm(c) in files}


class Pilots:
    """The roster (profiles\\profiles.json) and who sits in which pod
    (profiles\\assign.ini, which the console's shim reads at LOAD)."""

    def __init__(self, game):
        self.game = game
        self.dir = os.path.join(game, "profiles")
        self.lock = threading.Lock()

    def _path(self, name):
        return os.path.join(self.dir, name)

    def roster(self):
        try:
            with open(self._path("profiles.json"), encoding="utf-8") as f:
                return json.load(f)
        except (OSError, ValueError):
            return []

    def _write_roster(self, r):
        os.makedirs(self.dir, exist_ok=True)
        tmp = self._path("profiles.json.tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(r, f, indent=1)
        os.replace(tmp, self._path("profiles.json"))

    def mechs(self):
        t = mech_table(self.game)
        groups = {}
        for c, v in t:
            groups.setdefault(c, [])
            if v:
                groups[c].append({"file": v, "label": v[len(c):].strip()})
        return {"chassis": [c for c in sorted(CHASSIS, key=str.lower)], "variants": groups,
                "images": mech_images(self.game), "schematics": mech_schematics(self.game),
                "specs": self.specs(), "livery": self.livery()}

    def livery(self):
        """The camo and unit pictures tools/livery.py read off the console:
        a /game/ path for each number that has one."""
        d = os.path.join(self.dir, "livery")

        def pics(kind, n):
            return {i: "profiles/livery/%s_%02d.png" % (kind, i) for i in range(1, n + 1)
                    if os.path.exists(os.path.join(d, "%s_%02d.png" % (kind, i)))}
        return {"camos": CAMOS, "units": UNITS, "camo": pics("camo", CAMOS), "unit": pics("unit", UNITS)}

    def specs(self):
        """What tools/mechcat.py read off the game's own screens, by 'Mech
        name ("Loki", "Loki B"): statistics and weapons. Empty until it runs."""
        try:
            with open(self._path("mechs.json"), encoding="utf-8") as f:
                cat = json.load(f)
        except (OSError, ValueError):
            return {}
        # and what tools/mechequip.py read off the variants: jump jets, ECM, Beagle probe, AMS, IFF jammer
        try:
            with open(self._path("equipment.json"), encoding="utf-8") as f:
                eq = json.load(f)
        except (OSError, ValueError):
            eq = {}
        return {k: {"stats": v.get("stats", {}), "weapons": v.get("weapons", []), "equipment": eq.get(k, [])}
                for k, v in cat.items()}

    def index_of(self, chassis, variant):
        t = mech_table(self.game)
        try:
            return t.index((chassis, variant or "")) + 1
        except ValueError:
            return 0

    def seats(self):
        ini = Ini(self._path("assign.ini"))
        out = {}
        for l in ini.lines:
            m = re.match(r"\s*\[(.+?)\]", l)
            if m:
                ip = m.group(1)
                out[ip] = {"profile": ini.get(ip, "profile"), "name": ini.get(ip, "name"), "mech": ini.get(ip, "mech")}
        return out

    def save_profile(self, p):
        name = (p.get("name") or "").strip()[:NAME_MAX]
        if not name:
            raise ValueError("a pilot needs a name")
        if not re.match(r"^[ -~]+$", name):
            raise ValueError("names are plain letters, digits and punctuation")
        chassis = p.get("chassis") or "Loki"
        if chassis not in CHASSIS:
            raise ValueError("no 'Mech called %s" % chassis)
        variant = p.get("variant") or ""
        if variant and not self.index_of(chassis, variant):
            raise ValueError("no %s variant %s" % (chassis, variant))
        with self.lock:
            r = self.roster()
            if any(x["name"].lower() == name.lower() and x["id"] != p.get("id") for x in r):
                raise ValueError("there is already a pilot called %s" % name)
            if p.get("id"):
                cur = next((x for x in r if x["id"] == p["id"]), None)
                if not cur:
                    raise ValueError("no such pilot")
            else:
                cur = {"id": "%x" % int(time.time() * 1000), "created": time.strftime("%Y-%m-%d")}
                r.append(cur)
            def number(key, top):
                try:
                    v = int(p.get(key) or 1)
                except (TypeError, ValueError):
                    raise ValueError("%s is a number" % key)
                if not 1 <= v <= top:
                    raise ValueError("%s is 1 to %d" % (key, top))
                return v
            cur.update(name=name, chassis=chassis, variant=variant, notes=(p.get("notes") or "")[:200],
                       camo=number("camo", CAMOS), unit=number("unit", UNITS))
            # The Mech Bay's roster: the 'Mech here is the primary's.
            slots = cur.get("mechs")
            if isinstance(slots, list) and slots:
                pr = cur.get("primary", 0) if isinstance(cur.get("primary"), int) and 0 <= cur.get("primary", 0) < len(slots) else 0
                old = slots[pr] or {}
                slots[pr] = {"chassis": chassis, "variant": variant, "camo": cur["camo"], "unit": cur["unit"],
                             "nickname": old.get("nickname", "")}
                cur["primary"] = pr
            self._write_roster(r)
            # A pilot already seated takes their new 'Mech into the next match.
            for ip, s in self.seats().items():
                if s["profile"] == cur["id"]:
                    self._seat(ip, cur)
            return cur

    def delete_profile(self, pid):
        with self.lock:
            r = [x for x in self.roster() if x["id"] != pid]
            self._write_roster(r)
            for ip, s in self.seats().items():
                if s["profile"] == pid:
                    self._seat(ip, None)

    def _seat(self, ip, prof):
        os.makedirs(self.dir, exist_ok=True)
        ini = Ini(self._path("assign.ini"))
        if not ini.lines:
            ini.lines = ["; Who sits in which pod, by its address: written by the launcher, read by the",
                         "; console's shim when a match loads (README, Profiles).", ""]
        # Remove the pod's section, and the pilot's seat anywhere else.
        for sec in [ip] + ([s for s, v in self.seats().items() if prof and v["profile"] == prof["id"]]):
            r = ini._find(sec)
            if r:
                del ini.lines[r[0]:r[1]]
        if prof:
            mech = prof["variant"] or prof["chassis"]
            # chassis_pos, camo and unit are for the console's own lists, which
            # its shim fills in at start (README, Profiles): the chassis' place
            # among the 65 as the console lists them, alphabetically.
            ini.lines += ["[%s]" % ip, "profile=%s" % prof["id"], "name=%s" % prof["name"], "mech=%s" % mech,
                          "mech_index=%d" % self.index_of(prof["chassis"], prof["variant"]),
                          "chassis_pos=%d" % (sorted(CHASSIS, key=str.lower).index(prof["chassis"]) + 1),
                          "camo=%d" % prof.get("camo", 1), "unit=%d" % prof.get("unit", 1), ""]
        ini.save()

    def seat(self, ip, pid):
        with self.lock:
            prof = next((x for x in self.roster() if x["id"] == pid), None) if pid else None
            if pid and not prof:
                raise ValueError("no such pilot")
            self._seat(ip, prof)
            return prof


# ------------------------------------------------------------ http
def make_handler(app):
    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body, ctype="application/json"):
            data = body if isinstance(body, bytes) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def bay(self, method, raw=b""):
            r = app.mechbay.handle(method, self.path.split("?")[0], self.headers, raw)
            if r is None:
                return False
            code, data, ctype = r
            self.send(code, data, ctype)
            return True

        def do_PUT(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 65536 or not self.bay("PUT", self.rfile.read(n)):
                return self.send(404, {"error": "not found"})

        def do_GET(self):
            path = self.path.split("?")[0]
            if path.startswith("/mechbay"):        # the Mech Bay (mechbay.py)
                return self.bay("GET")
            if path == "/api/alive":            # the launcher asking itself (watch_server): not the window
                return self.send(200, {"pid": os.getpid()})
            app.last_ping = time.time()
            if path == "/api/state":
                return self.send(200, app.state())
            if path == "/api/processes":
                return self.send(200, {"processes": processes(), "message": app.message, "pads": pads(),
                                       "edition": app.edition, "editions": EDITIONS,
                                       "ultimate": app.edition_available("ultimate")})
            if path == "/api/logs":
                return self.send(200, app.logs())
            if path == "/api/mfd":
                return self.send(200, app.mfd_state())
            if path == "/api/joy":
                return self.send(200, {"joysticks": joysticks()})
            if path == "/api/plasma":
                return self.send(200, app.plasma_state())
            if path == "/api/ping":
                return self.send(200, {"ok": True})
            if path == "/api/health":
                return self.send(200, app.health())
            if path == "/api/setup":
                return self.send(200, app.setup_view())
            if path == "/api/pods":
                return self.send(200, app.pods_view())
            if path == "/api/match":
                return self.send(200, app.match_view())
            if path == "/api/match/state":
                return self.send(200, app.match.state())
            if path.startswith("/api/match/thumb/"):
                png = console.thumbnail(app.match.game, urllib.parse.unquote(path[len("/api/match/thumb/"):]).replace(".png", ""))
                if not png:
                    return self.send(404, {"error": "no picture"})
                return self.send(200, png, "image/png")
            if path == "/api/bay":
                return self.send(200, app.bay_view(quick="quick=1" in self.path))
            if path == "/api/pilots":
                try:
                    return self.send(200, app.pilots_view())
                except ValueError as e:
                    return self.send(200, {"error": str(e), "local": False, "console": app.console_addr()})
            if path == "/api/bt3":
                v = app.bt3.view()
                v["centre_pods"] = [p.get("name") or p["ip"] for p in (app.bt3_pods() or [])]
                if v.get("battle") and v["battle"].get("over"):
                    threading.Thread(target=app.bt3_report, daemon=True).start()
                return self.send(200, v)
            if path == "/api/rp":
                return self.send(200, app.rp.view())
            if path == "/api/rp4":
                return self.send(200, app.rp4.view())
            if path == "/api/career":
                q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
                since = (q.get("since") or [""])[0]
                game = (q.get("game") or [""])[0]
                try:
                    return self.send(200, app.career_view(since if re.match(r"^\d{4}-\d\d-\d\d$", since) else None,
                                                          game if game in ("fs", "bt3", "rp") else None))
                except ValueError as e:
                    return self.send(200, {"error": str(e)})
            # The game's own fonts and pictures, from the game folder - never
            # copied anywhere - and only these.
            if path.startswith("/game/"):
                rel = urllib.parse.unquote(path[6:])
                if not GAME_FILES.match(rel):
                    return self.send(404, {"error": "not found"})
                f = os.path.join(app.game, *rel.split("/"))
                if not os.path.isfile(f):
                    return self.send(404, {"error": "not found"})
                ctype = {".bmp": "image/bmp", ".png": "image/png"}.get(os.path.splitext(f)[1].lower(), "font/ttf")
                with open(f, "rb") as fh:
                    data = fh.read()
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(data)))
                self.send_header("Cache-Control", "max-age=86400")
                self.end_headers()
                return self.wfile.write(data)
            name = "index.html" if path == "/" else path.lstrip("/")
            f = os.path.normpath(os.path.join(WEB, name))
            if not f.startswith(WEB) or not os.path.isfile(f):
                return self.send(404, {"error": "not found"})
            ctype = {".html": "text/html", ".js": "text/javascript", ".css": "text/css",
                     ".svg": "image/svg+xml", ".png": "image/png"}.get(os.path.splitext(f)[1], "application/octet-stream")
            with open(f, "rb") as fh:
                data = fh.read()
            if name in ("index.html", "setup.html"):    # this run's scripts and styles, never a cached older copy
                data = data.replace(b'.js"', b'.js?v=%d"' % START).replace(b'.css"', b'.css?v=%d"' % START)
            return self.send(200, data, ctype + ("; charset=utf-8" if ctype.startswith("text") else ""))

        def do_POST(self):
            # Only the page we served: refuse requests from other sites.
            origin = self.headers.get("Origin", "")
            if origin and not origin.startswith("http://127.0.0.1:"):
                return self.send(403, {"error": "forbidden"})
            n = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(n)
            if self.path.startswith("/mechbay"):
                return self.bay("POST", raw)
            if self.path == "/api/bay/firewall":    # phones let in to the Mech Bay (Windows asks first)
                return self.send(200, app.bay_firewall_allow())
            if self.path.startswith("/api/bay/"):   # the Mech Bay server tab
                try:
                    b = json.loads(raw or b"{}")
                    if self.path == "/api/bay/settings":
                        app.bay_save(b)
                        return self.send(200, app.bay_view())
                    if self.path == "/api/bay/restart":
                        app.bay_stop()
                        app.bay_start()
                        return self.send(200, app.bay_view())
                    if self.path == "/api/bay/hotspot":
                        return self.send(200, app.bay_hotspot_set(b))
                    if self.path == "/api/bay/network":
                        return self.send(200, app.bay_make_private(b.get("adapter")))
                    if self.path == "/api/bay/test":
                        return self.send(200, {"results": app.bay_selftest()})
                    if self.path == "/api/bay/signout":
                        return self.send(200, app.bay_signout_all())
                    if self.path == "/api/bay/clearlog":
                        with app.bay_lock:
                            app.bay_log.clear()
                            app.bay_clients.clear()
                        return self.send(200, {"ok": True})
                except (ValueError, TypeError) as e:
                    return self.send(200, {"error": str(e)})
                return self.send(404, {"error": "not found"})
            if self.path == "/api/bye":         # the window closing (navigator.sendBeacon)
                app.bye = time.time()
                return self.send(200, {"ok": True})
            app.last_ping = time.time()
            body = json.loads(raw or b"{}")
            try:
                if self.path == "/api/save":
                    app.save(body)
                elif self.path == "/api/start":
                    app.start(body.get("what"), body)
                elif self.path == "/api/setup":
                    out = app.setup_save(body)
                    if app.agent is None and out["role"] == "pod" and app.auto:
                        app.finish_setup = time.time()  # main() turns this launcher into the pod
                    out.update(ok=True, message=app.message)
                    return self.send(200, out)
                elif self.path == "/api/setup/firewall":
                    return self.send(200, {"ok": True, "message": app.firewall()})
                elif self.path == "/api/pods/cmd":
                    out = app.pods_cmd(body)
                    out["ok"] = True
                    return self.send(200, out)
                elif self.path.startswith("/api/mfd/"):
                    fn = {"/api/mfd/scan": lambda b: app.mfd_scan(), "/api/mfd/assign": app.mfd_assign,
                          "/api/mfd/test": app.mfd_test, "/api/mfd/record": app.mfd_record,
                          "/api/mfd/forget": lambda b: app.mfd_forget(), "/api/mfd/stream": app.mfd_stream,
                          "/api/mfd/bridge": app.mfd_bridge, "/api/mfd/flash": app.mfd_flash}.get(self.path)
                    if not fn:
                        return self.send(404, {"error": "not found"})
                    out = fn(body)
                    out.update(ok=True, message=app.message)
                    return self.send(200, out)
                elif self.path == "/api/plasma/send":
                    out = app.plasma_send(body)
                    out["ok"] = True
                    return self.send(200, out)
                elif self.path.startswith("/api/bt3/"):
                    b = app.bt3
                    if self.path == "/api/bt3/save":
                        b.save(body)
                        return self.send(200, {"ok": True})
                    if self.path == "/api/bt3/start":
                        # The panel on the MFD boards, when there are some (MFD boards page).
                        human = ""
                        local = not app.bt3_pods() or str(body.get("game.local", b.settings()["game.local"])) != "0"
                        if local and app.bridge_wanted() and app.bridge_files("battlepod"):
                            app.bridge_start("battlepod")
                            human = "--rio-port 127.0.0.1:%d" % BT3_RIO_PORT
                        else:
                            app.bridge_stop()
                        msg = app.bt3_start(body, human)
                        if human:
                            msg += " The cockpit's panel goes to the MFD board%s." % ("s" if len(app.bridge_ports()) > 1 else "")
                        return self.send(200, {"ok": True, "message": msg})
                    if self.path == "/api/bt3/join":
                        return self.send(200, {"ok": True, "message": b.join(body)})
                    if self.path == "/api/bt3/stop":
                        b.stop()
                        app.bt3_leave()
                        app.bridge_stop()
                        return self.send(200, {"ok": True, "message": "The battle is over: the pods show Ready."})
                    return self.send(404, {"error": "not found"})
                elif self.path.startswith("/api/rp4/"):
                    # Red Planet 4.11 (rp4.py): one racer, the 2012 release itself.
                    b = app.rp4
                    if self.path == "/api/rp4/save":
                        b.save(body)
                        return self.send(200, {"ok": True})
                    if self.path == "/api/rp4/start":
                        return self.send(200, {"ok": True, "message": b.start(body)})
                    if self.path == "/api/rp4/stop":
                        b.stop()
                        return self.send(200, {"ok": True, "message": "The race is over."})
                    if self.path == "/api/rp4/net":
                        return self.send(200, {"ok": True, "message": b.start_net(body)})
                    if self.path == "/api/rp4/netstop":
                        b.stop_net()
                        return self.send(200, {"ok": True, "message": "The network race is stopped."})
                    if self.path == "/api/rp4/pod":
                        on = str((body or {}).get("on", "0")) == "1"
                        b.save({"race.pod": "1" if on else "0"})
                        (b.pod_start if on else b.pod_stop)()
                        return self.send(200, {"ok": True, "message": "This PC waits for a console's race." if on else "This PC is no longer a pod."})
                    return self.send(404, {"error": "not found"})
                elif self.path.startswith("/api/rp/"):
                    # Red Planet (rp.py): this PC's cockpit and CPU racers, or a
                    # seat in another PC's race. One game on the pods at a time.
                    b = app.rp
                    if self.path == "/api/rp/save":
                        b.save(body)
                        return self.send(200, {"ok": True})
                    if self.path == "/api/rp/start":
                        if app.bt3.available and app.bt3.running():
                            app.bt3.stop()
                            app.bt3_leave()
                        app.bridge_stop()
                        return self.send(200, {"ok": True, "message": b.start(body)})
                    if self.path == "/api/rp/join":
                        return self.send(200, {"ok": True, "message": b.join(body)})
                    if self.path == "/api/rp/stop":
                        b.stop()
                        return self.send(200, {"ok": True, "message": "The race is over."})
                    return self.send(404, {"error": "not found"})
                elif self.path == "/api/match/window":
                    out = app.match_window(force=True)
                    out["ok"] = True
                    return self.send(200, out)
                elif self.path in ("/api/match/launch", "/api/match/load", "/api/match/end"):
                    try:
                        if self.path.endswith("load"):
                            out = app.match.launch(body, load_only=True)
                        elif self.path.endswith("end"):
                            out = app.match.end()
                        elif body.get("loaded"):        # what LOAD put on the pods
                            out = app.match.launch_loaded()
                        else:
                            out = app.match.launch(body)
                    except console.ConsoleError as e:
                        return self.send(400, {"error": str(e)})
                    out["ok"] = True
                    return self.send(200, out)
                elif self.path in ("/api/pilot", "/api/pilot/delete", "/api/seat", "/api/pilot/pin-reset"):
                    fn = {"/api/pilot": app.pilot_save, "/api/pilot/delete": app.pilot_delete,
                          "/api/seat": app.pilot_seat, "/api/pilot/pin-reset": app.pilot_pin_reset}[self.path]
                    out = fn(body)
                    out["ok"] = True
                    return self.send(200, out)
                else:
                    return self.send(404, {"error": "not found"})
            except ValueError as e:                     # the user's to fix: say so plainly
                return self.send(400, {"error": str(e)})
            except Exception as e:                      # shown in the window, not lost
                app.message = "Error: %s" % e
                return self.send(500, {"error": str(e)})
            return self.send(200, {"ok": True, "message": app.message})
    return H


# The console's launcher answers its pods on the network: the roster, a new
# or changed pilot, and "seat this pilot in me" - the pod being whoever asks.
POD_PORT = 8790
# BattleTech 3.0's cockpit sends its panel (Remote I/O) to the bridge here.
BT3_RIO_PORT = 5180


def make_pod_handler(app):
    def pod_of(ip):
        """The pod a request comes from. One on this same PC asks from
        127.0.0.1: it is the pod listed under one of our addresses."""
        if on_this_pc(ip):
            mine = [t["ip"] for t in app.state_teslas() if on_this_pc(t["ip"])]
            return mine[0] if mine else ip
        return ip

    class P(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body):
            data = json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            path, _, query = self.path.partition("?")
            p = app.pilots
            if path == "/pod/career":
                q = urllib.parse.parse_qs(query)
                since, game = (q.get("since") or [""])[0], (q.get("game") or [""])[0]
                return self.send(200, app.career_view(since if re.match(r"^\d{4}-\d\d-\d\d$", since) else None,
                                                      game if game in ("fs", "bt3", "rp") else None))
            if path == "/pod/ranks":
                return self.send(200, {"ini": app.careers.ranks_ini(p.roster())})
            if path != "/pod/roster":
                return self.send(404, {"error": "not found"})
            roster = p.roster()
            return self.send(200, {"roster": roster, "seats": p.seats(), "mechs": p.mechs(),
                                   "pods": app.state_teslas(), "you": pod_of(self.client_address[0]),
                                   "careers": app.career_of(roster)})

        def do_POST(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 65536:
                return self.send(413, {"error": "too big"})
            try:
                body = json.loads(self.rfile.read(n) or b"{}")
                if self.path == "/pod/profile":
                    return self.send(200, {"ok": True, "profile": app.pilots.save_profile(body)})
                if self.path == "/pod/seat":
                    return self.send(200, {"ok": True, "profile": app.pilots.seat(pod_of(self.client_address[0]), body.get("id"))})
                if self.path == "/pod/career":
                    added = app.careers.add(body, pod_of(self.client_address[0]), app.pilots.roster())
                    return self.send(200, {"ok": True, "added": added})
                return self.send(404, {"error": "not found"})
            except ValueError as e:
                return self.send(400, {"error": str(e)})
    return P


def edge():
    for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles"), os.environ.get("LOCALAPPDATA")):
        if base:
            p = os.path.join(base, "Microsoft", "Edge", "Application", "msedge.exe")
            if os.path.exists(p):
                return p
    return None


def open_window(url, maximised):
    """The launcher's page in an Edge app window (or the default browser);
    the Edge process, or None."""
    e = edge()
    if not e:
        import webbrowser
        webbrowser.open(url)
        return None
    profile = os.path.join(os.environ.get("LOCALAPPDATA", HERE), "FirestormLauncher", "window")
    argv = [e, "--app=" + url, "--user-data-dir=" + profile, "--no-first-run", "--disable-features=Translate"]
    argv += ["--start-maximized"] if maximised else ["--window-size=1280,860"]
    return subprocess.Popen(argv)


MATCH_TITLE = "BattleTech Match"         # match.html's <title>: how its window is found


def open_match_window(url):
    """The match console (match.html) in an Edge app window of its own, full screen."""
    e = edge()
    if not e:
        import webbrowser
        webbrowser.open(url)
        return None
    profile = os.path.join(os.environ.get("LOCALAPPDATA", HERE), "FirestormLauncher", "match")
    return subprocess.Popen([e, "--app=" + url, "--user-data-dir=" + profile, "--no-first-run",
                             "--disable-features=Translate", "--start-fullscreen"])


def window_titled(title):
    """The first visible top-level window whose title starts so, and its rect: (None, None) if none."""
    u = ctypes.windll.user32
    proto = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    found = []

    def cb(hw, lp):
        n = u.GetWindowTextLengthW(hw)
        if n and u.IsWindowVisible(hw):
            b = ctypes.create_unicode_buffer(n + 1)
            u.GetWindowTextW(hw, b, n + 1)
            if b.value.startswith(title):
                r = wintypes.RECT()
                u.GetWindowRect(hw, ctypes.byref(r))
                found.append((hw, (r.left, r.top, r.right, r.bottom)))
        return True
    u.EnumWindows(proto(cb), 0)
    return found[0] if found else (None, None)


MECHBAY_PORT = 8765
PILOTS_PORT = 8770                            # the TeslaTech pilots server's (teslatech/server): all four games' garages
BAY_RULE = "BattleTech Mech Bay (phones)"     # Windows Firewall: the bay's port, inbound, private networks
BAY_HOTSPOT_RULE = "BattleTech Mech Bay (hotspot)"  # ... and on the Mobile Hotspot's address alone
HOTSPOT_ADDR = "192.168.137.1"                # Windows' Mobile Hotspot (Internet Connection Sharing) address
HOTSPOT_ERRORS = {"WiFiDeviceOff": "this PC's Wi-Fi is turned off",
                  "EntitlementCheckFailure": "the network's provider does not allow sharing it",
                  "OperationInProgress": "Windows is already switching the hotspot: try again in a moment",
                  "BluetoothDeviceOff": "Bluetooth is off", "NetworkLimitedConnectivity": "this PC's network has no internet",
                  "MobileBroadbandDeviceOff": "the mobile broadband device is off"}


def make_bay_handler(app):
    """The Mech Bay alone, for phones on the network ([launcher] mechbay_port): /mechbay/ and the game
    pictures it shows (mechbay.GAME_FILES) - none of the launcher's own pages or controls, which stay
    on 127.0.0.1. One MechBay, so one lock, with the launcher's own /mechbay/: the roster is never
    written by two at once. (Its API needs the X-MechBay-Token header, which another site's page
    cannot send without a CORS answer this never gives.)"""
    class B(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, data, ctype="application/json"):
            if not isinstance(data, bytes):
                data = json.dumps(data).encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            self.wfile.write(data)
            app.bay_seen(self.client_address[0], self.command, self.path.split("?")[0], code,
                         self.headers.get("User-Agent", ""))

        def go(self, method):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 65536:
                return self.send(413, {"error": "too big"})
            raw = self.rfile.read(n) if n else b""
            path = self.path.split("?")[0]
            if path in ("/", "", "/mechbay"):
                self.send_response(302)
                self.send_header("Location", "/mechbay/")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            if method == "GET" and path.startswith("/game/"):
                return self.send(*mechbay.game_file(app.game, urllib.parse.unquote(path[6:])))
            r = app.mechbay.handle(method, path, self.headers, raw) if path.startswith("/mechbay/") else None
            if r is None:
                return self.send(404, {"error": "not found"})
            self.send(*r)

        def do_GET(self):
            self.go("GET")

        def do_POST(self):
            self.go("POST")

        def do_PUT(self):
            self.go("PUT")
    return B


class Server(ThreadingHTTPServer):
    request_queue_size = 64     # as teslatech/server/main.py's
    # On Windows SO_REUSEADDR lets a second program bind a port already in
    # use, both then answering at random: a second launcher must fail instead.
    allow_reuse_address = False


class _Log:
    """sys.stdout / sys.stderr into launcher.log, each line with its time.
    pythonw (how Firestorm.exe starts the launcher) has no console, and
    without this whatever the launcher says - and its tracebacks - is lost."""
    def __init__(self, f):
        self.f, self.lock, self.bol = f, threading.Lock(), True

    def write(self, s):
        with self.lock:
            for part in s.splitlines(keepends=True):
                if self.bol:
                    self.f.write(time.strftime("%Y-%m-%d %H:%M:%S  "))
                self.f.write(part)
                self.bol = part.endswith("\n")
            self.f.flush()
        return len(s)

    def flush(self):
        self.f.flush()

    def fileno(self):
        return self.f.fileno()


def open_log(game):
    """launcher.log in the game folder, beside the shim's logs; the last
    one kept as launcher.log.1 once it passes 1 MB. Faults (a crash in the
    interpreter) and stuck threads are written there too."""
    import faulthandler
    path = os.path.join(game, "launcher.log")
    try:
        if os.path.exists(path) and os.path.getsize(path) > 2 ** 20:
            os.replace(path, path + ".1")
        f = open(path, "a", encoding="utf-8", errors="replace")
    except OSError:
        return None
    log = _Log(f)
    if sys.stdout is None or not sys.stdout.isatty():
        sys.stdout = sys.stderr = log
    faulthandler.enable(file=f, all_threads=True)
    return log


def answers(url, timeout=3):
    """The pid of the launcher answering /api/alive at url, or None."""
    try:
        import urllib.request
        with urllib.request.urlopen(url.rstrip("/") + "/api/alive", timeout=timeout) as r:
            return json.loads(r.read() or b"{}").get("pid") or None
    except (OSError, ValueError):
        return None


def other_launcher(game):
    """Another launcher for this game folder, from launcher.run: (pid, url),
    or None. One that no longer answers is ended here - it holds its ports
    while serving nothing - and None returned."""
    try:
        with open(os.path.join(game, "launcher.run"), encoding="utf-8") as f:
            pid, url = f.read().split()[:2]
            pid = int(pid)
    except (OSError, ValueError):
        return None
    if pid == os.getpid():
        return None
    if answers(url) == pid:
        return pid, url
    # Not answering: end it only if that pid is still a launcher (a pid
    # from an old launcher.run may since be some other program's).
    out = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "(Get-CimInstance Win32_Process -Filter 'ProcessId=%d').CommandLine" % pid],
                         capture_output=True, text=True, creationflags=0x08000000).stdout.lower()
    if "fslauncher" not in out and HERE.lower() not in out:
        return None
    print("an earlier launcher (pid %d, %s) holds its ports but does not answer: ended" % (pid, url), flush=True)
    subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)], capture_output=True, creationflags=0x08000000)
    time.sleep(1)
    return None


def watch_server(state, make):
    """Ask the launcher's own page server every 20 s whether it answers. A
    server that stops (its thread gone, or stuck with the window still open)
    leaves its port open and every request refused; after three misses in a
    row the threads are written to the log and the server is opened afresh
    on the same port, so the window carries on."""
    import faulthandler
    misses = 0
    while not state.get("ending"):
        time.sleep(20)
        srv = state["srv"]
        if state.get("ending") or answers("http://127.0.0.1:%d/" % srv.server_address[1], timeout=5) == os.getpid():
            misses = 0
            continue
        misses += 1
        print("page server: no answer (%d of 3)" % misses, flush=True)
        if misses < 3:
            continue
        print("page server: not answering; its threads, then a fresh server on port %d" % srv.server_address[1], flush=True)
        if state.get("log"):
            faulthandler.dump_traceback(file=state["log"].f, all_threads=True)
        port = srv.server_address[1]
        try:
            srv.server_close()                       # the old socket, so the port is free again
            new = make(port)
        except OSError as e:
            print("page server: could not reopen port %d: %s" % (port, e), flush=True)
            continue
        state["srv"] = new
        threading.Thread(target=new.serve_forever, daemon=True).start()
        misses = 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    default = HERE if os.path.exists(os.path.join(HERE, "MW4.exe")) else (
        os.path.dirname(HERE) if os.path.exists(os.path.join(os.path.dirname(HERE), "MW4.exe")) else
        os.path.normpath(os.path.join(HERE, "..", "..", "firestorm-run", "MW4")))
    ap.add_argument("--game", default=default)
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--no-window", action="store_true", help="serve only; open the printed address yourself")
    ap.add_argument("--page", default="", help="the page to open on: bt3 for BattleTech 3.0")
    ap.add_argument("--auto", action="store_true",
                    help="as Windows starts it: the first-time setup, then a pod unattended or the console")
    ap.add_argument("--pod", action="store_true", help="run as an unattended pod (podagent.py), whatever the role")
    a = ap.parse_args()

    game = os.path.abspath(a.game)
    log = open_log(game)
    print("launcher starting (pid %d)" % os.getpid(), flush=True)
    # One launcher per game folder: a second Firestorm.exe shows the first's
    # window rather than starting another that fights it for its ports.
    other = other_launcher(game)
    if other:
        print("already running (pid %d): showing its window" % other[0], flush=True)
        if not (a.no_window or a.pod or a.auto):
            open_window(other[1], False)
        return

    app = Launcher(game)
    app.auto = a.auto
    app.finish_setup = None
    if os.path.exists(app.path("MW4.exe")):
        app.relocate()
        app.gpu_setup()

    def make(port):
        return Server(("127.0.0.1", port), make_handler(app))
    srv = make(a.port)
    url = "http://127.0.0.1:%d/" % srv.server_address[1]
    app.url = url
    run_file = os.path.join(game, "launcher.run")
    try:
        with open(run_file, "w", encoding="utf-8") as f:
            f.write("%d %s\n" % (os.getpid(), url))
    except OSError:
        pass
    served = {"srv": srv, "log": log}
    first = a.auto and not app.setup_done()
    agent = a.pod or (a.auto and not first and app.role() == "pod")
    if first:
        url += "setup.html"
    elif re.match(r"^\w+$", a.page):          # else the home screen
        url += "#" + a.page
    print("Firestorm launcher: %s (game: %s)" % (url, app.game), flush=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    threading.Thread(target=watch_server, args=(served, make), daemon=True).start()
    pods = None
    # On the console, the pods' way in to the roster ([launcher] pod_port).
    if app.role() in ("console", "both") and not agent:
        app.pods_start()
        port = int(app.ini("launcher.ini").get("launcher", "pod_port", str(POD_PORT)))
        try:
            pods = Server(("0.0.0.0", port), make_pod_handler(app))
            threading.Thread(target=pods.serve_forever, daemon=True).start()
            print("pilots for the pods: port %d" % port, flush=True)
        except OSError as e:
            app.message = "Cannot offer pilots to the pods on port %d: %s" % (port, e)

    # On the console, the Mech Bay for phones on the network ([launcher] mechbay_port; 0: none).
    if app.role() in ("console", "both") and not agent:
        app.bay_start()
        if app.bay_srv and app.bay_settings()["hotspot"]:   # the phones' own Wi-Fi, if the tab says so
            threading.Thread(target=app.bay_hotspot_set, args=({"do": "on"},), daemon=True).start()

    # On a pod, its finished matches to the console's careers.
    if app.role() in ("pod", "both") or app.bt3.available:
        threading.Thread(target=app.career_loop, daemon=True).start()

    def run_pod():
        app.agent = podagent.PodAgent(app)
        app.agent.run()
        print("pod: %s, unattended (podagent)" % app.agent.name, flush=True)

    if agent:
        run_pod()
    elif not a.no_window:
        app.window = open_window(url, a.auto)
    # The window says when it closes (/api/bye) and the launcher ends a few
    # seconds later, unless a page asks for something again - a reload says
    # bye too. Its pings are only the fallback for a window that could not
    # say: Edge slows a page that is not in front, to a timer a minute once
    # it has been hidden a while, so a short silence means nothing - ten
    # seconds of it used to end the launcher under a window still open,
    # which then showed nothing and did nothing. The PC asleep is silence
    # too: on waking the clock has jumped, so the wait starts again then.
    tick = time.time()
    try:
        while True:
            time.sleep(1)
            now = time.time()
            if now - tick > 30:
                print("resumed after %d s asleep" % (now - tick), flush=True)
                if app.last_ping:
                    app.last_ping = now
            tick = now
            # The first-time setup done on a pod: its window closes, and this
            # launcher carries on as the pod - as it will at every start.
            if app.finish_setup and now - app.finish_setup > 2 and not app.agent:
                if app.window and app.window.poll() is None:
                    subprocess.run(["taskkill", "/F", "/T", "/PID", str(app.window.pid)], capture_output=True,
                                   creationflags=0x08000000)
                threading.Thread(target=app.career_loop, daemon=True).start()
                run_pod()
            if a.no_window or app.agent:
                continue
            if app.bye and now - app.bye > 4 and (not app.last_ping or app.last_ping < app.bye):
                print("window closed: ending", flush=True)
                break
            if app.last_ping and now - app.last_ping > 600:
                print("no word from the window for 10 minutes: ending", flush=True)
                break
    except KeyboardInterrupt:
        pass
    # Close the ports, not only stop serving them: a stopped server whose
    # socket stays open refuses everyone while looking taken.
    import faulthandler
    served["ending"] = True
    for s in (served["srv"], pods):
        if s:
            s.shutdown()
            s.server_close()
    try:
        with open(run_file, encoding="utf-8") as f:
            mine = f.read().split()[:1] == [str(os.getpid())]
        if mine:
            os.remove(run_file)
    except OSError:
        pass
    print("launcher ended", flush=True)
    # Anything still running after 5 s keeps the process up for no one: its
    # threads to the log, and out.
    out = log.f if log else sys.__stderr__
    if out:
        faulthandler.dump_traceback_later(5, exit=True, file=out)


podagent.monitors, podagent.edge = monitors, edge

if __name__ == "__main__":
    main()
