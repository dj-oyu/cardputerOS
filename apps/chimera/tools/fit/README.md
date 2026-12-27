# Making CHIMERA speak like a reference voice

Development tools for a PC; nothing here is in the app, but it plays what `say.py` writes. They ask how close the synthesiser
comes to a recorded voice when only its own parameters change: no sample of the reference is ever played.

1. `refs.py` speaks `sentences.txt` with VOICEVOX and keeps the sound, every phoneme's time and every mora's pitch.
2. `fitlib.c` is the app's engine as a shared library, with all that is adjusted as arguments: the body, the source, the vowels'
   postures, the consonants' targets, how far the folds and the velum open, the turbulence, the nose.
3. `fit.py fit` adjusts by the sentences `t*` (`v*` are only watched), in turns: what all sounds share, the vowels, the consonants,
   each by its own stretches. Such a search ends in the valley it began in; `elsewhere` begins again from random places and
   keeps what is better, consonant by consonant. `polish` moves all parameters at once along their slopes (Gauss-Newton): in
   half a minute it gains more than `fit` in ten, but only downhill. `score` measures the distance, `render` and `compare`
   write WAV files.
4. `say.py` turns any Japanese sentences, a line each, into `readings.txt` (every sound's time and pitch, from VOICEVOX, and every
   mora's loudness, heard in its sound) and the fitted parameters into `voice.txt`. Copy both to `/sd/apps/data/chimera`; SPEAK
   then lists the sentences first, and **N** has the voice after the child. New sentences need no new fit.
5. `rules.py` adjusts the rules by which the app itself speaks any Japanese text (`ch_ja.c`) and adds them to `voice.txt`:
   `rules.py $D sentences.txt $D/a.json card/voice.txt`.

```sh
D=~/chimera-fit   # holds venv/ (numpy, scipy, voicevox_core 0.17), dic/, ort/, dl/0.vvm
$D/venv/bin/python refs.py $D sentences.txt $D/refs
gcc -std=gnu11 -Ofast -march=native -flto -Wno-psabi -shared -fPIC -I../.. fitlib.c ../../ch_*.c -lm -o $D/fit.so
$D/venv/bin/python fit.py fit $D/refs $D/fit.so $D/a.json 2
$D/venv/bin/python fit.py elsewhere $D/refs $D/fit.so $D/a.json 1   # the last number: the random seed
$D/venv/bin/python fit.py polish $D/refs $D/fit.so $D/a.json 3
$D/venv/bin/python fit.py score $D/refs $D/fit.so $D/a.json
$D/venv/bin/python fit.py compare $D/refs $D/fit.so out.wav $D/a.json v01 v02
$D/venv/bin/python say.py $D $D/fit.so my-sentences.txt $D/a.json card/ --name myvoice
```

The distance is the RMS difference (dB) of mel spectra smoothed so that formants stay and harmonics go, and of their change over
40 ms, after one gain for the sentence. It is only a stand-in for being understood: listen, or let a speech recogniser listen.

What was tried and did not help: targets of its own for every single sound of a sentence (0.9 dB closer, no clear gain with a recogniser),
other speeds of the articulators, starting from upstream's child (0.6 dB worse). What did: letting the folds of a small body
stop (`air`, the 8th number); before, every s, sh and h was voiced.

VOICEVOX, its voice model and the sounds made with it are not in the repository. Their terms ask for the credit
`VOICEVOX:ずんだもん` wherever that sound is used.
