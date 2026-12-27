"""Audio streams, mixing, gapless playback across formats, ALAC: measured in the recorded output."""
import array
import math
import os
import random
import re
import shutil
import subprocess
import time
import wave

from czlib import test, check, Skip
from test_shell import shell_session


def write_wav(path, rate, ch, samples):
    with wave.open(path, "wb") as w:
        w.setnchannels(ch)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(array.array("h", samples).tobytes())


def read_wav(path):
    """(rate, channels, left channel, right channel)"""
    with wave.open(path, "rb") as w:
        a = array.array("h", w.readframes(w.getnframes()))
        ch = w.getnchannels()
        return w.getframerate(), ch, a[::ch], a[1::ch] if ch > 1 else a


def card(ctx, name, folder):
    sd = ctx.sd_image(name, no_music=True)
    r = subprocess.run(["mcopy", "-s", "-i", sd + "@@1M", folder, "::/t"], capture_output=True, text=True)
    check(r.returncode == 0, "mcopy failed: " + r.stderr)
    return sd


def fresh_dir(ctx, name):
    d = ctx.artifact(name)
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    return d


def record(ctx, name, sd, steps):
    """Runs steps(guest) in a shell session; the recording as one WAV (a change of the output's format fails)."""
    wav = ctx.artifact(f"{name}.wav")
    for f in [wav] + [f"{wav[:-4]}.{i}.wav" for i in range(1, 9)]:
        if os.path.exists(f):
            os.unlink(f)
    g = shell_session(ctx, name, sd=sd, audio=wav)
    try:
        steps(g)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    check(os.path.exists(wav), "nothing was recorded")
    check(not os.path.exists(f"{wav[:-4]}.1.wav"), "the output changed its format")
    return read_wav(wav)


def trim(x, level=0):
    a = next((i for i, v in enumerate(x) if abs(v) > level), 0)
    b = next((i for i in range(len(x) - 1, -1, -1) if abs(x[i]) > level), -1)
    return a, b + 1


def fit(x, rate, freqs):
    """Least squares fit of sines at freqs; returns ([(amplitude, phase)], the residual)."""
    n = len(x)
    basis = []
    for f in freqs:
        w = 2 * math.pi * f / rate
        basis.append([math.sin(w * i) for i in range(n)])
        basis.append([math.cos(w * i) for i in range(n)])
    m = len(basis)
    a = [[sum(p * q for p, q in zip(basis[i], basis[j])) for j in range(m)] +
         [sum(p * q for p, q in zip(basis[i], x))] for i in range(m)]
    for i in range(m):
        for j in range(i + 1, m):
            k = a[j][i] / a[i][i]
            a[j] = [q - k * p for p, q in zip(a[i], a[j])]
    c = [0.0] * m
    for i in range(m - 1, -1, -1):
        c[i] = (a[i][m] - sum(a[i][j] * c[j] for j in range(i + 1, m))) / a[i][i]
    res = [v - sum(c[j] * basis[j][i] for j in range(m)) for i, v in enumerate(x)]
    return [(math.hypot(c[2 * i], c[2 * i + 1]), math.atan2(c[2 * i + 1], c[2 * i])) for i in range(len(freqs))], res


def level(x, rate, f):
    """Amplitude of the sine at f in x (Hann window)."""
    n = len(x)
    w = 2 * math.pi * f / rate
    h = [0.5 - 0.5 * math.cos(2 * math.pi * i / n) for i in range(n)]
    s = sum(v * k * math.sin(w * i) for i, (v, k) in enumerate(zip(x, h)))
    c = sum(v * k * math.cos(w * i) for i, (v, k) in enumerate(zip(x, h)))
    return 4 * math.hypot(s, c) / n


