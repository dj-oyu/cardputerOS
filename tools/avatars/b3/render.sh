#!/bin/bash
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../.." && pwd)
S="$root/third_party/shapo-gfx"
mkdir -p "$root/build/b3"
cd "$root/build/b3"
cp "$src"/*.json .
common=(-std=c++17 -O2 -include "$S/cz-shapo-config.h" -I"$S/include" "$S"/src/gfx2d/{graphics2d,vg,images,shapes,lvfont,text_effect}.cpp)
for tool in dual ink; do
 if [[ ! -x $tool || $src/$tool.cpp -nt $tool || $src/render.sh -nt $tool ]]; then
  g++ "${common[@]}" "$S/src/gfx2d/rig.cpp" "$src/$tool.cpp" -o "$tool"
 fi
done
python3 -B "$src/make_parts.py"
mode=${1:-B}
case $mode in A|B|C) ;; *) exit 2 ;; esac
python3 -B "$src/dual.py" orbit input | ./dual orbit > orbit.dat
python3 -B "$src/dual.py" orbit --gaze "$mode"
for f in gaze"$mode"-??.vg; do ./ink < "$f";done > "A12-$mode.ppm"
