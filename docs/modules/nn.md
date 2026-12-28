# nn: small neural networks on the CPU (`lib/nn`)

`lib/nn` runs small Transformer models from GGUF files on the Cortex-A53, and on top of it the Japanese reading model
[chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (Apache-2.0; the code here is written anew after its source and description,
the weights are not in the repository). With it the voice model chibi-tts speaks: text → `cz_yomi_read` → phonemes
and pitch → `cz_tts_begin`, `cz_tts_render` → sound, a sentence at a time (see [the voice](#the-voice-chibi-tts)).

| File | Contents |
|---|---|
| `include/cz/nn.h`, `lib/nn/nn.c` | how a computation runs (`cz_nn_env`, `cz_nn_run`), memory (`cz_nn_pool`, `cz_nn_arena`), the GGUF reader, linear layers, layer norm, attention, a 4 × 16 float matrix product |
| `include/cz/yomi.h`, `lib/nn/yomi.c` | chibi-yomi: `cz_yomi_open/close`, `cz_yomi_read` (a sentence: kana with accents, phoneme symbols with pitch), `cz_yomi_kana` |
| `include/cz/tts.h`, `lib/nn/tts.c`, `lib/nn/tts_sys.c` | chibi-tts: phonemes with pitch → speech; kernel only: the shared model and the `say` command |
| `include/cz/speak.h`, `lib/nn/speak.c` | kernel only: say text in the background (`cz_speak`), and the queue in front of the speaker |
| `lib/nn/yomi_sys.c` | kernel only: one shared model (`cz_yomi_acquire/release`), `cz_yomi_kernel_env` (worker cores), the `yomi` command |

`nn.c` and `yomi.c` are portable C (no kernel call): the host suite compiles them, and CHIMERA compiles them into its ELF file
(`apps/chimera/ch_nn.c`). An app has one core and must work on kernels without this module, so it carries the 40 KB of code instead of
calling the kernel, which would also have to hold 7 MB for an untrusted app.

## Using it

```c
const cz_yomi *y;
if (cz_yomi_acquire(&y) == 0) {                 // reads the model at the first user (0.4 s), shared after that
    cz_yomi_job job = {0};
    cz_yomi_kernel_env(&job.env);               // cores 1-3 help; the caller yields between items
    job.env.cancel = &stop;                     // optional: looked at between items (at most a few ms)
    cz_yomi_sentence *s = malloc(sizeof(*s));
    for (const char *p = text; cz_yomi_read(y, &job, &p, s) > 0;)
        speak(s->symbols, s->pitch, s->n_symbols);
    free(s);
    cz_yomi_release();                          // the last user frees the 7 MB
}
```

* **The model file** is looked for at the setting `yomi.model`, then `/sd/system/models/chibi-yomi-int4.gguf`, then CHIMERA's copy in
  `/sd/apps/data/chimera`; `words.tsv` (kana of English words, optional) next to it. `tools/mkimage.py` puts them in CHIMERA's
  folder, the one place that both the app and the kernel read. `cz_yomi_open` copies what it needs in a layout made
  for the processor, so the file's memory is freed right after it.
* **A sentence** (`cz_yomi_sentence`) has the kana string with marks as CHIMERA takes it, and the phoneme symbols with pitch 0-3 in
  chibi-tts' layout `ja-l1-1` (`<bos> k1 o1 e3 g1 a1 <sp> … _ <eos>`; the 53 symbols are `CZ_YOMI_S_*` in the order of chibi-tts' table).
  `cz_yomi_read` cuts the text at `。？！` outside brackets, at line breaks and after `max_chars` (160 at most) characters.
* **Memory.** The model takes 6.9 MB while open (plus the 6.8 MB file during `cz_yomi_open`). Work memory is 37 KB a character plus
  0.2 MB a core (6.1 MB for 160 characters on four cores, `cz_yomi_work_size`): either a block of the caller's that is reused
  (`job.work`), or `malloc` for each sentence. Nothing is held and no timer runs while nobody has the model.
* **Time** grows with the square of a sentence's length (attention over 6 slots a character): see the table below. Callers that want the
  first sound early should pass short sentences, or set `max_chars`.
* **`job.fine`** takes the inputs of every layer with 16 bits instead of 8. It costs 1.4-1.9 times the time and gives the readings of the
  float reference exactly (see Accuracy).
* The shell command `yomi [-1] [-f] [-b] TEXT… | -i FILE` prints the reading; `-b` adds the phonemes, the times of the three stages,
  the number of cores and a check value of each sentence, `-1` uses one core, `-f` is `job.fine`.

## How it computes

chibi-yomi: 256 values a vector, 4 heads, 1024 in the feed-forward part; 6 layers over the characters, each character widened to 6
slots, 2 layers over the slots, a kana or blank per slot; then 2 decoder layers over the morae for accents, phrase ends and long vowels.
About 18 million multiply-adds a character, nearly all in the matrices with 4-bit weights (Q4_1: blocks of 32 weights `q * d + m`).

* **Linear layers: 8-bit inputs × 4-bit weights.** Each input vector is rounded to int8 with one scale (largest value → 127). The
  weights stay 4 bits, two in a byte, laid out so that one 8-byte load gives the weights of 8 blocks for one input position
  (`[4 rows][16 steps][4 rows × 8 blocks]`, "lane = block"); the inputs are transposed the same way. One step is 8 `smlal` into int16
  sums for 4 rows × 4 vectors (16 sums in registers), which may wrap because the final sum fits. Then each block's sum is converted and
  multiplied by its `d`, and `m` by the block's input sum. The A53 runs one 128-bit NEON instruction a cycle and 64-bit loads in one cycle,
  128-bit loads in two: so loads and nibble unpacking are 64 bits wide and pair up, and the multiplies are the only wide instructions.
  Measured: 0.33 ns a multiply-add in the tile (0.24 integer part + 0.09 float end), 0.43 ns over a whole sentence; the float code
  before took about 2 ns.
* **The scales stay 16-bit.** `d` and `m` of a block lie in memory as the half floats of the file; `widen` makes `d` and `m + 8 d` in
  float for four rows at a time, once for all vectors of a call. The same bits as with 32-bit scales, 1.1 MB less, 0-3 % slower on the
  device (1 % for 63 characters). Packing them further is not worth it: they hold about 11 bits each, and the 4-bit weights do not shrink.
* **Attention in float**: scores and the weighted values through one 4 × 16 product kernel, keys repacked into panels of 16; softmax with a
  polynomial `exp` computed for 16 values in stages (the A53 runs in order, and a chain on one register would wait 4-8 cycles a step).
  About 0.52 ns a multiply-add; this part dominates above 60 characters.
* **Items.** A layer is two rounds of items for `cz_nn_run`, each item a chunk of up to 16 vectors (0.3-3 ms): (1) norm and q, k, v;
  (2) attention, projection and feed-forward. An item writes only its own vectors, so the result does not depend on the number of cores
  or the order. Without worker cores the caller's `yield` is called after each item.
* **The same bits everywhere.** Float steps use explicit fused multiply-adds in a fixed order, the integer loops have a NEON and a
  plain version (`cz_nn_selftest` compares them), so host (x86), QEMU and the device give the same `check` value for a sentence. The
  tests rely on this.

Tried and not kept (measured on the device): prefetching the next rows of weights (under 1 %); weights unpacked to bytes (no gain, twice
the memory); a 128-bit tile with `smlal2` (6 % on the integer part only); 4 × 2 tiles (7 % slower); multiplying by a lane with four values
of `a` loaded at once, or copying each to a register (4-9 % slower); attention in integers (no more products per instruction than float
at 16 bits, and 8 bits changed 15 of 845 readings). Not done: skipping the zeros behind the ReLU (92 % are zero, but they do not line
up across the vectors of a tile; estimated 18 % at best).

### Device times

One core at EL0, 1 GHz, best of three (a benchmark app of its own, 2026-12-27; old = the float code CHIMERA had before):

| characters | old | 8 bits (default) | of which characters / slots / accents | `fine` |
|---|---|---|---|---|
| 17 | 570 ms | 157 ms | 43 / 90 / 24 | 301 ms |
| 16 | 592 ms | 134 ms | 37 / 77 / 21 | 260 ms |
| 23 | 770 ms | 205 ms | 52 / 127 / 25 | 387 ms |
| 20 | 663 ms | 176 ms | 44 / 107 / 25 | 334 ms |
| 62 | 3.54 s | 0.77 s | 145 / 539 / 82 | 1.25 s |
| 134 | 14.4 s | 2.47 s | 351 / 1904 / 213 | 3.49 s |

Reading the file takes 0.36 s and `cz_yomi_open` 0.05 s.
The kernel's `yomi -1 -b` and `yomi -b` at 1 GHz (HW_BRINGUP run 83; two runs differ by 0-2 ms):

| Characters | 1 core | 4 cores | | 4 cores, `-f` |
|---|---|---|---|---|
| 8 | 70 ms | 29 ms | 2.4 × | 55 ms |
| 17 | 158 ms | 60 ms | 2.6 × | 110 ms |
| 20 | 176 ms | 62 ms | 2.8 × | 114 ms |
| 23 | 206 ms | 74 ms | 2.8 × | 134 ms |
| 63 | 782 ms | 224 ms | 3.5 × | 353 ms |

### Accuracy

Compared with a float (numpy) version of the model on 845 sentences (205 test sentences and 640 lines of this project's Japanese notes):
`fine` gives the same kana, accents and long vowels for all 845; the default (8 bits) for 820. The 25 that differ are near-ties, mostly
in lines with numbers, units and Latin words. The micro sign `µ` is read as `μ`, as the reference's NFKC step does.

## The voice: chibi-tts

`include/cz/tts.h`, `lib/nn/tts.c`: phonemes with pitch → 24 kHz speech, with the model
[chibi-tts](https://github.com/simulacra-inc/chibi-tts) (Apache-2.0, 4.5 million weights, voices `yamato` and `mio`; the code is
written anew after its source, the weights are not in the repository). `lib/nn/tts_sys.c`: one shared model in the kernel
(`cz_tts_acquire/release`) and the shell command `say`.

```c
cz_tts_job job = {.voice = 0};
cz_yomi_kernel_env(&job.env);
cz_tts_speech *sp;
if (cz_tts_begin(t, &job, s->symbols, s->pitch, s->n_symbols, &sp) == 0) {    // s: from cz_yomi_read.  The network
    for (int b = 0; b < cz_tts_blocks(sp); b += 4)                            // the sound, 0.17 s a block, on demand
        cz_audio_stream_write(out, pcm, cz_tts_render(sp, &job.env, b, 4, pcm));
    cz_tts_end(sp);
}
```

* **The model file** is looked for at the setting `tts.model`, else `/sd/system/models/chibi-tts-int4.gguf` (3.1 MB; put there by
  `tools/mkimage.py` on cards built locally, like chibi-yomi's). `say` speaks with the voice of the setting `tts.voice` (empty: the first).
* **The network**: 4 layers over the symbols, a predictor of how many frames (256 samples) each lasts, 2 layers over the frames → pitch,
  voiced or not and loudness, 5 more → 134 numbers a frame: the cepstra of two filters. A layer is attention with rotary positions, a
  convolution over 7 frames and a feed-forward part with GELU: three rounds of items (the convolution needs its neighbours' results).
* **The sound**: a pulse train with all harmonics below 11.3 kHz and noise go through those filters in the frequency domain (FFT of 512
  every 128 samples and of 256 every 64; two real signals a transform). A block of 16 frames depends on nothing but the frames' numbers, so
  blocks are made on any core, in any order, and only when they are needed. The noise is a function of its position for the same reason.
* **Level**: 0.89 of the model's, and clipped; upstream scales a whole clip when its peak is above 0.99, which would need all of it first.
* Vowels are whispered by the rule `devoice-v2` before the network (`desu` → `desU`).
* **Limits**: 512 symbols and 3000 frames (32 s) a sentence, `CZ_TTS_E2BIG` beyond. `say` leaves such a sentence out with a message.
* **Memory**: 3.9 MB for the model; while the network runs about 5 KB a frame (94 a second) and 0.2 MB a core; then 0.55 KB a frame until
  `cz_tts_end`, and 0.1 MB a core inside `cz_tts_render`.

### Speaking in the background

`cz_speak(text, voice)` says a text and returns at once; Sora of ZClaw reads her replies with it (setting `zclaw.voice`).

* **Two threads.** `speak` reads and computes, `voice` plays from a queue of 8 s in between, so the next sentence is ready before the
  current one ends. `say` uses the same queue.
* **Nothing is kept.** The threads, the queue and both models exist from the first call to the last word. A caller that knows text
  will come calls `cz_speak_prepare` and the 0.6 s of loading pass meanwhile: Sora does so when she sends a request.
* **Stopping.** `cz_speak_stop`, and any new `cz_speak` or `cz_speak_prepare`, ends both halves: the computation at the next item of the network (a few ms, `cz_nn_env.cancel`),
  the sound by flushing the stream (0.1-0.2 s). `say` ends the same way on Ctrl+C.
* Each text leaves one line in the log: said or stopped, sentences, time to the first sound, how often the speaker had to wait.

`say -b` at 1 GHz on the device (HW_BRINGUP run 84; reading by chibi-yomi not included; two runs differ by 0-2 ms):

| Sound | 1 core | 4 cores | of which symbols / melody / timbre / sound | 4 cores, `-f` |
|---|---|---|---|---|
| 1.15 s | 350 ms | 109 ms | 6 / 22 / 53 / 28 | 165 ms |
| 1.45 s | 456 ms | 143 ms | 10 / 29 / 68 / 36 | 217 ms |
| 3.49 s | 1290 ms | 391 ms | 22 / 86 / 206 / 76 | 554 ms |
| 4.02 s | 1641 ms | 481 ms | 22 / 110 / 265 / 83 | 652 ms |

So speech takes 0.36 of its own length on one core and 0.11 on four. Loading both models takes 0.57 s.

**Accuracy**, against a float (numpy) version written after upstream's PyTorch source, for 5 sentences in 2 voices: with `fine` the same
durations and a waveform with 33-54 dB of signal to difference. The default (8-bit inputs) moves one duration by one frame in 3 of the 10,
the pitch by up to 0.8 %, and the spectrum in 40 mel bands by 1 dB (rms). Upstream's own programs were not run.

Missing: a speaker for other parts of the system that prepares the next sentence while one plays (`say` does it in between: the sound
card's buffer holds 0.17-0.26 s, so before a long sentence the pause is longer than the model's), and an integer kernel for Q8_0.

## Tests

* `sh tests/host/nn/run.sh` (ASan, UBSan): linear layers against plain sums (exact for whole numbers, 8 and 16 bits, float weights, odd
  shapes, results in two pieces), norm, attention; the model of `tests/host/chimera/fake_yomi.py`: phonemes and pitch, the check value,
  caller's work memory, items in reverse order on four cores, `fine`, pieces of `max_chars`, cancelling; files cut at every length and
  2000 damaged ones.
* `tests/integration/test_nn.py` (`-k yomi`): the `yomi` command in QEMU with that model on 4 cores, 1 core and 16 bits; the check value
  must be the host's; the heap is as free afterwards as before; no model gives a message.
* `tests/host/nn/test_tts.c` (in the same `run.sh`): sin, cos, exp, log, GELU and the FFT against libm and a plain sum, the rule for whispered
  vowels, and with the random model of `fake_tts.py`: the same network and sound with items in reverse order on four cores and blocks one
  at a time from the end, refused input, cancelling at every stage, 400 damaged files.
* `-k say`: the `say` command in QEMU with that model on 4 cores, 1 core, into a file and played: the same sound each time, the host's check
  value; `say-card`: with the real models (skipped when not downloaded) the check value that the device gave.
* CHIMERA's suites (`tests/host/chimera`, `-k chimera`) run the same engine inside the app.

On the device `yomi` and `say` ran on one core and four with the same check values. Not tested there: `cancel`, several users of the model at once,
reading while music plays, and the temperature and current of long computations.
