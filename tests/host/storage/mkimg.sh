#!/bin/sh
# Build a raw SD card image for QEMU / the emulator with an MBR partition
# table and one FAT32 partition (type 0x0C) starting at 1 MiB, like a real
# Raspberry Pi card.  QEMU requires the image size to be a power of two
# (for <= 2 GiB, the emulated card is SDSC; bigger images become SDHC).
#
#   tests/host/storage/mkimg.sh OUT.img [SIZE_MiB=64] [CONTENT_DIR]
#
# CONTENT_DIR (optional) is copied recursively to the root of the partition.
# Without it a small fixture set used by the storage self test is created
# (hello.txt, dir/nested.txt, a Japanese UTF-8 file name, pattern.bin).
# Needs mtools (mformat/mcopy/mmd) and python3.  Access the result with
#   mdir  -i OUT.img@@1M ::/          mtype -i OUT.img@@1M ::/hello.txt
#   mcopy -i OUT.img@@1M host.file ::/dest
set -e
OUT=${1:?usage: mkimg.sh OUT.img [SIZE_MiB] [CONTENT_DIR]}
SIZE_MB=${2:-64}
CONTENT=${3:-}
export MTOOLS_SKIP_CHECK=1 MTOOLS_NO_VFAT=0
export LC_ALL=${LC_ALL:-en_US.UTF-8}

case $SIZE_MB in
    *[!0-9]*) echo "mkimg: size must be a number of MiB" >&2; exit 1;;
esac
if [ $((SIZE_MB & (SIZE_MB - 1))) -ne 0 ] || [ "$SIZE_MB" -lt 64 ]; then
    echo "mkimg: size must be a power of two >= 64 MiB (QEMU SD model / FAT32)" >&2
    exit 1
fi

PART_LBA=2048
rm -f "$OUT"
python3 - "$OUT" "$SIZE_MB" "$PART_LBA" <<'PY'
import struct, sys, zlib
out, size_mb, start = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
total = size_mb * 2048
with open(out, "wb") as f:
    f.truncate(total * 512)                    # sparse file
    mbr = bytearray(512)
    struct.pack_into("<I", mbr, 440, zlib.crc32(out.encode()) & 0xffffffff)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff",
                               start, total - start)
    mbr[510:512] = b"\x55\xaa"
    f.seek(0)
    f.write(mbr)
PY

SPEC="$OUT@@$((PART_LBA * 512))"
TOTAL=$((SIZE_MB * 2048 - PART_LBA))
# Cluster size like the SD Association formatter: as large as possible (max
# 32 KiB) while keeping >= 65600 clusters (FAT32 needs >= 65525).  Bigger
# clusters = longer multi-block transfers (FatFs splits I/O at clusters).
SPC=1
while [ $SPC -lt 64 ] && [ $((TOTAL / (SPC * 2))) -ge 65600 ]; do SPC=$((SPC * 2)); done
mformat -i "$SPEC" -F -T "$TOTAL" -h 64 -s 32 -H "$PART_LBA" -c "$SPC" -v CZTEST ::

if [ -n "$CONTENT" ]; then
    for e in "$CONTENT"/* "$CONTENT"/.[!.]*; do
        [ -e "$e" ] || continue
        mcopy -i "$SPEC" -s -Q -m -o "$e" ::/
    done
else
    TMP=$(mktemp -d "${TMPDIR:-/tmp}/czimg.XXXXXX")
    trap 'rm -rf "$TMP"' EXIT
    printf 'Hello from the SD card!\n' > "$TMP/hello.txt"
    mkdir -p "$TMP/dir/sub"
    printf 'nested file\n' > "$TMP/dir/nested.txt"
    printf 'deep\n' > "$TMP/dir/sub/deep.txt"
    printf 'こんにちは世界\n' > "$TMP/日本語のファイル名.txt"
    printf 'long name\n' > "$TMP/A rather long file name with spaces.text"
    # 1 MiB pattern: byte i = (i * 7 + i / 512) & 255
    python3 -c "import sys; sys.stdout.buffer.write(bytes(((i*7 + i//512) & 255) for i in range(1<<20)))" \
        > "$TMP/pattern.bin"
    mkdir -p "$TMP/system"
    printf '# test settings\nssh.enabled = 1\nbt.name="Cardputer Test"\n\n[display]\nbrightness=42\n' \
        > "$TMP/system/settings.ini"
    for e in "$TMP"/*; do
        mcopy -i "$SPEC" -s -Q -m -o "$e" ::/
    done
fi
echo "mkimg: $OUT (${SIZE_MB} MiB, FAT32 at LBA $PART_LBA, $((SPC / 2)).$((SPC % 2 * 5)) KiB clusters)"
