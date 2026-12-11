POSIX.1-2024 utilities
======================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source compared: [userland/base](../../userland/base) at commit `5770a97f04` against the 155 utilities of the XCU utility index of Issue 8.

## How the rows were produced

A utility counts as present when `userland/base` has a program of that name or the shell has it as a built-in (checked by running `type` in the shell built for the host). Present is depth `P`. The shell built-ins that the shell cases of [shell.md](shell.md) exercise carry depth `H` and name the case ids. Depth `O` marks a comparison of the option letters in the standard's synopsis with the `getopt` string of the program; it was possible only for the programs that call `getopt` (nm, pax and ps are the only ones whose string differs). Most programs parse their own options, so their options were not compared; that is a limit of this survey, not a finding. The programs `at`, `batch` and `crontab` were read (depth `R`). A utility whose code is `UP`, `XSI`, `FR`, `CD`, `SD` or `UU` is `not reviewed`; the mechanical result is shown.

| Utility | Code | Where | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `admin` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `alias` | Base | builtin | supported | H | shell built-in; shell case(s) b42 as expected |
| `ar` | SD XSI | dir | not reviewed | P | mechanical: supported; installed |
| `asa` | FR | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `at` | Base | dir | partial | R | userland/base/at/main.c parses only `-l` (without job identifiers), `-r job...` and `-f file` in the first position; `-m`, `-q queue`, `-t time_arg` and `-l at_job_id` are not accepted |
| `awk` | Base | dir | supported | P | installed |
| `basename` | Base | dir | supported | P | installed |
| `batch` | Base | dir | partial | R | the same program as `at` (userland/base/at/main.c): none of the options of `at` are accepted, only the job from standard input |
| `bc` | Base | dir | supported | P | installed |
| `bg` | UP | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b53 as expected |
| `c17` | CD | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `cal` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `cat` | Base | dir | supported | P | installed |
| `cd` | Base | builtin | supported | H | shell built-in; shell case(s) b33, b34 as expected |
| `cflow` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `chgrp` | Base | dir | supported | P | installed |
| `chmod` | Base | dir | supported | P | installed |
| `chown` | Base | dir | supported | P | installed |
| `cksum` | Base | dir | supported | P | installed |
| `cmp` | Base | dir | supported | P | installed |
| `comm` | Base | dir | supported | P | installed |
| `command` | Base | builtin | supported | H | shell built-in; shell case(s) b31 as expected |
| `compress` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `cp` | Base | dir | supported | P | installed |
| `crontab` | UP | dir | not reviewed | R | mechanical: partial; userland/base/crontab/main.c accepts a file operand, `-l` and `-r`; `-e` (edit) is not provided |
| `csplit` | Base | dir | supported | P | installed |
| `ctags` | Base | none | missing | P | no program or built-in of this name |
| `cut` | Base | dir | supported | P | installed |
| `cxref` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `date` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `dd` | Base | dir | supported | P | installed |
| `delta` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `df` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `diff` | Base | dir | supported | P | installed |
| `dirname` | Base | dir | supported | P | installed |
| `du` | Base | dir | supported | P | installed |
| `echo` | Base | dir+builtin | supported | H | installed; shell case(s) b49 as expected |
| `ed` | Base | dir | supported | P | installed |
| `env` | Base | dir | supported | P | installed |
| `ex` | UP | none | not reviewed | P | mechanical: partial; `ex.c` is the line-mode part of `vi` (userland/base/vi); the package defines only `vi`, no `ex` command |
| `expand` | Base | dir | supported | P | installed |
| `expr` | Base | dir | supported | P | installed |
| `false` | Base | dir+builtin | supported | H | installed; shell case(s) b47 as expected |
| `fc` | UP | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b46 as expected |
| `fg` | UP | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b53 as expected |
| `file` | Base | dir | supported | P | installed |
| `find` | Base | dir | supported | P | installed |
| `fold` | Base | dir | supported | P | installed |
| `fuser` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `gencat` | Base | dir | supported | P | installed |
| `get` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `getconf` | Base | dir | supported | P | installed |
| `getopts` | Base | builtin | supported | H | shell built-in; shell case(s) b38, p14 as expected |
| `gettext` | Base | dir | supported | P | installed |
| `grep` | Base | dir | supported | P | installed |
| `hash` | Base | builtin | supported | H | shell built-in; shell case(s) b44 as expected |
| `head` | Base | dir | supported | P | installed |
| `iconv` | Base | dir | supported | P | installed |
| `id` | Base | dir | supported | P | installed |
| `ipcrm` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `ipcs` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `jobs` | UP | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b53 as expected |
| `join` | Base | dir | supported | P | installed |
| `kill` | XSI | dir+builtin | not reviewed | H | mechanical: supported; installed; shell case(s) b40 as expected |
| `lex` | CD | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `link` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `ln` | Base | dir | supported | P | installed |
| `locale` | Base | dir | supported | P | installed |
| `localedef` | Base | dir | supported | P | installed |
| `logger` | Base | dir | supported | P | installed |
| `logname` | Base | dir | supported | P | installed |
| `lp` | Base | dir | supported | P | installed |
| `ls` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `m4` | Base | dir | supported | P | installed |
| `mailx` | UP | dir | not reviewed | P | mechanical: supported; installed |
| `make` | SD | dir | not reviewed | P | mechanical: supported; installed |
| `man` | UP | dir | not reviewed | P | mechanical: supported; installed |
| `mesg` | Base | dir | supported | P | installed |
| `mkdir` | Base | dir | supported | P | installed |
| `mkfifo` | Base | dir | supported | P | installed |
| `more` | UP | dir | not reviewed | P | mechanical: supported; installed |
| `msgfmt` | Base | dir | supported | P | installed |
| `mv` | Base | dir | supported | P | installed |
| `newgrp` | Base | dir | supported | P | installed |
| `ngettext` | Base | dir | supported | P | installed |
| `nice` | Base | dir | supported | P | installed |
| `nl` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `nm` | SD XSI | dir | not reviewed | O | mechanical: partial; the `getopt` string lacks `-e`, `-f`, `-x` of the standard's synopsis |
| `nohup` | Base | dir | supported | P | installed |
| `od` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `paste` | Base | dir | supported | P | installed |
| `patch` | Base | dir | supported | P | installed |
| `pathchk` | Base | dir | supported | P | installed |
| `pax` | Base | dir | partial | O | the `getopt` string lacks `-H -L -X -b -c -d -i -k -l -n -o -t -u` of the standard's synopsis |
| `pr` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `printf` | Base | dir+builtin | supported | H | installed; shell case(s) b48 as expected |
| `prs` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `ps` | XSI | dir | not reviewed | O | mechanical: partial; the `getopt` string lacks `-t` and `-w` of the standard's synopsis |
| `pwd` | Base | dir+builtin | supported | H | installed; shell case(s) b35 as expected |
| `read` | Base | builtin | supported | H | shell built-in; shell case(s) b36, b37 as expected |
| `readlink` | Base | dir | supported | P | installed |
| `realpath` | Base | dir | supported | P | installed |
| `renice` | Base | dir | supported | P | installed |
| `rm` | Base | dir | supported | P | installed |
| `rmdel` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `rmdir` | Base | dir | supported | P | installed |
| `sact` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `sccs` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `sed` | Base | dir | supported | P | installed |
| `sh` | Base | dir | supported | P | installed |
| `sleep` | Base | dir | supported | P | installed |
| `sort` | Base | dir | supported | P | installed |
| `split` | Base | dir | supported | P | installed |
| `strings` | Base | dir | supported | P | installed |
| `strip` | SD | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `stty` | Base | dir | supported | P | installed |
| `tabs` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `tail` | Base | dir | supported | P | installed |
| `talk` | UP | dir | not reviewed | P | mechanical: supported; installed |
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
| `type` | XSI | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b32 as expected |
| `ulimit` | XSI | builtin | not reviewed | H | mechanical: supported; shell built-in; shell case(s) b45 as expected |
| `umask` | Base | builtin | supported | H | shell built-in; shell case(s) b41, g9 as expected |
| `unalias` | Base | builtin | supported | H | shell built-in; shell case(s) b43 as expected |
| `uname` | Base | dir | supported | P | installed |
| `uncompress` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `unexpand` | Base | dir | supported | P | installed |
| `unget` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `uniq` | Base | dir | supported | P | installed |
| `unlink` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `uucp` | UU | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `uudecode` | Base | dir | supported | P | installed |
| `uuencode` | Base | dir | supported | P | installed |
| `uustat` | UU | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `uux` | UU | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `val` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `vi` | UP | dir | not reviewed | P | mechanical: supported; installed |
| `wait` | Base | builtin | supported | H | shell built-in; shell case(s) b39 as expected |
| `wc` | Base | dir | supported | P | installed |
| `what` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `who` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `write` | Base | dir | supported | P | installed |
| `xargs` | XSI | dir | not reviewed | P | mechanical: supported; installed |
| `xgettext` | CD | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `yacc` | CD | none | not reviewed | P | mechanical: missing; no program or built-in of this name |
| `zcat` | XSI | dir | not reviewed | P | mechanical: supported; installed |

Summary of the 155 utilities: 1 missing, 57 not reviewed, 3 partial, 94 supported.

Programs of `userland/base` that the standard does not list (`ifconfig`, `mount`, `top`, ...) are zedBSD's own and are not part of this comparison.

