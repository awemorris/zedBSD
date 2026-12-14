POSIX.1-2024 headers
====================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source tree compared: the zedBSD tree at commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)), headers in [include/libc](../../include/libc) and [include/uapi](../../include/uapi). Spec: XBD chapter 13 (86 headers).

## How the items were checked

Every header page of XBD chapter 13 was parsed into the symbolic constants, macros, types, structures, structure members and function prototypes it requires, with each item's margin code. The header of the tree was preprocessed (GCC, `-nostdinc`, `-I include/libc -I include`, `-DKERN_UAPI_NATIVE`) under three feature selectors: `_XOPEN_SOURCE=800`, `_POSIX_C_SOURCE=202405L` and none. A constant, type, structure or prototype counts as present when the preprocessed text declares or defines it; a structure member counts as present when `__builtin_offsetof` compiles. All results are depth `P`. The parsed lists were reviewed by hand and the parser's noise was removed; items the page layout hides from the parser (variables such as `tzname`, the sized names such as `PRIdLEAST32`) were added by hand. A name that appears in a header page only in prose is not listed.

Items that are not Base are judged by the same check (depth `P`): the XSI items in the XSI columns, the option group items in the option columns. A header whose own items are all XSI or all of one option group takes its status from them. An item of an option group that zedBSD reports as unsupported (the `_POSIX_*` macro is `-1`) is `n/a` rather than `missing`; the groups are in [options](options.md).

## Headers

