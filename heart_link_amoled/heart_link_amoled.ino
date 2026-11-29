// Heart Link, touch-screen side (ESP32-S3-Touch-AMOLED-1.8).
//
// Pairs with heart_link_stick on the ESP32-S3-LCD-1.47. Tap the screen (or
// press the BOOT button) to send a heart: the heart here beats once and lights
// up, a ring and little hearts appear where you tapped, and the heart on the
// stick starts beating. When the stick sends one back (its BOOT button), the
// speaker plays a little music-box chime, and the heart here beats and the
// message blinks.
//
// Near each other, the boards talk directly by radio (ESP-NOW, with Espressif's
// long-range mode): no router or internet needed. Far apart, for example in two
// homes, they go through your own message server over the internet: see
// heart_link_server/README.md, which also makes this sketch's secrets.h.
//
// Works on both versions of this board (original: SH8601 screen + FT3168
// touch; V2: CO5300 screen + CST820 touch). It works out which one it's on by
// itself; see BOARD_VERSION if that ever goes wrong.
//
// Both sketches must use the same LINK_CODE and LINK_CHANNEL (SETTINGS below).

#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <WiFiMulti.h>
#include "mqtt_client.h"   // the MQTT client built into the ESP32 boards package
#include <ESP_I2S.h>    // comes with the ESP32 boards package
#include "es8311.h"     // the audio chip's driver, from Espressif (in this folder)

// ---- SETTINGS ---- (the message that blinks is MESSAGE, at the start of the drawing code)
const uint32_t LINK_CODE = 4242;            // any number; must match heart_link_stick
const uint8_t  LINK_CHANNEL = 1;            // radio channel 1-13 while not on Wi-Fi; must match too
const char *MY_NAME      = "amoled";  // this board's name on your server
const char *PARTNER_NAME = "stick";   // the other board's
const unsigned long BEAT_SHOW_MS = 6000;    // how long the heart beats after one arrives
const unsigned long DIM_AFTER_MS = 30000;   // dim the screen after 30 s of nothing happening
const unsigned long OFF_AFTER_MS = 300000;  // and turn it off after 5 minutes (tap or a heart wakes it)
const uint8_t BRIGHT = 200;                 // screen brightness, 0-255
const uint8_t DIM = 40;
const int BOARD_VERSION = 0;   // 0 = detect automatically, 1 = original board, 2 = V2 board
const int CHIME_VOLUME = 60;   // speaker volume for the chime when a heart arrives, 0-100 (0 = silent)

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

// ==== SCENE START ====
// Pure drawing code: given a View (what should be on screen right now), draw
// one frame onto the canvas. No timing, touch or radio logic in here.
// The background is black: on an AMOLED, black pixels are switched off, so
// they look deep black and use almost no power.

// ---- SETTING: the message ----
const char *MESSAGE = "Hi back! \x03";   // blinks while a heart beats (\x03 is a heart; 15 characters fit)

const uint16_t COL_BG      = RGB565(0, 0, 0);
const uint16_t COL_TEXT    = RGB565(255, 220, 0);   // yellow
const uint16_t COL_SHINE   = RGB565(255, 140, 150); // light pink highlight
const uint16_t COL_DIMTEXT = RGB565(120, 120, 140); // grey for hints
const uint16_t COL_ONLINE  = RGB565(90, 180, 255); // light blue
const uint16_t COL_GOOD    = RGB565(60, 220, 110);  // green
const uint16_t COL_BAD     = RGB565(255, 110, 70);  // orange
const uint8_t HEART_RGB[3] = {230, 20, 40};    // red
const uint8_t FLASH_RGB[3] = {255, 170, 190};  // the light pink it flashes to when you send

const int   HEART_X    = SCREEN_W / 2;
const int   HEART_Y    = 235;
const float HEART_SIZE = 95;      // pixels per maths unit
const float BEAT_GROW  = 0.18;    // grows up to 18% bigger on a beat

const unsigned long SPARK_LIFE_MS = 1400;   // how long a floating heart lasts
const int MAX_SPARKS = 24;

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
enum Footer : uint8_t { FOOT_HINT, FOOT_SENDING, FOOT_DELIVERED, FOOT_FAILED };

