POSIX.1-2024 gaps
=================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

What zedBSD lacks compared with POSIX.1-2024, at commit `a8a987eb1a`. It lists every Base and XSI gap found in [headers](headers.md), [libc](libc.md), [syscalls](syscalls.md), [threads and realtime](threads-realtime.md), [shell](shell.md), [utilities](utilities.md) and [environment](environment.md), grouped so that one entry is one piece of work. The XSI-wide requirements are in [xsi](xsi.md). The option groups are judged in [options](options.md), which also names the groups that zedBSD should not claim.

Impact and effort are the scales of the overview: impact `H` widely used, `M` used by some programs, `L` rarely used; effort `S` a few lines, `M` one function family or utility, `L` several files, `XL` a new kernel subsystem. Both are estimates from reading the source, not measurements.

## Summary

| Area | Document | Result |
| --- | --- | --- |
| Headers | [headers.md](headers.md) | 86 headers: 5 missing, 9 partial, 72 supported |
| System interfaces: kernel | [syscalls.md](syscalls.md) | 192 functions: 4 n/a, 8 partial, 180 supported |
| System interfaces: C library | [libc.md](libc.md) | 866 functions: 76 missing, 31 partial, 759 supported |
| Threads and realtime | [threads-realtime.md](threads-realtime.md) | 185 functions: 4 missing, 27 n/a, 10 partial, 144 supported |
| Utilities | [utilities.md](utilities.md) | 155 utilities: 1 missing, 9 n/a, 9 partial, 136 supported |
| XSI and option groups | [xsi.md](xsi.md), [options.md](options.md) | 123 XSI functions: 102 supported, 21 partial; 36 XSI utilities: 32 supported, 4 partial |
| Shell | [shell.md](shell.md) | 211 cases: 193 match the expected output, 6 fail, 12 have no expected output (checked) |
| Environment | [environment.md](environment.md) | 80 variables: 27 missing, 9 n/a, 44 supported; other sections are listed by row |

## Gaps by area

### Shell

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | Pathname expansion returns paths that do not exist | H | S | a pattern such as `*/f` expands to `a1/f` even when `a1/f` does not exist, because the last literal component is not checked; scripts that test for a glob match are misled | [shell](shell.md) m8; userland/base/sh/glob.c `match_end` |
| Base | `trap` output inside a command substitution | M | S | `save=$(trap)` and `trap | cat` print nothing; the standard requires the parent's traps to be reported | [shell](shell.md) b27 |
| Base | `;&` in `case` | M | S | the fallthrough terminator is a syntax error (new in Issue 8) | [shell](shell.md) c12; userland/base/sh/parser.c |
| Base | Collating symbols and equivalence classes in patterns | L | M | `[[.a.]]` and `[[=a=]]` in shell patterns | [shell](shell.md) m9, m10 |
| Base | `trap -p` with conditions | L | S | `trap -p INT` fails with `Illegal option -p` (Issue 8) | [shell](shell.md) b28 |

