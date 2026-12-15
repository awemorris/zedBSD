/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy of the NMI test hook, shared with host fixtures.
 *
 * The hook is built only into a kernel configured with AMD64_NMI_TEST.  With
 * the boot parameter amd64.nmi-test=SECONDS,ROUNDS it sends ROUNDS bursts of
 * plain NMIs (never the panic stop), the first SECONDS seconds after the first
 * tick and then one per second, to check that an NMI neither kills a process
 * nor stops the machine.
 */

#ifndef KERN_HAL_AMD64_NMI_TEST_POLICY_H
#define KERN_HAL_AMD64_NMI_TEST_POLICY_H

#include <hal/types.h>

/* The largest delay and round count the parameter accepts. */
#define AMD64_NMI_TEST_SECONDS_MAX  86400U
#define AMD64_NMI_TEST_ROUNDS_MAX   1000U

/*
 * Finds the token amd64.nmi-test=SECONDS,ROUNDS in the boot command line.
 *
 * text is the NUL-terminated command line, at most capacity bytes including
 * the terminator (NULL is allowed and means no line).  The token must start
 * the line or follow a space, tab or line end, and end the line or precede
 * one; SECONDS is 0 to AMD64_NMI_TEST_SECONDS_MAX and ROUNDS is 1 to
 * AMD64_NMI_TEST_ROUNDS_MAX, both plain decimal.  Returns 1 and fills
 * *seconds and *rounds, or 0 and changes nothing when there is no valid token.
 */
int amd64_nmi_test_parse(const char *text, size_t capacity, uint32_t *seconds, uint32_t *rounds);

/*
 * Reports whether round number fired (counted from 0) is due.
 *
 * elapsed is the counter time since the hook started and frequency its rate
 * in hertz.  Round r is due from seconds + r seconds on.  False when every
 * round was already sent or frequency is 0.
 */
int amd64_nmi_test_due(uint32_t seconds, uint32_t rounds, uint32_t fired, uint64_t elapsed, uint64_t frequency);

/*
 * Reports whether cpu may send round number fired.
 *
 * Even rounds are sent by CPU 0 and so reach every other CPU, odd rounds by
 * any other CPU and so reach CPU 0 as well.  A machine with one CPU sends
 * every round from CPU 0 to itself.
 */
int amd64_nmi_test_sender_ok(uint32_t fired, uint32_t cpu, uint32_t cpu_count);

#endif
