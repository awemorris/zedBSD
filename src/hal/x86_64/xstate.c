/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 extended processor state: enabling it on every CPU and the save
 * areas that hold a context's registers.
 */

#include "asm.h"
#include "defs.h"
#include <hal/hal.h>
#include "debug-log.h"
#include "xstate.h"

/* Nonzero builds the extended state; zero keeps every CPU in FXSAVE mode. */
#define XSTATE_ENABLED 1

/* The CPUID leaves the collector reads. */
#define CPUID_LEAF_BASIC	0U
#define CPUID_LEAF_FEATURES	1U
#define CPUID_LEAF_EXTENDED	7U
#define CPUID_LEAF_XSTATE	0xdU

/* The first leaf 0DH subleaf that describes a component with its own place. */
#define CPUID_XSTATE_FIRST_COMPONENT	2U

/* The extended CPUID leaves the x87 pointer check reads. */
#define CPUID_LEAF_EXT_BASE		0x80000000U
#define CPUID_LEAF_EXT_ADDRESS		0x80000008U

/* CPUID.80000008H:EBX bit 2, XSaveErPtr: FXSAVE and XSAVE always save FIP, FDP and FOP. */
#define CPUID_EXT8_EBX_XSAVEERPTR	(1U << 2)

/* The CPUID vendor strings "AuthenticAMD" and "HygonGenuine" as EBX, EDX and ECX. */
#define CPUID_VENDOR_AMD_EBX		0x68747541U
#define CPUID_VENDOR_AMD_EDX		0x69746e65U
#define CPUID_VENDOR_AMD_ECX		0x444d4163U
#define CPUID_VENDOR_HYGON_EBX		0x6f677948U
#define CPUID_VENDOR_HYGON_EDX		0x6e65476eU
#define CPUID_VENDOR_HYGON_ECX		0x656e6975U

/*
 * The layout every CPU runs with.
 *
 * It starts as the FXSAVE layout so that callers before the boot CPU's
 * decision see a usable answer.  The boot CPU writes it once, before any
 * other CPU starts, and may replace it with the FXSAVE layout while it
 * enables the state; every other CPU only reads it.
 */
static struct amd64_xstate_layout boot_layout = {
	.mode = AMD64_XSTATE_MODE_FXSAVE,
	.size = AMD64_XSTATE_LEGACY_SIZE,
	.alloc_size = AMD64_XSTATE_LEGACY_SIZE
};

/*
 * The MXCSR mask of this processor.
 *
 * It holds the default until the boot CPU has measured it, and is only read
 * afterwards.
 */
static uint32_t mxcsr_mask = AMD64_MXCSR_MASK_DEFAULT;

/*
 * The area every new context starts from.
 *
 * It is written once by the boot CPU before any task exists and only read
 * afterwards; it is large enough for the biggest layout the policy allows.
 */
static uint8_t initial_image[AMD64_XSTATE_AREA_MAX]
	__attribute__((aligned(AMD64_XSTATE_ALIGNMENT)));

/*
 * The scratch area in which the boot CPU measures the MXCSR mask.
 *
 * It is used by the boot CPU only, once, and FXSAVE needs it 16-byte
 * aligned.
 */
static uint8_t mask_scratch[AMD64_XSTATE_LEGACY_SIZE]
	__attribute__((aligned(16)));

/*
 * Nonzero when FXRSTOR and XRSTOR leave the x87 pointers (FIP, FDP, FOP) of
 * the previous context in the registers, so that a restore must start from
 * FNINIT.
 *
 * The boot CPU writes it once, before any task exists, and it is only read
 * afterwards.
 */
static int xstate_fx_pointer_leak;

static int fx_pointer_leak_decide(uint32_t vendor_ebx, uint32_t vendor_edx, uint32_t vendor_ecx, uint32_t max_extended_leaf, uint32_t ext8_ebx);
static int detect_fx_pointer_leak(void);
static void cpuid_count(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);
static void collect_cpuid(struct amd64_xstate_cpuid *cpuid);
static void xsetbv_zero(uint64_t value);
static uint64_t xgetbv_zero(void);
static uint32_t cpuid_xstate_size(void);

