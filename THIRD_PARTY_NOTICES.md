# Third-party code and fonts

Heart Link's own code is under the [MIT License](LICENSE). These parts come from other projects and keep their own
licences. Their original copyright notices are kept in the files themselves.

| What | Where | From | Licence |
|---|---|---|---|
| QR code generator | `heart_link_amoled/qrcodegen.c`, `qrcodegen.h` | [Project Nayuki](https://www.nayuki.io/page/qr-code-generator-library) | MIT (notice in the files) |
| ES8311 audio codec driver | `heart_link_amoled/es8311.c`, `es8311.h`, `es8311_reg.h` | [Espressif Systems](https://github.com/espressif/esp-adf) | [Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0) (SPDX headers in the files) |
| MQTT.js | `heart_link_server/admin/vendor/mqtt-5.10.4.min.js` | [MQTT.js contributors](https://github.com/mqttjs/MQTT.js) | MIT ([`mqtt-LICENSE.md`](heart_link_server/admin/vendor/mqtt-LICENSE.md)) |
| Inter typeface (letters in the screen font) | glyph bitmaps in `heart_link_amoled/smooth_fonts.h` | [The Inter Project Authors](https://github.com/rsms/inter) | SIL Open Font License 1.1 ([`tools/fonts/OFL.txt`](tools/fonts/OFL.txt)) |
| DejaVu Sans (the ♥ glyph in the screen font) | glyph bitmap in `heart_link_amoled/smooth_fonts.h` | [DejaVu fonts](https://dejavu-fonts.github.io/) | [Bitstream Vera / DejaVu licence](https://dejavu-fonts.github.io/License.html) (permissive) |

Not stored in this repository, but used by it:

- `tools/preview/preview.sh` downloads `glcdfont.h` from [Arduino_GFX](https://github.com/moononournation/Arduino_GFX)
  into `tools/preview/build/` (ignored by git) when you run it.
- The sketch is built against the ESP32 Arduino core, GFX Library for Arduino and ArduinoJson, installed through the
  Arduino IDE under their own licences.
