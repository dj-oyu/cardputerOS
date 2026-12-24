/* Optional, device-produced Oxide image. The first 32 bytes identify the
 * validated CZC1 snapshot. Oxide verifies the OXBC format and checksum. */
#define IMAGE_LIMIT (4u * 1024 * 1024)

static bool image_path(const char *src, char path[CZ_PATH_MAX])
{
    size_t len = strlen(src);
    if (len + 5 > CZ_PATH_MAX || strncmp(src, "/sd/", 4)) return false;
    memcpy(path, src, len);
    memcpy(path + len, ".oxb", 5);
    return true;
}

static u8 *image_read_path(const char *src, const u8 *digest, size_t *size)
{
    char path[CZ_PATH_MAX];
    cz_file_t *f;
    if (!image_path(src,path) || cz_open(path, CZ_O_RDONLY, &f)) return NULL;
    i64 n = cz_fsize(f);
    u8 tag[32], *data = NULL;
    if (n > 32 && n <= IMAGE_LIMIT + 32 && cz_read(f, tag, 32) == 32 &&
        !memcmp(tag, digest, 32) && (size_t)(n - 32) <= current_vm()->io.budget) {
        *size = (size_t)(n - 32);
        data = take(*size);
        for (size_t at = 0; data && at < *size;) {
            ssize_t k = cz_read(f, data + at, CZ_MIN(*size - at, 16384u));
            if (k <= 0 || cz_proc_stopping()) {
                give(data);
                data = NULL;
                break;
            }
            at += (size_t)k;
            if (cz_should_yield()) cz_yield();
        }
    }
    if (cz_close(f)) { give(data); return NULL; }
    return data;
}

u8 *oxide_image_read(const u8 *digest, size_t *size)
{
    return image_read_path(current_vm()->input,digest,size);
}

bool oxide_image_write(const u8 *digest, const u8 *data, size_t size)
{
    char path[CZ_PATH_MAX];
    cz_stage_t *stage;
    if (!size || size > IMAGE_LIMIT || !image_path(current_vm()->input,path) || cz_proc_stopping() ||
        cz_stage_begin(path, &stage)) return false;
    bool ok = !cz_stage_write(stage, digest, 32);
    for (size_t at = 0; ok && at < size;) {
        size_t k = CZ_MIN(size - at, 16384u);
        ok = !cz_proc_stopping() && !cz_stage_write(stage, data + at, k);
        at += k;
        if (cz_should_yield()) cz_yield();
    }
    ok = ok && !cz_proc_stopping();
    if (cz_stage_finish(stage, ok, NULL) || !ok) return false;
    cz_tty_printf(current_vm()->tty, "oxide prepared %s (%zu bytes)\n", path, size + 32);
    return true;
}

void oxide_builtin_stats(u64 us, bool compiled)
{
#ifdef CZ_OXIDE_METRICS
    CZ_LOGI("oxide", "builtins_us=%llu static=%d init_peak=%zu init_live=%zu",
            (unsigned long long)us, (int)compiled, current_vm()->peak, current_vm()->live);
#else
    (void)us;
    (void)compiled;
#endif
}

void oxide_entry_stats(size_t bytes, u64 us)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) {
        ow_self()->entry_us=us;
        ow_self()->image_bytes=bytes;
        return;
    }
#endif
#ifdef CZ_OXIDE_METRICS
    launch_t *r = current_vm();
    r->image_bytes = bytes;
    r->entry_us = us;
    if (!r->view) cz_tty_printf(r->tty, "oxide image=%zu entry_us=%llu\n",
                               bytes, (unsigned long long)us);
#else
    (void)bytes;
    (void)us;
#endif
}
