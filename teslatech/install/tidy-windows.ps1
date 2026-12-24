# TeslaTech: quiet Windows 10 down for a pod or the console - nothing on the
# screen but the game, nothing busy on the disk or the network mid-match.
# Run by install.ps1; on its own from an administrator PowerShell:
#
#   powershell -ExecutionPolicy Bypass -File tidy-windows.ps1 -Role pod            (shows what it would do)
#   powershell -ExecutionPolicy Bypass -File tidy-windows.ps1 -Role pod -Apply     (does it)
#   powershell -ExecutionPolicy Bypass -File tidy-windows.ps1 -Undo -Apply         (puts it all back)
#
# Every registry value and service it changes is written first, as it was, to
# a journal (-Journal, default <TeslaTech>\data\tidy-undo.json); -Undo puts each
# one back from it. Run again, it keeps the first record of each, so Undo
# always returns to Windows as it was before TeslaTech.
#
# What it does:
#   - no Game Bar, no game recording, no full-screen optimisations (the old
#     DirectDraw games run as they did on Windows 7)
#   - no crash dialogs waiting for a click (a crashed game leaves nothing on
#     screen; the report is still written)
#   - no tips, suggestions, Spotlight, suggested apps, first sign-in animation,
#     Cortana or web search, AutoPlay, system sounds, background apps
#   - no automatic maintenance, no Store app updates, no delivery optimisation
#     uploads; Windows Update downloads nothing by itself and never restarts
#     while signed in (pods have no internet at all)
#   - High performance power plan, no fast startup
#   - 100% display scaling for the TeslaTech account (the games' screens are
#     laid out in pixels)
#   - services the centre has no use for stopped: telemetry, indexing,
#     prefetch, Xbox, maps, retail demo, (pods only) printing
#   - OneDrive removed
#   - OpenSSH server (when installed) starts with Windows, reachable from the
#     centre's own network only
param(
    [ValidateSet("pod", "console")][string]$Role = "pod",
    [string]$Journal = (Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) "data\tidy-undo.json"),
    [switch]$Apply,
    [switch]$Undo
)
$ErrorActionPreference = "Stop"
if (-not $Apply) { Write-Output "(a dry run: nothing is changed without -Apply)" }
if ($Apply) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw "run this from an administrator PowerShell" }
}

# The journal: what each changed value and service was before.
$script:j = @()
if (Test-Path $Journal) { $script:j = @(Get-Content $Journal -Raw | ConvertFrom-Json) }
function Save-Journal {
    if (-not $Apply) { return }
    New-Item -ItemType Directory -Force -Path (Split-Path $Journal -Parent) | Out-Null
    ConvertTo-Json -InputObject @($script:j) -Depth 4 | Set-Content -Path $Journal -Encoding UTF8
}
function Known($kind, $key) { return @($script:j | Where-Object { $_.kind -eq $kind -and $_.key -eq $key }).Count -gt 0 }

function Set-Reg([string]$Path, [string]$Name, $Value, [string]$Type = "DWord") {
    $key = "$Path|$Name"
    if (-not $Apply) { Write-Output "would: $Path  $Name = $Value"; return }
    if (-not (Known "reg" $key)) {
        $had = $false; $old = $null; $oldType = $null
        $rn = $Name
        if ($Name -eq "(default)") { $rn = "" }        # a key's own value is "" to the registry API
        if (Test-Path $Path) {
            $item = Get-Item -Path $Path
            if ($item.GetValueNames() -contains $rn) {
                $had = $true; $old = $item.GetValue($rn); $oldType = $item.GetValueKind($rn).ToString()
            }
        }
        $script:j += [pscustomobject]@{ kind = "reg"; key = $key; path = $Path; name = $Name; had = $had; value = $old; type = $oldType }
    }
    if (-not (Test-Path $Path)) { New-Item -Path $Path -Force | Out-Null }
    New-ItemProperty -Path $Path -Name $Name -Value $Value -PropertyType $Type -Force | Out-Null
}

function Set-Svc([string]$Name, [string]$Start = "Disabled") {
    $s = Get-Service -Name $Name -ErrorAction SilentlyContinue
    if (-not $s) { return }
    if (-not $Apply) { Write-Output "would: service $Name ($($s.DisplayName)) -> $Start"; return }
    if (-not (Known "svc" $Name)) {
        $script:j += [pscustomobject]@{ kind = "svc"; key = $Name; start = $s.StartType.ToString() }
    }
    try {
        Set-Service -Name $Name -StartupType $Start
        if ($Start -eq "Disabled" -and $s.Status -eq "Running") { Stop-Service -Name $Name -Force -ErrorAction SilentlyContinue }
        Write-Output "done: service $Name -> $Start"
    } catch { Write-Output "skipped: service $Name ($($_.Exception.Message))" }
}

