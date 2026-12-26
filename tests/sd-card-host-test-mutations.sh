#!/bin/sh
# Mutation check of tests/sd-card-host-test.c.
#
#   sh tests/sd-card-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/drivers/mmc/sd-card.c; the
# test must FAIL for it.  The unmutated copy must PASS first, otherwise a
# KILLED says nothing.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived or did not apply or
# did not build, or if the unmutated copy fails.  The directories under
# WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/sd-card-mut}
S=src/drivers/mmc/sd-card.c
mkdir -p "$WORK"
survived=0
n=0

# run ID: builds and runs the test against the copy.
run() {
	timeout 600 sh "$ROOT/tests/sd-card-host-test.sh" "$WORK/$1/out" "$WORK/$1/sd-card.c" \
	    >"$WORK/$1/run.log" 2>&1
}

# mutate ID OLD NEW: replaces the first OLD with NEW in a copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	OLD=$2 NEW=$3 perl -0pe 's/\Q$ENV{OLD}\E/$ENV{NEW}/' "$ROOT/$S" >"$WORK/$id/sd-card.c"
	if cmp -s "$ROOT/$S" "$WORK/$id/sd-card.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run "$id"
	status=$?
	if [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif [ "$status" -ne 124 ] && ! grep -q 'scenarios passed' "$WORK/$id/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# The unmutated copy must build and pass.
mkdir -p "$WORK/base"
cp "$ROOT/$S" "$WORK/base/sd-card.c"
if ! run base; then
	echo "base: the test fails on the unmutated sources"
	cat "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

# The card's error bits.
mutate error-mask-empty 'bits = status & SD_CARD_ERRORS;' 'bits = 0;
	(void)status;'
mutate stop-errors-unchecked 'refused = card_error(stop.response[0], ignore_out_of_range);' 'refused = 0;
		(void)ignore_out_of_range;'
mutate status-errors-first-poll-only '				return refused;
			}
		}' '				return refused;
			}
			look_at_errors = 0;
		}'

# The stop command.
mutate stop-busy-timeout-ignored '		/* The busy time of the stop did not end. */
		if (error != 0)
			return error;' ''
mutate stop-fault-ignored '		if (stop.fault == DRV_SD_FAULT_NO_RESPONSE ||
		    stop.fault == DRV_SD_FAULT_RESPONSE_CRC ||
		    stop.fault == DRV_SD_FAULT_HOST)
			return error;' '		if (stop.fault != DRV_SD_FAULT_NONE)
			error = 0;'

# The wait for the card.
mutate ready-timeout-is-success '			unit->last_fault = DRV_SD_FAULT_DATA_TIMEOUT;
			return ETIMEDOUT;' '			return 0;'
