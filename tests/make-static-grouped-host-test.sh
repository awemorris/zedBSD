#!/bin/sh
# Host test of make's static pattern rules (targets: pattern: prerequisites),
# grouped targets (targets &: prerequisites), pattern rules with several
# target patterns, .WAIT in pattern rules, what make says when nothing was to
# be done, and the recipe after a ;.
#
#   sh tests/make-static-grouped-host-test.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-static.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS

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

FAILED=0
# expect NAME DIR EXPECTED ARGS...: runs make in DIR; PASS when what it
# writes (stdout and stderr) is EXPECTED.
expect() {
	name=$1
	dir=$2
	want=$3
	shift 3
	got=$(cd "$dir" && "$MAKE" "$@" 2>&1)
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

# away FILE...: takes files out of a makefile's directory, into one of its own.
AWAY=0
away() {
	AWAY=$((AWAY + 1))
	mkdir -p "$WORK/away/$AWAY"
	mv "$@" "$WORK/away/$AWAY/"
}

# A static pattern rule in the form libc.mk uses: $<, $* and $|.  The
# header named before the rule does not become $<.
D=$WORK/static
mkdir -p "$D/src/sub"
: >"$D/src/a.c"
: >"$D/src/sub/b.c"
: >"$D/x.h"
cat >"$D/Makefile" <<'EOF'
OBJ := out
OBJS := $(patsubst %.c,$(OBJ)/static/%.o,src/a.c src/sub/b.c)
all: $(OBJS)
$(OBJ)/static/src/a.o: x.h
$(OBJS): $(OBJ)/static/%.o: %.c | dir
	@echo "< $<" "* $*" "| $|"
	@mkdir -p $(dir $@) && touch $@
dir: ; @:
EOF
expect "static: automatic variables" "$D" \
"< src/a.c * src/a | dir
< src/sub/b.c * src/sub/b | dir"
expect "static: up to date" "$D" ""
touch "$D/x.h"
expect "static: a header remakes one" "$D" \
"< src/a.c * src/a | dir"

# A target the pattern does not match is warned about and gets nothing
# from the patterns; a colon in a recipe after ; is not a pattern.
D=$WORK/static2
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a.o b.x c.o
a.o b.x c.o: %.o: %.src ; @echo "$@ from '$<' a:b"
%.src: ; @:
EOF
expect "static: no match, colon in recipe" "$D" \
"Makefile:2: target 'b.x' doesn't match the target pattern
a.o from 'a.src' a:b
b.x from '' a:b
c.o from 'c.src' a:b"

# A target pattern without % is an error.
D=$WORK/static3
mkdir -p "$D"
printf 'a: b: c\n\t@:\n' >"$D/Makefile"
expect "static: pattern without %" "$D" \
"Makefile:1: *** target pattern contains no '%'.  Stop."

# A later rule with a recipe gives $< from its own prerequisites; $*
# stays the stem.
D=$WORK/override
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a.o
a.o: %.o: %.c
	@echo one [$<]
a.o: b.c
	@echo two [$<] [$*]
a.c b.c:
	@true
EOF
expect "static: overriding recipe" "$D" \
"Makefile:5: warning: overriding recipe for target 'a.o'
Makefile:3: warning: ignoring old recipe for target 'a.o'
two [b.c] [a]"

# Each of the two warnings names the line of the recipe it is about: its
# first line, or the line of the rule for a recipe after a ;.
D=$WORK/overriding
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
a b: ; @echo one
a:

	@echo two
include more.mk
$(eval b: ; @echo four)
EOF
cat >"$D/more.mk" <<'EOF'
# Another makefile.
a: \
    x ; @echo three
x:
EOF
expect "overriding recipe: the lines" "$D" \
"Makefile:4: warning: overriding recipe for target 'a'
Makefile:1: warning: ignoring old recipe for target 'a'
more.mk:2: warning: overriding recipe for target 'a'
Makefile:4: warning: ignoring old recipe for target 'a'
Makefile:6: warning: overriding recipe for target 'b'
Makefile:1: warning: ignoring old recipe for target 'b'
three
four" a b

# The rule with the recipe gives $<, also among explicit rules.
D=$WORK/explicit
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
x.o: x.h
x.o: x.c
	@echo [$<]
x.c x.h:
	@true
EOF
expect "explicit: first prerequisite of the rule with the recipe" "$D" "[x.c]"

# A grouped rule runs its recipe once for all its targets.
D=$WORK/grouped
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a b c
a b c &: src
	@echo "make $@"; sleep 1; touch a b c
src: ; @touch src
EOF
expect "grouped: -j4 runs the recipe once" "$D" "make a" -j4
expect "grouped: up to date" "$D" "make: Nothing to be done for 'all'."
away "$D/b"
expect "grouped: one missing" "$D" "make a"
# Later than the files just made by more than the clock of the files counts.
sleep 0.1
touch "$D/src"
expect "grouped: -n" "$D" 'echo "make a"; sleep 1; touch a b c' -n
away "$D/a" "$D/b" "$D/c"
expect "grouped: -t touches all" "$D" "touch a
touch b
touch c" -t
expect "grouped: after -t" "$D" "make: Nothing to be done for 'all'."

# The prerequisites another rule gives a member are made before the
# recipe, and a member that is out of date runs it.
D=$WORK/extra
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a b
a b &:
	@echo gen $@; touch a b
b: x
x:
	@echo x; touch x
EOF
expect "grouped: a member's own prerequisite" "$D" "x
gen a"
expect "grouped: then up to date" "$D" "make: Nothing to be done for 'all'."
away "$D/a"
expect "grouped: goal b with a missing" "$D" "gen b" b

# A phony member is not touched by -t.
D=$WORK/tphony
mkdir -p "$D"
printf '.PHONY: b\nall: a b\na b &:\n\t@echo gen $@\n' >"$D/Makefile"
expect "grouped: -t skips a phony member" "$D" "touch a" -t

# &:: is read as :: with a warning; each target runs its recipe.
D=$WORK/dc
mkdir -p "$D"
printf 'all: a b\na b &::\n\t@echo gen $@\n' >"$D/Makefile"
expect "grouped: &:: is not grouped" "$D" \
"Makefile:2: warning: &:: is read as ::; its targets are not grouped
gen a
gen b"

# A pattern rule with several target patterns runs its recipe once for the
# targets of one stem, whichever is needed first.
D=$WORK/pattern
mkdir -p "$D/sub"
: >"$D/x.c"
: >"$D/sub/y.c"
cat >"$D/Makefile" <<'EOF'
all: x.a x.b sub/y.b sub/y.a
%.a %.b: %.c
	@echo "make $@ from $< stem $*"; touch $*.a $*.b
x.b: extra
extra:
	@echo extra; touch extra
EOF
expect "pattern: one run for each stem" "$D" "extra
make x.a from x.c stem x
make sub/y.b from sub/y.c stem sub/y"
expect "pattern: up to date" "$D" "make: Nothing to be done for 'all'."
sleep 1
touch "$D/extra"
expect "pattern: a prerequisite of the other target" "$D" \
"make x.a from x.c stem x" x.a
away "$D/x.b"
expect "pattern: the other missing" "$D" "make: 'x.a' is up to date." x.a
expect "pattern: the missing one" "$D" "make x.b from x.c stem x"
sleep 0.1
touch "$D/x.c" "$D/sub/y.c"
expect "pattern: -t touches what is needed" "$D" "touch x.a" -t x.a

# With -j the targets needed at the same time do not each start it.
D=$WORK/patternj
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: x.a x.b
%.a %.b: %.c
	@echo "make $@"; sleep 0.3; touch $*.a $*.b
x.c:
	@sleep 0.2; touch x.c
EOF
expect "pattern: -j4 runs the recipe once" "$D" "make x.a" -j4

# A target that the recipe does not make is warned about; one that has a
# recipe of its own is not made by the pattern rule.
D=$WORK/patternw
mkdir -p "$D"
: >"$D/x.c"
cat >"$D/Makefile" <<'EOF'
all: x.a x.b x.d
%.a %.b %.d: %.c
	@echo "make $@"; touch $*.a
x.d:
	@echo own; touch x.d
EOF
expect "pattern: a target that was not made" "$D" "make x.a
Makefile:3: warning: pattern recipe did not update peer target 'x.b'.
own"

# .WAIT among the prerequisites of a pattern rule, order-only ones too, is
# not a prerequisite, does not become $<, and with -j holds the ones after it.
D=$WORK/wait
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
%.one: .WAIT a .WAIT b | c .WAIT d
	@echo "$@ [$<] [$^] [$|]"
%.two: a .WAIT b
	@echo "$@ [$<] [$^]"
%.three: | a .WAIT b
	@echo "$@ [$<] [$^] [$|]"
%.none: a .WAIT nosuch
	@echo "$@"
a b c d:
	@echo "start $@"; sleep 0.2; echo "end $@"
EOF
expect "wait: automatic variables" "$D" "start a
end a
start b
end b
start c
end c
start d
end d
x.one [a] [a b] [c d]" x.one
expect "wait: -j4" "$D" "start a
end a
start b
end b
x.two [a] [a b]" -j4 x.two
expect "wait: -j4, order-only" "$D" "start a
end a
start b
end b
x.three [] [] [a b]" -j4 x.three
expect "wait: a prerequisite that cannot be made" "$D" \
"make: *** No rule to make target 'x.none'.  Stop." x.none

# A goal for which no command was started says so, also when it has no
# recipe of its own; one whose prerequisites were made does not.
D=$WORK/nothing
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: x
x:
	@echo gen; touch x
empty: ;
blank:
	$(NOTHING)
EOF
expect "nothing: a prerequisite was made" "$D" "gen"
expect "nothing: all up to date" "$D" "make: Nothing to be done for 'all'."
expect "nothing: each goal by itself" "$D" "make: Nothing to be done for 'all'.
make: 'x' is up to date." all x
expect "nothing: -s" "$D" "" -s
expect "nothing: -n" "$D" "make: Nothing to be done for 'all'." -n
expect "nothing: an empty recipe" "$D" "make: 'empty' is up to date." empty
expect "nothing: a command that expands to nothing" "$D" \
"make: 'blank' is up to date." blank
away "$D/x"
expect "nothing: -n shows a command" "$D" "echo gen; touch x" -n

# A recipe after ; is kept as it is written: a # in it, escaped or not, goes
# to the shell, and so does a backslash-newline.  In the value of a variable for
# a target a # after a ; is no comment either.  Elsewhere # is a comment, and the
# blanks before it are part of the value of a variable.
D=$WORK/semicolon
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
V = a;b # comment; not a recipe
W = a\#b
R = expanded:
all: one two \
  three # comment ; not a recipe
	@echo "all $^"
one: ; @echo "x#y;z" # comment
two: w\#1 ; @echo '$^ \#' "$(V) $(W)"
three: ; @echo "a \
	b"; \
	echo "c#d"
w\#1: # comment
	@echo "w#$@"
x.o: %.o: %.c ; @echo "$< # $*"
x.c y.c: ; @:
%.p: %.c ; @echo "$@ # $<"
$(R) x.c ; @echo "$@ # $<"
$(subst x,y,x;x): ; @echo "$@"
target: T = c;d # comment
target: ; @echo "[$(T)] #"
nothing: ; # comment
EOF
expect "semicolon: rules" "$D" 'x#y;z
w#w#1
w#1 \# a;b  a#b
a b
c#d
all one two three'
expect "semicolon: a static pattern rule" "$D" "x.c # x" x.o
expect "semicolon: a pattern rule" "$D" "y.p # y.c" y.p
expect "semicolon: targets from a variable" "$D" "expanded # x.c" expanded
expect "semicolon: a ; in a reference" "$D" "y;y" "y;y"
expect "semicolon: a target's variable" "$D" "[c;d # comment] #" target
expect "semicolon: only a comment" "$D" "# comment" nothing
printf '; @echo no\n' >"$D/none.mk"
expect "semicolon: no rule" "$D" \
"none.mk:1: *** missing rule before recipe.  Stop." -f none.mk

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
