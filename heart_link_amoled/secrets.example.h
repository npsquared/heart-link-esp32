// Heart Link's internet settings. The easy way to make secrets.h is
// heart_link_server/setup-server.ps1, which fills in everything below for you.
// Or by hand: copy this file to "secrets.h" (same folder) and fill it in.
// secrets.h is ignored by git, so your passwords won't get committed.
//
// Without a secrets.h, Heart Link still works, but only by direct radio
// (when the two boards are near each other).

// Wi-Fi networks this board may join (2.4 GHz only). It picks the strongest one
// it can see, and moves to another by itself if that one goes away (say, from
// home Wi-Fi to a phone hotspot). List both homes' networks on both boards:
// then, when the boards are together, they're on the same Wi-Fi and can also
// talk by direct radio.
const WifiNetwork WIFI_NETWORKS[] = {
  {"home-wifi-name", "home-wifi-password"},
  {"other-home-wifi-name", "other-home-wifi-password"},
};

// Your Mosquitto server (see heart_link_server/README.md)
#define MQTT_HOST     "yourname.duckdns.org"   // or the server's local address, e.g. "192.168.1.20"
#define MQTT_PORT     8883
#define MQTT_USER     "heartlink"
#define MQTT_PASSWORD "the-password-from-setup"

// Your server's certificate authority (ca.crt). It's what lets the boards
// check they're really talking to your server.
const char MQTT_CA_CERT[] = R"(-----BEGIN CERTIFICATE-----
paste the contents of ca.crt here
-----END CERTIFICATE-----
)";