if ($Undo) {
    if (-not (Test-Path $Journal)) { throw "no journal at $Journal - nothing to put back" }
    foreach ($e in $script:j) {
        if ($e.kind -eq "reg") {
            if (-not $Apply) { Write-Output "would put back: $($e.path)  $($e.name)"; continue }
            if ($e.had) {
                if (-not (Test-Path $e.path)) { New-Item -Path $e.path -Force | Out-Null }
                $v = $e.value
                if ($e.type -eq "DWord") { $v = [int]$v }
                New-ItemProperty -Path $e.path -Name $e.name -Value $v -PropertyType $e.type -Force | Out-Null
            } else {
                Remove-ItemProperty -Path $e.path -Name $e.name -ErrorAction SilentlyContinue
            }
        } elseif ($e.kind -eq "svc") {
            if (-not $Apply) { Write-Output "would put back: service $($e.key) -> $($e.start)"; continue }
            try { Set-Service -Name $e.key -StartupType $e.start } catch { Write-Output "skipped: service $($e.key)" }
        }
    }
    if ($Apply) {
        powercfg /setactive SCHEME_BALANCED | Out-Null
        Rename-Item -Path $Journal -NewName ("tidy-undo.done-" + (Get-Date -Format "yyyyMMdd-HHmmss") + ".json")
        Write-Output "done: Windows' settings put back (OneDrive is not reinstalled). Restart the PC."
    }
    exit 0
}

$hkcuCdm = "HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager"
$polWin = "HKLM:\SOFTWARE\Policies\Microsoft\Windows"

Write-Output "-- games: no Game Bar, no recording, no full-screen optimisations"
Set-Reg "HKCU:\System\GameConfigStore" "GameDVR_Enabled" 0
Set-Reg "HKCU:\System\GameConfigStore" "GameDVR_FSEBehaviorMode" 2
Set-Reg "HKCU:\System\GameConfigStore" "GameDVR_HonorUserFSEBehaviorMode" 1
Set-Reg "HKCU:\System\GameConfigStore" "GameDVR_DXGIHonorFSEWindowsCompatible" 1
Set-Reg "HKCU:\Software\Microsoft\Windows\CurrentVersion\GameDVR" "AppCaptureEnabled" 0
Set-Reg "HKCU:\Software\Microsoft\GameBar" "ShowStartupPanel" 0
Set-Reg "HKCU:\Software\Microsoft\GameBar" "UseNexusForGameBarEnabled" 0
Set-Reg "$polWin\GameDVR" "AllowGameDVR" 0

Write-Output "-- no crash dialogs waiting for a click"
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting" "DontShowUI" 1
Set-Reg "$polWin\Windows Error Reporting" "DontShowUI" 1
Set-Reg "HKCU:\Software\Microsoft\Windows\Windows Error Reporting" "DontShowUI" 1
Set-Reg "HKLM:\SYSTEM\CurrentControlSet\Control\Windows" "ErrorMode" 2

Write-Output "-- no tips, suggestions, Spotlight, suggested apps, Cortana, web search"
foreach ($n in "SilentInstalledAppsEnabled", "SystemPaneSuggestionsEnabled", "SoftLandingEnabled", "RotatingLockScreenEnabled",
               "RotatingLockScreenOverlayEnabled", "SubscribedContent-310093Enabled", "SubscribedContent-338387Enabled",
               "SubscribedContent-338388Enabled", "SubscribedContent-338389Enabled", "SubscribedContent-353694Enabled",
               "SubscribedContent-353696Enabled", "PreInstalledAppsEnabled", "OemPreInstalledAppsEnabled", "ContentDeliveryAllowed") {
    Set-Reg $hkcuCdm $n 0
}
Set-Reg "$polWin\CloudContent" "DisableWindowsConsumerFeatures" 1
Set-Reg "$polWin\CloudContent" "DisableSoftLanding" 1
Set-Reg "$polWin\Windows Search" "AllowCortana" 0
Set-Reg "$polWin\Windows Search" "DisableWebSearch" 1
Set-Reg "$polWin\Windows Search" "ConnectedSearchUseWeb" 0
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System" "EnableFirstLogonAnimation" 0
Set-Reg "HKCU:\Software\Microsoft\Windows\CurrentVersion\UserProfileEngagement" "ScoobeSystemSettingEnabled" 0
Set-Reg "HKCU:\Software\Policies\Microsoft\Windows\Explorer" "DisableNotificationCenter" 1

Write-Output "-- no AutoPlay, no system sounds, no background apps"
Set-Reg "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\AutoplayHandlers" "DisableAutoplay" 1
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\Explorer" "NoDriveTypeAutoRun" 255
Set-Reg "HKCU:\AppEvents\Schemes" "(default)" ".None" "String"
# each event's sound itself (a USB board reconnecting mid-match chimes otherwise)
Get-ChildItem "HKCU:\AppEvents\Schemes\Apps" -ErrorAction SilentlyContinue | Get-ChildItem -ErrorAction SilentlyContinue |
    ForEach-Object {
        $cur = Join-Path $_.PSPath ".Current"
        if ((Test-Path $cur) -and (Get-Item $cur).GetValue("")) { Set-Reg ($cur -replace "^Microsoft\.PowerShell\.Core\\Registry::HKEY_CURRENT_USER", "HKCU:") "(default)" "" "String" }
    }
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\LogonUI\BootAnimation" "DisableStartupSound" 1
Set-Reg "HKCU:\Software\Microsoft\Windows\CurrentVersion\BackgroundAccessApplications" "GlobalUserDisabled" 1
Set-Reg "$polWin\AppPrivacy" "LetAppsRunInBackground" 2

