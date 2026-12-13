/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy helpers for amd64 PC/AT early interrupt bring-up.
 */

#include "early-init-policy.h"

#define CPUID_APIC              (1U << 9)
#define CPUID_X2APIC            (1U << 21)
#define APIC_BASE_X2APIC        (1ULL << 10)
#define APIC_BASE_ENABLE        (1ULL << 11)
#define APIC_BASE_ADDRESS_MASK  0x000ffffffffff000ULL
#define IOAPIC_MAX_REDIRECTIONS 120U

/*
 * Classifies whether one CPU runs a local APIC mode the kernel can drive:
 * the xAPIC register page, or the x2APIC register interface of MSRs.
 */
enum amd64_apic_policy_result
amd64_apic_policy_evaluate(
	const struct amd64_apic_policy_input *input,
	uint32_t *apic_id)
{
	uint64_t mode;
	uint64_t base;
	uint32_t id;

	/* Requires both policy input and an APIC-identifier output. */
	if (input == NULL || apic_id == NULL)
		return AMD64_APIC_POLICY_INVALID_MODE;

	/* Publishes the CPUID xAPIC identifier before classifying the mode. */
	id = input->cpuid1_ebx >> 24;
	*apic_id = id;

	/* Requires architectural APIC support from CPUID leaf one. */
	if ((input->cpuid1_edx & CPUID_APIC) == 0)
		return AMD64_APIC_POLICY_NO_CPUID_APIC;

	/* Classifies the enable and x2APIC bits as an architectural pair. */
	mode = input->apic_base & (APIC_BASE_ENABLE | APIC_BASE_X2APIC);

	/*
	 * Accepts x2APIC whether or not firmware locked legacy xAPIC access
	 * off: the registers are MSRs, so neither the MADT base nor the lock
	 * applies, and the identifier is the 32-bit x2APIC one.
	 */
	if (mode == (APIC_BASE_ENABLE | APIC_BASE_X2APIC)) {
		/* Distinguishes valid x2APIC from inconsistent enumeration. */
		if ((input->cpuid1_ecx & CPUID_X2APIC) == 0)
			return AMD64_APIC_POLICY_X2APIC_UNSUPPORTED;

		/* Requires the x2APIC identifier the caller read from its MSR. */
		if (!input->x2apic_id_valid)
			return AMD64_APIC_POLICY_INVALID_MODE;

		/* Publishes the 32-bit identifier and bounds it to what the I/O APIC and MSI can address. */
		*apic_id = input->x2apic_id;
		if (input->x2apic_id > 255U)
			return AMD64_APIC_POLICY_ID_RANGE;

		/* Applies a caller-supplied expected identifier when present. */
		if (input->expected_apic_id != AMD64_APIC_EXPECT_ANY) {
			if (input->expected_apic_id > 255U)
				return AMD64_APIC_POLICY_ID_RANGE;
			if (input->x2apic_id != input->expected_apic_id)
				return AMD64_APIC_POLICY_ID_MISMATCH;
		}

		/* Accepts an enabled x2APIC configuration. */
		return AMD64_APIC_POLICY_X2APIC;
	}

	/* Rejects a locked legacy xAPIC on a CPU that is not in x2APIC mode. */
	if (input->lock_status_valid &&
	    (input->xapic_disable_status & 1U) != 0)
		return AMD64_APIC_POLICY_LEGACY_LOCKED;

	/* Rejects a disabled APIC and the reserved extended-only pair. */
	if (mode == 0)
		return AMD64_APIC_POLICY_DISABLED;
	if (mode == APIC_BASE_X2APIC)
		return AMD64_APIC_POLICY_INVALID_MODE;

	/* Requires an aligned MADT local-APIC address. */
	if (input->madt_base == 0 || (input->madt_base & 0xfffU) != 0)
		return AMD64_APIC_POLICY_INVALID_MADT_BASE;

	/* Requires the enabled hardware base to match the MADT base. */
	base = input->apic_base & APIC_BASE_ADDRESS_MASK;
	if (base != input->madt_base)
		return AMD64_APIC_POLICY_BASE_MISMATCH;

	/* Applies a caller-supplied expected xAPIC identifier when present. */
	if (input->expected_apic_id != AMD64_APIC_EXPECT_ANY) {
		/* Rejects identifiers which cannot be represented by xAPIC. */
		if (input->expected_apic_id > 255U)
			return AMD64_APIC_POLICY_ID_RANGE;

		/* Requires CPUID to identify the expected processor. */
		if (id != input->expected_apic_id)
			return AMD64_APIC_POLICY_ID_MISMATCH;
	}

	/* Accepts an enabled and consistent legacy xAPIC configuration. */
	return AMD64_APIC_POLICY_OK;
}

/*
 * Returns a stable diagnostic name for a local APIC policy result.
 */
const char *
amd64_apic_policy_result_name(
	enum amd64_apic_policy_result result)
{
	/* Maps every defined result and preserves an unknown fallback. */
	switch (result) {
	case AMD64_APIC_POLICY_OK:
		return "active-xapic";
	case AMD64_APIC_POLICY_NO_CPUID_APIC:
		return "cpuid-no-apic";
	case AMD64_APIC_POLICY_DISABLED:
		return "apic-disabled";
	case AMD64_APIC_POLICY_INVALID_MODE:
		return "apic-mode-invalid";
	case AMD64_APIC_POLICY_X2APIC:
		return "x2apic-active";
	case AMD64_APIC_POLICY_X2APIC_UNSUPPORTED:
		return "x2apic-not-enumerated";
	case AMD64_APIC_POLICY_LEGACY_LOCKED:
		return "legacy-xapic-locked";
	case AMD64_APIC_POLICY_INVALID_MADT_BASE:
		return "madt-base-invalid";
	case AMD64_APIC_POLICY_BASE_MISMATCH:
		return "apic-base-mismatch";
	case AMD64_APIC_POLICY_ID_RANGE:
		return "apic-id-over-255";
	case AMD64_APIC_POLICY_ID_MISMATCH:
		return "apic-id-mismatch";
	case AMD64_APIC_POLICY_MODE_MISMATCH:
		return "apic-mode-mismatch";
	default:
		return "unknown";
	}
}

