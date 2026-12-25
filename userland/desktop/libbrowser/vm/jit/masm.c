/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macro assembler's parts that do not depend on the machine: the code
 * buffer, the labels, the places that wait for them, the calls that wait for
 * the code's place, and the finish that resolves the labels' places through
 * the machine's file.
 *
 * In a build with no macro assembler only vm_masm_supported and the answers
 * of the calls' linking, which the code region asks for, are here.
 */

#include "masm.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The first capacities of the buffers. */
#define MASM_FIRST_BYTES	256U
#define MASM_FIRST_LABELS	16U
#define MASM_FIRST_FIXUPS	16U
#define MASM_FIRST_SITES	16U

/* The offset of a label that is not bound yet. */
#define MASM_UNBOUND		UINT32_MAX

static int masm_reserve(struct vm_masm *m, size_t count);

#endif

/*
 * Tells whether this build has a macro assembler, and so a baseline
 * compiler: 0 where VM_MASM_ARCH is VM_MASM_ARCH_NONE.
 */
int
vm_masm_supported(void)
{
#if VM_MASM_ARCH != VM_MASM_ARCH_NONE
	/* A machine the macro assembler writes for. */
	return 1;
#else
	/* No machine: the interpreter only. */
	return 0;
#endif
}

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/*
 * Makes an assembler empty, with the most code it may write.
 *
 * Nothing is allocated until the first byte, label or waiting place.  A limit
 * above the offsets a label holds is brought down to them.
 */
void
vm_masm_init(
	struct vm_masm *m,
	size_t size_max)
{
	/* Starts with no buffer and no failure. */
	memset(m, 0, sizeof(*m));
	m->size_max = size_max;

	/* Every offset of the code is a label's 32 bits, and not the mark of an unbound one. */
	if (m->size_max >= MASM_UNBOUND)
		m->size_max = MASM_UNBOUND - 1U;
}

/*
 * Gives back an assembler's buffers, leaving it as vm_masm_init did: empty,
 * with no failure and the same limit, so that it may write other code.
 */
void
vm_masm_release(
	struct vm_masm *m)
{
	/* The code, the labels and the waiting places. */
	free(m->bytes);
	free(m->labels);
	free(m->fixups);
	free(m->sites);

	/* No code, label or waiting place is left, and no failure of the code that went. */
	m->error = 0;
	m->bytes = NULL;
	m->size = 0;
	m->capacity = 0;
	m->labels = NULL;
	m->label_count = 0;
	m->label_capacity = 0;
	m->fixups = NULL;
	m->fixup_count = 0;
	m->fixup_capacity = 0;
	m->saved = 0;
	m->far_labels = 0;
	m->sites = NULL;
	m->site_count = 0;
	m->site_capacity = 0;
	m->place_low = 0;
	m->place_high = 0;
	m->locals = 0;
}

/*
 * Says where the code may be put, anywhere in [low, high).  The calls written
 * after it go straight to their functions where that reaches from the whole
 * of the range.
 */
void
vm_masm_place_range(
	struct vm_masm *m,
	uint64_t low,
	uint64_t high)
{
	/* A failed assembler keeps nothing. */
	if (m->error != 0)
		return;

	/* The range the reach of each call is judged by. */
	m->place_low = low;
	m->place_high = high;
}

/*
 * Makes a new label, not bound: VM_MASM_NO_LABEL after a failure.
 */
vm_masm_label
vm_masm_label_new(
	struct vm_masm *m)
{
	uint32_t *labels;
	uint32_t capacity;
	vm_masm_label label;

	/* A failed assembler makes nothing. */
	if (m->error != 0)
		return VM_MASM_NO_LABEL;

	/* Grows the labels' table when it is full. */
	if (m->label_count == m->label_capacity) {
		capacity = m->label_capacity * 2U;
		if (capacity == 0U)
			capacity = MASM_FIRST_LABELS;
		if (capacity <= m->label_capacity || capacity >= VM_MASM_NO_LABEL) {
			m->error = E2BIG;
			return VM_MASM_NO_LABEL;
		}
		labels = realloc(m->labels, (size_t)capacity * sizeof(*labels));
		if (labels == NULL) {
			m->error = ENOMEM;
			return VM_MASM_NO_LABEL;
		}
		m->labels = labels;
		m->label_capacity = capacity;
	}

