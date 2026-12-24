#!/usr/bin/env python3
"""The table of tests/device/passbench.czb: python3 tests/device/passbench.py LOG [LOG ...]

LOG is the log.txt that `czterm.py batch --out DIR` wrote.  With several logs
(a kernel before a change, one after it) the tables come one after the other
and the last lines compare the first with each of the others.

  frame, pass, rest   the sketch's own clock (passbench.c), microseconds
  bin + render        the V3D's own time for the passes of one frame (tgl run)
  CPU                 what all threads ran for one frame of the phase: the
                      difference of two `ps`, less the run before it.  1 ms of
                      resolution over about 100 frames: +-20 us a frame.
"""
import json
import re
import sys


def read(path):
    """[(frames, cpu_ms, report)] for every `tgl run`, and the bench lines."""
    runs, bench, version = [], {}, ""
    cmd, out, cpu_before = None, [], None

    def cpu(lines):                     # ps: # NAME STATE PRI PID CPU(ms) STACK
        total = 0
        for line in lines:
            m = re.match(r"\s*\d+\s+(\S+)\s+\S+\s+-?\d+\s+-?\d+\s+(\d+)\s+\d+/\d+", line)
            if m and not m.group(1).startswith("idle"):
                total += int(m.group(2))
        return total

    def close():
        nonlocal cpu_before, version
        if cmd is None:
            return
        if cmd == "ps":
            now = cpu(out)
            if runs and runs[-1][1] is None:
                runs[-1][1] = now - cpu_before
            cpu_before = now
        elif cmd == "version":
            version = " ".join(out).strip()
        elif cmd.startswith("tgl run"):
            report = {}
            for line in out:
                if line.startswith("{"):
                    try:
                        report = json.loads(line)
                    except ValueError:
                        pass
            for m in re.finditer(r"bench (\d+): frame (\d+) us, (\d+) passes of (\d+) us, rest (-?\d+) us; ([^\n]*)", report.get("output", "")):
                bench[int(m.group(1))] = (int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)), m.group(6))
            runs.append([int(cmd.split("--frames")[1]), None, report])

    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if line.startswith("$ "):
            close()
            cmd, out = re.sub(r"\s+\[status .*$", "", line[2:]).strip(), []
        elif line.startswith("  | "):
            out.append(line[4:])
    close()
    return version, runs, bench


def table(path):
    version, runs, bench = read(path)
    print(f"{path}: {version}")
    print(f"{'phase':<52}{'frame':>7}{'passes':>12}{'rest':>7}{'bin+render':>11}{'CPU':>7}   (us a frame; a pass: us each)")
    rows, last_frames, last_cpu = {}, 0, 0
    ends = {r[0]: r for r in runs}
    if 1 in ends and ends[1][1] is not None:                # setup() and one frame
        last_frames, last_cpu = 1, ends[1][1]
        print(f"   setup() and the first frame: {last_cpu} ms of CPU")
    total = 0
    frames_of = [100, 100, 100, 100, 100, 100, 100, 100, 100, 40, 20]      # passbench.c
    for i, n in enumerate(frames_of):
        total += n
        if i not in bench:
            continue
        frame, many, each, rest, name = bench[i]
        v3d = cpu = None
        r = ends.get(total)
        if r:
            if "bin_us" in r[2]:
                v3d = r[2]["bin_us"] + r[2]["render_us"]
            if r[1] is not None and last_frames == max(total - n, 1):      # the run before it ended with the phase before
                cpu = (r[1] - last_cpu) * 1000 // (total - last_frames)
        if r and r[1] is not None:
            last_frames, last_cpu = total, r[1]
        rows[i] = (frame, many, each, rest, v3d, cpu)
        show = lambda v: f"{v}" if v is not None else "-"
        print(f"{i:>2} {name:<49}{frame:>7}{many:>5} x{each:>5}{rest:>7}{show(v3d):>11}{show(cpu):>7}")
    return rows


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    all_rows = [table(p) for p in sys.argv[1:]]
    for k, rows in enumerate(all_rows[1:], 1):
        print(f"{sys.argv[k + 1]} less {sys.argv[1]}, us: frame, a pass, rest, CPU a frame")
        for i in sorted(rows):
            a, b = all_rows[0].get(i), rows[i]
            if not a:
                continue
            d = lambda x, y: f"{y - x:+d}" if x is not None and y is not None else "-"
            print(f"{i:>2}{d(a[0], b[0]):>8}{d(a[2], b[2]):>8}{d(a[3], b[3]):>8}{d(a[5], b[5]):>8}")


if __name__ == "__main__":
    main()
