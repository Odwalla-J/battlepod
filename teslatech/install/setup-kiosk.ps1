# TeslaTech kiosk setup: make this PC boot straight into TeslaTech as a pod or
# the console. Run once per PC, from an administrator PowerShell, after
# copying the TeslaTech folder onto it:
#
#   powershell -ExecutionPolicy Bypass -File setup-kiosk.ps1 -Role pod               (shows what it would do)
#   powershell -ExecutionPolicy Bypass -File setup-kiosk.ps1 -Role pod -Apply        (does it)
#   powershell -ExecutionPolicy Bypass -File setup-kiosk.ps1 -Undo -Apply            (back to a normal desktop)
#
# What it does, for the Windows account that will run TeslaTech (-User,
# default the one running this):
#   - signs that account in automatically at power-on (-Password if it has one)
#   - makes TeslaTech that account's shell in place of the desktop: Explorer
#     never starts (per-user Winlogon\Shell - works on Windows 10 Home)
#   - no sleep, no screen off, no screen saver, no notifications
#   - no Windows on screen at power-on or off: no boot logo or spinner, no
#     "Welcome", name or "Shutting down", no picture behind the sign-in
#   - USB devices (MFDs, plasma sign, RIO) never powered down to save energy
#   - opens the firewall for TeslaTech's ports and the games' programs on the centre's network
#   - locks it down: no Task Manager, and nothing on Ctrl+Alt+Del's screen but
#     restart and shut down (no lock, switch user, sign out, change password);
#     Edge's kiosk window cannot be left for the browser around it
# Pod number, screens and the rest are set from the console afterwards.
# To reach Windows later: the console's service menu, "Exit to Windows".
param(
    [ValidateSet("pod", "console")][string]$Role = "pod",
    [string]$Root = (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent),
    [string]$User = $env:USERNAME,
    [string]$Password = "",
    [switch]$Apply,
    [switch]$Undo
)
$ErrorActionPreference = "Stop"
$winlogon = "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon"
$userShell = "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"
$pyw = Join-Path $Root "python\pythonw.exe"
$boot = Join-Path $Root "teslatech\boot.py"
$shell = "`"$pyw`" `"$boot`" $Role"

function Step($what, [scriptblock]$do) {
    if ($Apply) { & $do; Write-Output "done: $what" } else { Write-Output "would: $what" }
}
# A registry key, made if it is missing (New-Item -Force on a key that exists empties it: its values and subkeys go).
function Key([string]$Path) { if (-not (Test-Path $Path)) { New-Item -Path $Path -Force | Out-Null } }

if (-not $Apply) { Write-Output "(a dry run: nothing is changed without -Apply)" }
if ($Apply) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw "run this from an administrator PowerShell" }
    if ($User -ne $env:USERNAME) { throw "run this signed in as $User (the shell setting is that account's own)" }
}

$policies = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Policies\System"
$explorerPol = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Policies\Explorer"
$edgePol = "HKLM:\SOFTWARE\Policies\Microsoft\Edge"
$sysPol = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"
$logonPol = "HKLM:\SOFTWARE\Policies\Microsoft\Windows\System"

# The MFDs, plasma sign and RIO are USB-serial boards: Windows must never
# power them down to save energy, or one drops out in the middle of a match.
$usbSub = "2a737441-1930-4402-8d77-b2bebba308a3"; $usbSuspend = "48e6b7a6-50f5-4782-a5d4-53bb8f07e226"
$pcieSub = "501a4d13-42af-4429-9fd1-a8218c268e20"; $pcieAspm = "ee12f906-d277-404b-b6da-e5fa1a576df5"
function UsbPowerSaving([int]$on) {
    powercfg /setacvalueindex SCHEME_CURRENT $usbSub $usbSuspend $on | Out-Null
    powercfg /setacvalueindex SCHEME_CURRENT $pcieSub $pcieAspm $on | Out-Null
    powercfg /setactive SCHEME_CURRENT | Out-Null
    # Device Manager's "Allow the computer to turn off this device" on every USB device
    Get-CimInstance -Namespace root\wmi -ClassName MSPower_DeviceEnable -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceName -like "USB\*" } |
        ForEach-Object { Set-CimInstance -InputObject $_ -Property @{ Enable = [bool]$on } -ErrorAction SilentlyContinue }
}

