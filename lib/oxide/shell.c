#include <cz/czc.h>
#include <cz/esbuild.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include <cz/tgl.h>
#include <string.h>
#include <stdio.h>
#include <cz/vfs.h>
#include "../node/view.h"
#include "io.h"
#include "../node/stdin.h"
#include "../node/limit.h"

#define OXIDE_STACK (1u << 20)         /* lib.rs derives the limits of a VM from it */
extern int oxide_execute(const u8 *data, size_t size, bool cached, bool gui, bool emit);

typedef struct {
    struct { const void *p; size_t n; } *code;
    size_t ncode, code_cap;
} code_list_t;

#ifdef CZ_WEB
#include <cz/resident.h>
#include <cz/services.h>
#include "../web/beside.h"
#define PAGE_BLOCKS 23
typedef struct { void *free[33], *slabs; u8 *at, *end; size_t bytes; u32 out; void *heap; } small_t;      /* small.inc */
#endif

typedef struct {
#ifdef CZ_OXIDE_WORKERS
    struct oxide_worker *workers[2];
    int next_worker;
#endif
    cz_tty_t *tty;
    node_view_t *view;
    node_io_t io;
    const char *input;
    bool tests, literal, prepare, emit, stopped, reading, exiting, page;
    int argc, exit_code;
    size_t limit, live, peak, stack_floor;
    u8 allocations;
#ifdef CZ_OXIDE_METRICS
    u64 start_us, ready_us;
    bool cache_hit;
    size_t image_bytes;
    u64 entry_us;
#endif
#ifdef CZ_FRAME_STATS
    size_t frame[4];
#endif
    char **argv;
    int status;
    cz_sem_t done;
    /* machine code of this VM; all of it is freed when oxide_execute() returns */
    code_list_t jit;
#ifdef CZ_WEB
    small_t small;                       /* .heap: all memory of a page comes from there */
    void *block[PAGE_BLOCKS];
#endif
} launch_t;

/* Jobs, allocator callbacks and the frontend run on the VM thread.
 * The scheduler restores its context on every wake, including nested I/O. */
#ifdef CZ_WEB
static launch_t *the_page;               /* its scripts may be on a worker, which has no threads (lib/web/beside.c) */
static launch_t *current_vm(void)        /* asked for each allocation: a look at the stack is cheaper than one at the core */
{
    return (uintptr_t)__builtin_frame_address(0) - web_side_stack < WEB_SIDE_STACK ? the_page : cz_thread_context();
}
static void *page_resize(launch_t *r, void *p, size_t n);        /* small.inc */
#else
static launch_t *current_vm(void) { return cz_thread_context(); }
#endif
static int load_czc_file(launch_t *r, const char *path, bool installed, u8 **bytes,
                         size_t *len, bool *hit, char error[256])
{
    *bytes=cz_czc_read(path,len);
    *hit=*bytes!=NULL;
    if (*hit) return 0;
    if (installed && !strncmp(path,"/sd/apps/",9)) return 1;
    cz_czc_info_t info;
    int rc=cz_czc_build(r->tty,path,NULL,0,error,256,&info);
    if (rc==130 || cz_proc_stopping()) return 130;
    if (rc) return rc;
    *bytes=cz_czc_read(path,len);
    if (!*bytes) { strlcpy(error,"CZC validation failed",256); return 1; }
    return 0;
}
#ifdef CZ_OXIDE_WORKERS
static u8 *image_read_path(const char *,const u8 *,size_t *);
void give(void *);
#include "workers.h"
#endif
#ifdef CZ_WEB
void web_js_yield(void);   /* lib/web/js.c */
typedef struct ahead ahead_t;   /* ahead.inc */
static size_t *ahead_floor(void);
static void ahead_panic(void);
#endif
size_t *oxide_stack_floor(void) {
#ifdef CZ_WEB
    size_t *floor = ahead_floor();
    if (floor) return floor;
#endif
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) return &ow_self()->floor;
#endif
    return &current_vm()->stack_floor;
}

/* Match the Hono benchmark accounting, including the heap block header. */
void *take(size_t n)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) return cz_private_resize(ow_self()->heap,NULL,n);
#endif
    launch_t *r = current_vm();
    // Bytecode compilation and teardown can allocate for hundreds of ms
    // without entering the interpreter. Never run JS jobs from this path.
