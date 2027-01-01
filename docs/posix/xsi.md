POSIX.1-2024 XSI option
=======================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

What zedBSD lacks of the X/Open System Interfaces (XSI) option of POSIX.1-2024, judged at the tree commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). The XSI rows of the function and utility tables are judged in [libc](libc.md), [syscalls](syscalls.md) and [utilities](utilities.md); the XSI items of the headers are in [headers](headers.md). This document adds what no row carries: the conformance requirements of XSI as a whole, the XSI-marked passages inside functions that are Base, and the XSI items of utilities and of the environment.

## Conformance requirements (XBD 2.1.4)

An implementation that sets `_XOPEN_UNIX` to a value other than `-1` claims the XSI option. zedBSD defines `_XOPEN_UNIX` as `1`. The standard then requires the following.

| Requirement | Status | Depth | Evidence |
| --- | --- | --- | --- |
| `_XOPEN_VERSION` is `800` | partial | P | `include/libc/features.h` defines `700` (the value of Issue 7) |
| Every XSI function and header | supported | R | 123 functions: all supported, none missing (table below); 13 XSI headers, all present; all 185 XSI items in headers are present |
| `_POSIX_FSYNC` | supported | P | `202405L`; `fsync` is a kernel call; `aio_fsync` completes inside the call, which the standard allows ([threads and realtime](threads-realtime.md)) |
| `_POSIX_THREAD_ATTR_STACKADDR`, `_POSIX_THREAD_ATTR_STACKSIZE` | supported | P | `202405L` and `200809L`; the functions are present (the value `200809L` is not one the standard allows, see [options](options.md)) |
| `_POSIX_THREAD_PROCESS_SHARED` | supported | R | the four `pthread_*attr_setpshared` functions and the four `pthread_*attr_getpshared` functions exist and the synchronization objects honor the flag (the value `200809L` is not one the standard allows, see [options](options.md)) |
| User Portability Utilities option | missing | R | `_POSIX2_UPE` is `-1`; of the 11 UP utilities `ex` has no command (it is the line mode of `vi`) ([utilities](utilities.md)) |
| Terminal Characteristics option | supported | P | `_POSIX2_CHAR_TERM` is `1`; `stty`, `tabs`, `tput` are installed |
| Creation of locales | supported | P | `localedef` is installed |
| C-language development utility `c17` | supported | R | `c17` is installed (userland/base/cc, see [utilities](utilities.md)); the CD option as a whole is still reported unsupported (`_POSIX2_C_DEV` is `-1`) because `lex` and `yacc` have no program |
| XSI Development Utilities (optional) | partial | P | 13 of the 14 utilities (`admin cflow cxref delta get nm prs rmdel sact sccs unget val what`) are installed; `ctags` (a Base utility in this edition) is missing; `nm` lacks `-e -f -x` |
| Encryption option group (`_XOPEN_CRYPT`) | supported | R | `crypt` accepts a `$6$` setting (SHA-512) and the two-character salt of the traditional DES ([libc](libc.md)); `encrypt` and `setkey` were removed from the standard |
| Realtime, Advanced Realtime, Realtime Threads, Advanced Realtime Threads option groups | not claimed | P | `_XOPEN_REALTIME` and `_XOPEN_REALTIME_THREADS` are `-1`; consistent (see [options](options.md)) |
| `_XOPEN_ENH_I18N`, `_XOPEN_SHM` not `-1` | supported | P | both are `1` (the standard requires a value other than `-1` on an XSI system) |

Result: zedBSD defines `_XOPEN_UNIX` but does not meet the XSI requirements. It should not claim XSI conformance until `_XOPEN_VERSION` is `800` and the UP utilities option is met. `_POSIX2_C_DEV` stays `-1` because the CD option also covers `lex` and `yacc`, which the base system does not have. See the [gaps](gaps.md).

## XSI functions

The 123 functions whose synopsis carries the `XSI` margin code, by result:

| Result | Functions |
| --- | --- |
| supported, depth H (run in a host test against a reference or against expected values) | 46 |
| supported, depth R (source read against the reference page) | 63 |
| supported, depth P (declared and defined; wrappers of kernel calls) | 14 |
| partial | 0 |
| missing | none |