/*
 * Decides, on the calling CPU, whether it runs with CR4.OSXSAVE.
 *
 * The boot CPU decides the layout from its CPUID values and stores it; a
 * secondary CPU only checks that its own values fit the boot CPU's layout.
 * Returns 1 for XSAVE, 0 for FXSAVE and, on a secondary CPU, -1 when the
 * layout does not fit.
 */
int
amd64_xstate_cpu_select(
	int boot_cpu)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout chosen;
	int compatible;
	int error;

	/* A secondary CPU of an FXSAVE system has nothing to check. */
	if (!boot_cpu && boot_layout.mode == AMD64_XSTATE_MODE_FXSAVE)
		return 0;

	/* Reads what this CPU reports about its extended state. */
	collect_cpuid(&cpuid);

	/* Records whether a restore must clear the x87 pointers first. */
	if (boot_cpu)
		xstate_fx_pointer_leak = detect_fx_pointer_leak();

	/* A secondary CPU must be able to run the boot CPU's layout. */
	if (!boot_cpu) {
		/* Checks this CPU's CPUID values against the boot CPU's layout. */
		compatible = amd64_xstate_compatible(&boot_layout, &cpuid);
		if (compatible == 0)
			return -1;

		/* Succeeded: this CPU runs the boot CPU's layout. */
		return 1;
	}

	/*
	 * Decides which components the boot CPU's processor can be given.  A
	 * choice that cannot be made leaves the FXSAVE layout.
	 */
	error = amd64_xstate_choose(&cpuid, 1, &chosen);
	if (error != 0)
		amd64_xstate_fxsave_layout(&chosen, 0U);

	/*
	 * A build with the extended state switched off keeps the FXSAVE layout
	 * and says so, next to whatever the choice dropped.
	 */
	if (XSTATE_ENABLED == 0) {
		amd64_xstate_fxsave_layout(
			&boot_layout,
			chosen.dropped | AMD64_XSTATE_DROP_BUILD_DISABLED);

		/* Succeeded: the boot CPU runs FXSAVE. */
		return 0;
	}

	/* Publishes the decision for every other CPU to read. */
	hal_memcpy(&boot_layout, &chosen, sizeof(boot_layout));

	/* Reports whether this CPU is to run with OSXSAVE. */
	if (boot_layout.mode == AMD64_XSTATE_MODE_FXSAVE)
		return 0;

	/* Succeeded: the boot CPU runs XSAVE. */
	return 1;
}

/*
 * Programs XCR0 on the calling CPU and checks the result.
 *
 * XGETBV must read back the layout's XCR0 and the processor's own size for
 * that XCR0 must equal the layout's.  On the boot CPU a failure turns the
 * layout into the FXSAVE one; on a secondary CPU it leaves the layout alone.
 * Returns 0 when both agree, otherwise -1.
 */
int
amd64_xstate_cpu_enable(
	int boot_cpu)
{
	uint64_t readback;
	uint32_t size;
	int agrees;

	/* Turns the boot layout's components on for this CPU. */
	xsetbv_zero(boot_layout.xcr0);

	/* Reads back what the processor now has enabled and how large its area is. */
	readback = xgetbv_zero();
	size = cpuid_xstate_size();

	/* A CPU agrees only when XCR0 and the area size are what the layout says. */
	agrees = 1;
	if (readback != boot_layout.xcr0)
		agrees = 0;

	/* A processor whose area for this XCR0 differs in size does not agree. */
	if (size != boot_layout.size)
		agrees = 0;

	/* Refuses a CPU whose view differs from the layout. */
	if (!agrees) {
		/* The boot CPU falls back to FXSAVE and keeps the reasons it had. */
		if (boot_cpu) {
			amd64_xstate_fxsave_layout(
				&boot_layout,
				boot_layout.dropped | AMD64_XSTATE_DROP_SIZE_MISMATCH);
		}

		/* Reports that this CPU cannot run the layout. */
		return -1;
	}

	/* Succeeded: the processor's view matches the layout. */
	return 0;
}

