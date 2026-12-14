/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy that decides the amd64 extended-state layout every CPU runs
 * with.
 *
 * This file is built into the kernel and into a host test, so it uses no
 * library function: zero-filling and copying are byte loops.
 */

#include "xstate-policy.h"

/*
 * The highest CPUID leaf the XSAVE state enumeration needs.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Section 13.2 (leaf 0DH enumerates the state
 *   components).
 */
#define XSTATE_POLICY_LEAF_XSTATE	0x0dU

/* The first and last component whose place the policy reads from CPUID. */
#define XSTATE_POLICY_FIRST_EXTENDED	2U
#define XSTATE_POLICY_LAST_EXTENDED	7U

/* Where the x87 control state and the x87 registers end in the legacy region. */
#define XSTATE_POLICY_X87_END		24U
#define XSTATE_POLICY_ST_END		160U

/* The byte of the header that holds XSTATE_BV, and where the reserved bytes begin and end. */
#define XSTATE_POLICY_XSTATE_BV		512U
#define XSTATE_POLICY_HEADER_RESERVED	520U
#define XSTATE_POLICY_HEADER_END	576U

static uint64_t xstate_policy_supported(const struct amd64_xstate_cpuid *cpuid);
static uint32_t xstate_policy_round_up(uint32_t value);
static int xstate_policy_ranges_overlap(uint64_t offset_a, uint64_t size_a, uint64_t offset_b, uint64_t size_b);
static int xstate_policy_component_valid(const struct amd64_xstate_cpuid *cpuid, uint32_t index, uint32_t expected_size);
static int xstate_policy_avx512_layout_valid(const struct amd64_xstate_cpuid *cpuid);
static void xstate_policy_place(struct amd64_xstate_layout *layout, const struct amd64_xstate_cpuid *cpuid, uint32_t index);
static void xstate_policy_fill_zero(uint8_t *area, uint32_t from, uint32_t to);
static uint64_t xstate_policy_get_le64(const uint8_t *area, uint32_t offset);
static void xstate_policy_put_le64(uint8_t *area, uint32_t offset, uint64_t value);

/*
 * Decides the mode, XCR0 and area layout from one CPU's CPUID values.
 *
 * The decision follows the order x87 and SSE, then AVX, then (only when
 * AVX was enabled) the three AVX-512 components.  See the header for the
 * rules and for the single dropped bit each refusal sets.
 */
int
amd64_xstate_choose(
	const struct amd64_xstate_cpuid *cpuid,
	int allow_avx512,
	struct amd64_xstate_layout *layout)
{
	struct amd64_xstate_layout chosen;
	uint32_t avx512_bits;
	uint32_t component_end;
	uint32_t end;
	uint32_t index;
	int avx_enabled;
	int xsave_usable;
	int valid;

	/* Refuses a missing CPUID record without touching the layout. */
	if (cpuid == NULL)
		return -1;

	/* Refuses a missing layout to write. */
	if (layout == NULL)
		return -1;

	/*
	 * Decides whether the CPU can use XSAVE at all: it must enumerate
	 * leaf 0DH, report XSAVE, and support x87 and SSE state in XCR0.
	 */
	xsave_usable = 1;
	if (cpuid->max_basic_leaf < XSTATE_POLICY_LEAF_XSTATE) {
		/* The CPU has no leaf that describes the state components. */
		xsave_usable = 0;
	} else if ((cpuid->leaf1_ecx & AMD64_CPUID1_ECX_XSAVE) == 0U) {
		/* The CPU does not report the XSAVE feature set. */
		xsave_usable = 0;
	} else if ((cpuid->leafd0_eax & 3U) != 3U) {
		/* XCR0 bits 0 and 1 are mandatory, so a CPU lacking one is unusable. */
		xsave_usable = 0;
	}

	/* Falls back to the FXSAVE layout for a CPU that cannot use XSAVE. */
	if (!xsave_usable) {
		amd64_xstate_fxsave_layout(&chosen, AMD64_XSTATE_DROP_NO_XSAVE);
		*layout = chosen;

		/* Succeeded: the FXSAVE layout is the decision. */
		return 0;
	}

	/* Starts from x87 and SSE with no extended component placed. */
	amd64_xstate_fxsave_layout(&chosen, 0U);
	chosen.mode = AMD64_XSTATE_MODE_XSAVE;
	chosen.xcr0 = AMD64_XFEATURE_X87 | AMD64_XFEATURE_SSE;
	chosen.size = AMD64_XSTATE_MIN_SIZE;
	chosen.alloc_size = AMD64_XSTATE_MIN_SIZE;