Write-Output "-- nothing busy behind a match: maintenance, Store updates, delivery optimisation, Windows Update"
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Schedule\Maintenance" "MaintenanceDisabled" 1
Set-Reg "HKLM:\SOFTWARE\Policies\Microsoft\WindowsStore" "AutoDownload" 2
Set-Reg "$polWin\DeliveryOptimization" "DODownloadMode" 0
Set-Reg "$polWin\WindowsUpdate\AU" "NoAutoRebootWithLoggedOnUsers" 1
Set-Reg "$polWin\WindowsUpdate\AU" "AUOptions" 2
if ($Role -eq "pod") { Set-Reg "$polWin\WindowsUpdate\AU" "NoAutoUpdate" 1 }
Set-Reg "HKLM:\SOFTWARE\Policies\Microsoft\Edge" "StartupBoostEnabled" 0
Set-Reg "HKLM:\SOFTWARE\Policies\Microsoft\Edge" "BackgroundModeEnabled" 0
Set-Reg "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\StorageSense\Parameters\StoragePolicy" "01" 0

Write-Output "-- power: High performance, no fast startup"
Set-Reg "HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power" "HiberbootEnabled" 0
if ($Apply) { powercfg /setactive SCHEME_MIN | Out-Null; Write-Output "done: High performance power plan" }
else { Write-Output "would: High performance power plan" }

Write-Output "-- 100% display scaling for this account"
Set-Reg "HKCU:\Control Panel\Desktop" "LogPixels" 96
Set-Reg "HKCU:\Control Panel\Desktop" "Win8DpiScaling" 1

Write-Output "-- services the centre has no use for"
foreach ($s in "DiagTrack", "dmwappushservice", "WSearch", "XblAuthManager", "XblGameSave", "XboxNetApiSvc",
               "XboxGipSvc", "MapsBroker", "RetailDemo", "lfsvc", "WMPNetworkSvc", "Fax", "wisvc") {
    Set-Svc $s
}
# SysMain is also ReadyBoot, which reads ahead what Windows' start needs: on a mechanical system disk it
# saves many seconds at every power-on, so it stays (or comes back) there; on an SSD it does nothing.
$sysDisk = try { (Get-Partition -DriveLetter ($env:SystemDrive.TrimEnd(":")) | Get-Disk | Get-PhysicalDisk).MediaType } catch { "" }
if ("$sysDisk" -eq "HDD") {
    Set-Svc "SysMain" "Automatic"
    if ($Apply) { Start-Service SysMain -ErrorAction SilentlyContinue }
} else {
    Set-Svc "SysMain"
}
if ($Role -eq "pod") {
    # pods print nothing (receipts come off the console's printer) and have no internet
    Set-Svc "Spooler"
    Set-Svc "edgeupdate"; Set-Svc "edgeupdatem"
}

Write-Output "-- OneDrive"
$od = Join-Path $env:SystemRoot "SysWOW64\OneDriveSetup.exe"
if (-not (Test-Path $od)) { $od = Join-Path $env:SystemRoot "System32\OneDriveSetup.exe" }
if (Test-Path $od) {
    if ($Apply) {
        Get-Process OneDrive -ErrorAction SilentlyContinue | Stop-Process -Force
        Start-Process -FilePath $od -ArgumentList "/uninstall" -Wait
        Write-Output "done: OneDrive removed"
    } else { Write-Output "would: remove OneDrive" }
}
Set-Reg "$polWin\OneDrive" "DisableFileSyncNGSC" 1

Write-Output "-- remote access for setting up: OpenSSH server, the centre's network only"
$sshd = Get-Service -Name sshd -ErrorAction SilentlyContinue
if ($sshd) {
    if ($Apply) {
        Set-Service -Name sshd -StartupType Automatic
        if ($sshd.Status -ne "Running") { Start-Service sshd }
        Get-NetFirewallRule -DisplayName "TeslaTech SSH" -ErrorAction SilentlyContinue | Remove-NetFirewallRule
        New-NetFirewallRule -DisplayName "TeslaTech SSH" -Direction Inbound -Protocol TCP -LocalPort 22 `
            -RemoteAddress LocalSubnet -Profile Any -Action Allow | Out-Null
        Write-Output "done: sshd starts with Windows; TCP 22 open to the local subnet"
    } else { Write-Output "would: sshd automatic, TCP 22 from the local subnet" }
} else {
    Write-Output "(no OpenSSH server on this PC: Settings > Apps > Optional features adds one)"
}

Save-Journal
if ($Apply) { Write-Output "Journal of what was changed: $Journal" }