struct View {
  unsigned long now;
  LinkStatus link;  // can we reach the other board, and how
  bool  beating;     // a heart arrived: beat for a while
  float beat;        // 0 = resting, 1 = fully expanded
  float breath;      // 0-1, slow "breathing" while waiting
  bool  showText;    // blink state of the message
  int   sent, received;
  Footer footer;
  int   ox, oy;      // shifts everything a few pixels now and then (see loop())
  float flash;       // 0-1: the heart lights up for a moment after you send
  float ring;        // 0-1: how far the ring around your finger has spread, or -1 for no ring
  int   ringX, ringY;
};

// A colour part way between two colours (f = 0 gives a, f = 1 gives b)
uint16_t mixColor(const uint8_t a[3], const uint8_t b[3], float f) {
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  return RGB565((int)(a[0] + (b[0] - a[0]) * f), (int)(a[1] + (b[1] - a[1]) * f),
                (int)(a[2] + (b[2] - a[2]) * f));
}

// The floating hearts' pink, faded towards black (f = 1 full, 0 black)
uint16_t sparkShade(float f) {
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  return RGB565((int)(255 * f), (int)(120 * f), (int)(160 * f));
}

void drawCentered(const char *text, int x, int y, int size, uint16_t color) {
  gfx->setTextSize(size);
  gfx->setTextColor(color);
  int16_t bx, by;
  uint16_t bw, bh;
  gfx->getTextBounds(text, 0, 0, &bx, &by, &bw, &bh);
  gfx->setCursor(x - bw / 2, y);
  gfx->print(text);
}

// Every point (x, y) where (x² + y² - 1)³ - x²·y³ <= 0 is inside a heart.
// We scan rows of pixels and draw each row's "inside" run as one line.
bool insideHeart(float x, float y) {
  float a = x * x + y * y - 1;
  return a * a * a - x * x * y * y * y <= 0;
}

