#!/usr/bin/env bash
# Render every heartface into one picture, faces.png, to see the collection.
#
# Usage:  tools/preview/faces.sh heart_link_amoled/heart_link_amoled.ino
# Needs what preview.sh needs. The sketch's drawScene() draws heartface n for
# the value 200 + n; FACES in the sketch lists their names.
set -euo pipefail

if [ $# -ne 1 ]; then
  sed -n '2,7p' "$0"
  exit 1
fi
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build"
SKETCH="$1"

# The faces' names, in order, from the FACES list in the sketch
NAMES="$(sed -n '/^const HeartFace FACES\[\] = {/,/^};/p' "$SKETCH" | sed -n 's/^ *{"\([^"]*\)".*/\1/p')"
COUNT="$(printf '%s\n' "$NAMES" | wc -l)"

"$HERE/preview.sh" "$SKETCH" 0 > /dev/null
(cd "$BUILD" && rm -f frame*.ppm && ./harness $(seq 200 $((200 + COUNT - 1))))

python3 - "$BUILD" "$(pwd)/faces.png" "$NAMES" <<'PY'
import glob, sys
from PIL import Image, ImageDraw, ImageFont
build, out_path, names = sys.argv[1], sys.argv[2], sys.argv[3].split("\n")
COLS, CELL, LABEL = 6, 300, 40
rows = (len(names) + COLS - 1) // COLS
sheet = Image.new("RGB", (COLS * CELL, rows * (CELL + LABEL)), (0, 0, 0))
draw = ImageDraw.Draw(sheet)
try:
    font = ImageFont.truetype("DejaVuSans.ttf", 22)
except OSError:
    font = ImageFont.load_default()
for i, name in enumerate(names):
    frame = Image.open(f"{build}/frame{i}.ppm").convert("RGB")
    heart = frame.crop((34, 78, 334, 378))   # the heart and what's around it
    x, y = (i % COLS) * CELL, (i // COLS) * (CELL + LABEL)
    sheet.paste(heart, (x, y))
    w = draw.textlength(f"{i}  {name}", font=font)
    draw.text((x + (CELL - w) / 2, y + CELL + 4), f"{i}  {name}", fill=(220, 220, 230), font=font)
sheet.save(out_path)
print(f"Wrote {out_path}")
PY
