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

#include "webgpu/client.h"
#include "webgpu/run.h"

#include <vulkan/vulkan.h>

#include <stdint.h>

/* Counts a failed check and says which. */
void run_check(int right, const char *what);

/* The checks of the batches, the staging memory and the retiring (browser-webgpu-run-submit-cases.c). */
void run_submit_checks(void);

/* The checks of the runs and their threads (browser-webgpu-run-thread-cases.c). */
void run_thread_checks(void);

/* The checks of the descriptor sets (browser-webgpu-run-sets-cases.c). */
void run_sets_checks(void);

/* The checks of compute from the client to the GPU, and of the barrier table (browser-webgpu-run-compute-cases.c). */
void run_compute_checks(void);

/* The checks of textures, views and samplers from compute (browser-webgpu-run-texture-cases.c). */
void run_texture_checks(void);
void run_copy_checks(void);

/* The checks of the VkRenderPasses and render pipelines (browser-webgpu-run-render-cases.c). */
void run_render_checks(void);

/*
 * The page's side of a run (browser-webgpu-run-thread-cases.c): opening it,
 * its adapter and device, its handles, its events one by one (0 when none
 * comes), and its end.
 */
struct webgpu_run *page_open(const char *origin);
int page_next(struct webgpu_run *run, struct webgpu_event *event);
void page_adapter(struct webgpu_run *run);
struct webgpu_device *page_device(struct webgpu_run *run, uint64_t token);
struct webgpu_device *page_device_with(struct webgpu_run *run, uint64_t token, uint32_t features);
void page_release(struct webgpu_run *run, struct webgpu_object *object);
void page_buffer(struct webgpu_run *run, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t token, uint64_t size, uint32_t usage);
void page_write_copy(struct webgpu_run *run, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t offset, const uint8_t *source, uint64_t size);
uint64_t page_done(struct webgpu_run *run, struct webgpu_device *device);
const uint8_t *page_map(struct webgpu_run *run, struct webgpu_client_buffer *buffer);
void page_unmap(struct webgpu_run *run, struct webgpu_client_buffer *buffer);
void page_end(struct webgpu_run *run);

/*
 * Faults and slowness put into the wrapped Vulkan calls (browser-webgpu-run-submit-cases.c):
 * every wait, after it, answers result (VK_SUCCESS for none), each submit sleeps
 * first, and the next count submits are refused.
 */
void run_inject_wait(VkResult result);
void run_inject_submit_delay(unsigned microseconds);
void run_inject_submit_refusals(unsigned count);

#endif