	/* The context switch saves with XSAVEOPT when the CPU has it. */
	if ((cpuid->leafd1_eax & AMD64_CPUIDD1_EAX_XSAVEOPT) != 0U)
		chosen.mode = AMD64_XSTATE_MODE_XSAVEOPT;

	/*
	 * Decides AVX.  A CPU that lacks the feature or the component is
	 * simply absent; one that reports an unusable place is a layout
	 * refusal.
	 */
	avx_enabled = 0;
	valid = xstate_policy_component_valid(cpuid, 2U, AMD64_XSTATE_AVX_SIZE);
	if ((cpuid->leaf1_ecx & AMD64_CPUID1_ECX_AVX) == 0U) {
		/* The CPU does not report AVX. */
		chosen.dropped |= AMD64_XSTATE_DROP_AVX_ABSENT;
	} else if ((cpuid->leafd0_eax & (uint32_t)AMD64_XFEATURE_AVX) == 0U) {
		/* XCR0 cannot enable the AVX component on this CPU. */
		chosen.dropped |= AMD64_XSTATE_DROP_AVX_ABSENT;
	} else if (!valid) {
		/* The CPU reported a size or place for the component that the policy refuses. */
		chosen.dropped |= AMD64_XSTATE_DROP_AVX_LAYOUT;
	} else {
		/* Enables AVX and records where its component lives. */
		chosen.xcr0 |= AMD64_XFEATURE_AVX;
		xstate_policy_place(&chosen, cpuid, 2U);
		avx_enabled = 1;
	}

	/*
	 * Decides AVX-512, which is considered only once AVX is enabled
	 * because its state includes the AVX upper halves.  The three
	 * components are enabled together or not at all.
	 */
	avx512_bits = (uint32_t)AMD64_XFEATURE_AVX512;
	if (avx_enabled) {
		valid = xstate_policy_avx512_layout_valid(cpuid);
		if (allow_avx512 == 0) {
			/* The caller chose not to use AVX-512. */
			chosen.dropped |= AMD64_XSTATE_DROP_AVX512_DISABLED;
		} else if ((cpuid->leaf7_ebx & AMD64_CPUID7_EBX_AVX512F) == 0U) {
			/* The CPU does not report AVX-512 foundation. */
			chosen.dropped |= AMD64_XSTATE_DROP_AVX512_ABSENT;
		} else if ((cpuid->leafd0_eax & avx512_bits) != avx512_bits) {
			/* XCR0 cannot enable all three AVX-512 components. */
			chosen.dropped |= AMD64_XSTATE_DROP_AVX512_ABSENT;
		} else if (!valid) {
			/* A component reported a size or place the policy refuses. */
			chosen.dropped |= AMD64_XSTATE_DROP_AVX512_LAYOUT;
		} else {
			/* Enables the three components and records their places. */
			chosen.xcr0 |= AMD64_XFEATURE_AVX512;
			xstate_policy_place(&chosen, cpuid, 5U);
			xstate_policy_place(&chosen, cpuid, 6U);
			xstate_policy_place(&chosen, cpuid, 7U);
		}
	}

	/* Finds the end of the furthest enabled component. */
	end = AMD64_XSTATE_MIN_SIZE;
	for (index = XSTATE_POLICY_FIRST_EXTENDED;
	     index <= XSTATE_POLICY_LAST_EXTENDED;
	     index++) {
		/* A component that was not enabled takes no room. */
		if (chosen.component_size[index] == 0U)
			continue;

		/* Takes the end of this component when it lies further out. */
		component_end = chosen.component_offset[index] +
		    chosen.component_size[index];
		if (component_end > end)
			end = component_end;
	}

	/* Records the byte count the processor touches and the allocation unit. */
	chosen.size = end;
	chosen.alloc_size = xstate_policy_round_up(end);

	/* Publishes the whole decision at once. */
	*layout = chosen;

	/* Succeeded: the layout is complete. */
	return 0;
}

/*
 * Writes the FXSAVE layout.
 *
 * Every component place is zero and dropped is whatever the caller says.
 */
void
amd64_xstate_fxsave_layout(
	struct amd64_xstate_layout *layout,
	uint32_t dropped)
{
	uint32_t index;

	/* Describes the plain FXSAVE area. */
	layout->mode = AMD64_XSTATE_MODE_FXSAVE;
	layout->xcr0 = 0;
	layout->size = AMD64_XSTATE_LEGACY_SIZE;
	layout->alloc_size = AMD64_XSTATE_LEGACY_SIZE;
	layout->dropped = dropped;

	/* Clears the place of every component. */
	for (index = 0;
	     index < AMD64_XSTATE_COMPONENTS;
	     index++) {
		layout->component_offset[index] = 0;
		layout->component_size[index] = 0;
	}
}

