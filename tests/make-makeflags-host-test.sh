#!/bin/sh
# Host test of the options a makefile adds to MAKEFLAGS (MAKEFLAGS += -r),
# which work in the make that reads it too, and of those of the command line
# that a recursive make inherits through it, whatever the makefile sets it to;
# and of its two parts, MFLAGS and MAKEOVERRIDES, for the recipes and for
# $(shell).  Also of which variables the environment of a recipe has, of -B,
# and of the goals of the command line, which -j makes at the same time.
#
#   sh tests/make-makeflags-host-test.sh [WORKDIR]
#
# Builds make for the host from this tree under ASan and UBSan and runs small
# makefiles in WORKDIR (default: a new directory under build/tmp, whose path
# is printed).  Nothing is removed.  The host's glob_t has callbacks typed
# differently from zedBSD's, so that warning is not an error here.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-makeflags.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS
unset MAKEFLAGS MFLAGS MAKELEVEL

# A compiler without the sanitizers builds make as it is.
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"
echo 'int main(void) { return 0; }' >"$WORK/probe.c"
$CC $SANITIZE "$WORK/probe.c" -o "$WORK/probe" >"$WORK/probe.log" 2>&1 &&
    "$WORK/probe" >>"$WORK/probe.log" 2>&1 || {
	echo "NOTE: $CC has no ASan and UBSan here: make is built without them"
	SANITIZE=
}
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Wno-incompatible-pointer-types $SANITIZE \
    "$ROOT"/userland/base/make/*.c -o "$WORK/make" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
MAKE=$WORK/make
# A build without the sanitizers, optimized: its allocator hands out an
# address that was freed again, which the sanitizers' does not.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-pointer-types \
    "$ROOT"/userland/base/make/*.c -o "$WORK/make-plain" >"$WORK/build-plain.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build-plain.log"
	exit 1
}
# The makefiles below have the CC that is built in, not the one of this test.
unset CC

FAILED=0
# expect NAME DIR EXPECTED ARGS...: runs make in DIR; PASS when what it
# writes (stdout and stderr) is EXPECTED.
expect() {
	name=$1
	dir=$2
	want=$3
	shift 3
	expect_with "$name" "$dir" "$want" "$MAKE" "$@"
}

# expect_with NAME DIR EXPECTED ARGS...: the same with the arguments of env:
# variables of the environment, then make and its own arguments.
expect_with() {
	name=$1
	dir=$2
	want=$3
	shift 3
	got=$(cd "$dir" && env "$@" 2>&1)
	if [ "$got" = "$want" ]; then
		echo "PASS: $name"
	else
		echo "FAIL: $name"
		echo "  expected:"
		printf '%s\n' "$want" | sed 's/^/    /'
		echo "  got:"
		printf '%s\n' "$got" | sed 's/^/    /'
		FAILED=1
	fi
}

# makefile NAME: a new directory D with the makefile of standard input.
makefile() {
	D=$WORK/$1
	mkdir -p "$D"
	cat >"$D/Makefile"
}

# -r: the built-in rules are gone; the makefile's own suffix rules stay.
makefile rules <<'EOF'
MAKEFLAGS += -r
.SUFFIXES: .in .out
.in.out:
	@echo "own $@ [$(CC)]"
all: x.out x.o
EOF
: >"$D/x.c"
: >"$D/x.in"
expect "-r: a built-in rule" "$D" \
"make: *** No rule to make target 'x.o'.  Stop." x.o
expect "-r: a rule of the makefile" "$D" "own x.out [cc]" x.out
expect "-r: with a variable on the command line" "$D" "own x.out [a]" CC=a x.out

# -R: the built-in variables are empty, and the rules are gone with them.
makefile variables <<'EOF'
MAKEFLAGS += -R
AR = myar
all: ; @echo "[$(CC)] [$(AR)] [$(SHELL)]"
EOF
: >"$D/x.c"
expect "-R: variables" "$D" "[] [myar] [/bin/sh]"
expect "-R: an environment or command line value stays" "$D" \
"[a] [myar] [/bin/sh]" CC=a
expect "-R: rules" "$D" "make: *** No rule to make target 'x.o'.  Stop." x.o

# The options that say how recipes run.
makefile silent <<'EOF'
MAKEFLAGS += -s
all:
	echo hi
EOF
expect "-s" "$D" "hi"
makefile dry <<'EOF'
MAKEFLAGS += -n
all:
	touch made
EOF
expect "-n" "$D" "touch made"
if [ -e "$D/made" ]; then
	echo "FAIL: -n ran the recipe"
	FAILED=1
fi
makefile keep <<'EOF'
MAKEFLAGS += -k
all: a b
a: ; @false
b: ; @echo b
EOF
expect "-k" "$D" "make: *** [Makefile:3: a] Error 1
b
make: Target 'all' not remade because of errors."
makefile directory <<'EOF'
MAKEFLAGS += --no-print-directory
all: ; @echo hi
EOF
expect "--no-print-directory" "$D" "hi" -C .

# -j: two recipes that need each other run at once; a number on the
# command line wins.
makefile jobs <<'EOF'
MAKEFLAGS += -j2
all: a b
a: ; @sleep 0.4; echo a
b: ; @echo b
EOF
expect "-j" "$D" "b
a"
expect "-j: the command line's wins" "$D" "a
b" -j1

# most NAME DIR EXPECTED ARGS...: runs make in DIR on par.mk, whose recipes
# count how many of them run at once; PASS when the largest is EXPECTED.
most() {
	name=$1
	dir=$2
	want=$3
	shift 3
	mkdir -p "$dir/run" "$dir/done"
	: >"$dir/count"
	log=$(cd "$dir" && "$MAKE" "$@" 2>&1)
	got=$(sort -n "$dir/count" | tail -n 1)
	if [ "$got" = "$want" ]; then
		echo "PASS: $name"
	else
		echo "FAIL: $name: $got at once, not $want"
		printf '%s\n' "$log" | sed 's/^/    /'
		FAILED=1
	fi
}

# parallel: makes par.mk in D, of six recipes that take a while.
parallel() {
	cat >"$D/par.mk" <<'EOF'
all: 1 2 3 4 5 6
1 2 3 4 5 6:
	@mkdir run/$(S)$@; ls run | wc -l | tr -d ' ' >>count; sleep 0.4; mv run/$(S)$@ done/$(S)$@.$$$$
EOF
}

# The count of -j may be the next word: it is not a -j without a limit, in
# this make and in one that inherits MAKEFLAGS.
for words in "-j 2" "--jobs 2" "-j2"; do
	makefile "count$(echo "$words" | tr -d ' ')" <<EOF
MAKEFLAGS += $words
include par.mk
EOF
	parallel
	most "$words: this make" "$D" 2
	parallel
	MAKEFLAGS=$words
	export MAKEFLAGS
	most "$words: inherited" "$D" 2 -f par.mk
	unset MAKEFLAGS
done

# Two recursive makes share the jobs, also with a variable in MAKEFLAGS.
makefile share <<'EOF'
MAKEFLAGS += -j3
all: a b
a b: ; @$(MAKE) -f par.mk S=$@
EOF
parallel
most "-j: shared by recursive makes" "$D" 3
most "-j: shared, with a variable on the command line" "$D" 3 A=1

# A recursive make gets the number of -j as it was given, and so does the
# one it runs; it is not a number of jobs for each of them.
makefile number <<'EOF'
all: ; @$(MAKE) -f sub.mk
EOF
parallel
printf 'all: ; @echo "$(filter -j%%,$(MAKEFLAGS))"; $(MAKE) -f sub2.mk\n' \
    >"$D/sub.mk"
printf 'all: ; @echo "$(filter -j%%,$(MAKEFLAGS))"; $(MAKE) -f par.mk\n' \
    >"$D/sub2.mk"
mkdir -p "$D/run" "$D/done"
expect "-j: the number in recursive makes" "$D" "-j3
-j3" --no-print-directory -j3
most "-j: the number holds for them together" "$D" 4 --no-print-directory -j4

# A wrong count, an option without its value, and a -C and a -f are
# skipped, here and in a recursive make.
for words in -j0 -jx "-j 2x" --jobs=0 -I -C -f --include-dir "-C sub" \
    "-f no.mk"; do
	makefile "wrong$(echo "$words" | tr -d ' ')" <<EOF
MAKEFLAGS += --no-print-directory $words
all: ; @echo top; \$(MAKE) -f sub.mk
EOF
	mkdir -p "$D/sub"
	echo 'all: ; @echo sub' >"$D/sub.mk"
	expect "skipped: $words" "$D" "top
sub"
done

# The directory of -I may be the next word, which is then no variable.
makefile nextword <<'EOF'
MAKEFLAGS += --no-print-directory -I d=1
all: ; @echo "top [$(d)]"; $(MAKE) -f sub.mk
EOF
mkdir -p "$D/d=1"
echo 'F = found' >"$D/d=1/found.mk"
printf 'include found.mk\nall: ; @echo "$(F) [$(d)]"\n' >"$D/sub.mk"
expect "-I with its directory in the next word" "$D" "top []
found []"

# A variable of the command line that refers to another is one word of
# MAKEFLAGS: what it expands to has no options for make.
makefile refer <<'EOF'
BASE = -O2 -nostdlib -static
all: ; @echo "[$(LDFLAGS)]"
EOF
expect "a reference in a variable: letters" "$D" \
"[-O2 -nostdlib -static]" 'LDFLAGS=$(BASE)'
makefile refer2 <<'EOF'
BASE = -O2 -I inc
all: ; @echo "[$(CFLAGS)]"
EOF
expect "a reference in a variable: a value" "$D" "[-O2 -I inc]" \
    'CFLAGS=$(BASE)'
makefile recursive <<'EOF'
MAKEFLAGS = $(QUIET)
QUIET = -s
all:
	echo hi
EOF
expect "a recursive MAKEFLAGS" "$D" "hi"

# Letters make does not have do not hide the ones after them; the value of
# an option it does not have is no letters.
makefile letters <<'EOF'
all: ; @echo ran
EOF
for words in Bn nB -Bn; do
	MAKEFLAGS=$words
	export MAKEFLAGS
	expect "letters: $words" "$D" "echo ran"
done
MAKEFLAGS=-Oline-target
expect "letters: a value" "$D" "ran"
unset MAKEFLAGS

# Letters that a makefile adds come after the options and the variables of the
# command line, and count as they do without one: here, for a recipe and for
# $(shell).
makefile lettersadded <<'EOF'
MAKEFLAGS += rR
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @echo "[$(CC)]"; $(MAKE) --no-print-directory -f sub.mk
EOF
echo 'all: ; @echo "sub [$(MAKEFLAGS)] ($(CC)) <$(A)>"' >"$D/sub.mk"
expect "letters: added" "$D" "sub [rR --no-print-directory] () <>
[]
sub [rR --no-print-directory] () <>"
expect "letters: added, with a variable on the command line" "$D" \
"sub [rR --no-print-directory -- A=1] () <1>
[]
sub [rR --no-print-directory -- A=1] () <1>" A=1
expect "letters: added, after an option and a variable" "$D" \
"sub [krR --no-print-directory -- A=1] () <1>
[]
sub [krR --no-print-directory -- A=1] () <1>" -k A=1
makefile lettersposix <<'EOF'
.POSIX:
MAKEFLAGS += rR
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @$(MAKE) --no-print-directory -f sub.mk
EOF
echo 'all: ; @echo "sub ($(CC)) <$(A)>"' >"$D/sub.mk"
expect "letters: added, with .POSIX" "$D" "sub () <1>
sub () <1>" A=1
makefile lettersjobs <<'EOF'
MAKEFLAGS += rR
all: ; @echo "[$(CC)] $(filter -j%,$(MAKEFLAGS))"
EOF
expect "letters: added, after -j" "$D" "[] -j2" -j2
makefile letterscount <<'EOF'
MAKEFLAGS += j 3
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @:
EOF
echo 'all: ; @echo "$(filter -j%,$(MAKEFLAGS))"' >"$D/sub.mk"
expect "letters: a count in the next word" "$D" "-j3" A=1

# Any other word is skipped, like the rest of a value whose blank has no
# backslash: the recipe still runs, and is still shown.
makefile lettersplain <<'EOF'
all:
	echo ran
EOF
for words in "C=hello test" "C=run in" "C=run tests"; do
	expect_with "letters: none in the environment's $words" \
	    "$WORK/lettersplain" "echo ran
ran" MAKEFLAGS="$words" "$MAKE"
	makefile "word$(echo "$words" | tr -d ' =')" <<EOF
MAKEFLAGS += $words
\$(info \$(shell \$(MAKE) --no-print-directory -f sub.mk))
all:
	echo ran
	@\$(MAKE) --no-print-directory -f sub.mk
EOF
	echo 'all: ; @echo "[$(firstword -$(MAKEFLAGS))] $(C)"' >"$D/sub.mk"
	value=${words%% *}
	expect "letters: none in $words" "$D" "[-] ${value#C=}
echo ran
ran
[-] ${value#C=}"
	expect "letters: none in $words, with a variable" "$D" "[-] ${value#C=}
echo ran
ran
[-] ${value#C=}" A=1
done
expect_with "letters: after an option and its value" "$WORK/letters" \
    "ran" MAKEFLAGS="-I d=1 n" "$MAKE"

# Options of other makes are skipped, here and in a recursive make, and a
# variable is only for the latter.
makefile unknown <<'EOF'
MAKEFLAGS += --warn-undefined-variables --output-sync=target -Otarget
MAKEFLAGS += B=2 --no-print-directory
all: ; @echo "[$(B)]"; $(MAKE) -f sub.mk
EOF
printf 'all: ; @echo "sub [$(B)]"\n' >"$D/sub.mk"
expect "options make does not have" "$D" "[]
sub [2]"

# A value that goes on in the last word of the one make wrote, without a
# blank, is a new one: the make that $(shell) runs gets the longer word.
makefile glued <<'EOF'
MAKEFLAGS := $(MAKEFLAGS)2
$(info $(shell $(MAKE) -f sub.mk))
all: ; @:
EOF
echo 'all: ; @echo "$(A)"' >"$D/sub.mk"
expect "a value added to without a blank, for \$(shell)" "$D" "12" \
    --no-print-directory A=1

# -I, -w and --no-print-directory reach a recursive make, also one more
# level down.
makefile inherit <<'EOF'
all: ; @$(MAKE) -f sub.mk
EOF
mkdir -p "$D/in c" "$D/other"
printf 'include found.mk\nall: ; @$(MAKE) -f sub2.mk\n' >"$D/sub.mk"
printf 'include found.mk other.mk\nall: ; @echo "$(F) $(O) [$(MAKEFLAGS)]"\n' \
    >"$D/sub2.mk"
echo 'F = found' >"$D/in c/found.mk"
echo 'O = other' >"$D/other/other.mk"
expect "inherited: -I and --no-print-directory" "$D" \
"found other [ -Iin\\ c -Iother --no-print-directory -- A=1]" \
    --no-print-directory -I "in c" -Iother -Iother A=1
makefile inheritw <<'EOF'
all: ; @echo "$(MAKEFLAGS)"
EOF
expect "inherited: -w" "$D" "make: Entering directory '$(cd "$D" && pwd -P)'
kw
make: Leaving directory '$(cd "$D" && pwd -P)'" -w -k

# What the command line said stays for a recursive make when a makefile sets
# MAKEFLAGS: the options, -I, the jobs and the variables; what the makefile
# put there comes with it, but a variable of the same name does not.
printf 'all: ; @echo "[$(MAKEFLAGS)] $(A) $(B)"\n' >"$WORK/show.mk"
replaced() {
	makefile "$1"
	cp "$WORK/show.mk" "$D/sub.mk"
}
replaced replaced <<'EOF'
MAKEFLAGS =
all: ; @$(MAKE) -f sub.mk
EOF
expect "replaced: empty" "$D" "[k --no-print-directory -- A=1] 1 " \
    --no-print-directory -k A=1
expect "replaced: a value with a blank" "$D" \
"[ -Iin\\ c --no-print-directory -- A=1\\ 2] 1 2 " \
    --no-print-directory -I "in c" "A=1 2"
replaced replacedmore <<'EOF'
MAKEFLAGS := -r A=3 B=2 -S -w
all: ; @$(MAKE) -f sub.mk
EOF
expect "replaced: with other options and variables" "$D" \
"[kr --no-print-directory -- A=1 B=2] 1 2" \
    --no-print-directory -k A=1
replaced replacedjobs <<'EOF'
MAKEFLAGS =
all: ; +@echo "$(filter -j%,$(MAKEFLAGS))"; $(MAKE) -f sub.mk | sed 's/-j.*auth=.*--/jobserver --/'
EOF
expect "replaced: with -j" "$D" "-j3
[k jobserver -- A=1] 1 " --no-print-directory -k -j3 A=1

# MAKEOVERRIDES has the variables of the command line, those that came
# through MAKEFLAGS too, once each and as words of MAKEFLAGS; MFLAGS has the
# options with their dash.
cat >"$WORK/parts.mk" <<'EOF'
$(info $(MAKELEVEL) [$(MAKEOVERRIDES)] [$(MFLAGS)])
all: ; @$(if $(filter 2,$(MAKELEVEL)),:,$(MAKE) $(M$(MAKELEVEL)) -f $(firstword $(MAKEFILE_LIST)))
EOF
expect "MAKEOVERRIDES: emptied by the command line" "$WORK" "0 [] [--no-print-directory]
1 [] [--no-print-directory]
2 [B=2] [-k --no-print-directory]" \
    --no-print-directory -f parts.mk M1="-k B=2" MAKEOVERRIDES=
expect "MAKEOVERRIDES and MFLAGS: in recursive makes" "$WORK" \
"0 [A=1 M1=-k\\ B=2] [-s --no-print-directory]
1 [A=1 M1=-k\\ B=2] [-s --no-print-directory]
2 [A=1 M1=-k\\ B=2 B=2] [-ks --no-print-directory]" \
    --no-print-directory -s -f parts.mk A=1 M1="-k B=2"
makefile mflagsempty <<'EOF'
all: ; @echo "[$(MFLAGS)]"
EOF
expect "MFLAGS: empty" "$D" "[]" A=1

# MAKEFILE_LIST has the makefiles this make read, not those of the make above
# whose list an export without a name put into the environment.
makefile list <<'EOF'
export
$(info $(MAKELEVEL) [$(MAKEFILE_LIST)] [$(firstword $(MAKEFILE_LIST))])
include part.mk
all: ; @echo "[$$MAKEFILE_LIST]"; $(if $(filter 2,$(MAKELEVEL)),:,$(MAKE) -f sub.mk)
EOF
: >"$D/part.mk"
cat >"$D/sub.mk" <<'EOF'
$(info $(MAKELEVEL) [$(MAKEFILE_LIST)])
include part.mk
all: ; @echo "[$$MAKEFILE_LIST]"; $(if $(filter 2,$(MAKELEVEL)),:,$(MAKE) -f sub.mk)
EOF
expect "MAKEFILE_LIST: in recursive makes" "$D" \
"0 [Makefile] [Makefile]
[Makefile part.mk]
1 [sub.mk]
[sub.mk part.mk]
2 [sub.mk]
[sub.mk part.mk]" --no-print-directory
expect_with "MAKEFILE_LIST: of the environment" "$D" \
"2 [sub.mk]
[sub.mk part.mk]" MAKELEVEL=2 MAKEFILE_LIST=above.mk "$MAKE" --no-print-directory -f sub.mk
expect_with "MAKEFILE_LIST: of the environment, with -e" "$D" \
"2 [sub.mk]
[sub.mk part.mk]" MAKELEVEL=2 MAKEFILE_LIST=above.mk "$MAKE" --no-print-directory -e -f sub.mk

# What an export without a name hands on of the variables make itself sets.
makefile exportall <<'EOF'
export
MINE = 1
all: ; @for n in CURDIR MAKEFILE_LIST MAKEOVERRIDES MFLAGS MINE MAKE MAKECMDGOALS CC; do env | grep "^$$n=" | sed 's/=.*//'; done
EOF
expect "export: without a name" "$D" "CURDIR
MAKEFILE_LIST
MAKEOVERRIDES
MFLAGS
MINE" --no-print-directory

