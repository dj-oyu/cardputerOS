#!/usr/bin/env python3
"""Download the third-party firmware blobs CardputerOS needs (stdlib only).

Everything goes to tools/cache/firmware/ (gitignored).  The blobs are NEVER
committed to the repository: their licences allow redistribution in binary
form but not under our licence.  Every file is pinned to an upstream commit
and checked against a known size + SHA-256.

  boot/      Raspberry Pi GPU boot firmware (raspberrypi/firmware)
             bootcode.bin, start_x.elf + fixup_x.dat (what config.txt selects: start_x=1,
             gpu_mem=64), start_cd.elf + fixup_cd.dat (cut-down, for gpu_mem=16),
             start.elf + fixup.dat (full, fallback), LICENCE.broadcom
  brcm/      CYW43436 / CYW43436s / CYW43430 / CYW43439 WiFi NVRAM + firmware + CLM blobs
             (RPi-Distro/firmware-nonfree; the CYW43439 firmware + CLM from Infineon's
             WiFi Host Driver, see the manifest) and Bluetooth patch RAM files
             BCM43430A1/BCM43430B0/BCM4343A2 .hcd (RPi-Distro/bluez-firmware), BCM4343A2-0071.hcd (Murata)
  bosch/     BMI270 IMU configuration ("feature engine" image, 8 KiB): extracted from
             the bmi270_config_file[] array of Bosch's BMI270_SensorAPI bmi270.c
             (BSD-3-Clause).  The C source is read as data by our own parser, never
             compiled or run; it stays in src/ and is not copied to the card.
  fonts/     DejaVu Sans, Sans Bold and Sans Mono TrueType fonts + their licence, for
             the vector text of HiDPI windows (gui/font, FreeType).  Unlike the blobs
             above they are free fonts (Bitstream Vera licence, DejaVu changes public
             domain); they are downloaded here only to keep 1.8 MB of TTF out of git.
             Taken from the release tarball (src/fonts/) by our own tar reader.
  certs/     The CA certificates of the TLS client (net/tls): Mozilla's list of public
             root CAs as packaged by curl (cacert-<date>.pem, MPL-2.0 data) and the MPL-2.0
             text.  Copied to the card as /system/certs/ca-bundle.pem.
  models/    The Japanese reading model chibi-yomi (4-bit weights, GGUF) with its English words and
             its licence (Apache-2.0), for CHIMERA and `yomi`, and the voice model chibi-tts
             (Apache-2.0 too) for `say` (lib/nn).  Weights are never
             committed nor published in our images; tools/mkimage.py copies them to
             /apps/data/chimera and /system/models on a card you build yourself.
  licenses/  licence texts of the firmware

Usage:
  python3 tools/fetch_firmware.py              # download what is missing / wrong
  python3 tools/fetch_firmware.py --verify     # only check, exit 1 if anything is missing
  python3 tools/fetch_firmware.py --list       # show the manifest
  python3 tools/fetch_firmware.py --only boot  # groups: boot,wifi,bt,imu,fonts,certs,models,licenses
  python3 tools/fetch_firmware.py --force      # re-download everything

Which WiFi file does the Cardputer Zero (CM0) need?  Raspberry Pi OS maps the
CM0 ("raspberrypi,0-compute-module") to brcmfmac43436s-sdio.bin with the
brcmfmac43436s-sdio.nolpo.txt NVRAM (the module has no external 32 kHz LPO).
Chips that report themselves as 43430 rev >= 2 (43436 non-s, as on some Zero 2 W)
use brcmfmac43436-sdio.bin + .txt + .clm_blob.  The older 43430A1 (Pi 3B / Zero W)
files are included for completeness.  See docs/modules/image.md.
"""
import argparse
import hashlib
import os
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_DEST = os.path.join(ROOT, "tools", "cache", "firmware")

