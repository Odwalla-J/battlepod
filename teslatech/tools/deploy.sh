#!/bin/bash
# Install TeslaTech on a centre PC over SSH, from this one.
#
#   bash teslatech/tools/deploy.sh USER@HOST check                  the PC's report (check-pc.ps1)
#   bash teslatech/tools/deploy.sh USER@HOST send                   copy the kit to C:\TeslaTech-Setup
#   bash teslatech/tools/deploy.sh USER@HOST pod N [install args]   dry run of the install as pod N
#   bash teslatech/tools/deploy.sh USER@HOST console [install args] dry run of the install as the console
#   ... add -Apply to the install args to do it; -Restart to restart after.
#   e.g. deploy.sh admin@192.168.1.50 pod 1 -Password secret -Apply
#
# The kit is ..\TeslaTech-Setup (make-installer.sh). SSH uses the key
# ~/.ssh/teslatech_ed25519; put it on each PC once with add-key.sh.
# The target needs Windows 10's OpenSSH server, and an administrator account.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
KIT="${TESLATECH_KIT:-$(dirname "$REPO")/TeslaTech-Setup}"
KEY="${TESLATECH_KEY:-$HOME/.ssh/teslatech_ed25519}"
HOST="$1"; WHAT="$2"; shift 2 || { sed -n '2,14p' "$0"; exit 2; }
SSH=(ssh -i "$KEY" -o BatchMode=yes -o ConnectTimeout=10 -o StrictHostKeyChecking=accept-new "$HOST")
INST='C:\TeslaTech-Setup\TeslaTech\teslatech\install'

# Run PowerShell on the target: the script goes base64 (UTF-16LE), so no
# quoting survives cmd or PowerShell as the SSH shell.
rps() {
	local enc
	enc=$(printf '%s' "\$ProgressPreference = 'SilentlyContinue'; $1" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
	"${SSH[@]}" "powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand $enc"
}
q() { local s="${1//\'/\'\'}"; printf "'%s'" "$s"; }     # a PowerShell single-quoted string

case "$WHAT" in
check)
	if rps "Test-Path '$INST\check-pc.ps1'" | grep -q True; then
		rps "& '$INST\check-pc.ps1'"
	else
		# not sent yet: this repo's copy, sent on its own (too long for a command line)
		rps "New-Item -ItemType Directory -Force -Path 'C:\TeslaTech-Setup' | Out-Null"
		scp -q -i "$KEY" -o BatchMode=yes "$REPO/teslatech/install/check-pc.ps1" "$HOST:C:/TeslaTech-Setup/check-pc.ps1"
		rps "& 'C:\TeslaTech-Setup\check-pc.ps1'"
	fi
	;;
send)
	[ -f "$KIT/TeslaTech/teslatech/boot.py" ] || { echo "no kit at $KIT (make-installer.sh)"; exit 1; }
	echo "sending $KIT ($(du -sh "$KIT" | cut -f1)) to $HOST:C:\TeslaTech-Setup"
	rps "New-Item -ItemType Directory -Force -Path 'C:\TeslaTech-Setup' | Out-Null"
	# one tar stream (Windows 10 has tar.exe): far faster than scp for thousands of files
	tar -C "$KIT" -cf - . | "${SSH[@]}" "tar -xf - -C C:/TeslaTech-Setup"
	rps "\$n = (Get-ChildItem -Recurse -File 'C:\TeslaTech-Setup').Count; \"on the PC: \$n files\""
	echo "here: $(find "$KIT" -type f | wc -l) files"
	;;
pod|console)
	ROLE=$WHAT; ARGS="-Role $ROLE"
	if [ "$ROLE" = pod ]; then ARGS="$ARGS -Pod $1"; shift; fi
	for a in "$@"; do
		case "$a" in -*) ARGS="$ARGS $a" ;; *) ARGS="$ARGS $(q "$a")" ;; esac
	done
	rps "& '$INST\install.ps1' $ARGS; exit \$LASTEXITCODE"
	;;
*)
	sed -n '2,14p' "$0"; exit 2 ;;
esac