# A blank, a backslash, a quote and a $ in a value: MAKEOVERRIDES is a text
# that the shell can have in quotes, and a recursive make reads it back.
makefile words <<'EOF'
all:
	@printf '%s\n' '$(subst ','\'',$(MAKEOVERRIDES))'
	@$(MAKE) -f sub.mk
EOF
printf 'all:\n\t@printf "%%s\\n" "$$A" "$$B" "$$C" "$$D"\n' >"$D/sub.mk"
expect "MAKEOVERRIDES: blanks, quotes and \$" "$D" \
"A=1\\ 2 B=\$(A)x C='q'\\ \"d\"\\ \\\\b D=a\$\$b
1 2
1 2x
'q' \"d\" \\b
a\$b" --no-print-directory 'A=1 2' 'B=$(A)x' "C='q' \"d\" \\b" 'D=a$$b'

# What a makefile does to MAKEOVERRIDES says which variables a recursive
# make has as its command line's; the others are in its environment, which
# its makefile beats.  With .POSIX it says nothing.
overrides() {
	makefile "$1"
	printf 'A = file\nB = file\nC = file\nall: ; @echo "[$(MAKEFLAGS)] $(A) $(B) $(C)"\n' \
	    >"$D/sub.mk"
}
overrides overempty <<'EOF'
MAKEOVERRIDES =
all: ; @echo "[$(MAKEOVERRIDES)] $(A)"; $(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: emptied" "$D" "[] 1
[ --no-print-directory] file file file" --no-print-directory A=1 B=2
overrides overfilter <<'EOF'
MAKEOVERRIDES := $(filter-out A=%,$(MAKEOVERRIDES)) C=3 -k no
MAKEFLAGS += D=4
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: changed" "$D" \
"[ --no-print-directory -- B=2 C=3 D=4] file 2 3" --no-print-directory A=1 B=2
overrides overappend <<'EOF'
MAKEOVERRIDES += C=$(X)
X = 3
all: ; @$(MAKE) -f sub.mk
MAKEOVERRIDES += B=$(X)\ $(X)
EOF
expect "MAKEOVERRIDES: added to" "$D" \
"[ --no-print-directory -- A=1 C= B=3\\ 3] 1 3 3 " --no-print-directory A=1
overrides overposix <<'EOF'
.POSIX:
MAKEOVERRIDES =
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: emptied with .POSIX" "$D" \
"[ --no-print-directory -- A=1] 1 file file" --no-print-directory A=1

# A $(shell) or a != run while the makefiles are read gets the variables of
# MAKEOVERRIDES as it is then, as a recipe's recursive make does later;
# MAKEFLAGS itself is not changed by it.
shelloverrides() {
	makefile "$1"
	printf 'all: ; @echo "[$(MAKEFLAGS)] $(origin A) $(A) ($(origin C): $(C))"\n' \
	    >"$D/sub.mk"
}
shelloverrides shellempty <<'EOF'
MAKEOVERRIDES =
$(info $(shell $(MAKE) -f sub.mk))
B != $(MAKE) -f sub.mk
$(info $(B))
$(info [$(MAKEFLAGS)])
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: emptied, for \$(shell) and !=" "$D" \
"[ --no-print-directory] environment 1 (undefined: )
[ --no-print-directory] environment 1 (undefined: )
[ --no-print-directory -- A=1]
[ --no-print-directory] environment 1 (undefined: )" --no-print-directory A=1
shelloverrides shelladded <<'EOF'
MAKEOVERRIDES += C=3
$(info $(shell $(MAKE) -f sub.mk))
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: added to, for \$(shell)" "$D" \
"[ --no-print-directory -- A=1 C=3] command line 1 (command line: 3)
[ --no-print-directory -- A=1 C=3] command line 1 (command line: 3)" \
    --no-print-directory A=1
shelloverrides shelloptions <<'EOF'
MAKEFLAGS += -k
MAKEOVERRIDES =
$(info $(shell $(MAKE) -f sub.mk))
$(info [$(MAKEFLAGS)])
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: emptied, with an option added to MAKEFLAGS" "$D" \
"[k --no-print-directory] environment 1 (undefined: )
[ --no-print-directory -- A=1 -k]
[k --no-print-directory] environment 1 (undefined: )" --no-print-directory A=1
shelloverrides shellposix <<'EOF'
.POSIX:
MAKEOVERRIDES =
$(info $(shell $(MAKE) -f sub.mk))
all: ; @:
EOF
expect "MAKEOVERRIDES: emptied with .POSIX, for \$(shell)" "$D" \
"[ --no-print-directory -- A=1] command line 1 (undefined: )" \
    --no-print-directory A=1

# Letters without a dash that a makefile adds are still read with them.
makefile shellletters <<'EOF'
MAKEFLAGS += rR
MAKEOVERRIDES += C=3
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @$(MAKE) --no-print-directory -f sub.mk
EOF
printf 'all: ; @echo "[$(MAKEFLAGS)] ($(CC)) $(C)"\n' >"$D/sub.mk"
expect "MAKEOVERRIDES: added to, with letters added to MAKEFLAGS" "$D" \
"[rR --no-print-directory -- C=3] () 3
[rR --no-print-directory -- C=3] () 3"
expect "MAKEOVERRIDES: the same, with a variable on the command line" "$D" \
"[rR --no-print-directory -- A=1 C=3] () 3
[rR --no-print-directory -- A=1 C=3] () 3" A=1

# A variable that a makefile adds to both has its value of MAKEFLAGS, unless
# make was started with one of that name: then what MAKEFLAGS adds does not
# count.  The value of an option is no variable, and one without its value
# at the end takes none away.  The order of the variables may differ.
bothflags() {
	makefile "$1"
	echo 'all: ; @echo "[$(sort $(MAKEFLAGS))] <$(A)> <$(C)> <$(d)>"' >"$D/sub.mk"
}
bothflags bothadded <<'EOF'
MAKEFLAGS += C=9 -k
MAKEOVERRIDES += C=3
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @$(MAKE) --no-print-directory -f sub.mk
EOF
expect "added to both" "$D" \
"[-- --no-print-directory C=9 k] <> <9> <>
[-- --no-print-directory C=9 k] <> <9> <>"
expect "added to both: with a variable on the command line" "$D" \
"[-- --no-print-directory A=1 C=9 k] <1> <9> <>
[-- --no-print-directory A=1 C=9 k] <1> <9> <>" A=1
expect "added to both: on the command line too" "$D" \
"[-- --no-print-directory C=3 k] <> <3> <>
[-- --no-print-directory C=3 k] <> <3> <>" C=1
bothflags bothstarted <<'EOF'
MAKEFLAGS += A=5 C=9 -I
MAKEOVERRIDES += C=3
$(info $(shell $(MAKE) --no-print-directory -f sub.mk | sed 's/\[.*\]//'))
all: ; @$(MAKE) --no-print-directory -f sub.mk | sed 's/\[.*\]//'
EOF
expect "added to both: one of the command line in MAKEFLAGS" "$D" \
" <1> <9> <>
 <1> <9> <>" A=1
bothflags bothvalue <<'EOF'
MAKEFLAGS += -I d=1
MAKEOVERRIDES += C=3
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @$(MAKE) --no-print-directory -f sub.mk
EOF
expect "added to both: the value of an option" "$D" \
"[-- --no-print-directory -Id=1 A=1 C=3] <1> <3> <>
[-- --no-print-directory -Id=1 A=1 C=3] <1> <3> <>" A=1

# An assignment to MAKEFLAGS while the environment of such a $(shell) is
# being built stays.
makefile shellassign <<'EOF'
MAKEOVERRIDES =
export E = $(eval MAKEFLAGS := k --no-print-directory -- LONGER_NAME=abcdefghijklmnopqrstuvwx)e
$(info before [$(MAKEFLAGS)])
R := $(shell echo run)
$(info after [$(MAKEFLAGS)])
all: ; @:
EOF
assigned="before [ --no-print-directory -- A=1]
after [k --no-print-directory -- LONGER_NAME=abcdefghijklmnopqrstuvwx]"
expect "MAKEFLAGS: assigned while a \$(shell) is run" "$D" "$assigned" \
    --no-print-directory A=1
expect_with "MAKEFLAGS: assigned while a \$(shell) is run, optimized" "$D" \
    "$assigned" "$WORK/make-plain" --no-print-directory A=1

# A MAKEOVERRIDES made by a $(shell), or of a variable that one is making.
makefile shellown <<'EOF'
MAKEOVERRIDES = $(shell echo C=2)
$(info [$(MAKEOVERRIDES)])
all: ; @:
EOF
expect "MAKEOVERRIDES: of a \$(shell)" "$D" "[C=2]" --no-print-directory A=1
makefile shellloop <<'EOF'
X = $(shell echo 1)
MAKEOVERRIDES = B=$(X)
$(info [$(X)])
all: ; @:
EOF
expect "MAKEOVERRIDES: of a variable being made by a \$(shell)" "$D" "[1]" \
    --no-print-directory A=1

# A MAKEFLAGS that a makefile replaced is what the $(shell) has, as it is.
makefile shellreplaced <<'EOF'
MAKEFLAGS := k
MAKEOVERRIDES =
$(info $(shell $(MAKE) --no-print-directory -f sub.mk))
all: ; @:
EOF
printf 'all: ; @echo "[$(MAKEFLAGS)] $(origin A) $(A)"\n' >"$D/sub.mk"
expect "MAKEFLAGS: replaced, with MAKEOVERRIDES emptied" "$D" \
    "[k --no-print-directory] environment 1" --no-print-directory A=1

# While MAKEOVERRIDES itself is being made by a $(shell) it has no value yet,
# and that one has MAKEFLAGS as it was.
makefile shellinside <<'EOF'
MAKEOVERRIDES = $(shell $(MAKE) --no-print-directory -f sub.mk)
$(info $(MAKEOVERRIDES))
all: ; @:
EOF
printf 'all: ; @echo "[$(MAKEFLAGS)] $(origin A) $(A)"\n' >"$D/sub.mk"
expect "MAKEOVERRIDES: the \$(shell) that makes it" "$D" \
    "[ --no-print-directory -- A=1] command line 1" --no-print-directory A=1

# What a make above exported of the two is not this make's.
makefile overenvironment <<'EOF'
export
all: ; @$(MAKE) -k -f sub.mk B=2
EOF
printf 'all: ; @echo "[$(MAKEOVERRIDES)] [$(MFLAGS)]"\n' >"$D/sub.mk"
expect "MAKEOVERRIDES and MFLAGS: from the environment" "$D" \
"[A=1 B=2] [-ek --no-print-directory]" --no-print-directory -e A=1

# MFLAGS follows what a makefile adds to MAKEFLAGS, but not over a value
# that the makefile gave it.
makefile mflags <<'EOF'
MAKEFLAGS += -k
all: ; @echo "[$(MFLAGS)]"
EOF
expect "MFLAGS: after MAKEFLAGS" "$D" "[-k --no-print-directory]" \
    --no-print-directory A=1
makefile mflagsset <<'EOF'
MAKEFLAGS += -k
MFLAGS = own
all: ; @echo "[$(MFLAGS)]"
EOF
expect "MFLAGS: set by the makefile" "$D" "[own]" --no-print-directory

# A recursive make that gets MFLAGS shares the jobs all the same; a -j after
# it is its own.
makefile mflagsjobs <<'EOF'
all: a b
a b: ; @$(MAKE) $(MFLAGS) $(MORE) -f par.mk S=$@
EOF
parallel
most "MFLAGS: the jobs are shared" "$D" 3 --no-print-directory -j3
expect "MFLAGS: without a warning" "$D" "" --no-print-directory -j3
makefile mflagsown <<'EOF'
all: ; @$(MAKE) $(MFLAGS) -j4 -f par.mk
EOF
parallel
most "MFLAGS: a -j after it" "$D" 4 --no-print-directory -j2

# A file that has the value of MAKEOVERRIDES and changes only with it: what
# is made from it is made again for another command line, and only then.
makefile stamp <<'EOF'
all: package
.PHONY: FORCE
FORCE:
stamp: FORCE
	@printf '%s\n' '$(subst ','\'',$(MAKEOVERRIDES))' > $@.new
	@if cmp -s $@.new $@ 2>/dev/null; then mv -f $@.new $@.same; else mv -f $@.new $@; fi
