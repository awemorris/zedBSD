/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks on lavapipe of the VkRenderPasses of a run
 * (libbrowser/webgpu/run-target.c): the same way of the attachments gives the
 * same pass, each difference another, and the cache keeps no more than its most,
 * the one used longest ago going first.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/format.h"
#include "webgpu/run-internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The keys made past the most of the cache. */
#define KEYS_PAST	44U

static void key_base(struct webgpu_run_target *key);
static VkRenderPass pass_of(struct webgpu_run *run, const struct webgpu_run_target *key);
static void key_numbered(uint32_t number, struct webgpu_run_target *key);
static void test_keys(struct webgpu_run *run);
static void test_cache(struct webgpu_run *run);

/* Runs the checks of the render passes on a run of their own. */
void
run_render_checks(void)
{
	struct webgpu_run_options options;
	struct webgpu_run run;
	int error;

	memset(&options, 0, sizeof(options));
	options.origin = "https://render.example";
	memset(&run, 0, sizeof(run));
	error = webgpu_run_device_open(&options, &run);
	run_check(error == 0, "render: lavapipe opens");
	if (error != 0)
		return;

	test_keys(&run);
	test_cache(&run);
	webgpu_run_device_close(&run);
	run_check(run.passes == NULL && run.pass_count == 0U, "render: closing destroys every pass");
}

