#!/usr/bin/env python3
"""Generate decoder test vectors for tests/host/music.

Writes into OUT (argv[1]):
  *.wav / *.flac / *.mp3 / *.mp2 / *.ogg   test inputs
  *.ref                                    expected S16LE interleaved output
  cases.txt                                one test case per line (see test_codecs.c)

Lossless formats get references computed here (bit exact expectation of our
decoders); lossy formats are referenced against ffmpeg's decoder output and
compared by SNR after alignment.  Requires ffmpeg and lame on PATH.
"""
import math
import os
import shutil
import struct
import subprocess
import sys

OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)
cases = []


def signal(sr, ch, secs=2.5, seed=1):
    """Deterministic music-like test signal, floats in [-0.9, 0.9]. Channel k
    has different content so swaps/downmix errors show up."""
    n = int(sr * secs)
    x = 12345 + seed
    out = []
    for i in range(n):
        t = i / sr
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        noise = (x / 0x7FFFFFFF - 0.5) * 0.02
        frame = []
        for c in range(ch):
            f1 = 220.0 * (c + 1) * (1 + 0.5 * t)          # rising tone
            f2 = 1000.0 + 300 * c
            env = 0.5 + 0.4 * math.sin(2 * math.pi * 0.7 * t + c)
            v = 0.45 * env * math.sin(2 * math.pi * f1 * t) + 0.3 * math.sin(2 * math.pi * f2 * t) + noise
            frame.append(max(-0.9, min(0.9, v)))
        out.append(frame)
    return out


def chunk(cid, data):
    b = cid + struct.pack('<I', len(data)) + data
    if len(data) & 1:
        b += b'\0'
    return b


def info_list(title, artist, album):
    body = b'INFO'
    for k, v in (('INAM', title), ('IART', artist), ('IPRD', album)):
        if v:
            body += chunk(k.encode(), v.encode('utf-8') + b'\0')
    return chunk(b'LIST', body)


def write_wav(path, sr, ch, fmt, bits, data, ext=False, pre=b'', post=b''):
    block = ch * bits // 8
    if ext:
        fmtc = struct.pack('<HHIIHH', 0xFFFE, ch, sr, sr * block, block, bits)
        fmtc += struct.pack('<HHI', 22, bits, 3 if ch == 2 else 4) + struct.pack('<H', fmt) + \
            b'\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71'
    else:
        fmtc = struct.pack('<HHIIHH', fmt, ch, sr, sr * block, block, bits)
    body = b'WAVE' + chunk(b'fmt ', fmtc) + pre + chunk(b'data', data) + post
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', len(body)) + body)


def cdiv(a, b):
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


def s16(v):
    return max(-32768, min(32767, int(round(v * 32767))))


def pack_ref(path, frames):
    with open(path, 'wb') as f:
        f.write(struct.pack('<%dh' % (len(frames) * len(frames[0])), *[s for fr in frames for s in fr]))


def add(name, ext, sr, ch, mode, param, title='', artist='', album=''):
    cases.append('|'.join([name, os.path.join(OUT, name + '.' + ext), os.path.join(OUT, name + '.ref'),
                           str(sr), str(ch), mode, str(param), title, artist, album]))


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def ffdecode(src, ref, ch):
    run(['ffmpeg', '-y', '-v', 'error', '-i', src, '-f', 's16le', '-ac', str(ch), '-acodec', 'pcm_s16le', ref])


# ---------------------------------------------------------------- WAV ---------
# 16-bit stereo 44.1k, LIST INFO after the data chunk, odd-sized junk chunk before
sig = signal(44100, 2)
pcm = [[s16(v) for v in fr] for fr in sig]
write_wav(os.path.join(OUT, 'wav_s16_44k.wav'), 44100, 2, 1, 16,
          struct.pack('<%dh' % (len(pcm) * 2), *[s for fr in pcm for s in fr]),
          pre=chunk(b'junk', b'abc'), post=info_list('Wave Title', 'Wave Artist', 'Wave Album'))
pack_ref(os.path.join(OUT, 'wav_s16_44k.ref'), pcm)
add('wav_s16_44k', 'wav', 44100, 2, 'exact', 0, 'Wave Title', 'Wave Artist', 'Wave Album')

# 8-bit unsigned mono 8k
sig = signal(8000, 1, seed=2)
u8 = [int(round(fr[0] * 127)) + 128 for fr in sig]
write_wav(os.path.join(OUT, 'wav_u8_8k.wav'), 8000, 1, 1, 8, bytes(u8))
pack_ref(os.path.join(OUT, 'wav_u8_8k.ref'), [[(v - 128) << 8] for v in u8])
add('wav_u8_8k', 'wav', 8000, 1, 'exact', 0, 'wav_u8_8k')

