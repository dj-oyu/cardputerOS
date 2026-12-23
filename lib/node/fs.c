#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#ifdef CZ_OXIDE_SHELL
#include "../oxide/io.h"
void *node_buffer(node_io_t *io, void *ptr, size_t size)
{
    size_t old = ptr ? cz_malloc_usable_size(ptr) : 0;
    if (!size) {
        io->used -= old;
        cz_free(ptr);
        return NULL;
    }
    if (size > io->budget || io->used - old > io->budget - size) return NULL;
    void *data = ptr ? cz_realloc(ptr, size) : cz_malloc(size);
    if (data) io->used = io->used - old + cz_malloc_usable_size(data);
    return data;
}
#else
#include "io.h"
#endif
#include <cz/vfs.h>
#include <string.h>

/* Only the VM touches settle[]. The first asynchronous request transfers
 * handle ownership from the VM to its FIFO worker until shutdown. Each
 * buffer is charged to the VM backing budget, including queued writes. */
enum operation { READ, TEXT, WRITE, APPEND, MKDIR, MKDIR_P, LIST, STAT, UNLINK,
                 REMOVE, RENAME, ACCESS, BEGIN, CHUNK, COMMIT, DISCARD,
                 OPEN_READER, READ_CHUNK, CLOSE_READER, COMMIT_APPEND,
                 READ_STAGE, SYNC_STAGE, SYNC_READER, TRUNCATE_STAGE, TRUNCATE_PATH, COPY_FILE,
                 OPEN_DIR, READ_DIR, CLOSE_DIR, STAT_READER, STAT_STAGE, STATFS, OP_COUNT };
#define STREAMS 8
#define BLOCK_SIZE 16384
typedef struct { u8 *data; size_t used; } pack_t;
typedef struct job {
    struct job *next;
#ifdef CZ_OXIDE_SHELL
    int token;
#else
    JSValue settle[2];
#endif
    char path[CZ_PATH_MAX], dest[CZ_PATH_MAX];
    enum operation op;
    int32_t slot;
    bool packed, sync;
    int rc;
    union { cz_stat_t stat; cz_fsinfo_t info; };
    u8 *data;
    u8 *borrowed;
    size_t size;
    int64_t offset;
} job_t;

