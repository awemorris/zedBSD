#!/bin/sh
# Mutation check of tests/overlayfs-identity-smp-host-test.sh: breaks the locking of
# src/kern/fs/overlayfs.c one way at a time in a copy, runs the test against the copy, and
# reports whether the test notices.  A mutation counts as KILLED when the test fails in at
# least one of up to three runs (the threaded cases are probabilistic); SURVIVED otherwise.
#
#   sh tests/overlayfs-identity-smp-host-test-mutations.sh
#
# Run it from anywhere; it works from the root of its worktree.  The source is not changed:
# the copies and the logs go to a new directory under build/tmp, and nothing is removed.
# The last line is "overlayfs-identity-smp-host-test-mutations.sh: PASS" when the unmutated
# source passes and every mutation is killed, ": FAIL" otherwise.
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
SOURCE=src/kern/fs/overlayfs.c
WORK=$(mktemp -d "$ROOT/build/tmp/overlayfs-identity-smp-mut.XXXXXX")
RELWORK=${WORK#"$ROOT"/}
echo "work directory: $WORK"
bad=0

# Writes the mutated copy $RELWORK/m<N>.c; prints nothing, exits 1 if the pattern is not found.
mutate() {
	/usr/bin/python3 - "$1" "$SOURCE" "$WORK/$1.c" <<'PY'
import re, sys
name, src, dst = sys.argv[1:4]
s = open(src).read()

def function_span(text, header):
    i = text.index(header)
    j = text.index("\n}\n", i)
    return i, j + 3

def replace_once(text, old, new):
    if text.count(old) != 1:
        sys.exit("mutation %s: pattern found %d times: %r" % (name, text.count(old), old[:60]))
    return text.replace(old, new)

def drop_table_lock(text, header):
    i, j = function_span(text, header)
    body = text[i:j]
    new = re.sub(r"[ \t]*mutex_(un)?lock\(&overlay_table_lock\);\n", "", body)
    if new == body:
        sys.exit("mutation %s: no table lock in %s" % (name, header))
    return text[:i] + new + text[j:]

if name == "M1":
    s = drop_table_lock(s, "\noverlay_identity_get(\n")
elif name == "M2":
    s = replace_once(s, "\tif (inode_get(mountp, ino, result) == 0) {\n\t\tmutex_unlock(&overlay_table_lock);\n\t\tinode->i_flags |= INODE_DEAD;",
                     "\tif (0) {\n\t\tmutex_unlock(&overlay_table_lock);\n\t\tinode->i_flags |= INODE_DEAD;")
elif name == "M3":
    s = replace_once(s, "\t\t\tstate->identities[i].users++;\n", "")
elif name == "M4":
    s = drop_table_lock(s, "\noverlay_alloc_inode(\n")
elif name == "M5":
    s = replace_once(s, "\toverlay_identity_put(state, info->identity_index);\n}",
                     "\tif (state != NULL && info->identity_index < OVERLAY_IDENTITY_MAX)\n\t\tkern_memset(&state->identities[info->identity_index], 0,\n\t\t    sizeof(state->identities[info->identity_index]));\n}")
elif name == "M6":
    s = replace_once(s, "\t\tmutex_unlock(&overlay_table_lock);\n\t\tinode->i_flags |= INODE_DEAD;\n",
                     "\t\tmutex_unlock(&overlay_table_lock);\n")
elif name == "M7":
    s = replace_once(s, "\t\t/* The cached inode holds its own count of the identity. */\n\t\toverlay_identity_put(state, identity);\n",
                     "\t\t/* The cached inode holds its own count of the identity. */\n")
else:
    sys.exit("unknown mutation " + name)
open(dst, "w").write(s)
PY
}

# Control: the unmutated source must pass.
if OVERLAY_SOURCE="$SOURCE" sh tests/overlayfs-identity-smp-host-test.sh >"$WORK/control.log" 2>&1; then
	echo "control (unmutated): PASS"
else
	echo "control (unmutated): FAIL (see $WORK/control.log)"
	bad=1
fi

describe() {
	case "$1" in
	M1) echo "identity_get without the table lock (expected: P1 P2)";;
	M2) echo "no second check before publishing the inode (expected: D1 P1)";;
	M3) echo "a found identity is not counted (expected: D2 P3)";;
	M4) echo "alloc_inode without the table lock (expected: P2 P3)";;
	M5) echo "reclaim frees the identity without looking at its count (expected: D2)";;
	M6) echo "the losing inode is not marked dead (expected: D1)";;
	M7) echo "the cached-inode path keeps the count it took (expected: D3)";;
	esac
}

for m in M1 M2 M3 M4 M5 M6 M7; do
	if ! mutate "$m" 2>"$WORK/$m.err"; then
		echo "$m: BAD MUTATION ($(cat "$WORK/$m.err"))"
		bad=1
		continue
	fi
	killed=0
	for attempt in 1 2 3; do
		OVERLAY_SOURCE="$RELWORK/$m.c" sh tests/overlayfs-identity-smp-host-test.sh >"$WORK/$m-run$attempt.log" 2>&1
		if tail -1 "$WORK/$m-run$attempt.log" | grep -q ': FAIL$'; then
			killed=1
			break
		fi
	done
	if [ "$killed" -eq 1 ]; then
		echo "$m: KILLED at run $attempt: $(describe "$m")"
		# The case labels that failed, from the test's own log files.
		d=$(sed -n 's/^work directory: //p' "$WORK/$m-run$attempt.log")
		cases=$(cat "$d"/run-*.log 2>/dev/null | grep -E '^FAIL' | sed -E 's/^FAIL [a-z_0-9]+:[0-9]+: ([A-Z][0-9]).*/\1/; t; d' | sort -u | tr '\n' ' ')
		echo "    failing cases: ${cases:-(a crash before any report)}"
	else
		echo "$m: SURVIVED three runs: $(describe "$m")"
		bad=1
	fi
done

if [ "$bad" -ne 0 ]; then
	echo "overlayfs-identity-smp-host-test-mutations.sh: FAIL"
	exit 1
fi
echo "overlayfs-identity-smp-host-test-mutations.sh: PASS"
