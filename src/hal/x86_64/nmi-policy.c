/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy helpers for the amd64 non-maskable interrupt.
 */

#include "nmi-policy.h"

/*
 * Decides what one NMI means.
 *
 * A stop request wins over every other source, because a panicking CPU's
 * broadcast must halt this CPU even when a chipset latch happens to be set.
 * stop_requested is nonzero only on a CPU the request asks to stop.
 */
enum amd64_nmi_action
amd64_nmi_action(
	int stop_requested,
	uint8_t reason)
{
	/* A panicking CPU asked this one to stop. */
	if (stop_requested != 0)
		return AMD64_NMI_ACTION_PARK;

	/* The chipset reports a system error: data may already be damaged. */
	if ((reason & AMD64_NMI_REASON_SERR) != 0U)
		return AMD64_NMI_ACTION_FATAL;

	/* The chipset reports an I/O channel check: same danger. */
	if ((reason & AMD64_NMI_REASON_IOCHK) != 0U)
		return AMD64_NMI_ACTION_FATAL;

	/* No known source: the NMI is noted and the interrupted code resumes. */
	return AMD64_NMI_ACTION_RECORD;
}

/*
 * Decides whether a stop request asks the CPU that took the NMI to stop.
 */
int
amd64_nmi_stop_applies(
	uint32_t requested,
	uint32_t self)
{
	/* Nobody asked. */
	if (requested == 0U)
		return 0;

	/* A CPU that cannot be named cannot be told from the one that asked. */
	if (self >= AMD64_NMI_CPU_UNKNOWN)
		return 1;

	/* The CPU that asked is running the stop; it is not asked to park. */
	if (requested == self + 1U)
		return 0;

	/* Every other CPU is asked to stop. */
	return 1;
}

/*
 * Lists the values to write to port B to acknowledge the latches set in reason.
 */
void
amd64_nmi_reason_clear(
	uint8_t reason,
	uint8_t out[AMD64_NMI_CLEAR_MAX],
	unsigned *count)
{
	uint8_t keep;
	unsigned used;

	/* The PIT gate and speaker bits that every write carries over. */
	keep = (uint8_t)(reason & AMD64_NMI_PORT_KEEP);
	used = 0;

	/* Pulses the system error clear bit, then drops it again. */
	if ((reason & AMD64_NMI_REASON_SERR) != 0U) {
		out[used] = (uint8_t)(keep | AMD64_NMI_PORT_SERR_CLEAR);
		used++;
		out[used] = keep;
		used++;
	}

	/* Pulses the I/O channel check clear bit, then drops it again. */
	if ((reason & AMD64_NMI_REASON_IOCHK) != 0U) {
		out[used] = (uint8_t)(keep | AMD64_NMI_PORT_IOCHK_CLEAR);
		used++;
		out[used] = keep;
		used++;
	}

	/* Reports how many writes the caller must make. */
	*count = used;
}

/*
 * Notes one NMI in slot: counts it, and keeps record when the slot is EMPTY.
 */
void
amd64_nmi_note(
	struct amd64_nmi_slot *slot,
	const struct amd64_nmi_record *record)
{
	uint32_t seen;
	uint32_t expected;
	int claimed;

	/*
	 * Counts the NMI, stopping at the maximum.  Only this CPU's NMI path
	 * writes the count and an NMI cannot nest, so a load and a store are
	 * enough.
	 */
	seen = __atomic_load_n(&slot->count, __ATOMIC_RELAXED);
	if (seen != 0xffffffffU)
		__atomic_store_n(&slot->count, seen + 1U, __ATOMIC_RELAXED);

	/* Claims the slot; a record still waiting to be reported is kept. */
	expected = AMD64_NMI_SLOT_EMPTY;
	claimed = __atomic_compare_exchange_n(&slot->state,
					      &expected,
					      AMD64_NMI_SLOT_WRITING,
					      0,
					      __ATOMIC_ACQUIRE,
					      __ATOMIC_RELAXED);
	if (!claimed)
		return;

	/* Fills the claimed slot and hands it to the reporting path. */
	slot->record = *record;
	__atomic_store_n(&slot->state, AMD64_NMI_SLOT_FULL, __ATOMIC_RELEASE);
}

/*
 * Takes the pending record out of slot and empties the slot.
 */
int
amd64_nmi_take(
	struct amd64_nmi_slot *slot,
	struct amd64_nmi_record *record,
	uint32_t *count)
{
	uint32_t state;

	/* Leaves the slot alone unless a record was completely written. */
	state = __atomic_load_n(&slot->state, __ATOMIC_ACQUIRE);
	if (state != AMD64_NMI_SLOT_FULL)
		return 0;

	/* Copies the record and the count out before the slot is reused. */
	*record = slot->record;
	*count = __atomic_load_n(&slot->count, __ATOMIC_RELAXED);

	/* Lets the next NMI keep its record. */
	__atomic_store_n(&slot->state, AMD64_NMI_SLOT_EMPTY, __ATOMIC_RELEASE);

	/* Succeeded: one record was taken. */
	return 1;
}

/*
 * Reports whether the report_number-th report (counted from 1) is printed.
 */
int
amd64_nmi_report_wanted(
	uint32_t report_number)
{
	/* The first few reports are always printed. */
	if (report_number <= AMD64_NMI_REPORT_FIRST)
		return 1;

	/* After that, only every AMD64_NMI_REPORT_EVERY-th one. */
	if ((report_number % AMD64_NMI_REPORT_EVERY) == 0U)
		return 1;

	/* Everything else is counted but not printed. */
	return 0;
}
