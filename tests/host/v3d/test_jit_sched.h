/* Exercise both sides of the 16 KiB threshold on identical programs.
 * Leading NOPs disappear when the first block is packed. */
static void test_jit_sched(void)
{
    static u64 raw[1024], code[4096];
    static qsim_t input;
    static u32 streams[32];
    input.unif = streams;
    input.unif_words = 32;
    u64 before = 0, after = 0;
    unsigned shorter = 0, longer = 0;
    for (unsigned k = 1; k <= 512; k++) {
        qpt_seed = 0x9e3779b9u * k;
        u32 n = qpt_program(raw, 1024u, (k & 1) != 0);
        u32 lengths[2];
        for (u32 j = 0; j < 2; j++) {
            u32 words = 2048u + j;
            for (u32 i = 0; i < words - n; i++) code[i] = v3d_qpu_nop(QPU_SIG_NONE);
            memcpy(code + words - n, raw, n * sizeof(*raw));
            lengths[j] = v3d_qpu_schedule(code, words);
        }
        const char *why = qpt_compare(raw, n, code, lengths[1], &input, &before, &after);
        CHECK(lengths[0] && lengths[1] && !why, "compact schedule %u: %s", k, why ? why : "pack failed");
        shorter += lengths[1] < lengths[0];
        longer += lengths[1] > lengths[0];
    }
    CHECK(shorter && !longer, "compact schedules: %u shorter, %u longer", shorter, longer);
    if (shim_verbose) printf("  compact: %u shorter, %u longer\n", shorter, longer);
}