package: stamp
	@echo "package [$(X)]"; echo >$@
EOF
expect "MAKEOVERRIDES: a file of it, first" "$D" "package [1]" X=1
expect "MAKEOVERRIDES: a file of it, the same" "$D" "" X=1
sleep 0.1
expect "MAKEOVERRIDES: a file of it, another value" "$D" "package [2]" X=2
expect "MAKEOVERRIDES: a file of it, the other again" "$D" "" X=2
sleep 0.1
expect "MAKEOVERRIDES: a file of it, no variable" "$D" "package []"

# A private variable of a makefile is not seen by a recipe, but what make was
# started with stays in its environment, as it was.
makefile privatepath <<'EOF'
private PATH := $(PATH):/x
$(info $(shell echo $$PATH))
all: ; @echo "$$PATH [$(PATH)] $(shell echo $$PATH)"
EOF
expect_with "environment: a private one, as make was started with it" "$D" \
    "/usr/bin:/bin:/x
/usr/bin:/bin [] /usr/bin:/bin" PATH=/usr/bin:/bin "$MAKE"
makefile privatetarget <<'EOF'
private X = 2
private Y = 3
unexport Y
all: X = t
all: ; @echo "[$$X] [$(X)] [$${Y-unset}]"
EOF
expect_with "environment: a private one, under a target's and unexport" "$D" \
    "[t] [t] [unset]" X=e Y=f "$MAKE"
