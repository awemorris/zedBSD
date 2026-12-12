POSIX.1-2024 headers
====================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source tree compared: the zedBSD tree at commit `a8a987eb1a`, headers in [include/libc](../../include/libc) and [include/uapi](../../include/uapi). Spec: XBD chapter 13 (86 headers).

## How the items were checked

Every header page of XBD chapter 13 was parsed into the symbolic constants, macros, types, structures, structure members and function prototypes it requires, with each item's margin code. The header of the tree was preprocessed (GCC, `-nostdinc`, `-I include/libc -I include`, `-DKERN_UAPI_NATIVE`) under three feature selectors: `_XOPEN_SOURCE=800`, `_POSIX_C_SOURCE=202405L` and none. A constant, type, structure or prototype counts as present when the preprocessed text declares or defines it; a structure member counts as present when `__builtin_offsetof` compiles. All results are depth `P`. The parsed lists were reviewed by hand and the parser's noise was removed; items the page layout hides from the parser (variables such as `tzname`, the sized names such as `PRIdLEAST32`) were added by hand. A name that appears in a header page only in prose is not listed.

Items that are not Base are judged by the same check (depth `P`): the XSI items in the XSI columns, the option group items in the option columns. A header whose own items are all XSI or all of one option group takes its status from them. An item of an option group that zedBSD reports as unsupported (the `_POSIX_*` macro is `-1`) is `n/a` rather than `missing`; the groups are in [options](options.md).

## Headers

