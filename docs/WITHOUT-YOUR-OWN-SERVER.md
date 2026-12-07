# Heart Link without your own server

The usual set-up runs Mosquitto on your Windows PC ([heart_link_server/README.md](../heart_link_server/README.md)). If
you'd rather not run a server at home, the devices can use a **hosted MQTT broker** instead: a message server that a
company runs for you, many with a free tier for small projects. The devices work the same; you set them up by hand
instead of with the admin panel.

## What you give up

The admin panel and invite codes need Mosquitto's dynamic-security plugin, which hosted brokers don't offer. So with a
hosted broker:

| | Your own server | Hosted broker |
|---|---|---|
| Sending and receiving hearts, near and far | Yes | Yes |
| Setting up a device | Admin panel, over USB | By hand, over USB (below) |
| Invite codes for gifts | Yes | No: set gifts up over USB before you give them |
| Seeing who's online, test hearts | Admin panel | Your broker's web console, if it has one |
| Each device can only use its own group's topics | Yes (the server enforces it) | Only if you set permissions per login in the broker's console; by default, logins can usually read every topic |
| Logins | Made by the admin panel | You make one per device in the broker's console |

Every heart is still signed with its group's secret key, so only devices holding that key can send hearts to the
group. A device on the broker without the key can see that hearts are sent, and the senders' names, but can't send
any.

There's also a difference in how strictly a device checks the server. With your own server, a device only trusts a
server whose certificate *your* certificate authority made. With a hosted broker it trusts any server holding a
certificate from the broker's public certificate authority (devices don't check the server's name, so that a device
at home can reach your own server by its local address). Someone who can redirect a device's traffic *and* has such a
certificate could pose as your broker and learn that device's login. They still couldn't send hearts without the
group's key.

## What the broker must offer

Any MQTT broker works if it offers:

- **MQTT over TLS** (encrypted), usually on port **8883**. The devices don't use plain MQTT or WebSockets.
- **A username and password per device.** The username must be the device's id (below). Names up to 15 characters,
  passwords up to 32.
- **Retained messages, QoS 1 and last-will messages** (standard MQTT 3.1.1). Devices use them to tell each other when
  they go online and offline.
- Enough connections for your devices: one per device, all the time.
- A server address of 63 characters or fewer.

Hosted MQTT services with free tiers include HiveMQ Cloud and EMQX Cloud. Check the current plan's limits on the
provider's site; free tiers can change, and some pause or delete a broker that's been idle for a while.

## 1. Set up the broker

