<#
  Heart Link server set-up for Windows (Mosquitto MQTT broker).

  Run it in PowerShell "as Administrator", from this folder:
      powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org

  What it does (safe to run again, see below):
    1. Makes a private certificate authority and a server certificate
       (in C:\ProgramData\HeartLink, readable only by administrators).
    2. Makes a long random password for the boards, and Mosquitto's password and
       access files: the boards may only use topics under heartlink/.
    3. Writes Mosquitto's config (the original is kept as mosquitto.conf.original):
       encrypted port 8883 only, no anonymous access.
    4. Opens TCP port 8883 in Windows Firewall, and restarts the Mosquitto service.
    5. Writes secrets.h for heart_link_stick and heart_link_amoled, asking you for
       your Wi-Fi networks. Existing secrets.h files are left alone unless you add -Force.
    6. With -UPnP: asks your router to forward port 8883 to this PC (as Plex does
       for its own port), and adds a scheduled task that asks again every 30 minutes.
       Without -UPnP, forward the port in your router's settings yourself.

  Running it again keeps the certificate authority and the password, so boards
  that are already set up keep working. -NewCertificateAuthority starts over
  (then upload both sketches again with their new secrets.h).

  Needs: Mosquitto for Windows (https://mosquitto.org/download/) and
  Git for Windows, which includes the openssl tool.
#>
param(
  [Parameter(Mandatory = $true)][string]$HostName,   # your dynamic DNS name, e.g. yourname.duckdns.org
  [int]$Port = 8883,
  [switch]$NewCertificateAuthority,
  [switch]$Force,
  [switch]$UPnP   # ask the router to forward the port, instead of setting it up by hand
)

$ErrorActionPreference = 'Stop'
$User = 'heartlink'
$DataDir = Join-Path $env:ProgramData 'HeartLink'
$MosquittoDir = Join-Path $env:ProgramFiles 'mosquitto'

function Step($text) { Write-Host "`n== $text" -ForegroundColor Cyan }
function Fail($text) { Write-Host "`n$text" -ForegroundColor Red; exit 1 }

# ---- Checks -------------------------------------------------------------------
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Fail 'Please run PowerShell as Administrator (right-click > Run as administrator).' }

