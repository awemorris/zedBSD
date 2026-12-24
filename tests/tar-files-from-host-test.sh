#!/bin/sh
# Host test of tar's lists of names (-T, --files-from, --null,
# --verbatim-files-from): which files are archived, which members are
# selected, and what happens to a list that cannot be used.
#
#   sh tests/tar-files-from-host-test.sh [WORKDIR]
#
# Builds the pax program for the host from this tree under ASan and UBSan and
# runs it by the name tar in WORKDIR (default: a new directory under
# build/tmp, whose path is printed).  When the host has GNU tar, the names it
# archives from the same list are compared where the two are meant to agree.
# SRC_PAX names another directory of the source to test.
# Nothing of WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SRC_PAX:-$ROOT/userland/base/pax}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tar-files-from.XXXXXX")}
mkdir -p "$WORK/bin/bad" "$WORK/run"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$SOURCE"/*.c "$ROOT/userland/base/common/multibyte.c" -o "$WORK/bin/tar" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
TAR=$WORK/bin/tar

# A tar for which a list named *.bad breaks off in its second line with a read
# error, after which the file says that it is at its end.  It reads the lists
# with the getdelim of src/libc, which returns the piece it has read and tries
# again when called again; that of the host may do neither.
cat >"$WORK/bad-list.c" <<'EOF'
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#define getdelim read_line

ssize_t read_line(char **line, size_t *capacity, int delimiter, FILE *file);
FILE *open_list(const char *path, const char *mode);

/* Gives "a\nb" first, then an error, then the end of the file. */
static ssize_t
bad_read(void *cookie, char *buffer, size_t size)
{
	int *step = cookie;

	(void)size;
	(*step)++;
	if (*step == 1) {
		memcpy(buffer, "a\nb", 3);
		return 3;
	}
	if (*step == 2) {
		errno = EIO;
		return -1;
	}
	return 0;
}

/* Opens a file as fopen does, or a list that cannot be read to its end. */
FILE *
open_list(const char *path, const char *mode)
{
	static int step;
	cookie_io_functions_t functions = { .read = bad_read };
	size_t length = strlen(path);

	step = 0;
	if (length > 4 && strcmp(path + length - 4, ".bad") == 0)
		return fopencookie(&step, mode, functions);
	return fopen(path, mode);
}

EOF
awk '/^ssize_t$/ { held = $0; next }
    held != "" && $0 == "getdelim(" { print held; on = 1 }
    { held = "" }
    on { print } on && /^}$/ { exit }' "$ROOT/src/libc/openbsd.c" >>"$WORK/bad-list.c"
{ grep -q '^getdelim($' "$WORK/bad-list.c" &&
    $CC -std=c11 -O1 -g -Wall -Wextra -Werror -c "$WORK/bad-list.c" -o "$WORK/bad-list.o" &&
    $CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -Dfopen=open_list -Dgetdelim=read_line \
    -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$SOURCE"/*.c "$ROOT/userland/base/common/multibyte.c" "$WORK/bad-list.o" -o "$WORK/bin/bad/tar"; } >"$WORK/build-bad.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build-bad.log"
	exit 1
}
GNU=
case $(tar --version 2>/dev/null) in
*GNU*)
	GNU=$(command -v tar)
	;;
*)
	echo "NOTE: no GNU tar here: nothing is compared with it"
	;;
esac

