// Heart Link, touch-screen device (ESP32-S3-Touch-AMOLED-1.8).
//
// One device in a Heart Link group: two or more devices that send hearts to
// each other, and only to each other.
// Tap the heart (or press BOOT briefly) to send a heart to everyone in the
// group: the heart here beats once and lights up, and a ring and little hearts
// appear where you tapped. When someone sends one, the speaker plays a little
// music-box chime, the heart beats and the message blinks with their name.
// Hearts you haven't answered yet are counted at the bottom ("3 new from
// Sam"), so you can see what came while muted or away; sending one clears it.
// Holding BOOT for 5 seconds opens the Setup page (Wi-Fi networks, heartface,
// and joining a group with an invite code).
// A short press of PWR (the other side button) mutes or unmutes the chime;
// the setting is kept when the device restarts. (Holding PWR for 6 seconds
// still switches the device off: the power chip does that by itself.)
//
// Nearby devices talk directly by radio (ESP-NOW, with Espressif's long-range
// mode): no router or internet needed. Far apart, for example in two homes,
// they go through your own message server over the internet.
//
// Once it runs this version, it can be updated from the admin panel through
// your server ("Update firmware"), wherever it is: see "Firmware updates".
//
// Set it up with the admin panel (heart_link_server/admin-panel.ps1): it gives
// the device its name, its group and its server login over USB. Nothing
// personal is compiled into the sketch, so the same sketch works for every
// AMOLED board.
//
// Works on both versions of this board (original: SH8601 screen + FT3168
// touch; V2: CO5300 screen + CST820 touch). It works out which one it's on by
// itself; see BOARD_VERSION if that ever goes wrong.

#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <WiFiMulti.h>
#include "mqtt_client.h"   // the MQTT client built into the ESP32 boards package
#include <Preferences.h>   // settings kept in flash
#include <WebServer.h>     // the Setup page
#include <DNSServer.h>
#include <ArduinoJson.h>   // Library Manager: "ArduinoJson" by Benoit Blanchon (v7)
#include "mbedtls/md.h"    // HMAC-SHA256, for signing messages
#include "mbedtls/base64.h"
#include "esp_mac.h"
#include "mbedtls/gcm.h"     // decrypting invite settings
#include "mbedtls/sha256.h"  // checking firmware updates
#include "esp_ota_ops.h"     // installing firmware updates
#include "qrcodegen.h"      // the Wi-Fi QR code (in this folder; Project Nayuki, MIT licence)
#include <ESP_I2S.h>    // comes with the ESP32 boards package
#include "es8311.h"     // the audio chip's driver, from Espressif (in this folder)
#include "smooth_fonts.h"   // smooth letters for the screen (in this folder; made by tools/fonts/make_fonts.py)

// ---- SETTINGS ---- (the message that blinks is MESSAGE, at the start of the drawing code)
const char    *BOARD = "amoled";
const uint8_t  LINK_CHANNEL = 1;            // radio channel 1-13 while not on Wi-Fi; the same on every device
const unsigned long BEAT_SHOW_MS = 6000;    // how long the heart beats after one arrives
const unsigned long DIM_AFTER_MS = 30000;   // dim the screen after 30 s of nothing happening
const unsigned long OFF_AFTER_MS = 300000;  // and turn it off after 5 minutes (tap or a heart wakes it)
const uint8_t BRIGHT = 200;                 // screen brightness, 0-255
const uint8_t DIM = 40;
const int BOARD_VERSION = 0;   // 0 = detect automatically, 1 = original board, 2 = V2 board
const int CHIME_VOLUME = 60;   // speaker volume for the chime when a heart arrives, 0-100 (0 = silent)
const bool POWER_SAVER = true; // on battery, with the server connected: let the radio doze (see "Power saving")
const int CPU_MHZ = 160;       // processor speed: 160 is plenty, and uses less power than the 240 maximum

// ---- Pin numbers: how this board is physically wired ----
#define LCD_SDIO0 4     // the screen uses QSPI: a clock plus 4 data lines
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK  11
#define LCD_CS    12
#define I2C_SDA   15    // touch, IO expander, power chip, clock and motion sensor share this bus
#define I2C_SCL   14
#define BOOT_BTN  0     // the BOOT button: reads LOW while pressed
#define PWR_BTN_BIT 0x10   // the PWR button: pin 4 (EXIO4) of the IO expander, reads HIGH while pressed
#define TOUCH_INT 21    // the touch chip pulls this low when a finger touches

// Speaker: the ESP32 sends sound over I2S to the ES8311 audio chip, which
// drives a small amplifier. The amplifier is only switched on during the chime.
#define I2S_MCLK  16
#define I2S_BCLK  9
#define I2S_WS    45
#define I2S_DOUT  8     // sound data, ESP32 -> audio chip
#define I2S_DIN   10    // microphone data (not used here)
#define SPEAKER_AMP 46  // HIGH = amplifier on
#define AUDIO_ADDR  0x18   // ES8311 audio chip on the I2C bus

#define EXPANDER_ADDR 0x20   // TCA9554 IO expander: holds the screen and touch chip in reset
#define TOUCH_ADDR_V1 0x38   // FT3168 touch chip (original board)
#define TOUCH_ADDR_V2 0x15   // CST820 touch chip (V2 board)

#define SCREEN_W  368
#define SCREEN_H  448

Arduino_DataBus *bus = new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);
Arduino_OLED *panel = nullptr;   // created in setup(), once we know which screen chip is fitted
Arduino_Canvas *gfx = nullptr;   // off-screen frame (in PSRAM), copied to the screen each frame
uint8_t touchAddr = 0;

// ==== LINK TYPES START ====
// Types for the LINK section further down. They're up here because the
// Arduino IDE declares every function near the top of the sketch, and those
// declarations need these types to exist already.
#define FW_VERSION_TEXT "2.6.1"   // raise this for every update you push from the admin panel
const char *FW_VERSION = FW_VERSION_TEXT;
// The admin panel reads which board and version a firmware file is for from
// this marker, and a device only installs a file that carries the marker for
// its own board and the version it was offered.
const char FW_MARKER[] = "HLFW:amoled:" FW_VERSION_TEXT ":";

// Your server, for devices set up with an invite code instead of over USB.
// setup-server.ps1 writes heartlink_server.h (ignored by git); without it,
// devices can only be set up over USB in the admin panel.
#if __has_include("heartlink_server.h")
#include "heartlink_server.h"
#define HAVE_SERVER_CONFIG 1
#else
#define HAVE_SERVER_CONFIG 0
#endif
const int MAX_WIFI = 6;     // Wi-Fi networks a device remembers
const int MAX_PEERS = 16;   // other devices in the group

struct WifiNetwork {
  char ssid[33];
  char pass[65];
};

// Everything the admin panel stores on the device (in its flash memory),
// except the server's certificate, which is in serverCa
struct DeviceConfig {
  bool ok;                  // set up by the admin panel?
  char name[16];            // this device's name, shown on the others
  char group[9];            // group id, 8 hex digits
  char groupName[41];
  uint8_t key[32];          // the group's secret key
  char host[64];            // your server
  uint16_t port;
  char user[16];            // this device's login: its device id
  char pass[33];
  WifiNetwork wifi[MAX_WIFI];
  int wifiCount;
};

enum : uint8_t { MSG_HELLO = 1, MSG_HEART = 2, MSG_GOT_IT = 3 };

// The 50-byte message that travels by radio and through the server.
// Same layout as heart_link_server/admin/protocol.js.
struct __attribute__((packed)) LinkMsg {
  uint8_t  magic[2];   // 'H', '2'
  uint8_t  kind;       // MSG_...
  uint8_t  face;       // HEART: the sender's heartface (0 = classic, also from older devices); otherwise 0
  uint32_t group;      // group id
  uint8_t  from[6];    // sender's MAC address
  uint8_t  to[6];      // GOT_IT: who sent the heart; otherwise zeros
  uint32_t counter;    // the sender's message counter: always goes up
  uint16_t seq;        // HEART: heart number; GOT_IT: the heart being confirmed
  char     name[16];   // sender's name
  uint8_t  tag[8];     // HMAC-SHA256 of everything above, with the group key
};

enum Route : uint8_t { VIA_RADIO, VIA_INTERNET };
enum EventType : uint8_t { EV_MSG, EV_STATUS };

// Handed from the radio and server tasks to loop()
struct Event {
  EventType type;
  Route via;
  LinkMsg msg;          // EV_MSG
  uint8_t mac[6];       // EV_STATUS: which device
  bool online;          // EV_STATUS
  bool removed;         // EV_STATUS: no status any more (removed in the admin panel)
  char name[16];        // EV_STATUS
  char user[16];        // EV_STATUS: the device's login on the server
};

// Another device in the group, as far as this one knows
struct Peer {
  bool used;
  uint8_t mac[6];
  char name[16];
  char user[16];           // its login on the server (its device id, or a login from an invite)
  bool isAdmin;            // the admin panel's test hearts
  bool hasStatus;          // the server has told us about it
  bool online;             // ... and it's connected
  unsigned long radioMs;   // last radio message from it (0: never)
  bool counterSeen;        // replay protection: highest counter seen,
  uint32_t highest;        // plus which of the 64 below it arrived
  uint64_t window;
  int32_t lastHeartSeq;    // last heart from it, so repeats are ignored
  bool expected;           // reachable when our current heart was sent
  bool acked;              // has confirmed our current heart
};

struct LinkSummary {
  int total;               // other devices known in the group
  int nearby;              // heard by radio in the last few seconds
  int reachable;           // nearby, or online through the server
  const char *onlyName;    // the other device's name, when there's just one
};

enum SendState { SEND_IDLE, SEND_PENDING, SEND_DELIVERED, SEND_PARTIAL, SEND_FAILED };
// Why a connection to the server failed (see serverProblem())
enum ServerProblem : uint8_t { PROBLEM_NONE, PROBLEM_NAME, PROBLEM_NO_ANSWER, PROBLEM_CLOSED, PROBLEM_SECURE,
                               PROBLEM_CERT, PROBLEM_LOGIN, PROBLEM_REFUSED };

// A firmware update offered by the admin panel
// (heartlink/v2/<group>/admin/update/<board>; see "Firmware updates" below)
struct UpdateOffer {
  char id[17];          // new for every push
  char version[16];
  uint32_t size;        // bytes; 0 = the offer was withdrawn
  uint8_t sha[32];      // SHA-256 of the whole file
};

// Kept in flash while a freshly installed version proves it works
struct UpdateTrial {
  char id[17];
  char version[16];     // the new version
  char from[16];        // the version it replaced
  char prev[17];        // the flash partition to go back to
  uint8_t boots;        // times the new version has started without proving itself
};

enum UpdateState : uint8_t { UPD_IDLE, UPD_WANTED, UPD_DOWNLOADING, UPD_READY, UPD_FAILED };

// The Arduino core marks newly installed firmware as good as soon as it
// starts. Saying "later" here leaves that to updateConfirm(), once the new
// firmware has reached the server. (Declared here, before any function, so it
// keeps the C name the core looks for.)
extern "C" bool verifyRollbackLater();

// ==== LINK TYPES END ====

// ==== SCENE START ====
// Pure drawing code: given a View (what should be on screen right now), draw
// one frame onto the canvas. No timing, touch or radio logic in here.
// The background is black: on an AMOLED, black pixels are switched off, so
// they look deep black and use almost no power.

#include "smooth_fonts.h"   // smooth letters (made by tools/fonts/make_fonts.py)

// ---- SETTING: the message ----
const char *MESSAGE = "XoXo \x03";   // blinks while a heart beats (\x03 is a heart; about 14 characters fit)

const uint16_t COL_BG      = RGB565(0, 0, 0);
const uint16_t COL_TEXT    = RGB565(255, 220, 0);   // yellow
const uint16_t COL_SHINE   = RGB565(255, 140, 150); // light pink highlight
const uint16_t COL_DIMTEXT = RGB565(120, 120, 140); // grey for hints
const uint16_t COL_ONLINE  = RGB565(90, 180, 255); // light blue
const uint16_t COL_GOOD    = RGB565(60, 220, 110);  // green
const uint16_t COL_BAD     = RGB565(255, 110, 70);  // orange
const uint16_t COL_PLAIN   = RGB565(200, 200, 210); // light grey: top bar text
const uint16_t COL_FAINT   = RGB565(55, 55, 65);    // dark grey: unlit Wi-Fi bars
const uint16_t COL_BATT        = RGB565(80, 80, 95);   // the battery's level, dark so its number shows
const uint16_t COL_BATT_CHARGE = RGB565(20, 120, 55);  // ... while charging (dark green)
const uint16_t COL_BATT_LOW    = RGB565(120, 35, 20);  // ... when low (dark orange)
const uint8_t FLASH_RGB[3] = {255, 170, 190};  // the light pink it flashes to when you send

const int   HEART_X    = SCREEN_W / 2;
const int   HEART_Y    = 245;
const float HEART_SIZE = 95;      // pixels per maths unit
const float BEAT_GROW  = 0.18;    // grows up to 18% bigger on a beat
const float TAP_AREA   = 1.25;    // taps count on the heart or close around it: a heart 25% bigger

// ---- SETTINGS: keeping the heart upright ----
// The heart turns on the screen to stay upright however the device is held
// (the motion sensor says which way is up). A spring pulls it round: it
// swings quickly, overshoots a little and wobbles into place, squashing like
// jelly as it goes.
const float SPIN_FREQ    = 14;     // how snappy the spring is: higher = quicker, with less wobble time
const float SPIN_DAMP    = 0.45;   // 1 = no overshoot; lower = more wobble
const float SPIN_FOLLOW  = 0.7;    // 0-1: how closely the heart keeps up during a turn (1 = no lag, but no wobble either)
const float JELLY_AMOUNT = 0.025;  // how much the heart squashes for each rad/s it swings behind or past
const float JELLY_MAX    = 0.12;   // at most 12% wider and shorter
const float JELLY_FREQ   = 26;     // how fast the jelly jiggles
const float JELLY_DAMP   = 0.25;   // lower = jiggles for longer

// ---- SETTINGS: heartfaces ----
const unsigned long SENDER_FACE_MS = 4000;  // a heart that arrives shows its sender's face this long
const unsigned long FACE_FLIP_MS = 360;     // ... flipping over to it and back like a coin

const unsigned long SPARK_LIFE_MS = 1400;   // how long a floating heart lasts
const int MAX_SPARKS = 24;

// How the heart is turned right now (all angles in radians, anticlockwise)
struct Spin {
  float tilt;          // how far the heart is turned on the screen
  float speed;         // how fast it's turning, per second
  float squash;        // 0 = normal; 0.1 = 10% wider and shorter
  float squashSpeed;
};

const float HALF_TURN = 3.14159265f;

// The little hearts that float up from where you tapped
struct Spark {
  float x, y;          // where it started
  float vx, vy;        // speed, pixels per second
  unsigned long born;  // millis() when it appeared
  bool alive;
};
Spark sparks[MAX_SPARKS];

// How the boards are connected: nearby (direct radio), online (internet), or neither
enum LinkStatus : uint8_t { LINK_NONE, LINK_ONLINE, LINK_NEARBY };

// What the bottom line says about the last heart we sent
enum Footer : uint8_t { FOOT_HINT, FOOT_SENDING, FOOT_DELIVERED, FOOT_PARTIAL, FOOT_FAILED, FOOT_HOLD, FOOT_MUTED, FOOT_UNMUTED };

// Hearts that arrived since you last sent one, from one sender
const int MAX_UNREAD_FROM = 8;   // senders remembered by name (the total counts everyone)
struct UnreadFrom {
  char name[16];
  uint16_t count;
};

// What the whole screen shows
enum Mode : uint8_t { MODE_RUN, MODE_UNSET, MODE_SETUP, MODE_ENROLL };

struct View {
  unsigned long now;
  Mode  mode;        // normal, "not set up yet", or the Setup page instructions
  LinkStatus link;   // can we reach the others, and how
  int   others;      // other devices known in the group
  int   nearby;      // ... heard by radio just now
  int   reachable;   // ... nearby or online
  const char *onlyName;  // the other device's name, when there's just one
  bool  beating;     // a heart arrived: beat for a while
  float beat;        // 0 = resting, 1 = fully expanded
  float breath;      // 0-1, slow "breathing" while waiting
  bool  showText;    // blink state of the message
  int   unread;        // hearts that arrived since you last sent one
  int   unreadSenders; // ... from this many devices
  const UnreadFrom *unreadFrom;   // ... by name (unreadSenders of them, at most MAX_UNREAD_FROM)
  Footer footer;
  int   ox, oy;      // shifts everything a few pixels now and then (see loop())
  float tilt;        // the heart is turned this far to stay upright (radians, anticlockwise)
  float squash;      // ... and squashed this much while it swings
  float flash;       // 0-1: the heart lights up for a moment after you send
  int   face;        // which heartface to draw (FACES)
  float edgeOn;      // 0 = facing you, 1 = edge-on, half way through flipping to another face
  float ring;        // 0-1: how far the ring around your finger has spread, or -1 for no ring
  int   ringX, ringY;
  const char *fromName;  // who sent the heart that's beating
  int   acked, expected; // FOOT_DELIVERED / FOOT_PARTIAL: how many got our heart
  const char *deviceId;  // MODE_UNSET
  const char *apName, *apPass;   // MODE_SETUP
  const uint8_t *qr;     // MODE_SETUP: the Wi-Fi QR code, one byte per module, row by row
  int   qrSize;          // ... modules per side (0: none)
  bool  inviteSetup;     // MODE_SETUP: not set up yet, so the page also asks for an invite code
  const char *enrollHeading, *enrollDetail;   // MODE_ENROLL
  // Top bar (MODE_RUN)
  const char *wifiName;  // the Wi-Fi network we're on, or nullptr
  int   wifiBars;    // its signal strength, 1-4
  bool  hasPower;    // the power chip answered: show the battery
  int   battery;     // battery level 0-100, or -1: no battery
  bool  charging;    // the battery is charging
  bool  muted;       // the chime is muted (PWR button): a crossed-out speaker
};

// ---- Heartfaces ----
// Each device has a heartface: how its heart looks. It's shown on the device
// itself, and for a few seconds on the others when it sends them a heart.
// Chosen on the Setup page. A face's number travels with the heart, so
// never reorder this list: add new faces at the end.
enum Paint : uint8_t { PAINT_SOLID, PAINT_FADE, PAINT_RAINBOW, PAINT_RIBS };

struct HeartFace {
  const char *name;
  Paint paint;
  uint8_t rgb[3];     // its colour (PAINT_FADE: at the top)
  uint8_t rgb2[3];    // PAINT_FADE: at the bottom
  uint8_t spark[3];   // the little hearts that float up when you send
  bool shine;         // a shine on the upper left lobe
  float scale;        // under 1 for faces with ears, hats or wings, so they fit
  float lift;         // ... and moved down this far (heart units), to make room above
};

const HeartFace FACES[] = {
  //  name             paint          colour            bottom colour     floating hearts   shine  scale  lift
  {"Classic",        PAINT_SOLID,   {230, 20, 40},    {0, 0, 0},        {255, 120, 160},  true,  1.00f, 0.00f},
  {"Cutie",          PAINT_SOLID,   {255, 120, 170},  {0, 0, 0},        {255, 160, 200},  true,  1.00f, 0.00f},
  {"Lovestruck",     PAINT_SOLID,   {255, 196, 40},   {0, 0, 0},        {255, 60, 90},    true,  1.00f, 0.00f},
  {"Cheeky",         PAINT_SOLID,   {255, 140, 40},   {0, 0, 0},        {255, 190, 90},   true,  1.00f, 0.00f},
  {"Too cool",       PAINT_SOLID,   {150, 70, 230},   {0, 0, 0},        {190, 140, 255},  false, 1.00f, 0.00f},
  {"Smooch",         PAINT_SOLID,   {255, 170, 200},  {0, 0, 0},        {240, 40, 90},    true,  1.00f, 0.00f},
  {"Cupid's arrow",  PAINT_SOLID,   {225, 30, 95},    {0, 0, 0},        {255, 210, 90},   true,  0.84f, 0.00f},
  {"Rainbow",        PAINT_RAINBOW, {0, 0, 0},        {0, 0, 0},        {255, 255, 255},  true,  1.00f, 0.00f},
  {"Golden",         PAINT_FADE,    {255, 232, 130},  {205, 125, 15},   {255, 220, 110},  true,  0.90f, 0.00f},
  {"Starry night",   PAINT_FADE,    {120, 50, 180},   {20, 25, 100},    {170, 190, 255},  false, 1.00f, 0.00f},
  {"Love bug",       PAINT_SOLID,   {225, 30, 35},    {0, 0, 0},        {255, 110, 110},  false,  0.84f, 0.28f},
  {"Kitty",          PAINT_SOLID,   {250, 236, 226},  {0, 0, 0},        {255, 170, 200},  false, 0.88f, 0.18f},
  {"Angel",          PAINT_SOLID,   {255, 205, 220},  {0, 0, 0},        {255, 230, 140},  true,  0.78f, 0.22f},
  {"Little devil",   PAINT_SOLID,   {210, 25, 60},    {0, 0, 0},        {255, 90, 40},    true,  0.84f, 0.18f},
  {"Santa hat",      PAINT_SOLID,   {230, 30, 45},    {0, 0, 0},        {255, 255, 255},  false, 0.82f, 0.28f},
  {"Reindeer",       PAINT_SOLID,   {160, 95, 50},    {0, 0, 0},        {255, 80, 80},    false, 0.82f, 0.28f},
  {"Pumpkin",        PAINT_RIBS,    {255, 125, 20},   {0, 0, 0},        {255, 200, 60},   false, 0.94f, 0.08f},
  {"Frosty",         PAINT_FADE,    {215, 245, 255},  {60, 140, 230},   {200, 240, 255},  true,  1.00f, 0.00f},
};
const int FACE_COUNT = sizeof FACES / sizeof FACES[0];

// Where a heartface is drawn: maps "heart units" (the maths heart: x right,
// y up, the notch at (0, 1) and the tip at (0, -1)) onto the screen
struct Pen {
  float cx, cy;       // the screen point the heart turns around
  float tilt, c, s;   // turned anticlockwise by tilt (c, s: its cosine and sine)
  float wide, tall;   // pixels per heart unit, across and up
  float mid;          // the heart-units y that sits at (cx, cy)
  float flash;        // 0-1: lit up just after you send
  const HeartFace *face;
  unsigned long now;  // for blinking and twinkling
};

// Arduino adds declarations of every function just above the first one in
// the sketch, so no function may come before the types they use (View etc.)
// An angle brought into -half turn .. +half turn, so the heart always takes
// the short way round
float wrapAngle(float a) {
  while (a > HALF_TURN) a -= 2 * HALF_TURN;
  while (a < -HALF_TURN) a += 2 * HALF_TURN;
  return a;
}

// Moves the spring on by dt seconds, pulling the heart towards `target`,
// which is itself turning at `targetSpeed`
void spinStep(Spin &s, float target, float targetSpeed, float dt) {
  float stiff = SPIN_FREQ * SPIN_FREQ, damp = 2 * SPIN_DAMP * SPIN_FREQ;
  s.speed += (stiff * wrapAngle(target - s.tilt) + damp * (targetSpeed * SPIN_FOLLOW - s.speed)) * dt;
  s.tilt = wrapAngle(s.tilt + s.speed * dt);
  // Jelly: squashes while the heart swings behind or past where it should be,
  // and jiggles back on a spring of its own
  float want = fminf(JELLY_AMOUNT * fabsf(s.speed - targetSpeed), JELLY_MAX);
  float jStiff = JELLY_FREQ * JELLY_FREQ, jDamp = 2 * JELLY_DAMP * JELLY_FREQ;
  s.squashSpeed += (jStiff * (want - s.squash) - jDamp * s.squashSpeed) * dt;
  s.squash += s.squashSpeed * dt;
}

// A colour part way between two colours (f = 0 gives a, f = 1 gives b)
uint16_t mixColor(const uint8_t a[3], const uint8_t b[3], float f) {
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  return RGB565((int)(a[0] + (b[0] - a[0]) * f), (int)(a[1] + (b[1] - a[1]) * f),
                (int)(a[2] + (b[2] - a[2]) * f));
}

// The floating hearts' colour, faded towards black (f = 1 full, 0 black)
uint16_t sparkShade(const uint8_t rgb[3], float f) {
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  return RGB565((int)(rgb[0] * f), (int)(rgb[1] * f), (int)(rgb[2] * f));
}

// ---- Smooth text ----
// Letters with soft edges that fade into what's behind them, from
// smooth_fonts.h. Text size 2 is the small font (hints, the top bar), 3 the
// medium one (headings), 4 the large one (the message).
const SmoothFont &fontOfSize(int size) {
  return size >= 4 ? FONT_LARGE : size == 3 ? FONT_MEDIUM : FONT_SMALL;
}

