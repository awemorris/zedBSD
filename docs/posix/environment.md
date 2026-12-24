POSIX.1-2024 environment and rules
==================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source tree compared: the zedBSD tree at commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). Spec: XBD chapters 7 (locale), 8 (environment variables), 9 (regular expressions), 10 (directory structure and files), 11 (general terminal interface), 3 and 4 (file names and path resolution) and XSH 2.4.3 (default signal actions).

Depth is `P` for the environment variables (a string search of the source), and `R` for the other sections (the named source was read). Nothing in this document was run in a guest.

## Environment variables (XBD chapter 8)

A variable is `supported` when its name appears as a string in `src/libc`, the shell or a program of `userland/base`; this shows only that something reads or sets it, not that every behavior of the reference page holds. A variable that no program of the tree reads is `missing` unless the utility that uses it is not provided (`n/a`).

| Variable | Status | Depth | Evidence |
| --- | --- | --- | --- |
| `ARFLAGS` | missing | P | no reference in the tree |
| `CC` | missing | P | no reference in the tree |
| `CDPATH` | supported | P | referenced in sh |
| `CFLAGS` | missing | P | no reference in the tree |
| `CHARSET` | supported | P | referenced in bluetoothd |
| `COLUMNS` | supported | P | referenced in ls, man, tabs |
| `DATEMSK` | supported | P | referenced in time-extra.c |
| `DEAD` | missing | P | no reference in the tree |
| `EDITOR` | missing | P | no reference in the tree |
| `ENV` | supported | P | referenced in sh |
| `EXINIT` | missing | P | no reference in the tree |
| `FC` | missing | P | no reference in the tree |
| `FCEDIT` | supported | P | referenced in sh |
| `FFLAGS` | n/a | P | used by fort77, which is not a utility of this system |
| `GET` | n/a | P | used by make default rule, which is not a utility of this system |
| `GFLAGS` | n/a | P | used by make default rule, which is not a utility of this system |
| `HISTFILE` | supported | P | referenced in sh |
| `HISTORY` | missing | P | no reference in the tree |
| `HISTSIZE` | supported | P | referenced in sh |
| `HOME` | supported | P | referenced in api, bluetoothd, common, newgrp, nohup, openbsd-glob.c |
| `IFS` | supported | P | referenced in sh |
| `LANG` | supported | P | referenced in catalog.c, i18n, locale, locale.c, sh, ssh |
| `LANGUAGE` | supported | P | read by the gettext family, not used when the locale of the category is C or POSIX (`src/libc/locale.c`) |
| `LC_ALL` | supported | P | referenced in i18n, locale, locale.c, sh; read first by `setlocale` and `newlocale` for the empty name |
| `LC_COLLATE` | supported | P | referenced in locale, localedef; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LC_CTYPE` | supported | P | referenced in locale, localedef, sh; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LC_MESSAGES` | supported | P | referenced in i18n, locale, localedef; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LC_MONETARY` | supported | P | referenced in locale, localedef; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LC_NUMERIC` | supported | P | referenced in locale, localedef; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LC_TIME` | supported | P | referenced in locale, localedef; read by `setlocale` and `newlocale` for the empty name after `LC_ALL` and before `LANG` (`src/libc/locale.c`, BUG-882) |
| `LDFLAGS` | missing | P | no reference in the tree |
| `LEX` | n/a | P | used by lex, which is not a utility of this system |
| `LFLAGS` | n/a | P | used by lex, which is not a utility of this system |
| `LINENO` | supported | P | referenced in sh |
| `LINES` | missing | P | no reference in the tree |
| `LISTER` | n/a | P | used by ls (obsolete name), which is not a utility of this system |
| `LOGNAME` | supported | P | referenced in common, newgrp, sccs, su |
| `LPDEST` | supported | P | referenced in lp |
| `MAIL` | missing | P | no reference in the tree |
| `MAILCHECK` | missing | P | no reference in the tree |
| `MAILER` | missing | P | no reference in the tree |
| `MAILPATH` | missing | P | no reference in the tree |
| `MAILRC` | missing | P | no reference in the tree |
| `MAKEFLAGS` | supported | P | referenced in make |
| `MAKESHELL` | missing | P | no reference in the tree |
| `MANPATH` | supported | P | referenced in man |
| `MBOX` | missing | P | no reference in the tree |
| `MORE` | missing | P | no reference in the tree |
| `MSGVERB` | supported | P | referenced in fmtmsg.c |
| `NLSPATH` | supported | H | read by `catopen` and the gettext family, ignored in a process with set-ID privileges; see [xsi](xsi.md) |
| `NPROC` | missing | P | no reference in the tree |
| `OLDPWD` | supported | P | referenced in sh |
| `OPTARG` | supported | P | referenced in sh |
| `OPTERR` | missing | P | no reference in the tree |
| `OPTIND` | supported | P | referenced in sh |
| `PAGER` | supported | P | referenced in bluetoothd, man |
| `PATH` | supported | P | referenced in common, getconf, newgrp, passkey, passkey-fido2, posix.c |
| `PPID` | supported | P | referenced in ps, sh |
| `PRINTER` | supported | P | referenced in lp |
| `PROCLANG` | missing | P | no reference in the tree |
| `PROJECTDIR` | n/a | P | used by SCCS project directory, which is not a utility of this system |
| `PS1` | supported | P | referenced in sh |
| `PS2` | supported | P | referenced in sh |
| `PS3` | missing | P | no reference in the tree |
| `PS4` | supported | P | referenced in sh |
| `PWD` | supported | P | referenced in pwd, sh |
| `RANDOM` | missing | P | no reference in the tree |
| `SECONDS` | missing | P | no reference in the tree |
| `SHELL` | supported | P | referenced in common, make, newgrp, su |
| `TERM` | supported | P | referenced in curses, infocmp, kill, pkill, sh, signal.c |
| `TERMCAP` | missing | P | no reference in the tree |
| `TERMINFO` | supported | P | referenced in curses, infocmp, tabs, tput, vi |
| `TEXTDOMAIN` | supported | P | referenced in gettext |
| `TEXTDOMAINDIR` | supported | P | referenced in gettext |
| `TMPDIR` | supported | P | referenced in diff, mktemp, tempnam.c |
| `TZ` | supported | P | referenced in date, posix.c |
| `USER` | supported | P | referenced in common, newgrp, ps, su |
| `VISUAL` | missing | P | no reference in the tree |
| `YACC` | n/a | P | used by yacc, which is not a utility of this system |
| `YFLAGS` | n/a | P | used by yacc, which is not a utility of this system |

Summary of the 80 variables: 27 missing, 9 n/a, 44 supported. The variables with no reference include those of `mailx` (`MAILRC`, `MBOX`, `DEAD`, `MAILER`), of `make` (`CC`, `CFLAGS`, `LDFLAGS`, `ARFLAGS`; these may reach it as macros rather than strings), `EDITOR` and `VISUAL` (no program of the tree starts an editor from them) and `OPTERR` (the `getopt` diagnostics switch).

## Directory structure and device files (XBD chapter 10)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| `/dev/null` | Base | supported | R | src/kern/dev/memory-device.c registers `null` |
| `/dev/tty` | Base | supported | R | src/kern/tty/console-device.c registers `tty` (the controlling terminal) |
| `/dev/console` | Base | supported | R | src/kern/tty/console-device.c registers `console` |
| `/tmp` as a directory the system provides | Base | supported | R | mk/rootfs.mk creates `tmp` in the root file system; its sticky bit and permissions were not checked |
| `/dev/zero`, `/dev/full`, `/dev/random`, `/dev/urandom`, `/dev/ptmx`, `/dev/pts` | Base | supported | R | extensions the standard does not list; present in memory-device.c, tty.c and devfs.c |

## Locale (XBD chapter 7)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| `C` and `POSIX` locales | Base | supported | R | src/libc/locale.c defines the `C` locale and `C.UTF-8`; `POSIX` resolves to `C`. A program that does not call `setlocale` is in the POSIX locale; an empty name with `LC_ALL`, the category's variable and `LANG` all unset or empty selects `C.UTF-8` (XBD 7.2, 8.2) |
| Other locales from data (`LANG`, `LC_*`, `locale -a`) | Base | supported | R | src/libc/locale-db.c loads locale records, and takes a usual locale name with no record (`en_US.UTF-8`, `ja`) as a UTF-8 locale of that name whose other values are those of `C`; `localedef` and `locale` are in userland/base. The set of locales shipped was not enumerated; a setuid or setgid program (`issetugid`) does not read `LOCPATH` and does not read a locale by a path (a name with `/`: `setlocale` and `newlocale` fail with `ENOENT`, BUG-880, src/libc/locale-db.c) |
| `uselocale`, `newlocale`, `duplocale`, `freelocale` | Base | partial | R | `uselocale` works with or without the thread library (without it the one thread keeps its locale in a variable); the `_l` forms of the character and string functions ignore their `locale` argument and use the locale of the calling thread (`btowc_l`, `wctob_l`, `mbrlen_l`, `strtold_l` and the others of src/libc/locale.c were read); `newlocale` changes a `base` that `newlocale` or `duplocale` allocated in place and returns it (a static `base` is not changed), and accepts a composite name such as `setlocale(LC_ALL, NULL)` returns, taking only the categories of the mask from it (src/libc/locale.c) |
| Wide-character classification and case mapping outside Latin-1 | Base | partial | R | `towlower` and `towupper` in src/libc/wide.c map ASCII and Latin-1 only in a UTF-8 locale |
| The 256 single-byte characters of the POSIX locale (XBD 6.2, 7.3.1) | Base | supported | H | in the `C` locale `mbrtowc`, `wcrtomb`, `btowc` and `wctob` convert every byte value 0 to 0xff (the wide character has the value of the byte), and the values 0x80 to 0xff belong to no class of `isw*()`, have no case partner and are not printable (src/libc/locale.c, src/libc/wide.c); a UTF-8 locale has only ASCII as single-byte characters; run in a host test, not on a target |

## Regular expressions (XBD chapter 9)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Basic and extended regular expressions (`regcomp`, `regexec`) | Base | supported | R | src/libc/regex is derived from the TRE engine; both syntaxes, bracket expressions with classes, `REG_ICASE`, `REG_NEWLINE`, `REG_NOSUB`. Collating symbols and equivalence classes follow the locale in use (`parse_bracket_terms` in regcomp.c, with `__zed_collate_symbol` and `__zed_collate_equiv` of src/libc/locale-collate.c): `[.x.]` of one character is that character and may end a range; `[.ch.]` of several characters is a collating element of the locale, matched as that sequence and left out of a negated list (`[^[.ch.]]` matches `c`); `[=a=]` is every character that has the weight of `a` at the first level of the locale; a name that is no character or element of the locale is `REG_ECOLLATE`. A range is by code point, not by the collating sequence. In the `C` locale, or a locale with no collation table, `[=a=]` is `a` alone. Checked in a host test with a locale built by `localedef`; not run on a target |
| The rules for the matched substrings (XBD 9.1, `regcomp()`) | Base | supported | H | the match is the leftmost and then the longest one; the subpatterns are as long as they can be from left to right; a repeated group reports its last repetition, and a group inside it that took no part in that repetition is -1 (`tre_tag_node` in regcomp.c, `tre_set_tags` in regexec.c). tests/libc-regex-host-test.sh compares random patterns with a matcher written from the rules; not run on a target. |
| Back-references in BRE and ERE | Base | partial | H | a backtracking matcher in regexec.c. The match is the leftmost and longest one, and of a repeated group only the first and the last repetition are compared. A back-reference takes the last string that its group matched, also in an earlier repetition than the one reported, and fails when the group took no part; with `REG_ICASE` it is compared without regard to case. Trying every path can take exponential time, so the matcher remembers the paths it searched from a place of the string and drops a later one that cannot do better. What it remembers is limited (at most 8 MiB, at most 64 records for each character of the string, none for a very large expression or with `REG_MINIMAL`), so a long line or a large expression can still be slow, and as the preferred order is searched the memory of the search grows with the length of the string. Where a part can match the empty string in several ways, only the first whose assertions hold is used, so a group that only a later way sets takes no part: `(\|(.*))\2` as an ERE does not match `a`. Compared with the C library of the host and with a matcher that tries every path; not run on a target |
| The shell's pattern bracket expressions (`[[.a.]]`, `[[=a=]]`) | Base | supported | R | the shell does not use `regcomp` for patterns; userland/base/sh/glob.c finds where a bracket expression ends and passes it to `fnmatch` (src/libc/fnmatch.c), which reads `[.x.]`, `[.ch.]`, `[=a=]` and ranges as `regcomp` does (see [the shell survey](shell.md) m9, m10). `?`, `*` and an ordinary character of `fnmatch` and of the shell's patterns are characters of the locale, and `[:alpha:]` and the other classes go through `wctype` and `iswctype`. Not done: a range is by code point |

## General terminal interface (XBD chapter 11)

The terminal flags of `<termios.h>` are all defined (see [the header survey](headers.md)). The kernel line discipline (src/kern/tty/tty.c, tty-input.c, tty-output.c, tty-line.c, tty-csi.c) acts on these flags: `ICANON`, `ECHO` and the `ECHO*` family, `ISIG`, `IEXTEN`, `NOFLSH`, `TOSTOP`, `ICRNL`, `INLCR`, `IGNCR`, `ISTRIP`, `IXON`, `IXOFF`, `OPOST`, `ONLCR`, `OCRNL`, `ONOCR`, `ONLRET`, `OFILL`, `OFDEL`, the delay masks, `VMIN`, `VTIME` and the special characters, and, for the console's serial line, the break, parity and framing modes of the input flags and the character size, stop bits, parity, speed and hang-up of the control flags (the rows below).

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Canonical and non-canonical input, echo, signals, job-control stops (`TOSTOP`) | Base | supported | R | src/kern/tty/tty.c |
| Input modes `BRKINT`, `IGNBRK`, `IGNPAR`, `INPCK`, `PARMRK` | Base | supported | R | src/kern/tty/tty-input.c: a byte that the console's serial line reports with an error is decided by these flags: `IGNBRK` drops a break, `BRKINT` flushes the input and sends `SIGINT` to the foreground process group, and otherwise a break reaches the reader as a null byte (as `0xff 0x00 0x00` under `PARMRK`); a parity error counts only under `INPCK`, a parity or framing error is dropped under `IGNPAR`, and otherwise is read as a null byte or, under `PARMRK`, as `0xff 0x00` and the byte; a received `0xff` is doubled under `PARMRK`. An overrun leaves the byte as data. Only a serial console line reports errors; a keyboard or a pseudo terminal never does, so there the flags change nothing |
| Input mode `IXOFF` | Base | supported | R | src/kern/tty/tty.c: a terminal whose input queue is three quarters full sends its `VSTOP` character and sends `VSTART` once the queue falls to a quarter; on a console the character goes out on the serial line, on a pseudo terminal to the master |
| Input mode `IXANY` | Base | partial | R | defined and settable, but no code reads it |
| Output modes `OCRNL`, `ONOCR`, `ONLRET`, `OFILL`, `OFDEL`, the delay masks (`NLDLY`, `CRDLY`, `TABDLY`, `BSDLY`, `VTDLY`, `FFDLY`) | Base | supported | R | src/kern/tty/tty-output.c, applied to a write to a console and to the slave of a pseudo terminal under `OPOST`; the terminal keeps its column for `ONOCR`, `TAB3` and the backspace. A delay is a wait of the writer, which an echo and a file with `O_NONBLOCK` do not wait out, or, under `OFILL`, fill characters (`NUL`, or `DEL` under `OFDEL`) |
| Control modes `CSIZE`, `CSTOPB`, `PARENB`, `PARODD`, the speeds of `cfsetispeed` and `cfsetospeed`, `B0` | Base | partial | R | src/kern/tty/tty-line.c, the UART drivers of src/drivers/serial: on the console terminals of a platform whose console is a UART (a 16550 or DesignWare, a PL011 or a Cadence UART: the RISC-V and ARM virtual machines, VisionFive 2, Zybo, and the Raspberry Pi boards with the serial console), `tcsetattr` sets the character size (5 to 8 bits), 1 or 2 stop bits, no, even or odd parity and the speed, after the transmitter has emptied, and `tcgetattr` reports what the UART has, not what was asked (an item it cannot take stays as it was). A speed is taken only when the input and output speeds are equal and at least 9600; `B0` drops DTR and RTS without changing the speed. `tcsendbreak` sends a break on the line and `tcdrain` waits for its transmitter. A process changes the line only as the superuser or with a console terminal as its controlling terminal; for any other the other settings still apply. On VisionFive 2 the speed cannot be changed (the clock of the UART is not known), and `tcgetattr` reports the speed the console started with. Elsewhere (a console with no serial line, a pseudo terminal) the modes are stored and returned and nothing acts on them |
| Control modes `HUPCL`, `CLOCAL`, `CREAD` | Base | partial | R | src/kern/tty/tty.c: with a serial line, `HUPCL` drops DTR and RTS at the last close of the console and the next open raises them, and a terminal without `CREAD` drops the bytes the line receives. `CLOCAL` is kept and reported, but no carrier is watched, so a loss of carrier hangs nothing up |
| Pseudo-terminal master and slave (`posix_openpt`, `grantpt`, `unlockpt`, `ptsname`) | Base | supported | R | src/kern/tty/tty.c registers `ptmx`; `/dev/pts` in src/kern/dev/devfs.c |

## File name and path rules (XBD chapters 3 and 4)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Symbolic link loops end with `ELOOP` | Base | supported | R | src/kern/vfs/namei.c checks the count against `KERN_SYMLOOP_MAX` |
| Over-long names and paths end with `ENAMETOOLONG` | Base | supported | R | src/kern/vfs/namei.c; `NAME_MAX` is 255 |
| `PATH_MAX` | Base | partial | R | include/uapi/limits.h defines it as 4096, terminator included, and the kernel takes a path of up to that size. The FAT and overlay file systems keep a path inside one volume in 255 bytes and a terminator, so `pathconf(_PC_PATH_MAX)` reports 256 there and 4096 elsewhere. Some structures still hold a path in 256 bytes, terminator included, so a longer path does not fit there: the path of a `posix_spawn_file_actions_addopen` or `posix_spawn_file_actions_addchdir` action (`ENAMETOOLONG`), a mount point, the mount and file-usage lists, the write-back records, and the path of a shared library that the run-time linker loads |
| `SYMLOOP_MAX` reported through `sysconf` and `limits.h` | Base | supported | H | `<limits.h>` defines it as 40, a static assertion ties it to the kernel's `KERN_SYMLOOP_MAX`, and `sysconf(_SC_SYMLOOP_MAX)` reports it (see [the header survey](headers.md)) |
| Trailing slash, `.` and `..` components, empty path, the rule for `//` | Base | supported | R | src/kern/vfs/namei.c: an empty path is `ENOENT`; a trailing slash needs a directory (`ENOTDIR`) and follows a final symbolic link; `.` stays and `..` goes up, across mounts, never above the root; repeated slashes, `//` included, count as one. `open` with `O_CREAT` of a missing name that a slash follows is `ENOENT`. The calls that do not follow the last component still ask a directory of a name a slash follows: `unlink` and `rename` of anything else, a symbolic link to a directory included, are `ENOTDIR` (for that link a deliberate difference: a trailing slash follows it elsewhere, but these two calls refuse it rather than act on the directory it leads to), and `link`, `symlink`, `mknod` and `bind` of a local socket are `ENOENT` for a free name and `EEXIST` (`bind`: `EADDRINUSE`) for a taken one. `/`, and a path that ends in `.` or `..`, is a taken name for the calls that make one (`mkdir`, `link`, `symlink`, `mknod`, `bind`, and `renameat2` with `RENAME_NOREPLACE`) when it resolves, and a directory (`EPERM`) for `unlink`; `rmdir` and `rename` refuse it with `EINVAL`. A taken name is `EEXIST` (`bind`: `EADDRINUSE`) before the write permission of its directory is judged (`EACCES`), and the search permission before both (tests/name-slash-host-test.c) |
| `open` with `O_CREAT` on a symbolic link whose target is missing | Base | supported | H | `namei_path_create_at` in src/kern/vfs/namei.c and `file_open_lookup_or_create` in src/kern/vfs/file.c: the target is created in the directory the link leads to; with `O_EXCL` the link is an existing name (`EEXIST`), whatever its target; tests/file-open-create-host-test.c |

## Default signal actions (XSH 2.4.3)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Ignored by default: `SIGCHLD`, `SIGCONT`, `SIGURG` (and `SIGWINCH`, an extension) | Base | supported | R | `signal_ignored_default` in src/kern/proc/signal.c |
| Stop by default: `SIGSTOP`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU` | Base | supported | R | src/kern/proc/signal.c stop handling (the `SIGTSTP`, `SIGTTIN` and `SIGTTOU` stop set) |
| `SIGXCPU`, `SIGXFSZ`, `SIGVTALRM`, `SIGPROF` generated | Base | supported | R | references in src/kern/proc/resource.c, syscall.c and sched.c; `RLIMIT_CPU` and `RLIMIT_FSIZE` default to infinity |
| Abnormal termination with a core file (`SIGQUIT`, `SIGILL`, `SIGABRT`, `SIGFPE`, `SIGSEGV`, `SIGBUS`, `SIGSYS`, `SIGTRAP`, `SIGXCPU`, `SIGXFSZ`) | Base | partial | R | the process terminates, but the kernel writes no core file; the standard allows this (implementation-defined actions), `WCOREDUMP` is defined in `<sys/wait.h>` |

