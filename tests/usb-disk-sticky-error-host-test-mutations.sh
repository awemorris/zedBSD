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

# A refused request answers the error that was kept.
mutate refused-raw "$SCSI" 's/(if \(sticky_error == 0\)\n\t\treturn 0;\n\n[^\n]*\n\t)return EROFS;/$1return sticky_error;/' \
    bot:timed-out-flush uas:timed-out-flush uas:timed-out-write bot:other-error uas:other-error bot:refusal uas:refusal uas:lost-transport
# Nothing is refused after a failure.
mutate refused-zero "$SCSI" 's/(if \(sticky_error == 0\)\n\t\treturn 0;\n\n[^\n]*\n\t)return EROFS;/$1return 0;/' \
    bot:timed-out-flush uas:timed-out-flush uas:timed-out-write bot:other-error uas:other-error bot:refusal uas:refusal uas:lost-transport
# A failed UAS write is not remembered.
mutate forget-write "$UAS" 's/(\} else \{\n)\t\t\towner->flush_error = error;\n(\t\t\tuas_log_refusal\(disk, error\);\n\t\t\}\n\t\}\n\ndone:)/$1$2/' \
    uas:timed-out-write uas:uncertain-write uas:attention-write
# A bad sector makes the UAS disk refuse as well.
mutate remember-bad-sector "$UAS" 's/return 1;/return 0;/' uas:bad-sector
# The descriptor format of a sense is not taken for a current error.
mutate fixed-only "$UAS" 's/sense->response_code != 0x70U && sense->response_code != 0x72U/sense->response_code != 0x70U/' \
    uas:bad-sector
# A deferred error is taken for one of the command's own blocks.
mutate accept-deferred "$UAS" 's/if \(sense->response_code != 0x70U && sense->response_code != 0x72U\)\n\t\treturn 0;\n//' \
    uas:uncertain-write
mutate accept-deferred-fixed "$UAS" 's/if \(sense->response_code != 0x70U && /if (sense->response_code != 0x70U \&\& sense->response_code != 0x71U \&\& /' \
    uas:uncertain-write
mutate accept-deferred-descriptor "$UAS" 's/(sense->response_code != 0x70U && sense->response_code != 0x72U)\)/$1 \&\& sense->response_code != 0x73U)/' \
    uas:uncertain-write
# Another sense key is taken for a bad sector.
for key in 04 05 07 0b; do
	mutate "accept-key-$key" "$UAS" "s/if \\(sense->key != 0x03U\\)/if (sense->key != 0x03U \\&\\& sense->key != 0x${key}U)/" \
	    uas:uncertain-write
done
mutate accept-attention "$UAS" 's/if \(sense->key != 0x03U\)/if (sense->key != 0x03U \&\& sense->key != 0x06U)/' \
    uas:attention-write
# A failure without a sense is taken for a bad sector.
mutate accept-no-sense "$UAS" 's/if \(!sense->valid\)\n\t\treturn 0;/if (!sense->valid)\n\t\treturn 1;/' \
    uas:uncertain-write uas:timed-out-write
# The sense of an answer that is no CHECK CONDITION is believed.
mutate sense-of-any-status "$UAS" 's/if \(result->status == 2\)\n/if (result->status != 0)\n/' uas:uncertain-write
# A flush that meets a bad sector is forgiven.
mutate forgive-flush "$UAS" 's/(\t\t\t)(drv_usb_scsi_record_flush_result\()/$1if (!uas_write_failed_alone(\&sense))\n$1\t$2/' \
    uas:bad-sector-flush
# A bad sector is not named in the log.
mutate silent-bad-sector "$UAS" 's/the medium did not take a write/a write failed/' uas:bad-sector
# The UAS transport is brought back before a remembered failure is looked at.
mutate recover-first "$UAS" 's/(\t\/\*\n\t \* A disk that could not prove.*?goto done;\n\t\}\n\n)(\tif \(owner->transport\.stopped\) \{\n.*?\n\t\t\}\n\t\}\n)/$2$1/s' \
    uas:lost-transport
