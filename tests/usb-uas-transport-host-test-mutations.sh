#!/bin/sh
# Mutation check of tests/usb-uas-transport-host-test.c.
#
#   sh tests/usb-uas-transport-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the driver; the scenarios named
# for it must FAIL.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived or did not apply.  The
# unmutated copy must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/usb-uas-transport-mut.XXXXXX") || exit 1
fi
TREE=$WORK/tree
DISK=src/drivers/usb/usb-uas-disk.c
CORE=src/drivers/usb/usb-uas-transport.c
UAS=src/drivers/usb/usb-uas.c
TEST=tests/usb-uas-transport-host-test.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/drivers/usb" "$TREE/tests"
cp -R "$ROOT/include" "$TREE/include"
cp "$ROOT/$DISK" "$TREE/$DISK"
cp "$ROOT/$CORE" "$TREE/$CORE"
cp "$ROOT/$UAS" "$TREE/$UAS"
cp "$ROOT/$TEST" "$TREE/$TEST"

# run_test NAME: runs the whole test against the copy; its status is the test's.
run_test() {
	TREE=$TREE sh "$ROOT/tests/usb-uas-transport-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION SCENARIO...: applies the expression to the
# copy of FILE, runs the test, and expects each SCENARIO to fail.
mutate() {
	id=$1
	file=$2
	expr=$3
	shift 3
	n=$((n + 1))
	perl -0pi -e "$expr" "$TREE/$file"
	if cmp -s "$ROOT/$file" "$TREE/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run_test "$id"
	missed=""
	for name in "$@"; do
		grep -q "^$name: FAIL" "$WORK/$id.log" || missed="$missed $name"
	done
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ -n "$missed" ]; then
		echo "$id: SURVIVED (not failed:$missed)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($*)"
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$file" "$TREE/$file"
}

if ! run_test unmutated; then
	echo "the unmutated copy does not pass (see $WORK/unmutated.log)"
	exit 1
fi
echo "unmutated: PASS"

# A SuperSpeed wait yields for the whole of a slow command.
mutate yield-always "$CORE" 's/if \(now - started < spin\)/if (now - started < spin * 100000U)/' slow-sleeps
# A wait does not look for a device being taken away.
mutate no-teardown "$CORE" 's/if \(tearing_down\) \{/if (tearing_down > 1) {/' unplugged
# The data of a refused command is not cancelled.
mutate no-data-cancel "$CORE" 's/(if \(command->scsi_status != 0 && !data_done\) \{\n)\t+\(void\)drv_usb_urb_cancel\(transport->urbs\[pipe\]\);\n/$1/' \
    alone-super-early alone-super-race
# Data that did not leave the controller is taken as gone.
mutate drain-ignored "$CORE" 's/error = (drv_usb_urb_drain\(transport->urbs\[pipe\], 1000\);\n)\t+if \(error != 0\)\n\t+goto fail;\n/(void)$1/' \
    stop-super-cancel
# The tag does not move on after a status.
mutate tag-stuck "$CORE" 's/transport->next_tag = transport->next_tag == \(transport->super_speed[^\n]*\n/transport->next_tag += 0;\n/' \
    alone-high-early alone-super-early
# A read or a write gets the short limit.
mutate short-rw "$DISK" 's/UAS_RW_TIMEOUT_MS 30000U/UAS_RW_TIMEOUT_MS 5000U/' slow-write-high slow-write-super
# A cache flush gets the short limit.
mutate short-flush "$DISK" 's/UAS_FLUSH_TIMEOUT_MS 60000U/UAS_FLUSH_TIMEOUT_MS 5000U/' slow-flush-high slow-flush-super
# A stream URB waits as long as the command has left.
mutate remaining-wait "$CORE" 's/length, flags, UAS_CANCEL_WAIT_MS, NULL/length, flags, (unsigned)(transport->deadline - now), NULL/' \
    stuck-cancel
# The command IU may take as long as the command.
mutate long-command-iu "$CORE" 's/if \(transport->super_speed && deadline - now > iu_ticks\)/if (iu_ticks == 0)/' silent-command
# A command that is given up leaves its data URB with the controller.
mutate left-data "$CORE" 's/if \(data_started\) \{/if (data_started > 1) {/' silent-write-super unplugged
# A command that is given up leaves its status URB with the controller.
mutate left-status "$CORE" 's/if \(status_started\) \{/if (status_started > 1) {/' silent-write-super unplugged

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