/*
 * Reports whether a CPU with these CPUID values can run with the boot
 * CPU's decision.
 *
 * A CPU that can do more than the boot CPU decided still qualifies; only a
 * place or size that differs for an enabled component disqualifies it.
 */
int
amd64_xstate_compatible(
	const struct amd64_xstate_layout *boot,
	const struct amd64_xstate_cpuid *cpuid)
{
	uint64_t supported;
	uint32_t index;

	/* Refuses a missing boot layout. */
	if (boot == NULL)
		return 0;

	/* Refuses a missing CPUID record. */
	if (cpuid == NULL)
		return 0;

	/* A boot CPU in FXSAVE mode asks nothing of the other CPUs. */
	if (boot->mode == AMD64_XSTATE_MODE_FXSAVE)
		return 1;

	/* The CPU must have the leaf that enumerates XSAVE state. */
	if (cpuid->max_basic_leaf < XSTATE_POLICY_LEAF_XSTATE)
		return 0;

	/* The CPU must report the XSAVE feature set. */
	if ((cpuid->leaf1_ecx & AMD64_CPUID1_ECX_XSAVE) == 0U)
		return 0;

	/* Every component the boot CPU enabled must be enable-able here. */
	supported = xstate_policy_supported(cpuid);
	if ((boot->xcr0 & ~supported) != 0U)
		return 0;

	/* AVX needs the feature bit as well as the component. */
	if ((boot->xcr0 & AMD64_XFEATURE_AVX) != 0U) {
		if ((cpuid->leaf1_ecx & AMD64_CPUID1_ECX_AVX) == 0U)
			return 0;
	}

	/* AVX-512 needs the foundation feature bit as well as the components. */
	if ((boot->xcr0 & AMD64_XFEATURE_AVX512) != 0U) {
		if ((cpuid->leaf7_ebx & AMD64_CPUID7_EBX_AVX512F) == 0U)
			return 0;
	}

	/* XSAVEOPT mode needs the instruction on every CPU. */
	if (boot->mode == AMD64_XSTATE_MODE_XSAVEOPT) {
		if ((cpuid->leafd1_eax & AMD64_CPUIDD1_EAX_XSAVEOPT) == 0U)
			return 0;
	}

	/* Every enabled component must sit in the same place with the same size. */
	for (index = XSTATE_POLICY_FIRST_EXTENDED;
	     index <= XSTATE_POLICY_LAST_EXTENDED;
	     index++) {
		/* A component the boot CPU did not enable need not match. */
		if ((boot->xcr0 & ((uint64_t)1U << index)) == 0U)
			continue;

		/* Refuses a component that sits elsewhere on this CPU. */
		if (cpuid->component_offset[index] != boot->component_offset[index])
			return 0;

		/* Refuses a component whose size differs on this CPU. */
		if (cpuid->component_size[index] != boot->component_size[index])
			return 0;
	}

	/* Succeeded: this CPU can run the boot CPU's decision. */
	return 1;
}

/*
 * Writes the save area every new context starts from.
 *
 * The header stays zero so XRSTOR puts every component in its initial
 * configuration, and the x87 control word and MXCSR carry their reset values.
 */
void
amd64_xstate_init_image(
	const struct amd64_xstate_layout *layout,
	uint8_t *area)
{
	/* Zero-fills the whole allocation unit. */
	xstate_policy_fill_zero(area, 0U, layout->alloc_size);

	/* Stores the x87 control word, little endian. */
	area[AMD64_FX_FCW] = (uint8_t)(AMD64_FCW_INIT & 0xffU);
	area[AMD64_FX_FCW + 1U] = (uint8_t)(AMD64_FCW_INIT >> 8);

	/* Stores the MXCSR reset value, little endian; its upper half is zero already. */
	area[AMD64_FX_MXCSR] = (uint8_t)(AMD64_MXCSR_INIT & 0xffU);
	area[AMD64_FX_MXCSR + 1U] = (uint8_t)((AMD64_MXCSR_INIT >> 8) & 0xffU);
}

/*
 * Reports whether XRSTOR would accept the header of this area.
 *
 * Bytes 512 to 519 (XSTATE_BV) may name only enabled components, and the
 * rest of the header must be zero.
 */