	/* The new label, not bound. */
	label = m->label_count;
	m->labels[label] = MASM_UNBOUND;
	m->label_count++;
	return label;
}

/*
 * Marks every label made so far as one that may be far from a conditional
 * branch to it (the machine's file decides what that changes).
 */
void
vm_masm_far_labels(
	struct vm_masm *m)
{
	/* A failed assembler marks nothing. */
	if (m->error != 0)
		return;

	/* The labels made from here on are near. */
	m->far_labels = m->label_count;
}

/*
 * Binds a label at the end of the code written so far.
 */
void
vm_masm_bind(
	struct vm_masm *m,
	vm_masm_label label)
{
	/* A failed assembler binds nothing. */
	if (m->error != 0)
		return;

	/* A label the assembler did not make. */
	if (label >= m->label_count) {
		m->error = EINVAL;
		return;
	}

	/* A label bound already. */
	if (m->labels[label] != MASM_UNBOUND) {
		m->error = EINVAL;
		return;
	}

	/* The end of the code, which the limit keeps within a label's 32 bits. */
	m->labels[label] = (uint32_t)m->size;
}

/*
 * Gives the offset of the next byte to be written.
 */
size_t
vm_masm_offset(
	const struct vm_masm *m)
{
	return m->size;
}

/*
 * Resolves every place that waits for a label: 0, or the assembler's error
 * (EINVAL for a label never bound, E2BIG for a branch out of reach).
 */
int
vm_masm_finish(
	struct vm_masm *m)
{
	const struct vm_masm_fixup *fixup;
	uint32_t target;
	uint32_t i;
	int error;

	/* A failure while writing. */
	if (m->error != 0)
		return m->error;

