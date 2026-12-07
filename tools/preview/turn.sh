#!/usr/bin/env bash
# Render the "keep the heart upright" film to turn.gif: someone turns the
# device around, and the heart swings round to stay upright.
#
# Usage:  tools/preview/turn.sh heart_link_amoled/heart_link_amoled.ino
# Needs what preview.sh needs. The sketch's drawScene() plays the film for
# values 100 and up (50 frames a second); filmDeviceAngle() in the sketch says
# how the device turns, and the moves below must match it.
set -euo pipefail

if [ $# -ne 1 ]; then
  sed -n '2,8p' "$0"
  exit 1
fi
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build"

# Build the harness (preview.sh also draws one frame, ignored here)
"$HERE/preview.sh" "$1" 0 > /dev/null
(cd "$BUILD" && rm -f frame*.ppm && ./harness $(seq 100 2 348))

python3 - "$BUILD" "$(pwd)/turn.gif" <<'PY'
import math, sys
from PIL import Image, ImageDraw
build, out_path = sys.argv[1], sys.argv[2]
# Same as filmDeviceAngle() in the sketch: (start s, length s, turn to rad)
MOVES = [(0.4, 0.35, 1.5708), (1.6, 0.45, -1.5708), (2.8, 1.2, -0.5), (4.3, 0.25, 0.0)]
def device_angle(t):
    angle = 0
    for start, length, to in MOVES:
        if t <= start:
            break
        f = min((t - start) / length, 1)
        f = f * f * (3 - 2 * f)
        angle += (to - angle) * f
    return angle

frames, SIDE = [], 560
for i in range(125):
    screen = Image.open(f"{build}/frame{i}.ppm").convert("RGB")
    device = Image.new("RGBA", (screen.width + 36, screen.height + 36), (0, 0, 0, 0))
    ImageDraw.Draw(device).rounded_rectangle([0, 0, device.width - 1, device.height - 1], radius=34, fill=(40, 40, 48, 255))
    device.paste(screen, (18, 18))
    turned = device.rotate(math.degrees(device_angle(i * 2 / 50)), resample=Image.BICUBIC, expand=True)
    frame = Image.new("RGB", (SIDE, SIDE), (235, 232, 240))
    frame.paste(turned, ((SIDE - turned.width) // 2, (SIDE - turned.height) // 2), turned)
    frames.append(frame.resize((SIDE * 3 // 4, SIDE * 3 // 4), Image.LANCZOS).convert("P", palette=Image.ADAPTIVE, colors=128))
frames[0].save(out_path, save_all=True, append_images=frames[1:], duration=40, loop=0, optimize=True)
print(f"Wrote {out_path}")
PY
