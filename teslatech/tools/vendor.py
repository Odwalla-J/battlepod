"""Put the libraries TeslaTech brings with it into teslatech/vendor/, for the
Python it ships with (python 3.13, 64-bit Windows: the release's python\\).

    python teslatech/tools/vendor.py            (downloads with pip)
    python teslatech/tools/vendor.py WHEEL...   (wheels already downloaded)

vendor/ is not in git; the release build runs this.
"""
import glob
import os
import subprocess
import sys
import tempfile
import zipfile

PKG = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VENDOR = os.path.join(PKG, "vendor")
WANT = ["pillow==13.0.0"]


def main():
    wheels = sys.argv[1:]
    if not wheels:
        tmp = tempfile.mkdtemp()
        subprocess.check_call([sys.executable, "-m", "pip", "download", "--only-binary=:all:", "--no-deps",
                               "--python-version", "3.13", "--platform", "win_amd64", "--implementation", "cp",
                               "-d", tmp] + WANT)
        wheels = glob.glob(os.path.join(tmp, "*.whl"))
    os.makedirs(VENDOR, exist_ok=True)
    for w in wheels:
        with zipfile.ZipFile(w) as z:
            z.extractall(VENDOR)
        print("vendored", os.path.basename(w))


if __name__ == "__main__":
    main()
