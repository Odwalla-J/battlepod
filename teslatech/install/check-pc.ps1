# TeslaTech: what is this PC? A read-only report - nothing is changed - of
# what matters for a pod or the console: Windows, processor, memory, graphics
# and driver, screens, the USB-serial boards (MFDs, plasma sign, RIO), sound,
# network, disk, and how far TeslaTech's set-up has got. Safe to run any time,
# over SSH too:
#
#   powershell -ExecutionPolicy Bypass -File check-pc.ps1
param([string]$Root = "C:\TeslaTech")
$ErrorActionPreference = "SilentlyContinue"
function Section($s) { Write-Output ""; Write-Output "== $s" }

$os = Get-CimInstance Win32_OperatingSystem
$cs = Get-CimInstance Win32_ComputerSystem
$ubr = (Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion").UBR
$disp = (Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion").DisplayVersion
Section "Windows"
Write-Output "$($env:COMPUTERNAME): $($os.Caption) $disp (build $($os.BuildNumber).$ubr), $($os.OSArchitecture)"
Write-Output "signed in: $env:USERNAME   model: $($cs.Manufacturer) $($cs.Model)"
$bios = Get-CimInstance Win32_BIOS
Write-Output "BIOS: $($bios.SMBIOSBIOSVersion) ($($bios.ReleaseDate))"

Section "Processor and memory"
Get-CimInstance Win32_Processor | ForEach-Object { Write-Output "$($_.Name.Trim()) - $($_.NumberOfCores) cores, $($_.NumberOfLogicalProcessors) threads" }
Write-Output ("{0:N1} GB memory, {1:N1} GB free" -f ($cs.TotalPhysicalMemory / 1GB), ($os.FreePhysicalMemory / 1MB))

Section "Graphics"
Get-CimInstance Win32_VideoController | ForEach-Object {
    Write-Output "$($_.Name): driver $($_.DriverVersion) ($($_.DriverDate)), $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) @ $($_.CurrentRefreshRate) Hz"
}
Section "Screens"
Add-Type -AssemblyName System.Windows.Forms
[System.Windows.Forms.Screen]::AllScreens | ForEach-Object {
    Write-Output ("{0}: {1}x{2} at {3},{4}{5}" -f $_.DeviceName, $_.Bounds.Width, $_.Bounds.Height, $_.Bounds.X, $_.Bounds.Y, $(if ($_.Primary) { " (main)" } else { "" }))
}
Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorID | ForEach-Object {
    $n = ($_.UserFriendlyName | Where-Object { $_ } | ForEach-Object { [char]$_ }) -join ""
    Write-Output "  monitor: $n"
}

Section "Serial ports (MFDs, plasma sign, RIO)"
$ports = Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -match "\(COM\d+\)" }
if ($ports) { $ports | Sort-Object Name | ForEach-Object { Write-Output "$($_.Name)   [$($_.PNPDeviceID.Split('\')[1])]" } }
else { Write-Output "(none)" }
$bad = Get-CimInstance Win32_PnPEntity | Where-Object { $_.ConfigManagerErrorCode -ne 0 }
if ($bad) {
    Section "Devices without a working driver"
    $bad | ForEach-Object { Write-Output "$($_.Name) [code $($_.ConfigManagerErrorCode)] $($_.PNPDeviceID)" }
}

Section "Game controllers and sound"
Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPClass -eq "HIDClass" -and $_.Name -match "game|joystick|controller" } |
    ForEach-Object { Write-Output "controller: $($_.Name)" }
Get-CimInstance Win32_SoundDevice | ForEach-Object { Write-Output "sound: $($_.Name)" }

Section "Network"
Get-NetAdapter -Physical | ForEach-Object {
    $ip = (Get-NetIPAddress -InterfaceIndex $_.ifIndex -AddressFamily IPv4 | ForEach-Object { "$($_.IPAddress)/$($_.PrefixLength) ($($_.PrefixOrigin))" }) -join ", "
    $gw = (Get-NetRoute -InterfaceIndex $_.ifIndex -DestinationPrefix "0.0.0.0/0" | ForEach-Object NextHop) -join ", "
    $cat = (Get-NetConnectionProfile -InterfaceIndex $_.ifIndex).NetworkCategory
    Write-Output "$($_.Name): $($_.Status) $($_.LinkSpeed) $($_.MacAddress)  $ip  gateway: $gw  $cat"
}

Section "Disk"
Get-PSDrive -PSProvider FileSystem | Where-Object { $_.Used -ne $null -and ($_.Used + $_.Free) -gt 0 } | ForEach-Object {
    Write-Output ("{0}: {1:N1} GB free of {2:N1}" -f $_.Name, ($_.Free / 1GB), (($_.Used + $_.Free) / 1GB))
}
Get-PhysicalDisk | ForEach-Object { Write-Output "$($_.FriendlyName): $($_.MediaType), $($_.HealthStatus)" }

Section "Windows parts TeslaTech uses"
$dp = Get-WindowsOptionalFeature -Online -FeatureName DirectPlay
Write-Output "DirectPlay: $(if ($dp) { $dp.State } else { '(needs administrator to read)' })"
$edge = Get-Item "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
Write-Output "Edge (the console's screens): $(if ($edge) { $edge.VersionInfo.ProductVersion } else { 'MISSING' })"
$sshd = Get-Service sshd
Write-Output "OpenSSH server: $(if ($sshd) { "$($sshd.Status), $($sshd.StartType)" } else { 'not installed' })"
$mp = Get-MpPreference
Write-Output "Defender exclusions: $(if ($mp.ExclusionPath) { $mp.ExclusionPath -join ', ' } else { '(none, or not readable)' })"
$pp = (powercfg /getactivescheme) -replace "^.*\((.*)\).*$", '$1'
Write-Output "power plan: $pp"

Section "TeslaTech"
if (Test-Path (Join-Path $Root "teslatech\VERSION")) {
    Write-Output "installed at $Root, version $(Get-Content (Join-Path $Root 'teslatech\VERSION'))"
    $ini = Join-Path $Root "data\pod.ini"
    if (Test-Path $ini) { Write-Output "pod.ini: $((Get-Content $ini | Where-Object { $_ -match '^\s*number' }) -join ' ')" }
} else { Write-Output "not installed at $Root" }
$wl = Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon"
Write-Output "automatic sign-in: $(if ($wl.AutoAdminLogon -eq '1') { "on, as $($wl.DefaultUserName)" } else { 'off' })"
$sh = (Get-ItemProperty "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon").Shell
Write-Output "this account's shell: $(if ($sh) { $sh } else { 'the desktop (Explorer)' })"
