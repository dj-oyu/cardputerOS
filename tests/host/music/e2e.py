#!/usr/bin/env python3
"""End-to-end music tests in QEMU (czrun + SD image + serial shell).

  python3 tests/host/music/e2e.py [-k build/music/kernel8.img]

1. playback: an SD image with /music/e2e/{wav,flac,mp3,ogg,mp2} test vectors
   (44.1 kHz stereo, from tests/host/music/gen.py) is played with the serial
   command `play /sd/music/e2e` while czrun records the PV audio ring.  The
   recording must contain every track back to back (gapless): WAV and FLAC
   bit exact, MP3/MP2/Vorbis >= 60/60/40 dB SNR against ffmpeg's decode.
2. transport: pause/resume, np, next, prev, seek, shuffle, stop and the global
   media keys (PLAYPAUSE / NEXTSONG / PREVIOUSSONG) at real-time pace; the
   serial log must show the expected states in order.
3. UI (kernels with the GUI): the `music` command opens the app, keys drive the
   browser / now-playing screens, screenshots go to build/music/e2e/ui_*.png.
"""
import argparse
import array
import math
import os
import re
import shutil
import subprocess
import sys
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
OUT = os.path.join(ROOT, 'build', 'music', 'e2e')
VEC = os.path.join(ROOT, 'build', 'music', 'host', 'vectors')

TRACKS = [  # (vector, name on the card, exact?, min SNR)
    ('wav_s16_44k.wav', '1 wave.wav', True, 0),
    ('flac_16_44k.flac', '2 flac.flac', True, 0),
    ('mp3_cbr_44k.mp3', '3 mp3.mp3', False, 60),
    ('ogg_44k.ogg', '4 vorbis.ogg', False, 40),
    ('mp2_44k.mp2', '5 mp2.mp2', False, 60),
]


def run(cmd, **kw):
    return subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)


def load_ref(name):
    a = array.array('h')
    with open(os.path.join(VEC, name.rsplit('.', 1)[0] + '.ref'), 'rb') as f:
        a.frombytes(f.read())
    return a


def make_image(kernel):
    if not os.path.exists(os.path.join(VEC, 'cases.txt')):
        r = run([sys.executable, os.path.join(HERE, 'gen.py'), VEC])
        if r.returncode:
            sys.exit(r.stdout)
    files = os.path.join(OUT, 'files')
    shutil.rmtree(files, ignore_errors=True)
    os.makedirs(files)
    for src, dst, _, _ in TRACKS:
        shutil.copy(os.path.join(VEC, src), os.path.join(files, dst))
    # UI test track: long title (marquee) and Japanese artist (font fallback)
    ui = os.path.join(OUT, 'ui')
    shutil.rmtree(ui, ignore_errors=True)
    os.makedirs(ui)
    r = run(['ffmpeg', '-y', '-v', 'error', '-i', os.path.join(VEC, 'wav_s16_44k.wav'), '-filter_complex',
             'aloop=loop=7:size=110250', '-c:a', 'libmp3lame', '-b:a', '160k', '-map_metadata', '-1',
             '-metadata', 'title=A Very Long Song Title That Has To Scroll Across The Screen',
             '-metadata', 'artist=\u30ab\u30fc\u30c9\u30d4\u30e5\u30fc\u30bf\u30fc', '-metadata', 'album=Long Titles Vol. 2',
             os.path.join(ui, 'Long title.mp3')])
    if r.returncode:
        sys.exit('ffmpeg failed: ' + r.stdout)
    img = os.path.join(OUT, 'sd.img')
    r = run([sys.executable, 'tools/mkimage.py', '--emu', '-B', OUT, '-k', kernel, '--no-firmware', '-o', img,
             '--extra', files + '=/music/e2e', '--extra', ui + '=/music/ui'])
    if r.returncode:
        sys.exit('mkimage failed:\n' + r.stdout)
    return img


def serial(text):
    """czrun 'serial' commands in small chunks: the PL011 RX FIFO is 16 bytes."""
    parts, i = [], 0
    while i < len(text):
        j = min(i + 8, len(text))
        # czrun strips the argument: never cut next to a space
        while j < len(text) and (text[j - 1] == ' ' or text[j] == ' '):
            j += 1
        parts.append(text[i:j])
        i = j
    return '; sleep 0.05; '.join('serial ' + p for p in parts)


def has_ui(kernel):
    elf = kernel[:-4] + '.elf' if kernel.endswith('.img') else kernel
    r = run(['aarch64-elf-nm', elf])
    return ' T cz_ui_get_event' in r.stdout and ' T cz_input_get' in r.stdout


