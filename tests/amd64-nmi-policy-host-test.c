/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/nmi-policy.c: what the amd64 kernel does
 * with an NMI.  A stop request parks the CPU, a chipset SERR or IOCHK latch
 * stops the machine, and anything else is recorded so the interrupted code
 * resumes.  The values that acknowledge the port B latches keep the PIT
 * gate and speaker bits, and the one-slot mailbox from the NMI path to the
 * reporting path counts every NMI without overwriting a record in flight.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-nmi-policy-host-test.c -o build/amd64-nmi-policy-host-test && \
 *     ./build/amd64-nmi-policy-host-test
 *
 * The last line is "PASS" or "FAIL".  The expected values are the port B
 * bit assignments (bit 7 SERR#, bit 6 IOCHK#, bit 3 and bit 2 their clear
 * bits, bits 1 and 0 speaker and PIT gate) worked out by hand below.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/nmi-policy.c"

static void expect(int condition, const char *what);
static void test_stop_parks(void);
static void test_stop_none_asked(void);
static void test_stop_asker_is_exempt(void);
static void test_stop_other_cpus(void);
static void test_stop_unknown_asker(void);
static void test_stop_unknown_self(void);
static void test_stop_unknown_next_to_self(void);
static void test_stop_plus_one_direction(void);
static void test_latches_are_fatal(void);
static void test_other_reasons_record(void);
static void test_clear_none(void);
static void test_clear_serr(void);
static void test_clear_iochk(void);
static void test_clear_both(void);
static void test_clear_keeps_low_bits(void);
static void test_note_and_take(void);
static void test_note_keeps_full_record(void);
static void test_note_counts_everything(void);
static void test_take_empty(void);
static void test_count_saturates(void);
static void test_report_wanted(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_stop_parks();
	test_stop_none_asked();
	test_stop_asker_is_exempt();
	test_stop_other_cpus();
	test_stop_unknown_asker();
	test_stop_unknown_self();
	test_stop_unknown_next_to_self();
	test_stop_plus_one_direction();
	test_latches_are_fatal();
	test_other_reasons_record();
	test_clear_none();
	test_clear_serr();
	test_clear_iochk();
	test_clear_both();
	test_clear_keeps_low_bits();
	test_note_and_take();
	test_note_keeps_full_record();
	test_note_counts_everything();
	test_take_empty();
	test_count_saturates();
	test_report_wanted();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * A stop request parks, whatever the latches say.
 */
static void
test_stop_parks(void)
{
	unsigned reason;

	/* Tries every possible port B value with a stop request pending. */
	for (reason = 0; reason < 256U; reason++) {
		if (amd64_nmi_action(1, (uint8_t)reason) != AMD64_NMI_ACTION_PARK) {
			expect(0, "stop request parks for every reason");
			return;
		}
	}
	expect(1, "stop request parks for every reason");

	/* Any nonzero stop value counts as a request. */
	expect(amd64_nmi_action(7, 0) == AMD64_NMI_ACTION_PARK, "nonzero stop parks");
}

/*
 * The value of a CPU that cannot be named, 0xfffffffe, written out by hand
 * rather than taken from the header.
 */
#define UNKNOWN_CPU 0xfffffffeU

/*
 * No request means no CPU is asked to stop, whoever it is.
 */
static void
test_stop_none_asked(void)
{
	/* Checks CPU 0, an ordinary CPU and a CPU that cannot be named. */
	expect(amd64_nmi_stop_applies(0, 0) == 0, "no request, CPU 0");
	expect(amd64_nmi_stop_applies(0, 5) == 0, "no request, CPU 5");
	expect(amd64_nmi_stop_applies(0, UNKNOWN_CPU) == 0, "no request, unknown CPU");
}

/*
 * The request holds the asker's value plus one: CPU 0 asked as 1, so CPU 0
 * is exempt and CPU 1 is not.
 */
static void
test_stop_asker_is_exempt(void)
{
	/* CPU 0 asked. */
	expect(amd64_nmi_stop_applies(1, 0) == 0, "CPU 0 asked, CPU 0 is exempt");
	expect(amd64_nmi_stop_applies(1, 1) == 1, "CPU 0 asked, CPU 1 stops");
}

/*
 * CPU 5 asked, as 6: CPU 5 is exempt, the others stop.
 */
static void
test_stop_other_cpus(void)
{
	/* CPU 5 asked. */
	expect(amd64_nmi_stop_applies(6, 5) == 0, "CPU 5 asked, CPU 5 is exempt");
	expect(amd64_nmi_stop_applies(6, 0) == 1, "CPU 5 asked, CPU 0 stops");
	expect(amd64_nmi_stop_applies(6, 6) == 1, "CPU 5 asked, CPU 6 stops");
}

/*
 * A request of unknown + 1 (0xffffffff) is nobody's: every CPU stops.
 */
static void
test_stop_unknown_asker(void)
{
	/* Unknown asker, known and unknown receivers. */
	expect(amd64_nmi_stop_applies(UNKNOWN_CPU + 1U, UNKNOWN_CPU) == 1, "unknown asker, unknown CPU stops");
	expect(amd64_nmi_stop_applies(UNKNOWN_CPU + 1U, 3) == 1, "unknown asker, CPU 3 stops");
}

/*
 * A CPU that cannot be named stops for any request.
 */
static void
test_stop_unknown_self(void)
{
	/* Request names CPU 4 (as 5); this CPU cannot be told from it. */
	expect(amd64_nmi_stop_applies(5, UNKNOWN_CPU) == 1, "unknown CPU stops for any request");
}

/*
 * The CPU just below the unknown value is an ordinary CPU: a request of
 * unknown + 1 does not exempt it.
 */
static void
test_stop_unknown_next_to_self(void)
{
	/* 0xfffffffd + 1 is 0xfffffffe, which is not the request 0xffffffff. */
	expect(amd64_nmi_stop_applies(0xffffffffU, 0xfffffffdU) == 1, "CPU below unknown stops for unknown + 1");
}

/*
 * The request is the asker's value plus one, not minus one.
 */
static void
test_stop_plus_one_direction(void)
{
	/* CPU 1 asked as 2: CPU 1 exempt, CPU 2 stops. */
	expect(amd64_nmi_stop_applies(2, 1) == 0, "request 2 exempts CPU 1");
	expect(amd64_nmi_stop_applies(1, 2) == 1, "request 1 does not exempt CPU 2");
}

/*
 * SERR (bit 7) and IOCHK (bit 6) stop the machine.
 */
static void
test_latches_are_fatal(void)
{
	/* The system error latch alone. */
	expect(amd64_nmi_action(0, 0x80U) == AMD64_NMI_ACTION_FATAL, "SERR is fatal");

	/* The I/O channel check latch alone. */
	expect(amd64_nmi_action(0, 0x40U) == AMD64_NMI_ACTION_FATAL, "IOCHK is fatal");

	/* Both latches at once. */
	expect(amd64_nmi_action(0, 0xc0U) == AMD64_NMI_ACTION_FATAL, "SERR and IOCHK are fatal");

	/* A latch with unrelated low bits set. */
	expect(amd64_nmi_action(0, 0x8fU) == AMD64_NMI_ACTION_FATAL, "SERR with low bits is fatal");
	expect(amd64_nmi_action(0, 0x4fU) == AMD64_NMI_ACTION_FATAL, "IOCHK with low bits is fatal");
}

/*
 * No latch means record and resume, whatever the other bits are.
 */
static void
test_other_reasons_record(void)
{
	unsigned reason;

	/* The quiet value. */
	expect(amd64_nmi_action(0, 0x00U) == AMD64_NMI_ACTION_RECORD, "no reason records");

	/* Bits 5 (timer 2 output) and 4 (refresh toggle) are not errors. */
	expect(amd64_nmi_action(0, 0x30U) == AMD64_NMI_ACTION_RECORD, "bits 5 and 4 record");

	/* The low bits alone, the PIT gate and speaker among them. */
	expect(amd64_nmi_action(0, 0x0fU) == AMD64_NMI_ACTION_RECORD, "low bits record");

	/* Every value without bit 7 and bit 6 records. */
	for (reason = 0; reason < 256U; reason++) {
		if ((reason & 0xc0U) != 0U)
			continue;
		if (amd64_nmi_action(0, (uint8_t)reason) != AMD64_NMI_ACTION_RECORD) {
			expect(0, "every value without a latch records");
			return;
		}
	}
	expect(1, "every value without a latch records");
}

/*
 * No latch set, no write.
 */
static void
test_clear_none(void)
{
	uint8_t out[AMD64_NMI_CLEAR_MAX];
	unsigned count;

	/* Poisons the output to see that nothing is written. */
	memset(out, 0xee, sizeof(out));
	count = 99;
	amd64_nmi_reason_clear(0x00U, out, &count);
	expect(count == 0, "no latch asks for no write");
	expect(out[0] == 0xee, "no latch leaves the output alone");
}

/*
 * SERR: set bit 2, then back to bit 0 and 1 only.
 */
static void
test_clear_serr(void)
{
	uint8_t out[AMD64_NMI_CLEAR_MAX];
	unsigned count;

	/* Port B read 0x80: bits 1 and 0 are zero, so the writes are 0x04 then 0x00. */
	count = 0;
	amd64_nmi_reason_clear(0x80U, out, &count);
	expect(count == 2, "SERR takes two writes");
	expect(out[0] == 0x04U, "SERR first write sets bit 2");
	expect(out[1] == 0x00U, "SERR second write drops bit 2");
}

/*
 * IOCHK: set bit 3, then back to bit 0 and 1 only.
 */
static void
test_clear_iochk(void)
{
	uint8_t out[AMD64_NMI_CLEAR_MAX];
	unsigned count;

	/* Port B read 0x40: the writes are 0x08 then 0x00. */
	count = 0;
	amd64_nmi_reason_clear(0x40U, out, &count);
	expect(count == 2, "IOCHK takes two writes");
	expect(out[0] == 0x08U, "IOCHK first write sets bit 3");
	expect(out[1] == 0x00U, "IOCHK second write drops bit 3");
}

/*
 * Both latches take four writes, SERR first.
 */
static void
test_clear_both(void)
{
	uint8_t out[AMD64_NMI_CLEAR_MAX];
	unsigned count;

	/* Port B read 0xc0 with the PIT gate set (bit 0): 0x05, 0x01, 0x09, 0x01. */
	count = 0;
	amd64_nmi_reason_clear(0xc1U, out, &count);
	expect(count == 4, "both latches take four writes");
	expect(out[0] == 0x05U, "both: SERR clear bit with the gate");
	expect(out[1] == 0x01U, "both: back to the gate");
	expect(out[2] == 0x09U, "both: IOCHK clear bit with the gate");
	expect(out[3] == 0x01U, "both: back to the gate again");
}

/*
 * Bits 0 and 1 are carried over; bits 2 and 3 never stay set at the end,
 * even when the read value had them set.
 */
static void
test_clear_keeps_low_bits(void)
{
	uint8_t out[AMD64_NMI_CLEAR_MAX];
	unsigned count;

	/* Port B read 0x8f: speaker and gate set, and both disable bits set. */
	count = 0;
	amd64_nmi_reason_clear(0x8fU, out, &count);
	expect(count == 2, "low bits SERR takes two writes");
	expect(out[0] == 0x07U, "bits 1 and 0 kept in the first write");
	expect(out[1] == 0x03U, "bits 1 and 0 kept, bits 2 and 3 zero, in the last write");

	/* Port B read 0x4e: speaker set, gate clear. */
	amd64_nmi_reason_clear(0x4eU, out, &count);
	expect(count == 2, "speaker IOCHK takes two writes");
	expect(out[0] == 0x0aU, "speaker bit kept with the IOCHK clear bit");
	expect(out[1] == 0x02U, "speaker bit kept alone at the end");
}

/*
 * One NMI is noted, then taken once.
 */
static void
test_note_and_take(void)
{
	struct amd64_nmi_slot slot;
	struct amd64_nmi_record in;
	struct amd64_nmi_record out;
	uint32_t count;
	int got;

	/* Notes one NMI from CPU 3 interrupting ring 3. */
	memset(&slot, 0, sizeof(slot));
	in.cpu = 3;
	in.reason = 0x30U;
	in.rip = 0x0000123456789abcULL;
	in.cs = 0x23U;
	amd64_nmi_note(&slot, &in);

	/* Takes it: the record is intact and the count is 1. */
	memset(&out, 0, sizeof(out));
	count = 0;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 1, "a noted NMI is taken");
	expect(count == 1, "count is 1 after one NMI");
	expect(out.cpu == 3U, "record cpu");
	expect(out.reason == 0x30U, "record reason");
	expect(out.rip == 0x0000123456789abcULL, "record rip");
	expect(out.cs == 0x23U, "record cs");

	/* The slot is empty again. */
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 0, "a record is taken only once");
}

