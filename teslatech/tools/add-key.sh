#!/bin/bash
# Let this PC into a centre PC over SSH without a password: puts the public
# half of ~/.ssh/teslatech_ed25519 on it (asks the account's password once).
# For an administrator account Windows' OpenSSH reads only
# C:\ProgramData\ssh\administrators_authorized_keys (Administrators and SYSTEM
# only); the account's own .ssh\authorized_keys gets it too.
#   bash teslatech/tools/add-key.sh USER@HOST
set -e
KEY="${TESLATECH_KEY:-$HOME/.ssh/teslatech_ed25519}"
[ -f "$KEY.pub" ] || ssh-keygen -q -t ed25519 -N "" -C "teslatech-deploy" -f "$KEY"
PUB="$(cat "$KEY.pub")"
PS="\$ProgressPreference = 'SilentlyContinue'; \$k = '$PUB'
\$a = 'C:\ProgramData\ssh\administrators_authorized_keys'
if (-not (Test-Path \$a) -or -not (Select-String -Path \$a -SimpleMatch \$k -Quiet)) { Add-Content -Path \$a -Value \$k -Encoding ascii }
icacls.exe \$a /inheritance:r /grant 'Administrators:F' /grant 'SYSTEM:F' | Out-Null
\$u = Join-Path \$env:USERPROFILE '.ssh'
New-Item -ItemType Directory -Force -Path \$u | Out-Null
\$f = Join-Path \$u 'authorized_keys'
if (-not (Test-Path \$f) -or -not (Select-String -Path \$f -SimpleMatch \$k -Quiet)) { Add-Content -Path \$f -Value \$k -Encoding ascii }
'key added'"
ENC=$(printf '%s' "$PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
ssh -o StrictHostKeyChecking=accept-new "$1" "powershell -NoProfile -ExecutionPolicy Bypass -EncodedCommand $ENC"
ssh -i "$KEY" -o BatchMode=yes "$1" "echo key works" && echo "now: bash teslatech/tools/deploy.sh $1 check"