@test("gapless_formats", "audio")
def gapless_formats(ctx):
    """One 440 Hz sine cut into tracks of 44.1 kHz stereo, 48 kHz stereo, 22.05 kHz mono and 44.1 kHz stereo
    comes out as one sine: the exact length, no gap, no click, the right pitch (deviation from an ideal sine)."""
    ctx.require_symbols("cz_audio_stream_format", what="audio streams")
    d = fresh_dir(ctx, "gapless")
    t0 = 0.0
    for i, (rate, ch, secs) in enumerate([(44100, 2, 1.5), (48000, 2, 1.5), (22050, 1, 1.5), (44100, 2, 0.75)]):
        n = int(rate * secs)
        write_wav(f"{d}/{i + 1}.wav", rate, ch,
                  [s for k in range(n) for s in [round(9000 * math.sin(2 * math.pi * 440 * (t0 + k / rate)))] * ch])
        t0 += secs
    rate, ch, l, r = record(ctx, "audio2-gapless", card(ctx, "audio2-gapless", d),
                            lambda g: (g.serial("play /sd/t\n"), g.wait(r"end of queue", 15), time.sleep(0.5)))
    check((rate, ch) == (44100, 2), f"recorded at {rate} Hz x{ch}")
    check(l == r, "left and right differ")
    a, b = trim(l)
    want = int(44100 * t0)
    check(abs(b - a - want) <= 4, f"{b - a} frames of sound, not {want}")
    x = l[a:b]
    [(amp, _)], res = fit(x, rate, [440])
    worst = max(range(len(res)), key=lambda i: abs(res[i]))
    snr = 10 * math.log10(amp * amp / 2 / (sum(v * v for v in res) / len(res)))
    peaks = [max(abs(v) for v in res[int(44100 * c) - 200:int(44100 * c) + 200]) for c in (1.5, 3.0, 4.5)]
    check(abs(amp - 9000) < 20, f"amplitude {amp:.0f}")
    check(snr > 65 and abs(res[worst]) < 90,
          f"SNR {snr:.1f} dB, off by {res[worst]:.0f} at {worst / 44100:.3f} s")
    return (f"{len(x)} frames ({want} expected), SNR {snr:.1f} dB, largest error at the joins "
            + ", ".join(f"{p:.0f}" for p in peaks) + " of 32768")


