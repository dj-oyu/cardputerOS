"""SD card (FAT32 via QEMU SD model), VFS and the settings store."""
import re
import time

from czlib import test, check, Skip, Fail
import mkimage
from test_shell import shell_session


@test("mount", "sd")
def sd_mount(ctx):
    """The SD image is detected and mounted at /sd; files are readable."""
    ctx.require_symbols("cz_mount", "cz_open", "cz_read", what="storage/VFS")
    sd = ctx.sd_image("sd-mount")
    # long + Japanese file names (VFAT LFN, UTF-16 <-> UTF-8)
    mkimage.sd_write(sd, "/日本語の曲名.txt", "こんにちは\n".encode())
    mkimage.sd_write(sd, "/A rather long file name.text", b"long\n")
    with ctx.guest("sd-mount", sd=sd) as g:
        g.boot(15)
        g.wait_quiet(1.0, 8)
        log = g.log
        mounted = re.search(r"mount\w*[^\n]*/sd|/sd[^\n]*mount|FAT32[^\n]*", log, re.I)
        if ctx.info.has_cmd("ls"):
            g.serial("\n")
            g.wait_quiet(0.3, 2)
            out = g.cmd("ls /sd", timeout=8)
            check("kernel8.img" in out and "music" in out, f"`ls /sd` does not show the card: {out[-300:]!r}")
            check("日本語の曲名.txt" in out and "A rather long file name.text" in out,
                  f"long / Japanese file names missing in `ls /sd`: {out[-400:]!r}")
            if ctx.info.has_cmd("cat"):
                out = g.cmd("cat /sd/system/version.txt", timeout=8)
                check("CardputerOS" in out, f"`cat` of a file on the card failed: {out[-200:]!r}")
                out = g.cmd("cat /sd/日本語の曲名.txt", timeout=8)
                check("こんにちは" in out, f"reading a Japanese-named file failed: {out[-200:]!r}")
            return "mounted; ls/cat OK incl. long + Japanese names" + (f" ({mounted.group(0).strip()[:60]})" if mounted else "")
        check(mounted, "no mount message in the log and no `ls` command to check")
        return mounted.group(0).strip()[:80]


@test("write", "sd")
def sd_write(ctx):
    """Files written by the guest (mkdir / cp / write) are visible on the host after shutdown."""
    ctx.require_symbols("cz_write", "cz_mkdir", what="VFS write")
    if not ctx.info.has_cmd("mkdir"):
        raise Skip("no mkdir shell command")
    sd = ctx.sd_image("sd-write")
    g = shell_session(ctx, "sd-write", sd=sd)
    try:
        g.cmd("mkdir /sd/itest_dir", timeout=8)
        copied = False
        if ctx.info.has_cmd("cp"):
            g.cmd("cp /sd/system/version.txt /sd/itest_dir/copy.txt", timeout=8)
            copied = True
        if ctx.info.has_cmd("sync"):
            g.cmd("sync", timeout=8)
        time.sleep(1.5)
    finally:
        g.stop()
    names = mkimage.sd_list(sd, "/") or []
    check("itest_dir" in names, f"directory created by the guest not found on the image (root: {names})")
    if copied:
        data = mkimage.sd_read(sd, "/itest_dir/copy.txt")
        check(data and b"CardputerOS" in data, f"copied file wrong/missing: {data[:80] if data else None!r}")
    return "mkdir" + (" + cp" if copied else "") + " visible from the host (mtools)"


SET_FORMS = [  # (command, set template, get template)
    ("cfg", "cfg set {k} {v}", "cfg get {k}"),
    ("settings", "settings set {k} {v}", "settings get {k}"),
    ("setting", "setting set {k} {v}", "setting get {k}"),
    ("set", "set {k} {v}", "get {k}"),
    ("set", "set {k}={v}", "get {k}"),
    ("config", "config set {k} {v}", "config get {k}"),
]


def _settings_cmd(ctx):
    for name, s, gt in SET_FORMS:
        if ctx.info.has_cmd(name):
            return s, gt
    return None, None


@test("persist", "settings")
def settings_persist(ctx):
    """Defaults from /sd/system/settings.ini are loaded; a changed setting is written back to the card
    and survives a reboot."""
    ctx.require_symbols("cz_setting_get", "cz_setting_set", "cz_settings_save", what="settings store")
    set_t, get_t = _settings_cmd(ctx)
    if not set_t:
        raise Skip("no shell command to get/set settings (settings/set/config)")
    sd = ctx.sd_image("settings", settings=["audio.volume=37"])
    g = shell_session(ctx, "settings-1", sd=sd)
    try:
        out = g.cmd(get_t.format(k="audio.volume"), timeout=8)
        check("37" in out[len(get_t):], f"default from settings.ini not loaded: {out[-200:]!r}")
        g.cmd(set_t.format(k="itest.value", v="4242"), timeout=8)
        if ctx.info.has_cmd("sync"):
            g.cmd("sync", timeout=8)
        time.sleep(6.0)          # settings are saved debounced (no explicit save on purpose)
    finally:
        g.stop()
    ini = (mkimage.sd_read(sd, "/system/settings.ini") or b"").decode(errors="replace")
    check(re.search(r"^itest\.value\s*=\s*4242", ini, re.M),
          f"setting not written to /system/settings.ini (contents: {ini[-300:]!r})")
    check(re.search(r"^audio\.volume\s*=\s*37", ini, re.M), "other settings lost when saving")
    g = shell_session(ctx, "settings-2", sd=sd)
    try:
        out = g.cmd(get_t.format(k="itest.value"), timeout=8)
        check("4242" in out[len(get_t):], f"setting lost after reboot: {out[-200:]!r}")
    finally:
        g.stop()
    return "load defaults, save to card, reload after reboot: OK"
