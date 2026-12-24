#!/bin/sh
# Draws the programs of this directory with Mesa and stores the pictures, made
# 4 x 4 smaller, in expected.bin.  Only needed when a program is added or
# changed: Linux with the headers of EGL and OpenGL.
set -e
cd "$(dirname "$0")/../../../../.."
OUT=build/tgl-mesa
HERE=tests/host/tgl/gl
mkdir -p $OUT/GL
cp $HERE/mesa/GL/*.h $OUT/GL/
python3 $HERE/mesa/names.py $OUT/GL
F="-std=gnu11 -O1 -w -D_GNU_SOURCE -fno-pie -Dstrlcpy=shim_strlcpy -include tests/host/tgl/shim.h -Iinclude -I$OUT/GL"
OBJ=
for x in $HERE/mesa/ref.c lib/tgl/glut.c lib/tgl/clib.c gui/gfx/fonts/font_5x7.c gui/gfx/fonts/font_6x8.c gui/gfx/fonts/font_8x16.c; do
    cc $F -c $x -o $OUT/$(basename $x .c).o
    OBJ="$OBJ $OUT/$(basename $x .c).o"
done
PIDS=
for f in $HERE/*.c; do
    n=$(basename $f .c)
    (cc -w -O1 -fno-pie -no-pie -I$OUT $f $OBJ -lEGL -lGL -lm -o $OUT/$n && EGL_PLATFORM=surfaceless $OUT/$n $OUT/$n.ppm 12) & PIDS="$PIDS $!"
done
for p in $PIDS; do wait $p; done
python3 $HERE/compare.py --store $OUT $HERE/*.c
