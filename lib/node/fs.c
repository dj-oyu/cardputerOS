#ifdef CZ_NODE
#include "io.h"
#include <cz/vfs.h>
#include <string.h>

/* Only the VM touches settle[]. One worker owns the file handles. Each
 * buffer is charged to the VM backing budget, including queued writes. */
enum operation { READ, TEXT, WRITE, APPEND, MKDIR, MKDIR_P, LIST, STAT, UNLINK,
                 REMOVE, RENAME, ACCESS, BEGIN, CHUNK, COMMIT, DISCARD, OP_COUNT };
#define STREAMS 8
typedef struct job {
    struct job *next;
    JSValue settle[2];
    char path[CZ_PATH_MAX], dest[CZ_PATH_MAX];
    enum operation op;
    int32_t slot;
    int rc;
    cz_stat_t stat;
    u8 *data;
    size_t size;
} job_t;

typedef struct node_fs {
    cz_stage_t *streams[STREAMS];
    job_t *pending, *tail, *done, *last;
    unsigned count;
    bool stop;
    cz_sem_t work, exited;
} fs_t;

static void enqueue(job_t **head, job_t **tail, job_t *j)
{
    if (*tail) (*tail)->next = j;
    else *head = j;
    *tail = j;
}

static job_t *take(job_t **head, job_t **tail)
{
    job_t *j = *head;
    if (j) {
        *head = j->next;
        if (!*head) *tail = NULL;
        j->next = NULL;
    }
    return j;
}

static int transfer(node_io_t *io, job_t *j)
{
    if (j->op == WRITE || j->op == APPEND)
        return cz_publish_file(j->path, j->data, j->size, j->op == APPEND, &io->fs->stop);
    cz_file_t *file;
    int rc = cz_open(j->path, CZ_O_RDONLY, &file);
    if (rc) return rc;
    {
        i64 n = cz_fsize(file);
        if (n < 0) rc = (int)n;
        else if (n) {
            j->size = (size_t)n;
            j->data = node_buffer(io, NULL, j->size);
            if (!j->data) rc = -CZ_ENOMEM;
        }
    }
    size_t pos = 0;
    while (!rc && pos < j->size) {
        if (io->fs->stop) { rc = -CZ_ECANCELED; break; }
        size_t n = CZ_MIN(j->size - pos, 16384u);
        ssize_t got = cz_read(file, j->data + pos, n);
        if (got < 0) rc = (int)got;
        else if (!got) rc = -CZ_EIO;
        else pos += (size_t)got;
        if (pos < j->size) cz_yield();
    }
    int close_rc = cz_close(file);
    return rc ? rc : close_rc;
}

static int list(node_io_t *io, job_t *j)
{
    cz_dir_t *dir;
    int rc = cz_opendir(j->path, &dir);
    if (rc) return rc;
    cz_dirent_t entry;
    size_t cap = 0, count = 0;
    while ((rc = cz_readdir(dir, &entry)) > 0) {
        if (!strcmp(entry.name, ".") || !strcmp(entry.name, "..")) continue;
        size_t n = strlen(entry.name) + 1;
        if (j->size + n > cap) {
            cap = cap ? cap * 2 : 512;
            u8 *next = node_buffer(io, j->data, cap);
            if (!next) { rc = -CZ_ENOMEM; break; }
            j->data = next;
        }
        memcpy(j->data + j->size, entry.name, n);
        j->size += n;
        if (++count % 32 == 0) cz_yield();
        if (io->fs->stop) { rc = -CZ_ECANCELED; break; }
    }
    int close_rc = cz_closedir(dir);
    return rc ? rc : close_rc;
}