| Header | Code | Status | Depth | Base items found | Evidence and missing Base items | XSI items: found, missing | Option group items: found, missing |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `<aio.h>` | Base | supported | P | 26/26 | all found | - | 1 found |
| `<arpa/inet.h>` | Base | supported | P | 12/12 | all found | - | 1 found |
| `<assert.h>` | Base | supported | P | 2/2 | all found | - | - |
| `<complex.h>` | Base | missing | P | - | no `include/libc/complex.h` | - | - |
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
| `<iso646.h>` | Base | missing | P | - | no `include/libc/iso646.h` | - | - |
| `<langinfo.h>` | Base | supported | P | 88/88 | all found | - | - |
| `<libintl.h>` | Base | supported | P | 16/16 | all found | - | - |
| `<libgen.h>` | XSI | supported | P | 0/0 | all items found | 2 found | - |
| `<limits.h>` | Base | partial | P | 92/129 | 37 limits are not defined (see Details). POSIX lets an implementation omit a limit only where its value is indeterminate; the kernel has fixed values for several (for example `PIPE_BUF`, `IOV_MAX`, `NGROUPS_MAX`, `LINK_MAX`, `SYMLOOP_MAX`), and `<unistd.h>` also lacks many `_SC_*` and `_PC_*` names that report them (see its row) | - | - |
| `<locale.h>` | Base | supported | P | 16/16 | all found | - | - |
| `<math.h>` | Base | supported | P | 186/186 | all found | 28 found | - |
| `<monetary.h>` | Base | missing | P | - | no `include/libc/monetary.h` | - | - |
| `<mqueue.h>` | MSG | supported | P | 0/0 | all items found | - | 15 found |
| `<ndbm.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<net/if.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<netdb.h>` | Base | supported | P | 77/77 | all found | - | - |
| `<netinet/in.h>` | Base | supported | P | 18/18 | all found | - | 31 found |
| `<netinet/tcp.h>` | Base | supported | P | 1/1 | all found | - | - |
| `<nl_types.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<poll.h>` | Base | supported | P | 19/19 | all found | - | - |
| `<pthread.h>` | Base | partial | P | 99/101 | 2 missing: `PTHREAD_MUTEX_DEFAULT`, `PTHREAD_NULL`; 4 XSI or option item(s) missing | - | 8 found, 4 missing: `pthread_barrierattr_getpshared(TSH)`, `pthread_condattr_getpshared(TSH)`, `pthread_mutexattr_getpshared(TSH)`, `pthread_rwlockattr_getpshared(TSH)`, 21 n/a (option reported unsupported): `PTHREAD_EXPLICIT_SCHED(TPS)`, `PTHREAD_INHERIT_SCHED(TPS)`, `PTHREAD_PRIO_INHERIT(RPI)`, `PTHREAD_PRIO_NONE(MC1)`, `PTHREAD_PRIO_PROTECT(RPP)`, `PTHREAD_SCOPE_PROCESS(TPS)`, ... |
| `<pwd.h>` | Base | supported | P | 6/6 | all found | 3 found | - |
| `<regex.h>` | Base | supported | P | 31/31 | all found | - | - |
| `<sched.h>` | Base | supported | P | 7/7 | all found | - | 3 found, 8 n/a (option reported unsupported): `SCHED_SPORADIC(SS)`, `sched_get_priority_max(PS)`, `sched_get_priority_min(PS)`, `sched_getparam(PS)`, `sched_getscheduler(PS)`, `sched_rr_get_interval(PS)`, ... |
| `<search.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<semaphore.h>` | Base | supported | P | 13/13 | all found | - | - |
| `<setjmp.h>` | Base | supported | P | 5/5 | all found | - | - |
| `<signal.h>` | Base | partial | P | 127/129 | 2 missing: `SI_ASYNCIO`, `ucontext_t.uc_stack`; 1 XSI or option item(s) missing | 26 found | 0 found, 1 missing: `SI_MESGQ(MSG)` |
| `<spawn.h>` | SPN | supported | P | 0/0 | all required items found; 6 item(s) of an option reported unsupported are n/a | - | 28 found, 6 n/a (option reported unsupported): `POSIX_SPAWN_SETSCHEDPARAM(PS)`, `POSIX_SPAWN_SETSCHEDULER(PS)`, `posix_spawnattr_getschedparam(PS)`, `posix_spawnattr_getschedpolicy(PS)`, `posix_spawnattr_setschedparam(PS)`, `posix_spawnattr_setschedpolicy(PS)` |
| `<stdalign.h>` | Base | supported | P | 2/2 | all found | - | - |
| `<stdarg.h>` | Base | supported | P | 5/5 | all found | - | - |
| `<stdatomic.h>` | Base | supported | P | 42/42 | all found | - | - |
| `<stdbool.h>` | Base | supported | P | 4/4 | all found | - | - |
| `<stddef.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<stdint.h>` | Base | supported | P | 111/111 | all found | 1 found | - |
| `<stdio.h>` | Base | partial | P | 85/87 | 2 missing: `fmemopen`, `open_memstream` | - | - |
| `<stdlib.h>` | Base | partial | P | 58/71 | 13 missing: the `<sys/wait.h>` names (`WEXITSTATUS`, `WNOHANG`, ...) and the `<fcntl.h>` names (`O_APPEND`, `O_CLOEXEC`, `O_CLOFORK`, `O_SYNC`) that the page requires `<stdlib.h>` to make visible; 4 XSI or option item(s) missing | 21 found, 2 missing: `O_NOCTTY(XSI)`, `O_RDWR(XSI)` | 1 found, 2 missing: `O_DSYNC(SIO)`, `O_RSYNC(SIO)` |
| `<stdnoreturn.h>` | Base | supported | P | 1/1 | all found | - | - |
| `<string.h>` | Base | supported | P | 37/37 | all found | 1 found | - |
| `<strings.h>` | Base | supported | P | 6/6 | all found | 3 found | - |
| `<sys/ipc.h>` | XSI | supported | P | 0/0 | all items found | 16 found | - |
| `<sys/mman.h>` | Base | partial | P | 13/13 | no Base item is missing; 5 XSI or option item(s) are: `O_RDONLY(SHM)`, `O_RDWR(SHM)`, `O_CREAT(SHM)`, `O_EXCL(SHM)`, `O_TRUNC(SHM)` | 4 found | 10 found, 5 missing: `O_RDONLY(SHM)`, `O_RDWR(SHM)`, `O_CREAT(SHM)`, `O_EXCL(SHM)`, `O_TRUNC(SHM)`, 14 n/a (option reported unsupported): `MCL_CURRENT(ML)`, `MCL_FUTURE(ML)`, `POSIX_TYPED_MEM_ALLOCATE(TYM)`, `POSIX_TYPED_MEM_ALLOCATE_CONTIG(TYM)`, `POSIX_TYPED_MEM_MAP_ALLOCATABLE(TYM)`, `posix_typed_mem_info(TYM)`, ... |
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
| `<tgmath.h>` | Base | missing | P | - | no `include/libc/tgmath.h` | - | - |
| `<threads.h>` | Base | supported | P | 34/34 | all found | - | - |
| `<time.h>` | Base | supported | P | 54/54 | all found | 7 found | 1 found, 3 n/a (option reported unsupported): `CLOCK_PROCESS_CPUTIME_ID(CPT)`, `CLOCK_THREAD_CPUTIME_ID(TCT)`, `clock_getcpuclockid(CPT)` |
| `<uchar.h>` | Base | supported | P | 7/7 | all found | - | - |
| `<unistd.h>` | Base | partial | P | 225/337 | 112 missing: `_POSIX_ASYNC_IO`, `_POSIX_FALLOC`, `_POSIX_PRIO_IO`, `_POSIX_SYNC_IO`, `_POSIX_TIMESTAMP_RESOLUTION`, `_POSIX2_SYMLINKS`, ... (see Details) | 21 found | 2 found |
| `<utmpx.h>` | XSI | supported | P | 0/0 | all items found | 24 found | - |
| `<wchar.h>` | Base | partial | P | 81/82 | 1 missing: `open_wmemstream` | 2 found | - |
| `<wctype.h>` | Base | supported | P | 40/40 | all found | - | - |
| `<wordexp.h>` | Base | missing | P | - | no `include/libc/wordexp.h` | - | - |