void drawHeart(int cx, int cy, float size, uint16_t color) {
  int reach = size * 1.3f;
  cy += size * 0.12f;   // the maths heart sits a bit high; nudge it to look centred
  for (int py = cy - reach; py <= cy + reach; py++) {
    float y = -(py - cy) / size;
    int runStart = -1;
    for (int px = cx - reach; px <= cx + reach + 1; px++) {
      float x = (px - cx) / size;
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

void drawSparks(unsigned long now) {
  for (auto &s : sparks) {
    if (!s.alive || now - s.born >= SPARK_LIFE_MS) continue;
    float t = (now - s.born) / 1000.0f;            // seconds since it appeared
    float age = t * 1000.0f / SPARK_LIFE_MS;       // 0 -> 1 over its life
    float x = s.x + s.vx * t;
    float y = s.y + s.vy * t - 60 * t * t;         // speeds up as it floats away
    drawHeart(x, y, 11 * (1 - 0.5f * age), sparkShade(1 - age));
  }
}

void drawView(const View &v) {
  gfx->fillScreen(COL_BG);
  int cx = SCREEN_W / 2 + v.ox;

  // Top: is the other board in range?
  const char *status = v.link == LINK_NEARBY ? "Stick nearby" : v.link == LINK_ONLINE ? "Stick online" : "Looking for the stick...";
  uint16_t statusColor = v.link == LINK_NEARBY ? COL_GOOD : v.link == LINK_ONLINE ? COL_ONLINE : COL_DIMTEXT;
  gfx->setTextSize(2);
  int16_t bx, by;
  uint16_t bw, bh;
  gfx->getTextBounds(status, 0, 0, &bx, &by, &bw, &bh);
  int sx = cx - (bw + 18) / 2;
  gfx->fillCircle(sx + 5, 31 + v.oy, 5, statusColor);
  gfx->setCursor(sx + 18, 24 + v.oy);
  gfx->setTextColor(statusColor);
  gfx->print(status);

  if (v.beating && v.showText) drawCentered(MESSAGE, cx, 72 + v.oy, 4, COL_TEXT);

  // The heart: beats when one arrives or when you tap, breathes gently otherwise
  float size = v.beating ? HEART_SIZE * (1 + BEAT_GROW * v.beat)
                         : HEART_SIZE * (0.9f + 0.03f * v.breath + BEAT_GROW * v.beat);
  int hx = HEART_X + v.ox, hy = HEART_Y + v.oy;
  drawHeart(hx, hy, size, mixColor(HEART_RGB, FLASH_RGB, v.flash));
  gfx->fillEllipse(hx - size * 0.55f, hy - size * 0.55f, size * 0.17f, size * 0.10f, COL_SHINE);

  drawRing(v.ringX, v.ringY, v.ring);
  drawSparks(v.now);

  switch (v.footer) {
    case FOOT_HINT:      drawCentered("Tap to send a heart", cx, 384 + v.oy, 2, COL_DIMTEXT); break;
    case FOOT_SENDING:   drawCentered("Sending...", cx, 384 + v.oy, 2, COL_TEXT); break;
    case FOOT_DELIVERED: drawCentered("Delivered \x03", cx, 384 + v.oy, 2, COL_GOOD); break;
    case FOOT_FAILED:    drawCentered("Didn't arrive. Try again?", cx, 384 + v.oy, 2, COL_BAD); break;
  }

  if (v.sent > 0 || v.received > 0) {
    char counts[40];
    snprintf(counts, sizeof counts, "sent %d   got %d", v.sent, v.received);
    drawCentered(counts, cx, 414 + v.oy, 2, COL_DIMTEXT);
  }
}

#ifdef PREVIEW
// Only used by tools/preview. 0 = waiting, 1 = just tapped while linked over
// the internet (heart lit up, ring and hearts floating up), 2 = a heart arrived from the stick,
// 3 = the stick is out of range.
void drawScene(float value, bool) {
  int demo = value;
  View v = {};
  v.now = 10000;
  v.link = demo == 3 ? LINK_NONE : demo == 1 ? LINK_ONLINE : LINK_NEARBY;
  v.beating = demo == 2;
  v.beat = demo == 2 ? 0.9f : (demo == 1 ? 0.6f : 0);
  v.breath = 0.5f;
  v.showText = true;
  v.sent = demo == 0 ? 0 : 5;
  v.received = demo == 0 ? 0 : 2;
  v.footer = demo == 0 ? FOOT_HINT : demo == 1 ? FOOT_DELIVERED : demo == 2 ? FOOT_HINT : FOOT_FAILED;
  v.flash = demo == 1 ? 0.6f : 0;
  v.ring = demo == 1 ? 0.35f : -1;
  v.ringX = 250;
  v.ringY = 300;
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

// ==== LINK START (keep identical in heart_link_stick and heart_link_amoled) ====
// How the two boards reach each other. Two routes, used side by side:
//
//  1. Direct radio (ESP-NOW), when the boards are near each other. Messages
//     alternate between Espressif's long-range mode (about 2-2.5x the range of
//     ordinary Wi-Fi) and the ordinary rate, so they get through whichever one
//     the other board can hear.
//  2. The internet (MQTT), through your own Mosquitto server, at any distance.
//     Needs secrets.h (see secrets.example.h and heart_link_server/README.md).
//
// Every heart goes both ways at once. Each heart carries a number, so one that
// arrives twice (or by both routes) is only counted once.
//
// Messages:
//   HELLO  every second over the radio, so each side knows the other is nearby
//   HEART  a heart; re-sent a few times until the other side confirms
//   GOT_IT the confirmation ("I got heart number N"), sent back the way it came

struct WifiNetwork {
  const char *ssid;
  const char *password;
};
#if __has_include("secrets.h")
#include "secrets.h"
#define HAVE_INTERNET 1
#else
#define HAVE_INTERNET 0    // no secrets.h: direct radio only
#endif

enum : uint8_t { MSG_HELLO = 1, MSG_HEART = 2, MSG_GOT_IT = 3 };

struct __attribute__((packed)) LinkMsg {
  uint32_t magic;   // identifies our messages, so other ESP-NOW gadgets are ignored
  uint8_t  kind;    // MSG_...
  uint16_t seq;     // which heart this is about
};

enum Route : uint8_t { VIA_RADIO, VIA_INTERNET };
struct Inbound {
  LinkMsg msg;
  Route via;
};

const uint32_t LINK_MAGIC = 0x48524C01u ^ LINK_CODE;   // "HRL" + version 1, mixed with LINK_CODE
const uint8_t  BROADCAST_ADDR[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
const unsigned long HELLO_EVERY_MS  = 1000;
const unsigned long ANNOUNCE_EVERY_MS = 30000;   // re-tell the server we're online
const unsigned long LINK_TIMEOUT_MS = 7000;   // not "nearby" if nothing heard for this long
const unsigned long RETRY_MS        = 250;
const int           MAX_TRIES       = 12;     // ~3 s of trying before "not delivered"

enum SendState { SEND_IDLE, SEND_PENDING, SEND_DELIVERED, SEND_FAILED };

QueueHandle_t inbox;              // the radio and the internet hand messages over here
unsigned long lastHeardMs = 0;    // last radio message from the other board
bool everHeard = false;
uint16_t nextSeq;                 // number for the next heart we send
uint16_t sendingSeq;              // the heart we're trying to deliver
int sendTries = 0;
unsigned long lastTryMs = 0;
SendState sendState = SEND_IDLE;
unsigned long sendStateMs = 0;    // when sendState last changed
int32_t lastHeartSeq = -1;        // the last heart we received (to ignore repeats)

volatile bool mqttConnected = false;   // we're connected to the server
volatile bool partnerOnline = false;   // the server says the other board is connected too
esp_mqtt_client_handle_t mqtt = nullptr;
char myMsgTopic[64], myStatusTopic[64], partnerMsgTopic[64], partnerStatusTopic[64];

// Runs in the Wi-Fi task, not in loop(): just pass the message on
void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len != sizeof(LinkMsg)) return;
  Inbound in;
  memcpy(&in.msg, data, sizeof in.msg);
  if (in.msg.magic != LINK_MAGIC) return;
  in.via = VIA_RADIO;
  xQueueSend(inbox, &in, 0);
}

// Radio messages take turns between long-range mode and the ordinary rate
void sendRadio(uint8_t kind, uint16_t seq) {
  static bool longRange = true;
  esp_now_rate_config_t rate = {};
  rate.phymode = longRange ? WIFI_PHY_MODE_LR : WIFI_PHY_MODE_11B;
  rate.rate = longRange ? WIFI_PHY_RATE_LORA_250K : WIFI_PHY_RATE_1M_L;
  esp_now_set_peer_rate_config(BROADCAST_ADDR, &rate);
  longRange = !longRange;
  LinkMsg m = {LINK_MAGIC, kind, seq};
  esp_now_send(BROADCAST_ADDR, (const uint8_t *)&m, sizeof m);
}

void sendInternet(uint8_t kind, uint16_t seq) {
  if (!mqtt || !mqttConnected) return;
  LinkMsg m = {LINK_MAGIC, kind, seq};
  // enqueue rather than publish: it never makes loop() wait for the network
  esp_mqtt_client_enqueue(mqtt, myMsgTopic, (const char *)&m, sizeof m, 1, 0, true);
}

#if HAVE_INTERNET
WiFiMulti wifiMulti;

bool topicIs(esp_mqtt_event_handle_t e, const char *topic) {
  return e->topic_len == (int)strlen(topic) && strncmp(e->topic, topic, e->topic_len) == 0;
}

// Runs in the MQTT client's own task
void onMqttEvent(void *, esp_event_base_t, int32_t id, void *data) {
  esp_mqtt_event_handle_t e = (esp_mqtt_event_handle_t)data;
  if (id == MQTT_EVENT_CONNECTED) {
    mqttConnected = true;
    esp_mqtt_client_subscribe_single(mqtt, partnerMsgTopic, 1);
    esp_mqtt_client_subscribe_single(mqtt, partnerStatusTopic, 1);
    esp_mqtt_client_publish(mqtt, myStatusTopic, "online", 0, 1, 1);   // kept by the server for the other board
    Serial.println("Internet: connected to the server");
  } else if (id == MQTT_EVENT_DISCONNECTED) {
    if (mqttConnected) Serial.println("Internet: lost the server");
    mqttConnected = false;
    partnerOnline = false;
  } else if (id == MQTT_EVENT_DATA) {
    if (topicIs(e, partnerStatusTopic)) {
      bool online = e->data_len == 6 && memcmp(e->data, "online", 6) == 0;
      if (online != partnerOnline) Serial.printf("Internet: the other board is %s\n", online ? "online" : "offline");
      partnerOnline = online;
    } else if (topicIs(e, partnerMsgTopic) && e->data_len == sizeof(LinkMsg)) {
      Inbound in;
      memcpy(&in.msg, e->data, sizeof in.msg);
      if (in.msg.magic != LINK_MAGIC) return;
      in.via = VIA_INTERNET;
      xQueueSend(inbox, &in, 0);
    }
  }
}

// Keeps the board on Wi-Fi, joining the strongest network from secrets.h, and
// moving to another one when its network goes away (say, from home Wi-Fi to a
// phone hotspot). It has its own task because looking for networks takes a few
// seconds.
void wifiTask(void *) {
  // We do all the reconnecting here. Arduino's own automatic reconnect keeps
  // retrying the network that just went away, and while it does, the board
  // can't look for the others.
  WiFi.setAutoReconnect(false);
  for (const auto &n : WIFI_NETWORKS) wifiMulti.addAP(n.ssid, n.password);
  bool wasConnected = false;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      wasConnected = true;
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
      // None of our networks is here. Go back to LINK_CHANNEL, where a board
      // that isn't on Wi-Fi listens, and look again in 20 seconds.
      esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
      Serial.println("Wi-Fi: none of the networks in secrets.h found; looking again in 20 s");
      vTaskDelay(pdMS_TO_TICKS(20000));
    }
  }
}

void internetBegin() {
  snprintf(myMsgTopic, sizeof myMsgTopic, "heartlink/%lu/%s/msg", (unsigned long)LINK_CODE, MY_NAME);
  snprintf(myStatusTopic, sizeof myStatusTopic, "heartlink/%lu/%s/status", (unsigned long)LINK_CODE, MY_NAME);
  snprintf(partnerMsgTopic, sizeof partnerMsgTopic, "heartlink/%lu/%s/msg", (unsigned long)LINK_CODE, PARTNER_NAME);
  snprintf(partnerStatusTopic, sizeof partnerStatusTopic, "heartlink/%lu/%s/status", (unsigned long)LINK_CODE, PARTNER_NAME);
  static char clientId[48];
  snprintf(clientId, sizeof clientId, "heartlink-%s-%lu", MY_NAME, (unsigned long)LINK_CODE);

  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.hostname = MQTT_HOST;
  cfg.broker.address.port = MQTT_PORT;
  cfg.broker.address.transport = MQTT_TRANSPORT_OVER_SSL;   // encrypted
  cfg.broker.verification.certificate = MQTT_CA_CERT;
  // Only a server holding a certificate made by YOUR certificate authority
  // (MQTT_CA_CERT) is accepted, so the name check can safely be skipped. That
  // lets a board at home use the server's local address instead of its name.
  cfg.broker.verification.skip_cert_common_name_check = true;
  cfg.credentials.client_id = clientId;
  cfg.credentials.username = MQTT_USER;
  cfg.credentials.authentication.password = MQTT_PASSWORD;
  cfg.session.keepalive = 30;
  // If this board vanishes, the server tells the other board it's offline
  cfg.session.last_will.topic = myStatusTopic;
  cfg.session.last_will.msg = "offline";
  cfg.session.last_will.qos = 1;
  cfg.session.last_will.retain = 1;

  mqtt = esp_mqtt_client_init(&cfg);
  if (!mqtt) {
    Serial.println("Internet: couldn't set up the MQTT client");
    return;
  }
  esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, onMqttEvent, nullptr);
  esp_mqtt_client_start(mqtt);   // keeps reconnecting by itself whenever Wi-Fi is up
  xTaskCreatePinnedToCore(wifiTask, "wifi", 6144, nullptr, 1, nullptr, 0);
}
#endif

