/* Data for the music self test (-D CZ_SELFTEST_MUSIC); prepared by
 * tests/host/music/mkselftest.sh into build/music/selftest/. */
#ifdef CZ_SELFTEST_MUSIC
#define BLOB(sym, file)                     \
    .section .rodata.cz_mst, "a";           \
    .balign 16;                             \
    .global sym;                            \
sym:                                        \
    .incbin file;                           \
    .global sym##_end;                      \
sym##_end:                                  \
    .byte 0

BLOB(cz_mst_t_mp3, "build/music/selftest/t.mp3")
BLOB(cz_mst_t_mp3_ref, "build/music/selftest/t_mp3.ref")
BLOB(cz_mst_t_flac, "build/music/selftest/t.flac")
BLOB(cz_mst_t_flac_ref, "build/music/selftest/t_flac.ref")
BLOB(cz_mst_t_ogg, "build/music/selftest/t.ogg")
BLOB(cz_mst_t_ogg_ref, "build/music/selftest/t_ogg.ref")
BLOB(cz_mst_bench_mp3, "build/music/selftest/bench.mp3")
BLOB(cz_mst_bench_flac, "build/music/selftest/bench.flac")
BLOB(cz_mst_bench_ogg, "build/music/selftest/bench.ogg")
#endif
