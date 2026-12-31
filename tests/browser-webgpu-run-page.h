/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page of the checks of the Vulkan code of WebGPU: one run with its client
 * and device, the buffers and handles let go at its end, and the commands a
 * check records.  The compute cases hold them.
 */

#ifndef BROWSER_WEBGPU_RUN_PAGE_H
#define BROWSER_WEBGPU_RUN_PAGE_H

#include "browser-webgpu-run-test.h"

#include "webgpu/buffer.h"
#include "webgpu/command.h"
#include "webgpu/object.h"

#include <stdint.h>

/* Opening and ending a page (browser-webgpu-run-compute-cases.c). */
int page_begin(const char *origin);
int page_begin_with(const char *origin, uint32_t features);
void page_finish(void);
struct webgpu_client *page_client(void);
struct webgpu_device *page_device_made(void);
struct webgpu_run *page_run(void);

/* What a page makes. */
void *make_handle(enum webgpu_kind kind);
struct webgpu_client_buffer *make_buffer(uint64_t size, uint32_t usage);
void write_buffer(struct webgpu_client_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
struct webgpu_compute_pipeline *make_pipeline(const char *source, struct webgpu_pipeline_layout *layout, const char *names, const struct webgpu_constant *constants, uint32_t count);
struct webgpu_group_layout *pipeline_group(struct webgpu_compute_pipeline *pipeline, uint32_t index);

/* What a page records, and what comes back. */
struct webgpu_encoder *make_encoder(void);
struct webgpu_compute_pass *begin_pass(struct webgpu_encoder *encoder);
void set_pipeline(struct webgpu_compute_pass *pass, struct webgpu_compute_pipeline *pipeline);
void set_group(struct webgpu_compute_pass *pass, uint32_t index, struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
void dispatch(struct webgpu_compute_pass *pass, uint32_t x, uint32_t y);
void end_pass(struct webgpu_compute_pass *pass);
void copy_buffer(struct webgpu_encoder *encoder, struct webgpu_client_buffer *source, uint64_t source_offset, struct webgpu_client_buffer *target, uint64_t target_offset, uint64_t size);
void submit(struct webgpu_encoder *encoder);
unsigned done(enum webgpu_error *kind);
void expect_done(const char *what);
int read_buffer(struct webgpu_client_buffer *buffer, void *bytes);

#endif
