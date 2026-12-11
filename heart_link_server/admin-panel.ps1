<#
  The Heart Link admin panel: a web page on this PC, at http://localhost:8899.

  Run it in PowerShell "as Administrator", from this folder.

  Always on (recommended): install it once.
      powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1 -Install
    It runs in the background from then on, starting with Windows, and puts a
    "Heart Link Admin" shortcut on your desktop and in the Start menu that
    opens it. No window to keep open. After updating the repo (git pull), run
    -Install again to update the installed copy.
      -Uninstall removes it again.

  Or just for now:
      powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1
    It opens the panel; keep the window open while you use it, and press
    Ctrl+C to stop. If the panel is installed, this just opens it.

  The panel talks to Mosquitto on this PC through a local-only websocket port
  (8884), signed in as Mosquitto's "admin" account. The admin password is
  handed only to a page opened with a random token in its link, so other
  programs on this PC can't fetch it from the panel. The page is served to this
  PC only. Every request is logged, with the address it came from, in
  C:\ProgramData\HeartLink\logs\panel-access.log (the link's token is left out).

  Set up the server with setup-server.ps1 first.
#>
param(
  [int]$Port = 8899,
  [switch]$Install,
  [switch]$Uninstall,
  [switch]$Background   # used by the scheduled task: serve, no browser
)

$ErrorActionPreference = 'Stop'
$DataDir = Join-Path $env:ProgramData 'HeartLink'
$PanelDir = Join-Path $DataDir 'panel'          # the installed copy (administrators only)
$LaunchDir = Join-Path $PanelDir 'launch'       # the shortcut's files (you can read these)
$TokenFile = Join-Path $LaunchDir 'token.txt'
$TaskName = 'Heart Link admin panel'
$WebRoot = Join-Path $PSScriptRoot 'admin'
$Utf8 = New-Object System.Text.UTF8Encoding $false

function Fail($text) { Write-Host $text -ForegroundColor Red; exit 1 }

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Fail 'Please run PowerShell as Administrator.' }

function PanelAnswers {
  try { return (New-Object System.Net.WebClient).DownloadString("http://localhost:$Port/ping") -eq 'heartlink' }
  catch { return $false }
}

# ---- Install / uninstall --------------------------------------------------------
function RemoveShortcuts {
  foreach ($folder in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) {
    Remove-Item (Join-Path $folder 'Heart Link Admin.lnk') -ErrorAction SilentlyContinue
  }
}

function StopTask {
  if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    for ($i = 0; $i -lt 20 -and (PanelAnswers); $i++) { Start-Sleep -Milliseconds 500 }
  }
}

if ($Uninstall) {
  StopTask
  if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) {
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
  }
  RemoveShortcuts
  Remove-Item $PanelDir -Recurse -Force -ErrorAction SilentlyContinue
  Write-Host 'The admin panel is uninstalled. You can still run admin-panel.ps1 when you need it.' -ForegroundColor Green
  exit 0
}

