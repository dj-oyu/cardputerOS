# apps/chimera: a voice made of air

An ELF app (`/sd/apps/chimera.elf`): a port to C of [CHIMERA](https://github.com/jamesondh/chimera-vocal-synth) (MIT,
Jameson Hodge, commit c485e8a4), which is written in Rust and TypeScript. No recordings and no trained model: lungs, vocal
folds, throat, tongue, lips and nose are simulated as air in tubes, and what leaves the lips and the nostrils is the sound.
How to use it is in [USAGE.md](../USAGE.md#chimera).

## Files

| File | Contents |
|---|---|
| `chimera.c` | the app: the sound thread, the four screens, the keys |
| `vis.[ch]` | the pictures: the head cut open, vocal folds, spectrum, spectrogram, tube, vowel map |
| `ch_human.[ch]` | the body: 17 articulator values → outlines → areas along the airway |
| `ch_net.[ch]`, `ch_vec.h` | the airway network: flow and pressure in 48-61 sections, four at a time with NEON |
| `ch_voice.[ch]` | vocal folds, oversampling, limiter; the voice as a whole and what the pictures need of it |
| `ch_score.[ch]` | gestures: overlapping targets of the articulators, and how these follow |
| `ch_phon.[ch]`, `ch_sing.[ch]`, `ch_beat.[ch]` | phonemes, melodies and live notes, beatbox → gestures |
| `ch_own.[ch]` | a voice from `voice.txt`; sentences with given times and pitches from `readings.txt` |
| `ch_text.c` | English spelling, numbers and Japanese kana → phonemes; romaji → kana |
| `ch_formant.c` | the transfer function of a posture, and its formants |
| `ch_tables.c` | calibrated vowels and consonants, 570 words of CMUdict; made by `tools/gen_tables.py <checkout>` |
| `chimera_icon.h` | made by `tools/gen_icon.py` |

`gen_tables.py` and the golden tests only read upstream's data files. Nothing of upstream runs on the PC.

## Sound and load

* The voice runs in its own thread, 60 ms ahead of what is heard (160 ms while it speaks or sings a song), and asks for the full CPU clock while it sounds. When nothing
  sounds it sleeps on a semaphore, and the screen stops drawing a second later: no timer is left.
* The network is simulated at 64 kHz (32 kHz output). `CPU` on the screen is the voice's share of real time.
* Above 70 % the walls move only every 2nd, then 4th step (`ch_net.coarse`). If the voice still needs over 80 % for 0.7 s, the app
  changes to 22.05 kHz (44.1 kHz inside) for good, with the posture worked out every 5.8 ms. The setting `rate` holds that. Below 44 kHz the few sections left put a
  child's formants up to a third off, so there is no lower step.
* Pictures are drawn up to 25 times a second, less often where they would take time from the voice.
* `ch_vec.h` loads vectors with `__builtin_memcpy`: with this repository's `-ffreestanding`, plain `memcpy` becomes a call
  for each load, which made the voice 2.4 times slower.
* Reciprocals and roots exist as NEON estimates and as real divisions; the app times both at its start (log: `1000 roots and
  reciprocals`). QEMU needs 18 us against 8 us, so there it divides, which takes a third off the load; so does the device (131 us against 60).

Instructions, counted by QEMU (`-icount shift=0`, one instruction a nanosecond), voice alone at 32 kHz: a held vowel 360 million a
second, speech and songs 500-640 million. That is not a time: the Cortex-A53 at 1 GHz needs more than a cycle for some of
them.

On the device (1 GHz, run 79) a sentence takes 49-59 % at 22.05 kHz with 143-160 ms queued throughout. At 32 kHz it takes 75-90 % even with
the walls moving every 4th step, so the app changes to 22.05 kHz after a sentence or two and stays there; beats take 75-80 %, "Hum bass" up to
85 %. The user could understand the sentences. Not checked there: headphones, the latency of the keys, PLAY and SING, the frame rate, long use. Under QEMU on a PC the app
falls back to 22.05 kHz too.

## Differences from upstream

* Not ported: the animal voices ("Bestiary"), Mandarin, Korean, Russian, Turkish, Spanish and Finnish, dragging the
  articulators with a pointer, MIDI, the editors for songs and beats, WAV export.
* Single precision instead of double. `ch_net` keeps the double version behind `-DCH_DOUBLE` for the tests.
* Japanese phrases are spoken with fixed mora timing (0.135 s) and no pitch accent. Kanji are not read. `readings.txt` has both
  worked out on a PC (below).
* A word that is in neither `ch_tables.c` nor a `cmudict.txt` is read by letter-to-sound rules.

## Tests

* `sh tests/host/chimera/run.sh`: single and double precision, ASan and UBSan. Kana, romaji, formants of every vowel and body at
  both rates, speech, live notes and beats of every body (finite, audible, silent again), a voice and a
  sentence from files, and files cut short or with nonsense in them.
* `CHIMERA=<checkout> sh tests/host/chimera/run.sh` also compares with upstream's golden data: 114 postures, six renders (single
  precision 70-96 dB below the signal), 194 plans, 1008 words, 31 lyrics.
