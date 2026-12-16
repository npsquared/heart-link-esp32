# Heart Link

A "thinking of you" messenger for small touchscreen devices. Tap the heart on one device, and every other device in
its group beats, blinks a message with your name and plays a little chime, wherever the devices are. Groups are
private to each other, a group can have any number of devices, and a group can be given away as a gift.

Built for the Waveshare [ESP32-S3-Touch-AMOLED-1.8](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.8): an
ESP32-S3 with a 1.8" 368×448 AMOLED touchscreen, speaker and battery charger.

![Heart Link on the AMOLED board](heart_link_amoled/preview.png)

| Folder | What it is |
|---|---|
| [`heart_link_amoled/`](heart_link_amoled/heart_link_amoled.ino) | The sketch for each device (Arduino). |
| [`heart_link_server/`](heart_link_server/README.md) | Your own server (Mosquitto on a Windows PC) and the browser-based admin panel where you manage groups, devices and invite codes. |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | The system design: devices, radio, server, protocol, security, and how it behaves when parts fail. |
| [`docs/WITHOUT-YOUR-OWN-SERVER.md`](docs/WITHOUT-YOUR-OWN-SERVER.md) | Using a hosted MQTT broker instead of running Mosquitto yourself. |
| [`tools/preview/`](tools/preview/preview.sh) | Renders the sketch's screens to a PNG on your computer, without the board. |
| [`tools/fonts/`](tools/fonts/make_fonts.py) | Makes the smooth screen font (`heart_link_amoled/smooth_fonts.h`) from the Inter typeface. |