/* One multisampled color and depth-stencil, cleared and stored. */
static void
key_base(
	struct webgpu_run_target *key)
{
	memset(key, 0, sizeof(*key));
	key->targets.formats[0] = WEBGPU_FORMAT_RGBA8UNORM;
	key->targets.count = 1U;
	key->targets.depth = WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8;
	key->targets.samples = 4U;
	key->colors[0].load = VK_ATTACHMENT_LOAD_OP_CLEAR;
	key->colors[0].store = VK_ATTACHMENT_STORE_OP_STORE;
	key->colors[0].stencil_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	key->colors[0].stencil_store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	key->colors[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	key->colors[0].resolve_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	key->depth.load = VK_ATTACHMENT_LOAD_OP_CLEAR;
	key->depth.store = VK_ATTACHMENT_STORE_OP_STORE;
	key->depth.stencil_load = VK_ATTACHMENT_LOAD_OP_CLEAR;
	key->depth.stencil_store = VK_ATTACHMENT_STORE_OP_STORE;
	key->depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

/* The pass of a key; VK_NULL_HANDLE and a failed check when there is none. */
static VkRenderPass
pass_of(
	struct webgpu_run *run,
	const struct webgpu_run_target *key)
{
	VkRenderPass pass;
	int error;

	pass = VK_NULL_HANDLE;
	error = webgpu_run_target_pass(run, key, &pass);
	run_check(error == 0 && pass != VK_NULL_HANDLE, "render: a pass is made");

	return pass;
}

/* The same key gives the same pass; a key different in one place gives another. */
static void
test_keys(
	struct webgpu_run *run)
{
	struct webgpu_run_target key;
	struct webgpu_run_target changed;
	struct webgpu_target_layout targets;
	VkRenderPass base;
	VkRenderPass other;
	VkRenderPass again;
	VkRenderPass plain;
	uint32_t index;
	char what[64];

	key_base(&key);
	base = pass_of(run, &key);
	again = pass_of(run, &key);
	run_check(again == base, "render: the same key, the same pass");

	/* Each difference gives another pass. */
	for (index = 0U; index < 7U; index++) {
		key_base(&changed);
		switch (index) {
		case 0U:
			changed.targets.formats[0] = WEBGPU_FORMAT_BGRA8UNORM;
			break;
		case 1U:
			changed.targets.samples = 1U;
			break;
		case 2U:
			changed.colors[0].load = VK_ATTACHMENT_LOAD_OP_LOAD;
			break;
		case 3U:
			changed.colors[0].store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			break;
		case 4U:
			changed.depth.stencil_store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			break;
		case 5U:
			changed.colors[0].layout = VK_IMAGE_LAYOUT_GENERAL;
			break;
		default:
			changed.colors[0].resolved = 1U;
			break;
		}
		other = pass_of(run, &changed);
		(void)snprintf(what, sizeof(what), "render: difference %u gives another pass", (unsigned)index);
		run_check(other != base, what);
	}

	/* The one of a shape that loads and stores nothing, as pipelines are made with: its own, and stable. */
	memset(&targets, 0, sizeof(targets));
	targets.formats[1] = WEBGPU_FORMAT_RGBA8UNORM;
	targets.count = 2U;
	targets.depth = WEBGPU_FORMAT_DEPTH32FLOAT;
	targets.samples = 1U;
	webgpu_run_target_plain(&targets, &changed);
	plain = pass_of(run, &changed);
	webgpu_run_target_plain(&targets, &changed);
	again = pass_of(run, &changed);
	run_check(plain == again, "render: the plain pass of a shape is one");
	run_check(changed.colors[1].store == VK_ATTACHMENT_STORE_OP_DONT_CARE && changed.colors[0].layout == VK_IMAGE_LAYOUT_UNDEFINED, "render: only the places with a target are described");

	/* A depth-stencil alone, and a stencil8 alone. */
	memset(&targets, 0, sizeof(targets));
	targets.depth = WEBGPU_FORMAT_STENCIL8;
	targets.samples = 4U;
	webgpu_run_target_plain(&targets, &changed);
	(void)pass_of(run, &changed);
}

/* A key told from the others by the load and store of the color places. */
static void
key_numbered(
	uint32_t number,
	struct webgpu_run_target *key)
{
	uint32_t index;

	memset(key, 0, sizeof(*key));
	key->targets.count = WEBGPU_COLOR_TARGETS_MOST;
	key->targets.samples = 1U;
	for (index = 0U; index < WEBGPU_COLOR_TARGETS_MOST; index++) {
		key->targets.formats[index] = WEBGPU_FORMAT_R8UNORM;
		key->colors[index].load = VK_ATTACHMENT_LOAD_OP_LOAD;
		if ((number & (1U << index)) != 0U)
			key->colors[index].load = VK_ATTACHMENT_LOAD_OP_CLEAR;
		key->colors[index].store = VK_ATTACHMENT_STORE_OP_STORE;
		key->colors[index].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	}
	if ((number & (1U << WEBGPU_COLOR_TARGETS_MOST)) != 0U)
		key->colors[0].store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

/* Keys past the most: the cache stays at its most, the one used longest ago goes, the one used again stays. */
static void
test_cache(
	struct webgpu_run *run)
{
	static VkRenderPass passes[WEBGPU_RUN_PASSES_MOST + KEYS_PAST];
	struct webgpu_run_target key;
	VkCommandBuffer command;
	VkRenderPass again;
	uint32_t index;
	int error;

	/* The device of the keys' check is emptied so that the counts below are of these keys alone. */
	webgpu_run_targets_close(run);

	/* A batch is open while passes go, so that they wait for it. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "render: a batch records");

	for (index = 0U; index < WEBGPU_RUN_PASSES_MOST; index++) {
		key_numbered(index, &key);
		passes[index] = pass_of(run, &key);
	}
	run_check(run->pass_count == WEBGPU_RUN_PASSES_MOST, "render: the cache is full");

	/* The first, used again, outlives the second when one more comes. */
	key_numbered(0U, &key);
	(void)pass_of(run, &key);
	key_numbered(WEBGPU_RUN_PASSES_MOST, &key);
	passes[WEBGPU_RUN_PASSES_MOST] = pass_of(run, &key);
	run_check(run->pass_count == WEBGPU_RUN_PASSES_MOST, "render: the cache stays at its most");
	key_numbered(0U, &key);
	again = pass_of(run, &key);
	run_check(again == passes[0], "render: a pass used again is kept");
	key_numbered(1U, &key);
	again = pass_of(run, &key);
	run_check(again != passes[1], "render: the one used longest ago went");

	/* Many past the most. */
	for (index = WEBGPU_RUN_PASSES_MOST + 1U; index < WEBGPU_RUN_PASSES_MOST + KEYS_PAST; index++) {
		key_numbered(index, &key);
		passes[index] = pass_of(run, &key);
	}
	run_check(run->pass_count <= WEBGPU_RUN_PASSES_MOST, "render: never more than the most");

	error = webgpu_run_send(run);
	run_check(error == 0, "render: the batch is sent");
	error = webgpu_run_drain(run, 30000U);
	run_check(error == 0, "render: it ends");
}