bool linkBegin() {
  inbox = xQueueCreate(16, sizeof(Inbound));
  nextSeq = esp_random();   // random start, so a restarted board's hearts aren't taken as repeats
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);     // keep the radio listening all the time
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
#if HAVE_INTERNET
  internetBegin();
#else
  Serial.println("No secrets.h: hearts go by direct radio only");
#endif
  return true;
}

// What the top line shows: nearby (radio), online (internet), or neither
LinkStatus linkStatus(unsigned long now) {
  if (everHeard && now - lastHeardMs < LINK_TIMEOUT_MS) return LINK_NEARBY;
  if (mqttConnected && partnerOnline) return LINK_ONLINE;
  return LINK_NONE;
}

void sendHeart(unsigned long now) {
  sendingSeq = nextSeq++;
  sendTries = 0;
  lastTryMs = now - RETRY_MS;   // send the first try straight away
  sendState = SEND_PENDING;
  sendStateMs = now;
}

// Call every loop(). Returns true when a new heart has just arrived.
bool linkUpdate(unsigned long now) {
  bool gotHeart = false;
  Inbound in;
  while (xQueueReceive(inbox, &in, 0)) {
    const LinkMsg &m = in.msg;
    if (in.via == VIA_RADIO) {
      lastHeardMs = now;
      everHeard = true;
    }
    if (m.kind == MSG_HEART) {
      // confirm every copy, the way it came, so the sender stops retrying
      if (in.via == VIA_RADIO) sendRadio(MSG_GOT_IT, m.seq);
      else sendInternet(MSG_GOT_IT, m.seq);
      if (m.seq != lastHeartSeq) {
        lastHeartSeq = m.seq;
        gotHeart = true;
        Serial.printf("Heart arrived by %s\n", in.via == VIA_RADIO ? "radio" : "internet");
      }
    } else if (m.kind == MSG_GOT_IT && sendState == SEND_PENDING && m.seq == sendingSeq) {
      sendState = SEND_DELIVERED;
      sendStateMs = now;
      Serial.printf("Delivered (confirmed by %s)\n", in.via == VIA_RADIO ? "radio" : "internet");
    }
  }

  if (sendState == SEND_PENDING && now - lastTryMs >= RETRY_MS) {
    if (sendTries >= MAX_TRIES) {
      sendState = SEND_FAILED;
      sendStateMs = now;
    } else {
      sendRadio(MSG_HEART, sendingSeq);
      if (sendTries % 4 == 0) sendInternet(MSG_HEART, sendingSeq);   // once a second is plenty
      sendTries++;
      lastTryMs = now;
    }
  }

  static unsigned long lastHello = 0;
  if (now - lastHello >= HELLO_EVERY_MS) {
    lastHello = now;
    sendRadio(MSG_HELLO, 0);
  }

  // The server keeps the last "online"/"offline" it was told. If a board's old
  // connection drops (say, leaving home for a phone hotspot), the server may
  // record "offline" for it after its new connection said "online". Saying
  // "online" again every 30 s puts that right.
  static unsigned long lastAnnounce = 0;
  if (mqtt && mqttConnected && now - lastAnnounce >= ANNOUNCE_EVERY_MS) {
    lastAnnounce = now;
    esp_mqtt_client_enqueue(mqtt, myStatusTopic, "online", 6, 1, 1, true);
  }
  return gotHeart;
}
// ==== LINK END ====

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
// needed). It plays in its own task, so the animation keeps running.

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

