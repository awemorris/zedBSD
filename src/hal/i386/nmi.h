/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 non-maskable-interrupt path contract.
 */

#ifndef HAL_I386_NMI_H
#define HAL_I386_NMI_H

#include "apic-topology.h"
#include "int.h"

/* How many CPUs have a slot for the notes of the NMI path. */
#define I386_NMI_CPU_MAX	I386_APIC_MAX_CPUS

/*
 * Handles one NMI taken on the current CPU, from ring 3 or ring 0.
 *
 * Stops the machine for a chipset error and otherwise notes the NMI and
 * returns, so the interrupted code resumes.  i386 stops other CPUs with a
 * fixed vector, never with an NMI, so there is no stop request to park for.
 */
void i386_nmi_handle(struct interrupt_frame *fp);

/*
 * Prints the NMI the current CPU noted since the last report, if any.
 *
 * Called from a context that may print, never from the NMI path itself.
 */
void i386_nmi_report(void);

#endif
