#!/usr/bin/env python3
"""Will every program in a release start on a clean Windows 10?

Walks a folder (the TeslaTech release, say) and reads the import table of every
.exe and .dll in it. A DLL a program imports must be beside it (or, for a DLL,
beside the program that loads it - the same folder is what Windows searches
first), or be a part of Windows itself. "Part of Windows" is judged by the copy
in System32 / SysWOW64 being Microsoft's: a DLL found there that some other
installer put there (an old codec, a compiler's runtime on the PATH) would be
missing on a fresh PC, so it is reported.

Only static imports are checked; a DLL loaded later by name (LoadLibrary) is
not seen here.

usage: check-deps.py FOLDER     prints each missing DLL and who needs it; exit 1 if any
"""
import os
import struct
import subprocess
import sys

WIN = os.environ.get("SystemRoot", r"C:\Windows")
# API sets resolve inside Windows (api-ms-win-*, ext-ms-*), never as files.
API_SET = ("api-ms-win-", "ext-ms-")


def pe_info(path):
    """(is 64-bit, [imported dll names]) or None if not a PE file."""
    try:
        b = open(path, "rb").read()
    except OSError:
        return None
    if b[:2] != b"MZ" or len(b) < 0x40:
        return None
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    if b[pe:pe + 4] != b"PE\0\0":
        return None
    nsec = struct.unpack_from("<H", b, pe + 6)[0]
    optsz = struct.unpack_from("<H", b, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", b, opt)[0]
    is64 = magic == 0x20B
    dd = opt + (112 if is64 else 96)
    rva = struct.unpack_from("<I", b, dd + 8)[0]
    secs = [struct.unpack_from("<8sIIII", b, opt + optsz + i * 40) for i in range(nsec)]

    def off(r):
        for _, vs, va, rs, ro in secs:
            if va <= r < va + max(vs, rs):
                return r - va + ro
        return None

    out = []
    o = off(rva) if rva else None
    while o is not None and o + 20 <= len(b):
        d = struct.unpack_from("<IIIII", b, o)
        if d[3] == 0:
            break
        no = off(d[3])
        if no is None:
            break
        out.append(b[no:b.index(b"\0", no)].decode("ascii", "replace"))
        o += 20
    return is64, out


_company = {}


def microsofts(path):
    """Is this system DLL Microsoft's own (so on every Windows 10)?"""
    if path not in _company:
        ps = ("(Get-Item -LiteralPath '%s').VersionInfo.CompanyName" % path.replace("'", "''"))
        try:
            c = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                               timeout=20).stdout.strip()
        except Exception:
            c = ""
        _company[path] = "microsoft" in c.lower()
    return _company[path]


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    root = argv[1]
    missing = {}
    pythons = {f.lower() for _, _, fs in os.walk(root) for f in fs if f.lower().startswith("python3") and f.lower().endswith(".dll")}
    nfiles = 0
    for d, _, files in os.walk(root):
        here = {f.lower() for f in files}
        for f in files:
            if not f.lower().endswith((".exe", ".dll", ".pyd")):
                continue
            p = os.path.join(d, f)
            info = pe_info(p)
            if not info:
                continue
            nfiles += 1
            is64, imports = info
            sysdir = os.path.join(WIN, "System32" if is64 else "SysWOW64")
            for imp in imports:
                low = imp.lower()
                if low.startswith(API_SET) or low in here:
                    continue
                # a Python extension (.pyd) runs inside python.exe, whose
                # pythonXY.dll is loaded already
                if f.lower().endswith(".pyd") and low.startswith("python3") and low in pythons:
                    continue
                sp = os.path.join(sysdir, imp)
                if os.path.isfile(sp) and microsofts(sp):
                    continue
                missing.setdefault(imp, []).append(os.path.relpath(p, root))
    for imp, who in sorted(missing.items(), key=lambda kv: kv[0].lower()):
        print("%s  needed by %d: %s" % (imp, len(who), ", ".join(who[:4]) + (" ..." if len(who) > 4 else "")))
    print("%d programs and libraries checked, %d DLLs not found beside them or in Windows" % (nfiles, len(missing)))
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
