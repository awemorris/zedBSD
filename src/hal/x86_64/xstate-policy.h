/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 extended-state policy shared with host fixtures: which state
 * components every CPU enables, how large one save area is, the save area
 * a new context starts from, and the checks that keep a save area
 * loadable.  Nothing here executes a privileged instruction.
 */

#ifndef KERN_HAL_AMD64_XSTATE_POLICY_H
#define KERN_HAL_AMD64_XSTATE_POLICY_H

#include <hal/types.h>

/*
 * The state components, as bits of XCR0 and of the XSTATE_BV field of a
 * save area's header.
 *
 * Values referenced:
 *   Intel 64 and IA-32 Architectures Software Developer's Manual,
 *   Volume 1, Section 13.1 (XSAVE-supported features and state-component
 *   bitmaps).
 */
#define AMD64_XFEATURE_X87		((uint64_t)1U << 0)
#define AMD64_XFEATURE_SSE		((uint64_t)1U << 1)
#define AMD64_XFEATURE_AVX		((uint64_t)1U << 2)
#define AMD64_XFEATURE_OPMASK		((uint64_t)1U << 5)
#define AMD64_XFEATURE_ZMM_HI256	((uint64_t)1U << 6)
#define AMD64_XFEATURE_HI16_ZMM		((uint64_t)1U << 7)

/* The three AVX-512 components, which are enabled together or not at all. */
#define AMD64_XFEATURE_AVX512 \
	(AMD64_XFEATURE_OPMASK | AMD64_XFEATURE_ZMM_HI256 | \
	 AMD64_XFEATURE_HI16_ZMM)

/* Every component the kernel ever enables. */
#define AMD64_XFEATURE_KERNEL_ALLOWED \
	(AMD64_XFEATURE_X87 | AMD64_XFEATURE_SSE | AMD64_XFEATURE_AVX | \
	 AMD64_XFEATURE_AVX512)

/*
 * The number of components whose position the policy reads: 0 to 7.
 */
#define AMD64_XSTATE_COMPONENTS		8U

/*
 * The standard (uncompacted) save area: the 512-byte legacy region that
 * FXSAVE also writes, then the 64-byte header, then each further
 * component at the offset the processor reports.  The area is 64-byte
 * aligned.  AMD64_XSTATE_AREA_MAX bounds one area; a component that would
 * end past it is not enabled.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Section 13.4 (XSAVE area: legacy region, XSAVE
 *   header, extended region) and the alignment rule of XSAVE and XRSTOR
 *   in Volume 2.
 */
#define AMD64_XSTATE_LEGACY_SIZE	512U
#define AMD64_XSTATE_HEADER_OFFSET	512U
#define AMD64_XSTATE_HEADER_SIZE	64U
#define AMD64_XSTATE_MIN_SIZE		576U
#define AMD64_XSTATE_ALIGNMENT		64U
#define AMD64_XSTATE_AREA_MAX		4096U

/*
 * Byte offsets in the legacy region (the 64-bit FXSAVE layout): the x87
 * control, status and abridged tag words, the last opcode, the 64-bit
 * instruction and data pointers, MXCSR and its mask, the eight x87
 * registers in 16-byte slots, and the sixteen XMM registers.
 *
 * Values referenced:
 *   Intel SDM Volume 2, FXSAVE (the layout of the 64-bit-mode FXSAVE64
 *   memory region).
 */
#define AMD64_FX_FCW			0U
#define AMD64_FX_FSW			2U
#define AMD64_FX_FTW			4U
#define AMD64_FX_FOP			6U
#define AMD64_FX_FIP			8U
#define AMD64_FX_FDP			16U
#define AMD64_FX_MXCSR			24U
#define AMD64_FX_MXCSR_MASK		28U
#define AMD64_FX_ST			32U
#define AMD64_FX_XMM			160U
#define AMD64_FX_XMM_END		416U

/*
 * The initial x87 control word and MXCSR, and the MXCSR mask to assume
 * when the processor stores zero there.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Section 13.6 (initial configuration of the x87
 *   state), Section 11.6.4 (Table 11-2: MXCSR is 1F80H after reset) and
 *   Section 11.6.6 (an MXCSR_MASK of zero means 0000FFBFH).
 */
#define AMD64_FCW_INIT			0x037fU
#define AMD64_MXCSR_INIT		0x1f80U
#define AMD64_MXCSR_MASK_DEFAULT	0x0000ffbfU

/*
 * The size each enabled extended component must report: sixteen 16-byte
 * upper halves of YMM, eight 8-byte opmask registers, sixteen 32-byte
 * upper halves of ZMM0-15, and sixteen 64-byte ZMM16-31.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Section 13.5 (AVX, opmask, ZMM_Hi256 and
 *   Hi16_ZMM state).
 */
