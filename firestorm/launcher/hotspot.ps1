# Windows Mobile Hotspot for the Mech Bay (fslauncher bay_hotspot): this PC's own Wi-Fi
# network, for phones that can't reach it on the building's (a guest network keeps them apart).
# hotspot.ps1 state|on|off|config  ->  one line of JSON.
# config takes the name and password from $env:HS_SSID / $env:HS_PASS (never on a command line).
# Windows' tethering API (NetworkOperatorTetheringManager): no administrator needed.
param([string]$Do = "state")
$ErrorActionPreference = "Stop"
$out = @{}
try {
  Add-Type -AssemblyName System.Runtime.WindowsRuntime
  [Windows.Networking.Connectivity.NetworkInformation, Windows.Networking.Connectivity, ContentType = WindowsRuntime] > $null
  [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager, Windows.Networking.NetworkOperators, ContentType = WindowsRuntime] > $null
  $ext = [System.WindowsRuntimeSystemExtensions].GetMethods()
  $asOp = $ext | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } | Select-Object -First 1
  $asAct = $ext | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' } | Select-Object -First 1
  function Await($op, $type) { $t = $asOp.MakeGenericMethod($type).Invoke($null, @($op)); $t.Wait(-1) | Out-Null; $t.Result }
  function AwaitAction($op) { $t = $asAct.Invoke($null, @($op)); $t.Wait(-1) | Out-Null }
  $TM = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]
  $RES = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]

  # The hotspot shares the connection Windows uses for the internet; without one there is none.
  $p = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
  if (-not $p) { $out.capability = "NoNetwork" }
  else {
    $out.capability = [string]$TM::GetTetheringCapabilityFromConnectionProfile($p)
    $m = $TM::CreateFromConnectionProfile($p)
    if ($Do -eq "on") {
      $r = Await ($m.StartTetheringAsync()) $RES
      $out.result = [string]$r.Status; $out.message = $r.AdditionalErrorMessage
    } elseif ($Do -eq "off") {
      $r = Await ($m.StopTetheringAsync()) $RES
      $out.result = [string]$r.Status; $out.message = $r.AdditionalErrorMessage
    } elseif ($Do -eq "config") {
      $c = $m.GetCurrentAccessPointConfiguration()
      if ($env:HS_SSID) { $c.Ssid = $env:HS_SSID }
      if ($env:HS_PASS) { $c.Passphrase = $env:HS_PASS }
      AwaitAction ($m.ConfigureAccessPointAsync($c))
      $out.result = "Success"
    }
    $c = $m.GetCurrentAccessPointConfiguration()
    $out.state = [string]$m.TetheringOperationalState
    $out.ssid = $c.Ssid
    $out.passphrase = $c.Passphrase
    $out.count = $m.ClientCount
    $out.max = $m.MaxClientCount
    $out.clients = @()
    if ($out.state -eq "On") {
      foreach ($cl in $m.GetTetheringClients()) { $out.clients += @{ mac = $cl.MacAddress; names = @($cl.HostNames | ForEach-Object { $_.DisplayName }) } }
    }
  }
} catch {
  $out.error = $_.Exception.InnerException.Message
  if (-not $out.error) { $out.error = $_.Exception.Message }
}
$out | ConvertTo-Json -Compress -Depth 4
