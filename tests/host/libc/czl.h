/* Prototypes of the CardputerOS libc functions as seen from the host test
 * drivers.  run.sh compiles lib/libc with every global symbol renamed to
 * czl_<name> (generated prefix header), so they can be linked next to the
 * host libc and compared against it. */
#pragma once
#include <stddef.h>
#include <stdarg.h>
#include <stdint.h>

/* ---- math ---- */
#define CZL_M1(n) double czl_##n(double); float czl_##n##f(float);
#define CZL_M2(n) double czl_##n(double, double); float czl_##n##f(float, float);
CZL_M1(sqrt) CZL_M1(fabs) CZL_M1(floor) CZL_M1(ceil) CZL_M1(round) CZL_M1(trunc) CZL_M1(rint)
CZL_M1(nearbyint) CZL_M1(sin) CZL_M1(cos) CZL_M1(tan) CZL_M1(asin) CZL_M1(acos) CZL_M1(atan)
CZL_M1(sinh) CZL_M1(cosh) CZL_M1(tanh) CZL_M1(asinh) CZL_M1(acosh) CZL_M1(atanh) CZL_M1(exp)
CZL_M1(exp2) CZL_M1(exp10) CZL_M1(expm1) CZL_M1(log) CZL_M1(log2) CZL_M1(log10) CZL_M1(log1p)
CZL_M1(logb) CZL_M1(cbrt) CZL_M1(erf) CZL_M1(erfc) CZL_M1(tgamma) CZL_M1(lgamma)
CZL_M2(atan2) CZL_M2(pow) CZL_M2(hypot) CZL_M2(fmod) CZL_M2(remainder) CZL_M2(fdim) CZL_M2(fmin)
CZL_M2(fmax) CZL_M2(copysign) CZL_M2(nextafter)
double czl_frexp(double, int *); float czl_frexpf(float, int *);
double czl_modf(double, double *); float czl_modff(float, float *);
double czl_ldexp(double, int); float czl_ldexpf(float, int);
double czl_scalbn(double, int); float czl_scalbnf(float, int);
double czl_scalbln(double, long);
long czl_lround(double); long czl_lroundf(float); long long czl_llround(double);
long czl_lrint(double); long long czl_llrint(double);
int czl_ilogb(double);
double czl_remquo(double, double, int *);
void czl_sincos(double, double *, double *);
double czl_fma(double, double, double);
double czl_nan(const char *); float czl_nanf(const char *);

/* ---- stdio / printf / scanf ---- */
typedef struct czl_FILE czl_FILE;
extern czl_FILE *czl_stdin, *czl_stdout, *czl_stderr;
int czl_snprintf(char *, size_t, const char *, ...);
int czl_vsnprintf(char *, size_t, const char *, va_list);
int czl_sscanf(const char *, const char *, ...);
int czl_vsscanf(const char *, const char *, va_list);
int czl_fscanf(czl_FILE *, const char *, ...);
double czl_strtod(const char *, char **);
float czl_strtof(const char *, char **);
long czl_strtol(const char *, char **, int);
unsigned long czl_strtoul(const char *, char **, int);
long long czl_strtoll(const char *, char **, int);
unsigned long long czl_strtoull(const char *, char **, int);
double czl_atof(const char *);
extern int czl_errno;

czl_FILE *czl_fopen(const char *, const char *);
int czl_fclose(czl_FILE *);
size_t czl_fread(void *, size_t, size_t, czl_FILE *);
size_t czl_fwrite(const void *, size_t, size_t, czl_FILE *);
int czl_fseek(czl_FILE *, long, int);
long czl_ftell(czl_FILE *);
int czl_feof(czl_FILE *);
int czl_ferror(czl_FILE *);
void czl_clearerr(czl_FILE *);
int czl_fflush(czl_FILE *);
int czl_fgetc(czl_FILE *);
int czl_getc(czl_FILE *);
int czl_ungetc(int, czl_FILE *);
char *czl_fgets(char *, int, czl_FILE *);
int czl_fputc(int, czl_FILE *);
int czl_fputs(const char *, czl_FILE *);
int czl_fprintf(czl_FILE *, const char *, ...);
void czl_rewind(czl_FILE *);
int czl_remove(const char *);
int czl_rename(const char *, const char *);
int czl_setvbuf(czl_FILE *, char *, int, size_t);
int czl_printf(const char *, ...);
int czl_puts(const char *);
int czl_getchar(void);

/* ---- time ---- */
struct czl_tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
                long tm_gmtoff; const char *tm_zone; };
long czl_time(long *);
long czl_clock(void);
struct czl_tm *czl_gmtime_r(const long *, struct czl_tm *);
struct czl_tm *czl_localtime_r(const long *, struct czl_tm *);
long czl_mktime(struct czl_tm *);
long czl_timegm(struct czl_tm *);
size_t czl_strftime(char *, size_t, const char *, const struct czl_tm *);
char *czl_strptime(const char *, const char *, struct czl_tm *);
int czl_clock_gettime(int, void *);
int czl_gettimeofday(void *, void *);
int czl_nanosleep(const void *, void *);
int czl_usleep(unsigned);
char *czl_ctime_r(const long *, char *);
char *czl_asctime_r(const struct czl_tm *, char *);

/* ---- string (assembly on arm64 hosts, C otherwise) ---- */
void *czl_memcpy(void *, const void *, size_t);
void *czl_memmove(void *, const void *, size_t);
void *czl_memset(void *, int, size_t);
int czl_memcmp(const void *, const void *, size_t);
size_t czl_strlen(const char *);
char *czl_strchr(const char *, int);
int czl_strcmp(const char *, const char *);
/* portable C reference versions (always compiled) */
void *czl_cz_c_memcpy(void *, const void *, size_t);
void *czl_cz_c_memmove(void *, const void *, size_t);
void *czl_cz_c_memset(void *, int, size_t);
int czl_cz_c_memcmp(const void *, const void *, size_t);
size_t czl_cz_c_strlen(const char *);
char *czl_cz_c_strchr(const char *, int);
int czl_cz_c_strcmp(const char *, const char *);

/* ---- setjmp ---- */
typedef unsigned long czl_jmp_buf[22];
int czl_setjmp(czl_jmp_buf) __attribute__((returns_twice));
void czl_longjmp(czl_jmp_buf, int) __attribute__((noreturn));

/* ---- utf8 / wchar ---- */
int czl_cz_utf8_decode(const char *s, size_t len, uint32_t *cp);
int czl_cz_utf8_encode(uint32_t cp, char *out);
size_t czl_cz_utf8_strlen(const char *s);
_Bool czl_cz_utf8_validate(const char *s, size_t len);
size_t czl_wcslen(const int *);
size_t czl_mbrtowc(int *, const char *, size_t, void *);
size_t czl_wcrtomb(char *, int, void *);
size_t czl_wcsrtombs(char *, const int **, size_t, void *);
size_t czl_mbsrtowcs(int *, const char **, size_t, void *);

int test_math(int argc, char **argv);
int test_printf(void);
int test_scanf(void);
int test_time(void);
int test_stdio(const char *tmpdir);
int test_string(void);
int test_misc(void);