#define AMD64_XSTATE_AVX_SIZE		256U
#define AMD64_XSTATE_OPMASK_SIZE	64U
#define AMD64_XSTATE_ZMM_HI256_SIZE	512U
#define AMD64_XSTATE_HI16_ZMM_SIZE	1024U

/*
 * The CPUID bits the policy reads.
 *
 * Values referenced:
 *   Intel SDM Volume 1, Chapter 21: leaf 01H ECX bit 26 (XSAVE) and bit 28
 *   (AVX) in Table 21-9; leaf 07H subleaf 0 EBX bit 16 (AVX512F) in
 *   Table 21-19; leaf 0DH subleaf 1 EAX bit 0 (XSAVEOPT) in Table 21-35.
 */
#define AMD64_CPUID1_ECX_XSAVE		(1U << 26)
#define AMD64_CPUID1_ECX_AVX		(1U << 28)
#define AMD64_CPUID7_EBX_AVX512F	(1U << 16)
#define AMD64_CPUIDD1_EAX_XSAVEOPT	(1U << 0)

/*
 * Why a component the kernel allows was not enabled, as bits of
 * struct amd64_xstate_layout.dropped.  NO_XSAVE means the processor cannot
 * use the XSAVE feature set at all, so every extended component is
 * unavailable.  ABSENT means the processor lacks
 * the feature, which is not an error; LAYOUT means it reported a size or
 * offset the policy refuses; DISABLED means the caller did not allow it;
 * SIZE_MISMATCH means the processor's own size after XSETBV disagreed
 * with the policy's, and the kernel fell back to FXSAVE; BUILD_DISABLED
 * means the kernel was built with the extended state switched off and
 * runs in FXSAVE mode whatever the processor has.
 */
#define AMD64_XSTATE_DROP_NO_XSAVE		(1U << 0)
#define AMD64_XSTATE_DROP_AVX_ABSENT		(1U << 1)
#define AMD64_XSTATE_DROP_AVX_LAYOUT		(1U << 2)
#define AMD64_XSTATE_DROP_AVX512_ABSENT		(1U << 3)
#define AMD64_XSTATE_DROP_AVX512_LAYOUT		(1U << 4)
#define AMD64_XSTATE_DROP_AVX512_DISABLED	(1U << 5)
#define AMD64_XSTATE_DROP_SIZE_MISMATCH		(1U << 6)
#define AMD64_XSTATE_DROP_BUILD_DISABLED	(1U << 7)

/*
 * How a save area is written and read.
 *
 * FXSAVE: CR4.OSXSAVE stays clear, a 512-byte area written by FXSAVE64
 * and read by FXRSTOR64.  XSAVE: XSAVE64 and XRSTOR64 with every enabled
 * component requested.  XSAVEOPT: as XSAVE, but the context switch saves
 * with XSAVEOPT64.
 */
enum amd64_xstate_mode {
	AMD64_XSTATE_MODE_FXSAVE = 0,
	AMD64_XSTATE_MODE_XSAVE = 1,
	AMD64_XSTATE_MODE_XSAVEOPT = 2
};

/*
 * The CPUID values the policy decides from, as one CPU reported them.
 * The collector writes 0 to every field whose leaf or subleaf the CPU
 * does not have (leaf 07H when max_basic_leaf < 7, leaf 0DH when
 * max_basic_leaf < 0DH), and 0 to component_size and component_offset
 * for components 0 and 1, which have fixed places.
 */
struct amd64_xstate_cpuid {
	uint32_t max_basic_leaf;	/* CPUID.00H:EAX */
	uint32_t leaf1_ecx;		/* CPUID.01H:ECX */
	uint32_t leaf7_ebx;		/* CPUID.(EAX=07H,ECX=0):EBX */
	uint32_t leafd0_eax;		/* CPUID.(EAX=0DH,ECX=0):EAX, XCR0 bits 31:0 the CPU supports */
	uint32_t leafd0_edx;		/* CPUID.(EAX=0DH,ECX=0):EDX, XCR0 bits 63:32 */
	uint32_t leafd1_eax;		/* CPUID.(EAX=0DH,ECX=1):EAX */
	uint32_t component_size[AMD64_XSTATE_COMPONENTS];	/* CPUID.(EAX=0DH,ECX=i):EAX */
	uint32_t component_offset[AMD64_XSTATE_COMPONENTS];	/* CPUID.(EAX=0DH,ECX=i):EBX */
};

