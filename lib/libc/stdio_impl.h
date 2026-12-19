/* Internal FILE layout shared by stdio_file.c, printf.c and scanf.c. */
#pragma once
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

struct cz_file;

#define CZF_READ    0x01   /* opened for reading */
#define CZF_WRITE   0x02   /* opened for writing */
#define CZF_APPEND  0x04   /* every write goes to the end */
#define CZF_EOF     0x08
#define CZF_ERR     0x10
#define CZF_OWNBUF  0x20   /* buf was malloc'd by us */
#define CZF_CONSOLE 0x40   /* stdout/stderr/stdin: kernel console */
#define CZF_STATIC  0x80   /* not malloc'd (stdin/stdout/stderr) */

#define CZF_UNGET   8      /* bytes reserved before the read window for ungetc */
#define CZF_BUFSZ   4096   /* default buffer size (SD friendly) */

struct cz_FILE {
    struct cz_file *vf;        /* VFS handle */
    unsigned       flags;
    int            bufmode;    /* _IOFBF, _IOLBF, _IONBF */
    unsigned char *buf;        /* CZF_UNGET + bufsize bytes */
    size_t         bufsize;
    /* read window buf[rpos, rend) ; write data buf[CZF_UNGET, CZF_UNGET + wlen) */
    size_t         rpos, rend;
    size_t         wlen;
    int            mode;       /* 0 idle, 1 reading, 2 writing */
    struct cz_FILE *next;      /* open stream list (fflush(NULL)) */
};

/* Write n bytes through the stream's buffer; returns bytes accepted. */
size_t __cz_fwrite(const void *p, size_t n, FILE *f);
/* Stream read helpers for scanf: next byte or EOF / push back one byte. */
int __cz_fgetc(FILE *f);
int __cz_fungetc(int c, FILE *f);
