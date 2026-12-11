<#
  Heart Link log rotation: files the activity logs away under the date they
  start (mosquitto-2026-12-01.log, panel-access-2026-12-01.log), and deletes
  dated files older than -Days.

  setup-server.ps1 copies this to C:\ProgramData\HeartLink and runs it as the
  scheduled task "Heart Link log rotation", each time Windows starts.

  Why only then: on Windows, Mosquitto keeps its log file locked while it runs,
  so the log can only be moved with Mosquitto stopped. Stopping it also empties
  what it keeps in memory: pending invite codes and firmware update offers, and
  devices' statuses. Just after Windows starts, that memory is empty anyway, so
  nothing is lost. Run it by hand (as Administrator) only if you accept that:
  you'd then need to send pending invites and updates again.
#>
param(
  [string]$LogDir = (Join-Path $env:ProgramData 'HeartLink\logs'),
  [int]$Days = 30   # 0 keeps every dated file
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path $LogDir)) { exit 0 }
$result = Join-Path $LogDir 'rotate-last.txt'
$notes = @()

# Name a dated file after the day its log starts (its first line's date)
function FileAway([string]$name) {
  $live = Join-Path $LogDir "$name.log"
  if (-not (Test-Path $live) -or (Get-Item $live).Length -eq 0) { return }
  $day = (Get-Item $live).CreationTime.ToString('yyyy-MM-dd')
  $first = Get-Content -Path $live -TotalCount 1
  $t = [datetime]::MinValue
  if ($first -and $first.Length -ge 10 -and [datetime]::TryParseExact($first.Substring(0, 10), 'yyyy-MM-dd', $null, 'None', [ref]$t)) {
    $day = $first.Substring(0, 10)
  }
  $archive = Join-Path $LogDir "$name-$day.log"
  if (Test-Path $archive) {
    Get-Content -Path $live -Raw | Add-Content -Path $archive -NoNewline
    Remove-Item $live -Force
  } else {
    Move-Item $live $archive
  }
  # An empty file in its place, so it keeps the folder's permissions (administrators only)
  New-Item -ItemType File -Path $live | Out-Null
  $script:notes += "$name -> $(Split-Path $archive -Leaf)"
}

try {
  $service = Get-Service -Name mosquitto -ErrorAction SilentlyContinue
  # At start-up, let the service finish starting first (it opens the log as it starts)
  for ($i = 0; $i -lt 60 -and $service -and $service.StartType -eq 'Automatic' -and $service.Status -ne 'Running'; $i++) {
    Start-Sleep -Seconds 2
    $service.Refresh()
  }
  $wasRunning = $service -and $service.Status -eq 'Running'
  if ($wasRunning) { Stop-Service -Name mosquitto }
  try {
    FileAway 'mosquitto'
  } finally {
    if ($wasRunning) { Start-Service -Name mosquitto }
  }
} catch {
  $notes += "mosquitto FAILED $($_.Exception.Message)"
}

try { FileAway 'panel-access' } catch { $notes += "panel-access FAILED $($_.Exception.Message)" }

if ($Days -gt 0) {
  $cutoff = (Get-Date).Date.AddDays(-$Days)
  Get-ChildItem -Path $LogDir -File | Where-Object {
    $_.Name -match '^(mosquitto|panel-access)-(\d{4}-\d{2}-\d{2})\.log$' -and
    [datetime]::ParseExact($Matches[2], 'yyyy-MM-dd', $null) -lt $cutoff
  } | Remove-Item -Force -ErrorAction SilentlyContinue
}

$line = (Get-Date -Format 's') + ' ' + $(if ($notes) { $notes -join ', ' } else { 'nothing to file away' })
[System.IO.File]::WriteAllText($result, $line + "`r`n")
