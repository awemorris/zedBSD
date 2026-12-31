/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the host test of WebGPU's device layer share: the check,
 * the allocator that can be made to fail, a session on the null backend and
 * the replies it has made.
 */

#ifndef BROWSER_WEBGPU_DEVICE_TEST_H
#define BROWSER_WEBGPU_DEVICE_TEST_H

#include "browser-webgpu-null.h"
#include "webgpu/buffer.h"
#include "webgpu/device.h"
#include "webgpu/format.h"
#include "webgpu/session.h"

#include <stddef.h>
#include <stdint.h>

/* The most replies a fixture keeps at once. */
#define TEST_REPLIES	256U

/* A session on the null backend, with the replies it has sent. */
struct test_fixture {
	struct null_state null;
	struct webgpu_session session;
	struct webgpu_reply replies[TEST_REPLIES];
	size_t reply_count;
};

/* The checks (browser-webgpu-device-host-test.c). */
void test_check(const char *label, int condition);

/* The allocator of the parts under test (same file): fail the countdown-th allocation, 0 for none. */
void *webgpu_test_malloc(size_t size);
void *webgpu_test_calloc(size_t count, size_t size);
void *webgpu_test_realloc(void *pointer, size_t size);
void test_allocation_fail(long countdown);
int test_allocation_pending(void);

/* The fixture (same file). */
void test_open(struct test_fixture *fixture);
void test_close(struct test_fixture *fixture);
void test_forget_replies(struct test_fixture *fixture);

/* The groups of checks. */
void test_device_cases(void);
void test_buffer_cases(void);
void test_client_cases(void);
void test_layout_cases(void);
void test_texture_cases(void);
void test_encoder_cases(void);
void test_module_cases(void);
void test_module_threads(void);
void test_copy_cases(void);
void test_group_cases(void);
void test_pipeline_cases(void);
void test_compute_cases(void);
void test_vertex_cases(void);
void test_render_cases(void);
void test_render_pass_cases(void);
void test_draw_cases(void);

#endif
