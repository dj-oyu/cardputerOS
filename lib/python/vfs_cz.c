/* MicroPython VFS backed by the CardputerOS file system (include/cz/vfs.h).
 *
 * One VfsCz object is mounted at "/" in MicroPython's VFS, so Python sees the
 * same tree as the shell: /sd (SD card), /tmp (RAM), "/" lists the mounts.
 * The object keeps its own current directory (CardputerOS has no per-thread
 * cwd); it starts as the shell's cwd.  open() returns FileIO /
 * TextIOWrapper objects implementing the stream protocol on cz_file_t.  */
#include <string.h>
#include <cz/vfs.h>
#include <cz/kernel.h>

#include "py/runtime.h"
#include "py/gc.h"
#include "py/stream.h"
#include "py/mperrno.h"
#include "py/objstr.h"
#include "extmod/vfs.h"
#include "cz_python.h"

typedef struct {
    mp_obj_base_t base;
    char cwd[CZ_PATH_MAX];
} vfs_cz_t;

typedef struct {
    mp_obj_base_t base;
    cz_file_t *f;
} vfs_cz_file_t;

extern const mp_obj_type_t mp_type_vfs_cz;
extern const mp_obj_type_t mp_type_vfs_cz_fileio;
extern const mp_obj_type_t mp_type_vfs_cz_textio;

static MP_NORETURN void raise_cz(int err)
{
    mp_raise_OSError(cz_mp_errno(err));
}

/* Absolute, normalised path for a path given to this VFS (relative to cwd). */
static void resolve(vfs_cz_t *self, const char *path, char *out)
{
    if (cz_path_join(out, CZ_PATH_MAX, self->cwd, path) < 0)
        mp_raise_OSError(MP_EINVAL);   /* path too long */
}

static const char *path_arg(vfs_cz_t *self, mp_obj_t path_in, char *buf)
{
    resolve(self, mp_obj_str_get_str(path_in), buf);
    return buf;
}

/* ---- import support ---------------------------------------------------------- */
static mp_import_stat_t vfs_cz_import_stat(void *self_in, const char *path)
{
    vfs_cz_t *self = self_in;
    char buf[CZ_PATH_MAX];
    if (cz_path_join(buf, sizeof(buf), self->cwd, path) < 0)
        return MP_IMPORT_STAT_NO_EXIST;
    cz_stat_t st;
    if (cz_stat(buf, &st) < 0)
        return MP_IMPORT_STAT_NO_EXIST;
    return st.is_dir ? MP_IMPORT_STAT_DIR : MP_IMPORT_STAT_FILE;
}

/* ---- VfsCz -------------------------------------------------------------------- */
static mp_obj_t vfs_cz_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *args)
{
    mp_arg_check_num(n_args, n_kw, 0, 0, false);
    vfs_cz_t *vfs = mp_obj_malloc(vfs_cz_t, type);
    strcpy(vfs->cwd, "/");
    return MP_OBJ_FROM_PTR(vfs);
}

