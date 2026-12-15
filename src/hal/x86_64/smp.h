/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 symmetric-multiprocessing contract.
 */

#ifndef KERN_HAL_AMD64_SMP_H
#define KERN_HAL_AMD64_SMP_H

#include <hal/types.h>
#include "bsp-pcat/acpi.h"

void prekern_amd64_smp_init(const struct amd64_acpi_info *acpi);
void amd64_ap_entry(uint64_t logical_cpu) __attribute__((noreturn));
uint32_t amd64_smp_apic_id(hal_cpu_id_t cpu);
int amd64_smp_panic_available(void);
int amd64_smp_stop_requested(void);

/*
 * Names the calling CPU for the fatal stop: its APIC identity, read from
 * CPUID without per-CPU state, so that it is safe in an NMI and on a stop
 * that cannot trust the per-CPU records.  A value that cannot be told from
 * another CPU's is reported as HAL_FATAL_GUARD_CPU_UNKNOWN.
 */
uint32_t amd64_fatal_cpu_value(void);

/*
 * Asks every other CPU that is up to stop, by NMI, and returns; the calling
 * CPU does not stop.  The request names the calling CPU, so that CPU does
 * not take a later NMI for a request to stop.  Does nothing while a
 * broadcast is not yet safe.
 */
void amd64_smp_stop_others(void);

/*
 * Marks that kernel_entry() is about to be called: a fatal stop from now on
 * is handed to kernel_fatal_handler().
 */
void amd64_fatal_kernel_entered(void);

#endif
