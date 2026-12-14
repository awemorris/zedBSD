POSIX.1-2024 gaps
=================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

What zedBSD lacks compared with POSIX.1-2024, at commit `a8a987eb1a`, with the rows revised at commit `99462ad4d5` (see [Revisions after the survey](README.md#revisions-after-the-survey)). It lists every Base and XSI gap found in [headers](headers.md), [libc](libc.md), [syscalls](syscalls.md), [threads and realtime](threads-realtime.md), [shell](shell.md), [utilities](utilities.md) and [environment](environment.md), grouped so that one entry is one piece of work. The XSI-wide requirements are in [xsi](xsi.md). The option groups are judged in [options](options.md), which also names the groups that zedBSD should not claim.

Impact and effort are the scales of the overview: impact `H` widely used, `M` used by some programs, `L` rarely used; effort `S` a few lines, `M` one function family or utility, `L` several files, `XL` a new kernel subsystem. Both are estimates from reading the source, not measurements.

## Summary

| Area | Document | Result |
| --- | --- | --- |
| Headers | [headers.md](headers.md) | 86 headers: 4 partial, 82 supported |
| System interfaces: kernel | [syscalls.md](syscalls.md) | 192 functions: 4 n/a, 8 partial, 180 supported |
| System interfaces: C library | [libc.md](libc.md) | 866 functions: 0 missing, 54 partial, 812 supported |
| Threads and realtime | [threads-realtime.md](threads-realtime.md) | 185 functions: 27 n/a, 8 partial, 150 supported |
| Utilities | [utilities.md](utilities.md) | 155 utilities: 1 missing, 9 n/a, 9 partial, 136 supported |
| XSI and option groups | [xsi.md](xsi.md), [options.md](options.md) | 123 XSI functions: 115 supported, 8 partial; 36 XSI utilities: 32 supported, 4 partial |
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
| Base, XSI | `printf` family: radix character, rounding direction, wide forms | M | S | the decimal point is always `.` whatever `LC_NUMERIC` says (the `'` flag does use its grouping); the rounding direction of `fesetround` is not read (the result is rounded to nearest, ties to even); the stream forms of the wide-character printf (`fwprintf`, `vfwprintf`, `wprintf`, `vwprintf`) return a byte count, not a count of wide characters | `src/libc/format.c`, `src/libc/wide-extra.c`; [libc](libc.md) `printf` and the other 11 rows |
| Base | Wide `scanf`: the `%[` set | L | M | `%[` and `%l[` of `wscanf`, `fwscanf`, `swscanf` and the `v` forms match a set of bytes, so a multibyte character written in the set is compared byte by byte (in the POSIX locale every character is one byte, so only a UTF-8 locale is affected) | [libc](libc.md) `vfwscanf`, `vswscanf`; `src/libc/scan.c` |
| Base | `<complex.h>`: the trigonometric and inverse functions | L | M | `cacos`, `casin`, `catan`, `ccos`, `csin`, `ctan` and the `h` forms, each with the `f` and `l` forms (36 functions) are declared but not defined, so a program that calls one fails to link; the type-generic macros of `<tgmath.h>` that reach them fail the same way. The six `l` forms that exist (`cabsl`, `cargl`, `cexpl`, `clogl`, `cpowl`, `csqrtl`) have the precision and range of `double` | [libc](libc.md), [headers](headers.md) |
| XSI | System V IPC: `semop` semantics | M | L | the operations of one call are not atomic; `sem_op == 0` never waits; no `SEM_UNDO` (no `semadj` at exit); a removed set is not reported with `EIDRM` | [libc](libc.md) `semop`; needs a kernel facility for undo at exit |
| XSI | System V IPC: `semctl` and the structures | M | S | `GETALL` and `SETALL` handle only the first semaphore; `GETNCNT`, `GETZCNT`, `GETPID` return 0; `IPC_SET` of the three families is ignored; `shm_nattch`, `shm_cpid`, `shm_lpid` are not filled | [libc](libc.md) `semctl`, `msgctl`, `shmctl`; src/libc/sysv-ipc.c |
| XSI | `_XOPEN_VERSION` is 700 | M | S | the standard requires `800` on an XSI system; `_POSIX2_VERSION` is `200809L` and the standard gives `202405L` | [xsi](xsi.md); include/libc/features.h |
| XSI | System V IPC: message queue size | L | M | a queue holds 16 messages of up to 248 bytes (`EMSGSIZE` above); waits by polling every 10 ms; a removed queue is not reported with `EIDRM` | [libc](libc.md) `msgget`, `msgsnd`, `msgrcv` |
| Base | Feature macros of `<unistd.h>` | L | S | `_POSIX_THREAD_SAFE_FUNCTIONS` is `-1`; `_POSIX_THREADS`, `_POSIX_TIMERS`, `_POSIX_MONOTONIC_CLOCK`, `_POSIX_SEMAPHORES`, `_POSIX_REALTIME_SIGNALS` are `200809L` where Issue 8 requires `202405L` | [headers](headers.md) |
| Base | Names missing from otherwise present headers | L | S | `O_EXEC`, `O_SEARCH`; `ucontext_t.uc_stack` | [headers](headers.md) |
| Options | Option macro values | L | S | `_POSIX_MESSAGE_PASSING`, `_POSIX_SHARED_MEMORY_OBJECTS`, `_POSIX_THREAD_ATTR_STACKSIZE`, `_POSIX_THREAD_PROCESS_SHARED` are `200809L` where the standard allows only `-1`, `0` or `202405L`; `_POSIX_MEMLOCK_RANGE` is `-1` although `mlock` and `munlock` work; `sysconf` does not report them | [options](options.md) |

### Threads and realtime

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | Robust mutexes | M | L | `PTHREAD_MUTEX_ROBUST` is rejected (`ENOTSUP`); `pthread_mutex_consistent` always fails | [threads and realtime](threads-realtime.md) |
| Base | Asynchronous I/O execution | L | M | every request completes inside the call that submits it (allowed), so the call returns after the transfer, `aio_cancel` always reports `AIO_ALLDONE` and `aio_suspend` returns at once for a submitted request; `aio_reqprio` other than 0 fails with `EINVAL`; a `SIGEV_THREAD` notification is lost when its thread cannot be created | [threads and realtime](threads-realtime.md) |
| MSG | Message queue limits | L | M | a queue holds at most 1024 messages of 65536 bytes with at most 4 MiB in all, 256 queues exist at once and together reserve at most 16 MiB; more fails with `ENOSPC` | [threads and realtime](threads-realtime.md) `mq_open` |

### Utilities

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | `at`, `batch` | M | M | `-m`, `-q`, `-t` and `-l job_id` are not accepted | [utilities](utilities.md) |
| Base | `pax` options | M | M | `-H -L -X -b -c -d -i -k -l -n -o -t -u` are not in the option string | [utilities](utilities.md) |
| XSI | `c17` | M | M | no program; required by XSI conformance; a driver over the clang that the system carries | [xsi](xsi.md); [utilities](utilities.md) |
| CD, SD, FR, UU | `lex`, `yacc`, `strip`, `xgettext`, `asa`, `uucp`, `uustat`, `uux` | L | L | no program of these names in the base system | [utilities](utilities.md) |
| XSI | Message catalogs in utilities | L | L | only `gettext` uses `NLSPATH`; the other utilities print English text, which is what the POSIX locale requires. Translated catalogs for the utilities are not planned | [xsi](xsi.md) |
| Base | `ctags` | L | M | no program | [utilities](utilities.md) |
| UP | `crontab -e`, `ex` | L | M | `crontab` has no edit mode; `ex` is not installed as a command | [utilities](utilities.md) |
| XSI | `make` and `patch` with SCCS | L | M | no `s.makefile` default makefile, no SCCS suffix rules, no `get` for missing files | [xsi](xsi.md) |
| XSI | `nm`, `ps` options | L | S | `nm -e -f -x`; `ps -t -w` | [utilities](utilities.md) |
| XSI | `compress -d -g -m`, `ar -C -T` | L | S | the options new in Issue 8 are not parsed (`uncompress` exists) | [utilities](utilities.md) |

### Environment

| Class | Gap | Impact | Effort | What is missing | Where |
| --- | --- | --- | --- | --- | --- |
| Base | Short paths in some places | L | M | `PATH_MAX` is 4096, but the FAT and overlay file systems take 256 bytes (`pathconf(_PC_PATH_MAX)` says so), and the path of a `posix_spawn` file action, a mount point, the mount and file-usage lists, the write-back records and a shared library of the run-time linker are held in 256 bytes; `nftw` keeps one directory open per level, so a tree deeper than the open descriptors allow is reported as unreadable below that depth | [environment](environment.md), [libc](libc.md) `pathconf`, `nftw` |
| Base | Wide characters outside Latin-1; the `_l` forms | M | L | `towlower` and `towupper` are limited to ASCII and Latin-1 in a UTF-8 locale; the `_l` forms of the character and string functions (`btowc_l`, `wctob_l`, `mbrlen_l`, `strtold_l`, ...) ignore their `locale` argument | [environment](environment.md) |
| Base | Terminal modes with no effect | L | M | `IXANY` is accepted by `tcsetattr` but not acted on; `CLOCAL` is kept but no carrier is watched; the character size, stop bits, parity, speed and `HUPCL` act only on the console's serial line (not on a console with no UART or on a pseudo terminal), the speed of VisionFive 2 cannot be changed, and a speed is taken only when input and output are equal and at least 9600 | [environment](environment.md) |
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

