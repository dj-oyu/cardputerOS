# libc (lib/libc, include/libc, include/cz/utf8.h)

The freestanding C library every module builds against (`-nostdinc -Iinclude/libc`; GCC itself
only provides `stdint.h stddef.h stdarg.h stdbool.h limits.h float.h` and the NEON headers).
The C99/POSIX subset an embedded OS and ported code (lwIP, dr_flac, stb_vorbis, minimp3) need:
libm, stdio on the VFS, exact printf/scanf, time, setjmp, wide chars and UTF-8 helpers.

## Files
| File | What |
|---|---|
| `math/` (nested module, 157 files) | libm from musl 1.2.5: every C99 double and float function (no long double). Each file names its origin; `COPYRIGHT` is musl's MIT licence. AArch64 versions of sqrt/fabs/floor/ceil/trunc/round/rint/nearbyint/fma/fmin/fmax/lrint/lround (+f) use single instructions |
| `printf.c` | printf family. musl's `printf_core` + `fmt_fp` in double: exact, correctly rounded `%f %e %g %a`, positional args (`%1$d`), `%m`, `%ls/%lc` (UTF-8), `%n`. Sinks: string, FILE |
| `scan.c` | strtod/strtof (musl floatscan, correctly rounded, hex floats, inf/nan), strtol family, sscanf/fscanf (`%d %i %u %x %o %c %s %[..] %f %e %g %a %n %p`, widths, `hh h l ll j z t L`, `*`, `%m`, positional) |
| `stdio_file.c`, `stdio_impl.h` | `FILE` on `cz/vfs.h`: modes `r w a` `+ b x`, 4 KiB buffer (lazy), `setvbuf`, fread/fwrite/fgets/fgetc/ungetc/fputc/fputs/getline/getdelim, fseek/ftell/fgetpos/rewind, feof/ferror/clearerr, fflush(NULL), remove/rename/perror. `stdout`/`stderr` go unbuffered to `cz_console_write`; `stdin` is always EOF |
| `time.c` | time, clock, clock_gettime (`REALTIME MONOTONIC BOOTTIME ...`), gettimeofday, nanosleep/usleep/sleep, gmtime(_r)/localtime(_r)/timegm/mktime (proleptic Gregorian, any 64-bit year), strftime (all C99/POSIX specifiers + `%k %l %P %s %+`, flags `- _ 0 ^`), strptime, asctime/ctime |
| `stdlib.c` | malloc family (kernel heap), qsort/qsort_r, bsearch, div family, rand/random/rand_r, abort, exit/atexit/_Exit, getenv (always NULL) |
| `string.c` | string.h/strings.h, strerror for every errno + CZ codes; C reference versions `cz_c_mem*`/`cz_c_str*` of the assembly routines |
| `arch/aarch64/*.S` | Arm optimized-routines v24.01 memcpy/memmove, memset, memcmp, strlen, strchr, strcmp (NEON, unaligned-safe, Normal memory only), plus setjmp/longjmp |
| `wchar.c` | wcs*/wmem*, UTF-8 mbrtowc/wcrtomb/mbsrtowcs/wcsrtombs (locale is always UTF-8), wcwidth |
| `utf8.c` | `cz/utf8.h`: strict decode (rejects overlongs, surrogates, > U+10FFFF; bad byte -> U+FFFD and 1 byte consumed), encode, code point count, validate, offset/prev/truncate on code point boundaries, display width (0 combining, 2 East Asian wide/emoji) |
| `misc.c` | setlocale/localeconv ("C" = "C.UTF-8"), signal/raise, POSIX read/write/isatty/access/unlink/rmdir/getpid/sysconf, fenv (FPCR/FPSR) |
| `selftest_libc.c` | target self test + string routine benchmark (`-D CZ_SELFTEST_LIBC`) |

Headers: `assert ctype endian byteswap errno fenv inttypes limits locale malloc math setjmp
signal stdio stdlib string strings time unistd wchar alloca sys/types sys/time`.

## Notes for users
* **Formatting is exact**: printf output matches glibc/musl byte for byte, and strtod/scanf are
  correctly rounded, so `"%.17g"` round-trips every double. Compile-time format checking
  works: all printf/scanf-like functions carry `format` attributes, and `PRI*`/`SCN*` follow LP64
  (`int64_t` is `long`: use `PRId64`, or `%ld`, never `%lld`, for `int64_t`).
* `math.h` maps `sqrt fabs floor ceil trunc round rint nearbyint fmin fmax copysign` (+f) to
  GCC builtins (single instructions). Accuracy: < 1 ULP for exp/log/pow/sin/cos (musl's
  tables); worst cases tan 4, exp10 3, erfc 8, tgamma 8 ULP. `errno` is not set by libm
  (`math_errhandling == MATH_ERREXCEPT`); check the result or use fenv.
