# Heart Link server and admin panel (Windows)

Your Windows PC runs **Mosquitto**, a small message server. Heart Link devices connect to
it over their home Wi-Fi and the internet, so hearts get through at any distance. Devices near each other also
talk directly by radio.

Devices are organised in **groups**: two or more devices that send hearts to each other, and only to each other.
Your own pair is one group; a pair you give away is another. You can add a third, fourth or *n*th device to any
group. You manage everything in the **admin panel**, a web page on this PC: create groups, add devices over USB,
invite devices you give away (no USB needed), check who's online, and send test hearts.

```
 device ── its home Wi-Fi ── internet ──► your router ──► Mosquitto on your PC ◄── admin panel (this PC only)
                                          (port 8883)          (port 8883)            (port 8884)
```

Each device's top line shows how it's linked to the rest of its group:

| Top line | Meaning |
|---|---|
| **nearby** (green) | At least one other device can be heard by radio |
| **online** (blue) | Others are reachable through your server |
| **searching** (grey) | Nobody else in the group is reachable right now |

With three or more devices it shows counts, for example "2 of 3 online". For the full picture (protocol, firmware,
security model, failure modes), see the [system design](../docs/ARCHITECTURE.md).

Rather not run a server on your PC? Devices can use a hosted MQTT broker instead, without the admin panel or invite
codes: see [Heart Link without your own server](../docs/WITHOUT-YOUR-OWN-SERVER.md).

## What you need

