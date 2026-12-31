/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of WebGPU's device layer, linked without a GPU, a thread or
 * JavaScript: the parts it shares and the running of the groups of checks.
 *
 * The expected answers of every check are written by hand from the rules of
 * WebGPU, not taken from a run of the code.
 */

#include "browser-webgpu-device-test.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

static int test_reply(void *context, const struct webgpu_reply *reply);

int
main(
	int argc,
	char **argv)
{
	/* The thread sanitizer's run checks only the parts that use threads. */
	if (argc > 1 && strcmp(argv[1], "threads") == 0) {
		test_module_threads();
		if (failures != 0) {
			printf("browser-webgpu-device-host-test: FAIL (%d)\n", failures);
			return 1;
		}

		return 0;
	}

	/* Each group of checks in turn. */
	test_device_cases();
	test_buffer_cases();
	test_client_cases();
	test_layout_cases();
	test_texture_cases();
	test_encoder_cases();
	test_module_cases();
	test_copy_cases();
	test_group_cases();
	test_pipeline_cases();
	test_compute_cases();
	test_vertex_cases();
	test_render_cases();
	test_render_pass_cases();
	test_draw_cases();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("browser-webgpu-device-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-webgpu-device-host-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check that does not hold, and says which. */
void
test_check(
	const char *label,
	int condition)
{
	/* A check that holds is silent. */
	if (condition != 0)
		return;

	failures++;
	printf("failed: %s\n", label);
}

/* The allocator of the parts under test: fails the allocation the countdown reaches. */
void *
webgpu_test_malloc(
	size_t size)
{
	/* Fails the request when it is the chosen one. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return malloc(size);
}

/* The same for a zeroed allocation. */
void *
webgpu_test_calloc(
	size_t count,
	size_t size)
{
	/* Fails the request when it is the chosen one. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return calloc(count, size);
}

/* The same for a growth. */
void *
webgpu_test_realloc(
	void *pointer,
	size_t size)
{
	/* Fails the request when it is the chosen one. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return realloc(pointer, size);
}

/* Chooses the allocation that fails; 0 makes none fail. */
void
test_allocation_fail(
	long countdown)
{
	/* The next countdown-th request fails. */
	allocation_countdown = countdown;
}

/* Tells whether the chosen allocation has not been reached. */
int
test_allocation_pending(
	void)
{
	/* A countdown still above zero was never reached. */
	if (allocation_countdown > 0)
		return 1;

	/* It was reached, or none was chosen. */
	return 0;
}

/* Prepares a session whose adapter is a core one with block compression and a few limits above the defaults. */
void
test_open(
	struct test_fixture *fixture)
{
	/* Nothing is sent yet. */
	memset(fixture, 0, sizeof(*fixture));
	null_init(&fixture->null);
	webgpu_session_init(&fixture->session, &null_backend, &fixture->null, test_reply, fixture);

	/* The adapter of the checks. */
	fixture->session.features = WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC;
	fixture->session.limits.max_bind_groups = 8;
	fixture->session.limits.max_storage_buffers_per_shader_stage = 10;
	fixture->session.limits.max_storage_buffers_in_vertex_stage = 10;
	fixture->session.limits.max_storage_buffers_in_fragment_stage = 10;
	fixture->session.limits.min_uniform_buffer_offset_alignment = 64;
}

/* Ends a session and frees the replies kept. */
void
test_close(
	struct test_fixture *fixture)
{
	/* The replies own their text and data. */
	test_forget_replies(fixture);
	webgpu_session_release(&fixture->session);
}

/* Frees the replies kept so far. */
void
test_forget_replies(
	struct test_fixture *fixture)
{
	size_t index;

	/* Frees what each reply owns. */
	for (index = 0; index < fixture->reply_count; index++) {
		free(fixture->replies[index].text);
		free(fixture->replies[index].data);
	}

	fixture->reply_count = 0;
}

/* The reply function of the fixture: keeps the reply, or refuses it as a queue without memory would. */
static int
test_reply(
	void *context,
	const struct webgpu_reply *reply)
{
	struct test_fixture *fixture;
	void *probe;

	fixture = context;

	/* Keeping a reply takes an allocation, which can be the failing one. */
	probe = webgpu_test_malloc(1);
	if (probe == NULL)
		return ENOMEM;

	free(probe);
	if (fixture->reply_count == TEST_REPLIES)
		return ENOMEM;

	/* The text and the data are the fixture's now. */
	fixture->replies[fixture->reply_count] = *reply;
	fixture->reply_count++;

	/* Succeeded. */
	return 0;
}