Summary of the 86 headers: 5 missing, 9 partial, 72 supported.

## Details of the missing Base items

| Header | Kind | Missing items |
| --- | --- | --- |
| `<complex.h>` | header | the header does not exist |
| `<fcntl.h>` | const | `O_EXEC`, `O_SEARCH` |
| `<iso646.h>` | header | the header does not exist |
| `<limits.h>` | const | `AIO_LISTIO_MAX`, `AIO_MAX`, `AIO_PRIO_DELTA_MAX`, `ATEXIT_MAX`, `CHILD_MAX`, `DELAYTIMER_MAX`, `IOV_MAX`, `LOGIN_NAME_MAX`, `MQ_OPEN_MAX`, `MQ_PRIO_MAX`, `OPEN_MAX`, `PAGESIZE`, `PAGE_SIZE`, `PTHREAD_DESTRUCTOR_ITERATIONS`, `PTHREAD_KEYS_MAX`, `PTHREAD_STACK_MIN`, `PTHREAD_THREADS_MAX`, `SEM_NSEMS_MAX`, `SEM_VALUE_MAX`, `SS_REPL_MAX`, `STREAM_MAX`, `SYMLOOP_MAX`, `TIMER_MAX`, `TTY_NAME_MAX`, `TZNAME_MAX`, `FILESIZEBITS`, `LINK_MAX`, `MAX_CANON`, `MAX_INPUT`, `PIPE_BUF`, `POSIX_ALLOC_SIZE_MIN`, `POSIX_REC_INCR_XFER_SIZE`, `POSIX_REC_MAX_XFER_SIZE`, `POSIX_REC_MIN_XFER_SIZE`, `POSIX_REC_XFER_ALIGN`, `SYMLINK_MAX`, `NGROUPS_MAX` |
| `<monetary.h>` | header | the header does not exist |
| `<pthread.h>` | const | `PTHREAD_MUTEX_DEFAULT`, `PTHREAD_NULL` |
| `<signal.h>` | const | `SI_ASYNCIO` |
| `<signal.h>` | member | `ucontext_t.uc_stack` |
| `<stdio.h>` | func | `fmemopen`, `open_memstream` |
| `<stdlib.h>` | const | `WCOREDUMP`, `WEXITSTATUS`, `WIFEXITED`, `WIFSIGNALED`, `WIFSTOPPED`, `WNOHANG`, `WSTOPSIG`, `WTERMSIG`, `WUNTRACED`, `O_APPEND`, `O_CLOEXEC`, `O_CLOFORK`, `O_SYNC` |
| `<tgmath.h>` | header | the header does not exist |
| `<unistd.h>` | const | `_POSIX_ASYNC_IO`, `_POSIX_FALLOC`, `_POSIX_PRIO_IO`, `_POSIX_SYNC_IO`, `_POSIX_TIMESTAMP_RESOLUTION`, `_POSIX2_SYMLINKS`, `_CS_POSIX_V7_ILP32_OFF32_CFLAGS`, `_CS_POSIX_V7_ILP32_OFF32_LDFLAGS`, `_CS_POSIX_V7_ILP32_OFF32_LIBS`, `_CS_POSIX_V7_ILP32_OFFBIG_CFLAGS`, `_CS_POSIX_V7_ILP32_OFFBIG_LDFLAGS`, `_CS_POSIX_V7_ILP32_OFFBIG_LIBS`, `_CS_POSIX_V7_LP64_OFF64_CFLAGS`, `_CS_POSIX_V7_LP64_OFF64_LDFLAGS`, `_CS_POSIX_V7_LP64_OFF64_LIBS`, `_CS_POSIX_V7_LPBIG_OFFBIG_CFLAGS`, `_CS_POSIX_V7_LPBIG_OFFBIG_LDFLAGS`, `_CS_POSIX_V7_LPBIG_OFFBIG_LIBS`, `_CS_POSIX_V7_THREADS_CFLAGS`, `_CS_POSIX_V7_THREADS_LDFLAGS`, `_CS_POSIX_V7_WIDTH_RESTRICTED_ENVS`, `_CS_V7_ENV`, `_PC_2_SYMLINKS`, `_PC_ALLOC_SIZE_MIN`, `_PC_ASYNC_IO`, `_PC_FALLOC`, `_PC_FILESIZEBITS`, `_PC_PRIO_IO`, `_PC_REC_INCR_XFER_SIZE`, `_PC_REC_MAX_XFER_SIZE`, `_PC_REC_MIN_XFER_SIZE`, `_PC_REC_XFER_ALIGN`, `_PC_SYMLINK_MAX`, `_PC_SYNC_IO`, `_PC_TIMESTAMP_RESOLUTION`, `_SC_2_C_BIND`, `_SC_2_C_DEV`, `_SC_2_CHAR_TERM`, `_SC_2_FORT_RUN`, `_SC_2_LOCALEDEF`, `_SC_2_SW_DEV`, `_SC_2_UPE`, `_SC_ADVISORY_INFO`, `_SC_AIO_LISTIO_MAX`, `_SC_AIO_MAX`, `_SC_AIO_PRIO_DELTA_MAX`, `_SC_ASYNCHRONOUS_IO`, `_SC_ATEXIT_MAX`, `_SC_BARRIERS`, `_SC_BC_BASE_MAX`, `_SC_BC_DIM_MAX`, `_SC_BC_SCALE_MAX`, `_SC_BC_STRING_MAX`, `_SC_CLOCK_SELECTION`, `_SC_COLL_WEIGHTS_MAX`, `_SC_CPUTIME`, `_SC_DELAYTIMER_MAX`, `_SC_EXPR_NEST_MAX`, `_SC_FSYNC`, `_SC_HOST_NAME_MAX`, `_SC_IPV6`, `_SC_LINE_MAX`, `_SC_LOGIN_NAME_MAX`, `_SC_MAPPED_FILES`, `_SC_MEMLOCK`, `_SC_MEMLOCK_RANGE`, `_SC_MEMORY_PROTECTION`, `_SC_MONOTONIC_CLOCK`, `_SC_NGROUPS_MAX`, `_SC_NSIG`, `_SC_PRIORITIZED_IO`, `_SC_PRIORITY_SCHEDULING`, `_SC_RAW_SOCKETS`, `_SC_RE_DUP_MAX`, `_SC_READER_WRITER_LOCKS`, `_SC_REGEXP`, `_SC_SAVED_IDS`, `_SC_SHELL`, `_SC_SPAWN`, `_SC_SPIN_LOCKS`, `_SC_SPORADIC_SERVER`, `_SC_SS_REPL_MAX`, `_SC_SYMLOOP_MAX`, `_SC_SYNCHRONIZED_IO`, `_SC_THREAD_ATTR_STACKADDR`, `_SC_THREAD_ATTR_STACKSIZE`, `_SC_THREAD_CPUTIME`, `_SC_THREAD_PRIO_INHERIT`, `_SC_THREAD_PRIO_PROTECT`, `_SC_THREAD_PRIORITY_SCHEDULING`, `_SC_THREAD_ROBUST_PRIO_INHERIT`, `_SC_THREAD_ROBUST_PRIO_PROTECT`, `_SC_THREAD_SAFE_FUNCTIONS`, `_SC_THREAD_SPORADIC_SERVER`, `_SC_TIMEOUTS`, `_SC_TIMER_MAX`, `_SC_TYPED_MEMORY_OBJECTS`, `_SC_TZNAME_MAX`, `_SC_V8_ILP32_OFF32`, `_SC_V8_ILP32_OFFBIG`, `_SC_V8_LP64_OFF64`, `_SC_V8_LPBIG_OFFBIG`, `_SC_V7_ILP32_OFF32`, `_SC_V7_ILP32_OFFBIG`, `_SC_V7_LP64_OFF64`, `_SC_V7_LPBIG_OFFBIG`, `_SC_XOPEN_CRYPT`, `_SC_XOPEN_ENH_I18N`, `_SC_XOPEN_REALTIME`, `_SC_XOPEN_REALTIME_THREADS`, `_SC_XOPEN_SHM`, `_SC_XOPEN_UUCP` |
| `<wchar.h>` | func | `open_wmemstream` |
| `<wordexp.h>` | header | the header does not exist |

## Details of the missing XSI items

| Header | Missing items |
| --- | --- |
| `<stdlib.h>` | `O_NOCTTY(XSI)`, `O_RDWR(XSI)` |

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
| `_POSIX_ASYNCHRONOUS_IO` | 202405L | `(-1)` | partial |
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

