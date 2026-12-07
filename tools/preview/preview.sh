#!/usr/bin/env bash
# Render a sketch's drawing code to a PNG on your computer, without the board.
#
# Usage:  tools/preview/preview.sh <sketch.ino> <value> [<value> ...]
# Example: tools/preview/preview.sh heart_link_amoled/heart_link_amoled.ino 0 1 2
#
# Each <value> is passed to the sketch's drawScene(value, showText) as one
# frame; the frames are laid out side by side in preview.png.
# Needs: g++, curl, python3 with Pillow (pip install pillow).
set -euo pipefail

if [ $# -lt 2 ]; then
  sed -n '2,10p' "$0"
  exit 1
fi

SKETCH="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
shift
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build"
mkdir -p "$BUILD"

# The Arduino_GFX library's built-in font, so text renders exactly as on the board
if [ ! -f "$BUILD/glcdfont.h" ]; then
  curl -sSfL -o "$BUILD/glcdfont.h" \
    https://raw.githubusercontent.com/moononournation/Arduino_GFX/master/src/font/glcdfont.h
fi

# Pull out just the drawing code from the sketch
sed -n '/==== SCENE START/,/==== SCENE END/p' "$SKETCH" > "$BUILD/scene.inc"
if [ ! -s "$BUILD/scene.inc" ]; then
  echo "No '==== SCENE START' / '==== SCENE END' section found in $SKETCH" >&2
  exit 1
fi

# Use the sketch's screen size (its "#define SCREEN_W ..." and "SCREEN_H" lines)
SIZE_FLAGS=()
for NAME in SCREEN_W SCREEN_H; do
  VALUE="$(sed -n "s/^#define[[:space:]]*$NAME[[:space:]]*\([0-9][0-9]*\).*/\1/p" "$SKETCH" | head -n 1)"
  if [ -n "$VALUE" ]; then SIZE_FLAGS+=("-D$NAME=$VALUE"); fi
done

# A sketch that draws QR codes (Heart Link's setup screen) brings qrcodegen.c along
SKETCH_DIR="$(dirname "$SKETCH")"
EXTRA=()
if [ -f "$SKETCH_DIR/qrcodegen.c" ]; then
  gcc -O1 -c "$SKETCH_DIR/qrcodegen.c" -o "$BUILD/qrcodegen.o"
  EXTRA=("$BUILD/qrcodegen.o")
fi

g++ -O1 -std=c++17 ${SIZE_FLAGS[@]+"${SIZE_FLAGS[@]}"} -I "$BUILD" -I "$SKETCH_DIR" -o "$BUILD/harness" "$HERE/harness.cpp" ${EXTRA[@]+"${EXTRA[@]}"}
(cd "$BUILD" && rm -f frame*.ppm && ./harness "$@")

python3 - "$BUILD" "$(pwd)/preview.png" <<'EOF'
import glob, sys
from PIL import Image
build, out_path = sys.argv[1], sys.argv[2]
frames = [Image.open(f) for f in sorted(glob.glob(f"{build}/frame*.ppm"))]
w, h, gap = frames[0].width, frames[0].height, 12
sheet = Image.new("RGB", (len(frames) * (w + gap) + gap, h + 2 * gap), (128, 128, 128))
for i, f in enumerate(frames):
    sheet.paste(f, (gap + i * (w + gap), gap))
sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST).save(out_path)
print(f"Wrote {out_path}")
EOF
