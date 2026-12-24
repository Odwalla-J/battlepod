# TeslaTech installer for Windows 10: makes this PC a pod or the console of
# the centre, booting straight into TeslaTech. Run from an administrator
# PowerShell (or Install-Pod.cmd / Install-Console.cmd beside the TeslaTech
# folder, which ask for the pod number and do this), signed in as the account
# that will run TeslaTech:
#
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Role pod -Pod 1           (shows what it would do)
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Role pod -Pod 1 -Apply    (does it)
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Role console -Apply
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Undo -Apply               (a normal desktop again)
#
# In order:
#   1. checks: administrator, 64-bit Windows 10, disk space
#   2. copies the TeslaTech folder (-Source, default the one beside this
#      installer kit) to -Dest (C:\TeslaTech). Installing again keeps the
#      machine's own data (data\) and the pilots' (game*\profiles, reports, stats)
#   3. Windows' DirectPlay (Firestorm and Ultimate's MW4 asks for it)
#   4. Defender leaves C:\TeslaTech alone (the games' shims hook DirectDraw and
#      DirectInput, which scanners dislike; scans mid-match stutter the games)
#      pods: Ultimate's HD pictures compressed for the card (texbc.exe: game-combined\d3d11\textures-bc)
#   5. tidy-windows.ps1: Windows quietened down (see there; all undoable)
#   6. the pod's number (data\pod.ini) - the console can change it later; the
#      time zone (-TimeZone, Windows' name for it; "" leaves it)
#   7. setup-kiosk.ps1: automatic sign-in, TeslaTech as the shell, no sleep,
#      USB power saving off, firewall, lock-down
#   8. the computer's name: TT-POD1..16 / TT-CONSOLE (-KeepName to leave it)
#   9. with -Address: a fixed address on the centre's network adapter (last,
#      as it can cut an SSH session that came in on that adapter)
# Then restart (-Restart does it): the PC comes up in TeslaTech.
# A log of every step: <Dest>\data\logs\install-<date>.log
param(
    [ValidateSet("pod", "console")][string]$Role = "pod",
    [ValidateRange(0, 16)][int]$Pod = 0,     # a centre has up to 16 pods
    [ValidateSet(0, 90, 270)][int]$RadarRotate = 90,   # the radar monitor on its side, as in the pods (0: landscape)
    [string]$Source = "",
    [string]$Dest = "C:\TeslaTech",
    [string]$User = $env:USERNAME,
    [string]$Password = "",
    [string]$TimeZone = "Eastern Standard Time",     # the centre's: log times, receipts (tzutil /l lists them)
    [string]$Address = "",          # e.g. 10.10.0.11/24 ("auto": console .10, pod N .(10+N): .11-.26, on 10.10.0.0/24)
    [string]$Adapter = "",          # the centre's network adapter (default: the one wired adapter that is up)
    [switch]$KeepName,
    [switch]$SkipCopy,
    [switch]$Restart,
    [switch]$Apply,
    [switch]$Undo
)
$ErrorActionPreference = "Stop"
$kit = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent        # ...\TeslaTech (this script is in teslatech\install)
if (-not $Source) { $Source = $kit }

function Say($s) { Write-Output $s }
# One key of an ini file set, the rest left as it is.
function Set-IniValue([string]$Path, [string]$Sec, [string]$Key, $Value) {
    $lines = @()
    if (Test-Path $Path) { $lines = @(Get-Content $Path -Encoding UTF8) }
    $out = @(); $inSec = $false; $done = $false
    foreach ($l in $lines) {
        if ($l -match "^\s*\[(.+)\]") {
            if ($inSec -and -not $done) { $out += "$Key = $Value"; $done = $true }
            $inSec = $Matches[1] -eq $Sec
        } elseif ($inSec -and $l -match "^\s*$([regex]::Escape($Key))\s*=") { $l = "$Key = $Value"; $done = $true }
        $out += $l
    }
    if ($inSec -and -not $done) { $out += "$Key = $Value"; $done = $true }
    if (-not $done) { $out += "[$Sec]"; $out += "$Key = $Value" }
    # UTF-8 without the byte-order mark Windows PowerShell's -Encoding UTF8 puts first
    [IO.File]::WriteAllLines($Path, [string[]]$out)
}
function Step($what, [scriptblock]$do) {
    if ($Apply) { & $do; Say "done: $what" } else { Say "would: $what" }
}

if ($Apply) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw "run this from an administrator PowerShell" }
    if ($User -ne $env:USERNAME) { throw "run this signed in as $User (the shell and the quieter settings are that account's own)" }
    New-Item -ItemType Directory -Force -Path (Join-Path $Dest "data\logs") | Out-Null
    Start-Transcript -Path (Join-Path $Dest ("data\logs\install-" + (Get-Date -Format "yyyyMMdd-HHmmss") + ".log")) | Out-Null
} else {
    Say "(a dry run: nothing is changed without -Apply)"
}

