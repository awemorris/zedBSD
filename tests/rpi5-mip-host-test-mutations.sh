#!/bin/sh
# Mutation check of tests/rpi5-mip-host-test.c.
#
#   sh tests/rpi5-mip-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/drivers/platform/rpi5/rpi5-mip.c; tests/rpi5-mip-host-test.c must FAIL
# for it.  Prints `Pn: KILLED` or `Pn: SURVIVED` and exits 1 if any mutation
# survived, did not apply, or did not build.  Nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rpi5-mip-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0
n=0

mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/drivers/platform/rpi5" "$WORK/$id/tests"
	cp "$ROOT/src/drivers/platform/rpi5/rpi5-mip.c" "$WORK/$id/src/drivers/platform/rpi5/"
	cp "$ROOT/tests/rpi5-mip-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/drivers/platform/rpi5/rpi5-mip.c"
	if cmp -s "$ROOT/src/drivers/platform/rpi5/rpi5-mip.c" "$WORK/$id/src/drivers/platform/rpi5/rpi5-mip.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! ${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/rpi5-mip-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 20 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL' "$WORK/$id/run.log" || echo timeout))"
	fi
}

# P1: establish ignores taken and checks run == NULL instead.
mutate P1 's/!mip->lines\[index\]\.taken && mip->lines\[index\]\.in_flight == 0/mip->lines[index].run == NULL && mip->lines[index].in_flight == 0/'
# P2: establish does not clear taken when kern_irq_register() fails.
mutate P2 's/(\t\tline->run = NULL;\n\t\tline->argument = NULL;\n)\t\tline->taken = false;\n/$1/'
# P3: disestablish does not clear taken after kern_irq_unregister() succeeds.
mutate P3 's/(\t\/\* Releases the line once the kernel has removed the handler\. \*\/\n\tenabled = spin_lock_irqsave\(&mip->lock\);\n\n)\tline->taken = false;\n/$1/'
# P4: disestablish does not restore run when kern_irq_unregister() fails.
mutate P4 's/(\t\/\* Takes the MIP\x27s handler off the line\. \*\/\n\terror = kern_irq_unregister\(line->irq, interrupt, line\);\n\tif \(error != 0\) \{\n\t\tenabled = spin_lock_irqsave\(&mip->lock\);\n\n)\t\tline->run = run;\n/$1/'
# P5: disestablish does not unmask the line when kern_irq_unregister() fails.
mutate P5 's/(\t\t\/\* Lets the kept message interrupt again so disestablish can be retried\. \*\/\n)\t\tkern_irq_unmask\(line->irq\);\n/$1/'
# P6: disestablish clears taken in its first lock section before draining and unregistering.
mutate P6 's/(\tline->run = NULL;\n\tline->argument = NULL;\n)/$1\tline->taken = false;\n/'

echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ]
