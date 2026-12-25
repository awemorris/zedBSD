POSIX.1-2024 conformance survey
===============================

Status: survey (a measured comparison, not a conformance claim)

This directory compares zedBSD with POSIX.1-2024 (IEEE Std 1003.1-2024,
The Open Group Base Specifications Issue 8) and records what zedBSD lacks.
It is a survey of the source tree. It does not certify anything, and a row
marked `supported` means only what [Status values](#status-values) says.
The declared selectors and the known restrictions of the C interfaces are in
[C interfaces and compatibility profile](../specs/c-compatibility-profile.md).

## Specification source

| Item | Value |
| --- | --- |
| Standard | POSIX.1-2024, IEEE Std 1003.1-2024, The Open Group Base Specifications Issue 8 |
| Online edition | <https://pubs.opengroup.org/onlinepubs/9799919799/> |
| Fetched | 2026-12-12 (the HTML pages of the headers, the functions and the utilities, and the chapters on conformance, definitions and the shell) |
| Volumes | XBD (headers, definitions, environment), XSH (system interfaces), XCU (shell and utilities) |
| Not used | XRAT (rationale); it is informative |

The item lists (every function, utility and header) come from the index
pages of that edition. The option or margin code of an item is read from the
synopsis of its reference page.

## Revisions after the survey

The survey was made at commit `a8a987eb1a`. The interfaces that the tree gained or changed afterwards were read again at commit `99462ad4d5`, and the source references (`file:line`) of every row that has one were looked up again in that tree. A row that was revised says so by its Evidence, which now names the check that was run. The other rows are as of the survey commit; the environment variables, the shell, the utilities and the kernel system calls were not read again.

| Area | Rows revised |
| --- | --- |
| Formatted input and output | the `printf` family (`%a`, the `L` length for the 64-bit and 113-bit forms of `long double`, `hh`, `h`, `%n`, `%n$`, `*m$`, the `'` flag, `%C`, `%S`), the `scanf` conversions `%C`, `%S`, `m` and `%n$`, `fmemopen`, `open_memstream`, `open_wmemstream` |
| Numbers and text | `a64l`, `l64a`, `strfmon`, `strfmon_l`, `wordexp`, `wordfree`, the complex functions that the tree defines (`creal`, `cimag`, `conj`, `cproj`, `cabs`, `carg`, `cexp`, `clog`, `cpow`, `csqrt` and their `f` and `l` forms), `strtod`, `strtold`, `wcstof`, `wcstold`, the `long double` functions of `<math.h>` whose results C17 fixes (`fabsl`, `copysignl`, `modfl`, `nanl`, `nextafterl`, `nexttowardl`, `fminl`, `fmaxl`, `fdiml`, `ilogbl`, `logbl`, `frexpl`, `scalbnl`, `ldexpl`, `scalblnl`, `ceill`, `floorl`, `truncl`, `roundl`, `rintl`, `nearbyintl`, `lrintl`, `llrintl`, `lroundl`, `llroundl`, `fmodl`, `remainderl`, `remquol`, `fmal`, `sqrtl`) |
| Time and accounting | `strptime`, `getdate`, `getdate_err`, `fmtmsg`, `getutxid`, `pututxline`, `getlogin`, `getlogin_r`, `nftw`, `syslog` |
| Storage and security | `crypt`, `dbm_open`, `dbm_store`, `shm_open`, `shm_unlink` |
| Limits and environment | `sysconf`, `pathconf`, `fpathconf`, `confstr`, `<limits.h>`, `getenv`, `setenv`, `unsetenv`, `putenv`, `uselocale`, the POSIX locale (`mbrtowc`, `wcrtomb`, `btowc`, `wctob`, `isw*`, `tow*`, `wcwidth`) |
| Threads | `pthread_mutexattr_getpshared`, `pthread_condattr_getpshared`, `pthread_rwlockattr_getpshared`, `pthread_barrierattr_getpshared` |
| Headers | the names of `<pthread.h>`, `<signal.h>`, `<stdlib.h>`, `<sys/mman.h>` and `<unistd.h>`, `<stdio.h>`, `<wchar.h>`, `<monetary.h>`, `<wordexp.h>`, `<complex.h>`, `<iso646.h>`, `<tgmath.h>` |
| Utilities | `c17` (read again at commit `1a34d723d1`: the program is installed by `userland/base/cc`; the CD option as a whole is still reported unsupported), `strip` (the program is installed by `userland/base/strip`; the SD option as a whole is still reported unsupported) |

The revised rows were run in host tests (depth `H`): the source files of the C library compiled for the host, renamed, and driven with expected values worked out from the standard (an exact rational computation for the floating-point output). A fake file system or database stands in where a function opens files. **None of these rows was run on a target machine**; where a row says "not run on a target" the gap is that, not a failure. The 113-bit `long double` of arm64 and riscv64 was run on the host only, because the machines at hand are x86_64.

Later changes of the tree were read in again from the source, without a new host run of this survey: the asynchronous I/O functions (now in `src/libc/aio.c`), the message queues (now in the kernel), `PATH_MAX`, `ARG_MAX` and `pathconf`, the wide-character `scanf` functions, and the terminal flags of the console's serial line. Their rows say what was read. The collating parts were read again as well: the bracket expressions of `regcomp`, `fnmatch` and the shell's patterns, the order of the shell's pathname expansion, and the utilities that compare text with `strcoll` (rows of `regcomp`, `fnmatch`, [the shell](shell.md#pattern-matching-and-collation), [the utilities](utilities.md#collating-sequence)); the code behind them has host tests of its own, and none of it was run on a target machine. The rows of the regular expressions were revised again after the matcher was replaced by zedBSD's own ([its design](../architecture/libc-regex.md)); they were not run on a target machine either.

## Scope

The whole standard: the Base requirements, the X/Open System Interfaces
(XSI) option and every other option group. The work was staged (see
[Staging](#staging)); all three stages are done. `not reviewed` stays defined
for rows of a stage that a later edit of the standard or the tree adds.

Out of scope: performance, binary compatibility with any other system, and
the contents of ported third-party packages (only the interfaces the base
system provides are compared).

## Documents

| Document | Contents |
| --- | --- |
| [headers.md](headers.md) | Every header of XBD chapter 13: whether it exists, and which of its types, constants, macros and declarations are missing |
| [syscalls.md](syscalls.md) | System interfaces that the kernel provides |
| [libc.md](libc.md) | System interfaces implemented in the C library without a dedicated system call |
| [zone-data.md](zone-data.md) | The text the time zone table of the C library is generated from |
| [threads-realtime.md](threads-realtime.md) | Threads, synchronization objects, timers, message queues, semaphores and the realtime option groups |
| [shell.md](shell.md) | The shell command language (XCU chapter 2) and the special built-in utilities |
| [utilities.md](utilities.md) | The utilities of XCU, including `at`, `batch` and `crontab` |
| [environment.md](environment.md) | Environment variables, directory structure and `/dev` files, locale, regular expressions, the terminal interface, file name and path rules, default signal actions |
| [xsi.md](xsi.md) | The XSI option as a whole: conformance requirements, XSI-marked passages inside other interfaces, XSI utilities and environment items |
| [options.md](options.md) | The option groups: what `<unistd.h>` advertises for each, what the tree provides, and which groups zedBSD should not claim |
| [gaps.md](gaps.md) | Everything that is `missing` or `partial`, sorted by area, option class, impact and effort |


## Table format

Every item has one row. The columns are:

| Column | Meaning |
| --- | --- |
| Item | The header, function, system call, utility, shell feature or rule |
| Hdr | The header that POSIX names for it (functions and macros) |
| Code | `Base` for an item with no margin code or with `CX`, `OB` or `OH`; otherwise the option or margin code (see [Codes](#codes)) |
| Status | One of the [status values](#status-values) |
| Depth | How far the row was checked (see [Depth](#depth)) |
| Evidence | The source path, the check that was run, or the gap |

The header table of `headers.md` has one row per header rather than per item, with the columns described there. A row that is `partial` always states in Evidence what is missing, so that
`gaps.md` can be built from the tables.

## Status values

| Status | Meaning |
| --- | --- |
| `supported` | The item is provided as POSIX names it (declared in the header POSIX names, defined and linked or provided by the kernel, installed for a utility), and the check at the recorded depth found no gap against the normative text |
| `partial` | The item exists but a recorded gap remains: a missing flag, option, operand, mode, error case or behavior; a declaration without a definition; a definition without a declaration; a stub that fails with `ENOSYS`; or only a subset of an option group |
| `missing` | The item does not exist: no header, no declaration and no definition, or no utility |
| `n/a` | Not applicable, with a stated reason: removed from POSIX.1-2024, or an option that zedBSD does not provide and reports as unsupported through the `_POSIX_*` macro or `sysconf()` |
| `not reviewed` | Belongs to a stage that has not been reviewed; Evidence may carry the result of the mechanical presence check, which is not a judgement |

`supported` is not a certification. A function that is `supported` at depth
`P` is present and nothing more.

## Depth

| Depth | Meaning |
| --- | --- |
| `P` | Presence only: the declaration was found by preprocessing the header, and the symbol was found in the C library built from the tree or in the kernel's system call table |
| `R` | The source of the implementation was read against the reference page: the arguments, the flags, the error cases and the main behavior |
| `H` | The behavior was observed by running the program built for the host (the shell and the utilities) |
| `O` | The option letters of the synopsis were compared with the `getopt` string of the program; operands and behavior were not examined |
| `G` | `R`, and a short check was run in a guest |

For the shell and utilities, `P` means the program is installed and a short
look at its options was made; `R` means its source was read against the
options and operands of the reference page.

## Codes

The code of an item is the margin code of its synopsis in the standard.

| Class | Codes |
| --- | --- |
| Base | none, `CX` (extension to ISO C, mandatory), `OB` (obsolescent, still required), `OH` (optional header) |
| XSI | `XSI` (the X/Open System Interfaces option) |
| Floating point | `MX`, `MXX`, `MXC` (IEC 60559 floating point, extension, complex) |
| Option groups of functions | `ADV` advisory information, `CPT` process CPU-time clocks, `DC` device control, `FSC` file synchronization, `IP6` IPv6, `ML` process memory locking, `MLR` range memory locking, `MSG` message passing, `PIO` prioritized I/O, `PS` process scheduling, `SHM` shared memory objects, `SIO` synchronized I/O, `SPN` spawn, `SS` process sporadic server, `TYM` typed memory objects |
| Thread option groups | `TCT` thread CPU-time clocks, `TPI`, `TPP`, `RPI`, `RPP` (mutex priority inheritance and protection, robust or not; `MC1` is their union), `TPS` thread execution scheduling, `TSA` thread stack address, `TSH` thread process-shared synchronization, `TSP` thread sporadic server, `TSS` thread stack size |
| Utility option groups | `CD` C-language development, `FR` FORTRAN runtime, `SD` software development, `UP` user portability, `UU` UUCP |

POSIX.1-2024 made several historical options mandatory. The following are
part of Base and are checked in the first stage: asynchronous I/O, barriers,
clock selection, mapped files, memory protection, the monotonic clock,
reader-writer locks, realtime signals, semaphores, spin locks, thread-safe
functions, threads, timeouts and timers.

## Staging

| Stage | Covers | Result |
| --- | --- | --- |
| 1 | Base | [headers](headers.md), [syscalls](syscalls.md), [libc](libc.md), [threads and realtime](threads-realtime.md), [shell](shell.md), [utilities](utilities.md), [environment](environment.md) |
| 2 | `XSI` | [xsi](xsi.md), and the `XSI` rows of the tables above |
| 3 | The option groups, one group at a time | [options](options.md), and the option rows of the tables above |

Each stage runs over every area of the table (headers, system calls, C
library, threads and realtime, shell, utilities, environment). A document
therefore lists the items of all stages.

## Evidence methods

- Header declarations: the header is preprocessed against the headers of the
  tree (`include/libc` and `include/uapi`) and the name is looked up in the
  result, so that macros, enumerators, typedefs and prototypes are all found.
- C library symbols: the exported and defined symbols of the C library built
  from the tree for x86_64.
- System calls: the system call numbers of [syscall.h](../../include/uapi/syscall.h)
  and the handlers in [syscall.c](../../src/kern/syscall.c).
- Utilities: the programs of [userland/base](../../userland/base) and the
  utilities the images install.
- The shell was built from `userland/base/sh` with the host compiler and run
  on short scripts; the option letters of utilities were compared with their
  `getopt` strings where they have one.
- Host tests (depth `H`): source files of the C library were compiled for the
  host with their symbols renamed and run against the host's own
  implementation on short inputs (`drand48`, `random`, `strptime`, the
  `<search.h>` functions, `basename`, the formatter behind `printf`, and
  others); the Bessel and `lgamma` functions and the `ilogb` error cases were
  run from the compiled objects of `src/libc/math`.
- Host tests of the revised rows: see [Revisions after the survey](#revisions-after-the-survey).
- Guest checks are short and run in QEMU only; they are used where reading
  the source cannot decide. This survey made none.

## Gap list

gaps.md uses these classes.

| Field | Values |
| --- | --- |
| Area | headers, system calls, C library, threads and realtime, shell, utilities, environment |
| Option class | Base, XSI, or the code of the option group |
| Impact | `H`: widely used or required for portability of ordinary programs; `M`: used by some programs; `L`: rarely used or obsolescent |
| Effort | `S`: a few lines or one function in an existing file; `M`: a new function family or utility in one file; `L`: several files or a subsystem change; `XL`: a new kernel subsystem |
