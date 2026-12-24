<#
  Heart Link server set-up for Windows (Mosquitto MQTT broker), version 2: groups.

  Run it in PowerShell "as Administrator", from this folder:
      powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org

  What it does (safe to run again, see below):
    1. Makes a private certificate authority and a server certificate
       (in C:\ProgramData\HeartLink, readable only by administrators).
    2. Makes the password for Mosquitto's "admin" account, which the admin panel uses.
    3. Writes Mosquitto's config (the original is kept as mosquitto.conf.original):
       - groups, devices and their passwords are kept by Mosquitto's dynamic-security
         plugin, in C:\ProgramData\HeartLink\dynamic-security.json; you manage them in
         the admin panel (admin-panel.ps1)
       - devices connect on port 8883, encrypted, no anonymous access
       - the admin panel connects on port 8884, from this PC only
       - every sign-in (with the IP address it came from), refused login, subscription
         and message is logged in C:\ProgramData\HeartLink\logs (see -LogDetail)
    4. Opens TCP port 8883 in Windows Firewall, and restarts the Mosquitto service,
       and adds the scheduled task "Heart Link log rotation": each time Windows starts,
       it files the logs away in dated files, and deletes ones older than -LogDays.
    5. Saves the server's address for the admin panel (server.json), and for the
       sketches (heartlink_server.h in each sketch folder, which git ignores), so a
       device can join with an invite code instead of being plugged into this PC.
    6. With -UPnP: asks your router to forward port 8883 to this PC, and adds a
       scheduled task that asks again every 30 minutes.
       Without -UPnP, forward the port in your router's settings yourself.

  Running it again keeps the certificate authority, the admin password and all
  groups and devices. -NewCertificateAuthority makes a new certificate authority:
  then set up every device again in the admin panel.

  Needs: Mosquitto 2.x for Windows (https://mosquitto.org/download/) and
  Git for Windows, which includes the openssl tool.
#>
param(
  [Parameter(Mandatory = $true)][string]$HostName,   # your dynamic DNS name, e.g. yourname.duckdns.org
  [int]$Port = 8883,
  [int]$WsPort = 8884,    # the admin panel's local-only websocket port
  [switch]$NewCertificateAuthority,
  [switch]$UPnP,  # ask the router to forward the port, instead of setting it up by hand
  [ValidateSet('Full', 'Connections')][string]$LogDetail = 'Full',
                  # Full: also every message (topic and size) and subscription, and the
                  # devices' keep-alive pings: about 1 MB a day per device.
                  # Connections: sign-ins with IP address, sign-outs, refused logins,
                  # subscriptions and errors: a much smaller log
  [int]$LogDays = 30   # how long to keep the dated log files; 0 keeps them for ever
)

$ErrorActionPreference = 'Stop'
$DataDir = Join-Path $env:ProgramData 'HeartLink'
$LogDir = Join-Path $DataDir 'logs'
$MosquittoDir = Join-Path $env:ProgramFiles 'mosquitto'

function Step($text) { Write-Host "`n== $text" -ForegroundColor Cyan }
function Fail($text) { Write-Host "`n$text" -ForegroundColor Red; exit 1 }

# ---- Checks -------------------------------------------------------------------
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Fail 'Please run PowerShell as Administrator (right-click > Run as administrator).' }

$mosquittoExe = Join-Path $MosquittoDir 'mosquitto.exe'
$dynsecDll = Join-Path $MosquittoDir 'mosquitto_dynamic_security.dll'
if (-not (Test-Path $mosquittoExe)) {
  Fail "Mosquitto isn't installed in $MosquittoDir. Install it from https://mosquitto.org/download/ (Windows 64-bit), then run this again."
}
if (-not (Test-Path $dynsecDll)) {
  Fail "$dynsecDll is missing. Install a current Mosquitto 2.x from https://mosquitto.org/download/, then run this again."
}