def czrun(kernel, img, script, audio=None, fast=False, timeout=60):
    cmd = [sys.executable, 'tools/emu/czrun.py', '-k', kernel, '--sd', img, '--timeout', str(timeout), '--run', script]
    if audio:
        cmd += ['--audio', audio]
    if fast:
        cmd += ['--audio-fast']
    r = run(cmd, timeout=timeout + 60)
    return r.returncode, r.stdout


def snr(rec, ref, off, start, n):
    """SNR of rec[off+i] vs ref[i] (interleaved stereo, frames start..start+n)."""
    s = e = 0
    for i in range(2 * start, 2 * (start + n)):
        j = 2 * off + i
        if j < 0 or j >= len(rec):
            e += ref[i] * ref[i]
            s += ref[i] * ref[i]
            continue
        x = ref[i]
        d = rec[j] - x
        s += x * x
        e += d * d
    return 200.0 if e == 0 else 10 * math.log10(max(s, 1) / e)


def read_wav(path):
    w = wave.open(path)
    a = array.array('h')
    a.frombytes(w.readframes(w.getnframes()))
    return a


def music_ref(name):
    """Decoded reference of a track of tools/gen_music.py (WAV/FLAC: exact)."""
    path = os.path.join(ROOT, 'tools', 'cache', 'music', name)
    if name.endswith('.wav'):
        return read_wav(path)
    a = array.array('h')
    a.frombytes(subprocess.run(['ffmpeg', '-v', 'error', '-i', path, '-f', 's16le', '-ac', '2', '-'],
                               stdout=subprocess.PIPE, check=True).stdout)
    return a