#ifdef CZ_WEB
    if (r->page) {
        if (++r->allocations == 0 && !cz_res_on_worker() && cz_should_yield()) web_js_yield();
        return page_resize(r,NULL,n);
    }
#endif
    if (++r->allocations == 0 && cz_should_yield()) cz_yield();
    void *p = cz_malloc(n);
    if (p) {
#ifdef CZ_FRAME_STATS
        r->frame[0]++;
        r->frame[1]+=n;
#endif
        r->live += cz_malloc_usable_size(p) + 32;
        if (r->live > r->peak) r->peak = r->live;
    }
    return p;
}
void give(void *p)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) {
        if (p) cz_private_resize(ow_self()->heap,p,0);
        return;
    }
#endif
#ifdef CZ_WEB
    if (current_vm()->page) {
        if (p) page_resize(current_vm(),p,0);
        return;
    }
#endif
    if (p) current_vm()->live -= cz_malloc_usable_size(p) + 32;
    cz_free(p);
}
void *oxide_resize(void *p, size_t size)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) return cz_private_resize(ow_self()->heap,p,size);
#endif
    launch_t *r = current_vm();
#ifdef CZ_WEB
    if (r->page) return page_resize(r,p,size);
#endif
    uintptr_t address = (uintptr_t)p;
    size_t old = cz_malloc_usable_size(p) + 32;
    void *q = cz_realloc(p, size);
    if (!q) return NULL;
#ifdef CZ_FRAME_STATS
    r->frame[2]++;
    r->frame[1]+=size;
#endif
    size_t next = cz_malloc_usable_size(q) + 32;
    size_t high = r->live + next - ((uintptr_t)q == address ? old : 0);
    if (high > r->peak) r->peak = high;
    r->live = r->live - old + next;
    return q;
}
#ifdef CZ_WEB
static launch_t *page_vm(void)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) return NULL;
#endif
    launch_t *r = current_vm();
    return r->page ? r : NULL;
}
#include "small.inc"
#else
void *oxide_take(size_t n) { return take(n); }
void oxide_give(void *p, size_t n) { (void)n; give(p); }
void *oxide_grow(void *p, size_t old, size_t n) { (void)old; return oxide_resize(p, n); }
#endif
size_t oxide_memory(int field)
{
    launch_t *r = current_vm();
    if (field == 0) return r->live;
    if (field == 1) return r->peak;
    if (field == 2) return r->io.budget;
    return r->io.used;
}
void report(const char *msg)
{
#ifdef CZ_WEB
    if (cz_res_on_worker()) return;
#endif
    CZ_LOGD("oxide", "%s", msg);
}
void panic_report(void)
{
#ifdef CZ_WEB
    ahead_panic();
#endif
    cz_panic("Oxide panic");
}
void oxide_write(const u8 *p, size_t n) {
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) { ow_error(ow_self(),p,n); return; }
#endif
    cz_tty_write(current_vm()->tty, p, n);
}

void publish_code(const void *p, size_t size)
{
#ifdef CZ_OXIDE_WORKERS
    ow_t *w=ow_self();
    code_list_t *r=w?&w->jit:&current_vm()->jit;
#else
    code_list_t *r=&current_vm()->jit;
#endif
    if (r->ncode == r->code_cap) {
        size_t cap = r->code_cap ? 2 * r->code_cap : 32;
        size_t bytes=cap*sizeof(*r->code);
#ifdef CZ_WEB
        launch_t *page = page_vm();
        void *list = page ? page_resize(page,r->code,bytes) :
#ifdef CZ_OXIDE_WORKERS
                     w ? cz_private_resize(w->heap,r->code,bytes) :
#endif
                     cz_realloc(r->code,bytes);
#elif defined(CZ_OXIDE_WORKERS)
        void *list = w ? cz_private_resize(w->heap,r->code,bytes) : cz_realloc(r->code,bytes);
#else
        void *list = cz_realloc(r->code,bytes);
#endif
        if (!list) cz_panic("Oxide: out of memory for machine code");
        r->code = list;
        r->code_cap = cap;
    }
    r->code[r->ncode].p = p;
    r->code[r->ncode++].n = size;
    cz_icache_sync(p, size);
    cz_exec_add(p, size);
}

