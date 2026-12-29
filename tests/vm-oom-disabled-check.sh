#!/bin/sh
# Checks that the out-of-memory killer is compiled out of the kernel.
#
#   sh tests/vm-oom-disabled-check.sh [KERNEL...]
#
# The sources under src/kern/vm, with every "#if 0" block taken out, must not
# name the killer.  Each KERNEL (a linked kernel or one of its objects, of
# any target) must hold no symbol of the killer and not its log line.  TREE
# (default: the top of this tree) names the tree the sources are read from,
# and NM the symbol lister (default: llvm-nm, else nm).
#
# Nothing is written and nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
NM=${NM:-}
if [ -z "$NM" ]; then
	NM=nm
	command -v llvm-nm >/dev/null 2>&1 && NM=llvm-nm
fi

status=0

# Takes the "#if 0" blocks, with what nests in them, out of a source.
live() {
	awk '
		skip == 0 && /^[ \t]*#[ \t]*if[ \t]+0([ \t]|$)/ { skip = 1; next }
		skip > 0 && /^[ \t]*#[ \t]*if/ { skip++; next }
		skip > 0 && /^[ \t]*#[ \t]*endif/ { skip--; next }
		skip == 0 { print }
	' "$1"
}

files=0
for source in "$TREE"/src/kern/vm/*.c "$TREE"/src/kern/vm/*.h; do
	[ -f "$source" ] || continue
	files=$((files + 1))
	found=$(live "$source" | grep -c 'vm_oom')
	if [ "$found" != 0 ]; then
		echo "FAIL: $source names the killer outside #if 0 ($found lines)"
		status=1
	fi
done
if [ "$files" = 0 ]; then
	echo "FAIL: no source found under $TREE/src/kern/vm"
	status=1
fi

for kernel in "$@"; do
	symbols=$("$NM" "$kernel" 2>/dev/null)
	if ! printf '%s\n' "$symbols" | grep -q 'vm_reclaim'; then
		echo "FAIL: $kernel: $NM lists no reclaim symbol, so it proves nothing"
		status=1
		continue
	fi
	if printf '%s\n' "$symbols" | grep -q 'vm_oom'; then
		echo "FAIL: $kernel holds a symbol of the killer"
		status=1
	fi
	if grep -a -q 'out of memory: killed' "$kernel"; then
		echo "FAIL: $kernel holds the killer's log line"
		status=1
	fi
	echo "checked $kernel"
done

if [ "$status" -ne 0 ]; then
	echo "vm-oom-disabled-check: FAIL"
	exit 1
fi
echo "vm-oom-disabled-check: PASS ($files sources, $# kernels)"
exit 0