static mp_obj_t vfs_cz_mount(mp_obj_t self_in, mp_obj_t readonly, mp_obj_t mkfs)
{
    if (mp_obj_is_true(mkfs))
        mp_raise_OSError(MP_EPERM);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(vfs_cz_mount_obj, vfs_cz_mount);

static mp_obj_t vfs_cz_umount(mp_obj_t self_in)
{
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(vfs_cz_umount_obj, vfs_cz_umount);

static mp_obj_t file_open(const mp_obj_type_t *type, const char *path, const char *mode);

static mp_obj_t vfs_cz_open(mp_obj_t self_in, mp_obj_t path_in, mp_obj_t mode_in)
{
    char buf[CZ_PATH_MAX];
    const char *path = path_arg(MP_OBJ_TO_PTR(self_in), path_in, buf);
    return file_open(&mp_type_vfs_cz_textio, path, mp_obj_str_get_str(mode_in));
}
static MP_DEFINE_CONST_FUN_OBJ_3(vfs_cz_open_obj, vfs_cz_open);

static mp_obj_t vfs_cz_chdir(mp_obj_t self_in, mp_obj_t path_in)
{
    vfs_cz_t *self = MP_OBJ_TO_PTR(self_in);
    char buf[CZ_PATH_MAX];
    path_arg(self, path_in, buf);
    cz_stat_t st;
    int r = cz_stat(buf, &st);
    if (r < 0)
        raise_cz(r);
    if (!st.is_dir)
        mp_raise_OSError(MP_ENOTDIR);
    strcpy(self->cwd, buf);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_chdir_obj, vfs_cz_chdir);

static mp_obj_t vfs_cz_getcwd(mp_obj_t self_in)
{
    vfs_cz_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_str_from_cstr(self->cwd);
}
static MP_DEFINE_CONST_FUN_OBJ_1(vfs_cz_getcwd_obj, vfs_cz_getcwd);

/* ---- open handle registry --------------------------------------------------------
 * Every cz_file_t / cz_dir_t the interpreter opens is recorded here, so the
 * session can close what Python code left open (a file object that was never
 * closed and not yet collected, or a fatal exit that skipped the finalisers).
 * One interpreter runs at a time (cmd_python's busy flag): a static table. */
#define VFS_CZ_MAX_HANDLES 128
static struct { void *h; bool dir; } open_handles[VFS_CZ_MAX_HANDLES];

static void handle_add(void *h, bool dir)
{
    for (int i = 0; i < VFS_CZ_MAX_HANDLES; i++) {
        if (!open_handles[i].h) {
            open_handles[i].h = h;
            open_handles[i].dir = dir;
            return;
        }
    }
    /* table full: the handle is still closed by close() or the finaliser */
}

static void handle_del(void *h)
{
    for (int i = 0; i < VFS_CZ_MAX_HANDLES; i++) {
        if (open_handles[i].h == h) {
            open_handles[i].h = NULL;
            return;
        }
    }
}

static void dir_close(cz_dir_t *d)
{
    handle_del(d);
    cz_closedir(d);
}

void cz_mp_vfs_close_all(void)
{
    for (int i = 0; i < VFS_CZ_MAX_HANDLES; i++) {
        void *h = open_handles[i].h;
        if (!h)
            continue;
        open_handles[i].h = NULL;
        if (open_handles[i].dir)
            cz_closedir(h);
        else
            cz_close(h);
    }
}


typedef struct {
    mp_obj_base_t base;
    mp_fun_1_t iternext;
    mp_fun_1_t finaliser;
    bool is_str;
    cz_dir_t *dir;
} vfs_cz_ilistdir_it_t;

static mp_obj_t vfs_cz_ilistdir_it_iternext(mp_obj_t self_in)
{
    vfs_cz_ilistdir_it_t *self = MP_OBJ_TO_PTR(self_in);
    if (!self->dir)
        return MP_OBJ_STOP_ITERATION;
    for (;;) {
        cz_dirent_t ent;
        int r = cz_readdir(self->dir, &ent);
        if (r <= 0) {
            dir_close(self->dir);
            self->dir = NULL;
            if (r < 0)
                raise_cz(r);
            return MP_OBJ_STOP_ITERATION;
        }
        const char *fn = ent.name;
        if (fn[0] == '.' && (fn[1] == 0 || (fn[1] == '.' && fn[2] == 0)))
            continue;
        mp_obj_tuple_t *t = MP_OBJ_TO_PTR(mp_obj_new_tuple(4, NULL));
        if (self->is_str)
            t->items[0] = mp_obj_new_str_from_cstr(fn);
        else
            t->items[0] = mp_obj_new_bytes((const byte *)fn, strlen(fn));
        t->items[1] = MP_OBJ_NEW_SMALL_INT(ent.is_dir ? MP_S_IFDIR : MP_S_IFREG);
        t->items[2] = MP_OBJ_NEW_SMALL_INT(0);
        t->items[3] = mp_obj_new_int_from_ull(ent.size);
        return MP_OBJ_FROM_PTR(t);
    }
}

static mp_obj_t vfs_cz_ilistdir_it_del(mp_obj_t self_in)
{
    vfs_cz_ilistdir_it_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->dir) {
        dir_close(self->dir);
        self->dir = NULL;
    }
    return mp_const_none;
}

static mp_obj_t vfs_cz_ilistdir(mp_obj_t self_in, mp_obj_t path_in)
{
    vfs_cz_t *self = MP_OBJ_TO_PTR(self_in);
    char buf[CZ_PATH_MAX];
    const char *path = path_arg(self, path_in, buf);
    vfs_cz_ilistdir_it_t *iter = mp_obj_malloc_with_finaliser(vfs_cz_ilistdir_it_t,
        &mp_type_polymorph_iter_with_finaliser);
    iter->iternext = vfs_cz_ilistdir_it_iternext;
    iter->finaliser = vfs_cz_ilistdir_it_del;
    iter->is_str = mp_obj_get_type(path_in) == &mp_type_str;
    iter->dir = NULL;
    int r = cz_opendir(path, &iter->dir);
    if (r < 0) {
        iter->dir = NULL;
        raise_cz(r);
    }
    handle_add(iter->dir, true);
    return MP_OBJ_FROM_PTR(iter);
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_ilistdir_obj, vfs_cz_ilistdir);

static mp_obj_t vfs_cz_mkdir(mp_obj_t self_in, mp_obj_t path_in)
{
    char buf[CZ_PATH_MAX];
    int r = cz_mkdir(path_arg(MP_OBJ_TO_PTR(self_in), path_in, buf));
    if (r < 0)
        raise_cz(r);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_mkdir_obj, vfs_cz_mkdir);

/* cz_unlink removes files and empty directories: check the kind first so
 * os.remove() / os.rmdir() fail like on POSIX. */
static mp_obj_t remove_kind(mp_obj_t self_in, mp_obj_t path_in, bool want_dir)
{
    char buf[CZ_PATH_MAX];
    const char *path = path_arg(MP_OBJ_TO_PTR(self_in), path_in, buf);
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        raise_cz(r);
    if (st.is_dir != want_dir)
        mp_raise_OSError(want_dir ? MP_ENOTDIR : MP_EISDIR);
    r = cz_unlink(path);
    if (r < 0)
        raise_cz(r);
    return mp_const_none;
}

static mp_obj_t vfs_cz_remove(mp_obj_t self_in, mp_obj_t path_in)
{
    return remove_kind(self_in, path_in, false);
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_remove_obj, vfs_cz_remove);

static mp_obj_t vfs_cz_rmdir(mp_obj_t self_in, mp_obj_t path_in)
{
    return remove_kind(self_in, path_in, true);
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_rmdir_obj, vfs_cz_rmdir);

static mp_obj_t vfs_cz_rename(mp_obj_t self_in, mp_obj_t old_in, mp_obj_t new_in)
{
    vfs_cz_t *self = MP_OBJ_TO_PTR(self_in);
    char from[CZ_PATH_MAX], to[CZ_PATH_MAX];
    path_arg(self, old_in, from);
    path_arg(self, new_in, to);
    int r = cz_rename(from, to);
    if (r == -CZ_EEXIST) {
        /* POSIX rename() replaces an existing file (FAT does not) */
        cz_stat_t a, b;
        if (cz_stat(from, &a) == 0 && cz_stat(to, &b) == 0 && !a.is_dir && !b.is_dir
            && strcmp(from, to) != 0) {
            r = cz_unlink(to);
            if (r == 0)
                r = cz_rename(from, to);
        }
    }
    if (r < 0)
        raise_cz(r);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(vfs_cz_rename_obj, vfs_cz_rename);

static mp_obj_t vfs_cz_stat(mp_obj_t self_in, mp_obj_t path_in)
{
    char buf[CZ_PATH_MAX];
    const char *path = path_arg(MP_OBJ_TO_PTR(self_in), path_in, buf);
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        raise_cz(r);
    mp_obj_tuple_t *t = MP_OBJ_TO_PTR(mp_obj_new_tuple(10, NULL));
    t->items[0] = MP_OBJ_NEW_SMALL_INT(st.is_dir ? MP_S_IFDIR : MP_S_IFREG);
    t->items[1] = MP_OBJ_NEW_SMALL_INT(0);   /* ino */
    t->items[2] = MP_OBJ_NEW_SMALL_INT(0);   /* dev */
    t->items[3] = MP_OBJ_NEW_SMALL_INT(0);   /* nlink */
    t->items[4] = MP_OBJ_NEW_SMALL_INT(0);   /* uid */
    t->items[5] = MP_OBJ_NEW_SMALL_INT(0);   /* gid */
    t->items[6] = mp_obj_new_int_from_ull(st.size);
    t->items[7] = mp_obj_new_int_from_ll(st.mtime);
    t->items[8] = mp_obj_new_int_from_ll(st.mtime);
    t->items[9] = mp_obj_new_int_from_ll(st.mtime);
    return MP_OBJ_FROM_PTR(t);
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_stat_obj, vfs_cz_stat);

static mp_obj_t vfs_cz_statvfs(mp_obj_t self_in, mp_obj_t path_in)
{
    char buf[CZ_PATH_MAX];
    const char *path = path_arg(MP_OBJ_TO_PTR(self_in), path_in, buf);
    u64 total = 0, avail = 0;
    int r = cz_statfs(path, &total, &avail);
    if (r < 0)
        raise_cz(r);
    const u64 bs = 4096;
    mp_obj_tuple_t *t = MP_OBJ_TO_PTR(mp_obj_new_tuple(10, NULL));
    t->items[0] = MP_OBJ_NEW_SMALL_INT(bs);                      /* f_bsize */
    t->items[1] = MP_OBJ_NEW_SMALL_INT(bs);                      /* f_frsize */
    t->items[2] = mp_obj_new_int_from_ull(total / bs);           /* f_blocks */
    t->items[3] = mp_obj_new_int_from_ull(avail / bs);           /* f_bfree */
    t->items[4] = mp_obj_new_int_from_ull(avail / bs);           /* f_bavail */
    t->items[5] = MP_OBJ_NEW_SMALL_INT(0);                       /* f_files */
    t->items[6] = MP_OBJ_NEW_SMALL_INT(0);                       /* f_ffree */
    t->items[7] = MP_OBJ_NEW_SMALL_INT(0);                       /* f_favail */
    t->items[8] = MP_OBJ_NEW_SMALL_INT(0);                       /* f_flags */
    t->items[9] = MP_OBJ_NEW_SMALL_INT(255);                     /* f_namemax */
    return MP_OBJ_FROM_PTR(t);
}
static MP_DEFINE_CONST_FUN_OBJ_2(vfs_cz_statvfs_obj, vfs_cz_statvfs);

static const mp_rom_map_elem_t vfs_cz_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_mount), MP_ROM_PTR(&vfs_cz_mount_obj) },
    { MP_ROM_QSTR(MP_QSTR_umount), MP_ROM_PTR(&vfs_cz_umount_obj) },
    { MP_ROM_QSTR(MP_QSTR_open), MP_ROM_PTR(&vfs_cz_open_obj) },
    { MP_ROM_QSTR(MP_QSTR_chdir), MP_ROM_PTR(&vfs_cz_chdir_obj) },
    { MP_ROM_QSTR(MP_QSTR_getcwd), MP_ROM_PTR(&vfs_cz_getcwd_obj) },
    { MP_ROM_QSTR(MP_QSTR_ilistdir), MP_ROM_PTR(&vfs_cz_ilistdir_obj) },
    { MP_ROM_QSTR(MP_QSTR_mkdir), MP_ROM_PTR(&vfs_cz_mkdir_obj) },
    { MP_ROM_QSTR(MP_QSTR_remove), MP_ROM_PTR(&vfs_cz_remove_obj) },
    { MP_ROM_QSTR(MP_QSTR_rename), MP_ROM_PTR(&vfs_cz_rename_obj) },
    { MP_ROM_QSTR(MP_QSTR_rmdir), MP_ROM_PTR(&vfs_cz_rmdir_obj) },
    { MP_ROM_QSTR(MP_QSTR_stat), MP_ROM_PTR(&vfs_cz_stat_obj) },
    { MP_ROM_QSTR(MP_QSTR_statvfs), MP_ROM_PTR(&vfs_cz_statvfs_obj) },
};
static MP_DEFINE_CONST_DICT(vfs_cz_locals_dict, vfs_cz_locals_dict_table);