static void retire_code(code_list_t *r)
{
    while (r->ncode) {
        r->ncode--;
        cz_exec_remove(r->code[r->ncode].p, r->code[r->ncode].n);
    }
#ifdef CZ_OXIDE_WORKERS
    ow_t *w=ow_self();
    if(w) cz_private_resize(w->heap,r->code,0);
    else
#endif
#ifdef CZ_WEB
    if (page_vm()) page_resize(page_vm(),r->code,0);
    else
#endif
        cz_free(r->code);
    r->code = NULL;
    r->code_cap = 0;
}

#ifdef CZ_WEB
int web_js_poll(void);      /* lib/web/js.c */
#endif
/* Compiled loops call this directly, the interpreter through Host::interrupt. */
int native_poll(void)
{
#ifdef CZ_OXIDE_WORKERS
    if (ow_self()) return !cz_res_checkpoint(&ow_self()->res,false);
#endif
#ifdef CZ_WEB
    if (current_vm()->page) return web_js_poll();
#endif
    if (cz_should_yield()) cz_yield();
    if (current_vm()->exiting) return 1;
    if (cz_proc_stopping() || (!current_vm()->view && !current_vm()->reading && cz_shell_check_input(current_vm()->tty))) current_vm()->stopped = true;
    return current_vm()->stopped;
}

void oxide_buffer_free(const u8 *p) { node_buffer(&current_vm()->io, (void *)p, 0); }
node_io_t *oxide_io(void) { return &current_vm()->io; }
bool oxide_active(void) { return current_vm()->reading || current_vm()->io.active > current_vm()->io.unreferenced; }
void oxide_reading(bool state) { current_vm()->reading = state; }
int oxide_stdin(u8 *buf)
{
    if (!current_vm()->reading) return 0;
    int n = node_read_line(current_vm()->tty, buf);
    if (n < 0) current_vm()->stopped = true;
    return n;
}
void oxide_exit(int code) { current_vm()->exiting = true; current_vm()->exit_code = code; }
const char *oxide_arg(int index)
{
    return index >= 0 && index < current_vm()->argc ? current_vm()->argv[index] : NULL;
}

static void wake(void *sem) { cz_sem_post(sem); }

#include "bytecode.h"

static int execute_js(launch_t *r, const u8 *src, size_t len, bool cached)
{
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    r->peak = r->live;
    r->io.budget = r->limit ? CZ_MIN(r->limit, heap.free / 2) : heap.free / 2;
    if (!r->io.budget) return 1;
    r->io.tty = r->tty;
    cz_sem_init(&r->io.ready, 0);
    cz_proc_set_notify(&r->io.ready);
    cz_shell_watch_input(r->tty, wake, &r->io.ready);
    int rc = oxide_execute(src, len, cached, r->view != NULL, r->emit);
#ifdef CZ_OXIDE_WORKERS
    ow_shutdown(r);
#endif
    retire_code(&r->jit);
    cz_shell_watch_input(r->tty, NULL, NULL);
    cz_proc_set_notify(NULL);
    node_io_close(&r->io);
    oxide_fs_shutdown(&r->io);
    /* A stop observed inside a GUI callback can surface as a JS throw.
     * GUI entries bypass run(), so preserve its cancellation status here. */
    if (r->view && r->stopped) return 130;
    return rc;
}

/* Both file launchers consume the validated buffer directly. On a GUI
 * cache miss the caller can still run an in-memory bundle on read-only SD. */
static int execute_file(launch_t *r, bool *fallback)
{
    char error[256] = {0};
    size_t n;
#ifdef CZ_OXIDE_METRICS
    u64 start = cz_time_us(), build_us = 0;
#endif
    u8 *data;
    bool hit;
    int load_rc=load_czc_file(r,r->input,fallback!=NULL,&data,&n,&hit,error);
#ifdef CZ_OXIDE_METRICS
    r->cache_hit=hit;
    if (!hit) build_us=cz_time_us()-start;
#endif
    if (load_rc) {
        if (load_rc==130) return 130;
        if (fallback) *fallback=true;
        else cz_tty_printf(r->tty,"node: %s\n",error);
        return load_rc;
    }
#ifdef CZ_OXIDE_METRICS
    r->ready_us = cz_time_us();
#endif
    int rc = execute_js(r, data, n, true);
#ifdef CZ_OXIDE_METRICS
    if (!r->view)
        cz_tty_printf(r->tty, "oxide cache=%d build_us=%llu load_us=%llu run_us=%llu peak=%zu live=%zu fs_live=%zu\n",
                      (int)r->cache_hit, (unsigned long long)build_us,
                      (unsigned long long)(r->ready_us - start - build_us),
                      (unsigned long long)(cz_time_us() - r->ready_us),
                      r->peak, r->live, r->io.used);
#endif
    cz_free(data);
    return rc;
}