const SmoothGlyph *glyphOf(const SmoothFont &f, char c) {
  unsigned char ch = c;
  if (ch == 3) return &f.glyphs[95];                      // the heart
  if (ch < 32 || ch > 126) ch = '?';
  return &f.glyphs[ch - 32];
}

// How wide text is, in pixels
int textWidth(const char *text, int size) {
  const SmoothFont &f = fontOfSize(size);
  int w = 0;
  for (; *text; text++) w += glyphOf(f, *text)->advance;
  return w;
}

// How far one line is below the last
int lineHeight(int size) {
  return fontOfSize(size).lineHeight;
}

// Writes text with its left edge at x and the top of its capital letters at y
void drawText(const char *text, int x, int y, int size, uint16_t color) {
  const SmoothFont &f = fontOfSize(size);
  uint16_t *fb = gfx->getFramebuffer();
  if (!fb) return;
  int cr = color >> 11, cg = (color >> 5) & 0x3F, cb = color & 0x1F;
  int baseline = y + f.capHeight;
  for (; *text; text++) {
    const SmoothGlyph *g = glyphOf(f, *text);
    const uint8_t *bits = f.bitmap + g->offset;
    int rowBytes = (g->w + 1) / 2;
    for (int row = 0; row < g->h; row++) {
      int py = baseline + g->y + row;
      if (py < 0 || py >= SCREEN_H) continue;
      for (int col = 0; col < g->w; col++) {
        int px = x + g->x + col;
        if (px < 0 || px >= SCREEN_W) continue;
        uint8_t b = bits[row * rowBytes + col / 2];
        int a = col & 1 ? b & 0x0F : b >> 4;     // 0 = clear .. 15 = solid
        if (!a) continue;
        uint16_t &p = fb[py * SCREEN_W + px];
        if (a == 15) { p = color; continue; }
        int r = p >> 11, gr = (p >> 5) & 0x3F, bl = p & 0x1F;   // blend with what's there
        r += (cr - r) * a / 15;
        gr += (cg - gr) * a / 15;
        bl += (cb - bl) * a / 15;
        p = (r << 11) | (gr << 5) | bl;
      }
    }
    x += g->advance;
  }
}

void drawCentered(const char *text, int x, int y, int size, uint16_t color) {
  drawText(text, x - textWidth(text, size) / 2, y, size, color);
}

// Copies text into out, cut short with ".." if it's wider than maxWidth pixels
void fitText(const char *text, char *out, size_t outSize, int maxWidth, int size) {
  snprintf(out, outSize, "%s", text);
  if (textWidth(out, size) <= maxWidth) return;
  for (size_t len = strlen(out); len > 0; len--) {
    snprintf(out, outSize, "%.*s..", (int)len - 1, text);
    if (textWidth(out, size) <= maxWidth) return;
  }
}

// Every point (x, y) where (x² + y² - 1)³ - x²·y³ <= 0 is inside a heart.
// We scan rows of pixels and draw each row's "inside" run as one line.
bool insideHeart(float x, float y) {
  float a = x * x + y * y - 1;
  return a * a * a - x * x * y * y * y <= 0;
}

// Is (x, y) on the heart (turned by `tilt`), or close around it? Taps near the
// edges of the screen, where fingers rest when you hold the device, don't count.
bool onHeart(int x, int y, float tilt) {
  float size = HEART_SIZE * TAP_AREA;
  float dx = x - HEART_X, dy = HEART_Y - y;   // up is positive
  float c = cosf(tilt), s = sinf(tilt);
  return insideHeart((c * dx + s * dy) / size, (c * dy - s * dx) / size + 0.12f);
}

// A heart centred on (cx, cy), turned anticlockwise by `tilt` (radians) and
// squashed by `squash` (0.1 = 10% wider and shorter)
void drawHeart(int cx, int cy, float size, uint16_t color, float tilt = 0, float squash = 0) {
  int reach = size * 1.35f * (1 + fabsf(squash));   // covers the heart at any angle
  float c = cosf(tilt), s = sinf(tilt);
  float wide = size * (1 + squash), tall = size * (1 - squash);
  // Each pixel is turned back by `tilt` to see where it lands on an upright
  // heart. The maths heart sits a bit high (its middle is at y = 0.12), so
  // that's added to centre it.
  for (int py = cy - reach; py <= cy + reach; py++) {
    float dy = cy - py;   // up is positive
    int runStart = -1;
    for (int px = cx - reach; px <= cx + reach + 1; px++) {
      float dx = px - cx;
      float x = (c * dx + s * dy) / wide, y = (c * dy - s * dx) / tall + 0.12f;
      bool inside = px <= cx + reach && insideHeart(x, y);
      if (inside && runStart < 0) runStart = px;
      if (!inside && runStart >= 0) {
        gfx->drawFastHLine(runStart, py, px - runStart, color);
        runStart = -1;
      }
    }
  }
}

// A ring that spreads out from where you tapped and fades: "got it!"
void drawRing(int x, int y, float age) {
  if (age < 0 || age >= 1) return;
  int r = 16 + age * 70;
  int level = 255 * (1 - age);   // white, fading to black
  uint16_t color = RGB565(level, level, level);
  for (int i = 0; i < 3; i++) gfx->drawCircle(x, y, r - i, color);   // 3 pixels thick
}

// The floating hearts drift "up" the way the big heart points
void drawSparks(unsigned long now, float tilt, const uint8_t rgb[3]) {
  float c = cosf(tilt), sn = sinf(tilt);
  for (auto &s : sparks) {
    if (!s.alive || now - s.born >= SPARK_LIFE_MS) continue;
    float t = (now - s.born) / 1000.0f;            // seconds since it appeared
    float age = t * 1000.0f / SPARK_LIFE_MS;       // 0 -> 1 over its life
    float right = s.vx * t;
    float up = -(s.vy * t - 60 * t * t);           // speeds up as it floats away
    float x = s.x + c * right - sn * up;
    float y = s.y - (sn * right + c * up);
    drawHeart(x, y, 11 * (1 - 0.5f * age), sparkShade(rgb, 1 - age), tilt);
  }
}

// ---- Heartfaces: drawing ----

const HeartFace &faceOf(int id) {
  return FACES[id >= 0 && id < FACE_COUNT ? id : 0];
}

// Heart units -> a screen pixel
void penPoint(const Pen &p, float x, float y, int &px, int &py) {
  float lx = x * p.wide, ly = (y - p.mid) * p.tall;
  px = (int)floorf(p.cx + p.c * lx - p.s * ly + 0.5f);
  py = (int)floorf(p.cy - (p.s * lx + p.c * ly) + 0.5f);
}

// A filled ellipse centred on (x, y), turned anticlockwise by rot (all in heart units)
void penEllipse(const Pen &p, float x, float y, float rx, float ry, float rot, uint16_t color) {
  int px0, py0;
  penPoint(p, x, y, px0, py0);
  int reach = (int)(fmaxf(rx, ry) * fmaxf(p.wide, p.tall)) + 2;
  float cr = cosf(rot), sr = sinf(rot);
  for (int py = py0 - reach; py <= py0 + reach; py++) {
    if (py < 0 || py >= SCREEN_H) continue;
    float dy = p.cy - py;   // up is positive
    int runStart = -1;
    for (int px = px0 - reach; px <= px0 + reach + 1; px++) {
      float dx = px - p.cx;
      float hx = (p.c * dx + p.s * dy) / p.wide - x, hy = (p.c * dy - p.s * dx) / p.tall + p.mid - y;
      float ex = (cr * hx + sr * hy) / rx, ey = (cr * hy - sr * hx) / ry;
      bool inside = px <= px0 + reach && ex * ex + ey * ey <= 1;
      if (inside && runStart < 0) runStart = px;
      if (!inside && runStart >= 0) {
        gfx->drawFastHLine(runStart, py, px - runStart, color);
        runStart = -1;
      }
    }
  }
}

void penCircle(const Pen &p, float x, float y, float r, uint16_t color) {
  penEllipse(p, x, y, r, r, 0, color);
}

void penTri(const Pen &p, float x1, float y1, float x2, float y2, float x3, float y3, uint16_t color) {
  int ax, ay, bx, by, cx, cy;
  penPoint(p, x1, y1, ax, ay);
  penPoint(p, x2, y2, bx, by);
  penPoint(p, x3, y3, cx, cy);
  gfx->fillTriangle(ax, ay, bx, by, cx, cy, color);
}

// A line w thick, with round ends
void penLine(const Pen &p, float x1, float y1, float x2, float y2, float w, uint16_t color) {
  float dx = x2 - x1, dy = y2 - y1, len = sqrtf(dx * dx + dy * dy);
  if (len > 0) {
    float nx = -dy / len * w / 2, ny = dx / len * w / 2;
    penTri(p, x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, color);
    penTri(p, x1 + nx, y1 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny, color);
  }
  penCircle(p, x1, y1, w / 2, color);
  penCircle(p, x2, y2, w / 2, color);
}

// Part of a circle's edge, from angle a0 to a1 (degrees, anticlockwise from
// the right): a smile is 200 to 340
void penArc(const Pen &p, float x, float y, float r, float a0, float a1, float w, uint16_t color) {
  const int STEPS = 8;
  float px = x + r * cosf(a0 * DEG_TO_RAD), py = y + r * sinf(a0 * DEG_TO_RAD);
  for (int i = 1; i <= STEPS; i++) {
    float a = (a0 + (a1 - a0) * i / STEPS) * DEG_TO_RAD;
    float nx = x + r * cosf(a), ny = y + r * sinf(a);
    penLine(p, px, py, nx, ny, w, color);
    px = nx;
    py = ny;
  }
}

// A filled slice of an ellipse, from angle a0 to a1 (180 to 360: its lower half)
void penPie(const Pen &p, float x, float y, float rx, float ry, float a0, float a1, uint16_t color) {
  const int STEPS = 12;
  float px = x + rx * cosf(a0 * DEG_TO_RAD), py = y + ry * sinf(a0 * DEG_TO_RAD);
  for (int i = 1; i <= STEPS; i++) {
    float a = (a0 + (a1 - a0) * i / STEPS) * DEG_TO_RAD;
    float nx = x + rx * cosf(a), ny = y + ry * sinf(a);
    penTri(p, x, y, px, py, nx, ny, color);
    px = nx;
    py = ny;
  }
}

// A star with `points` points, r from its middle to a point; inner says how
// thin the points are
void penStar(const Pen &p, float x, float y, float r, int points, float inner, uint16_t color) {
  float step = 2 * HALF_TURN / points;
  for (int i = 0; i < points; i++) {
    float a = HALF_TURN / 2 + i * step;
    float ox = x + r * cosf(a), oy = y + r * sinf(a);
    float lx = x + r * inner * cosf(a - step / 2), ly = y + r * inner * sinf(a - step / 2);
    float rx = x + r * inner * cosf(a + step / 2), ry = y + r * inner * sinf(a + step / 2);
    penTri(p, x, y, lx, ly, ox, oy, color);
    penTri(p, x, y, ox, oy, rx, ry, color);
  }
}

// A little upright heart (size: heart units from its middle to its sides)
void penHeart(const Pen &p, float x, float y, float size, uint16_t color) {
  int px, py;
  penPoint(p, x, y, px, py);
  drawHeart(px, py, size * (p.wide + p.tall) / 2, color, p.tilt);
}

uint16_t rgbColor(const uint8_t c[3]) {
  return RGB565(c[0], c[1], c[2]);
}

// The heart's own colour at (x, y), lit up by p.flash
uint16_t faceColorAt(const Pen &p, float x, float y) {
  static const uint8_t RAINBOW[6][3] = {{235, 35, 50}, {255, 140, 30}, {255, 225, 40},
                                        {50, 200, 90}, {40, 130, 245}, {150, 70, 225}};
  const HeartFace &f = *p.face;
  float down = fminf(fmaxf((1.24f - y) / 2.24f, 0), 1);   // 0 at the top of the lobes, 1 at the tip
  uint8_t c[3];
  for (int i = 0; i < 3; i++) {
    float v = f.rgb[i];
    if (f.paint == PAINT_FADE) v = f.rgb[i] + (f.rgb2[i] - f.rgb[i]) * down;
    if (f.paint == PAINT_RAINBOW) v = RAINBOW[min((int)(down * 6), 5)][i];
    if (f.paint == PAINT_RIBS) v *= 0.68f + 0.32f * sqrtf(fabsf(cosf(x * 4.2f)));   // a pumpkin's ribs
    c[i] = (uint8_t)(v + (FLASH_RGB[i] - v) * p.flash);
  }
  return rgbColor(c);
}

// The heart itself, in its colour or pattern. Patterns change only from top
// to bottom (or for PAINT_RIBS, side to side), so their colours are worked
// out once into a table: quick enough for every frame.
void faceBody(const Pen &p) {
  bool solid = p.face->paint == PAINT_SOLID, ribs = p.face->paint == PAINT_RIBS;
  uint16_t solidColor = faceColorAt(p, 0, 0);
  const int SHADES = 64;
  uint16_t shade[SHADES];
  if (!solid) {
    for (int i = 0; i < SHADES; i++) {
      float f = (i + 0.5f) / SHADES;
      shade[i] = ribs ? faceColorAt(p, -1.2f + 2.4f * f, 0) : faceColorAt(p, 0, 1.24f - 2.24f * f);
    }
  }
  uint16_t *fb = gfx->getFramebuffer();
  int reach = (int)((1.26f + fabsf(p.mid - 0.12f)) * fmaxf(p.wide, p.tall)) + 2;
  int cx = (int)p.cx, cy = (int)p.cy;
  for (int py = cy - reach; py <= cy + reach; py++) {
    if (py < 0 || py >= SCREEN_H) continue;
    float dy = p.cy - py;   // up is positive
    int runStart = -1;
    for (int px = cx - reach; px <= cx + reach + 1; px++) {
      float dx = px - p.cx;
      float x = (p.c * dx + p.s * dy) / p.wide, y = (p.c * dy - p.s * dx) / p.tall + p.mid;
      bool inside = px <= cx + reach && insideHeart(x, y);
      if (!solid) {   // a pattern: colour each pixel
        if (inside && px >= 0 && px < SCREEN_W) {
          float f = ribs ? (x + 1.2f) / 2.4f : (1.24f - y) / 2.24f;
          uint16_t color = shade[min(max((int)(f * SHADES), 0), SHADES - 1)];
          if (fb) fb[py * SCREEN_W + px] = color;
          else gfx->drawPixel(px, py, color);
        }
        continue;
      }
      if (inside && runStart < 0) runStart = px;
      if (!inside && runStart >= 0) {
        gfx->drawFastHLine(runStart, py, px - runStart, solidColor);
        runStart = -1;
      }
    }
  }
}

// ---- Bits that faces share ----
const uint16_t FACE_INK   = RGB565(45, 20, 30);    // eyes and mouths
const uint16_t FACE_WHITE = RGB565(255, 255, 255);

// Eyes blink for a moment every few seconds
bool blinking(unsigned long now) {
  return now % 4300 < 140;
}

// Two round eyes with a sparkle, at (-x, y) and (x, y)
void faceEyes(const Pen &p, float x, float y, float r) {
  for (int side = -1; side <= 1; side += 2) {
    if (blinking(p.now)) {
      penLine(p, side * x - r * 0.8f, y, side * x + r * 0.8f, y, 0.045f, FACE_INK);
      continue;
    }
    penEllipse(p, side * x, y, r * 0.82f, r, 0, FACE_INK);
    penCircle(p, side * x + r * 0.3f, y + r * 0.38f, r * 0.3f, FACE_WHITE);
  }
}

void faceCheeks(const Pen &p, float x, float y, uint16_t color) {
  penEllipse(p, -x, y, 0.13f, 0.075f, 0, color);
  penEllipse(p, x, y, 0.13f, 0.075f, 0, color);
}

// A twinkle, 0.6-1, different for each `seed`
float twinkle(unsigned long now, int seed) {
  return 0.8f + 0.2f * sinf(now / 260.0f + seed * 1.7f);
}

// ---- Each face's extras ----
// Drawn behind the heart (ears, wings, horns...): only what sticks out shows
void faceBehind(int id, const Pen &p) {
  switch (id) {
    case 6: {   // Cupid's arrow: the shaft goes right through
      penLine(p, -1.38f, -0.52f, 1.22f, 0.78f, 0.075f, RGB565(255, 205, 90));
      break;
    }
    case 10: {   // Love bug: head and feelers
      uint16_t black = RGB565(25, 20, 30);
      for (int side = -1; side <= 1; side += 2) {
        penLine(p, side * 0.08f, 1.2f, side * 0.32f, 1.52f, 0.04f, black);
        penCircle(p, side * 0.32f, 1.52f, 0.07f, black);
      }
      penEllipse(p, 0, 1.08f, 0.25f, 0.18f, 0, black);
      break;
    }
    case 11: {   // Kitty: ears
      uint16_t fur = rgbColor(p.face->rgb), inner = RGB565(255, 170, 195);
      for (int side = -1; side <= 1; side += 2) {
        penTri(p, side * 0.98f, 0.82f, side * 0.22f, 1.12f, side * 0.8f, 1.62f, fur);
        penTri(p, side * 0.82f, 0.98f, side * 0.4f, 1.14f, side * 0.74f, 1.44f, inner);
      }
      break;
    }
    case 12: {   // Angel: wings and a halo
      for (int side = -1; side <= 1; side += 2) {
        const float feathers[3][5] = {{1.12f, 0.78f, 0.34f, 0.13f, 0.55f},   // x, y, length, width, slant
                                      {1.2f, 0.52f, 0.32f, 0.12f, 0.28f},
                                      {1.14f, 0.28f, 0.26f, 0.1f, 0.0f}};
        for (auto &f : feathers) penEllipse(p, side * f[0], f[1], f[2] + 0.03f, f[3] + 0.03f, side * f[4], RGB565(190, 195, 220));
        for (auto &f : feathers) penEllipse(p, side * f[0], f[1], f[2], f[3], side * f[4], RGB565(248, 248, 255));
      }
      penEllipse(p, 0, 1.48f, 0.44f, 0.13f, 0, RGB565(255, 210, 70));
      penEllipse(p, 0, 1.48f, 0.31f, 0.06f, 0, COL_BG);
      break;
    }
    case 13: {   // Little devil: horns and a tail
      uint16_t horn = RGB565(150, 10, 35), tail = rgbColor(p.face->rgb);
      for (int side = -1; side <= 1; side += 2) penTri(p, side * 0.8f, 1.0f, side * 0.36f, 1.17f, side * 0.86f, 1.6f, horn);
      penLine(p, 0.0f, -0.85f, 0.42f, -1.08f, 0.08f, tail);
      penLine(p, 0.42f, -1.08f, 0.85f, -0.92f, 0.08f, tail);
      penLine(p, 0.85f, -0.92f, 1.02f, -0.62f, 0.08f, tail);
      penTri(p, 1.1f, -0.3f, 0.85f, -0.62f, 1.22f, -0.7f, tail);
      break;
    }
    case 15: {   // Reindeer: antlers and ears
      uint16_t antler = RGB565(220, 175, 115), ear = RGB565(190, 120, 70);
      for (int side = -1; side <= 1; side += 2) {
        penLine(p, side * 0.45f, 1.05f, side * 0.72f, 1.66f, 0.075f, antler);
        penLine(p, side * 0.56f, 1.3f, side * 0.94f, 1.42f, 0.065f, antler);
        penLine(p, side * 0.66f, 1.52f, side * 0.46f, 1.78f, 0.06f, antler);
        penEllipse(p, side * 1.1f, 0.95f, 0.26f, 0.11f, side * 0.45f, ear);
      }
      break;
    }
    case 16:   // Pumpkin: stem and leaf
      penLine(p, 0, 0.92f, 0.07f, 1.32f, 0.13f, RGB565(70, 135, 40));
      penEllipse(p, 0.3f, 1.2f, 0.17f, 0.07f, 0.45f, RGB565(100, 190, 70));
      break;
  }
}

