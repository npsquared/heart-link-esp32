# Heart Link: system design

Heart Link is a "thinking of you" messenger for **groups** of small devices. A tap on one device makes the heart
beat on every other device in its group, with the sender's name and a chime, wherever the devices are. Groups are
private to each other, a group can have any number of devices, and groups can be given away as gifts. This
document describes the whole system end to end: hardware, firmware, the wireless protocol, the self-hosted server,
the admin panel, security, and how it behaves when parts fail.

| | |
|---|---|
| **Devices** | Waveshare ESP32-S3-Touch-AMOLED-1.8 ("AMOLED"). The protocol isn't tied to the board: an older sketch for the ESP32-S3-LCD-1.47 ("stick") speaks it too, and lives in [Esp32Display](https://github.com/npsquared/Esp32Display) |
| **Firmware** | [`heart_link_amoled/`](../heart_link_amoled/heart_link_amoled.ino) (Arduino, arduino-esp32 3.x / ESP-IDF 5.x), protocol version 2; updated over USB or [over the internet](#77-firmware-updates-over-the-internet) |
| **Server** | Mosquitto 2.x on a home Windows PC with the dynamic-security plugin, set up by [`heart_link_server/`](../heart_link_server/README.md) |
| **Admin panel** | A browser page on the server PC ([`heart_link_server/admin/`](../heart_link_server/admin/)), served by `admin-panel.ps1` |
| **Transports** | ESP-NOW (direct radio, long-range mode) **and** MQTT over TLS (internet), used at the same time |

## 1. Goals and constraints

| Goal | How the design meets it |
|---|---|
| Many groups, private to each other | Each group has its own key (signs every message) and its own broker role (topics `heartlink/v2/<group>/…`); devices can't read or post outside their group |
| Any number of devices per group | Broadcast on radio, fan-out on MQTT; devices learn about each other from messages and statuses, so adding a device never touches the others |
| One firmware for every device | Identity (name, group, key, login) is stored in flash by the admin panel, not compiled in |
| Gift-ready | The admin panel sets a device up over USB; its new owner chooses their Wi-Fi on a setup page from a phone |
| Works with no internet nearby, and at any distance | Direct ESP-NOW between nearby devices, plus MQTT through the home broker |
| Fastest route always wins | Every message goes on **both** routes; receivers de-duplicate per sender |
| Private and self-hosted | Self-hosted Mosquitto; DuckDNS only maps a name to the home IP address |
| Simple to administer | A browser-based admin panel: groups, devices, live status, test hearts; no command lines after set-up |

## 2. Concepts and data model

```mermaid
erDiagram
  GROUP ||--|{ DEVICE : "has 2..n"
  GROUP ||--|| ROLE : "grants"
  DEVICE ||--o| INVITE : "until it joins"
  GROUP {
    string gid "8 hex digits, random"
    string name "e.g. Sam & Alex"
    bytes key "32 random bytes: signs every message"
  }
  DEVICE {
    string id "hl + MAC address (12 hex)"
    string login "its id (USB), or hi + 12 random hex (invite)"
    string name "up to 15 characters, shown on the others"
    string board "stick or amoled"
    string password "24 random characters, its MQTT login"
  }
  INVITE {
    string code "12 characters, e.g. 7KQ2-9XWM-4HTB"
    string enroll "e + 24 hex of SHA-256 of the code"
    blob settings "encrypted with a key from the code"
  }
  ROLE {
    string subscribe "heartlink/v2/gid/#"
    string publish "heartlink/v2/gid/%u/# (its own topics only)"
  }
```

- In the broker (dynamic-security plugin), a group is a dynsec **group** `hl-<gid>` holding a **role**
  `hl-group-<gid>`; the group's name and key are kept in its text fields. A device is a dynsec **client**, a member
  of its group. Its username (its **login**) is its device id when it was set up over USB. A device invited with a
  code gets its login before the panel knows its device id, so that login is random (`hi…`); its status message
  carries its real id. `%u` in the role means "the client's own username", so a device can only publish as itself.
- An **invite** (section 6) is a device's login made in advance, plus its settings waiting on the broker, encrypted
  with the invite code, until the device collects them. The unused code is kept in the client's text description so
  the panel can show the card again; it's replaced once the device joins.
- On the device, the same facts are stored in flash (`Preferences`, namespace `heartlink`): name, group id and
  name, key, server address and port, login, the server's CA certificate, up to 6 Wi-Fi networks, and the message
  counter.

## 3. System context

```mermaid
flowchart LR
  subgraph HOME_B["Another home, or a phone hotspot"]
    direction TB
    D2["Device<br/>e.g. a gift"]
    RB["Router or hotspot"]
  end

  subgraph CLOUD["Internet"]
    direction TB
    NET(("Internet"))
    DDNS["DuckDNS<br/>yourname.duckdns.org"]
  end

  subgraph HOME_A["Home A (server home)"]
    direction TB
    RA["Home A router<br/>port forward TCP 8883"]
    PC["Windows PC<br/>Mosquitto :8883 TLS (devices)<br/>:8884 websocket (this PC only)"]
    ADMIN["Admin panel<br/>browser on the PC"]
    D1["Device<br/>e.g. an AMOLED"]
  end

  D2 == "Wi-Fi" ==> RB
  RB == "MQTT / TLS" ==> NET
  NET == "home A public IP, :8883" ==> RA
  RA == "forward" ==> PC
  D1 == "Wi-Fi, MQTT / TLS" ==> RA
  ADMIN == "MQTT over websocket" ==> PC
  ADMIN -. "USB (Web Serial):<br/>device set-up" .-> D1
  PC -. "update the name every 5 min" .-> DDNS
  RB -. "look up the name" .-> DDNS
  D2 <-. "ESP-NOW broadcast, when in radio range" .-> D1
```

Thick arrows are MQTT connections (client to broker). Dotted arrows are the direct radio link, USB set-up, and the
DuckDNS name updates and lookups. Every group uses the same broker; the broker keeps them apart.

## 4. Hardware

```mermaid
flowchart TB
  subgraph AM["AMOLED board"]
    direction LR
    S3A["ESP32-S3<br/>16 MB flash, 8 MB PSRAM"]
    DISP["368x448 AMOLED<br/>SH8601 (v1) or CO5300 (v2)"]
    TOUCH["Touch: FT3168 (v1, 0x38)<br/>or CST820 (v2, 0x15)"]
    EXP["TCA9554 IO expander 0x20<br/>screen and touch resets,<br/>PWR button on EXIO4"]
    CODEC["ES8311 audio codec 0x18"]
    IMU["QMI8658 motion sensor 0x6B<br/>keeps the heart upright"]
    AMP["Speaker amplifier<br/>enable: GPIO 46"]
    BOOTA["BOOT button<br/>GPIO 0"]
    S3A -- "QSPI: CS 12, CLK 11, D0-D3 4-7" --> DISP
    S3A -- "I2C: SDA 15, SCL 14" --- TOUCH
    S3A -- "I2C" --- EXP
    S3A -- "I2C (control)" --- CODEC
    S3A -- "I2C" --- IMU
    S3A -- "I2S: MCLK 16, BCLK 9, WS 45, DOUT 8" --> CODEC
    CODEC --> AMP
    BOOTA --> S3A
  end
```

The AMOLED sketch detects the board version at start-up by probing the touch controller's I2C address. 0x38 means
the original board (SH8601 screen); 0x15 means V2 (CO5300 screen, column offset 16). `BOARD_VERSION` overrides this.

## 5. Firmware architecture

The sketch has three sections that don't depend on the board, so another board's sketch can reuse them (the stick
sketch in Esp32Display started from them): **LINK TYPES** (near the top, because the Arduino IDE declares every
function before the first function definition, and those declarations need the types), **LINK** (settings, USB
set-up, invite codes, signing, peers, radio, MQTT, Wi-Fi) and **PORTAL** (the Setup page and its QR code).
Everything else is the board's UI. The folder also carries Project Nayuki's `qrcodegen` (MIT), and, made by
`setup-server.ps1` and ignored by git, `heartlink_server.h`: the server's address, CA certificate and invite login.
Without that file the sketch still builds, and devices can only be set up over USB.

```mermaid
flowchart TB
  subgraph CORE1["Core 1: Arduino loop(), about 30 fps"]
    direction TB
    PROV["provisioningPoll()<br/>USB lines from the admin panel"]
    PORT["portalPoll()<br/>DNS + web server, while set-up is open"]
    ENR["enrollPoll()<br/>joining with an invite code"]
    INPUT["Input<br/>AMOLED: touch every 20 ms (100 ms with the screen off)<br/>both: BOOT short press / 5 s hold<br/>AMOLED: PWR short press mutes (every 50 ms)"]
    LU["linkUpdate()<br/>verify, de-duplicate, peers,<br/>retries, HELLO, re-announce"]
    DRAW["Build View, drawView() to PSRAM canvas,<br/>flush() to the screen"]
    PROV --> PORT --> ENR --> LU --> INPUT --> DRAW
  end

  subgraph CORE0["Background tasks (core 0; the esp-mqtt task may run on either core)"]
    direction TB
    WIFIDRV["Wi-Fi driver<br/>ESP-NOW receive callback"]
    MQTTTASK["esp-mqtt client task<br/>TLS, auto-reconnect, subscriptions"]
    CHIME["chimeLoop (AMOLED only)<br/>precomputed 1.4 s chime over I2S"]
    WIFITASK["wifiTask<br/>WiFiMulti over the stored networks"]
  end

  Q[("inbox queue<br/>24 x Event")]
  WIFIDRV -- "EV_MSG, radio" --> Q
  MQTTTASK -- "EV_MSG / EV_STATUS, internet" --> Q
  Q --> LU
  LU -- "esp_now_send (broadcast)" --> WIFIDRV
  LU -- "esp_mqtt_client_enqueue" --> MQTTTASK
  LU -- "heart arrived" --> CHIME
```

Design choices:

- **Nothing slow runs on the UI core.** Network scans, TLS handshakes and audio run in background tasks. Messages
  reach `loop()` through a FreeRTOS queue; signature checks and all state changes happen in `loop()`, so there's no
  shared state to lock.
- **Settings live in flash** (`Preferences`, see section 2), written by `provisioningPoll()` and the Setup page; the
  message counter is also kept there.
- **Peers are learned, not configured.** A device keeps a table of up to 16 other devices, filled from radio
  messages (HELLO every second) and from the broker's retained statuses. That's why adding a device to a group
  needs nothing from the existing devices.
- **The scene is pure.** `drawView()` takes a `View` struct and draws one frame, with no timing or I/O, so
  `tools/preview` renders screenshots on a PC.
- **The audio is precomputed** once in `setup()`: computing it during playback caused I2S underruns.
- **Battery (AMOLED).** The processor runs at 160 MHz (`CPU_MHZ`) and `loop()` pauses each round (1 ms, 20 ms with
  the screen off), so the processor dozes instead of spinning. Brightness 0 puts the screen chip to sleep. The audio
  chip and its I2S clock are only on while the chime plays. The touch chip's interrupt pin (GPIO 21) triggers an
  immediate read, so a quick tap on a dark screen counts even though the chip is only polled every 100 ms then. On
  battery, the radio may doze too: see 7.2.

## 6. Setting up a device

There are two ways: over USB, for devices at hand, and with an **invite code**, for devices given away, which never
need to be plugged into the server PC.

### Over USB

```mermaid
sequenceDiagram
  autonumber
  actor A as You (admin)
  participant P as Admin panel (browser)
  participant M as Mosquitto (dynamic security)
  participant D as Device (over USB)

  A->>P: Add device, choose USB port
  P->>D: HL HELLO (Web Serial, 115200 baud)
  D-->>P: HL DEVICE {id, board, fw, name, group, wifiCount}
  A->>P: name it, optionally preload Wi-Fi
  P->>M: deleteClient(id) if it existed, then createClient(id, random password, group)
  P->>D: HL CONFIG base64({name, group, key, host, port, user=id, pass, ca, wifi?})
  Note over D: checks it (v2, its own id, key and group format, certificate)<br/>saves to flash, keeps its Wi-Fi if none was sent
  D-->>P: HL OK, then restarts
  D->>M: connects with its own login, publishes its status (retained)
  M-->>P: status "online": the panel shows it
```

The device answers only lines starting with `HL `; its normal log output carries on alongside. Settings meant for
another device (a different id) are refused. `HL FORGET` erases a device's settings (but never its message counter).

### With an invite code

```mermaid
sequenceDiagram
  autonumber
  actor A as You (admin)
  participant P as Admin panel (browser)
  participant M as Mosquitto
  participant D as Device (given away)
  actor O as New owner

  A->>P: Invite devices: names "Sam", "Alex"
  loop each name
    P->>P: code = 12 random characters<br/>enroll id = "e" + SHA-256("heartlink-invite:" + code)[0..24]<br/>key = PBKDF2-SHA256(code, 10000 rounds)
    P->>M: createClient(hi + random hex, random password, group, {invite})
    P->>M: publish retained heartlink/enroll/{enroll id}:<br/>AES-256-GCM(key, settings as for USB)
  end
  P-->>A: gift cards with the codes, to print
  Note over D: fresh device: setup screen with a Wi-Fi QR code
  O->>D: scan the QR code, join its Wi-Fi, open the page:<br/>home Wi-Fi + password + invite code
  D->>D: save them, restart, join home Wi-Fi
  D->>M: connect as heartlink-enroll, client id = enroll id<br/>subscribe heartlink/enroll/{enroll id}
  M-->>D: the retained settings
  D->>D: derive the key, decrypt, check, save,<br/>forget the code, restart
  D->>M: connect with its own login, publish status {id, ...}
  M-->>P: status: the panel deletes the retained settings<br/>and records the board ("joined")
```

- **The code is the secret.** The broker topic and the decryption key both come from the code, so only someone with
  the card can find or read the settings; the shared `heartlink-enroll` login compiled into every sketch can
  subscribe only to `heartlink/enroll/%c`, its own client id (tested on Mosquitto 2.1.4: other invites,
  wildcards, group topics and `$CONTROL` are all refused, and it can't publish).
- **Codes** use 32 symbols (digits and capitals without I, L, O, U), 12 of them: 60 bits. Devices read O as 0 and
  I or L as 1, and ignore dashes and spaces, so a code survives being typed on a phone.
- **Pairing is the group.** Every invite in a group carries the same group id and key, so the devices know each
  other as soon as they join; it doesn't matter which device gets which card.
- **The device's states** on screen: "Connecting to Wi-Fi", "Reaching the server", "Collecting my settings",
  "All set!". If it can't connect, it says why ("Server name not found" with the name, "No answer from the server",
  "Not my server", "The server refused my login") and keeps trying. No settings within 15 s of subscribing shows **Code not found**; settings that don't decrypt or check
  out show **That didn't work**. Either way, holding BOOT 5 s reopens the Setup page.
- **Joining from a set-up device.** A device that's set up already shows **Join a group** on its Setup page. A code
  entered there is stored as `invite`, and the device restarts. At start-up, a set-up device with a stored code
  behaves as if it weren't set up (`joiningNewGroup`, in `loadConfig()`), so it runs the same enrolment; its old
  settings stay in flash until the new ones arrive and overwrite them. If the code fails (**Code not found** or
  **That didn't work**), it forgets the code, so restarting puts it back in its old group. This is how a device
  removed in the panel (its login deleted) gets back into a group without USB. Moving to a new group also clears
  its unread hearts, since they're from the old group's devices.
- **One use.** When the device's own login first publishes a status, the panel clears the retained settings. Cancel
  in the panel deletes the login and the settings.

### Wi-Fi for a gifted device

```mermaid
sequenceDiagram
  autonumber
  actor O as New owner
  participant D as Device
  participant Ph as Phone

  Note over D: not set up, or knows no Wi-Fi (or BOOT held 5 s)
  D->>D: start Wi-Fi network HeartLink-XXXX,<br/>show its name, password and a QR code
  O->>Ph: scan the QR code with the camera<br/>(a standard Wi-Fi QR code: network + password)
  Ph->>D: join HeartLink-XXXX
  Ph->>D: any web address (captive portal: DNS answers everything)
  D-->>Ph: setup page: networks nearby, name + password form<br/>(+ invite code: in the form if not set up,<br/>under Join a group if set up)
  O->>Ph: choose home Wi-Fi, enter its password (and code)
  Ph->>D: POST /save
  D->>D: store it first in the Wi-Fi list, restart
  D->>D: join home Wi-Fi, connect to the server
```

On a device that's already set up (BOOT held 5 s), the page instead lists the networks it knows, each with a
**Remove** button, and a form to add one. **Add** (`POST /save`) and **Remove** (`POST /forget`) go back to the
list without a restart, so the owner can add several networks in one visit; **Done** (`POST /done`) restarts the device, which then joins whichever network is in range.
The list holds 6; adding a seventh forgets the oldest.

The page also shows the heartfaces as a grid of pictures (`GET /face.bmp?f=<n>`, a 96×96 BMP drawn by the screen's
own drawing code into a corner of the off-screen frame, which the next frame covers). Tapping one (`POST /face`)
saves it in `Preferences` key `face` straight away, without a restart. A device shows its own face; when a heart
arrives it flips over to the sender's face for `SENDER_FACE_MS` (4 s) and back.

The setup network's password is 8 digits derived from the device id, shown only on the device's own screen, in
text and as a standard Wi-Fi QR code, `WIFI:T:WPA;S:HeartLink-XXXX;P:<password>;;` (version 1-7, medium error correction, drawn with a quiet zone on a white
square so phone cameras read it off the dark screen). The page closes 10 minutes after it was last used, and the
device restarts. It never shows saved passwords.

## 7. Protocol (version 2)

### 7.1 Message format (both routes)

Every message is the same 50-byte packed struct (`LinkMsg` in the sketch, `protocol.js` in the panel), sent as an
ESP-NOW payload or an MQTT binary payload. Integers are little-endian.

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 2 | `magic` | `'H' '2'` |
| 2 | 1 | `kind` | `1` HELLO, `2` HEART, `3` GOT_IT |
| 3 | 1 | `face` | HEART: the sender's heartface, an index into `FACES` in the sketch (0 = classic). 0 in other messages. Was `flags`, always 0, so older firmware, the stick and the admin panel send the classic face, and ignore this byte when they receive it. A receiver shows a number it doesn't know as the classic face |
| 4 | 4 | `group` | group id |
| 8 | 6 | `from` | sender's MAC address (the admin panel's test hearts use `02:00:00:00:00:00`) |
| 14 | 6 | `to` | GOT_IT: the heart's sender; otherwise zeros |
| 20 | 4 | `counter` | the sender's message counter, always increasing |
| 24 | 2 | `seq` | HEART: the heart's number; GOT_IT: the number being confirmed |
| 26 | 16 | `name` | sender's name, ASCII, zero-padded |
| 42 | 8 | `tag` | first 8 bytes of HMAC-SHA256(group key, bytes 0-41) |

A receiver drops a message unless the group matches, the tag verifies with the group's key, it isn't its own, and
the counter is new for that sender. "New" is checked with a 64-message sliding window (highest counter seen plus a
bitmap), so messages arriving slightly out of order across the two routes are still accepted, but a replayed one
isn't. Each transmission gets a fresh counter. The counter survives restarts: blocks of 4,096 are reserved in flash
ahead of use.

### 7.2 Radio (ESP-NOW)

- **Addressing:** broadcast to `FF:FF:FF:FF:FF:FF`; group membership is decided by the key, not by pairing.
- **Long range:** the station runs 802.11 **BGN + LR** (Espressif's long-range mode), so it can still join ordinary
  routers. Consecutive frames **alternate** between the LR rate (250 kbps) and 1 Mbps, so a frame gets through
  whichever mode the receiver can hear. Espressif rates LR at about 2-2.5x the range of 802.11b.
- **Channel:** on Wi-Fi, the router's channel; off Wi-Fi, `LINK_CHANNEL`. Devices must share a channel to hear each
  other.
- **HELLO** every second. A device is "nearby" if any radio message from it arrived in the last 7 s.
- **Power saver (AMOLED, `POWER_SAVER`).** Listening all the time costs around 100 mA, the biggest drain on the
  battery. When the board is on battery (the AXP2101 reports no USB power), on Wi-Fi and connected to the broker, it
  switches the radio to Wi-Fi modem sleep (`WIFI_PS_MIN_MODEM`): the radio wakes for the router's beacons, about ten
  times a second, and to send. It still sends HELLOs, so the others see it as nearby, but it misses most of theirs,
  so it shows them as online. Hearts still get through: every heart is also sent through the broker, and a copy
  that arrives that way is confirmed that way. On USB, off Wi-Fi or without the broker, the radio listens all the
  time, since radio may then be the only route.

### 7.3 Internet (MQTT)

| Topic | Payload | QoS / retain | Published by |
|---|---|---|---|
| `heartlink/v2/<gid>/<device>/msg` | `LinkMsg` (50 bytes) | QoS 1 | the device `<device>` (`admin` for test hearts) |
| `heartlink/v2/<gid>/<device>/status` | `{"online":true,"name":…,"board":…,"fw":…,"id":…}` | QoS 1, **retained** | the device on connect and every 30 s; the broker, as the last will (`"online":false`) |
| `heartlink/v2/<gid>/admin/update/<board>` | `{"v":1,"id":…,"version":…,"board":…,"size":…,"sha256":…}`: a firmware update offer | QoS 1, **retained** | the admin panel |
| `heartlink/v2/<gid>/admin/firmware/<board>` | the firmware file (`.ino.bin`, up to 3 MB) | QoS 1, **retained** | the admin panel |
| `heartlink/enroll/<enroll id>` | `{"v":1,"iv":…,"ct":…}`: AES-256-GCM settings (base64) | QoS 1, **retained** | the admin panel, for an invite; cleared once used or cancelled |
| `heartlink/v2/directory` | `{"v":1,"at":…,"groups":[{"gid":…,"name":…,"devices":[{"id":…,"name":…,"board":…,"invite":…}]}]}`: names only, no keys | QoS 1, **retained** | the admin panel, on connect and after every change; read by Box Home screens |
| `heartlink/v2/<gid>/<device>/note` | `NoteMsg`: a note, or "got it", between Stickies (see [nudge-notes](https://github.com/npsquared/nudge-notes), `sticky_notes/link.h`) | QoS 1 | a Sticky (board `sticky`) |
| `heartlink/v2/activity/recent` | `{"v":1,"at":…,"entries":[…]}`: the latest 300 activity entries, newest first (see [Keeping the activity list](../heart_link_server/README.md#keeping-the-activity-list)) | QoS 1, **retained** | an activity recorder (optional), after every new entry; read once by the admin panel when it opens |
| `heartlink/v2/activity/note` | `{"v":1,"t":…,"text":…,"cls":…}`: something the admin panel did, such as "Created group …" | QoS 1 | the admin panel; read by the activity recorder |

`<device>` is the device's login. Each device subscribes to `heartlink/v2/<gid>/+/msg` and `…/+/status`. Its
client id and username are its login: its device id, or for an invited device a random `hi…` name; the status's
`id` field always carries the real device id. Keepalive 30 s, clean session. The admin panel subscribes to `heartlink/v2/+/+/…` to show everything.

**Stickies** (Seeed reTerminal Sticky, firmware in [nudge-notes](https://github.com/npsquared/nudge-notes)) join a group
with an invite code like any device, and use it to send each other notes on `…/note`. They sleep most of the time,
so each keeps a **persistent session** (clean session off, QoS 1 subscription to `heartlink/v2/<gid>/+/note`): the
broker holds the notes sent while a Sticky is away and hands them over when it next connects. The broker keeps
sessions on disk (`persistence true`), so they survive a restart of the PC, and forgets a session that hasn't
connected for 30 days. Stickies don't take part in hearts.

### 7.4 Delivering a heart to the group

```mermaid
sequenceDiagram
  autonumber
  actor U as Person
  participant A as Sender
  participant R as Radio
  participant M as Mosquitto
  participant B as Device B (nearby)
  participant C as Device C (far away)

  U->>A: tap / short BOOT press
  Note over A: sendHeart(): seq = nextSeq++<br/>expected = devices reachable now (B and C)
  par Radio, every 250 ms
    A->>R: HEART(seq), signed
    R-->>B: HEART(seq)
  and Internet, at 0 s, 1 s, 2 s
    A->>M: heartlink/v2/gid/A/msg HEART(seq)
    M-->>B: HEART(seq)
    M-->>C: HEART(seq)
  end
  Note over B,C: first copy wins: beat, "from A", chime / LED<br/>later copies (same sender + seq) ignored
  B-->>A: GOT_IT(seq, to=A) by radio
  C-->>M: GOT_IT(seq, to=A)
  M-->>A: GOT_IT(seq, to=A)
  Note over A: all expected confirmed: "All 2 got it"<br/>after 12 tries (3 s): "1 of 2 got it" or "Not delivered"
```

- **At-least-once sending, exactly-once display**, per sender: duplicates are recognised by (sender, `seq`).
- **No route switching.** Nearby, the radio copy arrives first; far away, the internet copy does.

### 7.5 Link status (top line)

```mermaid
stateDiagram-v2
  [*] --> Searching
  Searching --> Nearby: a peer heard by radio
  Searching --> Online: on the broker AND a peer's status is online
  Online --> Nearby: a peer heard by radio
  Nearby --> Online: no radio for 7 s, a peer still online
  Nearby --> Searching: no radio for 7 s, no peer online
  Online --> Searching: broker lost, or every peer offline
  Nearby: Nearby (green)
  Online: Online (blue)
  Searching: Searching (grey)
```

With one other device the line names it ("Sam nearby"); with more, it counts ("2 of 3 online"). It's display only:
hearts always go on both routes. The others counted are the devices with a status on the server (Stickies left out,
since they don't take hearts), plus any device heard by radio in the last 7 s. A device only ever heard by radio drops
out once it's out of range. The device prints the list on Serial whenever it changes ("Others in the group: …").

### 7.6 Wi-Fi management

```mermaid
stateDiagram-v2
  direction LR
  [*] --> Scan
  Scan --> Connected: joined
  Scan --> NoNetwork: none in range
  NoNetwork --> Scan: after 20 s
  Connected --> Scan: network lost
  NoNetwork: No known network
```

`WiFiMulti` joins the strongest stored network in range. When that network goes away, the Wi-Fi task scans again
and joins another, with no restart. Arduino's built-in auto-reconnect is **off**: it only retries the network that
disappeared and keeps the driver too busy to scan, so a device couldn't move from home Wi-Fi to a hotspot without a
restart. While the Setup page is open, the Wi-Fi task pauses.

### 7.7 Firmware updates over the internet

```mermaid
sequenceDiagram
  autonumber
  actor A as You (admin)
  participant P as Admin panel
  participant M as Mosquitto
  participant D as Device (2.4.0 or later)

  A->>P: Update firmware: pick heart_link_amoled.ino.bin
  P->>P: check it's an ESP32-S3 app, read board + version from its HLFW marker, SHA-256
  P->>M: retained .../admin/firmware/amoled (the file)
  P->>M: retained .../admin/update/amoled (offer: id, version, size, sha256)
  M-->>D: the offer (on connect, or straight away)
  Note over D: a version it isn't running, not an offer that failed before
  D->>M: subscribe .../admin/firmware/amoled
  M-->>D: the file, in 4 KB pieces
  Note over D: each piece straight to the spare app partition<br/>checks size, SHA-256, its own HLFW marker, image validity
  D->>D: note the trial in flash, switch partitions, restart
  D->>M: connects: the new version is kept ("Updated from …" in its status)
```

- **Who can push.** Only the admin account may publish under `heartlink/v2/<gid>/admin/`; a device's role only lets
  it publish under its own login. The device reaches the broker over TLS and trusts only your CA, and it checks
  the file against the SHA-256 in the offer, so neither can be swapped on the way.
- **Rollback.** Before restarting, the device stores the offer id, both versions and the old partition (`otatry`).
  The new version must reach the broker within 10 minutes and start at most 3 times without doing so; otherwise it
  switches back to the old partition. The old version then records the offer as bad (`otabad`) and won't take it
  again, so pushing the same file again (a new offer id) tries once more. The Arduino core's own rollback check
  is deferred (`verifyRollbackLater`) so the boot loader, where it supports rollback, agrees.
- **Progress** goes in the device's status as `"update"`, e.g. `Downloading 2.4.1: 40%`, which the panel shows.
- **Settings survive**: they're in the `nvs` partition, which neither an update nor a USB upload with the same
  partition scheme touches.
- An offer is per group and per board, so a new version can be tried on one group first. Offering an older
  version than a device runs is allowed (it's how to go back on purpose), and the panel marks it.

## 8. Server and admin panel (Windows)

```mermaid
flowchart LR
  subgraph SCRIPTS["heart_link_server/ (run as Administrator)"]
    direction TB
    SETUP["setup-server.ps1"]
    LAUNCH["admin-panel.ps1 -Install"]
    DUCK["duckdns-updater.ps1"]
  end

  subgraph PC["Windows PC"]
    direction TB
    SVC["Mosquitto service<br/>:8883 TLS 1.2+ (devices)<br/>:8884 websocket, 127.0.0.1 (panel)<br/>dynamic-security plugin"]
    TASKP["Task: Heart Link admin panel<br/>at start-up, as SYSTEM"]
    WEB["http://localhost:8899<br/>serves admin/, token per start"]
    LNK["Desktop / Start menu shortcut<br/>Heart Link Admin"]
    BROWSER["Admin panel in Edge / Chrome"]
    T1["Task: DuckDNS update, 5 min"]
  end

  subgraph DATA["C:\ProgramData\HeartLink (Administrators + SYSTEM)"]
    direction TB
    CA["ca.key / ca.crt, server.key / server.crt"]
    DYN["dynamic-security.json<br/>groups, devices, roles, hashed passwords"]
    ADM["dynsec-admin-password.txt, enroll-password.txt<br/>server.json, logs folder (activity logs)"]
  end

  HDR["heartlink_server.h<br/>in the sketch folder (git-ignored)"]

  SETUP -- "certificates, config, admin password" --> DATA
  SETUP -- "config, start" --> SVC
  SETUP -- "address, CA, invite login" --> HDR
  DUCK -- "creates" --> T1
  LAUNCH -- "copies the panel, creates" --> TASKP
  LAUNCH -- "creates" --> LNK
  TASKP -- "runs" --> WEB
  LNK -- "opens, with the token" --> BROWSER
  WEB -- "page + config.json" --> BROWSER
  BROWSER -- "dynsec commands, live topics" --> SVC
  SVC -- "reads / saves" --> DATA
```

- **No extra software.** Mosquitto 2.1's built-in websockets don't serve files, so `admin-panel.ps1` serves the
  panel's static files with .NET's `HttpListener` on `localhost` (a secure context, which Web Serial needs). All
  logic runs in the page, which talks to Mosquitto directly; the MQTT client (mqtt.js 5.10.4, MIT) is vendored.
- **Always on.** `admin-panel.ps1 -Install` copies the panel to `C:\ProgramData\HeartLink\panel` (only
  administrators can change it, which matters because it runs as SYSTEM) and registers a scheduled task that serves
  it from start-up, with no time limit and a restart if it stops. Without installing, `admin-panel.ps1` serves it
  while its window is open.
- **The panel gets the admin password** from `config.json`, served only with a random token in the page's link. The
  token is new each time the server starts; the background server writes it to `panel\launch\token.txt`, which the
  installing user can read (without elevation), so the shortcut opens the right link. Other programs and users can't
  fetch the config without the token, requests from other machines are refused, and `config.json` is re-read on
  each request, so re-running `setup-server.ps1` needs no restart.
- **The broker is the database.** Groups, devices and passwords live in the dynamic-security plugin; the panel
  manages them with JSON commands on `$CONTROL/dynamic-security/v1`. On first start, the plugin creates its file with
  an `admin` account from `dynsec-admin-password.txt`. On connect, the panel makes sure of three things: a
  `heartlink-admin` role so the admin may publish test hearts and invites; a `heartlink-enroll` role
  (`subscribePattern heartlink/enroll/%c`); and the `heartlink-enroll` client, with the password from
  `enroll-password.txt` (its hash is noted on the client, so the password is only reset when the file changed).
  It also makes the view-only `heartlink-viewer` role (`subscribePattern` on `heartlink/v2/+/+/status`,
  `heartlink/v2/+/+/msg` and `heartlink/v2/directory`) and client, with the password from `viewer-password.txt`
  (made by `admin-panel.ps1` the first time it's needed), the same way.
- **Box Home screens** (Esp32Display repo) show the panel's groups, status and activity from anywhere, through the
  devices' TLS port 8883 with the `heartlink-viewer` login. The panel's **Box display** dialog sends them the
  server address, CA and that login (a POST to the box's `/heartlink` page, checked against its update code).
- **Lessons from deployment** (handled by `setup-server.ps1`):
  - Mosquitto on Windows creates files readable only by the account that made them (`mosquitto_fopen` with
    `restrict_read`). The service runs as SYSTEM, so files the script makes must inherit the folder's permissions,
    and the log is pre-created so administrators can read it.
  - Services only see new machine-wide environment variables after a reboot, so the service gets its own
    `MOSQUITTO_DIR`.
  - If the PC runs a VPN client, the DuckDNS update must not go through the VPN.

## 9. Security model

| Asset / threat | Control |
|---|---|
| Another group reading or sending hearts | Broker role per group: subscribe `heartlink/v2/<gid>/#`, publish `heartlink/v2/<gid>/%u/#` only. Every message is also signed with the group's key and checked by every receiver. Tested: a device's posts into another group, or as another device, are dropped |
| Spoofed or replayed radio hearts nearby | HMAC-SHA256 tag (truncated to 64 bits) with the group key, and a per-sender counter with a 64-message replay window |
| Someone pushing their own firmware | Only the admin account may publish update offers and files; devices accept them only over TLS from a server with your CA, check the SHA-256 from the offer and their own board marker, and go back to the old version if the new one can't reach the server. Anyone with the admin password (or `ca.key`) could push firmware, so keep the server PC secure |
| A stolen or lost device | Remove it in the panel: its login is deleted and it's disconnected. It still holds the group key, so within radio range it could still sign hearts for that group; for full revocation, make a new group (new key) and add the remaining devices |
| Eavesdropping on the internet route | TLS 1.2+ on port 8883 only |
| A fake server | Devices trust only the private CA. The common-name check is skipped on purpose (a home device may use the PC's local address), which is safe only while `ca.key` stays private |
| Strangers using the broker | `allow_anonymous false`; per-device 24-character random passwords; default dynsec access denies everything not granted |
| The admin interface | Websocket listener bound to 127.0.0.1; admin password in an admin-only folder; the panel page gets it only through a one-time token |
| A lost Box Home screen (view-only login) | It can only subscribe to status, messages and the directory: names and who's online, never keys, invite codes or firmware. It can't publish anything. Change `viewer-password.txt` to lock it out |
| Secrets in git | Nothing personal is in the repo; device settings live in device flash, server secrets in `C:\ProgramData\HeartLink`. `heartlink_server.h` (server address, CA, invite login) is generated into the sketch folders and git-ignored |
| Someone with a sketch build (the invite login) | It can only subscribe to `heartlink/enroll/<its own client id>`. To find an invite it must guess a 60-bit code; to read one it needs the code (PBKDF2, 10 000 rounds, then AES-256-GCM). It can't publish anything |
| A lost or intercepted gift card | Its code is one-use: cancel it in the panel before it's used. Once used, the settings are deleted from the broker and the code is worthless |
| The Setup page | WPA2 network with a per-device 8-digit password shown only on the device's screen; open for 10 minutes at a time |

## 10. Failure modes

| Failure | What people see | Behaviour / recovery |
|---|---|---|
| Devices out of radio range | Blue **online** | Hearts go through the broker |
| Server PC off, or broker down | **Searching** when apart; **nearby** still works together | esp-mqtt reconnects about every 10 s once the broker is back |
| A device's Wi-Fi drops | Briefly grey, then blue again | `wifiTask` rescans and joins another stored network within about 10-30 s |
| No stored Wi-Fi in range | Grey; radio still works on `LINK_CHANNEL` | Rescans every 20 s; hold BOOT 5 s to add a network |
| Home IP address changes | Internet route fails until DuckDNS catches up | The updater refreshes the name every 5 min |
| A device loses power | Shown offline about 45 s later | The broker publishes its last will |
| An AMOLED on battery, next to another device | Blue **online** on the AMOLED, instead of green **nearby** | Its power saver lets the radio doze; hearts go through the broker. Plug in USB, or set `POWER_SAVER` to `false` |
| Some group members unreachable | **2 of 3 got it** | Partial delivery is reported; no offline queue |
| Nobody confirms within 3 s | **Not delivered** | Tap again |
| Router can't do NAT loopback | A home device never connects | Add it again with the PC's local address under "Server address" |
| Device set up for the wrong group | It joins the wrong group | Add it to the right group: it's moved |
| Invite code mistyped, used or cancelled | **Code not found** | Hold BOOT 5 s and type it again; check the group in the panel |
| Server unreachable while joining | **Can't connect**, with the reason: server name not found (and the name), no answer, not my server (certificate), login refused | Keeps retrying; joins once the cause is fixed. The reason comes from esp-mqtt's error event (esp-tls error code, certificate check, CONNACK code), and is also printed to the Serial Monitor with what to check; a set-up device prints it too (`Internet: can't connect to …`) |
| Sketch built without `heartlink_server.h` | **Not set up yet** (no setup screen) | Run `setup-server.ps1` and upload again, or set it up over USB |

## 11. Known limitations and future work

- **No store-and-forward for hearts.** A heart sent while a device is offline is lost. The Stickies' notes already
  use a persistent session (section 7.3); the same plus a "you missed N hearts" screen would fix that for hearts.
- **Group-key revocation.** Removing a device revokes its server login, but not its knowledge of the group key.
  Key rotation would need every remaining device to be set up again; a panel action for that is possible.
- **Shared radio channel.** Devices on different Wi-Fi networks can't hear each other's radio (the internet route
  still works).
- **Single home-hosted broker.** Its availability is the PC's. A small always-on device could take it over with the
  same config and dynamic-security file.
- **Invites don't expire.** An unused code works until it's cancelled in the panel. An expiry date on the client
  is a small addition.
- **The server address is compiled into the sketch** for invites. If it changes, re-upload, or set devices up over
  USB.
- **Renaming a device** means adding it again (its name is stored on the device and carried in its messages).
- **Firmware builds aren't in CI.** The drawing code is checked with `tools/preview`, and the link code was tested on
  a PC against a fake runtime. A CI job running `arduino-cli compile` for the sketch would catch core updates
  breaking it.