#include "test_runner.h"

static int execute(launch_t *r)
{
    if (r->tests) return execute_tests(r);
    char error[256] = {0};
    const char *ext = strrchr(r->input, '.');
    if (r->prepare || r->emit) {
        if (ext && !strcmp(ext, ".cjs")) {
            cz_tty_puts(r->tty, "node: CommonJS entries use the module loader\n");
            return 1;
        }
        if (r->emit) return execute_file(r, NULL);
        cz_czc_info_t info;
        int rc = cz_czc_build(r->tty, r->input, NULL, 0, error, sizeof(error), &info);
        if (rc) cz_tty_printf(r->tty, "node: %s\n", error);
        else cz_tty_printf(r->tty, "oxide %s %s.oxc (%zu bytes)\n",
                           info.cached ? "reused" : "prepared", r->input, (size_t)info.bytes);
        return rc;
    }
    if (r->literal || (ext && !strcmp(ext, ".cjs"))) {
        /* Compile eval as an ES module, including top-level await. CommonJS
         * entries use the same loader and cache as module.createRequire. */
        char path[CZ_PATH_MAX];
        if (cz_shell_path(r->tty, "[eval].mjs", path, sizeof(path))) return 1;
        if (strncmp(path, "/sd/", 4)) strlcpy(path, "/sd/[eval].mjs", sizeof(path));
        const char *src = r->literal ? r->input :
            "import {loadCommonJS} from 'node:module';loadCommonJS(process.argv[1],true);";
        char *bundle = NULL;
        int rc = cz_esbuild_preview(r->tty, path, src, strlen(src), error, sizeof(error), &bundle);
        if (rc) {
            cz_tty_printf(r->tty, "node: %s\n", error);
            return rc;
        }
        rc = execute_js(r, (const u8 *)bundle, strlen(bundle), false);
        cz_free(bundle);
        return rc;
    }
    return execute_file(r, NULL);
}

static void run(launch_t *r)
{
    void *previous = cz_thread_swap_context(r);
    r->status = execute(r);
    if (r->exiting) r->status = r->exit_code;
    if (r->stopped) r->status = 130;
    cz_thread_swap_context(previous);
}

#ifdef CZ_WEB
/* The scripts of one page of the Web app (page.rs): on a worker core, or on the caller's thread (lib/web/beside.c). */
int oxide_page_run(size_t budget)
{
    extern int oxide_page(void);
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    launch_t r = {.page = true};
    r.io.budget = CZ_MIN(budget, heap.free / 2);
    void *first = cz_malloc(PAGE_FIRST);
    if (!first) return 1;
    void *mem = r.small.heap = cz_private_heap_init(first, PAGE_FIRST);
    void *previous = cz_thread_swap_context(&r);
    the_page = &r;
    int rc = r.io.budget ? web_side_run(oxide_page, cz_setting_get_int("web.script_core", 1) != 0) : 1;
    retire_code(&r.jit);
    small_end(&r.small);
    the_page = NULL;
    cz_thread_swap_context(previous);
    CZ_LOGI("web", "scripts used %zu KB at most, %zu KB left", cz_private_peak(mem) / 1024, cz_private_used(mem) / 1024);
    for (int i = 0; i < PAGE_BLOCKS; i++)
        cz_free(r.block[i]);
    cz_free(first);
    return rc;
}
#endif

static void worker(void *arg)
{
    launch_t *r = arg;
    run(r);
    cz_sem_post(&r->done);
}