# Pinned upstream revisions (update together with the hashes below).
RPI_FW = "65b6a5a78b5b8e9e9f1832ade0bb8749bca72c98"        # raspberrypi/firmware master 2026-12-14
NONFREE = "323b1ec66b69c7b8f0f5cfa47e282d085b2e129e"       # RPi-Distro/firmware-nonfree trixie 2026-12-09
BLUEZ = "924fde7d1f0613d796e4512ac44ac33e4b91c4e3"         # RPi-Distro/bluez-firmware pios/trixie 2026-11-23
LINUX_FW = "8ac1360fee2a2144c9ece5a629fc868562ac5985"      # kernel-firmware/linux-firmware (licence texts)
WHD = "f0d7589d565f95e6c0576797463a492fb260e265"           # Infineon/wifi-host-driver release-v4.3.1
WIFI_RES = "224e5704ff6e9f69b6672d17577d390dd5b642cd"      # Infineon/wifi-resources latest-v1.X
MURATA = "b7224044a019cf022027dc0903058cf2551d80ec"        # murata-wireless/cyw-bt-patch master
BMI270 = "41129fcfe39c583ee5462d79195741945d51c1fe"        # boschsensortec/BMI270_SensorAPI v2.86.1
DEJAVU = "version_2_37"                                    # dejavu-fonts/dejavu-fonts release 2.37
CACERT = "2026-12-03"                                      # curl.se/ca: Mozilla CA list of that date
SPDX = "31ba1a50e5397e00a304dbadc76531740e89ee48"          # spdx/license-list-data v3.29.0 (MPL-2.0 text)
YOMI = "d76d99c3c193db5bdd3086cb1723e80fb70749fd"          # huggingface.co simulacra-inc/chibi-yomi 2026-12-19
YOMI_SRC = "14a55e047fb4457ca527c20e04637280786b8268"      # github.com simulacra-inc/chibi-yomi (licence text)

CHIBI_TTS = "f1d97065f3bd87586e2af41aef24e9acc8569c95"     # huggingface.co simulacra-inc/chibi-tts
CHIBI_TTS_SRC = "3434ee5d6ce0ce844a524ae7e73387c321b34867" # github.com simulacra-inc/chibi-tts (licence text)

U_RPI = f"https://raw.githubusercontent.com/raspberrypi/firmware/{RPI_FW}/boot/"
U_NF = f"https://raw.githubusercontent.com/RPi-Distro/firmware-nonfree/{NONFREE}/debian/added-firmware/"
U_BZ = f"https://raw.githubusercontent.com/RPi-Distro/bluez-firmware/{BLUEZ}/debian/firmware/"
U_LF = f"https://gitlab.com/kernel-firmware/linux-firmware/-/raw/{LINUX_FW}/LICENSES/"
U_WHD = f"https://raw.githubusercontent.com/Infineon/wifi-host-driver/{WHD}/WHD/COMPONENT_WIFI5/resources/"
U_WRES = f"https://raw.githubusercontent.com/Infineon/wifi-resources/{WIFI_RES}/"
U_BMI = f"https://raw.githubusercontent.com/boschsensortec/BMI270_SensorAPI/{BMI270}/"
U_DJV = f"https://github.com/dejavu-fonts/dejavu-fonts/releases/download/{DEJAVU}/"
U_MUR = f"https://raw.githubusercontent.com/murata-wireless/cyw-bt-patch/{MURATA}/"
U_CA = "https://curl.se/ca/"
U_SPDX = f"https://raw.githubusercontent.com/spdx/license-list-data/{SPDX}/text/"
U_YOMI = f"https://huggingface.co/simulacra-inc/chibi-yomi/resolve/{YOMI}/"
U_TTS = f"https://huggingface.co/simulacra-inc/chibi-tts/resolve/{CHIBI_TTS}/"
U_TSRC = f"https://raw.githubusercontent.com/simulacra-inc/chibi-tts/{CHIBI_TTS_SRC}/"
U_YSRC = f"https://raw.githubusercontent.com/simulacra-inc/chibi-yomi/{YOMI_SRC}/"