# 24-bit stereo 48k, WAVE_FORMAT_EXTENSIBLE
sig = signal(48000, 2, seed=3)
s24 = [[max(-8388608, min(8388607, int(round(v * 8388607)))) for v in fr] for fr in sig]
data = b''.join(struct.pack('<i', v)[:3] for fr in s24 for v in fr)
write_wav(os.path.join(OUT, 'wav_s24_48k.wav'), 48000, 2, 1, 24, data, ext=True)
pack_ref(os.path.join(OUT, 'wav_s24_48k.ref'), [[v >> 8 for v in fr] for fr in s24])
add('wav_s24_48k', 'wav', 48000, 2, 'exact', 0)

# 32-bit int mono 96k
sig = signal(96000, 1, secs=1.0, seed=4)
s32 = [int(round(fr[0] * 2147483647)) for fr in sig]
write_wav(os.path.join(OUT, 'wav_s32_96k.wav'), 96000, 1, 1, 32, struct.pack('<%di' % len(s32), *s32))
pack_ref(os.path.join(OUT, 'wav_s32_96k.ref'), [[v >> 16] for v in s32])
add('wav_s32_96k', 'wav', 96000, 1, 'exact', 0)

# float32 stereo 22.05k and float64 mono 16k (tolerance 1 LSB for rounding)
sig = signal(22050, 2, seed=5)
flat = [v for fr in sig for v in fr]
write_wav(os.path.join(OUT, 'wav_f32_22k.wav'), 22050, 2, 3, 32, struct.pack('<%df' % len(flat), *flat))
pack_ref(os.path.join(OUT, 'wav_f32_22k.ref'), [[max(-32768, min(32767, int(round(v * 32768)))) for v in fr] for fr in sig])
add('wav_f32_22k', 'wav', 22050, 2, 'exact', 1)

sig = signal(16000, 1, seed=6)
flat = [fr[0] for fr in sig]
write_wav(os.path.join(OUT, 'wav_f64_16k.wav'), 16000, 1, 3, 64, struct.pack('<%dd' % len(flat), *flat))
pack_ref(os.path.join(OUT, 'wav_f64_16k.ref'), [[max(-32768, min(32767, int(round(v * 32768))))] for v in flat])
add('wav_f64_16k', 'wav', 16000, 1, 'exact', 1)

# 6 channel 16-bit -> stereo downmix  L = (2*FL + C + BL) / 3
sig = signal(48000, 6, secs=1.0, seed=7)
pcm6 = [[s16(v * 0.9) for v in fr] for fr in sig]
write_wav(os.path.join(OUT, 'wav_6ch.wav'), 48000, 6, 1, 16, struct.pack('<%dh' % (len(pcm6) * 6), *[s for fr in pcm6 for s in fr]))
pack_ref(os.path.join(OUT, 'wav_6ch.ref'), [[cdiv(2 * f[0] + f[2] + f[4], 3), cdiv(2 * f[1] + f[2] + f[5], 3)] for f in pcm6])
add('wav_6ch', 'wav', 48000, 2, 'exact', 0)

# A-law / mu-law via ffmpeg (reference = ffmpeg's G.711 decoder)
src16 = os.path.join(OUT, 'wav_s16_44k.wav')
for codec in ('alaw', 'mulaw'):
    p = os.path.join(OUT, 'wav_%s.wav' % codec)
    run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-ar', '8000', '-c:a', 'pcm_' + codec, '-map_metadata', '-1', p])
    ffdecode(p, os.path.join(OUT, 'wav_%s.ref' % codec), 2)
    add('wav_' + codec, 'wav', 8000, 2, 'exact', 0)

# ---------------------------------------------------------------- FLAC --------
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-c:a', 'flac', '-map_metadata', '-1',
     '-metadata', 'title=Flac Title', '-metadata', 'artist=Flac Artist', '-metadata', 'album=Flac Album',
     os.path.join(OUT, 'flac_16_44k.flac')])
with open(os.path.join(OUT, 'wav_s16_44k.ref'), 'rb') as f, open(os.path.join(OUT, 'flac_16_44k.ref'), 'wb') as g:
    g.write(f.read())
add('flac_16_44k', 'flac', 44100, 2, 'exact', 0, 'Flac Title', 'Flac Artist', 'Flac Album')

# 24-bit mono 96k FLAC from a 24-bit WAV
sig = signal(96000, 1, secs=1.5, seed=8)
s24m = [max(-8388608, min(8388607, int(round(fr[0] * 8388607)))) for fr in sig]
tmp = os.path.join(OUT, 'src24m.wav')
write_wav(tmp, 96000, 1, 1, 24, b''.join(struct.pack('<i', v)[:3] for v in s24m))
run(['ffmpeg', '-y', '-v', 'error', '-i', tmp, '-c:a', 'flac', '-sample_fmt', 's32', '-map_metadata', '-1',
     os.path.join(OUT, 'flac_24_96k.flac')])