/*
 * A second NMI does not overwrite a record that is waiting.
 */
static void
test_note_keeps_full_record(void)
{
	struct amd64_nmi_slot slot;
	struct amd64_nmi_record first;
	struct amd64_nmi_record second;
	struct amd64_nmi_record out;
	uint32_t count;
	int got;

	/* Notes two NMIs before anything is taken. */
	memset(&slot, 0, sizeof(slot));
	first.cpu = 1;
	first.reason = 0;
	first.rip = 0x1111U;
	first.cs = 0x08U;
	second.cpu = 1;
	second.reason = 0x10U;
	second.rip = 0x2222U;
	second.cs = 0x23U;
	amd64_nmi_note(&slot, &first);
	amd64_nmi_note(&slot, &second);

	/* The first record survives and the count says two. */
	count = 0;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 1, "the waiting record is taken");
	expect(out.rip == 0x1111U, "the waiting record is not overwritten");
	expect(out.cs == 0x08U, "the waiting record keeps its cs");
	expect(count == 2, "the count includes the dropped NMI");

	/* After the take, a new NMI keeps its record again. */
	amd64_nmi_note(&slot, &second);
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 1, "a record is kept after the slot was emptied");
	expect(out.rip == 0x2222U, "the later record is the new one");
	expect(count == 3, "the count keeps growing across takes");
}

