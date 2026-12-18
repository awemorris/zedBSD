/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 extended processor state: enabling it the same way on every
 * CPU, and the save areas that hold a context's x87, SSE, AVX and AVX-512
 * registers.
 *
 * The boot CPU decides from CPUID (xstate-policy.h) which components to
 * enable, and every CPU then runs with CR4.OSXSAVE and that XCR0, or every
 * CPU runs without OSXSAVE when the processor has no XSAVE.  A save area
 * is layout->alloc_size bytes, 64-byte aligned.  Its header bytes 520 to
 * 575 are zero from allocation on: they are written only by XSAVE (which
 * writes XSTATE_BV alone), by amd64_xstate_materialize_legacy() (bits 0
 * and 1 of XSTATE_BV), and by amd64_xstate_copy() from another area of
 * this module, whose header obeys the same rule.
 *
 * Rule for XSAVEOPT: software writes an area only while the last XRSTOR
 * of every CPU that runs the area's task was from a different address,
 * or with local interrupts disabled on the CPU running the task, between
 * amd64_xstate_save() of the area and amd64_xstate_restore() of it.  A
 * task that is not running is written only after its CPU has finished
 * switching away from it.  Only the context switch uses
 * amd64_xstate_save_switch().
 *
 * Procedure referenced:
 *   Intel SDM Volume 1, Section 13.6 (the init and modified
 *   optimizations) and Section 13.9 (XSAVEOPT).
 */

#ifndef KERN_HAL_AMD64_XSTATE_H
#define KERN_HAL_AMD64_XSTATE_H

#include <hal/types.h>
#include "xstate-policy.h"

/*
 * Decides, on the calling CPU, whether it runs with CR4.OSXSAVE.
 *
 * boot_cpu nonzero: the first CPU, once, before any other CPU starts and
 * before CR4 is written.  Collects this CPU's CPUID values, decides the
 * boot layout with amd64_xstate_choose(..., allow_avx512 = 1, ...) and
 * stores it, and records whether this processor leaves the x87 pointers of
 * the previous context in place across a restore.  Returns 1 when the
 * layout uses XSAVE, 0 for FXSAVE.  When
 * the build has the extended state switched off (the private switch in
 * xstate.c), it stores the FXSAVE layout with the dropped bits the choice
 * gave plus AMD64_XSTATE_DROP_BUILD_DISABLED, and returns 0.
 *
 * boot_cpu zero: a secondary CPU, once, early in its bring-up, after the
 * boot CPU's call.  Returns 0 when the boot layout is FXSAVE, 1 when this
 * CPU's CPUID values are compatible with it (amd64_xstate_compatible()),
 * and -1 when they are not; the caller then leaves CR4.OSXSAVE clear and
 * stops this CPU.
 *
 * Allocates nothing; executes CPUID only.
 */
int amd64_xstate_cpu_select(
	int boot_cpu);

/*
 * Programs XCR0 on the calling CPU and checks it: XGETBV(0) must read back
 * the boot layout's xcr0, and CPUID.(EAX=0DH,ECX=0):EBX must equal the
 * boot layout's size.
 *
 * Precondition: amd64_xstate_cpu_select() returned 1 on this CPU and CR4
 * now has OSXSAVE (XSETBV raises #UD otherwise).  boot_cpu as for
 * amd64_xstate_cpu_select().
 *
 * Returns 0 when both hold.  Otherwise -1: on the boot CPU the stored
 * layout becomes the FXSAVE one with AMD64_XSTATE_DROP_SIZE_MISMATCH
 * added to its dropped bits, and the caller clears CR4.OSXSAVE again; on
 * a secondary CPU the layout is not changed, and the caller clears
 * CR4.OSXSAVE and stops this CPU.
 *
 * Procedure referenced:
 *   Intel SDM Volume 2, XSETBV and XGETBV; CPUID leaf 0DH subleaf 0 EBX.
 */
int amd64_xstate_cpu_enable(
	int boot_cpu);

/*
 * Boot CPU only, once, after its CR4 and XCR0 are final and before the
 * kernel allocates any task: measures the MXCSR mask (FXSAVE64 into a
 * scratch area; a stored 0 means AMD64_MXCSR_MASK_DEFAULT) and writes the
 * initial image with amd64_xstate_init_image().  Cannot fail.
 */
void amd64_xstate_boot_finish(void);

