/* SSH platform layer.  The protocol core (buf/key/transport/chan/server/
 * client .c) only talks to the outside world through these functions, so it
 * builds both for CardputerOS (os_cz.c: cooperative threads, cz_sock_t, VFS)
 * and for the macOS host test suite (tests/host/ssh/os_posix.c: pthreads
 * under one big lock to reproduce cooperative scheduling, BSD sockets).
 *
 * Scheduling contract (both platforms): only one thread executes core code at
 * a time and a thread only loses the CPU inside the blocking calls below
 * (io read/write, ssh_wq_wait, ssh_os_sleep_ms, ssh_os_yield, thread join).
 * State shared between threads therefore needs no locks except across those
 * calls.                                                                    */
#pragma once
#include <cz/types.h>

#ifdef CZ_SSH_HOST
#include <pthread.h>
typedef struct { pthread_cond_t cv; } ssh_wq_t;
#else
#include <cz/kernel.h>
typedef cz_waitq_t ssh_wq_t;
#endif

/* ---- byte stream (TCP connection) --------------------------------------- */
typedef struct ssh_io ssh_io_t;
struct ssh_io {
    /* >0 bytes, 0 timeout (nothing read), <0 closed / error. timeout_ms >= 0. */
    int  (*read)(ssh_io_t *io, void *buf, size_t n, int timeout_ms);
    /* writes everything: n or <0 */
    int  (*write)(ssh_io_t *io, const void *buf, size_t n);
    /* closes the stream and frees the ssh_io_t */
    void (*close)(ssh_io_t *io);
    void *ctx;
    char peer[80];          /* "1.2.3.4:5678" or "[fe80::1%wlan0]:5678" for logs */
};
/* Connect to host:port. Returns 0 and a new io, or <0 (-CZ_E*). */
int  ssh_os_tcp_connect(const char *host, u16 port, int timeout_ms, ssh_io_t **out);

/* ---- wait queues / threads / time ---------------------------------------- */
void ssh_wq_init(ssh_wq_t *w);
void ssh_wq_destroy(ssh_wq_t *w);
/* Block until woken or timeout (-1 = forever). Spurious wake-ups allowed. */
int  ssh_wq_wait(ssh_wq_t *w, int timeout_ms);
void ssh_wq_wake(ssh_wq_t *w);        /* wakes all waiters */

/* Starts a detached thread; returns 0 or <0. */
int  ssh_os_thread(const char *name, void (*fn)(void *), void *arg, size_t stack);
u64  ssh_os_now_ms(void);
void ssh_os_sleep_ms(u32 ms);
void ssh_os_yield(void);

/* ---- logging ------------------------------------------------------------- */
void ssh_os_log(int level, const char *fmt, ...) CZ_PRINTF(2, 3);
#define SSH_LOGE(...) ssh_os_log(0, __VA_ARGS__)
#define SSH_LOGW(...) ssh_os_log(1, __VA_ARGS__)
#define SSH_LOGI(...) ssh_os_log(2, __VA_ARGS__)
#define SSH_LOGD(...) ssh_os_log(3, __VA_ARGS__)

/* ---- files (key files, authorized_keys, known_hosts) ---------------------- */
/* Directory with the key files ("/sd/system/ssh" on the device). */
const char *ssh_os_dir(void);
/* Whole file into a malloc'd NUL-terminated buffer. */
int  ssh_os_read_file(const char *path, char **data, size_t *len);
/* Create/replace. secret = restrict permissions where the platform can. */
int  ssh_os_write_file(const char *path, const void *data, size_t len, bool secret);
int  ssh_os_append_file(const char *path, const void *data, size_t len);
int  ssh_os_mkdirs(const char *dir);   /* mkdir -p */

/* ---- file system for SFTP / scp (sftp.c) ---------------------------------
 * Absolute '/' paths.  Errors are -CZ_E* (ENOENT, EEXIST, EISDIR, ENOTDIR,
 * EPERM, ENOSPC, ...).  Files are read and written at explicit offsets. */
typedef struct {
    u64  size;
    i64  mtime;            /* unix seconds, 0 = unknown */
    bool is_dir;
} ssh_fattr_t;
enum { SSH_FO_READ = 1, SSH_FO_WRITE = 2, SSH_FO_APPEND = 4, SSH_FO_CREAT = 8,
       SSH_FO_TRUNC = 16, SSH_FO_EXCL = 32 };
typedef struct ssh_ofile ssh_ofile_t;
typedef struct ssh_odir  ssh_odir_t;
int  ssh_os_fopen(const char *path, int flags, ssh_ofile_t **out);
int  ssh_os_fread(ssh_ofile_t *f, u64 off, void *buf, size_t n);         /* bytes, 0 = EOF */
int  ssh_os_fwrite(ssh_ofile_t *f, u64 off, const void *buf, size_t n);  /* n or <0 */
int  ssh_os_ftruncate(ssh_ofile_t *f, u64 size);
int  ssh_os_fsync(ssh_ofile_t *f);
int  ssh_os_fstat(ssh_ofile_t *f, ssh_fattr_t *a);
int  ssh_os_fclose(ssh_ofile_t *f);
int  ssh_os_stat(const char *path, ssh_fattr_t *a);
int  ssh_os_opendir(const char *path, ssh_odir_t **out);
int  ssh_os_readdir(ssh_odir_t *d, char *name, size_t len, ssh_fattr_t *a);  /* 1 entry, 0 end */
void ssh_os_closedir(ssh_odir_t *d);
int  ssh_os_mkdir(const char *path);
int  ssh_os_remove(const char *path);      /* a file */
int  ssh_os_rmdir(const char *path);       /* an empty directory */
int  ssh_os_rename(const char *from, const char *to);   /* fails if `to` exists */
int  ssh_os_set_mtime(const char *path, i64 mtime);     /* -CZ_ENOSYS if unsupported */
/* Total and free bytes of the file system holding path. */
int  ssh_os_statfs(const char *path, u64 *total, u64 *avail);