// Drawn on the heart
void faceFront(int id, const Pen &p) {
  switch (id) {
    case 1:   // Cutie
      faceCheeks(p, 0.62f, 0.04f, RGB565(255, 80, 135));
      faceEyes(p, 0.36f, 0.3f, 0.13f);
      penArc(p, 0, 0.06f, 0.14f, 205, 335, 0.05f, FACE_INK);
      break;
    case 2:   // Lovestruck: heart eyes and a big grin
      penHeart(p, -0.38f, 0.33f, 0.2f, RGB565(230, 25, 60));
      penHeart(p, 0.38f, 0.33f, 0.2f, RGB565(230, 25, 60));
      penPie(p, 0, 0.0f, 0.38f, 0.32f, 180, 360, RGB565(120, 30, 25));
      penEllipse(p, 0, -0.24f, 0.17f, 0.075f, 0, RGB565(255, 105, 115));
      break;
    case 3:   // Cheeky: a wink and a tongue
      if (blinking(p.now)) penLine(p, -0.46f, 0.3f, -0.26f, 0.3f, 0.045f, FACE_INK);
      else {
        penEllipse(p, -0.36f, 0.3f, 0.105f, 0.13f, 0, FACE_INK);
        penCircle(p, -0.32f, 0.35f, 0.04f, FACE_WHITE);
      }
      penArc(p, 0.36f, 0.24f, 0.12f, 20, 160, 0.055f, FACE_INK);
      penEllipse(p, 0.1f, -0.27f, 0.11f, 0.14f, 0, RGB565(255, 90, 125));
      penLine(p, 0.1f, -0.2f, 0.1f, -0.33f, 0.025f, RGB565(200, 45, 85));
      penArc(p, 0, 0.1f, 0.3f, 205, 335, 0.055f, FACE_INK);
      break;
    case 4: {   // Too cool: sunglasses and a smirk
      uint16_t lens = RGB565(15, 15, 25), glint = RGB565(170, 170, 230);
      penLine(p, -0.66f, 0.45f, 0.66f, 0.45f, 0.06f, lens);
      for (int side = -1; side <= 1; side += 2) {
        penEllipse(p, side * 0.36f, 0.33f, 0.26f, 0.17f, 0, lens);
        penLine(p, side * 0.36f - 0.15f, 0.31f, side * 0.36f - 0.07f, 0.41f, 0.035f, glint);
      }
      penArc(p, 0.12f, 0.06f, 0.2f, 215, 320, 0.05f, FACE_INK);
      break;
    }
    case 5: {   // Smooch: closed eyes and a kiss
      uint16_t lips = RGB565(225, 20, 70);
      faceCheeks(p, 0.62f, 0.06f, RGB565(255, 110, 150));
      for (int side = -1; side <= 1; side += 2) {
        penArc(p, side * 0.36f, 0.38f, 0.11f, 200, 340, 0.05f, FACE_INK);
        penLine(p, side * 0.46f, 0.34f, side * 0.53f, 0.29f, 0.035f, FACE_INK);
      }
      penEllipse(p, -0.085f, -0.12f, 0.12f, 0.07f, 0.35f, lips);
      penEllipse(p, 0.085f, -0.12f, 0.12f, 0.07f, -0.35f, lips);
      penEllipse(p, 0, -0.22f, 0.17f, 0.085f, 0, lips);
      penLine(p, -0.14f, -0.175f, 0.14f, -0.175f, 0.02f, RGB565(140, 0, 40));
      penHeart(p, 0.5f, -0.32f, 0.1f, lips);
      break;
    }
    case 6: {   // Cupid's arrow: the head and the feathers, outside the heart
      const float ax = -1.38f, ay = -0.52f, bx = 1.22f, by = 0.78f;
      float len = sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
      float dx = (bx - ax) / len, dy = (by - ay) / len, nx = -dy, ny = dx;
      penTri(p, bx + dx * 0.3f, by + dy * 0.3f, bx + nx * 0.15f, by + ny * 0.15f, bx - nx * 0.15f, by - ny * 0.15f,
             RGB565(255, 205, 90));
      for (int k = 0; k < 2; k++) {
        float t = 0.04f + k * 0.16f;
        for (int side = -1; side <= 1; side += 2)
          penTri(p, ax + dx * t, ay + dy * t, ax + dx * (t + 0.2f), ay + dy * (t + 0.2f),
                 ax + dx * (t - 0.06f) + side * nx * 0.16f, ay + dy * (t - 0.06f) + side * ny * 0.16f, RGB565(255, 235, 240));
      }
      break;
    }
    case 8: {   // Golden: sparkles
      const float spots[5][3] = {{-1.02f, 1.18f, 0.2f}, {1.12f, 0.02f, 0.15f}, {0.98f, 1.32f, 0.12f},
                                 {-0.98f, -0.5f, 0.12f}, {0.42f, 0.78f, 0.13f}};
      for (int i = 0; i < 5; i++) penStar(p, spots[i][0], spots[i][1], spots[i][2] * twinkle(p.now, i), 4, 0.28f, RGB565(255, 250, 215));
      break;
    }
    case 9: {   // Starry night: a crescent moon and stars
      penCircle(p, 0.42f, 0.62f, 0.2f, RGB565(255, 235, 150));
      penCircle(p, 0.51f, 0.69f, 0.17f, faceColorAt(p, 0.51f, 0.69f));
      const float stars[10][2] = {{-0.62f, 0.72f}, {-0.28f, 0.98f}, {-0.8f, 0.32f}, {-0.28f, 0.42f}, {0.12f, 0.2f},
                                  {0.66f, 0.12f}, {-0.42f, -0.12f}, {0.28f, -0.32f}, {-0.05f, -0.62f}, {0.82f, 0.5f}};
      for (int i = 0; i < 10; i++) penCircle(p, stars[i][0], stars[i][1], (i % 3 ? 0.028f : 0.042f) * twinkle(p.now, i), FACE_WHITE);
      penStar(p, -0.48f, 0.5f, 0.11f * twinkle(p.now, 11), 4, 0.3f, FACE_WHITE);
      penStar(p, 0.2f, -0.06f, 0.09f * twinkle(p.now, 12), 4, 0.3f, FACE_WHITE);
      break;
    }
    case 10: {   // Love bug: spots, wing line and eyes
      uint16_t black = RGB565(25, 20, 30);
      penLine(p, 0, 0.96f, 0, -0.96f, 0.045f, black);
      const float spots[3][3] = {{0.48f, 0.66f, 0.15f}, {0.62f, 0.14f, 0.13f}, {0.3f, -0.36f, 0.12f}};
      for (auto &s : spots) {
        penCircle(p, -s[0], s[1], s[2], black);
        penCircle(p, s[0], s[1], s[2], black);
      }
      penCircle(p, -0.09f, 1.14f, 0.04f, FACE_WHITE);
      penCircle(p, 0.09f, 1.14f, 0.04f, FACE_WHITE);
      break;
    }
    case 11: {   // Kitty: eyes, nose, whiskers and a "w" mouth
      uint16_t whisker = RGB565(140, 125, 125);
      faceCheeks(p, 0.6f, -0.12f, RGB565(255, 180, 200));
      for (int side = -1; side <= 1; side += 2) {
        penLine(p, side * 0.44f, 0.1f, side * 0.95f, 0.2f, 0.025f, whisker);
        penLine(p, side * 0.44f, 0.02f, side * 0.98f, 0.0f, 0.025f, whisker);
        penLine(p, side * 0.44f, -0.06f, side * 0.9f, -0.2f, 0.025f, whisker);
      }
      faceEyes(p, 0.34f, 0.34f, 0.12f);
      penTri(p, -0.075f, 0.14f, 0.075f, 0.14f, 0, 0.05f, RGB565(255, 120, 150));
      penArc(p, -0.065f, 0.04f, 0.065f, 200, 360, 0.035f, FACE_INK);
      penArc(p, 0.065f, 0.04f, 0.065f, 180, 340, 0.035f, FACE_INK);
      break;
    }
    case 12:   // Angel: peaceful closed eyes
      faceCheeks(p, 0.6f, 0.06f, RGB565(255, 140, 170));
      penArc(p, -0.34f, 0.36f, 0.11f, 200, 340, 0.05f, FACE_INK);
      penArc(p, 0.34f, 0.36f, 0.11f, 200, 340, 0.05f, FACE_INK);
      penArc(p, 0, 0.1f, 0.15f, 210, 330, 0.05f, FACE_INK);
      break;
    case 13:   // Little devil: eyebrows, eyes and a grin with a fang
      for (int side = -1; side <= 1; side += 2) penLine(p, side * 0.54f, 0.52f, side * 0.2f, 0.42f, 0.055f, FACE_INK);
      faceEyes(p, 0.35f, 0.28f, 0.1f);
      penArc(p, 0, 0.12f, 0.33f, 205, 335, 0.055f, FACE_INK);
      penTri(p, 0.1f, -0.17f, 0.21f, -0.15f, 0.16f, -0.28f, FACE_WHITE);
      break;
    case 14: {   // Santa hat
      uint16_t hat = RGB565(185, 10, 30), fur = RGB565(245, 245, 250);
      faceCheeks(p, 0.6f, 0.04f, RGB565(255, 130, 140));
      faceEyes(p, 0.34f, 0.3f, 0.12f);
      penArc(p, 0, 0.08f, 0.18f, 205, 335, 0.05f, FACE_INK);
      penTri(p, -0.86f, 0.98f, 0.82f, 1.06f, 0.12f, 1.78f, hat);
      penTri(p, 0.12f, 1.78f, 0.5f, 1.2f, 0.88f, 1.52f, hat);
      penLine(p, -0.94f, 0.98f, 0.9f, 1.06f, 0.24f, fur);
      penCircle(p, 0.9f, 1.52f, 0.15f, fur);
      break;
    }
    case 15:   // Reindeer: eyes and a shiny red nose
      faceEyes(p, 0.34f, 0.36f, 0.11f);
      penArc(p, 0, 0.0f, 0.3f, 235, 305, 0.045f, FACE_INK);
      penCircle(p, 0, 0.04f, 0.16f, RGB565(235, 25, 35));
      penCircle(p, -0.05f, 0.09f, 0.045f, RGB565(255, 170, 170));
      break;
    case 16: {   // Pumpkin: a glowing jack-o'-lantern face
      uint16_t glow = RGB565(255, 230, 90);
      penTri(p, -0.56f, 0.18f, -0.16f, 0.18f, -0.36f, 0.5f, glow);
      penTri(p, 0.56f, 0.18f, 0.16f, 0.18f, 0.36f, 0.5f, glow);
      penTri(p, -0.08f, 0.02f, 0.08f, 0.02f, 0, 0.14f, glow);
      penPie(p, 0, -0.1f, 0.5f, 0.32f, 180, 360, glow);
      const float teeth[3][4] = {{-0.26f, -0.1f, -0.13f, -0.2f}, {0.13f, -0.1f, 0.26f, -0.2f}, {-0.06f, -0.32f, 0.06f, -0.44f}};
      for (auto &t : teeth) {   // left, top, right, bottom
        uint16_t c = faceColorAt(p, (t[0] + t[2]) / 2, (t[1] + t[3]) / 2);
        penTri(p, t[0], t[1], t[2], t[1], t[2], t[3], c);
        penTri(p, t[0], t[1], t[2], t[3], t[0], t[3], c);
      }
      break;
    }
    case 17:   // Frosty: a snowflake
      for (int i = 0; i < 6; i++) {
        float a = i * HALF_TURN / 3 + HALF_TURN / 2, c = cosf(a), s = sinf(a);
        float cx = 0, cy = 0.15f;
        penLine(p, cx, cy, cx + 0.44f * c, cy + 0.44f * s, 0.05f, FACE_WHITE);
        for (int side = -1; side <= 1; side += 2) {
          float b = a + side * 0.8f;
          float bx = cx + 0.26f * c, by = cy + 0.26f * s;
          penLine(p, bx, by, bx + 0.13f * cosf(b), by + 0.13f * sinf(b), 0.04f, FACE_WHITE);
        }
      }
      break;
  }
}

// A heartface centred on (cx, cy), `size` pixels per heart unit, turned
// anticlockwise by `tilt` and squashed by `squash` like drawHeart().
// flash: 0-1, lit up; edgeOn: 0 = facing you, 1 = seen edge-on (half way
// through flipping over to another face).
void drawFace(int id, int cx, int cy, float size, float tilt, float squash, float flash, float edgeOn, unsigned long now) {
  if (id < 0 || id >= FACE_COUNT) id = 0;
  const HeartFace &f = FACES[id];
  Pen p;
  float sz = size * f.scale;
  p.cx = cx;
  p.cy = cy;
  p.tilt = tilt;
  p.c = cosf(tilt);
  p.s = sinf(tilt);
  p.wide = sz * (1 + squash) * fmaxf(1 - edgeOn, 0.03f);
  p.tall = sz * (1 - squash);
  p.mid = 0.12f + f.lift;
  p.flash = fminf(fmaxf(flash, 0), 1);
  p.face = &f;
  p.now = now;
  faceBehind(id, p);
  faceBody(p);
  if (f.shine) {
    uint8_t white[3] = {255, 255, 255};
    uint16_t under = faceColorAt(p, -0.55f, 0.67f);   // the heart's colour there, half way to white
    uint8_t c[3] = {(uint8_t)((under >> 11) << 3), (uint8_t)(((under >> 5) & 0x3F) << 2), (uint8_t)((under & 0x1F) << 3)};
    penEllipse(p, -0.55f, 0.67f, 0.17f, 0.1f, 0, id == 0 ? COL_SHINE : mixColor(c, white, 0.5f));
  }
  faceFront(id, p);
}

// Which face to show while a heart from someone else beats: theirs for a few
// seconds, flipping over to it and back again. `since`: ms since it arrived.
void arrivalFace(int mine, int theirs, unsigned long since, int &face, float &edgeOn) {
  face = mine;
  edgeOn = 0;
  if (theirs == mine || since >= SENDER_FACE_MS + FACE_FLIP_MS) return;
  float half = FACE_FLIP_MS / 2.0f;
  float in = fabsf((float)since - half), out = fabsf((float)since - (SENDER_FACE_MS + half));
  float nearest = fminf(in, out) / half;   // 0 at the moment the faces swap
  edgeOn = nearest < 1 ? cosf(nearest * HALF_TURN / 2) : 0;
  if (since >= half && since < SENDER_FACE_MS + half) face = theirs;
}

// A QR code in a white square (with the quiet margin scanners need), at most
// `box` pixels wide, centred on cx
void drawQr(int cx, int top, int box, const uint8_t *modules, int size) {
  const int quiet = 3;
  int n = size + 2 * quiet;
  int scale = box / n;
  if (scale < 1) scale = 1;
  int x0 = cx - n * scale / 2;
  gfx->fillRect(x0, top, n * scale, n * scale, RGB565(255, 255, 255));
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      if (!modules[y * size + x]) continue;
      int run = 1;   // draw runs of dark modules as one rectangle
      while (x + run < size && modules[y * size + x + run]) run++;
      gfx->fillRect(x0 + (quiet + x) * scale, top + (quiet + y) * scale, run * scale, scale, RGB565(0, 0, 0));
      x += run - 1;
    }
  }
}

// Draws text centred on cx, wrapped at spaces to lines of at most maxChars
int drawWrapped(const char *text, int cx, int y, int size, uint16_t color, int maxChars) {
  char line[48];
  while (*text) {
    const char *nl = strchr(text, '\n');   // a line break forces a new line
    int len = nl ? nl - text : strlen(text);
    int take = len;
    if (len > maxChars) {
      take = maxChars;
      while (take > 0 && text[take] != ' ') take--;
      if (take == 0) take = maxChars;
    }
    if (take > (int)sizeof line - 1) take = sizeof line - 1;
    memcpy(line, text, take);
    line[take] = 0;
    drawCentered(line, cx, y, size, color);
    y += lineHeight(size);
    text += take;
    while (*text == ' ') text++;
    if (*text == '\n') text++;
  }
  return y;
}

// The screens for "not set up yet" and the Setup page instructions
void drawInfo(const View &v) {
  gfx->fillScreen(COL_BG);
  int cx = SCREEN_W / 2 + v.ox;
  if (v.mode == MODE_UNSET) {
    drawCentered("Heart Link", cx, 40 + v.oy, 3, COL_TEXT);
    drawFace(v.face, cx, 150 + v.oy, 50, v.tilt, v.squash, 0.4f - 0.4f * v.breath, 0, v.now);
    drawCentered("Not set up yet", cx, 240 + v.oy, 3, COL_ONLINE);
    drawCentered("Plug me into the server PC", cx, 290 + v.oy, 2, COL_DIMTEXT);
    drawCentered("and add me in the admin panel.", cx, 314 + v.oy, 2, COL_DIMTEXT);
    drawCentered(v.deviceId, cx, 400 + v.oy, 2, COL_DIMTEXT);
    return;
  }
  if (v.mode == MODE_ENROLL) {
    drawCentered(v.enrollHeading, cx, 70 + v.oy, 3, COL_TEXT);
    drawFace(v.face, cx, 190 + v.oy, 50, v.tilt, v.squash, 0.4f - 0.4f * v.breath, 0, v.now);
    drawWrapped(v.enrollDetail, cx, 300 + v.oy, 2, COL_DIMTEXT, 28);
    return;
  }
  drawCentered(v.inviteSetup ? "Set me up" : "Setup page", cx, 14 + v.oy, 3, COL_TEXT);
  drawCentered("Scan with your phone's camera:", cx, 48 + v.oy, 2, COL_DIMTEXT);
  if (v.qrSize) drawQr(cx, 70 + v.oy, 216, v.qr, v.qrSize);
  drawCentered("or join this Wi-Fi network:", cx, 296 + v.oy, 2, COL_DIMTEXT);
  drawCentered(v.apName, cx, 318 + v.oy, 3, COL_GOOD);
  char pass[24];
  snprintf(pass, sizeof pass, "password %s", v.apPass);
  drawCentered(pass, cx, 350 + v.oy, 2, COL_GOOD);
  drawCentered("Then use the page that opens,", cx, 380 + v.oy, 2, COL_DIMTEXT);
  drawCentered("or go to 192.168.4.1", cx, 402 + v.oy, 2, COL_DIMTEXT);
  if (v.inviteSetup) drawCentered("Have your invite code ready.", cx, 426 + v.oy, 2, COL_ONLINE);
}

// Top bar: the Wi-Fi network and its signal on the left, the battery on the right
const int TOPBAR_Y = 8;        // top of its 16-pixel-high text
const int TOPBAR_MARGIN = 30;  // from the screen's sides (its corners are rounded)

// A speaker with a cross after it, 20 x 16 pixels, at (x, y): the chime is muted
void drawMutedIcon(int x, int y) {
  gfx->fillRect(x, y + 5, 4, 6, COL_PLAIN);                          // the speaker's back
  gfx->fillTriangle(x + 2, y + 8, x + 9, y + 1, x + 9, y + 15, COL_PLAIN);   // its cone
  for (int d = 0; d < 2; d++) {                                      // the cross, 2 pixels thick
    gfx->drawLine(x + 12 + d, y + 4, x + 18 + d, y + 12, COL_BAD);
    gfx->drawLine(x + 12 + d, y + 12, x + 18 + d, y + 4, COL_BAD);
  }
}

// The right side of the top bar: the battery with its level written inside
// (or "USB"), and the muted speaker before it. Returns where its left end is.
int drawTopBarRight(const View &v, int right, int y) {
  int left = right;
  if (v.hasPower && v.battery < 0) {   // no battery: running from USB
    left -= textWidth("USB", 2);
    drawText("USB", left, y + 1, 2, COL_DIMTEXT);
  } else if (v.hasPower) {
    // The battery: an outline with a nub, filled to its level, the number on top
    int pctValue = v.battery > 100 ? 100 : v.battery;
    bool low = v.battery <= 20 && !v.charging;
    int bw = 44, bh = 22, bx = right - bw - 3, by = y - 3;
    uint16_t edge = low ? COL_BAD : COL_PLAIN;
    uint16_t level = v.charging ? COL_BATT_CHARGE : low ? COL_BATT_LOW : COL_BATT;
    gfx->drawRoundRect(bx, by, bw, bh, 4, edge);
    gfx->fillRoundRect(bx + bw, by + 7, 3, 8, 1, edge);
    int fill = (bw - 4) * pctValue / 100;
    if (fill > 0) gfx->fillRoundRect(bx + 2, by + 2, fill, bh - 4, 2, level);
    char pct[4];
    snprintf(pct, sizeof pct, "%d", pctValue);
    drawText(pct, bx + (bw - textWidth(pct, 2)) / 2, by + (bh - 14) / 2, 2, low ? COL_BAD : RGB565(255, 255, 255));
    left = bx;
    if (v.charging) {   // a lightning bolt before it
      int mx = bx - 9, my = by + bh / 2;
      gfx->fillTriangle(mx + 3, my - 10, mx - 5, my + 1, mx, my + 1, COL_TEXT);
      gfx->fillTriangle(mx - 3, my + 10, mx + 5, my - 1, mx, my - 1, COL_TEXT);
      left = bx - 16;
    }
  }
  if (v.muted) {
    left -= left == right ? 20 : 28;
    drawMutedIcon(left, y);
  }
  return left;
}

// Top bar, all on one line: the Wi-Fi signal and the first letter of the
// network's name on the left, whether we can reach the others in the middle,
// the battery on the right
void drawTopBar(const View &v) {
  int y = TOPBAR_Y + v.oy;
  int x = TOPBAR_MARGIN + v.ox;
  int rightEnd = drawTopBarRight(v, SCREEN_W - TOPBAR_MARGIN + v.ox, y);
  for (int i = 0; i < 4; i++) {   // four bars, lit up to the signal strength
    int h = 4 + i * 4;
    gfx->fillRect(x + i * 6, y + 16 - h, 4, h, v.wifiName && i < v.wifiBars ? COL_ONLINE : COL_FAINT);
  }
  int leftEnd = x + 22;
  if (v.wifiName && v.wifiName[0]) {
    char first[2] = {v.wifiName[0], 0};
    drawText(first, x + 30, y + 1, 2, COL_PLAIN);
    leftEnd = x + 30 + textWidth(first, 2);
  }

  // Can we reach the others? (by name with one other device, by count with more)
  char status[40];
  const char *how = v.link == LINK_NEARBY ? "nearby" : "online";
  if (v.others == 0 || (!v.onlyName && v.link == LINK_NONE)) {
    snprintf(status, sizeof status, "Searching...");
  } else if (v.onlyName) {
    if (v.link == LINK_NONE) snprintf(status, sizeof status, "Looking for %s", v.onlyName);
    else snprintf(status, sizeof status, "%s %s", v.onlyName, how);
  } else {
    snprintf(status, sizeof status, "%d of %d %s", v.link == LINK_NEARBY ? v.nearby : v.reachable, v.others, how);
  }
  uint16_t statusColor = v.link == LINK_NEARBY ? COL_GOOD : v.link == LINK_ONLINE ? COL_ONLINE : COL_DIMTEXT;
  int from = leftEnd + 12, to = rightEnd - 12;   // the room between the two sides
  char shown[40];
  fitText(status, shown, sizeof shown, to - from - 16, 2);
  int w = textWidth(shown, 2) + 16;   // the dot and the text
  int sx = SCREEN_W / 2 + v.ox - w / 2;   // centred on the screen if there's room, else in the gap
  if (sx < from) sx = from;
  if (sx + w > to) sx = to - w;
  gfx->fillCircle(sx + 5, y + 8, 5, statusColor);
  drawText(shown, sx + 16, y + 1, 2, statusColor);
}

// The hearts you haven't answered yet: "\x03 3 new from Sam", or with more
// senders "\x03 2 from Sam, 1 from Alex", or if that doesn't fit, "\x03 5 new
// from 3 people". Nothing once you've sent a heart back.
void drawUnread(const View &v, int cx, int y) {
  if (v.unread <= 0) return;
  const int maxWidth = SCREEN_W - 2 * 40;   // the bottom corners are rounded
  char line[96];
  if (v.unreadSenders == 1 && v.unreadFrom && v.unreadFrom[0].name[0]) {
    snprintf(line, sizeof line, "\x03 %d new from %s", v.unread, v.unreadFrom[0].name);
  } else {
    line[0] = 0;
    bool listed = v.unreadFrom && v.unreadSenders <= MAX_UNREAD_FROM;
    for (int i = 0; listed && i < v.unreadSenders; i++) {
      size_t len = strlen(line);
      snprintf(line + len, sizeof line - len, "%s%d from %s", i ? ", " : "\x03 ", v.unreadFrom[i].count, v.unreadFrom[i].name);
    }
    if (!listed || textWidth(line, 2) > maxWidth) {
      if (v.unreadSenders > 1) snprintf(line, sizeof line, "\x03 %d new from %d people", v.unread, v.unreadSenders);
      else snprintf(line, sizeof line, "\x03 %d new", v.unread);
    }
  }
  char shown[96];
  fitText(line, shown, sizeof shown, maxWidth, 2);
  drawCentered(shown, cx, y, 2, COL_SHINE);
}

void drawView(const View &v) {
  if (v.mode != MODE_RUN) {
    drawInfo(v);
    return;
  }
  gfx->fillScreen(COL_BG);
  int cx = SCREEN_W / 2 + v.ox;
  drawTopBar(v);

  if (v.beating && v.showText) drawCentered(MESSAGE, cx, 64 + v.oy, 4, COL_TEXT);
  if (v.beating && v.fromName && v.fromName[0]) {
    char from[24];
    snprintf(from, sizeof from, "from %s", v.fromName);
    drawCentered(from, cx, 100 + v.oy, 2, COL_SHINE);
  }

  // The heart: beats when one arrives or when you tap, breathes gently otherwise
  float size = v.beating ? HEART_SIZE * (1 + BEAT_GROW * v.beat)
                         : HEART_SIZE * (0.9f + 0.03f * v.breath + BEAT_GROW * v.beat);
  int hx = HEART_X + v.ox, hy = HEART_Y + v.oy;
  drawFace(v.face, hx, hy, size, v.tilt, v.squash, v.flash, v.edgeOn, v.now);

  drawRing(v.ringX, v.ringY, v.ring);
  drawSparks(v.now, v.tilt, faceOf(v.face).spark);

  switch (v.footer) {
    case FOOT_HINT:      drawCentered("Tap the heart to send", cx, 384 + v.oy, 2, COL_DIMTEXT); break;
    case FOOT_SENDING:   drawCentered("Sending...", cx, 384 + v.oy, 2, COL_TEXT); break;
    case FOOT_DELIVERED:
      if (v.acked > 1) {
        char all[32];
        snprintf(all, sizeof all, "All %d got it \x03", v.acked);
        drawCentered(all, cx, 384 + v.oy, 2, COL_GOOD);
      } else {
        drawCentered("Delivered \x03", cx, 384 + v.oy, 2, COL_GOOD);
      }
      break;
    case FOOT_PARTIAL: {
      char some[32];
      snprintf(some, sizeof some, "%d of %d got it", v.acked, v.expected > v.acked ? v.expected : v.acked);
      drawCentered(some, cx, 384 + v.oy, 2, COL_TEXT);
      break;
    }
    case FOOT_FAILED:    drawCentered("Didn't arrive. Try again?", cx, 384 + v.oy, 2, COL_BAD); break;
    case FOOT_HOLD:      drawCentered("Keep holding for Setup page", cx, 384 + v.oy, 2, COL_ONLINE); break;
    case FOOT_MUTED:     drawCentered("Sound off", cx, 384 + v.oy, 2, COL_BAD); break;
    case FOOT_UNMUTED:   drawCentered("Sound on", cx, 384 + v.oy, 2, COL_GOOD); break;
  }

  drawUnread(v, cx, 414 + v.oy);
}

#ifdef PREVIEW
#include "qrcodegen.h"
int previewQr(const char *text, uint8_t *modules) {
  static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(7)], code[qrcodegen_BUFFER_LEN_FOR_VERSION(7)];
  if (!qrcodegen_encodeText(text, temp, code, qrcodegen_Ecc_MEDIUM, 1, 7, qrcodegen_Mask_AUTO, true)) return 0;
  int size = qrcodegen_getSize(code);
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++) modules[y * size + x] = qrcodegen_getModule(code, x, y);
  return size;
}

// Only used by tools/preview. 0 = waiting (one other device, Sam, nearby),
// 1 = just tapped, in a group of 3 linked over the internet (heart lit up, ring
// and hearts floating up), 2 = a heart arrived from Sam, 3 = Sam is out of
// reach, 4 = not set up yet, 5 = setup with a QR code (a gift, so it asks for
// an invite code), 6 = joining with an invite code, but the code wasn't found,
// 7 = can't reach the server, 8 = the chime was just muted with PWR,
// 9 = device held sideways, heart still swinging round (squashed),
// 10 = 3 unread hearts from two people in a group, 11 = 7 from four people,
// 12 = a heart arrived from Sam, showing Sam's heartface (Santa hat),
// 13 = the Setup page on a device that's set up (no invite code asked for),
// 14 = joining a new group from the Setup page, but the code wasn't found.
// 100 and up: frames of a short film (50 per second) of someone turning the
// device, for tools/preview/turn.sh.
// 200 + n: heartface n, waiting (tools/preview/faces.sh shows them all).
// 1000 and up: frames of a film (50 per second) of a heart arriving from Sam,
// whose face (Santa hat) flips in and back to this device's own (Cutie).