/*
 * Measures the MXCSR mask and writes the initial image.
 *
 * The boot CPU calls it once, after its CR4 and XCR0 are final.
 */
void
amd64_xstate_boot_finish(void)
{
	uint32_t stored;

	/* Lets the processor write its MXCSR mask into a scratch area. */
	__asm__ volatile("fxsave64 (%0)"
			 :
			 : "r"(mask_scratch)
			 : "memory");

	/* Joins the four little-endian bytes the processor stored. */
	stored = (uint32_t)mask_scratch[AMD64_FX_MXCSR_MASK];
	stored |= (uint32_t)mask_scratch[AMD64_FX_MXCSR_MASK + 1U] << 8;
	stored |= (uint32_t)mask_scratch[AMD64_FX_MXCSR_MASK + 2U] << 16;
	stored |= (uint32_t)mask_scratch[AMD64_FX_MXCSR_MASK + 3U] << 24;

	/* A stored zero means the architectural default mask. */
	if (stored == 0U)
		stored = AMD64_MXCSR_MASK_DEFAULT;

	/* Publishes the mask for every later reader. */
	mxcsr_mask = stored;

	/* Builds the area every new context starts from. */
	amd64_xstate_init_image(&boot_layout, initial_image);
}

/*
 * Prints the boot layout as one log line.
 */
void
amd64_xstate_report(void)
{
	/* Records the mode, XCR0, sizes and the reasons components were dropped. */
	amd64_hal_debugf("hal: XSTATE mode=%s xcr0=%llx size=%u alloc=%u dropped=%x\n",
		   amd64_xstate_mode_name(boot_layout.mode),
		   (unsigned long long)boot_layout.xcr0,
		   boot_layout.size,
		   boot_layout.alloc_size,
		   boot_layout.dropped);

	/* Records whether restores clear the x87 pointers first. */
	amd64_hal_debugf("hal: XSTATE fxleak=%d\n", xstate_fx_pointer_leak);
}

/*
 * Returns the layout every CPU runs with.
 */
const struct amd64_xstate_layout *
amd64_xstate_get_layout(void)
{
	/* Succeeded: the boot layout, read only. */
	return &boot_layout;
}

/*
 * Returns the processor's MXCSR mask.
 */
uint32_t
amd64_xstate_mxcsr_mask(void)
{
	/* Succeeded: the measured mask, or the default before it is measured. */
	return mxcsr_mask;
}

/*
 * Returns the area every new context starts from.
 */
const void *
amd64_xstate_initial_image(void)
{
	/* Succeeded: the initial image, read only. */
	return initial_image;
}

/*
 * Allocates save areas in one block, each a copy of the initial image.
 *
 * *raw receives what amd64_xstate_area_free() takes, and the first area is
 * returned.  Returns NULL with *raw cleared when count is out of range or
 * memory is short.
 */
void *
amd64_xstate_area_alloc(
	unsigned count,
	void **raw)
{
	uintptr_t address;
	uint8_t *block;
	uint8_t *first;
	size_t size;
	unsigned index;

	/* Nothing is held until an allocation succeeds. */
	*raw = NULL;

	/* Refuses a count the caller has no use for. */
	if (count == 0U || count > (unsigned)HAL_SIGNAL_NEST_MAX)
		return NULL;

	/* Takes room for every area plus the slack that aligns the first. */
	size = (size_t)count * (size_t)boot_layout.alloc_size;
	size += AMD64_XSTATE_ALIGNMENT - 1U;
	block = kernel_alloc(size);
	if (block == NULL)
		return NULL;

	/* Rounds the first area up to the alignment XSAVE and XRSTOR need. */
	address = (uintptr_t)block;
	address += AMD64_XSTATE_ALIGNMENT - 1U;
	address &= ~(uintptr_t)(AMD64_XSTATE_ALIGNMENT - 1U);
	first = (uint8_t *)address;

	/* Starts every area from the initial image. */
	for (index = 0;
	     index < count;
	     index++) {
		hal_memcpy(first + (size_t)index * boot_layout.alloc_size,
			   initial_image,
			   boot_layout.alloc_size);
	}

	/* Succeeded: the block is released through the pointer allocation returned. */
	*raw = block;
	return first;
}

