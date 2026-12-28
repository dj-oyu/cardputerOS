"""ZClaw routes on one private SD. Input before mount must never leave the chat."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import mkimage

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "navigation"
shots.mkdir(exist_ok=True)
settings = r"serial app settings\n; waitnew app settings started; sleep 0.6; key h; key ENTER; sleep 0.5; "
# Let the 2 s settings debounce elapse before checking the private SD.
back = "key ESC; key ESC; waitnew app launcher started; sleep 3; "


def run(card, name, keys, split, mounted):
    cmd = "wait boot complete; sleep 1; shot @start.png; " + keys + "shot @end.png"
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "55", "--run", cmd.replace("@", str(shots / name) + "-")],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r", "")
    (shots / (name + ".log")).write_text(log, encoding="utf8")
    assert result.returncode == 0 and "PANIC" not in log, log[-1400:]
    assert log.count("UI mounted") == mounted and "app zcode started" not in log, log[-1400:]
    ini = mkimage.sd_read(str(card), "/system/settings.ini").splitlines()
    assert f"home.split={split}".encode() in ini
    print(name, re.findall(r"ui: app (\w+) started", log), flush=True)
    return log


with tempfile.TemporaryDirectory(dir=build) as tmp:
    image = Path(tmp) / "nav.img"
    source, dictionary = Path(tmp) / "dic", Path(tmp) / "test.skk"
    source.write_bytes(";; okuri-ari entries.\nねむi /眠/\nさむi /寒/\n;; okuri-nasi entries.\nにほんご /日本語/\n".encode("euc_jp"))
    subprocess.run([sys.executable, "apps/zcode/skk_pack.py", source, dictionary], check=True)
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build, "--emu", "--no-precompile", "--no-firmware",
                    "--no-music", "--set", "power.dim_s=0", "--set", "power.sleep_s=0",
                    "--dictionary", dictionary, "--set", "zclaw.online=0", "--set", "zclaw.skin=4", "-o", image], check=True)
    cold = run(image, "split",
               "key TAB; waitnew app zclaw started; sleep 0.5; shot @loading.png; key TAB+shift; key o+ctrl; "
               "wait UI mounted; sleep 0.8; shot @avatar.png; key w+ctrl; sleep 0.6; shot @workspace.png; "
               "key w+ctrl; sleep 0.5; key h+ctrl; sleep 0.5; shot @history.png; key ESC; sleep 0.5; "
               "key TAB; waitnew app launcher started; sleep 0.6; " + settings +
               "shot @settings.png; " + "key DOWN; "*4 + "key ENTER; sleep 0.4; shot @skins.png; key ESC; " +
               "key UP; "*4 + "key ENTER; sleep 0.4; shot @selector.png; key UP; key ENTER; sleep 0.5; " +
               back, 0, 1)
    assert "app launcher started" not in cold.split("app zclaw started", 1)[1].split("UI mounted", 1)[0]
    cache = mkimage.sd_read(str(image), "/zclaw/ui/avatar_denjiro.js.oxc")
    assert cache and b"/zclaw/chat_ui.js" in cache
    assert set(re.findall(rb"/zclaw/characters/(avatar_[a-z]+)\.js", cache)) == {b"avatar_denjiro"}
    # This image sorts ZClaw first. Tab must move the selection, not launch it.
    classic = run(image, "classic",
                  "key TAB; sleep 0.45; shot @next.png; key LEFT; sleep 0.4; key ENTER; waitnew UI mounted; "
                  "sleep 0.8; shot @avatar.png; key TAB; waitnew app launcher started; sleep 0.5; " +
                  settings + "key RIGHT; sleep 0.6; " + back, 1, 1)
    assert "app zclaw started" not in classic.split("classic-next.png", 1)[0]
    # A board fault followed SKK confirmation, submission and history dismissal.
    # Keep the route within a single mounted UI, including the return to home.
    run(image, "restored", r"serial set zclaw.skin 0\n; sleep 0.5; key TAB; waitnew UI mounted; sleep 1; "
        "shot @ascii.png; type /help; key ENTER; sleep 0.6; shot @help.png; "
        "type /git; key ENTER; sleep 0.5; shot @removed.png; key BACKSPACE; key BACKSPACE; "
        "key BACKSPACE; key BACKSPACE; key j+ctrl; sleep 0.6; shot @hiragana.png; "
        "type N; sleep 0.5; shot @initial.png; type emuI; sleep 0.5; shot @first-okuri.png; key ENTER; sleep 0.5; "
        "type SamuI; sleep 0.5; shot @next-okuri.png; key ENTER; sleep 0.5; "
        "type Nihongo; sleep 0.5; key SPACE; sleep 0.6; key ENTER; sleep 0.5; "
        "shot @confirmed.png; key ENTER; waitnew request finished in; sleep 1; key h+ctrl; "
        "sleep 1; shot @history.png; key ESC; sleep 1; key w+ctrl; sleep 1; shot @workspace.png; "
        "key w+ctrl; sleep 0.6; key TAB; waitnew app launcher started; sleep 0.5; ", 1, 1)