static const mp_vfs_proto_t vfs_cz_proto = {
    .import_stat = vfs_cz_import_stat,
};

MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_vfs_cz,
    MP_QSTR_VfsCardputer,
    MP_TYPE_FLAG_NONE,
    make_new, vfs_cz_make_new,
    protocol, &vfs_cz_proto,
    locals_dict, &vfs_cz_locals_dict
    );

/* ---- files ------------------------------------------------------------------------ */
static void check_open(vfs_cz_file_t *o)
{
    if (!o->f)
        mp_raise_ValueError(MP_ERROR_TEXT("I/O operation on closed file"));
}

static void file_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind)
{
    (void)kind;
    mp_printf(print, "<io.%s %p>", mp_obj_get_type_str(self_in), MP_OBJ_TO_PTR(self_in));
}

static mp_obj_t file_open(const mp_obj_type_t *type, const char *path, const char *mode)
{
    int rw = -1, x = 0;
    for (const char *m = mode; *m; m++) {
        switch (*m) {
        case 'r': rw = CZ_O_RDONLY; break;
        case 'w': rw = CZ_O_WRONLY; x = CZ_O_CREAT | CZ_O_TRUNC; break;
        case 'a': rw = CZ_O_WRONLY; x = CZ_O_CREAT | CZ_O_APPEND; break;
        case 'x': rw = CZ_O_WRONLY; x = CZ_O_CREAT | CZ_O_EXCL; break;
        case '+': if (rw < 0) rw = CZ_O_RDONLY; break;
        case 'b': type = &mp_type_vfs_cz_fileio; break;
        case 't': type = &mp_type_vfs_cz_textio; break;
        default:
            mp_raise_ValueError(MP_ERROR_TEXT("invalid mode"));
        }
    }
    if (rw < 0)
        rw = CZ_O_RDONLY;
    if (strchr(mode, '+'))
        rw = CZ_O_RDWR;
    cz_stat_t st;
    if (cz_stat(path, &st) == 0 && st.is_dir)
        mp_raise_OSError(MP_EISDIR);
    vfs_cz_file_t *o = mp_obj_malloc_with_finaliser(vfs_cz_file_t, type);
    o->f = NULL;
    int r = cz_open(path, rw | x, &o->f);
    if (r == -CZ_EBUSY) {
        /* FAT refuses a file open for writing elsewhere, and limits the number
         * of open files: a file object that was dropped without close() is
         * still open until the GC runs its finaliser (CPython closes it at
         * once by reference counting).  Collect and retry once. */
        gc_collect();
        r = cz_open(path, rw | x, &o->f);
    }
    if (r < 0) {
        o->f = NULL;
        raise_cz(r);
    }
    handle_add(o->f, false);
    return MP_OBJ_FROM_PTR(o);
}