| Header | Code | Status | Depth | Base items found | Evidence and missing Base items | XSI items: found, missing | Option group items: found, missing |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `<aio.h>` | Base | supported | P | 26/26 | all found | - | 1 found |
| `<arpa/inet.h>` | Base | supported | P | 12/12 | all found | - | 1 found |
| `<assert.h>` | Base | supported | P | 2/2 | all found | - | - |
| `<complex.h>` | Base | partial | P | - | the header exists; every function name is declared, and 36 are not defined in the C library: `cacos`, `casin`, `catan`, `ccos`, `csin`, `ctan`, `cacosh`, `casinh`, `catanh`, `ccosh`, `csinh`, `ctanh` with their `f` and `l` forms (see [libc](libc.md)) | - | - |
| `<cpio.h>` | Base | supported | P | 20/20 | all found | - | - |
| `<ctype.h>` | Base | supported | P | 29/29 | all found | - | - |
| `<devctl.h>` | DC | supported | P | 0/0 | all items found | - | 2 found |
| `<dirent.h>` | Base | supported | P | 25/25 | all found | 2 found | - |
| `<dlfcn.h>` | Base | supported | P | 14/14 | all found | - | - |
| `<endian.h>` | Base | supported | P | 16/16 | all found | - | - |
| `<errno.h>` | Base | supported | P | 79/79 | all found | - | - |
| `<fcntl.h>` | Base | partial | P | 61/63 | 2 missing: `O_EXEC`, `O_SEARCH` | - | 8 found |
| `<fenv.h>` | Base | supported | P | 13/13 | all found | - | - |
| `<float.h>` | Base | supported | P | 35/35 | all found | - | - |
| `<fmtmsg.h>` | XSI | supported | P | 0/0 | all items found | 26 found | - |
| `<fnmatch.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<ftw.h>` | XSI | supported | P | 0/0 | all items found | 17 found | - |
| `<glob.h>` | Base | supported | P | 17/17 | all found | - | - |
| `<grp.h>` | Base | supported | P | 9/9 | all found | 3 found | - |
| `<iconv.h>` | Base | supported | P | 4/4 | all found | - | - |
| `<inttypes.h>` | Base | supported | P | 164/164 | all found | - | - |
| `<iso646.h>` | Base | supported | P | 11/11 | all found | - | - |
| `<langinfo.h>` | Base | supported | P | 88/88 | all found | - | - |
| `<libintl.h>` | Base | supported | P | 16/16 | all found | - | - |
| `<libgen.h>` | XSI | supported | P | 0/0 | all items found | 2 found | - |
| `<limits.h>` | Base | supported | P | 108/129 | 21 limits are not defined, because each has no single value that the header could state: the limits of the processes and of the system that `sysconf()` reports (`AIO_LISTIO_MAX`, `AIO_MAX`, `ATEXIT_MAX`, `CHILD_MAX`, `MQ_OPEN_MAX`, `OPEN_MAX`, `PAGESIZE`, `PAGE_SIZE`, `PTHREAD_THREADS_MAX`, `SEM_NSEMS_MAX`, `SS_REPL_MAX`, `STREAM_MAX`, `TIMER_MAX`) and the limits that depend on the file system and that `pathconf()` reports (`FILESIZEBITS`, `LINK_MAX`, `POSIX_ALLOC_SIZE_MIN`, `POSIX_REC_INCR_XFER_SIZE`, `POSIX_REC_MAX_XFER_SIZE`, `POSIX_REC_MIN_XFER_SIZE`, `POSIX_REC_XFER_ALIGN`, `SYMLINK_MAX`); POSIX lets an implementation leave out a limit whose value is indeterminate. `PIPE_BUF`, `NGROUPS_MAX`, `SYMLOOP_MAX`, `IOV_MAX`, `TZNAME_MAX`, `PTHREAD_KEYS_MAX` and the others are defined (see Details) | - | - |
| `<locale.h>` | Base | supported | P | 16/16 | all found | - | - |
| `<math.h>` | Base | supported | P | 186/186 | all found | 28 found | - |
| `<monetary.h>` | Base | supported | P | all found | all items found (every name was used in a compiled test) | - | - |
| `<mqueue.h>` | MSG | supported | P | 0/0 | all items found | - | 15 found |
| `<ndbm.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<net/if.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<netdb.h>` | Base | supported | P | 77/77 | all found | - | - |
| `<netinet/in.h>` | Base | supported | P | 18/18 | all found | - | 31 found |
| `<netinet/tcp.h>` | Base | supported | P | 1/1 | all found | - | - |
| `<nl_types.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<poll.h>` | Base | supported | P | 19/19 | all found | - | - |
| `<pthread.h>` | Base | supported | P | 101/101 | all found | - | 12 found, 21 n/a (option reported unsupported): `PTHREAD_EXPLICIT_SCHED(TPS)`, `PTHREAD_INHERIT_SCHED(TPS)`, `PTHREAD_PRIO_INHERIT(RPI)`, `PTHREAD_PRIO_NONE(MC1)`, `PTHREAD_PRIO_PROTECT(RPP)`, `PTHREAD_SCOPE_PROCESS(TPS)`, ... |
| `<pwd.h>` | Base | supported | P | 6/6 | all found | 3 found | - |
| `<regex.h>` | Base | supported | P | 31/31 | all found | - | - |
| `<sched.h>` | Base | supported | P | 7/7 | all found | - | 3 found, 8 n/a (option reported unsupported): `SCHED_SPORADIC(SS)`, `sched_get_priority_max(PS)`, `sched_get_priority_min(PS)`, `sched_getparam(PS)`, `sched_getscheduler(PS)`, `sched_rr_get_interval(PS)`, ... |
| `<search.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<semaphore.h>` | Base | supported | P | 13/13 | all found | - | - |
| `<setjmp.h>` | Base | supported | P | 5/5 | all found | - | - |
| `<signal.h>` | Base | partial | P | 128/129 | 1 missing: `ucontext_t.uc_stack` | 26 found | 1 found |
| `<spawn.h>` | SPN | supported | P | 0/0 | all required items found; 6 item(s) of an option reported unsupported are n/a | - | 28 found, 6 n/a (option reported unsupported): `POSIX_SPAWN_SETSCHEDPARAM(PS)`, `POSIX_SPAWN_SETSCHEDULER(PS)`, `posix_spawnattr_getschedparam(PS)`, `posix_spawnattr_getschedpolicy(PS)`, `posix_spawnattr_setschedparam(PS)`, `posix_spawnattr_setschedpolicy(PS)` |
| `<stdalign.h>` | Base | supported | P | 2/2 | all found | - | - |
| `<stdarg.h>` | Base | supported | P | 5/5 | all found | - | - |
| `<stdatomic.h>` | Base | supported | P | 42/42 | all found | - | - |
| `<stdbool.h>` | Base | supported | P | 4/4 | all found | - | - |
| `<stddef.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<stdint.h>` | Base | supported | P | 111/111 | all found | 1 found | - |
| `<stdio.h>` | Base | supported | P | 87/87 | all found | - | - |
| `<stdlib.h>` | Base | supported | P | 71/71 | all found | 23 found | 3 found |
| `<stdnoreturn.h>` | Base | supported | P | 1/1 | all found | - | - |
| `<string.h>` | Base | supported | P | 37/37 | all found | 1 found | - |
| `<strings.h>` | Base | supported | P | 6/6 | all found | 3 found | - |
| `<sys/ipc.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<sys/mman.h>` | Base | supported | P | 13/13 | all found | 4 found | 15 found, 14 n/a (option reported unsupported): `MCL_CURRENT(ML)`, `MCL_FUTURE(ML)`, `POSIX_TYPED_MEM_ALLOCATE(TYM)`, `POSIX_TYPED_MEM_ALLOCATE_CONTIG(TYM)`, `POSIX_TYPED_MEM_MAP_ALLOCATABLE(TYM)`, `posix_typed_mem_info(TYM)`, ... |
| `<sys/msg.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<sys/resource.h>` | Base | supported | P | 17/17 | all found | 14 found | - |
| `<sys/select.h>` | Base | supported | P | 15/15 | all found | - | - |
| `<sys/sem.h>` | XSI | supported | P | 0/0 | all items found | 21 found | - |
| `<sys/shm.h>` | XSI | supported | P | 0/0 | all items found | 19 found | - |
| `<sys/socket.h>` | Base | supported | P | 93/93 | all found | - | - |
| `<sys/stat.h>` | Base | supported | P | 51/51 | all found | 15 found | 3 found |
| `<sys/statvfs.h>` | Base | supported | P | 17/17 | all found | - | - |
| `<sys/time.h>` | XSI | supported | P | 0/0 | all items found | 5 found | - |
| `<sys/times.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<sys/types.h>` | Base | supported | P | 28/28 | all found | 1 found | - |
| `<sys/uio.h>` | XSI | supported | P | 0/0 | all items found | 6 found | - |
| `<sys/un.h>` | Base | supported | P | 4/4 | all found | - | - |
| `<sys/utsname.h>` | Base | supported | P | 1/1 | all found | - | - |
| `<sys/wait.h>` | Base | supported | P | 21/21 | all found | 1 found | - |
| `<syslog.h>` | XSI | supported | P | 0/0 | all items found | 36 found | - |
| `<tar.h>` | Base | supported | P | 25/25 | all found | - | - |
| `<termios.h>` | Base | supported | P | 109/109 | all found | 16 found | - |
| `<tgmath.h>` | Base | supported | P | all found | every type-generic macro of the page is defined (each name was tested with `#ifdef`); the complex forms of the macros need the complex functions that are declared but not defined (see `<complex.h>`) | - | - |
| `<threads.h>` | Base | supported | P | 34/34 | all found | - | - |
| `<time.h>` | Base | supported | P | 54/54 | all found | 7 found | 1 found, 3 n/a (option reported unsupported): `CLOCK_PROCESS_CPUTIME_ID(CPT)`, `CLOCK_THREAD_CPUTIME_ID(TCT)`, `clock_getcpuclockid(CPT)` |
| `<uchar.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<unistd.h>` | Base | partial | P | 332/337 | 5 not defined: `_POSIX_ASYNC_IO`, `_POSIX_FALLOC`, `_POSIX_SYNC_IO`, `_POSIX_TIMESTAMP_RESOLUTION` and `_POSIX2_SYMLINKS`, which the standard lets a system leave undefined (the value then comes from `pathconf()`, which reports 1 for `_PC_ASYNC_IO`); every `_SC_*`, `_PC_*` and `_CS_*` name of the standard is defined. The partial status is the option macros below, whose values are not those the standard requires | 21 found | 2 found |
| `<utmpx.h>` | XSI | supported | P | 0/0 | all items found | 24 found | - |
| `<wchar.h>` | Base | supported | P | 82/82 | all found | 2 found | - |
| `<wctype.h>` | Base | supported | P | 40/40 | all found | - | - |
| `<wordexp.h>` | Base | supported | P | all found | all items found (every name was used in a compiled test) | - | - |