static int launch(cz_tty_t *tty, int argc, char **argv, bool job)
{
    size_t limit;
    if (node_memory_limit(tty, &argc, &argv, &limit)) return 1;
    bool tests = argc > 1 && !strcmp(argv[1], "--test");
    if (tests && argc>3) { cz_tty_puts(tty,"Usage: node --test [directory]\n"); return 1; }
    bool literal = argc > 1 && !strcmp(argv[1], "-e");
    bool prepare = argc > 1 && !strcmp(argv[1], "--prepare");
    bool emit = argc > 1 && !strcmp(argv[1], "--prepare-bytecode");
    int first = literal || prepare || emit ? 3 : 2;
    if (argc < first || ((prepare || emit) && argc != first)) {
        cz_tty_puts(tty, "Usage: node [--memory-limit-mib=N] /sd/file.ts [args] | node -e 'script' | node --prepare|--prepare-bytecode /sd/file.ts\n");
        return 1;
    }
    char path[CZ_PATH_MAX];
    if (tests) {
        if (cz_shell_path(tty,argc==3?argv[2]:".",path,sizeof(path))) return 1;
        first=argc;
    } else if (!literal && cz_shell_path(tty, argv[first-1], path, sizeof(path))) return 1;
    launch_t r = {.tty = tty, .tests=tests, .literal = literal, .prepare = prepare, .input = literal ? argv[2] : path,
                  .emit = emit, .limit = limit, .argc = argc - first, .argv = argv + first, .status = 1};
    if (job) run(&r);
    else {
        cz_sem_init(&r.done, 0);
        if (!cz_proc_thread_create("oxide", worker, &r, OXIDE_STACK, CZ_PRIO_NORMAL)) return 1;
        cz_sem_wait(&r.done, -1);
    }
    return r.status;
}

static int foreground(cz_tty_t *t, int n, char **v) { return launch(t, n, v, false); }
static int background(cz_tty_t *t, int n, char **v) { return launch(t, n, v, true); }
static const cz_shell_job_t node_job = {OXIDE_STACK, background};
CZ_SHELL_CMD_JOB(node, "node --test [directory] | node [--prepare|--prepare-bytecode] /sd/file.ts | node -e 'script' - Oxide", foreground, &node_job);

const char *oxide_entry(void);
void oxide_frame_done(size_t collections)
{
    launch_t *vm=current_vm();
    const size_t *stats=NULL;
#ifdef CZ_FRAME_STATS
    vm->frame[3]=collections;
    stats=vm->frame;
#endif
    node_frame_done(vm->view,vm->live,stats);
}

/* tglRun(source, frames, shot) and tglApi() of bindings.js. The sketch runs
 * on this VM's thread, in its own checked VM (docs/modules/tgl.md). */
#define SKETCH_REPORT 16384u
static int sketch_stop(void *unused) { return native_poll(); }
static const char *sketch(int n, const oxide_arg_t *args, oxide_result_t *out)
{
    if (!n) {
        const tgl_api_t *a;
        size_t size = 1, at = 0;
        for (int i = 0; (a = tgl_api(i)); i++) size += strlen(a->decl) + 1;
        char *list = cz_malloc(size);
        if (!list) return "Out of memory";
        for (int i = 0; (a = tgl_api(i)); i++) {
            const size_t len = strlen(a->decl);
            memcpy(list + at, a->decl, len);
            at += len;
            list[at++] = '\n';
        }
        list[at ? at - 1 : 0] = 0;
        out->text = out->owned = list;
        return NULL;
    }
    if (n != 3 || args[0].kind != OX_STR || args[1].kind != OX_NUM || args[2].kind != OX_STR)
        return "tglRun(source, {frames, shot})";
    const double f = args[1].value;
    const int frames = f >= 600 ? 600 : f > 0 ? (int)f : 0;      /* NaN: 0 */
    char *report = cz_malloc(SKETCH_REPORT);
    if (!report) return "Out of memory";
#ifdef CZ_ZCLAW
    node_river_pause();
#endif
    tgl_report(args[0].data, args[0].len, frames, args[2].len ? args[2].data : NULL,
               sketch_stop, NULL, report, SKETCH_REPORT);
#ifdef CZ_ZCLAW
    node_river_resume();
#endif
    out->text = out->owned = report;
    return NULL;
}