The System V IPC functions (`msgget` family, `semget` family, `shmget` family) are implemented in the kernel (`src/kern/ipc/sysv-msg.c`, `src/kern/ipc/sysv-ipc.c`, `src/kern/ipc/sysv-shm.c`), and the C library (`src/libc/sysv-ipc.c`) only reshapes the arguments. Their rows were read against the reference pages and have no gap left in the error cases, `IPC_SET`, `SEM_UNDO` or the counts of `IPC_STAT`; the limits are small fixed numbers (128 objects of each kind, 8192 bytes per message, 16384 bytes per queue, 256 semaphores per set, 1 GiB per segment) and are listed in [syscalls](syscalls.md). The survey read their source and did not run them. The host tests ran the C library's own source files compiled for the host, renamed, against the host's implementation: `drand48` and `random` families, `basename`, `dirname`, `tsearch`, `hsearch`, `lsearch`, `insque`, and the Bessel and `lgamma` functions (linked from the objects of `src/libc/math`). `strptime`, `getdate`, `fmtmsg`, `a64l`, `l64a`, `crypt`, the `dbm_*` functions, `nftw`, `getutxid`, `pututxline` and the other `utmpx` functions were run against expected values worked out from the standard, with a fake file system or database where they use one; none of these ran on a target machine.

## XSI passages inside other functions

Many functions that are Base carry a few XSI-marked sentences. They were collected from the reference pages and judged by reading the kernel and the C library. Grouped by subject:

| Subject (functions concerned) | Status | Depth | Evidence |
| --- | --- | --- | --- |
| `_XOPEN_SOURCE` 800 makes the XSI names visible | supported | P | the headers were preprocessed under `-D_XOPEN_SOURCE=800`; see [headers](headers.md) |
| `%C` and `%S` conversions of `printf` and `scanf` families | supported | H | `src/libc/format.c` and `src/libc/scan.c` handle both (and, in `scanf`, the `m` flag and `%n$`); run in host tests against expected values |
| Sticky directories: `unlink`, `unlinkat`, `rename`, `renameat`, `rmdir` fail with `EPERM` unless the caller owns the file or the directory; `S_ISVTX` in `chmod`, `mkdir`, `umask` | supported | R | `src/kern/proc/cred.c` (the removal check); `userland/base/chmod/mode.c` accepts `t` |
| `SIGXFSZ` when a write, `truncate`, `ftruncate`, `posix_fallocate` exceeds `RLIMIT_FSIZE`; `SIGXCPU` when `RLIMIT_CPU` is exceeded | supported | R | `src/kern/syscall.c` raises `SIGXFSZ`; `src/kern/proc/resource.c` raises `SIGXCPU` once per second |
| `NLSPATH` in `catopen` and the `gettext` family | supported | H | both read it through one expansion of the templates (`%N %L %l %t %c %%`, an empty template is `%N`) in `src/libc/locale.c`; the gettext family tries `NLSPATH` first, and the first valid catalog decides the lookup; `catopen` goes on to its default path when `NLSPATH` names no catalog; a process started with different real and effective IDs does not use `NLSPATH` (XBD 8.1); host test `tests/libc-gettext-host-test.sh`, its target program is not run yet |
| `NLSPATH` for the messages of every utility | partial | R | only the `gettext` command uses message catalogs; the other utilities print English messages. Translated catalogs for the utilities are not planned (`catopen`, `catgets` and `gencat` are present) |
| `exec`: alternate stack cleared, `ST_NOSUID` filesystems give no set-id privilege, mapped shared memory not inherited | supported | R | `src/kern/proc/signal.c` clears the alternate stack; `src/kern/exec/exec.c` honors `MNT_NOSUID` |
| `exec`: the nice value is kept | supported | P | the process record keeps `nice_value`; not run |
| `fork` and `_Exit`: `semadj` values cleared and applied | supported | R | `src/kern/ipc/sysv-ipc.c`: the undo records belong to the process that made them, so a forked child starts with none, and a process's records are applied when it ends (kept across `exec`) |
| `fork`: interval timers reset in the child | not examined | - | not read in this survey |
| `_Exit`: attached shared memory detached; `SA_NOCLDWAIT` honored for the parent | supported | R | the mappings die with the address space; `src/kern/proc/process.c` honors `SA_NOCLDWAIT` |
| `waitpid`, `wait`, `waitid`: `WCONTINUED`, `WIFCONTINUED` | supported | R | `src/kern/proc/process.c` handles `WCONTINUED` |
| `sigaction`: `SA_ONSTACK`, `SA_NOCLDWAIT`, `si_errno` | supported | R | `src/kern/proc/signal.c`, `src/kern/syscall.c` |
| `close` of the manager side of a pseudo-terminal sends `SIGHUP` to the controlling process | supported | R | `src/kern/tty/tty.c` sends `SIGHUP` to the process group; not run |
| `open`: `O_SYNC` on regular files even without the Synchronized I/O option | supported | R | `src/kern/vfs/file.c` |
| `mmap`: `MAP_FIXED` | supported | R | `src/kern/syscall.c` |
| `mq_open`, `sem_open`, `shm_open` names up to `_XOPEN_PATH_MAX` and `_XOPEN_NAME_MAX` | not examined | - | the limits are defined (1024 and 255); `shm_open` takes a slash and one part of at most `NAME_MAX` (255) bytes; `mq_open` (`ipc_logic_mq_name` in `src/kern/ipc/posix-mq-logic.c`) takes a slash and one part of 1 to 255 bytes (`ENAMETOOLONG` beyond, `EINVAL` for another shape), so both fit; the check of `sem_open` was not read |
| `rand`, `srand`: period of at least 2^32 | supported | R | `src/libc/strto.c`: 32-bit linear congruential state |
| `clock`: `CLOCKS_PER_SEC` is one million | supported | R | `include/libc/time.h` |
| `ilogb`, `ilogbf`, `ilogbl`: domain error for zero, NaN and infinity; `tan` range errors | supported | H | linked from the objects of `src/libc/math`: `EDOM` and `INT_MIN`/`INT_MAX` |
| `mbstowcs`: length when the destination is null | supported | P | declared and defined |
| `fcntl` and `lockf` locks interact as unspecified | n/a | - | unspecified by the standard |

