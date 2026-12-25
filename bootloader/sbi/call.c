/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SBI calls: the environment calls of the supervisor.
 *
 * a7 names the extension, a6 the function, a0 to a5 carry the arguments, and
 * the answer goes back in a0 (the error) and a1 (the value).  Every address
 * and hart the supervisor names is checked before it is used.
 *
 * Procedure referenced: RISC-V Supervisor Binary Interface Specification
 * 2.0, chapter 3 (the calling convention), chapter 5 (the legacy
 * extensions) and chapters 4 to 12 (what each function takes and reports).
 */

#include "sbi.h"

/*
 * The most bytes one console write hands over, so that the hart does not stay
 * away from its requests and interrupts for long: about 3 ms at 115200 baud.
 */
#define CALL_CONSOLE_BYTES		32U

/*
 * What one extension's function reports.
 */
struct call_result {
	long error;		/* SBI_SUCCESS or an SBI_ERR_ value */
	long value;		/* what a1 carries */
};

static struct call_result call_base(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_time(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_ipi(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_fence(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_hart(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_reset(uint64_t function, const struct sbi_frame *frame);
static struct call_result call_console(uint64_t function, const struct sbi_frame *frame);
static long resolve_harts(uint64_t mask, uint64_t base, uint32_t *set);

/*
 * Handles the environment call whose registers are in the frame.
 *
 * Only a0 and a1 change; a legacy call changes a0 alone.
 */
void
sbi_call(
	struct sbi_frame *frame)
{
	struct call_result result;
	uint64_t extension;
	uint64_t function;

	/* Takes the extension and function the caller names. */
	extension = frame->x[SBI_REG_A7];
	function = frame->x[SBI_REG_A6];

	/* The legacy calls of the earlier specification are not offered. */
	if (extension <= SBI_EXT_LEGACY_LAST) {
		frame->x[SBI_REG_A0] = (uint64_t)(long)SBI_ERR_NOT_SUPPORTED;

		/* a1 is the caller's still. */
		return;
	}

	/* Hands the call to its extension. */
	switch (extension) {
	case SBI_EXT_BASE:
		result = call_base(function, frame);
		break;
	case SBI_EXT_TIME:
		result = call_time(function, frame);
		break;
	case SBI_EXT_IPI:
		result = call_ipi(function, frame);
		break;
	case SBI_EXT_RFENCE:
		result = call_fence(function, frame);
		break;
	case SBI_EXT_HSM:
		result = call_hart(function, frame);
		break;
	case SBI_EXT_SRST:
		result = call_reset(function, frame);
		break;
	case SBI_EXT_DBCN:
		result = call_console(function, frame);
		break;
	default:
		result.error = SBI_ERR_NOT_SUPPORTED;
		result.value = 0;
		break;
	}

	/* Gives the answer back. */
	frame->x[SBI_REG_A0] = (uint64_t)result.error;
	frame->x[SBI_REG_A1] = (uint64_t)result.value;
}

/*
 * Tells whether the bytes from address are RAM the supervisor may use: inside
 * the machine's memory and outside the firmware's two megabytes.
 *
 * Procedure referenced: SBI Specification 2.0, section 3.2 (the
 * implementation checks that the supervisor may access a physical range).
 */
int
sbi_supervisor_range(
	uint64_t address,
	uint64_t size)
{
	uint64_t offset;
	uint64_t reserved_end;

	/* The range must lie inside the memory, without wrapping. */
	if (address < sbi_machine.memory_base)
		return 0;

	/* Its end is compared as a length, which cannot overflow. */
	offset = address - sbi_machine.memory_base;
	if (offset >= sbi_machine.memory_size || size > sbi_machine.memory_size - offset)
		return 0;

	/* It must not touch the firmware's own memory. */
	reserved_end = (uint64_t)SBI_FIRMWARE_BASE + SBI_RESERVED_SIZE;
	if (address < reserved_end && address + size > SBI_FIRMWARE_BASE)
		return 0;

	/* Succeeded: the supervisor may use it. */
	return 1;
}

/* The base extension: what the firmware is and what it offers. */
static struct call_result
call_base(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	const struct sbi_hart *record;
	uint64_t wanted;
	uint64_t hart;

	/* Finds the calling hart's record, and starts from a successful answer. */
	hart = sbi_hart_current();
	record = sbi_hart_record(hart);
	result.error = SBI_SUCCESS;
	result.value = 0;

	/* Reports the fact the function asks. */
	switch (function) {
	case SBI_BASE_SPEC_VERSION:
		result.value = SBI_SPEC_VERSION;
		break;
	case SBI_BASE_IMPL_ID:
		result.value = SBI_IMPLEMENTATION_ID;
		break;
	case SBI_BASE_IMPL_VERSION:
		result.value = SBI_IMPLEMENTATION_VERSION;
		break;
	case SBI_BASE_PROBE_EXTENSION:
		/* One for each extension offered, zero for the rest. */
		wanted = frame->x[SBI_REG_A0];
		if (wanted == SBI_EXT_BASE ||
		    wanted == SBI_EXT_TIME ||
		    wanted == SBI_EXT_IPI ||
		    wanted == SBI_EXT_RFENCE ||
		    wanted == SBI_EXT_HSM ||
		    wanted == SBI_EXT_SRST ||
		    wanted == SBI_EXT_DBCN)
			result.value = 1;

		break;
	case SBI_BASE_MVENDORID:
		result.value = (long)record->mvendorid;
		break;
	case SBI_BASE_MARCHID:
		result.value = (long)record->marchid;
		break;
	case SBI_BASE_MIMPID:
		result.value = (long)record->mimpid;
		break;
	default:
		result.error = SBI_ERR_NOT_SUPPORTED;
		break;
	}

	/* Succeeded: the answer. */
	return result;
}

/* The timer extension: arm the calling hart's timer. */
static struct call_result
call_time(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	uint64_t hart;

	/* The answer of a call that succeeds. */
	result.error = SBI_SUCCESS;
	result.value = 0;

	/* The extension has set_timer alone. */
	if (function != SBI_TIME_SET_TIMER) {
		result.error = SBI_ERR_NOT_SUPPORTED;

		/* Nothing is armed. */
		return result;
	}

	/* Arms the calling hart's timer. */
	hart = sbi_hart_current();
	sbi_timer_set(hart, frame->x[SBI_REG_A0]);

	/* Succeeded: the timer is armed. */
	return result;
}

/* The IPI extension: the software interrupt of the named harts. */
static struct call_result
call_ipi(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	uint32_t set;
	uint32_t running;

	/* The answer of a function the extension lacks. */
	result.error = SBI_ERR_NOT_SUPPORTED;
	result.value = 0;

	/* The extension has send_ipi alone. */
	if (function != SBI_IPI_SEND)
		return result;

	/* Refuses a mask that names a hart there is none of. */
	result.error = resolve_harts(frame->x[SBI_REG_A0], frame->x[SBI_REG_A1], &set);
	if (result.error != SBI_SUCCESS)
		return result;

	/* Interrupts the ones that run a supervisor. */
	running = sbi_hart_running_set(set);
	sbi_hart_send(running, SBI_REQUEST_SSIP);

	/* Succeeded: each running hart was told. */
	return result;
}

/* The remote fence extension: fence.i and the two forms of sfence.vma. */
static struct call_result
call_fence(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	uint32_t set;

	/* The answer of a function the extension lacks. */
	result.error = SBI_ERR_NOT_SUPPORTED;
	result.value = 0;

	/* The hypervisor fences are not offered. */
	if (function > SBI_RFENCE_SFENCE_VMA_ASID)
		return result;

	/* Refuses a mask that names a hart there is none of. */
	result.error = resolve_harts(frame->x[SBI_REG_A0], frame->x[SBI_REG_A1], &set);
	if (result.error != SBI_SUCCESS)
		return result;

	/* Runs the fence on them and waits. */
	sbi_hart_fence(set, (unsigned)function, frame->x[SBI_REG_A2], frame->x[SBI_REG_A3], frame->x[SBI_REG_A4]);

	/* Succeeded: every running hart has run it. */
	return result;
}

/* The hart state management extension. */
static struct call_result
call_hart(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;

	/* The answer of a function the extension lacks. */
	result.error = SBI_ERR_NOT_SUPPORTED;
	result.value = 0;

	/* Start, stop and status; suspend is not offered. */
	switch (function) {
	case SBI_HSM_HART_START:
		result.error = sbi_hart_start(frame->x[SBI_REG_A0], frame->x[SBI_REG_A1], frame->x[SBI_REG_A2]);
		break;
	case SBI_HSM_HART_STOP:
		sbi_hart_stop();
		break;
	case SBI_HSM_HART_STATUS:
		result.error = sbi_hart_status(frame->x[SBI_REG_A0], &result.value);
		break;
	default:
		break;
	}

	/* Succeeded: the answer. */
	return result;
}

/* The system reset extension. */
static struct call_result
call_reset(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	uint32_t type;
	uint32_t reason;
	int supported;

	/* The answer of a function the extension lacks. */
	result.error = SBI_ERR_NOT_SUPPORTED;
	result.value = 0;

	/* The extension has system_reset alone. */
	if (function != SBI_SRST_SYSTEM_RESET)
		return result;

	/* Both arguments are 32 bits; a reserved or vendor value is refused. */
	type = (uint32_t)frame->x[SBI_REG_A0];
	reason = (uint32_t)frame->x[SBI_REG_A1];
	result.error = SBI_ERR_INVALID_PARAM;
	if (type > SBI_RESET_WARM_REBOOT)
		return result;

	/* So is such a reason. */
	if (reason > SBI_RESET_REASON_FAILURE)
		return result;

	/* A machine that cannot do it says so. */
	supported = sbi_reset_supported(type);
	if (!supported) {
		result.error = SBI_ERR_NOT_SUPPORTED;

		/* The machine stays up. */
		return result;
	}

	/* The machine goes down here, unless a hart the reset needs has stopped. */
	result.error = sbi_reset(type);

	/* Succeeded: the failure is the answer. */
	return result;
}

/* The debug console extension. */
static struct call_result
call_console(
	uint64_t function,
	const struct sbi_frame *frame)
{
	struct call_result result;
	uint64_t bytes;
	uint64_t address;
	uint64_t high;
	uint64_t index;
	int usable;
	int dropped;

	/* The answer of a function the extension lacks. */
	result.error = SBI_ERR_NOT_SUPPORTED;
	result.value = 0;
	if (function > SBI_DBCN_WRITE_BYTE)
		return result;

	/* A console given up fails the call rather than pretend to have written. */
	dropped = sbi_uart_dropped();
	if (dropped) {
		result.error = SBI_ERR_FAILED;

		/* Nothing is written. */
		return result;
	}

	/* A single byte needs no address. */
	if (function == SBI_DBCN_WRITE_BYTE) {
		sbi_uart_putc((char)(uint8_t)frame->x[SBI_REG_A0]);
		result.error = SBI_SUCCESS;

		/* The byte is written. */
		return result;
	}

	/* The buffer is a physical range of the supervisor's own, the high half of its address zero. */
	bytes = frame->x[SBI_REG_A0];
	address = frame->x[SBI_REG_A1];
	high = frame->x[SBI_REG_A2];
	result.error = SBI_ERR_INVALID_PARAM;
	if (high != 0)
		return result;

	/* A buffer with bytes in it must be memory the supervisor may use. */
	if (bytes != 0) {
		usable = sbi_supervisor_range(address, bytes);
		if (!usable)
			return result;
	}

	/* Nothing is ever read: the console has no input here. */
	result.error = SBI_SUCCESS;
	if (function == SBI_DBCN_READ)
		return result;

	/* Writes at most one share of the buffer and reports how much. */
	if (bytes > CALL_CONSOLE_BYTES)
		bytes = CALL_CONSOLE_BYTES;

	/* Sends the share a byte at a time. */
	for (index = 0; index < bytes; index++)
		sbi_uart_putc(*(const volatile char *)(uintptr_t)(address + index));

	/* Reports the share's size. */
	result.value = (long)bytes;

	/* Succeeded: the caller writes the rest if there is one. */
	return result;
}

/*
 * Turns a hart mask and its base into a set of the harts it names; a mask
 * that names a hart there is none of gives nothing and is refused.
 *
 * Procedure referenced: SBI Specification 2.0, section 3.1 (the hart mask,
 * and a base of all ones naming every hart).
 */
static long
resolve_harts(
	uint64_t mask,
	uint64_t base,
	uint32_t *set)
{
	uint32_t available;
	uint32_t named;
	uint64_t hart;
	int bit;

	/* Takes the harts there are. */
	available = sbi_hart_available_set();

	/* A base of all ones means every hart, whatever the mask. */
	if (base == ~(uint64_t)0) {
		*set = available;

		/* Every hart is named. */
		return SBI_SUCCESS;
	}

	/* A base beyond the table names no hart. */
	if (base >= SBI_HART_MAX)
		return SBI_ERR_INVALID_PARAM;

	/* Every bit set must name a hart there is. */
	named = 0;
	for (bit = 0; bit < 64; bit++) {
		/* A clear bit names nothing. */
		if ((mask & (1ULL << bit)) == 0)
			continue;

		/* A set bit must name a hart that is there. */
		hart = base + (uint64_t)bit;
		if (hart >= SBI_HART_MAX || (available & (1U << hart)) == 0)
			return SBI_ERR_INVALID_PARAM;

		/* Adds it to the set. */
		named |= 1U << hart;
	}

	/* Hands the set to the caller. */
	*set = named;

	/* Succeeded: the harts named. */
	return SBI_SUCCESS;
}
