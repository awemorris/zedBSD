/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 board-support boot, memory, and console contract.
 */

#ifndef KERN_HAL_AMD64_BSP_H
#define KERN_HAL_AMD64_BSP_H

#include <hal/types.h>

void
prekern_bsp_boot_init(
	const void *raw_boot_info);

const void *
prekern_bsp_kernel_handoff(
	const void *raw_boot_info);

/* The loader's framebuffer record; only pointers are used here. */
struct zbl6_framebuffer;

const struct zbl6_framebuffer *
bsp_boot_framebuffer(void);

/* The loader's text screen record; only pointers are used here. */
struct zbl6_text_screen;

/* The copy of the record, unchecked, or NULL; the early console checks it. */
const struct zbl6_text_screen *
bsp_boot_text_screen(void);

uint64_t
bsp_mem_probe(void);

int bsp_boot_allocation(uint32_t index, uint64_t *base, uint64_t *size);
uint32_t bsp_memory_source(void);
int bsp_kernel_placement(uint64_t *start, uint64_t *end);
int bsp_mem_attributes(uint32_t index, uint64_t *attributes);

uint32_t
bsp_mem_range_count(void);

int
bsp_mem_range(
	uint32_t index,
	uint64_t *base,
	uint64_t *size,
	uint32_t *type);

int
bsp_physical_range_mappable(
	uint64_t physical,
	size_t size);

uint64_t
prekern_bsp_acpi_rsdp(void);

void
prekern_pcat_cons_init(void);

void pcat_cons_paging_ready(void);

/*
 * Forgets the early console's mapping of the boot framebuffer, which the
 * kernel's console took over and removes: nothing of the early console
 * draws through it again.
 */
void pcat_cons_framebuffer_release(void);

void
prekern_pcat_cons_irq_init(void);

/*
 * Reports the copy of what the early console printed, as text ending in a
 * NUL, and (when asked) the number of characters that did not fit.  The copy
 * stops growing when the kernel publishes its console.
 */
const char *
pcat_cons_early_log(
	const uint32_t **lost);

struct pcat_early_screen;

/*
 * Reports the early console's screen (struct pcat_early_screen, defined in
 * drivers/platform/pcat/graphics/early-screen.h): its cells, cursor and the
 * framebuffer it draws on.  Owned by the console; never NULL.
 */
const struct pcat_early_screen *
pcat_cons_early_screen(void);

/*
 * Keeps one line of the HAL's diagnostics in the copy above and draws it
 * only when the boot parameters name the class hal.
 */
void
pcat_cons_early_debug(
	const char *text,
	unsigned length);

uint64_t
pcat_cons_output_begin(void);

void
pcat_cons_output_end(
	uint64_t token);

/*
 * Gives up the output ownership the calling CPU holds, at any depth, because
 * the CPU is about to stop for good and will never release it.  Does nothing
 * when the CPU holds none.  Safe in an NMI and with interrupts disabled.
 */
void
pcat_cons_output_abandon(void);

/*
 * Reports this CPU's APIC identity from CPUID, without per-CPU state; safe
 * in an NMI and on a fatal stop.
 */
uint32_t
pcat_cpu_identity(void);

/*
 * Marks that a fatal report is starting: from now on a wait for another
 * CPU's output ownership is bounded, and once the bound runs out the output
 * goes on without the ownership.  Never undone.  Called before the report is
 * printed; the x86_64 machine-check path may call it too.
 */
void
pcat_cons_output_fatal(void);

int bsp_boot_allocation_lifetime(uint32_t index, uint32_t *lifetime);

/*
 * Reads the NMI status latches of the board (system control port B on a
 * PC/AT): bit 7 is a system error and bit 6 an I/O channel check.
 */
uint8_t amd64_bsp_nmi_reason(void);

/*
 * Acknowledges the latches set in reason, a value amd64_bsp_nmi_reason()
 * returned, so the next NMI of that kind can arrive.
 */
void amd64_bsp_nmi_reason_clear(uint8_t reason);

#ifdef AMD64_NMI_TEST
/*
 * Counts one NMI the current CPU took, by the ring it hit (cs is the code
 * segment the NMI saved).  Called from the NMI path: it only adds to atomic
 * counts and takes no lock, logs nothing and prints nothing.  Built only into
 * a kernel configured with AMD64_NMI_TEST.
 */
void amd64_nmi_test_received(uint32_t cpu, uint64_t cs);
#endif

/* Waits for one interrupt on the current CPU (interrupts masked on entry and return), as hal_cpu_idle(). */
void bsp_cpu_idle(void);

#endif