makefile privateexport <<'EOF'
export private X = 1
all: X = t
all: ; @echo "[$${X-unset}] [$(X)]"
EOF
expect_with "environment: a private one's export stays with it" "$D" \
    "[unset] [t]" -u X "$MAKE"
makefile privateown <<'EOF'
private MAKEFLAGS += -k
private CURDIR := elsewhere
all: ; @echo "[$${MAKEFLAGS-unset}] [$${CURDIR-unset}]"
EOF
expect_with "environment: a private one that make writes is not as it was" "$D" \
    "[unset] [unset]" MAKEFLAGS=r CURDIR=/nowhere "$MAKE"

# A variable of the environment goes to the recipes with the value that a
# makefile gave it, whatever the operator; unexport stops it.
makefile environment <<'EOF'
A = $(B)c
B := b
C += c
D ?= d
E != echo e
override F = f
define G
g
g
endef
H = h
unexport H
all: ; @echo "A[$$A] B[$$B] C[$$C] D[$$D] E[$$E] F[$$F] G[$$G] H[$$H] I[$$I]"
EOF
expect_with "environment: replaced" "$D" "A[bc] B[b] C[1 c] D[1] E[e] F[f] G[g
g] H[] I[1]" A=1 B=1 C=1 D=1 E=1 F=1 G=1 H=1 I=1 "$MAKE"
expect_with "environment: replaced, with -e" "$D" \
"A[1] B[1] C[1] D[1] E[1] F[f] G[1] H[] I[1]" \
    A=1 B=1 C=1 D=1 E=1 F=1 G=1 H=1 I=1 "$MAKE" -e
