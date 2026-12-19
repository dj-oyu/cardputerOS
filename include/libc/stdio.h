/* <stdio.h> for CardputerOS (lib/libc: printf.c, scanf.c, stdio_file.c).
 * FILE streams sit on top of the VFS (include/cz/vfs.h): paths are absolute
 * ("/sd/..."), modes r w a r+ w+ a+ (b and x accepted).  stdout/stderr write
 * to the kernel console (cz_console_write); stdin returns EOF (non blocking
 * console input is available through getchar()/fgetc(stdin) when a byte is
 * pending).  Streams are not locked: share a FILE between threads only with
 * your own cz_mutex_t. */
#ifndef _CZ_LIBC_STDIO_H
#define _CZ_LIBC_STDIO_H
#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef EOF
#define EOF (-1)
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 1024
#define FILENAME_MAX 256
#define FOPEN_MAX 32
#define L_tmpnam 32
#define TMP_MAX 10000
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2
typedef struct cz_FILE FILE;   /* implemented by lib/libc/stdio_file.c on top of cz/vfs.h */
typedef long fpos_t;
extern FILE *stdin, *stdout, *stderr;
#ifndef stdin
#define stdin  stdin
#define stdout stdout
#define stderr stderr
#endif

/* formatted output (printf.c): flags "-+ #0'", width/precision (incl. *),
 * length hh h l ll z t j L q, conversions d i u o x X p c s % f F e E g G a A n.
 * Floating point output is exact (correctly rounded, like glibc/musl). */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(__printf__, 3, 4)));
int vsprintf(char *buf, const char *fmt, va_list ap);
int sprintf(char *buf, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));
int vasprintf(char **out, const char *fmt, va_list ap);
int asprintf(char **out, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));
int printf(const char *fmt, ...) __attribute__((format(__printf__, 1, 2)));  /* -> stdout (kernel console) */
int vprintf(const char *fmt, va_list ap);
int fprintf(FILE *f, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));
int vfprintf(FILE *f, const char *fmt, va_list ap);
int dprintf(int fd, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));  /* fd 1/2 only */
int vdprintf(int fd, const char *fmt, va_list ap);

/* formatted input (scanf.c): %d %i %u %o %x %X %c %s %[...] %f %e %g %a %n %p %%,
 * widths, '*' suppression, length modifiers hh h l ll L j z t q. */
int sscanf(const char *str, const char *fmt, ...) __attribute__((format(__scanf__, 2, 3)));
int vsscanf(const char *str, const char *fmt, va_list ap);
int fscanf(FILE *f, const char *fmt, ...) __attribute__((format(__scanf__, 2, 3)));
int vfscanf(FILE *f, const char *fmt, va_list ap);
int scanf(const char *fmt, ...) __attribute__((format(__scanf__, 1, 2)));
int vscanf(const char *fmt, va_list ap);

/* character / line I/O */
int    puts(const char *s);
int    putchar(int c);
int    getchar(void);
int    fgetc(FILE *f);
int    getc(FILE *f);
int    ungetc(int c, FILE *f);
char  *fgets(char *s, int n, FILE *f);
ssize_t getline(char **line, size_t *cap, FILE *f);
ssize_t getdelim(char **line, size_t *cap, int delim, FILE *f);
int    fputc(int c, FILE *f);
int    putc(int c, FILE *f);
int    fputs(const char *s, FILE *f);

/* FILE API */
FILE  *fopen(const char *path, const char *mode);
FILE  *freopen(const char *path, const char *mode, FILE *f);
int    fclose(FILE *f);
size_t fread(void *buf, size_t size, size_t n, FILE *f);
size_t fwrite(const void *buf, size_t size, size_t n, FILE *f);
int    fseek(FILE *f, long off, int whence);
long   ftell(FILE *f);
int    fseeko(FILE *f, off_t off, int whence);
off_t  ftello(FILE *f);
int    fgetpos(FILE *f, fpos_t *pos);
int    fsetpos(FILE *f, const fpos_t *pos);
void   rewind(FILE *f);
int    feof(FILE *f);
int    ferror(FILE *f);
void   clearerr(FILE *f);
int    fflush(FILE *f);                  /* NULL = all open streams */
int    setvbuf(FILE *f, char *buf, int mode, size_t size);
void   setbuf(FILE *f, char *buf);
int    remove(const char *path);
int    rename(const char *from, const char *to);
void   perror(const char *s);
FILE  *tmpfile(void);                    /* not supported: returns NULL */
#ifdef __cplusplus
}
#endif
#endif
