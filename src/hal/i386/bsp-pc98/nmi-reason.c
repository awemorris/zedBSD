/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC-98's NMI status.
 *
 * Port 0x61 is not the PC/AT's system control port B on this board, so no
 * status is read.  An NMI here comes from a memory parity or a bus error,
 * which leaves data in doubt, so every NMI is reported as a system error:
 * the machine stops with a report.
 */

#include <hal/hal.h>
#include "../bsp.h"
#include "../../x86_64/nmi-policy.h"

/*
 * Reports a system error for every NMI: the board has no status to read.
 */
uint8_t
i386_bsp_nmi_reason(void)
{
	/* Stands for the system error latch of the PC/AT. */
	return (uint8_t)AMD64_NMI_REASON_SERR;
}

/*
 * Acknowledges nothing: the board has no latch to clear.
 */
void
i386_bsp_nmi_reason_clear(
	uint8_t reason)
{
	/* No latch exists. */
	(void)reason;
}