static mp_uint_t file_read(mp_obj_t o_in, void *buf, mp_uint_t size, int *errcode)
{
    vfs_cz_file_t *o = MP_OBJ_TO_PTR(o_in);
    check_open(o);
    ssize_t r = cz_read(o->f, buf, size);
    if (r < 0) {
        *errcode = cz_mp_errno((int)r);
        return MP_STREAM_ERROR;
    }
    return (mp_uint_t)r;
}

static mp_uint_t file_write(mp_obj_t o_in, const void *buf, mp_uint_t size, int *errcode)
{
    vfs_cz_file_t *o = MP_OBJ_TO_PTR(o_in);
    check_open(o);
    ssize_t r = cz_write(o->f, buf, size);
    if (r < 0) {
        *errcode = cz_mp_errno((int)r);
        return MP_STREAM_ERROR;
    }
    return (mp_uint_t)r;
}

static mp_uint_t file_ioctl(mp_obj_t o_in, mp_uint_t request, uintptr_t arg, int *errcode)
{
    vfs_cz_file_t *o = MP_OBJ_TO_PTR(o_in);
    switch (request) {
    case MP_STREAM_FLUSH: {
        check_open(o);
        int r = cz_fsync(o->f);
        if (r < 0) {
            *errcode = cz_mp_errno(r);
            return MP_STREAM_ERROR;
        }
        return 0;
    }
    case MP_STREAM_SEEK: {
        check_open(o);
        struct mp_stream_seek_t *s = (struct mp_stream_seek_t *)arg;
        i64 pos = cz_seek(o->f, s->offset, s->whence);
        if (pos < 0) {
            *errcode = cz_mp_errno((int)pos);
            return MP_STREAM_ERROR;
        }
        s->offset = pos;
        return 0;
    }
    case MP_STREAM_CLOSE:
        if (o->f) {
            cz_file_t *f = o->f;
            o->f = NULL;
            handle_del(f);
            int r = cz_close(f);
            if (r < 0) {
                *errcode = cz_mp_errno(r);
                return MP_STREAM_ERROR;
            }
        }
        return 0;
    case MP_STREAM_POLL: {
        mp_uint_t ret = 0;
        if (arg & MP_STREAM_POLL_RD)
            ret |= MP_STREAM_POLL_RD;
        if (arg & MP_STREAM_POLL_WR)
            ret |= MP_STREAM_POLL_WR;
        return ret;
    }
    default:
        *errcode = MP_EINVAL;
        return MP_STREAM_ERROR;
    }
}

