POSIX.1-2024 gaps
=================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

What zedBSD lacks compared with POSIX.1-2024, at commit `%s`. It lists every Base gap found in [headers](headers.md), [libc](libc.md), [syscalls](syscalls.md), [threads and realtime](threads-realtime.md), [shell](shell.md), [utilities](utilities.md) and [environment](environment.md), grouped so that one entry is one piece of work. XSI and the option groups have not been judged (see [the overview](README.md#staging)); the last section gives their mechanical presence results.

Impact and effort are the scales of the overview: impact `H` widely used, `M` used by some programs, `L` rarely used; effort `S` a few lines, `M` one function family or utility, `L` several files, `XL` a new kernel subsystem. Both are estimates from reading the source, not measurements.

## Summary

| Area | Document | Result |
| --- | --- | --- |
| Headers | [headers.md](headers.md) | 86 headers: 5 missing, 16 not reviewed, 8 partial, 57 supported |
| System interfaces: kernel | [syscalls.md](syscalls.md) | 192 functions: 57 not reviewed, 135 supported |
| System interfaces: C library | [libc.md](libc.md) | 866 functions: 76 missing, 98 not reviewed, 6 partial, 686 supported |
| Threads and realtime | [threads-realtime.md](threads-realtime.md) | 185 functions: 54 not reviewed, 6 partial, 125 supported |
| Utilities | [utilities.md](utilities.md) | 155 utilities: 1 missing, 57 not reviewed, 3 partial, 94 supported |
| Shell | [shell.md](shell.md) | 211 cases: 193 match the expected output, 6 fail, 12 have no expected output (checked) |
| Environment | [environment.md](environment.md) | 80 variables: 27 missing, 9 n/a, 44 supported; other sections are listed by row |

## Base gaps by area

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
| Base | `<complex.h>` and the complex functions | M | L | the header and about 70 functions (`cabs`, `cexp`, `csqrt`, `CMPLX`, ... with the `f` and `l` forms) | [libc](libc.md), [headers](headers.md) |
| Base | `<wordexp.h>`: `wordexp`, `wordfree` | M | L | shell word expansion for programs; needs the shell's expansion as a library | [libc](libc.md) |
| Base | `<tgmath.h>` | M | M | type-generic math macros; needs `<complex.h>` for the complex half | [headers](headers.md) |
| Base | Memory streams: `fmemopen`, `open_memstream`, `open_wmemstream` | M | M | stdio streams over memory buffers | [libc](libc.md) |
| Base | `sysconf`, `pathconf`, `fpathconf`, `confstr` and the `_SC_*`, `_PC_*`, `_CS_*` names | M | M | 35 of 130 `_SC_` names, 10 of 23 `_PC_` names, 17 of 39 `_CS_` names are defined and handled; `getconf` and configure scripts depend on them | [headers](headers.md), [libc](libc.md) |
| Base | `<monetary.h>`: `strfmon`, `strfmon_l` | L | M | monetary formatting with the locale's `LC_MONETARY` | [libc](libc.md) |
| Base | `<iso646.h>` | L | S | the alternative spellings of operators | [headers](headers.md) |
| Base | Feature macros of `<unistd.h>` | L | S | `_POSIX_ASYNCHRONOUS_IO` and `_POSIX_THREAD_SAFE_FUNCTIONS` are `-1`; `_POSIX_THREADS`, `_POSIX_TIMERS`, `_POSIX_MONOTONIC_CLOCK`, `_POSIX_SEMAPHORES`, `_POSIX_REALTIME_SIGNALS` are `200809L` where Issue 8 requires `202405L` | [headers](headers.md) |
| Base | `<limits.h>` fixed limits | L | S | 37 limits are not defined, among them `PIPE_BUF`, `IOV_MAX`, `NGROUPS_MAX`, `LINK_MAX`, `SYMLOOP_MAX`, `OPEN_MAX` | [headers](headers.md) |
| Base | Names missing from otherwise present headers | L | S | `O_EXEC`, `O_SEARCH`; `PTHREAD_MUTEX_DEFAULT`, `PTHREAD_NULL`; `SI_ASYNCIO`; `ucontext_t.uc_stack`; the `<sys/wait.h>` and `<fcntl.h>` names that `<stdlib.h>` must show | [headers](headers.md) |
| Base | `getlogin`, `getlogin_r` | L | S | return the constant `root` instead of the user of the controlling terminal | [libc](libc.md) |

### Threads and realtime

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | Robust mutexes | M | L | `PTHREAD_MUTEX_ROBUST` is rejected (`ENOTSUP`); `pthread_mutex_consistent` always fails | [threads and realtime](threads-realtime.md) |
| Base | Asynchronous I/O completion and notification | L | M | requests complete synchronously (allowed); `SIGEV_THREAD` notification is ignored for `aio_*` and `lio_listio` | [threads and realtime](threads-realtime.md) |

### Utilities

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | `at`, `batch` | M | M | `-m`, `-q`, `-t` and `-l job_id` are not accepted | [utilities](utilities.md) |
| Base | `pax` options | M | M | `-H -L -X -b -c -d -i -k -l -n -o -t -u` are not in the option string | [utilities](utilities.md) |
| CD, SD, FR, UU | `c17`, `lex`, `yacc`, `strip`, `xgettext`, `asa`, `uucp`, `uustat`, `uux` | L | L | no program of these names in the base system | [utilities](utilities.md) |
| Base | `ctags` | L | M | no program | [utilities](utilities.md) |
| UP | `crontab -e`, `ex` | L | M | `crontab` has no edit mode; `ex` is not installed as a command | [utilities](utilities.md) |
| XSI | `nm`, `ps` options | L | S | `nm -e -f -x`; `ps -t -w` | [utilities](utilities.md) |

### Environment

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | `PATH_MAX` is 256 | M | L | the smallest value the standard permits; programs that assume 4096 break on deep paths | [environment](environment.md) |
| Base | Wide characters outside Latin-1; `uselocale` | M | L | `towlower`, `towupper`, `btowc` are limited to ASCII/Latin-1; `uselocale` with a thread locale fails without the thread library | [environment](environment.md) |
| Base | Terminal modes with no effect | L | M | `BRKINT`, `IGNBRK`, `IGNPAR`, `INPCK`, `PARMRK`, `IXANY`, `IXOFF`, the output delay and `OCRNL`-type modes, `CSIZE`, `CSTOPB`, `PARENB`, `PARODD`, `HUPCL` are accepted by `tcsetattr` but not acted on | [environment](environment.md) |
| Base | Environment variables with no reader | L | S | 27 of 80 variables have no reference in the tree, among them `EDITOR`, `VISUAL`, `OPTERR`, `NPROC`, `LINES`, `MAILCHECK`, `MAIL` | [environment](environment.md) |

## Not yet reviewed: XSI and option groups

The standard's option groups and the XSI option are the later stages of the survey. The table counts the functions of each class and how many of them are declared and defined in the C library; it is a presence check only (depth `P`) and does not say whether zedBSD means to provide the option.

| Class | Functions | Declared and defined | Missing | Missing functions |
| --- | --- | --- | --- | --- |
| XSI | 123 | 123 | 0 | - |
| SPN | 23 | 19 | 4 | `posix_spawnattr_getschedparam`, `posix_spawnattr_getschedpolicy`, `posix_spawnattr_setschedparam`, `posix_spawnattr_setschedpolicy` |
| MSG | 10 | 10 | 0 | - |
| TPS | 9 | 2 | 7 | `pthread_attr_getinheritsched`, `pthread_attr_getschedpolicy`, `pthread_attr_getscope`, `pthread_attr_setinheritsched`, `pthread_attr_setschedpolicy`, `pthread_attr_setscope`, `pthread_setschedprio` |
| TSH | 8 | 4 | 4 | `pthread_barrierattr_getpshared`, `pthread_condattr_getpshared`, `pthread_mutexattr_getpshared`, `pthread_rwlockattr_getpshared` |
| PS | 7 | 0 | 7 | `sched_get_priority_max`, `sched_get_priority_min`, `sched_getparam`, `sched_getscheduler`, `sched_rr_get_interval`, `sched_setparam`, `sched_setscheduler` |
| ADV | 4 | 4 | 0 | - |
| RPP | 4 | 0 | 4 | `pthread_mutex_getprioceiling`, `pthread_mutex_setprioceiling`, `pthread_mutexattr_getprioceiling`, `pthread_mutexattr_setprioceiling` |
| TYM | 3 | 0 | 3 | `posix_mem_offset`, `posix_typed_mem_get_info`, `posix_typed_mem_open` |
| FSC | 2 | 2 | 0 | - |
| IP6 | 2 | 2 | 0 | - |
| MC1 | 2 | 0 | 2 | `pthread_mutexattr_getprotocol`, `pthread_mutexattr_setprotocol` |
| ML | 2 | 0 | 2 | `mlockall`, `munlockall` |
| MLR | 2 | 2 | 0 | - |
| SHM | 2 | 2 | 0 | - |
| TSS | 2 | 2 | 0 | - |
| CPT | 1 | 0 | 1 | `clock_getcpuclockid` |
| DC | 1 | 1 | 0 | - |
| SIO | 1 | 1 | 0 | - |
| TCT | 1 | 0 | 1 | `pthread_getcpuclockid` |

`<unistd.h>` reports several option groups as not supported (`-1`): process scheduling, memory locking (`_POSIX_MEMLOCK`, `_POSIX_MEMLOCK_RANGE`), typed memory, the sporadic server, the CPU-time clocks, thread priority inheritance and protection, raw sockets and prioritized I/O. The functions that are absent (`sched_setscheduler` and the other `sched_*` calls, `mlockall`, `posix_typed_mem_open`, `clock_getcpuclockid` and the like) are consistent with that. Two cases are not: `mlock` and `munlock` are present although `_POSIX_MEMLOCK_RANGE` is `-1`, and the asynchronous I/O functions are present although `_POSIX_ASYNCHRONOUS_IO` is `-1`.

## Known limits of this survey

- Most rows are depth `P` (the name is declared and defined); the behavior of a present function was read for only a few dozen. `supported` therefore means present, not correct.
- The shell was observed in a host build, not in a guest; utilities other than the shell built-ins were not run.
- Other architectures were not examined; the C library symbols come from an x86_64 build with the host compiler.
- The item lists were extracted from the standard's HTML pages; a page whose layout the extractor does not handle can hide an item.