# group, destination (relative to the cache dir), url, size, sha256, licence id
MANIFEST = [
    # ---- Raspberry Pi GPU boot firmware --------------------------------------------
    ("boot", "boot/bootcode.bin", U_RPI + "bootcode.bin", 52624,
     "3d04e3f6b3c62981c38a31429cae62aab14cfd99dedd56403c36216ac08bb16d", "broadcom"),
    ("boot", "boot/start_cd.elf", U_RPI + "start_cd.elf", 691068,
     "915d67e29f5237fba4c7fe13b1b0f73882b5cc9efaa9aa8f9d1590bed1d49328", "broadcom"),
    ("boot", "boot/fixup_cd.dat", U_RPI + "fixup_cd.dat", 2846,
     "ccb21c66132dd17b7bd4ad8a9f25ae1bc5707bf57f445b63a603e0e0af0fe948", "broadcom"),
    ("boot", "boot/start.elf", U_RPI + "start.elf", 2959552,
     "2576d0f816a9e38372ff13544797caf27b73df8f5572310c6e1c3213dafcd3dd", "broadcom"),
    ("boot", "boot/fixup.dat", U_RPI + "fixup.dat", 7234,
     "f81b89fe4cc360a653ecffd832d403fb9156848c77c608f547102803495ee173", "broadcom"),
    # The full VPU firmware (H.264 encode/decode + full display pipeline) used with
    # gpu_mem=64 and start_x=1 (docs/HARDWARE.md, drivers/vc VCHIQ transport M0).
    ("boot", "boot/start_x.elf", U_RPI + "start_x.elf", 3706248,
     "6c47d1348f6af7ab63f7efb4022b7090ecde674fa2141ff980f15668aee66f84", "broadcom"),
    ("boot", "boot/fixup_x.dat", U_RPI + "fixup_x.dat", 10205,
     "af0b4fef78d0a3dcb7c91994c20541cf7b14ebe733972c7656b7158ad4f4f2d4", "broadcom"),
    ("boot", "boot/LICENCE.broadcom", U_RPI + "LICENCE.broadcom", 1594,
     "c7283ff51f863d93a275c66e3b4cb08021a5dd4d8c1e7acc47d872fbe52d3d6b", "broadcom"),
    # ---- WiFi (SDIO) firmware, NVRAM, CLM ------------------------------------------
    ("wifi", "brcm/brcmfmac43436s-sdio.bin", U_NF + "brcm/brcmfmac43436s-sdio.bin", 442211,
     "68b9bcc9855d91733cd44c21de4cb507c91b0d32d838c0696def5eb96c99e2de", "synaptics"),
    ("wifi", "brcm/brcmfmac43436s-sdio.txt", U_NF + "brcm/brcmfmac43436s-sdio.txt", 1185,
     "37a8b85a5a9742761101b764a07bc4d0c8b09f2e180eaea3b503a834277ad595", "synaptics"),
    ("wifi", "brcm/brcmfmac43436s-sdio.nolpo.txt", U_NF + "brcm/brcmfmac43436s-sdio.nolpo.txt", 1185,
     "f1c6b0c53fabaaa455be978bf80eff09c1438c84f8521b75fd8d414ba74b591c", "synaptics"),
    ("wifi", "brcm/brcmfmac43436-sdio.bin", U_NF + "brcm/brcmfmac43436-sdio.bin", 407933,
     "1e939eda94c125d164091b4dbd559f26101bc5640cc3af382feb9a8aaec5945e", "synaptics"),
    ("wifi", "brcm/brcmfmac43436-sdio.txt", U_NF + "brcm/brcmfmac43436-sdio.txt", 1706,
     "4cda90facd8844cff60d80b34b24ecbae76adb9a62508a109461b8bf42b478d1", "synaptics"),
    ("wifi", "brcm/brcmfmac43436-sdio.nolpo.txt", U_NF + "brcm/brcmfmac43436-sdio.nolpo.txt", 1706,
     "0baeeda1ffeed2589dc213d0ec118a5d75a853c8c722caf93081590de808612a", "synaptics"),
    ("wifi", "brcm/brcmfmac43436-sdio.clm_blob", U_NF + "brcm/brcmfmac43436-sdio.clm_blob", 11209,
     "fce7cbb62ffa6a5a65ca97b13f6fbf28d06c02d986c2072d65bf72164755fc34", "synaptics"),
    ("wifi", "brcm/brcmfmac43430-sdio.bin", U_NF + "cypress/cyfmac43430-sdio.bin", 399344,
     "0717f8e798f3962230e76e9d840385ba127a38d31d6a55acd5c97cf53e4acc9d", "cypress"),
    ("wifi", "brcm/brcmfmac43430-sdio.clm_blob", U_NF + "cypress/cyfmac43430-sdio.clm_blob", 4733,
     "3376b9c9b32d16bf762e21c7fafb665365070ae240d092498d0d1987c22022aa", "cypress"),
    ("wifi", "brcm/brcmfmac43430-sdio.txt", U_NF + "brcm/brcmfmac43430-sdio.txt", 1121,
     "fc3949a4c32f07c18308e7e145c7615be314158e7d714a80e04e4791f16495f9", "gpl2-nvram"),
    # CM0 boards fitted with a CYW43439 (the Cardputer Zero's module: chip 43439 rev 5).
    # NVRAM from RPi-Distro ("Add support for CM0s with CYW43439", fetched from cypress/: the
    # brcm/ names are git symlinks).  Firmware + CLM from Infineon's WiFi Host Driver instead
    # of RPi-Distro's cyfmac43439-sdio.bin 7.95.75: that build is for Linux + wpa_supplicant
    # and lacks the in-firmware supplicant ("idsup"), so "sup_wpa" fails with BCME_UNSUPPORTED
    # and WPA2 cannot join.  The WHD build (7.95.88, SDIO, "idsup-idauth-...-sae") does WPA2
    # and WPA3 in the chip, which is what our driver uses.
    ("wifi", "brcm/brcmfmac43439-sdio.bin", U_WHD + "firmware/COMPONENT_43439/43439A0.bin", 249066,
     "bf545b5e5796e7f9348ec4a77f87d25e557ab97378dc2046a99e70997d2e1ca8", "infineon-pbl"),
    ("wifi", "brcm/brcmfmac43439-sdio.txt", U_NF + "cypress/cyfmac43439-sdio.txt", 1438,
     "d677deb9a3a39a6cc8f932d6a7c7c32971fa9878ad845c5d92d60c9768afe0e8", "cypress"),
    ("wifi", "brcm/brcmfmac43439-sdio.clm_blob", U_WRES + "clm/COMPONENT_43439/43439A0.clm_blob", 4752,
     "07bc4851449db809ce154ff79194a36cc6a2f7015c8b80b4073b5aa6f862ccb6", "infineon-pbl"),
    # ---- Bluetooth patch RAM (HCI vendor download) ---------------------------------
    ("bt", "brcm/BCM43430A1.hcd", U_BZ + "broadcom/BCM43430A1.hcd", 30049,
     "c096ad4a5c3f06ed7d69eba246bf89ada9acba64a5b6f51b1e9c12f99bb1e1a7", "cypress"),
    ("bt", "brcm/BCM43430B0.hcd", U_BZ + "broadcom/BCM43430B0.hcd", 44376,
     "338c2c6631131f516bfc7e64ef0872bd0402e1f98ef9d0c900eef0c814d90a25", "synaptics"),
    ("bt", "brcm/BCM4343A2.hcd", U_BZ + "broadcom/BCM4343A2.hcd", 6746,
     "5f7fb0a863f9ee8874e4ad37ccc69abbc751fdc0257cb3fdd0ba0e89378ff76a", "synaptics"),
    # CYW43439, build 0071: with the file above any SCO connection (headphones' microphone) hangs the chip
    ("bt", "brcm/BCM4343A2-0071.hcd", U_MUR + "CYW4343A2_001.003.016.0071.0017.1YN.hcd", 6979,
     "429fb4766443c96e1ab96ac7eb65c2566349a3ee28d3af118645ed935e0b61c3", "cypress"),
    # ---- licence texts --------------------------------------------------------------
    ("licenses", "licenses/LICENCE.broadcom", U_RPI + "LICENCE.broadcom", 1594,
     "c7283ff51f863d93a275c66e3b4cb08021a5dd4d8c1e7acc47d872fbe52d3d6b", "broadcom"),
    ("licenses", "licenses/LICENSE.synaptics", U_BZ + "synaptics/LICENSE.synaptics", 9809,
     "b7b095f324ca8aa8d4edc758165959d8385dddb58aa8a5798d9cf12cc1ef9132", "synaptics"),
    ("licenses", "licenses/LICENCE.cypress", U_LF + "LICENCE.cypress", 8914,
     "ae0db6cc4db33941148df0f67de53e76a77b1b5a46b3165edb7040aa2750015f", "cypress"),
    ("licenses", "licenses/LICENCE.cypress-murata", U_MUR + "LICENCE.cypress", 8997,
     "3a892759b73e8b459f1a750954b316118b0061fd9d1868d11fa258c104ee7e0c", "cypress"),
    ("licenses", "licenses/LICENCE.broadcom-bcm43xx", U_LF + "LICENCE.broadcom-bcm43xx", 4178,
     "b16056fc91b82a0e3e8de8f86c2dac98201aa9dc3cbd33e8d38f1b087fcec30d", "broadcom-bcm43xx"),
    # ---- Bosch BMI270 IMU configuration (source of bosch/bmi270-config.bin, see DERIVED) ----
    ("imu", "src/bosch/bmi270.c", U_BMI + "bmi270.c", 192739,
     "f6446867378bbcc90ea97ef6593555de8767ca20b799355c1b37c2cabb7b7b41", "bosch-bsd3"),
    ("imu", "licenses/LICENSE.bosch-bmi270", U_BMI + "LICENSE", 1524,
     "56df116398e0b72a12ae353d93002d29175583590283ced2c2510e3d8075546f", "bosch-bsd3"),
    # ---- DejaVu fonts (source of fonts/*.ttf, see DERIVED) ----------------------------
    ("fonts", "src/fonts/dejavu-fonts-ttf-2.37.tar.bz2", U_DJV + "dejavu-fonts-ttf-2.37.tar.bz2", 5429777,
     "fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7", "dejavu"),
    # ---- CA certificates for TLS (net/tls) ---------------------------------------------
    ("certs", "certs/ca-bundle.pem", U_CA + f"cacert-{CACERT}.pem", 189475,
     "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12", "mozilla-ca"),
    ("certs", "certs/LICENSE-MPL-2.0.txt", U_SPDX + "MPL-2.0.txt", 16727,
     "66a3107d5ad6a058aab753eaac2047ccb2ed0e39465dd0fe5844da3e300d5172", "mozilla-ca"),
    # ---- the Japanese reading and voice models (lib/nn) ---------------------------------------------
    ("models", "models/chibi-yomi-int4.gguf", U_YOMI + "chibi-runtime/chibi-yomi-int4.gguf", 6764960,
     "a3257c28c7c8666c9918bcd59e9865098d94382af58bb515198816bade85a873", "chibi-yomi"),
    ("models", "models/words.tsv", U_YOMI + "words.tsv", 193974,
     "81fe65501b38d1428b8b23b721163d4cd80a2add9789f30fa1b66f799c0e5c3e", "chibi-yomi"),
    ("models", "models/LICENSE-chibi-yomi.txt", U_YSRC + "LICENSE", 11341,
     "36dbd4235ba07efde1f88e70f553403b04a0d964892d21afbcdb28f41bcd3bd8", "chibi-yomi"),
    ("models", "models/chibi-tts-int4.gguf", U_TTS + "chibi-runtime/chibi-tts-int4.gguf", 3100096,
     "1679d028b8a70e3fe5838b1b96be94ec3f97dd375dfd7122b038b9cdd1004fe2", "chibi-tts"),
    ("models", "models/LICENSE-chibi-tts.txt", U_TSRC + "LICENSE", 11341,
     "36dbd4235ba07efde1f88e70f553403b04a0d964892d21afbcdb28f41bcd3bd8", "chibi-tts"),
    ("licenses", "licenses/LICENSE.infineon-permissive-binary",
     U_WHD + "LICENSE-permissive-binary-license-1.0.txt", 2419,
     "5f65b8a496ac27afda41917c18cb6e690b4a022df1f5a12ea823eb38a287f50e", "infineon-pbl"),
]

