#!/bin/sh
# Host test of how make reads the lines of a makefile: what a # starts, which
# blanks a value keeps, which characters a backslash escapes in a rule, what
# a directive says of text after it, when its word is a name, what undefine
# and an assignment inside a value do, where a private variable is seen,
# what $(file) writes and reads, and how long a very long line takes.
#
#   sh tests/make-read-host-test.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-read.XXXXXX")}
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

FAILED=0
COUNT=0
# How many seconds a make may take before it is stopped, which is a FAIL.
LIMIT=60
# check NAME EXPECTED [ARGS...]: runs make on the makefile of standard input
# in a new directory; PASS when what it writes (stdout and stderr) is EXPECTED.
check() {
	name=$1
	want=$2
	shift 2
	COUNT=$((COUNT + 1))
	D=$WORK/$COUNT
	mkdir -p "$D"
	cat >"$D/Makefile"
	got=$(cd "$D" && timeout -k 2 "$LIMIT" "$MAKE" "$@" 2>&1)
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

# A # inside $(...) or ${...} is a character of the reference, wherever the
# line is; the first one after it starts the comment.
check "comment: # in a reference" "[a#b] [a#b] [x#y]" <<'EOF'
a := $(subst ;,#,a;b)# comment
b = ${subst x,#,axb}# comment (
c := $(shell echo 'x#y')# comment
$(info [$(a)] [$(b)] [$(c)])# comment $(
all: ; @:
EOF
check "comment: # in the reference of a rule" "<a#b>
[a#b] [1#2]" <<'EOF'
all: V := $(subst x,#,1x2)# comment
all: $(subst x,#,axb)# comment
	$(info [$^] [$(V)]) @:
$(subst x,#,axb): ; $(info <$@>) @:
EOF
check "comment: # in the reference of a condition" "yes" <<'EOF'
ifeq ($(subst x,#,axb),a\#b)# comment
$(info yes)
endif
all: ; @:
EOF

# As when it expands, only brackets of the reference's own kind nest in it,
# and brackets outside a reference hide nothing.
check "comment: brackets" "[a#b] [(a] [\$(a] [a#(b)]" <<'EOF'
a := $(subst },#,a}b)# comment
b := (a# comment)
c := $$(a# comment)
d := $(subst x,#,ax$(subst x,(b),x))# comment
$(info [$(a)] [$(b)] [$(c)] [$(d)])
all: ; @:
EOF

# Backslashes count only before a # outside a reference: two are one, and an
# odd one makes the # a character.
check "comment: backslashes" "[x#y] [x\\] [x\\#y] [x\\\\y] [x\\#y]" <<'EOF'
a := x\#y# comment
b := x\\# comment
c := x\\\#y# comment
d := x\\y# comment
e := $(subst z,\#,xzy)# comment
$(info [$(a)] [$(b)] [$(c)] [$(d)] [$(e)])
all: ; @:
EOF
check "comment: after a dollar" "[\$#y] [\$#y# comment]" <<'EOF'
a = $\#y# comment
b = $#y\# comment
$(info [$(value a)] [$(value b)])
all: ; @:
EOF

# A reference that nothing closes has no comment after it.
check "comment: an unclosed reference" \
"Makefile:1: *** unterminated variable reference.  Stop." <<'EOF'
a := $(subst$(b) # comment
all: ; @:
EOF
check "comment: an unclosed function" \
"Makefile:1: *** unterminated call to function 'subst': missing ')'.  Stop." <<'EOF'
a := $(subst x,#,axb # comment
all: ; @:
EOF

# The value of a variable keeps the blanks before a comment and at the end of
# the line (\040 is one an editor would not drop); those after the = go.
printf '%s\n' 'a =  x  # comment' 'b := y\040' 'e := # comment' \
    'd = z' 'd += z  # comment' 'export f = 1  # comment' \
    'override g = 2  # comment' 'h = i \' '   # comment' \
    'all: V = v  # comment' '$(eval j = k  )' \
    '$(info [$(a)] [$(b)] [$(e)] [$(d)] [$(f)] [$(g)] [$(h)] [$(j)])' \
    'all: ; $(info [$(V)]) @:' | sed 's/\\040/ /' >"$WORK/blanks.mk"
check "blanks: in a value" \
"[x  ] [y ] [] [z z  ] [1  ] [2  ] [i ] [k  ]
[v  ]" <"$WORK/blanks.mk"

# Blanks at the end change nothing else: a directive, a name, the default
# goal, the shell.
printf '%s\n' 'ifeq (a,a)  ' 'x = 1' 'else  ' 'x = 2' 'endif  ' 'ifdef x  ' \
    'define y  ' 'yy' 'endef  ' 'endif  # comment' 'n = v  # comment' \
    '$(n) = 3' 'SHELL = /bin/sh  # comment' '.DEFAULT_GOAL = goal  # comment' \
    'export x  ' 'vpath %.c d  ' '$(info [$(x)] [$(y)] [$(v)])  ' \
    'all: ; @echo all' 'goal: ; @echo goal | cat' >"$WORK/directives.mk"
check "blanks: after a directive and a name" "[1] [yy] [3]
goal" <"$WORK/directives.mk"

# The default goal: the value of .DEFAULT_GOAL is expanded when it is used,
# and has one name; an empty one leaves the choice to the rules.
check "default goal: a reference" "all" <<'EOF'
.DEFAULT_GOAL = $(G)
x: ; @echo x
all: ; @echo all
G = $(H)
H = all
EOF
check "default goal: a reference, expanded at once" "all" <<'EOF'
G = all
.DEFAULT_GOAL := $(G)
G = x
x: ; @echo x
all: ; @echo all
EOF
check "default goal: blanks around the name" "all" <<'EOF'
E =
.DEFAULT_GOAL = $(E) all $(E)
x: ; @echo x
all: ; @echo all
EOF
check "default goal: a reference to nothing" "x" <<'EOF'
.DEFAULT_GOAL = $(G)
x: ; @echo x
all: ; @echo all
EOF
check "default goal: two names" \
"make: *** .DEFAULT_GOAL contains more than one target.  Stop." <<'EOF'
G = x all
.DEFAULT_GOAL = $(G)
x: ; @echo x
all: ; @echo all
EOF
check "default goal: a goal of the command line" "x" x <<'EOF'
.DEFAULT_GOAL = x all
x: ; @echo x
all: ; @echo all
EOF
check "default goal: of the command line" "all" .DEFAULT_GOAL=all <<'EOF'
.DEFAULT_GOAL = x
x: ; @echo x
all: ; @echo all
EOF
check "default goal: emptied on the command line" "x" .DEFAULT_GOAL= <<'EOF'
x: ; @echo x
all: ; @echo all
EOF

# A makefile sees the goal that was chosen, and starts the choice again.
check "default goal: what a makefile sees" "[]
[foo]
[]
[bar]
[foo]
foo" <<'EOF'
$(info [$(.DEFAULT_GOAL)])
.PHONY: foo
.hidden: ;
foo baz: ; @echo $@
$(info [$(.DEFAULT_GOAL)])
.DEFAULT_GOAL :=
$(info [$(.DEFAULT_GOAL)])
bar other: ; @echo $@
$(info [$(.DEFAULT_GOAL)])
.DEFAULT_GOAL := foo
last: ; @echo $@
$(info [$(.DEFAULT_GOAL)])
EOF
check "default goal: emptied, then the next rule" "bar" <<'EOF'
foo: ; @echo $@
.DEFAULT_GOAL :=
bar: ; @echo $@
last: ; @echo $@
EOF
check "default goal: a name with a blank" "a b" <<'EOF'
a\ b: ; @echo $@
EOF

# After a ; in the value of a target's variable a # starts no comment; before
# it, it does, and an escaped ; is a ; of the value.
check "target variable: ; and #" "[a;b # c] [a;b c # d] [e ] [a;b;c # d] [a;b ]" <<'EOF'
all: V = a;b # c
all: W := a;b \
	c # d
all: X = e # f;g
all: Y = a\;b;c # d
all: Z = $(subst x,;,axb) # c
all: ; $(info [$(V)] [$(W)] [$(X)] [$(Y)] [$(Z)]) @:
EOF

# \; is a ; of a name, and two backslashes before a ; are one.
check "escape: ; in a rule" "<a;b>
<c;d>
[a;b c;d]" <<'EOF'
all: a\;b c$(EMPTY)\;d; $(info [$^]) @:
a\;b c\;d: ; $(info <$@>) @:
EOF
check "escape: ; without a recipe on the line" "<a;b>
[a;b]" <<'EOF'
all: a\;b # comment; no recipe
	$(info [$^]) @:
a\;b:
	$(info <$@>) @:
EOF
check "escape: a backslash before ;" "<a\>
[a\]" <<'EOF'
all: a\\;$(info [$^]) @:
%: ; $(info <$@>) @:
Makefile: ;
EOF

# \: is a : of a name, in a target, a prerequisite, a target pattern and the
# value of a variable; two backslashes before a : are one.
check "escape: : in a rule" "<x:y z>
<c>
[a:b] [x:y c]
<c:d>
<e:f.o e.c>
<e\:g>" <<'EOF'
T = x\:y
all: a\:b c\:d e\:f.o e\\\:g
a\:b: $(T) c ; $(info [$@] [$^]) @:
$(T): V = z
x\:y: ; $(info <$@ $(V)>) @:
c: ; $(info <$@>) @:
c\:d e\\\:g:: ; $(info <$@>) @:
e\:f.o: e\:%.o: e.c ; $(info <$@ $<>) @:
e.c: ;
EOF
check "escape: a backslash before :" "[all\] [b]" <<'EOF'
all\\: b ; $(info [$@] [$^]) @:
b: ;
EOF
check "escape: := is an assignment" "[b] [c]" <<'EOF'
a\:=b
a\::=c
$(info [b] [$(a\)])
all: ; @:
EOF

# Brackets outside a reference are characters of a name.
check "brackets: in a rule" "<(x>
<{y>
<)z>
<\$(w>
[(x {y )z \$(w]" <<'EOF'
all: (x {y )z $$(w; $(info [$^]) @:
(x {y: ; $(info <$@>) @:
)z $$(w: ; $(info <$@>) @:
EOF

# Text after endif is said and ignored, also where lines are not used.
check "endif: text after it" \
"Makefile:2: extraneous text after 'endif' directive
Makefile:5: extraneous text after 'endif' directive
yes" <<'EOF'
ifeq (a,a)
endif foo
ifeq (a,b)
ifeq (a,a)
endif foo # comment
endif# comment
all: ; @echo yes
EOF

# So is text after else, where the branch is that of an else, and after the
# two sides of a condition, define and endef.  A comment is no text.
check "directives: text after them" \
"Makefile:1: extraneous text after 'ifeq' directive
Makefile:3: extraneous text after 'else' directive
Makefile:6: extraneous text after 'ifneq' directive
Makefile:10: extraneous text after 'else' directive
Makefile:13: extraneous text after 'define' directive
Makefile:15: extraneous text after 'endef' directive
[2] [1] [d] [e]" <<'EOF'
ifeq (a,b) x y
A = 1
else foo # comment
A = 2
endif # comment
ifneq "a" "a" z
endif
ifeq (a,a) # comment
B = 1
else bar
B = 2
endif
define D := q
d
endef z
define E
e
endef # comment
$(info [$(A)] [$(B)] [$(D)] [$(E)])
all: ; @:
EOF

# ifdef takes one name, which may have a blank inside a reference.
check "ifdef: one name" "[one] [none]" <<'EOF'
one = 1
ifdef $(or one,no such) # comment
A = one
endif
ifndef $(if ,a b)
B = none
endif
$(info [$(A)] [$(B)])
all: ; @:
EOF
check "ifdef: two names" "Makefile:1: *** invalid syntax in conditional.  Stop." <<'EOF'
ifdef A B
endif
EOF
check "ifndef: two names" "Makefile:1: *** invalid syntax in conditional.  Stop." <<'EOF'
ifndef $(A) B
endif
EOF

# The word of a directive is a name when an operator or a : is after it.
check "names: words of directives" "1b 2b 3 4 5 6 7 8 9 10 11 12 13
export
private
override
include
7" <<'EOF'
export = 1
override := 2
unexport += 3
define ?= 4
include = 5
ifeq = 6
ifdef := 7
else = 8
endif = 9
vpath != echo 10
private = 11
undefine ::= 12
sinclude = 13
export export = 1b
override override = 2b
$(info $(export) $(override) $(unexport) $(define) $(include) $(ifeq) \
    $(ifdef) $(else) $(endif) $(vpath) $(private) $(undefine) $(sinclude))
all: export override include
	@echo "$$export"
export : ; @echo $@
override : private ; @echo $@
include : ; @echo $@
private: ; @echo $@
all: export = 7
EOF

# After undefine a variable is as if it was never set, a built-in one too; one
# of the command line takes override undefine.  Its name may have a blank.
check "undefine" "[] [] undefined undefined [x]
[] [1] [] [5]" O=1 P=2 <<'EOF'
undefine CC
A = 1
undefine  A # comment
define a b
x
endef
$(info [$(CC)] [$(A)] $(origin A) $(flavor CC) [$(a b)])
N = a b
undefine $(N)
undefine O
override undefine P
undefine nothing
A ?= 5
$(info [$(a b)] [$(O)] [$(P)] [$(A)])
all: ; @:
EOF
check "undefine: no name" "Makefile:1: *** empty variable name.  Stop." <<'EOF'
undefine $(X)
EOF

# Bb and CA have the same hash, as Cb and DA do: one of a pair goes and the
# other stays, whichever was set first.
check "undefine: names with the same hash" "[undefined] [2] [3] [undefined]" <<'EOF'
Bb = 1
CA = 2
Cb = 3
DA = 4
undefine Bb
undefine DA
$(info [$(origin Bb)] [$(CA)] [$(Cb)] [$(origin DA)])
all: ; @:
EOF

# A value may assign to its own variable, or undefine it, when it is
# expanded, so that it is made only once.
check "eval: a variable in its own value" \
"[abc] abc <abc> longer than it was before, to move it
first 1 again, and longer than it was before 2 [] []
hi
hello" <<'EOF'
X = $(eval X := abc)[$(X)]
Y = $(eval Y = longer than it was before, to move it)<$(X)>
f = $(eval f = again, and longer than it was before $$1)first $1
U = $(eval undefine U)[$(U)]
SHELL = $(eval SHELL := /bin/sh)$(SHELL)
$(info $(X) $(X) $(Y) $(Y))
$(info $(call f,1) $(call f,2) $(U) [$(U)])
$(info $(shell echo hi))
all: ; @echo hello
EOF
mkdir -p "$WORK/$((COUNT + 1))/d"
: >"$WORK/$((COUNT + 1))/d/x.c"
check "eval: VPATH in its own value" "d/x.c" <<'EOF'
VPATH = $(eval VPATH := d and longer than it was before, to move it)d
all: x.c ; @echo $^
EOF
check "eval: MAKEFILE_LIST while the makefiles are made" "Makefile
two.mk
all" <<'EOF'
MAKEFILE_LIST += two.mk
all: ; @echo all
Makefile two.mk: now ; $(info $@) $(eval MAKEFILE_LIST := longer than before) @:
now: ;
EOF

# A variable that reaches itself through what a target's += adds to is told.
check "eval: a loop through a target's +=" \
"make: *** Recursive variable 'V' references itself (eventually).  Stop." <<'EOF'
V = $(W)
W = $(V)x
all: V += y
all: ; @echo '$(V)'
EOF

# A SHELL that a command finds is found by /bin/sh.
check "SHELL: from \$(shell)" "hi
hello" <<'EOF'
export SHELL = $(shell command -v sh)
$(info $(shell echo hi))
all: ; @echo hello
EOF

# Only the brackets a reference is written with hide the commas of its
# function.
check "arguments: other brackets" "[axb] [a#b] [4] [x{y]" <<'EOF'
a := ${subst (,x,a(b}
b := $(subst {,#,a{b)
c := $(words a } # b)
d := $(if x,x{y,z})
$(info [$(a)] [$(b)] [$(c)] [$(d)])
all: ; @:
EOF
check "arguments: a comma in another bracket" \
"Makefile:1: *** unterminated call to function 'if': missing '}'.  Stop." <<'EOF'
a := $(subst ${if x,;},y,a;b)
all: ; @:
EOF

# A backslash makes a blank or a | a character of a name, also one that comes
# from a variable; a | in a reference starts no order-only prerequisites.
check "escape: a blank and | in a rule" "<a b>
<c|d>
<v w>
<p>
<o o>
[a b c|d v w p] [o o] [a b]" <<'EOF'
N = v\ w
all: a\ b c\|d $(N) $(shell echo p | cat) | o\ o ; $(info [$^] [$|] [$<]) @:
a\ b $(N): ; $(info <$@>) @:
c\|d p o\ o: ; $(info <$@>) @:
EOF
check "escape: backslashes that stay" "<a\\\\>
<b>
<c\\d>
<e\\\\f>" <<'EOF'
all: a\\ b c\d e\\f ; @:
%: ; $(info <$@>) @:
Makefile: ;
EOF

# A backslash quotes a % in a pattern and in the name of a target; of two
# before the % that stands for any text one goes, and those after it stay.
mkdir -p "$WORK/$((COUNT + 1))/src"
: >"$WORK/$((COUNT + 1))/src/v%1.c"
check "escape: % in a pattern" \
"[r%1 r%2] [a%1] [a2 p%x\\\\]
<a%b>
<x%1.o y%1.c>
<s%2.o t%2.c>
[a%b x%1.o s%2.o src/v%1.c]" <<'EOF'
.SECONDARY:
P = a%1 a2
vpath v\%%.c src
all: a%b x%1.o s%2.o v%1.c ; $(info [$^]) @:
a\%b: ; $(info <$@>) @:
x\%%.o: y\%%.c ; $(info <$@ $<>) @:
y\%1.c: ;
s\%2.o: s\%%.o: t\%%.c ; $(info <$@ $<>) @:
t\%2.c: ;
$(info [$(patsubst a\%%,r\%%,a%1 a%2)] [$(filter a\%%,$(P))] [$(filter-out a\%%,$(P)) $(patsubst %x,p\%%x\\,x)])
EOF

# Of two backslashes before a | one goes, and the | starts the order-only
# prerequisites.
check "escape: two backslashes before |" "[a\\] [b]" <<'EOF'
all: a\\|b ; $(info [$^] [$|]) @:
a\\ b: ;
%: ;
EOF

# A % is quoted among the order-only prerequisites of a pattern rule and in
# the target of a variable too; the prerequisites of another rule keep the
# backslash.
check "escape: % in order-only prerequisites" "<p%x.d>
[p%x.d]
<q%y.d>
[q%y.d]" -r <<'EOF'
all: x.o y.a
%.o: | p\%%.d ; $(info [$|]) @:
y.a: %.a: | q\%%.d ; $(info [$|]) @:
p\%x.d q\%y.d: ; $(info <$@>) @:
EOF
check "escape: % in the target of a variable" "[1]" <<'EOF'
all: a%b
a\%b: V = 1
a\%b: ; $(info [$(V)]) @:
EOF
check "escape: % in a prerequisite" \
"make: *** No rule to make target 'a\\%b', needed by 'all'.  Stop." <<'EOF'
all: a\%b
a\%b: ; @:
EOF

# A name among both kinds of prerequisites is in both lists, once in each.
check "names: both kinds of prerequisites" "[b a] [c b] [b a b]" <<'EOF'
all: b a b | c b c ; $(info [$^] [$|] [$+]) @:
a b c: ;
EOF

# The environment of a recipe is made once, for its first command, and not
# at all for a recipe that runs nothing.
check "environment: made once" "made
v
v" <<'EOF'
export V = $(info made)v
all: a b
	@echo "$$V"
	@echo "$$V"
a b: ;
EOF

# The targets read first are found again after the table has grown for
# those of the lines after them.
{
	printf 'all: first last ; @echo $(words $^)\nfirst: ; @echo $@\n'
	awk 'BEGIN { for (i = 0; i < 5000; i++) printf "t%d: ;\n", i }'
	printf 'last: first'
	awk 'BEGIN { for (i = 0; i < 5000; i++) printf " t%d", i }'
	printf ' ; @echo $(words $^)\n'
} >"$WORK/many.mk"
check "many targets" "first
5001
2" <"$WORK/many.mk"

# A line with two words before its = is no assignment: here it is a rule
# whose recipe is A=1, or not make at all.
check "assignment: two words" "1
[x b=c]" <<'EOF'
R = all:
$(R) ; @A=1; echo $$A; echo '[$^]'
$(R) x b=c
x b=c:
EOF
check "assignment: two words of a variable" "1" <<'EOF'
N = a b
$(N) = 1
$(info $($(N)))
all: ; @:
EOF
check "assignment: two words and no rule" \
"Makefile:1: *** missing separator.  Stop." <<'EOF'
a b = 1
all: ; @:
EOF

# Two words before a := make it a rule for them with an assignment that has
# no name, which is an error and not a line without effect.
check "assignment: two words and :=" \
"Makefile:1: *** empty variable name.  Stop." <<'EOF'
FOO BAR := 1
all: ; @:
EOF
check "assignment: two words and ::=" \
"Makefile:1: *** empty variable name.  Stop." <<'EOF'
FOO BAR ::= 1
all: ; @:
EOF
check "assignment: two words of a variable and :=" \
"Makefile:2: *** empty variable name.  Stop." <<'EOF'
N = a b
$(eval $(N)_X := 5)
all: ; @:
EOF

# export and override come before a name in either order, also before define
# and in the assignment of a target; without an assignment they are names.
check "assignment: export and override" \
"[override override override override]
1 2 c d
[3 4 5 6]
exported too" A=0 B=0 C=0 D=0 V=0 W=0 X=0 <<'EOF'
override export A = 1
export override B = 2
override export define C
c
endef
export override define D
d
endef
export override Y
Y = exported
N = override
$(N) = too
$(info [$(origin A) $(origin B) $(origin C) $(origin D)])
all: override V = 3
all: export override W = 4
all: override export X = 5
all: export Z = 6
all:
	@echo "$$A $$B $$C $$D"; echo '[$(V) $(W) $(X) $(Z)]'
	@echo "$$Y $$override"
EOF

# A pattern rule replaces the one before it with the same patterns, at its
# own place; without a recipe it cancels it, and a built-in rule too.
: >"$WORK/x.c"
check "pattern rule: replaced" "two x.a
other x.b" -r VPATH="$WORK" <<'EOF'
all: x.a x.b
%.a: %.c ; @echo one $@
%.a: %.c ; @echo two $@
%.b: %.c ; @echo one $@
%.b: ; @echo other $@
%.b: %.c ; @echo two $@
EOF
check "pattern rule: canceled" "x.a:
make: *** No rule to make target 'x.b', needed by 'all'.  Stop." \
    -r VPATH="$WORK" <<'EOF'
all: x.a x.b
%.a %.d: %.c ; @echo x.a:
%.a: %.c
%.b: %.c ; @echo one $@
%.b: %.c
EOF
check "pattern rule: a built-in one canceled" \
"make: *** No rule to make target 'x.o', needed by 'all'.  Stop." \
    VPATH="$WORK" <<'EOF'
all: x.o
%.o: %.c
EOF

# A rule with several target patterns is replaced and canceled whole, by one
# with the same patterns.
check "pattern rule: several patterns replaced" "two x.a
two y.b" -r VPATH="$WORK" x.a y.b <<'EOF'
%.a %.b: %.c ; @echo one $(filter x.a y.b,$@); touch x.a x.b y.a y.b
%.a %.b: %.c ; @echo two $(filter x.a y.b,$@); touch x.a x.b y.a y.b
y.c: ;
EOF
check "pattern rule: several patterns canceled" \
"make: *** No rule to make target 'x.b'.  Stop." \
    -r VPATH="$WORK" x.b <<'EOF'
%.a %.b: %.c ; @echo one $@
%.a %.b: %.c
EOF

# Of the suffix rules only a built-in one goes with the pattern rule that
# says the same.
check "pattern rule: a suffix rule of the makefile stays" "own x.o" \
    VPATH="$WORK" <<'EOF'
all: x.o
.c.o: ; @echo own $@
%.o: %.c
EOF

# The lines of a define are those of a recipe: the tab after a
# backslash-newline goes.
check "define: a line that goes on" "echo 'a \\
	b'
a \\
	b
echo 'c \\
	d'
c \\
	d" SHELL=/bin/sh <<'EOF'
define F
echo 'a \
		b'
endef
all:
	$(F)
	echo 'c \
		d'
EOF

# A ./ before the pattern of vpath goes, as the one before a name does.
mkdir -p "$WORK/$((COUNT + 1))/src"
: >"$WORK/$((COUNT + 1))/src/x.c"
check "vpath: ./ before the pattern" "src/x.c" <<'EOF'
vpath ./%.c src
all: ./x.c ; @echo $^
EOF
mkdir -p "$WORK/$((COUNT + 1))/src"
: >"$WORK/$((COUNT + 1))/src/x.c"
check "vpath: ./ before a pattern to forget" \
"make: *** No rule to make target 'x.c', needed by 'all'.  Stop." <<'EOF'
vpath %.c src
vpath ./%.c
all: x.c ; @echo $^
EOF

# The lines of a file may end with CR LF: a directive, a value, a define, a
# recipe and a line that goes on have no CR.  One elsewhere stays.
CR=$(printf '\r')
printf '%s\r\n' 'A = x' 'ifeq ($(A),x)' 'B = y' 'else' 'endif' 'define C' 'c' \
    'd' 'endef' '' 'D = a \' '  b' "E = \$(words ${CR}1)" 'all: b' \
    '	@echo "[$(A)] [$(B)] [$(D)]" | tr -cd "\r" | wc -c | tr -d " "; \' \
    '	echo e' 'b: ; $(info [$(C)]) @:' >"$WORK/crlf.mk"
check "crlf: line ends" "[c
d]
0
e" <"$WORK/crlf.mk"

# In the text of $(eval) a CR is a character, also at the end of a line.
check "crlf: eval" "[x<CR>] [y]" <<'EOF'
CR := $(shell printf '\r')
define NEWLINE


endef
$(eval A := x$(CR)$(NEWLINE)B := y)
$(info [$(subst $(CR),<CR>,$(A))] [$(B)])
all: ; @:
EOF

# Of the blanks around the two sides of ifeq (a,b) only those after b are
# part of what is compared.
check "ifeq: blanks" "same same differs" <<'EOF'
E :=
B := y $(E)
ifeq (  $(B)  ,  y )
R += same
endif
ifeq ($(B),$(B))
R += same
endif
ifneq (y,y )
R += differs
endif
$(info $(R))
all: ; @:
EOF

# A private variable of a target is its own: the prerequisites see what they
# would see without it.
check "private: a target's variable" "b []
all [1]" <<'EOF'
all: private X = 1
all: b ; @echo "all [$(X)]"
b: ; @echo "b [$(X)]"
EOF
check "private: the global value below a target's" "b [global]
all [own]" <<'EOF'
X = global
all: private X = own
all: b ; @echo "all [$(X)]"
b: ; @echo "b [$(X)]"
EOF
check "private: further down, beside one that is inherited" "c [] [2]
b [] [2]
all [1] [2]" <<'EOF'
all: private X = 1
all: Y = 2
all: b ; @echo "all [$(X)] [$(Y)]"
b: c ; @echo "b [$(X)] [$(Y)]"
c: ; @echo "c [$(X)] [$(Y)]"
EOF
check "private: += of a target" "b [g]
all [g a]" <<'EOF'
X = g
all: private X += a
all: b ; @echo "all [$(X)]"
b: ; @echo "b [$(X)]"
EOF
check "private: += below a private one" "b [g c]
all [p]" <<'EOF'
X = g
all: private X = p
all: b ; @echo "all [$(X)]"
b: X += c
b: ; @echo "b [$(X)]"
EOF

# A private global variable is seen outside the recipes only.
check "private: a global variable" "2
[]" <<'EOF'
private Y = 2
$(info $(Y))
all: ; @echo "[$(Y)]"
EOF
check "private: := and override" "[x] [b] [c]
[] [] []" <<'EOF'
X := x
private A := $(X)
override private B = b
private override C = c
$(info [$(A)] [$(B)] [$(C)])
all: ; @echo "[$(A)] [$(B)] [$(C)]"
EOF
check "private: define" "[d] [e]
[] []" <<'EOF'
private define D
d
endef
override private define E
e
endef
$(info [$(D)] [$(E)])
all: ; @echo "[$(D)] [$(E)]"
EOF
check "private: export of a global one" "[1] [2]
[] []" <<'EOF'
export private Z = 1
private export W = 2
$(info [$(Z)] [$(W)])
all: ; @echo "[$$Z] [$$W]"
EOF
check "private: a name among those of export and unexport" "[3] [] [4]
[3] [4] []" <<'EOF'
V = 3
export private V
U = 4
export U
unexport private U
$(info [$(V)] [$(private)] [$(U)])
all: ; @echo "[$$V] [$(U)] [$$U]"
EOF
check "private: export of a target's" "u []
t [1]" <<'EOF'
t: export private W = 1
t: u ; @echo "t [$$W]"
u: ; @echo "u [$$W]"
EOF
check "private: in \$(call) and \$(foreach)" "[p] [p]
[] [tt]" <<'EOF'
private P = p
f = $(P)
g = $(T)
$(info [$(call f)] [$(foreach i,1,$(P))])
all: private T = t
all: ; @echo "[$(call f)] [$(foreach i,1,$(T))$(call g)]"
EOF
check "private: a grouped rule" "1
[v] []" <<'EOF'
private P = 1
$(info $(P))
all: V = v
all: a
a b &: ; @echo "[$(V)] [$(P)]"
EOF
check "private: the command line wins" "1
[1]" A=1 <<'EOF'
private A = 2
$(info $(A))
all: ; @echo "[$(A)]"
EOF
check "private: override above the command line" "1
[] [own]" O=9 <<'EOF'
override private O = 1
$(info $(O))
all: t ; @echo "[$(O)] $(R)"
t: O = own
t: ; @$(eval R = [$(O)])
EOF
check "private: a variable and a target of that name" "private
other
[1] [2] [1]" <<'EOF'
private = 1
override = 2
export private
all: private other ; @echo "[$(private)] [$(override)] [$$private]"
private other: ; @echo $@
EOF

# A define with words before it is one too where it is only passed over: in a
# branch that is not used, and inside another define.
check "define: with words before it, in a branch that is not used" "ok" <<'EOF'
ifeq (a,b)
private define A
else
endif
endef
override define B
else
endef
export define C
endif
endef
override export private define D
else
endef
endif
$(info ok)
all: ; @:
EOF
check "define: with words before it, inside another" "private define I
export define J
endef
endef
x
[y]" <<'EOF'
define O
private define I
export define J
endef
endef
x
endef
$(info $(value O))
$(info [y])
all: ; @:
EOF
# Among the names of unexport private is one too, also before define.
check "define: with private, among the names of unexport" "[] []" \
    private=1 define=2 <<'EOF'
unexport private define
all: ; @echo "[$$private] [$$define]"
EOF
# After unexport it is the name of a variable, there as anywhere else.
check "define: after unexport" "unexport define
[y]" <<'EOF'
unexport define
ifeq (a,b)
unexport define
export unexport define A
override define B
unexport define
endef
endif
define O
unexport define
endef
$(info $(value O))
$(info [y])
all: ; @:
EOF

# $(file) writes, appends and reads a file.  nl is one newline.
check "file: write and read back" "[one]
1" <<'EOF'
$(file >f,one)
$(info [$(file <f)])
$(info $(shell wc -l <f | tr -d ' '))
all: ; @:
EOF
check "file: append" "[one
a
b]
3" <<'EOF'
define two
a
b
endef
$(file >f,one)
$(file >>f,$(two))
$(info [$(file <f)])
$(info $(shell wc -l <f | tr -d ' '))
all: ; @:
EOF
check "file: no newline after a text that ends in one" "1" <<'EOF'
define nl


endef
$(file >f,x$(nl))
$(info $(shell wc -l <f | tr -d ' '))
all: ; @:
EOF
check "file: one newline goes at a read" "[x
]" <<'EOF'
define nl


endef
$(file >f,x$(nl)$(nl))
$(info [$(file <f)])
all: ; @:
EOF
check "file: no text and an empty text" "[0] [1]" <<'EOF'
$(file >f)
$(file >g,)
$(info [$(shell wc -c <f | tr -d ' ')] [$(shell wc -c <g | tr -d ' ')])
all: ; @:
EOF
check "file: an append makes the file" "[x]" <<'EOF'
$(file >>new,x)
$(info [$(file <new)])
all: ; @:
EOF
check "file: a missing file reads as empty" "[]" <<'EOF'
$(info [$(file <none)])
all: ; @:
EOF
check "file: an empty file takes no newline from before it" "[x
]" <<'EOF'
define nl


endef
$(file >empty)
$(info [x$(nl)$(file <empty)])
all: ; @:
EOF
check "file: commas in the text" "[a,b]" <<'EOF'
$(file > f,a,b)
$(info [$(file <f)])
all: ; @:
EOF
check "file: wildcard sees the new file" "[]
[w1]" <<'EOF'
$(info [$(wildcard w*)])
$(file >w1,)
$(info [$(wildcard w*)])
all: ; @:
EOF
check "file: in a recipe, when its line comes" "1" <<'EOF'
all:
	$(file >r,1)
	@cat r
EOF
check "file: written with -n" "[x]
:" -n <<'EOF'
all:
	$(file >n,x)$(info [$(file <n)])@:
EOF
check "file: no operation" \
    "Makefile:1: *** file: invalid file operation: f.  Stop." <<'EOF'
$(file f)
all: ; @:
EOF
check "file: no name" "Makefile:1: *** file: missing filename.  Stop." <<'EOF'
$(file >)
all: ; @:
EOF
check "file: a text for a read" \
    "Makefile:1: *** file: too many arguments.  Stop." <<'EOF'
$(file <f,x)
all: ; @:
EOF
check "file: a file that cannot be opened" \
    "Makefile:1: *** open: no/f: No such file or directory.  Stop." <<'EOF'
$(file >no/f,x)
all: ; @:
EOF
check "file: a file that cannot be read" \
    "Makefile:1: *** read: .: Is a directory.  Stop." <<'EOF'
$(file <.)
all: ; @:
EOF
check "file: read open error other than ENOENT" \
    "Makefile:2: *** open: f/x: Not a directory.  Stop." <<'EOF'
$(file >f,x)
$(file <f/x)
all: ; @:
EOF
check "file: missing file reads as empty" "[]" <<'EOF'
$(info [$(file <no_such_file)])
all: ; @:
EOF
check "file: write, append and read round-trip" "[hello
world]" <<'EOF'
$(file >rt,hello)
$(file >>rt,world)
$(info [$(file <rt)])
all: ; @:
EOF
check "unknown function: expands silently to empty" "[]" <<'EOF'
$(info [$(no_such_func a b)])
all: ; @:
EOF

# Write failure under a 512-byte file size limit reports a write error and stops.
wfail_dir=$(mktemp -d "$WORK/file-wfail.XXXXXX") || exit 2
cat >"$wfail_dir/Makefile" <<'EOF'
BIG := $(shell awk 'BEGIN { for (i = 0; i < 2048; i++) printf "x" }')
$(file >big,$(BIG))
all: ; @:
EOF
wfail_out=$( (cd "$wfail_dir" && trap '' XFSZ && ulimit -f 1 && "$MAKE" -f Makefile 2>&1) )
wfail_rc=$?
case "$wfail_rc:$wfail_out" in
2:*"write: big:"*)
	echo "PASS: file: write failure under ulimit -f"
	;;
*)
	echo "FAIL: file: write failure under ulimit -f"
	echo "  rc=$wfail_rc out=[$wfail_out]"
	FAILED=$((FAILED + 1))
	;;
esac

# Repeated reads must close their streams so descriptors do not leak.
rfd_dir=$(mktemp -d "$WORK/file-rfd.XXXXXX") || exit 2
cat >"$rfd_dir/Makefile" <<'EOF'
$(file >one,ok)
LIST := 1 2 3 4 5 6 7 8 9 10
TEN := $(foreach a,$(LIST),$(foreach b,$(LIST),$(file <one)))
$(info $(words $(TEN)))
all: ; @:
EOF
rfd_out=$( (cd "$rfd_dir" && ulimit -n 32 && "$MAKE" -f Makefile 2>&1) )
rfd_rc=$?
if [ "$rfd_rc" -eq 0 ] && [ "$rfd_out" = "100" ]; then
	echo "PASS: file: repeated reads do not leak file descriptors"
else
	echo "FAIL: file: repeated reads do not leak file descriptors"
	echo "  rc=$rfd_rc out=[$rfd_out]"
	FAILED=$((FAILED + 1))
fi

# repeat COUNT TEXT: the text that many times, without a newline.
repeat() {
	awk -v count="$1" -v text="$2" \
	    'BEGIN { for (i = 0; i < count; i++) printf "%s", text }'
}

# A long run of backslashes is read once, not again from each of them: what
# takes a fraction of a second would take minutes.  The awk of repeat reads
# \\ as one.
LIMIT=10
{
	printf 'A := '
	repeat 300000 '\\'
	printf 'z # comment\n$(info $(words $(A)) $(patsubst %%z,z,$(A)))\n'
	printf 'all: ; @:\n'
} >"$WORK/long.mk"
check "long: backslashes in a value" "1 z" <"$WORK/long.mk"
{
	printf 'all: ; @echo ran\nx: y'
	repeat 300000 '\\'
	printf 'z ; w\nx'
	repeat 300000 '\\'
	printf ': y\n'
} >"$WORK/long.mk"
check "long: backslashes in a rule" "ran" <"$WORK/long.mk"
{
	printf 'A := '
	repeat 200000 '$(a)'
	printf ' # x\n$(info [$(A)])\nall: '
	awk 'BEGIN { for (i = 0; i < 100000; i++) printf "f%d ", i }'
	printf '; @echo $(words $^) $(words $?) $(lastword $+)\nf%%: ;\n'
} >"$WORK/long.mk"
check "long: references and prerequisites" "[ ]
100000 100000 f99999" <"$WORK/long.mk"
LIMIT=60

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
