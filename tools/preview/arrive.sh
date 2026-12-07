#!/usr/bin/env bash
# Render the "heart arrives" film to arrive.gif: a heart from Sam arrives,
# the heart flips over to Sam's heartface (Santa hat), beats, and flips back
# to this device's own (Cutie).
#
# Usage:  tools/preview/arrive.sh heart_link_amoled/heart_link_amoled.ino
# Needs what preview.sh needs. The sketch's drawScene() plays the film for
# values 1000 and up (50 frames a second).
set -euo pipefail

if [ $# -ne 1 ]; then
  sed -n '2,9p' "$0"
  exit 1
fi
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build"

"$HERE/preview.sh" "$1" 0 > /dev/null
(cd "$BUILD" && rm -f frame*.ppm && ./harness $(seq 1001 2 1300))

python3 - "$BUILD" "$(pwd)/arrive.gif" <<'PY'
import glob, sys
from PIL import Image
build, out_path = sys.argv[1], sys.argv[2]
files = sorted(glob.glob(f"{build}/frame*.ppm"), key=lambda f: int(f.split("frame")[1].split(".")[0]))
frames = [Image.open(f).convert("RGB").resize((276, 336), Image.LANCZOS).convert("P", palette=Image.ADAPTIVE, colors=128) for f in files]
frames[0].save(out_path, save_all=True, append_images=frames[1:], duration=40, loop=0, optimize=True)
print(f"Wrote {out_path}")
PY
