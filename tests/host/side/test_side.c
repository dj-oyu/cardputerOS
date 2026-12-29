/* lib/web/side.c with threads as cores.  With SIDE_TRACE every access to the queue's positions is a line for
 * formal/side/Replay.lean, written under one lock with the access; without, the accesses are the real ones (for TSan). */
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include "side_hooks.h"
#include "../../../lib/web/side.h"

enum { PUT = 3, OPS = 400 };
static FILE *out;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
void trace_lock(void) { pthread_mutex_lock(&lock); }
void trace_unlock(void) { pthread_mutex_unlock(&lock); }
void trace(const char *what, long n)
{
    if (!out) return;
    if (n < 0) fprintf(out, "%s\n", what);
    else fprintf(out, "%s %ld\n", what, n);
}

static char applied_line[40];
char *trace_applied = applied_line;
static side_t Q;
static sem_t go, left, bell;
static int core;                 /* 1..3: a worker; 4: at home */
static bool ended, alone;        /* alone: no core to be had */
static unsigned seed;
static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s (seed %u)\n", __FILE__, __LINE__, #x, seed); fails++; } } while (0)

/* the renderer: the last number put, and all of them added up in turn */
static long doc, sum, posts, calls, kicks, applied;
static u32 mix(u32 h, const void *p, size_t n) { for (const u8 *b = p; n--; ) h = (h ^ *b++) * 16777619u; return h; }

static size_t taken;
void *side_block(void *p, size_t n)
{
    if (!n) { size_t *b = (size_t *)p - 2; taken -= *b; memset(b, 0xdd, *b + 16); free(b); return NULL; }
    size_t *b = malloc(n + 16);
    *b = n; taken += n;
    return b + 2;
}
bool side_at_home(void) { return core == 4; }
void side_kick(side_t *q) { CHECK(core != 4); kicks++; sem_post(&bell); }
void side_leave(side_t *q)
{
    CHECK(core != 4);
    trace_lock(); trace("park", core - 1); trace_unlock();
    ended = false;
    sem_post(&left); sem_post(&bell);
    sem_wait(&go);
}
void side_do(side_t *q, const side_item_t *i, const u8 *s, const u8 *t)
{
    applied++;
    if (i->op == SIDE_CALL) { i->fn(i->arg); return; }
    CHECK(i->op == PUT && i->a[1] == (i32)i->sn && i->a[2] == (i32)mix(mix(1, s, i->sn), t, i->tn));
    doc = i->a[0];
    sum = (sum * 31 + doc) % 1000003;
    trace_value("put", doc);
}

typedef struct { long doc, sum; } answer_t;
static void read_doc(void *arg) { *(answer_t *)arg = (answer_t){ doc, sum }; trace_value("ask", doc); }

static long flush(void)
{
    answer_t x = { -1, -1 };
    side_call(&Q, read_doc, &x);
    trace_lock(); trace("take", x.doc); trace_unlock();
    calls++;
    return x.sum;
}

static void put(u32 *r, long v, long *was, long *all)
{
    static u8 big[SIDE_LENT + 1];
    *r = *r * 1103515245u + 12345;
    u32 kind = *r >> 16 & 63;
    size_t n = kind < 40 ? kind : kind < 60 ? kind * 9 : kind < 63 ? 30000 : 400000, tn = n % 7;
    memset(big, (int)v, n);
    i32 a[3] = { (i32)v, (i32)n, (i32)mix(mix(1, big, n), "abcdefg", tn) };
    if (!side_post(&Q, PUT, a, big, n, "abcdefg", tn)) {     /* too much is on its way */
        CHECK(n > 300000);
        flush();
        CHECK(side_post(&Q, PUT, a, big, n, "abcdefg", tn));
    }
    big[0] ^= 1;                 /* it was copied */
    posts++;
    *was = v;
    *all = (*all * 31 + v) % 1000003;
}

static void *scripts(void *arg)
{
    sem_wait(&go);
    u32 r = seed;
    long was = 0, all = 0;
    for (int i = 0; i < OPS; i++) {
        r = r * 1103515245u + 12345;
        if ((r >> 16) % 5) { put(&r, 1 + i, &was, &all); continue; }
        answer_t x = { -1, -1 };
        side_call(&Q, read_doc, &x);
        trace_lock(); trace("take", x.doc); trace_unlock();
        calls++;
        CHECK(x.doc == was && x.sum == all);         /* its own writes, in turn */
        if ((r >> 24) % 8 == 0 && core != 4) {     /* its turn is over, or it has to make room: another core */
            trace_lock(); trace("yield", core - 1); trace_unlock();
            sem_post(&left); sem_post(&bell);
            sem_wait(&go);
        }
    }
    CHECK(!side_post(&Q, PUT, (i32[3]){ 0 }, "", SIDE_LENT + 1, "", 0));
    CHECK(flush() == all);
    CHECK(taken == 0);           /* all blocks are back */
    trace_lock(); trace("finish", core - 1); trace_unlock();
    ended = true;
    sem_post(&left); sem_post(&bell);
    return NULL;
}

static void page(unsigned s, const char *file)
{
    seed = s;
    memset(&Q, 0, sizeof Q);
    doc = sum = taken = 0;
    core = 0;
    ended = false;
    sem_init(&go, 0, 0); sem_init(&left, 0, 0); sem_init(&bell, 0, 0);
    if (file) out = fopen(file, "wb");
    pthread_t t;
    trace_lock(); trace("submit", -1); trace_unlock();
    pthread_create(&t, NULL, scripts, NULL);
    unsigned r = s * 7 + 1;
    for (bool end = false; !end; ) {
        r = r * 1103515245u + 12345;
        core = alone || (r >> 16) % 6 == 0 ? 4 : 1 + (r >> 20) % 3;
        trace_lock(); trace("dispatch", core - 1); trace_unlock();
        sem_post(&go);
        if (core == 4) {
            sem_wait(&left);
            end = ended;
        } else for (;;) {
            sem_wait(&bell);
            bool out_ = !sem_trywait(&left);
            if (out_) end = ended;
            trace_lock(); trace("app", -1); trace_unlock();
            side_drain(&Q);
            if (out_) break;
        }
    }
    pthread_join(t, NULL);
    CHECK(Q.rd == Q.wr);
    trace_lock(); trace("halt", -1); trace("open", -1); trace("free", -1); trace("start", -1); trace_unlock();
    if (out) fclose(out);
    out = NULL;
}

int main(int argc, char **argv)
{
    int pages = argc > 1 ? atoi(argv[1]) : 50;
    for (int i = 1; i <= pages && !fails; i++) {
        alone = i % 5 == 0;
        page((unsigned)i, argc > 2 ? argv[2] : NULL);
    }
    CHECK(applied == posts + calls);
    CHECK(alone || kicks > 0);
    printf("side: %d pages, %ld posts, %ld calls, %ld kicks: %s\n", pages, posts, calls, kicks, fails ? "FAILED" : "ok");
    return fails != 0;
}