int
amd64_xstate_header_valid(
	const struct amd64_xstate_layout *layout,
	const uint8_t *area)
{
	uint64_t state_bv;
	uint32_t offset;

	/* Refuses a missing layout. */
	if (layout == NULL)
		return 0;

	/* Refuses a missing area. */
	if (area == NULL)
		return 0;

	/* FXSAVE mode has no header to check. */
	if (layout->mode == AMD64_XSTATE_MODE_FXSAVE)
		return 1;

	/* Refuses a component bit that XCR0 does not enable. */
	state_bv = xstate_policy_get_le64(area, XSTATE_POLICY_XSTATE_BV);
	if ((state_bv & ~layout->xcr0) != 0U)
		return 0;

	/* Refuses any nonzero byte in XCOMP_BV and the reserved bytes. */
	for (offset = XSTATE_POLICY_HEADER_RESERVED;
	     offset < XSTATE_POLICY_HEADER_END;
	     offset++) {
		if (area[offset] != 0U)
			return 0;
	}

	/* Succeeded: XRSTOR will not fault on this header. */
	return 1;
}

/*
 * Makes the legacy region hold the x87 and SSE values themselves.
 *
 * Only a component whose XSTATE_BV bit is clear is rewritten, to its
 * initial configuration; then both bits are set.
 */
void
amd64_xstate_materialize_legacy(
	const struct amd64_xstate_layout *layout,
	uint8_t *area)
{
	uint64_t state_bv;

	/* FXSAVE mode keeps the values in the area already. */
	if (layout->mode == AMD64_XSTATE_MODE_FXSAVE)
		return;

	/* Reads which components the area holds values for. */
	state_bv = xstate_policy_get_le64(area, XSTATE_POLICY_XSTATE_BV);

	/* Writes the initial x87 state over the stale bytes. */
	if ((state_bv & AMD64_XFEATURE_X87) == 0U) {
		xstate_policy_fill_zero(area, 0U, XSTATE_POLICY_X87_END);
		area[AMD64_FX_FCW] = (uint8_t)(AMD64_FCW_INIT & 0xffU);
		area[AMD64_FX_FCW + 1U] = (uint8_t)(AMD64_FCW_INIT >> 8);
		xstate_policy_fill_zero(area,
					AMD64_FX_ST,
					XSTATE_POLICY_ST_END);
	}

	/* Writes the initial SSE state, all sixteen XMM registers zero. */
	if ((state_bv & AMD64_XFEATURE_SSE) == 0U) {
		xstate_policy_fill_zero(area,
					AMD64_FX_XMM,
					AMD64_FX_XMM_END);
	}

	/* Marks both components as holding values from now on. */
	state_bv |= AMD64_XFEATURE_X87 | AMD64_XFEATURE_SSE;
	xstate_policy_put_le64(area, XSTATE_POLICY_XSTATE_BV, state_bv);
}

/*
 * Names a mode for the boot log.
 */
const char *
amd64_xstate_mode_name(
	enum amd64_xstate_mode mode)
{
	/* Picks the log name of each defined mode. */
	switch (mode) {
	case AMD64_XSTATE_MODE_FXSAVE:
		return "fxsave";
	case AMD64_XSTATE_MODE_XSAVE:
		return "xsave";
	case AMD64_XSTATE_MODE_XSAVEOPT:
		return "xsaveopt";
	default:
		break;
	}

	/* Reports a value no mode has. */
	return "unknown";
}

/*
 * Combines CPUID.(0DH,0) EDX:EAX into the set of XCR0 bits the CPU supports.
 */
static uint64_t
xstate_policy_supported(
	const struct amd64_xstate_cpuid *cpuid)
{
	uint64_t supported;

	/* Joins the high and low halves. */
	supported = ((uint64_t)cpuid->leafd0_edx << 32) | cpuid->leafd0_eax;

	/* Reports the 64-bit bitmap. */
	return supported;
}

/*
 * Rounds a byte count up to the next multiple of the save area alignment.
 */
static uint32_t
xstate_policy_round_up(
	uint32_t value)
{
	uint32_t rounded;

	/* Adds the largest remainder and clears the low bits. */
	rounded = (value + AMD64_XSTATE_ALIGNMENT - 1U) &
	    ~(AMD64_XSTATE_ALIGNMENT - 1U);

	/* Reports the aligned size. */
	return rounded;
}

/*
 * Reports whether two byte ranges share at least one byte.
 *
 * Both ranges are computed in 64 bits so no 32-bit value can wrap.  A range
 * that only touches the other at its end does not overlap.
 */
