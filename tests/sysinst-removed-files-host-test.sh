#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Host test of the pass that removes a program the base system no longer has:
# the pass takes away a stock copy in /usr/bin, so that the package's program
# in /usr/local/bin is the one the PATH finds, and it keeps a copy that is not
# a stock one.
#
#   sh tests/sysinst-removed-files-host-test.sh [PROGRAM...]
#
# Each PROGRAM is a /usr/bin/emacs of a release that had it in the base system;
# the list this tree ships has to name its checksum.

tree=$(cd "$(dirname "$0")/.." && pwd)
source=$tree/userland/base/sysinst
out=$tree/build/tmp/sysinst-removed-files-host-test
work=$out/run.$$
mkdir -p "$work"
export TMPDIR="$out"
flags="-std=gnu89 -Wall -Wextra -Werror -Wdeclaration-after-statement -D_GNU_SOURCE"

# Builds the pass with the parts of sysinst it uses.
# shellcheck disable=SC2086
cc $flags -Dsyslog=su_test_syslog -I"$source" -c "$source/prune.c" -o "$out/prune.o" &&
	cc $flags -I"$source" -c "$source/records.c" -o "$out/records.o" &&
	cc $flags -I"$tree" -I"$source" -c "$source/util.c" -o "$out/util.o" &&
	cc $flags -c "$tree/userland/base/common/sha256.c" -o "$out/sha256.o" &&
	cc $flags -c "$tree/tests/sysinst-removed-files-host-test.c" -o "$out/stub.o" &&
	cc -o "$out/prune" "$out/prune.o" "$out/records.o" "$out/util.o" "$out/sha256.o" "$out/stub.o" ||
	{ echo "sysinst-removed-files-host-test: FAIL (build)"; exit 1; }

checks=0
failures=0
check() {	# check DESCRIPTION COMMAND...
	description=$1
	shift
	checks=$((checks + 1))
	if "$@"; then
		echo "ok   $description"
	else
		echo "FAIL $description"
		failures=$((failures + 1))
	fi
}

# Tells whether the PATH of a login finds the package's program in a root.
finds_package() {
	found=$(PATH="$1/usr/bin:$1/usr/local/bin" command -v emacs)
	[ "$found" = "$1/usr/local/bin/emacs" ]
}

# Makes a root with a base system's emacs (a copy of the file $2), the
# package's emacs, and the list of removed files $3.
make_root() {
	mkdir -p "$1/usr/bin" "$1/usr/local/bin" "$1/usr/share/zedbsd" "$1/var/db/sysinst"
	cp "$2" "$1/usr/bin/emacs"
	printf '#!/bin/sh\n' > "$1/usr/local/bin/emacs"
	chmod 755 "$1/usr/bin/emacs" "$1/usr/local/bin/emacs"
	: > "$1/usr/share/zedbsd/moved-paths"
	cp "$3" "$1/usr/share/zedbsd/removed-files"
}

# A stock copy goes.
printf '#!/bin/sh\n# stock\n' > "$work/stock"
printf '#!/bin/sh\n# edited\n' > "$work/edited"
sum=$(sha256sum "$work/stock" | cut -d' ' -f1)
printf '/usr/bin/emacs %s\n' "$sum" > "$work/list"
make_root "$work/stock-root" "$work/stock" "$work/list"
check "before the pass the base copy hides the package" sh -c '! [ "$(PATH="$1/usr/bin:$1/usr/local/bin" command -v emacs)" = "$1/usr/local/bin/emacs" ]' sh "$work/stock-root"
check "the pass ends well" "$out/prune" prune-moved -q -r "$work/stock-root"
check "the stock copy is gone" test ! -e "$work/stock-root/usr/bin/emacs"
check "the PATH finds the package" finds_package "$work/stock-root"

# A package's file with the very content of the stock copy is not the listed path, and the shipped list names nothing in /usr/local.
make_root "$work/same-root" "$work/stock" "$work/list"
cp "$work/stock" "$work/same-root/usr/local/bin/emacs"
"$out/prune" prune-moved -q -r "$work/same-root"
check "the package's file stays, whatever it holds" cmp -s "$work/stock" "$work/same-root/usr/local/bin/emacs"
check "the shipped list names nothing in /usr/local" test "$(grep -c '^/usr/local[/ ]' "$source/removed-files")" -eq 0

# A copy that was changed stays.
make_root "$work/edited-root" "$work/edited" "$work/list"
check "the pass over a changed copy ends well" "$out/prune" prune-moved -q -r "$work/edited-root"
check "the changed copy stays" cmp -s "$work/edited" "$work/edited-root/usr/bin/emacs"

# The releases' own programs, with the list this tree ships.
number=0
for program in "$@"; do
	number=$((number + 1))
	root=$work/release-$number
	make_root "$root" "$program" "$source/removed-files"
	check "$program: the pass ends well" "$out/prune" prune-moved -q -r "$root"
	check "$program: the PATH finds the package" finds_package "$root"

	# The same program with one byte more is the user's.
	cp "$program" "$work/changed"
	printf x >> "$work/changed"
	make_root "$root-changed" "$work/changed" "$source/removed-files"
	"$out/prune" prune-moved -q -r "$root-changed"
	check "$program, changed: it stays" cmp -s "$work/changed" "$root-changed/usr/bin/emacs"
done

if [ "$failures" -ne 0 ]; then
	echo "sysinst-removed-files-host-test: FAIL ($failures of $checks)"
	exit 1
fi
echo "sysinst-removed-files-host-test: PASS ($checks checks)"