An older Heart Link sketch for the ESP32-S3-LCD-1.47 ("stick") speaks the same protocol and works with this
server. It lives in [Esp32Display](https://github.com/npsquared/Esp32Display).

## Setting up the Arduino IDE (one time)

1. Install [Arduino IDE 2](https://www.arduino.cc/en/software).
2. **Boards Manager** (left sidebar) → search `esp32` → install **esp32 by Espressif Systems**
   (version 3.0.2 or newer). Not "Arduino ESP32 Boards".
3. **Library Manager** → install:
   - **GFX Library for Arduino** by Moon On Our Nation, **1.6.4 or newer** (for the screen drivers)
   - **ArduinoJson** by Benoit Blanchon, version 7
4. Plug the board in, then pick the board explicitly: board dropdown → **Select other board and port…** →
   search `ESP32S3 Dev` → choose **ESP32S3 Dev Module** and your port (COM*n* on Windows,
   `/dev/cu.usbmodem…` on Mac, `/dev/ttyACM0` on Linux).
   - The IDE may auto-detect the board as "ESP32-S3 Dev Board". That's only a generic label, and the
     settings below won't appear until you select **ESP32S3 Dev Module**.
5. In the **Tools** menu, set:

   | Setting | Value | Why |
   |---|---|---|
   | USB CDC On Boot | Enabled | `Serial.println` output goes over USB to the Serial Monitor |
   | Flash Size | 16MB (128Mb) | Matches the board's storage chip |
   | PSRAM | OPI PSRAM | The frame for the screen only fits in the extra 8MB of RAM |
   | Partition Scheme | 16M Flash (3MB APP/9.9MB FATFS) | With Wi-Fi, encryption, the server connection and the Setup page, the sketch is bigger than the default layout allows |

Then open `heart_link_amoled/heart_link_amoled.ino` and click **Upload** (→). Logs appear in
**Tools → Serial Monitor** at 115200 baud. With two boards plugged in, each shows up as its own port, so check the
port before each upload. You don't need any of the libraries from Waveshare's repo.

## Setting it up

1. **Server and admin panel**, once, on your Windows PC: follow
   **[heart_link_server/README.md](heart_link_server/README.md)**.

   Don't want to run a server? Devices can use a hosted MQTT broker instead, set up by hand over USB, without the
   admin panel or invite codes: see **[Heart Link without your own server](docs/WITHOUT-YOUR-OWN-SERVER.md)**, which
   replaces these steps.
2. **Upload** [`heart_link_amoled`](heart_link_amoled/heart_link_amoled.ino) to each device. It's the same sketch
   for every device: nothing personal is compiled in. The server set-up writes `heartlink_server.h` (your server's
   address and certificate) into the sketch folder, and the sketch includes it; git ignores it. Running Mosquitto somewhere else? Copy
   [`heartlink_server.example.h`](heart_link_amoled/heartlink_server.example.h) to `heartlink_server.h` and fill it in.
   A new device shows its **Set me up** screen.
3. **Put each device in a group**, in the admin panel, one of two ways:
   - **Add device**, over USB, for devices you keep: it gets a name (shown on the others), its group's secret key
     and its own login for your server. You can preload your Wi-Fi networks too.
   - **Invite devices**, for devices you give away, without plugging them in: the panel makes an **invite code**
     for each one, on a card to print and put in the box. The new owner scans the **QR code** on the device's
     screen with their phone to join its setup Wi-Fi, then picks their home Wi-Fi and types the code. The device
     collects its settings from your server, and joins the group.

## Using it

- **Send a heart:** tap the heart on the screen, or press **BOOT** briefly. Only touches on or near the heart count,
  so fingers at the edges of the screen, where you hold the device, don't send one. Your heart beats once and
  lights up, with a ring and floating hearts, and it goes to everyone in the group. The bottom line then says
  **Delivered**, **All 3 got it**, **2 of 3 got it**, or **Not delivered**.
- **When a heart arrives:** the heart beats for 6 seconds, the message blinks with **from <name>** under it, and
  the speaker plays a little music-box chime (C-E-G, even with the screen off).
- **Heartfaces:** pick how your heart looks on the Setup page (hold **BOOT** 5 s): the classic red heart, or one
  of 17 others, from Cutie, Lovestruck and Too cool to Starry night, Love bug, Angel, Santa hat and Pumpkin. Your
  face shows on your device, and when you send a heart, the others' hearts flip over to your face for 4 seconds,
  then back to their own. Older devices (and the stick) show the classic heart and send it.
- **Mute (AMOLED):** press **PWR**, the other side button, briefly to mute or unmute the chime. The screen says
  **Sound off** or **Sound on**, and while muted the top bar shows a crossed-out speaker next to the battery. The
  device remembers it after a restart. Hearts still arrive and beat, just silently. On a dark screen the first press
  only wakes it. Holding PWR for 6 seconds still switches the device off.
- **Top bar:** on the left, the Wi-Fi network the device is on, with signal bars (or **No Wi-Fi**); on the right,
  the battery level, red at 20% or less, with a lightning bolt while charging. Without a battery it says **USB**.
  The level comes from the board's AXP2101 power chip.
- **Status line:** **nearby** (green: another device is in radio range), **online** (blue: reachable through your
  server) or **searching** (grey). On battery, it usually says **online** even next to another device: see
  [Battery life](#battery-life). With one other device it shows its name, for example "Sam nearby"; with more,
  counts, for example "2 of 3 online".
- **Setup page:** hold **BOOT** for 5 seconds to open the Setup page again (moving house, new router,
  adding a phone hotspot, a new heartface, or a new group). The screen shows a QR code: point a phone's camera at it to join the device's setup
  Wi-Fi, and the page opens. It lists the networks the device knows (up to 6): **Add** new ones, **Remove** old
  ones, then tap **Done**, and the device restarts and joins whichever is in range. Nothing else is lost: its name,
  group and server login stay as they were.
- **Join a group (or rejoin one):** on the Setup page, **Join a group** takes an invite code from the admin panel
  (**Invite devices**). The device restarts, collects its new settings from your server, and moves into that
  group; its Wi-Fi networks and heartface are kept. This is also how a device that was removed from its group gets
  back in, without a USB cable. If the code doesn't work, the screen says so, and restarting the device keeps it in
  its old group.
- **Several Wi-Fi networks:** the device moves between its networks by itself, with no restart: when the network
  it's on goes away, it joins the strongest of its other networks in range (say, home Wi-Fi, then your phone's
  hotspot in the car, then the office Wi-Fi). Networks must be 2.4 GHz.

### Near and far

Devices reach each other two ways, side by side:

- **Direct radio**, when they're near each other: no internet needed. Messages take turns between Espressif's
  long-range mode, which reaches about 2-2.5× as far as ordinary Wi-Fi, and the ordinary rate.
- **The internet**, at any distance. Each device joins its Wi-Fi, and hearts pass through Mosquitto on your PC.
  The server only lets a device into its own group, and every heart is also signed with the group's secret key.

Every heart goes both ways at once, and each device counts it once. A heart is re-sent for up to 3 seconds until
the others confirm it. For direct radio, devices need to be on the same Wi-Fi, or both off Wi-Fi (a device on
Wi-Fi uses its router's channel; one without uses `LINK_CHANNEL`).

### Settings

At the top of the sketch:

| Setting | What it does |
|---|---|
| `MESSAGE` | The text that blinks when a heart arrives, above "from <name>". It's at the start of the drawing code. 15 characters fit. `\x03` draws a heart. |
| `LINK_CHANNEL` | The radio channel (1-13) used while a device isn't on Wi-Fi. The same on every device. |
| `BEAT_SHOW_MS` | How long a heart beats after it arrives. |
| `DIM_AFTER_MS`, `OFF_AFTER_MS` | When the screen dims and then turns off. A heart arriving, a tap anywhere on the screen or a BOOT press wakes it. The first tap or press on a dark screen only wakes it. |
| `CHIME_VOLUME` | How loud the chime is when a heart arrives, 0-100. `0` turns it off for good; the PWR button mutes it for now. |
| `POWER_SAVER` | `true`: on battery, with the server connected, the radio dozes to save power. See [Battery life](#battery-life). |
| `CPU_MHZ` | Processor speed: `160` (the default), or `240` for the fastest animation at some cost in battery. |
| `BOARD_VERSION` | Leave at `0`. See the note below. |

The device's name, group and Wi-Fi aren't settings in the sketch: the admin panel and the Setup page store
them on the device.

There are two versions of the board with different screen and touch chips: the original (SH8601 + FT3168) and V2
(CO5300 + CST820). The sketch works out which one it's on by finding the touch chip. The Serial Monitor prints
`Board version 1 detected` or `2`. If the screen stays black, set `BOARD_VERSION` to the other number and upload
again.

On an AMOLED, a picture that stays the same for hours can leave a faint ghost ("burn-in"). To avoid it, the
sketch uses a black background, dims and then turns off the screen when nothing's happening, and moves
everything by a pixel or two every minute.

### Updating devices remotely

Devices in other homes can be updated from the admin panel, with no USB cable. The new firmware goes through your
own server, over the same encrypted connection the hearts use.

1. In the sketch, raise `FW_VERSION_TEXT` (for example from `2.4.0` to `2.4.1`).
2. In the Arduino IDE, choose **Sketch → Export Compiled Binary**. The file you need is
   `heart_link_amoled.ino.bin`, in the sketch's `build` folder (not `bootloader`, `partitions` or `merged`).
3. In the admin panel, choose **Update firmware** on a group, pick that file and choose **Send update**.

Each device downloads it (its screen says **Updating**, with a percentage), checks it, installs it and restarts.
The **Firmware** column shows each device's version and how its update is going. A device that's off updates when
it next connects. If the new version can't reach the server within 10 minutes, or keeps crashing, the device goes
back to the version it had and the panel says so. Wi-Fi networks, the group, the login and unread hearts are kept.
When every device has updated, **Stop offering** frees the space the file takes on the server.

Only devices already running 2.4.0 or later can update this way: each device needs one upload over USB first. The
Partition Scheme stays **16M Flash (3MB APP/9.9MB FATFS)**, which already has room for two copies of the firmware,
so that upload keeps all the device's settings. Don't turn on **Erase All Flash Before Sketch Upload**.

### Battery life

The board runs from a single-cell LiPo battery. Its biggest drain is the radio, listening for nearby devices all
the time (around 100 mA), then the screen. To make a charge last longer, the sketch:

- runs the processor at 160 MHz instead of 240, and lets it rest between rounds of work instead of running flat out
- puts the screen to sleep when it turns off, rather than just turning it down to black
- only powers the audio chip while the chime plays
- checks the touch screen less often while the screen is off (a tap still wakes it)
- **power saver:** on battery, when the device is on Wi-Fi and connected to your server, lets the radio doze between
  the router's beacons. Hearts still arrive straight away, through the server. The catch: a dozing radio misses
  most messages from nearby devices, so the status line says **online** (blue) rather than **nearby** (green). On
  USB, away from Wi-Fi, or when the server can't be reached, the radio listens all the time, as before. Set
  `POWER_SAVER` to `false` to keep it listening all the time.

Dimming the screen sooner (`DIM_AFTER_MS`, `OFF_AFTER_MS`) or lowering `BRIGHT` helps too. To compare settings,
charge to 100%, leave the device alone on battery for an hour with the screen off, and note how far the level
dropped.

## Board reference: ESP32-S3-Touch-AMOLED-1.8

**Chip:** ESP32-S3, 16MB flash, 8MB PSRAM (OPI). **Power:** USB-C, or a single-cell LiPo battery charged by
the onboard AXP2101 power chip.

| Function | GPIO |
|---|---|
| Screen (QSPI): CS / CLK / D0 / D1 / D2 / D3 | 12 / 11 / 4 / 5 / 6 / 7 |
| I2C bus (touch, IO expander, power chip, clock, motion sensor): SDA / SCL | 15 / 14 |
| Touch interrupt | 21 |
| Audio (ES8311 codec, I2S): MCLK / BCLK / WS, data in and out, speaker amp enable | 16 / 9 / 45, 8 and 10, 46 |
| microSD (SDMMC 1-bit): CLK / CMD / D0 | 2 / 1 / 3 |

| I2C device | Address |
|---|---|
| TCA9554 IO expander: pins 0-2 hold the screen and touch chip in reset until set high | 0x20 |
| Touch: FT3168 (original board) / CST820 (V2) | 0x38 / 0x15 |
| AXP2101 power chip: battery level (0xA4), charging state | 0x34 |
| QMI8658 motion sensor (accelerometer + gyro): keeps the heart upright | 0x6B (or 0x6A) |

Screen: SH8601 (original) or CO5300 (V2) controller, 368×448. The CO5300 needs a column offset of 16.
Waveshare's own examples and libraries are in their
[GitHub repo](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.8).

## Previewing the screens without the board

`tools/preview/preview.sh` compiles the sketch's drawing code on your computer against a small fake of the
graphics library, and renders frames to `preview.png`. That's handy for checking layouts before uploading.

```bash
tools/preview/preview.sh heart_link_amoled/heart_link_amoled.ino 0 1 2 3 4 5 6 7
```

It renders the code between the `==== SCENE START` and `==== SCENE END` markers and expects a
`drawScene(float value, bool showText)` function there. `PREVIEW` is defined while previewing, and the sketch uses
each frame's `value` to pick a screen: `0` waiting, `1` just sent, `2` a heart arriving, `3` searching, `4` not set
up yet, `5` the Setup page with its QR code, `6` an invite code not found, `7` can't reach the server, `8` the chime
just muted, `9` the device held sideways with the heart still swinging round, `12` a heart arriving with the
sender's heartface, and `200` + n heartface n. Needs `g++`, `curl` and Python with
Pillow (`pip install pillow`).

`tools/preview/faces.sh heart_link_amoled/heart_link_amoled.ino` renders `faces.png`, every heartface side by side,
and `tools/preview/arrive.sh heart_link_amoled/heart_link_amoled.ino` renders `arrive.gif`: a heart arriving, the
heart flipping over to the sender's face and back.

`tools/preview/turn.sh heart_link_amoled/heart_link_amoled.ino` renders `turn.gif`: a short film of someone
turning the device while the heart swings round to stay upright. Use it to try out the `SPIN_` and `JELLY_`
settings at the top of the sketch.

### The screen's font

The AMOLED sketch writes with smooth, anti-aliased letters from the [Inter](https://github.com/rsms/inter)
typeface (SIL Open Font License, [`tools/fonts/OFL.txt`](tools/fonts/OFL.txt)), stored in
`heart_link_amoled/smooth_fonts.h` (about 55 KB of flash, 16 shades a pixel). Text size 2 in the sketch is the
19-pixel font, 3 the 29-pixel one and 4 the 39-pixel one. To change the weights or sizes, edit the `FONTS` list in
`tools/fonts/make_fonts.py` and run `python3 tools/fonts/make_fonts.py` (needs Pillow and Inter's `.otf` files).

### Keeping the heart upright

The heart turns to stay upright however the device is held, using the QMI8658 motion sensor. The gyro notices a
turn at once, and the accelerometer (which feels gravity) corrects it, so it also follows when you spin the device
lying flat on a table. A spring swings the heart round, with a little overshoot and a jelly wobble. If the heart
ends up sideways or upside down on a board, set `IMU_DEBUG` to `true` and follow what the Serial Monitor says, then
change `IMU_SWAP_XY`, `IMU_X_SIGN` or `IMU_Y_SIGN`.

## Troubleshooting

| Symptom | Fix |
|---|---|
| Upload fails ("Failed to connect", "No serial data received") | Hold **BOOT**, tap **RESET**, release **BOOT**, then upload again |
| Uploaded but the screen is black | Press **RESET** once |
| Serial Monitor is empty | Set **USB CDC On Boot** to Enabled and upload again |
| Shows "Not set up yet" | `heartlink_server.h` is missing from the sketch folder: run `setup-server.ps1` ([heart_link_server/README.md](heart_link_server/README.md)) and upload again. Or add the device over USB in the admin panel |
| Shows "Code not found" | The invite code was mistyped, cancelled or already used. Hold BOOT for 5 seconds and enter it again, or make a new one in the admin panel |
| Stays on "searching" | Check the other devices are powered and in the same group (admin panel). For the internet route, see the troubleshooting in [heart_link_server/README.md](heart_link_server/README.md) |
| Devices side by side show "online" but not "nearby" | On battery, that's the power saver (see [Battery life](#battery-life)). On USB, they're on different Wi-Fi networks (so different radio channels): give them the same networks |
| Compile error: `ArduinoJson.h` not found | Install ArduinoJson (by Benoit Blanchon, version 7) from the Library Manager |
| Compile error: "Sketch too big" | Set **Tools → Partition Scheme** to **16M Flash (3MB APP/9.9MB FATFS)** |
| Screen stays black | Check the Serial Monitor. If it says the canvas failed, set **PSRAM** to **OPI PSRAM**. Otherwise, set `BOARD_VERSION` to the version it didn't detect |
| No chime | Check for a crossed-out speaker in the top bar (muted: press PWR), that the Serial Monitor says `Speaker ready`, and that `CHIME_VOLUME` isn't `0` |
| Compile error: `es8311.h` not found | Keep the three `es8311` files in the `heart_link_amoled` folder next to the `.ino` |
| Compile error: `Arduino_CO5300` or `Arduino_SH8601` not declared | Update GFX Library for Arduino to 1.6.4 or newer |
| Compile error about `RGB565_…` | Install or update GFX Library for Arduino (older versions used names like `BLACK`) |

## Credits

- The QR code is drawn with Project Nayuki's [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library)
  (`qrcodegen.c` and `qrcodegen.h`, MIT licence).
- The audio chip's driver (`es8311.c`, `es8311.h` and `es8311_reg.h`) is from Espressif (Apache-2.0 licence). The
  Arduino IDE builds it along with the sketch. The chime's sound is generated by the sketch, so there's no sound
  file.
- The admin panel uses [MQTT.js](https://github.com/mqttjs/MQTT.js) (MIT licence), in
  `heart_link_server/admin/vendor/`.
- The screen font is made from [Inter](https://github.com/rsms/inter) (SIL Open Font License) and the heart from
  DejaVu Sans. Details of every third-party part are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Links

- [Waveshare repo for the board](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.8) (examples, docs)
- [Arduino_GFX library](https://github.com/moononournation/Arduino_GFX)
- [ESP32 Arduino docs](https://docs.espressif.com/projects/arduino-esp32/en/latest/)
- [Mosquitto](https://mosquitto.org/)

## Contributing and security

Contributions are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md). To report a security problem privately, see
[SECURITY.md](SECURITY.md). The security design is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#9-security-model).

## License

Heart Link is released under the [MIT License](LICENSE). Bundled third-party code and fonts keep their own licences:
see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