## XSI items in utilities

The 36 utilities whose synopsis carries the `XSI` margin code: 32 supported, 4 partial (`ar`: `-C -T` missing; `compress`: `-d -g -m` missing; `nm`: `-e -f -x` missing; `ps`: `-t -w` missing). Details are in [utilities](utilities.md). XSI-marked passages of other utilities:

| Subject | Status | Depth | Evidence |
| --- | --- | --- | --- |
| `chmod` symbolic mode `t` (`S_ISVTX`) | supported | R | `userland/base/chmod/mode.c` |
| `dd` conversions `ascii`, `ebcdic`, `ibm` | supported | R | `userland/base/dd/main.c` |
| `echo` backslash sequences and `\c` | supported | H | run in the host build of the shell (`\t`, `\0101`, `\c`) |
| `stty` modes for output processing and delays (`ocrnl`, `onocr`, `onlret`, `ofill`, `ofdel`, `nl1`, `cr1`, `tab1`, `bs1`, `vt1`, `ff1`, `iexten`, `echoctl`, `echoke`, ...) | supported | R | `userland/base/stty/main.c` accepts the names; the line discipline does not read the output delay modes (see [environment](environment.md)) |
| `at`, `batch`, `crontab` allow and deny files | supported | R | `userland/base/at/main.c`, `userland/base/crontab/main.c` read `at.allow`, `at.deny`, `cron.allow`, `cron.deny` |
| `make`: `s.makefile` and `SCCS/s.makefile` as default makefiles, SCCS suffix rules | missing | R | `userland/base/make/` has no SCCS handling |
| `patch`: SCCS `get` of a missing file | missing | R | `userland/base/patch/` has no SCCS handling |
| `strip` of an archive | supported | R | `userland/base/strip/main.c` strips each object member of an archive (the debugging sections are removed; a relocatable object keeps its symbol table) and writes the symbol index again when the archive had one |
| `tr` character classes `[:class:]` | supported | R | `userland/base/tr/main.c` |
| `trap` accepts numeric signals 1, 2, 3, 6, 9, 14, 15 | supported | H | run in the host build of the shell |
| `getdate` template file `DATEMSK`, `fmtmsg` `MSGVERB` | supported | R | read by `getdate()` and `fmtmsg()` |

## XSI items of the environment

| Item | Status | Depth | Evidence |
| --- | --- | --- | --- |
| `<mb_cur_min>` is 1 on an XSI system | supported | P | the locales (C, UTF-8) give a minimum of 1 |
| Terminal output modes `ONLCR`, `OCRNL`, `ONOCR`, `ONLRET`, `OFILL`, delay modes, `IEXTEN` escapes | partial | R | accepted by `tcsetattr`; the line discipline acts on `OPOST`, `ONLCR` and `IEXTEN` but does not read `OCRNL`, `ONOCR`, `ONLRET`, `OFILL`, `OFDEL` or the delay masks (see [environment](environment.md)) |
