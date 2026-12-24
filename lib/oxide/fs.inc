/* Result storage stays owned by the completed job until oxide_fs_release. */
typedef struct {
    int token, op, rc;
    const u8 *data;
    size_t size;
    i64 fields[4];
} completion_t;

static void describe_result(job_t *j, completion_t *result)
{
    *result = (completion_t){.token=j->token, .op=j->op, .rc=j->rc};
    if (j->rc) return;
    /* Only reads transfer bytes back to the VM. Writes still own their
     * input until dispose(), but return no payload. */
    if (j->op == READ || j->op == TEXT || j->op == READ_CHUNK ||
        j->op == READ_STAGE || j->op == LIST || j->op == READ_DIR) {
        result->data = j->data;
        result->size = j->size;
    }
    if (j->op == STAT || j->op == STAT_READER || j->op == STAT_STAGE) {
        result->fields[0] = j->stat.size;
        result->fields[1] = j->stat.is_dir;
        result->fields[2] = j->stat.mtime * 1000;
        result->fields[3] = j->stat.change_tag;
    } else if (j->op == STATFS) {
        result->fields[0] = j->info.type;
        result->fields[1] = j->info.block_size;
        result->fields[2] = j->info.total_bytes / j->info.block_size;
        result->fields[3] = j->info.free_bytes / j->info.block_size;
    }
}

/* Included by lib/node/fs.c. No VM pointers may outlive this call. */
static void dispose(node_io_t *io, job_t *j);

int oxide_fs_submit(int token, int op, const char *path, const char *dest, int slot,
                    i64 offset, const u8 *data, size_t size, completion_t *sync)
{
    node_io_t *io = oxide_io();
    if (op < 0 || op >= OP_COUNT || slot < 0 || slot >= STREAMS) return -CZ_EINVAL;
    bool read = op == READ_CHUNK || op == READ_STAGE;
    bool write = op == WRITE || op == APPEND || op == CHUNK;
    if ((read && (!size || size > 65536)) || (write && size && !data) ||
        (op == READ_DIR && (offset < 1 || offset > 128)) ||
        (op == OPEN_READER && offset < 0) ||
        (op == BEGIN && (offset < 0 || offset > 0x7ff)) ||
        (op == COPY_FILE && (offset < 0 || offset > 1)) ||
        ((op == TRUNCATE_PATH || op == TRUNCATE_STAGE) && (offset < 0 || offset > 0xffffffffLL)) ||
        ((read || op == CHUNK) && offset < -1)) return -CZ_EINVAL;
    int rc = prepare(io, op, sync != NULL);
    if (rc) return rc;
    job_t *j = node_buffer(io, NULL, sizeof(*j));
    if (!j) return -CZ_ENOMEM;
    *j = (job_t){.op=op, .token=token, .slot=slot, .offset=offset};
    if (op <= BEGIN || op == OPEN_READER || op == OPEN_DIR || op == TRUNCATE_PATH ||
        op == COPY_FILE || op == STATFS)
        rc = path && *path ? cz_shell_path(io->tty, path, j->path, sizeof(j->path)) : -CZ_EINVAL;
    if (!rc && (op == RENAME || op == COPY_FILE))
        rc = dest && *dest ? cz_shell_path(io->tty, dest, j->dest, sizeof(j->dest)) : -CZ_EINVAL;
    if (!rc && sync && write) {
        /* The host call roots the input for the full wait. No JS reentry. */
        j->borrowed = (u8 *)data;
    } else if (!rc && sync && read) {
        j->data = node_buffer(io, NULL, size);
        if (!j->data) rc = -CZ_ENOMEM;
        j->borrowed = j->data;
    } else if (!rc && write && size) {
        j->data = node_buffer(io, NULL, size);
        if (j->data) memcpy(j->data, data, size);
        else rc = -CZ_ENOMEM;
    }
    if (rc) { free_job(io, j); return rc; }
    if (read || write) j->size = size;
    if (sync) {
        submit_sync(io, j);
        describe_result(j, sync);
        if (sync->data) j->data = NULL; /* Rust releases after copying. */
        free_job(io, j);
        return sync->rc;
    }
    submit(io, j);
    return 0;
}

bool oxide_fs_peek(completion_t *result)
{
    fs_t *fs = oxide_io()->fs;
    if (!fs || !fs->done) return false;
    job_t *j = fs->done;
    describe_result(j, result);
    return true;
}

void oxide_fs_release(void)
{
    node_io_t *io = oxide_io();
    dispose(io, take(&io->fs->done, &io->fs->last));
}