$installed = Join-Path $Dest "teslatech\install"

if ($Undo) {
    if (-not (Test-Path $installed)) { throw "no TeslaTech at $Dest" }
    $a = @("-ExecutionPolicy", "Bypass", "-File")
    if ($Apply) {
        & powershell @a (Join-Path $installed "setup-kiosk.ps1") -Root $Dest -Undo -Apply
        & powershell @a (Join-Path $installed "tidy-windows.ps1") -Journal (Join-Path $Dest "data\tidy-undo.json") -Undo -Apply
        Remove-MpPreference -ExclusionPath $Dest -ErrorAction SilentlyContinue
        Say "done: a normal desktop again after a restart. C:\TeslaTech itself is left in place."
        Stop-Transcript | Out-Null
    } else {
        Say "would: setup-kiosk.ps1 -Undo, tidy-windows.ps1 -Undo, Defender's exclusion of $Dest removed"
    }
    exit 0
}

# 1. checks
$os = Get-CimInstance Win32_OperatingSystem
Say "TeslaTech $Role$(if ($Role -eq 'pod') { " $Pod" }) on $($env:COMPUTERNAME): $($os.Caption) $($os.Version), $([math]::Round($os.TotalVisibleMemorySize / 1MB, 1)) GB"
if (-not [Environment]::Is64BitOperatingSystem) { throw "TeslaTech needs 64-bit Windows" }
if ([int]$os.BuildNumber -lt 17763) { throw "TeslaTech needs Windows 10 1809 or later (this is build $($os.BuildNumber))" }
if ($Role -eq "pod" -and ($Pod -lt 1 -or $Pod -gt 16)) { throw "a pod needs its number: -Pod 1 to 16" }
if (-not $SkipCopy) {
    if (-not (Test-Path (Join-Path $Source "teslatech\boot.py"))) { throw "no TeslaTech at -Source $Source" }
    if ((Resolve-Path $Source).Path.TrimEnd("\") -ieq $Dest.TrimEnd("\")) { $SkipCopy = $true; Say "(already in ${Dest}: nothing to copy)" }
}
$drive = Get-PSDrive -Name ($Dest.Substring(0, 1))
if (-not $SkipCopy -and $drive.Free -lt 8GB) { throw "$([math]::Round($drive.Free / 1GB, 1)) GB free on $($Dest.Substring(0, 2)) - TeslaTech needs 8" }

# 2. the files
if (-not $SkipCopy) {
    $keep = @()
    if (Test-Path (Join-Path $Dest "teslatech")) {
        # installing again: this machine's own data and the pilots' stay as they are
        foreach ($d in "data", "game\profiles", "game\reports", "game\stats", "game-combined\profiles",
                       "game-combined\reports", "game-combined\stats") {
            $p = Join-Path $Dest $d
            if (Test-Path $p) { $keep += $p }
        }
    }
    Step "copy $Source to $Dest$(if ($keep) { " (keeping " + ($keep.Count) + " folders of data as they are)" })" {
        $rcArgs = @($Source, $Dest, "/E", "/R:1", "/W:1", "/NFL", "/NDL", "/NP", "/NJH", "/XD", "teslatech.old-*")
        if ($keep) { $rcArgs += $keep }
        & robocopy @rcArgs | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }
        Get-ChildItem -Path $Dest -Recurse -File -ErrorAction SilentlyContinue | Unblock-File -ErrorAction SilentlyContinue
    }
}

# 3. DirectPlay
Step "Windows' DirectPlay feature on" {
    $f = Get-WindowsOptionalFeature -Online -FeatureName DirectPlay -ErrorAction SilentlyContinue
    if ($f -and $f.State -ne "Enabled") {
        Enable-WindowsOptionalFeature -Online -FeatureName DirectPlay -All -NoRestart | Out-Null
    }
}

# 4. Defender
Step "Defender leaves $Dest alone" {
    try { Add-MpPreference -ExclusionPath $Dest } catch { Say "  (Defender not available: $($_.Exception.Message))" }
}

# 4b. Ultimate's HD pictures compressed for the card: d3d11\textures-bc beside the pictures, BC1/BC3 DDS files
# the shim draws instead (a sixth of the card's memory). Made here rather than shipped (2 GB); pictures done
# before are left. Pods only: the console's MW4 draws no view.
$texbc = Join-Path $Dest "game-combined\texbc.exe"
$pics = Join-Path $Dest "game-combined\d3d11\textures"
if ($Role -eq "pod") {
    Step "Ultimate's HD pictures compressed for the card (game-combined\d3d11\textures-bc; a few minutes the first time)" {
        if ((Test-Path $texbc) -and (Test-Path $pics)) {
            & $texbc $pics (Join-Path $Dest "game-combined\d3d11\textures-bc") | Select-Object -Last 1 | ForEach-Object { Say "  $_" }
            if ($LASTEXITCODE) { Say "  (some pictures were not compressed: those are drawn as they are)" }
        } else {
            Say "  (no texbc.exe or no HD pictures in this release: the pictures are drawn as they are)"
        }
    }
}

# 5. Windows quietened
$tidy = Join-Path $installed "tidy-windows.ps1"
if (-not (Test-Path $tidy)) { $tidy = Join-Path $PSScriptRoot "tidy-windows.ps1" }
$tidyArgs = @("-ExecutionPolicy", "Bypass", "-File", $tidy, "-Role", $Role, "-Journal", (Join-Path $Dest "data\tidy-undo.json"))
if ($Apply) { $tidyArgs += "-Apply" }
& powershell @tidyArgs
if ($LASTEXITCODE) { throw "tidy-windows.ps1 failed" }

# 6. the time zone, and the pod's number
if ($TimeZone) {
    Step "time zone: $TimeZone" {
        tzutil.exe /s $TimeZone
        if ($LASTEXITCODE) { throw "no time zone '$TimeZone' (tzutil /l lists them)" }
    }
}
if ($Role -eq "pod") {
    Step "this is pod $Pod, its radar monitor turned $RadarRotate (data\pod.ini)" {
        $ini = Join-Path $Dest "data\pod.ini"
        Set-IniValue $ini "pod" "number" $Pod
        Set-IniValue $ini "radar" "rotate" $RadarRotate
    }
}

# 7. the kiosk
if (-not $Password) {
    Say "(no -Password: automatic sign-in works only if $User has no password; give it with -Password otherwise)"
}
$kiosk = Join-Path $installed "setup-kiosk.ps1"
if (-not (Test-Path $kiosk)) { $kiosk = Join-Path $PSScriptRoot "setup-kiosk.ps1" }
$kArgs = @("-ExecutionPolicy", "Bypass", "-File", $kiosk, "-Role", $Role, "-Root", $Dest, "-User", $User)
if ($Password) { $kArgs += @("-Password", $Password) }
if ($Apply) { $kArgs += "-Apply" }
& powershell @kArgs
if ($LASTEXITCODE) { throw "setup-kiosk.ps1 failed" }

# 8. the computer's name (and automatic sign-in told the new one)
$name = if ($Role -eq "pod") { "TT-POD$Pod" } else { "TT-CONSOLE" }
if (-not $KeepName -and $env:COMPUTERNAME -ne $name) {
    Step "this PC is called $name (after the restart)" {
        Rename-Computer -NewName $name -Force -WarningAction SilentlyContinue
        Set-ItemProperty -Path "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon" -Name DefaultDomainName -Value $name
    }
}

# 9. the centre's network
if ($Address) {
    if ($Address -eq "auto") {
        $Address = if ($Role -eq "pod") { "10.10.0.$(10 + $Pod)/24" } else { "10.10.0.10/24" }
    }
    $ip, $bits = $Address.Split("/")
    if (-not $bits) { $bits = 24 }
    $nic = $null
    if ($Adapter) { $nic = Get-NetAdapter -Name $Adapter -ErrorAction Stop }
    else {
        $up = @(Get-NetAdapter -Physical | Where-Object { $_.Status -eq "Up" -and $_.MediaType -eq "802.3" })
        if ($up.Count -ne 1) {
            throw "$($up.Count) wired adapters are up ($(($up | ForEach-Object Name) -join ', ')): name the centre's with -Adapter"
        }
        $nic = $up[0]
    }
    Step "address $ip/$bits on '$($nic.Name)', no gateway (the centre's network has no internet); the network is Private" {
        Say "  (an SSH session on this adapter ends here: reconnect to $ip)"
        Set-NetIPInterface -InterfaceIndex $nic.ifIndex -Dhcp Disabled
        Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | Remove-NetIPAddress -Confirm:$false
        Get-NetRoute -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Where-Object { $_.DestinationPrefix -eq "0.0.0.0/0" } | Remove-NetRoute -Confirm:$false
        New-NetIPAddress -InterfaceIndex $nic.ifIndex -IPAddress $ip -PrefixLength ([int]$bits) | Out-Null
        Set-NetConnectionProfile -InterfaceIndex $nic.ifIndex -NetworkCategory Private -ErrorAction SilentlyContinue
    }
}

if ($Apply) {
    Say "Installed. On restart this PC comes up in TeslaTech as $(if ($Role -eq 'pod') { "pod $Pod" } else { 'the console' })."
    Stop-Transcript | Out-Null
    if ($Restart) { Restart-Computer -Force }
}
