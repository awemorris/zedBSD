/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute kernels (VK_ZEDBSD_native_compute) of the GHCI Vulkan
 * executor.
 */

#ifndef DRIVERS_GPU_GHCI_VK_VK_NATIVE_H
#define DRIVERS_GPU_GHCI_VK_VK_NATIVE_H

#include "vk.h"

#include <stdint.h>

/*
 * Callbacks the execution converter passes to ghci_vk_native_dispatch() so
 * it can take read-only temporary storage, emit packets and report errors
 * without exposing struct exec outside vk-execute.c.
 */
struct ghci_vk_native_exec {
	void *context;
	int (*code_temp)(void *context, uint32_t bytes, uint32_t alignment, uint64_t *va, uint8_t **view);
	void (*put)(void *context, const uint32_t *words, uint32_t count);
	void (*refuse)(void *context, int error, const char *reason);
};

/* Converts one recorded GPU_OP_CMD_DISPATCH_NATIVE into ring packets. */
void ghci_vk_native_dispatch(struct ghci_vk_session *session, struct ghci_vk_device *device, struct ghci_vk_pipeline *pipeline, int in_pass, const struct ghci_vk_native_exec *ops, struct i915_wire_reader *reader);

#endif /* DRIVERS_GPU_GHCI_VK_VK_NATIVE_H */