Summary of the 86 headers: 0 missing, 4 partial, 82 supported.

## Details of the missing Base items

| Header | Kind | Missing items |
| --- | --- | --- |
| `<complex.h>` | func | `cacos`, `cacosf`, `cacosl`, `casin`, `casinf`, `casinl`, `catan`, `catanf`, `catanl`, `ccos`, `ccosf`, `ccosl`, `csin`, `csinf`, `csinl`, `ctan`, `ctanf`, `ctanl`, `cacosh`, `cacoshf`, `cacoshl`, `casinh`, `casinhf`, `casinhl`, `catanh`, `catanhf`, `catanhl`, `ccosh`, `ccoshf`, `ccoshl`, `csinh`, `csinhf`, `csinhl`, `ctanh`, `ctanhf`, `ctanhl` (declared, not defined) |
| `<fcntl.h>` | const | `O_EXEC`, `O_SEARCH` |
| `<limits.h>` | const | `AIO_LISTIO_MAX`, `AIO_MAX`, `ATEXIT_MAX`, `CHILD_MAX`, `MQ_OPEN_MAX`, `OPEN_MAX`, `PAGESIZE`, `PAGE_SIZE`, `PTHREAD_THREADS_MAX`, `SEM_NSEMS_MAX`, `SS_REPL_MAX`, `STREAM_MAX`, `TIMER_MAX`, `FILESIZEBITS`, `LINK_MAX`, `POSIX_ALLOC_SIZE_MIN`, `POSIX_REC_INCR_XFER_SIZE`, `POSIX_REC_MAX_XFER_SIZE`, `POSIX_REC_MIN_XFER_SIZE`, `POSIX_REC_XFER_ALIGN`, `SYMLINK_MAX` (left out because the value is indeterminate; see the row above) |
| `<signal.h>` | member | `ucontext_t.uc_stack` |
| `<unistd.h>` | const | `_POSIX_ASYNC_IO`, `_POSIX_FALLOC`, `_POSIX_SYNC_IO`, `_POSIX_TIMESTAMP_RESOLUTION`, `_POSIX2_SYMLINKS` (allowed to be undefined) |