if ($Install) {
  if ($PSScriptRoot -eq $PanelDir) { Fail 'Run -Install from the heart_link_server folder of the repo.' }
  if (-not (Test-Path (Join-Path $DataDir 'server.json'))) { Fail 'Run setup-server.ps1 first.' }

  Write-Host '== Copying the panel to' $PanelDir -ForegroundColor Cyan
  StopTask
  # It runs as SYSTEM, so it runs from a folder only administrators can change
  Remove-Item $PanelDir -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force -Path $PanelDir | Out-Null
  Copy-Item (Join-Path $PSScriptRoot 'admin-panel.ps1') $PanelDir
  Copy-Item $WebRoot (Join-Path $PanelDir 'admin') -Recurse

  # The shortcut's own files: readable by you (without "Run as administrator"),
  # changeable only by administrators
  New-Item -ItemType Directory -Force -Path $LaunchDir | Out-Null
  Copy-Item (Join-Path $PSScriptRoot 'open-admin-panel.ps1') $LaunchDir
  Copy-Item (Join-Path $WebRoot 'favicon.ico') (Join-Path $LaunchDir 'heartlink.ico')
  [System.IO.File]::WriteAllText($TokenFile, '', $Utf8)
  $me = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
  & icacls $LaunchDir /grant "*${me}:(OI)(CI)RX" /T | Out-Null
  if ($LASTEXITCODE -ne 0) { Fail "Could not give you read access to $LaunchDir." }

  Write-Host '== Scheduled task' -ForegroundColor Cyan
  $script = Join-Path $PanelDir 'admin-panel.ps1'
  $action = New-ScheduledTaskAction -Execute 'powershell.exe' `
    -Argument "-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$script`" -Background -Port $Port"
  $trigger = New-ScheduledTaskTrigger -AtStartup
  $principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
  # No time limit (the default stops a task after 3 days), and start again if it stops
  $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 999 `
    -RestartInterval (New-TimeSpan -Minutes 1) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -StartWhenAvailable -MultipleInstances IgnoreNew
  Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal `
    -Settings $settings -Description 'Serves the Heart Link admin panel at http://localhost (this PC only).' -Force | Out-Null
  Start-ScheduledTask -TaskName $TaskName
  for ($i = 0; $i -lt 30 -and -not (PanelAnswers); $i++) { Start-Sleep -Milliseconds 500 }
  if (-not (PanelAnswers)) {
    Fail "The panel didn't start. Its log may say why: Get-Content '$PanelDir\panel.log' -Tail 20"
  }
  Write-Host "Running in the background at http://localhost:$Port, starting with Windows."

  Write-Host '== Shortcuts' -ForegroundColor Cyan
  RemoveShortcuts
  $shell = New-Object -ComObject WScript.Shell
  $opener = Join-Path $LaunchDir 'open-admin-panel.ps1'
  foreach ($folder in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) {
    $lnk = $shell.CreateShortcut((Join-Path $folder 'Heart Link Admin.lnk'))
    $lnk.TargetPath = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $lnk.Arguments = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$opener`" -Port $Port"
    $lnk.IconLocation = Join-Path $LaunchDir 'heartlink.ico'
    $lnk.WindowStyle = 7   # minimised
    $lnk.Description = 'Open the Heart Link admin panel'
    $lnk.Save()
  }
  Write-Host 'Added "Heart Link Admin" to your desktop and Start menu.'
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $opener -Port $Port
  Write-Host 'Done. After updating the repo (git pull), run this with -Install again.' -ForegroundColor Green
  exit 0
}

# ---- Already running in the background? Just open it ---------------------------
if (-not $Background -and (PanelAnswers)) {
  $token = if (Test-Path $TokenFile) { (Get-Content $TokenFile -Raw).Trim() } else { '' }
  if (-not $token) { Fail "Something else is using port $Port." }
  Write-Host 'The panel is running in the background; opening it.' -ForegroundColor Green
  Start-Process "http://localhost:$Port/?t=$token"
  exit 0
}

# ---- Serve ----------------------------------------------------------------------
$LogFile = Join-Path $PanelDir 'panel.log'
function Log($text) {
  if ($Background) {
    try {
      if ((Test-Path $LogFile) -and (Get-Item $LogFile).Length -gt 1MB) { Move-Item $LogFile "$LogFile.old" -Force }
      Add-Content -Path $LogFile -Value ((Get-Date -Format 's') + ' ' + $text)
    } catch { }
  } else {
    Write-Host $text
  }
}

$serverFile = Join-Path $DataDir 'server.json'
$passwordFile = Join-Path $DataDir 'dynsec-admin-password.txt'
$caFile = Join-Path $DataDir 'ca.crt'

$viewerPasswordFile = Join-Path $DataDir 'viewer-password.txt'

# The password of the view-only login a Box Home screen uses ("Box display" in
# the panel). Made the first time it's needed; the panel creates the login.
function ViewerPassword {
  if (Test-Path $viewerPasswordFile) {
    $existing = (Get-Content $viewerPasswordFile -Raw).Trim()
    if ($existing) { return $existing }
  }
  $alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789'
  $bytes = New-Object byte[] 24
  [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
  $password = -join ($bytes | ForEach-Object { $alphabet[$_ % $alphabet.Length] })
  [System.IO.File]::WriteAllText($viewerPasswordFile, $password, $Utf8)
  return $password
}

# Read for every request, so running setup-server.ps1 again needs no restart here
function ConfigBytes {
  $server = Get-Content $serverFile -Raw | ConvertFrom-Json
  $config = [ordered]@{
    host           = $server.host
    port           = [int]$server.port
    wsPort         = [int]$server.wsPort
    adminUser      = 'admin'
    adminPassword  = (Get-Content $passwordFile -Raw).Trim()
    ca             = (Get-Content $caFile -Raw).Trim() + "`n"
    enrollUser     = $server.enrollUser
    enrollPassword = $server.enrollPassword
    viewerUser     = 'heartlink-viewer'
    viewerPassword = (ViewerPassword)
  } | ConvertTo-Json -Compress
  return [System.Text.Encoding]::UTF8.GetBytes($config)
}

if (-not $Background) {
  foreach ($f in @($serverFile, $passwordFile, $caFile)) {
    if (-not (Test-Path $f)) { Fail "Missing $f. Run setup-server.ps1 first." }
  }
}

