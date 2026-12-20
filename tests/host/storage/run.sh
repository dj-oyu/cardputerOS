#!/bin/sh
# Host unit tests for the storage stack (VFS, RAM fs, FatFs glue, settings,
# f_mkfs).  The images written by the test are re-checked with mtools and,
# when available, fsck_msdos / fsck.fat (independent FAT implementations).
# The SD driver itself is tested in QEMU: tests/host/storage/qemu_test.sh
set -e
cd "$(dirname "$0")/../../.."
OUT=build/storage/host
mkdir -p $OUT
export MTOOLS_SKIP_CHECK=1 LC_ALL=${LC_ALL:-en_US.UTF-8}
CC=${CC:-cc}

# section() is neutralised: Mach-O cannot take the ELF section names used by
# CZ_INIT / CZ_SHELL_CMD (registration does not matter on the host).
# Built with ASan + UBSan when the compiler supports it (SANITIZE= to disable).
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
build() {
    $CC -std=gnu11 -O1 -g $1 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
        -Wno-missing-field-initializers -D'section(x)=used' \
        -Iinclude -Ifs -Ithird_party/fatfs/source \
        tests/host/storage/test_fs.c tests/host/storage/shim.c \
        fs/vfs.c fs/ramfs.c fs/fs_fat.c fs/settings.c \
        third_party/fatfs/source/ff.c third_party/fatfs/source/ffunicode.c \
        -o $OUT/test_fs
}
build "$SANITIZE" 2> $OUT/cc.log || { echo "(building without sanitizers)"; build ""; }
cat $OUT/cc.log >&2
export ASAN_OPTIONS=${ASAN_OPTIONS:-symbolize=0:detect_leaks=0}

tests/host/storage/mkimg.sh $OUT/sd.img 64 > /dev/null
$OUT/test_fs $OUT/sd.img $OUT/ram.img

fail=0
check() {  # check DESCRIPTION COMMAND...
    d=$1; shift
    if "$@" > /dev/null 2>&1; then echo "  ok   $d"; else echo "  FAIL $d"; fail=1; fi
}
SPEC="$OUT/sd.img@@1M"
echo "mtools verification:"
check "UTF-8 file name + content" sh -c "mtype -i '$SPEC' '::/hosttest/日本語テキスト.txt' | grep -q 'UTF-8 ✓ テスト'"
check "long name with spaces"     sh -c "mtype -i '$SPEC' '::/hosttest/A long name with spaces.text' | grep -q spaces"
check "rename"                    sh -c "mtype -i '$SPEC' ::/hosttest/renamed.txt | grep -q renamed && ! mdir -i '$SPEC' ::/hosttest/before.txt"
check "sync_all + close"          sh -c "mtype -i '$SPEC' ::/hosttest/synced.txt | grep -q synced"
check "delete"                    sh -c "! mdir -i '$SPEC' ::/hosttest/deleted.txt"
check "200000-byte file in nested dirs" sh -c "mcopy -n -i '$SPEC' ::/hosttest/sub/deep/file.bin $OUT/file.bin && \
    python3 -c \"import sys; d=open('$OUT/file.bin','rb').read(); sys.exit(d != bytes(((i*7+i//512)&255) for i in range(200000)))\""
check "settings.ini written"      sh -c "mtype -i '$SPEC' ::/system/settings.ini | grep -q '^host.count=7' && \
    mtype -i '$SPEC' ::/system/settings.ini | grep -q '^display.brightness=43' && \
    mtype -i '$SPEC' ::/system/settings.ini | grep -q '^wifi.net.My Home.psk=pass word'"
check "no leftover .new file"     sh -c "! mdir -i '$SPEC' ::/system/settings.ini.new"
check "mkfs'd RAM disk readable"  sh -c "mtype -i $OUT/ram.img ::/hello.txt | grep -q ramdisk && \
    mtype -i $OUT/ram.img '::/日本/語.txt' | grep -q jp"
check "RAM disk label"            sh -c "mlabel -s -i $OUT/ram.img :: | grep -q HOSTRAM"

FSCK=""
command -v fsck_msdos > /dev/null 2>&1 && FSCK="fsck_msdos -n"
command -v fsck.fat > /dev/null 2>&1 && FSCK="fsck.fat -n"
if [ -n "$FSCK" ]; then
    dd if=$OUT/sd.img of=$OUT/part.img bs=1m skip=1 2>/dev/null || dd if=$OUT/sd.img of=$OUT/part.img bs=1M skip=1 2>/dev/null
    check "fsck of the SD partition ($FSCK)" $FSCK $OUT/part.img
    # FatFs f_setlabel() writes the volume label in the root directory only, which
    # dosfstools >= 4.2 flags as a boot-sector label mismatch (exit 1). Accept that
    # specific notice while still failing on any other fsck error.
    fsck_out=$($FSCK $OUT/ram.img 2>&1) && fsck_rc=0 || fsck_rc=$?
    if [ $fsck_rc -eq 0 ]; then
        echo "  ok   fsck of the mkfs'd RAM disk"
    elif [ "$FSCK" = "fsck.fat -n" ] && ! printf '%s\n' "$fsck_out" | grep -vqE '^(fsck\.fat |There is no label in boot sector, but there is volume label|  Auto-copying volume label|Leaving filesystem unchanged\.|$|.*: [0-9]+ files, [0-9]+/[0-9]+ clusters)'; then
        echo "  ok   fsck of the mkfs'd RAM disk (root-dir label only)"
    else
        echo "  FAIL fsck of the mkfs'd RAM disk"
        printf '%s\n' "$fsck_out" | sed 's/^/       /'
        fail=1
    fi
    rm -f $OUT/part.img
else
    echo "  skip fsck (no fsck_msdos / fsck.fat)"
fi
if [ $fail = 0 ]; then echo "STORAGE HOST TESTS: PASS"; else echo "STORAGE HOST TESTS: FAIL"; fi
exit $fail