## Details of the missing XSI items

None.

## Details of the missing option group items

Items of an option that zedBSD provides (the `_POSIX_*` macro is not `-1`) and that are absent.

| Header | Missing items (code in parentheses) |
| --- | --- |
| `<pthread.h>` | `pthread_barrierattr_getpshared(TSH)`, `pthread_condattr_getpshared(TSH)`, `pthread_mutexattr_getpshared(TSH)`, `pthread_rwlockattr_getpshared(TSH)` |
| `<signal.h>` | `SI_MESGQ(MSG)` |
| `<stdlib.h>` | `O_DSYNC(SIO)`, `O_RSYNC(SIO)` |
| `<sys/mman.h>` | `O_RDONLY(SHM)`, `O_RDWR(SHM)`, `O_CREAT(SHM)`, `O_EXCL(SHM)`, `O_TRUNC(SHM)` |

## Items of options reported as unsupported (`n/a`)

These items belong to an option group that `<unistd.h>` reports as unsupported (the macro is `-1`), so their absence is consistent. The groups are listed in [options](options.md).

| Header | Items (code in parentheses) |
| --- | --- |
| `<pthread.h>` | `PTHREAD_EXPLICIT_SCHED(TPS)`, `PTHREAD_INHERIT_SCHED(TPS)`, `PTHREAD_PRIO_INHERIT(RPI)`, `PTHREAD_PRIO_NONE(MC1)`, `PTHREAD_PRIO_PROTECT(RPP)`, `PTHREAD_SCOPE_PROCESS(TPS)`, `PTHREAD_SCOPE_SYSTEM(TPS)`, `pthread_attr_getinheritsched(TPS)`, `pthread_attr_getschedpolicy(TPS)`, `pthread_attr_getscope(TPS)`, `pthread_attr_setinheritsched(TPS)`, `pthread_attr_setschedpolicy(TPS)`, `pthread_attr_setscope(TPS)`, `pthread_getcpuclockid(TCT)`, `pthread_mutex_getprioceiling(RPP)`, `pthread_mutex_setprioceiling(RPP)`, `pthread_mutexattr_getprioceiling(RPP)`, `pthread_mutexattr_getprotocol(MC1)`, `pthread_mutexattr_setprioceiling(RPP)`, `pthread_mutexattr_setprotocol(MC1)`, `pthread_setschedprio(TPS)` |
| `<sched.h>` | `SCHED_SPORADIC(SS)`, `sched_get_priority_max(PS)`, `sched_get_priority_min(PS)`, `sched_getparam(PS)`, `sched_getscheduler(PS)`, `sched_rr_get_interval(PS)`, `sched_setparam(PS)`, `sched_setscheduler(PS)` |
| `<spawn.h>` | `POSIX_SPAWN_SETSCHEDPARAM(PS)`, `POSIX_SPAWN_SETSCHEDULER(PS)`, `posix_spawnattr_getschedparam(PS)`, `posix_spawnattr_getschedpolicy(PS)`, `posix_spawnattr_setschedparam(PS)`, `posix_spawnattr_setschedpolicy(PS)` |
| `<sys/mman.h>` | `MCL_CURRENT(ML)`, `MCL_FUTURE(ML)`, `POSIX_TYPED_MEM_ALLOCATE(TYM)`, `POSIX_TYPED_MEM_ALLOCATE_CONTIG(TYM)`, `POSIX_TYPED_MEM_MAP_ALLOCATABLE(TYM)`, `posix_typed_mem_info(TYM)`, `O_WRONLY(TYM)`, `O_CLOEXEC(TYM)`, `O_CLOFORK(TYM)`, `mlockall(ML)`, `munlockall(ML)`, `posix_mem_offset(TYM)`, `posix_typed_mem_get_info(TYM)`, `posix_typed_mem_open(TYM)` |
| `<time.h>` | `CLOCK_PROCESS_CPUTIME_ID(CPT)`, `CLOCK_THREAD_CPUTIME_ID(TCT)`, `clock_getcpuclockid(CPT)` |

