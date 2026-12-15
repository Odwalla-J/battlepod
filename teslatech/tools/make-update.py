"""Make a TeslaTech update package for a USB stick.

    python teslatech/tools/make-update.py OUT_FOLDER [VERSION] [--notes "what changed"]

The package is this copy's teslatech\\ folder (vendor\\ too: run vendor.py
first) and a manifest; VERSION defaults to teslatech\\VERSION. Copy it to the
top of a USB stick (or a TeslaTech folder on it) and plug the stick into the
console: Settings, Updates.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))
from teslatech.common import updates  # noqa: E402


def main(argv):
    if not argv:
        sys.exit(__doc__)
    notes = ""
    if "--notes" in argv:
        i = argv.index("--notes")
        notes = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    out = argv[0]
    version = argv[1] if len(argv) > 1 else None
    if not os.path.isdir(os.path.join(updates.conf.PKG, "vendor", "PIL")):
        sys.exit("teslatech/vendor is missing Pillow: run teslatech/tools/vendor.py first")
    path = updates.build(out, version, notes)
    print("made", path, "(%d KB)" % (os.path.getsize(path) // 1024))


if __name__ == "__main__":
    main(sys.argv[1:])