# The request that met the timeout answers EIO as well.
mutate answer-eio-uas "$UAS" 's/(owner->flush_error = error;\n\t\t\tuas_log_refusal\(disk, error\);\n)(\t\t\}\n\t\}\n\ndone:)/$1\t\tif (error == ETIMEDOUT)\n\t\t\terror = EIO;\n$2/' \
    uas:timed-out-write
mutate answer-eio-bot "$BOT" 's/(\n\t+ *&storage->flush_error\);\n)/$1\t\t\tif (error == ETIMEDOUT)\n\t\t\t\terror = EIO;\n/' \
    bot:timed-out-flush bot:new-medium
# A new medium keeps the failure of the old one.
mutate keep-over-medium-bot "$BOT" 's/\tstorage->flush_error = 0;\n//' bot:new-medium
mutate keep-over-medium-uas "$UAS" 's/\towner->flush_error = 0;\n//' uas:new-medium
# The line is logged also for a medium that is gone.
mutate said-gone-uas "$UAS" 's/if \(gone != 0\)\n\t\treturn;/if (gone == -1)\n\t\treturn;/' \
    uas:gone-flush
mutate said-gone-bot "$BOT" 's/if \(gone == 0\) \{\n(\t+kern_logf\("usb-storage)/if (gone >= 0) {\n$1/' \
    bot:gone-flush
# A write whose transport failed is left to its writer.
mutate forget-write-bot "$BOT" 's/\t\t\tstorage->flush_error = error;\n//' bot:timed-out-write
# A write the device itself refused counts too.
mutate remember-refused-bot "$BOT" 's/\t\t    storage->transport_error != 0 && storage->flush_error == 0\)/\t\t    storage->flush_error == 0)/' \
    bot:bad-sector
# A failed read is remembered too.
mutate remember-read-bot "$BOT" 's/if \(error != 0 && bio->b_op == BIO_WRITE &&\n/if (error != 0 \&\&\n/' bot:timed-out-read
mutate remember-read "$UAS" 's/error != 0 && bio->b_op == BIO_WRITE && owner/error != 0 \&\& owner/' \
    uas:timed-out-read
# A deferred error in one of its formats is not seen.
mutate miss-lost-fixed "$SCSI" 's/(static inline int\ndrv_usb_scsi_record_lost_write.*?)sense->response_code != 0x71U && /$1/s' \
    bot:lost-write uas:lost-write
mutate miss-lost-descriptor "$SCSI" 's/ && sense->response_code != 0x73U//' bot:lost-write uas:lost-write
# A current error is taken for a deferred one.
mutate lost-current-fixed "$SCSI" 's/ && sense->response_code != 0x73U/ && sense->response_code != 0x73U \&\& sense->response_code != 0x70U/' \
    bot:nothing-lost uas:nothing-lost
mutate lost-current-descriptor "$SCSI" 's/ && sense->response_code != 0x73U/ && sense->response_code != 0x73U \&\& sense->response_code != 0x72U/' \
    bot:nothing-lost uas:nothing-lost
# A write that was saved after all counts as lost.
mutate lost-recovered "$SCSI" 's/sense->key == 0x01U \|\| //' bot:nothing-lost uas:nothing-lost
# The driver does not look at the sense.
mutate blind-uas "$UAS" 's/\t\t(uas_record_lost_write\(owner, sense\);)/\t\tif (owner == NULL)\n\t\t\t$1/' \
    uas:lost-write uas:lost-recovery
mutate blind-bot "$BOT" 's/if \(storage->disk != NULL && action == DRV_USB_SCSI_RECOVERY_NONE\)/if (0)/' bot:lost-write
# What the probe is told before the disk is published counts too.
mutate before-uas "$UAS" 's/(\nuas_record_lost_write\(.*?)\tif \(owner->disk == NULL\)\n\t\treturn;\n/$1/s' \
    uas:lost-before
mutate before-bot "$BOT" 's/if \(storage->disk != NULL && action == DRV_USB_SCSI_RECOVERY_NONE\)/if (action == DRV_USB_SCSI_RECOVERY_NONE)/' \
    bot:lost-before
