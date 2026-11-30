# Heart Link: system design

Heart Link is a two-device "thinking of you" messenger. A tap on one board makes a heart beat on the other, with a
chime, wherever the two boards are. This document describes the whole system end to end: hardware, firmware,
the wireless protocol, the self-hosted message server, security, and how it behaves when parts fail.

| | |
|---|---|
| **Devices** | Waveshare ESP32-S3-LCD-1.47 ("stick"), Waveshare ESP32-S3-Touch-AMOLED-1.8 ("AMOLED") |
| **Firmware** | [`heart_link_stick/`](../heart_link_stick/heart_link_stick.ino), [`heart_link_amoled/`](../heart_link_amoled/heart_link_amoled.ino) (Arduino, arduino-esp32 3.x / ESP-IDF 5.x) |
| **Server** | Mosquitto 2.x MQTT broker on a home Windows PC, set up by [`heart_link_server/`](../heart_link_server/README.md) |
| **Transports** | ESP-NOW (direct radio, long-range mode) **and** MQTT over TLS (internet), used at the same time |

## 1. Goals and constraints

| Goal | How the design meets it |
|---|---|
| Works when the boards are together, with no internet | Direct ESP-NOW broadcast between the boards; no router or server involved |
| Works when the boards are in different homes | Each board joins its local Wi-Fi and connects to a broker on the home PC |
| Fastest route always wins, with no switching logic | Every message is sent on **both** routes; the receiver de-duplicates by sequence number |
| Private: no third-party cloud holds the traffic | Self-hosted Mosquitto; DuckDNS only maps a name to the home IP address |
| Secure over the internet | TLS 1.2+ with a private certificate authority, password login, topic ACL, no anonymous access |
| Cheap and simple to run | Two small boards, one free broker, two PowerShell scripts; no accounts other than DuckDNS |
| Visible "it worked" feedback | Delivery confirmation (GOT_IT) shown as **Delivered** / **Not delivered** |

## 2. System context

```mermaid
flowchart LR
  subgraph HOME_B["Home B, or a phone hotspot"]
    direction TB
    STICK["Stick<br/>ESP32-S3-LCD-1.47<br/>LCD, RGB LED, BOOT"]
    RB["Home B router<br/>or phone hotspot"]
  end

  subgraph CLOUD["Internet"]
    direction TB
    NET(("Internet"))
    DDNS["DuckDNS<br/>yourname.duckdns.org"]
  end

  subgraph HOME_A["Home A (server home)"]
    direction TB
    RA["Home A router<br/>port forward TCP 8883"]
    PC["Windows PC<br/>Mosquitto broker :8883 TLS<br/>DuckDNS updater task"]
    AMOLED["AMOLED board<br/>ESP32-S3-Touch-AMOLED-1.8<br/>touch, speaker, BOOT"]
  end

  STICK == "Wi-Fi" ==> RB
  RB == "MQTT / TLS" ==> NET
  NET == "home A public IP, :8883" ==> RA
  RA == "forward" ==> PC
  AMOLED == "Wi-Fi, MQTT / TLS" ==> RA
  PC -. "update the name every 5 min" .-> DDNS
  RB -. "look up the name" .-> DDNS
  STICK <-. "ESP-NOW broadcast, when in radio range" .-> AMOLED
```

Thick arrows are the internet route (MQTT over TLS, client to broker). Dotted arrows are the direct radio link and
the DuckDNS name updates and lookups.

The two routes:

- **Direct radio (ESP-NOW).** Used when the boards are within radio range. It needs no network at all.
- **Internet (MQTT).** Each board is an MQTT client of the broker on the home-A PC. The board in home A reaches the
  broker through the router, using the DuckDNS name (NAT loopback) or, if the router can't do that, the PC's local
  address. The board elsewhere reaches it through home A's public IP address, which the DuckDNS name points to,
  and the router's port forward.

## 3. Hardware