const char *oxide_bridge(int op,int n,const oxide_arg_t *args,oxide_result_t *out) {
    launch_t *vm=current_vm();
    if (op==16) return sketch(n,args,out);
    if (vm->view) {
        if (!op) {
            const char *err = oxide_widget(vm->view,n,args);
#ifdef CZ_OXIDE_METRICS
            if (!err && n == 1 && vm->start_us) {
                u64 now = cz_time_us();
                CZ_LOGI("jsapp", "mount_us=%llu prepare_us=%llu vm_us=%llu cache_hit=%d peak=%zu live=%zu image=%zu entry_us=%llu",
                        (unsigned long long)(now - vm->start_us),
                        (unsigned long long)(vm->ready_us - vm->start_us),
                        (unsigned long long)(now - vm->ready_us),
                        (int)vm->cache_hit, vm->peak, vm->live, vm->image_bytes,
                        (unsigned long long)vm->entry_us);
                vm->start_us = 0;
            }
#endif
            return err;
        }
#ifdef CZ_ZCLAW
        if (op==24 && n==5) {
            for(int i=0;i<n;i++)
                if(args[i].kind!=OX_NUM || !(args[i].value>=-1e8 && args[i].value<=1e8))
                    return "bad D3 argument";
            int skin=(int)args[0].value;
            if(skin!=0 && skin!=1 && skin!=2 && skin!=5 && skin!=9)return "bad D3 skin";
            out->kind=OX_BOOL;
            out->value=node_cat_frame(vm->view,skin,(float)args[1].value,(float)args[2].value,
                                      (int)args[3].value,(float)args[4].value);
            return NULL;
        }
        if (op==23 && !n) {
            out->kind=OX_BOOL;
            out->value=node_river_frame(vm->view);
            return NULL;
        }
#endif
        if (op==1) return oxide_surface(vm->view,n,args);
        if (op==7) { out->text=node_view_ime(vm->view); return NULL; }
        if (op==12) { out->text=node_view_commit(vm->view); return NULL; }
    }
#ifdef CZ_ZCLAW
    extern const char *zclaw_bridge(const char *,node_view_t *,int,int,const oxide_arg_t *,oxide_result_t *);
    return zclaw_bridge(oxide_entry(),vm->view,op,n,args,out);
#else
    return op==2?NULL:"Unknown device call";
#endif
}

#ifdef CZ_ZCLAW
int cz_zclaw_run(cz_tty_t *tty,int argc,char **argv) { return launch(tty,argc,argv,true); }
static int cmd_zclaw(cz_tty_t *tty, int argc, char **argv)
{
    extern int cz_zcode_generated(const char *tree, const char *name, bool jsx);
    char *args[66] = {"node", "/sd/zclaw/make.mjs"};
    extern bool cz_zclaw_ask(const char *tree, const char *text);
    const bool ask = argc == 4 && !strcmp(argv[1], "--ask");
    if (ask || (argc == 3 && !strcmp(argv[1], "--say"))) {
        if (cz_zclaw_ask(ask ? argv[2] : NULL, argv[argc - 1])) return 0;
        cz_tty_puts(tty, "zclaw: busy, switched off, or no such worktree\n");
        return 1;
    }
    if (argc < 4 || argc > 64) {
        cz_tty_puts(tty, "Usage: zclaw --say 'TEXT' | --ask TREE 'TEXT' | TREE NAME [--jsx|--hono] prompt... | --demo | --studio | --motion\n");
        return 1;
    }
    for (int i = 1; i < argc; ++i) args[i+1] = argv[i];
    int rc = launch(tty, argc+1, args, false);
    if (!rc && cz_zcode_generated(argv[1], argv[2], !strcmp(argv[3], "--jsx")))
        cz_tty_puts(tty, "Open the new file manually with Ctrl+O.\n");
    return rc;
}
CZ_SHELL_CMD(zclaw, "zclaw TREE NAME prompt... - create an Oxide app and open zcode", cmd_zclaw);
#endif

/* Signals are sticky. Check the action before sleeping, then re-evaluate
 * all event sources on wake, including timeout and process cancellation. */
int oxide_wait(int ms)
{
    if (native_poll()) return -1;
    if (current_vm()->view) {
        int action = node_view_action(current_vm()->view);
        if (action >= 0) return action;
    }
    if (ms) cz_sem_wait(&current_vm()->io.ready, ms);
    return -1;
}

size_t oxide_heap(bool total)
{
    cz_heap_stats_t stats;
    cz_heap_stats(&stats);
    return total ? stats.total : stats.free;
}

const char *oxide_cwd(void) { return cz_shell_cwd(current_vm()->tty); }
const char *oxide_entry(void) { return current_vm()->literal ? NULL : current_vm()->input; }