# The line is logged for a disk that is closed at once.
mutate said-attention-uas "$UAS" 's/(\t\/\* Any command may tell[^\n]*\n)\tif \(action == DRV_USB_SCSI_RECOVERY_NONE\) \{(.*?)\t\treturn action;\n\t\}/$1\t{$2\t}/s' \
    uas:lost-attention
mutate said-attention-bot "$BOT" 's/if \(storage->disk != NULL && action == DRV_USB_SCSI_RECOVERY_NONE\)/if (storage->disk != NULL)/' \
    bot:lost-attention
# A flush that brings a deferred error is logged twice.
mutate said-twice-uas "$UAS" 's/if \(kept == 0 && owner/if (kept >= 0 \&\& owner/' uas:lost-write
mutate said-twice-bot "$BOT" 's/if \(kept == 0 && storage/if (kept >= 0 \&\& storage/' bot:lost-write
# A read, a write or a flush of a published disk gets the short limit.
mutate short-read "$UAS" 's/\tcase 0x88:\n//' uas:time-limits
mutate short-write "$UAS" 's/\tcase 0x8a:\n\t\treturn UAS_RW_TIMEOUT_MS;/\tcase 0x8a:\n\t\treturn UAS_COMMAND_TIMEOUT_MS;/' uas:time-limits
mutate short-flush "$UAS" 's/UAS_FLUSH_TIMEOUT_MS 60000U/UAS_FLUSH_TIMEOUT_MS 5000U/' uas:time-limits
# The commands before the disk is published get the long limits too.
mutate long-before-publish "$UAS" 's/if \(owner->disk == NULL\)\n\t\treturn UAS_COMMAND_TIMEOUT_MS;/if (owner == NULL)\n\t\treturn UAS_COMMAND_TIMEOUT_MS;/' \
    uas:time-limits
# A block named below or just above the write is taken as its own.
mutate block-no-lower "$UAS" 's/\(block < lba \|\|\n\t+ *block - lba >= count\)/(block >= lba + count)/' uas:named-block
mutate block-upper-off "$UAS" 's/block - lba >= count/block - lba > count/' uas:named-block
# A field that is not said to be valid is believed, in either format.
mutate block-fixed-valid "$UAS" 's/\t\tif \(\(sense\[0\] & 0x80U\) == 0\)\n\t\t\treturn 0;\n//' uas:named-block
mutate block-desc-valid "$UAS" 's/\tif \(\(sense\[offset \+ 2U\] & 0x80U\) == 0\)\n\t\treturn 0;\n//' uas:named-block
# Only the first descriptor of a sense is looked at.
mutate block-first-only "$UAS" 's/if \(sense\[offset\] == 0x00U\)\n\t\t\tbreak;/break;/' uas:named-block
# A descriptor that the sense cuts short is read.
mutate block-cut-read "$UAS" 's/\t\tif \(size > end - offset\)\n\t\t\treturn 0;\n//' uas:named-block
# A flush goes on after a recovery that told of a lost write.
mutate trust-recovery "$UAS" 's/if \(owner->flush_error != 0 && bio->b_op != BIO_READ\)/if (0)/' uas:lost-recovery
# A lost write leaves the last flush standing for it.
mutate keep-proof-bot "$BOT" 's/\t\t\t\tdisk_persistence_forget\(storage->disk\);\n//' bot:lost-write
mutate keep-proof-uas "$UAS" 's/\t\tdisk_persistence_forget\(owner->disk\);\n//' uas:lost-write
# A device that tells nothing of a cache keeps its disk read-only.
mutate assume-nothing "$SCSI" 's/return DRV_USB_SCSI_FLUSH_ASSUMED;/return DRV_USB_SCSI_FLUSH_UNSAFE;/' \
    bot:no-cache-page uas:no-cache-page
# A device that refuses the caching page is not asked for every page.
mutate no-all-pages "$BOT" 's/if \(cache\.header_valid == 0\)/if (0)/' bot:protected-page bot:cached-page

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