/*
 * The decision every CPU runs with.  The boot CPU's copy is written once,
 * before any other CPU starts, and only read afterwards.
 *
 * mode: as above.  xcr0: the value written to XCR0, 0 in FXSAVE mode.
 * size: bytes of one save area that the processor reads and writes (512
 * in FXSAVE mode, otherwise at least AMD64_XSTATE_MIN_SIZE and at most
 * AMD64_XSTATE_AREA_MAX).  alloc_size: size rounded up to a multiple of
 * AMD64_XSTATE_ALIGNMENT; areas are allocated and copied in this unit.
 * component_offset, component_size: the place of each enabled component
 * 2 to 7 in the area, 0 for components 0 and 1 and for every component not
 * enabled.  dropped: AMD64_XSTATE_DROP_* bits.
 */
struct amd64_xstate_layout {
	enum amd64_xstate_mode mode;
	uint64_t xcr0;
	uint32_t size;
	uint32_t alloc_size;
	uint32_t component_offset[AMD64_XSTATE_COMPONENTS];
	uint32_t component_size[AMD64_XSTATE_COMPONENTS];
	uint32_t dropped;
};

/*
 * Decides the mode, XCR0 and area layout from one CPU's CPUID values.
 *
 * XSAVE is used when max_basic_leaf >= 0DH, leaf 01H reports XSAVE, and
 * leafd0_eax has bits 0 and 1; otherwise the layout is the FXSAVE one
 * (amd64_xstate_fxsave_layout() with AMD64_XSTATE_DROP_NO_XSAVE).  With
 * XSAVE, x87 and SSE are always enabled.  AVX is added when leaf 01H
 * reports AVX, leafd0_eax has bit 2, and component 2 is valid.  AVX-512 is
 * considered only when AVX was added: its three components are added
 * together when allow_avx512 is nonzero, leaf 07H reports AVX512F,
 * leafd0_eax has bits 5, 6 and 7, and all three components are valid.  A
 * component is valid when its size is the AMD64_XSTATE_*_SIZE above, its
 * offset is at least AMD64_XSTATE_MIN_SIZE, offset + size (computed
 * without overflow) is at most AMD64_XSTATE_AREA_MAX, and it overlaps no
 * other component being enabled.  Each refusal sets exactly one dropped
 * bit: AVX: AVX_ABSENT or AVX_LAYOUT (and AVX-512 is then not considered,
 * so no AVX-512 bit is set); AVX-512: DISABLED when allow_avx512 is 0,
 * else ABSENT when AVX512F or any of bits 5 to 7 is missing, else LAYOUT.
 * The mode is XSAVEOPT when leafd1_eax has XSAVEOPT, otherwise XSAVE.
 * size is the largest offset + size of the enabled components 2 to 7, or
 * AMD64_XSTATE_MIN_SIZE when there is none.
 *
 * cpuid: not NULL; any values (they may come from a faulty processor).
 * allow_avx512: nonzero to allow AVX-512.  layout: not NULL; written
 * completely on success.
 *
 * Returns 0, or -1 with layout untouched when cpuid or layout is NULL.
 * Always terminates and reads nothing outside *cpuid.  Every layout it
 * returns satisfies the XSETBV rules: bit 0 set, bits 2:1 not 10b, bits
 * 7:5 either 000b or 111b, and 111b only with bits 2:1 = 11b.
 *
 * Procedure referenced:
 *   Intel SDM Volume 1, Section 13.2 (enumeration of components by CPUID
 *   leaf 0DH) and Section 13.3 (enabling: the rules on XCR0); Volume 2,
 *   XSETBV.
 */
int amd64_xstate_choose(
	const struct amd64_xstate_cpuid *cpuid,
	int allow_avx512,
	struct amd64_xstate_layout *layout);

/*
 * Writes the FXSAVE layout: mode FXSAVE, xcr0 0, size and alloc_size
 * 512, every component place 0, dropped as given (any value).
 *
 * layout: not NULL; written completely.  Returns nothing and cannot
 * fail.
 */
void amd64_xstate_fxsave_layout(
	struct amd64_xstate_layout *layout,
	uint32_t dropped);