# A random token in the link: only a page opened with it gets the config
$tokenBytes = New-Object byte[] 16
[System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($tokenBytes)
$token = -join ($tokenBytes | ForEach-Object { $_.ToString('x2') })

$types = @{
  '.html' = 'text/html; charset=utf-8'
  '.js'   = 'application/javascript; charset=utf-8'
  '.css'  = 'text/css; charset=utf-8'
  '.svg'  = 'image/svg+xml'
  '.png'  = 'image/png'
  '.ico'  = 'image/x-icon'
  '.md'   = 'text/plain; charset=utf-8'
}
$rootFull = [System.IO.Path]::GetFullPath($WebRoot).TrimEnd('\') + '\'

$listener = New-Object System.Net.HttpListener
$listener.Prefixes.Add("http://localhost:$Port/")
for (;;) {
  try {
    $listener.Start()
    break
  } catch {
    if (-not $Background) {
      Fail "Could not start on port $Port ($($_.Exception.Message)). Is the panel already open in another window?"
    }
    # At start-up something may still hold the port: keep trying
    Log "Could not start on port ${Port}: $($_.Exception.Message). Trying again in 10 s."
    Start-Sleep -Seconds 10
    $listener = New-Object System.Net.HttpListener
    $listener.Prefixes.Add("http://localhost:$Port/")
  }
}

if ($Background) {
  try { [System.IO.File]::WriteAllText($TokenFile, $token, $Utf8) }   # keeps the file's permissions
  catch { Log "Could not write $TokenFile ($($_.Exception.Message)): run admin-panel.ps1 -Install again." }
  Log "Serving http://localhost:$Port"
} else {
  $url = "http://localhost:$Port/?t=$token"
  Write-Host "Heart Link admin panel: $url" -ForegroundColor Green
  Write-Host 'Use Microsoft Edge or Google Chrome (needed to set up devices over USB).'
  Write-Host 'Keep this window open while you use the panel. Press Ctrl+C to stop.'
  Write-Host 'To have it always on instead, run this with -Install.'
  Start-Process $url
}

# Access log: time, the address the request came from, what it asked for (without
# the query, which holds the token), the answer. Filed away by rotate-logs.ps1.
$AccessLog = Join-Path $DataDir 'logs\panel-access.log'
function Access($ctx, [int]$status) {
  try {
    $req = $ctx.Request
    $agent = if ($req.UserAgent) { $req.UserAgent -replace '[\r\n]', ' ' } else { '-' }
    $line = '{0}: {1} {2} {3} {4} "{5}"' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $req.RemoteEndPoint,
      $req.HttpMethod, $req.Url.AbsolutePath, $status, $agent
    $dir = Split-Path $AccessLog
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    Add-Content -Path $AccessLog -Value $line
  } catch { }
}

function Send($ctx, [int]$status, [byte[]]$body, [string]$type) {
  Access $ctx $status
  $res = $ctx.Response
  $res.StatusCode = $status
  $res.ContentType = $type
  $res.Headers.Add('Cache-Control', 'no-store')
  $res.Headers.Add('X-Content-Type-Options', 'nosniff')
  $res.ContentLength64 = $body.Length
  $res.OutputStream.Write($body, 0, $body.Length)
  $res.OutputStream.Close()
}
function Text([string]$s) { return [System.Text.Encoding]::UTF8.GetBytes($s) }

try {
  while ($listener.IsListening) {
    $task = $listener.GetContextAsync()
    while (-not $task.AsyncWaitHandle.WaitOne(250)) { }   # short waits keep Ctrl+C working
    $ctx = $task.GetAwaiter().GetResult()
    try {
      if (-not $ctx.Request.IsLocal) {   # this PC only
        Send $ctx 403 (Text 'forbidden') 'text/plain'
        continue
      }
      $path = [System.Uri]::UnescapeDataString($ctx.Request.Url.AbsolutePath)
      if ($path -eq '/ping') {
        Send $ctx 200 (Text 'heartlink') 'text/plain'
        continue
      }
      if ($path -eq '/config.json') {
        if ($ctx.Request.QueryString['t'] -eq $token) {
          Send $ctx 200 (ConfigBytes) 'application/json'
        } else {
          Send $ctx 403 (Text 'forbidden') 'text/plain'
        }
        continue
      }
      if ($path -eq '/') { $path = '/index.html' }
      $file = [System.IO.Path]::GetFullPath((Join-Path $rootFull $path.TrimStart('/')))
      $ext = [System.IO.Path]::GetExtension($file).ToLowerInvariant()
      if (-not $file.StartsWith($rootFull, [StringComparison]::OrdinalIgnoreCase) -or -not (Test-Path $file -PathType Leaf) -or -not $types.ContainsKey($ext)) {
        Send $ctx 404 (Text 'not found') 'text/plain'
        continue
      }
      Send $ctx 200 ([System.IO.File]::ReadAllBytes($file)) $types[$ext]
    } catch {
      Log "Request failed: $($_.Exception.Message)"
      Access $ctx 500
      try { $ctx.Response.Abort() } catch { }
    }
  }
} finally {
  $listener.Stop()
  $listener.Close()
  Log 'Admin panel stopped.'
}