static int execute(node_io_t *io, job_t *j)
{
    cz_stage_t **stream = &io->fs->streams[j->slot];
    switch (j->op) {
    case BEGIN:
        if (*stream) return -CZ_EBUSY;
        return cz_stage_begin(j->path, stream);
    case CHUNK: return cz_stage_write(*stream, j->data, j->size);
    case COMMIT: case DISCARD: {
        int rc = cz_stage_finish(*stream, j->op == COMMIT, &io->fs->stop);
        *stream = NULL;
        return rc;
    }
    case READ: case TEXT: case WRITE: case APPEND: return transfer(io, j);
    case MKDIR: return cz_mkdir(j->path);
    case MKDIR_P: return cz_mkdir_p(j->path);
    case LIST: return list(io, j);
    case STAT: case ACCESS: return cz_stat(j->path, &j->stat);
    case UNLINK: case REMOVE: {
        if (j->op == REMOVE && (!strcmp(j->path, "/") || cz_is_mounted(j->path)))
            return -CZ_EPERM;
        int rc = cz_stat(j->path, &j->stat);
        if (rc) return rc;
        if (j->op == UNLINK && j->stat.is_dir) return -CZ_EISDIR;
        if (j->op == REMOVE && !j->stat.is_dir) return -CZ_ENOTDIR;
        return cz_unlink(j->path);
    }
    case RENAME: return cz_rename(j->path, j->dest);
    default: return -CZ_EINVAL;
    }
}

static void worker(void *arg)
{
    node_io_t *io = arg;
    fs_t *fs = io->fs;
    for (;;) {
        cz_sem_wait(&fs->work, -1);
        if (fs->stop) break;
        job_t *j = take(&fs->pending, &fs->tail);
        j->rc = execute(io, j);
        enqueue(&fs->done, &fs->last, j);
        cz_sem_post(&io->ready);
        cz_yield();
    }
    for (unsigned i = 0; i < STREAMS; ++i)
        if (fs->streams[i]) cz_stage_finish(fs->streams[i], false, NULL);
    cz_sem_post(&fs->exited);
}

static int path(JSContext *ctx, node_io_t *io, JSValueConst value, char *out)
{
    if (!JS_IsString(value)) return -CZ_EINVAL;
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, value);
    if (!s) return -CZ_ENOMEM;
    int rc = !n || strlen(s) != n ? -CZ_EINVAL : cz_shell_path(io->tty, s, out, CZ_PATH_MAX);
    JS_FreeCString(ctx, s);
    return rc;
}

static void free_job(node_io_t *io, job_t *j)
{
    node_buffer(io, j->data, 0);
    node_buffer(io, j, 0);
}

JSValue node_fs_start(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args)
{
    int32_t op;
    if (argc < 3 || !JS_IsNumber(args[1]) || JS_ToInt32(ctx, &op, args[1]) ||
        op < 0 || op >= OP_COUNT) return JS_NewInt32(ctx, -CZ_EINVAL);
    if (!io->fs) {
        fs_t *fs = node_buffer(io, NULL, sizeof(*fs));
        if (!fs) return JS_NewInt32(ctx, -CZ_ENOMEM);
        memset(fs, 0, sizeof(*fs));
        io->fs = fs;
        cz_sem_init(&fs->work, 0);
        cz_sem_init(&fs->exited, 0);
        if (!cz_thread_create("node-fs", worker, io, 64u << 10, CZ_PRIO_NORMAL)) {
            io->fs = NULL;
            node_buffer(io, fs, 0);
            return JS_NewInt32(ctx, -CZ_ENOMEM);
        }
    }
    fs_t *fs = io->fs;
    /* Reserve cleanup requests even when normal submissions are saturated. */
    if (fs->count >= (op == DISCARD ? 64 + STREAMS : 64))
        return JS_NewInt32(ctx, -CZ_EAGAIN);
    job_t *j = node_buffer(io, NULL, sizeof(*j));
    if (!j) return JS_NewInt32(ctx, -CZ_ENOMEM);
    memset(j, 0, sizeof(*j));
    j->op = op;
    int rc = op <= BEGIN ? path(ctx, io, args[2], j->path) : 0;
    if (op >= BEGIN) {
        int index = op == BEGIN ? 3 : 2;
        if (argc <= index || !JS_IsNumber(args[index]) ||
            JS_ToInt32(ctx, &j->slot, args[index]) || j->slot < 0 || j->slot >= STREAMS)
            rc = -CZ_EINVAL;
    }
    if (!rc && (op == RENAME || op == APPEND || op == WRITE || op == CHUNK) && argc < 4)
        rc = -CZ_EINVAL;
    if (!rc && op == RENAME) rc = path(ctx, io, args[3], j->dest);
    if (!rc && (op == WRITE || op == APPEND || op == CHUNK)) {
        bool string = JS_IsString(args[3]);
        const u8 *p = string ? (const u8 *)JS_ToCStringLen(ctx, &j->size, args[3])
                             : JS_GetUint8Array(ctx, &j->size, args[3]);
        if (!p && JS_HasException(ctx)) rc = -CZ_EINVAL;
        else if (j->size) {
            j->data = node_buffer(io, NULL, j->size);
            if (j->data) memcpy(j->data, p, j->size);
            else rc = -CZ_ENOMEM;
        }
        if (string) JS_FreeCString(ctx, (const char *)p);
    }
    if (rc) {
        free_job(io, j);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewInt32(ctx, rc);
    }
    JSValue promise = JS_NewPromiseCapability(ctx, j->settle);
    if (JS_IsException(promise)) { free_job(io, j); return promise; }
    enqueue(&fs->pending, &fs->tail, j);
    fs->count++;
    io->active++;
    cz_sem_post(&fs->work);
    return promise;
}