$openssl = (Get-Command openssl -ErrorAction SilentlyContinue).Source
if (-not $openssl) {
  foreach ($candidate in @("$env:ProgramFiles\Git\mingw64\bin\openssl.exe", "$env:ProgramFiles\Git\usr\bin\openssl.exe")) {
    if (Test-Path $candidate) { $openssl = $candidate; break }
  }
}
if (-not $openssl) { Fail 'Could not find openssl. Install Git for Windows (https://git-scm.com), which includes it.' }

function OpenSsl {
  & $openssl @args
  if ($LASTEXITCODE -ne 0) { Fail "openssl failed: $($args -join ' ')" }
}

# ---- 1. Certificates ----------------------------------------------------------
Step 'Certificates'
New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
# Only administrators and Windows itself (which runs the Mosquitto service) may read this folder
& icacls $DataDir /inheritance:r /grant:r 'Administrators:(OI)(CI)F' 'SYSTEM:(OI)(CI)F' | Out-Null

$caKey = Join-Path $DataDir 'ca.key'
$caCrt = Join-Path $DataDir 'ca.crt'
$serverKey = Join-Path $DataDir 'server.key'
$serverCsr = Join-Path $DataDir 'server.csr'
$serverCrt = Join-Path $DataDir 'server.crt'
$extFile = Join-Path $DataDir 'server.ext'