LICENSE_NOTES = {
    "broadcom": "Raspberry Pi boot firmware (bootcode.bin, start*.elf, fixup*.dat): Broadcom/Raspberry Pi "
                "binary licence (licenses/LICENCE.broadcom). Redistribution in unmodified binary form is "
                "allowed, only for use with Raspberry Pi devices (the CM0 is one).",
    "synaptics": "CYW43436/43436s WiFi firmware + BCM43430B0/BCM4343A2 Bluetooth patches: Synaptics "
                 "end-user licence (licenses/LICENSE.synaptics), as shipped by Raspberry Pi OS.",
    "cypress": "CYW43430 WiFi firmware/CLM + BCM43430A1 and BCM4343A2-0071 Bluetooth patches: Cypress "
               "(Infineon) binary licence (licenses/LICENCE.cypress, LICENCE.cypress-murata).",
    "gpl2-nvram": "brcmfmac43430-sdio.txt NVRAM: GPL-2.0 (Linaro / Raspberry Pi), see debian/copyright of "
                  "RPi-Distro/firmware-nonfree.",
    "infineon-pbl": "CYW43439 WiFi firmware + CLM blob (Infineon WiFi Host Driver / wifi-resources): "
                    "Permissive Binary License 1.0 (licenses/LICENSE.infineon-permissive-binary): "
                    "redistribution in unmodified binary form with the notice.",
    "broadcom-bcm43xx": "Reference text of the Broadcom bcm43xx firmware licence (linux-firmware).",
    "dejavu": "DejaVu fonts (fonts/DejaVuSans*.ttf): Bitstream Vera licence (permissive, MIT style), "
              "DejaVu changes public domain (fonts/LICENSE-dejavu.txt).",
    "mozilla-ca": "CA certificates (certs/ca-bundle.pem): Mozilla's root certificate list (certdata.txt) "
                  "as extracted by curl (curl.se/ca), MPL-2.0 (certs/LICENSE-MPL-2.0.txt); data, not code.",
    "chibi-yomi": "Japanese reading model (models/chibi-yomi-int4.gguf, words.tsv): Apache-2.0, Copyright 2026 "
                  "Sakasegawa (models/LICENSE-chibi-yomi.txt), for the card you build; not in the published images.",
    "chibi-tts": "Japanese voice model (models/chibi-tts-int4.gguf): Apache-2.0, Copyright 2026 Sakasegawa "
                 "(models/LICENSE-chibi-tts.txt), for the card you build; not in the published images.",
    "bosch-bsd3": "BMI270 configuration image (bosch/bmi270-config.bin, from Bosch's BMI270_SensorAPI): "
                  "BSD-3-Clause (licenses/LICENSE.bosch-bmi270), redistributed with the notice.",
}