typedef struct node_fs {
    cz_stage_t *streams[STREAMS];
    i64 deferred[STREAMS]; /* Logical cursor beyond EOF after a shrink. */
    cz_file_t *readers[STREAMS];
    cz_dir_t *dirs[STREAMS];
    pack_t packs[STREAMS]; /* VM owns each block until submission. */
    job_t *pending, *tail, *done, *last;
    unsigned count;
    bool stop, started;
    cz_sem_t work, exited, sync_done;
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
    if (j->sync && (j->op == WRITE || j->op == APPEND)) {
        cz_stage_t *stage;
        int rc = cz_stage_open(j->path, &stage, (int)j->offset, &io->fs->stop);
        if (rc) return rc;
        for (size_t pos = 0; pos < j->size; pos += BLOCK_SIZE) {
            rc = cz_stage_write(stage, j->borrowed + pos, CZ_MIN(BLOCK_SIZE, j->size - pos));
            if (rc || io->fs->stop) break;
            cz_yield();
        }
        if (!rc && j->op == APPEND) return cz_stage_append(stage, &io->fs->stop);
        int finish = cz_stage_finish(stage, !rc, &io->fs->stop);
        return rc ? rc : finish;
    }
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

static int read_entries(node_io_t *io, job_t *j, cz_dir_t *dir)
{
    if (!dir) return -CZ_EINVAL;
    int rc;
    cz_dirent_t entry;
    size_t cap = 0, count = 0;
    while ((rc = cz_readdir(dir, &entry)) > 0) {
        if (!strcmp(entry.name, ".") || !strcmp(entry.name, "..")) continue;
        size_t n = strlen(entry.name) + 1;
        if (j->size + n + 1 > cap) {
            cap = cap ? cap * 2 : 512;
            u8 *next = node_buffer(io, j->data, cap);
            if (!next) { rc = -CZ_ENOMEM; break; }
            j->data = next;
        }
        j->data[j->size++] = entry.is_dir;
        memcpy(j->data + j->size, entry.name, n);
        j->size += n;
        ++count;
        if (j->op == READ_DIR && count >= (size_t)j->offset) return 0;
        if (count % 32 == 0) cz_yield();
        if (io->fs->stop) { rc = -CZ_ECANCELED; break; }
    }
    return rc;
}

static int execute(node_io_t *io, job_t *j)
{
    cz_stage_t **stream = &io->fs->streams[j->slot];
    i64 *deferred = &io->fs->deferred[j->slot];
    cz_file_t **reader = &io->fs->readers[j->slot];
    if (!*stream && (j->op == CHUNK || j->op == READ_STAGE || j->op == TRUNCATE_STAGE ||
        j->op == SYNC_STAGE || j->op == COMMIT || j->op == COMMIT_APPEND)) return -CZ_EINVAL;
    if (!*reader && j->op == SYNC_READER) return -CZ_EINVAL;
    switch (j->op) {
    case OPEN_READER: {
        if (*reader) return -CZ_EBUSY;
        cz_file_t *file;
        int rc = cz_open(j->path, CZ_O_RDONLY, &file);
        if (rc) return rc;
        if (j->offset) {
            i64 size = cz_fsize(file);
            i64 pos = size < 0 ? size : cz_seek(file, CZ_MIN(j->offset, size), CZ_SEEK_SET);
            if (pos < 0) { cz_close(file); return (int)pos; }
        }
        *reader = file;
        return 0;
    }
    case TRUNCATE_PATH: return cz_truncate_file(j->path, (u64)j->offset, &io->fs->stop);
    case TRUNCATE_STAGE: {
        i64 pos = *deferred ? *deferred : cz_tell(cz_stage_view(*stream));
        if (pos < 0) return (int)pos;
        int rc = cz_stage_truncate(stream, (u64)j->offset, &io->fs->stop);
        if (!rc && pos > j->offset) *deferred = pos;
        return rc;
    }
    case SYNC_STAGE: return cz_fsync(cz_stage_view(*stream));
    case STAT_READER: return cz_fstat(*reader, &j->stat);
    case STAT_STAGE: return cz_stage_stat(*stream, &j->stat);
    case SYNC_READER: return cz_fsync(*reader);
    case READ_STAGE: case READ_CHUNK: {
        cz_file_t *file = j->op == READ_STAGE ? cz_stage_view(*stream) : *reader;
        if (!file) return -CZ_EINVAL;
        if (j->op == READ_STAGE && j->offset < 0 && *deferred) {
            i64 size = cz_fsize(file);
            if (size < 0) return (int)size;
            if (*deferred >= size) { j->size = 0; return 0; }
            i64 pos = cz_seek(file, *deferred, CZ_SEEK_SET);
            if (pos != *deferred) return pos < 0 ? (int)pos : -CZ_EIO;
            *deferred = 0;
        }
        /* Size the transfer before allocating. Most short files and EOF
         * probes would otherwise transiently charge a full 64 KiB block. */
        i64 saved = -1;
        if (!j->sync || j->offset >= 0) {
            i64 cursor = cz_tell(file);
            if (cursor < 0) return (int)cursor;
            i64 size = cz_fsize(file);
            if (size < 0) return (int)size;
            i64 start = j->offset >= 0 ? j->offset : cursor;
            if (start >= size) { j->size = 0; return 0; }
            j->size = CZ_MIN(j->size, (u64)(size - start));
            if (j->offset >= 0) saved = cursor;
        }
        if (!j->sync) {
            j->data = node_buffer(io, NULL, j->size);
            if (!j->data) return -CZ_ENOMEM;
        }
        if (j->offset >= 0) {
            i64 pos = cz_seek(file, j->offset, CZ_SEEK_SET);
            if (pos < 0) return (int)pos;
        }
        ssize_t n = cz_read(file, j->sync ? j->borrowed : j->data, j->size);
        if (saved >= 0) {
            i64 pos = cz_seek(file, saved, CZ_SEEK_SET);
            if (pos < 0) return (int)pos;
        }
        if (n < 0) return (int)n;
        /* Do not pin a full high-water block behind a retained short tail. */
        if (!j->sync && n > 0 && (size_t)n < j->size) {
            u8 *tail = node_buffer(io, j->data, (size_t)n);
            if (tail) j->data = tail;
        }
        j->size = (size_t)n;
        return 0;
    }
    case CLOSE_READER: {
        if (!*reader) return -CZ_EINVAL;
        int rc = cz_close(*reader);
        *reader = NULL;
        return rc;
    }
    case BEGIN:
        if (*stream) return -CZ_EBUSY;
        *deferred = 0;
        if (j->offset) return cz_stage_open(j->path, stream, (int)j->offset, &io->fs->stop);
        return cz_stage_begin(j->path, stream);
    case CHUNK: {
        const u8 *data = j->sync ? j->borrowed : j->data;
        if (j->offset >= 0)
            return cz_stage_write_at(*stream, data, j->size, j->offset, &io->fs->stop);
        if (*deferred && j->size) {
            cz_file_t *file = cz_stage_view(*stream);
            i64 size = cz_fsize(file);
            if (size < 0) return (int)size;
            if (*deferred > size) {
                int rc = cz_stage_write_at(*stream, data, j->size, *deferred, &io->fs->stop);
                if (rc) return rc;
                i64 end = cz_seek(file, 0, CZ_SEEK_END);
                if (end < 0) return (int)end;
                *deferred = 0;
                return 0;
            }
            i64 pos = cz_seek(file, *deferred, CZ_SEEK_SET);
            if (pos != *deferred) return pos < 0 ? (int)pos : -CZ_EIO;
            *deferred = 0;
        }
        return cz_stage_write(*stream, data, j->size);
    }
    case COMMIT: case COMMIT_APPEND: case DISCARD: {
        int rc = j->op == COMMIT_APPEND ? cz_stage_append(*stream, &io->fs->stop)
                                       : cz_stage_finish(*stream, j->op == COMMIT, &io->fs->stop);
        *stream = NULL;
        return rc;
    }
    case READ: case TEXT: case WRITE: case APPEND: return transfer(io, j);
    case MKDIR: return cz_mkdir(j->path);
    case MKDIR_P: return cz_mkdir_p(j->path);
    case LIST: {
        cz_dir_t *dir;
        int rc = cz_opendir(j->path, &dir);
        if (rc) return rc;
        rc = read_entries(io, j, dir);
        int err = cz_closedir(dir);
        return rc ? rc : err;
    }
    case OPEN_DIR:
        if (io->fs->dirs[j->slot]) return -CZ_EBUSY;
        return cz_opendir(j->path, &io->fs->dirs[j->slot]);
    case READ_DIR: return read_entries(io, j, io->fs->dirs[j->slot]);
    case CLOSE_DIR: {
        cz_dir_t *dir = io->fs->dirs[j->slot];
        io->fs->dirs[j->slot] = NULL;
        return dir ? cz_closedir(dir) : -CZ_EINVAL;
    }
    case STAT: case ACCESS: return cz_stat(j->path, &j->stat);
    case STATFS: return cz_fsinfo(j->path, &j->info);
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
    case COPY_FILE: return cz_copy_file(j->path, j->dest, j->offset != 0, &io->fs->stop);
    default: return -CZ_EINVAL;
    }
}

static void close_handles(fs_t *fs)
{
    for (unsigned i = 0; i < STREAMS; ++i) {
        if (fs->readers[i]) cz_close(fs->readers[i]);
        if (fs->dirs[i]) cz_closedir(fs->dirs[i]);
        if (fs->streams[i]) cz_stage_finish(fs->streams[i], false, NULL);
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
        if (j->sync) {
            // Only the VM submits jobs. It waits for this particular
            // result without draining callbacks or socket notifications.
            cz_sem_post(&fs->sync_done);
        } else {
            enqueue(&fs->done, &fs->last, j);
            cz_sem_post(&io->ready);
        }
        cz_yield();
    }
    close_handles(fs);
    cz_sem_post(&fs->exited);
}

static int prepare(node_io_t *io, int op, bool sync)
{
    if (!io->fs) {
        fs_t *fs = node_buffer(io, NULL, sizeof(*fs));
        if (!fs) return -CZ_ENOMEM;
        memset(fs, 0, sizeof(*fs));
        io->fs = fs;
    }
    fs_t *fs = io->fs;
    if (!sync && !fs->started) {
        cz_sem_init(&fs->work, 0);
        cz_sem_init(&fs->exited, 0);
        cz_sem_init(&fs->sync_done, 0);
        if (!cz_thread_create("node-fs", worker, io, 64u << 10, cz_thread_get_prio(cz_thread_self())))
            return -CZ_ENOMEM;
        fs->started = true;
    }
    /* Reserve cleanup requests even when normal submissions are saturated. */
    if (!sync && fs->count >= (op == DISCARD || op == CLOSE_READER || op == CLOSE_DIR ? 64 + 3 * STREAMS : 64))
        return -CZ_EAGAIN;
    return 0;
}

static void submit(node_io_t *io, job_t *j)
{
    fs_t *fs = io->fs;
    if (j->packed) {
        pack_t *p = &fs->packs[j->slot];
        j->data = p->data;
        j->size = p->used;
        *p = (pack_t){0};
    }
    enqueue(&fs->pending, &fs->tail, j);
    fs->count++;
    io->active++;
    cz_sem_post(&fs->work);
}

static void submit_sync(node_io_t *io, job_t *j)
{
    fs_t *fs = io->fs;
    j->sync = true;
    if (!fs->started) {
        j->rc = execute(io, j);
    } else {
        /* Preserve ordering without draining asynchronous completions. */
        enqueue(&fs->pending, &fs->tail, j);
        cz_sem_post(&fs->work);
        cz_sem_wait(&fs->sync_done, -1);
    }
}

static void free_job(node_io_t *io, job_t *j)
{
    node_buffer(io, j->data, 0);
    node_buffer(io, j, 0);
}

#ifdef CZ_OXIDE_SHELL
#include "../oxide/fs.inc"
#else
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

/* Stage only the bytes the VM can see now. Never give a JS-owned pointer
 * to the worker: the caller could mutate or detach it while I/O sleeps. */
JSValue node_fs_pack(JSContext *ctx, node_io_t *io, JSValueConst *args)
{
    uint32_t slot, offset;
    if (JS_ToUint32(ctx, &slot, args[1]) || JS_ToUint32(ctx, &offset, args[3]))
        return JS_EXCEPTION;
    if (!io->fs || slot >= STREAMS || !io->fs->streams[slot])
        return JS_ThrowTypeError(ctx, "No active file stream");
    size_t size;
    const u8 *src = JS_GetUint8Array(ctx, &size, args[2]);
    if (!src) return JS_EXCEPTION;
    pack_t *p = &io->fs->packs[slot];
    if (offset >= size || p->used == BLOCK_SIZE)
        return JS_ThrowRangeError(ctx, "Invalid stream offset");
    if (!p->data) p->data = node_buffer(io, NULL, BLOCK_SIZE);
    if (!p->data) return JS_ThrowOutOfMemory(ctx);
    size_t n = CZ_MIN(size-offset, BLOCK_SIZE-p->used);
    memcpy(p->data+p->used, src+offset, n);
    p->used += n;
    return JS_NewInt32(ctx, p->used);
}

static JSValue result(JSContext *ctx, node_io_t *io, job_t *j);

JSValue node_fs_start(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args, bool sync)
{
    int32_t op;
    if (argc < 3 || !JS_IsNumber(args[1]) || JS_ToInt32(ctx, &op, args[1]) ||
        op < 0 || op >= OP_COUNT) return JS_NewInt32(ctx, -CZ_EINVAL);
    int status = prepare(io, op, sync);
    if (status) return JS_NewInt32(ctx, status);
    fs_t *fs = io->fs;
    job_t *j = node_buffer(io, NULL, sizeof(*j));
    if (!j) return JS_NewInt32(ctx, -CZ_ENOMEM);
    memset(j, 0, sizeof(*j));
    j->op = op;
    int rc = op <= BEGIN || op == OPEN_READER || op == OPEN_DIR || op == TRUNCATE_PATH || op == COPY_FILE || op == STATFS
           ? path(ctx, io, args[2], j->path) : 0;
    if (op >= BEGIN && op != TRUNCATE_PATH && op != COPY_FILE && op != STATFS) {
        int index = op == BEGIN || op == OPEN_READER || op == OPEN_DIR ? 3 : 2;
        if (argc <= index || !JS_IsNumber(args[index]) ||
            JS_ToInt32(ctx, &j->slot, args[index]) || j->slot < 0 || j->slot >= STREAMS)
            rc = -CZ_EINVAL;
    }
    if (!rc && op == READ_DIR && (argc < 4 || !JS_IsNumber(args[3]) ||
        JS_ToInt64(ctx, &j->offset, args[3]) || j->offset < 1 || j->offset > 128)) rc = -CZ_EINVAL;
    if (!rc && op == OPEN_READER && (argc < 5 || !JS_IsNumber(args[4]) ||
        JS_ToInt64(ctx, &j->offset, args[4]) || j->offset < 0)) rc = -CZ_EINVAL;
    if (!rc && op == BEGIN && argc >= 5 && !JS_IsUndefined(args[4]) &&
        (!JS_IsNumber(args[4]) || JS_ToInt64(ctx, &j->offset, args[4]) ||
         j->offset < 1 || j->offset > 0x7ff)) rc = -CZ_EINVAL;
    if (!rc && (op == TRUNCATE_STAGE || op == TRUNCATE_PATH) && (argc < 4 || !JS_IsNumber(args[3]) ||
        JS_ToInt64(ctx, &j->offset, args[3]) || j->offset < 0 || j->offset > 0xffffffffLL))
        rc = -CZ_EINVAL;
    if (!rc && !sync && (op == READ_CHUNK || op == READ_STAGE)) {
        int32_t n;
        if (argc < 4 || !JS_IsNumber(args[3]) || JS_ToInt32(ctx, &n, args[3]) ||
            n <= 0 || n > 65536) rc = -CZ_EINVAL;
        else j->size = (size_t)n;
    }
    if (!rc && (op == READ_CHUNK || op == READ_STAGE || op == CHUNK)) {
        j->offset = -1;
        if (argc >= 5 && !JS_IsUndefined(args[4]) &&
            (!JS_IsNumber(args[4]) || JS_ToInt64(ctx, &j->offset, args[4]) || j->offset < -1))
            rc = -CZ_EINVAL;
    }
    if (!rc && (op == RENAME || op == APPEND || op == WRITE || op == CHUNK) && argc < 4)
        rc = -CZ_EINVAL;
    if (!rc && op == COPY_FILE && (argc < 5 || !JS_IsNumber(args[4]) ||
        JS_ToInt64(ctx, &j->offset, args[4]) || j->offset < 0 || j->offset > 1)) rc = -CZ_EINVAL;
    if (!rc && (op == RENAME || op == COPY_FILE)) rc = path(ctx, io, args[3], j->dest);
    if (!rc && sync && (op == READ_CHUNK || op == READ_STAGE || op == CHUNK)) {
        /* The calling VM keeps its view rooted and cannot re-enter JS
         * until return. Never resize, transfer or free these bytes. */
        if (argc < 4) rc = -CZ_EINVAL;
        else {
            j->borrowed = JS_GetUint8Array(ctx, &j->size, args[3]);
            if (!j->borrowed || !j->size || j->size > 65536) rc = -CZ_EINVAL;
            else if (op != CHUNK) {
                JSValue buf = JS_GetTypedArrayBuffer(ctx, args[3], NULL, NULL, NULL);
                if (JS_IsException(buf) || JS_IsImmutableArrayBuffer(buf) == 1) rc = -CZ_EINVAL;
                JS_FreeValue(ctx, buf);
            }
        }
    } else if (!rc && op == CHUNK && JS_IsUndefined(args[3])) {
        if (!fs->packs[j->slot].used) rc = -CZ_EINVAL;
        else j->packed = true;
    } else if (!rc && sync && (op == WRITE || op == APPEND)) {
        /* args[3] remains rooted on the VM stack until the write returns. */
        if (argc < 5 || !JS_IsNumber(args[4]) || JS_ToInt64(ctx, &j->offset, args[4]) ||
            j->offset < 1 || j->offset > 0x7ff) rc = -CZ_EINVAL;
        else {
            j->borrowed = JS_GetUint8Array(ctx, &j->size, args[3]);
            if (!j->borrowed && JS_HasException(ctx)) rc = -CZ_EINVAL;
        }
    } else if (!rc && (op == WRITE || op == APPEND || op == CHUNK)) {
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
    if (sync) {
        submit_sync(io, j);
        JSValue value = result(ctx, io, j);
        free_job(io, j);
        return value;
    }
    JSValue promise = JS_NewPromiseCapability(ctx, j->settle);
    if (JS_IsException(promise)) { free_job(io, j); return promise; }
    submit(io, j);
    return promise;
}

static JSValue result(JSContext *ctx, node_io_t *io, job_t *j)
{
    if (j->rc) return JS_NewInt32(ctx, j->rc);
    if (j->sync && (j->op == READ_CHUNK || j->op == READ_STAGE))
        return JS_NewInt32(ctx, (int32_t)j->size);
    const char *data = j->data ? (const char *)j->data : "";
    if (j->op == TEXT) return cz_node_decode(ctx, data, j->size);
    if (j->op == READ || j->op == READ_CHUNK || j->op == READ_STAGE)
        return node_take_bytes(ctx, io, &j->data, j->size);
    bool stat = j->op == STAT || j->op == STAT_READER || j->op == STAT_STAGE;
    if (j->op != LIST && j->op != READ_DIR && !stat && j->op != STATFS) return JS_UNDEFINED;
    JSValue a = JS_NewArray(ctx);
    if (JS_IsException(a)) return a;
    if (j->op == STATFS) {
        const cz_fsinfo_t *v = &j->info;
        if (JS_SetPropertyUint32(ctx, a, 0, JS_NewUint32(ctx, v->type)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 1, JS_NewUint32(ctx, v->block_size)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 2, JS_NewInt64(ctx, v->total_bytes / v->block_size)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 3, JS_NewInt64(ctx, v->free_bytes / v->block_size)) < 0) goto fail;
    } else if (stat) {
        if (JS_SetPropertyUint32(ctx, a, 0, JS_NewInt64(ctx, j->stat.size)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 1, JS_NewBool(ctx, j->stat.is_dir)) < 0 ||
            JS_SetPropertyUint32(ctx, a, 2, JS_NewInt64(ctx, j->stat.mtime * 1000)) < 0 ||
            (j->op == STAT_READER && JS_SetPropertyUint32(ctx, a, 3,
                JS_NewUint32(ctx, j->stat.change_tag)) < 0)) goto fail;
    } else {
        unsigned i = 0;
        for (size_t off = 0; off < j->size; off += strlen(data + off) + 1) {
            bool directory = data[off++] != 0;
            JSValue name = JS_NewString(ctx, data + off);
            if (JS_IsException(name) || JS_SetPropertyUint32(ctx, a, i++, name) < 0) goto fail;
            if ((j->op == READ_DIR || j->sync) &&
                JS_SetPropertyUint32(ctx, a, i++, JS_NewBool(ctx, directory)) < 0)
                goto fail;
            if (!(i % 128)) cz_yield();
        }
    }
    return a;
fail:
    JS_FreeValue(ctx, a);
    return JS_EXCEPTION;
}

#endif

static void dispose(node_io_t *io, job_t *j)
{
    pack_t *p = &io->fs->packs[j->slot];
    if (j->packed && !p->data) {
        p->data = j->data;
        j->data = NULL;
    }
    if (j->op == COMMIT || j->op == COMMIT_APPEND || j->op == DISCARD) {
        node_buffer(io, p->data, 0);
        *p = (pack_t){0};
    }

    free_job(io, j);
    io->active--;
    io->fs->count--;
}

#ifdef CZ_NODE
static void release(JSContext *ctx, node_io_t *io, job_t *j)
{
    JS_FreeValue(ctx, j->settle[0]);
    JS_FreeValue(ctx, j->settle[1]);
    dispose(io, j);
}

JSValue node_fs_complete(JSContext *ctx, node_io_t *io)
{
    fs_t *fs = io->fs;
    if (!fs || !fs->done) return JS_FALSE;
    job_t *j = take(&fs->done, &fs->last);
    JSValue value = result(ctx, io, j);
    bool fail = j->rc != 0 || JS_IsException(value);
    if (JS_IsException(value)) value = JS_GetException(ctx);
    JSValue v = JS_Call(ctx, j->settle[fail], JS_UNDEFINED, 1, &value);
    JS_FreeValue(ctx, value);
    release(ctx, io, j);
    if (JS_IsException(v)) return v;
    JS_FreeValue(ctx, v);
    return JS_TRUE;
}

void node_fs_shutdown(JSContext *ctx, node_io_t *io)
#else
void oxide_fs_shutdown(node_io_t *io)
#endif
{
    fs_t *fs = io->fs;
    if (!fs) return;
    fs->stop = true;
    if (fs->started) {
        cz_sem_post(&fs->work);
        cz_sem_wait(&fs->exited, -1);
    } else close_handles(fs);
    job_t *j;
    while ((j = take(&fs->pending, &fs->tail)) || (j = take(&fs->done, &fs->last))) {
#ifdef CZ_NODE
        release(ctx, io, j);
#else
        dispose(io, j);
#endif
    }
    for (unsigned i = 0; i < STREAMS; ++i) node_buffer(io, fs->packs[i].data, 0);
    node_buffer(io, fs, 0);
    io->fs = NULL;
}
#endif