expect "environment: not there before" "$D" \
"A[] B[] C[] D[] E[] F[] G[] H[] I[]"
expect_with "environment: the command line's" "$D" \
"A[2x] B[2] C[2] D[] E[2] F[f] G[] H[] I[2]" \
    A=1 B=1 "$MAKE" 'A=$(B)x' B=2 C=2 E=2 F=2 H=2 I=2

# One that no makefile replaced goes as it came, with its dollars, though a
# reference expands it.
makefile environmentkept <<'EOF'
y = Y
C += $(y)
all: ; @echo "$$A" "$$B" "$$C" '$(A)'
EOF
expect_with "environment: dollars" "$D" 'a$$b$(y) $ c$Y Y a$bY' \
    'A=a$$b$(y)' 'B=$' 'C=c$$$(y)' "$MAKE"
expect_with "environment: dollars, with -e" "$D" 'a$$b$(y) $ c$$$(y) a$bY' \
    'A=a$$b$(y)' 'B=$' 'C=c$$$(y)' "$MAKE" -e

# A target's own variable goes where the one outside it goes.
makefile environmenttarget <<'EOF'
export B = b
C = c
D = d
unexport D
all: a b c
a: A = 2
a: B = 2
a: C = 2
a: D = 2
a: E += 2
a b c: ; @echo "$@ A[$$A] B[$$B] C[$$C] D[$$D] E[$$E]"
EOF
expect_with "environment: a target's variables" "$D" \
"a A[2] B[2] C[] D[] E[1 2]
b A[1] B[b] C[] D[] E[1]
c A[1] B[b] C[] D[] E[1]" A=1 D=1 E=1 "$MAKE"