// The film: how far the device is turned (radians, anticlockwise) at t seconds
float filmDeviceAngle(float t) {
  struct Move { float start, length, to; };   // turn to `to` over `length` seconds
  const Move moves[] = {{0.4f, 0.35f, 1.5708f},     // a quick quarter turn
                        {1.6f, 0.45f, -1.5708f},    // flipped right over the other way
                        {2.8f, 1.2f, -0.5f},        // slowly back, most of the way
                        {4.3f, 0.25f, 0.0f}};       // and a little nudge upright
  float angle = 0;
  for (const auto &m : moves) {
    if (t <= m.start) break;
    float f = fminf((t - m.start) / m.length, 1);
    f = f * f * (3 - 2 * f);   // ease in and out, like a hand
    angle += (m.to - angle) * f;
  }
  return angle;
}

void drawScene(float value, bool) {
  int demo = value;
  View v = {};
  unsigned long arrivedAgo = 0;   // the arrival film: ms since the heart arrived
  if (demo >= 1000) {
    arrivedAgo = (unsigned long)((value - 1000) * 20);
    demo = 2;
  } else if (demo >= 200) {
    v.face = demo - 200;
    demo = 0;
  } else if (demo >= 100) {
    // Run the spring from the start of the film up to this frame; the sensor
    // is assumed to be perfect here
    float t = (value - 100) / 50;
    Spin spin = {};
    const float dt = 0.001f;
    for (float now = 0; now < t; now += dt) {
      float target = -filmDeviceAngle(now);
      float speed = -(filmDeviceAngle(now + dt) + target) / dt;
      spinStep(spin, target, speed, dt);
    }
    v.tilt = spin.tilt;
    v.squash = spin.squash;
    demo = 0;
  } else if (demo == 12) {
    arrivedAgo = 1500;
    demo = 2;
  } else if (demo == 9) {
    v.tilt = 1.2f;
    v.squash = 0.09f;
    demo = 1;   // otherwise just like 1
  }
  bool setUp = demo == 13, rejoin = demo == 14;
  if (setUp) demo = 5;
  if (rejoin) demo = 6;
  int group = demo == 10 || demo == 11 ? demo : 0;
  if (group) demo = 0;   // otherwise just like 0
  v.now = 10000;
  v.mode = demo == 4 ? MODE_UNSET : demo == 5 ? MODE_SETUP : demo == 6 || demo == 7 || demo == 12 ? MODE_ENROLL : MODE_RUN;
  static uint8_t qr[45 * 45];
  v.qrSize = previewQr("WIFI:T:WPA;S:HeartLink-2B4C;P:40718823;;", qr);
  v.qr = qr;
  v.inviteSetup = !setUp;
  v.enrollHeading = demo == 12 ? "Updating" : demo == 7 ? "Can't connect" : "Code not found";
  v.enrollDetail = demo == 12 ? "Version 2.4.1\n40%\nPlease keep me switched on."
                 : demo == 7 ? "Server name not found:\nyourname.duckdns.org\nTrying again."
                 : rejoin    ? "Hold BOOT 5 s to enter it again, or restart me to stay in my group."
                             : "Check the invite code: hold BOOT 5 s to enter it again.";
  v.deviceId = "hl3c84271a2b4c";
  v.apName = "HeartLink-2B4C";
  v.apPass = "40718823";
  v.fromName = "Sam";
  v.others = demo == 1 ? 2 : 1;
  v.onlyName = v.others == 1 ? "Sam" : nullptr;
  v.nearby = demo == 0 || demo == 2 ? 1 : 0;
  v.reachable = demo == 3 ? 0 : demo == 1 ? 2 : 1;
  v.acked = demo == 1 ? 2 : 1;
  v.expected = v.acked;
  v.link = demo == 3 ? LINK_NONE : demo == 1 ? LINK_ONLINE : LINK_NEARBY;
  if (group) {   // a group of 5
    v.others = 4;
    v.onlyName = nullptr;
    v.nearby = 1;
    v.reachable = 4;
  }
  v.beating = demo == 2;
  v.beat = demo == 2 ? 0.9f : (demo == 1 ? 0.6f : 0);
  v.breath = 0.5f;
  v.showText = true;
  // Unread hearts: none at first (0) or just after sending (1), otherwise 3
  // from Sam; in a group, from two people (10) or too many to list (11)
  static const UnreadFrom fromSam[] = {{"Sam", 3}};
  static const UnreadFrom fromGroup[] = {{"Sam", 2}, {"Alex", 1}, {"Grandma", 3}, {"Priya", 1}};
  v.unreadFrom = group ? fromGroup : fromSam;
  v.unreadSenders = group == 10 ? 2 : group == 11 ? 4 : 1;
  v.unread = group == 10 ? 3 : group == 11 ? 7 : demo <= 1 ? 0 : 3;
  v.footer = demo == 0 ? FOOT_HINT : demo == 1 ? FOOT_DELIVERED : demo == 2 ? FOOT_HINT : demo == 8 ? FOOT_MUTED : FOOT_FAILED;
  v.muted = demo == 3 || demo == 8;
  v.flash = demo == 1 ? 0.6f : 0;
  v.ring = demo == 1 ? 0.35f : -1;
  v.ringX = 250;
  v.ringY = 300;
  const char *wifi[] = {"HomeNet", "Sam's iPhone", "A-very-long-network-name", nullptr};
  v.wifiName = demo < 4 ? wifi[demo] : demo == 8 ? wifi[2] : nullptr;
  v.wifiBars = demo == 8 ? 3 : 4 - demo;
  v.hasPower = true;
  v.battery = demo == 0 ? 76 : demo == 1 ? 42 : demo == 2 ? -1 : demo == 8 ? 100 : 12;
  v.charging = demo == 1;
  if (arrivedAgo) {
    const int MINE = 1, SAMS = 14;   // Cutie here, Santa hat on Sam's
    v.now = 10000 + arrivedAgo;
    float t = (arrivedAgo % 1000) / 1000.0f;   // like heartbeat() in the sketch: lub-dub, then a pause
    v.beat = fmaxf(t < 0.14f ? sinf(t / 0.14f * HALF_TURN) : 0, t > 0.2f && t < 0.34f ? 0.6f * sinf((t - 0.2f) / 0.14f * HALF_TURN) : 0);
    v.showText = (arrivedAgo / 500) % 2 == 0;
    v.beating = true;
    arrivalFace(MINE, SAMS, arrivedAgo, v.face, v.edgeOn);
  }
  for (auto &s : sparks) s.alive = false;
  if (demo == 1) {
    for (int i = 0; i < 10; i++) {
      float a = (i - 4.5f) * 0.3f;
      sparks[i] = {250, 300, sinf(a) * 130, -150 - (i % 3) * 40.0f, v.now - 200 - (i % 4) * 150, true};
    }
  }
  drawView(v);
}
#endif
// ==== SCENE END ====

// ==== LINK START ====
// How the devices of a group reach each other. Version 2: groups of any size.
//
// A device is set up in the admin panel (heart_link_server/admin-panel.ps1)
// over USB. The panel stores the device's name, its group and the group's
// secret key, the server's address and a login of its own in the device's
// flash memory. Nothing personal is compiled into the sketch.
//
// Two routes, used side by side:
//  1. Direct radio (ESP-NOW broadcast), to devices nearby. Frames take turns
//     between Espressif's long-range mode and the ordinary 1 Mbps rate.
//  2. The internet (MQTT over TLS), through your Mosquitto server, at any
//     distance. The server only lets a device into its own group's topics,
//     and only lets it send as itself.
// Every message is signed with the group's key (HMAC-SHA256), and carries a
// counter that always goes up, so devices ignore anything from outside the
// group, and old messages played back again.
//
// Messages:
//   HELLO  every second over the radio: "I'm here, I'm <name>"
//   HEART  a heart for everyone in the group; re-sent until confirmed
//   GOT_IT "I got your heart number N", sent back the way it came
// Each device numbers its own hearts, so a heart that arrives twice (or by
// both routes) is only counted once.

DeviceConfig cfg;
String serverCa;                   // your server's certificate authority (PEM)
Preferences prefs;
uint8_t myMac[6];
char myId[15];                     // "hl" + the 12 hex digits of the MAC address
uint32_t myGroup = 0;              // cfg.group as a number
Peer peers[MAX_PEERS];
QueueHandle_t inbox;               // radio and server hand messages over here

uint16_t nextSeq;                  // number for the next heart we send
uint16_t sendingSeq;               // the heart we're delivering
int sendTries = 0;
unsigned long lastTryMs = 0;
SendState sendState = SEND_IDLE;
unsigned long sendStateMs = 0;     // when sendState last changed
int sendExpected = 0;              // devices reachable when we sent it
int sendAcked = 0;                 // devices that confirmed it
char lastFromName[16] = "";        // who sent the latest heart we received
uint8_t lastFromFace = 0;          // ... and their heartface
uint8_t myFace = 0;                // this device's heartface (FACES), chosen on the Setup page
char inviteCode[16] = "";          // an invite code entered on the Setup page, until used
bool joiningNewGroup = false;      // set up already, but leaving its group to join with inviteCode

uint32_t nextCounter = 1, counterLimit = 0;

volatile bool mqttConnected = false;
volatile bool announceNow = false;     // (re)connected: publish our status
esp_mqtt_client_handle_t mqtt = nullptr;
char myMsgTopic[64], myStatusTopic[64], groupMsgTopic[64], groupStatusTopic[64];
char statusOnline[256], statusOffline[200];
volatile bool portalActive = false;   // Setup page open (see PORTAL)
WiFiMulti wifiMulti;

const uint8_t BROADCAST_ADDR[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
const uint8_t ADMIN_MAC[6] = {0x02, 0, 0, 0, 0, 0};   // the admin panel's test hearts
const unsigned long HELLO_EVERY_MS    = 1000;
const unsigned long ANNOUNCE_EVERY_MS = 30000;   // re-tell the server we're online
const unsigned long LINK_TIMEOUT_MS   = 7000;    // not "nearby" if nothing heard for this long
const unsigned long RETRY_MS          = 250;
const int           MAX_TRIES         = 12;      // ~3 s of trying
const uint32_t      COUNTER_BLOCK     = 4096;    // counters reserved per flash write

// ---- Settings stored on the device ----------------------------------------

bool parseHex(const char *hex, uint8_t *out, size_t n) {
  if (strlen(hex) != n * 2) return false;
  for (size_t i = 0; i < n; i++) {
    char byteText[3] = {hex[2 * i], hex[2 * i + 1], 0};
    char *end;
    out[i] = (uint8_t)strtoul(byteText, &end, 16);
    if (*end) return false;
  }
  return true;
}

void copyText(char *dst, size_t size, const char *src) {
  strncpy(dst, src ? src : "", size - 1);
  dst[size - 1] = 0;
}

// ---- Unread hearts ----
// Hearts that arrived since you last sent one, so you can see what you
// missed while muted or away. Sending a heart (it goes to everyone) clears
// them. Kept in flash, so a restart or a flat battery doesn't lose them.
struct UnreadStore {
  uint16_t total;
  uint8_t senders;                     // how many devices sent them (may be more than are listed)
  UnreadFrom from[MAX_UNREAD_FROM];
};
UnreadStore unread = {};

void unreadSave() {
  prefs.begin("heartlink", false);
  if (unread.total) prefs.putBytes("unread", &unread, sizeof unread);
  else prefs.remove("unread");
  prefs.end();
}

void unreadBegin() {
  prefs.begin("heartlink", true);
  if (prefs.getBytesLength("unread") != sizeof unread || prefs.getBytes("unread", &unread, sizeof unread) != sizeof unread) unread = {};
  prefs.end();
  if (unread.total) Serial.printf("%d unread heart(s)\n", unread.total);
}

void unreadAdd(const char *name) {
  if (unread.total < 9999) unread.total++;
  int listed = min((int)unread.senders, MAX_UNREAD_FROM);
  int i = 0;
  while (i < listed && strcmp(unread.from[i].name, name) != 0) i++;
  if (i == listed) {
    if (unread.senders < 255) unread.senders++;
    if (i < MAX_UNREAD_FROM) {
      copyText(unread.from[i].name, sizeof unread.from[i].name, name);
      unread.from[i].count = 0;
    }
  }
  if (i < MAX_UNREAD_FROM && unread.from[i].count < 9999) unread.from[i].count++;
  unreadSave();
}

void unreadClear() {
  if (!unread.total) return;
  unread = {};
  unreadSave();
}

void loadConfig() {
  memset(&cfg, 0, sizeof cfg);
  prefs.begin("heartlink", true);
  copyText(cfg.name, sizeof cfg.name, prefs.getString("name", "").c_str());
  copyText(cfg.group, sizeof cfg.group, prefs.getString("group", "").c_str());
  copyText(cfg.groupName, sizeof cfg.groupName, prefs.getString("gname", "").c_str());
  copyText(cfg.host, sizeof cfg.host, prefs.getString("host", "").c_str());
  copyText(cfg.user, sizeof cfg.user, prefs.getString("user", "").c_str());
  copyText(cfg.pass, sizeof cfg.pass, prefs.getString("pass", "").c_str());
  cfg.port = prefs.getUShort("port", 8883);
  serverCa = prefs.getString("ca", "");
  bool haveKey = prefs.getBytes("key", cfg.key, sizeof cfg.key) == sizeof cfg.key;
  String wifiJson = prefs.getString("wifi", "[]");
  copyText(inviteCode, sizeof inviteCode, prefs.getString("invite", "").c_str());
  myFace = prefs.getUChar("face", 0);
  if (myFace >= FACE_COUNT) myFace = 0;
  prefs.end();

  JsonDocument doc;
  if (!deserializeJson(doc, wifiJson)) {
    for (JsonObject n : doc.as<JsonArray>()) {
      if (cfg.wifiCount >= MAX_WIFI) break;
      copyText(cfg.wifi[cfg.wifiCount].ssid, sizeof cfg.wifi[0].ssid, n["s"] | "");
      copyText(cfg.wifi[cfg.wifiCount].pass, sizeof cfg.wifi[0].pass, n["p"] | "");
      if (cfg.wifi[cfg.wifiCount].ssid[0]) cfg.wifiCount++;
    }
  }
  cfg.ok = haveKey && cfg.name[0] && strlen(cfg.group) == 8 && cfg.host[0] && cfg.user[0];
  myGroup = strtoul(cfg.group, nullptr, 16);
  // An invite code entered on the Setup page of a device that's set up already
  // (say, one removed from its group): until the code works, behave like a
  // device that isn't set up yet, which joins with it. The old settings stay
  // in flash, so if the code doesn't work, a restart goes back to them.
  joiningNewGroup = cfg.ok && inviteCode[0] && HAVE_SERVER_CONFIG;
  if (joiningNewGroup) cfg.ok = false;
}

void saveWifiList() {
  JsonDocument doc;
  JsonArray list = doc.to<JsonArray>();
  for (int i = 0; i < cfg.wifiCount; i++) {
    JsonObject n = list.add<JsonObject>();
    n["s"] = cfg.wifi[i].ssid;
    n["p"] = cfg.wifi[i].pass;
  }
  String text;
  serializeJson(doc, text);
  prefs.begin("heartlink", false);
  prefs.putString("wifi", text);
  prefs.end();
}

// Puts a network first in the list (or updates it, if it's already there). The
// list is full at MAX_WIFI: then the oldest network is forgotten.
void rememberWifi(const char *ssid, const char *pass) {
  WifiNetwork keep[MAX_WIFI];
  int n = 0;
  copyText(keep[n].ssid, sizeof keep[n].ssid, ssid);
  copyText(keep[n].pass, sizeof keep[n].pass, pass);
  n++;
  for (int i = 0; i < cfg.wifiCount && n < MAX_WIFI; i++) {
    if (strcmp(cfg.wifi[i].ssid, ssid) != 0) keep[n++] = cfg.wifi[i];
  }
  memcpy(cfg.wifi, keep, sizeof keep);
  cfg.wifiCount = n;
  saveWifiList();
}

void forgetWifi(const char *ssid) {
  int n = 0;
  for (int i = 0; i < cfg.wifiCount; i++) {
    if (strcmp(cfg.wifi[i].ssid, ssid) != 0) cfg.wifi[n++] = cfg.wifi[i];
  }
  cfg.wifiCount = n;
  saveWifiList();
}

// ---- Set-up over USB (the admin panel's side is in admin/app.js) ------------
// "HL HELLO"           -> "HL DEVICE {json}"
// "HL CONFIG <base64>" -> "HL OK" or "HL ERROR <reason>", then restarts
// "HL FORGET"          -> forgets all settings, "HL OK", then restarts

String serialLine;
unsigned long restartAtMs = 0;    // when set, restart at that time

void replyDevice() {
  JsonDocument doc;
  doc["id"] = myId;
  doc["board"] = BOARD;
  doc["fw"] = FW_VERSION;
  doc["name"] = cfg.name;
  doc["group"] = cfg.group;
  doc["user"] = cfg.user;   // its server login (not its id, if it joined with an invite)
  doc["provisioned"] = cfg.ok;
  doc["wifiCount"] = cfg.wifiCount;
  Serial.print("HL DEVICE ");
  serializeJson(doc, Serial);
  Serial.println();
}

// Checks and saves settings (from the admin panel over USB, or from an invite).
// Returns nullptr when saved, otherwise what's wrong.
const char *applyConfigJson(const char *json, bool fromInvite) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return "bad JSON";

  const char *name = doc["name"] | "";
  const char *group = doc["group"] | "";
  const char *keyHex = doc["key"] | "";
  const char *host = doc["host"] | "";
  const char *user = doc["user"] | "";
  const char *pass = doc["pass"] | "";
  const char *ca = doc["ca"] | "";
  uint8_t key[32], groupBytes[4];
  if (doc["v"] != 2) return "this needs version 2 settings";
  if (!name[0] || strlen(name) > 15) return "name must be 1-15 characters";
  if (!parseHex(group, groupBytes, 4)) return "bad group id";
  if (!parseHex(keyHex, key, 32)) return "bad group key";
  if (!host[0] || strlen(host) > 63 || !user[0] || strlen(user) > 15 || strlen(pass) > 32) return "bad server login";
  if (!fromInvite && strcmp(user, myId) != 0) return "login is for another device";
  if (!strstr(ca, "BEGIN CERTIFICATE")) return "missing certificate";

  prefs.begin("heartlink", false);
  // A new group: unread hearts from the old one's devices don't mean anything there
  if (prefs.getString("group", "") != group) prefs.remove("unread");
  prefs.putString("name", name);
  prefs.putString("group", group);
  prefs.putString("gname", doc["groupName"] | "");
  prefs.putBytes("key", key, sizeof key);
  prefs.putString("host", host);
  prefs.putUShort("port", doc["port"] | 8883);
  prefs.putString("user", user);
  prefs.putString("pass", pass);
  prefs.putString("ca", ca);
  prefs.remove("invite");   // used up
  prefs.end();

  // Wi-Fi networks are only replaced when the panel sends some, so a
  // re-set-up device keeps the networks its owner entered
  if (doc["wifi"].is<JsonArray>()) {
    cfg.wifiCount = 0;
    for (JsonObject n : doc["wifi"].as<JsonArray>()) {
      const char *s = n["s"] | "";
      if (!s[0] || cfg.wifiCount >= MAX_WIFI) continue;
      copyText(cfg.wifi[cfg.wifiCount].ssid, sizeof cfg.wifi[0].ssid, s);
      copyText(cfg.wifi[cfg.wifiCount].pass, sizeof cfg.wifi[0].pass, n["p"] | "");
      cfg.wifiCount++;
    }
    saveWifiList();
  }
  return nullptr;
}

const char *applyConfig(const String &b64) {
  size_t jsonLen = 0;
  static uint8_t json[6144];
  if (mbedtls_base64_decode(json, sizeof json - 1, &jsonLen, (const uint8_t *)b64.c_str(), b64.length()) != 0) return "bad base64";
  json[jsonLen] = 0;
  return applyConfigJson((const char *)json, false);
}

void handleSerialLine(const String &line) {
  if (line == "HL HELLO") {
    replyDevice();
  } else if (line.startsWith("HL CONFIG ")) {
    const char *error = applyConfig(line.substring(10));
    if (error) {
      Serial.printf("HL ERROR %s\n", error);
    } else {
      Serial.println("HL OK");
      restartAtMs = millis() + 500;
    }
  } else if (line == "HL FORGET") {
    prefs.begin("heartlink", false);
    uint32_t counter = prefs.getUInt("ctr", 1);
    prefs.clear();
    prefs.putUInt("ctr", counter);   // the counter must never go back
    prefs.end();
    Serial.println("HL OK");
    restartAtMs = millis() + 500;
  }
}

void provisioningPoll(unsigned long now) {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      handleSerialLine(serialLine);
      serialLine = "";
    } else if (c != '\r' && serialLine.length() < 9000) {
      serialLine += c;
    }
  }
  if (restartAtMs && (long)(now - restartAtMs) >= 0) {
    Serial.flush();
    ESP.restart();
  }
}

// ---- Signed messages ---------------------------------------------------------

// The message counter must always go up, even after a restart. Blocks of
// counters are reserved in flash, so it's only written now and then.
uint32_t takeCounter() {
  if (nextCounter >= counterLimit) {
    counterLimit = nextCounter + COUNTER_BLOCK;
    prefs.begin("heartlink", false);
    prefs.putUInt("ctr", counterLimit);
    prefs.end();
  }
  return nextCounter++;
}

void computeTag(const LinkMsg &m, uint8_t out[32]) {
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), cfg.key, sizeof cfg.key,
                  (const uint8_t *)&m, offsetof(LinkMsg, tag), out);
}

LinkMsg makeMsg(uint8_t kind, const uint8_t *to, uint16_t seq) {
  LinkMsg m;
  memset(&m, 0, sizeof m);
  m.magic[0] = 'H';
  m.magic[1] = '2';
  m.kind = kind;
  m.group = myGroup;
  memcpy(m.from, myMac, 6);
  if (to) memcpy(m.to, to, 6);
  m.counter = takeCounter();
  m.seq = seq;
  if (kind == MSG_HEART) m.face = myFace;
  copyText(m.name, sizeof m.name, cfg.name);
  uint8_t tag[32];
  computeTag(m, tag);
  memcpy(m.tag, tag, sizeof m.tag);
  return m;
}

bool signatureOk(const LinkMsg &m) {
  uint8_t tag[32];
  computeTag(m, tag);
  uint8_t diff = 0;
  for (size_t i = 0; i < sizeof m.tag; i++) diff |= tag[i] ^ m.tag[i];
  return diff == 0;
}

// Replay protection: accept each counter value once, and only if it's new or
// one of the last 64 (messages can arrive slightly out of order across routes)
bool counterIsNew(Peer &p, uint32_t c) {
  if (!p.counterSeen) {
    p.counterSeen = true;
    p.highest = c;
    p.window = 1;
    return true;
  }
  if (c > p.highest) {
    uint32_t shift = c - p.highest;
    p.window = shift >= 64 ? 1 : (p.window << shift) | 1;
    p.highest = c;
    return true;
  }
  uint32_t back = p.highest - c;
  if (back >= 64) return false;
  uint64_t bit = 1ULL << back;
  if (p.window & bit) return false;
  p.window |= bit;
  return true;
}

// ---- Other devices in the group ----------------------------------------------

Peer *findPeer(const uint8_t *mac, bool create) {
  for (auto &p : peers) {
    if (p.used && memcmp(p.mac, mac, 6) == 0) return &p;
  }
  if (!create) return nullptr;
  for (auto &p : peers) {
    if (!p.used) {
      memset(&p, 0, sizeof p);
      p.used = true;
      memcpy(p.mac, mac, 6);
      p.lastHeartSeq = -1;
      p.isAdmin = memcmp(mac, ADMIN_MAC, 6) == 0;
      return &p;
    }
  }
  return nullptr;   // table full
}

bool peerNearby(const Peer &p, unsigned long now) {
  return p.radioMs && now - p.radioMs < LINK_TIMEOUT_MS;
}

bool peerReachable(const Peer &p, unsigned long now) {
  return peerNearby(p, now) || (mqttConnected && p.online);
}

// The others in the group: the devices the server has a status for, and any
// device heard by radio just now. A device only ever heard by radio drops out
// once it's out of range, so one that came by (or was removed from the group
// but still has the key) doesn't stay in the count until the next restart.
bool peerCounted(const Peer &p, unsigned long now) {
  return p.used && !p.isAdmin && (p.hasStatus || peerNearby(p, now));
}