@test("gapless_exact", "audio")
def gapless_exact(ctx):
    """Noise cut into two WAV and (with ffmpeg) two ALAC tracks of one format plays back to back bit for bit."""
    ctx.require_symbols("cz_audio_stream_open", what="audio streams")
    d = fresh_dir(ctx, "exact")
    rnd = random.Random(5)
    # (loud first and last samples: silence is trimmed below)
    pcm = array.array("h", [4000] * 2 + [rnd.randint(-12000, 12000) for _ in range(44100 * 2 * 3)] + [4000] * 2)
    cuts = [0, 40001, 70003, 100005, len(pcm) // 2]
    alac = shutil.which("ffmpeg")
    for i in range(4):
        part = pcm[2 * cuts[i]:2 * cuts[i + 1]]
        write_wav(f"{d}/{i + 1}.wav", 44100, 2, part)
        if alac and i in (1, 2):
            subprocess.run([alac, "-v", "error", "-i", f"{d}/{i + 1}.wav", "-c:a", "alac", f"{d}/{i + 1}.m4a"], check=True)
            os.unlink(f"{d}/{i + 1}.wav")
    rate, ch, l, r = record(ctx, "audio2-exact", card(ctx, "audio2-exact", d),
                            lambda g: (g.serial("play /sd/t\n"), g.wait(r"end of queue", 15), time.sleep(0.5)))
    a, b = trim(l)
    check(l[a:b] == pcm[::2] and r[a:b] == pcm[1::2], f"{b - a} frames recorded, {len(pcm) // 2} played: not the same")
    return f"{b - a} frames bit exact over 3 joins" + (", 2 of the 4 tracks ALAC" if alac else "")


def _sine_card(ctx, name, secs, freq=440, amp=9000, rate=44100):
    d = fresh_dir(ctx, name)
    write_wav(f"{d}/1.wav", rate, 2,
              [s for k in range(int(rate * secs)) for s in [round(amp * math.sin(2 * math.pi * freq * k / rate))] * 2])
    return card(ctx, name, d)


@test("mixer", "audio")
def mixer(ctx):
    """Music (440 Hz), a second stream at another rate (1 kHz, `audio tone ... bg`) and a beep (3 kHz) at once: all
    three are in the recording, the music goes on without a gap or a click, and `audio` lists both streams."""
    ctx.require_symbols("cz_audio_stream_open", what="audio streams")
    seen = {}

    def steps(g):
        g.serial("play /sd/t\n")
        time.sleep(1.2)
        g.serial("audio tone 1000 1500 20 bg\n")
        time.sleep(0.5)
        seen["both"] = g.cmd("audio")
        g.serial("audio beep 3000 300\n")
        g.wait(r"end of queue", 15)
        time.sleep(0.5)
        seen["after"] = g.cmd("audio")

    rate, ch, l, _ = record(ctx, "audio2-mixer", _sine_card(ctx, "audio2-mixer", 5), steps)
    check(len(re.findall(r"stream +open.*playing", seen["both"])) == 2 and "music" in seen["both"] and "tone" in seen["both"],
          f"`audio` while two play: {seen['both']!r}")
    check("idle" in seen["after"] and re.search(r"power +off", seen["after"]), f"`audio` afterwards: {seen['after']!r}")
    a, b = trim(l)
    x = l[a:b]
    check(abs(len(x) - 5 * rate) <= 2, f"{len(x) / rate:.3f} s recorded, not 5")
    # where are the others?
    step = rate // 20
    on = {f: [i for i in range(0, len(x) - step, step) if level(x[i:i + step], rate, f) > 300] for f in (1000, 3000)}
    span = {f: (v[-1] - v[0] + step) / rate if v else 0 for f, v in on.items()}
    check(1.4 <= span[1000] <= 1.6, f"the 1 kHz stream sounds for {span[1000]:.2f} s, not 1.5")
    check(0.25 <= span[3000] <= 0.4, f"the beep sounds for {span[3000]:.2f} s, not 0.3")
    # the music alone, before and after, and with the 1 kHz tone: one sine from start to end
    [(amp, ph)], _ = fit(x[:rate // 2], rate, [440])
    clean, worst = 0, 0
    for i in range(0, len(x) - step, step):
        edge = any(abs(i - e) < 2 * step for v in on.values() for e in (v[0], v[-1]))
        if edge or on[3000][0] <= i <= on[3000][-1]:
            continue
        fr = [440, 1000] if i in on[1000] else [440]
        c, res = fit(x[i:i + step], rate, fr)
        dphi = (c[0][1] - ph - 2 * math.pi * 440 * i / rate + math.pi) % (2 * math.pi) - math.pi
        check(abs(c[0][0] - amp) < 60 and abs(dphi) < 0.01, f"the music at {i / rate:.2f} s: amplitude {c[0][0]:.0f}, "
              f"phase off by {dphi:.3f}")
        worst = max(worst, max(abs(v) for v in res))
        clean += 1
    check(clean > 60 and worst < 30, f"{clean} blocks, largest error {worst:.0f}")
    return (f"5.000 s of music unbroken (error <= {worst:.0f} of 32768 in {clean} blocks), "
            f"1 kHz for {span[1000]:.2f} s, beep {span[3000]:.2f} s")


@test("ducking", "audio")
def ducking(ctx):
    """A stream with CZ_AUDIO_STREAM_DUCK turns the music down by 12 dB while it plays, a stream volume of 60 %
    is -20 dB, and the gain moves without steps."""
    ctx.require_symbols("cz_audio_stream_open", what="audio streams")

    def steps(g):
        g.serial("play /sd/t\n")
        time.sleep(1.0)
        g.serial("audio tone 1000 1000 50 60 duck bg\n")
        g.wait(r"end of queue", 15)
        time.sleep(0.4)

    rate, _, l, _ = record(ctx, "audio2-duck", _sine_card(ctx, "audio2-duck", 4), steps)
    a, b = trim(l)
    x = l[a:b]
    step = rate // 20
    lv = [(level(x[i:i + step], rate, 440), level(x[i:i + step], rate, 1000)) for i in range(0, len(x) - step, step)]
    during = [m for m, t in lv if t > 1000]
    tone = max(t for _, t in lv)
    check(15 <= len(during) <= 22, f"the tone sounds in {len(during)} blocks of 50 ms, not 20")
    low, back = min(m for m, _ in lv), lv[-3][0]
    check(abs(20 * math.log10(low / 9000) + 12) < 0.5, f"music at {low:.0f} of 9000 while the tone plays")
    check(abs(back - 9000) < 60 and abs(lv[4][0] - 9000) < 60, f"music at {back:.0f} afterwards, not 9000")
    check(abs(tone - 16384 / 10) < 40, f"the tone at {tone:.0f}, not 1638 (-20 dB)")
    # no steps: the second difference of sines of this level is small, a click is not
    lim = 9000 * (2 * math.pi * 440 / rate) ** 2 + 1700 * (2 * math.pi * 1000 / rate) ** 2 + 30
    jump = max(abs(x[i + 1] - 2 * x[i] + x[i - 1]) for i in range(1, len(x) - 1))
    check(jump <= lim, f"a click: second difference {jump}, sines have at most {lim:.0f}")
    return f"music 9000 -> {low:.0f} -> {back:.0f}, tone {tone:.0f}, second difference {jump} (limit {lim:.0f})"


@test("alac", "audio")
def alac(ctx):
    """A 24 bit 48 kHz ALAC file (ffmpeg) plays: codec, length, seek, and its pitch."""
    if not shutil.which("ffmpeg"):
        raise Skip("ffmpeg not installed (makes the ALAC file)")
    d = fresh_dir(ctx, "alac")
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=f=700:r=48000:d=8", "-ac", "2", "-c:a", "alac",
                    "-sample_fmt", "s32p", "-metadata", "title=Lossless", "-metadata", "artist=Somebody", f"{d}/a.m4a"], check=True)
    seen = {}

    def steps(g):
        g.serial("play /sd/t/a.m4a\n")
        time.sleep(1.0)
        seen["np"] = g.cmd("np")
        g.serial("seek 6\n")
        g.wait(r"end of queue", 6)
        time.sleep(0.4)

    rate, _, l, _ = record(ctx, "audio2-alac", card(ctx, "audio2-alac", d), steps)
    check("Lossless - Somebody" in seen["np"] and re.search(r"alac \d+ kbps, 48000 Hz", seen["np"]) and "0:08" in seen["np"],
          f"np: {seen['np']!r}")
    x = l[rate // 4:rate // 4 + rate]
    [(amp, _)], res = fit(x, rate, [700])
    check(amp > 1000 and max(abs(v) for v in res) < 10, f"not a clean 700 Hz: amplitude {amp:.0f}")
    load = re.search(r"decode load ([\d.]+) %", seen["np"])
    return f"{rate} Hz, 700 Hz amplitude {amp:.0f}, decode load {load.group(1) if load else '?'} % (QEMU)"


@test("mixer_headphones", "bt", slow=True)
def mixer_headphones(ctx):
    """Music and a second stream to Bluetooth headphones: no bad packets, no underruns; when the headphones go,
    both go on through the speaker, and back again."""
    ctx.require_symbols("cz_audio_stream_open", "cz_bt_audio_connect", what="audio streams and Bluetooth audio")
    from test_net import _need_net, _net_session
    _need_net(ctx)
    d = fresh_dir(ctx, "bt-mixer")
    write_wav(f"{d}/1.wav", 48000, 2,
              [s for k in range(48000 * 25) for s in [round(9000 * math.sin(2 * math.pi * 440 * k / 48000))] * 2])
    wav = ctx.artifact("audio2-bt.wav")
    g = _net_session(ctx, "audio2-bt", sd=card(ctx, "audio2-bt", d), link_up=False, audio=wav)

    def both(where):
        out = g.cmd("audio")
        check(len(re.findall(r"stream +open.*playing", out)) == 2, f"not two streams {where}: {out!r}")
        m = re.search(r"underruns (\d+)", out)
        check(m and m.group(1) == "0", f"underruns {where}: {out!r}")
        return out

    try:
        g.cmd("bt on", timeout=8)
        g.cmd("bt scan 4", timeout=25, expect=r"found \d+ device")
        m = g.mark()
        g.serial("bt audio CZ Headphones\n")
        check(g.wait(r"audio output -> bluetooth", 15, start=m), f"no headphones: {g.since(m)[-400:]!r}")
        g.serial("play /sd/t\n")
        time.sleep(1)
        g.serial("audio tone 1000 20000 20 bg\n")
        time.sleep(3)
        check("bt-a2dp" in both("on the headphones"), "`audio` does not name the headphones")
        m = g.mark()
        g.cmd("bt audio off", timeout=8)
        check(g.wait(r"audio output -> local", 8, start=m), "not back on the speaker")
        time.sleep(3)
        both("on the speaker")
        m = g.mark()
        g.serial("bt audio CZ Headphones\n")
        check(g.wait(r"audio output -> bluetooth", 15, start=m), "no headphones the second time")
        time.sleep(2)
        both("on the headphones again")
        check("bad" not in g.log, "bad packets")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    rate, _, l, _ = read_wav(wav)
    a, b = trim(l)
    x = l[a + rate:a + 2 * rate]
    c, res = fit(x, rate, [440, 1000])
    check(abs(c[0][0] - 9000) < 60 and abs(c[1][0] - 6553) < 60 and max(abs(v) for v in res) < 40,
          f"on the speaker: 440 Hz {c[0][0]:.0f}, 1 kHz {c[1][0]:.0f}, rest {max(abs(v) for v in res):.0f}")
    return f"headphones -> speaker ({(b - a) / rate:.1f} s, both clean) -> headphones, no underruns"