```mermaid
flowchart TB
  subgraph AM["AMOLED board"]
    direction LR
    S3A["ESP32-S3<br/>16 MB flash, 8 MB PSRAM"]
    DISP["368x448 AMOLED<br/>SH8601 (v1) or CO5300 (v2)"]
    TOUCH["Touch: FT3168 (v1, 0x38)<br/>or CST820 (v2, 0x15)"]
    EXP["TCA9554 IO expander 0x20<br/>screen and touch resets"]
    CODEC["ES8311 audio codec 0x18"]
    AMP["Speaker amplifier<br/>enable: GPIO 46"]
    BOOTA["BOOT button<br/>GPIO 0"]
    S3A -- "QSPI: CS 12, CLK 11, D0-D3 4-7" --> DISP
    S3A -- "I2C: SDA 15, SCL 14" --- TOUCH
    S3A -- "I2C" --- EXP
    S3A -- "I2C (control)" --- CODEC
    S3A -- "I2S: MCLK 16, BCLK 9, WS 45, DOUT 8" --> CODEC
    CODEC --> AMP
    BOOTA --> S3A
  end

  subgraph ST["Stick"]
    direction LR
    S3B["ESP32-S3R8<br/>16 MB flash, 8 MB PSRAM"]
    LCD["172x320 IPS LCD<br/>ST7789, column offset 34"]
    LED["WS2812 RGB LED<br/>GPIO 38"]
    BL["Backlight PWM<br/>GPIO 48"]
    BOOTB["BOOT button<br/>GPIO 0 (left edge)"]
    S3B -- "SPI: MOSI 45, SCLK 40, CS 42, DC 41, RST 39" --> LCD
    S3B --> LED
    S3B --> BL
    BOOTB --> S3B
  end
```

The AMOLED sketch detects the board version at start-up by probing the touch controller's I2C address. 0x38 means
the original board (SH8601 screen); 0x15 means V2 (CO5300 screen, column offset 16). `BOARD_VERSION` overrides this.

## 4. Firmware architecture

Both sketches share one structure. The **LINK section** (radio, Wi-Fi, MQTT, delivery) is byte-for-byte identical
in the two `.ino` files and must be kept that way. Everything else is per-board UI.

```mermaid
flowchart TB
  subgraph CORE1["Core 1: Arduino loop(), about 30 fps"]
    direction TB
    INPUT["Input<br/>AMOLED: touch poll every 20 ms, BOOT<br/>Stick: BOOT (debounced)"]
    LU["linkUpdate()<br/>drain inbox, de-duplicate,<br/>retries, HELLO, re-announce"]
    VIEW["Build View<br/>status, beat, flash, ring, sparks, footer"]
    DRAW["drawView() to PSRAM canvas,<br/>then flush() to the screen"]
    POWER["Dim / off timers<br/>AMOLED: brightness, pixel shift<br/>Stick: backlight PWM, LED"]
    INPUT --> LU --> VIEW --> DRAW --> POWER
  end

  subgraph CORE0["Background tasks (core 0; the esp-mqtt task may run on either core)"]
    direction TB
    WIFIDRV["Wi-Fi driver<br/>ESP-NOW receive callback"]
    MQTTTASK["esp-mqtt client task<br/>TLS, auto-reconnect, subscriptions"]
    CHIME["chimeLoop (prio 2, AMOLED only)<br/>plays a precomputed 1.4 s chime over I2S"]
    WIFITASK["wifiTask (prio 1)<br/>WiFiMulti: join the strongest known network,<br/>switch networks when one drops"]
  end

  Q[("inbox queue<br/>16 x {LinkMsg, route}")]
  WIFIDRV -- "VIA_RADIO" --> Q
  MQTTTASK -- "VIA_INTERNET" --> Q
  Q --> LU
  LU -- "esp_now_send (broadcast)" --> WIFIDRV
  LU -- "esp_mqtt_client_enqueue<br/>(never blocks loop)" --> MQTTTASK
  LU -- "heart arrived:<br/>xTaskNotifyGive" --> CHIME
```

