/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC/AT chipset's NMI status: system control port B.
 */

#include <hal/hal.h>
#include "../asm.h"
#include "../bsp.h"
#include "../../x86_64/nmi-policy.h"

/* System control port B, which holds the SERR# and IOCHK# NMI latches. */
#define PORT_B 0x61U

/*
 * Reads the NMI status latches of system control port B.
 */
uint8_t
i386_bsp_nmi_reason(void)
{
	uint8_t value;

	/* Samples port B; bit 7 is SERR# and bit 6 is IOCHK#. */
	value = asm_inb(PORT_B);

	/* Reports the sampled value. */
	return value;
}

/*
 * Acknowledges the latches that are set in reason, a value read from port B.
 */
void
i386_bsp_nmi_reason_clear(
	uint8_t reason)
{
	uint8_t values[AMD64_NMI_CLEAR_MAX];
	unsigned count;
	unsigned index;

	/* Asks the policy for the writes that clear the latches. */
	amd64_nmi_reason_clear(reason, values, &count);

	/* Writes them in order: each latch's clear bit up, then down again. */
	for (index = 0; index < count; index++)
		asm_outb(PORT_B, values[index]);
}