	/* Patches each waiting place with its label's offset. */
	for (i = 0; i < m->fixup_count; i++) {
		fixup = &m->fixups[i];

		/* A label never made or never bound. */
		if (fixup->label >= m->label_count) {
			m->error = EINVAL;
			return m->error;
		}
		target = m->labels[fixup->label];
		if (target == MASM_UNBOUND) {
			m->error = EINVAL;
			return m->error;
		}

		/* The machine writes what the place takes. */
		error = vm_masm_arch_patch(m, fixup, target);
		if (error != 0) {
			m->error = error;
			return m->error;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Writes bytes as they are (the tests' use).
 */
void
vm_masm_emit_bytes(
	struct vm_masm *m,
	const void *bytes,
	size_t count)
{
	int error;

	/* No bytes: there may be no buffer to copy to yet. */
	if (count == 0)
		return;

	/* Room for them. */
	error = masm_reserve(m, count);
	if (error != 0)
		return;

	/* Copies them to the end. */
	memcpy(m->bytes + m->size, bytes, count);
	m->size += count;
}

/*
 * Writes one byte (the low 8 bits of byte).
 */
void
vm_masm_put8(
	struct vm_masm *m,
	uint32_t byte)
{
	int error;

	/* Room for it. */
	error = masm_reserve(m, 1);
	if (error != 0)
		return;

	/* Appends it. */
	m->bytes[m->size] = (unsigned char)(byte & 0xffU);
	m->size++;
}

#ifndef VM_MASM_UNWIND

/*
 * Writes nothing: the system unwinds a stack through a unit by no data of the
 * unit's.
 */
uint32_t
vm_masm_unwind(
	struct vm_masm *m)
{
	(void)m;

	/* No data, so no offset of it. */
	return 0;
}

#endif

/*
 * Writes a word of 32 bits, the low byte first.
 */
void
vm_masm_put32(
	struct vm_masm *m,
	uint32_t word)
{
	int error;

	/* Room for it. */
	error = masm_reserve(m, 4);
	if (error != 0)
		return;

	/* Appends its four bytes, the low one first. */
	m->bytes[m->size] = (unsigned char)(word & 0xffU);
	m->bytes[m->size + 1U] = (unsigned char)((word >> 8) & 0xffU);
	m->bytes[m->size + 2U] = (unsigned char)((word >> 16) & 0xffU);
	m->bytes[m->size + 3U] = (unsigned char)((word >> 24) & 0xffU);
	m->size += 4U;
}

/*
 * Writes a word of 64 bits, the low byte first.
 */
void
vm_masm_put64(
	struct vm_masm *m,
	uint64_t word)
{
	/* The low half, then the high one. */
	vm_masm_put32(m, (uint32_t)(word & 0xffffffffU));
	vm_masm_put32(m, (uint32_t)(word >> 32));
}

/*
 * Fails an assembler, unless it failed already (the first failure stays).
 */
void
vm_masm_fail(
	struct vm_masm *m,
	int error)
{
	/* Keeps the first failure. */
	if (m->error == 0)
		m->error = error;
}

/*
 * Records a place in the code that waits for a label's offset.
 */
void
vm_masm_wait(
	struct vm_masm *m,
	vm_masm_label label,
	uint32_t at,
	uint32_t kind)
{
	struct vm_masm_fixup *fixups;
	uint32_t capacity;

	/* A failed assembler records nothing. */
	if (m->error != 0)
		return;

	/* A label the assembler did not make. */
	if (label >= m->label_count) {
		m->error = EINVAL;
		return;
	}

	/* Grows the waiting places' table when it is full. */
	if (m->fixup_count == m->fixup_capacity) {
		capacity = m->fixup_capacity * 2U;
		if (capacity == 0U)
			capacity = MASM_FIRST_FIXUPS;
		if (capacity <= m->fixup_capacity) {
			m->error = E2BIG;
			return;
		}
		fixups = realloc(m->fixups, (size_t)capacity * sizeof(*fixups));
		if (fixups == NULL) {
			m->error = ENOMEM;
			return;
		}
		m->fixups = fixups;
		m->fixup_capacity = capacity;
	}

	/* The new waiting place. */
	m->fixups[m->fixup_count].at = at;
	m->fixups[m->fixup_count].label = label;
	m->fixups[m->fixup_count].kind = kind;
	m->fixup_count++;
}

/*
 * Records a call of the code that waits for its place: the instruction at at,
 * to the function at address, number callee.
 */
void
vm_masm_put_site(
	struct vm_masm *m,
	uint32_t at,
	uint32_t callee,
	uint64_t address)
{
	struct vm_masm_site *sites;
	uint32_t capacity;

	/* A failed assembler records nothing. */
	if (m->error != 0)
		return;

	/* Grows the calls' table when it is full. */
	if (m->site_count == m->site_capacity) {
		capacity = m->site_capacity * 2U;
		if (capacity == 0U)
			capacity = MASM_FIRST_SITES;
		if (capacity <= m->site_capacity) {
			m->error = E2BIG;
			return;
		}
		sites = realloc(m->sites, (size_t)capacity * sizeof(*sites));
		if (sites == NULL) {
			m->error = ENOMEM;
			return;
		}
		m->sites = sites;
		m->site_capacity = capacity;
	}

	/* The new call. */
	m->sites[m->site_count].at = at;
	m->sites[m->site_count].callee = callee;
	m->sites[m->site_count].address = address;
	m->site_count++;
}

/*
 * Writes a word of 32 bits, the low byte first, over code already written.
 */
void
vm_masm_patch32(
	struct vm_masm *m,
	uint32_t at,
	uint32_t word)
{
	/* A place outside the code is the machine's misuse. */
	if ((size_t)at + 4U > m->size) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* Its four bytes, the low one first. */
	m->bytes[at] = (unsigned char)(word & 0xffU);
	m->bytes[at + 1U] = (unsigned char)((word >> 8) & 0xffU);
	m->bytes[at + 2U] = (unsigned char)((word >> 16) & 0xffU);
	m->bytes[at + 3U] = (unsigned char)((word >> 24) & 0xffU);
}

/*
 * Records a unit's take of the locals and gives the bytes it moves the stack
 * pointer by, a multiple of 16 so that the stack stays aligned at the calls.
 * 0 for no slot, and 0 for a count past the most or a second take, which fail
 * the assembler.  The take of every machine asks it.
 */
uint32_t
vm_masm_locals_take(
	struct vm_masm *m,
	uint32_t slots)
{
	/* More slots than a unit may take, or a take when one was made. */
	if (slots > VM_MASM_LOCALS_MAX || m->locals != 0U) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* 8 bytes a slot, rounded up to 16. */
	m->locals = slots;
	return (8U * slots + 15U) & ~15U;
}

/*
 * Gives the bytes a drop of the locals moves the stack pointer back by, the
 * take's: 0 for no slot, and 0 for another count than the take's, which fails
 * the assembler.  The take is not forgotten, as the code written after a drop
 * may still use the locals.  The drop of every machine asks it.
 */
uint32_t
vm_masm_locals_drop(
	struct vm_masm *m,
	uint32_t slots)
{
	/* A count the take did not have. */
	if (slots != m->locals) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* The take's bytes. */
	return (8U * slots + 15U) & ~15U;
}

/*
 * Tells whether the unit's code has taken a local's slot: 0 for one it has
 * not, which fails the assembler.
 */
int
vm_masm_local_taken(
	struct vm_masm *m,
	int64_t slot)
{
	/* Below the first slot, or not below the count taken. */
	if (slot < 0 || slot >= (int64_t)m->locals) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* Succeeded: the slot is in the frame. */
	return 1;
}

/*
 * Makes room for count more bytes: 0, or the assembler's error (which also
 * stays in it).
 */
static int
masm_reserve(
	struct vm_masm *m,
	size_t count)
{
	unsigned char *bytes;
	size_t capacity;

	/* A failed assembler writes nothing. */
	if (m->error != 0)
		return m->error;

	/* More code than the unit may have. */
	if (count > m->size_max || m->size > m->size_max - count) {
		m->error = E2BIG;
		return m->error;
	}

	/* Room already. */
	if (m->size + count <= m->capacity)
		return 0;

	/* Doubles the buffer until the bytes fit, but not past the limit. */
	capacity = m->capacity;
	if (capacity == 0)
		capacity = MASM_FIRST_BYTES;
	while (capacity < m->size + count) {
		/* Doubling would pass the limit, which the bytes fit under. */
		if (capacity > m->size_max / 2U) {
			capacity = m->size_max;
			break;
		}
		capacity *= 2U;
	}

	/* The first capacity may be above a small limit. */
	if (capacity > m->size_max)
		capacity = m->size_max;

	/* Moves the code into the larger buffer. */
	bytes = realloc(m->bytes, capacity);
	if (bytes == NULL) {
		m->error = ENOMEM;
		return m->error;
	}
	m->bytes = bytes;
	m->capacity = capacity;
	return 0;
}

#else

/* No machine: a call reaches nowhere and needs no relay. */
uint64_t
vm_masm_call_reach(void)
{
	return 0;
}

/* No machine: no relay. */
size_t
vm_masm_relay_size(
	uint32_t count,
	int use_far)
{
	(void)count;
	(void)use_far;
	return 0;
}

/* No machine: no relay to be near. */
uint32_t
vm_masm_relay_reach(void)
{
	return 0;
}

/* No machine: no relay. */
int
vm_masm_relay_far(
	const uint64_t *addresses,
	uint32_t count,
	uint64_t low,
	uint64_t high)
{
	(void)addresses;
	(void)count;
	(void)low;
	(void)high;
	return 0;
}

/* No machine: no relay is written. */
int
vm_masm_relay(
	unsigned char *bytes,
	uint64_t place,
	const uint64_t *addresses,
	uint32_t count,
	int use_far)
{
	(void)bytes;
	(void)place;
	(void)addresses;
	(void)count;
	(void)use_far;
	return ENOTSUP;
}

/* No machine: no code with calls to link. */
int
vm_masm_link(
	const struct vm_masm_site *sites,
	uint32_t count,
	unsigned char *bytes,
	uint64_t place,
	uint64_t relay,
	int use_far)
{
	(void)sites;
	(void)bytes;
	(void)place;
	(void)relay;
	(void)use_far;
	if (count != 0U)
		return ENOTSUP;
	return 0;
}

#endif