LinkSummary linkSummary(unsigned long now) {
  LinkSummary s = {0, 0, 0, nullptr};
  for (auto &p : peers) {
    if (!peerCounted(p, now)) continue;
    s.total++;
    if (peerNearby(p, now)) s.nearby++;
    if (peerReachable(p, now)) s.reachable++;
    s.onlyName = p.name;
  }
  if (s.total != 1) s.onlyName = nullptr;
  return s;
}

// Says on Serial who's counted in the top line, whenever that changes, e.g.
// "Others in the group: Keets (nearby), hl3c84271a2b4c (offline)"
void logGroup(unsigned long now) {
  static char last[200] = "";
  char line[200] = "";
  size_t len = 0;
  for (auto &p : peers) {
    if (!peerCounted(p, now) || len >= sizeof line - 1) continue;
    char id[15];
    snprintf(id, sizeof id, "hl%02x%02x%02x%02x%02x%02x", p.mac[0], p.mac[1], p.mac[2], p.mac[3], p.mac[4], p.mac[5]);
    const char *state = peerNearby(p, now) ? "nearby" : peerReachable(p, now) ? "online" : "offline";
    len += snprintf(line + len, sizeof line - len, "%s%s (%s)", len ? ", " : "", p.name[0] ? p.name : id, state);
  }
  if (strcmp(line, last) == 0) return;
  strcpy(last, line);
  Serial.printf("Others in the group: %s\n", line[0] ? line : "none yet");
}

// What the top line shows: nearby (radio), online (internet), or neither
LinkStatus linkStatus(unsigned long now) {
  LinkSummary s = linkSummary(now);
  if (s.nearby) return LINK_NEARBY;
  if (s.reachable) return LINK_ONLINE;
  return LINK_NONE;
}

// ---- Sending -----------------------------------------------------------------

// Radio frames take turns between long-range mode and the ordinary rate
void sendRadio(uint8_t kind, const uint8_t *to, uint16_t seq) {
  static bool longRange = true;
  esp_now_rate_config_t rate = {};
  rate.phymode = longRange ? WIFI_PHY_MODE_LR : WIFI_PHY_MODE_11B;
  rate.rate = longRange ? WIFI_PHY_RATE_LORA_250K : WIFI_PHY_RATE_1M_L;
  esp_now_set_peer_rate_config(BROADCAST_ADDR, &rate);
  longRange = !longRange;
  LinkMsg m = makeMsg(kind, to, seq);
  esp_now_send(BROADCAST_ADDR, (const uint8_t *)&m, sizeof m);
}

void sendInternet(uint8_t kind, const uint8_t *to, uint16_t seq) {
  if (!mqtt || !mqttConnected) return;
  LinkMsg m = makeMsg(kind, to, seq);
  // enqueue rather than publish: it never makes loop() wait for the network
  esp_mqtt_client_enqueue(mqtt, myMsgTopic, (const char *)&m, sizeof m, 1, 0, true);
}

void sendHeart(unsigned long now) {
  sendingSeq = nextSeq++;
  sendTries = 0;
  lastTryMs = now - RETRY_MS;   // send the first try straight away
  sendState = SEND_PENDING;
  sendStateMs = now;
  sendAcked = 0;
  sendExpected = 0;
  for (auto &p : peers) {
    p.acked = false;
    p.expected = p.used && !p.isAdmin && peerReachable(p, now);
    if (p.expected) sendExpected++;
  }
}

// ---- Receiving (the radio and server tasks only queue; loop() does the work) --

// Runs in the Wi-Fi task
void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len != sizeof(LinkMsg) || data[0] != 'H' || data[1] != '2') return;
  Event e;
  e.type = EV_MSG;
  e.via = VIA_RADIO;
  memcpy(&e.msg, data, sizeof e.msg);
  xQueueSend(inbox, &e, 0);
}

bool parseDeviceId(const char *id, size_t len, uint8_t *mac) {
  if (len != 14 || id[0] != 'h' || id[1] != 'l') return false;
  char hex[13];
  memcpy(hex, id + 2, 12);
  hex[12] = 0;
  return parseHex(hex, mac, 6);
}

// ---- Firmware updates over the internet ---------------------------------------
// The admin panel pushes new firmware to a group through your server, so
// devices in other homes can be updated without a USB cable:
//   heartlink/v2/<group>/admin/update/<board>    the offer (retained):
//       {"v":1,"id":…,"version":"2.4.1","board":"amoled","size":…,"sha256":…}
//   heartlink/v2/<group>/admin/firmware/<board>  the firmware file itself (retained)
// Only the admin account can publish there, over the same encrypted
// connection to the server whose certificate the device already checks. A
// device fetches the file only when it's offered a version it isn't running,
// writes it to the spare half of its flash as it arrives, and installs it only
// if its SHA-256 matches the offer, it carries this board's marker (FW_MARKER)
// for that version, and the boot loader accepts it. Settings (Wi-Fi, group,
// login, unread hearts) are in a separate part of flash and aren't touched.
//
// The new version then has to prove itself: reach the server within
// UPDATE_PROVE_MS, and not restart more than UPDATE_MAX_BOOTS times before it
// does. Otherwise the device goes back to the version it had, and doesn't
// take that offer again (the panel can push it again as a new offer).

const unsigned long UPDATE_PROVE_MS = 10 * 60000UL;
const int UPDATE_MAX_BOOTS = 3;
const int UPDATE_MAX_TRIES = 5;   // downloads of one offer per start-up

char updateOfferTopic[80], updateImageTopic[80];
QueueHandle_t updateOffers = nullptr;   // MQTT task -> loop(): the latest offer
volatile UpdateState updState = UPD_IDLE;
UpdateOffer updWant;                     // the offer being fetched (set by loop() before UPD_WANTED)
volatile int updPercent = 0;
char updError[40] = "";                  // why the last download failed (MQTT task, before UPD_FAILED)
char updNote[64] = "";                   // what the status message says about updates
bool updNoteChanged = false;
bool updProving = false;                 // running a new version that hasn't proved itself yet
UpdateTrial updTrial;
int updTries = 0;
char updTriedId[17] = "";
unsigned long updWantedMs = 0, updReadyMs = 0;

// The download itself; only touched in the MQTT task
esp_ota_handle_t updHandle = 0;
const esp_partition_t *updPartition = nullptr;
mbedtls_sha256_context updSha;
uint32_t updReceived = 0;
bool updReceiving = false;
char updMarker[48];   // "HLFW:amoled:<version>:"
int updMarkerLen = 0, updMarkerAt = 0;
bool updMarkerFound = false;

bool verifyRollbackLater() { return true; }

void setUpdateNote(const char *fmt, ...) {
  char note[sizeof updNote];
  va_list args;
  va_start(args, fmt);
  vsnprintf(note, sizeof note, fmt, args);
  va_end(args);
  if (strcmp(note, updNote) == 0) return;
  copyText(updNote, sizeof updNote, note);
  updNoteChanged = true;
  Serial.printf("Update: %s\n", note);
}

// Call first thing in setup(): checks on a version that was just installed
void updateBootCheck() {
  prefs.begin("heartlink", false);
  bool trying = prefs.getBytesLength("otatry") == sizeof updTrial &&
                prefs.getBytes("otatry", &updTrial, sizeof updTrial) == sizeof updTrial;
  if (!trying) {
    prefs.end();
    return;
  }
  const esp_partition_t *running = esp_ota_get_running_partition();
  if (strcmp(running->label, updTrial.prev) == 0) {
    // Back on the old version: the new one crashed, hung or never reached the server
    prefs.putString("otabad", updTrial.id);
    prefs.remove("otatry");
    prefs.end();
    setUpdateNote("%s didn't work: back on %s", updTrial.version, FW_VERSION);
    return;
  }
  updTrial.boots++;
  if (updTrial.boots > UPDATE_MAX_BOOTS) {
    prefs.putBytes("otatry", &updTrial, sizeof updTrial);
    prefs.end();
    const esp_partition_t *prev = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, updTrial.prev);
    Serial.printf("Update: %s keeps restarting; going back to %s\n", updTrial.version, updTrial.from);
    if (prev && esp_ota_set_boot_partition(prev) == ESP_OK) esp_restart();
    return;   // can't go back: carry on with this one
  }
  prefs.putBytes("otatry", &updTrial, sizeof updTrial);
  prefs.end();
  updProving = true;
  Serial.printf("Update: running %s (was %s); it must reach the server to stay\n", updTrial.version, updTrial.from);
}

void updateGoBack(const char *why) {
  const esp_partition_t *prev = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, updTrial.prev);
  Serial.printf("Update: %s %s; going back to %s\n", updTrial.version, why, updTrial.from);
  updProving = false;
  if (prev && esp_ota_set_boot_partition(prev) == ESP_OK) {
    delay(200);
    esp_restart();
  }
}

// The new version works: keep it
void updateConfirm() {
  updProving = false;
  esp_ota_mark_app_valid_cancel_rollback();   // for the boot loader, when it checks too
  prefs.begin("heartlink", false);
  prefs.putString("otaok", updTrial.id);
  prefs.remove("otatry");
  prefs.end();
  setUpdateNote("Updated from %s", updTrial.from);
}

// MQTT task: an offer arrived (or was withdrawn: empty)
void updateOfferReceived(const char *data, int len) {
  UpdateOffer o = {};
  if (len > 0) {
    JsonDocument doc;
    if (deserializeJson(doc, data, len)) return;
    const char *sha = doc["sha256"] | "";
    if ((doc["v"] | 0) != 1 || strcmp(doc["board"] | "", BOARD) != 0 || !parseHex(sha, o.sha, 32)) return;
    copyText(o.id, sizeof o.id, doc["id"] | "");
    copyText(o.version, sizeof o.version, doc["version"] | "");
    o.size = doc["size"] | 0;
    if (!o.id[0] || !o.version[0] || o.size == 0) return;
  }
  if (updateOffers) xQueueOverwrite(updateOffers, &o);
}

void updateFail(const char *why) {
  if (updReceiving) esp_ota_abort(updHandle);
  updReceiving = false;
  copyText(updError, sizeof updError, why);
  updState = UPD_FAILED;
}

// MQTT task: a piece of the firmware file. The file arrives in pieces of
// about 4 KB, each written to flash straight away, so it needs no memory.
void updateImageChunk(esp_mqtt_event_handle_t e) {
  if (e->current_data_offset == 0) {
    if (updState != UPD_WANTED) return;   // not asked for (or already done)
    if ((uint32_t)e->total_data_len != updWant.size) return updateFail("file isn't the one offered");
    updPartition = esp_ota_get_next_update_partition(nullptr);
    if (!updPartition || updPartition->size < updWant.size) return updateFail("too big for this device");
    if (esp_ota_begin(updPartition, OTA_WITH_SEQUENTIAL_WRITES, &updHandle) != ESP_OK) return updateFail("couldn't start");
    mbedtls_sha256_init(&updSha);
    mbedtls_sha256_starts(&updSha, 0);
    // FW_MARKER without its version, then the version offered
    const char *afterBoard = strchr(FW_MARKER + 5, ':');
    int prefix = afterBoard - FW_MARKER + 1;
    snprintf(updMarker, sizeof updMarker, "%.*s%s:", prefix, FW_MARKER, updWant.version);
    updMarkerLen = strlen(updMarker);
    updMarkerAt = 0;
    updMarkerFound = false;
    updReceived = 0;
    updReceiving = true;
    updPercent = 0;
    updState = UPD_DOWNLOADING;
  }
  if (!updReceiving) return;
  if ((uint32_t)e->current_data_offset != updReceived) return updateFail("a piece went missing");
  const uint8_t *d = (const uint8_t *)e->data;
  if (esp_ota_write(updHandle, d, e->data_len) != ESP_OK) return updateFail("couldn't write to flash");
  mbedtls_sha256_update(&updSha, d, e->data_len);
  for (int i = 0; i < e->data_len && !updMarkerFound; i++) {
    if (d[i] == (uint8_t)updMarker[updMarkerAt]) {
      if (++updMarkerAt == updMarkerLen) updMarkerFound = true;
    } else {
      updMarkerAt = d[i] == (uint8_t)updMarker[0] ? 1 : 0;
    }
  }
  updReceived += e->data_len;
  updPercent = (int)((uint64_t)updReceived * 100 / updWant.size);
  if (updReceived < updWant.size) return;

  uint8_t sha[32];
  mbedtls_sha256_finish(&updSha, sha);
  mbedtls_sha256_free(&updSha);
  if (memcmp(sha, updWant.sha, 32) != 0) return updateFail("checksum doesn't match");
  if (!updMarkerFound) return updateFail("not for this board or version");
  updReceiving = false;
  if (esp_ota_end(updHandle) != ESP_OK) {   // checks the file is a valid ESP32 program
    copyText(updError, sizeof updError, "not a valid program");
    updState = UPD_FAILED;
    return;
  }
  updState = UPD_READY;
}

// MQTT task: the connection dropped
void updateConnectionLost() {
  if (updReceiving || updState == UPD_WANTED) updateFail("lost the connection");
}

// Call every loop()
void updatePoll(unsigned long now) {
  if (!mqtt) return;
  if (updProving) {
    if (mqttConnected) updateConfirm();
    else if (now > UPDATE_PROVE_MS) updateGoBack("didn't reach the server");
  }

  UpdateOffer o;
  if (updateOffers && updState == UPD_IDLE && xQueueReceive(updateOffers, &o, 0)) {
    String bad, ok;
    prefs.begin("heartlink", true);
    bad = prefs.getString("otabad", "");
    ok = prefs.getString("otaok", "");
    prefs.end();
    if (strcmp(o.id, updTriedId) != 0) {
      copyText(updTriedId, sizeof updTriedId, o.id);
      updTries = 0;
    }
    if (o.size == 0 || strcmp(o.version, FW_VERSION) == 0 || ok == o.id) {
      // nothing to do
    } else if (bad == o.id) {
      setUpdateNote("Not taking %s again: it didn't work", o.version);
    } else if (updTries >= UPDATE_MAX_TRIES) {
      setUpdateNote("Gave up on %s: %s", o.version, updError);
    } else {
      updTries++;
      updWant = o;
      updState = UPD_WANTED;
      updWantedMs = now;
      esp_mqtt_client_subscribe_single(mqtt, updateImageTopic, 1);
      setUpdateNote("Downloading %s", o.version);
    }
  }

  if (updState == UPD_WANTED && now - updWantedMs > 120000) updateFail("the file isn't on the server");

  static int lastPercent = -1;
  if (updState == UPD_DOWNLOADING && updPercent / 10 != lastPercent / 10) {
    lastPercent = updPercent;
    char text[40];
    snprintf(text, sizeof text, "Downloading %s: %d%%", updWant.version, updPercent);
    copyText(updNote, sizeof updNote, text);   // progress: shown in the panel, not the log
    updNoteChanged = true;
  }
  if (updState == UPD_FAILED) {
    esp_mqtt_client_unsubscribe(mqtt, updateImageTopic);
    setUpdateNote("Update to %s failed: %s", updWant.version, updError);
    lastPercent = -1;
    updState = UPD_IDLE;   // tried again when the offer next arrives (after reconnecting)
  } else if (updState == UPD_READY && !updReadyMs) {
    UpdateTrial t = {};
    copyText(t.id, sizeof t.id, updWant.id);
    copyText(t.version, sizeof t.version, updWant.version);
    copyText(t.from, sizeof t.from, FW_VERSION);
    copyText(t.prev, sizeof t.prev, esp_ota_get_running_partition()->label);
    prefs.begin("heartlink", false);
    prefs.putBytes("otatry", &t, sizeof t);
    prefs.end();
    if (esp_ota_set_boot_partition(updPartition) != ESP_OK) {
      prefs.begin("heartlink", false);
      prefs.remove("otatry");
      prefs.end();
      copyText(updError, sizeof updError, "couldn't switch to it");
      updState = UPD_FAILED;
      return;
    }
    setUpdateNote("Installed %s, restarting", updWant.version);
    updReadyMs = now ? now : 1;
  }
  // Restart a moment later, so the status above reaches the server
  if (updReadyMs && now - updReadyMs > 2000) esp_restart();
}

bool updating() {
  return updState == UPD_DOWNLOADING || updState == UPD_READY;
}

// Runs in the MQTT client's task
// Why a connection to the server failed, from esp-mqtt's error event
ServerProblem serverProblem(esp_mqtt_event_handle_t e) {
  // esp-tls error codes (esp_tls_errors.h)
  const esp_err_t CANNOT_RESOLVE_HOSTNAME = 0x8001, CANNOT_CREATE_SOCKET = 0x8002, FAILED_CONNECT_TO_HOST = 0x8004,
                  CONNECTION_TIMEOUT = 0x8006, TCP_CLOSED_FIN = 0x8008;
  if (!e || !e->error_handle) return PROBLEM_NONE;
  const esp_mqtt_error_codes_t *h = e->error_handle;
  if (h->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
    bool login = h->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
                 h->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED;
    return login ? PROBLEM_LOGIN : PROBLEM_REFUSED;
  }
  if (h->error_type != MQTT_ERROR_TYPE_TCP_TRANSPORT) return PROBLEM_NONE;
  switch (h->esp_tls_last_esp_err) {
    case CANNOT_RESOLVE_HOSTNAME: return PROBLEM_NAME;
    case CANNOT_CREATE_SOCKET:
    case FAILED_CONNECT_TO_HOST:
    case CONNECTION_TIMEOUT: return PROBLEM_NO_ANSWER;
    case TCP_CLOSED_FIN: return PROBLEM_CLOSED;
    default: break;
  }
  if (h->esp_tls_cert_verify_flags) return PROBLEM_CERT;
  return h->esp_tls_last_esp_err ? PROBLEM_SECURE : PROBLEM_NO_ANSWER;
}

// For the screen
const char *problemText(ServerProblem p) {
  switch (p) {
    case PROBLEM_NAME: return "Server name not found:";   // followed by the name
    case PROBLEM_NO_ANSWER: return "No answer from the server. Is it on?";
    case PROBLEM_CLOSED: return "The server hung up.";
    case PROBLEM_SECURE: return "Secure connection failed.";
    case PROBLEM_CERT: return "Not my server: its certificate is wrong.";
    case PROBLEM_LOGIN: return "The server refused my login.";
    case PROBLEM_REFUSED: return "The server turned me away.";
    default: return "";
  }
}

// For the Serial Monitor: what went wrong, and what to check
const char *problemAdvice(ServerProblem p) {
  switch (p) {
    case PROBLEM_NAME: return "Server name not found. Check the name (setup-server.ps1 -HostName, or the device's server address).";
    case PROBLEM_NO_ANSWER: return "No answer. Check the PC is on, Mosquitto is running, and the port is forwarded.";
    case PROBLEM_CLOSED: return "The server hung up. Its mosquitto.log says why.";
    case PROBLEM_SECURE: return "The secure connection failed. See the server's mosquitto.log.";
    case PROBLEM_CERT: return "The server's certificate isn't from the authority I know. Upload the sketch again, or set the device up again.";
    case PROBLEM_LOGIN: return "The server refused my login. Set the device up again in the admin panel.";
    case PROBLEM_REFUSED: return "The server turned me away. Its mosquitto.log says why.";
    default: return "";
  }
}

ServerProblem internetProblem = PROBLEM_NONE;   // last one reported, so it's printed once

void onMqttEvent(void *, esp_event_base_t, int32_t id, void *data) {
  esp_mqtt_event_handle_t e = (esp_mqtt_event_handle_t)data;
  if (id == MQTT_EVENT_ERROR) {
    ServerProblem p = serverProblem(e);
    if (p != PROBLEM_NONE && p != internetProblem && WiFi.status() == WL_CONNECTED) {
      Serial.printf("Internet: can't connect to %s:%u. %s\n", cfg.host, cfg.port, problemAdvice(p));
    }
    if (p != PROBLEM_NONE) internetProblem = p;
  } else if (id == MQTT_EVENT_CONNECTED) {
    internetProblem = PROBLEM_NONE;
    mqttConnected = true;
    esp_mqtt_client_subscribe_single(mqtt, groupMsgTopic, 1);
    esp_mqtt_client_subscribe_single(mqtt, groupStatusTopic, 1);
    esp_mqtt_client_subscribe_single(mqtt, updateOfferTopic, 1);
    announceNow = true;   // loop() publishes our status
    Serial.println("Internet: connected to the server");
  } else if (id == MQTT_EVENT_DISCONNECTED) {
    if (mqttConnected) Serial.println("Internet: lost the server");
    mqttConnected = false;
    updateConnectionLost();
  } else if (id == MQTT_EVENT_DATA) {
    // A big message (a firmware file) arrives in pieces; only the first names its topic
    static bool inImage = false;
    if (e->current_data_offset == 0) {
      inImage = e->topic_len == (int)strlen(updateImageTopic) && memcmp(e->topic, updateImageTopic, e->topic_len) == 0;
    }
    if (inImage) return updateImageChunk(e);
    if (e->current_data_offset != 0) return;
    if (e->topic_len == (int)strlen(updateOfferTopic) && memcmp(e->topic, updateOfferTopic, e->topic_len) == 0) {
      if (e->data_len == e->total_data_len) updateOfferReceived(e->data, e->data_len);
      return;
    }
    // heartlink/v2/<group>/<device>/<msg|status>
    size_t prefixLen = strlen(groupMsgTopic) - strlen("+/msg");
    if (e->topic_len <= (int)prefixLen || strncmp(e->topic, groupMsgTopic, prefixLen) != 0) return;
    const char *device = e->topic + prefixLen;
    const char *slash = (const char *)memchr(device, '/', e->topic_len - prefixLen);
    if (!slash) return;
    size_t deviceLen = slash - device;
    size_t restLen = e->topic + e->topic_len - slash;
    Event ev;
    memset(&ev, 0, sizeof ev);
    if (restLen == 4 && memcmp(slash, "/msg", 4) == 0) {
      if (e->data_len != sizeof(LinkMsg)) return;
      ev.type = EV_MSG;
      ev.via = VIA_INTERNET;
      memcpy(&ev.msg, e->data, sizeof ev.msg);
      xQueueSend(inbox, &ev, 0);
    } else if (restLen == 7 && memcmp(slash, "/status", 7) == 0) {
      if (deviceLen == 0 || deviceLen >= sizeof ev.user) return;
      memcpy(ev.user, device, deviceLen);
      ev.user[deviceLen] = 0;
      if (strcmp(ev.user, cfg.user) == 0) return;   // our own status
      ev.type = EV_STATUS;
      if (e->data_len == 0) {
        ev.removed = true;
      } else {
        JsonDocument doc;
        if (deserializeJson(doc, e->data, e->data_len)) return;
        // The device id is in the status; older devices only have it in the topic
        const char *id = doc["id"] | ev.user;
        if (!parseDeviceId(id, strlen(id), ev.mac) || memcmp(ev.mac, myMac, 6) == 0) return;
        if (strcmp(doc["board"] | "", "sticky") == 0) return;   // Stickies share the group for notes, not hearts
        ev.online = doc["online"] | false;
        copyText(ev.name, sizeof ev.name, doc["name"] | "");
      }
      xQueueSend(inbox, &ev, 0);
    }
  }
}

// Returns true when a new heart has arrived
bool handleEvent(const Event &e, unsigned long now) {
  if (e.type == EV_STATUS) {
    if (e.removed) {   // removed in the admin panel: forget what the server said about it
      for (auto &p : peers) {
        if (p.used && strcmp(p.user, e.user) == 0) {
          p.hasStatus = false;
          p.online = false;
          p.radioMs = 0;   // and stop counting it, unless it's heard again
        }
      }
      return false;
    }
    Peer *p = findPeer(e.mac, true);
    if (!p) return false;
    copyText(p->user, sizeof p->user, e.user);
    if (p->hasStatus && p->online != e.online) {
      Serial.printf("%s is %s\n", e.name[0] ? e.name : "a device", e.online ? "online" : "offline");
    }
    p->hasStatus = true;
    p->online = e.online;
    if (e.name[0]) copyText(p->name, sizeof p->name, e.name);
    return false;
  }

  const LinkMsg &m = e.msg;
  if (m.magic[0] != 'H' || m.magic[1] != '2' || m.group != myGroup) return false;   // another group
  if (memcmp(m.from, myMac, 6) == 0) return false;                                  // our own
  if (!signatureOk(m)) return false;                                                // not signed with our key
  Peer *p = findPeer(m.from, true);
  if (!p || !counterIsNew(*p, m.counter)) return false;                             // replayed
  char name[16];
  copyText(name, sizeof name, m.name);
  if (name[0]) copyText(p->name, sizeof p->name, name);
  if (e.via == VIA_RADIO) p->radioMs = now ? now : 1;

  if (m.kind == MSG_HEART) {
    // confirm every copy, the way it came, so the sender stops retrying
    if (e.via == VIA_RADIO) sendRadio(MSG_GOT_IT, m.from, m.seq);
    else sendInternet(MSG_GOT_IT, m.from, m.seq);
    if ((int32_t)m.seq != p->lastHeartSeq) {
      p->lastHeartSeq = m.seq;
      copyText(lastFromName, sizeof lastFromName, p->name);
      lastFromFace = m.face < FACE_COUNT ? m.face : 0;   // a face newer than this sketch: the classic
      unreadAdd(p->name);
      Serial.printf("Heart from %s, by %s\n", p->name, e.via == VIA_RADIO ? "radio" : "internet");
      return true;
    }
  } else if (m.kind == MSG_GOT_IT && memcmp(m.to, myMac, 6) == 0 && sendState == SEND_PENDING && m.seq == sendingSeq) {
    if (!p->acked) {
      p->acked = true;
      sendAcked++;
      Serial.printf("%s got it (by %s)\n", p->name, e.via == VIA_RADIO ? "radio" : "internet");
    }
    if (sendExpected > 0 && sendAcked >= sendExpected) {
      sendState = SEND_DELIVERED;
      sendStateMs = now;
    }
  }
  return false;
}

