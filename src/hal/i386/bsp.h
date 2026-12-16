/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 board bootstrap contract.
 */

#ifndef HAL_I386_BSP_H
#define HAL_I386_BSP_H

#include <hal/types.h>

void bsp_boot_init(const void *raw_boot_info);

/*
 * Opens the PC-98 gate on memory above 16 MB.
 *
 * The board reports that memory in its work area whether or not the
 * gate is open, so this must run before the physical page map counts
 * it. Boards without the gate do not define this.
 */
void hal_pc98_enable_high_memory(void);
const void *bsp_kernel_handoff(const void *raw_boot_info);

/*
 * Reads the board's NMI status.
 *
 * Returns the latches that raised the NMI in the PC/AT's system control
 * port B form (bit 7 the system error, bit 6 the I/O channel check), 0 when
 * the board names no source.  A board that has no status to read and whose
 * NMIs are errors reports the system error bit, so the NMI is fatal.  Runs
 * in the NMI path: it takes no lock and waits for nothing.
 */
uint8_t i386_bsp_nmi_reason(void);

/*
 * Acknowledges the latches that are set in reason, a value read by
 * i386_bsp_nmi_reason().  Runs in the NMI path.
 */
void i386_bsp_nmi_reason_clear(uint8_t reason);

/*
 * Marks that a fatal report starts: from then on the early console waits
 * for another CPU's output lock only for a bounded time.  Never undone.
 * Runs in the NMI path: it takes no lock and waits for nothing.
 */
void i386_bsp_cons_fatal(void);

/*
 * Gives up the early console's output lock when the calling CPU holds it.
 * A CPU that is about to stop for good calls it, so that a CPU that still
 * prints does not wait for a lock nobody will give.  Runs in the NMI path:
 * it takes no lock and waits for nothing.
 */
void i386_bsp_cons_abandon(void);

#endif