/*
 * Frees a block of save areas.
 */
void
amd64_xstate_area_free(
	void *raw)
{
	/* Releases the block; NULL means nothing was allocated. */
	if (raw != NULL)
		kernel_free(raw);
}

/*
 * Returns one area of a block.
 */
void *
amd64_xstate_area_at(
	void *areas,
	unsigned index)
{
	uint8_t *first;

	/* Views the block as bytes so the index can step in alloc_size units. */
	first = areas;

	/* Succeeded: the index-th area, past the earlier areas of alloc_size bytes each. */
	return first + (size_t)index * boot_layout.alloc_size;
}

/*
 * Writes the calling CPU's live state into an area.
 */
void
amd64_xstate_save(
	void *area)
{
	uint32_t low;
	uint32_t high;

	/* An FXSAVE system writes only the legacy region. */
	if (boot_layout.mode == AMD64_XSTATE_MODE_FXSAVE) {
		__asm__ volatile("fxsave64 (%0)"
				 :
				 : "r"(area)
				 : "memory");
		return;
	}

	/* Requests every enabled component. */
	low = (uint32_t)boot_layout.xcr0;
	high = (uint32_t)(boot_layout.xcr0 >> 32);
	__asm__ volatile("xsave64 (%0)"
			 :
			 : "r"(area), "a"(low), "d"(high)
			 : "memory");
}

/*
 * Writes the departing task's live state at a context switch.
 *
 * Only here may the processor skip components that have not changed.
 */
void
amd64_xstate_save_switch(
	void *area)
{
	uint32_t low;
	uint32_t high;

	/* Without XSAVEOPT the switch saves like everyone else. */
	if (boot_layout.mode != AMD64_XSTATE_MODE_XSAVEOPT) {
		amd64_xstate_save(area);
		return;
	}

	/* Requests every enabled component, letting the processor skip clean ones. */
	low = (uint32_t)boot_layout.xcr0;
	high = (uint32_t)(boot_layout.xcr0 >> 32);
	__asm__ volatile("xsaveopt64 (%0)"
			 :
			 : "r"(area), "a"(low), "d"(high)
			 : "memory");
}

/*
 * Loads the calling CPU's state from an area.
 */
void
amd64_xstate_restore(
	const void *area)
{
	uint32_t low;
	uint32_t high;

	/*
	 * Where FXRSTOR and XRSTOR keep the old FIP, FDP and FOP when no
	 * exception is pending, FNINIT clears them first; the restore then
	 * overwrites every other x87 register.
	 */
	if (xstate_fx_pointer_leak)
		__asm__ volatile("fninit" : : : "memory");

	/* An FXSAVE system loads only the legacy region. */
	if (boot_layout.mode == AMD64_XSTATE_MODE_FXSAVE) {
		__asm__ volatile("fxrstor64 (%0)"
				 :
				 : "r"(area)
				 : "memory");
		return;
	}

	/* Requests every enabled component. */
	low = (uint32_t)boot_layout.xcr0;
	high = (uint32_t)(boot_layout.xcr0 >> 32);
	__asm__ volatile("xrstor64 (%0)"
			 :
			 : "r"(area), "a"(low), "d"(high)
			 : "memory");
}

/*
 * Copies one save area over another.
 */