void chimeLoop(void *) {
  int16_t frame[2 * 128];   // left and right, 128 samples at a time
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   // sleep until a heart arrives
    digitalWrite(SPEAKER_AMP, HIGH);
    writeSilence(60);    // let the amplifier wake up
    for (int i = 0; i < chimeLength; i += 128) {
      int count = min(128, chimeLength - i);
      for (int j = 0; j < count; j++) frame[2 * j] = frame[2 * j + 1] = chimeSamples[i + j];
      i2s.write((uint8_t *)frame, count * 2 * sizeof(int16_t));
    }
    writeSilence(100);   // let the last sound play out before switching off
    digitalWrite(SPEAKER_AMP, LOW);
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
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    return false;
  }
  es8311_handle_t codec = es8311_create(0, AUDIO_ADDR);   // 0 = the I2C bus Wire uses
  if (!codec) return false;
  const es8311_clock_config_t clock = {
    .mclk_inverted = false,
    .sclk_inverted = false,
    .mclk_from_mclk_pin = true,
    .mclk_frequency = SAMPLE_RATE * 256,
    .sample_frequency = SAMPLE_RATE,
  };
  if (es8311_init(codec, &clock, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) != ESP_OK) return false;
  es8311_voice_volume_set(codec, CHIME_VOLUME, nullptr);
  // Its own task on core 0, so playing never holds up the screen (core 1)
  return xTaskCreatePinnedToCore(chimeLoop, "chime", 4096, nullptr, 2, &chimeTask, 0) == pdPASS;
}