FAILED=0
# report NAME EXPECTED GOT: PASS when the two are the same.
report() {
	if [ "$3" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		echo "  expected: $2"
		echo "  got:      $3"
		FAILED=1
	fi
}

# names ARCHIVE: the names in an archive, on one line.
names() {
	"$TAR" tf "$1" | tr '\n' ' '
}

# create NAME EXPECTED ARGUMENT...: creates out.tar with -c and the arguments;
# EXPECTED is the exit status and the names.  Standard input is the caller's.
create() {
	label=$1
	expected=$2
	shift 2
	: >out.tar
	status=0
	"$TAR" -c -f out.tar "$@" 2>err || status=$?
	report "$label" "$expected" "$status: $(names out.tar)"
}

# same NAME ARGUMENT...: GNU tar archives the same names and ends the same way.
same() {
	label=$1
	shift
	[ -n "$GNU" ] || return 0
	ours=0
	"$TAR" -c -f ours.tar "$@" 2>/dev/null || ours=$?
	theirs=0
	"$GNU" -c -f theirs.tar "$@" 2>/dev/null || theirs=$?
	report "GNU tar: $label" \
	    "$theirs: $("$GNU" --quoting-style=literal -tf theirs.tar | sed 's,/$,,')" \
	    "$ours: $("$GNU" --quoting-style=literal -tf ours.tar | sed 's,/$,,')"
}

# refused NAME WORD ARGUMENT...: tar ends with 2, says WORD, and leaves the
# archive it was to write as it was.
refused() {
	label=$1
	word=$2
	shift 2
	echo kept >kept.tar
	status=0
	"$TAR" -c -f kept.tar "$@" 2>err || status=$?
	said=no
	grep -q -- "$word" err && said=yes
	report "$label" "2 yes kept" "$status $said $(cat kept.tar)"
}

cd "$WORK/run" || exit 1
mkdir -p d/sub e
for file in a b 'c c' d/x d/sub/y e/z ./-dash 'g[1]' 'b\n'; do
	echo "$file" >"$file"
done
echo cr >"$(printf 'cr\r')"
echo nl >"$(printf 'n\nl')"

# What a line is.
printf 'a\nc c\nb' >l1
create "a name a line, no newline at the end" "0: a c c b " -T l1
same "a name a line" -T l1
printf '\na\n\n\nb\n\n' >l2
create "empty lines" "0: a b " --files-from=l2
same "empty lines" -T l2
printf 'cr\r\n' >l3
create "a carriage return is a part of the name" "0: $(printf 'cr\r') " --files-from l3
same "a carriage return" -T l3
printf 'a\r\nb\n' >l4
"$TAR" -c -f out.tar -T l4 2>/dev/null
report "a line that ends with CR LF names no file a" "2: b " "$?: $(names out.tar)"
printf 'nosuch\na\n' >l5
create "a name that is no file" "2: a " -T l5
same "a name that is no file" -T l5
create "an operand that is no file" "2: a b " a nosuch b
same "an operand that is no file" a nosuch b
printf 'b\\n\n' >l6
create "a backslash is a part of the name" '0: b\n ' -T l6
printf 'd\n' >l7
create "a directory brings what is under it" "0: $(names out.tar >/dev/null; "$TAR" -c d | "$TAR" t | tr '\n' ' ')" -T l7

# A long list, and a long line.
i=0
while [ $i -lt 5000 ]; do
	echo a
	i=$((i + 1))
done >l8
status=0
"$TAR" -c -f out.tar -T l8 || status=$?
report "5000 names" "0 5000" "$status $("$TAR" tf out.tar | wc -l | tr -d ' ')"
{ printf './%.0s' $(seq 1 5000); echo a; } >l9
"$TAR" -c -f out.tar -T l9 2>err
report "a line of 10001 bytes fails as a file alone" 2 $?

# Where the list stands.
printf 'a\n' >la
create "among the operands" "0: b a e e/z " b -T la e
same "among the operands" b -T la e
printf 'x\n' >lx
create "after -C" "0: x " -C d -T lx
same "after -C" -C d -T lx
create "before a -C" "0: a z " -T la -C e z
create "two lists" "0: a b a " -T la b -T la
status=0
"$TAR" cfT out.tar la 2>err || status=$?
report "bundled letters" "0: a " "$status: $(names out.tar)"
status=0
"$TAR" -cf out.tar -Tla 2>err || status=$?
report "joined to its letter" "0: a " "$status: $(names out.tar)"
"$TAR" -c -T la >out.tar
report "the archive on standard output" "a " "$(names out.tar)"

# Standard input.
printf 'a\nb\n' >lab
create "standard input" "0: a b " -T - <lab
create "standard input, long" "0: a b " --files-from=- <lab
refused "standard input twice" "asked for twice" -T - -T - <lab
"$TAR" -c -f all.tar a b d e 'g[1]'
status=0
"$TAR" -t -T - <all.tar >out 2>err || status=$?
report "the archive and the list both on standard input" "2 0 tar: standard input is asked for twice" \
    "$status $(wc -c <out | tr -d ' ') $(cat err)"

# Names that begin with a dash.
printf 'a\n-dash\n' >ld
refused "a line that begins with a dash" "ld:2: -dash" -T ld
printf '  -C d\nx\n' >ldc
refused "an option in a list" "ldc:1:" -T ldc
create "--verbatim-files-from" "0: a -dash " --verbatim-files-from -T ld
same "--verbatim-files-from" --verbatim-files-from -T ld
refused "--verbatim-files-from is not for the list before it" "ld:2: -dash" -T ld --verbatim-files-from -T la
create "--verbatim-files-from is for the list after it" "0: a a -dash " -T la --verbatim-files-from -T ld
printf './-dash\n' >lds
create "./ before the dash" "0: -dash " -T lds
refused "--verbatim-files-from too late" "must come before" -T ld --verbatim-files-from

# Names that end with a NUL.
printf 'a\0-dash\0\0n\nl\0b' >l0
create "--null" "0: a -dash n l b " --null -T l0
same "--null" --null -T l0
create "--null is for the lists after it" "0: a a -dash n l b " -T la --null -T l0
refused "--null too late" "must come before" -T l0 --null
refused "a NUL without --null" "use --null" -T l0
status=0
"$TAR" -c -f out.tar --null=1 a 2>err || status=$?
report "--null takes no value" 2 "$status"
create "--null without a list" "0: a " --null a

# A list of nothing, and one that cannot be read.
: >lempty
create "an empty list" "0: " -T lempty
same "an empty list" -T lempty
printf '\n\n' >lblank
create "a list of empty lines" "0: " -T lblank
refused "no list and no operand" "empty archive"
refused "a list that is not there" "nosuchlist" -T nosuchlist
refused "a list that is a directory" "list of names" -T d
echo kept >kept.tar
status=0
"$WORK/bin/bad/tar" -c -f kept.tar -T cut.bad 2>err || status=$?
report "a list whose reading fails in a line" "2 kept 1" "$status $(cat kept.tar) $(grep -c 'cut.bad: .*[Ii]nput/output error' err)"
status=0
"$TAR" -c -f out.tar -T 2>err || status=$?
report "-T with nothing after it" 2 "$status"

# Appending.
"$TAR" -c -f app.tar e/z
printf 'a\nb\n' >lab
status=0
"$TAR" -r -f app.tar -T lab || status=$?
report "-r" "0: e/z a b " "$status: $(names app.tar)"
status=0
"$TAR" -r -f app.tar nosuch d/x 2>err || status=$?
report "-r of a name that is no file" "2: e/z a b d/x " "$status: $(names app.tar)"
"$TAR" -r -f app.tar -T lempty
report "-r of an empty list" "0: e/z a b d/x " "$?: $(names app.tar)"
"$TAR" -r -f new.tar -T nosuchlist 2>/dev/null
report "-r with no list makes no archive" "2 no" "$? $([ -e new.tar ] && echo yes || echo no)"

# Selecting members.
# selected NAME EXPECTED ARGUMENT...: lists all.tar with the arguments.
selected() {
	label=$1
	expected=$2
	shift 2
	status=0
	"$TAR" -t -f all.tar "$@" >out 2>err || status=$?
	report "$label" "$expected" "$status: $(tr '\n' ' ' <out)"
}
printf 'b\nd/sub/\n' >lt
selected "-t selects the names and what is under them" "0: b d/sub d/sub/y " -T lt
selected "-t with an operand too" "0: a b d/sub d/sub/y " a -T lt
printf 'g[1]\n' >lg
selected "-t of a name with brackets" "0: g[1] " -T lg
selected "-t of an empty list" "0: $(names all.tar)" -T lempty
selected "-t of a list that is not there" "2: " -T nosuchlist
mkdir -p x1
status=0
"$TAR" -x -f all.tar -C x1 -T lt || status=$?
report "-x" "0 b d d/sub d/sub/y" "$status $(cd x1 && echo b* d d/* d/sub/*)"
mkdir -p x2
printf 'a\n' | "$TAR" -x -f all.tar -T - -C x2
report "-x from standard input" "0 a" "$? $(cd x2 && echo *)"

echo "----"
if [ "$FAILED" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL"
fi
exit "$FAILED"
