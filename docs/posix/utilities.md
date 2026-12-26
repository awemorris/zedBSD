POSIX.1-2024 utilities
======================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source compared: [userland/base](../../userland/base) at commit `a8a987eb1a` against the 155 utilities of the XCU utility index of Issue 8.

## How the rows were produced

A utility counts as present when `userland/base` has a program of that name or the shell has it as a built-in (checked by running `type` in the shell built for the host). Present is depth `P`. The shell built-ins that the shell cases of [shell.md](shell.md) exercise carry depth `H` and name the case ids. Depth `O` marks a comparison of the option letters in the standard's synopsis with the `getopt` string of the program; it was possible only for the programs that call `getopt` (nm, pax and ps are the only ones whose string differs). Most programs parse their own options, so their options were not compared; that is a limit of this survey, not a finding. The programs `at`, `batch` and `crontab` were read (depth `R`). A utility whose code is `XSI`, `UP`, `FR`, `CD`, `SD` or `UU` was judged in the later stages: a utility that is absent and belongs to an option that zedBSD reports as unsupported is `n/a` (see [options](options.md)); the option letters of `ar`, `compress`, `ipcrm`, `ipcs`, `fuser`, `who`, `df`, `nl` were compared with the options of their programs (depth `O`) and the rest is depth `P`.