/*
 * Reports whether a CPU with these CPUID values can run with the boot
 * CPU's decision.
 *
 * Always 1 when boot->mode is FXSAVE.  Otherwise 1 only when all hold:
 * max_basic_leaf >= 0DH and leaf 01H reports XSAVE; every bit of
 * boot->xcr0 is in leafd0_edx:leafd0_eax; leaf 01H reports AVX when
 * boot->xcr0 has AVX; leaf 07H reports AVX512F when boot->xcr0 has the
 * AVX-512 bits; leafd1_eax reports XSAVEOPT when boot->mode is XSAVEOPT;
 * and for every component 2 to 7 in boot->xcr0, this CPU's size and
 * offset equal boot's.  Components the CPU has beyond boot->xcr0 do not
 * matter.
 *
 * boot, cpuid: not NULL (0 is returned when either is NULL).  Reads
 * nothing else and always terminates.
 *
 * Procedure referenced:
 *   Intel SDM Volume 1, Section 13.2 (CPUID leaf 0DH subleaves).
 */
int amd64_xstate_compatible(
	const struct amd64_xstate_layout *boot,
	const struct amd64_xstate_cpuid *cpuid);

/*
 * Writes the save area every new context starts from: layout->alloc_size
 * bytes of zero, except the x87 control word AMD64_FCW_INIT at
 * AMD64_FX_FCW and MXCSR AMD64_MXCSR_INIT at AMD64_FX_MXCSR (both little
 * endian).  The header is all zero, so XSTATE_BV = 0 and XRSTOR puts
 * every component in its initial configuration; XRSTOR still loads MXCSR
 * from the area, which is why it is written.  The same bytes are a valid
 * FXRSTOR64 image in FXSAVE mode.
 *
 * layout: not NULL.  area: not NULL, at least layout->alloc_size bytes;
 * nothing past them is written.  Returns nothing and cannot fail.
 *
 * Procedure referenced:
 *   Intel SDM Volume 1, Section 13.8.1 (standard-form XRSTOR: a clear
 *   XSTATE_BV bit initializes the component; MXCSR is loaded when RFBM
 *   bit 1 or 2 is set).
 */
void amd64_xstate_init_image(
	const struct amd64_xstate_layout *layout,
	uint8_t *area);

/*
 * Reports whether XRSTOR of this area in the standard form would accept
 * its header: XSTATE_BV (bytes 512 to 519) has no bit outside
 * layout->xcr0, and bytes 520 to 575 (XCOMP_BV and the reserved bytes)
 * are zero.  The policy is stricter than the processor, which checks only
 * bytes 520 to 535: the kernel never writes the others, so a nonzero byte
 * there means the area is corrupt.  Always 1 in FXSAVE mode.  Does not
 * check MXCSR; callers write MXCSR only through the MXCSR mask.
 *
 * layout, area: not NULL; area holds at least AMD64_XSTATE_MIN_SIZE bytes
 * unless the mode is FXSAVE.  Returns 1 (accepted) or 0; 0 also when
 * layout or area is NULL.  Reads only bytes 512 to 575.
 *
 * Procedure referenced:
 *   Intel SDM Volume 2, XRSTOR (the general-protection conditions on the
 *   XSAVE header).
 */
int amd64_xstate_header_valid(
	const struct amd64_xstate_layout *layout,
	const uint8_t *area);

/*
 * Makes the legacy region hold the x87 and SSE values themselves.
 *
 * A component whose XSTATE_BV bit is 0 is in its initial configuration,
 * and the area's bytes for it may be stale.  For x87 (bit 0 clear) this
 * writes the initial x87 values over bytes 0 to 23 (control word
 * AMD64_FCW_INIT, everything else zero) and bytes 32 to 159 (zero); for
 * SSE (bit 1 clear) it writes zero over bytes 160 to 415.  Then it sets
 * XSTATE_BV bits 0 and 1.  MXCSR and its mask (bytes 24 to 31), bytes 416
 * to 511, the rest of the header and everything past it are not changed.
 * XRSTOR of the result gives the same architectural state as before.  In
 * FXSAVE mode nothing is changed.
 *
 * layout: not NULL.  area: not NULL, at least AMD64_XSTATE_MIN_SIZE bytes
 * (512 in FXSAVE mode); a caller may pass a copy of the first
 * AMD64_XSTATE_MIN_SIZE bytes of a larger area.  Touches nothing past
 * byte 575.  Returns nothing and cannot fail.
 *
 * Procedure referenced:
 *   Intel SDM Volume 1, Section 13.6 (initial configurations of the x87
 *   and SSE state) and Section 13.8.1 (XRSTOR of a component whose
 *   XSTATE_BV bit is clear).
 */
void amd64_xstate_materialize_legacy(
	const struct amd64_xstate_layout *layout,
	uint8_t *area);

/*
 * Names a mode for the boot log: "fxsave", "xsave", "xsaveopt", or
 * "unknown" for any other value.  Returns a static string, never NULL.
 */
const char *amd64_xstate_mode_name(
	enum amd64_xstate_mode mode);

#endif
