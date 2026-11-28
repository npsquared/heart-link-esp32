<#
  Keeps yourname.duckdns.org pointing at your home's internet address.

  Run it once in PowerShell "as Administrator", from this folder:
      powershell -ExecutionPolicy Bypass -File .\duckdns-updater.ps1 -Domain yourname -Token your-duckdns-token

  It adds a Windows scheduled task, "Heart Link DuckDNS update", that tells
  DuckDNS your current address every 5 minutes (your internet provider can
  change it at any time). The token is kept in C:\ProgramData\HeartLink,
  which only administrators can read.

  Skip this if your router can update DuckDNS itself (look for "Dynamic DNS"
  or "DDNS" in its settings).
#>
param(
  [Parameter(Mandatory = $true)][string]$Domain,   # the part before .duckdns.org
  [Parameter(Mandatory = $true)][string]$Token     # from your duckdns.org page
)

$ErrorActionPreference = 'Stop'
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Write-Host 'Please run PowerShell as Administrator.' -ForegroundColor Red; exit 1 }

$Domain = $Domain -replace '\.duckdns\.org$', ''
$dir = Join-Path $env:ProgramData 'HeartLink'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
& icacls $dir /inheritance:r /grant:r 'Administrators:(OI)(CI)F' 'SYSTEM:(OI)(CI)F' | Out-Null

$updater = Join-Path $dir 'duckdns-update.ps1'
$lastResult = Join-Path $dir 'duckdns-last.txt'
Set-Content -Path $updater -Encoding Ascii -Value @(
  '# Tells DuckDNS this home''s current internet address. Run every 5 minutes by Task Scheduler.',
  '[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12',
  '# DownloadString always gives text (Invoke-WebRequest can hand back raw bytes here)',
  "`$reply = (New-Object System.Net.WebClient).DownloadString('https://www.duckdns.org/update?domains=$Domain&token=$Token&ip=').Trim()",
  "Set-Content -Path '$lastResult' -Value ((Get-Date -Format s) + ' ' + `$reply)"
)

$taskName = 'Heart Link DuckDNS update'
& schtasks /Create /TN $taskName /SC MINUTE /MO 5 /RU SYSTEM /RL HIGHEST /F `
  /TR "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $updater" | Out-Null
if ($LASTEXITCODE -ne 0) { Write-Host 'Could not create the scheduled task.' -ForegroundColor Red; exit 1 }

# Run it once now and show what DuckDNS said
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $updater
$result = Get-Content $lastResult -Raw
if ($result -match ' OK') {
  Write-Host "DuckDNS says OK: $Domain.duckdns.org now points at this home." -ForegroundColor Green
  Write-Host "The scheduled task '$taskName' keeps it up to date every 5 minutes."
} else {
  Write-Host "DuckDNS replied: $result" -ForegroundColor Red
  Write-Host 'KO means the domain or token is wrong: check them on duckdns.org and run this again.'
  exit 1
}