## Feature test and option macros of `<unistd.h>`

POSIX.1-2024 section 2.1.3 requires these symbols to be defined with a value other than `-1` (or a stated value). The value is the one the header gives under `_XOPEN_SOURCE=800`.

| Macro | Required | Value in the tree | Status |
| --- | --- | --- | --- |
| `_POSIX_VERSION` | 202405L | `202405L` | supported |
| `_POSIX_CHOWN_RESTRICTED` | not -1 | `1` | supported |
| `_POSIX_NO_TRUNC` | not -1 | `1` | supported |
| `_POSIX_ASYNCHRONOUS_IO` | 202405L | `202405L` | supported |
| `_POSIX_BARRIERS` | 202405L | `202405L` | supported |
| `_POSIX_CLOCK_SELECTION` | 202405L | `202405L` | supported |
| `_POSIX_MAPPED_FILES` | 202405L | `202405L` | supported |
| `_POSIX_MEMORY_PROTECTION` | 202405L | `202405L` | supported |
| `_POSIX_MONOTONIC_CLOCK` | 202405L | `200809L` | partial |
| `_POSIX_READER_WRITER_LOCKS` | 202405L | `202405L` | supported |
| `_POSIX_REALTIME_SIGNALS` | 202405L | `200809L` | partial |
| `_POSIX_SEMAPHORES` | 202405L | `200809L` | partial |
| `_POSIX_SPIN_LOCKS` | 202405L | `202405L` | supported |
| `_POSIX_THREAD_SAFE_FUNCTIONS` | 202405L | `(-1)` | partial |
| `_POSIX_THREADS` | 202405L | `200809L` | partial |
| `_POSIX_TIMEOUTS` | 202405L | `202405L` | supported |
| `_POSIX_TIMERS` | 202405L | `200809L` | partial |
| `_POSIX2_C_BIND` | 202405L | `202405L` | supported |
| `_POSIX_JOB_CONTROL` | > 0 | `1` | supported |
| `_POSIX_REGEXP` | > 0 | `1` | supported |
| `_POSIX_SAVED_IDS` | > 0 | `1` | supported |
| `_POSIX_SHELL` | > 0 | `1` | supported |
| `_POSIX_VDISABLE` | not -1 | `((unsigned char)0xff)` | supported |

The option symbols (`_POSIX_ADVISORY_INFO`, `_POSIX_CPUTIME`, `_POSIX_MEMLOCK` and the rest of the list in section 2.1.3) are judged in stage 3; their values and the verdict on each are in [options](options.md).

