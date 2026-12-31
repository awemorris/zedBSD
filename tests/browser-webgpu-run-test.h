/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the test of WebGPU's Vulkan code share.
 */

#ifndef BROWSER_WEBGPU_RUN_TEST_H
#define BROWSER_WEBGPU_RUN_TEST_H

#include <vulkan/vulkan.h>

/* Counts a failed check and says which. */
void run_check(int right, const char *what);

/* The checks of the batches, the staging memory and the retiring (browser-webgpu-run-submit-cases.c). */
void run_submit_checks(void);

/* The checks of the runs and their threads (browser-webgpu-run-thread-cases.c). */
void run_thread_checks(void);

/* The checks of the descriptor sets (browser-webgpu-run-sets-cases.c). */
void run_sets_checks(void);

/*
 * Faults and slowness put into the wrapped Vulkan calls (browser-webgpu-run-submit-cases.c):
 * every wait, after it, answers result (VK_SUCCESS for none), each submit sleeps
 * first, and the next count submits are refused.
 */
void run_inject_wait(VkResult result);
void run_inject_submit_delay(unsigned microseconds);
void run_inject_submit_refusals(unsigned count);

#endif