/*
 * Prints the boot layout as one line,
 * "hal: XSTATE mode=%s xcr0=%llx size=%u alloc=%u dropped=%x", and then
 * whether a restore starts by clearing the x87 pointers,
 * "hal: XSTATE fxleak=%d".  Boot CPU, after amd64_xstate_cpu_select(1); may
 * be called more than once (each call prints both lines).
 */
void amd64_xstate_report(void);

/*
 * Returns the boot layout, never NULL.  Before amd64_xstate_cpu_select(1)
 * it is the FXSAVE layout with dropped 0.  Read only.
 */
const struct amd64_xstate_layout *amd64_xstate_get_layout(void);

/*
 * Returns the processor's MXCSR mask; AMD64_MXCSR_MASK_DEFAULT before
 * amd64_xstate_boot_finish().
 */
uint32_t amd64_xstate_mxcsr_mask(void);

/*
 * Returns the initial image, alloc_size bytes, 64-byte aligned, never
 * NULL; its contents are valid after amd64_xstate_boot_finish().  Read
 * only.
 */
const void *amd64_xstate_initial_image(void);

/*
 * Allocates count save areas in one block, each alloc_size bytes, the
 * first 64-byte aligned, every one a copy of the initial image.
 *
 * count: 1 to HAL_SIGNAL_NEST_MAX.  raw: not NULL; receives what
 * amd64_xstate_area_free() takes.  Valid only after kernel_entry() (it
 * calls kernel_alloc()) and amd64_xstate_boot_finish(); may sleep only
 * as kernel_alloc() may.
 *
 * Returns the first area, or NULL with *raw = NULL when count is out of
 * range or memory is short.
 */
void *amd64_xstate_area_alloc(
	unsigned count,
	void **raw);

/*
 * Frees a block from amd64_xstate_area_alloc().  raw: the value it stored,
 * or NULL, which is ignored.  No area of the block may belong to a task
 * that is running.
 */
void amd64_xstate_area_free(
	void *raw);

/*
 * Returns the index-th area of a block, index * alloc_size bytes past
 * areas.  areas: the first area of a block, not NULL; index: below the
 * count the block was allocated with.  Checks neither.
 */
void *amd64_xstate_area_at(
	void *areas,
	unsigned index);

/*
 * Writes the calling CPU's live state into area: FXSAVE64 in FXSAVE mode,
 * otherwise XSAVE64 with EDX:EAX = xcr0.
 *
 * area: an area of this module (64-byte aligned, alloc_size bytes, header
 * as in the rule above), not NULL.  May be called with interrupts on or
 * off; when the area belongs to the running task and something is to be
 * written into it afterwards, interrupts must stay off until
 * amd64_xstate_restore() of it.  Cannot fail.
 *
 * Procedure referenced:
 *   Intel SDM Volume 2, XSAVE and FXSAVE.
 */
void amd64_xstate_save(
	void *area);

/*
 * As amd64_xstate_save(), but XSAVEOPT64 in XSAVEOPT mode.  Only for the
 * departing task of a context switch, with interrupts off, where the last
 * XRSTOR of this CPU was from this area or from another address.
 *
 * Procedure referenced:
 *   Intel SDM Volume 2, XSAVEOPT.
 */
void amd64_xstate_save_switch(
	void *area);

/*
 * Loads the calling CPU's state from area: FXRSTOR64 in FXSAVE mode,
 * otherwise XRSTOR64 with EDX:EAX = xcr0.  On a processor whose restore
 * leaves the x87 pointers (FIP, FDP, FOP) of the previous context in place,
 * FNINIT runs first so that none of them reaches the next context.
 *
 * area: not NULL; an area of this module or the initial image, whose
 * header amd64_xstate_header_valid() accepts and whose MXCSR has no bit
 * outside the MXCSR mask (otherwise the processor raises #GP in the
 * kernel).  Interrupts as for amd64_xstate_save().  Cannot fail.
 *
 * Procedure referenced:
 *   Intel SDM Volume 2, XRSTOR and FXRSTOR.
 */
void amd64_xstate_restore(
	const void *area);

/*
 * Copies alloc_size bytes from source to destination.  Both not NULL,
 * areas of this module or the initial image (source only), not
 * overlapping.  The destination must satisfy the rule above (not the area
 * a running task was last restored from, unless as that rule allows).
 */
void amd64_xstate_copy(
	void *destination,
	const void *source);

#endif