Design choices:

- **Nothing slow runs on the UI core.** Network scans (several seconds), TLS handshakes and audio all run on core 0.
  Messages reach `loop()` through a FreeRTOS queue, and `loop()` sends with non-blocking calls, so the animation
  never pauses.
- **The scene is pure.** `drawView()` takes a `View` struct and draws one frame, with no timing or I/O. Because of
  that, `tools/preview` can compile the drawing code on a PC and render screenshots without a board.
- **The audio is precomputed.** The chime (16 kHz, 22,400 samples, about 45 KB) is synthesised once in `setup()`.
  Synthesising it during playback with large-argument `sinf()` was too slow, and the I2S underruns sounded like
  distortion.
- **Full-frame double buffering.** Each frame is drawn into a PSRAM canvas, then sent to the screen in one go: about
  330 KB per frame on the AMOLED, 110 KB on the stick. This removes flicker.

## 5. Protocol

### 5.1 Message format (both routes)

Every message is the same 7-byte packed struct, sent as an ESP-NOW payload or as an MQTT binary payload:

| Field | Type | Meaning |
|---|---|---|
| `magic` | `uint32` | `0x48524C01 ^ LINK_CODE`: "HRL", version 1, mixed with the pair's code. Messages with the wrong magic are dropped. |
| `kind` | `uint8` | `1` HELLO, `2` HEART, `3` GOT_IT |
| `seq` | `uint16` | Heart number. Starts at a random value on each boot, so a restarted board's hearts aren't taken as repeats. |

### 5.2 Radio (ESP-NOW)

- **Addressing:** broadcast to `FF:FF:FF:FF:FF:FF`. There's no pairing; boards with the same `LINK_CODE` accept each
  other.
