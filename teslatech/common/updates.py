"""TeslaTech updates: a package on a USB stick, put in on the console, sent on
to the pods over the centre's network.

    a package   TeslaTech-update-<version>.zip: manifest.json ({"version",
                "notes", "built"}) and the whole teslatech\\ folder (vendor\\
                too). Made by tools/make-update.py.
    on a stick  at its top or in a TeslaTech\\ folder on it
    installing  the package checked (a zip, a newer version, the program in
                it), unpacked beside the running copy as teslatech.new; the
                program exits (code 5) and boot.py swaps it in and starts it
                again. Each PC's data\\ is never touched.
"""
import ctypes
import hashlib
import json
import os
import shutil
import string
import zipfile

from . import conf

PREFIX = "TeslaTech-update-"


def vtuple(v):
    out = []
    for p in str(v).split("."):
        try:
            out.append(int(p))
        except ValueError:
            out.append(0)
    return tuple(out)


def newer(a, b):
    return vtuple(a) > vtuple(b)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def manifest(path):
    """A package's manifest, or None if it is not one."""
    try:
        with zipfile.ZipFile(path) as z:
            names = set(z.namelist())
            if "manifest.json" not in names or "teslatech/boot.py" not in names or "teslatech/VERSION" not in names:
                return None
            m = json.loads(z.read("manifest.json").decode("utf-8"))
            if not m.get("version"):
                return None
            return m
    except (OSError, zipfile.BadZipFile, ValueError, KeyError):
        return None


def removable_drives():
    k32 = ctypes.windll.kernel32
    mask = k32.GetLogicalDrives()
    out = []
    for i, letter in enumerate(string.ascii_uppercase):
        if mask >> i & 1:
            root = letter + ":\\"
            if k32.GetDriveTypeW(root) == 2:        # DRIVE_REMOVABLE
                out.append(root)
    return out


def find_packages(extra=None):
    """Packages on the removable drives (and in `extra` folders): newest first,
    each {"path", "version", "notes", "built", "size"}."""
    found = []
    roots = removable_drives() + list(extra or [])
    for r in roots:
        for d in (r, os.path.join(r, "TeslaTech")):
            try:
                names = os.listdir(d)
            except OSError:
                continue
            for n in names:
                if n.startswith(PREFIX) and n.lower().endswith(".zip"):
                    p = os.path.join(d, n)
                    m = manifest(p)
                    if m:
                        found.append({"path": p, "name": n, "version": m["version"], "notes": m.get("notes", ""),
                                      "built": m.get("built", ""), "size": os.path.getsize(p)})
    found.sort(key=lambda f: vtuple(f["version"]), reverse=True)
    return found


def stage(path):
    """The package unpacked as <root>\\teslatech.new, for boot.py to put in."""
    m = manifest(path)
    if not m:
        raise ValueError("not a TeslaTech update: %s" % os.path.basename(path))
    tmp = os.path.join(conf.ROOT, "teslatech.new.tmp")
    new = os.path.join(conf.ROOT, "teslatech.new")
    for d in (tmp, new):
        shutil.rmtree(d, ignore_errors=True)
    with zipfile.ZipFile(path) as z:
        bad = z.testzip()
        if bad:
            raise ValueError("the package is damaged (%s)" % bad)
        for info in z.infolist():
            name = info.filename
            if not name.startswith("teslatech/") or ".." in name.split("/"):
                continue
            dest = os.path.join(tmp, *name.split("/")[1:])
            if name.endswith("/"):
                os.makedirs(dest, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with z.open(info) as src, open(dest, "wb") as out:
                shutil.copyfileobj(src, out)
    if not os.path.isfile(os.path.join(tmp, "boot.py")):
        shutil.rmtree(tmp, ignore_errors=True)
        raise ValueError("the package has no program in it")
    os.rename(tmp, new)
    return m["version"]


def build(out_dir, version=None, notes=""):
    """A package of this PC's teslatech\\ folder (tools/make-update.py)."""
    import time
    version = version or conf.version()
    name = os.path.join(out_dir, "%s%s.zip" % (PREFIX, version))
    os.makedirs(out_dir, exist_ok=True)
    with zipfile.ZipFile(name, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", json.dumps({"version": version, "notes": notes,
                                                "built": time.strftime("%Y-%m-%d %H:%M")}, indent=1))
        for base, dirs, files in os.walk(conf.PKG):
            dirs[:] = [d for d in dirs if d != "__pycache__"]
            for f in files:
                if f.endswith(".pyc"):
                    continue
                full = os.path.join(base, f)
                rel = os.path.relpath(full, conf.PKG).replace(os.sep, "/")
                arc = "teslatech/" + rel
                if rel == "VERSION":
                    z.writestr(arc, version + "\n")
                else:
                    z.write(full, arc)
    return name
