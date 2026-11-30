# Heart Link server (Windows)

This lets Heart Link work when the two boards are far apart, for example in two different homes. Your Windows
PC (the one running Plex) runs **Mosquitto**, a small message server. Each board connects to it over its home
Wi-Fi and the internet, and hearts pass through it.

```
 stick ── its home Wi-Fi ── internet ──► your router ──► Mosquitto on your PC ◄── AMOLED board
                                         (port 8883)
```

When the boards are near each other, they still also talk directly by radio. Every heart goes both ways and
is counted once. The top line on each screen shows how they're linked:

| Top line | Meaning |
|---|---|
| **nearby** (green) | The boards can hear each other's radio |
| **online** (blue) | Both are connected to your server, so hearts go over the internet |
| **searching** (grey) | Neither works right now |

For the full picture (protocol, firmware, security model, failure modes), see the
[system design](../docs/ARCHITECTURE.md).

## What you need

- **Git for Windows**, which you already have. It includes `openssl`, which makes the certificates.
- **Mosquitto for Windows**: from [mosquitto.org/download](https://mosquitto.org/download/), get the
  Windows 64-bit installer. Keep the "Service" option ticked when installing.
- Access to your **router's settings**, to forward one port. Plex's remote access says "Fully accessible",
  so forwarding works on your connection.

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

## 2. Set up Mosquitto

In the same Administrator PowerShell window:

```powershell
powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org
```

It asks for your Wi-Fi networks: list **both homes** (2.4 GHz networks only), then press Enter on an empty
line. It then:

- makes your own certificate authority and a certificate for the server, so the boards can check they're
  talking to *your* server and the connection is encrypted
- makes a long random password for the boards
- configures Mosquitto: encrypted port 8883 only, no anonymous access, boards limited to `heartlink/` topics.
  The original config is kept as `mosquitto.conf.original`.
- opens port 8883 in Windows Firewall and restarts Mosquitto
- writes `secrets.h` into `heart_link_stick` and `heart_link_amoled`. git ignores these files.

Everything private is kept in `C:\ProgramData\HeartLink`, which only administrators can read. Keep `ca.key` there
private: anyone with it could pretend to be your server.

Running the script again is safe. It keeps the certificate authority and the password, so set-up boards keep
working. It doesn't touch existing `secrets.h` files unless you add `-Force`, for example to change the Wi-Fi
list.

## 3. Forward the port on your router

Your router blocks connections from the internet unless it's told to pass them on. The board at home doesn't
need this, but the one at the other home does. There are two ways.

### Option A: let the script ask the router (UPnP), as Plex does

Plex opens its own port by asking the router with UPnP. That's why it's "Fully accessible" without you setting
anything up. The script can do the same for port 8883: run it again with `-UPnP`:

```powershell
powershell -ExecutionPolicy Bypass -File .\setup-server.ps1 -HostName yourname.duckdns.org -UPnP
```

It should say `OK forwarded to 192.168.x.x:8883`. It also adds a scheduled task, "Heart Link UPnP forward",
that checks the forward every 30 minutes, because routers can forget UPnP forwards when they restart, and your
PC's local address can change. Each check's result goes in `C:\ProgramData\HeartLink\upnp-last.txt`.

If it says `no UPnP router found`, check that UPnP is on in the router, and that this PC's network is set to
**Private** (Settings → Network & internet → your connection). Otherwise, use option B.

### Option B: forward the port in your router's settings

Find **Port forwarding** in your router's settings (sometimes under "NAT", "Virtual server" or "Firewall"),
and add:

| Setting | Value |
|---|---|
| Protocol | TCP |
| External port | 8883 |
| Internal IP address | your PC's local address, e.g. `192.168.1.20` (run `ipconfig` and look for "IPv4 Address") |
| Internal port | 8883 |

Your PC should keep the same local address. Plex usually needs that too, so it's probably already set up as a
"DHCP reservation" in the router.

## 4. Upload and check

Upload `heart_link_stick` and `heart_link_amoled` again, since they now include their `secrets.h`. In the Serial
Monitor of each, you should see:

```
Wi-Fi: joined YourWiFi (channel 6)
Internet: connected to the server
Internet: the other board is online
```

Each board's top line turns **blue (online)** when the other is connected too, or **green (nearby)** when they
can hear each other directly.

## Troubleshooting

| Symptom | Fix |
|---|---|
| The board at home never says `Internet: connected`, but the one away does | Some routers can't reach the home's own internet name from inside the home. In that board's `secrets.h`, set `MQTT_HOST` to the PC's local address, e.g. `"192.168.1.20"` |
| Neither board connects | Check the Mosquitto service is running (`Get-Service mosquitto`), and that the router forwards TCP 8883 to the right PC |
| The Mosquitto service starts, then stops by itself | Its log says why: `Get-Content C:\ProgramData\HeartLink\mosquitto.log -Tail 20`. If it says `Unable to open pwfile`, run `setup-server.ps1` again: it fixes the password file's permissions |
| The board away from home can't connect, but the home one can | The port forward or DuckDNS isn't working. Check `C:\ProgramData\HeartLink\duckdns-last.txt` says OK. Some providers block incoming connections (CGNAT); Plex being "Fully accessible" suggests yours doesn't |
| `Wi-Fi: none of the networks in secrets.h found` | Check the names and passwords in `secrets.h` (they're case-sensitive), and that the network is 2.4 GHz |
| See what Mosquitto is doing | Its log is `C:\ProgramData\HeartLink\mosquitto.log` (logins, disconnections, errors). For more detail, stop the service (`Stop-Service mosquitto`), then run `& "C:\Program Files\mosquitto\mosquitto.exe" -c "C:\Program Files\mosquitto\mosquitto.conf" -v` and watch. Press Ctrl+C and `Start-Service mosquitto` when done |

## Notes

- **Security:** connections are encrypted, and boards need the password. They only accept your server's
  certificate, and may only use `heartlink/` topics. Keep Mosquitto up to date by installing new versions from
  mosquitto.org now and then.
- **Starting over:** run `setup-server.ps1` with `-NewCertificateAuthority` to make a new certificate authority
  and password (for example, if a board is lost). It rewrites both `secrets.h`, so then upload both sketches again.
- **Undo everything:** put back `C:\Program Files\mosquitto\mosquitto.conf.original` as `mosquitto.conf`. Then
  remove the firewall rule "Heart Link MQTT (TCP 8883)", the scheduled tasks "Heart Link DuckDNS update" and
  "Heart Link UPnP forward", the router's port forward, and `C:\ProgramData\HeartLink`. To remove a UPnP
  forward: `(New-Object -ComObject HNetCfg.NATUPnP).StaticPortMappingCollection.Remove(8883, 'TCP')`.