# The SHELL of the makefiles stays in make unless export names it; the
# recipes have the one of the environment, if there is one.
makefile environmentshell <<'EOF'
all: ; @env | grep '^SHELL=' || echo none
EOF
SH=$WORK/sh
[ -e "$SH" ] || ln -s /bin/sh "$SH"
printf 'SHELL = %s\ninclude Makefile\n' "$SH" >"$D/set.mk"
printf 'export SHELL = %s\ninclude Makefile\n' "$SH" >"$D/export.mk"
printf 'all: export SHELL = %s\ninclude Makefile\n' "$SH" >"$D/target.mk"
expect_with "environment: SHELL" "$D" "SHELL=/no/sh" SHELL=/no/sh "$MAKE"
expect_with "environment: SHELL that a makefile sets" "$D" "SHELL=/no/sh" \
    SHELL=/no/sh "$MAKE" -f set.mk
expect_with "environment: SHELL that a makefile exports" "$D" \
    "SHELL=$SH" SHELL=/no/sh "$MAKE" -f export.mk
expect_with "environment: SHELL of the command line" "$D" "SHELL=/no/sh" \
    SHELL=/no/sh "$MAKE" SHELL="$SH"
expect_with "environment: no SHELL" "$D" "none" -u SHELL "$MAKE" -f set.mk
expect_with "environment: SHELL that a target exports" "$D" "SHELL=$SH" \
    SHELL=/no/sh "$MAKE" -f target.mk
expect_with "environment: SHELL that a target exports, and of the command line" \
    "$D" "SHELL=/no/sh" SHELL=/no/sh "$MAKE" -f target.mk SHELL=/bin/sh

# An export without a name is not one that names SHELL, however it was set.
printf 'export\ninclude Makefile\n' >"$D/builtin.mk"
printf 'export\ninclude set.mk\n' >"$D/all.mk"
printf '.EXPORT_ALL_VARIABLES:\ninclude set.mk\n' >"$D/special.mk"
printf 'export\noverride SHELL = %s\ninclude Makefile\n' "$SH" >"$D/override.mk"
printf 'export\nexport SHELL\ninclude set.mk\n' >"$D/named.mk"
for file in builtin all special override; do
	expect_with "environment: SHELL and an export of all: $file.mk" "$D" \
	    "SHELL=/no/sh" SHELL=/no/sh "$MAKE" -f "$file.mk"
	expect_with "environment: no SHELL and an export of all: $file.mk" "$D" \
	    "none" -u SHELL "$MAKE" -f "$file.mk"
done
expect_with "environment: SHELL that an export of all and one of it name" "$D" \
    "SHELL=$SH" SHELL=/no/sh "$MAKE" -f named.mk

# What a $(shell) that makes the value of SHELL runs has the one of the
# environment too.
makefile environmentshellmade <<'EOF'
export SHELL = $(shell echo "$$SHELL" >>ran; echo /bin/sh)
all: ; @sort -u ran
EOF
expect_with "environment: SHELL that needs itself" "$D" "/no/sh" \
    SHELL=/no/sh "$MAKE"

# An export without a name is for what the makefiles and the command line set,
# not for the variables that are built in; unexport still counts.
makefile environmentall <<'EOF'
export
A = $(B)c
B := b
C = c
unexport C
all: ; @echo "A[$$A] B[$$B] C[$$C] D[$$D] CC[$$CC] RM[$$RM] ARFLAGS[$$ARFLAGS]"
EOF
expect_with "environment: export without a name" "$D" \
    "A[bc] B[b] C[] D[2] CC[] RM[] ARFLAGS[]" \
    -u CC -u RM -u ARFLAGS "$MAKE" D=2

# A name the shell cannot hold reaches a recursive make, but not as a
# variable of the environment, nor does one that an export without a name is
# for.  The shell may drop such a variable for what it runs, so that its own
# environment is what counts, where the system shows it.
if [ -r /proc/self/environ ]; then
	makefile environmentname <<'EOF'