1. Create a broker (often called a *cluster* or *deployment*) in the provider's console.
2. Note its **address** (for example `abc123.example-broker.cloud`) and its **TLS port** (usually 8883).
3. Get its **root certificate** as a PEM file (text starting with `-----BEGIN CERTIFICATE-----`). The provider's
   documentation usually names it: many use Let's Encrypt, whose root is **ISRG Root X1**
   ([letsencrypt.org/certificates](https://letsencrypt.org/certificates/)). To check which one yourself, in Git Bash
   (Git for Windows includes `openssl`) or a Mac or Linux terminal:

   ```bash
   openssl s_client -connect abc123.example-broker.cloud:8883 -showcerts </dev/null 2>/dev/null | grep -E "^ *[0-9]+ s:|i:"
   ```

   The `i:` (issuer) of the last certificate listed is the root. Download that root, as PEM, from its certificate
   authority's website, and save it as `ca.pem`.

## 2. Find each device's id

Upload [`heart_link_amoled`](../heart_link_amoled/heart_link_amoled.ino) to the device (see the main
[README](../README.md#setting-up-the-arduino-ide-one-time); you don't need `heartlink_server.h`). It shows
**Not set up yet** with its **device id**, for example `hl3c84271a2b4c`. The Serial Monitor shows it too, at start-up:

```
Heart Link 2.1.0, device id hl3c84271a2b4c: not set up yet (use the admin panel)
```

## 3. Make a login for each device

In the broker's console (often under *Access management* or *Authentication*), add a login for each device:

- **Username:** the device's id, exactly (`hl3c84271a2b4c`). Each device must log in as itself, or it refuses its
  settings.
- **Password:** up to 32 characters, different for each device.

If the console lets you limit what a login may do, it needs to publish and subscribe to topics starting with
`heartlink/v2/`.

## 4. Make a group key

Every device in a group shares a **group id** (8 hex characters) and a **group key** (64 hex characters, the secret
that signs its hearts). Make them once per group, and keep the key private. In PowerShell:

```powershell
$bytes = New-Object byte[] 36
[Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
$hex = -join ($bytes | ForEach-Object { $_.ToString('x2') })
"group: " + $hex.Substring(0, 8)
"key:   " + $hex.Substring(8, 64)
```

Or on a Mac or Linux: `python3 -c "import secrets; print('group:', secrets.token_hex(4)); print('key:  ', secrets.token_hex(32))"`.

A second group (say, a pair you give away) gets its own id and key.

## 5. Make the device's settings

The device takes its settings as one line: `HL CONFIG ` followed by the settings, as JSON, in base64. In PowerShell,
in the folder with `ca.pem`, fill in your values and run:

```powershell
$settings = [ordered]@{
  v         = 2
  name      = 'Priya'                         # shown on the other devices, 1-15 characters
  group     = '1a2b3c4d'                      # the group id from step 4
  groupName = 'Us'                            # optional, for your own reference
  key       = '<the 64-character group key>'
  host      = 'abc123.example-broker.cloud'   # the broker's address
  port      = 8883
  user      = 'hl3c84271a2b4c'                # this device's id = its username on the broker
  pass      = '<its password>'
  ca        = Get-Content .\ca.pem -Raw
  wifi      = @(@{ s = 'HomeNet'; p = '<Wi-Fi password>' })   # up to 6 networks, 2.4 GHz; optional
}
$json = $settings | ConvertTo-Json -Compress -Depth 4
'HL CONFIG ' + [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($json)) | Set-Clipboard
'The settings line is on the clipboard.'
```

On a Mac or Linux, the same with Python (the line is printed; copy it):

```bash
python3 - <<'EOF'
import base64, json
settings = {
    "v": 2, "name": "Priya", "group": "1a2b3c4d", "groupName": "Us",
    "key": "<the 64-character group key>",
    "host": "abc123.example-broker.cloud", "port": 8883,
    "user": "hl3c84271a2b4c", "pass": "<its password>",
    "ca": open("ca.pem").read(),
    "wifi": [{"s": "HomeNet", "p": "<Wi-Fi password>"}],
}
print("HL CONFIG " + base64.b64encode(json.dumps(settings).encode()).decode())
EOF
```

You can leave out `wifi`: the device then opens its Wi-Fi setup page by itself after it restarts, and you add networks
with a phone (scan the QR code on its screen).

## 6. Send the settings to the device

1. Plug the device in, and open the Arduino IDE's **Serial Monitor** at 115200 baud.
2. Set the line ending (the drop-down next to the baud rate) to **New Line**.
3. Paste the settings line into the message box at the top, and press **Enter**.

The device answers `HL OK` and restarts, then joins your Wi-Fi and the broker. If it answers `HL ERROR` instead, the
reason follows:

| Answer | What to fix |
|---|---|
| `login is for another device` | `user` isn't this device's id. Each device needs its own settings line |
| `missing certificate` | `ca` doesn't contain the PEM certificate: check `ca.pem` |
| `bad group key` / `bad group id` | The key must be 64 hex characters, the id 8 |
| `name must be 1-15 characters` | Shorten the name |
| `bad server login` | The address is empty or over 63 characters, or the password over 32 |
| `bad base64` / `bad JSON` | The line was cut short or changed: copy it again, all of it |

Repeat steps 2, 3, 5 and 6 for each device, with the same group id and key for devices in the same group.

Once a device restarts, its screen says how it's linked: **online** when the broker connects. If it can't connect,
the screen says why, for example **Server name not found** (check `host`) or a refused login (check the username and
password in the broker's console).

## Changing settings later

- **Wi-Fi:** hold **BOOT** for 5 seconds and use the Wi-Fi setup page, as with your own server.
- **Anything else** (name, group, broker, password): send a new settings line, as in step 6.
- **Start again:** send `HL FORGET` in the Serial Monitor. The device forgets its settings and shows
  **Not set up yet**.

## Moving to your own server later

Set up [your own server](../heart_link_server/README.md), then add each device in the admin panel over USB: that
replaces the hosted broker settings. The devices keep their Wi-Fi networks.