- **Long range:** the station runs 802.11 **BGN + LR** (Espressif's long-range mode), so it can still join ordinary
  routers. Consecutive frames **alternate** between the LR rate (250 kbps) and 1 Mbps, through
  `esp_now_set_peer_rate_config`, so a frame gets through whichever mode the other board can hear. Espressif rates
  LR at about 2-2.5x the range of 802.11b.
- **Channel:** the peer uses channel 0, meaning "the current channel". On Wi-Fi, that's the router's channel; off
  Wi-Fi, it's `LINK_CHANNEL`. **Both boards must be on the same channel to hear each other**: on the same Wi-Fi, or
  both off Wi-Fi.
- **HELLO** every 1 s. A board is "nearby" if it heard any radio message in the last 7 s.

### 5.3 Internet (MQTT)

| Topic | Payload | QoS / retain | Published by |
|---|---|---|---|
| `heartlink/<LINK_CODE>/<board>/msg` | `LinkMsg` (7 bytes) | QoS 1 | the board named `<board>` |
| `heartlink/<LINK_CODE>/<board>/status` | `online` / `offline` | QoS 1, **retained** | the board on connect and every 30 s (`online`); the broker, as the last will (`offline`) |

- `<board>` is `stick` or `amoled` (`MY_NAME` / `PARTNER_NAME`). Each board subscribes to the **other** board's
  `msg` and `status` topics.
- **Client id:** `heartlink-<board>-<LINK_CODE>`. Keepalive 30 s, so the broker publishes the last will about 45 s
  after a board vanishes. Clean session: no offline queueing.
- **The 30-second re-announcement** fixes a retained `offline` that can be left behind when a board's old
  connection drops after its new one has said `online`, for example when leaving home Wi-Fi for a hotspot.

### 5.4 Delivering a heart

```mermaid
sequenceDiagram
  autonumber
  actor U as Person (tap / BOOT)
  participant A as Sender board
  participant R as Radio (ESP-NOW)
  participant M as Mosquitto
  participant B as Receiver board

  U->>A: tap or press
  Note over A: sendHeart(): seq = nextSeq++<br/>feedback: beat, flash, ring, sparks
  par Radio, every 250 ms (alternating LR / 1 Mbps)
    A->>R: HEART(seq)
    R-->>B: HEART(seq), if in range
  and Internet, at 0 s, 1 s and 2 s
    A->>M: publish heartlink/…/<sender>/msg HEART(seq)
    M-->>B: HEART(seq)
  end
  Note over B: first copy wins: beat for 6 s, blink message,<br/>chime (AMOLED), LED (stick)<br/>later copies: same seq, ignored
  B-->>A: GOT_IT(seq), back on the route each copy came by
  Note over A: first GOT_IT: "Delivered"<br/>no GOT_IT after 12 tries (3 s): "Not delivered"
```

Properties:

- **At-least-once sending, exactly-once display.** Retries plus two routes make loss unlikely. The `seq` check
  (`lastHeartSeq`) makes duplicates harmless. Every copy is still confirmed, so the sender stops quickly.
- **No route switching.** Nearby, the radio copy arrives in milliseconds and wins. Far apart, the radio copies are
  lost and the internet copy wins. Coming back into range needs no state change.

### 5.5 Link status (top line)

```mermaid
stateDiagram-v2
  [*] --> Searching
  Searching --> Nearby: radio message heard
  Searching --> Online: connected to broker AND partner status "online"
  Online --> Nearby: radio message heard
  Nearby --> Online: no radio for 7 s, broker and partner online
  Nearby --> Searching: no radio for 7 s, internet route down
  Online --> Searching: broker lost, or partner "offline"
  Nearby: Nearby (green)
  Online: Online (blue)
  Searching: Searching (grey)
```

The status is **display only**. Hearts are always sent on both routes, whatever it shows.

### 5.6 Wi-Fi management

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

- **Scan:** `WiFi.disconnect()` stops any half-finished attempt. Then `WiFiMulti` scans and joins the strongest network
  listed in `WIFI_NETWORKS`.
- **Connected:** the connection is checked every 3 s.
- **No known network:** the radio goes back to `LINK_CHANNEL`, so a board that isn't on Wi-Fi can still hear it, and
  the board scans again after 20 s.

Arduino's built-in auto-reconnect is **turned off**. It retries only the network that disappeared, and keeps the
driver too busy to scan for others, so a board couldn't move from home Wi-Fi to a hotspot without a restart.

## 6. Server (Windows)

```mermaid
flowchart LR
  subgraph SCRIPTS["heart_link_server/ (run as Administrator)"]
    direction TB
    SETUP["setup-server.ps1"]
    DUCK["duckdns-updater.ps1"]
  end

  subgraph PC["Windows PC, always running"]
    direction TB
    SVC["Mosquitto service (LocalSystem)<br/>listener 8883, TLS 1.2+<br/>allow_anonymous false"]
    FW["Firewall rule<br/>inbound TCP 8883"]
    T1["Task: Heart Link DuckDNS update<br/>every 5 min"]
    T2["Task: Heart Link UPnP forward<br/>every 30 min (optional)"]
  end

  subgraph DATA["C:\ProgramData\HeartLink<br/>Administrators + SYSTEM only"]
    direction TB
    CA["ca.key / ca.crt<br/>private CA, 20 years"]
    SRV["server.key / server.crt<br/>10 years"]
    PW["passwords.txt (hashed)<br/>board-password.txt"]
    ACL["acl.txt<br/>heartlink may use heartlink/#"]
    LOG["mosquitto.log"]
  end

  SECRETS["secrets.h, both sketches<br/>Wi-Fi list, host, password, CA cert"]

  SETUP -- "certificates, password, ACL" --> DATA
  SETUP -- "config, start" --> SVC
  SETUP --> FW
  SETUP -. "with -UPnP" .-> T2
  SETUP -- "writes" --> SECRETS
  DUCK -- "creates" --> T1
  SVC -- "reads, logs" --> DATA
```

- **`setup-server.ps1`** is idempotent. It keeps the CA and the board password on re-runs, so boards that are
  already set up keep working. `-NewCertificateAuthority` rotates both.
- **Lessons from deployment** (all handled by the script now):
  - `mosquitto_passwd` on Windows creates the password file readable only by the user who ran it. The service runs
    as SYSTEM, so it couldn't read it, and stopped silently. Fix: `icacls /reset` after creating the file.
  - Mosquitto also creates its log SYSTEM-only. The script pre-creates the log so administrators can read it.
  - The service finds `mosquitto.conf` through `MOSQUITTO_DIR`. After a fresh install, services don't see that
    machine-wide variable until a reboot, so the script also sets it on the service itself.
  - If the PC runs a VPN client, the DuckDNS update must **not** go through the VPN. DuckDNS records the address the
    request comes from.

## 7. Security model

| Asset / threat | Control |
|---|---|
| Eavesdropping on the internet route | TLS 1.2+ on port 8883 only; there's no plaintext listener |
| A fake server | Boards trust only the private CA (`MQTT_CA_CERT`). The common-name check is skipped on purpose, so a home board can use the PC's LAN IP. That's safe only because no other certificate is signed by this CA, so `ca.key` must stay private. |
| Strangers using the broker | `allow_anonymous false`, a 24-character random password, and an ACL limiting the user to `heartlink/#` |
| Secrets in git | `secrets.h` is git-ignored; certificates and keys live in `C:\ProgramData\HeartLink` (admin-only ACL) |
| Spoofed radio hearts nearby | **Not protected.** ESP-NOW broadcasts are unencrypted, and `LINK_CODE` is a filter, not a secret. Someone within radio range who knows the code could send hearts. That's acceptable for this use. |
| Exposure of the home PC | One TCP port, forwarded only to Mosquitto. Keep Mosquitto up to date. |

## 8. Failure modes

| Failure | What the user sees | Behaviour / recovery |
|---|---|---|
| Boards out of radio range | Blue **online** | Hearts go through the broker |
| Home-A PC off, or broker down | **Searching** when apart; **nearby** still works together | esp-mqtt reconnects about every 10 s once the broker is back |
| Board's Wi-Fi drops | Briefly grey, then blue again | `wifiTask` rescans and joins another known network within about 10-30 s |
| No known Wi-Fi in range | Grey; radio still works on `LINK_CHANNEL` | Rescans every 20 s |
| Home IP address changes | Internet route fails until DuckDNS catches up | The updater refreshes the name every 5 min |
| Partner board loses power | Partner shown offline about 45 s later | The broker publishes the last will (`offline`, retained) |
| Stale retained `offline` | Grey, although both boards are connected | Corrected by the 30 s re-announcement |
| Heart not confirmed in 3 s | **Not delivered** / **Didn't arrive** | The user can tap again; there's no offline queue |
| Router can't do NAT loopback | The home board never connects | Set its `MQTT_HOST` to the PC's LAN IP |

## 9. Known limitations and future work

- **No store-and-forward.** A heart sent while the partner is offline is lost. A persistent session
  (`disable_clean_session`) plus a "you missed N hearts" screen would fix that.
- **The direct radio needs a shared channel.** Boards on different Wi-Fi networks can't hear each other's radio
  (the internet route still works). Listing both homes' networks on both boards avoids this in practice.
- **Single home-hosted broker.** Its availability is the PC's. A small always-on device, such as a Raspberry Pi,
  could take this over with the same config.
- **No radio authentication.** ESP-NOW encryption with per-pair keys, or an HMAC over `LinkMsg`, would stop local
  spoofing.
- **Untested at the firmware build level in CI.** Drawing code is checked with `tools/preview`. A CI job running
  `arduino-cli compile` for both sketches would catch API breakage on core updates.