// ---- Wi-Fi and the server ------------------------------------------------------

// Keeps the device on Wi-Fi, joining the strongest network it knows, and
// moving to another one when its network goes away (say, from home Wi-Fi to
// a phone hotspot). Own task, because looking for networks takes seconds.
void wifiTask(void *) {
  // We do all the reconnecting here. Arduino's own automatic reconnect keeps
  // retrying the network that just went away, and while it does, the device
  // can't look for the others.
  WiFi.setAutoReconnect(false);
  for (int i = 0; i < cfg.wifiCount; i++) wifiMulti.addAP(cfg.wifi[i].ssid, cfg.wifi[i].pass);
  bool wasConnected = false;
  for (;;) {
    if (portalActive || WiFi.status() == WL_CONNECTED) {
      if (WiFi.status() == WL_CONNECTED) wasConnected = true;
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }
    if (wasConnected) {
      Serial.println("Wi-Fi: lost the network, looking for another");
      wasConnected = false;
    }
    WiFi.disconnect();   // stop any half-finished attempt, so the scan can run
    vTaskDelay(pdMS_TO_TICKS(100));
    if (wifiMulti.run(10000) == WL_CONNECTED) {
      Serial.printf("Wi-Fi: joined %s (channel %d)\n", WiFi.SSID().c_str(), WiFi.channel());
      wasConnected = true;
    } else {
      // None of our networks is here. Go back to LINK_CHANNEL, where a device
      // that isn't on Wi-Fi listens, and look again in 20 seconds.
      esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
      Serial.println("Wi-Fi: none of my networks found; looking again in 20 s");
      vTaskDelay(pdMS_TO_TICKS(20000));
    }
  }
}

// Our "online" status, with any news about firmware updates
void buildStatus() {
  JsonDocument doc;
  doc["online"] = true;
  doc["id"] = myId;      // our login may not be our device id (devices set up with an invite)
  doc["name"] = cfg.name;
  doc["board"] = BOARD;
  doc["fw"] = FW_VERSION;
  if (updNote[0]) doc["update"] = updNote;
  serializeJson(doc, statusOnline, sizeof statusOnline);
}

void internetBegin() {
  snprintf(myMsgTopic, sizeof myMsgTopic, "heartlink/v2/%s/%s/msg", cfg.group, cfg.user);
  snprintf(myStatusTopic, sizeof myStatusTopic, "heartlink/v2/%s/%s/status", cfg.group, cfg.user);
  snprintf(groupMsgTopic, sizeof groupMsgTopic, "heartlink/v2/%s/+/msg", cfg.group);
  snprintf(groupStatusTopic, sizeof groupStatusTopic, "heartlink/v2/%s/+/status", cfg.group);
  JsonDocument doc;
  doc["online"] = false;   // what the server says for us if we vanish
  doc["id"] = myId;
  doc["name"] = cfg.name;
  doc["board"] = BOARD;
  doc["fw"] = FW_VERSION;
  serializeJson(doc, statusOffline, sizeof statusOffline);
  snprintf(updateOfferTopic, sizeof updateOfferTopic, "heartlink/v2/%s/admin/update/%s", cfg.group, BOARD);
  snprintf(updateImageTopic, sizeof updateImageTopic, "heartlink/v2/%s/admin/firmware/%s", cfg.group, BOARD);
  updateOffers = xQueueCreate(1, sizeof(UpdateOffer));
  buildStatus();

  esp_mqtt_client_config_t mc = {};
  mc.broker.address.hostname = cfg.host;
  mc.broker.address.port = cfg.port;
  mc.broker.address.transport = MQTT_TRANSPORT_OVER_SSL;   // encrypted
  mc.broker.verification.certificate = serverCa.c_str();
  // Only a server holding a certificate made by YOUR certificate authority is
  // accepted, so the name check can safely be skipped. That lets a device at
  // home use the server's local address instead of its internet name.
  mc.broker.verification.skip_cert_common_name_check = true;
  mc.credentials.client_id = cfg.user;
  mc.credentials.username = cfg.user;
  mc.credentials.authentication.password = cfg.pass;
  mc.session.keepalive = 30;
  mc.buffer.size = 4096;   // a firmware file arrives in pieces this big
  // If this device vanishes, the server tells the others it's offline
  mc.session.last_will.topic = myStatusTopic;
  mc.session.last_will.msg = statusOffline;
  mc.session.last_will.qos = 1;
  mc.session.last_will.retain = 1;
  mqtt = esp_mqtt_client_init(&mc);
  if (!mqtt) {
    Serial.println("Internet: couldn't set up the MQTT client");
    return;
  }
  esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, onMqttEvent, nullptr);
  esp_mqtt_client_start(mqtt);   // keeps reconnecting by itself whenever Wi-Fi is up
  if (cfg.wifiCount > 0) xTaskCreatePinnedToCore(wifiTask, "wifi", 6144, nullptr, 1, nullptr, 0);
}

// Reads this device's identity and settings. Call first thing in setup().
void identityBegin() {
  WiFi.mode(WIFI_STA);
  esp_read_mac(myMac, ESP_MAC_WIFI_STA);
  snprintf(myId, sizeof myId, "hl%02x%02x%02x%02x%02x%02x", myMac[0], myMac[1], myMac[2], myMac[3], myMac[4], myMac[5]);
  loadConfig();
  Serial.printf("Heart Link %s, device id %s: %s\n", FW_VERSION, myId,
                cfg.ok ? cfg.name : "not set up yet (use the admin panel)");
}

bool linkBegin() {
  if (!cfg.ok) return false;
  inbox = xQueueCreate(24, sizeof(Event));
  nextSeq = esp_random();
  prefs.begin("heartlink", true);
  nextCounter = prefs.getUInt("ctr", 1);
  prefs.end();
  counterLimit = nextCounter;   // reserves a new block on first use
  WiFi.setSleep(false);         // keep the radio listening all the time
  // Ordinary Wi-Fi (to join a home router) plus Espressif's long-range mode
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
  esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onReceive);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST_ADDR, 6);
  peer.channel = 0;   // whichever channel the radio is on: LINK_CHANNEL, or the router's once on Wi-Fi
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) return false;
  internetBegin();
  return true;
}

// Call every loop(). Returns true when a new heart has just arrived.
bool linkUpdate(unsigned long now) {
  if (!cfg.ok) return false;
  bool gotHeart = false;
  Event e;
  while (xQueueReceive(inbox, &e, 0)) {
    if (handleEvent(e, now)) gotHeart = true;
  }
  logGroup(now);

  if (sendState == SEND_PENDING && now - lastTryMs >= RETRY_MS) {
    if (sendTries >= MAX_TRIES) {
      if (sendAcked == 0) sendState = SEND_FAILED;
      else if (sendAcked < sendExpected) sendState = SEND_PARTIAL;
      else sendState = SEND_DELIVERED;
      sendStateMs = now;
    } else {
      sendRadio(MSG_HEART, nullptr, sendingSeq);
      if (sendTries % 4 == 0) sendInternet(MSG_HEART, nullptr, sendingSeq);   // once a second is plenty
      sendTries++;
      lastTryMs = now;
    }
  }

  static unsigned long lastHello = 0;
  if (now - lastHello >= HELLO_EVERY_MS) {
    lastHello = now;
    sendRadio(MSG_HELLO, nullptr, 0);
  }

  // The server keeps the last "online"/"offline" it was told. If a device's
  // old connection drops (say, leaving home for a phone hotspot), the server
  // may record "offline" after the new connection said "online". Saying
  // "online" again every 30 s puts that right.
  // Also straight away on connecting, and when there's news about an update.
  static unsigned long lastAnnounce = 0;
  if (updNoteChanged) {
    updNoteChanged = false;
    buildStatus();
    announceNow = true;
  }
  if (mqtt && mqttConnected && (announceNow || now - lastAnnounce >= ANNOUNCE_EVERY_MS)) {
    announceNow = false;
    lastAnnounce = now;
    esp_mqtt_client_enqueue(mqtt, myStatusTopic, statusOnline, strlen(statusOnline), 1, 1, true);
  }
  return gotHeart;
}

// ---- Joining with an invite code ------------------------------------------------
// A device that isn't set up yet, given Wi-Fi and an invite code on its Setup
// page, fetches its settings from your server by itself. So does a device that
// is set up, given a new invite code there ("Join a group"): it leaves its
// group for the code's one. The admin panel left
// them there, encrypted with a key made from the code (PBKDF2-HMAC-SHA256, then
// AES-256-GCM), on a topic named after a hash of the code. The shared
// "heartlink-enroll" login may only read the topic named by its client id, so
// it can only fetch settings for a code it already knows.

const int INVITE_LENGTH = 12;
const int INVITE_ITERATIONS = 10000;
const unsigned long ENROLL_PATIENCE_MS = 60000;   // before saying something's wrong

enum EnrollState : uint8_t { ENROLL_NONE, ENROLL_WIFI, ENROLL_SERVER, ENROLL_WAITING, ENROLL_DONE, ENROLL_NOT_FOUND, ENROLL_BAD };
EnrollState enrollState = ENROLL_NONE;
unsigned long enrollSinceMs = 0;
char enrollClientId[32], enrollTopic[48];
esp_mqtt_client_handle_t enrollMqtt = nullptr;
char enrollBuf[8192];
volatile int enrollLen = -1;       // set by the MQTT task when the settings arrive
volatile ServerProblem enrollProblem = PROBLEM_NONE;   // why the server can't be reached, if known

// A code as typed: capitals, no dashes or spaces, O -> 0, I and L -> 1
int normalizeInvite(const char *in, char *out, size_t size) {
  const char *alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
  size_t n = 0;
  for (; *in && n + 1 < size; in++) {
    char c = toupper((unsigned char)*in);
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    if (strchr(alphabet, c) && c) out[n++] = c;
  }
  out[n] = 0;
  return (int)n;
}

void sha256Hex(const char *text, char *hex) {
  uint8_t digest[32];
  mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)text, strlen(text), digest);
  for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", digest[i]);
}

// PBKDF2-HMAC-SHA256, one 32-byte block
bool inviteKey(const char *code, uint8_t out[32]) {
  const char *salt = "heartlink-invite-v1";
  const uint8_t block[4] = {0, 0, 0, 1};
  uint8_t u[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  if (mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) != 0) {
    mbedtls_md_free(&ctx);
    return false;
  }
  mbedtls_md_hmac_starts(&ctx, (const uint8_t *)code, strlen(code));
  mbedtls_md_hmac_update(&ctx, (const uint8_t *)salt, strlen(salt));
  mbedtls_md_hmac_update(&ctx, block, sizeof block);
  mbedtls_md_hmac_finish(&ctx, u);
  memcpy(out, u, 32);
  for (int i = 1; i < INVITE_ITERATIONS; i++) {
    mbedtls_md_hmac_reset(&ctx);
    mbedtls_md_hmac_update(&ctx, u, sizeof u);
    mbedtls_md_hmac_finish(&ctx, u);
    for (int j = 0; j < 32; j++) out[j] ^= u[j];
  }
  mbedtls_md_free(&ctx);
  return true;
}

// Decrypts the panel's {"v":1,"iv":"<base64>","ct":"<base64>"} (ct ends with the 16-byte tag)
bool decryptInvite(const char *blob, const char *code, String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, blob)) return false;
  const char *ivB64 = doc["iv"] | "";
  const char *ctB64 = doc["ct"] | "";
  static uint8_t ct[6144], plain[6144];
  uint8_t iv[16], key[32];
  size_t ivLen = 0, ctLen = 0;
  if (mbedtls_base64_decode(iv, sizeof iv, &ivLen, (const uint8_t *)ivB64, strlen(ivB64)) != 0 || ivLen != 12) return false;
  if (mbedtls_base64_decode(ct, sizeof ct, &ctLen, (const uint8_t *)ctB64, strlen(ctB64)) != 0 || ctLen <= 16) return false;
  if (!inviteKey(code, key)) return false;
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
            mbedtls_gcm_auth_decrypt(&gcm, ctLen - 16, iv, 12, nullptr, 0, ct + ctLen - 16, 16, ct, plain) == 0;
  mbedtls_gcm_free(&gcm);
  if (!ok) return false;
  plain[ctLen - 16] = 0;
  json = (const char *)plain;
  return true;
}

// Runs in the MQTT client's task
void onEnrollEvent(void *, esp_event_base_t, int32_t id, void *data) {
  esp_mqtt_event_handle_t e = (esp_mqtt_event_handle_t)data;
  if (id == MQTT_EVENT_ERROR) {
    ServerProblem p = serverProblem(e);
    // (attempts before Wi-Fi is up fail too: those don't count)
    if (p != PROBLEM_NONE && enrollState == ENROLL_SERVER && WiFi.status() == WL_CONNECTED) {
#if HAVE_SERVER_CONFIG
      if (p != enrollProblem) {
        // The shared invite login is made by the admin panel, from setup-server.ps1's password
        const char *advice = p == PROBLEM_LOGIN
          ? "The server refused the invite login. Open the admin panel once (it creates the login), or run setup-server.ps1 again and upload the sketch again."
          : problemAdvice(p);
        Serial.printf("Invite: can't connect to %s:%u. %s\n", HL_SERVER_HOST, (unsigned)HL_SERVER_PORT, advice);
      }
#endif
      enrollProblem = p;
    }
  } else if (id == MQTT_EVENT_CONNECTED) {
    enrollProblem = PROBLEM_NONE;
    esp_mqtt_client_subscribe_single(enrollMqtt, enrollTopic, 1);
    enrollState = ENROLL_WAITING;
    enrollSinceMs = millis();
    Serial.println("Invite: reached the server, looking for my settings");
  } else if (id == MQTT_EVENT_DATA && enrollLen < 0 && e->data_len > 0 && e->data_len == e->total_data_len &&
             e->data_len < (int)sizeof enrollBuf && e->topic_len == (int)strlen(enrollTopic) &&
             strncmp(e->topic, enrollTopic, e->topic_len) == 0) {
    memcpy(enrollBuf, e->data, e->data_len);
    enrollBuf[e->data_len] = 0;
    enrollLen = e->data_len;
  }
}

// Starts joining with the invite code from the Setup page. Returns false when
// there's nothing to do (already set up, no code or Wi-Fi, no server settings).
// (A device joining a new group counts as not set up: see loadConfig().)
bool enrollBegin() {
#if HAVE_SERVER_CONFIG
  if (cfg.ok || !inviteCode[0] || cfg.wifiCount == 0) return false;
  char input[48], hex[65];
  snprintf(input, sizeof input, "heartlink-invite:%s", inviteCode);
  sha256Hex(input, hex);
  snprintf(enrollClientId, sizeof enrollClientId, "e%.24s", hex);
  snprintf(enrollTopic, sizeof enrollTopic, "heartlink/enroll/%s", enrollClientId);
  enrollState = ENROLL_WIFI;
  enrollSinceMs = millis();
  WiFi.setSleep(false);
  esp_mqtt_client_config_t mc = {};
  mc.broker.address.hostname = HL_SERVER_HOST;
  mc.broker.address.port = HL_SERVER_PORT;
  mc.broker.address.transport = MQTT_TRANSPORT_OVER_SSL;
  mc.broker.verification.certificate = HL_SERVER_CA;
  mc.broker.verification.skip_cert_common_name_check = true;   // see internetBegin()
  mc.credentials.client_id = enrollClientId;
  mc.credentials.username = HL_ENROLL_USER;
  mc.credentials.authentication.password = HL_ENROLL_PASS;
  mc.buffer.size = sizeof enrollBuf;   // the settings arrive in one piece (the default is 1 KB)
  mc.session.keepalive = 30;
  enrollMqtt = esp_mqtt_client_init(&mc);
  if (!enrollMqtt) return false;
  esp_mqtt_client_register_event(enrollMqtt, MQTT_EVENT_ANY, onEnrollEvent, nullptr);
  esp_mqtt_client_start(enrollMqtt);
  xTaskCreatePinnedToCore(wifiTask, "wifi", 6144, nullptr, 1, nullptr, 0);
  Serial.printf("Invite: joining Wi-Fi, then fetching settings for code %.4s-...\n", inviteCode);
  return true;
#else
  return false;
#endif
}

// The code didn't work. A device that was joining a new group forgets the
// code, so a restart takes it back to its own group (holding BOOT for 5 s
// opens the Setup page, to enter the code again).
// (`why` is an EnrollState; the Arduino IDE puts this function's prototype
// above the enum, so it can't say so.)
void enrollFailed(uint8_t why) {
  enrollState = (EnrollState)why;
  if (!joiningNewGroup) return;
  inviteCode[0] = 0;
  prefs.begin("heartlink", false);
  prefs.remove("invite");
  prefs.end();
  Serial.println("Invite: the code didn't work. Restart to stay in my group.");
}

// Call every loop() while joining
void enrollPoll(unsigned long now) {
  if (enrollState == ENROLL_NONE || enrollState == ENROLL_DONE) return;
  if (enrollState == ENROLL_WIFI && WiFi.status() == WL_CONNECTED) {
    enrollProblem = PROBLEM_NONE;
    enrollState = ENROLL_SERVER;
    enrollSinceMs = now;
  }
  if (enrollLen >= 0) {
    String json;
    const char *error = decryptInvite(enrollBuf, inviteCode, json) ? applyConfigJson(json.c_str(), true) : "can't decrypt";
    if (error) {
      Serial.printf("Invite: settings didn't work (%s)\n", error);
      enrollFailed(ENROLL_BAD);
    } else {
      Serial.println("Invite: all set! Restarting");
      enrollState = ENROLL_DONE;
      restartAtMs = now + 1500;
    }
    enrollLen = -1;
  }
  if (enrollState == ENROLL_WAITING && now - enrollSinceMs > 15000) enrollFailed(ENROLL_NOT_FOUND);
}

bool enrolling() {
  return enrollState != ENROLL_NONE;
}

// What the screen says while joining: a heading and a line of detail
void enrollText(unsigned long now, const char *&heading, const char *&detail) {
  bool slow = now - enrollSinceMs > ENROLL_PATIENCE_MS;
  heading = "Joining...";
  detail = "";
  switch (enrollState) {
    case ENROLL_WIFI:
      detail = slow ? "Can't join the Wi-Fi. Hold BOOT 5 s to check it." : "Connecting to Wi-Fi";
      break;
    case ENROLL_SERVER: {
      ServerProblem p = enrollProblem;
      if (p == PROBLEM_NONE) {
        detail = slow ? "Can't reach the server. Is it on?" : "Reaching the server";
        break;
      }
      // Say why, as soon as we know. It keeps trying.
      static char why[128];
#if HAVE_SERVER_CONFIG
      if (p == PROBLEM_NAME) snprintf(why, sizeof why, "%s\n%s\nTrying again.", problemText(p), HL_SERVER_HOST);
      else snprintf(why, sizeof why, "%s\nTrying again.", problemText(p));
#endif
      heading = "Can't connect";
      detail = why;
      break;
    }
    case ENROLL_WAITING:
      detail = "Collecting my settings";
      break;
    case ENROLL_DONE:
      heading = "All set!";
      detail = "Restarting";
      break;
    case ENROLL_NOT_FOUND:
      heading = "Code not found";
      detail = joiningNewGroup ? "Hold BOOT 5 s to enter it again, or restart me to stay in my group."
                               : "Check the invite code: hold BOOT 5 s to enter it again.";
      break;
    case ENROLL_BAD:
      heading = "That didn't work";
      detail = joiningNewGroup ? "Ask for a new invite code, or restart me to stay in my group."
                               : "Ask for a new invite code, then hold BOOT 5 s.";
      break;
    default:
      break;
  }
}
// ==== LINK END ====

// ==== PORTAL START ====
// The Setup page, for whoever owns the device (say, a gift). The device
// starts its own Wi-Fi network, "HeartLink-XXXX", protected by a password
// shown on its screen, along with a QR code that phones' cameras understand.
// Joining it on a phone opens a page to choose the home Wi-Fi network and
// enter its password; a device that isn't set up yet also asks for its invite
// code (from the admin panel). A device that is set up lists the networks it
// knows (up to MAX_WIFI): its owner can add several and remove old ones, then
// taps Done, and the device restarts and joins whichever is in range. It
// can also "Join a group" with a new invite code: that moves it to the code's
// group, or adds it back to a group it was removed from (see portalJoin()).
// It opens by itself when a device knows no Wi-Fi network yet (or isn't set
// up), and when BOOT is held for 5 seconds. It closes 10 minutes after it was
// last used, and the device restarts.

WebServer *web = nullptr;
DNSServer *dns = nullptr;
char apName[20] = "";
char apPass[9] = "";
unsigned long portalUntil = 0;
const unsigned long PORTAL_OPEN_MS = 10UL * 60 * 1000;
String portalNote;            // shown once at the top of the next page (say, "Saved")
uint8_t qrModules[45 * 45];   // the Wi-Fi QR code, one byte per module (1 = dark), row by row
int qrSize = 0;               // modules per side (0: none)

// The standard Wi-Fi QR code: a phone's camera offers to join the network
void makeWifiQr() {
  char text[96];
  snprintf(text, sizeof text, "WIFI:T:WPA;S:%s;P:%s;;", apName, apPass);
  static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(7)], code[qrcodegen_BUFFER_LEN_FOR_VERSION(7)];
  qrSize = 0;
  if (!qrcodegen_encodeText(text, temp, code, qrcodegen_Ecc_MEDIUM, 1, 7, qrcodegen_Mask_AUTO, true)) return;
  qrSize = qrcodegen_getSize(code);
  for (int y = 0; y < qrSize; y++) {
    for (int x = 0; x < qrSize; x++) qrModules[y * qrSize + x] = qrcodegen_getModule(code, x, y) ? 1 : 0;
  }
}

String htmlEscape(const char *s) {
  String out;
  for (; *s; s++) {
    switch (*s) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += *s;
    }
  }
  return out;
}

const char PORTAL_STYLE[] =
  "<meta name=viewport content='width=device-width,initial-scale=1'>"
  "<style>body{font-family:system-ui,sans-serif;max-width:28em;margin:1.5em auto;padding:0 1em;color:#222}"
  "h1{color:#d3264a;font-size:1.4em}label{display:block;margin:.8em 0 .3em;font-weight:600}"
  "input{width:100%;box-sizing:border-box;padding:.6em;font-size:1em;border:1px solid #bbb;border-radius:8px}"
  "button{margin-top:1em;padding:.7em 1.2em;font-size:1em;border:0;border-radius:8px;background:#d3264a;color:#fff}"
  ".net{display:block;width:100%;text-align:left;background:#f2f0f5;color:#222;margin:.3em 0}"
  ".muted{color:#666;font-size:.9em}.note{background:#e8f6ec;padding:.6em .8em;border-radius:8px}"
  ".saved{display:flex;align-items:center;justify-content:space-between;gap:.5em;padding:.4em 0;border-bottom:1px solid #eee}"
  ".saved form{margin:0}.saved button{margin:0;padding:.4em .8em;background:#666}"
  ".done{background:#1f7a3d}.grey{background:#666}"
  ".faces{display:grid;grid-template-columns:repeat(auto-fill,minmax(6.6em,1fr));gap:.5em}"
  ".faces button{margin:0;padding:.4em .2em;background:#000;color:#eee;border:3px solid #000;border-radius:12px;"
  "font-size:.8em;display:flex;flex-direction:column;align-items:center;gap:.2em}.faces .on{border-color:#ff4d7a}</style>";

