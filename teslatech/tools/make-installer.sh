#!/bin/bash
# Build the centre's set-up kit from the TeslaTech release:
#   OUT\Install-Pod.cmd, Install-Console.cmd, Check-PC.cmd, Uninstall.cmd, README.txt
#   OUT\TeslaTech\      the release (tools/make-release.sh in the FirestormPlay folder)
# Copy OUT to a USB stick, or send it with deploy.sh.
# usage: bash teslatech/tools/make-installer.sh [RELEASE] [OUT]
#   defaults: ..\TeslaTech and ..\TeslaTech-Setup beside the battlepod repo
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
REL="${1:-$(dirname "$REPO")/TeslaTech}"
OUT="${2:-$(dirname "$REPO")/TeslaTech-Setup}"
W() { cygpath -w "$1"; }
[ -f "$REL/teslatech/boot.py" ] || { echo "no TeslaTech release at $REL (make it with tools/make-release.sh)"; exit 1; }
mkdir -p "$OUT"
echo "release $REL -> $OUT\TeslaTech"
# a mirror: what left the release leaves the kit too
MSYS_NO_PATHCONV=1 robocopy "$(W "$REL")" "$(W "$OUT/TeslaTech")" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP /XD data __pycache__ >/dev/null || [ $? -lt 8 ]
# the installer scripts as they are in the repo now (the release may be older)
cp "$REPO/teslatech/install/"*.ps1 "$OUT/TeslaTech/teslatech/install/"
cp "$REPO/teslatech/install/kit/"* "$OUT/"
PY="$REL/python/python.exe"
if [ -x "$PY" ] && [ -f "$REPO/tools/check-deps.py" ]; then
	echo "checking every program's DLLs"
	"$PY" -I "$REPO/tools/check-deps.py" "$(W "$OUT/TeslaTech")"
fi
echo "done: $OUT ($(du -sh "$OUT" | cut -f1))"