void
amd64_xstate_copy(
	void *destination,
	const void *source)
{
	/* Moves every byte the layout allocates for an area. */
	hal_memcpy(destination, source, boot_layout.alloc_size);
}

/*
 * Decides from CPUID values whether FXRSTOR and XRSTOR leak the x87 pointers.
 *
 * AMD and Hygon processors before the ones that report XSaveErPtr save and
 * load FIP, FDP and FOP only while an x87 exception is pending, so the
 * previous context's values stay in the registers.  Intel processors always
 * save and load them.  Returns 1 for a vendor and leaf 80000008H that show
 * the leak, otherwise 0.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Section 8.1.8 (the pointers are always saved);
 *   the CPUID Fn8000_0008 EBX bit 2 (XSaveErPtr) of the AMD APM.
 */
static int
fx_pointer_leak_decide(
	uint32_t vendor_ebx,
	uint32_t vendor_edx,
	uint32_t vendor_ecx,
	uint32_t max_extended_leaf,
	uint32_t ext8_ebx)
{
	int amd;
	int hygon;

	/* Recognizes the AMD vendor string. */
	amd = 0;
	if (vendor_ebx == CPUID_VENDOR_AMD_EBX &&
	    vendor_edx == CPUID_VENDOR_AMD_EDX &&
	    vendor_ecx == CPUID_VENDOR_AMD_ECX)
		amd = 1;

	/* Recognizes the Hygon vendor string. */
	hygon = 0;
	if (vendor_ebx == CPUID_VENDOR_HYGON_EBX &&
	    vendor_edx == CPUID_VENDOR_HYGON_EDX &&
	    vendor_ecx == CPUID_VENDOR_HYGON_ECX)
		hygon = 1;

	/* Only the two vendors whose processors may leak need the clearing. */
	if (!amd && !hygon)
		return 0;

	/* Without the leaf there is no XSaveErPtr, so the pointers leak. */
	if (max_extended_leaf < CPUID_LEAF_EXT_ADDRESS)
		return 1;

	/* A processor that reports XSaveErPtr always saves the pointers. */
	if ((ext8_ebx & CPUID_EXT8_EBX_XSAVEERPTR) != 0U)
		return 0;

	/* Succeeded: an AMD or Hygon processor without XSaveErPtr leaks. */
	return 1;
}

/*
 * Reads this CPU's vendor and extended leaves and decides whether it leaks.
 */
static int
detect_fx_pointer_leak(void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	uint32_t vendor_ebx;
	uint32_t vendor_ecx;
	uint32_t vendor_edx;
	uint32_t max_extended;
	uint32_t ext8_ebx;
	int leak;

	/* Reads the vendor string. */
	cpuid_count(CPUID_LEAF_BASIC, 0U, &eax, &vendor_ebx, &vendor_ecx, &vendor_edx);

	/* Reads how many extended leaves exist. */
	cpuid_count(CPUID_LEAF_EXT_BASE, 0U, &max_extended, &ebx, &ecx, &edx);

	/* Reads the address-size leaf, which carries XSaveErPtr, when it exists. */
	ext8_ebx = 0U;
	if (max_extended >= CPUID_LEAF_EXT_ADDRESS) {
		cpuid_count(CPUID_LEAF_EXT_ADDRESS, 0U, &eax, &ebx, &ecx, &edx);
		ext8_ebx = ebx;
	}

	/* Decides from the values just read whether this CPU leaks. */
	leak = fx_pointer_leak_decide(vendor_ebx, vendor_edx, vendor_ecx, max_extended, ext8_ebx);

	/* Succeeded: the decision for this CPU. */
	return leak;
}

/*
 * Executes CPUID for one leaf and subleaf.
 */
static void
cpuid_count(
	uint32_t leaf,
	uint32_t subleaf,
	uint32_t *eax,
	uint32_t *ebx,
	uint32_t *ecx,
	uint32_t *edx)
{
	/* Asks the processor; the subleaf goes in ECX. */
	__asm__ volatile("cpuid"
			 : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
			 : "a"(leaf), "c"(subleaf));
}

