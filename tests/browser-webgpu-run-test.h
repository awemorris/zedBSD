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

/* Counts a failed check and says which. */
void run_check(int right, const char *what);

#endif
