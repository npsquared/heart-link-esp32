<#
  Shows who used your Heart Link server, and from which IP address, from the
  logs in C:\ProgramData\HeartLink\logs (written by Mosquitto and the admin
  panel; see the README, "Activity logs").

  Run it in PowerShell "as Administrator" (the logs are readable only by
  administrators), from this folder:

      .\activity-log.ps1                      # sign-ins of the last 7 days: time, IP, device, login
      .\activity-log.ps1 -Days 30             # ... of the last 30 days
      .\activity-log.ps1 -Ip 203.0.113.7      # only from this address
      .\activity-log.ps1 -Everything          # every logged event (hearts, subscriptions, refused
                                              # logins, panel requests), without keep-alive pings
      .\activity-log.ps1 -Follow              # watch new events as they happen (Ctrl+C stops)

  The sign-ins come out as rows, so you can also save them, for example:
      .\activity-log.ps1 -Days 90 | Export-Csv sign-ins.csv -NoTypeInformation
#>
param(
  [int]$Days = 7,
  [string]$Ip,
  [switch]$Everything,
  [switch]$Follow,
  [string]$LogDir = (Join-Path $env:ProgramData 'HeartLink\logs')
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path $LogDir)) {
  Write-Host "No logs in $LogDir yet. Run setup-server.ps1 (as Administrator) to turn activity logging on." -ForegroundColor Yellow
  exit 1
}

# Keep-alive traffic: every device sends these twice a minute
$noise = 'PINGREQ|PINGRESP|No will message specified|Sending CONNACK|Sending SUBACK|Sending UNSUBACK|Sending PUBACK|Received PUBACK|Sending PUBREC|Received PUBREL|Sending PUBCOMP'

function Matches-Ip([string]$line) { return (-not $Ip) -or $line.Contains($Ip) }

if ($Follow) {
  $files = @('mosquitto.log', 'panel-access.log') | ForEach-Object { Join-Path $LogDir $_ } | Where-Object { Test-Path $_ }
  Write-Host 'Watching for new activity (Ctrl+C stops)...' -ForegroundColor Cyan
  # Get-Content -Wait follows one file at a time, so poll both
  $pos = @{}
  foreach ($f in $files) { $pos[$f] = (Get-Item $f).Length }
  for (;;) {
    foreach ($f in $files) {
      $len = (Get-Item $f).Length
      if ($len -lt $pos[$f]) { $pos[$f] = 0 }   # the daily rotation emptied it
      if ($len -gt $pos[$f]) {
        $s = [System.IO.File]::Open($f, 'Open', 'Read', [System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete)
        try {
          $s.Position = $pos[$f]
          $r = New-Object System.IO.StreamReader $s
          $text = $r.ReadToEnd()
          $pos[$f] = $s.Position
        } finally { $s.Close() }
        foreach ($line in ($text -split "`r?`n")) {
          if ($line -and $line -notmatch $noise -and (Matches-Ip $line)) { Write-Host $line }
        }
      }
    }
    Start-Sleep -Milliseconds 500
  }
}

# The live logs and the dated ones from the daily rotation, oldest first
$since = (Get-Date).Date.AddDays(-$Days)
$files = Get-ChildItem -Path $LogDir -File | Where-Object {
  ($_.Name -match '^(mosquitto|panel-access)(-.+)?\.log$') -and ($_.LastWriteTime -ge $since)
} | Sort-Object LastWriteTime

function Lines($file) {
  $s = [System.IO.File]::Open($file.FullName, 'Open', 'Read', [System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete)
  try { $text = (New-Object System.IO.StreamReader $s).ReadToEnd() } finally { $s.Close() }
  return $text -split "`r?`n"
}

function Line-Time([string]$line) {
  $t = [datetime]::MinValue
  if ($line.Length -ge 19 -and [datetime]::TryParseExact($line.Substring(0, 19), 'yyyy-MM-dd HH:mm:ss', $null, 'None', [ref]$t)) { return $t }
  if ($line.Length -ge 19 -and [datetime]::TryParseExact($line.Substring(0, 19), 'yyyy-MM-ddTHH:mm:ss', $null, 'None', [ref]$t)) { return $t }
  return $null
}

if ($Everything) {
  foreach ($f in $files) {
    foreach ($line in (Lines $f)) {
      if (-not $line -or $line -match $noise -or -not (Matches-Ip $line)) { continue }
      $t = Line-Time $line
      if ($t -and $t -lt $since) { continue }
      "$($f.BaseName.Split('-')[0].PadRight(9)) $line"
    }
  }
  exit 0
}

# Sign-ins: "New client connected from 203.0.113.7:51234 as hl-abc123 (p2, c1, k30, u'hl-abc123')."
$re = '^(?<time>\S+ \S+): New client connected from (?<ip>.+):(?<port>\d+) as (?<client>\S+) \((?<flags>[^)]*)\)'
foreach ($f in $files) {
  if (-not $f.Name.StartsWith('mosquitto')) { continue }
  foreach ($line in (Lines $f)) {
    if ($line -notmatch $re) { continue }
    $t = Line-Time $line
    if ($t -and $t -lt $since) { continue }
    $address = $Matches.ip
    $client = $Matches.client
    $flags = $Matches.flags
    if ($Ip -and $address -ne $Ip) { continue }
    $login = if ($flags -match "u'([^']*)'") { $Matches[1] } else { '' }
    [pscustomobject]@{
      Time   = $t
      IP     = $address
      Device = $client
      Login  = $login
    }
  }
}