* `FILE` streams have no lock: share one between threads only with your own mutex. Reads
  after writes (and vice versa) need an fseek/fflush in between, as C requires. Seeking past
  the end and then writing extends the file (contents of the gap depend on the VFS). `fflush` also calls
  `cz_fsync`, so the data is durable after it (FAT directory entry updated).
* `printf`/`puts` write to the kernel console unbuffered; use `cz_log` for log lines.
* `errno` is a single global (cooperative scheduler). Read it right after the failing call.
* Local time = UTC + setting `time.tz_offset_min` (minutes, clamped to +-24 h; no DST rules).
  `tm_gmtoff`/`tm_zone` ("UTC" or "+0530") are filled in. `mktime` normalises the fields.
* `malloc` memory is cacheable Normal memory. The assembly string routines assume Normal
  memory: don't use them on Device mappings (peripheral registers); use 32-bit accesses.
* `memset` zeroes with `DC ZVA` on real hardware only (`__cz_memset_zva`, set at
  `CZ_INIT_CORE`); under QEMU every `DC ZVA` is a helper call and plain stores are 2-4x faster.
* Wide chars: `wchar_t` is 32-bit unsigned (UTF-32). `mbstate_t` keeps partial sequences.

## Tests
* Host (macOS/Linux, ~20 s): `tests/host/libc/run.sh [suite]` with suites `string printf scanf
  time stdio misc math` (`NO_ASM=1` tests the C string routines instead of the assembly). lib/libc is compiled twice with the host compiler and every
  global gets a `czl_` prefix (`build/libc/host/prefix.h`), so our functions run next to
  the host libc in one process. shim.c implements the kernel/VFS APIs on POSIX.
  * string: asm (natively on arm64 hosts) and C versions vs host, sizes 0..700, every
    alignment, all memmove overlaps, strings ending at an unmapped guard page.
  * printf: 13 flags x 5 widths x 8 precisions for every conversion, 300k random doubles.
  * scanf: strtod/strtof on hard cases + 300k random decimal/hex strings (bit-exact,
    end pointer, ERANGE), strtol family on all bases, sscanf conversions, round trips.
  * time: gmtime_r/timegm over +-280000 years with denormalised fields, localtime/mktime
    with offsets, every strftime specifier over 30k dates, strptime, clocks and sleeping.
  * stdio: scripted cases + a fuzzer driving our FILE and the host FILE side by side
    (120 x 400 random reads/writes/seeks/ungetc in w+/a+/r+ with tiny and normal buffers).
  * misc: setjmp/longjmp (incl. d8), every Unicode scalar through encode/decode, wchar.
  * math: 600k random inputs per function vs host libm (ULP bounds above). Host libm is
    the inaccurate side for tan/erf/erfc/lgamma near negative roots (checked with mpmath).
* Target: `python3 tools/build.py -B build/<you> -j4 -D CZ_SELFTEST_LIBC` then
  `python3 tools/emu/czrun.py -k build/<you>/kernel8.img --expect "LIBC SELFTEST (PASSED|FAILED)"`
  (1094 checks: libm, printf/scanf, time, setjmp, UTF-8, FILE on /tmp, then the benchmark).

## Benchmark (QEMU TCG, MB/s, C reference vs assembly)
| | memcpy 64B | memcpy 4K | memcpy 1M | memmove 4K | memset 4K | memset0 1M | memcmp 4K | strlen 4K | strchr 4K | strcmp 4K |
|---|---|---|---|---|---|---|---|---|---|---|
| C | 100 | 65 | 63 | 574 | 16650 | 7244 | 53 | 1393 | 642 | 55 |
| asm | 1620 | 849 | 737 | 12190 | 25128 | 7767 | 653 | 2011 | 2931 | 419 |

The assembly is faster everywhere, so it is what's linked. `-D CZ_LIBC_NO_ASM` builds the C versions
under the standard names instead (setjmp stays assembly). QEMU numbers measure emulation cost, not
the A53's caches.

## Limitations
* No long double math (long double is 128-bit on AArch64: `%Lf`, `strtold` and `L` scanf go via
  double). No complex.h, no locale beyond C/UTF-8, no wide stdio (`fwprintf`, `wscanf`).
* `stdin` is always EOF, `getenv` is always NULL, `system`/`setenv`/`tmpfile` return ENOSYS,
  `signal` handlers only run on `raise`, `atexit` handlers are not called (`exit` ends the thread).
* `FILE` has no fileno/fdopen/popen/freopen(NULL, ...); `fopen` modes `t`/`e` are ignored.
* wcwidth uses compact, approximate range tables (CJK / Hangul / fullwidth / emoji = 2, combining
  marks = 0): good enough for a terminal, not a full UAX #11 implementation.
* strftime `%c %x %X` use the C locale formats; `%E`/`%O` modifiers are accepted and ignored.