| Utility | Code | Where | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `admin` | XSI | dir | supported | P | installed |
| `alias` | Base | builtin | supported | H | shell built-in; shell case(s) b42 as expected |
| `ar` | SD XSI | dir | partial | R | userland/base/ar/main.c: `-C` and `-T` of the Issue 8 synopsis are not parsed |
| `asa` | FR | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_POSIX2_FORT_RUN` is -1) |
| `at` | Base | dir | partial | R | userland/base/at/main.c parses only `-l` (without job identifiers), `-r job...` and `-f file` in the first position; `-m`, `-q queue`, `-t time_arg` and `-l at_job_id` are not accepted |
| `awk` | Base | dir | supported | P | installed |
| `basename` | Base | dir | supported | P | installed |
| `batch` | Base | dir | partial | R | the same program as `at` (userland/base/at/main.c): none of the options of `at` are accepted, only the job from standard input |
| `bc` | Base | dir | supported | P | installed |
| `bg` | UP | builtin | supported | H | shell built-in; shell case(s) b53 as expected |
| `c17` | CD | dir | supported | R | userland/base/cc (`c17` is one of the programs its Makefile installs, in `/usr/bin`); `userland/base/cc/tests/xcu-c17.sh` covers the options `-c -D -E -g -G -I -L -l -O -o -R -s -U -B`, the operands (`.c`, `.i`, `.o`, `.a`, `.so`), the exit status after a compile error and the `_POSIX_C_SOURCE=202405L` POSIX headers (15 cases, plus a 16th when `getconf` is given). `-l l` and `-l y` fail with `cannot find` because no `liblex` or `libyacc` library exists. `_POSIX2_C_DEV` is -1, so the CD option is not claimed: the option also needs `lex` and `yacc`, which are absent (see [xsi](xsi.md)) |
| `cal` | XSI | dir | supported | P | installed |
| `cat` | Base | dir | supported | P | installed |
| `cd` | Base | builtin | supported | H | shell built-in; shell case(s) b33, b34 as expected |
| `cflow` | XSI | dir | supported | P | installed |
| `chgrp` | Base | dir | supported | P | installed |
| `chmod` | Base | dir | supported | P | installed |
| `chown` | Base | dir | supported | P | installed |
| `cksum` | Base | dir | supported | P | installed |
| `cmp` | Base | dir | supported | P | installed |
| `comm` | Base | dir | supported | P | installed |
| `command` | Base | builtin | supported | H | shell built-in; shell case(s) b31 as expected |
| `compress` | XSI | dir | partial | O | userland/base/compress/main.c: the option string is `b:cfv`; `-d`, `-g` and `-m algo` of the Issue 8 synopsis are missing (`uncompress` and `zcat` exist as the same program under other names) |
| `cp` | Base | dir | supported | P | installed |
| `crontab` | UP | dir | supported | R | userland/base/crontab/main.c accepts a file operand, `-e`, `-l` and `-r`; `-e` runs the editor named by `EDITOR` (`vi` when unset) |
| `csplit` | Base | dir | supported | P | installed |
| `ctags` | Base | none | missing | P | no program or built-in of this name |
| `cut` | Base | dir | supported | P | installed |
| `cxref` | XSI | dir | supported | P | installed |
| `date` | XSI | dir | supported | P | installed |
| `dd` | Base | dir | supported | P | installed |
| `delta` | XSI | dir | supported | P | installed |
| `df` | XSI | dir | supported | O | userland/base/df/main.c: `kPt` equals the synopsis |
| `diff` | Base | dir | supported | P | installed |
| `dirname` | Base | dir | supported | P | installed |
| `du` | Base | dir | supported | P | installed |
| `echo` | Base | dir+builtin | supported | H | installed; shell case(s) b49 as expected |
| `ed` | Base | dir | partial | R | userland/base/ed/main.c: byte counts are written after the reads and writes of the first file, `r` and `w`, and `-s` stops them. The commands `e`, `E`, `G`, `j`, `k`, `l`, `m`, `P`, `t`, `V` and `!` are absent, and so are `!command` as the file of `r` and `w`, and addresses by a regular expression, a mark or an offset. `h` is accepted and writes nothing, a `,` or `;` needs an address on both sides, and `w` of an empty buffer is refused |
| `env` | Base | dir | supported | P | installed |
| `ex` | UP | dir | partial | P | the package `userland/base/ex` builds `ex` from the sources of `userland/base/vi`; the edit options, `EXINIT`, `.exrc`, `map`, `abbreviate`, `preserve` and `recover` are implemented, but `tag` and `-t` are not (they need `ctags`, which is missing) |
| `expand` | Base | dir | supported | P | installed |
| `expr` | Base | dir | supported | P | installed |
| `false` | Base | dir+builtin | supported | H | installed; shell case(s) b47 as expected |
| `fc` | UP | builtin | supported | H | shell built-in; shell case(s) b46 as expected |
| `fg` | UP | builtin | supported | H | shell built-in; shell case(s) b53 as expected |
| `file` | Base | dir | supported | P | installed |
| `find` | Base | dir | supported | P | installed |
| `fold` | Base | dir | supported | P | installed |
| `fuser` | XSI | dir | supported | O | userland/base/fuser/main.c: `cfu` equals the synopsis |
| `gencat` | Base | dir | supported | P | installed |
| `get` | XSI | dir | supported | P | installed |
| `getconf` | Base | dir | supported | P | installed |
| `getopts` | Base | builtin | supported | H | shell built-in; shell case(s) b38, p14 as expected |
| `gettext` | Base | dir | supported | P | installed |
| `grep` | Base | dir | supported | P | installed |
| `hash` | Base | builtin | supported | H | shell built-in; shell case(s) b44 as expected |
| `head` | Base | dir | supported | P | installed |
| `iconv` | Base | dir | supported | P | installed |
| `id` | Base | dir | supported | P | installed |
| `ipcrm` | XSI | dir | supported | O | userland/base/ipcrm/main.c: `q:m:s:Q:M:S:` equals the synopsis |
| `ipcs` | XSI | dir | supported | O | userland/base/ipcs/main.c: option string `aqmsbcopt` equals the synopsis; it lists the objects of the kernel's System V IPC tables, one slot at a time (see msgget, semget, shmget) |
| `jobs` | UP | builtin | supported | H | shell built-in; shell case(s) b53 as expected |
| `join` | Base | dir | supported | P | installed |
| `kill` | XSI | dir+builtin | supported | H | installed; shell case(s) b40 as expected |
| `lex` | CD | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_POSIX2_C_DEV` is -1) |
| `link` | XSI | dir | supported | P | installed |
| `ln` | Base | dir | supported | P | installed |
| `locale` | Base | dir | supported | P | installed |
| `localedef` | Base | dir | supported | P | installed |
| `logger` | Base | dir | supported | P | installed |
| `logname` | Base | dir | supported | P | installed |
| `lp` | Base | dir | supported | P | installed |
| `ls` | XSI | dir | supported | P | installed |
| `m4` | Base | dir | supported | P | installed |
| `mailx` | UP | dir | supported | P | installed |
| `make` | SD | dir | supported | P | installed |
| `man` | UP | dir | supported | P | installed |
| `mesg` | Base | dir | supported | P | installed |
| `mkdir` | Base | dir | supported | P | installed |
| `mkfifo` | Base | dir | supported | P | installed |
| `more` | UP | dir | supported | P | installed |
| `msgfmt` | Base | dir | supported | P | installed |
| `mv` | Base | dir | supported | P | installed |
| `newgrp` | Base | dir | supported | P | installed |
| `ngettext` | Base | dir | supported | P | installed |
| `nice` | Base | dir | supported | P | installed |
| `nl` | XSI | dir | supported | O | userland/base/nl/main.c: `b:d:f:h:i:l:n:ps:v:w:` equals the synopsis |
| `nm` | SD XSI | dir | partial | O | the `getopt` string lacks `-e`, `-f`, `-x` of the standard's synopsis |
| `nohup` | Base | dir | supported | P | installed |
| `od` | XSI | dir | supported | P | installed |
| `paste` | Base | dir | supported | P | installed |
| `patch` | Base | dir | supported | P | installed |
| `pathchk` | Base | dir | supported | P | installed |
| `pax` | Base | dir | partial | O | the `getopt` string lacks `-H -L -X -b -c -d -i -k -l -n -o -t -u` of the standard's synopsis; `-p` takes the letters `a`, `e`, `m`, `o` and `p` as the standard defines them (host test of `pax -rw` at commit `95fc7da147`, as a user and as root) |
| `pr` | XSI | dir | supported | P | installed |
| `printf` | Base | dir+builtin | supported | H | installed; shell case(s) b48 as expected |
| `prs` | XSI | dir | supported | P | installed |
| `ps` | XSI | dir | partial | O | the `getopt` string lacks `-t` and `-w` of the standard's synopsis |
| `pwd` | Base | dir+builtin | supported | H | installed; shell case(s) b35 as expected |
| `read` | Base | builtin | supported | H | shell built-in; shell case(s) b36, b37 as expected |
| `readlink` | Base | dir | supported | P | installed |
| `realpath` | Base | dir | supported | P | installed |
| `renice` | Base | dir | supported | P | installed |
| `rm` | Base | dir | supported | P | installed |
| `rmdel` | XSI | dir | supported | P | installed |
| `rmdir` | Base | dir | supported | P | installed |
| `sact` | XSI | dir | supported | P | installed |
| `sccs` | XSI | dir | supported | P | installed |
| `sed` | Base | dir | supported | P | installed |
| `sh` | Base | dir | supported | P | installed |
| `sleep` | Base | dir | supported | P | installed |
| `sort` | Base | dir | supported | P | installed |
| `split` | Base | dir | supported | P | installed |
| `strings` | Base | dir | supported | P | installed |
| `strip` | SD | dir | supported | R | `userland/base/strip/main.c` (installed in `/usr/bin`): takes file operands only and no options; each operand is an ELF object, executable or shared object, or an archive of such files. `_POSIX2_SW_DEV` is -1, so the SD option is not claimed |
| `stty` | Base | dir | supported | P | installed |
| `tabs` | XSI | dir | supported | P | installed |
| `tail` | Base | dir | supported | P | installed |
| `talk` | UP | dir | supported | P | installed |
| `tee` | Base | dir | supported | P | installed |
| `test` | Base | dir+builtin | supported | H | installed; shell case(s) b50, b51, b52 as expected |
| `time` | Base | dir | supported | P | installed |
| `timeout` | Base | dir | supported | P | installed |
| `touch` | Base | dir | supported | P | installed |
| `tput` | Base | dir | supported | P | installed |
| `tr` | Base | dir | supported | P | installed |
| `true` | Base | dir+builtin | supported | H | installed; shell case(s) b47 as expected |
| `tsort` | Base | dir | supported | P | installed |
| `tty` | Base | dir | supported | P | installed |
| `type` | XSI | builtin | supported | H | shell built-in; shell case(s) b32 as expected |
| `ulimit` | XSI | builtin | supported | H | shell built-in; shell case(s) b45 as expected |
| `umask` | Base | builtin | supported | H | shell built-in; shell case(s) b41, g9 as expected |
| `unalias` | Base | builtin | supported | H | shell built-in; shell case(s) b43 as expected |
| `uname` | Base | dir | supported | P | installed |
| `uncompress` | XSI | dir | supported | O | userland/base/compress/main.c: `cfv` as in the synopsis |
| `unexpand` | Base | dir | supported | P | installed |
| `unget` | XSI | dir | supported | P | installed |
| `uniq` | Base | dir | supported | P | installed |
| `unlink` | XSI | dir | supported | P | installed |
| `uucp` | UU | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_XOPEN_UUCP` is -1) |
| `uudecode` | Base | dir | supported | P | installed |
| `uuencode` | Base | dir | supported | P | installed |
| `uustat` | UU | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_XOPEN_UUCP` is -1) |
| `uux` | UU | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_XOPEN_UUCP` is -1) |
| `val` | XSI | dir | supported | P | installed |
| `vi` | UP | dir | supported | P | installed |
| `wait` | Base | builtin | supported | H | shell built-in; shell case(s) b39 as expected |
| `wc` | Base | dir | supported | P | installed |
| `what` | XSI | dir | supported | P | installed |
| `who` | XSI | dir | supported | O | userland/base/who/main.c: `abdHlmpqrstTu` covers the synopsis |
| `write` | Base | dir | supported | P | installed |
| `xargs` | XSI | dir | supported | P | installed |
| `xgettext` | CD | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_POSIX2_C_DEV` is -1) |
| `yacc` | CD | none | n/a | P | no program or built-in of this name; the option is reported unsupported (`_POSIX2_C_DEV` is -1) |
| `zcat` | XSI | dir | supported | O | userland/base/compress/main.c: no options, as in the synopsis |

