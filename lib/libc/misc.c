/* Small POSIX/C compatibility pieces: <locale.h>, <signal.h>, <unistd.h>
 * console I/O and file helpers, <fenv.h>. */
#include <locale.h>
#include <signal.h>
#include <unistd.h>
#include <fenv.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/board.h>

/* ---- locale: only "C" (text is UTF-8 everywhere) ------------------------------- */
char *setlocale(int category, const char *locale)
{
    if (category < 0 || category > LC_ALL)
        return NULL;
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX") ||
        !strcmp(locale, "C.UTF-8") || !strcmp(locale, "C.utf8"))
        return "C";
    return NULL;
}

static struct lconv c_lconv = {
    ".", "", "", "", "", "", "", "", "", "",
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
};
struct lconv *localeconv(void) { return &c_lconv; }

/* ---- signals: no asynchronous delivery; raise() runs the handler ---------------- */
static sighandler_t handlers[NSIG];

sighandler_t signal(int sig, sighandler_t h)
{
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL) {
        errno = EINVAL;
        return SIG_ERR;
    }
    sighandler_t old = handlers[sig];
    handlers[sig] = h;
    return old;
}

int raise(int sig)
{
    if (sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    sighandler_t h = handlers[sig];
    if (h == SIG_IGN)
        return 0;
    if (h == SIG_DFL) {
        switch (sig) {
        case SIGABRT: case SIGSEGV: case SIGILL: case SIGFPE: case SIGBUS: case SIGKILL:
        case SIGTERM: case SIGQUIT: case SIGTRAP:
            cz_panic("raise(%d)", sig);
        default:
            return 0;
        }
    }
    handlers[sig] = SIG_DFL;   /* ISO C: reset before calling */
    h(sig);
    return 0;
}

/* ---- unistd ----------------------------------------------------------------------- */
ssize_t write(int fd, const void *buf, size_t n)
{
    if (fd != STDOUT_FILENO && fd != STDERR_FILENO) {
        errno = EBADF;
        return -1;
    }
    cz_console_write(buf, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *buf, size_t n)
{
    if (fd != STDIN_FILENO) {
        errno = EBADF;
        return -1;
    }
    (void)buf;
    (void)n;
    return 0;                  /* console input belongs to the shell / tty */
}

int isatty(int fd)
{
    if (fd >= 0 && fd <= 2)
        return 1;
    errno = EBADF;
    return 0;
}

int access(const char *path, int mode)
{
    (void)mode;
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return 0;
}

int unlink(const char *path)
{
    int r = cz_unlink(path);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return 0;
}

int rmdir(const char *path) { return unlink(path); }
pid_t getpid(void) { return 1; }
int getpagesize(void) { return 4096; }

long sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE: return 4096;
    case _SC_CLK_TCK: return 100;
    case _SC_NPROCESSORS_ONLN: return 1;
    default:
        errno = EINVAL;
        return -1;
    }
}

/* ---- fenv (AArch64 FPCR / FPSR) ------------------------------------------------------ */
#if defined(__aarch64__) || defined(__arm64__)
static unsigned get_fpsr(void) { unsigned long v; __asm__ volatile("mrs %0, fpsr" : "=r"(v)); return (unsigned)v; }
static void set_fpsr(unsigned v) { __asm__ volatile("msr fpsr, %0" :: "r"((unsigned long)v)); }
static unsigned get_fpcr(void) { unsigned long v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return (unsigned)v; }
static void set_fpcr(unsigned v) { __asm__ volatile("msr fpcr, %0" :: "r"((unsigned long)v)); }
#else
static unsigned soft_fpsr, soft_fpcr;
static unsigned get_fpsr(void) { return soft_fpsr; }
static void set_fpsr(unsigned v) { soft_fpsr = v; }
static unsigned get_fpcr(void) { return soft_fpcr; }
static void set_fpcr(unsigned v) { soft_fpcr = v; }
#endif
#define FE_RMODE_MASK 0xc00000u

int feclearexcept(int e) { set_fpsr(get_fpsr() & ~(unsigned)(e & FE_ALL_EXCEPT)); return 0; }
int feraiseexcept(int e) { set_fpsr(get_fpsr() | (unsigned)(e & FE_ALL_EXCEPT)); return 0; }
int fetestexcept(int e) { return (int)(get_fpsr() & (unsigned)(e & FE_ALL_EXCEPT)); }
int fegetexceptflag(fexcept_t *f, int e) { *f = get_fpsr() & (unsigned)(e & FE_ALL_EXCEPT); return 0; }
int fesetexceptflag(const fexcept_t *f, int e)
{
    unsigned m = (unsigned)(e & FE_ALL_EXCEPT);
    set_fpsr((get_fpsr() & ~m) | (*f & m));
    return 0;
}
int fegetround(void) { return (int)(get_fpcr() & FE_RMODE_MASK); }
int fesetround(int r)
{
    if ((unsigned)r & ~FE_RMODE_MASK)
        return -1;
    set_fpcr((get_fpcr() & ~FE_RMODE_MASK) | (unsigned)r);
    return 0;
}
int fegetenv(fenv_t *e) { e->__fpcr = get_fpcr(); e->__fpsr = get_fpsr(); return 0; }
int fesetenv(const fenv_t *e)
{
    if (e == FE_DFL_ENV) {
        set_fpcr(get_fpcr() & ~(FE_RMODE_MASK | 0x9f00u));   /* nearest, no traps */
        set_fpsr(0);
    } else {
        set_fpcr(e->__fpcr);
        set_fpsr(e->__fpsr);
    }
    return 0;
}
int feholdexcept(fenv_t *e) { fegetenv(e); feclearexcept(FE_ALL_EXCEPT); return 0; }
int feupdateenv(const fenv_t *e)
{
    int ex = fetestexcept(FE_ALL_EXCEPT);
    fesetenv(e);
    feraiseexcept(ex);
    return 0;
}

/* ---- platform tuning ----------------------------------------------------
 * memset (arch/aarch64/memset.S) zeroes with DC ZVA when this is set.  That
 * is the fast path on a real Cortex-A53, but under QEMU every DC ZVA is a
 * helper call and plain stores are 2-4x faster (CZ_SELFTEST_LIBC bench). */
unsigned char __cz_memset_zva = 1;

#ifndef CZ_LIBC_HOST_TEST
static int libc_platform_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        __cz_memset_zva = 0;
    return 0;
}
CZ_INIT(libc_platform_init, CZ_INIT_CORE);
#endif