void portalSendPage(const String &body) {
  portalUntil = millis() + PORTAL_OPEN_MS;   // someone's using it: keep it open
  web->send(200, "text/html; charset=utf-8",
            String("<!doctype html><title>Heart Link setup</title>") + PORTAL_STYLE + body);
}

// The heartfaces to choose from: tapping one chooses it straight away
String portalFaces() {
  String html = "<h2 id=faces>Your heartface</h2><p class=muted>How your heart looks: here, and for a few seconds on "
                "the others when you send them a heart. Tap one to choose it.</p><form method=post action=/face class=faces>";
  for (int i = 0; i < FACE_COUNT; i++) {
    html += "<button name=f value=" + String(i) + (i == myFace ? " class=on" : "") + "><img src='/face.bmp?f=" + String(i) +
            "&amp;v=" + FW_VERSION + "' width=96 height=96 alt=''>" + htmlEscape(FACES[i].name) + "</button>";
  }
  return html + "</form>";
}

// "Join a group": a device that's set up already can move to another group (or
// back into one it was removed from) with an invite code from the admin panel
String portalJoin() {
  if (!HAVE_SERVER_CONFIG) return "";   // set up without your own server: no invite codes
  String html = "<h2 id=join>Join a group</h2>";
  if (joiningNewGroup && inviteCode[0]) {   // (a code that didn't work is forgotten: see enrollFailed())
    String code = String(inviteCode).substring(0, 4);
    html += "<p class=note>Joining a new group with code <b>" + htmlEscape(code.c_str()) + "-...</b>. Its screen says how "
            "it's going.</p><form method=post action=/join><input type=hidden name=cancel value=1>"
            "<button class=grey>Stop: stay in my group</button></form><p class=muted>Or enter another code:</p>";
  } else {
    String group = "its group";
    if (cfg.groupName[0]) group = "<b>" + htmlEscape(cfg.groupName) + "</b>";
    html += "<p class=muted>Got an invite code from the admin panel? It moves <b>" + htmlEscape(cfg.name) +
            "</b> into that group, and it leaves " + group + ". Use it to add a device back after it was removed. "
            "Its Wi-Fi networks and heartface are kept.</p>";
  }
  if (cfg.wifiCount == 0) return html + "<p class=muted>Add a Wi-Fi network first: it needs one to join.</p>";
  return html + "<form method=post action=/join><label for=c>Invite code</label><input id=c name=c required maxlength=20 "
                "autocapitalize=characters autocomplete=off placeholder='XXXX-XXXX-XXXX'><button>Join</button></form>";
}

void portalHandleRoot() {
  String body = "<h1>&#9829; Heart Link setup</h1>";
  if (portalNote.length()) body += "<p class=note>" + portalNote + "</p>";
  portalNote = "";
  bool setUp = cfg.ok || joiningNewGroup;
  if (setUp) {
    body += "<p><b>" + htmlEscape(cfg.name) + "</b> joins whichever of these networks is in range, and moves "
            "between them by itself.</p>";
    if (cfg.wifiCount) {
      for (int i = 0; i < cfg.wifiCount; i++) {
        String safe = htmlEscape(cfg.wifi[i].ssid);
        body += "<div class=saved><span>" + safe + "</span><form method=post action=/forget><input type=hidden name=s value=\"" + safe +
                "\"><button>Remove</button></form></div>";
      }
    } else {
      body += "<p class=muted>No networks yet.</p>";
    }
    body += portalFaces();
    body += "<h2>Add a network</h2><p class=muted>2.4 GHz networks only.</p>";
  } else {
    body += portalFaces();   // first, as choosing one reloads the page
    body += "<h2>Wi-Fi</h2><p>Choose your home Wi-Fi network (2.4 GHz networks only), and type the invite code that "
            "came with this Heart Link.</p>";
  }
  int found = WiFi.scanComplete();
  if (found > 0) {
    body += "<p class=muted>Networks nearby (tap one):</p>";
    String listed = "\n";
    for (int i = 0; i < found && i < 15; i++) {
      String ssid = WiFi.SSID(i);
      if (!ssid.length() || listed.indexOf("\n" + ssid + "\n") >= 0) continue;
      listed += ssid + "\n";
      String safe = htmlEscape(ssid.c_str());
      body += "<button type=button class=net onclick=\"document.getElementById('s').value=this.dataset.s\" data-s=\"" +
              safe + "\">" + safe + "</button>";
    }
  } else {
    body += "<p class=muted>Looking for networks... reload this page in a few seconds to see them.</p>";
  }
  body += "<form method=post action=/save><label for=s>Network name</label><input id=s name=s maxlength=32 required>"
          "<label for=p>Password</label><input id=p name=p type=password maxlength=63>";
  if (setUp) {
    if (cfg.wifiCount >= MAX_WIFI) {
      body += "<p class=muted>The list is full: adding a network forgets " + htmlEscape(cfg.wifi[MAX_WIFI - 1].ssid) +
              ".</p>";
    }
    body += "<button>Add</button></form>";
    if (cfg.wifiCount) {
      body += "<form method=post action=/done><button class=done>Done: connect now</button></form>";
    }
    body += portalJoin();
  } else {
    body += "<label for=c>Invite code</label><input id=c name=c required maxlength=20 autocapitalize=characters "
            "autocomplete=off placeholder='XXXX-XXXX-XXXX'><button>Save and connect</button></form>";
  }
  portalSendPage(body);
}

// Back to the page, at `where` on it ("/" or, say, "/#faces")
void portalBackToList(const String &note, const char *where) {
  portalUntil = millis() + PORTAL_OPEN_MS;
  portalNote = note;
  web->sendHeader("Location", where, true);
  web->send(303, "text/plain", "");
}

void portalRestart(const String &body) {
  portalSendPage(body);
  restartAtMs = millis() + 2000;
}

void portalHandleSave() {
  String ssid = web->arg("s"), pass = web->arg("p");
  ssid.trim();
  if (!ssid.length() || ssid.length() > 32 || pass.length() > 63) {
    portalSendPage("<h1>Hmm</h1><p>That network name doesn't look right. <a href=/>Try again</a>.</p>");
    return;
  }
  if (pass.length() > 0 && pass.length() < 8) {
    portalSendPage("<h1>Hmm</h1><p>Wi-Fi passwords have at least 8 characters. <a href=/>Try again</a>.</p>");
    return;
  }
  if (!cfg.ok && !joiningNewGroup) {
    char code[24];
    if (normalizeInvite(web->arg("c").c_str(), code, sizeof code) != INVITE_LENGTH) {
      portalSendPage("<h1>Hmm</h1><p>That invite code doesn't look right: it has 12 letters and digits, like "
                     "7KQ2-9XWM-4HTB. <a href=/>Try again</a>.</p>");
      return;
    }
    prefs.begin("heartlink", false);
    prefs.putString("invite", code);
    prefs.end();
    rememberWifi(ssid.c_str(), pass.c_str());
    portalRestart("<h1>Saved &#9829;</h1><p>Your Heart Link is restarting and will join <b>" +
                  htmlEscape(ssid.c_str()) + "</b>. You can close this page.</p>");
    return;
  }
  // Set up already: back to the list, to add more networks, until Done
  rememberWifi(ssid.c_str(), pass.c_str());
  portalBackToList("Saved <b>" + htmlEscape(ssid.c_str()) + "</b>. Add another network, or tap Done.", "/");
}

// "Join a group" (see portalJoin): saves the code and restarts, to join with it
// (or, with cancel=1, forgets the code and restarts into its own group)
void portalHandleJoin() {
  if (!cfg.ok && !joiningNewGroup) {   // not set up: the first form takes the code
    portalRedirect();
    return;
  }
  if (web->arg("cancel") == "1") {
    prefs.begin("heartlink", false);
    prefs.remove("invite");
    prefs.end();
    portalRestart("<h1>Staying put &#9829;</h1><p>Your Heart Link is restarting, in its own group. You can close "
                  "this page.</p>");
    return;
  }
  char code[24];
  if (normalizeInvite(web->arg("c").c_str(), code, sizeof code) != INVITE_LENGTH) {
    portalSendPage("<h1>Hmm</h1><p>That invite code doesn't look right: it has 12 letters and digits, like "
                   "7KQ2-9XWM-4HTB. <a href=/#join>Try again</a>.</p>");
    return;
  }
  if (cfg.wifiCount == 0) {
    portalSendPage("<h1>Hmm</h1><p>Add a Wi-Fi network first: it needs one to join. <a href=/>Back</a>.</p>");
    return;
  }
  prefs.begin("heartlink", false);
  prefs.putString("invite", code);
  prefs.end();
  portalRestart("<h1>Joining &#9829;</h1><p>Your Heart Link is restarting to join the group with this code. Its "
                "screen says how it goes. If the code doesn't work, restart it to stay in its own group. You can close "
                "this page.</p>");
}

void portalHandleForget() {
  String ssid = web->arg("s");
  forgetWifi(ssid.c_str());
  portalBackToList("Removed <b>" + htmlEscape(ssid.c_str()) + "</b>.", "/");
}

void portalHandleFace() {
  int id = web->arg("f").toInt();
  myFace = id >= 0 && id < FACE_COUNT ? id : 0;
  prefs.begin("heartlink", false);
  prefs.putUChar("face", myFace);
  prefs.end();
  Serial.printf("Heartface: %s\n", FACES[myFace].name);
  portalBackToList("Your heartface is now <b>" + htmlEscape(FACES[myFace].name) + "</b> &#9829;" +
                   (cfg.ok && cfg.wifiCount ? " Tap Done when you've finished." : ""), "/#faces");
}

// A picture of a heartface for the page, drawn by the screen's own drawing
// code, as a 24-bit BMP (which every browser shows). It's drawn in the top left
// corner of the frame in memory; the next frame covers it up before anything
// is copied to the screen.
void portalHandleFaceImage() {
  int id = web->arg("f").toInt();
  if (id < 0 || id >= FACE_COUNT) id = 0;
  const int SIDE = 96;
  const uint32_t rowBytes = SIDE * 3, fileBytes = 54 + rowBytes * SIDE;
  uint16_t *fb = gfx->getFramebuffer();
  uint8_t *bmp = fb ? (uint8_t *)malloc(fileBytes) : nullptr;
  if (!bmp) {
    web->send(503, "text/plain", "");
    return;
  }
  gfx->fillRect(0, 0, SIDE, SIDE, COL_BG);
  drawFace(id, SIDE / 2, SIDE / 2 + 2, 27, 0, 0, 0, 0, 1000);
  memset(bmp, 0, 54);
  auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; i++) bmp[at + i] = v >> (8 * i); };
  bmp[0] = 'B';
  bmp[1] = 'M';
  put32(2, fileBytes);
  put32(10, 54);       // where the pixels start
  put32(14, 40);       // the header's size
  put32(18, SIDE);     // width
  put32(22, SIDE);     // height (rows from the bottom up)
  bmp[26] = 1;         // one plane
  bmp[28] = 24;        // bits per pixel
  put32(34, rowBytes * SIDE);
  for (int y = 0; y < SIDE; y++) {
    uint8_t *row = bmp + 54 + (SIDE - 1 - y) * rowBytes;
    for (int x = 0; x < SIDE; x++) {
      uint16_t c = fb[y * SCREEN_W + x];
      row[3 * x] = (c & 0x1F) << 3;              // blue
      row[3 * x + 1] = ((c >> 5) & 0x3F) << 2;   // green
      row[3 * x + 2] = (c >> 11) << 3;           // red
    }
  }
  web->sendHeader("Cache-Control", "max-age=86400");
  web->setContentLength(fileBytes);
  web->send(200, "image/bmp", "");
  web->sendContent((const char *)bmp, fileBytes);
  free(bmp);
}

void portalHandleDone() {
  portalRestart("<h1>All set &#9829;</h1><p>Your Heart Link is restarting and will join whichever of its networks "
                "is in range. You can close this page.</p>");
}

void portalRedirect() {
  // Phones check for a captive portal with all sorts of addresses: send them all here
  web->sendHeader("Location", "http://192.168.4.1/", true);
  web->send(302, "text/plain", "");
}

void portalStart(unsigned long now) {
  if ((!cfg.ok && !HAVE_SERVER_CONFIG) || portalActive) return;
  snprintf(apName, sizeof apName, "HeartLink-%c%c%c%c", toupper(myId[10]), toupper(myId[11]), toupper(myId[12]), toupper(myId[13]));
  uint32_t h = 2166136261u;   // the password: 8 digits made from the device id (FNV-1a hash)
  for (const char *c = myId; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
  snprintf(apPass, sizeof apPass, "%08lu", (unsigned long)(h % 100000000UL));
  makeWifiQr();
  portalActive = true;
  portalUntil = now + PORTAL_OPEN_MS;
  int channel = WiFi.status() == WL_CONNECTED ? WiFi.channel() : LINK_CHANNEL;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apName, apPass, channel);
  WiFi.scanNetworks(true);    // look for networks in the background, for the page's list
  dns = new DNSServer();
  dns->start(53, "*", WiFi.softAPIP());
  web = new WebServer(80);
  web->on("/", HTTP_GET, portalHandleRoot);
  web->on("/save", HTTP_POST, portalHandleSave);
  web->on("/forget", HTTP_POST, portalHandleForget);
  web->on("/join", HTTP_POST, portalHandleJoin);
  web->on("/done", HTTP_POST, portalHandleDone);
  web->on("/face", HTTP_POST, portalHandleFace);
  web->on("/face.bmp", HTTP_GET, portalHandleFaceImage);
  web->onNotFound(portalRedirect);
  web->begin();
  Serial.printf("Setup page: join %s (password %s), then open http://192.168.4.1\n", apName, apPass);
}

void portalPoll(unsigned long now) {
  if (!portalActive) return;
  dns->processNextRequest();
  web->handleClient();
  if ((long)(now - portalUntil) >= 0 && !restartAtMs) {
    Serial.println("Setup page closed");
    restartAtMs = now + 100;   // a restart puts the radio back exactly as it was
  }
}
// ==== PORTAL END ====

// ---- Board start-up: IO expander, touch chip, screen ----

void i2cWrite(uint8_t addr, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(value);
  Wire.endTransmission();
}

uint8_t i2cRead(uint8_t addr, uint8_t reg) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.endTransmission();
  Wire.requestFrom(addr, (uint8_t)1);
  return Wire.available() ? Wire.read() : 0;
}

bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// ---- Battery (AXP2101 power chip) and Wi-Fi, for the top bar ----
// Registers as in the XPowersLib library that Waveshare's examples use.
#define POWER_ADDR 0x34
bool powerChip = false;
int batteryLevel = -1;     // 0-100, or -1: no battery
bool batteryCharging = false;
bool usbPower = true;      // plugged in (assumed, until the power chip says otherwise)
char wifiName[33];
int wifiBars = 0;          // 0: not on Wi-Fi

void powerBegin() {
  powerChip = i2cPresent(POWER_ADDR);
  if (!powerChip) {
    Serial.println("Power chip not found: no battery level");
    return;
  }
  i2cWrite(POWER_ADDR, 0x68, i2cRead(POWER_ADDR, 0x68) | 0x01);   // battery detection on
  i2cWrite(POWER_ADDR, 0x30, i2cRead(POWER_ADDR, 0x30) | 0x01);   // battery voltage measurement on
}

void powerRead() {
  if (!powerChip) return;
  uint8_t status1 = i2cRead(POWER_ADDR, 0x00), status2 = i2cRead(POWER_ADDR, 0x01);
  batteryCharging = (status2 >> 5) == 0x01;
  usbPower = status1 & 0x20;   // "VBUS good": USB power is there
  if (!(status1 & 0x08)) {   // no battery connected
    batteryLevel = -1;
    return;
  }
  int level = i2cRead(POWER_ADDR, 0xA4);   // the chip's fuel gauge, in %
  if (level > 100) {   // not ready yet: estimate from the voltage (3.3 V empty, 4.15 V full)
    int mv = ((i2cRead(POWER_ADDR, 0x34) & 0x1F) << 8) | i2cRead(POWER_ADDR, 0x35);
    level = constrain(map(mv, 3300, 4150, 0, 100), 0, 100);
  }
  batteryLevel = level;
}

void wifiRead() {
  if (WiFi.status() != WL_CONNECTED) {
    wifiBars = 0;
    return;
  }
  snprintf(wifiName, sizeof wifiName, "%s", WiFi.SSID().c_str());
  int rssi = WiFi.RSSI();
  wifiBars = rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
}

// ---- Power saving ----
// Listening for radio messages all the time is the biggest drain on the
// battery: around 100 mA, more than the screen. On battery, with the server
// connection up, hearts arrive through the server anyway, so the radio can
// doze between the router's beacons (Wi-Fi "modem sleep"), waking about ten
// times a second. The catch: a dozing radio misses most direct radio messages,
// so other devices nearby show as "online" rather than "nearby". On USB power,
// away from Wi-Fi or without the server, it listens all the time.
bool radioDozing = false;

// Call every second or so
void powerSaverUpdate() {
  bool onBattery = powerChip && !usbPower && batteryLevel >= 0;
  bool doze = POWER_SAVER && cfg.ok && onBattery && mqttConnected && WiFi.status() == WL_CONNECTED && !portalActive;
  if (doze == radioDozing) return;
  radioDozing = doze;
  WiFi.setSleep(doze ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
  Serial.println(doze ? "Power saver: radio dozing (on battery, server connected)" : "Power saver: radio listening all the time");
}

// The screen and touch chip are held in reset by pins 0-2 of the IO expander.
// Pulse them low, then high, to start both chips (as Waveshare's examples do).
void releaseResets() {
  const uint8_t PINS = 0b00000111;
  i2cWrite(EXPANDER_ADDR, 0x03, i2cRead(EXPANDER_ADDR, 0x03) & ~PINS);   // config: pins 0-2 are outputs
  uint8_t out = i2cRead(EXPANDER_ADDR, 0x01);
  i2cWrite(EXPANDER_ADDR, 0x01, out & ~PINS);                             // low = reset
  delay(20);
  i2cWrite(EXPANDER_ADDR, 0x01, out | PINS);                              // high = run
  delay(200);   // give the chips time to start
}

// Which board is this? The touch chip gives it away: each version has a
// different one, at a different I2C address.
int detectBoardVersion() {
  if (BOARD_VERSION != 0) return BOARD_VERSION;
  for (int attempt = 0; attempt < 10; attempt++) {
    if (i2cPresent(TOUCH_ADDR_V1)) return 1;
    if (i2cPresent(TOUCH_ADDR_V2)) return 2;
    delay(100);
  }
  Serial.println("No touch chip found; assuming the original board. Set BOARD_VERSION if the screen stays black.");
  return 1;
}

// While the screen is off, the touch chip is only asked every 100 ms. Its
// signal pin makes sure a quick tap still counts: a touch sets this, and the
// next loop() checks the chip straight away.
volatile bool touchSignal = false;

void IRAM_ATTR onTouchSignal() {
  touchSignal = true;
}

// Both touch chips keep the finger count at register 0x02 and the first
// finger's position in the next 4 bytes. Returns true while a finger is down.
bool readTouch(int &x, int &y) {
  Wire.beginTransmission(touchAddr);
  Wire.write(0x02);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(touchAddr, (uint8_t)5) != 5) return false;
  uint8_t b[5];
  for (auto &value : b) value = Wire.read();
  int fingers = b[0] & 0x0F;
  if (fingers < 1 || fingers > 2) return false;
  x = ((b[1] & 0x0F) << 8) | b[2];
  y = ((b[3] & 0x0F) << 8) | b[4];
  return x < SCREEN_W && y < SCREEN_H;
}

// ---- Chime ----
// A little music-box tune, C-E-G, worked out once at start-up (no sound file
// needed). It plays in its own task, so the animation keeps running. The audio
// chip and its clock are only on while the chime plays, to save the battery.

const int SAMPLE_RATE = 16000;   // sound samples per second

struct ChimeNote {
  float freq;    // pitch, Hz
  float start;   // seconds from the start of the chime
  float fade;    // how fast it dies away (bigger = shorter)
  float gain;    // loudness, relative to the other notes
};
const ChimeNote CHIME[] = {{1046.5f, 0.00f, 4.5f, 0.9f},    // C6
                           {1318.5f, 0.14f, 4.5f, 0.9f},    // E6
                           {1568.0f, 0.28f, 3.0f, 1.0f}};   // G6, rings on a little longer
const float CHIME_SECONDS = 1.4f;
const float CHIME_ATTACK  = 0.003f;   // 3 ms fade-in at the start of each note avoids a click
const float TINK          = 0.25f;    // the brief, bright "tink" (an overtone an octave up)
const float TINK_FADE     = 22;       // how fast the tink dies away
const float CHIME_LEVEL   = 0.528f;   // brings the loudest moment to just under full volume

I2SClass i2s;
es8311_handle_t codec = nullptr;
const es8311_clock_config_t CODEC_CLOCK = {
  .mclk_inverted = false,
  .sclk_inverted = false,
  .mclk_from_mclk_pin = true,
  .mclk_frequency = SAMPLE_RATE * 256,
  .sample_frequency = SAMPLE_RATE,
};
TaskHandle_t chimeTask = nullptr;
int16_t *chimeSamples = nullptr;   // the whole chime, ready to play
int chimeLength = 0;               // in samples

// sin() of a position within a wave's cycle (0-1). Keeping the angle small
// matters: sinf() of a big angle is far slower on the ESP32.
float wave(double cycles) {
  return sinf(2 * PI * (float)(cycles - floor(cycles)));
}

// Sample number i of the chime, -1 to 1
float chimeSample(int i) {
  double t = i / (double)SAMPLE_RATE;
  float sum = 0;
  for (const auto &n : CHIME) {
    double nt = t - n.start;   // seconds since this note started
    if (nt < 0) continue;
    float envelope = min((float)nt / CHIME_ATTACK, 1.0f) * expf(-(float)nt * n.fade);
    double cycles = n.freq * nt;   // how many waves of this note so far
    float tone = wave(cycles) + TINK * expf(-(float)nt * TINK_FADE) * wave(2 * cycles);
    sum += n.gain * envelope * tone;
  }
  // fade out over the last 30 ms, so the end doesn't click
  float tail = min((CHIME_SECONDS - (float)t) / 0.03f, 1.0f);
  return sum * CHIME_LEVEL * max(tail, 0.0f);
}

// Work out the whole chime once, so playing it is just copying samples.
// (Working it out while playing was too slow, which left tiny gaps that
// sounded like distortion.)
bool makeChime() {
  chimeLength = SAMPLE_RATE * CHIME_SECONDS;
  chimeSamples = (int16_t *)malloc(chimeLength * sizeof(int16_t));
  if (!chimeSamples) return false;
  for (int i = 0; i < chimeLength; i++) chimeSamples[i] = chimeSample(i) * 32767;
  return true;
}

void writeSilence(int ms) {
  int16_t frame[2 * 64] = {};
  for (int i = 0; i < SAMPLE_RATE * ms / 1000; i += 64) i2s.write((uint8_t *)frame, sizeof frame);
}

// Starts the sound clock, then the audio chip (it needs the clock running)
bool audioOn() {
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    return false;
  }
  if (es8311_init(codec, &CODEC_CLOCK, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) != ESP_OK) return false;
  es8311_voice_volume_set(codec, CHIME_VOLUME, nullptr);
  return true;
}

// A register of the audio chip. Straight through the I2C driver, which takes
// turns with loop()'s use of the bus (Wire), since this runs in the chime task.
void codecWrite(uint8_t reg, uint8_t value) {
  const uint8_t data[2] = {reg, value};
  i2cWrite(0, AUDIO_ADDR, data, sizeof data, 100);
}

// Puts the audio chip on standby and stops the sound clock. audioOn() sets
// every register touched here again. (As Espressif's ES8311 suspend does.)
void audioOff() {
  codecWrite(0x32, 0x00);   // volume to nothing
  codecWrite(0x12, 0x02);   // DAC off
  codecWrite(0x0E, 0xFF);   // microphone amplifier and ADC off
  codecWrite(0x0D, 0xFA);   // analog circuits off
  i2s.end();
}

void chimeLoop(void *) {
  int16_t frame[2 * 128];   // left and right, 128 samples at a time
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   // sleep until a heart arrives
    if (!audioOn()) {
      Serial.println("Speaker didn't start: no chime this time");
      audioOff();
      continue;
    }
    digitalWrite(SPEAKER_AMP, HIGH);
    writeSilence(60);    // let the amplifier wake up
    for (int i = 0; i < chimeLength; i += 128) {
      int count = min(128, chimeLength - i);
      for (int j = 0; j < count; j++) frame[2 * j] = frame[2 * j + 1] = chimeSamples[i + j];
      i2s.write((uint8_t *)frame, count * 2 * sizeof(int16_t));
    }
    writeSilence(100);   // let the last sound play out before switching off
    digitalWrite(SPEAKER_AMP, LOW);
    audioOff();
  }
}

