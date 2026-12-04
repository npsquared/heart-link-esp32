<#
  Opens the Heart Link admin panel in your browser.

  Run it in PowerShell "as Administrator", from this folder:
      powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1

  It serves the panel (the admin folder) at http://localhost:8899 on this PC
  only, and opens it in your default browser. Keep this window open while you
  use the panel; press Ctrl+C here to stop it.

  The panel talks to Mosquitto on this PC through a local-only websocket port
  (8884), signed in as Mosquitto's "admin" account. The admin password is
  handed to the page through a one-time link, so other programs on this PC
  can't fetch it from the panel.

  Set up the server with setup-server.ps1 first.
#>
param([int]$Port = 8899)

$ErrorActionPreference = 'Stop'
$DataDir = Join-Path $env:ProgramData 'HeartLink'
$WebRoot = Join-Path $PSScriptRoot 'admin'

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Write-Host 'Please run PowerShell as Administrator.' -ForegroundColor Red; exit 1 }

$serverFile = Join-Path $DataDir 'server.json'
$passwordFile = Join-Path $DataDir 'dynsec-admin-password.txt'
$caFile = Join-Path $DataDir 'ca.crt'
foreach ($f in @($serverFile, $passwordFile, $caFile)) {
  if (-not (Test-Path $f)) {
    Write-Host "Missing $f. Run setup-server.ps1 first." -ForegroundColor Red
    exit 1
  }
}

$server = Get-Content $serverFile -Raw | ConvertFrom-Json
$config = [ordered]@{
  host          = $server.host
  port          = [int]$server.port
  wsPort        = [int]$server.wsPort
  adminUser     = 'admin'
  adminPassword = (Get-Content $passwordFile -Raw).Trim()
  ca            = (Get-Content $caFile -Raw).Trim() + "`n"
  enrollUser    = $server.enrollUser
  enrollPassword = $server.enrollPassword
} | ConvertTo-Json -Compress
$configBytes = [System.Text.Encoding]::UTF8.GetBytes($config)

# A random token in the link: only the page opened from this window gets the config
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
$rootFull = [System.IO.Path]::GetFullPath($WebRoot)

$listener = New-Object System.Net.HttpListener
$listener.Prefixes.Add("http://localhost:$Port/")
try {
  $listener.Start()
} catch {
  Write-Host "Could not start on port $Port ($($_.Exception.Message)). Is the panel already open in another window?" -ForegroundColor Red
  exit 1
}

$url = "http://localhost:$Port/?t=$token"
Write-Host "Heart Link admin panel: $url" -ForegroundColor Green
Write-Host 'Use Microsoft Edge or Google Chrome (needed to set up devices over USB).'
Write-Host 'Keep this window open while you use the panel. Press Ctrl+C to stop.'
Start-Process $url

function Send($ctx, [int]$status, [byte[]]$body, [string]$type) {
  $res = $ctx.Response
  $res.StatusCode = $status
  $res.ContentType = $type
  $res.Headers.Add('Cache-Control', 'no-store')
  $res.Headers.Add('X-Content-Type-Options', 'nosniff')
  $res.ContentLength64 = $body.Length
  $res.OutputStream.Write($body, 0, $body.Length)
  $res.OutputStream.Close()
}

try {
  while ($listener.IsListening) {
    $task = $listener.GetContextAsync()
    while (-not $task.AsyncWaitHandle.WaitOne(250)) { }   # short waits keep Ctrl+C working
    $ctx = $task.GetAwaiter().GetResult()
    try {
      $path = [System.Uri]::UnescapeDataString($ctx.Request.Url.AbsolutePath)
      if ($path -eq '/config.json') {
        if ($ctx.Request.QueryString['t'] -eq $token) {
          Send $ctx 200 $configBytes 'application/json'
        } else {
          Send $ctx 403 ([System.Text.Encoding]::UTF8.GetBytes('forbidden')) 'text/plain'
        }
        continue
      }
      if ($path -eq '/') { $path = '/index.html' }
      $file = [System.IO.Path]::GetFullPath((Join-Path $rootFull $path.TrimStart('/')))
      $ext = [System.IO.Path]::GetExtension($file).ToLowerInvariant()
      if (-not $file.StartsWith($rootFull, [StringComparison]::OrdinalIgnoreCase) -or -not (Test-Path $file -PathType Leaf) -or -not $types.ContainsKey($ext)) {
        Send $ctx 404 ([System.Text.Encoding]::UTF8.GetBytes('not found')) 'text/plain'
        continue
      }
      Send $ctx 200 ([System.IO.File]::ReadAllBytes($file)) $types[$ext]
    } catch {
      try { $ctx.Response.Abort() } catch { }
    }
  }
} finally {
  $listener.Stop()
  $listener.Close()
  Write-Host 'Admin panel stopped.'
}