- **Git for Windows**, which you already have. It includes `openssl`, which makes the certificates.
- **Mosquitto 2.x for Windows**: from [mosquitto.org/download](https://mosquitto.org/download/), get the
  Windows 64-bit installer. Keep the "Service" option ticked when installing.
- **Microsoft Edge or Google Chrome**, for the admin panel. They can talk to devices over USB; Firefox can't.
- Access to your **router's settings**, to forward one port.

## 1. A name for your home: DuckDNS

Your internet provider can change your home's internet address at any time. A free DuckDNS name always points
at the current one.

1. Go to [duckdns.org](https://www.duckdns.org), sign in, and add a domain, e.g. `yourname` → `yourname.duckdns.org`.
2. Copy the **token** shown at the top of the page.
3. Open **PowerShell as Administrator** (Start → type PowerShell → right-click → Run as administrator) and go to
   this folder:

   ```powershell
   cd C:\path\to\heart-link-esp32\heart_link_server
   ```

4. Run the updater set-up with your domain and token:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\duckdns-updater.ps1 -Domain yourname -Token your-token
   ```

   It should say **DuckDNS says OK**. A scheduled task now refreshes the address every 5 minutes. If your
   router has a DuckDNS option under "Dynamic DNS", you can use that instead.

If this PC runs a VPN client, make sure PowerShell isn't one of the apps sent through the VPN: DuckDNS records the
address the update comes from.

## 2. Set up Mosquitto

In the same Administrator PowerShell window:

```powershell
powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org
```

It:

- makes your own certificate authority and a certificate for the server, so devices can check they're talking
  to *your* server, and the connection is encrypted
- makes the password for Mosquitto's `admin` account, which the admin panel uses
- configures Mosquitto (the original config is kept as `mosquitto.conf.original`):
  - groups, devices and their passwords are kept by Mosquitto's dynamic-security plugin in
    `C:\ProgramData\HeartLink\dynamic-security.json`
  - devices connect on port 8883: encrypted, no anonymous access, and each device only into its own group
  - the admin panel connects on port 8884, from this PC only
- turns on the activity log, in `C:\ProgramData\HeartLink\logs` (see [Activity logs](#activity-logs))
- opens port 8883 in Windows Firewall and restarts Mosquitto
- writes `heartlink_server.h` into the `heart_link_amoled` folder: your server's address,
  its certificate, and the login devices use to collect their settings with an invite code. Git ignores it, so it
  never goes to GitHub. **Upload the sketch again after this**, so the devices include it.

Everything private is kept in `C:\ProgramData\HeartLink`, which only administrators can read. Keep `ca.key` there
private: anyone with it could pretend to be your server.

Running the script again is safe: it keeps the certificate authority, the admin password, the invite login, and
all groups and devices. If you change `-HostName` or make a new certificate authority, upload the sketch again.

## 3. Forward the port on your router

Your router blocks connections from the internet unless it's told to pass them on. Devices at home don't need
this, but devices anywhere else do. There are two ways.

### Option A: let the script ask the router (UPnP)

Run the set-up again with `-UPnP`:

```powershell
powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org -UPnP
```

It should say `OK forwarded to 192.168.x.x:8883`. It also adds a scheduled task, "Heart Link UPnP forward",
that checks the forward every 30 minutes, because routers can forget UPnP forwards when they restart. If it says
`no UPnP router found`, UPnP is off in the router: use option B.

### Option B: forward the port in your router's settings

Find **Port forwarding** in your router's settings (sometimes under "NAT", "Virtual server" or "Firewall"),
and add:

| Setting | Value |
|---|---|
| Protocol | TCP |
| External port | 8883 |
| Internal IP address | this PC's local address: `(Get-NetIPAddress -InterfaceAlias Wi-Fi -AddressFamily IPv4).IPAddress` |
| Internal port | 8883 |

To check it from outside, enter your public address and port 8883 at an online port checker such as
canyouseeme.org. It should say "Success".

## 4. The admin panel

Install it once, in Administrator PowerShell, in this folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1 -Install
```

From then on it runs in the background on this PC, starting with Windows, and you open it with the **Heart Link
Admin** shortcut on your desktop or in the Start menu: no PowerShell window to keep open. It opens in your default
browser; if that isn't Edge or Chrome, copy the address into Edge or Chrome. The panel can only be opened on this
PC.

- **After updating** (`git pull`), run the same `-Install` command again: the background copy is updated.
- **To remove it:** `admin-panel.ps1 -Uninstall`.
- **Just once, without installing:** run `admin-panel.ps1` with no options. It opens the panel; keep that window
  open while you use it, and press Ctrl+C there when you're done.
- **After the PC restarts**, a panel tab left open says its link is out of date: open it again with the shortcut.

| To... | Do this |
|---|---|
| Make a new group | **New group**, give it a name (e.g. "Sam & Alex"). It gets its own secret key. |
| Add a device over USB | Upload the sketch to the device first (see the main README). Plug it into this PC with a USB cable, close the Arduino IDE, then **Add device** on the group, **Choose USB port**, give it a name (up to 15 letters, shown on the others), and **Set up device**. For your own devices, you can preload your Wi-Fi networks under "Wi-Fi networks to preload". |
| Invite devices (no USB) | **Invite devices** on the group, a name for each device, then **Make invite codes**. Print the cards (or copy the codes). Until a code is used, the device shows as "Invite not used yet", with its code; **Gift card** shows the card again, **Cancel** stops the code working. See step 5. |
| Move a device to another group | Add it to the other group, the same way. It leaves its old group. |
| Check a group | Each device shows Online, Offline (with when it was last seen) or Not connected yet. |
| Test a group | **Send test heart**: every device in the group beats and shows "from Admin". The activity list shows who confirmed it. |
| Remove a device | **Remove**. It's disconnected and can't log in again, until you add it to a group again (over USB, or with a new invite code: on its Setup page, hold BOOT 5 s, then **Join a group**). |
| Delete a group | **Delete group**. All its devices are removed. |
| See it on a Box Home screen | **Box display**, at the top. See [On a Box Home screen](#on-a-box-home-screen). |

The activity list on the right shows hearts, confirmations and devices coming and going, live. A message signed with
the wrong key is shown in red: that shouldn't happen.

On its own, the panel only lists what happens while it is open, so the list starts empty each time you open or
refresh it. To keep it, run an activity recorder next to the broker: see
[Keeping the activity list](#keeping-the-activity-list).

### Keeping the activity list

An activity recorder is a small program that stays connected to Mosquitto, saves the activity to a file, and
publishes the latest 300 entries, retained, on `heartlink/v2/activity/recent`. When the panel opens, it reads them
once and shows them under what it sees live, with a line for each earlier day, so a refresh (or opening the panel on
another computer or phone) shows what happened while no panel was open: hearts, "got it"s, devices coming and going,
and what was done in the panel. The panel sends what it does (groups made, devices added or removed, invites, test
hearts, updates offered) on `heartlink/v2/activity/note` for the recorder to save. **Clear** clears only the page's
list.

Without a recorder nothing changes: the list starts empty, as before.

What the recorder stores, one entry per line:

| Entry | What it is |
|---|---|
| `{"t":…,"k":"m","gid":…,"dev":…,"p":…}` | a heart or "got it": the 50-byte message as it came, in base64. The panel checks its signature with the group key, so the recorder never needs the keys |
| `{"t":…,"k":"s","gid":…,"dev":…,"name":…,"on":true}` | a device came online (`false`: went offline). Only changes count, not the status every 30 s |
| `{"t":…,"k":"n","text":…,"cls":…}` | something done in the panel (`cls` is `bad` for a failure) |

`t` is when it happened, in milliseconds since 1970. The recorder signs in as `admin` (it needs to read every group's
messages and publish the retained list; the panel gives `admin` the right to publish under `heartlink/v2/`), with a
kept session (clean session off), so what goes by while it reconnects is handed to it afterwards.

### On a Box Home screen

The Box Home sketch (in the Esp32Display repo) for the 4" Waveshare touch box has a **Heart Link** tile that
shows your groups, which devices are online, and the hearts going by, live. It works from anywhere the box has
Wi-Fi: it connects to Mosquitto on port 8883, through DuckDNS and your port forward, the same way Heart Link
devices do. Nothing new is opened on your router, and the panel itself stays on this PC.

The box signs in with its own **view-only** login, `heartlink-viewer`, which the panel makes. It can read the
group and device names, each device's status and the hearts' messages, and nothing else: it can't send hearts,
change groups or devices, or see the groups' secret keys or invite codes. To read names, the panel keeps a list of
groups and devices (no keys) on the server, updated every time you open the panel or change something.

To set up a box: turn it on, on this PC's Wi-Fi, and find its update code in **Setup → Updates over Wi-Fi**. In
the panel, **Box display**, enter the code, and **Send to the box**. (Or copy the settings shown there and paste
them at `http://box-home.local/heartlink`.) The box's Heart Link tile then connects by itself, at home or away.

If a box is lost, change the view-only password: delete `C:\ProgramData\HeartLink\viewer-password.txt`, run
`admin-panel.ps1 -Install` again, open the panel (it sets the new password), and send the settings to your other
boxes again.

## 5. Giving a pair as a gift

You don't need the devices plugged into this PC, or to know the new owners' Wi-Fi.

1. Upload the sketch to both devices, after step 2, so they include
   `heartlink_server.h`. If a device was used before, erase it as you upload: in the Arduino IDE, set
   **Tools → Erase All Flash Before Sketch Upload → Enabled** for that upload (then set it back). A fresh device
   shows **Set me up** and a QR code.
2. In the admin panel, **New group** (e.g. "Sam & Alex"), then **Invite devices** on it, with a name for each
   device, e.g. "Sam" and "Alex". The devices already know each other: they're in the same group, with the same
   secret key, so it doesn't matter which device gets which code, as long as each code is used once.
3. **Print** the cards, and put one in each box. Each card has the steps and an invite code like `7KQ2-9XWM-4HTB`.

The people you give them to then:

1. Power the device. It shows **Set me up** and a QR code.
2. Point a phone's camera at the QR code and join the Wi-Fi network it offers. (Or join the network shown under the
   code, e.g. `HeartLink-2B4C`, with the password shown.)
3. A page opens by itself (or go to `http://192.168.4.1`). Tap their home Wi-Fi network (2.4 GHz), enter its
   password and the invite code, and **Save and connect**.
4. The device restarts, joins their Wi-Fi, and collects its settings from your server: "Joining..." then
   "All set!". It restarts again and, within a minute, shows the other device as nearby or online.

The panel shows the device as Online, and the code is used up. If the screen says **Code not found**, the code was
mistyped or already used: hold **BOOT** for 5 seconds and enter it again.

To change Wi-Fi later (moving house, a new router), hold **BOOT** for 5 seconds: the setup screen and its QR code
come back. The devices only work over the internet while your PC (the server) is on. Near each other, they work by
radio regardless.

You can still set up a gift over USB instead (**Add device**, leaving "Wi-Fi networks to preload" empty): the
device then shows the QR code and setup page without asking for a code.

## Activity logs

Everything that reaches the server is logged on this PC, in `C:\ProgramData\HeartLink\logs`, which only
administrators can read:

| File | What's in it |
|---|---|
| `mosquitto.log` | Mosquitto: every connection with the **IP address** it came from, which device or login it signed in as, refused logins, sign-outs, subscriptions, errors, and (with the default `-LogDetail Full`) every message: its topic and size, not what it says |
| `panel-access.log` | the admin panel: every request, with the address it came from (always this PC), the page, the answer and the browser. The link's secret token is left out |
| `mosquitto-2026-12-01.log`, ... | older logs, filed away under the date they start |

To see who signed in, and from where, run this in Administrator PowerShell, in this folder:

```powershell
.\activity-log.ps1                     # sign-ins of the last 7 days: time, IP address, device, login
.\activity-log.ps1 -Days 30 -Ip 203.0.113.7
.\activity-log.ps1 -Everything         # every logged event of the last 7 days, without keep-alive pings
.\activity-log.ps1 -Follow             # watch events as they happen (Ctrl+C stops)
.\activity-log.ps1 -Days 30 | Export-Csv sign-ins.csv -NoTypeInformation
```

A device's sign-in line names the device's id (the same as in the panel), so you can match a message line, which
only names the device, to the address it came from.

**How long they're kept.** Mosquitto locks its log while it runs, and stopping it would drop pending invite codes
and update offers, so the logs are filed away when Windows starts (the scheduled task "Heart Link log rotation")
and each time you run `setup-server.ps1`. Dated files older than 30 days are deleted then.

**Settings** (options of `setup-server.ps1`; run it again with the same `-HostName` to change them):

- `-LogDetail Connections`: sign-ins, sign-outs, refused logins, subscriptions and errors only. The default,
  `Full`, also logs every message and each device's keep-alive ping every 30 seconds: roughly 1 MB a day per
  device, until Windows next restarts.
- `-LogDays 90`: keep dated files for 90 days instead of 30. `-LogDays 0` keeps them all.

IP addresses are personal data. Keep the logs to yourself, and don't attach them to GitHub issues.

## Upgrading from version 1

Version 1 used one shared password and a `secrets.h` in each sketch. Version 2 replaces both, so:

1. Run `git pull`, then run `setup-server.ps1` again (with the same `-HostName`). Devices still on version 1 can't
   connect any more.
2. Install **ArduinoJson** in the Arduino IDE's Library Manager (by Benoit Blanchon, version 7), if you haven't.
3. Upload the new `heart_link_amoled` to each device. Each shows "Not set up yet".
4. Open the admin panel, make a group for your pair, and add both devices. Preload your home Wi-Fi networks (and the
   phone hotspot) when you add them.

Coming from an earlier version 2: run `setup-server.ps1` again (it adds the invite login and writes
`heartlink_server.h`), restart the admin panel, and upload the sketch again. Devices already set up keep working.

The old `secrets.h` files in the sketch folders aren't used any more; you can delete them.

## Troubleshooting

| Symptom | Fix |
|---|---|
| The shortcut says the panel isn't running | In Administrator PowerShell: `Start-ScheduledTask 'Heart Link admin panel'`. Its log is `C:\ProgramData\HeartLink\panel\panel.log`. If it still won't start, run `admin-panel.ps1 -Install` again |
| The panel says "this link is out of date" | The panel restarted (for example, the PC did). Open it with the **Heart Link Admin** shortcut |
| The panel says "Not connected to the broker" | Check the Mosquitto service is running (`Get-Service mosquitto`), and that setup-server.ps1 finished without errors |
| "The port is in use by another program" or "Failed to open serial port" | Close the Arduino IDE completely (not just its Serial Monitor) and any other tab showing the panel: only one program can use the port at a time |
| "Choose USB port" shows no device, or "the device did not answer" | Use a data USB cable, pick the port called "USB JTAG/serial debug unit", and check the device runs the version 2 sketch |
| A device at home never comes online, but devices elsewhere do | Some routers can't reach the home's own internet name from inside the home. Add that device again, and under **Server address (advanced)** enter this PC's local address (e.g. `192.168.1.20`) |
| A device elsewhere can't connect, but home ones can | The port forward or DuckDNS isn't working. Check `C:\ProgramData\HeartLink\duckdns-last.txt` says OK, and check the port from outside (step 3) |
| A gifted device says "Can't join the Wi-Fi" | Hold BOOT for 5 seconds, then choose the Wi-Fi and type its password again (2.4 GHz networks only). Enter the invite code again too |
| A gifted device says "Can't connect", then why | It keeps trying, and says why: **Server name not found** (with the name it looked up: check it matches your DuckDNS name; if not, run `setup-server.ps1` with the right `-HostName` and upload again), **No answer from the server** (the PC is off, Mosquitto isn't running, or the port isn't forwarded), **Not my server** (the certificate authority changed since the sketch was uploaded: upload again), **The server refused my login** (open the admin panel once, which creates the invite login; or run `setup-server.ps1` again and upload again). The Serial Monitor prints the same, with what to check |
| A set-up device stays "searching" | Its Serial Monitor says why it can't reach the server, as a line starting `Internet: can't connect to` |
| A gifted device says "Code not found" | The code was mistyped, cancelled or already used. Check the group in the panel: an unused code shows as "Invite not used yet". Hold BOOT for 5 seconds and enter it again |
| A gifted device says "That didn't work" | Its settings were damaged. **Cancel** the invite in the panel, make a new one, and enter the new code |
| **Invite devices** says to run setup-server.ps1 again | You set up the server before invite codes existed: run `setup-server.ps1` again, restart the panel, and upload the sketch again |
| The device's Serial Monitor says `Wi-Fi: none of my networks found` | Hold BOOT for 5 seconds and choose the Wi-Fi again on the setup page (2.4 GHz networks only) |
| The Mosquitto service starts, then stops by itself | Its log says why: `Get-Content C:\ProgramData\HeartLink\logs\mosquitto.log -Tail 20` |
| See what Mosquitto is doing | `.\activity-log.ps1 -Follow` in Administrator PowerShell, or see [Activity logs](#activity-logs) |
| The logs aren't filed away | `C:\ProgramData\HeartLink\logs\rotate-last.txt` says what happened at the last Windows start |

## Notes

- **Security:** connections are encrypted; each device has its own password, can only reach its own group's
  topics, and can only send as itself. Every heart is also signed with its group's secret key, which devices check
  on radio and internet messages alike. The admin panel's port only accepts connections from this PC. A Box Home
  screen's login is view-only (see [On a Box Home screen](#on-a-box-home-screen)). Keep Mosquitto
  up to date by installing new versions from mosquitto.org now and then.
- **Invite codes:** a device's settings wait on your server, encrypted with its code, until it collects them. The
  server keeps each unused code with the device's account (in `dynamic-security.json`, which only administrators
  can read), so the panel can show the card again. Every sketch includes the invite login, but
  with it a device can only fetch the settings named after the code it has (12 characters: 60 bits, far too many to
  guess), and nothing else on the server. A used or cancelled code's settings are deleted from the server. Keep
  `heartlink_server.h` out of anything you share, all the same.
- **A lost device:** remove it in the panel. It can't reach the server any more. It still knows its group's key, so
  within radio range it could still send hearts to that group; to rule that out, make a new group and add the
  remaining devices to it.
- **Starting over:** `setup-server.ps1 -NewCertificateAuthority` makes a new certificate authority. Every device
  then needs adding again in the panel.
- **Undo everything:** put back `C:\Program Files\mosquitto\mosquitto.conf.original` as `mosquitto.conf`. Then
  run `admin-panel.ps1 -Uninstall`, and remove the firewall rule "Heart Link MQTT (TCP 8883)", the scheduled tasks
  "Heart Link DuckDNS update", "Heart Link UPnP forward" and "Heart Link log rotation", the router's port forward, and `C:\ProgramData\HeartLink`. To remove a UPnP
  forward: `(New-Object -ComObject HNetCfg.NATUPnP).StaticPortMappingCollection.Remove(8883, 'TCP')`.
