/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The NMI test hook, built only into a kernel configured with AMD64_NMI_TEST.
 */

#ifndef KERN_HAL_AMD64_NMI_TEST_H
#define KERN_HAL_AMD64_NMI_TEST_H

#include <hal/types.h>
#include <hal/hal.h>

/*
 * Runs at every scheduler tick of cpu, in the tick's interrupt.
 *
 * With no amd64.nmi-test boot parameter it does nothing but a check.
 */
void amd64_nmi_test_tick(hal_cpu_id_t cpu);

#endif