mutate ready-timeout-forever '		if (passed) {
			unit->last_fault' '		if (passed && 0) {
			unit->last_fault'
mutate status-failure-is-ready '		error = send_command(unit, &command);
		if (error != 0)
			return error;

		/* An error bit in the answer' '		error = send_command(unit, &command);
		if (error != 0)
			return 0;

		/* An error bit in the answer'
mutate no-ready-wait-after-multiple-write '	if (write) {
		error = wait_card_ready(unit, 1);' '	if (write && count == 1U) {
		error = wait_card_ready(unit, 1);'
mutate program-wait-short 'SD_PROGRAM_WAIT_US		10000000ULL' 'SD_PROGRAM_WAIT_US		1000000ULL'
mutate program-wait-for-every-state 'if (state == SD_STATE_PROGRAMMING) {' 'if (state != 99U) {'
mutate program-timeout-not-kept 'unit->programming_expired = 1;' 'unit->programming_expired = 0;'
mutate program-timeout-recovers-again ' && !unit->programming_expired; again++' '; again++'
mutate program-timeout-retries '			if (unit->programming_resent)
				break;' ''
mutate program-timeout-not-resent '			unit->programming_resent = 1;
			unit->programming_expired = 0;' '			break;'
mutate program-timeout-no-try-for-resend '				tries++;' '				(void)0;'
mutate program-timeout-resend-not-renewed '		unit->programming_expired = 0;
		unit->programming_resent = 0;' '		unit->programming_expired = 0;'
mutate program-timeout-splits '	if (unit->programming_resent)
		return error;' ''
mutate program-timeout-outlives-request '		unit->crc_streak = 0;
		unit->programming_expired = 0;' '		unit->crc_streak = 0;'
mutate program-timeout-outlives-check '	unit->programming_expired = 0;

	/* A card that comes back' '	/* A card that comes back'

# The identification and its tries.
mutate power-up-forever '		if (passed)
			return ETIMEDOUT;

		/* Gives the card time before' '		if (passed && 0)
			return ETIMEDOUT;

		/* Gives the card time before'
mutate echo-unchecked 'if (echo != (SD_INTERFACE_VOLTAGE | SD_INTERFACE_PATTERN))' 'if (echo != (SD_INTERFACE_VOLTAGE | SD_INTERFACE_PATTERN) && 0)'
mutate echo-voltage-unchecked 'if (echo != (SD_INTERFACE_VOLTAGE | SD_INTERFACE_PATTERN))' 'if ((echo & 0xffU) != SD_INTERFACE_PATTERN)'
mutate app-command-bit-unchecked 'if ((command.response[0] & SD_STATUS_APP_COMMAND) == 0) {' 'if ((command.response[0] & SD_STATUS_APP_COMMAND) == 0 && 0) {'
mutate address-zero-accepted 'if (unit->card.rca == 0)' 'if (unit->card.rca == 0 && 0)'
mutate capacity-bit-unchecked '	if (unit->card.high_capacity && unit->card.csd_version != 2U)
		return EIO;
	if (!unit->card.high_capacity && unit->card.csd_version == 2U)
		return EIO;' ''
mutate capacity-bit-on-version-1 'if (!unit->card.high_capacity && unit->card.csd_version == 2U)' 'if (!unit->card.high_capacity && unit->card.csd_version == 9U)'
mutate identify-once 'SD_INITIALIZE_TRIES		3U' 'SD_INITIALIZE_TRIES		1U'
mutate identify-no-pause '			kern_usleep_range(SD_INITIALIZE_PAUSE_US, SD_INITIALIZE_PAUSE_US);' '			(void)0;'
mutate identify-empty-slot-again 'if (error == ENODEV && unit->disk == NULL)' 'if (error == ENODEV && 0)'
mutate select-errors-unchecked 'DRV_SD_RESPONSE_BUSY);
	error = send_command(unit, &command);
	if (error != 0)
		return error;
	error = check_card_status(unit, &command);' 'DRV_SD_RESPONSE_BUSY);
	error = send_command(unit, &command);
	if (error != 0)
		return error;'
mutate block-length-errors-unchecked 'SD_BLOCK_BYTES, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return error;
	error = check_card_status(unit, &command);' 'SD_BLOCK_BYTES, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return error;'
mutate bus-width-errors-unchecked '		error = check_card_status(unit, &command);
		if (error != 0)
			return error;' ''
mutate bring-up-without-lock '	mutex_lock(&unit->lock);

	forget_card(unit);
	error = initialize_card_tries(unit);

	mutex_unlock(&unit->lock);' '	forget_card(unit);
	error = initialize_card_tries(unit);'

# The CSD.
mutate csd-2-size-16-bits '#define SD_CSD_V2_SIZE_WIDTH		22U' '#define SD_CSD_V2_SIZE_WIDTH		16U'
mutate capacity-zero-accepted 'if (unit->card.block_count == 0)' 'if (unit->card.block_count == 0 && 0)'
mutate version-1-too-large 'if (bytes > SD_BYTE_ADDRESSED_MAX_BYTES)' 'if (bytes > SD_BYTE_ADDRESSED_MAX_BYTES && 0)'
mutate write-protect-ignored 'disk->d_flags |= DISK_READ_ONLY;' '(void)0;'
mutate permanent-protect-ignored 'SD_CSD_WRITE_PROTECT_WIDTH	2U' 'SD_CSD_WRITE_PROTECT_WIDTH	1U'

# The switch to high speed.
mutate switch-spec-unchecked 'specification >= SD_SCR_SPEC_1_10 &&' 'specification < 16U &&'
mutate switch-class-unchecked '(unit->command_classes & SD_CSD_CCC_SWITCH) != 0' 'unit->command_classes < 0x1000U'
mutate switch-support-unchecked 'if ((supported & (1U << SD_SWITCH_HIGH_SPEED)) == 0)' 'if (supported == 0x12345U)'
mutate switch-question-fatal '		error = wait_card_ready(unit, 0);
		if (error != 0)
			return error;
		return 0;' '		return error;'
mutate switch-question-unconfirmed '		error = wait_card_ready(unit, 0);
		if (error != 0)
			return error;
		return 0;' '		return 0;'
mutate switch-failure-not-kept '		unit->clock_limit = SD_DEFAULT_HZ;
		kern_logf' '		kern_logf'

# The transfer and its recovery.
mutate response-crc-read '	    command.fault == DRV_SD_FAULT_RESPONSE_CRC ||
' ''
mutate host-fault-read '	    command.fault == DRV_SD_FAULT_RESPONSE_CRC ||
	    command.fault == DRV_SD_FAULT_HOST)' '	    command.fault == DRV_SD_FAULT_RESPONSE_CRC)'
mutate errno-without-fault-read '	if (error != 0 && command->fault == DRV_SD_FAULT_NONE)
		command->fault = DRV_SD_FAULT_HOST;' ''
mutate fault-without-errno-ok '	if (command->fault != DRV_SD_FAULT_NONE)
		return EIO;' ''
mutate data-error-ignored '	/* The data did not move. */
	if (error != 0)
		return error;' ''
mutate address-limit-removed 'if (address > 0xffffffffULL)' 'if (address > 0xffffffffULL && 0)'
mutate response-crc-not-slowing 'fault == DRV_SD_FAULT_DATA_CRC || fault == DRV_SD_FAULT_RESPONSE_CRC' 'fault == DRV_SD_FAULT_DATA_CRC'
mutate split-stops-silently '1U, data + (size_t)index * SD_BLOCK_BYTES);
		if (error != 0)
			return error;' '1U, data + (size_t)index * SD_BLOCK_BYTES);
		if (error != 0)
			break;'
mutate lost-card-not-failed '		if (recovered != 0) {
			unit->failed = 1;
			break;' '		if (recovered != 0) {
			break;'
mutate persistence-not-forgotten '	disk_persistence_forget(unit->disk);' ''
mutate identity-unchecked 'differs = kern_memcmp(before.cid, unit->card.cid, sizeof(before.cid));' 'differs = 0;'
mutate changed-csd-accepted 'differs = kern_memcmp(&before.csd[1], &unit->card.csd[1], sizeof(before.csd) - sizeof(before.csd[0]));' 'differs = 0;'
mutate changed-csd-low-word-accepted '#define SD_CSD_WORD0_FIXED		0xffff0000U' '#define SD_CSD_WORD0_FIXED		0U'
mutate own-protection-is-another-card '#define SD_CSD_WORD0_FIXED		0xffff0000U' '#define SD_CSD_WORD0_FIXED		0xffffff00U'
mutate own-protection-ignored '	if (write && unit->write_protected)
		return EROFS;' ''
mutate missed-question-is-an-empty-slot 'if (error == ENODEV && unit->disk == NULL)' 'if (error == ENODEV)'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
