<#
  Opens the Heart Link admin panel that runs in the background (installed with
  admin-panel.ps1 -Install). The "Heart Link Admin" shortcut runs this; it
  doesn't need "Run as administrator".
#>
param([int]$Port = 8899)

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tokenFile = Join-Path $here 'token.txt'

function Say($text) {
  # A message box: the shortcut runs this without a window
  (New-Object -ComObject WScript.Shell).Popup($text, 0, 'Heart Link Admin', 48) | Out-Null
}

$running = $false
try { $running = (New-Object System.Net.WebClient).DownloadString("http://localhost:$Port/ping") -eq 'heartlink' } catch { }
$token = ''
try { $token = (Get-Content $tokenFile -Raw -ErrorAction Stop).Trim() } catch { }

if (-not $running) {
  Say ("The Heart Link admin panel isn't running.`n`n" +
    "It starts with Windows. To start it now, open PowerShell as Administrator and run:`n`n" +
    "    Start-ScheduledTask 'Heart Link admin panel'`n`n" +
    "If that doesn't help, its log may say why: C:\ProgramData\HeartLink\panel\panel.log")
  exit 1
}
if (-not $token) {
  Say ("The admin panel is running, but this shortcut can't read its link.`n`n" +
    "In the heart_link_server folder, run as Administrator:`n`n" +
    "    powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1 -Install")
  exit 1
}
Start-Process "http://localhost:$Port/?t=$token"
