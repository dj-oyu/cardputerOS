#!/usr/bin/env bash
# Build a fail-safe CardputerOS + Raspberry Pi OS (slim Linux) dual-boot SD image.
#
# Layout (verified against formal/ab_boot.qnt):
#   Partition 1 (FAT32, preserved offset/size or 512 MiB):
#     /                   CardputerOS default boot (bootcode.bin, start_x.elf,
#                         fixup_x.dat, config.txt, os.txt, kernel8.img)
#     /linux/             Complete original Linux boot partition contents
#     /linux.txt          Template copied to /tryboot.txt by `boot linux`
#                         (prepends `os_prefix=linux/` to the Linux config.txt)
#   Partition 2 (ext4):
#     Byte-for-byte copy of the existing Linux rootfs partition, with the MBR
#     disk signature (PARTUUID) preserved so /etc/fstab and cmdline.txt work
#     without modifying any user data.
#
# Usage:
#   sudo tools/mkmultiboot.sh \
#       --linux-img <existing-linux.img> \
#       --cz-files  <release folder of examples/zclaw/image.py or tools/mkimage.py> \
#       --out       <multiboot.img>
set -euo pipefail

LINUX_IMG=""
CZ_KERNEL=""
CZ_FILES=""
FW_DIR=""
OUT_IMG=""
CONFIG_SRC=""

usage() {
    cat <<'EOF'
Usage: mkmultiboot.sh --linux-img PATH (--cz-files DIR | --cz-kernel PATH) --out PATH [--fw-dir DIR] [--config PATH]

Options:
  --linux-img PATH   Existing 2-partition Raspberry Pi OS / slim Linux raw image
  --cz-files DIR     Release folder with all files of the card: kernel, settings, apps,
                     compiler, avatars (examples/zclaw/image.py --release)
  --cz-kernel PATH   Built CardputerOS kernel8.img alone: no apps, no avatars. With
                     --cz-files: used in place of the folder's kernel
  --fw-dir DIR       Directory containing bootcode.bin, start_x.elf, fixup_x.dat
                     (default: the --cz-files folder, else tools/cache/firmware)
  --config PATH      CardputerOS config.txt template (optional; default generated)
  --out PATH         Destination raw image path (must not already exist)
EOF
    exit 2
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --linux-img) LINUX_IMG="$2"; shift 2 ;;
        --cz-kernel) CZ_KERNEL="$2"; shift 2 ;;
        --cz-files)  CZ_FILES="$2";  shift 2 ;;
        --fw-dir)    FW_DIR="$2";    shift 2 ;;
        --config)    CONFIG_SRC="$2"; shift 2 ;;
        --out)       OUT_IMG="$2";   shift 2 ;;
        -h|--help)   usage ;;
        *)           echo "Unknown option: $1" >&2; usage ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
if [[ -z "${FW_DIR}" ]]; then
    FW_DIR="${CZ_FILES:-${REPO_ROOT}/tools/cache/firmware}"
fi

[[ -n "${LINUX_IMG}" && -f "${LINUX_IMG}" ]] || { echo "Error: --linux-img not found: ${LINUX_IMG}" >&2; exit 1; }
if [[ -n "${CZ_FILES}" ]]; then
    for req in kernel8.img config.txt os.txt; do
        [[ -f "${CZ_FILES}/${req}" ]] || { echo "Error: --cz-files has no ${req}: ${CZ_FILES}" >&2; exit 1; }
    done
    [[ ! -e "${CZ_FILES}/linux" && ! -e "${CZ_FILES}/linux.txt" ]] || { echo "Error: --cz-files already holds Linux files" >&2; exit 1; }
    [[ -f "${CZ_FILES}/zclaw/home.bin" && -d "${CZ_FILES}/layers" ]] || echo "Warning: no avatar files in --cz-files (made without examples/zclaw/image.py)" >&2
    [[ -n "${CZ_KERNEL}" ]] || CZ_KERNEL="${CZ_FILES}/kernel8.img"
fi
[[ -n "${CZ_KERNEL}" && -f "${CZ_KERNEL}" ]] || { echo "Error: --cz-kernel not found: ${CZ_KERNEL}" >&2; exit 1; }
[[ -n "${OUT_IMG}" ]] || { echo "Error: --out is required" >&2; exit 1; }
[[ ! -e "${OUT_IMG}" ]] || { echo "Error: --out already exists (refusing to overwrite): ${OUT_IMG}" >&2; exit 1; }
[[ "${EUID}" -eq 0 ]] || { echo "Error: must run as root (for loop mount / fsck)" >&2; exit 1; }

for req in bootcode.bin start_x.elf fixup_x.dat; do
    [[ -f "${FW_DIR}/${req}" ]] || { echo "Error: missing firmware file ${FW_DIR}/${req}" >&2; exit 1; }
