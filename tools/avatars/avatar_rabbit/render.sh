#!/bin/bash
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../.." && pwd)
S="$root/third_party/shapo-gfx"
mkdir -p "$root/build/avatar_rabbit"
cd "$root/build/avatar_rabbit"
cp "$src"/*.json .
common=(-std=c++17 -O2 -include "$S/cz-shapo-config.h" -I"$S/include" "$S"/src/gfx2d/{graphics2d,vg,images,shapes,lvfont,text_effect}.cpp)
for tool in dual ink; do
 extra=()
 if [[ $tool == dual ]]; then extra=(-I"$root/include" "$root/gui/shapo/rig_bridge.cpp");fi
 if [[ "$root/gui/shapo/rig_bridge.cpp" -nt $tool || ! -x $tool || $src/$tool.cpp -nt $tool || $src/render.sh -nt $tool ]]; then
  g++ "${common[@]}" "${extra[@]}" "$S/src/gfx2d/rig.cpp" "$src/$tool.cpp" -o "$tool"
 fi
done
python3 -B "$src/make_parts.py"
if [[ ${1:-} == dance ]]; then
 shift
 python3 -B "$src/reel.py" "$@"
 exit
fi
clip=A12
extra=()
if [[ ${1:-} == A09 ]]; then
 clip=A09
 extra=(A09)
 if [[ ${2:-} == angle ]]; then extra+=(angle);clip=A09-angle;fi
 if [[ ${2:-} == lead ]]; then extra+=(lead);clip=A09-lead;fi
 mode=C
else
 mode=${1:-B}
fi
case $mode in A|B|C) ;; *) exit 2 ;; esac
if [[ " $* " == *" --contacts "* ]];then extra+=(--contacts);fi
if [[ $clip == A12 ]]; then
 for ((arg=1;arg<=$#;arg++)); do
  if [[ ${!arg} == --wrist ]]; then
   next=$((arg+1))
   extra+=(--wrist "${!next:?missing wrist angle in degrees}")
  fi
 done
fi
if [[ " $* " == *" --head-parts "* ]]; then
 extra+=(--head-parts)
else
 python3 -B "$src/dual.py" orbit "${extra[@]}" input | ./dual orbit > orbit.dat
fi
python3 -B "$src/dual.py" orbit "${extra[@]}" --gaze "$mode"
for f in gaze"$mode"-??.vg; do ./ink < "$f";done > "$clip-$mode.ppm"
