POSIX.1-2024 shell command language
==================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Source compared: the shell of [userland/base/sh](../../userland/base/sh) at commit `a8a987eb1a`, against XCU chapter 2 (Shell Command Language) of Issue 8. The six cases that failed there (`;&`, the existence of a literal last component in pathname expansion, `[[.a.]]`, `[[=a=]]`, the `trap` listing in a subshell, and `trap -p` with operands) were fixed and run again at commit `95fc7da147`, where all 211 cases give the expected output or are checked.

## How the rows were produced

The shell sources were built with GCC against the host C library (`-D_GNU_SOURCE`, GNU readline for the line editor) and run with 211 short scripts, one or more per feature of chapter 2, each with an exact expected output derived from the reference page. The depth of these rows is `H`: the behavior was observed by running the shell built for the host. It was not run in a guest, so a difference that comes from zedBSD's C library is not covered. Cases that have no expected output (they only check that the shell does not misbehave) are listed as `checked`.

The `Code` column is `Base` unless the reference page marks the feature; `Base-optional` marks a feature that Issue 8 lists as optional or unspecified, which is reported but does not count as a gap. Every `Base` feature that was run and gave the expected output is `supported`.

## Result

211 cases: 199 match the expected output, none fail, 12 have no expected output (checked).

| Case | Feature | Clause | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- | --- |
| q1 | backslash escapes next character | XCU 2.2.1 | Base | supported | H | output as expected |
| q2 | backslash-newline is a line continuation | XCU 2.2.1 | Base | supported | H | output as expected |
| q3 | single quotes keep everything | XCU 2.2.2 | Base | supported | H | output as expected |
| q4 | double quotes expand dollar | XCU 2.2.3 | Base | supported | H | output as expected |
| q5 | double quotes expand command substitution | XCU 2.2.3 | Base | supported | H | output as expected |
| q6 | backslash in double quotes escapes only $ ` " \ newline | XCU 2.2.3 | Base | supported | H | output as expected |
| q7 | $@ keeps arguments apart | XCU 2.2.3 | Base | supported | H | output as expected |
| q8 | $* joins with first IFS character | XCU 2.2.3 | Base | supported | H | output as expected |
| q9 | dollar-single-quotes (Issue 8) | XCU 2.2.4 | Base | supported | H | output as expected |
| q10 | dollar-single-quotes octal and hex | XCU 2.2.4 | Base | supported | H | output as expected |
| t1 | comment to end of line | XCU 2.3 | Base | supported | H | output as expected |
| t2 | # inside a word is not a comment | XCU 2.3 | Base | supported | H | output as expected |
| t3 | alias substitution | XCU 2.3.1 | Base | supported | H | output as expected |
| r1 | if/elif/else/fi | XCU 2.4 | Base | supported | H | output as expected |
| r2 | ! negates a pipeline | XCU 2.4 | Base | supported | H | output as expected |
| r3 | brace group | XCU 2.4 | Base | supported | H | output as expected |
| r4 | case/esac | XCU 2.4 | Base | supported | H | output as expected |
| r5 | until loop | XCU 2.4 | Base | supported | H | output as expected |
| r6 | while loop | XCU 2.4 | Base | supported | H | output as expected |
| r7 | for loop | XCU 2.4 | Base | supported | H | output as expected |
| r8 | [[ reserved word | XCU 2.4 | Base-optional | supported | H | output as expected |
| p1 | positional parameter beyond 9 with braces | XCU 2.5.1 | Base | supported | H | output as expected |
| p2 | $# counts | XCU 2.5.2 | Base | supported | H | output as expected |
| p3 | $? status | XCU 2.5.2 | Base | supported | H | output as expected |
| p4 | $- lists options | XCU 2.5.2 | Base | supported | H | output as expected |
| p5 | $$ is a number | XCU 2.5.2 | Base | supported | H | output as expected |
| p6 | $! after & | XCU 2.5.2 | Base | supported | H | output as expected |
| p7 | $0 | XCU 2.5.2 | Base | supported | H | output as expected |
| p8 | IFS default splits blank tab newline | XCU 2.5.3 | Base | supported | H | output as expected |
| p9 | LINENO | XCU 2.5.3 | Base | supported | H | output as expected |
| p10 | PPID | XCU 2.5.3 | Base | supported | H | output as expected |
| p11 | PWD set after cd | XCU 2.5.3 | Base | supported | H | output as expected |
| p12 | OLDPWD after cd | XCU 2.5.3 | Base | supported | H | output as expected |
| p13 | PS4 used by xtrace | XCU 2.5.3 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| p14 | OPTIND/OPTARG with getopts | XCU 2.5.3 | Base | supported | H | output as expected |
| p15 | CDPATH | XCU 2.5.3 | Base | supported | H | output as expected |
| e1 | tilde expands to HOME | XCU 2.6.1 | Base | supported | H | output as expected |
| e2 | tilde in assignment after colon | XCU 2.6.1 | Base | supported | H | output as expected |
| e3 | ~user | XCU 2.6.1 | Base | supported | H | output as expected |
| e5 | ${p:-w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e6 | ${p-w} with empty | XCU 2.6.2 | Base | supported | H | output as expected |
| e7 | ${p:=w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e8 | ${p:?w} exits non-interactive shell | XCU 2.6.2 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| e9 | ${p:+w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e10 | ${#p} | XCU 2.6.2 | Base | supported | H | output as expected |
| e11 | ${p%w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e12 | ${p%%w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e13 | ${p#w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e14 | ${p##w} | XCU 2.6.2 | Base | supported | H | output as expected |
| e15 | ${#} and ${#*} | XCU 2.6.2 | Base | supported | H | output as expected |
| e16 | $( ) command substitution | XCU 2.6.3 | Base | supported | H | output as expected |
| e17 | backquote command substitution | XCU 2.6.3 | Base | supported | H | output as expected |
| e18 | nested $( ) with case parentheses | XCU 2.6.3 | Base | supported | H | output as expected |
| e19 | trailing newlines removed | XCU 2.6.3 | Base | supported | H | output as expected |
| e20 | arithmetic + - * / % | XCU 2.6.4 | Base | supported | H | output as expected |
| e21 | arithmetic comparison and logic | XCU 2.6.4 | Base | supported | H | output as expected |
| e22 | arithmetic ternary | XCU 2.6.4 | Base | supported | H | output as expected |
| e23 | arithmetic bit ops and shifts | XCU 2.6.4 | Base | supported | H | output as expected |
| e24 | arithmetic assignment ops | XCU 2.6.4 | Base | supported | H | output as expected |
| e25 | arithmetic with variable names | XCU 2.6.4 | Base | supported | H | output as expected |
| e26 | arithmetic hex and octal | XCU 2.6.4 | Base | supported | H | output as expected |
| e27 | arithmetic unary and comma | XCU 2.6.4 | Base | supported | H | output as expected |
| e28 | arithmetic ++ and -- (optional) | XCU 2.6.4 | Base-optional | supported | H | output as expected |
| e29 | field splitting on IFS | XCU 2.6.5 | Base | supported | H | output as expected |
| e30 | empty IFS no splitting | XCU 2.6.5 | Base | supported | H | output as expected |
| e31 | IFS whitespace collapses, non-whitespace does not | XCU 2.6.5 | Base | supported | H | output as expected |
| e32 | pathname expansion * | XCU 2.6.6 | Base | supported | H | output as expected |
| e33 | pathname expansion [!x] | XCU 2.6.6 | Base | supported | H | output as expected |
| e34 | pathname expansion hides dot files | XCU 2.6.6 | Base | supported | H | output as expected |
| e35 | no match leaves pattern | XCU 2.6.6 | Base | supported | H | output as expected |
| e36 | set -f disables | XCU 2.6.6 | Base | supported | H | output as expected |
| e37 | quote removal | XCU 2.6.7 | Base | supported | H | output as expected |
| d1 | < input | XCU 2.7.1 | Base | supported | H | output as expected |
| d2 | > output | XCU 2.7.2 | Base | supported | H | output as expected |
| d3 | >/ overrides noclobber | XCU 2.7.2 | Base | supported | H | output as expected |
| d4 | noclobber blocks > | XCU 2.7.2 | Base | supported | H | output as expected |
| d5 | >> append | XCU 2.7.3 | Base | supported | H | output as expected |
| d6 | <<EOF here-document with expansion | XCU 2.7.4 | Base | supported | H | output as expected |
| d7 | <<'EOF' quoted delimiter | XCU 2.7.4 | Base | supported | H | output as expected |
| d8 | <<-EOF strips leading tabs | XCU 2.7.4 | Base | supported | H | output as expected |
| d9 | >&2 duplicate output | XCU 2.7.5 | Base | supported | H | output as expected |
| d10 | <&0 duplicate input | XCU 2.7.6 | Base | supported | H | output as expected |
| d11 | <> open for reading and writing | XCU 2.7.7 | Base | supported | H | output as expected |
| d12 | n> with fd number | XCU 2.7 | Base | supported | H | output as expected |
| d13 | exec redirection persists | XCU 2.7 | Base | supported | H | output as expected |
| d15 | here-document containing command substitution | XCU 2.7.4 | Base | supported | H | output as expected |
| s1 | command not found is 127 | XCU 2.8.2 | Base | supported | H | output as expected |
| s2 | not executable is 126 | XCU 2.8.2 | Base | supported | H | output as expected |
| s3 | special built-in error exits non-interactive shell | XCU 2.8.1 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| s4 | redirection error on special built-in | XCU 2.8.1 | Base | supported | H | output as expected |
| s5 | exit status of pipeline is last command | XCU 2.8.2 | Base | supported | H | output as expected |
| s6 | set -o pipefail (Issue 8) | XCU 2.8.2 | Base | supported | H | output as expected |
| c1 | assignment prefix visible to command | XCU 2.9.1 | Base | supported | H | output as expected |
| c2 | assignment prefix does not persist | XCU 2.9.1 | Base | supported | H | output as expected |
| c3 | assignment to special built-in persists | XCU 2.9.1 | Base | supported | H | output as expected |
| c4 | pipeline | XCU 2.9.2 | Base | supported | H | output as expected |
| c5 | AND-OR lists | XCU 2.9.3 | Base | supported | H | output as expected |
| c6 | sequential list with newline and ; | XCU 2.9.3 | Base | supported | H | output as expected |
| c7 | asynchronous list | XCU 2.9.3 | Base | supported | H | output as expected |
| c8 | subshell does not leak variables | XCU 2.9.4 | Base | supported | H | output as expected |
| c9 | subshell does not leak cd | XCU 2.9.4 | Base | supported | H | output as expected |
| c10 | for without in uses positional parameters | XCU 2.9.4 | Base | supported | H | output as expected |
| c11 | case with / patterns | XCU 2.9.4 | Base | supported | H | output as expected |
| c12 | case ;& fallthrough (Issue 8) | XCU 2.9.4 | Base | supported | H | output as expected: an arm ended by `;&` runs the list of the next arm too |
| c13 | case with optional leading ( | XCU 2.9.4 | Base | supported | H | output as expected |
| c14 | while with break | XCU 2.9.4 | Base | supported | H | output as expected |
| c15 | continue in for | XCU 2.9.4 | Base | supported | H | output as expected |
| c16 | break n | XCU 2.9.4 | Base | supported | H | output as expected |
| c17 | function definition and call | XCU 2.9.5 | Base | supported | H | output as expected |
| c18 | function return status | XCU 2.9.5 | Base | supported | H | output as expected |
| c19 | function with positional restore | XCU 2.9.5 | Base | supported | H | output as expected |
| c20 | function redirect on definition | XCU 2.9.5 | Base | supported | H | output as expected |
| c21 | unset -f | XCU 2.9.5 | Base | supported | H | output as expected |
| c22 | compound command redirection | XCU 2.9.4 | Base | supported | H | output as expected |
| c23 | if with compound condition | XCU 2.9.4 | Base | supported | H | output as expected |
| c24 | command search with PATH assignment | XCU 2.9.1 | Base | supported | H | output as expected |
| c25 | command name with slash skips search | XCU 2.9.1 | Base | supported | H | output as expected |
| g1 | trap on EXIT | XCU 2.11 | Base | supported | H | output as expected |
| g2 | trap on signal | XCU 2.11 | Base | supported | H | output as expected |
| g3 | trap '' ignores | XCU 2.11 | Base | supported | H | output as expected |
| g4 | trap - resets | XCU 2.11 | Base | supported | H | output as expected |
| g5 | trap with 0 as EXIT | XCU 2.11 | Base | supported | H | output as expected |
| g6 | exported variable reaches child | XCU 2.12 | Base | supported | H | output as expected |
| g7 | non-exported variable does not | XCU 2.12 | Base | supported | H | output as expected |
| g8 | subshell inherits traps reset | XCU 2.12 | Base | supported | H | output as expected |
| g9 | umask in subshell isolated | XCU 2.12 | Base | supported | H | output as expected |
| m1 | ? matches one | XCU 2.13.1 | Base | supported | H | output as expected |
| m2 | bracket range | XCU 2.13.1 | Base | supported | H | output as expected |
| m3 | bracket negation with ! | XCU 2.13.1 | Base | supported | H | output as expected |
| m4 | bracket class | XCU 2.13.1 | Base | supported | H | output as expected |
| m5 | bracket ] first | XCU 2.13.1 | Base | supported | H | output as expected |
| m6 | backslash in pattern | XCU 2.13.1 | Base | supported | H | output as expected |
| m7 | quoted pattern is literal | XCU 2.13.1 | Base | supported | H | output as expected |
| m8 | slash not matched by * | XCU 2.13.2 | Base | supported | H | output as expected: a last component with no pattern character is looked up, so `*/f` gives only the paths that exist |
| m9 | collating symbol [[.a.]] | XCU 2.13.1 | Base | supported | H | output as expected. The shell now hands the bracket expression to `fnmatch` (see [the note after the table](#pattern-matching-and-collation)): `[.x.]` of one character is that character and may end a range, `[.ch.]` of several characters is a collating element of the locale, which is taken as one unit. |
| m10 | equivalence class [[=a=]] | XCU 2.13.1 | Base | supported | H | output as expected. `[=a=]` stands for every character that has the weight of `a` at the first level of the locale in use (in the `C` locale, `a` alone); a multi-character `[=ch=]` is a collating element, and a name that is none matches nothing |
| b1 | break outside loop is not fatal | XCU 2.14.1 | Base | supported | H | output as expected |
| b2 | : colon | XCU 2.14.2 | Base | supported | H | output as expected |
| b3 | continue | XCU 2.14.3 | Base | supported | H | output as expected |
| b4 | . dot | XCU 2.14.4 | Base | supported | H | output as expected |
| b5 | . dot with arguments (XSI-like in Issue 8) | XCU 2.14.4 | Base | supported | H | output as expected |
| b6 | eval | XCU 2.14.5 | Base | supported | H | output as expected |
| b7 | exec replaces shell | XCU 2.14.6 | Base | supported | H | output as expected |
| b8 | exit status | XCU 2.14.7 | Base | supported | H | output as expected |
| b9 | export -p | XCU 2.14.8 | Base | supported | H | output as expected |
| b10 | readonly | XCU 2.14.9 | Base | supported | H | output as expected |
| b11 | readonly assignment failure is an error | XCU 2.14.9 | Base | supported | H | output as expected |
| b12 | return from dot script | XCU 2.14.10 | Base | supported | H | output as expected |
| b13 | set -- sets parameters | XCU 2.14.11 | Base | supported | H | output as expected |
| b14 | set -o lists options | XCU 2.14.11 | Base | supported | H | output as expected |
| b15 | set -e | XCU 2.14.11 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b16 | set -u | XCU 2.14.11 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b17 | set -n (noexec) | XCU 2.14.11 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b18 | set -v | XCU 2.14.11 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b19 | set -a (allexport) | XCU 2.14.11 | Base | supported | H | output as expected |
| b20 | set -C | XCU 2.14.11 | Base | supported | H | output as expected |
| b21 | set -f | XCU 2.14.11 | Base | supported | H | output as expected |
| b22 | set -x output to stderr | XCU 2.14.11 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b23 | set +o prints restore commands | XCU 2.14.11 | Base | supported | H | output as expected |
| b24 | shift | XCU 2.14.12 | Base | supported | H | output as expected |
| b25 | shift n | XCU 2.14.12 | Base | supported | H | output as expected |
| b26 | times prints two lines | XCU 2.14.13 | Base | supported | H | output as expected |
| b27 | trap with no args lists | XCU 2.14.14 | Base | supported | H | output as expected: in a subshell that has set no trap, `trap` lists the traps of the parent, so `save=$(trap)` and `trap \| cat` work |
| b28 | trap -p (Issue 8) | XCU 2.14.14 | Base | supported | H | output as expected: `trap -p` lists every condition (a default one as `-`), and `trap -p INT` the named ones |
| b29 | unset variable | XCU 2.14.15 | Base | supported | H | output as expected |
| b30 | unset -v | XCU 2.14.15 | Base | supported | H | output as expected |
| b31 | command -v finds built-in | XCU 2.14 | Base | supported | H | output as expected |
| b32 | type | XCU 2.14 | Base | supported | H | output as expected |
| b33 | cd - | XCU 2.14 | Base | supported | H | output as expected |
| b34 | cd -P and -L | XCU 2.14 | Base | supported | H | output as expected |
| b35 | pwd -P | XCU 2.14 | Base | supported | H | output as expected |
| b36 | read | XCU 2.14 | Base | supported | H | output as expected |
| b37 | read -r keeps backslash | XCU 2.14 | Base | supported | H | output as expected |
| b38 | getopts | XCU 2.14 | Base | supported | H | output as expected |
| b39 | wait returns status | XCU 2.14 | Base | supported | H | output as expected |
| b40 | kill -l | XCU 2.14 | Base | supported | H | output as expected |
| b41 | umask symbolic | XCU 2.14 | Base | supported | H | output as expected |
| b42 | alias listing | XCU 2.14 | Base | supported | H | output as expected |
| b43 | unalias | XCU 2.14 | Base | supported | H | output as expected |
| b44 | hash | XCU 2.14 | Base | supported | H | output as expected |
| b45 | ulimit -n | XCU 2.14 | Base | supported | H | output as expected |
| b46 | fc -l | XCU 2.14 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b47 | true/false | XCU 2.14 | Base | supported | H | output as expected |
| b48 | printf %s %d %b | XCU 2.14 | Base | supported | H | output as expected |
| b49 | echo -n is unspecified; no crash | XCU 2.14 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b50 | test -e / -f / -d | XCU 2.14 | Base | supported | H | output as expected |
| b51 | test string and integer ops | XCU 2.14 | Base | supported | H | output as expected |
| b52 | test with ( ) ! -a -o (obsolescent) | XCU 2.14 | Base | supported | H | output as expected |
| b53 | jobs / fg / bg exist | XCU 2.14 | Base | supported | H | output as expected |
| b54 | local is not required; set -o allexport name | XCU 2.14 | Base | supported | H | output as expected |
| b55 | export with no assignment marks | XCU 2.14 | Base | supported | H | output as expected |
| b56 | readonly -p | XCU 2.14 | Base | supported | H | output as expected |
| b57 | dot searches PATH | XCU 2.14 | Base | supported | H | output as expected |
| b58 | eval empty | XCU 2.14 | Base | supported | H | output as expected |
| b59 | exec with no command applies redirections | XCU 2.14 | Base | supported | H | output as expected |
| b60 | set -- | XCU 2.14 | Base | supported | H | output as expected |
| b61 | break/continue arg 0 is an error | XCU 2.14 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b62 | return outside function | XCU 2.14 | Base | supported | H | checked: no misbehavior (output is not asserted) |
| b63 | inline function with here-doc | XCU 2.14 | Base | supported | H | output as expected |
| b64 | background job status | XCU 2.9.3 | Base | supported | H | output as expected |
| b65 | multiple & lists | XCU 2.9.3 | Base | supported | H | output as expected |
| b66 | environment for command with = in arg | XCU 2.9.1 | Base | supported | H | output as expected |
| b67 | newline inside quotes | XCU 2.3 | Base | supported | H | output as expected |
| b68 | recursive function | XCU 2.9.5 | Base | supported | H | output as expected |
| b69 | ${x:-} nested quoting | XCU 2.6.2 | Base | supported | H | output as expected |
| b70 | ${#x} in multibyte (C locale) | XCU 2.6.2 | Base | supported | H | output as expected |
| b71 | $@ expands to nothing when empty | XCU 2.5.2 | Base | supported | H | output as expected |
| b72 | ENV file for interactive shells is not read by -c | XCU 2.5.3 | UP | supported | H | output as expected |
| b73 | PS1 default for non-root is $  | XCU 2.5.3 | Base | supported | H | output as expected |
| b74 | ${x%%pattern} with bracket | XCU 2.6.2 | Base | supported | H | output as expected |
| b75 | command substitution in subshell environment | XCU 2.12 | Base | supported | H | output as expected |

## Pattern matching and collation

The rows above (m1 to m10, e32 to e34, b74) were run when the shell used the host's `fnmatch`. Since then the shell's patterns and its sorting follow the locale in use, and these parts of the code were read and run in host tests with the C library of the tree (not on a target machine):

- **Locale at start and after a change.** `main` of the shell calls `setlocale(LC_ALL, "")` from the environment it starts with; with none of `LC_ALL`, the `LC_*` of a category and `LANG` set and not empty, that is `C.UTF-8`. Each later change of `LANG` or `LC_*` (an assignment, `unset`, `local`, or the temporary assignment before a builtin or function) selects the categories again from the shell's variables, in the same order and with the same default (`locale_changed` in `main.c`); a name that cannot be selected leaves all categories in `C`. The lexical analysis does not depend on the locale (blanks, operators, quoting and names are compared byte by byte), so a change of `LC_CTYPE` does not affect how later commands are read (XCU 2.5.3).
- **Bracket expressions.** `glob.c` finds where a bracket expression ends and asks `fnmatch` (src/libc/fnmatch.c) whether the start of the name is in it; a quoted character and a leading `^` are escaped first, so that only `!` negates. A bracket that names a collating symbol or an equivalence class is tried against the first characters of the name (at most 32) and the longest start that matches is taken, so `[[.ch.]]` takes the two characters `ch` of a locale that has that element. Only that longest start is used: if the rest of the pattern then fails, the shell does not try a shorter start (`[[.ch.]c]h` does not match `ch`, although `c` then `h` would). The standard leaves this case open.
- **Ranges and classes.** A range is by code point, not by the collating sequence. `[:alpha:]` and the other classes are made through `wctype` and `iswctype` of the locale, so a character beyond ASCII is in a class when the locale puts it there, and a class the locale defines with `charclass` works.
- **`?`, `*` and ordinary characters.** These are characters, not bytes (XCU 2.14.1): `?` takes one character of the name (`?` against `á` in a UTF-8 locale matches; `??` does not), `*` goes on one character at a time, and an ordinary character matches only the character of the name with the same bytes. A byte that is no character in the locale is a unit of its own, as in `fnmatch`. In the `C` locale a byte is a character. `${x%p}`, `${x%%p}`, `${x#p}`, `${x##p}` (and the bash `${x/p/s}` forms) cut a value only between characters, so `x=aé; echo "${x%?}"` prints `a`. The characters are those of the shell's current locale, and `${#x}` and `${x:offset:length}` count the same characters (`sh_character_length` in `glob.c`).
- **Order of pathname expansion.** The matches of one field are sorted with `strcoll` (XCU 2.14.3); in the `C` locale that is the byte order.
- **Other uses of the collating sequence.** The `<` and `>` of `test` and `[` (the shell's built-in and `/bin/test` share one source) use `strcoll`, as does the order of the names that `set` prints; `=` and `!=` compare bytes.

## What was not examined

Interactive features and job control (`set -m`, `fg`, `bg`, `jobs` behavior on a terminal), the exact formats of `set -o`, `alias`, `readonly -p` and `export -p` listings, `PS1` and `PS2` expansion, history and `fc` editing, the shell grammar rules of clause 2.10 in unusual combinations, the full set of word-expansion error cases, locale-dependent behavior of `LC_*` and `NLSPATH`, and the asynchronous-list rules for signals and standard input. The other built-in utilities that the shell must provide are in [utilities.md](utilities.md).

