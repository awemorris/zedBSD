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
| `LANGUAGE` | missing | P | no reference in the tree |
| `LC_ALL` | supported | P | referenced in i18n, locale, locale.c, sh |
| `LC_COLLATE` | supported | P | referenced in locale, localedef |
| `LC_CTYPE` | supported | P | referenced in locale, localedef, sh |
| `LC_MESSAGES` | supported | P | referenced in i18n, locale, localedef |
| `LC_MONETARY` | supported | P | referenced in locale, localedef |
| `LC_NUMERIC` | supported | P | referenced in locale, localedef |
| `LC_TIME` | supported | P | referenced in locale, localedef |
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
| `NLSPATH` | supported | P | referenced in catalog.c |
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
| `/dev/null` | Base | supported | R | src/drivers/generic/memory-device.c registers `null` |
| `/dev/tty` | Base | supported | R | src/drivers/generic/console.c registers `tty` (the controlling terminal) |
| `/dev/console` | Base | supported | R | src/drivers/generic/console.c registers `console` |
| `/tmp` as a directory the system provides | Base | supported | R | mk/rootfs.mk creates `tmp` in the root file system; its sticky bit and permissions were not checked |
| `/dev/zero`, `/dev/full`, `/dev/random`, `/dev/urandom`, `/dev/ptmx`, `/dev/pts` | Base | supported | R | extensions the standard does not list; present in memory-device.c, tty.c and devfs.c |

## Locale (XBD chapter 7)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| `C` and `POSIX` locales | Base | supported | R | src/libc/locale.c defines the `C` locale and `C.UTF-8`; `POSIX` resolves to `C` |
| Other locales from data (`LANG`, `LC_*`, `locale -a`) | Base | supported | R | src/libc/locale-db.c loads locale records; `localedef` and `locale` are in userland/base. The set of locales shipped was not enumerated |
| `uselocale`, `newlocale`, `duplocale`, `freelocale` | Base | partial | R | `uselocale` works with or without the thread library (without it the one thread keeps its locale in a variable); the `_l` forms of the character and string functions ignore their `locale` argument and use the locale of the calling thread (`btowc_l`, `wctob_l`, `mbrlen_l`, `strtold_l` and the others of src/libc/locale.c were read) |
| Wide-character classification and case mapping outside Latin-1 | Base | partial | R | `towlower` and `towupper` in src/libc/wide.c map ASCII and Latin-1 only in a UTF-8 locale |
| The 256 single-byte characters of the POSIX locale (XBD 6.2, 7.3.1) | Base | supported | H | in the `C` locale `mbrtowc`, `wcrtomb`, `btowc` and `wctob` convert every byte value 0 to 0xff (the wide character has the value of the byte), and the values 0x80 to 0xff belong to no class of `isw*()`, have no case partner and are not printable (src/libc/locale.c, src/libc/wide.c); a UTF-8 locale has only ASCII as single-byte characters; run in a host test, not on a target |

## Regular expressions (XBD chapter 9)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Basic and extended regular expressions (`regcomp`, `regexec`) | Base | supported | R | src/libc/regex is derived from the TRE engine; both syntaxes, bracket expressions with classes, collating symbols and equivalence classes (`[.` and `[=` in regcomp.c), `REG_ICASE`, `REG_NEWLINE`, `REG_NOSUB` |
| Back-references in BRE and ERE | Base | supported | R | tag handling in regexec.c; not run |
| The shell's pattern bracket expressions (`[[.a.]]`, `[[=a=]]`) | Base | missing | R | the shell does not use `regcomp` for patterns and does not support them (see [the shell survey](shell.md)) |

## General terminal interface (XBD chapter 11)

The terminal flags of `<termios.h>` are all defined (see [the header survey](headers.md)). The kernel line discipline (src/kern/tty.c, tty-csi.c) acts on these flags: `ICANON`, `ECHO` and the `ECHO*` family, `ISIG`, `IEXTEN`, `NOFLSH`, `TOSTOP`, `ICRNL`, `INLCR`, `IGNCR`, `ISTRIP`, `IXON`, `OPOST`, `ONLCR`, `VMIN`, `VTIME` and the special characters.

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Canonical and non-canonical input, echo, signals, job-control stops (`TOSTOP`) | Base | supported | R | src/kern/tty.c |
| Input modes `BRKINT`, `IGNBRK`, `IGNPAR`, `INPCK`, `PARMRK`, `IXANY`, `IXOFF` | Base | partial | R | defined and settable, but no code in src/kern, src/drivers or src/hal reads them |
| Output modes `OCRNL`, `ONOCR`, `ONLRET`, `OFILL`, `OFDEL`, the delay masks (`NLDLY`, `CRDLY`, `TABDLY`, `BSDLY`, `VTDLY`, `FFDLY`) | Base | partial | R | defined and settable, but not read by the line discipline |
| Control modes `CSIZE`, `CSTOPB`, `PARENB`, `PARODD`, `HUPCL` | Base | partial | R | defined and settable, but not read by the line discipline or the drivers searched; `HUPCL` and the serial-line settings matter only for a real serial port |
| Pseudo-terminal master and slave (`posix_openpt`, `grantpt`, `unlockpt`, `ptsname`) | Base | supported | R | src/kern/tty.c registers `ptmx`; `/dev/pts` in src/kern/devfs.c |

## File name and path rules (XBD chapters 3 and 4)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Symbolic link loops end with `ELOOP` | Base | supported | R | src/kern/namei.c checks the count against `KERN_SYMLOOP_MAX` |
| Over-long names and paths end with `ENAMETOOLONG` | Base | supported | R | src/kern/namei.c; `NAME_MAX` is 255 |
| `PATH_MAX` | Base | partial | R | include/uapi/limits.h defines it as 256, the smallest value the standard allows; programs that assume 4096 break on long paths |
| `SYMLOOP_MAX` reported through `sysconf` and `limits.h` | Base | supported | H | `<limits.h>` defines it as 40, a static assertion ties it to the kernel's `KERN_SYMLOOP_MAX`, and `sysconf(_SC_SYMLOOP_MAX)` reports it (see [the header survey](headers.md)) |
| Trailing slash, `.` and `..` components, empty path, the rule for `//` | Base | supported | R | src/kern/namei.c: an empty path is `ENOENT`; a trailing slash needs a directory (`ENOTDIR`) and follows a final symbolic link; `.` stays and `..` goes up, across mounts, never above the root; repeated slashes, `//` included, count as one |

## Default signal actions (XSH 2.4.3)

| Item | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- |
| Ignored by default: `SIGCHLD`, `SIGCONT`, `SIGURG` (and `SIGWINCH`, an extension) | Base | supported | R | `signal_ignored_default` in src/kern/signal.c |
| Stop by default: `SIGSTOP`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU` | Base | supported | R | src/kern/signal.c stop handling (the `SIGTSTP`, `SIGTTIN` and `SIGTTOU` stop set) |
| `SIGXCPU`, `SIGXFSZ`, `SIGVTALRM`, `SIGPROF` generated | Base | supported | R | references in src/kern/resource.c, syscall.c and sched.c; `RLIMIT_CPU` and `RLIMIT_FSIZE` default to infinity |
| Abnormal termination with a core file (`SIGQUIT`, `SIGILL`, `SIGABRT`, `SIGFPE`, `SIGSEGV`, `SIGBUS`, `SIGSYS`, `SIGTRAP`, `SIGXCPU`, `SIGXFSZ`) | Base | partial | R | the process terminates, but the kernel writes no core file; the standard allows this (implementation-defined actions), `WCOREDUMP` is defined in `<sys/wait.h>` |

