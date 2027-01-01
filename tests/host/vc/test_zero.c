/* services/video over the firmware model of mock_zero.c: pictures in lent memory, a size that changes,
 * closing in the middle, refusals, and memory the firmware does not give back. */
#include <string.h>
#include <cz/board.h>
#include <cz/smem.h>
#include <cz/video.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include "mock_vpu.h"
#include "mock_mmal.h"
#include "mock_zero.h"
#include "tcheck.h"

extern void (*shim_idle_hook)(void);
extern unsigned shim_heap_live(void);
extern bool mock_refuse_smem;

enum { AUS = 20 };
static u8 stream[AUS * 7];

typedef struct { unsigned n, w_last, bad; unsigned stop; } seen_t;

static int on_picture(const cz_i420_t *img, void *arg)
{
    seen_t *s = arg;
    s->n++;
    s->w_last = (unsigned)img->width;
    drive();                                  /* the decoder goes on meanwhile */
    for (int y = 0; y < img->height; y++)
        for (int x = 0; x < img->width; x++)
            s->bad += img->y[y * img->y_stride + x] != (u8)s->n;
    for (int i = 0; i < img->width * img->height / 4; i++)
        s->bad += img->u[i] != (u8)s->n || img->v[i] != (u8)s->n;
    return s->stop && s->n >= s->stop;
}

/* A whole stream; returns what cz_video_open_way() said. */
static int play(cz_video_way_t way, unsigned stop, seen_t *seen, cz_video_way_t *used)
{
    cz_video_session_t *s = NULL;
    memset(seen, 0, sizeof *seen);
    seen->stop = stop;
    int r = cz_video_open_way(&s, CZ_VIDEO_PRESENT_NONE, way);
    if (r < 0)
        return r;
    *used = cz_video_way(s);
    cz_video_stats_t st;
    int run = cz_video_run_mem(s, stream, sizeof stream, CZ_VIDEO_PRESENT_NONE, on_picture, seen, NULL, NULL, &st);
    CHECK(run == (stop ? -CZ_ECANCELED : 0), "run ends with %d", run);
    cz_video_close(s);
    return 0;
}

void test_zero(void)
{
    for (int i = 0; i < AUS; i++)
        memcpy(stream + i * 7, "\0\0\0\1\x65\x80\x11", 7);
    shim_idle_hook = drive;
    mmock_attach();
    cz_video_way_t used;
    seen_t seen;
    unsigned live = shim_heap_live();

    mzero_reset();                            /* the service alone */
    u32 h = 0;
    u8 *m = cz_memalign(4096, 8192);
    CHECK(cz_smem_lend(m, 8192, &h) == -CZ_ENOTCONN, "not open");
    CHECK(cz_smem_open() == 0 && cz_smem_open() == 0, "two users");
    CHECK(cz_smem_lend(m + 64, 4096, &h) == -CZ_EINVAL && cz_smem_lend(m, 100, &h) == -CZ_EINVAL, "whole pages only");
    CHECK(cz_smem_lend(m, 8192, &h) == 0 && h && cz_smem_lent() == 1, "lent");
    cz_smem_close();
    CHECK(mzero_lent() == 1, "one user left");
    mzero.keep = true;
    CHECK(cz_smem_take_back(h, 20) == -CZ_ETIMEDOUT && cz_smem_lent() == 1, "not released");
    cz_smem_close();                          /* stays open */
    CHECK(cz_smem_open() == 0, "reused");
    CHECK(cz_smem_take_back(h, 20) == -CZ_ETIMEDOUT, "asked again, freed once");
    mzero.keep = false;
    u32 late[5] = { 0x8000000Bu, CZ_PHYS_TO_BUS(m), 8192, 0x435A0001u, h };
    extern int mock_smem_port;
    mock_send_data((unsigned)mock_smem_port, late, sizeof late);
    CHECK(cz_smem_take_back(h, 50) == 0 && !cz_smem_lent(), "a late release counts");
    CHECK(cz_smem_take_back(h, 50) == -CZ_ENOENT, "unknown handle");
    cz_smem_close();
    cz_free(m);

    for (int round = 0; round < 2; round++) {
        mzero_reset();
        CHECK(play(CZ_VIDEO_WAY_AUTO, 0, &seen, &used) == 0 && used == CZ_VIDEO_WAY_ZERO, "zero copy is taken");
        CHECK(seen.n == AUS && !seen.bad && mzero_written() == AUS && !mzero_bulk(),
              "%u pictures, %u wrong bytes, %u written, %u by bulk", seen.n, seen.bad, mzero_written(), mzero_bulk());
        CHECK(!mzero_lent() && !cz_smem_lent() && shim_heap_live() == live, "everything came back");
    }

    mzero_reset();
    mzero.grow_at = 9;
    CHECK(play(CZ_VIDEO_WAY_ZERO, 0, &seen, &used) == 0, "a size change");
    CHECK(seen.w_last == 2 * MZERO_W && seen.n == AUS && !seen.bad, "%u pictures, last %u wide, %u wrong bytes",
          seen.n, seen.w_last, seen.bad);
    CHECK(!mzero_lent() && shim_heap_live() == live, "the buffers of both sizes came back");

    mzero_reset();
    CHECK(play(CZ_VIDEO_WAY_ZERO, 5, &seen, &used) == 0 && seen.n == 5, "closed in the middle");
    CHECK(!mzero_lent() && shim_heap_live() == live, "nothing kept");

    for (int k = 0; k < 4; k++) {             /* each refusal: copies instead, or an error if asked for zero */
        for (int must = 0; must < 2; must++) {
            mzero_reset();
            mock_refuse_smem = k == 0;
            mzero.mute = k == 1;
            mzero.refuse_param = k == 2;
            mzero.refuse_import = k == 3 ? 3 : 0;
            int r = play(must ? CZ_VIDEO_WAY_ZERO : CZ_VIDEO_WAY_AUTO, 0, &seen, &used);
            CHECK(must ? r < 0 : r == 0 && used == CZ_VIDEO_WAY_COPY && seen.n == AUS && mzero_bulk() == AUS,
                  "refusal %d, must %d: %d, %u pictures, %u by bulk", k, must, r, seen.n, mzero_bulk());
            CHECK(!mzero_lent() && !cz_smem_lent() && shim_heap_live() == live, "refusal %d: nothing kept", k);
            mock_refuse_smem = false;
        }
    }

    mzero_reset();
    mzero.grow_at = 9;
    CHECK(play(CZ_VIDEO_WAY_COPY, 0, &seen, &used) == 0 && used == CZ_VIDEO_WAY_COPY && !mzero_imports() &&
          seen.n == AUS && mzero_bulk() == AUS && seen.w_last == 2 * MZERO_W, "copies, with a size change");
    CHECK(shim_heap_live() == live, "nothing kept");
    shim_idle_hook = NULL;
    mmock_detach();
}