static mp_obj_t file_truncate(size_t n_args, const mp_obj_t *args)
{
    vfs_cz_file_t *o = MP_OBJ_TO_PTR(args[0]);
    check_open(o);
    i64 size = n_args > 1 && args[1] != mp_const_none ? mp_obj_get_int(args[1]) : cz_tell(o->f);
    if (size < 0)
        mp_raise_OSError(MP_EINVAL);
    int r = cz_ftruncate(o->f, (u64)size);
    if (r < 0)
        raise_cz(r);
    return mp_obj_new_int_from_ll(size);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(file_truncate_obj, 1, 2, file_truncate);

static const mp_rom_map_elem_t file_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_stream_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&mp_stream_readinto_obj) },
    { MP_ROM_QSTR(MP_QSTR_readline), MP_ROM_PTR(&mp_stream_unbuffered_readline_obj) },
    { MP_ROM_QSTR(MP_QSTR_readlines), MP_ROM_PTR(&mp_stream_unbuffered_readlines_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&mp_stream_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_seek), MP_ROM_PTR(&mp_stream_seek_obj) },
    { MP_ROM_QSTR(MP_QSTR_tell), MP_ROM_PTR(&mp_stream_tell_obj) },
    { MP_ROM_QSTR(MP_QSTR_flush), MP_ROM_PTR(&mp_stream_flush_obj) },
    { MP_ROM_QSTR(MP_QSTR_truncate), MP_ROM_PTR(&file_truncate_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&mp_stream_close_obj) },
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&mp_stream_close_obj) },
    { MP_ROM_QSTR(MP_QSTR___enter__), MP_ROM_PTR(&mp_identity_obj) },
    { MP_ROM_QSTR(MP_QSTR___exit__), MP_ROM_PTR(&mp_stream___exit___obj) },
};
static MP_DEFINE_CONST_DICT(file_locals_dict, file_locals_dict_table);