if ($Undo) {
    Step "the desktop back as this account's shell" { Remove-ItemProperty -Path $userShell -Name Shell -ErrorAction SilentlyContinue }
    Step "Task Manager and Ctrl+Alt+Del's choices back" {
        foreach ($n in "DisableTaskMgr", "DisableLockWorkstation", "DisableChangePassword") {
            Remove-ItemProperty -Path $policies -Name $n -ErrorAction SilentlyContinue }
        foreach ($n in "NoLogoff", "HideFastUserSwitching") {
            Remove-ItemProperty -Path $explorerPol -Name $n -ErrorAction SilentlyContinue }
        foreach ($n in "KioskDeleteDownloadsOnExit", "BrowserSignin", "HideFirstRunExperience", "TranslateEnabled") {
            Remove-ItemProperty -Path $edgePol -Name $n -ErrorAction SilentlyContinue }
    }
    Step "automatic sign-in off" {
        Set-ItemProperty -Path $winlogon -Name AutoAdminLogon -Value "0"
        Remove-ItemProperty -Path $winlogon -Name DefaultPassword -ErrorAction SilentlyContinue
    }
    Step "USB power saving back to Windows' defaults" { UsbPowerSaving 1 }
    Step "Windows' boot logo, spinner and messages back" {
        bcdedit.exe /deletevalue "{globalsettings}" bootuxdisabled | Out-Null
        bcdedit.exe /deletevalue "{current}" quietboot | Out-Null
        Remove-ItemProperty -Path $sysPol -Name DisableStatusMessages -ErrorAction SilentlyContinue
        Remove-ItemProperty -Path $sysPol -Name DontDisplayUserName -ErrorAction SilentlyContinue
        Remove-ItemProperty -Path $logonPol -Name DisableLogonBackgroundImage -ErrorAction SilentlyContinue
    }
    Step "TeslaTech's firewall rules removed" { Get-NetFirewallRule -DisplayName "TeslaTech*" -ErrorAction SilentlyContinue | Remove-NetFirewallRule }
    Write-Output "Sign out and in again for the desktop."
    exit 0
}

foreach ($need in $pyw, $boot) {
    if (-not (Test-Path $need)) {
        if ($Apply) { throw "no $need - is -Root the TeslaTech folder? ($Root)" }
        Write-Output "(not there yet: $need)"
    }
}
Write-Output "TeslaTech $Role, from $Root, for the account $User"