/*
 * Tells whether a policy result is a mode the kernel drives.
 */
bool
amd64_apic_policy_accepted(
	enum amd64_apic_policy_result result)
{
	/* Accepts the xAPIC and the x2APIC classifications only. */
	return result == AMD64_APIC_POLICY_OK ||
	    result == AMD64_APIC_POLICY_X2APIC;
}

/*
 * Maps a local APIC register offset of the xAPIC page to its x2APIC MSR.
 *
 * Value referenced: Intel SDM Vol. 3A, Extended XAPIC (x2APIC), x2APIC
 * register address space: MSR 0x800 plus the memory-mapped offset shifted
 * right by four.
 */
uint32_t
amd64_x2apic_msr(
	unsigned offset)
{
	/* Returns the MSR in the architectural x2APIC range. */
	return 0x800U + (offset >> 4);
}

/*
 * Builds the 64-bit x2APIC interrupt command: destination in the upper
 * half, command in the lower half.
 *
 * Value referenced: Intel SDM Vol. 3A, Extended XAPIC (x2APIC), interrupt
 * command register: one 64-bit MSR with the destination in bits 63:32.
 */
uint64_t
amd64_x2apic_icr(
	uint32_t destination,
	uint32_t low)
{
	/* Joins the two halves of the command. */
	return ((uint64_t)destination << 32) | low;
}

/*
 * Initializes a bounded PIT polling budget.
 */
void
amd64_pit_poll_init(
	struct amd64_pit_poll *poll,
	unsigned limit)
{
	/* Publishes the caller's limit when a poll state was supplied. */
	if (poll != NULL)
		poll->remaining = limit;
}

/*
 * Advances a bounded PIT output-level poll by one sample.
 */
enum amd64_pit_poll_result
amd64_pit_poll_step(
	struct amd64_pit_poll *poll,
	uint8_t port61,
	int expected_high)
{
	/* Accepts a sampled output which already has the expected level. */
	if (((port61 & 0x20U) != 0) == (expected_high != 0))
		return AMD64_PIT_POLL_READY;

	/* Times out without consuming an absent or exhausted poll state. */
	if (poll == NULL || poll->remaining == 0)
		return AMD64_PIT_POLL_TIMEOUT;

	/* Consumes one failed sample from the bounded budget. */
	poll->remaining--;
	if (poll->remaining == 0)
		return AMD64_PIT_POLL_TIMEOUT;

	/* Requests another sample while budget remains. */
	return AMD64_PIT_POLL_WAIT;
}

/*
 * Validates one I/O APIC's version and nonoverlapping GSI range.
 */
enum amd64_ioapic_policy_result
amd64_ioapic_policy_evaluate(
	uint32_t version,
	uint32_t gsi_base,
	const struct amd64_ioapic_range *previous,
	unsigned previous_count,
	uint32_t *redirections)
{
	uint32_t count;
	uint32_t end;
	uint32_t previous_end;
	unsigned index;

	/* Requires an output for the decoded redirection count. */
	if (redirections == NULL)
		return AMD64_IOAPIC_POLICY_INVALID_VERSION;
	*redirections = 0;

	/* Rejects missing prior ranges and nonsensical version samples. */
	if ((previous_count != 0 && previous == NULL) ||
	    version == UINT32_MAX || (version & 0xffU) == 0 ||
	    (version & 0xffU) == 0xffU)
		return AMD64_IOAPIC_POLICY_INVALID_VERSION;

	/* Decodes and reports the hardware redirection-entry count. */
	count = ((version >> 16) & 0xffU) + 1U;
	*redirections = count;
	if (count > IOAPIC_MAX_REDIRECTIONS)
		return AMD64_IOAPIC_POLICY_INVALID_PIN_COUNT;

	/* Rejects a GSI range whose exclusive end would overflow. */
	if (gsi_base > UINT32_MAX - count)
		return AMD64_IOAPIC_POLICY_GSI_OVERFLOW;

	/* Compares the candidate range with every accepted earlier range. */
	for (index = 0; index < previous_count; index++) {
		end = gsi_base + count;
		previous_end = previous[index].gsi_base +
		    previous[index].redirections;

		/* Rejects any intersection between the half-open ranges. */
		if (gsi_base < previous_end &&
		    end > previous[index].gsi_base)
			return AMD64_IOAPIC_POLICY_GSI_OVERLAP;
	}

	/* Accepts a bounded, representable, nonoverlapping GSI range. */
	return AMD64_IOAPIC_POLICY_OK;
}

/*
 * Returns a stable diagnostic name for an I/O APIC policy result.
 */
const char *
amd64_ioapic_policy_result_name(
	enum amd64_ioapic_policy_result result)
{
	/* Maps every defined result and preserves an unknown fallback. */
	switch (result) {
	case AMD64_IOAPIC_POLICY_OK:
		return "valid";
	case AMD64_IOAPIC_POLICY_INVALID_VERSION:
		return "invalid-version";
	case AMD64_IOAPIC_POLICY_INVALID_PIN_COUNT:
		return "invalid-pin-count";
	case AMD64_IOAPIC_POLICY_GSI_OVERFLOW:
		return "gsi-overflow";
	case AMD64_IOAPIC_POLICY_GSI_OVERLAP:
		return "gsi-overlap";
	default:
		return "unknown";
	}
}