static JSValue result(JSContext *ctx, job_t *j)
{
    if (j->rc) return JS_NewInt32(ctx, j->rc);
    const char *data = j->data ? (const char *)j->data : "";
    if (j->op == TEXT) return JS_NewStringLen(ctx, data, j->size);
    if (j->op == READ) return JS_NewUint8ArrayCopy(ctx, (const u8 *)data, j->size);
    if (j->op != LIST && j->op != STAT) return JS_UNDEFINED;
    JSValue a = JS_NewArray(ctx);
    if (JS_IsException(a)) return a;
    if (j->op == STAT) {
        if (JS_SetPropertyUint32(ctx, a, 0, JS_NewInt64(ctx, j->stat.size)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 1, JS_NewBool(ctx, j->stat.is_dir)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 2, JS_NewInt64(ctx, j->stat.mtime * 1000)) < 0) goto fail;
    } else {
        unsigned i = 0;
        for (size_t off = 0; off < j->size; off += strlen(data + off) + 1) {
            JSValue name = JS_NewString(ctx, data + off);
            if (JS_IsException(name) || JS_SetPropertyUint32(ctx, a, i++, name) < 0) goto fail;
            if (!(i % 128)) cz_yield();
        }
    }
    return a;
fail:
    JS_FreeValue(ctx, a);
    return JS_EXCEPTION;
}

static void dispose(JSContext *ctx, node_io_t *io, job_t *j)
{
    JS_FreeValue(ctx, j->settle[0]);
    JS_FreeValue(ctx, j->settle[1]);
    free_job(io, j);
    io->active--;
    io->fs->count--;
}

JSValue node_fs_complete(JSContext *ctx, node_io_t *io)
{
    fs_t *fs = io->fs;
    if (!fs || !fs->done) return JS_FALSE;
    job_t *j = take(&fs->done, &fs->last);
    JSValue value = result(ctx, j);
    bool fail = j->rc != 0 || JS_IsException(value);
    if (JS_IsException(value)) value = JS_GetException(ctx);
    JSValue v = JS_Call(ctx, j->settle[fail], JS_UNDEFINED, 1, &value);
    JS_FreeValue(ctx, value);
    dispose(ctx, io, j);
    if (JS_IsException(v)) return v;
    JS_FreeValue(ctx, v);
    return JS_TRUE;
}

void node_fs_shutdown(JSContext *ctx, node_io_t *io)
{
    fs_t *fs = io->fs;
    if (!fs) return;
    fs->stop = true;
    cz_sem_post(&fs->work);
    cz_sem_wait(&fs->exited, -1);
    job_t *j;
    while ((j = take(&fs->pending, &fs->tail))) dispose(ctx, io, j);
    while ((j = take(&fs->done, &fs->last))) dispose(ctx, io, j);
    node_buffer(io, fs, 0);
    io->fs = NULL;
}
#endif