Summary of the 155 utilities: 1 missing, 7 n/a, 8 partial, 139 supported.

`userland/base/cc` installs `cc`, `c89`, `c99`, `c11` and `c23` besides `c17`. These names are not in the utility list of POSIX.1-2024; each is the same driver with a different default language standard, and none of them is a row of the table above.

### Collating sequence

The utilities that order or compare text by the collating sequence of `LC_COLLATE` call `setlocale(LC_ALL, "")` at start and compare with `strcoll`, so that the order follows the locale named by `LANG` or `LC_*` (in the `C` locale it is the byte order). Read in the source:

- `sort` (the text keys, after `-d`, `-f` and `-i` have dropped or folded characters; the numeric, month and version keys and the final whole-line tie-break are unchanged), `join` (the keys), `comm`, `expr` (`<`, `>` and the other string comparisons) and `awk` (`<`, `<=`, `>`, `>=`, `==` and `!=` of two strings; a comparison of two numbers or numeric strings is numeric).
- `ls` orders names with `strcoll` and, where that finds them equal, by byte. It sets `LC_CTYPE` to `C.UTF-8` and `LC_COLLATE` from the environment, because `strcoll` decodes UTF-8 only when `LC_CTYPE` says so.
- `test` and `[` (the shell's built-in and `/bin/test` share one source): `<` and `>` use `strcoll`; `=` and `!=` compare bytes.
- `find` and `pax` call `setlocale(LC_ALL, "")` at start, so that the patterns of `-name`, `-path`, `-iname`, `-ipath` and `-regex`, and the patterns and `-s` substitutions of `pax`, take characters, classes and case from `LC_CTYPE` of the locale named by `LANG` or `LC_*` (in the `C` locale a byte is a character).

Not changed, so still in byte order: `diff -r` (the order of the names in a directory), `asort` and `asorti` of `awk` (gawk extensions), and `make`'s `$(sort)`. `uniq` was not read against its reference page and is not changed. The shell reads `LANG` and `LC_*` at start and again when one of them changes (see [shell.md](shell.md#pattern-matching-and-collation)).

### Characters of the locale

`wc` calls `setlocale(LC_CTYPE, "")` at start, so that `-m`, `-w` and `-L` take characters, white space and column widths from the locale named by `LANG` or `LC_*` (in the `C` locale a byte is a character). A byte that is part of no character counts as one character that takes no column and is not white space.

`nl`, `csplit` and `compress` (with `uncompress`), and `pgrep` and `pkill`, which the standard does not have, call `setlocale(LC_ALL, "")` at start: the regular expressions of `nl`, `csplit`, `pgrep` and `pkill` match characters of the locale, `nl -d` takes one or two characters of it, and `compress` compares the answer to its question with `YESEXPR` of the locale. Read in the source and run in a host test, not on a target.

`cut` calls `setlocale(LC_CTYPE, "")` too: `-c` counts characters, `-b -n` writes a character whole when its last byte is selected, and `-d` takes one character of several bytes. A byte that is part of no character is a character of its own. Read in the source (userland/base/wc/main.c, userland/base/cut/main.c); run in a host test (tests/text-character-tools-host-test.sh), not on a target.

`fold`, `expand`, `unexpand`, `pr` and `fmt` call `setlocale(LC_ALL, "")` at start and count display columns using the locale (`fold -b` still counts bytes, and `pr` rejects multibyte arguments to `-e`, `-i`, `-n` and `-s`). A byte that is part of no character is kept unchanged and counts as one column. Run in a host test (tests/text-character-tools-host-test.sh), not on a target.

`uniq`, `join` and `paste` call `setlocale(LC_ALL, "")` at start: `uniq -s` and `-w` count characters and `-i` folds case with `towlower`, `join -t` takes one multibyte character, and `paste -d` cycles through multibyte delimiter characters. A byte that is part of no character counts as one character and is kept unchanged. Run in a host test (tests/text-character-tools-host-test.sh), not on a target.

`tr` calls `setlocale(LC_ALL, "")` at start and operates on characters of the locale (code points in UTF-8, with invalid bytes mapped to distinct codes and emitted unchanged), supporting multibyte ranges, repeats, classes (`iswctype`) and paired `[:lower:]`/`[:upper:]` case conversion (`towupper`/`towlower`). Run in a host test (tests/text-character-tools-host-test.sh), not on a target.

`sort` calls `setlocale(LC_ALL, "")` at start: `-t` takes one multibyte character, `-k` character positions count characters of the locale, `-f` folds with `towupper`, `-d` keeps `iswalnum` and ASCII blanks, and `-i` keeps `iswprint` (invalid bytes are ignored by `-d`/`-i` and kept unchanged by `-f`). Run in a host test (tests/text-character-tools-host-test.sh), not on a target.

`awk` calls `setlocale(LC_ALL, "")` at start: `length`, `substr`, `index`, `match` (with `RSTART`, `RLENGTH` and the positions of its array), the width and precision of `printf`, `%c` and an empty `FS` take characters of the locale, and `toupper` and `tolower` change its letters. A byte that is part of no character is a character of its own. Values stay byte strings, and only these functions count characters (userland/base/awk/text.c). Run in a host test (tests/text-regex-tools-host-test.sh), not on a target; the test takes the case mapping of the host, while in `C.UTF-8` without a locale table the C library of zedBSD changes the case of ASCII and Latin-1 letters only (read in src/libc/wide.c).

Programs of `userland/base` that the standard does not list (`ifconfig`, `mount`, `top`, ...) are zedBSD's own and are not part of this comparison.