def extract_c_array(src_path, name):
    """Bytes of `const uint8_t name[] = { 0x.., ... };` in a C source file.  Text
    parsing only: the file is never compiled or executed."""
    import re
    with open(src_path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    m = re.search(r"\b" + re.escape(name) + r"\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;", text, re.S)
    if not m:
        raise RuntimeError(f"{os.path.basename(src_path)}: array {name}[] not found")
    body = re.sub(r"/\*.*?\*/|//[^\n]*", "", m.group(1), flags=re.S)
    out = bytearray()
    for tok in body.replace("\n", " ").split(","):
        tok = tok.strip()
        if not tok:
            continue
        if not re.fullmatch(r"0[xX][0-9a-fA-F]+|\d+", tok):
            raise RuntimeError(f"{name}[]: unexpected token {tok[:20]!r}")
        v = int(tok, 0)
        if v > 255:
            raise RuntimeError(f"{name}[]: value {v} is not a byte")
        out.append(v)
    return bytes(out)


def extract_tar_member(src_path, member):
    """One file of a .tar.bz2, read as data (never extracted to disk, nothing run)."""
    import tarfile
    with tarfile.open(src_path, "r:bz2") as t:
        m = t.getmember(member)
        if not m.isfile():
            raise RuntimeError(f"{member}: not a regular file")
        return t.extractfile(m).read()


_DJV_TAR = "src/fonts/dejavu-fonts-ttf-2.37.tar.bz2"
_DJV = "dejavu-fonts-ttf-2.37/"

# Files made from downloaded ones: group, destination, source (relative to the
# cache dir), extractor(source path) -> bytes, size, sha256, licence id
DERIVED = [
    ("fonts", "fonts/DejaVuSansMono.ttf", _DJV_TAR, lambda src: extract_tar_member(src, _DJV + "ttf/DejaVuSansMono.ttf"),
     340712, "b4a6c3e4faab8773f4ff761d56451646409f29abedd68f05d38c2df667d3c582", "dejavu"),
    ("fonts", "fonts/DejaVuSans.ttf", _DJV_TAR, lambda src: extract_tar_member(src, _DJV + "ttf/DejaVuSans.ttf"),
     757076, "7da195a74c55bef988d0d48f9508bd5d849425c1770dba5d7bfc6ce9ed848954", "dejavu"),
    ("fonts", "fonts/DejaVuSans-Bold.ttf", _DJV_TAR, lambda src: extract_tar_member(src, _DJV + "ttf/DejaVuSans-Bold.ttf"),
     705684, "e6476c1b80502924294eed40894c5b18e06c181444ca953e5334262df9c27724", "dejavu"),
    ("fonts", "fonts/LICENSE-dejavu.txt", _DJV_TAR, lambda src: extract_tar_member(src, _DJV + "LICENSE"),
     8816, "7a083b136e64d064794c3419751e5c7dd10d2f64c108fe5ba161eae5e5958a93", "dejavu"),
    ("imu", "bosch/bmi270-config.bin", "src/bosch/bmi270.c",
     lambda src: extract_c_array(src, "bmi270_config_file"), 8192,
     "2d75e68e343a13ff99be98261dfbd99d9e8c6f267da9e3c5aeb883276ad178db", "bosch-bsd3"),
]


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def file_ok(path, size, sha):
    try:
        if os.path.getsize(path) != size:
            return False
    except OSError:
        return False
    return sha256_file(path) == sha


def download(url, dest, size, sha, retries=3):
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".part"
    last = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "cardputeros-fetch-firmware/1"})
            with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as f:
                while True:
                    chunk = r.read(1 << 16)
                    if not chunk:
                        break
                    f.write(chunk)
            got_size = os.path.getsize(tmp)
            got_sha = sha256_file(tmp)
            if got_size != size or got_sha != sha:
                raise ValueError(f"checksum mismatch: size {got_size} (want {size}) sha256 {got_sha}")
            os.replace(tmp, dest)
            return
        except (urllib.error.URLError, OSError, ValueError) as e:
            last = e
            time.sleep(1 + attempt)
    try:
        os.remove(tmp)
    except OSError:
        pass
    raise RuntimeError(f"download failed: {url}: {last}")


