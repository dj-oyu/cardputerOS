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
| `ch_ja.[ch]` | kana with accents → every sound's time and pitch, by rule |
| `ch_nn.c` | text with kanji → kana with accents by the small neural network chibi-yomi, when its file is on the card: the kernel's `lib/nn` ([nn](nn.md)) compiled into the app |
| `ch_dic.[ch]` | the same with kanji → kana with accents, with the dictionary `ja.dic` on the card |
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
* Upstream only sings kana. Speaking Japanese, with kanji, accents and rhythm, is this port's own (below). A line that mixes kana
  with Latin letters and has no dictionary is spoken with a fixed 0.135 s a mora and no accents.
* A word that is in neither `ch_tables.c` nor a `cmudict.txt` is read by letter-to-sound rules.

## Tests

* `sh tests/host/chimera/run.sh`: single and double precision, ASan and UBSan. Kana, romaji, formants of every vowel and body at
  both rates, speech, live notes and beats of every body (finite, audible, silent again), a voice and a
  sentence from files, and files cut short or with nonsense in them; kana with accents by rule; a dictionary of a few words
  (`fake_dic.py`) and a model with weights written by hand (`fake_yomi.py`), each also with 3000 random damages (the engine's own tests: [nn](nn.md#tests)).
* `CHIMERA=<checkout> sh tests/host/chimera/run.sh` also compares with upstream's golden data: 114 postures, six renders (single
  precision 70-96 dB below the signal), 194 plans, 1008 words, 31 lyrics.
* `run_all.py -k chimera`: the app in QEMU, every screen and picture, and that the voice's thread stops when it is silent; a voice
  and readings from the card, broken ones too; kanji with the small dictionary and model, and broken ones.

## Speaking Japanese without a PC

`speak()` tries, in this order: sounds given in `readings.txt`; kana with marks (`ch_ja_read`); any other text with kana or kanji
through the model (`cz_yomi_kana`) or, without its file, the dictionary (`ch_dic_kana`), whose answer is again kana with marks; upstream's reader.

**Kana with marks**, as VOICEVOX and AquesTalk write them: `'` after the mora with the accent, `/` or a space between accent phrases,
`_` before a whispered mora, punctuation for pauses, `?`. Example: `ワタシノ/コ'エガ/キコエマ'スカ？`

**The rules** (`ch_ja.c`) are sums: a vowel's or a consonant's usual length and what it gains before a pause, a small tsu or n, at the
beginning; for the pitch, in semitones, a low first mora, the fall after the accent, a step down for every fall before. i and u
between voiceless consonants are whispered. The defaults are round figures. `voice.txt` may bring its own:

| Line | Numbers |
|---|---|
| `rhythm` | ms: a i u e o, the moraic n, a whispered vowel, small tsu; gained by the last mora before a pause, the one before it, the first, before a small tsu, before n, without a consonant |
| `hold` | ms: k g s sh z j t ch ts d n h f b p m y r w, and the glide of kya |
| `melody` | semitones: the high part, a phrase's first mora, its second, its first with the accent; the mora with the accent, the 1st, the 2nd, later ones after it; for each phrase since the pause, each fall since, the last mora |
| `timing` | ms: burst of k, of t; voice onset, early end, early glide; the part of a whispered vowel that is its fricative |

`tools/fit/rules.py` adjusts these lines to a VOICEVOX voice; like the rest of such a file they stay out of the repository.

**The model** is [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (Apache-2.0): 10.3 million weights that give a sentence's kana,
accents and phrases without a dictionary. Its files are not in the repository: `tools/fetch_firmware.py` downloads them (pinned, group
`models`), and `tools/mkimage.py` puts `chibi-yomi-int4.gguf` (6.8 MB), `words.tsv` (0.2 MB, kana of English words; optional) and the
licence into `/apps/data/chimera` of a card you build. The published images leave it out (`--no-models`), and updating the kernel
or the app does not bring it: to a card that has none, copy the files from `tools/cache/firmware/models/`. The app reads both into memory when a line first
needs them and keeps the model (6.9 MB; the file's memory is given back). The engine is `lib/nn` ([nn](nn.md)), compiled into the app: it
computes on the app's own thread and one core, a sentence (at most 160 characters) at a time, with 8-bit inputs and the 4-bit weights.
On the device reading the file takes 0.4 s, and sentences of 16-23 characters 134-205 ms each at 1 GHz (0.57-0.77 s with the float code
before it); 62 characters take 0.8 s and 134 characters 2.5 s. The picture stands still
meanwhile. Units after a number (`12kV`) and upstream's own words with accents are not done. The C code gives the same kana and accents as a
separate numpy version for 820 of 845 sentences (the others are near-ties that the 8-bit inputs tip; see [nn](nn.md#accuracy)).

**The dictionary** is naist-jdic as Open JTalk uses it (788,914 words with readings and accents; BSD, its `COPYING` goes with it). It is
not in the repository. `tools/dic/mkdic.py <Open JTalk's dictionary directory> ja.dic` packs it into one file of 38.7 MB for
`/sd/apps/data/chimera`. When a line first needs it, the app reads all of it into memory (2.7 s on the device, with a progress box) and keeps it until it ends;
then a sentence is read in 1-4 ms (run 80). Without the memory it reads 4 KB pages, about 110 a sentence, into a cache of 1.5 MB. That works, but
took 4-8 s a sentence on the device: FatFs follows the file's cluster chain from its start for every jump (40 ms).
`ch_dic.c` finds the words as MeCab does and joins them by Open JTalk's rules, written anew; numbers and counters
(`三百三本`, `12800円`, `3.5度`) have their own code. Unknown characters are left out, unknown katakana are read as written.

Measured on a PC with Zundamon as the reference:

| | |
|---|---|
| Readings and accents against Open JTalk's, 133 sentences of this repository's documents | same sounds 133, same phrases 129, same accents too 127 (124 and 116 before what they showed was corrected) |
| Rules against VOICEVOX, 52 sentences | same sounds in all; a sound's length off by 14 ms (with the defaults 16), a mora's pitch by 2.3 semitones (2.6) |
| Sounds a speech recogniser got wrong, 16 sentences not adjusted by | 62 %, as with VOICEVOX's own timing and pitch |

**J** in SPEAK asks with `cz_ui_input_kana`. The app refers to it weakly: with an older kernel it takes `cz_ui_input`, and `ch_romaji`
makes the kana.

Known limits: words with several readings (`辛い`, `人気`, `市場`) follow the dictionary's costs and may be wrong; Latin letters are
read as the dictionary has them; a sentence is cut after about 570 bytes; a question only raises the last mora. On
the device (run 80) four sentences with kanji and one typed in romaji were spoken at 22.05 kHz; how they sound there has not been
judged yet.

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