int node_view_vm(node_view_t *view, cz_tty_t *tty, const char *path, const char *src, size_t len)
{
    char *file = NULL;

    launch_t r = {.tty = tty, .view = view, .input = path};
#ifdef CZ_OXIDE_METRICS
    r.start_us = cz_time_us();
#endif
    void *previous = cz_thread_swap_context(&r);
    if (!src) {
        bool fallback = false;
        int status = execute_file(&r, &fallback);
        if (!fallback) {
            cz_thread_swap_context(previous);
            return status;
        }
    }
    if (!src && cz_read_file(path, &file, &len)) {
        cz_thread_swap_context(previous);
        return 1;
    }
    /* Previously installed apps are ESM. Bundle in memory without
     * replacing the user's source or writing a cache in /sd/apps. */
    static const char banner[] = "(async () => {\"use strict\"; let __czNamespaces;";
    if (file && strncmp(file, banner, sizeof(banner)-1)) {
        char *compiled = NULL, error[256] = {0};
        int status = cz_esbuild_preview(tty, path, file, len, error, sizeof(error), &compiled);
        cz_free(file);
        if (status) {
            cz_tty_puts(tty, error);
            cz_thread_swap_context(previous);
            return status;
        }
        file = compiled;
        len = strlen(file);
    }
#ifdef CZ_OXIDE_METRICS
    r.ready_us = cz_time_us();
#endif
    int rc = execute_js(&r, (const u8 *)(src ? src : file), len, false);
    cz_thread_swap_context(previous);
    cz_free(file);
    return rc;
}

/* Keep the same immutable entry for diagnostics and emit. An existing
 * destination must survive both compile errors and cancellation. */
static int cmd_tsc(cz_tty_t *tty, int argc, char **argv)
{
    char path[CZ_PATH_MAX], out[CZ_PATH_MAX];
    cz_stat_t st;
    if ((argc != 2 && argc != 3) || cz_shell_path(tty, argv[1], path, sizeof(path)) ||
        strncmp(path, "/sd/", 4) || cz_stat(path, &st) || st.is_dir || st.size > 128*1024 ||
        (argc == 3 && cz_shell_path(tty, argv[2], out, sizeof(out)))) {
        cz_tty_puts(tty, "Usage: tsc /sd/input.ts[x] [new.js] (max 128 KiB)\n");
        return 1;
    }
    char *src = NULL, *js = NULL;
    size_t n;
    if (cz_read_file(path, &src, &n)) return 1;
    char *msg = cz_malloc(65536);
    int rc = 1;
    if (!msg) goto done;
    *msg = 0;
    rc = cz_oxide_query(tty, src, n, msg, 65536, "check", 0, NULL, path);
    if (rc || *msg != '\n') {
        cz_tty_printf(tty, "%s\n", msg);
        rc = 1;
        goto done;
    }
    if (argc == 2) {
        cz_tty_puts(tty, "TypeScript OK\n");
        goto done;
    }
    if (cz_proc_stopping()) goto done;
    *msg = 0;
    rc = cz_esbuild_preview(tty, path, src, n, msg, 65536, &js);
    if (rc) {
        cz_tty_printf(tty, "%s\n", msg);
        goto done;
    }
    cz_stage_t *stage;
    rc = cz_stage_open(out, &stage, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC | CZ_O_EXCL, NULL);
    if (!rc) {
        size_t size = strlen(js);
        for (size_t pos = 0; pos < size && !rc && !cz_proc_stopping(); pos += 16384)
            rc = cz_stage_write(stage, js + pos, CZ_MIN(16384u, size - pos));
        int end = cz_stage_finish(stage, !rc && !cz_proc_stopping(), NULL);
        if (!rc) rc = end;
    }
    if (!cz_proc_stopping()) cz_tty_puts(tty, rc ? "Cannot create output\n" : "JavaScript saved\n");
done:
    cz_free(js);
    cz_free(msg);
    cz_free(src);
    return cz_proc_stopping() ? 130 : rc != 0;
}
CZ_SHELL_CMD(tsc, "tsc input.ts|tsx|jsx [new.js] - check and optionally bundle JS", cmd_tsc);

#ifdef CZ_ZCODE
/* Compiler output goes into the query buffer. No shell or VM is needed. */
static int discard(cz_tty_t *tty, const void *p, size_t n) { return (int)n; }
static int no_input(cz_tty_t *tty, void *p, size_t n, int ms) { return 0; }

int cz_ts_query(const char *src, size_t len, char *msg, size_t cap, const char *kind,
                u32 pos, const char *query, const char *path)
{
    if (!path || (strncmp(path, "/sd/", 4) && strncmp(path,"/wt/",4))) {
        strlcpy(msg, "Save to SD before checking", cap);
        return 1;
    }
    cz_tty_t tty = {.read = no_input, .write = discard};
    int rc = cz_oxide_query(&tty,src,len,msg,cap,kind,pos,query,path);
    cz_tty_release(&tty);
    return rc;
}
#endif