### Headers and C library

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base, XSI | `printf` family: `%a`, `%L`, `%n`, `%n$`, `hh`/`h`, `%C`, `%S` | H | M | `src/libc/format.c` has no hexadecimal floating output, no `L` length (`%Lf` is printed as text and the argument is not consumed), no `%n`, no positional arguments, no truncation for `hh` and `h`, no `%C` and `%S`, no `'` flag; programs that print `long double` or use positional arguments get wrong output | [libc](libc.md) `printf` and the other 11 rows |
| Base | `<complex.h>` and the complex functions | M | L | the header and about 70 functions (`cabs`, `cexp`, `csqrt`, `CMPLX`, ... with the `f` and `l` forms) | [libc](libc.md), [headers](headers.md) |
| Base | `<wordexp.h>`: `wordexp`, `wordfree` | M | L | shell word expansion for programs; needs the shell's expansion as a library | [libc](libc.md) |
| XSI | System V IPC: `semop` semantics | M | L | the operations of one call are not atomic; `sem_op == 0` never waits; no `SEM_UNDO` (no `semadj` at exit); a removed set is not reported with `EIDRM` | [libc](libc.md) `semop`; needs a kernel facility for undo at exit |
| Base | `<tgmath.h>` | M | M | type-generic math macros; needs `<complex.h>` for the complex half | [headers](headers.md) |
| Base | Memory streams: `fmemopen`, `open_memstream`, `open_wmemstream` | M | M | stdio streams over memory buffers | [libc](libc.md) |
| Base | `sysconf`, `pathconf`, `fpathconf`, `confstr` and the `_SC_*`, `_PC_*`, `_CS_*` names | M | M | 35 of 130 `_SC_` names, 10 of 23 `_PC_` names, 17 of 39 `_CS_` names are defined and handled; `getconf` and configure scripts depend on them | [headers](headers.md), [libc](libc.md) |
| XSI | `strptime` conversions | M | M | `%s`, the `0` and `+` flags, field widths, a sign before `%C %y %Y %G %g`, `tm_isdst` from `%Z` | [libc](libc.md) `strptime` |
| XSI | `crypt` salt forms | M | M | only a `$6$` setting is accepted; the two-character salt that the standard describes fails with `EINVAL` | [libc](libc.md) `crypt` |
| XSI | `syslog` `%m` | M | S | the `%m` conversion (the text of `errno`) is not expanded | [libc](libc.md) `syslog` |
| XSI | System V IPC: `semctl` and the structures | M | S | `GETALL` and `SETALL` handle only the first semaphore; `GETNCNT`, `GETZCNT`, `GETPID` return 0; `IPC_SET` of the three families is ignored; `shm_nattch`, `shm_cpid`, `shm_lpid` are not filled | [libc](libc.md) `semctl`, `msgctl`, `shmctl`; src/libc/sysv-ipc.c |
| XSI | `_XOPEN_VERSION` is 700 | M | S | the standard requires `800` on an XSI system; `_POSIX2_VERSION` is `200809L` and the standard gives `202405L` | [xsi](xsi.md); include/libc/features.h |
| Base | `<monetary.h>`: `strfmon`, `strfmon_l` | L | M | monetary formatting with the locale's `LC_MONETARY` | [libc](libc.md) |
| XSI | System V IPC: message queue size | L | M | a queue holds 16 messages of up to 248 bytes (`EMSGSIZE` above); waits by polling every 10 ms; a removed queue is not reported with `EIDRM` | [libc](libc.md) `msgget`, `msgsnd`, `msgrcv` |
| Base | `<iso646.h>` | L | S | the alternative spellings of operators | [headers](headers.md) |
| Base | Feature macros of `<unistd.h>` | L | S | `_POSIX_ASYNCHRONOUS_IO` and `_POSIX_THREAD_SAFE_FUNCTIONS` are `-1`; `_POSIX_THREADS`, `_POSIX_TIMERS`, `_POSIX_MONOTONIC_CLOCK`, `_POSIX_SEMAPHORES`, `_POSIX_REALTIME_SIGNALS` are `200809L` where Issue 8 requires `202405L` | [headers](headers.md) |
| Base | `<limits.h>` fixed limits | L | S | 37 limits are not defined, among them `PIPE_BUF`, `IOV_MAX`, `NGROUPS_MAX`, `LINK_MAX`, `SYMLOOP_MAX`, `OPEN_MAX` | [headers](headers.md) |
| Base | Names missing from otherwise present headers | L | S | `O_EXEC`, `O_SEARCH`; `PTHREAD_MUTEX_DEFAULT`, `PTHREAD_NULL`; `SI_ASYNCIO`; `ucontext_t.uc_stack`; the `<sys/wait.h>` and `<fcntl.h>` names that `<stdlib.h>` must show | [headers](headers.md) |
| Base | `getlogin`, `getlogin_r` | L | S | return the constant `root` instead of the user of the controlling terminal | [libc](libc.md) |
| XSI | `a64l`, `l64a` width | L | S | 36 bits are converted; the standard uses 32 | [libc](libc.md) `a64l`, `l64a` |
| XSI | `nftw` `FTW_CHDIR`; `dbm_*`; `getdate`; `fmtmsg`; `getutxid`; `pututxline` | L | S | `FTW_CHDIR` is ignored; `dbm_open` ignores the mode and every store rewrites the file; `getdate_err` 3 and 8 never set; `fmtmsg` never returns `MM_NOTOK`; `getutxid` ignores `OLD_TIME` and `NEW_TIME` records; `pututxline` does not search backward | [libc](libc.md) |
| XSI | `%C`, `%S` in `scanf` | L | S | the conversions are not recognized | [xsi](xsi.md) |
| Options | Option macro values | L | S | `_POSIX_MESSAGE_PASSING`, `_POSIX_SHARED_MEMORY_OBJECTS`, `_POSIX_THREAD_ATTR_STACKSIZE`, `_POSIX_THREAD_PROCESS_SHARED` are `200809L` where the standard allows only `-1`, `0` or `202405L`; `_POSIX_MEMLOCK_RANGE` is `-1` although `mlock` and `munlock` work; `sysconf` does not report them | [options](options.md) |
| SHM, SIO | Names that `<sys/mman.h>` and `<stdlib.h>` must show | L | S | `O_RDONLY`, `O_RDWR`, `O_CREAT`, `O_EXCL`, `O_TRUNC` in `<sys/mman.h>`; `O_DSYNC`, `O_RSYNC`, `O_NOCTTY`, `O_RDWR` in `<stdlib.h>`; `SI_MESGQ` in `<signal.h>` | [headers](headers.md) |