done
for cmd in sfdisk losetup mount umount rsync fsck.vfat e2fsck; do
    command -v "${cmd}" >/dev/null 2>&1 || { echo "Error: missing tool: ${cmd}" >&2; exit 1; }
done

echo "==> Inspecting Linux source image: ${LINUX_IMG}"
sfdisk -d "${LINUX_IMG}" | head -n 12

echo "==> Copying source image (preserving MBR Disk ID / PARTUUID and ext4 Partition 2 byte-for-byte)"
cp --sparse=auto "${LINUX_IMG}" "${OUT_IMG}"

LOOP_DEV=""
MNT_BOOT="$(mktemp -d)"
STAGE_LINUX="$(mktemp -d)"

cleanup() {
    set +e
    mountpoint -q "${MNT_BOOT}" && umount "${MNT_BOOT}"
    [[ -n "${LOOP_DEV}" ]] && losetup -d "${LOOP_DEV}"
    rm -rf "${MNT_BOOT}" "${STAGE_LINUX}"
}
trap cleanup EXIT

LOOP_DEV="$(losetup --find --show --partscan "${OUT_IMG}")"
P1="${LOOP_DEV}p1"
P2="${LOOP_DEV}p2"
[[ -b "${P1}" && -b "${P2}" ]] || { echo "Error: expected 2 partitions on ${LOOP_DEV}" >&2; exit 1; }

echo "==> Checking ext4 Partition 2 (read-only)"
e2fsck -fn "${P2}"

echo "==> Mounting FAT32 Partition 1 (${P1})"
mount "${P1}" "${MNT_BOOT}"

echo "==> Archiving existing Linux boot files to temporary staging area"
rsync -a "${MNT_BOOT}/" "${STAGE_LINUX}/"

echo "==> Clearing FAT32 root and populating /linux/ with original Linux bootfs"
find "${MNT_BOOT}" -mindepth 1 -maxdepth 1 -exec rm -rf {} +
mkdir -p "${MNT_BOOT}/linux"
rsync -a "${STAGE_LINUX}/" "${MNT_BOOT}/linux/"

echo "==> Generating /linux.txt (os_prefix=linux/ + original Linux config.txt)"
{
    echo "# CardputerOS -> Linux one-shot tryboot config (generated by tools/mkmultiboot.sh)"
    echo "os_prefix=linux/"
    if [[ -f "${STAGE_LINUX}/config.txt" ]]; then
        # Strip any pre-existing os_prefix= lines to avoid conflicts
        grep -v '^[[:space:]]*os_prefix=' "${STAGE_LINUX}/config.txt" || true
    fi
} > "${MNT_BOOT}/linux.txt"

echo "==> Installing CardputerOS firmware (start_x.elf + fixup_x.dat) and kernel8.img"
cp "${FW_DIR}/bootcode.bin" "${FW_DIR}/start_x.elf" "${FW_DIR}/fixup_x.dat" "${MNT_BOOT}/"
if [[ -n "${CZ_FILES}" ]]; then
    echo "==> Installing the other CardputerOS files from ${CZ_FILES}"
    # The GPU firmware is the one of --fw-dir, copied above.
    rsync -r --exclude='/start*.elf' --exclude='/fixup*.dat' --exclude=/bootcode.bin --exclude=/kernel8.img "${CZ_FILES}/" "${MNT_BOOT}/"
fi
cp "${CZ_KERNEL}" "${MNT_BOOT}/kernel8.img"

if [[ -n "${CZ_FILES}" && -z "${CONFIG_SRC}" ]]; then
    :   # config.txt came with the folder
elif [[ -n "${CONFIG_SRC}" && -f "${CONFIG_SRC}" ]]; then
    cp "${CONFIG_SRC}" "${MNT_BOOT}/config.txt"
else
    cat > "${MNT_BOOT}/config.txt" <<'EOF'
# CardputerOS default boot (multiboot SD)
arm_64bit=1
kernel_address=0x80000
gpu_mem=64
start_x=1
disable_overscan=1
enable_uart=1
include os.txt
EOF
fi

# Standard 64-byte CardputerOS os.txt pointing to slot A
printf "kernel=kernel8.img\n                                             " | head -c 64 > "${MNT_BOOT}/os.txt"

sync
umount "${MNT_BOOT}"

echo "==> Verifying FAT32 Partition 1 and ext4 Partition 2"
fsck.vfat -n "${P1}"
e2fsck -fn "${P2}"

echo "==> Multiboot image ready: ${OUT_IMG}"
echo "    Default power-on: CardputerOS (slot A)"
echo "    Switch to Linux:  run 'boot linux' in CardputerOS shell"
echo "    Return to CZ:     run 'sudo reboot' in Linux (or power cycle)"