/*
 * Every NMI is counted, however many records are dropped.
 */
static void
test_note_counts_everything(void)
{
	struct amd64_nmi_slot slot;
	struct amd64_nmi_record record;
	struct amd64_nmi_record out;
	uint32_t count;
	unsigned index;
	int got;

	/* Notes 1000 NMIs with nobody taking. */
	memset(&slot, 0, sizeof(slot));
	memset(&record, 0, sizeof(record));
	for (index = 0; index < 1000U; index++)
		amd64_nmi_note(&slot, &record);

	/* One record is pending and the count is exact. */
	count = 0;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 1, "a record is pending after many NMIs");
	expect(count == 1000U, "every NMI is counted");
}

/*
 * Nothing pending, nothing taken, outputs untouched.
 */
static void
test_take_empty(void)
{
	struct amd64_nmi_slot slot;
	struct amd64_nmi_record out;
	uint32_t count;
	int got;

	/* A fresh slot has nothing to take. */
	memset(&slot, 0, sizeof(slot));
	memset(&out, 0x5a, sizeof(out));
	count = 77;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 0, "an empty slot gives nothing");
	expect(count == 77U, "an empty take leaves the count alone");
	expect(out.cpu == 0x5a5a5a5aU, "an empty take leaves the record alone");

	/* A slot that is still being written gives nothing either. */
	slot.state = AMD64_NMI_SLOT_WRITING;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 0, "a slot being written gives nothing");
}