$mosquittoExe = Join-Path $MosquittoDir 'mosquitto.exe'
$passwdExe = Join-Path $MosquittoDir 'mosquitto_passwd.exe'
if (-not (Test-Path $mosquittoExe) -or -not (Test-Path $passwdExe)) {
  Fail "Mosquitto isn't installed in $MosquittoDir. Install it from https://mosquitto.org/download/ (Windows 64-bit), then run this again."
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
  $Force = $true   # the boards need the new authority, so their secrets.h must be rewritten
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

# ---- 2. Password and access ---------------------------------------------------
Step 'Password and access'
$passwordFile = Join-Path $DataDir 'board-password.txt'
if ((Test-Path $passwordFile) -and -not $NewCertificateAuthority) {
  $password = (Get-Content $passwordFile -Raw).Trim()
  Write-Host 'Keeping the existing board password'
} else {
  $alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789'
  $bytes = New-Object byte[] 24
  $rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
  $rng.GetBytes($bytes)
  $password = -join ($bytes | ForEach-Object { $alphabet[$_ % $alphabet.Length] })
  Set-Content -Path $passwordFile -Value $password -Encoding Ascii
  Write-Host 'Made a new random board password'
}

$mosquittoPasswords = Join-Path $DataDir 'passwords.txt'
Remove-Item $mosquittoPasswords -ErrorAction SilentlyContinue
& $passwdExe -c -b $mosquittoPasswords $User $password
if ($LASTEXITCODE -ne 0) { Fail 'mosquitto_passwd failed' }
# mosquitto_passwd makes the file readable only by the account that ran it (you),
# but the service runs as SYSTEM. Give it this folder's permissions instead
# (Administrators and SYSTEM).
& icacls $mosquittoPasswords /reset | Out-Null
if ($LASTEXITCODE -ne 0) { Fail "Could not set the permissions of $mosquittoPasswords" }

$aclFile = Join-Path $DataDir 'acl.txt'
$logFile = Join-Path $DataDir 'mosquitto.log'
Set-Content -Path $aclFile -Encoding Ascii -Value @(
  "user $User",
  'topic readwrite heartlink/#'
)

# ---- 3. Mosquitto config ------------------------------------------------------
Step 'Mosquitto config'
$conf = Join-Path $MosquittoDir 'mosquitto.conf'
$confOriginal = Join-Path $MosquittoDir 'mosquitto.conf.original'
if ((Test-Path $conf) -and -not (Test-Path $confOriginal)) { Copy-Item $conf $confOriginal }
Set-Content -Path $conf -Encoding Ascii -Value @(
  '# Heart Link (written by heart_link_server\setup-server.ps1)',
  "# The original config is in mosquitto.conf.original",
  'allow_anonymous false',
  "password_file $mosquittoPasswords",
  "acl_file $aclFile",
  '',
  "listener $Port",
  "cafile $caCrt",
  "certfile $serverCrt",
  "keyfile $serverKey",
  'tls_version tlsv1.2',
  '',
  '# What happens (logins, errors) is logged here',
  "log_dest file $logFile"
)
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
# The previous log is kept as mosquitto.old.log.
Stop-Service -Name mosquitto -ErrorAction SilentlyContinue
$oldLog = Join-Path $DataDir 'mosquitto.old.log'
if (Test-Path $logFile) {
  & takeown /f $logFile /a | Out-Null
  & icacls $logFile /reset | Out-Null
  Move-Item -Path $logFile -Destination $oldLog -Force
}
New-Item -ItemType File -Path $logFile | Out-Null

Start-Service -Name mosquitto
# Give it a few seconds: a service that can't load its config starts, then stops again
Start-Sleep -Seconds 4
if ((Get-Service -Name mosquitto).Status -ne 'Running') {
  Fail ("The Mosquitto service didn't stay running. Its log says why:  Get-Content '$logFile' -Tail 20")
}
if (-not (Test-NetConnection -ComputerName localhost -Port $Port -InformationLevel Quiet -WarningAction SilentlyContinue)) {
  Fail "Mosquitto is running but not listening on port $Port. To see why, stop the service and run:  & '$mosquittoExe' -c '$conf' -v"
}
Write-Host "Mosquitto is running and listening on port $Port"

# ---- 5. secrets.h for the boards ----------------------------------------------
Step 'secrets.h for the boards'
function CString($text) { return $text.Replace('\', '\\').Replace('"', '\"') }

$sketchRoot = Split-Path $PSScriptRoot -Parent
$targets = @('heart_link_stick', 'heart_link_amoled') | ForEach-Object { Join-Path (Join-Path $sketchRoot $_) 'secrets.h' }
$toWrite = @($targets | Where-Object { $Force -or -not (Test-Path $_) })

if ($toWrite.Count -eq 0) {
  Write-Host 'Both boards already have a secrets.h, so they were left alone (add -Force to replace them).'
} else {
  Write-Host 'Which Wi-Fi networks may the boards use? List both homes (2.4 GHz networks only).'
  $networks = @()
  while ($true) {
    $ssid = Read-Host 'Wi-Fi network name (just press Enter when done)'
    if ([string]::IsNullOrWhiteSpace($ssid)) { if ($networks.Count -gt 0) { break } else { continue } }
    $wifiPassword = Read-Host "Password for $ssid"
    $networks += "  {`"$(CString $ssid)`", `"$(CString $wifiPassword)`"},"
  }
  $ca = (Get-Content $caCrt -Raw).Trim()
  $lines = @(
    '// Heart Link internet settings, written by heart_link_server\setup-server.ps1.',
    '// Ignored by git, so your passwords stay out of the repo.',
    '',
    '// Wi-Fi networks this board may join (it picks the strongest it can see)',
    'const WifiNetwork WIFI_NETWORKS[] = {'
  ) + $networks + @(
    '};',
    '',
    '// Your Mosquitto server. If the board at home can''t reach it by this name,',
    '// put the server''s local address here instead, e.g. "192.168.1.20".',
    "#define MQTT_HOST     `"$HostName`"",
    "#define MQTT_PORT     $Port",
    "#define MQTT_USER     `"$User`"",
    "#define MQTT_PASSWORD `"$password`"",
    '',
    '// Your server''s certificate authority: lets the board check it''s really your server',
    "const char MQTT_CA_CERT[] = R`"($ca",
    ')";'
  )
  $text = ($lines -join "`n") + "`n"
  foreach ($target in $toWrite) {
    if (-not (Test-Path (Split-Path $target -Parent))) { Write-Host "Skipping $target (folder not found)"; continue }
    [System.IO.File]::WriteAllText($target, $text, (New-Object System.Text.UTF8Encoding $false))
    Write-Host "Wrote $target"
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
Write-Host "Server: ${HostName}:$Port   user: $User"
if ($forwarded) {
  Write-Host 'Next: upload both sketches.'
} else {
  Write-Host "Next: forward TCP port $Port on your router to this PC (or run this again with -UPnP), then upload both sketches."
}
Write-Host 'See heart_link_server\README.md for the details.'
