#!/usr/bin/env python3
"""Generate decoder test vectors for tests/host/music.

Writes into OUT (argv[1]):
  *.wav / *.flac / *.mp3 / *.mp2 / *.ogg / *.opus / *.m4a / *.mp4 / *.aac / *.caf   test inputs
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

# ---------------------------------------------------------------- Opus --------
# References come from ffmpeg with the libopus decoder (pre-skip and end trim
# applied by ffmpeg's Ogg demuxer); the cases are checked for the exact length
# and sample-exact seeks (test_codecs.c, codec "opus").
def ffdecode_opus(src, ref, ch):
    run(['ffmpeg', '-y', '-v', 'error', '-c:a', 'libopus', '-i', src, '-f', 's16le', '-ac', str(ch),
         '-acodec', 'pcm_s16le', ref])


# CELT (music), stereo, tags
p = os.path.join(OUT, 'opus_48k.opus')
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-c:a', 'libopus', '-b:a', '128k', '-map_metadata', '-1',
     '-metadata', 'title=Opus Title', '-metadata', 'artist=Opus Artist', '-metadata', 'album=Opus Album', p])
ffdecode_opus(p, os.path.join(OUT, 'opus_48k.ref'), 2)
add('opus_48k', 'opus', 48000, 2, 'lossy', 60, 'Opus Title', 'Opus Artist', 'Opus Album')

# SILK (speech mode, narrow bitrate), mono, 60 ms packets, named .ogg
p = os.path.join(OUT, 'opus_silk.ogg')
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-ac', '1', '-c:a', 'libopus', '-b:a', '12k', '-application', 'voip',
     '-frame_duration', '60', '-map_metadata', '-1', p])
ffdecode_opus(p, os.path.join(OUT, 'opus_silk.ref'), 1)
add('opus_silk', 'ogg', 48000, 1, 'lossy', 60, 'opus_silk')

# 5.1 surround (mapping family 1): mixed down to stereo like lib/codecs/opus.c
# does (centre and surrounds at -3 dB, no LFE, normalised).  ffmpeg decodes to
# its own order FL FR FC LFE BL BR.
w51 = os.path.join(OUT, 'opus_51_src.wav')
sig6 = signal(48000, 6, secs=2.0, seed=6)
write_wav(w51, 48000, 6, 1, 16, struct.pack('<%dh' % (len(sig6) * 6), *[s16(v * 0.6) for fr in sig6 for v in fr]))
p = os.path.join(OUT, 'opus_51.opus')
run(['ffmpeg', '-y', '-v', 'error', '-i', w51, '-c:a', 'libopus', '-b:a', '256k', '-mapping_family', '1',
     '-map_metadata', '-1', p])
raw6 = os.path.join(OUT, 'opus_51.raw6')
run(['ffmpeg', '-y', '-v', 'error', '-c:a', 'libopus', '-i', p, '-f', 's16le', '-acodec', 'pcm_s16le', raw6])
with open(raw6, 'rb') as f:
    d6 = f.read()
n6 = len(d6) // 12
v6 = struct.unpack('<%dh' % (n6 * 6), d6[:n6 * 12])
mix = []
for i in range(n6):
    fl, fr, fc, lfe, bl, br = v6[i * 6:i * 6 + 6]
    mix.append([max(-32768, min(32767, int(round((256 * fl + 181 * fc + 181 * bl) / 618)))),
                max(-32768, min(32767, int(round((256 * fr + 181 * fc + 181 * br) / 618))))])
pack_ref(os.path.join(OUT, 'opus_51.ref'), mix)
add('opus_51', 'opus', 48000, 2, 'lossy', 40, 'opus_51')

# 40 s at 64 kbit/s: the seek to 40 % bisects the file
p = os.path.join(OUT, 'opus_long.opus')
run(['ffmpeg', '-y', '-v', 'error', '-f', 'lavfi', '-i',
     'aevalsrc=0.35*sin(2*PI*(220+20*t)*t)+0.1*sin(2*PI*1500*t)|0.3*sin(2*PI*(330+15*t)*t)+0.1*sin(2*PI*2500*t):s=48000:d=40',
     '-c:a', 'libopus', '-b:a', '64k', '-map_metadata', '-1', p])
ffdecode_opus(p, os.path.join(OUT, 'opus_long.ref'), 2)
add('opus_long', 'opus', 48000, 2, 'lossy', 50, 'opus_long')

# ---------------------------------------------------------------- AAC ---------
# ffmpeg's encoder (M/S, intensity stereo and TNS on), Apple's (afconvert,
# macOS only).  M4A references are trimmed by ffmpeg's MP4 demuxer (edit list),
# so the lengths must match exactly; ADTS has no trim information.
# Perceptual noise substitution fills bands with random noise, different in
# every decoder: the SNR cases are encoded without it (-aac_pns 0), and
# aac_pluck_pns has it, with a threshold that only catches gross errors (its
# noise band levels were checked against ffmpeg's: within 1 dB).
def ffdecode_mix51(src, ref):
    raw = ref + '.raw6'
    run(['ffmpeg', '-y', '-v', 'error', '-i', src, '-f', 's16le', '-acodec', 'pcm_s16le', raw])
    with open(raw, 'rb') as f:
        d = f.read()
    n = len(d) // 12
    v = struct.unpack('<%dh' % (n * 6), d[:n * 12])
    out = []
    for i in range(n):
        fl, fr, fc, lfe, bl, br = v[i * 6:i * 6 + 6]
        g = 1 / (1 + 2 * 0.7071)
        out.append([max(-32768, min(32767, int(round((fl + 0.7071 * fc + 0.7071 * bl) * g)))),
                    max(-32768, min(32767, int(round((fr + 0.7071 * fc + 0.7071 * br) * g))))])
    pack_ref(ref, out)


p = os.path.join(OUT, 'aac_44k.m4a')
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-c:a', 'aac', '-b:a', '128k', '-aac_pns', '0', '-aac_is', '1',
     '-aac_ms', '1', '-aac_tns', '1', '-map_metadata', '-1', '-metadata', 'title=AAC Title',
     '-metadata', 'artist=AAC Artist', '-metadata', 'album=AAC Album', p])
ffdecode(p, os.path.join(OUT, 'aac_44k.ref'), 2)
add('aac_44k', 'm4a', 44100, 2, 'lossy', 60, 'AAC Title', 'AAC Artist', 'AAC Album')

p = os.path.join(OUT, 'aac_mono.aac')
run(['ffmpeg', '-y', '-v', 'error', '-i', src22, '-ac', '1', '-c:a', 'aac', '-b:a', '48k', '-aac_pns', '0', '-map_metadata', '-1',
     '-f', 'adts', p])
ffdecode(p, os.path.join(OUT, 'aac_mono.ref'), 1)
add('aac_mono', 'aac', 22050, 1, 'lossy', 60, 'aac_mono')

# plucked notes (attacks: short windows), 40 kbit/s stereo (intensity stereo)
pluck = ('aevalsrc=0.6*sin(2*PI*(330+110*floor(4*t))*t)*exp(-9*mod(t\\,0.25))+0.05*(random(0)-0.5)|'
         '0.5*sin(2*PI*(440+55*floor(4*t))*t)*exp(-7*mod(t+0.125\\,0.25))+0.05*(random(1)-0.5):s=48000:d=6')
for name, pns, thr in (('aac_pluck', '0', 50), ('aac_pluck_pns', '1', 20)):
    p = os.path.join(OUT, name + '.m4a')
    run(['ffmpeg', '-y', '-v', 'error', '-f', 'lavfi', '-i', pluck, '-c:a', 'aac', '-b:a', '40k', '-aac_pns', pns,
         '-aac_is', '1', '-aac_tns', '1', p])
    ffdecode(p, os.path.join(OUT, name + '.ref'), 2)
    add(name, 'm4a', 48000, 2, 'lossy', thr, name)

p = os.path.join(OUT, 'aac_51.m4a')
run(['ffmpeg', '-y', '-v', 'error', '-i', w51, '-c:a', 'aac', '-b:a', '320k', '-aac_pns', '0', '-map_metadata', '-1', p])
ffdecode_mix51(p, os.path.join(OUT, 'aac_51.ref'))
add('aac_51', 'm4a', 48000, 2, 'lossy', 40, 'aac_51')

if shutil.which('afconvert'):
    p = os.path.join(OUT, 'aac_apple.m4a')
    run(['afconvert', '-f', 'm4af', '-d', 'aac', '-b', '96000', src16, p])
    ffdecode(p, os.path.join(OUT, 'aac_apple.ref'), 2)
    add('aac_apple', 'm4a', 44100, 2, 'lossy', 60, 'aac_apple')

# ---------------------------------------------------------------- ALAC --------
# Lossless: the references are the source samples (their top 16 bits), bit for
# bit and to the exact length.  Encoders: ffmpeg, Apple's (afconvert, macOS
# only), and gen_alac.py for the corners of the format, which ffmpeg's decoder
# confirms.
def shift_ref(path, frames, bits):
    pack_ref(path, [[v >> (bits - 16) for v in fr] for fr in frames])


p = os.path.join(OUT, 'alac_16.m4a')
run(['ffmpeg', '-y', '-v', 'error', '-i', src16, '-c:a', 'alac', '-map_metadata', '-1', '-metadata', 'title=ALAC Title',
     '-metadata', 'artist=ALAC Artist', '-metadata', 'album=ALAC Album', p])
shutil.copy(os.path.join(OUT, 'wav_s16_44k.ref'), os.path.join(OUT, 'alac_16.ref'))
add('alac_16', 'm4a', 44100, 2, 'exact', 0, 'ALAC Title', 'ALAC Artist', 'ALAC Album')

src24 = os.path.join(OUT, 'wav_s24_48k.wav')
for name, lo, hi in (('alac_24_o1', 1, 1), ('alac_24_o30', 30, 30), ('alac_24', 4, 6)):
    run(['ffmpeg', '-y', '-v', 'error', '-i', src24, '-c:a', 'alac', '-sample_fmt', 's32p', '-min_prediction_order', str(lo),
         '-max_prediction_order', str(hi), '-map_metadata', '-1', os.path.join(OUT, name + '.mp4')])
    shutil.copy(os.path.join(OUT, 'wav_s24_48k.ref'), os.path.join(OUT, name + '.ref'))
    add(name, 'mp4', 48000, 2, 'exact', 0, name)

run(['ffmpeg', '-y', '-v', 'error', '-i', tmp, '-c:a', 'alac', '-sample_fmt', 's32p', '-map_metadata', '-1',
     os.path.join(OUT, 'alac_24m.m4a')])
shutil.copy(os.path.join(OUT, 'flac_24_96k.ref'), os.path.join(OUT, 'alac_24m.ref'))
add('alac_24m', 'm4a', 96000, 1, 'exact', 0, 'alac_24m')

# 5.1: the same downmix as Opus (above)
run(['ffmpeg', '-y', '-v', 'error', '-i', w51, '-c:a', 'alac', '-sample_fmt', 's16p', '-map_metadata', '-1',
     os.path.join(OUT, 'alac_51.m4a')])


def rdiv(a, b):
    return (a + b // 2) // b if a >= 0 else -((-a + b // 2) // b)


mix = []
for f in ([s16(v * 0.6) for v in fr] for fr in sig6):
    mix.append([rdiv(256 * f[0] + 181 * f[2] + 181 * f[4], 618), rdiv(256 * f[1] + 181 * f[2] + 181 * f[5], 618)])
pack_ref(os.path.join(OUT, 'alac_51.ref'), mix)
add('alac_51', 'm4a', 48000, 2, 'exact', 0, 'alac_51')

if shutil.which('afconvert'):
    s32st = [[max(-2 ** 31, min(2 ** 31 - 1, int(round(v * 2147483647)))) for v in fr] for fr in signal(48000, 2, 2.0, seed=9)]
    w32 = os.path.join(OUT, 'src32.wav')
    write_wav(w32, 48000, 2, 1, 32, struct.pack('<%di' % (len(s32st) * 2), *[v for fr in s32st for v in fr]))
    for name, ext, fmt, src, ref in (
            ('alac_apple16', 'm4a', 'alac/1', src16, 'wav_s16_44k'), ('alac_apple20', 'm4a', 'alac/2', src24, 'wav_s24_48k'),
            ('alac_apple24', 'm4a', 'alac/3', src24, 'wav_s24_48k'), ('alac_apple32', 'm4a', 'alac/4', w32, None),
            ('alac_apple24', 'caf', 'alac/3', src24, 'wav_s24_48k')):
        dst = os.path.join(OUT, name + '.' + ext)
        run(['afconvert', '-f', 'm4af' if ext == 'm4a' else 'caff', '-d', fmt, src, dst])
        name2 = name if ext == 'm4a' else 'alac_caf24'
        if name2 != name:
            os.replace(dst, os.path.join(OUT, name2 + '.' + ext))
        rp = os.path.join(OUT, name2 + '.ref')
        if ref is None:
            shift_ref(rp, s32st, 32)
        elif fmt == 'alac/2':              # 24 -> 20 bits is the encoder's rounding: ask ffmpeg what is in the file
            raw = rp + '.s32'
            run(['ffmpeg', '-y', '-v', 'error', '-i', dst, '-f', 's32le', '-acodec', 'pcm_s32le', raw])
            with open(raw, 'rb') as f:
                d = f.read()
            v = struct.unpack('<%di' % (len(d) // 4), d)
            pack_ref(rp, [[v[i] >> 16, v[i + 1] >> 16] for i in range(0, len(v), 2)])
        else:
            shutil.copy(os.path.join(OUT, ref + '.ref'), rp)
        add(name2, ext, 48000 if src != src16 else 44100, 2, 'exact', 0, name2)

import gen_alac  # noqa: E402

corner = [
    ('alac_orders', 16, 2, 512, [dict(order=o, shift=s, mix=m) for o, s, m in
                                 zip(range(32), [9, 8, 10, 5, 12, 15, 1, 9] * 4, [(0, 0), (2, 2), (4, 3), (1, 1)] * 8)]),
    ('alac_modes', 16, 1, 700, [dict(order=6, mode=15), dict(order=0), dict(order=31), dict(escape=1), dict(order=0, mode=15),
                                dict(order=12, pbf=7), dict(order=4, pbf=1)]),
    ('alac_fill', 16, 1, 700, [dict(order=4, dse=1), dict(order=12, fil=1)]),
    ('alac_20', 20, 2, 1000, [dict(order=8, mix=(2, 1)), dict(escape=1), dict(order=16, low=8)]),
    ('alac_low24', 24, 2, 1000, [dict(order=8, low=8, mix=(2, 3)), dict(order=8), dict(order=5, low=16, shift=7), dict(escape=1)]),
    ('alac_low32', 32, 2, 1000, [dict(order=8, low=16, mix=(2, 1)), dict(order=8, low=8)]),
    ('alac_esc32', 32, 2, 1000, [dict(escape=1), dict(order=8, low=16)]),
    ('alac_8ch', 16, 8, 1000, [dict(order=4)]),
    ('alac_3ch', 24, 3, 1000, [dict(order=4, low=8)]),
]
for k, (name, bits, nch, flen, params) in enumerate(corner):
    x = gen_alac.noise_music(flen * max(len(params), 8) + 333, bits, nch, k)
    p = os.path.join(OUT, name + '.caf')
    gen_alac.encode(p, x, 44100, bits, flen, params)
    frames = list(zip(*x))
    if nch <= 2 and name not in ('alac_fill', 'alac_esc32'):      # these two are not in ffmpeg's decoder
        raw = os.path.join(OUT, name + '.s32')
        run(['ffmpeg', '-y', '-v', 'error', '-i', p, '-f', 's32le', '-acodec', 'pcm_s32le', raw])
        with open(raw, 'rb') as f:
            d = f.read()
        want = struct.pack('<%di' % (len(x[0]) * nch), *[(v << (32 - bits)) for fr in frames for v in fr])
        # (ffmpeg's CAF demuxer cuts the padding off a last packet that is short already)
        pad = -len(frames) % flen * nch * 4
        if d[:len(want)] != want[:len(d)] or len(d) < len(want) - pad:
            sys.exit('gen_alac.py: ffmpeg decodes %s differently' % name)
    if nch <= 2:
        shift_ref(os.path.join(OUT, name + '.ref'), frames, bits)
    else:
        wl, wr = {8: ((181, 181, 0, 256, 0, 181, 0, 0), (181, 0, 181, 0, 256, 0, 181, 0)),
                  3: ((181, 256, 0), (181, 0, 256))}[nch]
        t = [[v >> (bits - 16) for v in fr] for fr in frames]
        pack_ref(os.path.join(OUT, name + '.ref'),
                 [[rdiv(sum(a * b for a, b in zip(wl, fr)), sum(wl)), rdiv(sum(a * b for a, b in zip(wr, fr)), sum(wr))] for fr in t])
    add(name, 'caf', 44100, min(nch, 2), 'exact', 0, 'Caf Title', 'Caf Artist')

with open(os.path.join(OUT, 'cases.txt'), 'w') as f:
    f.write('\n'.join(cases) + '\n')
print('generated %d cases in %s' % (len(cases), OUT))