/*
 * The count stops at its maximum and does not wrap to zero.
 */
static void
test_count_saturates(void)
{
	struct amd64_nmi_slot slot;
	struct amd64_nmi_record record;
	struct amd64_nmi_record out;
	uint32_t count;
	int got;

	/* Starts one below the maximum and notes three NMIs. */
	memset(&slot, 0, sizeof(slot));
	memset(&record, 0, sizeof(record));
	slot.count = 0xfffffffeU;
	amd64_nmi_note(&slot, &record);
	amd64_nmi_note(&slot, &record);
	amd64_nmi_note(&slot, &record);

	/* The count sits at the maximum. */
	count = 0;
	got = amd64_nmi_take(&slot, &out, &count);
	expect(got == 1, "a record is pending at the maximum");
	expect(count == 0xffffffffU, "the count saturates");
}

/*
 * The first 16 reports and every 256th after that are printed.
 */
static void
test_report_wanted(void)
{
	uint32_t number;

	/* The first sixteen. */
	for (number = 1; number <= 16U; number++)
		expect(amd64_nmi_report_wanted(number) == 1, "the first 16 reports are printed");

	/* The seventeenth up to the 255th are not. */
	expect(amd64_nmi_report_wanted(17U) == 0, "report 17 is not printed");
	expect(amd64_nmi_report_wanted(255U) == 0, "report 255 is not printed");

	/* Every 256th is. */
	expect(amd64_nmi_report_wanted(256U) == 1, "report 256 is printed");
	expect(amd64_nmi_report_wanted(257U) == 0, "report 257 is not printed");
	expect(amd64_nmi_report_wanted(512U) == 1, "report 512 is printed");
}