def selected(only):
    groups = {g.strip() for g in only.split(",") if g.strip()} if only else None
    return [e for e in MANIFEST if groups is None or e[0] in groups]


def selected_derived(only):
    groups = {g.strip() for g in only.split(",") if g.strip()} if only else None
    return [e for e in DERIVED if groups is None or e[0] in groups]


def derive(dest, entry):
    _group, rel, src_rel, fn, size, sha, _lic = entry
    data = fn(os.path.join(dest, src_rel))
    got = hashlib.sha256(data).hexdigest()
    if len(data) != size or got != sha:
        raise RuntimeError(f"{rel}: extracted {len(data)} bytes, sha256 {got} (want {size}, {sha})")
    path = os.path.join(dest, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".part", "wb") as f:
        f.write(data)
    os.replace(path + ".part", path)


def ensure(dest=DEFAULT_DEST, only="", force=False, quiet=False):
    """Make sure all files are present and valid. Returns the cache directory.
    Raises RuntimeError when something cannot be downloaded."""
    entries = selected(only)
    fetched = 0
    for group, rel, url, size, sha, _lic in entries:
        path = os.path.join(dest, rel)
        if not force and file_ok(path, size, sha):
            continue
        if not quiet:
            print(f"  fetch {rel:45s} {size:>9d} B  <- {url.split('/')[2]}")
        download(url, path, size, sha)
        fetched += 1
    derived = selected_derived(only)
    for e in derived:
        if force or not file_ok(os.path.join(dest, e[1]), e[4], e[5]):
            if not quiet:
                print(f"  make  {e[1]:45s} {e[4]:>9d} B  <- {e[2]}")
            derive(dest, e)
    if not quiet:
        print(f"firmware: {len(entries) + len(derived)} files OK in {os.path.relpath(dest, os.getcwd())}"
              + (f" ({fetched} downloaded)" if fetched else " (all cached)"))
    return dest


