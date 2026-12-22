#!/bin/sh
# Host unit tests for gui/term (terminal emulator core + key mapping).
# Usage: tests/host/term/run.sh      (from anywhere; uses the host cc)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/term/host
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" -DDATA_DIR="\"$HERE/data\"" \
    "$ROOT/gui/term/vt.c" "$ROOT/gui/term/keys.c" "$ROOT/gui/term/select.c" "$ROOT/gui/term/clipboard.c" \
    "$ROOT/lib/libc/utf8.c" "$HERE/test_vt.c" "$HERE/test_transcripts.c" "$HERE/test_select.c" -o "$OUT/test_term"
"$OUT/test_term"

# Renderer smoke test: draw every transcript + a glyph demo with the real
# 6x8 font through a software gfx (ASan, no out-of-bounds pixels allowed).
# PNGs for visual review: build/term/host/*.png
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer -I"$ROOT/include" \
    "$ROOT/gui/term/term.c" "$ROOT/gui/term/glyphs.c" "$ROOT/gui/term/vt.c" "$ROOT/gui/term/keys.c" \
    "$ROOT/gui/term/copy.c" "$ROOT/gui/term/select.c" "$ROOT/gui/term/clipboard.c" "$ROOT/lib/libc/utf8.c" \
    "$ROOT/gui/gfx/fonts/font_6x8.c" "$ROOT/gui/gfx/fonts/font_misaki8.c" "$HERE/render_host.c" -o "$OUT/render_host"
"$OUT/render_host" --copy "$OUT/copy.rgb565"      # copy mode, mouse, paste with real key events
python3 "$HERE/png.py" "$OUT/copy.rgb565" "$OUT/copy.png" 2
for f in - "$HERE"/data/*.raw; do
    n=$(basename "$f" .raw); [ "$f" = - ] && n=demo
    "$OUT/render_host" "$OUT/$n.rgb565" 0 "$f" > /dev/null || { echo "render $n FAILED"; exit 1; }
    python3 "$HERE/png.py" "$OUT/$n.rgb565" "$OUT/$n.png" 2
done
echo "render: demo + $(ls "$HERE"/data/*.raw | wc -l | tr -d ' ') transcripts drawn, no out-of-bounds pixels"
