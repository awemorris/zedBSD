/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 CR4 policy shared with host fixtures.
 */

#ifndef KERN_HAL_AMD64_CR4_POLICY_H
#define KERN_HAL_AMD64_CR4_POLICY_H

#include <hal/types.h>

#define AMD64_CR4_PAE         ((uint64_t)1U << 5)
#define AMD64_CR4_MCE         ((uint64_t)1U << 6)
#define AMD64_CR4_OSFXSR      ((uint64_t)1U << 9)
#define AMD64_CR4_OSXMMEXCPT  ((uint64_t)1U << 10)
#define AMD64_CR4_LA57        ((uint64_t)1U << 12)
#define AMD64_CR4_OSXSAVE     ((uint64_t)1U << 18)

uint64_t amd64_cr4_compose(uint64_t current, int osxsave);

/*
 * Returns current with CR4.MCE added when mce is nonzero (the CPU reports the
 * machine-check exception, CPUID.1:EDX bit 7), and current unchanged
 * otherwise.  Nothing but MCE changes.
 */
uint64_t amd64_cr4_with_mce(uint64_t current, int mce);

#endif