void playChime() {
  if (chimeTask) xTaskNotifyGive(chimeTask);
}

// ---- Timing ----
const unsigned long FRAME_MS = 33;           // ~30 frames per second
const unsigned long TOUCH_EVERY_MS = 20;     // check the touch chip 50 times a second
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
unsigned long lastActivity = 0;
int sent = 0, received = 0;
uint8_t brightness = 0;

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

void setBrightness(uint8_t level) {
  if (level != brightness) panel->setBrightness(level);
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
  if (wasOff) return;
  sendHeart(now);
  sent++;
  everSent = true;
  lastSendMs = now;
  sendX = x;
  sendY = y;
  spawnSparks(x, y, now);
  Serial.printf("%s: sending a heart\n", how);
}

void setup() {
  Serial.begin(115200);
  pinMode(BOOT_BTN, INPUT_PULLUP);

  Wire.begin(I2C_SDA, I2C_SCL);
  releaseResets();
  int version = detectBoardVersion();
  touchAddr = version == 2 ? TOUCH_ADDR_V2 : TOUCH_ADDR_V1;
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

  if (chimeBegin()) Serial.println("Speaker ready");
  else Serial.println(CHIME_VOLUME > 0 ? "Speaker failed to start: no chime" : "Chime turned off");

  if (!linkBegin()) Serial.println("ESP-NOW failed to start");
  Serial.printf("Heart Link (AMOLED) ready on channel %d, link code %lu\n",
                LINK_CHANNEL, (unsigned long)LINK_CODE);
}