pack_ref(os.path.join(OUT, 'flac_24_96k.ref'), [[v >> 8] for v in s24m])
add('flac_24_96k', 'flac', 96000, 1, 'exact', 0, 'flac_24_96k')

# 6 channel FLAC -> stereo downmix (same reference as the 6ch WAV)
run(['ffmpeg', '-y', '-v', 'error', '-i', os.path.join(OUT, 'wav_6ch.wav'), '-c:a', 'flac', '-map_metadata', '-1',
     os.path.join(OUT, 'flac_6ch.flac')])
with open(os.path.join(OUT, 'wav_6ch.ref'), 'rb') as f, open(os.path.join(OUT, 'flac_6ch.ref'), 'wb') as g:
    g.write(f.read())
add('flac_6ch', 'flac', 48000, 2, 'exact', 0)

# ---------------------------------------------------------------- MP3 ---------
# CBR 128k stereo, ID3v2.3 tags, LAME Info tag (gapless delay/padding)
p = os.path.join(OUT, 'mp3_cbr_44k.mp3')
run(['lame', '--quiet', '-b', '128', '--id3v2-only', '--tt', 'Mp3 Title', '--ta', 'Mp3 Artist', '--tl', 'Mp3 Album',
     src16, p])
ffdecode(p, os.path.join(OUT, 'mp3_cbr_44k.ref'), 2)
add('mp3_cbr_44k', 'mp3', 44100, 2, 'lossy', 60, 'Mp3 Title', 'Mp3 Artist', 'Mp3 Album')

# VBR mono 22.05k (MPEG-2 Layer III), ID3v2.4 with UTF-8 non-ASCII text (ffmpeg muxer)
src22 = os.path.join(OUT, 'wav_f32_22k.wav')
p = os.path.join(OUT, 'mp3_vbr_22k.mp3')
run(['ffmpeg', '-y', '-v', 'error', '-i', src22, '-ac', '1', '-c:a', 'libmp3lame', '-q:a', '4', '-map_metadata', '-1',
     '-id3v2_version', '4', '-metadata', 'title=Café Ünïcode', '-metadata', 'artist=Ärtist', '-metadata', 'album=Albüm',
     p])
ffdecode(p, os.path.join(OUT, 'mp3_vbr_22k.ref'), 1)
add('mp3_vbr_22k', 'mp3', 22050, 1, 'lossy', 60, 'Café Ünïcode', 'Ärtist', 'Albüm')

# No Xing/Info tag (lame -t), ID3v1 only: length is estimated from the bitrate
p = os.path.join(OUT, 'mp3_noxing.mp3')
run(['lame', '--quiet', '-t', '--resample', '48', '-b', '96', '--id3v1-only', '--tt', 'V1 Title', '--ta', 'V1 Artist', '--tl', 'V1 Album',
     os.path.join(OUT, 'wav_s24_48k.wav'), p])
ffdecode(p, os.path.join(OUT, 'mp3_noxing.ref'), 2)
add('mp3_noxing', 'mp3', 48000, 2, 'lossy', 60, 'V1 Title', 'V1 Artist', 'V1 Album')

# MPEG-1 Layer II
p = os.path.join(OUT, 'mp2_44k.mp2')
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-c:a', 'mp2', '-b:a', '192k', '-map_metadata', '-1', '-f', 'mp2', p])
ffdecode(p, os.path.join(OUT, 'mp2_44k.ref'), 2)
add('mp2_44k', 'mp2', 44100, 2, 'lossy', 60, 'mp2_44k')

# ---------------------------------------------------------------- Vorbis ------
# (ffmpeg's built-in experimental Vorbis encoder produces a broken right
#  channel, so prefer oggenc from vorbis-tools)
p = os.path.join(OUT, 'ogg_44k.ogg')
if shutil.which('oggenc'):
    run(['oggenc', '-Q', '-q', '4', '-r', '-B', '16', '-C', '2', '-R', '44100', '-t', 'Ogg Title', '-a', 'Ogg Artist',
         '-l', 'Ogg Album', '-o', p, os.path.join(OUT, 'wav_s16_44k.ref')])
else:
    run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-ac', '1', '-c:a', 'vorbis', '-strict', '-2', '-map_metadata', '-1',
         '-metadata', 'title=Ogg Title', '-metadata', 'artist=Ogg Artist', '-metadata', 'album=Ogg Album', p])
ffdecode(p, os.path.join(OUT, 'ogg_44k.ref'), 2 if shutil.which('oggenc') else 1)
add('ogg_44k', 'ogg', 44100, 2 if shutil.which('oggenc') else 1, 'lossy', 40, 'Ogg Title', 'Ogg Artist', 'Ogg Album')

with open(os.path.join(OUT, 'cases.txt'), 'w') as f:
    f.write('\n'.join(cases) + '\n')
print('generated %d cases in %s' % (len(cases), OUT))