def print_license_notes(entries):
    print("\nLicence notes (the blobs are NOT part of this repository and must not be committed):")
    for lic in sorted({e[5] for e in entries}):
        print(f"  * {LICENSE_NOTES[lic]}")
    print("  The SD-card image builder (tools/mkimage.py) copies the licence texts next to the blobs.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dest", default=DEFAULT_DEST, help="cache directory (default tools/cache/firmware)")
    ap.add_argument("--only", default="", help="comma separated groups: boot,wifi,bt,imu,fonts,certs,models,licenses")
    ap.add_argument("--force", action="store_true", help="download again even if the cached file is valid")
    ap.add_argument("--verify", action="store_true", help="only verify the cache (exit 1 if incomplete)")
    ap.add_argument("--list", action="store_true", help="print the manifest")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()
    entries = selected(args.only)

    if args.list:
        for group, rel, url, size, sha, lic in entries:
            print(f"{group:9s} {rel:45s} {size:>9d}  {sha[:16]}…  {lic}")
        for group, rel, src, _fn, size, sha, lic in selected_derived(args.only):
            print(f"{group:9s} {rel:45s} {size:>9d}  {sha[:16]}…  {lic} (from {src})")
        return 0
    if args.verify:
        derived = selected_derived(args.only)
        bad = [e[1] for e in entries if not file_ok(os.path.join(args.dest, e[1]), e[3], e[4])]
        bad += [e[1] for e in derived if not file_ok(os.path.join(args.dest, e[1]), e[4], e[5])]
        for b in bad:
            print(f"missing or corrupt: {b}")
        n = len(entries) + len(derived)
        print(f"firmware cache: {n - len(bad)}/{n} files valid")
        return 1 if bad else 0
    try:
        ensure(args.dest, args.only, args.force, args.quiet)
    except RuntimeError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        print("Hint: check your internet connection / proxy; files are pinned by commit and SHA-256.",
              file=sys.stderr)
        return 1
    if not args.quiet:
        print_license_notes(entries)
    return 0


if __name__ == "__main__":
    sys.exit(main())