all: ; @tr '\0' '\n' </proc/$$$$/environ | grep '^a-b=' || echo none; $(MAKE) -f sub.mk
EOF
	echo 'all: ; @echo "[$(a-b)]"' >"$D/sub.mk"
	expect "environment: a name with a dash" "$D" "none
[1]" --no-print-directory a-b=1
	makefile environmentallname <<'EOF'
export
a-b = 1
a_b = 1
all: ; @tr '\0' '\n' </proc/$$$$/environ | grep '^a.b='
EOF
	expect "environment: export without a name, a name with a dash" "$D" \
	    "a_b=1"
else
	echo "SKIP: environment: names with a dash: there is no /proc/self/environ"
fi

# Each $(shell) has the exported variables expanded, not only the first.
makefile environmentagain <<'EOF'
V = $(W)v
W = w
export V
all: ; @echo '$(shell echo "$$V") $(shell echo "$$V") $(shell echo "$$V")'
EOF
expect "environment: \$(shell) again" "$D" "wv wv wv"

# What $(shell) runs has the exported variables too.  One that needs itself
# there has the value make was started with (V when V is made, and W too
# when W is), and many of them do not run each other again and again.
makefile environmentloop <<'EOF'
V = $(shell echo "v$$V-$$W")
W = $(V)w
export V W
all: ; @echo "$$V $$W"
EOF
expect_with "environment: \$(shell) that needs itself" "$D" \
"v1-1w v1-w" V=1 "$MAKE"
expect "environment: \$(shell) that needs itself, not there before" "$D" \
"v-w v-w"
makefile environmentmany <<'EOF'
export A = $(shell echo A | tee -a ran)
export B = $(shell echo B | tee -a ran)
export C = $(shell echo C | tee -a ran)
export D = $(shell echo D | tee -a ran)
export E = $(shell echo E | tee -a ran)
export F = $(shell echo F | tee -a ran)
export G = $(shell echo G | tee -a ran)
export H = $(shell echo H | tee -a ran)
all: ; @echo "$$A$$B$$C$$D$$E$$F$$G$$H"; [ `wc -l <ran` -le 100 ] || echo many
EOF
expect "environment: many \$(shell)" "$D" "ABCDEFGH"

# An override, and a MAKEFLAGS of the command line, are taken as they are.
replaced replacedoverride <<'EOF'
override MAKEFLAGS =
all: ; @$(MAKE) --no-print-directory -f sub.mk
EOF
expect "replaced: by an override" "$D" "[ --no-print-directory] 1 " \
    --no-print-directory -k A=1

# A target's own MAKEFLAGS is for the recursive makes of its recipe.
replaced replacedtarget <<'EOF'
all: a b
a: MAKEFLAGS += -k B=3
a b: ; @$(MAKE) -f sub.mk
EOF
expect "replaced: for a target" "$D" \
"[k --no-print-directory -- A=1 B=3] 1 3
[ --no-print-directory -- A=1] 1 " --no-print-directory A=1

# After undefine the options still reach a recursive make; the variables do
# not after that of MAKEOVERRIDES, and are only in the environment then.
replaced replacedundefined <<'EOF'
undefine MAKEFLAGS
undefine MFLAGS
all: ; @echo "[$(MFLAGS)]"; $(MAKE) -f sub.mk
EOF
expect "replaced: by undefine" "$D" "[]
[k --no-print-directory -- A=1] 1 " --no-print-directory -k A=1
makefile undefinedoverrides <<'EOF'
undefine MAKEOVERRIDES
all: ; @$(MAKE) -f sub.mk
EOF
echo 'all: ; @echo "[$(MAKEFLAGS)] $(A) $(origin A)"' >"$D/sub.mk"
expect "MAKEOVERRIDES: after undefine" "$D" \
"[ --no-print-directory] 1 environment" --no-print-directory A=1

# With -e a MAKEFLAGS of the environment is still written anew.
replaced environmentflags <<'EOF'
A = m
all: ; @$(MAKE) -f sub.mk
EOF
expect_with "-e: MAKEFLAGS of the environment" "$D" \
"[ek --no-print-directory -- B=2] 1 2" \
    A=1 MAKEFLAGS=k "$MAKE" -e --no-print-directory B=2

# A variable that each level sets again is in MAKEFLAGS once, with its last
# value; all stay when one was expanded in its turn.  ::= is an operator too.
replaced repeated <<'EOF'
all: ; @$(MAKE) A=2 -f sub.mk
EOF
expect "repeated: in a recursive make" "$D" \
"[ --no-print-directory -- B=3 A=2] 2 3" --no-print-directory A=1 B=3
expect "repeated: ::=" "$D" "[ --no-print-directory -- B::=4 A=2] 2 4" \
    --no-print-directory B=3 B::=4
makefile repeatedreference <<'EOF'
$(info [$(MAKEFLAGS)] $(A) $(B))
all: ; @:
EOF
expect "repeated: a reference and :=" "$D" \
"[ --no-print-directory -- A=1 B:=\$(A) A=3] 3 1" \
    --no-print-directory A=1 'B:=$(A)' A=3

# export and unexport before a target's own variable are for that target.
makefile environmentmarks <<'EOF'
all: a b
a: export A = 1
a: export B += 2
a: override export C = 3
a: unexport D = 4
a: unexport override E += 5
a: F = 6
a b: ; @echo "$@ A[$$A] B[$$B] C[$$C] D[$$D] E[$$E] F[$$F]"
EOF
expect_with "environment: export for a target" "$D" \
"a A[1] B[2] C[3] D[] E[] F[]
b A[] B[] C[] D[0] E[0] F[]" D=0 E=0 "$MAKE"

# They count before those outside it.
makefile environmentinner <<'EOF'
A = 1
B = 1
export A
unexport B
all: a b
a: unexport A = 2
a: export B = 2
a b: ; @echo "$@ A[$$A] B[$$B]"
EOF
expect "environment: export for a target and outside it" "$D" "a A[] B[2]
b A[1] B[]"

# A MAKEFLAGS and a MAKEOVERRIDES that assign to themselves when they are
# expanded have the value they had before to the end of that.
replaced replacedself <<'EOF'
MAKEFLAGS = $(eval MAKEFLAGS := k longer than it was before, to move it)-i
all: ; @$(MAKE) -f sub.mk
EOF
expect "replaced: by a value that sets it" "$D" "[i --no-print-directory]  " \
    --no-print-directory
overrides overself <<'EOF'
MAKEOVERRIDES = $(eval MAKEOVERRIDES := longer than it was before)C=3 B=2
all: ; @$(MAKE) -f sub.mk
EOF
expect "MAKEOVERRIDES: a value that sets it" "$D" \
"[ --no-print-directory -- C=3 B=2] file 2 3" --no-print-directory A=1

