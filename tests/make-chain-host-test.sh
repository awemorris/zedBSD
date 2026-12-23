#!/bin/sh
# Host test of make's chains of implicit rules (%.a: %.b and %.b: %.c make
# x.a from x.c): which chains are found, when the files in the middle are
# made, and which of them are removed.
#
#   sh tests/make-chain-host-test.sh [WORKDIR]
#
# Builds make for the host from this tree under ASan and UBSan and runs small
# makefiles in WORKDIR (default: a new directory under build/tmp, whose path
# is printed).  When the tree has a config.mk, it also compares make -n of the
# tree, output and time, with a make that looks for no chain: no target of the
# tree needs one.  Nothing of the tree or of WORKDIR is removed but the files
# in the middle of the chains, by make itself.  The host's glob_t has callbacks
# typed differently from zedBSD's, so that warning is not an error here.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-chain.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS
unset MAKEFLAGS MFLAGS MAKELEVEL

# build OUTPUT DIRECTORY FLAGS...: builds the make of a source directory.
build() {
	output=$1
	directory=$2
	shift 2
	$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE "$@" -Wall -Wextra -Werror \
	    -Wno-incompatible-pointer-types \
	    "$directory"/*.c -o "$output" >"$WORK/build.log" 2>&1 || {
		echo "BUILD FAILED"
		cat "$WORK/build.log"
		exit 1
	}
}
SOURCE=$ROOT/userland/base/make
# A compiler without the sanitizers builds make as it is.
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"
echo 'int main(void) { return 0; }' >"$WORK/probe.c"
$CC $SANITIZE "$WORK/probe.c" -o "$WORK/probe" >"$WORK/probe.log" 2>&1 &&
    "$WORK/probe" >>"$WORK/probe.log" 2>&1 || {
	echo "NOTE: $CC has no ASan and UBSan here: make is built without them"
	SANITIZE=
}
build "$WORK/make" "$SOURCE" -O1 -g $SANITIZE
MAKE=$WORK/make

FAILED=0
# report NAME EXPECTED GOT: PASS when the two are the same.
report() {
	if [ "$3" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		echo "  expected:"
		printf '%s\n' "$2" | sed 's/^/    /'
		echo "  got:"
		printf '%s\n' "$3" | sed 's/^/    /'
		FAILED=1
	fi
}

# makefile NAME [FILE...]: a new directory D with the makefile of standard
# input and some empty files, each older than anything made now, and the
# first the oldest.
makefile() {
	D=$WORK/$1
	shift
	mkdir -p "$D"
	cat >"$D/Makefile"
	year=2010
	for file in "$@"; do
		mkdir -p "$(dirname "$D/$file")"
		touch -t "${year}01010000" "$D/$file"
		year=$((year + 1))
	done
}

# expect NAME FILES EXPECTED ARGS...: runs make -r in D; PASS when what it
# writes (stdout and stderr) is EXPECTED and the files in D are FILES.
expect() {
	name=$1
	files=$2
	want=$3
	shift 3
	got=$(cd "$D" && "$MAKE" -r "$@" 2>&1)
	there=$(cd "$D" && echo $(ls | grep -v Makefile))
	report "$name" "$want
files: $files" "$got
files: $there"
}

# Two rules, the last without a prerequisite.  The file in the middle goes at
# the end, and that it is missing is no reason to run anything then.
makefile two <<'EOF'
all: x.a
%.a: %.c ; cp $< $@
%.c: ; echo c >$@
EOF
expect "two rules: -n" "" "echo c >x.c
cp x.c x.a
rm x.c" -n
expect "two rules" "x.a" "echo c >x.c
cp x.c x.a
rm x.c"
expect "two rules: up to date" "x.a" "make: Nothing to be done for 'all'."

# Three rules from a file; what is newer at the far end counts.
makefile three x.d <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%.b: %.c ; cp $< $@
%.c: %.d ; cp $< $@
EOF
all="cp x.d x.c
cp x.c x.b
cp x.b x.a
rm x.c x.b"
expect "three rules" "x.a x.d" "$all"
expect "three rules: up to date" "x.a x.d" "make: Nothing to be done for 'all'."
expect "three rules: up to date, -q" "x.a x.d" "" -q
touch "$D/x.d"
touch -t 201501010000 "$D/x.a"
expect "three rules: a newer source" "x.a x.d" "$all"
touch -t 201501010000 "$D/x.a"
expect "three rules: -s" "x.a x.d" "" -s
touch -t 201501010000 "$D/x.a"
expect "three rules: a goal in the middle stays" "x.a x.b x.d" "cp x.d x.c
cp x.c x.b
cp x.b x.a
rm x.c" x.b x.a

# Another prerequisite that is newer makes the file in the middle needed.
makefile other x.d x.a h <<'EOF'
all: x.a
x.a: h
%.a: %.b ; cat $^ >$@
%.b: %.d ; cp $< $@
EOF
expect "another prerequisite is newer" "h x.a x.d" "cp x.d x.b
cat x.b h >x.a
rm x.b"

# A file in the middle that was there is one like any other.
makefile there x.b x.d <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%.b: %.d ; cp $< $@
EOF
expect "a file in the middle that was there stays" "x.a x.b x.d" "cp x.d x.b
cp x.b x.a"

# A failure removes them too, the one that was half made as well.
makefile failure x.d <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%.b: %.c ; echo half >$@; false
%.c: %.d ; cp $< $@
EOF
expect "a failure" "x.d" "cp x.d x.c
echo half >x.b; false
make: *** [Makefile:3: x.b] Error 1
rm x.c x.b"

# Two targets that need the same one, and two targets of one rule.
makefile shared x.d <<'EOF'
all: x.a x.e
%.a: %.b ; cp $< $@
%.e: %.b ; cp $< $@
%.b: %.d ; cp $< $@
EOF
expect "one for two targets" "x.a x.d x.e" "cp x.d x.b
cp x.b x.a
cp x.b x.e
rm x.b"
makefile peers x.d <<'EOF'
all: x.a x.e
%.a %.e: %.b ; cp $< $*.a; cp $< $*.e
%.b: %.d ; cp $< $@
EOF
expect "a rule with two targets" "x.a x.d x.e" "cp x.d x.b
cp x.b x.a; cp x.b x.e
rm x.b"
expect "a rule with two targets: up to date" "x.a x.d x.e" \
"make: Nothing to be done for 'all'."
makefile parallel x.d y.d z.d <<'EOF'
all: x.a y.a z.a
%.a: %.b ; @cp $< $@
%.b: %.c ; @sleep 0.2; cp $< $@
%.c: %.d ; @cp $< $@
EOF
expect "-j3" "x.a x.d y.a y.d z.a z.d" "" -j3 -s

# What the makefile names is no file in the middle, nor what the special
# targets say; .SECONDARY keeps the file, but it is no reason to run anything.
rules='%.a: %.b ; cp $< $@
%.b: %.d ; cp $< $@'
run="cp x.d x.b
cp x.b x.a"
nothing="make: Nothing to be done for 'all'."
# marked NAME LINE WITH_FILE: a makefile with LINE, run to make x.a, then with
# x.b missing and x.a there, when it says WITH_FILE.
marked() {
	printf 'all: x.a\n%s\n%s\n' "$2" "$rules" >"$WORK/marked.mk"
	makefile "marked-$1" x.d <"$WORK/marked.mk"
	expect "$1: kept" "x.a x.b x.d" "$run"
	makefile "missing-$1" x.d x.a <"$WORK/marked.mk"
	files="x.a x.d"
	if [ "$3" = "$run" ]; then
		files="x.a x.b x.d"
	fi
	expect "$1: missing" "$files" "$3"
}
marked named 'other: x.b' "$run"
marked secondary '.SECONDARY:' "$nothing"
marked secondary-name '.SECONDARY: x.b' "$nothing"
marked precious-pattern '.PRECIOUS: %.b' "$nothing"
marked precious-name '.PRECIOUS: x.b' "$run"
marked notintermediate '.NOTINTERMEDIATE:' "$run"
marked notintermediate-pattern '.NOTINTERMEDIATE: %.b' "$run"
makefile intermediate x.d <<'EOF'
.INTERMEDIATE: x.b
all: x.a
other: x.b
%.a: %.b ; cp $< $@
%.b: %.d ; cp $< $@
EOF
expect "intermediate: named" "x.a x.d" "$run
rm x.b"

# Suffix rules make a chain too, with pattern rules and by themselves.
makefile suffix x.c <<'EOF'
.SUFFIXES: .a .b .c
all: x.a y
.b.a: ; cp $< $@
.c.b: ; cp $< $@
.b: ; cp $< $@
y.b: x.c ; cp $< $@
EOF
expect "suffix rules" "x.a x.c y y.b" "cp x.c x.b
cp x.b x.a
cp x.c y.b
cp y.b y
rm x.b"

# A rule whose prerequisites are there comes before a longer way.
makefile direct x.d <<'EOF'
all: x.a
%.a: %.b ; echo from b
%.a: %.d ; @echo from d
%.b: %.c ; cp $< $@
%.c: ; echo c >$@
EOF
expect "the shorter way first" "x.d" "from d"

# No loop: a rule comes once on the way, and a name does not lead to itself.
none="make: *** No rule to make target 'x.a', needed by 'all'.  Stop."
makefile loop <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%.b: %.a ; cp $< $@
EOF
expect "a loop" "" "$none"
makefile loopthere x.a <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%.b: %.a ; cp $< $@
EOF
expect "a loop with the file there" "x.a" "$nothing"
makefile grow <<'EOF'
all: x.a
%.a: %.a.b ; cp $< $@
%.b: %.b.a ; cp $< $@
EOF
expect "names that grow" "" "$none"

# A rule for any name is not used in the middle, nor for a name another rule
# is for; what a :: rule needs must be there.
makefile any <<'EOF'
all: x.a
%.a: %.b ; cp $< $@
%: %.z ; cp $< $@
%.z: ; echo z >$@
EOF
expect "a rule for any name: in the middle" "" "$none"
expect "a rule for any name: at the end" "y" "echo z >y.z
cp y.z y
rm y.z" y
makefile terminal <<'EOF'
all: x.a
%.a:: %.b ; cp $< $@
%.b: ; echo b >$@
EOF
expect "a :: rule" "" "$none"

# A ./ before a name makes no other file: what a goal, a rule or a special
# target names with it, or without it, is not removed.
rules='%.a: %.b ; cat $< >$@
%.b: %.c ; cat $< >$@'
makefile dotgoal x.c <<EOF
$rules
EOF
expect "./: a goal in the middle stays" "x.a x.b x.c" "cat x.c >x.b
cat x.b >x.a
make: 'x.b' is up to date." x.a ./x.b
makefile dotrule x.c <<EOF
all: ./x.a x.b
$rules
x.b: ; echo precious >x.b
EOF
expect "./: a rule of its own" "x.a x.b x.c" "echo precious >x.b
cat x.b >x.a"
makefile dotjobs x.c z.c <<EOF
all: ./x.a z
$rules
z: x.b ; cp x.b z
x.b: z.c ; echo precious >x.b
EOF
expect "./: a rule of its own, -j4" "x.a x.b x.c z z.c" "echo precious >x.b
cat x.b >x.a
cp x.b z" -j4
for special in .SECONDARY .PRECIOUS; do
	makefile "dot$special" x.c <<EOF
$special: ./x.b
$rules
EOF
	expect "./: $special" "x.a x.b x.c" "cat x.c >x.b
cat x.b >x.a" x.a
done
makefile dotpattern x.c <<'EOF'
all: .//x.a
./%.a: ././%.b ; cat $< >$@
%.b: ./%.c ; cat $< >$@
EOF
expect "./: in patterns" "x.a x.c" "cat x.c >x.b
cat x.b >x.a
rm x.b"

# A symbolic link that leads nowhere was there before: it stays, when the
# recipe makes the file it names and when that cannot be made.
makefile link x.c <<EOF
$rules
EOF
mkdir -p "$D/store"
ln -s store/x.b "$D/x.b"
expect "a link to a file that is not there" "store x.a x.b x.c" "cat x.c >x.b
cat x.b >x.a" x.a
makefile badlink x.c <<EOF
$rules
EOF
ln -s missing/x.b "$D/x.b"
(cd "$D" && "$MAKE" -r x.a) >"$WORK/badlink.log" 2>&1
report "a link to a file that cannot be made" "2 x.b x.c" \
    "$? $(cd "$D" && echo $(ls | grep -v Makefile))"

# Many rules that lead to one another: the search gives up on what it cannot
# make, soon, and finds what it can.
number=0
{
	echo 'all: x0.f0 x1.f0 x2.f0 x3.f0 x4.f0 x5.f0 x6.f0 x7.f0 x8.f0 y.f0'
	while [ "$number" -lt 144 ]; do
		to=$((number / 12))
		from=$((number % 12))
		if [ "$to" -ne "$from" ]; then
			echo "%.f$to: %.f$from ; cp \$< \$@"
		fi
		number=$((number + 1))
	done
} >"$WORK/dense.mk"
makefile dense y.f7 <"$WORK/dense.mk"
got=$(cd "$D" && timeout 60 "$MAKE" -r -k 2>&1)
status=$?
report "many rules" "2 9 cp y.f7 y.f0" "$status $(printf '%s\n' "$got" |
    grep -c 'No rule to make target') $(printf '%s\n' "$got" | grep '^cp')"
report "many rules: the search says that it stopped" "9 0" "$(printf '%s\n' "$got" |
    grep -c 'stopped after 4096 rules') $(printf '%s\n' "$got" | grep -c "for 'y")"

# milliseconds: the time now.
milliseconds() {
	echo $(($(date +%s%N) / 1000000))
}

# The makefiles of the tree need no chain: a make that looks for none (its
# search may try no rule) prints the same, and takes about the same time.  The
# names of temporary files end with a process number, which is not compared.
# The diagnostics are compared by themselves, in "$goal.errors.txt".
if [ -f "$ROOT/config.mk" ]; then
	mkdir -p "$WORK/none" "$WORK/with"
	cp "$SOURCE"/*.c "$SOURCE"/*.h "$WORK/none/"
	sed 's/^#define RULE_CHAIN_TRIES_MAX .*/#define RULE_CHAIN_TRIES_MAX 0/' \
	    "$SOURCE/rule.c" >"$WORK/none/rule.c"
	build "$WORK/none/make" "$WORK/none" -O2
	build "$WORK/with/make" "$SOURCE" -O2
	D=$WORK/two
	report "no chain in the make to compare with" \
	    "make: The search for a chain of implicit rules for 'x.a' stopped after 0 rules
$none" \
	    "$(cd "$D" && touch -t 201001010000 Makefile && mkdir -p new &&
	    cd new && "$WORK/none/make" -r -f ../Makefile 2>&1)"
	for goal in sysroot vmunix libc userland; do
		start=$(milliseconds)
		(cd "$ROOT" && "$WORK/none/make" -n "$goal") >"$WORK/none/$goal" 2>"$WORK/none/$goal.err"
		middle=$(milliseconds)
		(cd "$ROOT" && "$WORK/with/make" -n "$goal") >"$WORK/with/$goal" 2>"$WORK/with/$goal.err"
		end=$(milliseconds)
		sed "s,$WORK/none/make,MAKE,g; s/\.tmp\.[0-9][0-9]*/.tmp.PID/g; s/\.names\.[0-9][0-9]*/.names.PID/g; s/\.lists\.[0-9][0-9]*/.lists.PID/g" "$WORK/none/$goal" >"$WORK/none/$goal.txt"
		sed "s,$WORK/with/make,MAKE,g; s/\.tmp\.[0-9][0-9]*/.tmp.PID/g; s/\.names\.[0-9][0-9]*/.names.PID/g; s/\.lists\.[0-9][0-9]*/.lists.PID/g" "$WORK/with/$goal" >"$WORK/with/$goal.txt"
		sed "s,$WORK/none/make,MAKE,g" "$WORK/none/$goal.err" >"$WORK/none/$goal.errors.txt"
		sed "s,$WORK/with/make,MAKE,g" "$WORK/with/$goal.err" >"$WORK/with/$goal.errors.txt"
		without=$((middle - start))
		with=$((end - middle))
		lines=$(wc -l <"$WORK/with/$goal.txt")
		if ! cmp "$WORK/none/$goal.txt" "$WORK/with/$goal.txt"; then
			echo "FAIL: tree: -n $goal: the output differs"
			FAILED=1
		elif ! cmp "$WORK/none/$goal.errors.txt" "$WORK/with/$goal.errors.txt"; then
			echo "FAIL: tree: -n $goal: the diagnostics differ"
			FAILED=1
		elif [ "$with" -gt $((without * 3 / 2 + 1000)) ]; then
			echo "FAIL: tree: -n $goal: $with ms, $without ms without chains"
			FAILED=1
		else
			echo "PASS: tree: -n $goal: $lines lines, $with ms, $without ms without chains"
		fi
	done
else
	echo "SKIP: tree: there is no config.mk"
fi

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
