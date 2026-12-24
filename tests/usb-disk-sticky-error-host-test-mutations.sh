#!/bin/sh
# Mutation check of tests/usb-disk-sticky-error-host-test.c.
#
#   sh tests/usb-disk-sticky-error-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the drivers; the scenarios
# named for it must FAIL.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The unmutated copy must PASS first.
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
	WORK=$(mktemp -d "$ROOT/build/tmp/usb-disk-sticky-error-mut.XXXXXX") || exit 1
fi
TREE=$WORK/tree
SCSI=include/drivers/usb/usb-storage-scsi.h
BOT=src/drivers/usb/usb-storage.c
UAS=src/drivers/usb/usb-uas-disk.c
TEST=tests/usb-disk-sticky-error-host-test.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/drivers/usb" "$TREE/tests"
cp -R "$ROOT/include" "$TREE/include"
cp "$ROOT/$BOT" "$TREE/$BOT"
cp "$ROOT/$UAS" "$TREE/$UAS"
cp "$ROOT/$TEST" "$TREE/$TEST"

# run_test NAME: runs the whole test against the copy; its status is the test's.
run_test() {
	TREE=$TREE sh "$ROOT/tests/usb-disk-sticky-error-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION SCENARIO...: applies the expression to the
# copy of FILE, runs the test, and expects each SCENARIO (with its driver, as
# bot:timed-out-flush) to fail.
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
		grep -q "^${name%%:*} ${name#*:}: FAIL" "$WORK/$id.log" || missed="$missed $name"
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

# The timeout is remembered as it is.
mutate keep-timeout "$SCSI" 's/if \(error == ETIMEDOUT\)\n\t\treturn EIO;/if (error == ETIMEDOUT)\n\t\treturn error;/' \
    bot:timed-out-flush uas:timed-out-flush uas:timed-out-write
# Every error is remembered as EIO.
mutate every-error "$SCSI" 's/if \(error == ETIMEDOUT\)\n\t\treturn EIO;/if (error != 0)\n\t\treturn EIO;/' \
    bot:other-error uas:other-error
# A timed out flush is not remembered at all.
mutate forget-timeout "$SCSI" 's/if \(error == ETIMEDOUT\)\n\t\treturn EIO;/if (error == ETIMEDOUT)\n\t\treturn 0;/' \
    bot:timed-out-flush uas:timed-out-flush uas:timed-out-write
# A failed flush is remembered as it is, whatever the helper says.
mutate raw-flush "$SCSI" 's/\*sticky_error = drv_usb_scsi_sticky_error\(error\)/*sticky_error = error/' \
    bot:timed-out-flush uas:timed-out-flush
# A failed UAS write is remembered as it is.
mutate raw-write "$UAS" 's/owner->flush_error = drv_usb_scsi_sticky_error\(error\)/owner->flush_error = error/' \
    uas:timed-out-write
# The request that met the timeout answers EIO as well.
mutate answer-eio-uas "$UAS" 's/owner->flush_error = drv_usb_scsi_sticky_error\(error\)/owner->flush_error = error = drv_usb_scsi_sticky_error(error)/' \
    uas:timed-out-write
mutate answer-eio-bot "$BOT" 's/([ \t]+&storage->flush_error\);\n)/$1\t\t\tif (error == ETIMEDOUT)\n\t\t\t\terror = EIO;\n/' \
    bot:timed-out-flush bot:new-medium
# A new medium keeps the failure of the old one.
mutate keep-over-medium-bot "$BOT" 's/\tstorage->flush_error = 0;\n//' bot:new-medium
mutate keep-over-medium-uas "$UAS" 's/\towner->flush_error = 0;\n//' uas:new-medium
# A failed read is remembered too.
mutate remember-read "$UAS" 's/error != 0 && bio->b_op == BIO_WRITE && owner/error != 0 \&\& owner/' \
    uas:timed-out-read

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