// Set up the speaker. Returns false if anything didn't start (then: no chime).
bool chimeBegin() {
  pinMode(SPEAKER_AMP, OUTPUT);
  digitalWrite(SPEAKER_AMP, LOW);
  if (CHIME_VOLUME <= 0) return false;
  unsigned long started = millis();
  if (!makeChime()) return false;
  Serial.printf("Chime worked out in %lu ms\n", millis() - started);
  i2s.setPins(I2S_BCLK, I2S_WS, I2S_DOUT, I2S_DIN, I2S_MCLK);
  codec = es8311_create(0, AUDIO_ADDR);   // 0 = the I2C bus Wire uses
  if (!codec) return false;
  bool ok = audioOn();   // checks the audio chip answers
  audioOff();            // then off until the first chime
  if (!ok) return false;
  // Its own task on core 0, so playing never holds up the screen (core 1)
  return xTaskCreatePinnedToCore(chimeLoop, "chime", 4096, nullptr, 2, &chimeTask, 0) == pdPASS;
}

// ---- Mute: the PWR button ----
// PWR is wired to the power chip (a short press switches the device on, a
// 6-second hold switches it off) and also to pin 4 of the IO expander, so the
// sketch can see it: a short press while it's running mutes or unmutes the
// chime. Kept in flash, so it stays muted after a restart.
bool muted = false;
unsigned long muteChangedMs = 0;   // for the "Sound off" / "Sound on" message
bool everMuteChanged = false;
bool pwrDown = true;               // true until we've seen it up: the press that switched the device on doesn't count
unsigned long pwrStartMs = 0;
bool pwrWoke = false;              // that press only woke the screen
const unsigned long PWR_CHECK_MS = 50;       // check the PWR button this often (it's on the I2C bus)
const unsigned long PWR_SHORT_MS = 1500;     // shorter than this: mute/unmute (longer: probably heading for power off)

void muteBegin() {
  prefs.begin("heartlink", true);
  muted = prefs.getBool("muted", false);
  prefs.end();
  if (muted) Serial.println("Chime muted (press PWR to unmute)");
}

void setMuted(bool on, unsigned long now) {
  muted = on;
  muteChangedMs = now;
  everMuteChanged = true;
  prefs.begin("heartlink", false);
  prefs.putBool("muted", muted);
  prefs.end();
  Serial.println(muted ? "PWR button: chime muted" : "PWR button: chime on");
}

bool pwrPressed() {
  return i2cRead(EXPANDER_ADDR, 0x00) & PWR_BTN_BIT;   // input port register
}

void playChime() {
  if (chimeTask && !muted) xTaskNotifyGive(chimeTask);
}

// ---- Motion sensor (QMI8658): which way is up ----
// The accelerometer feels which way gravity pulls, which says where "up" is
// while the device is held up. The gyro feels turning straight away, and keeps
// working while the device lies flat (when gravity says nothing about up).
// Together they give the angle the heart should turn to; the spring in
// spinStep() then swings the heart there.
// Registers as in the SensorLib library (QMI8658 driver).
#define IMU_ADDR_A 0x6B   // Waveshare's example looks for it at either address
#define IMU_ADDR_B 0x6A

// How the sensor sits on the board, compared with the screen. If the heart
// ends up sideways or upside down, set IMU_DEBUG to true and open the Serial
// Monitor. Hold the device upright (top bar at the top) and read "up along
// screen": y should be near +1 and x near 0.
//   - x near +1 or -1 instead: change IMU_SWAP_XY, then check again.
//   - y near -1: flip IMU_Y_SIGN (1 <-> -1).
//   - Then lean the top to the right: x should go below 0. If it goes above
//     0, flip IMU_X_SIGN.
// The values below were found by holding a real board upright (Dec 2026):
// the sensor sits a quarter turn round from the screen.
const bool IMU_SWAP_XY = true;    // true: the sensor's x runs up/down the screen, y across it
const int  IMU_X_SIGN  = -1;      // flips "up along screen" x (right/left)
const int  IMU_Y_SIGN  = 1;       // flips "up along screen" y (up/down)
const bool IMU_DEBUG   = false;

const float ACCEL_TRUST = 6;   // how fast the accelerometer corrects the gyro (per second)

uint8_t imuAddr = 0;           // 0: no motion sensor found (the heart stays upright)
bool imuRunning = false;
bool imuFresh = true;          // next reading: start from the accelerometer, no swing
float upAngle = 0;             // the angle the heart should be at (radians, anticlockwise)
float gyroBias = 0;            // the gyro's small zero error (rad/s), learnt while still
unsigned long lastImuUs = 0;
Spin spin = {};                // the heart's actual angle, on its spring

// Sensors on (true) or off (false, while the screen is off, to save the battery)
void imuSetRunning(bool on) {
  if (!imuAddr || on == imuRunning) return;
  i2cWrite(imuAddr, 0x08, on ? 0x03 : 0x00);   // CTRL7: accelerometer + gyro on, or both off
  imuRunning = on;
  imuFresh = true;
  lastImuUs = micros();
}

void imuBegin() {
  for (uint8_t addr : {IMU_ADDR_A, IMU_ADDR_B}) {
    if (i2cPresent(addr) && i2cRead(addr, 0x00) == 0x05) imuAddr = addr;   // WHO_AM_I
    if (imuAddr) break;
  }
  if (!imuAddr) {
    Serial.println("No motion sensor found: the heart won't turn");
    return;
  }
  i2cWrite(imuAddr, 0x60, 0xB0);   // reset
  delay(20);
  i2cWrite(imuAddr, 0x02, 0x40);   // CTRL1: read several registers in one go, low byte first
  i2cWrite(imuAddr, 0x03, 0x15);   // CTRL2: accelerometer ±4 g, 250 readings a second
  i2cWrite(imuAddr, 0x04, 0x55);   // CTRL3: gyro ±512 °/s, 224 readings a second
  i2cWrite(imuAddr, 0x06, 0x11);   // CTRL5: smoothing filters on for both
  imuSetRunning(true);
  Serial.printf("Motion sensor found at 0x%02X\n", imuAddr);
}

// One reading, turned to match the screen: (ux, uy) is "up" along the screen
// in g (x right, y up), uz is out of the screen, and turnRate is how fast the
// device is turning, anticlockwise as you look at the screen (rad/s)
bool imuRead(float &ux, float &uy, float &uz, float &turnRate) {
  Wire.beginTransmission(imuAddr);
  Wire.write(0x35);   // AX_L: then AY, AZ, GX, GY, GZ, 2 bytes each
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(imuAddr, (uint8_t)12) != 12) return false;
  int16_t raw[6];
  for (auto &value : raw) {
    uint8_t low = Wire.read();
    value = (int16_t)((Wire.read() << 8) | low);
  }
  float ax = raw[0] / 8192.0f, ay = raw[1] / 8192.0f;   // ±4 g range
  ux = IMU_X_SIGN * (IMU_SWAP_XY ? ay : ax);
  uy = IMU_Y_SIGN * (IMU_SWAP_XY ? ax : ay);
  uz = raw[2] / 8192.0f;
  // Swapping or flipping one axis mirrors the sensor, which reverses its turning
  int mirror = IMU_X_SIGN * IMU_Y_SIGN * (IMU_SWAP_XY ? -1 : 1);
  turnRate = mirror * raw[5] * (512.0f / 32768.0f) * DEG_TO_RAD;
  if (IMU_DEBUG) {
    static unsigned long lastPrint = 0;
    if (millis() - lastPrint >= 1000) {
      lastPrint = millis();
      Serial.printf("Motion: up along screen x=%.2f y=%.2f, out of screen %.2f, turning %.1f deg/s. "
                    "(see IMU_SWAP_XY in the sketch)\n", ux, uy, uz, turnRate / DEG_TO_RAD);
    }
  }
  return true;
}

// Reads the sensor (about 100 times a second: plenty for the screen, and each
// reading keeps the shared I2C bus busy for over a millisecond) and moves the
// heart's spring on
void imuUpdate() {
  if (!imuRunning) return;
  unsigned long us = micros();
  float dt = (us - lastImuUs) / 1e6f;
  if (dt < 0.009f) return;
  lastImuUs = us;
  float ux, uy, uz, turnRate;
  if (!imuRead(ux, uy, uz, turnRate)) return;
  if (dt > 0.1f) dt = 0.1f;

  float along = sqrtf(ux * ux + uy * uy);              // gravity along the screen, in g
  float total = sqrtf(along * along + uz * uz);         // about 1 g when not being shaken
  float seen = atan2f(-ux, uy);                         // where the accelerometer says up is
  bool still = fabsf(total - 1) < 0.05f && fabsf(turnRate - gyroBias) < 0.1f;
  if (still) gyroBias += (turnRate - gyroBias) * fminf(dt / 4, 1);   // learn the zero error over ~4 s
  float heartTurn = -(turnRate - gyroBias);   // the device turns one way, the heart the other

  // How much to believe the accelerometer: fully when held up, not at all when
  // lying flat (up could be anywhere) or being shaken
  float trust = fminf(fmaxf((along - 0.25f) / 0.35f, 0), 1);
  if (fabsf(total - 1) > 0.3f) trust = 0;

  if (imuFresh) {   // just woke: start from the accelerometer, without a swing
    imuFresh = false;
    if (trust > 0.5f) upAngle = seen;
    spin = {upAngle, 0, 0, 0};
    return;
  }
  upAngle = wrapAngle(upAngle + heartTurn * dt);
  upAngle = wrapAngle(upAngle + wrapAngle(seen - upAngle) * fminf(trust * ACCEL_TRUST * dt, 1));
  for (float left = dt; left > 0; left -= 0.005f) spinStep(spin, upAngle, heartTurn, fminf(left, 0.005f));
}

// Is the heart still swinging or jiggling? (then the screen redraws faster)
bool spinMoving() {
  return fabsf(spin.speed) > 0.02f || fabsf(spin.squash) > 0.003f || fabsf(wrapAngle(upAngle - spin.tilt)) > 0.005f;
}

// ---- Timing ----
const unsigned long FRAME_MS = 33;           // ~30 frames per second
const unsigned long FRAME_MOVING_MS = 16;    // ~60 while the heart turns, if the screen keeps up
const unsigned long TOUCH_EVERY_MS = 20;     // check the touch chip 50 times a second
const unsigned long TOUCH_EVERY_DARK_MS = 100;   // ... and 10 times a second while the screen is off
const unsigned long REST_MS = 1;             // the pause between rounds of loop(), so the processor can doze
const unsigned long REST_DARK_MS = 20;       // ... and while the screen is off
const unsigned long BEAT_MS = 1000;          // 60 beats per minute
const unsigned long BLINK_MS = 500;
const unsigned long RESULT_SHOW_MS = 2500;   // how long "Delivered" etc. stay up
const unsigned long MIN_TAP_GAP_MS = 150;    // ignore taps closer together than this
const unsigned long TAP_BEAT_MS = 700;       // the single "lub-dub" when you send
const unsigned long FLASH_MS = 450;          // how long the heart stays lit up
const unsigned long RING_MS = 600;           // how long the ring takes to spread and fade

unsigned long lastFrame = 0, lastTouchCheck = 0, lastTapMs = 0;
unsigned long beatStart = 0;
unsigned long lastSendMs = 0;   // when we last sent a heart (for the feedback)
int sendX = 0, sendY = 0;       // and where: the tap, or the middle of the heart
bool everBeat = false, everSent = false, fingerDown = false;
bool lastButton = false;
unsigned long buttonChangedMs = 0;
unsigned long pressStartMs = 0;   // when BOOT went down
bool pressWoke = false;           // that press only woke the screen
bool pressUsed = false;           // that press opened the Setup page
const unsigned long SHORT_PRESS_MS = 1000;      // shorter than this: send a heart
const unsigned long HOLD_FOR_SETUP_MS = 5000;   // hold this long: the Setup page
unsigned long lastActivity = 0;
uint8_t brightness = 0;
bool screenAsleep = false;   // the screen chip is asleep (it is while the screen is off)

// A smooth 0 -> 1 -> 0 bump, lasting `length` of the cycle from `start`
float bump(float t, float start, float length) {
  if (t < start || t > start + length) return 0;
  return sinf((t - start) / length * PI);
}

// "Lub-dub", then a pause: how expanded the heart is (0-1), `ms` into the beating
float heartbeat(unsigned long ms) {
  float t = (ms % BEAT_MS) / (float)BEAT_MS;
  return max(bump(t, 0.00, 0.14), bump(t, 0.20, 0.14) * 0.6f);
}

// Brightness 0 also puts the screen chip to sleep, where it uses next to
// nothing; any other level wakes it (which takes about a quarter of a second).
void setBrightness(uint8_t level) {
  if (level == brightness) return;
  if (level == 0) {
    panel->setBrightness(0);
    gfx->fillScreen(RGB565(0, 0, 0));   // so it wakes up black, not showing an old frame
    gfx->flush();
    panel->displayOff();
    screenAsleep = true;
    imuSetRunning(false);
  } else {
    if (screenAsleep) panel->displayOn();
    screenAsleep = false;
    imuSetRunning(true);
    panel->setBrightness(level);
  }
  brightness = level;
}

void wake(unsigned long now) {
  lastActivity = now;
  setBrightness(BRIGHT);
}

// One "lub-dub" right after you send, so you can see your tap counted
float sendBeat(unsigned long ms) {
  float t = ms / (float)TAP_BEAT_MS;
  return max(bump(t, 0.00, 0.30), bump(t, 0.40, 0.30) * 0.7f);
}

float randomBetween(float lo, float hi) {
  return lo + (hi - lo) * (esp_random() / 4294967295.0f);
}

void spawnSparks(int x, int y, unsigned long now) {
  int made = 0;
  for (auto &s : sparks) {
    if (s.alive && now - s.born < SPARK_LIFE_MS) continue;   // still in use
    s = {(float)x, (float)y, randomBetween(-120, 120), randomBetween(-260, -120), now, true};
    if (++made == 8) break;
  }
}

// Send a heart, with feedback starting at (x, y). If the screen is off, this
// only wakes it (the first tap on a dark screen shouldn't send anything).
void sendFrom(int x, int y, unsigned long now, const char *how) {
  bool wasOff = brightness == 0;
  wake(now);
  if (wasOff || !cfg.ok || portalActive) return;
  sendHeart(now);
  unreadClear();
  everSent = true;
  lastSendMs = now;
  sendX = x;
  sendY = y;
  spawnSparks(x, y, now);
  Serial.printf("%s: sending a heart\n", how);
}

void setup() {
  setCpuFrequencyMhz(CPU_MHZ);
  Serial.setRxBufferSize(8192);   // room for the settings the admin panel sends
  Serial.begin(115200);
  updateBootCheck();   // first: a just-installed version that keeps crashing goes back to the old one
  pinMode(BOOT_BTN, INPUT_PULLUP);

  Wire.begin(I2C_SDA, I2C_SCL);
  releaseResets();
  int version = detectBoardVersion();
  touchAddr = version == 2 ? TOUCH_ADDR_V2 : TOUCH_ADDR_V1;
  pinMode(TOUCH_INT, INPUT_PULLUP);
  attachInterrupt(TOUCH_INT, onTouchSignal, FALLING);
  if (version == 2) {
    i2cWrite(touchAddr, 0xFE, 0x01);   // CST820: don't doze off, so it always answers
    panel = new Arduino_CO5300(bus, GFX_NOT_DEFINED, 0, SCREEN_W, SCREEN_H, 16, 0, 0, 0);
  } else {
    panel = new Arduino_SH8601(bus, GFX_NOT_DEFINED, 0, SCREEN_W, SCREEN_H);
  }
  Serial.printf("Board version %d detected\n", version);

  gfx = new Arduino_Canvas(SCREEN_W, SCREEN_H, panel);
  if (!gfx->begin()) {   // starts the screen AND allocates the frame
    Serial.println("Display/canvas init failed! Is Tools > PSRAM set to OPI PSRAM?");
  }
  wake(millis());

  powerBegin();
  muteBegin();
  unreadBegin();
  imuBegin();
  if (chimeBegin()) Serial.println("Speaker ready");
  else Serial.println(CHIME_VOLUME > 0 ? "Speaker failed to start: no chime" : "Chime turned off");

  identityBegin();
  if (cfg.ok) {
    if (!linkBegin()) Serial.println("ESP-NOW failed to start");
    if (cfg.wifiCount == 0) portalStart(millis());   // no Wi-Fi yet: open the setup page
  } else if (HAVE_SERVER_CONFIG && !enrollBegin()) {
    portalStart(millis());   // not set up, no invite code yet: open the setup page
  }
}

void loop() {
  // Rest between rounds, so the processor dozes instead of running flat out.
  // Hearts and taps aren't missed: they wait in a queue, or in the chips.
  delay(brightness == 0 ? REST_DARK_MS : REST_MS);
  unsigned long now = millis();
  provisioningPoll(now);   // the admin panel, over USB
  portalPoll(now);         // the Setup page, when it's open
  enrollPoll(now);         // joining with an invite code

  if (linkUpdate(now)) {
    beatStart = now;
    everBeat = true;
    wake(now);
    playChime();
  }

  updatePoll(now);   // firmware updates from the admin panel
  imuUpdate();   // which way is up

  // A tap on the heart (finger going down) sends a heart. Touches elsewhere,
  // like fingers at the edges holding the device, only wake the screen.
  unsigned long touchEvery = brightness == 0 ? TOUCH_EVERY_DARK_MS : TOUCH_EVERY_MS;
  if (touchSignal || now - lastTouchCheck >= touchEvery) {
    touchSignal = false;
    lastTouchCheck = now;
    int x, y;
    bool down = readTouch(x, y);
    if (down && !fingerDown && now - lastTapMs >= MIN_TAP_GAP_MS) {
      lastTapMs = now;
      if (onHeart(x, y, spin.tilt)) {
        char how[32];
        snprintf(how, sizeof how, "Tap at %d,%d", x, y);
        sendFrom(x, y, now, how);
      } else {
        wake(now);
      }
    }
    fingerDown = down;
  }

  // BOOT: a short press sends a heart; holding it for 5 s opens the Setup page
  bool pressed = digitalRead(BOOT_BTN) == LOW;
  if (pressed != lastButton && now - buttonChangedMs > 40) {   // (ignoring contact bounce)
    lastButton = pressed;
    buttonChangedMs = now;
    if (pressed) {
      pressStartMs = now;
      pressWoke = brightness == 0;   // a press on a dark screen only wakes it
      pressUsed = false;
      wake(now);
    } else if (!pressWoke && !pressUsed && now - pressStartMs < SHORT_PRESS_MS) {
      sendFrom(HEART_X, HEART_Y, now, "BOOT button");
    }
  }
  bool canSetup = cfg.ok || HAVE_SERVER_CONFIG;
  if (lastButton && !pressUsed && canSetup && now - pressStartMs >= HOLD_FOR_SETUP_MS) {
    pressUsed = true;
    portalStart(now);
  }
  bool holding = lastButton && !pressUsed && canSetup && now - pressStartMs >= SHORT_PRESS_MS;

  // PWR: a short press mutes or unmutes the chime
  static unsigned long lastPwrCheckMs = 0;
  if (now - lastPwrCheckMs >= PWR_CHECK_MS) {
    lastPwrCheckMs = now;
    bool down = pwrPressed();
    if (down && !pwrDown) {
      pwrStartMs = now;
      pwrWoke = brightness == 0;   // like BOOT: a press on a dark screen only wakes it
      wake(now);
    } else if (!down && pwrDown && pwrStartMs && !pwrWoke && now - pwrStartMs < PWR_SHORT_MS) {
      setMuted(!muted, now);
      wake(now);
    }
    pwrDown = down;
  }

  // Keep the screen on while it shows setup instructions or progress
  if (portalActive || holding || enrolling()) wake(now);
  if (now - lastActivity > OFF_AFTER_MS) setBrightness(0);
  else if (now - lastActivity > DIM_AFTER_MS) setBrightness(DIM);

  // Battery every 5 s, even with the screen off: the power saver needs to
  // know when USB is plugged in. Whether the radio may doze, every second.
  static unsigned long lastPowerMs = 0, lastSaverMs = 0, lastWifiMs = 0;
  if (lastPowerMs == 0 || now - lastPowerMs >= 5000) {
    lastPowerMs = now;
    powerRead();
  }
  if (now - lastSaverMs >= 1000) {
    lastSaverMs = now;
    powerSaverUpdate();
  }

  if (now - lastFrame < (spinMoving() ? FRAME_MOVING_MS : FRAME_MS)) return;
  lastFrame = now;
  if (brightness == 0) return;   // screen off: nothing to draw

  // Wi-Fi every second
  if (lastWifiMs == 0 || now - lastWifiMs >= 1000) {
    lastWifiMs = now;
    wifiRead();
  }

  View v = {};
  v.now = now;
  v.mode = portalActive ? MODE_SETUP : cfg.ok ? MODE_RUN : enrolling() ? MODE_ENROLL : MODE_UNSET;
  v.wifiName = wifiBars ? wifiName : nullptr;
  v.wifiBars = wifiBars;
  v.hasPower = powerChip;
  v.battery = batteryLevel;
  v.charging = batteryCharging;
  v.muted = muted;
  v.deviceId = myId;
  v.apName = apName;
  v.apPass = apPass;
  v.qr = qrModules;
  v.qrSize = qrSize;
  v.inviteSetup = !cfg.ok && !joiningNewGroup;
  enrollText(now, v.enrollHeading, v.enrollDetail);
  char updateText[64];
  if (cfg.ok && !portalActive && updating()) {   // a firmware update is on its way in
    v.mode = MODE_ENROLL;
    v.enrollHeading = "Updating";
    if (updState == UPD_READY) snprintf(updateText, sizeof updateText, "Version %s\nRestarting...", updWant.version);
    else snprintf(updateText, sizeof updateText, "Version %s\n%d%%\nPlease keep me switched on.", updWant.version, (int)updPercent);
    v.enrollDetail = updateText;
  }
  LinkSummary group = linkSummary(now);
  v.link = linkStatus(now);
  v.others = group.total;
  v.nearby = group.nearby;
  v.reachable = group.reachable;
  v.onlyName = group.onlyName;
  v.beating = everBeat && now - beatStart < BEAT_SHOW_MS;
  v.fromName = lastFromName;
  unsigned long sinceSend = now - lastSendMs;
  float sentPulse = everSent && sinceSend < TAP_BEAT_MS ? sendBeat(sinceSend) : 0;
  v.beat = max(v.beating ? heartbeat(now - beatStart) : 0.0f, sentPulse);
  v.flash = everSent && sinceSend < FLASH_MS ? 1 - sinceSend / (float)FLASH_MS : 0;
  v.ring = everSent && sinceSend < RING_MS ? sinceSend / (float)RING_MS : -1;
  v.ringX = sendX;
  v.ringY = sendY;
  v.breath = 0.5f - 0.5f * cosf(now / 4000.0f * 2 * PI);
  v.showText = ((now - beatStart) / BLINK_MS) % 2 == 0;
  v.unread = unread.total;
  v.unreadSenders = unread.senders;
  v.unreadFrom = unread.from;
  v.acked = sendAcked;
  v.expected = sendExpected;
  bool showResult = now - sendStateMs < RESULT_SHOW_MS;
  v.footer = FOOT_HINT;
  if (holding) v.footer = FOOT_HOLD;
  else if (everMuteChanged && now - muteChangedMs < RESULT_SHOW_MS) v.footer = muted ? FOOT_MUTED : FOOT_UNMUTED;
  else if (sendState == SEND_PENDING) v.footer = FOOT_SENDING;
  else if (showResult && sendState == SEND_DELIVERED) v.footer = FOOT_DELIVERED;
  else if (showResult && sendState == SEND_PARTIAL) v.footer = FOOT_PARTIAL;
  else if (showResult && sendState == SEND_FAILED) v.footer = FOOT_FAILED;
  // AMOLED pixels that show the same thing for hours can leave a faint ghost
  // ("burn-in"). Moving everything by a pixel or two every minute avoids that.
  unsigned long minute = now / 60000;
  v.ox = (int)(minute % 5) - 2;
  v.oy = (int)((minute / 5) % 5) - 2;
  v.tilt = spin.tilt;
  v.squash = spin.squash;
  // Our own heartface, or for a few seconds after a heart arrives, the sender's
  v.face = myFace;
  if (everBeat) arrivalFace(myFace, lastFromFace, now - beatStart, v.face, v.edgeOn);

  drawView(v);
  gfx->flush();
}
