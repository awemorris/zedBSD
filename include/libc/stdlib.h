/* Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib */
#ifndef KERN_STDLIB_H
#define KERN_STDLIB_H

#include <features.h>
#include <locale.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 2147483647
/*
 * The wait status macros of <sys/wait.h> and the open flags of <fcntl.h>
 * that <stdlib.h> must also define (system(), mkostemp() and posix_openpt()
 * take or return them).  Each is spelled exactly as in its own header, so a
 * program may include both.
 */
#ifndef WNOHANG
#define WIFEXITED(status) (((status) & 0x7f) == 0)
#define WEXITSTATUS(status) (((status) >> 8) & 0xff)
#define WIFSIGNALED(status) ((((status) & 0x7f) != 0) && (((status) & 0x7f) != 0x7f))
#define WTERMSIG(status) ((status) & 0x7f)
#define WIFSTOPPED(status) (((status) & 0xff) == 0x7f)
#define WSTOPSIG(status) (((status) >> 8) & 0xff)
#define WCOREDUMP(status) (((status) & 0x80) != 0)
#define WNOHANG 0x0001
#define WUNTRACED 0x0002
#endif
#ifndef O_RDWR
#define O_RDWR      0x0002
#endif
#ifndef O_APPEND
#define O_APPEND    0x0800
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC   0x4000
#endif
#ifndef O_NOCTTY
#define O_NOCTTY    0x8000
#endif
#ifndef O_DSYNC
#define O_DSYNC     0x10000
#endif
#ifndef O_SYNC
#define O_SYNC      0x20000
#endif
#ifndef O_CLOFORK
#define O_CLOFORK   0x80000
#endif
#ifndef O_RSYNC
#define O_RSYNC	O_SYNC
#endif

typedef struct {
	int quot, rem;
} div_t;
typedef struct {
	long quot, rem;
} ldiv_t;
typedef struct {
	long long quot, rem;
} lldiv_t;

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *pointer, size_t size);
void free(void *pointer);
void *aligned_alloc(size_t, size_t);
int posix_memalign(void **memory, size_t alignment, size_t size);
char *strdup(const char *string);
char *getenv(const char *name);
char *secure_getenv(const char *name);

/* Takes the next NAME or NAME=VALUE of a comma-separated option string and finds NAME in a list of tokens. */
int getsubopt(char **, char *const *, char **);
int setenv(const char *, const char *, int);
int unsetenv(const char *);
int putenv(char *);
int clearenv(void);
extern char **environ;

int atoi(const char *string);
long atol(const char *string);
long long atoll(const char *string);
long strtol(const char *string, char **end, int base);
unsigned long strtoul(const char *string, char **end, int base);
long long strtoll(const char *string, char **end, int base);
unsigned long long strtoull(const char *string, char **end, int base);
double atof(const char *string);
double strtod(const char *string, char **end);
float strtof(const char *, char **);
long double strtold(const char *, char **);
int abs(int value);
long labs(long value);
long long llabs(long long);
div_t div(int, int);
ldiv_t ldiv(long, long);
lldiv_t lldiv(long long, long long);
void *bsearch(const void *, const void *, size_t, size_t,
	      int (*)(const void *, const void *));
void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
int rand(void);
int rand_r(unsigned int *seed);
void srand(unsigned int seed);
void abort(void) __attribute__((__noreturn__));
void exit(int status) __attribute__((__noreturn__));
void _Exit(int) __attribute__((__noreturn__));
int atexit(void (*)(void));
int at_quick_exit(void (*)(void));
void quick_exit(int) __attribute__((__noreturn__));
int system(const char *);
int mblen(const char *, size_t);
int mbtowc(wchar_t *, const char *, size_t);
int wctomb(char *, wchar_t);
size_t mbstowcs(wchar_t *, const char *, size_t);
size_t wcstombs(char *, const wchar_t *, size_t);

uint32_t arc4random(void);
void arc4random_buf(void *, size_t);
uint32_t arc4random_uniform(uint32_t);
const char *getprogname(void);
void setprogname(const char *);

/*
 * Replaces the title this process reports to ps, which is the program's own
 * name followed by the formatted text.  A null format restores the title the
 * program started with.
 */
void setproctitle(const char *, ...);

/* Releases an allocation after erasing it, for memory that held a secret. */
void freezero(void *, size_t);

/* Makes a private temporary directory, or a file with a fixed suffix. */
char *mkdtemp(char *);
int mkstemps(char *, int);

/* Detaches from the controlling terminal and the caller's session. */
int daemon(int, int);

/* Releases an allocation after erasing it, for memory that held a secret. */
void freezero(void *, size_t);

/* Makes a private temporary directory, or a file with a fixed suffix. */
char *mkdtemp(char *);
int mkstemps(char *, int);

/* Detaches from the controlling terminal and the caller's session. */
int daemon(int, int);
int heapsort(void *, size_t, size_t, int (*)(const void *, const void *));
int mergesort(void *, size_t, size_t, int (*)(const void *, const void *));
void qsort_r(void *, size_t, size_t,
	     int (*)(const void *, const void *, void *), void *);
void *reallocarray(void *, size_t, size_t);
int mkstemp(char *);
/* Legacy: the name it returns can be taken before the caller opens it. */
#if __LIBC_BSD_VISIBLE || (defined(_XOPEN_SOURCE) && (_XOPEN_SOURCE - 0) < 700)
char *mktemp(char *);
#endif
int mkostemp(char *, int);
int mkostemps(char *, int, int);
void *reallocf(void *, size_t);
void *recallocarray(void *, size_t, size_t, size_t);
void srandomdev(void);
long long strtonum(const char *, long long, long long, const char **);
int posix_openpt(int);
int grantpt(int);
int unlockpt(int);
char *ptsname(int);
int ptsname_r(int, char *, size_t);

long a64l(const char *);
char *l64a(long);
double drand48(void);
double erand48(unsigned short[3]);
long jrand48(unsigned short[3]);
void lcong48(unsigned short[7]);
long lrand48(void);
long mrand48(void);
long nrand48(unsigned short[3]);
unsigned short *seed48(unsigned short[3]);
void srand48(long);
char *initstate(unsigned int, char *, size_t);
long random(void);
char *setstate(char *);
void srandom(unsigned int);
void setkey(const char[64]);

char *realpath(const char *, char *);

/*
 * The longest multibyte character in a named locale.  The traditional
 * spelling of the locale-aware form; only the C locale exists here, so it is
 * the same answer MB_CUR_MAX gives.
 */
#define MB_CUR_MAX_L(locale) ((void)(locale), (size_t)MB_CUR_MAX)

/* The locale-aware forms POSIX.1-2008 added. */
float strtof_l(const char *, char **, locale_t);
double strtod_l(const char *, char **, locale_t);
long double strtold_l(const char *, char **, locale_t);
int mbtowc_l(wchar_t *, const char *, size_t, locale_t);

#ifdef __cplusplus
}
#endif

#endif