def match_len(rec, p, ref, start):
    """Frames for which rec[p..] equals ref[start..] exactly."""
    n, lim = 0, min(len(rec) // 2 - p, len(ref) // 2 - start)
    step = 4096
    while step:                                  # galloping compare
        while n + step <= lim and rec[2 * (p + n):2 * (p + n + step)] == ref[2 * (start + n):2 * (start + n + step)]:
            n += step
        step //= 2
    return n


def check_segments(rec, segs):
    """rec must be exactly the concatenation of the expected segments
    [(label, ref, start_frame, min_frames)]; returns (ok, [lengths])."""
    p, ok, lens = 0, True, []
    for label, ref, start, min_frames in segs:
        n = match_len(rec, p, ref, start)
        good = n >= min_frames
        print('    %s segment %-28s rec %7d..%7d  %6.3f s' % ('ok  ' if good else 'FAIL', label, p, p + n, n / 44100))
        ok &= good
        lens.append(n)
        p += n
    rest = len(rec) // 2 - p
    print('    %s %d frames after the last segment' % ('ok  ' if rest == 0 else 'FAIL', rest))
    return ok and rest == 0, lens


def test_playback(kernel, img):
    print('== e2e playback (gapless playlist, recorded audio vs reference)')
    wav_path = os.path.join(OUT, 'playback.wav')
    rc, log = czrun(kernel, img, 'wait boot complete; sleep 0.3; ' + serial('play /sd/music/e2e\\n') +
                    '; wait end of queue; sleep 0.5', audio=wav_path, fast=True, timeout=90)
    with open(os.path.join(OUT, 'playback.log'), 'w') as f:
        f.write(log)
    ok = rc == 0
    for line in log.splitlines():
        if 'player:' in line:
            print('   ', line.strip())
    if not os.path.exists(wav_path):
        print('FAIL: no audio recorded')
        return False
    w = wave.open(wav_path)
    if (w.getnchannels(), w.getframerate(), w.getsampwidth()) != (2, 44100, 2):
        print('FAIL: recording format', w.getnchannels(), w.getframerate(), w.getsampwidth())
        return False
    rec = array.array('h')
    rec.frombytes(w.readframes(w.getnframes()))
    print('    recorded %d frames (%.2f s)' % (len(rec) // 2, len(rec) / 2 / 44100))
    # locate track 1 exactly (first 64 non-silent samples)
    ref0 = load_ref(TRACKS[0][0])
    k = next(i for i, v in enumerate(ref0) if v) & ~1
    pos = rec.tobytes().find(ref0[k:k + 64].tobytes())
    if pos < 0 or pos % 4:
        print('FAIL: track 1 not found in the recording')
        return False
    pos = pos // 4 - k // 2
    for src, dst, exact, min_snr in TRACKS:
        ref = load_ref(src)
        n = len(ref) // 2
        # local alignment search (lossy decoders: +-64 frames)
        best, boff = -1e9, pos
        for d in ([0] if exact else range(-64, 65)):
            v = snr(rec, ref, pos + d, min(4096, n // 4), 2048)
            if v > best:
                best, boff = v, pos + d
        full = snr(rec, ref, boff, 0, n)
        good = (full >= 199.0) if exact else (full >= min_snr)
        print('    %-14s at frame %7d (expected %7d): %s SNR %.1f dB  %s' %
              (dst, boff, pos, 'bit exact,' if full >= 199 else '', full, 'ok' if good else 'FAIL'))
        ok &= good and abs(boff - pos) <= 64
        pos = boff + n
    tail = rec[2 * pos:]
    print('    trailing frames after the last track: %d' % (len(tail) // 2))
    return ok


def test_transport(kernel, img):
    keys = has_ui(kernel)
    print('== e2e transport (serial commands%s, real time)' % (' + media keys' if keys else '; no UI: media keys skipped'))
    steps = [
        'wait boot complete', 'sleep 0.3',
        serial('play -n /sd/music\\n'), 'sleep 1.5',
        serial('pause\\n'), 'sleep 0.4',
        serial('np\\n'), 'sleep 0.3', serial('audio\\n'), 'sleep 0.7',
        serial('np\\n'), 'sleep 0.3',
        serial('pause\\n'), 'sleep 0.4',
        serial('next\\n'), 'sleep 0.6',
        serial('seek 5\\n'), 'sleep 0.3',
        serial('np\\n'), 'sleep 0.3',
        serial('prev\\n'), 'sleep 0.4',
        serial('np\\n'), 'sleep 0.3',
        serial('prev\\n'), 'sleep 0.6',
    ]
    expect = [
        r'play \[1/4\] /sd/music/01-arpeggio\.wav',
        r'\npaused',
        r'\[paused\] 1/4  0:0(\d)',
        r'stream +open [^\n]*paused()',      # cz_audio_pause holds the device
        r'\[paused\] 1/4  0:0(\d)',
        r'\nplaying',
        r'play \[2/4\] /sd/music/02-chords\.flac',
        r'\[playing\] 2/4  0:0[56]',
        r'\[playing\] 2/4  0:00',          # prev after > 3 s restarts the track
        r'play \[1/4\]',                    # prev within 3 s goes back
    ]
    if keys:
        steps += ['key NEXTSONG', 'sleep 0.6', 'key PLAYPAUSE', 'sleep 0.4', serial('np\\n'), 'sleep 0.3',
                  'key PLAYPAUSE', 'sleep 0.4', 'key PREVIOUSSONG', 'sleep 0.4', 'key PREVIOUSSONG', 'sleep 0.6']
        # NEXTSONG -> 2, PLAYPAUSE pause/resume, PREVIOUSSONG (< 3 s in) -> 1, again -> 1 (start of queue)
        expect += [r'play \[2/4\]', r'\[paused\] 2/4', r'play \[1/4\]', r'play \[1/4\]']
    steps += [
        serial('shuffle on\\n'), 'sleep 0.3',
        serial('repeat on\\n'), 'sleep 0.3',
        serial('queue\\n'), 'sleep 0.3',
        serial('stop\\n'), 'sleep 0.6',
        serial('np\\n'), 'sleep 0.3',
        serial('shuffle off\\n'), 'sleep 0.2', serial('repeat off\\n'), 'sleep 0.3',
    ]
    expect += [r'shuffle on', r'repeat on', r'4 tracks, shuffle, repeat', r'\[stopped\]']
    wav_path = os.path.join(OUT, 'transport.wav')
    rc, log = czrun(kernel, img, '; '.join(steps), audio=wav_path, timeout=90)
    with open(os.path.join(OUT, 'transport.log'), 'w') as f:
        f.write(log)
    pos, ok, caps = 0, rc == 0, []
    for e in expect:
        m = re.compile(e).search(log, pos)
        if not m:
            print('    FAIL: missing (in order) /%s/' % e)
            ok = False
            continue
        print('    ok  /%s/' % e)
        caps.append(m.groups())
        pos = m.end()
    if ok and caps[2] != caps[4]:
        print('    FAIL: position moved while paused', caps[2], caps[4])
        ok = False
    # the recording (real time) must be exact pieces of the tracks: nothing lost
    # or repeated across pause/resume, seeks and skips land sample exact
    r1, r2 = music_ref('01-arpeggio.wav'), music_ref('02-chords.flac')
    s = 44100 // 5
    segs = [('1 (pause/resume)', r1, 0, 44100 * 3 // 2), ('next -> 2', r2, 0, s),
            ('seek 5 s', r2, 5 * 44100, s), ('prev: restart 2', r2, 0, s), ('prev -> 1', r1, 0, s)]
    if keys:
        segs += [('NEXTSONG -> 2 (pause/resume)', r2, 0, s), ('PREVIOUSSONG -> 1', r1, 0, s),
                 ('PREVIOUSSONG -> 1', r1, 0, s)]
    seg_ok, _ = check_segments(read_wav(wav_path), segs)
    return ok and seg_ok


def test_latency(kernel, img):
    """Old-track audio heard after a skip (real-time audio clock)."""
    print('== e2e skip latency (cz_audio_flush)')
    wav_path = os.path.join(OUT, 'latency.wav')
    steps = ['wait boot complete', 'sleep 0.3', serial('play -n /sd/music\\n'), 'sleep 1.5',
             serial('next\\n'), 'sleep 1.0', serial('stop\\n'), 'sleep 0.5']
    rc, log = czrun(kernel, img, '; '.join(steps), audio=wav_path, timeout=40)
    t = [float(m.group(1)) for m in re.finditer(r'\[\s*([\d.]+)\] I player: play \[', log)]
    if rc or len(t) != 2:
        print('    FAIL: run (rc %d, %d loads)' % (rc, len(t)))
        return False
    ok, lens = check_segments(read_wav(wav_path), [('1', music_ref('01-arpeggio.wav'), 0, 44100),
                                                   ('next -> 2', music_ref('02-chords.flac'), 0, 44100 // 2)])
    # audio clock: czrun starts with a 50 ms burst; without a flush ~75-100 ms more
    lag = (lens[0] / 44100 - (t[1] - t[0])) * 1000
    good = lag < 60
    print('    %s track-1 audio after the skip: %.0f ms (incl. ~50 ms czrun start burst; < 60)' %
          ('ok  ' if good else 'FAIL', lag))
    return ok and good


def test_ui(kernel, img):
    """Drive the Music app with keys, save screenshots (inspect them!) and check
    the player state through the serial console."""
    print('== e2e UI (Music app, screenshots in %s)' % OUT)
    shot = lambda n: 'shot ' + os.path.join(OUT, 'ui_%s.png' % n)
    steps = [
        'wait boot complete', 'sleep 1.0',
        serial('music\\n'), 'sleep 1.0', shot('browser'),
        'key DOWN', 'key RIGHT', 'sleep 0.5', shot('folder'),          # into e2e/
        'key ESC', 'sleep 0.4', 'key DOWN', 'key ENTER', 'sleep 0.4',  # back, into ui/
        'key DOWN', 'key ENTER', 'sleep 2.0', shot('now'),             # play "Long title"
        'sleep 2.5', shot('now_scrolled'),
        'key SPACE', 'sleep 0.6', shot('paused'),
        serial('np\\n'), 'sleep 0.3',
        'key SPACE', 'sleep 0.3', 'key RIGHT', 'sleep 0.4',           # resume, seek +10 s
        serial('np\\n'), 'sleep 0.3',
        'key TAB', 'sleep 0.6', shot('browser_mini'),
        'key ESC', 'sleep 0.3', 'key ESC', 'sleep 0.3', 'key ESC', 'sleep 0.6', shot('after_quit'),
        serial('np\\n'), 'sleep 0.3',
        serial('stop\\n'), 'sleep 0.3',
    ]
    rc, log = czrun(kernel, img, '; '.join(steps), timeout=90)
    with open(os.path.join(OUT, 'ui.log'), 'w') as f:
        f.write(log)
    expect = [r'app music started', r'play \[1/1\] /sd/music/ui/Long title\.mp3',
              r'\[paused\] 1/1  0:0[2-5]', r'\[playing\] 1/1  0:1[2-6]',
              r'app music exited', r'\[playing\] 1/1']
    pos, ok = 0, rc == 0
    for e in expect:
        m = re.compile(e).search(log, pos)
        if not m:
            print('    FAIL: missing (in order) /%s/' % e)
            ok = False
            continue
        print('    ok  /%s/' % e)
        pos = m.end()
    for n in ('browser', 'folder', 'now', 'now_scrolled', 'paused', 'browser_mini', 'after_quit'):
        p = os.path.join(OUT, 'ui_%s.png' % n)
        if not os.path.exists(p):
            print('    FAIL: screenshot %s missing' % n)
            ok = False
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-k', '--kernel', default='build/music/kernel8.img')
    args = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    img = make_image(args.kernel)
    ok = test_playback(args.kernel, img)
    ok &= test_transport(args.kernel, img)
    ok &= test_latency(args.kernel, img)
    if has_ui(args.kernel):
        ok &= test_ui(args.kernel, img)
    print('MUSIC E2E: %s' % ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
