/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 non-maskable-interrupt policy shared with host fixtures.
 *
 * The policy answers three questions without touching hardware: what an NMI
 * means for the machine (park, stop with a report, or note and carry on),
 * which values acknowledge the NMI status latches of system control port B,
 * and how a note left by an NMI is handed to code that may print it.
 */

#ifndef KERN_HAL_AMD64_NMI_POLICY_H
#define KERN_HAL_AMD64_NMI_POLICY_H

#include <hal/types.h>

/*
 * System control port B (I/O port 0x61) as read on an NMI.
 *
 * Bit 7 is the system error latch (SERR# from the chipset) and bit 6 is the
 * I/O channel check latch (IOCHK#).  Bit 0 gates the PIT's timer 2 and bit 1
 * drives the speaker; the kernel's calibration code owns both, so a write
 * that acknowledges an NMI must carry them over unchanged.  Bits 2 and 3
 * are the disable bits of the two latches: setting one clears its latch,
 * and it must be written back to zero to let the next NMI of that kind in.
 */
#define AMD64_NMI_REASON_SERR       0x80U
#define AMD64_NMI_REASON_IOCHK      0x40U
#define AMD64_NMI_PORT_KEEP         0x03U
#define AMD64_NMI_PORT_SERR_CLEAR   0x04U
#define AMD64_NMI_PORT_IOCHK_CLEAR  0x08U

/*
 * The value of a CPU whose own value cannot be read (the same as the fatal
 * guard's).  The stop request names the CPU that asked as its value plus
 * one, so a request of AMD64_NMI_CPU_UNKNOWN + 1 is one no CPU can claim.
 */
#define AMD64_NMI_CPU_UNKNOWN       0xfffffffeU

/* How many reports are printed at the start, and then how often one is. */
#define AMD64_NMI_REPORT_FIRST      16U
#define AMD64_NMI_REPORT_EVERY      256U

/* The most writes amd64_nmi_reason_clear() asks for: two per latch. */
#define AMD64_NMI_CLEAR_MAX         4U

/* What the machine does with one NMI. */
enum amd64_nmi_action {
	/* A stop NMI from a panicking CPU: this CPU halts for good. */
	AMD64_NMI_ACTION_PARK = 0,

	/* A chipset error report: memory or bus data may be damaged, so stop. */
	AMD64_NMI_ACTION_FATAL,

	/* An NMI nobody explains: note it and resume the interrupted code. */
	AMD64_NMI_ACTION_RECORD
};

/*
 * What one NMI left behind, as filled in by the NMI path.
 *
 * cpu is the logical CPU that took the NMI, rip and cs are where it was
 * interrupted (cs tells ring 3 from ring 0), and reason is port B as read.
 */
struct amd64_nmi_record {
	uint32_t cpu;
	uint32_t reason;
	uint64_t rip;
	uint64_t cs;
};

/* States of one note slot. */
#define AMD64_NMI_SLOT_EMPTY    0U
#define AMD64_NMI_SLOT_WRITING  1U
#define AMD64_NMI_SLOT_FULL     2U

/*
 * One CPU's mailbox from its NMI path to its reporting path.
 *
 * Only the owning CPU touches it, and the NMI path runs on that CPU while
 * the reporting path runs with interrupts off, so the NMI can interrupt the
 * reporter but never the other way round.  The slot is zero-initialized
 * (EMPTY, count 0).  state moves EMPTY, WRITING, FULL, EMPTY: while it is
 * not EMPTY, a new NMI only adds to count, so a record being read is never
 * overwritten.  count is the number of NMIs seen so far and stops at its
 * maximum value instead of wrapping.
 */
struct amd64_nmi_slot {
	uint32_t state;
	uint32_t count;
	struct amd64_nmi_record record;
};

/*
 * Decides what one NMI means.
 *
 * stop_requested is nonzero when this CPU is asked to stop, that is when a
 * panicking CPU has asked every other CPU to stop and this CPU is not the
 * one that asked (amd64_nmi_stop_applies() answers that); reason is port B
 * as read.  A stop request always parks, whatever reason says.  Otherwise an SERR or IOCHK latch is fatal and anything else
 * is recorded.  The place the NMI interrupted (ring 3 or ring 0) is not an
 * input on purpose: it never changes the decision.
 */
enum amd64_nmi_action amd64_nmi_action(int stop_requested, uint8_t reason);

/*
 * Decides whether a stop request asks the CPU that took the NMI to stop.
 *
 * requested is the value the request holds: 0 when nobody asked, else the
 * value of the CPU that asked plus one.  self is the value of the CPU that
 * took the NMI, in the same space as the asking CPU's value.  Returns 0 when
 * nobody asked, and 0 when this CPU is the one that asked (it is running the
 * stop, and a later NMI on it is not a request to park).  Returns 1 for
 * every other CPU, and for a CPU whose value is AMD64_NMI_CPU_UNKNOWN or
 * above, which cannot be told from the one that asked and so stops as every
 * request stopped it before.
 */
int amd64_nmi_stop_applies(uint32_t requested, uint32_t self);

/*
 * Lists the values to write to port B to acknowledge the latches set in reason.
 *
 * out receives up to AMD64_NMI_CLEAR_MAX values to write in order, and
 * *count says how many (0 when neither latch is set).  Each latch takes two
 * writes: its clear bit set, then port B with bits 2 and 3 back at zero.
 * Bits 0 and 1 are carried over from reason in every write.
 */
void amd64_nmi_reason_clear(uint8_t reason, uint8_t out[AMD64_NMI_CLEAR_MAX], unsigned *count);

/*
 * Notes one NMI in slot: counts it, and keeps record when the slot is EMPTY.
 */
void amd64_nmi_note(struct amd64_nmi_slot *slot, const struct amd64_nmi_record *record);

/*
 * Takes the pending record out of slot and empties the slot.
 *
 * Returns 1 and fills *record and *count (NMIs seen so far) when a record
 * was pending, and 0 with both left alone when not.
 */
int amd64_nmi_take(struct amd64_nmi_slot *slot, struct amd64_nmi_record *record, uint32_t *count);

/*
 * Reports whether the report_number-th report (counted from 1) is printed.
 *
 * The first AMD64_NMI_REPORT_FIRST reports are printed, then every
 * AMD64_NMI_REPORT_EVERY-th one, so a flood of NMIs cannot flood the console.
 */
int amd64_nmi_report_wanted(uint32_t report_number);

#endif
