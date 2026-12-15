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
#   - opens the firewall for TeslaTech's ports on the centre's network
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

if (-not $Apply) { Write-Output "(a dry run: nothing is changed without -Apply)" }
if ($Apply) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw "run this from an administrator PowerShell" }
    if ($User -ne $env:USERNAME) { throw "run this signed in as $User (the shell setting is that account's own)" }
}

if ($Undo) {
    Step "the desktop back as this account's shell" { Remove-ItemProperty -Path $userShell -Name Shell -ErrorAction SilentlyContinue }
    Step "automatic sign-in off" {
        Set-ItemProperty -Path $winlogon -Name AutoAdminLogon -Value "0"
        Remove-ItemProperty -Path $winlogon -Name DefaultPassword -ErrorAction SilentlyContinue
    }
    Step "TeslaTech's firewall rules removed" { Get-NetFirewallRule -DisplayName "TeslaTech*" -ErrorAction SilentlyContinue | Remove-NetFirewallRule }
    Write-Output "Sign out and in again for the desktop."
    exit 0
}

if (-not (Test-Path $pyw)) { throw "no $pyw - is -Root the TeslaTech folder? ($Root)" }
if (-not (Test-Path $boot)) { throw "no $boot" }
Write-Output "TeslaTech $Role, from $Root, for the account $User"

Step "sign $User in automatically at power-on" {
    Set-ItemProperty -Path $winlogon -Name AutoAdminLogon -Value "1"
    Set-ItemProperty -Path $winlogon -Name DefaultUserName -Value $User
    Set-ItemProperty -Path $winlogon -Name DefaultDomainName -Value $env:COMPUTERNAME
    if ($Password) { Set-ItemProperty -Path $winlogon -Name DefaultPassword -Value $Password }
}
Step "TeslaTech as $User's shell: $shell" {
    New-Item -Path $userShell -Force | Out-Null
    Set-ItemProperty -Path $userShell -Name Shell -Value $shell
}
Step "no sleep, no hibernation, screens always on" {
    powercfg /change standby-timeout-ac 0 | Out-Null
    powercfg /change monitor-timeout-ac 0 | Out-Null
    powercfg /change hibernate-timeout-ac 0 | Out-Null
    powercfg /hibernate off | Out-Null
}
Step "no screen saver, no lock after it" {
    Set-ItemProperty -Path "HKCU:\Control Panel\Desktop" -Name ScreenSaveActive -Value "0"
    Set-ItemProperty -Path "HKCU:\Control Panel\Desktop" -Name ScreenSaverIsSecure -Value "0"
}
Step "no notification pop-ups" {
    New-Item -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications" -Name ToastEnabled -Value 0 -Type DWord
}
Step "Windows Update's active hours 6:00-24:00 (it restarts only outside them)" {
    $wu = "HKLM:\SOFTWARE\Microsoft\WindowsUpdate\UX\Settings"
    New-Item -Path $wu -Force | Out-Null
    Set-ItemProperty -Path $wu -Name ActiveHoursStart -Value 6 -Type DWord
    Set-ItemProperty -Path $wu -Name ActiveHoursEnd -Value 0 -Type DWord
}
# TeslaTech's ports (common/proto.py), open to the centre's own subnet only.
$rules = if ($Role -eq "pod") {
    @(@{n = "TeslaTech pod commands"; p = "TCP"; port = 8895 }, @{n = "TeslaTech pod discovery"; p = "UDP"; port = 5297 })
} else {
    @(@{n = "TeslaTech console beacons"; p = "UDP"; port = 5298 }, @{n = "TeslaTech console"; p = "TCP"; port = 8896 })
}
foreach ($r in $rules) {
    Step "firewall: $($r.n) ($($r.p) $($r.port)), from the local subnet" {
        Get-NetFirewallRule -DisplayName $r.n -ErrorAction SilentlyContinue | Remove-NetFirewallRule
        New-NetFirewallRule -DisplayName $r.n -Direction Inbound -Protocol $r.p -LocalPort $r.port `
            -RemoteAddress LocalSubnet -Profile Any -Action Allow | Out-Null
    }
}
Write-Output ""
Write-Output "Also, in each PC's BIOS: 'Restore on AC power loss' = Power On (the centre's one switch starts everything)."
if ($Apply) { Write-Output "Restart the PC: it should come up in TeslaTech." }
