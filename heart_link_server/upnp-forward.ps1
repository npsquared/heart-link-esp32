<#
  Asks your router (by UPnP) to forward TCP port 8883 to this PC, the way Plex
  opens its own port. You don't run this yourself: setup-server.ps1 -UPnP copies
  it to C:\ProgramData\HeartLink and runs it, and the scheduled task
  "Heart Link UPnP forward" runs it again every 30 minutes, because routers can
  forget these forwards when they restart, and this PC's local address can change.

  The result goes in C:\ProgramData\HeartLink\upnp-last.txt.
#>
param([int]$Port = 8883)

$ErrorActionPreference = 'Stop'
$resultFile = Join-Path $env:ProgramData 'HeartLink\upnp-last.txt'

function Done($ok, $text) {
  $status = if ($ok) { 'OK' } else { 'FAILED' }
  Set-Content -Path $resultFile -Encoding Ascii -Value ((Get-Date -Format s) + " $status $text")
  if ($ok) { exit 0 } else { exit 1 }
}

try {
  # This PC's local address, on the network that leads to the internet
  $config = Get-NetIPConfiguration | Where-Object { $_.IPv4DefaultGateway -and $_.NetAdapter.Status -eq 'Up' } |
    Select-Object -First 1
  if (-not $config) { Done $false 'this PC has no network connection with a router' }
  $localIp = @($config.IPv4Address)[0].IPAddress

  # Windows' UPnP discovery service finds the router
  Start-Service -Name SSDPSRV -ErrorAction SilentlyContinue
  $nat = New-Object -ComObject HNetCfg.NATUPnP
  $mappings = $null
  for ($i = 0; $i -lt 10 -and $null -eq $mappings; $i++) {   # finding the router can take a few seconds
    $mappings = $nat.StaticPortMappingCollection
    if ($null -eq $mappings) { Start-Sleep -Seconds 2 }
  }
  # (compared with $null on purpose: a router with no forwards yet is an empty list, not 'no router')
  if ($null -eq $mappings) {
    Done $false 'no UPnP router found (is UPnP on in the router, and is this PC''s network set to Private?)'
  }

  $existing = $null
  foreach ($m in $mappings) {
    if ($m.ExternalPort -eq $Port -and $m.Protocol -eq 'TCP') { $existing = $m }
  }
  if ($existing -and $existing.InternalClient -eq $localIp -and $existing.Enabled) {
    Done $true "already forwarded to ${localIp}:$Port (your internet address: $($existing.ExternalIPAddress))"
  }
  if ($existing) { $mappings.Remove($Port, 'TCP') }   # pointed at an old address: replace it

  $added = $mappings.Add($Port, 'TCP', $Port, $localIp, $true, 'Heart Link MQTT')
  if ($null -eq $added) { Done $false 'the router refused the forward' }
  Done $true "forwarded to ${localIp}:$Port (your internet address: $($added.ExternalIPAddress))"
} catch {
  Done $false $_.Exception.Message
}