void loop() {
  unsigned long now = millis();

  if (linkUpdate(now)) {
    received++;
    beatStart = now;
    everBeat = true;
    wake(now);
    playChime();
    Serial.printf("Heart received (%d so far)\n", received);
  }

  // A tap (finger going down) sends a heart
  if (now - lastTouchCheck >= TOUCH_EVERY_MS) {
    lastTouchCheck = now;
    int x, y;
    bool down = readTouch(x, y);
    if (down && !fingerDown && now - lastTapMs >= MIN_TAP_GAP_MS) {
      lastTapMs = now;
      char how[32];
      snprintf(how, sizeof how, "Tap at %d,%d", x, y);
      sendFrom(x, y, now, how);
    }
    fingerDown = down;
  }

  // So does a press of the BOOT button (ignoring contact bounce)
  bool pressed = digitalRead(BOOT_BTN) == LOW;
  if (pressed != lastButton && now - buttonChangedMs > 40) {
    lastButton = pressed;
    buttonChangedMs = now;
    if (pressed) sendFrom(HEART_X, HEART_Y, now, "BOOT button");
  }

  if (now - lastActivity > OFF_AFTER_MS) setBrightness(0);
  else if (now - lastActivity > DIM_AFTER_MS) setBrightness(DIM);

  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;
  if (brightness == 0) return;   // screen off: nothing to draw

  View v;
  v.now = now;
  v.link = linkStatus(now);
  v.beating = everBeat && now - beatStart < BEAT_SHOW_MS;
  unsigned long sinceSend = now - lastSendMs;
  float sentPulse = everSent && sinceSend < TAP_BEAT_MS ? sendBeat(sinceSend) : 0;
  v.beat = max(v.beating ? heartbeat(now - beatStart) : 0.0f, sentPulse);
  v.flash = everSent && sinceSend < FLASH_MS ? 1 - sinceSend / (float)FLASH_MS : 0;
  v.ring = everSent && sinceSend < RING_MS ? sinceSend / (float)RING_MS : -1;
  v.ringX = sendX;
  v.ringY = sendY;
  v.breath = 0.5f - 0.5f * cosf(now / 4000.0f * 2 * PI);
  v.showText = ((now - beatStart) / BLINK_MS) % 2 == 0;
  v.sent = sent;
  v.received = received;
  v.footer = FOOT_HINT;
  if (sendState == SEND_PENDING) v.footer = FOOT_SENDING;
  else if (now - sendStateMs < RESULT_SHOW_MS && sendState == SEND_DELIVERED) v.footer = FOOT_DELIVERED;
  else if (now - sendStateMs < RESULT_SHOW_MS && sendState == SEND_FAILED) v.footer = FOOT_FAILED;
  // AMOLED pixels that show the same thing for hours can leave a faint ghost
  // ("burn-in"). Moving everything by a pixel or two every minute avoids that.
  unsigned long minute = now / 60000;
  v.ox = (int)(minute % 5) - 2;
  v.oy = (int)((minute / 5) % 5) - 2;

  drawView(v);
  gfx->flush();
}