* `run_all.py -k chimera`: the app in QEMU, every screen and picture, and that the voice's thread stops when it is silent; a voice
  and readings from the card, broken ones too.

## Copying a reference voice

`apps/chimera/tools/fit/` holds PC tools that adjust the body, the source, the five vowels and the consonants until CHIMERA comes as close as it
can to a voice of VOICEVOX saying the same, with that voice's timing and pitch (its README has the commands). `say.py` then
writes two text files for `/sd/apps/data/chimera`. Neither they, nor VOICEVOX's sound, nor numbers adjusted to it are in the
repository.

`voice.txt` adds a fourth voice to **N**. Every line down to the vowels is needed, the others may be left out;
numbers out of range refuse the file (log: `voice.txt: ...`):

| Line | Numbers |
|---|---|
| `name` | shown on the screen, up to 11 letters |
| `base` | `man`, `woman` or `child`: whose tables give the consonants and the other vowels |
| `pitch` | the usual pitch (Hz) |
| `body` | scale, pharynx, tongue radius, lip width, fold length, open phase (`ch_body`) |
| `source` | pressure, breathiness, tension, roughness, brightness (`ch_source`) |
| `a` `i` `u` `e` `o` | tbX tbY jaw lipAp lipProt lipWidth root larynx |
| `open` | how far the velum opens, then the folds: voiced fricatives, voiceless ones, aspiration, h, affricates, breathing out (`ch_openings`); by how many seconds h and voiceless fricatives open later and close earlier; the parts of the gap between two vowels over which the next comes in and the last lets go |
| `air` | octaves away from upstream's: turbulence at the folds, the narrowest point, the teeth; the nose's width and length, its sinus's opening and volume; how far the folds part until they stop; how fast the articulators are |
| `sound` | consonants separated by commas, then articulators with their targets: `sound s,z ttX 6.2 ttY 9`; up to 48 consonants |

The body's and the source's numbers of this list are CHIMERA's own; `air` was fixed in upstream. The vowels replace the tables' `a i ɯ e o` wherever they are used (`ch_own_vowels`): kana, songs, live notes, keys 1-5 in PLAY.

`readings.txt` has a sentence in each line: the text shown, a tab, the usual pitch (Hz), then the sounds, each
`ipa,start ms,end ms,Hz,voice onset ms or -1,flags or -` and, for a nucleus, `,breath` (1: the voice's usual pressure), with `|` at a pause. Flags: `p` palatalized, `w` whispered, `n` the
nucleus of a mora, which carries its pitch. Pitch and breath glide from the middle of one mora to the middle of the next. Left/Right
and `-` `=` scale pitch and time, and any voice can speak such a line. At most 600 sounds a line and 100 lines in all, with the
other phrases; a broken line is left out (log: `readings.txt: not a reading`).

The same code (`ch_own.c`) speaks in the app and in the fitting tool.