### Threads and realtime

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | Robust mutexes | M | L | `PTHREAD_MUTEX_ROBUST` is rejected (`ENOTSUP`); `pthread_mutex_consistent` always fails | [threads and realtime](threads-realtime.md) |
| TSH, XSI | `pthread_*attr_getpshared` | M | S | `pthread_mutexattr_getpshared`, `pthread_condattr_getpshared`, `pthread_rwlockattr_getpshared`, `pthread_barrierattr_getpshared` are missing although the option is advertised and required by XSI | [threads and realtime](threads-realtime.md) |
| Base | Asynchronous I/O completion and notification | L | M | requests complete synchronously (allowed); `SIGEV_THREAD` notification is ignored for `aio_*` and `lio_listio` | [threads and realtime](threads-realtime.md) |
| MSG | Message queue limits and notification | L | M | a queue holds at most 16 messages of 256 bytes and a process 16 descriptors; `mq_notify` does not support `SIGEV_THREAD` | [threads and realtime](threads-realtime.md) `mq_open`, `mq_notify` |

### Utilities

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | `at`, `batch` | M | M | `-m`, `-q`, `-t` and `-l job_id` are not accepted | [utilities](utilities.md) |
| Base | `pax` options | M | M | `-H -L -X -b -c -d -i -k -l -n -o -t -u` are not in the option string | [utilities](utilities.md) |
| XSI | `c17` | M | M | no program; required by XSI conformance; a driver over the clang that the system carries | [xsi](xsi.md); [utilities](utilities.md) |
| CD, SD, FR, UU | `lex`, `yacc`, `strip`, `xgettext`, `asa`, `uucp`, `uustat`, `uux` | L | L | no program of these names in the base system | [utilities](utilities.md) |
| XSI | Message catalogs in utilities | L | L | only `gettext` uses `NLSPATH`; the other utilities print English text | [xsi](xsi.md) |
| Base | `ctags` | L | M | no program | [utilities](utilities.md) |
| UP | `crontab -e`, `ex` | L | M | `crontab` has no edit mode; `ex` is not installed as a command | [utilities](utilities.md) |
| XSI | `make` and `patch` with SCCS | L | M | no `s.makefile` default makefile, no SCCS suffix rules, no `get` for missing files | [xsi](xsi.md) |
| XSI | `nm`, `ps` options | L | S | `nm -e -f -x`; `ps -t -w` | [utilities](utilities.md) |
| XSI | `compress -d -g -m`, `ar -C -T` | L | S | the options new in Issue 8 are not parsed (`uncompress` exists) | [utilities](utilities.md) |

