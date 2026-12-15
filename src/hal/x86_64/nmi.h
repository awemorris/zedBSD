/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 non-maskable-interrupt path contract.
 */

#ifndef KERN_HAL_AMD64_NMI_H
#define KERN_HAL_AMD64_NMI_H

#include "int.h"

/*
 * Handles one NMI taken on the current CPU, from ring 3 or ring 0.
 *
 * Parks the CPU for a panic stop, stops the machine for a chipset error,
 * and otherwise notes the NMI and returns so the interrupted code resumes.
 */
void amd64_nmi_handle(struct amd64_interrupt_frame *frame);

/*
 * Prints the NMI the current CPU noted since the last report, if any.
 *
 * Called from a context that may print, never from the NMI path itself.
 */
void amd64_nmi_report(void);

#endif
