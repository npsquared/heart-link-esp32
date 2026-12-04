# Heart Link server and admin panel (Windows)

Your Windows PC (the one running Plex) runs **Mosquitto**, a small message server. Heart Link devices connect to
it over their home Wi-Fi and the internet, so hearts get through at any distance. Devices near each other also
talk directly by radio.

Devices are organised in **groups**: two or more devices that send hearts to each other, and only to each other.
Your own pair is one group; a pair you give away is another. You can add a third, fourth or *n*th device to any
group. You manage everything in the **admin panel**, a web page on this PC: create groups, add devices over USB,
check who's online, and send test hearts.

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
   cd D:\Scripts\Esp32Display\heart_link_server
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
- opens port 8883 in Windows Firewall and restarts Mosquitto

Everything private is kept in `C:\ProgramData\HeartLink`, which only administrators can read. Keep `ca.key` there
private: anyone with it could pretend to be your server.

Running the script again is safe: it keeps the certificate authority, the admin password, and all groups and
devices.

## 3. Forward the port on your router

Your router blocks connections from the internet unless it's told to pass them on. Devices at home don't need
this, but devices anywhere else do. There are two ways.

### Option A: let the script ask the router (UPnP), as Plex can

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

To check it from outside, enter your Plex "Public" address and port 8883 at an online port checker such as
canyouseeme.org. It should say "Success".

## 4. The admin panel

In Administrator PowerShell, in this folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\admin-panel.ps1
```

It opens the panel in your browser at `http://localhost:8899`. Keep the PowerShell window open while you use it;
press Ctrl+C there when you're done. If your default browser isn't Edge or Chrome, copy the link it prints into
Edge or Chrome.

| To... | Do this |
|---|---|
| Make a new group | **New group**, give it a name (e.g. "Sam & Alex"). It gets its own secret key. |
| Add a device | Upload the sketch to the device first (see the main README). Plug it into this PC with a USB cable, close the Arduino IDE, then **Add device** on the group, **Choose USB port**, give it a name (up to 15 letters, shown on the others), and **Set up device**. For your own devices, you can preload your Wi-Fi networks under "Wi-Fi networks to preload". |
| Move a device to another group | Add it to the other group, the same way. It leaves its old group. |
| Check a group | Each device shows Online, Offline (with when it was last seen) or Not connected yet. |
| Test a group | **Send test heart**: every device in the group beats and shows "from Admin". The activity list shows who confirmed it. |
| Remove a device | **Remove**. It's disconnected and can't log in again, until you add it to a group again. |
| Delete a group | **Delete group**. All its devices are removed. |

The activity list on the right shows hearts, confirmations and devices coming and going, live. A message signed with
the wrong key is shown in red: that shouldn't happen.

## 5. Giving a pair as a gift

1. Upload the sketch to both devices (stick and/or AMOLED; any mix works).
2. In the admin panel, **New group** (e.g. "Sam & Alex"), then **Add device** for each, named for their owners.
   Leave "Wi-Fi networks to preload" empty: you don't know their Wi-Fi.
3. Each device now shows **Wi-Fi setup**, with a Wi-Fi network name like `HeartLink-2B4C` and a password.

The people you give them to then:

1. Power the device, and see the **Wi-Fi setup** screen.
2. On a phone, join the Wi-Fi network shown, with the password shown.
3. A page opens by itself (or go to `http://192.168.4.1`). Tap their home Wi-Fi network (2.4 GHz), enter its
   password, and **Save and connect**.
4. The device restarts and joins. Within a minute it shows the other device as nearby or online.

To change Wi-Fi later (moving house, a new router), hold **BOOT** for 5 seconds: the setup page opens again.
The devices only work over the internet while your PC (the server) is on. Near each other, they work by radio
regardless.

## Upgrading from version 1

Version 1 used one shared password and a `secrets.h` in each sketch. Version 2 replaces both, so:

1. Run `git pull`, then run `setup-server.ps1` again (with the same `-HostName`). Devices still on version 1 can't
   connect any more.
2. Install **ArduinoJson** in the Arduino IDE's Library Manager (by Benoit Blanchon, version 7), if you haven't.
3. Upload the new `heart_link_stick` and `heart_link_amoled`. Each shows "Not set up yet".
4. Open the admin panel, make a group for your pair, and add both devices. Preload your home Wi-Fi networks (and the
   phone hotspot) when you add them.

The old `secrets.h` files in the sketch folders aren't used any more; you can delete them.

## Troubleshooting

| Symptom | Fix |
|---|---|
| The panel says "Not connected to the broker" | Check the Mosquitto service is running (`Get-Service mosquitto`), and that setup-server.ps1 finished without errors |
| "The port is in use by another program" or "Failed to open serial port" | Close the Arduino IDE completely (not just its Serial Monitor) and any other tab showing the panel: only one program can use the port at a time |
| "Choose USB port" shows no device, or "the device did not answer" | Use a data USB cable, pick the port called "USB JTAG/serial debug unit", and check the device runs the version 2 sketch |
| A device at home never comes online, but devices elsewhere do | Some routers can't reach the home's own internet name from inside the home. Add that device again, and under **Server address (advanced)** enter this PC's local address (e.g. `192.168.1.20`) |
| A device elsewhere can't connect, but home ones can | The port forward or DuckDNS isn't working. Check `C:\ProgramData\HeartLink\duckdns-last.txt` says OK, and check the port from outside (step 3) |
| The device's Serial Monitor says `Wi-Fi: none of my networks found` | Hold BOOT for 5 seconds and choose the Wi-Fi again on the setup page (2.4 GHz networks only) |
| The Mosquitto service starts, then stops by itself | Its log says why: `Get-Content C:\ProgramData\HeartLink\mosquitto.log -Tail 20` |
| See what Mosquitto is doing | Its log is `C:\ProgramData\HeartLink\mosquitto.log` (logins, disconnections, errors). For more detail, stop the service (`Stop-Service mosquitto`), then run `& "C:\Program Files\mosquitto\mosquitto.exe" -c "C:\Program Files\mosquitto\mosquitto.conf" -v` and watch. Press Ctrl+C and `Start-Service mosquitto` when done |

## Notes

- **Security:** connections are encrypted; each device has its own password, can only reach its own group's
  topics, and can only send as itself. Every heart is also signed with its group's secret key, which devices check
  on radio and internet messages alike. The admin panel's port only accepts connections from this PC. Keep Mosquitto
  up to date by installing new versions from mosquitto.org now and then.
- **A lost device:** remove it in the panel. It can't reach the server any more. It still knows its group's key, so
  within radio range it could still send hearts to that group; to rule that out, make a new group and add the
  remaining devices to it.
- **Starting over:** `setup-server.ps1 -NewCertificateAuthority` makes a new certificate authority. Every device
  then needs adding again in the panel.
- **Undo everything:** put back `C:\Program Files\mosquitto\mosquitto.conf.original` as `mosquitto.conf`. Then
  remove the firewall rule "Heart Link MQTT (TCP 8883)", the scheduled tasks "Heart Link DuckDNS update" and
  "Heart Link UPnP forward", the router's port forward, and `C:\ProgramData\HeartLink`. To remove a UPnP
  forward: `(New-Object -ComObject HNetCfg.NATUPnP).StaticPortMappingCollection.Remove(8883, 'TCP')`.