Step "sign $User in automatically at power-on" {
    Set-ItemProperty -Path $winlogon -Name AutoAdminLogon -Value "1"
    Set-ItemProperty -Path $winlogon -Name DefaultUserName -Value $User
    Set-ItemProperty -Path $winlogon -Name DefaultDomainName -Value $env:COMPUTERNAME
    if ($Password) { Set-ItemProperty -Path $winlogon -Name DefaultPassword -Value $Password }
    # Windows 10's "passwordless sign-in" setting hides automatic sign-in: off
    $pl = "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\PasswordLess\Device"
    Key $pl
    Set-ItemProperty -Path $pl -Name DevicePasswordLessBuildVersion -Value 0 -Type DWord
}
Step "TeslaTech as $User's shell: $shell" {
    Key $userShell
    Set-ItemProperty -Path $userShell -Name Shell -Value $shell
}
Step "no sleep, no hibernation, screens always on" {
    powercfg /change standby-timeout-ac 0 | Out-Null
    powercfg /change monitor-timeout-ac 0 | Out-Null
    powercfg /change hibernate-timeout-ac 0 | Out-Null
    powercfg /hibernate off | Out-Null
}
Step "USB devices never powered down (selective suspend off, per-device power saving off, PCIe link power off)" { UsbPowerSaving 0 }
Step "no screen saver, no lock after it" {
    Set-ItemProperty -Path "HKCU:\Control Panel\Desktop" -Name ScreenSaveActive -Value "0"
    Set-ItemProperty -Path "HKCU:\Control Panel\Desktop" -Name ScreenSaverIsSecure -Value "0"
}
Step "no notification pop-ups" {
    Key "HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications"
    Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications" -Name ToastEnabled -Value 0 -Type DWord
}
# What Windows shows between the PC's own logo and TeslaTech: the Windows logo and its spinner (boot
# graphics off: the screen stays dark), "Welcome", "Preparing Windows", "Shutting down" (status
# messages off), the account's name as it signs in, and the sign-in screen's picture (a plain colour instead).
Step "no Windows on screen at power-on or off: no boot logo, spinner, Welcome, name or Shutting down" {
    bcdedit.exe /set "{globalsettings}" bootuxdisabled on | Out-Null
    if ($LASTEXITCODE) { throw "bcdedit could not turn the boot graphics off" }
    bcdedit.exe /set "{current}" quietboot on | Out-Null
    Key $sysPol
    Set-ItemProperty -Path $sysPol -Name DisableStatusMessages -Value 1 -Type DWord
    Set-ItemProperty -Path $sysPol -Name DontDisplayUserName -Value 1 -Type DWord
    Key $logonPol
    Set-ItemProperty -Path $logonPol -Name DisableLogonBackgroundImage -Value 1 -Type DWord
}
Step "Windows Update's active hours 6:00-24:00 (it restarts only outside them)" {
    $wu = "HKLM:\SOFTWARE\Microsoft\WindowsUpdate\UX\Settings"
    Key $wu
    Set-ItemProperty -Path $wu -Name ActiveHoursStart -Value 6 -Type DWord
    Set-ItemProperty -Path $wu -Name ActiveHoursEnd -Value 0 -Type DWord
}
Step "no Task Manager; Ctrl+Alt+Del offers only restart and shut down" {
    Key $policies
    Key $explorerPol
    Set-ItemProperty -Path $policies -Name DisableTaskMgr -Value 1 -Type DWord
    Set-ItemProperty -Path $policies -Name DisableLockWorkstation -Value 1 -Type DWord
    Set-ItemProperty -Path $policies -Name DisableChangePassword -Value 1 -Type DWord
    Set-ItemProperty -Path $explorerPol -Name NoLogoff -Value 1 -Type DWord
    Set-ItemProperty -Path $explorerPol -Name HideFastUserSwitching -Value 1 -Type DWord
}
Step "Edge's kiosk: no sign-in, no first-run pages, no translation offers" {
    Key $edgePol
    Set-ItemProperty -Path $edgePol -Name BrowserSignin -Value 0 -Type DWord
    Set-ItemProperty -Path $edgePol -Name HideFirstRunExperience -Value 1 -Type DWord
    Set-ItemProperty -Path $edgePol -Name TranslateEnabled -Value 0 -Type DWord
    Set-ItemProperty -Path $edgePol -Name KioskDeleteDownloadsOnExit -Value 1 -Type DWord
}
# TeslaTech's ports (common/proto.py), open to the centre's own subnet only.
$rules = if ($Role -eq "pod") {
    @(@{n = "TeslaTech pod commands"; p = "TCP"; port = 8895 }, @{n = "TeslaTech pod discovery"; p = "UDP"; port = 5297 })
} else {
    @(@{n = "TeslaTech console beacons"; p = "UDP"; port = 5298 }, @{n = "TeslaTech console"; p = "TCP"; port = 8896 },
      @{n = "TeslaTech pilots server (phones)"; p = "TCP"; port = 8770 }, @{n = "TeslaTech updates for the pods"; p = "TCP"; port = 8897 })
}
foreach ($r in $rules) {
    Step "firewall: $($r.n) ($($r.p) $($r.port)), from the local subnet" {
        Get-NetFirewallRule -DisplayName $r.n -ErrorAction SilentlyContinue | Remove-NetFirewallRule
        New-NetFirewallRule -DisplayName $r.n -Direction Inbound -Protocol $r.p -LocalPort $r.port `
            -RemoteAddress LocalSubnet -Profile Any -Action Allow | Out-Null
    }
}
# The games network on ports of their own - the BattleTech 3.0 and Red Planet hubs (TeslaTech's Python,
# on the console), Red Planet 4's rpl4opt on each pod, Firestorm's MW4 and its DirectPlay (ports it picks
# as it goes) - so each program is let in from the centre's network, whatever its port. A kiosk has no
# desktop for Windows' "allow access?" question, which would otherwise block them unseen.
$progs = @(Join-Path $Root "python\python.exe"; Join-Path $Root "python\pythonw.exe")
foreach ($d in "game", "game-combined", "battletech", "redplanet", "rp4\game") {
    $dir = Join-Path $Root $d
    if (Test-Path $dir) { $progs += Get-ChildItem -Path $dir -Filter *.exe -File | ForEach-Object FullName }
}
$progs += @("$env:WINDIR\SysWOW64\dplaysvr.exe", "$env:WINDIR\System32\dplaysvr.exe") | Where-Object { Test-Path $_ }
Step "firewall: the games' own programs ($($progs.Count)), from the local subnet" {
    Get-NetFirewallRule -DisplayName "TeslaTech program: *" -ErrorAction SilentlyContinue | Remove-NetFirewallRule
    foreach ($p in $progs) {
        $rel = if ($p.StartsWith($Root)) { $p.Substring($Root.Length).TrimStart("\") } else { Split-Path $p -Leaf }
        New-NetFirewallRule -DisplayName "TeslaTech program: $rel" -Direction Inbound -Program $p `
            -RemoteAddress LocalSubnet -Profile Any -Action Allow | Out-Null
    }
}
Write-Output ""
Write-Output "Also, in each PC's BIOS: 'Restore on AC power loss' = Power On (the centre's one switch starts everything)."
if ($Apply) { Write-Output "Restart the PC: it should come up in TeslaTech." }
