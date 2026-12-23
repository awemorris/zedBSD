/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_UNISTD_H
#define LIBC_UNISTD_H

#ifdef __cplusplus
extern "C" {
#endif

#include <features.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <uapi/unistd.h>
/* The open flags that <unistd.h> must also define, spelled as in <fcntl.h>. */
#ifndef O_CLOEXEC
#define O_CLOEXEC   0x4000
#endif
#ifndef O_CLOFORK
#define O_CLOFORK   0x80000
#endif

/* zedBSD closes the descriptor before completing the close operation. */
#define POSIX_CLOSE_RESTART 0

#define _SC_PAGE_SIZE 1
#define _SC_PAGESIZE _SC_PAGE_SIZE
#define _SC_OPEN_MAX 2
#define _SC_CLK_TCK 3
#define _SC_JOB_CONTROL 4
#define _SC_THREADS 5
#define _SC_THREAD_PROCESS_SHARED 6
#define _SC_REALTIME_SIGNALS 7
#define _SC_SHARED_MEMORY_OBJECTS 8
#define _SC_SEMAPHORES 9
#define _SC_MESSAGE_PASSING 10
#define _SC_VERSION 11
#define _SC_2_VERSION 12
#define _SC_ARG_MAX 13
#define _SC_CHILD_MAX 14
#define _SC_STREAM_MAX 15
#define _SC_NPROCESSORS_CONF 16
#define _SC_NPROCESSORS_ONLN 17
#define _SC_THREAD_KEYS_MAX 18
#define _SC_THREAD_DESTRUCTOR_ITERATIONS 19
#define _SC_THREAD_STACK_MIN 20
#define _SC_THREAD_THREADS_MAX 21
#define _SC_SEM_NSEMS_MAX 22
#define _SC_SEM_VALUE_MAX 23
#define _SC_MQ_OPEN_MAX 24
#define _SC_MQ_PRIO_MAX 25
#define _SC_TIMERS 26
#define _SC_XOPEN_VERSION 27
#define _SC_XOPEN_UNIX 28
#define _SC_RTSIG_MAX 29
#define _SC_SIGQUEUE_MAX 30
#define _SC_DEVICE_CONTROL 31
/*
 * How large a buffer getpwnam_r and getpwuid_r may need for one entry.
 * A caller that will not guess allocates what this reports.
 */
#define _SC_GETPW_R_SIZE_MAX 32

/*
 * How large a buffer getgrnam_r and getgrgid_r may need for one group, and
 * ttyname_r for one terminal name.
 */
#define _SC_GETGR_R_SIZE_MAX 33
#define _SC_TTY_NAME_MAX 34
/* How many buffers one readv, writev or sendmsg takes (IOV_MAX of <sys/uio.h>). */
#define _SC_IOV_MAX 35

/* The rest of the sysconf() names of POSIX.1-2024, in the standard's order. */
#define _SC_2_CHAR_TERM 36
#define _SC_2_C_BIND 37
#define _SC_2_C_DEV 38
#define _SC_2_FORT_RUN 39
#define _SC_2_LOCALEDEF 40
#define _SC_2_SW_DEV 41
#define _SC_2_UPE 42
#define _SC_ADVISORY_INFO 43
#define _SC_AIO_LISTIO_MAX 44
#define _SC_AIO_MAX 45
#define _SC_AIO_PRIO_DELTA_MAX 46
#define _SC_ASYNCHRONOUS_IO 47
#define _SC_ATEXIT_MAX 48
#define _SC_BARRIERS 49
#define _SC_BC_BASE_MAX 50
#define _SC_BC_DIM_MAX 51
#define _SC_BC_SCALE_MAX 52
#define _SC_BC_STRING_MAX 53
#define _SC_CLOCK_SELECTION 54
#define _SC_COLL_WEIGHTS_MAX 55
#define _SC_CPUTIME 56
#define _SC_DELAYTIMER_MAX 57
#define _SC_EXPR_NEST_MAX 58
#define _SC_FSYNC 59
#define _SC_HOST_NAME_MAX 60
#define _SC_IPV6 61
#define _SC_LINE_MAX 62
#define _SC_LOGIN_NAME_MAX 63
#define _SC_MAPPED_FILES 64
#define _SC_MEMLOCK 65
#define _SC_MEMLOCK_RANGE 66
#define _SC_MEMORY_PROTECTION 67
#define _SC_MONOTONIC_CLOCK 68
#define _SC_NGROUPS_MAX 69
#define _SC_NSIG 70
#define _SC_PRIORITIZED_IO 71
#define _SC_PRIORITY_SCHEDULING 72
#define _SC_RAW_SOCKETS 73
#define _SC_READER_WRITER_LOCKS 74
#define _SC_REGEXP 75
#define _SC_RE_DUP_MAX 76
#define _SC_SAVED_IDS 77
#define _SC_SHELL 78
#define _SC_SPAWN 79
#define _SC_SPIN_LOCKS 80
#define _SC_SPORADIC_SERVER 81
#define _SC_SS_REPL_MAX 82
#define _SC_SYMLOOP_MAX 83
#define _SC_SYNCHRONIZED_IO 84
#define _SC_THREAD_ATTR_STACKADDR 85
#define _SC_THREAD_ATTR_STACKSIZE 86
#define _SC_THREAD_CPUTIME 87
#define _SC_THREAD_PRIORITY_SCHEDULING 88
#define _SC_THREAD_PRIO_INHERIT 89
#define _SC_THREAD_PRIO_PROTECT 90
#define _SC_THREAD_ROBUST_PRIO_INHERIT 91
#define _SC_THREAD_ROBUST_PRIO_PROTECT 92
#define _SC_THREAD_SAFE_FUNCTIONS 93
#define _SC_THREAD_SPORADIC_SERVER 94
#define _SC_TIMEOUTS 95
#define _SC_TIMER_MAX 96
#define _SC_TYPED_MEMORY_OBJECTS 97
#define _SC_TZNAME_MAX 98
#define _SC_V7_ILP32_OFF32 99
#define _SC_V7_ILP32_OFFBIG 100
#define _SC_V7_LP64_OFF64 101
#define _SC_V7_LPBIG_OFFBIG 102
#define _SC_V8_ILP32_OFF32 103
#define _SC_V8_ILP32_OFFBIG 104
#define _SC_V8_LP64_OFF64 105
#define _SC_V8_LPBIG_OFFBIG 106
#define _SC_XOPEN_CRYPT 107
#define _SC_XOPEN_ENH_I18N 108
#define _SC_XOPEN_REALTIME 109
#define _SC_XOPEN_REALTIME_THREADS 110
#define _SC_XOPEN_SHM 111
#define _SC_XOPEN_UUCP 112

/* The pages of physical memory the machine has; this name is not in POSIX. */
#define _SC_PHYS_PAGES 113

#define _PC_LINK_MAX 1
#define _PC_MAX_CANON 2
#define _PC_MAX_INPUT 3
#define _PC_NAME_MAX 4
#define _PC_PATH_MAX 5
#define _PC_PIPE_BUF 6
#define _PC_CHOWN_RESTRICTED 7
#define _PC_NO_TRUNC 8
#define _PC_VDISABLE 9
#define _PC_TEXTDOMAIN_MAX 10
#define _PC_2_SYMLINKS 11
#define _PC_ALLOC_SIZE_MIN 12
#define _PC_ASYNC_IO 13
#define _PC_FALLOC 14
#define _PC_FILESIZEBITS 15
#define _PC_PRIO_IO 16
#define _PC_REC_INCR_XFER_SIZE 17
#define _PC_REC_MAX_XFER_SIZE 18
#define _PC_REC_MIN_XFER_SIZE 19
#define _PC_REC_XFER_ALIGN 20
#define _PC_SYMLINK_MAX 21
#define _PC_SYNC_IO 22
#define _PC_TIMESTAMP_RESOLUTION 23

/*
 * The value of a terminal control character that is disabled; the
 * terminal driver uses the same byte (src/kern/tty/tty.c, TTY_VDISABLE).
 */
#define _POSIX_VDISABLE ((unsigned char)0xff)

/*
 * Prioritized input and output is supported for no file.  The other
 * execution-time constants (_POSIX_ASYNC_IO, _POSIX_FALLOC, _POSIX_SYNC_IO,
 * _POSIX_TIMESTAMP_RESOLUTION, _POSIX2_SYMLINKS) differ between files, so
 * they are left undefined and pathconf() answers them.
 */
#define _POSIX_PRIO_IO (-1)

#define _CS_PATH 1

/*
 * The C-language compilation environments' strings for confstr(): the
 * flags each environment takes (empty: the compiler's defaults are the
 * environment), those for threads, which environments are the
 * width-restricted ones, and the environment the utilities need.
 */
#define _CS_POSIX_V8_ILP32_OFF32_CFLAGS 2
#define _CS_POSIX_V8_ILP32_OFF32_LDFLAGS 3
#define _CS_POSIX_V8_ILP32_OFF32_LIBS 4
#define _CS_POSIX_V8_ILP32_OFFBIG_CFLAGS 5
#define _CS_POSIX_V8_ILP32_OFFBIG_LDFLAGS 6
#define _CS_POSIX_V8_ILP32_OFFBIG_LIBS 7
#define _CS_POSIX_V8_LP64_OFF64_CFLAGS 8
#define _CS_POSIX_V8_LP64_OFF64_LDFLAGS 9
#define _CS_POSIX_V8_LP64_OFF64_LIBS 10
#define _CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS 11
#define _CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS 12
#define _CS_POSIX_V8_LPBIG_OFFBIG_LIBS 13
#define _CS_POSIX_V8_THREADS_CFLAGS 14
#define _CS_POSIX_V8_THREADS_LDFLAGS 15
#define _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS 16
#define _CS_V8_ENV 17

/*
 * The V7 names of the same environments, which the standard still has:
 * they give the same strings as the V8 ones.
 */
#define _CS_POSIX_V7_ILP32_OFF32_CFLAGS 18
#define _CS_POSIX_V7_ILP32_OFF32_LDFLAGS 19
#define _CS_POSIX_V7_ILP32_OFF32_LIBS 20
#define _CS_POSIX_V7_ILP32_OFFBIG_CFLAGS 21
#define _CS_POSIX_V7_ILP32_OFFBIG_LDFLAGS 22
#define _CS_POSIX_V7_ILP32_OFFBIG_LIBS 23
#define _CS_POSIX_V7_LP64_OFF64_CFLAGS 24
#define _CS_POSIX_V7_LP64_OFF64_LDFLAGS 25
#define _CS_POSIX_V7_LP64_OFF64_LIBS 26
#define _CS_POSIX_V7_LPBIG_OFFBIG_CFLAGS 27
#define _CS_POSIX_V7_LPBIG_OFFBIG_LDFLAGS 28
#define _CS_POSIX_V7_LPBIG_OFFBIG_LIBS 29
#define _CS_POSIX_V7_THREADS_CFLAGS 30
#define _CS_POSIX_V7_THREADS_LDFLAGS 31
#define _CS_POSIX_V7_WIDTH_RESTRICTED_ENVS 32
#define _CS_V7_ENV 33

int access(const char *path, int mode);
int faccessat(int, const char *, int, int);
char *getcwd(char *buffer, size_t size);
int chdir(const char *path);
int fchdir(int descriptor);
unsigned sleep(unsigned seconds);
int usleep(useconds_t microseconds);
int pause(void);
char *getlogin(void);
int getlogin_r(char *, size_t);
int gethostname(char *, size_t);
/*
 * Narrows the name space this process resolves absolute paths in.  Not part
 * of POSIX, but the interface privilege separation in portable daemons is
 * written against.  The working directory moves with the root.
 */
int chroot(const char *);
int getentropy(void *buffer, size_t length);

/*
 * Reports whether the program was started with privileges its caller did
 * not have, so that a library can refuse to trust the environment.
 */
int issetugid(void);

/* Closes every descriptor at or above the one named. */
int closefrom(int);

/* Reports how many descriptors are open. */
int getdtablecount(void);

/* Reports the page size as a number rather than through sysconf. */
int getpagesize(void);

/* Reports how many descriptors the process may have (RLIMIT_NOFILE). */
int getdtablesize(void);

/*
 * Reports who the far end of a connected local socket was when it
 * connected, an identity the peer cannot change afterwards.
 */
int getpeereid(int, uid_t *, gid_t *);

#if __LIBC_BSD_VISIBLE || (defined(_XOPEN_SOURCE) && (_XOPEN_SOURCE - 0) < 600)
/*
 * Asks at the terminal for a password with the echo turned off.  The answer
 * is kept in a static area that the next call overwrites, so a caller that
 * needs it later must copy it.  A program that can choose should use
 * readpassphrase instead.
 */
char *getpass(const char *);
#endif

/*
 * Compiles a file mode written as text, such as "u+rw,go-w" or "755", once
 * so that it can be applied to many files, and applies it to one mode.  A
 * clause that names nobody spares the bits the file creation mask withholds.
 */
void *setmode(const char *);
mode_t getmode(const void *, mode_t);
int sethostname(const char *, size_t);
char *ttyname(int);
int ttyname_r(int, char *, size_t);
int isatty(int descriptor);
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
ssize_t pread(int, void *, size_t, off_t);
ssize_t pwrite(int, const void *, size_t, off_t);
int fsync(int);
int fdatasync(int);
int unlink(const char *);
int unlinkat(int, const char *, int);
int rmdir(const char *);
int renameat(int, const char *, int, const char *);
int renameat2(int, const char *, int, const char *, unsigned);
int link(const char *, const char *);
int linkat(int, const char *, int, const char *, int);
int symlink(const char *, const char *);
int symlinkat(const char *, int, const char *);
ssize_t readlink(const char *, char *, size_t);
ssize_t readlinkat(int, const char *, char *, size_t);
int truncate(const char *, off_t);
int ftruncate(int, off_t);
int close(int);
int posix_close(int, int);
int dup(int);
int dup2(int, int);
int dup3(int, int, int);
int pipe(int [2]);
int pipe2(int [2], int);
off_t lseek(int, off_t, int);
void _exit(int) __attribute__((__noreturn__));
int brk(void *address);
void *sbrk(intptr_t increment);
long sysconf(int name);
long pathconf(const char *, int);
long fpathconf(int, int);
size_t confstr(int, char *, size_t);

/* The terminal's foreground process group, as <termios.h> declares them too. */
pid_t tcgetpgrp(int);
int tcsetpgrp(int, pid_t);
pid_t fork(void);
pid_t vfork(void);
pid_t _Fork(void);
unsigned alarm(unsigned);
int execl(const char *, const char *, ...);
int execle(const char *, const char *, ...);
int execlp(const char *, const char *, ...);
int execv(const char *, char *const []);
int execve(const char *, char *const [], char *const []);
int execvp(const char *, char *const []);
int fexecve(int, char *const [], char *const []);
extern char **environ;
extern char *optarg;
extern int opterr, optind, optopt;

/*
 * Setting this asks the next getopt() to start a new scan, which is what a
 * program that parses more than one argument vector needs.  Setting optind
 * back to one is not enough on its own: how far into a run of single
 * letters the last scan had reached is not written down anywhere the
 * program can reach.
 */
extern int optreset;
int getopt(int, char *const [], const char *);
pid_t getpid(void);
pid_t getppid(void);
pid_t getpgrp(void);
pid_t getpgid(pid_t);
int setpgid(pid_t, pid_t);
int setpgrp(void);
pid_t setsid(void);
pid_t getsid(pid_t);
uid_t getuid(void);
int getresuid(uid_t *real, uid_t *effective, uid_t *saved);
uid_t geteuid(void);
gid_t getgid(void);
int getresgid(gid_t *real, gid_t *effective, gid_t *saved);
gid_t getegid(void);
int getgroups(int, gid_t []);
int setuid(uid_t);
int seteuid(uid_t);
int setgid(gid_t);
int setegid(gid_t);
int setgroups(size_t, const gid_t []);
int setreuid(uid_t, uid_t);
int setresuid(uid_t real, uid_t effective, uid_t saved);
int setregid(gid_t, gid_t);
int setresgid(gid_t real, gid_t effective, gid_t saved);
int chown(const char *, uid_t, gid_t);
int fchown(int, uid_t, gid_t);
int lchown(const char *, uid_t, gid_t);
int fchownat(int, const char *, uid_t, gid_t, int);

#define F_ULOCK 0
#define F_LOCK  1
#define F_TLOCK 2
#define F_TEST  3

int lockf(int, int, off_t);
long gethostid(void);
int nice(int);
char *crypt(const char *, const char *);
void encrypt(char [64], int);
void swab(const void *, void *, ssize_t);
void sync(void);

#ifdef __cplusplus
}
#endif

#endif
