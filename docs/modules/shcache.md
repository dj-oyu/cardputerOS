# Shader cache inspection

Use a diagnostic kernel with `-D CZ_FOX_BENCH`. A dump is a read-only observation
of the cache contents. The Python analyzer never uploads, executes or rebuilds
the exported code. Keep binary dumps in your own directory under build/.

## Optional precompiled tier

Build with `-D CZ_SHADER_PACK` to include the ZClaw entries in the
kernel image. The module generator compiles tools/shader_pack.c with
HOSTCC (default cc) on a little-endian 64-bit build host. It uses this
checkout's TinyGL compiler and VC4 scheduler. No device dump or file on
the SD card is a build input. Each program and layout is compressed
separately. The private blob uses the build's C layouts with null pointer
fields and size assertions. Rebuild it together with the kernel.
The generator is optional so other builds pay no image size overhead.

For paired measurements enable all three flags CZ_SHADER_PACK,
CZ_FOX_BENCH and CZ_AVATAR_CAT_BENCH. Run the six tests/device/shcache_*.czb
files with czterm batch, each with a different --out folder. After **each**
cat or fox batch, fetch /tmp/shcache.bin before the next dump replaces it.
The cold batches reset RAM separately before each GL-first workload.
The fox batches clear once before the 13 starts, so later starts can hit
the RAM cache. The pack counter reports successful lookups after RAM
misses. The linked counter covers native triangle programs, including
unsuccessful attempts in the miss count. The diagnostic toggles reset
both RAM tables and the pack hit count. A plain shcache clear preserves
the pack setting and pack hit count.

## Collect and compare

From the repository root, with chat closed and the ZClaw assets installed, run
the following for Spring River. Use a fresh output directory. Check each
command succeeds before fetching the file. A failed export can leave an earlier
snapshot at the same path.

```sh
mkdir -p build/mytest
python3 tools/czterm.py run 'shcache clear'
python3 tools/czterm.py --timeout 180 run 'foxbench all'
python3 tools/czterm.py run 'shcache dump'
python3 tools/czterm.py get /tmp/shcache.bin build/mytest/fox.bin
python3 tools/shcache.py analyze build/mytest/fox.bin --zclaw --csv build/mytest/fox.csv
```

For the cat use `-D CZ_AVATAR_CAT_BENCH` as well, clear the cache, run
`catbench scene` and dump again with a different local file name. The full
catbench.czb script also runs unrelated WebGL probes. Repeating the same
workload with a second compiler build gives a meaningful paired comparison.

```sh
python3 tools/shcache.py compare build/mytest/fox.bin build/mytest/fox2.bin --zclaw --csv build/mytest/delta.csv
sh tests/host/shcache/run.sh
```

## Reading the results

- The key is the stage kind, source fingerprint, source byte count and variant.
  Entry order, hit count and age do not affect comparison. A changed source
  appears as a removal and addition. Hash collisions are possible. Duplicate
  keys in a single dump are rejected.
- `--zclaw` uses the local `tools/shader_pack.py` source enumerator to label
  matching keys in the terminal and CSV. `source_label` names the VM fragment
  program (e.g. `fox.mirror.vm`), the GL fullscreen specialization
  (`fox.mirror.fullscreen`) or the stage IR (`fox.mirror.fragment`).
  Linked cat labels assume the rgb varying map from avatar_cat_gl.h.
  A blank label means no matching key in this checkout.
- `code` is the primary QPU program. On a screen draw the compiler can
  supply `plain`, which skips target texture rounding. The two variants
  share IR. Count that IR only once. `ir` rows contain stage IR only.
  Linked coordinate, vertex and fragment rows contain native code only.
- `raw`, `ir` and `pre` count original scalar instructions, optimized
  instructions and CPU work hoisted out of the per-pixel path. `raw_cost`
  uses the loop-weighted model in shader_tidy.c. `cost` is the compiler's
  reported cost. These estimates are distinct from elapsed time.
- `words` counts static 64-bit words. `active` counts words with one or
  more nonzero ALU opcodes whose conditions are not NEVER. `dual_pct`
  divides simultaneous ADD and MUL words by active words. Branch and
  load-immediate encodings are excluded from ALU counts. `nop` counts
  no-signal words with both ALU opcodes zero. Signaling waits are separate.
- `delay_filled` counts branch delay words with an active ALU or immediate
  load. `sfu_writes` counts writes to addresses 52–55. `tmu_requests`
  counts TMU S writes and `tmu_loads` counts load signals. None of these
  columns measures stalls, path frequencies, cycles or GPU utilization.
  Check image equality and measured pass times separately.
- For the compiler's linear texture stream, `tmu_peak_pending` is the
  maximum outstanding S requests on either single TMU. `tmu_gap_words`
  sums the intervening words between each request and its FIFO load.
  Overlapping intervals count separately. `tmu_adjacent_loads` counts
  zero-gap pairs. `scoreboard_span_words` includes the explicit wait
  and unlock words of the last complete pair, or is blank without a pair.
  These are static distances and do not model branches or hardware latency.
- Compare emits before, after and signed delta columns. Percentage deltas
  use percentage points. `ir_changed` and `code_changed` flag SHA-256
  differences even if lengths and counts are unchanged. Empty cells mean
  the comparison does not apply. A difference in bytes does not establish
  a difference in rendered output.

## Binary format

All fields are little-endian and packed. The header is `<8s6I` in Python
struct syntax. It contains `CZSHC001`, total bytes, record count, shader
hits, misses, retained bytes and a zero word. Linked records contribute
to the count but the counters concern the shader cache alone.

A record begins with `<Q16I`. The fields in order are FNV-1a64 of the
key bytes, kind, key length, nraw, n, npre, nk, words, plain_words, cost,
nv, uniforms, inputs, lookups, nown and two zero words. Kinds 0 to 2 are
QPU, vertex IR and fragment IR keyed by exact source bytes. Kinds 3 to 5
are linked coordinate, vertex and fragment programs keyed by two u32
source lengths, 32 varying-map bytes, then vertex and fragment source.
No source text is included.

The next nraw, n and npre instructions are `<BBBBiiii` with op, cc, closed,
zero, d, a, b and c. Then come nk u32 constants, words u64 primary words
and plain_words u64 screen words. No alignment padding occurs between
records. The IR digest includes counts, compiler metadata, all three
instruction arrays and the constants. It excludes lengths of native code.

## Repeated cat measurements

Run `python3 tools/catbench_compare.py batch build/series.czb` once.
On each build run `python3 tools/czterm.py batch -f build/series.czb --out build/before`
and change the second output directory to build/after. Use the same
diagnostic flags, meshes and shaders for both. Compare using
`python3 tools/catbench_compare.py compare build/before/log.txt build/after/log.txt --csv build/times.csv`.
The first triplet primes the caches. The remaining 12 triplets exclude
the per-skin warmup and frame zero in each scene. Read the two execution
orders and direct timings alongside the pooled median. The median of
paired ratios can differ substantially from the ratio of medians.

### Fullscreen variants

The in-memory shader cache deep-copies the bounded variant set and
charges its arrays to the same entry. The fullscreen GL path can drop
the variants to meet the context budget. Each private build pack record
ends with a 32-bit presence bitmap followed by independent child programs
in mask order. Rebuild the pack with its kernel. The portable shcache
dump still reports the generic program only. Use per-pass TMU counters
to check actual draw-time selection.