# -s says no directories, unless -w asks for them.
makefile silentdirectory <<'EOF'
all: ; @echo hi
EOF
expect "-s: with -C" "$D" "hi" -s -C .
expect "-s: with -C and -w" "$D" "make: Entering directory '$(cd "$D" && pwd -P)'
hi
make: Leaving directory '$(cd "$D" && pwd -P)'" -s -w -C .

# -B makes every target that has a recipe, up to date or not: the middle of a
# chain and one run of a grouped rule too.
makefile always <<'EOF'
all: x.a g1 g2 d src ; @$(MAKE) -f sub.mk
%.a: %.b ; @echo "$@ $^"; touch $@
%.b: %.c ; @echo "$@ $^"; touch $@
g1 g2 &: src ; @echo group; touch g1 g2
d:: src ; @echo d1; touch d
d:: src ; @echo d2; touch d
.SECONDARY:
EOF
cp "$WORK/show.mk" "$D/sub.mk"
: >"$D/x.c"
: >"$D/src"
expect "-B: the first time, without it" "$D" "x.b x.c
x.a x.b
group
d1
[ --no-print-directory]  " --no-print-directory
expect "-B: without it" "$D" "[ --no-print-directory]  " --no-print-directory
expect "-B" "$D" "x.b x.c
x.a x.b
group
d1
d2
[B --no-print-directory]  " --no-print-directory -B
expect "-B: --always-make and -n" "$D" "echo group; touch g1 g2" \
    --always-make -n g2
expect "-B: a file without a recipe" "$D" "make: Nothing to be done for 'src'." \
    -B src

# With -B a makefile is made again once, and make starts again once; how
# often it did does not reach the recipes.
makefile alwaysmakefile <<'EOF'
include g.mk
all: ; @echo "all $(G) $(MAKE_RESTARTS) [$$MAKE_RESTARTS]"
g.mk: ; @echo gen; echo G = 1 >$@
EOF
expect "-B: a makefile that is not there" "$D" "gen
all 1 1 []" -B
expect "-B: a makefile that is there" "$D" "gen
all 1 1 []" -B
expect "-B: without it, the makefile stays" "$D" "all 1  []"

# The goals of the command line are made at the same time as far as jobs are
# free, and one after another when only one recipe may run.

# ends NAME DIR STATUS EXPECTED ARGS...: as expect, and make ends with STATUS.
ends() {
	name=$1
	dir=$2
	status=$3
	want=$4
	shift 4
	got=$(cd "$dir" && "$MAKE" "$@" 2>&1)
	ended=$?
	if [ "$got" = "$want" ] && [ "$ended" = "$status" ]; then
		echo "PASS: $name"
	else
		echo "FAIL: $name (status $ended, $status expected)"
		echo "  expected:"
		printf '%s\n' "$want" | sed 's/^/    /'
		echo "  got:"
		printf '%s\n' "$got" | sed 's/^/    /'
		FAILED=1
	fi
}

makefile goals <<'EOF'
include par.mk
.NOTPARALLEL:
EOF
parallel
most "goals: -j3" "$D" 3 -f par.mk -j3 1 2 3
most "goals: -j2" "$D" 2 -f par.mk -j2 1 2 3
most "goals: without -j" "$D" 1 -f par.mk 1 2 3
most "goals: -j3 with .NOTPARALLEL" "$D" 1 -j3 1 2 3

# A make run for a goal shares the jobs with the others.
makefile goalsmake <<'EOF'
x y: ; @$(MAKE) --no-print-directory -f one.mk S=$@
EOF
cat >"$D/one.mk" <<'EOF'
all:
	@mkdir run/$(S); ls run | wc -l | tr -d ' ' >>count; sleep 0.4; mv run/$(S) done/$(S).$$$$
EOF
most "goals: a make for each" "$D" 2 -j2 x y
makefile goalsshare <<'EOF'
all: a b
a b: ; @$(MAKE) -f par.mk S=$@ 1 2 3
EOF
parallel
most "goals: recursive makes share the jobs" "$D" 3 --no-print-directory -j3
most "goals: recursive makes without -j" "$D" 1 --no-print-directory

makefile goalsorder <<'EOF'
a: ; @sleep 0.4; echo a
b: ; @echo b
EOF
expect "goals: the quick one ends first" "$D" "b
a" -j2 a b
expect "goals: in order without -j" "$D" "a
b" a b

# A goal that fails: the running ones end, and without -k no other starts.
makefile goalsfail <<'EOF'
bad: ; @sleep 0.2; false
ok1: ; @sleep 0.6; echo ok1
ok2: ; @echo ok2
EOF
ends "goals: a failure waits for the running ones" "$D" 2 \
"make: *** [Makefile:1: bad] Error 1
make: *** Waiting for unfinished jobs....
ok1" -j2 bad ok1 ok2
ends "goals: -k makes the others" "$D" 2 \
"make: *** [Makefile:1: bad] Error 1
make: Target 'bad' not remade because of errors.
ok2
ok1" -k -j2 bad ok1 ok2
ends "goals: no rule while a recipe runs" "$D" 2 \
"make: *** No rule to make target 'nosuch'.  Stop.
make: *** Waiting for unfinished jobs....
ok1" -j2 ok1 nosuch

# Nothing is started once a recipe failed, among the prerequisites either.
makefile goalsstop <<'EOF'
left: a2 a3 a4
a2 a3 a4: a0 ; @sleep 0.6; echo $@
a0: ; @sleep 0.3; echo a0
bad: ; @sleep 0.6; false
EOF
ends "goals: nothing starts after a failure" "$D" 2 \
"a0
make: *** [Makefile:4: bad] Error 1
make: *** Waiting for unfinished jobs....
a2" -j2 left bad

# What is said of a goal that needs nothing run is said of that goal.
makefile goalsdone <<'EOF'
slow: ; @sleep 0.2; echo slow
x: ; @echo made
EOF
: >"$D/x"
expect "goals: an up to date one does not wait" "$D" "make: 'x' is up to date.
slow" -j4 slow x
expect "goals: the same one twice runs once" "$D" "slow
make: 'slow' is up to date." -j4 slow slow
makefile goalsshared <<'EOF'
.PHONY: p q s
p q: s
s: ; @echo s
EOF
expect "goals: a shared prerequisite, -j4" "$D" "s
make: Nothing to be done for 'q'." -j4 p q
expect "goals: a shared prerequisite" "$D" "s
make: Nothing to be done for 'q'." p q
makefile goalsgrouped <<'EOF'
g1 g2 &: ; @sleep 0.2; echo group
EOF
expect "goals: a grouped rule runs once" "$D" "group
make: 'g2' is up to date." -j4 g1 g2

# -n shows the goals in their order, and -q runs nothing.
makefile goalsdry <<'EOF'
a: ; sleep 0.2; echo a
b: ; echo b
EOF
expect "goals: -n shows them in order" "$D" "sleep 0.2; echo a
echo b" -n -j4 a b
ends "goals: -q runs nothing" "$D" 1 "" -q -j4 a b

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