if ($NewCertificateAuthority -or -not (Test-Path $caKey) -or -not (Test-Path $caCrt)) {
  Write-Host 'Making a new certificate authority (valid 20 years)'
  OpenSsl req -x509 -new -nodes -newkey rsa:2048 -sha256 -days 7300 -keyout $caKey -out $caCrt `
    -subj '/CN=Heart Link CA' -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign'
  Write-Host 'Devices set up before now no longer trust this server: set each one up again in the admin panel.' -ForegroundColor Yellow
} else {
  Write-Host 'Keeping the existing certificate authority'
}

Write-Host "Making the server certificate for $HostName (valid 10 years)"
$san = if ($HostName -match '^\d{1,3}(\.\d{1,3}){3}$') { "IP:$HostName" } else { "DNS:$HostName" }
Set-Content -Path $extFile -Encoding Ascii -Value @(
  'basicConstraints=CA:FALSE',
  'keyUsage=critical,digitalSignature,keyEncipherment',
  'extendedKeyUsage=serverAuth',
  "subjectAltName=$san"
)
OpenSsl req -new -nodes -newkey rsa:2048 -sha256 -keyout $serverKey -out $serverCsr -subj "/CN=$HostName"
OpenSsl x509 -req -in $serverCsr -CA $caCrt -CAkey $caKey -CAcreateserial -sha256 -days 3650 -out $serverCrt -extfile $extFile
Remove-Item $serverCsr, $extFile -ErrorAction SilentlyContinue

# ---- 2. Admin account ---------------------------------------------------------
Step 'Admin account'
# Mosquitto's dynamic-security plugin creates its database (dynamic-security.json)
# on first start, with an "admin" account using the password in this file.
$adminPasswordFile = Join-Path $DataDir 'dynsec-admin-password.txt'
$dynsecFile = Join-Path $DataDir 'dynamic-security.json'
$logFile = Join-Path $LogDir 'mosquitto.log'
if (Test-Path $adminPasswordFile) {
  Write-Host 'Keeping the existing admin password'
} else {
  $alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789'
  $bytes = New-Object byte[] 24
  [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
  $adminPassword = -join ($bytes | ForEach-Object { $alphabet[$_ % $alphabet.Length] })
  [System.IO.File]::WriteAllText($adminPasswordFile, $adminPassword, (New-Object System.Text.UTF8Encoding $false))
  if (Test-Path $dynsecFile) {
    Write-Host "Note: $dynsecFile already exists, so it keeps its own admin password." -ForegroundColor Yellow
  } else {
    Write-Host 'Made a new random admin password'
  }
}
if (Test-Path $dynsecFile) { Write-Host 'Keeping the existing groups and devices' }

# The login devices use to collect their settings with an invite code. It can only
# read the one topic named after the code; the admin panel creates the account.
$enrollPasswordFile = Join-Path $DataDir 'enroll-password.txt'
if (Test-Path $enrollPasswordFile) {
  $enrollPassword = (Get-Content $enrollPasswordFile -Raw).Trim()
} else {
  $alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789'
  $bytes = New-Object byte[] 24
  [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
  $enrollPassword = -join ($bytes | ForEach-Object { $alphabet[$_ % $alphabet.Length] })
  [System.IO.File]::WriteAllText($enrollPasswordFile, $enrollPassword, (New-Object System.Text.UTF8Encoding $false))
}

# Version 1 used one shared board password and an access file; not used any more
foreach ($old in @('passwords.txt', 'acl.txt', 'board-password.txt')) {
  Remove-Item (Join-Path $DataDir $old) -ErrorAction SilentlyContinue
}

# ---- 3. Mosquitto config ------------------------------------------------------
Step 'Mosquitto config'
$conf = Join-Path $MosquittoDir 'mosquitto.conf'
$confOriginal = Join-Path $MosquittoDir 'mosquitto.conf.original'
if ((Test-Path $conf) -and -not (Test-Path $confOriginal)) { Copy-Item $conf $confOriginal }
$confLines = @(
  '# Heart Link v2 (written by heart_link_server\setup-server.ps1)',
  "# The original config is in mosquitto.conf.original",
  'allow_anonymous false',
  '',
  '# Groups, devices and passwords: managed in the admin panel (admin-panel.ps1)',
  "plugin $dynsecDll",
  "plugin_opt_config_file $dynsecFile",
  "plugin_opt_password_init_file $adminPasswordFile",
  '',
  '# Devices: encrypted, from anywhere',
  "listener $Port",
  "cafile $caCrt",
  "certfile $serverCrt",
  "keyfile $serverKey",
  'tls_version tlsv1.2',
  '',
  '# The mailbox: a device that keeps a session (the Stickies) gets the messages sent while it was',
  '# away when it next connects. Kept on disk, so they survive a restart of the PC.',
  'persistence true',
  "persistence_location $DataDir\",
  'autosave_interval 300',
  'persistent_client_expiration 30d',
  'max_queued_messages 200',
  '',
  '# The admin panel: from this PC only',
  "listener $WsPort 127.0.0.1",
  'protocol websockets',
  '',
  "# Activity log ($LogDetail): every connection with its IP address, and what clients do.",
  '# Filed away in dated files by the "Heart Link log rotation" task when Windows starts.',
  "log_dest file $logFile",
  'connection_messages true',
  'log_timestamp true',
  'log_timestamp_format %Y-%m-%d %H:%M:%S',
  'log_type error',
  'log_type warning',
  'log_type notice',
  'log_type information'
)
if ($LogDetail -eq 'Full') {
  # debug is what logs each message (topic and size, not its contents)
  $confLines += @('log_type subscribe', 'log_type unsubscribe', 'log_type debug')
}
Set-Content -Path $conf -Encoding Ascii -Value $confLines
Write-Host "Wrote $conf"

# ---- 4. Firewall and service --------------------------------------------------
Step 'Firewall and service'
$ruleName = "Heart Link MQTT (TCP $Port)"
if (-not (Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue)) {
  New-NetFirewallRule -DisplayName $ruleName -Direction Inbound -Protocol TCP -LocalPort $Port -Action Allow -Profile Any | Out-Null
  Write-Host "Opened TCP port $Port in Windows Firewall"
} else {
  Write-Host "Firewall rule '$ruleName' already there"
}

$service = Get-Service -Name mosquitto -ErrorAction SilentlyContinue
if (-not $service) {
  & $mosquittoExe install
  $service = Get-Service -Name mosquitto
}
Set-Service -Name mosquitto -StartupType Automatic

# The service finds mosquitto.conf through the MOSQUITTO_DIR setting. The installer
# sets it for all of Windows, but services only see new settings like that after
# the PC restarts, so give the service its own copy, which works straight away.
New-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\mosquitto' -Name Environment `
  -PropertyType MultiString -Value "MOSQUITTO_DIR=$MosquittoDir" -Force | Out-Null

# Start a fresh log while the service is stopped. Mosquitto would create it
# readable only by SYSTEM; making it here means administrators can read it too.
# The previous log is filed away in a dated file, as at every Windows start.
# The logs folder inherits C:\ProgramData\HeartLink's permissions: administrators only.
Stop-Service -Name mosquitto -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$rotateScript = Join-Path $DataDir 'rotate-logs.ps1'
Copy-Item (Join-Path $PSScriptRoot 'rotate-logs.ps1') $rotateScript -Force
# Logs from before the logs folder existed
$legacy = Join-Path $LogDir ('mosquitto-' + (Get-Date -Format 'yyyy-MM-dd') + '-before-logs-folder.log')
foreach ($old in @((Join-Path $DataDir 'mosquitto.old.log'), (Join-Path $DataDir 'mosquitto.log'))) {
  if (Test-Path $old) {
    & takeown /f $old /a | Out-Null
    & icacls $old /reset | Out-Null
    Get-Content -Path $old -Raw -ErrorAction SilentlyContinue | Add-Content -Path $legacy -NoNewline
    Remove-Item -Path $old -Force
  }
}
if (Test-Path $logFile) {
  & takeown /f $logFile /a | Out-Null
  & icacls $logFile /reset | Out-Null
  & $rotateScript -LogDir $LogDir -Days $LogDays   # Mosquitto is stopped, so it stays stopped
}
if (-not (Test-Path $logFile)) { New-Item -ItemType File -Path $logFile | Out-Null }

Start-Service -Name mosquitto
# Give it a few seconds: a service that can't load its config starts, then stops again
Start-Sleep -Seconds 4
if ((Get-Service -Name mosquitto).Status -ne 'Running') {
  Fail ("The Mosquitto service didn't stay running. Its log says why:  Get-Content '$logFile' -Tail 20")
}
foreach ($p in @($Port, $WsPort)) {
  if (-not (Test-NetConnection -ComputerName 127.0.0.1 -Port $p -InformationLevel Quiet -WarningAction SilentlyContinue)) {
    Fail "Mosquitto is running but not listening on port $p. Its log says why:  Get-Content '$logFile' -Tail 20"
  }
}
Write-Host "Mosquitto is running: devices on port $Port, admin panel on port $WsPort (this PC only)"

# When Windows starts: file the logs away in dated files, and delete old ones.
# Mosquitto locks its log while it runs, and stopping it at any other time would
# lose pending invites and update offers (see rotate-logs.ps1). It runs from the
# copy in C:\ProgramData\HeartLink, which only administrators can change.
$rotateTask = 'Heart Link log rotation'
try {
  $action = New-ScheduledTaskAction -Execute 'powershell.exe' `
    -Argument "-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$rotateScript`" -Days $LogDays"
  $trigger = New-ScheduledTaskTrigger -AtStartup
  $principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
  $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit (New-TimeSpan -Minutes 10)
  Register-ScheduledTask -TaskName $rotateTask -Action $action -Trigger $trigger -Principal $principal `
    -Settings $settings -Description 'Moves the Heart Link activity logs into dated files, and deletes old ones.' -Force | Out-Null
  $keep = if ($LogDays -gt 0) { "kept for $LogDays days" } else { 'kept for ever' }
  Write-Host "Activity log ($LogDetail): $logFile; filed away when Windows starts, $keep"
} catch {
  Write-Host "Could not create the scheduled task '$rotateTask' ($($_.Exception.Message)): the log won't be rotated." -ForegroundColor Yellow
}

# ---- 5. Settings for the admin panel and the sketches -------------------------
Step 'Settings for the admin panel and the sketches'
$utf8 = New-Object System.Text.UTF8Encoding $false
$serverFile = Join-Path $DataDir 'server.json'
$serverJson = [ordered]@{ host = $HostName; port = $Port; wsPort = $WsPort; enrollUser = 'heartlink-enroll'; enrollPassword = $enrollPassword }
[System.IO.File]::WriteAllText($serverFile, ($serverJson | ConvertTo-Json), $utf8)
Write-Host "Wrote $serverFile"

# The sketches include this, so devices can join with an invite code
$caText = ((Get-Content $caCrt -Raw).Trim() -replace "`r", '')
$header = @"
// Made by setup-server.ps1: your server's address and certificate, and the
// login for invite codes. Private: git ignores this file. Don't share it.
#pragma once
#define HL_SERVER_HOST "$HostName"
#define HL_SERVER_PORT $Port
#define HL_ENROLL_USER "heartlink-enroll"
#define HL_ENROLL_PASS "$enrollPassword"
const char HL_SERVER_CA[] = R"HLCA($caText
)HLCA";
"@
$header = ($header -replace "`r", '') + "`n"
foreach ($sketch in @('heart_link_amoled')) {
  $dir = Join-Path (Split-Path $PSScriptRoot -Parent) $sketch
  if (Test-Path $dir) {
    [System.IO.File]::WriteAllText((Join-Path $dir 'heartlink_server.h'), $header, $utf8)
    Write-Host "Wrote $sketch\heartlink_server.h"
  }
}

# ---- 6. Router port forward by UPnP (optional) ------------------------------
$forwarded = $false
if ($UPnP) {
  Step 'Router port forward (UPnP)'
  $worker = Join-Path $DataDir 'upnp-forward.ps1'
  $upnpResult = Join-Path $DataDir 'upnp-last.txt'
  Copy-Item (Join-Path $PSScriptRoot 'upnp-forward.ps1') $worker -Force   # the task mustn't depend on this folder
  Remove-Item $upnpResult -ErrorAction SilentlyContinue
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $worker -Port $Port
  $result = if (Test-Path $upnpResult) { (Get-Content $upnpResult -Raw).Trim() } else { 'no result' }
  if ($result -match ' OK ') {
    Write-Host $result -ForegroundColor Green
    $forwarded = $true

    # Keep it in place: routers can forget UPnP forwards when they restart
    $taskName = 'Heart Link UPnP forward'
    & schtasks /Create /TN $taskName /SC MINUTE /MO 30 /RU SYSTEM /RL HIGHEST /F `
      /TR "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $worker -Port $Port" | Out-Null
    if ($LASTEXITCODE -ne 0) {
      Write-Host "Could not create the scheduled task '$taskName'." -ForegroundColor Yellow
    } else {
      # Check it also works when Windows runs it in the background
      Remove-Item $upnpResult -ErrorAction SilentlyContinue
      & schtasks /Run /TN $taskName | Out-Null
      for ($i = 0; $i -lt 30 -and -not (Test-Path $upnpResult); $i++) { Start-Sleep -Seconds 2 }
      $background = if (Test-Path $upnpResult) { (Get-Content $upnpResult -Raw).Trim() } else { 'no result after 60 s' }
      if ($background -match ' OK ') {
        Write-Host "The scheduled task '$taskName' checks the forward every 30 minutes."
      } else {
        Write-Host "The forward is in place, but the background check didn't work: $background" -ForegroundColor Yellow
        Write-Host 'If the router forgets the forward (for example after it restarts), run this script again with -UPnP,'
        Write-Host 'or forward the port in the router''s settings (README step 3).'
      }
    }
  } else {
    Write-Host "UPnP didn't work: $result" -ForegroundColor Yellow
    Write-Host 'Forward the port in your router''s settings instead (README step 3).'
  }
}

Step 'Done'
Write-Host "Server: ${HostName}:$Port"
if (-not $forwarded) {
  Write-Host "Make sure TCP port $Port is forwarded on your router to this PC (or run this again with -UPnP)."
}
Write-Host 'Upload the sketch again, so it includes the new heartlink_server.h (needed for invite codes).'
Write-Host 'Next: install the admin panel (once; it then runs in the background, with a desktop shortcut):'
Write-Host '    powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1 -Install'
Write-Host 'Devices still on version 1 firmware can no longer connect: upload the new sketch and set the devices up in the panel.'

Write-Host 'To see who signed in, and from where:  .\activity-log.ps1'
Write-Host 'See heart_link_server\README.md for the details.'
