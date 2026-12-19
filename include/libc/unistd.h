/* Minimal <unistd.h>: sleeping, and read/write on the console descriptors.
 * There are no processes or file descriptors for files (use <stdio.h> or
 * include/cz/vfs.h). */
#ifndef _CZ_LIBC_UNISTD_H
#define _CZ_LIBC_UNISTD_H
#include <stddef.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1

int usleep(useconds_t us);            /* cooperative sleep: cz_sleep_us() */
unsigned sleep(unsigned seconds);     /* returns 0 */
/* fd 1/2 -> kernel console; fd 0 reads the console without blocking (0 = nothing). */
ssize_t write(int fd, const void *buf, size_t n);
ssize_t read(int fd, void *buf, size_t n);
int     isatty(int fd);               /* 1 for 0..2 */
int     access(const char *path, int mode);   /* via cz_stat(): 0 or -1/errno */
int     unlink(const char *path);
int     rmdir(const char *path);
pid_t   getpid(void);                 /* always 1 */
long    sysconf(int name);
#define _SC_PAGESIZE 30
#define _SC_PAGE_SIZE _SC_PAGESIZE
#define _SC_CLK_TCK 2
#define _SC_NPROCESSORS_ONLN 84
int     getpagesize(void);
#ifdef __cplusplus
}
#endif
#endif