static const mp_stream_p_t fileio_stream_p = {
    .read = file_read,
    .write = file_write,
    .ioctl = file_ioctl,
};

MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_vfs_cz_fileio,
    MP_QSTR_FileIO,
    MP_TYPE_FLAG_ITER_IS_STREAM,
    print, file_print,
    protocol, &fileio_stream_p,
    locals_dict, &file_locals_dict
    );

static const mp_stream_p_t textio_stream_p = {
    .read = file_read,
    .write = file_write,
    .ioctl = file_ioctl,
    .is_text = true,
};

MP_DEFINE_CONST_OBJ_TYPE(
    mp_type_vfs_cz_textio,
    MP_QSTR_TextIOWrapper,
    MP_TYPE_FLAG_ITER_IS_STREAM,
    print, file_print,
    protocol, &textio_stream_p,
    locals_dict, &file_locals_dict
    );

/* ---- mount at "/" --------------------------------------------------------------- */
void cz_mp_vfs_mount_root(const char *cwd)
{
    mp_obj_t vfs = vfs_cz_make_new(&mp_type_vfs_cz, 0, 0, NULL);
    vfs_cz_t *self = MP_OBJ_TO_PTR(vfs);
    cz_stat_t st;
    if (cwd && cwd[0] == '/' && cz_stat(cwd, &st) == 0 && st.is_dir)
        strlcpy(self->cwd, cwd, sizeof(self->cwd));
    mp_obj_t args[2] = { vfs, MP_OBJ_NEW_QSTR(MP_QSTR__slash_) };
    mp_vfs_mount(2, args, (mp_map_t *)&mp_const_empty_map);
    MP_STATE_VM(vfs_cur) = MP_STATE_VM(vfs_mount_table);
}
