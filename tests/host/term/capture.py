#!/usr/bin/env python3
"""Record terminal transcripts for the host tests, using tmux as the
reference terminal emulator.

For every scenario a program runs inside a detached tmux pane of exactly
53x19 (the Cardputer terminal size) with TERM=xterm-256color.  The raw bytes
the program writes are recorded with `pipe-pane`, and at each checkpoint the
screen as tmux renders it (`capture-pane`) plus the cursor position are
stored.  test_transcripts.c replays the raw bytes into cz_vt and compares.

Output: data/<name>.raw  and  data/<name>.screens
  .screens format:  "@ <byte offset> <cursor x> <cursor y>" then 19 lines.

Usage: python3 capture.py [scenario ...]      (needs tmux, vim, nano, less)
Fixtures are committed; re-run only to add/refresh scenarios.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "data")
COLS, ROWS = 53, 19
SOCK = "cztermcap"

C_SRC = r'''#include <stdio.h>

/* Cardputer terminal test file */
int main(int argc, char **argv)
{
    for (int i = 0; i < argc; i++)
        printf("arg %d: %s\n", i, argv[i]);
    return 0;
}
'''

TEXT = "\n".join("%3d the quick brown fox jumps over the lazy dog" % i for i in range(1, 80)) + "\n"


def htop_like():
    """A crafted htop-style frame: alt screen, meters with 256 colours,
    reverse-video header, DEC line drawing, partial updates."""
    out = []
    w = out.append
    w("\x1b[?1049h\x1b[22;0;0t\x1b[1;19r\x1b(B\x1b[m\x1b[4l\x1b[?7h\x1b[?1h\x1b=\x1b[?25l\x1b[39;49m\x1b[H\x1b[2J")
    for i, pct in enumerate([37, 82, 5, 61]):
        bar = int(pct * 40 / 100)
        w("\x1b[%d;1H\x1b[36m%2d\x1b[39m\x1b[1m[" % (i + 1, i))
        w("\x1b[32m" + "|" * (bar // 2) + "\x1b[31m" + "|" * (bar - bar // 2))
        w("\x1b[39m" + " " * (40 - bar) + "\x1b[38;5;244m%3d%%\x1b[39m]" % pct + "\x1b[m")
    w("\x1b[5;1H\x1b[1mMem\x1b[m[\x1b[38;5;34m||||||||||\x1b[38;5;33m||||\x1b[38;5;178m|||\x1b[39m"
      "\x1b[29X\x1b[5;45H\x1b[1m412M/1.9G\x1b[m]")
    w("\x1b[6;1H\x1b[1mSwp\x1b[m[\x1b[46X\x1b[6;48H\x1b[1m0K/0K\x1b[m]")
    w("\x1b[7;1HTasks: \x1b[1m42\x1b[m, \x1b[32m118 thr\x1b[m; \x1b[1;32m1\x1b[m running\x1b[K")
    w("\x1b[8;1HLoad average: \x1b[1m0.42 \x1b[m0.31 \x1b[38;2;128;128;128m0.20\x1b[m\x1b[K")
    w("\x1b[9;1H\x1b[30;42m  PID USER      PRI  NI  VIRT   RES S CPU% MEM%   \x1b[K\x1b[m")
    procs = [(1, "root", 20, 0, "164M", "11M", "S", 0.0, 0.6),
             (412, "pi", 20, 0, "12M", "3M", "R", 12.5, 0.2),
             (77, "daemon", 20, 0, "8M", "1M", "S", 0.0, 0.1),
             (1203, "pi", 39, 19, "1.2G", "220M", "S", 3.1, 11.0)]
    for n, (pid, user, pri, ni, virt, res, st, cpu, mem) in enumerate(procs):
        row = 10 + n
        sel = n == 1
        w("\x1b[%d;1H" % row)
        if sel:
            w("\x1b[30;46m")
        w("%5d %-9s %3d %3d %5s %5s " % (pid, user, pri, ni, virt, res))
        if not sel:
            w("\x1b[1;32m" if st == "R" else "")
        w(st + ("\x1b[m" if not sel else "") + " %4.1f %4.1f" % (cpu, mem))
        w("\x1b[K\x1b[m")
    # tree drawn with the DEC special graphics set
    w("\x1b[14;1H\x1b(0tqq\x1b(B sshd \x1b(0x\x1b(B\x1b[15;1H\x1b(0mqq\x1b(B bash")
    # function key bar at the bottom
    w("\x1b[19;1H")
    for k, lab in [("F1", "Help"), ("F2", "Setup"), ("F3", "Search"), ("F5", "Tree"), ("F9", "Kill"), ("F10", "Quit")]:
        w("\x1b[m%s\x1b[30;46m%-6s" % (k, lab))
    w("\x1b[m")
    # second frame: partial update (meter changes, scroll region scroll of the process list)
    frame2 = []
    f = frame2.append
    f("\x1b[2;4H\x1b[32m||||||\x1b[31m|||\x1b[39m\x1b[30X\x1b[2;45H\x1b[38;5;244m 22%\x1b[39m")
    f("\x1b[10;18r\x1b[18;1H\n\x1b[18;1H 2001 pi         20   0  5.1M  2.0M \x1b[1;32mR\x1b[m  0.7  0.1\x1b[K")
    f("\x1b[1;19r\x1b[11;1H\x1b[2M\x1b[10;1H\x1b[1L\x1b[10;1H    9 root       20   0     0     0 S  0.0  0.0")
    f("\x1b[19;1H\x1b[4@")
    return "".join(out), "".join(frame2)


def tmux(*args, check=True):
    return subprocess.run(["tmux", "-L", SOCK] + list(args), stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, check=check)


class Session:
    def __init__(self, name, cmd, cwd):
        self.name = name
        self.raw = os.path.join(DATA, name + ".raw")
        self.screens = []
        if os.path.exists(self.raw):
            os.remove(self.raw)
        conf = os.path.join(cwd, "tmux.conf")
        with open(conf, "w") as f:
            f.write("set -g default-terminal xterm-256color\nset -g status off\n"
                    "set -g escape-time 0\nset -g history-limit 0\n")
        tmux("kill-server", check=False)
        with open(os.path.join(cwd, "inner.sh"), "w") as f:
            f.write("export PATH=/usr/bin:/bin TERM=xterm-256color LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 "
                    "HOME=%s\ncd %s\n%s\n" % (cwd, cwd, cmd))
        with open(os.path.join(cwd, "outer.sh"), "w") as f:
            f.write("sleep 0.6\nenv -i /bin/sh %s/inner.sh\nsleep 30\n" % cwd)
        tmux("-f", conf, "new-session", "-d", "-x", str(COLS), "-y", str(ROWS), "-s", "cap", "-c", cwd,
             "/bin/sh %s/outer.sh" % cwd)
        tmux("pipe-pane", "-o", "-t", "cap", "cat >> '%s'" % self.raw)
        time.sleep(0.4)

    def keys(self, *k, delay=0.4):
        for x in k:
            tmux("send-keys", "-t", "cap", x)
            time.sleep(0.05)
        time.sleep(delay)

    def literal(self, s, delay=0.4):
        tmux("send-keys", "-t", "cap", "-l", s)
        time.sleep(delay)

    def checkpoint(self, wait=1.0):
        time.sleep(wait)
        text = tmux("capture-pane", "-p", "-t", "cap").stdout.split("\n")
        cur = tmux("display", "-p", "-t", "cap", "#{cursor_x} #{cursor_y}").stdout.split()
        size = os.path.getsize(self.raw) if os.path.exists(self.raw) else 0
        lines = (text + [""] * ROWS)[:ROWS]
        self.screens.append((size, int(cur[0]), int(cur[1]), lines))

    def close(self):
        tmux("kill-server", check=False)
        with open(os.path.join(DATA, self.name + ".screens"), "w") as f:
            for size, cx, cy, lines in self.screens:
                f.write("@ %d %d %d\n" % (size, cx, cy))
                for l in lines:
                    f.write(l.rstrip() + "\n")
        print("%-10s %6d bytes, %d checkpoints" % (self.name, self.screens[-1][0], len(self.screens)))


def scenario_vim(cwd):
    s = Session("vim", "vim -u NONE -N -i NONE -c 'syntax on' -c 'set number laststatus=2 ruler' test.c", cwd)
    s.checkpoint(1.5)
    s.keys("j", "j", "j", "o")
    s.literal("    /* inserted by the test, a long line that wraps around the edge */")
    s.keys("Escape")
    s.checkpoint()
    s.keys("G", "d", "d", "g", "g")
    s.checkpoint()
    s.literal(":q!")
    s.keys("Enter")
    s.checkpoint()
    s.close()


def scenario_vimscroll(cwd):
    s = Session("vimscroll", "vim -u NONE -N -i NONE -c 'set number' text.txt", cwd)
    s.checkpoint(1.5)
    s.keys("C-d", "C-d")
    s.checkpoint()
    s.keys("C-u")
    s.checkpoint()
    s.keys("C-e", "C-e", "C-y")
    s.checkpoint()
    s.literal(":split")
    s.keys("Enter")
    s.keys("C-f")
    s.checkpoint()
    s.literal(":set nowrap nonumber")
    s.keys("Enter")
    s.literal("40zl")
    s.checkpoint()
    s.literal(":qa!")
    s.keys("Enter")
    s.checkpoint()
    s.close()


def scenario_less(cwd):
    s = Session("less", "less -R text.txt", cwd)
    s.checkpoint(1.0)
    s.keys("Space")
    s.checkpoint()
    s.keys("k", "k", "k")
    s.checkpoint()
    s.literal("/fox 4")
    s.keys("Enter")
    s.checkpoint()
    s.keys("q")
    s.checkpoint()
    s.close()


def scenario_nano(cwd):
    s = Session("nano", "nano text.txt", cwd)
    s.checkpoint(1.5)
    s.keys("Down", "Down", "End")
    s.literal(" EDITED")
    s.checkpoint()
    s.keys("C-v")
    s.checkpoint()
    s.keys("C-x")
    s.checkpoint()
    s.keys("n")
    s.checkpoint()
    s.close()


def scenario_bash(cwd):
    s = Session("bash", "PS1='\\[\\e[1;32m\\]pi@cz\\[\\e[0m\\]:\\[\\e[1;34m\\]~\\[\\e[0m\\]\\$ ' bash --norc --noprofile -i", cwd)
    s.checkpoint(1.0)
    s.literal("echo the quick brown fox jumps over the lazy dog and keeps running far away")
    s.checkpoint()
    s.keys("C-a")
    s.keys("Right", "Right", "Right", "Right")
    s.literal("X")
    s.keys("End")
    s.literal(" again")
    s.checkpoint()
    s.keys("Enter")
    s.literal("printf '\\e[31mred\\e[0m \\e[1;44m bold-on-blue \\e[0m\\e[38;5;208m orange\\e[0m\\n'")
    s.keys("Enter")
    s.literal("seq 1 30")
    s.keys("Enter")
    s.checkpoint()
    s.literal("CLICOLOR_FORCE=1 ls -G -F /usr/share | head -12")
    s.keys("Enter")
    s.checkpoint()
    s.literal("clear")
    s.keys("Enter")
    s.checkpoint()
    s.literal("exit")
    s.keys("Enter")
    s.close()


def scenario_htop(cwd):
    f1, f2 = htop_like()
    with open(os.path.join(cwd, "f1.txt"), "w") as f:
        f.write(f1)
    with open(os.path.join(cwd, "f2.txt"), "w") as f:
        f.write(f2)
    s = Session("htop", "cat f1.txt; sleep 1.5; cat f2.txt; sleep 1.5; printf '\\033[?1049l'", cwd)
    s.checkpoint(1.2)
    s.checkpoint(1.5)
    s.checkpoint(1.8)
    s.close()


SCENARIOS = {"vim": scenario_vim, "vimscroll": scenario_vimscroll, "less": scenario_less, "nano": scenario_nano,
             "bash": scenario_bash, "htop": scenario_htop}


def main():
    if not shutil.which("tmux"):
        sys.exit("tmux not found")
    os.makedirs(DATA, exist_ok=True)
    names = sys.argv[1:] or list(SCENARIOS)
    for n in names:
        cwd = tempfile.mkdtemp(prefix="czcap")
        with open(os.path.join(cwd, "test.c"), "w") as f:
            f.write(C_SRC)
        with open(os.path.join(cwd, "text.txt"), "w") as f:
            f.write(TEXT)
        os.makedirs(os.path.join(cwd, "subdir"))
        os.symlink("text.txt", os.path.join(cwd, "link"))
        os.chmod(os.path.join(cwd, "test.c"), 0o755)
        try:
            SCENARIOS[n](cwd)
        finally:
            tmux("kill-server", check=False)
            shutil.rmtree(cwd, ignore_errors=True)


if __name__ == "__main__":
    main()