/*
 * Fills in the CPUID values the policy decides from.
 *
 * A leaf the processor lacks leaves its fields zero, as does a component
 * with a fixed place.
 */
static void
collect_cpuid(
	struct amd64_xstate_cpuid *cpuid)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	unsigned component;

	/* Starts from zero so every leaf the CPU lacks reads as absent. */
	hal_memset(cpuid, 0, sizeof(*cpuid));

	/* Reads how many basic leaves exist. */
	cpuid_count(CPUID_LEAF_BASIC, 0U, &eax, &ebx, &ecx, &edx);
	cpuid->max_basic_leaf = eax;

	/* Reads the feature flags that say whether XSAVE and AVX exist. */
	cpuid_count(CPUID_LEAF_FEATURES, 0U, &eax, &ebx, &ecx, &edx);
	cpuid->leaf1_ecx = ecx;

	/* Reads the structured extended feature flags, which say whether AVX-512 exists. */
	if (cpuid->max_basic_leaf >= CPUID_LEAF_EXTENDED) {
		cpuid_count(CPUID_LEAF_EXTENDED, 0U, &eax, &ebx, &ecx, &edx);
		cpuid->leaf7_ebx = ebx;
	}

	/* Without the extended state leaf there is nothing more to read. */
	if (cpuid->max_basic_leaf < CPUID_LEAF_XSTATE)
		return;

	/* Reads the components this processor supports in XCR0. */
	cpuid_count(CPUID_LEAF_XSTATE, 0U, &eax, &ebx, &ecx, &edx);
	cpuid->leafd0_eax = eax;
	cpuid->leafd0_edx = edx;

	/* Reads whether XSAVEOPT exists. */
	cpuid_count(CPUID_LEAF_XSTATE, 1U, &eax, &ebx, &ecx, &edx);
	cpuid->leafd1_eax = eax;

	/* Reads the size and offset the processor reports for each component. */
	for (component = CPUID_XSTATE_FIRST_COMPONENT;
	     component < AMD64_XSTATE_COMPONENTS;
	     component++) {
		cpuid_count(CPUID_LEAF_XSTATE, component, &eax, &ebx, &ecx, &edx);
		cpuid->component_size[component] = eax;
		cpuid->component_offset[component] = ebx;
	}
}

/*
 * Writes XCR0.
 *
 * CR4.OSXSAVE must be set, otherwise the instruction raises #UD.
 */
static void
xsetbv_zero(
	uint64_t value)
{
	uint32_t low;
	uint32_t high;

	/* Splits the value into the EDX:EAX pair the instruction takes. */
	low = (uint32_t)value;
	high = (uint32_t)(value >> 32);

	/* Selects XCR0 with ECX = 0 and writes it. */
	__asm__ volatile("xsetbv"
			 :
			 : "a"(low), "d"(high), "c"(0U)
			 : "memory");
}

/*
 * Reads XCR0.
 *
 * CR4.OSXSAVE must be set, otherwise the instruction raises #UD.
 */
static uint64_t
xgetbv_zero(void)
{
	uint32_t low;
	uint32_t high;

	/* Selects XCR0 with ECX = 0 and reads it into EDX:EAX. */
	__asm__ volatile("xgetbv"
			 : "=a"(low), "=d"(high)
			 : "c"(0U));

	/* Succeeded: the two halves joined. */
	return ((uint64_t)high << 32) | (uint64_t)low;
}

/*
 * Reads the area size the processor needs for the current XCR0.
 */
static uint32_t
cpuid_xstate_size(void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	/* Asks leaf 0DH subleaf 0, whose EBX covers the components enabled now. */
	cpuid_count(CPUID_LEAF_XSTATE, 0U, &eax, &ebx, &ecx, &edx);

	/* Succeeded: the size of an area for the enabled components. */
	return ebx;
}
