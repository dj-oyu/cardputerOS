# nn: small neural networks on the CPU (`lib/nn`)

`lib/nn` runs small Transformer models from GGUF files on the Cortex-A53, and on top of it the Japanese reading model
[chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (Apache-2.0; the code here is written anew after its source and description,
the weights are not in the repository). It is the base for a later speech synthesiser (chibi-tts): text → `cz_yomi_read` → phonemes
and pitch → synthesiser → sound, a sentence at a time. The synthesiser itself is not written yet; see [what it still needs](#for-chibi-tts).

| File | Contents |
|---|---|
| `include/cz/nn.h`, `lib/nn/nn.c` | how a computation runs (`cz_nn_env`, `cz_nn_run`), memory (`cz_nn_pool`, `cz_nn_arena`), the GGUF reader, linear layers, layer norm, attention, a 4 × 16 float matrix product |
| `include/cz/yomi.h`, `lib/nn/yomi.c` | chibi-yomi: `cz_yomi_open/close`, `cz_yomi_read` (a sentence: kana with accents, phoneme symbols with pitch), `cz_yomi_kana` |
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

## For chibi-tts

Ready and shaped for it: the GGUF reader (F32, F16, Q4_1, Q8_0; keys and string arrays), Q4_1 linear layers of any width that is a
multiple of 32 (192 → 576 works) and float ones, layer norm, attention with any head size that is a multiple of 16 (48), ReLU,
pool and arena memory, items for the worker cores with cancelling, and the model's input: phoneme symbols and pitch of `ja-l1-1`.

Missing: rotary positions on q and k (before `cz_nn_keys_pack`), depthwise Conv1d (k = 7) and dense Conv1d (k = 3), GELU, the length
regulator, vector `sin`/`cos`/`log`, the pulse train and noise source, FFT 512/256 with cepstrum → response and overlap-add, the
limiter, the text rule `devoice-v2`, an integer kernel for Q8_0 (such tensors are computed as floats now), and the glue to an audio stream.

## Tests

* `sh tests/host/nn/run.sh` (ASan, UBSan): linear layers against plain sums (exact for whole numbers, 8 and 16 bits, float weights, odd
  shapes, results in two pieces), norm, attention; the model of `tests/host/chimera/fake_yomi.py`: phonemes and pitch, the check value,
  caller's work memory, items in reverse order on four cores, `fine`, pieces of `max_chars`, cancelling; files cut at every length and
  2000 damaged ones.
* `tests/integration/test_nn.py` (`-k yomi`): the `yomi` command in QEMU with that model on 4 cores, 1 core and 16 bits; the check value
  must be the host's; the heap is as free afterwards as before; no model gives a message.
* CHIMERA's suites (`tests/host/chimera`, `-k chimera`) run the same engine inside the app.

On the device `yomi` ran on one core and four with the same check values. Not tested there: `cancel`, several users of the model at once,
reading while music plays, and the temperature and current of long computations.
