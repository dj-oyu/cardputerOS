/* Extended ELF GL: trusted kernel compiler and private program, with a
 * directly shared VBO and RGB565 destination. The only values fetched
 * from mutable app pages after submission are vertex data and colours. */
extern int cz_webgl_elf_link(const char *vs, const char *fs, sl_native_t *out, bool grid) CZ_WEAK;

/* Cache the extent actually consumed by each FIFO. Driver-synthesized
 * width/height values do not require reading a user uniform bank. */
static unsigned linked_words(const sl_native_code_t *stage)
{
    unsigned words = 0;
    for (unsigned i = 0; i < stage->count && i < SL_NATIVE_INPUTS; ++i)
        if (stage->input[i] < GPU_LINK_VALUES && stage->input[i] >= words)
            words = stage->input[i] + 1;
    return words;
}

static i64 link_program(uproc_t *p, u64 vs, u64 fs, bool grid)
{
    /* The compiler can yield. Bound the temporary workspace across all
     * processes on core 0 without holding the V3D lock while compiling. */
    static bool compiling;
    if (!cz_webgl_elf_link) return -CZ_ENOSYS;
    if (compiling) return -CZ_EBUSY;
    if (p->gpu.link_fault) return -CZ_EIO;
    if (p->gpu.link_id == ~(u32)0) return -CZ_ENOSPC;
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    if (heap.free < PROC_RESERVE + (3u << 20)) return -CZ_ENOMEM;
    compiling = true;
    char *src = cz_malloc(2 * GPU_LINK_SOURCE);
    sl_native_t *next = cz_memalign(64, sizeof(*next));
    i64 rc = -CZ_ENOMEM;
    if (!src || !next) goto done;
    rc = -CZ_EINVAL;
    if (copy_str(p, src, vs, GPU_LINK_SOURCE) < 0 ||
        copy_str(p, src + GPU_LINK_SOURCE, fs, GPU_LINK_SOURCE) < 0)
        goto done;
    memset(next, 0, sizeof(*next));
    rc = cz_webgl_elf_link(src, src + GPU_LINK_SOURCE, next, grid);
    if (rc == -CZ_EINVAL) rc = -CZ_ENOSYS;
    if (rc) goto done;

    /* Wait for the preceding draw to finish before retiring its code.
     * A failed replacement leaves the previous handle valid. */
    cz_v3d_lock();
    if (p->gpu.link_fault) {
        rc = -CZ_EIO;
    } else {
        cz_free(p->gpu.linked);
        p->gpu.linked = next;
        p->gpu.vwords = CZ_MAX(linked_words(&next->cs), linked_words(&next->vs));
        p->gpu.fwords = linked_words(&next->fs);
        next = NULL;
        rc = ++p->gpu.link_id;
    }
    cz_v3d_unlock();
done:
    cz_free(next);
    cz_free(src);
    compiling = false;
    return rc;
}

/* Called with the recursive V3D lock held. Snapshot the request and both
 * scalar uniform banks. Only the kernel-linked stages select FIFO offsets,
 * attribute widths and shader code. No client-provided QPU program, TMU
 * configuration, DMA address or command list is accepted on this path. */
static i64 linked_draw(uproc_t *p, u64 va)
{
    us_gpu_linked_t u;
    if (!gpu_span(p, va, sizeof u, true) || copy_in(p, &u, va, sizeof u))
        return -CZ_EINVAL;
    if (p->gpu.link_fault) return -CZ_EIO;
    const sl_native_t *program = p->gpu.linked;
    if (!program || u.handle != p->gpu.link_id) return -CZ_ENOENT;
    unsigned bytes = program->attribute_words ? 4u * program->attribute_words : 32u;
    if (bytes > 32 || (u.vertices & 3) || (u.stride & 3) || u.stride < bytes ||
        u.stride > 252 || u.count < 3 || u.count > 65535 || u.count % 3 ||
        u.w > CZ_LCD_WIDTH || u.h > CZ_LCD_HEIGHT || (u.w & 7) ||
        u.clear > 65535 || u.faces > 3 || u.retain > 1)
        return -CZ_EINVAL;
    if ((u.clip_x || u.clip_y || u.clip_w || u.clip_h) &&
        (!u.clip_w || !u.clip_h || (u32)u.clip_x + u.clip_w > u.w ||
         (u32)u.clip_y + u.clip_h > u.h))
        return -CZ_EINVAL;
    size_t span = (size_t)(u.count - 1) * u.stride + bytes;
    const region_t *in = shared_region(p, u.vertices, span, GPU_MEM_STREAM);
    const region_t *out = picture_region(p, u.out, u.w, u.h, GPU_MEM_SURFACE);
    if (!in || !out || in == out)
        return -CZ_EINVAL;
    u32 vu[GPU_LINK_VALUES], fu[GPU_LINK_VALUES];
    if ((p->gpu.vwords && copy_in(p, vu, u.vu, p->gpu.vwords * sizeof(*vu))) ||
        (p->gpu.fwords && copy_in(p, fu, u.fu, p->gpu.fwords * sizeof(*fu))))
        return -CZ_EINVAL;
    if (cz_is_emulated()) return -CZ_ENOSYS;
    cz_v3d_linked_draw_t draw = {
        .program = program, .vertex_uniforms = vu, .fragment_uniforms = fu,
        .vertices = (const float *)(const void *)(in->mem + (u.vertices - in->va)),
        .out = (u16 *)(void *)(out->mem + (u.out - out->va)),
        .count = u.count, .vertex_stride = u.stride, .width = u.w, .height = u.h,
        .clip_x = u.clip_x, .clip_y = u.clip_y, .clip_w = u.clip_w, .clip_h = u.clip_h,
        .clear = (u16)u.clear, .faces = (u8)u.faces, .retain = u.retain != 0
    };
    /* The driver cleans the consumed vertex span and performs both
     * pre- and post-DMA cache maintenance on cached output. */
    int rc = cz_v3d_submit_linked(&draw);
    if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) {
        /* No proof that DMA stopped. Keep exactly this draw's code and
         * allocations out of the free lists even when the app exits. */
        p->gpu.link_fault = true;
        p->gpu.link_input = in;
        p->gpu.link_output = out;
    }
    if (rc) return rc;
    memset(&u.stats, 0, sizeof u.stats);
    if (cz_v3d_last_stats(&u.stats)) u.stats.vertex_count = u.count;
    return copy_out(p, va + offsetof(us_gpu_linked_t, stats), &u.stats, sizeof u.stats);
}