### Environment

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | `PATH_MAX` is 256 | M | L | the smallest value the standard permits; programs that assume 4096 break on deep paths | [environment](environment.md) |
| Base | Wide characters outside Latin-1; `uselocale` | M | L | `towlower`, `towupper`, `btowc` are limited to ASCII/Latin-1; `uselocale` with a thread locale fails without the thread library | [environment](environment.md) |
| Base | Terminal modes with no effect | L | M | `BRKINT`, `IGNBRK`, `IGNPAR`, `INPCK`, `PARMRK`, `IXANY`, `IXOFF`, the output delay and `OCRNL`-type modes, `CSIZE`, `CSTOPB`, `PARENB`, `PARODD`, `HUPCL` are accepted by `tcsetattr` but not acted on | [environment](environment.md) |
| Base | Environment variables with no reader | L | S | 27 of 80 variables have no reference in the tree, among them `EDITOR`, `VISUAL`, `OPTERR`, `NPROC`, `LINES`, `MAILCHECK`, `MAIL` | [environment](environment.md) |

## Option groups that zedBSD reports as unsupported

These are not gaps against POSIX conformance (the options are optional and the macro says `-1`), but each one is work if the option is wanted; they are also what the X/Open realtime groups need. The verdict on every group is in [options](options.md).

| Group | Code | What it needs | Impact | Effort |
| --- | --- | --- | --- | --- |
| Process scheduling | PS | seven `sched_*` functions, `SCHED_FIFO` and `SCHED_RR` in the scheduler; four `posix_spawnattr_*` scheduling functions | M | L |
| Thread execution scheduling | TPS | `pthread_*` policy, scope and inherit functions, real-time policies per thread (needs `PS`) | M | L |
| Process memory locking | ML | `mlockall`, `munlockall` (the range form is present) | L | M |
| CPU-time clocks | CPT, TCT | `clock_getcpuclockid`, `pthread_getcpuclockid`, the two clock ids | L | M |
| Mutex priority inheritance and protection, robust forms | MC1, TPI, TPP, RPI, RPP | priority inheritance in the kernel's futex layer, ceiling functions | L | XL |
| Prioritized I/O | PIO | priorities for asynchronous I/O requests | L | L |
| Typed memory | TYM | three functions and a kernel memory-pool model | L | XL |
| Sporadic servers | SS, TSP | a scheduler policy | L | XL |
| User portability utilities | UP | `ex` as a command, `crontab -e`; the rest is present; required by XSI | M | M |
| C-language development utilities | CD | `c17` (required by XSI), `lex`, `yacc`, `xgettext` | M | L |
| Software development utilities | SD | `strip` | L | M |
| FORTRAN runtime and UUCP utilities | FR, UU | `asa`; `uucp`, `uustat`, `uux` | L | XL |

## Known limits of this survey

- Most rows are depth `P` (the name is declared and defined); the behavior of a present function was read or run for some two hundred. `supported` therefore means present, not correct. The XSI functions were judged more deeply: 109 of 123 at depth `R` or `H`.
- The host tests ran the C library's source files compiled for the host, with the symbols renamed, against the host's own implementation; they show agreement with that implementation, not with the standard.
- The shell was observed in a host build, not in a guest; utilities other than the shell built-ins were not run.
- Other architectures were not examined; the C library symbols come from an x86_64 build with the host compiler.
- The item lists were extracted from the standard's HTML pages; a page whose layout the extractor does not handle can hide an item.

