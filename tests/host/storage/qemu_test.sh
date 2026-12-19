#!/bin/sh
# Storage integration test in QEMU (raspi3ap):
#   1. build the kernel with -D CZ_SELFTEST_FS into build/storage
#   2. 64 MiB SDSC image: boot twice -> self test must PASS both times and the
#      settings counter must persist (boots=1, then boots=2); verify the files
#      the guest wrote with mtools (an independent FAT implementation)
#   3. 4 GiB SDHC image (32 KiB clusters): boot once -> PASS, throughput log
#   4. no SD card: boot must complete (RAM-only settings, /tmp works)
# Usage: tests/host/storage/qemu_test.sh
#        (env SKIP=mod1,mod2 leaves broken modules of others out of the link)
set -e
cd "$(dirname "$0")/../../.."
B=build/storage
export MTOOLS_SKIP_CHECK=1 LC_ALL=${LC_ALL:-en_US.UTF-8}
SKIPARG=""
[ -n "$SKIP" ] && SKIPARG="--skip $SKIP"

touch fs/selftest_fs.c      # -D changes do not trigger a rebuild by themselves
python3 tools/build.py -B $B -j4 $SKIPARG -D CZ_SELFTEST_FS | grep -E "^OK|FAILED|LINK" || true
touch fs/selftest_fs.c      # the next normal build drops the self test again

run() {  # run IMG LOG
    img=$1; log=$2
    if [ -n "$img" ]; then
        python3 tools/emu/czrun.py -k $B/kernel8.img --sd "$img" --expect "FS SELFTEST (PASS|FAIL)" \
            --timeout 240 > "$log" 2>&1 || true
    else
        python3 tools/emu/czrun.py -k $B/kernel8.img --expect "FS SELFTEST (PASS|FAIL)" \
            --timeout 120 > "$log" 2>&1 || true
    fi
    grep -aE "fstest: (throughput|settings|FS SELFTEST|switched)|FAIL|PANIC|EXCEPTION" "$log" | sed 's/^/    /'
    grep -aq "FS SELFTEST PASS" "$log"
}

fail=0
echo "== 64 MiB SDSC image, boot 1"
tests/host/storage/mkimg.sh $B/sd64.img 64 > /dev/null
run $B/sd64.img $B/boot1.log || fail=1
grep -aq "settings boots=1$" $B/boot1.log || { echo "boot 1: wrong boots counter"; fail=1; }
echo "== 64 MiB SDSC image, boot 2 (persistence)"
run $B/sd64.img $B/boot2.log || fail=1
grep -aq "settings boots=2$" $B/boot2.log || { echo "boot 2: settings did not persist"; fail=1; }
echo "== mtools view of the image"
mtype -i $B/sd64.img@@1M ::/system/settings.ini | sed 's/^/    /'
mtype -i $B/sd64.img@@1M ::/system/settings.ini | grep -q "^selftest.boots=2$" || { echo "settings.ini: no boots=2"; fail=1; }
mtype -i $B/sd64.img@@1M ::/selftest/result.txt | grep -q "^PASS .* boots=2$" || { echo "result.txt mismatch"; fail=1; }
if mdir -i $B/sd64.img@@1M ::/ | grep -q "fstest"; then echo "leftover test files"; fail=1; fi
FSCK=""
command -v fsck_msdos > /dev/null 2>&1 && FSCK="fsck_msdos -n"
command -v fsck.fat > /dev/null 2>&1 && FSCK="fsck.fat -n"
if [ -n "$FSCK" ]; then
    dd if=$B/sd64.img of=$B/part.img bs=1048576 skip=1 2>/dev/null
    if $FSCK $B/part.img > $B/fsck.log 2>&1; then echo "    fsck: clean"; else echo "fsck reports errors (see $B/fsck.log)"; fail=1; fi
    rm -f $B/part.img
fi
echo "== 4 GiB SDHC image"
tests/host/storage/mkimg.sh $B/sd4g.img 4096 > /dev/null
run $B/sd4g.img $B/boot4g.log || fail=1
rm -f $B/sd4g.img
echo "== no SD card"
run "" $B/nosd.log || fail=1
grep -aq "no SD card" $B/nosd.log || { echo "no-card path not taken"; fail=1; }

if [ $fail = 0 ]; then echo "STORAGE QEMU TEST: PASS"; else echo "STORAGE QEMU TEST: FAIL (logs in $B/*.log)"; fi
exit $fail