static int
xstate_policy_ranges_overlap(
	uint64_t offset_a,
	uint64_t size_a,
	uint64_t offset_b,
	uint64_t size_b)
{
	/* The first range ends at or before the start of the second. */
	if (offset_a + size_a <= offset_b)
		return 0;

	/* The second range ends at or before the start of the first. */
	if (offset_b + size_b <= offset_a)
		return 0;

	/* Succeeded: the ranges share bytes. */
	return 1;
}

/*
 * Reports whether one component's reported size and offset are usable.
 *
 * The size must be the one the architecture defines, the offset must clear
 * the legacy region and header, and the end must fit in one area.
 */
static int
xstate_policy_component_valid(
	const struct amd64_xstate_cpuid *cpuid,
	uint32_t index,
	uint32_t expected_size)
{
	uint64_t end;

	/* Refuses a size other than the defined one. */
	if (cpuid->component_size[index] != expected_size)
		return 0;

	/* Refuses a place that overlaps the legacy region or the header. */
	if (cpuid->component_offset[index] < AMD64_XSTATE_MIN_SIZE)
		return 0;

	/* Refuses a component that would end past the largest area. */
	end = (uint64_t)cpuid->component_offset[index] +
	    cpuid->component_size[index];
	if (end > AMD64_XSTATE_AREA_MAX)
		return 0;

	/* Succeeded: the component can be placed in an area. */
	return 1;
}

/*
 * Reports whether the three AVX-512 components and AVX can share one area.
 *
 * Each AVX-512 component must be individually valid (AVX was validated by
 * the caller), and no two of the four may overlap.
 */
static int
xstate_policy_avx512_layout_valid(
	const struct amd64_xstate_cpuid *cpuid)
{
	static const uint32_t indexes[4] = { 2U, 5U, 6U, 7U };
	uint32_t first;
	uint32_t second;
	int overlap;
	int valid;

	/* Checks the size and bounds of the opmask component. */
	valid = xstate_policy_component_valid(cpuid, 5U, AMD64_XSTATE_OPMASK_SIZE);
	if (!valid)
		return 0;

	/* Checks the size and bounds of the ZMM_Hi256 component. */
	valid = xstate_policy_component_valid(cpuid, 6U, AMD64_XSTATE_ZMM_HI256_SIZE);
	if (!valid)
		return 0;

	/* Checks the size and bounds of the Hi16_ZMM component. */
	valid = xstate_policy_component_valid(cpuid, 7U, AMD64_XSTATE_HI16_ZMM_SIZE);
	if (!valid)
		return 0;

	/* Compares every pair of the four enabled components. */
	for (first = 0U;
	     first < 4U;
	     first++) {
		for (second = first + 1U;
		     second < 4U;
		     second++) {
			overlap = xstate_policy_ranges_overlap(
			    cpuid->component_offset[indexes[first]],
			    cpuid->component_size[indexes[first]],
			    cpuid->component_offset[indexes[second]],
			    cpuid->component_size[indexes[second]]);
			if (overlap)
				return 0;
		}
	}

	/* Succeeded: the four components fit side by side. */
	return 1;
}

/*
 * Copies one component's reported size and offset into the layout.
 */
static void
xstate_policy_place(
	struct amd64_xstate_layout *layout,
	const struct amd64_xstate_cpuid *cpuid,
	uint32_t index)
{
	/* Records where the component sits in the area. */
	layout->component_offset[index] = cpuid->component_offset[index];
	layout->component_size[index] = cpuid->component_size[index];
}

/*
 * Writes zero to the bytes from the first offset up to, not including, the second.
 */
static void
xstate_policy_fill_zero(
	uint8_t *area,
	uint32_t from,
	uint32_t to)
{
	uint32_t offset;

	/* Clears each byte in the range. */
	for (offset = from;
	     offset < to;
	     offset++) {
		area[offset] = 0U;
	}
}

/*
 * Reads eight bytes of an area as a little endian 64-bit value.
 */
static uint64_t
xstate_policy_get_le64(
	const uint8_t *area,
	uint32_t offset)
{
	uint64_t value;
	uint32_t index;

	/* Gathers the bytes from the most significant down. */
	value = 0U;
	for (index = 8U;
	     index > 0U;
	     index--) {
		value = (value << 8) | area[offset + index - 1U];
	}

	/* Reports the assembled value. */
	return value;
}

/*
 * Writes a 64-bit value into eight bytes of an area, little endian.
 */
static void
xstate_policy_put_le64(
	uint8_t *area,
	uint32_t offset,
	uint64_t value)
{
	uint32_t index;

	/* Stores the bytes from the least significant up. */
	for (index = 0U;
	     index < 8U;
	     index++) {
		area[offset + index] = (uint8_t)((value >> (8U * index)) & 0xffU);
	}
}
