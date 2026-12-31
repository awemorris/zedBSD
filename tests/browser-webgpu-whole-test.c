/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU on the Vulkan of the machine that run many parts
 * together for a long time, each page its own run with its threads:
 *
 *  - an image uploaded, blurred by a compute pass into a storage texture,
 *    brought down into three more mip levels and read back, inside an error
 *    scope;
 *  - long random pages of buffers, textures, bind groups, writes, copies,
 *    dispatches, destroys and maps, compared with the CPU model of
 *    browser-webgpu-whole-model.c at every map and at the end;
 *  - the same pages with one command in ten given a wrong argument, where
 *    the run must not crash or leak and the page must hear of as many errors
 *    as the model says;
 *  - wrong pages with a lost GPU or a refused allocation put in at a random
 *    command, where only the outcome of the run matters;
 *  - eight runs at once, one for each thread, closed in any order.
 *
 * A failure names the seed and the command, and the same seed gives the same
 * commands again.
 */

#include "browser-webgpu-whole-test.h"

#include "webgpu/buffer.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/object.h"
#include "webgpu/run-internal.h"
#include "webgpu/session.h"
#include "base/os.h"
#include "webgpu/texture-object.h"
#include "webgpu/texture.h"

#include "userland/tests/browser-threads/threads-posix.h"

#include <vulkan/vulkan.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The seconds a reply may take before a check gives up. */
#define PATIENCE		120L

/* The shaders of a page. */
#define SHADER_ADD		0U
#define SHADER_COPY		1U
#define SHADER_STORE		2U
#define SHADER_LOAD		3U
#define SHADERS			4U

/* The bind groups a random page keeps. */
#define GROUPS			4U

/* The bytes between the rows of an encoder's copy, and in words. */
#define ROW_BYTES		256U
#define ROW_WORDS		64U

/* The most words of a staging mapping. */
#define UPLOAD_WORDS		64U

/* The seeds and commands of the long random pages, and of each thread of the eight. */
#define RANDOM_SEEDS		40U
#define RANDOM_COMMANDS		2000U
#define LOSS_SEEDS		12U
#define THREADS			8U
#define THREAD_SEEDS		20U
#define THREAD_COMMANDS		300U

/* The kinds of a random page: right, wrong, and wrong with a failure put in. */
#define MODE_RIGHT		0
#define MODE_WRONG		1
#define MODE_LOSS		2

/* The image of the blur: its side, its mip levels. */
#define IMAGE_SIDE		32U
#define IMAGE_LEVELS		4U

/* The most dispatches and writes the speed check times. */
#define SPEED_TIMES		10000U

/* A page: a run, its client and device, and what it has heard. */
struct page {
	struct webgpu_run *run;
	struct webgpu_client *client;
	struct webgpu_device *device;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	unsigned woken;
	unsigned long errors;
	unsigned long losses;
	char last_error[256];
	struct webgpu_compute_pipeline *pipelines[SHADERS];
	struct webgpu_module *modules[SHADERS];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
};

/* A bind group a random page keeps: what it binds, and what is wrong with it. */
struct kept_group {
	struct webgpu_group *handle;
	unsigned shader;
	unsigned source, target, texture;
	uint32_t level, layer;
	uint64_t generations[3];
	int invalid;
	int conflict;
};

/* A random page: the page, the model, its resources and the generator. */
struct play {
	struct page page;
	struct whole_model model;
	struct webgpu_client_buffer buffers[WHOLE_BUFFERS];
	int buffers_made[WHOLE_BUFFERS];
	struct webgpu_texture *textures[WHOLE_TEXTURES];
	uint64_t buffer_generations[WHOLE_BUFFERS];
	uint64_t texture_generations[WHOLE_TEXTURES];
	struct kept_group groups[GROUPS];
	struct webgpu_device *other;
	struct webgpu_client_buffer dead_buffer, invalid_buffer, foreign_buffer;
	struct webgpu_texture *dead_texture, *invalid_texture, *foreign_texture;
	uint64_t random;
	uint64_t seed;
	unsigned command;
	int mode;
	int undecided;
	int failed;
};

/* The shaders of a page, in the order of the SHADER_ numbers. */
static const char *const shaders[SHADERS] = {
	"@group(0) @binding(0) var<storage, read_write> v: array<u32>;\n"
	"@compute @workgroup_size(8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	if (id.x < arrayLength(&v)) { v[id.x] = v[id.x] + 7u; }\n"
	"}\n",
	"@group(0) @binding(0) var<storage, read> a: array<u32>;\n"
	"@group(0) @binding(1) var<storage, read_write> b: array<u32>;\n"
	"@compute @workgroup_size(8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	if (id.x < arrayLength(&a) && id.x < arrayLength(&b)) { b[id.x] = a[id.x]; }\n"
	"}\n",
	"@group(0) @binding(0) var<storage, read> a: array<u32>;\n"
	"@group(0) @binding(1) var t: texture_storage_2d<r32uint, write>;\n"
	"@compute @workgroup_size(4, 4) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	let size = textureDimensions(t);\n"
	"	if (id.x < size.x && id.y < size.y) {\n"
	"		textureStore(t, id.xy, vec4<u32>(a[(id.y * size.x + id.x) % arrayLength(&a)], 0u, 0u, 0u));\n"
	"	}\n"
	"}\n",
	"@group(0) @binding(0) var t: texture_2d<u32>;\n"
	"@group(0) @binding(1) var<storage, read_write> b: array<u32>;\n"
	"@compute @workgroup_size(8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	let size = textureDimensions(t);\n"
	"	if (id.x < size.x * size.y && id.x < arrayLength(&b)) {\n"
	"		b[id.x] = textureLoad(t, vec2<u32>(id.x % size.x, id.x / size.x), 0).x;\n"
	"	}\n"
	"}\n"
};

/* The blur of the image into a storage texture, and the average of four texels into the next level. */
static const char *const blur_shader =
	"@group(0) @binding(0) var source: texture_2d<f32>;\n"
	"@group(0) @binding(1) var target_: texture_storage_2d<rgba8unorm, write>;\n"
	"@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	let size = vec2<i32>(textureDimensions(source));\n"
	"	var total = vec4<f32>(0.0);\n"
	"	for (var y = -1; y <= 1; y++) {\n"
	"		for (var x = -1; x <= 1; x++) {\n"
	"			let at = clamp(vec2<i32>(id.xy) + vec2<i32>(x, y), vec2<i32>(0), size - 1);\n"
	"			total += textureLoad(source, vec2<u32>(at), 0);\n"
	"		}\n"
	"	}\n"
	"	textureStore(target_, id.xy, total / 9.0);\n"
	"}\n";
static const char *const mip_shader =
	"@group(0) @binding(0) var source: texture_2d<f32>;\n"
	"@group(0) @binding(1) var target_: texture_storage_2d<rgba8unorm, write>;\n"
	"@compute @workgroup_size(4, 4) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
	"	let size = textureDimensions(target_);\n"
	"	if (id.x < size.x && id.y < size.y) {\n"
	"		let at = id.xy * 2u;\n"
	"		let total = textureLoad(source, at, 0) + textureLoad(source, at + vec2<u32>(1u, 0u), 0)\n"
	"			+ textureLoad(source, at + vec2<u32>(0u, 1u), 0) + textureLoad(source, at + vec2<u32>(1u, 1u), 0);\n"
	"		textureStore(target_, id.xy, total / 4.0);\n"
	"	}\n"
	"}\n";

/* The seeds that once found a fault, run first. */
static const uint64_t kept_seeds[] = {
	1ULL
};

/* The checks that failed, and the failures put in place of Vulkan calls, read and written atomically. */
static int failures;
static int inject_submit;
static unsigned inject_allocations;

/* The calls the wrappers stand in front of, under the linker's names. */
VkResult __real_vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
VkResult __real_vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, VkDeviceMemory *memory);
VkResult __wrap_vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
VkResult __wrap_vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, VkDeviceMemory *memory);
int wb_os_processor_usable(unsigned *count);

static void check(int condition, const char *what);
static double seconds(void);
static void page_wake(void *context);
static int page_next(struct page *page, struct webgpu_event *event);
static int page_await(struct page *page, enum webgpu_reply_kind kind, uint64_t token, struct webgpu_event *taken);
static struct webgpu_device *page_device(struct page *page, uint64_t token);
static int page_open(struct page *page, const char *origin);
static void page_close(struct page *page);
static void page_put(struct page *page, enum webgpu_op op, const void *command, uint32_t size);
static void *page_object(enum webgpu_kind kind);
static void page_release(struct page *page, void *object);
static void page_shader(struct page *page, const char *source, struct webgpu_module **module, struct webgpu_compute_pipeline **pipeline);
static int page_done(struct page *page);
static void page_scope_push(struct page *page);
static uint64_t page_scope_pop(struct page *page);
static void page_buffer(struct page *page, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t token, uint64_t size, uint32_t usage, int mapped);
static void page_write(struct page *page, struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
static struct webgpu_texture *page_texture(struct page *page, struct webgpu_device *device, enum webgpu_format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t usage);
static void page_texture_destroy(struct page *page, struct webgpu_texture *texture);
static void page_write_texture(struct page *page, struct webgpu_texture *texture, uint32_t level, uint32_t x, uint32_t y, uint32_t z, const void *bytes, uint64_t size, uint32_t row_bytes, uint32_t width, uint32_t height);
static struct webgpu_view *page_view(struct page *page, struct webgpu_texture *texture, enum webgpu_format format, uint32_t level, uint32_t layer);
static struct webgpu_group *page_group(struct page *page, unsigned pipeline_shader, struct webgpu_compute_pipeline *pipeline, struct webgpu_object **resources, uint32_t count);
static struct webgpu_encoder *page_encoder(struct page *page);
static struct webgpu_compute_pass *page_pass(struct page *page);
static void page_end_pass(struct page *page);
static void page_dispatch(struct page *page, struct webgpu_compute_pipeline *pipeline, struct webgpu_group *group, uint32_t index, uint32_t x, uint32_t y);
static void page_submit(struct page *page, unsigned listed, unsigned times);
static void page_copy_buffer(struct page *page, struct webgpu_buffer *source, uint64_t source_offset, struct webgpu_buffer *target, uint64_t target_offset, uint64_t size);
static void page_clear(struct page *page, struct webgpu_buffer *target, uint64_t offset, uint64_t size);
static void page_copy_texel(struct page *page, enum webgpu_op op, struct webgpu_buffer *buffer, uint64_t offset, uint32_t row_bytes, uint32_t rows, struct webgpu_texture *texture, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height);
static void page_copy_texture(struct page *page, struct webgpu_texture *source, uint32_t source_level, uint32_t source_x, uint32_t source_y, uint32_t source_z, struct webgpu_texture *target, uint32_t target_level, uint32_t target_x, uint32_t target_y, uint32_t target_z, uint32_t width, uint32_t height);
static const uint8_t *page_map(struct page *page, struct webgpu_client_buffer *buffer);
static void page_unmap(struct page *page, struct webgpu_client_buffer *buffer);
static void ignore_abort(void *context, uint64_t promise);
static void ignore_detach(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
static uint32_t roll(struct play *play, uint32_t limit);
static void play_fail(struct play *play, const char *what);
static void play_flush(struct play *play, unsigned listed, unsigned times);
static void play_end_pass(struct play *play);
static int play_pick_buffer(struct play *play, unsigned *slot);
static int play_pick_texture(struct play *play, unsigned *slot);
static void command_buffer(struct play *play, int wrong);
static void command_destroy_buffer(struct play *play, int wrong);
static void command_texture(struct play *play, int wrong);
static void command_destroy_texture(struct play *play, int wrong);
static void command_write(struct play *play, int wrong);
static void command_write_texture(struct play *play, int wrong);
static void command_upload(struct play *play);
static void command_copy_buffer(struct play *play, int wrong);
static void command_clear(struct play *play, int wrong);
static void command_copy_texel(struct play *play, enum webgpu_op op, int wrong);
static void command_copy_texture(struct play *play, int wrong);
static void command_group(struct play *play, int wrong);
static void command_dispatch(struct play *play, int wrong);
static int group_current(const struct play *play, const struct kept_group *group);
static void group_generations(const struct play *play, const struct kept_group *group, uint64_t *generations);
static void compare_buffer(struct play *play, unsigned slot);
static void compare_texture(struct play *play, unsigned slot, uint32_t level, uint32_t layer);
static void compare_errors(struct play *play);
static void command_map(struct play *play);
static void play_bad_objects(struct play *play);
static void play_inject(struct play *play);
static void play_command(struct play *play);
static void play_close(struct play *play);
static int play_seed(uint64_t seed, unsigned commands, int mode, const char *origin);
static void test_vertical(void);
static void blur_model(const uint8_t *source, uint8_t *target);
static void mip_model(const uint8_t *source, uint8_t *target, uint32_t side);
static unsigned texel_off(const uint8_t *got, const uint8_t *wanted, size_t size);
static void test_random(uint64_t first, uint32_t count, int mode);
static void *thread_main(void *context);
static void test_threads(void);
static void test_speed(void);
static int provoke(void);

/* The callbacks of the unmaps. */
static const struct webgpu_client_unmapping unmapping = {
	ignore_abort,
	ignore_detach,
	NULL
};

/* Runs every check, or with --seed N the random pages of that seed. */
int
main(
	int argc,
	char **argv)
{
	uint64_t seed;
	uint64_t first;
	unsigned kept;
	int named;
	int differs;
	int provoked;
	int error;
	char *end;

	/* One mistake on purpose, for the script to see the layer. */
	differs = 1;
	if (argc > 1)
		differs = strcmp(argv[1], "--provoke");
	if (differs == 0) {
		provoked = provoke();
		return provoked;
	}

	/* The engine's locks. */
	error = browser_threads_set(browser_threads_posix());
	check(error == 0, "the threads are given");

	/* A seed named on the command line runs only its random pages. */
	seed = 0U;
	if (argc == 3) {
		named = strcmp(argv[1], "--seed");
		if (named == 0)
			seed = strtoull(argv[2], &end, 10);
	}

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (seed != 0U) {
		test_random(seed, 1U, MODE_RIGHT);
		test_random(seed, 1U, MODE_WRONG);
		test_random(seed, 1U, MODE_LOSS);
	} else {
		/* The kept seeds first, then the seeds of this run, from the day's or the given start. */
		for (kept = 0U; kept < sizeof(kept_seeds) / sizeof(kept_seeds[0]); kept++) {
			test_random(kept_seeds[kept], 1U, MODE_RIGHT);
			test_random(kept_seeds[kept], 1U, MODE_WRONG);
		}

		first = 1000U;
		if (argc == 3) {
			named = strcmp(argv[1], "--first");
			if (named == 0)
				first = strtoull(argv[2], &end, 10);
		}

		printf("seeds from %llu\n", (unsigned long long)first);
		test_vertical();
		test_random(first, RANDOM_SEEDS, MODE_RIGHT);
		test_random(first, RANDOM_SEEDS, MODE_WRONG);
		test_random(first, LOSS_SEEDS, MODE_LOSS);
		test_threads();
		test_speed();
	}

	webgpu_run_collect(1);

	/* Reports the outcome. */
	if (failures != 0) {
		printf("browser-webgpu-whole-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-webgpu-whole-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* vkQueueSubmit, giving once the result put in its place. */
VkResult
__wrap_vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	int result;
	VkResult real;

	result = __atomic_exchange_n(&inject_submit, (int)VK_SUCCESS, __ATOMIC_SEQ_CST);
	if (result != (int)VK_SUCCESS)
		return (VkResult)result;
	real = __real_vkQueueSubmit(queue, count, submits, fence);

	return real;
}

/* vkAllocateMemory, refused for want of memory while inject_allocations is left. */
VkResult
__wrap_vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *memory)
{
	unsigned left;
	VkResult real;

	left = __atomic_load_n(&inject_allocations, __ATOMIC_SEQ_CST);
	if (left > 0U) {
		__atomic_sub_fetch(&inject_allocations, 1U, __ATOMIC_SEQ_CST);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	real = __real_vkAllocateMemory(device, info, allocator, memory);

	return real;
}

/* The processors the parse threads of the modules are made for. */
int
wb_os_processor_usable(
	unsigned *count)
{
	*count = 2;
	return 0;
}

/* Counts a check that did not hold, and names it. */
static void
check(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;
	printf("FAIL: %s\n", what);
	__atomic_add_fetch(&failures, 1, __ATOMIC_SEQ_CST);
}

/* The seconds of a clock that only goes on. */
static double
seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/* Counts a wake and lets the page's thread go on. */
static void
page_wake(
	void *context)
{
	struct page *page;

	page = context;
	pthread_mutex_lock(&page->lock);
	page->woken++;
	pthread_cond_broadcast(&page->cond);
	pthread_mutex_unlock(&page->lock);
}

/* Takes the next event, waiting for wakes; 0 when none comes. */
static int
page_next(
	struct page *page,
	struct webgpu_event *event)
{
	struct timespec until;
	unsigned seen;
	int given;
	int late;

	for (;;) {
		/* The count is read first, so that no wake is missed. */
		pthread_mutex_lock(&page->lock);
		seen = page->woken;
		pthread_mutex_unlock(&page->lock);
		webgpu_run_replies(page->run);
		given = webgpu_client_take(page->client, event);
		if (given != 0)
			return 1;

		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += PATIENCE;
		late = 0;
		pthread_mutex_lock(&page->lock);
		while (page->woken == seen && late == 0)
			late = pthread_cond_timedwait(&page->cond, &page->lock, &until);
		pthread_mutex_unlock(&page->lock);
		if (late != 0)
			return 0;
	}
}

/*
 * Waits for the event of a kind and a token, counting the errors and losses
 * that come before it; the event is the caller's, with its text and data.
 */
static int
page_await(
	struct page *page,
	enum webgpu_reply_kind kind,
	uint64_t token,
	struct webgpu_event *taken)
{
	int given;

	webgpu_client_flush(page->client);
	for (;;) {
		given = page_next(page, taken);
		if (given == 0) {
			check(0, "a reply comes");
			return 0;
		}

		if (taken->kind == WEBGPU_REPLY_ERROR) {
			page->errors++;
			(void)snprintf(page->last_error, sizeof(page->last_error), "%s", taken->text != NULL ? taken->text : "");
		}

		if (taken->kind == WEBGPU_REPLY_LOST)
			page->losses++;
		if (taken->kind == kind && taken->token == token)
			return 1;
		free(taken->text);
		free(taken->data);
	}
}

/* Asks for a device and waits for it. */
static struct webgpu_device *
page_device(
	struct page *page,
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_event event;
	uint64_t promise;
	int answered;
	int given;

	device = page_object(WEBGPU_KIND_DEVICE);
	memset(&descriptor, 0, sizeof(descriptor));
	promise = 0;
	answered = webgpu_client_request_device(page->client, device, token, &descriptor, &promise);
	given = page_await(page, WEBGPU_REPLY_DEVICE, promise, &event);
	check(answered == 0 && given != 0 && event.error == WEBGPU_ERROR_NONE, "a device opens");
	if (given != 0) {
		free(event.text);
		free(event.data);
	}

	return device;
}

/* Opens a run for a site, forced so that any GPU serves, and its device and shaders. */
static int
page_open(
	struct page *page,
	const char *origin)
{
	struct webgpu_run_options options;
	struct webgpu_command_adapter command;
	struct webgpu_event event;
	unsigned shader;
	int given;
	int error;

	memset(page, 0, sizeof(*page));
	pthread_mutex_init(&page->lock, NULL);
	pthread_cond_init(&page->cond, NULL);
	memset(&options, 0, sizeof(options));
	options.origin = origin;
	options.force = 1;
	error = webgpu_run_open(&options, page_wake, page, &page->run);
	check(error == 0, "a run opens");
	if (error != 0)
		return 0;

	page->client = webgpu_run_client(page->run);
	memset(&command, 0, sizeof(command));
	command.promise = webgpu_client_promise(page->client, WEBGPU_REPLY_ADAPTER);
	page_put(page, WEBGPU_OP_ADAPTER, &command, sizeof(command));
	given = page_await(page, WEBGPU_REPLY_ADAPTER, command.promise, &event);
	check(given != 0 && event.error == WEBGPU_ERROR_NONE, "the adapter answers");
	if (given != 0) {
		free(event.text);
		free(event.data);
	}

	page->device = page_device(page, 7U);
	for (shader = 0U; shader < SHADERS; shader++)
		page_shader(page, shaders[shader], &page->modules[shader], &page->pipelines[shader]);

	return 1;
}

/* Lets the shaders and the device go, closes the run and waits until its threads are gone. */
static void
page_close(
	struct page *page)
{
	unsigned shader;

	for (shader = 0U; shader < SHADERS; shader++) {
		page_release(page, page->pipelines[shader]);
		page_release(page, page->modules[shader]);
	}
	page_release(page, page->device);
	webgpu_run_close(page->run);
	webgpu_run_collect(1);
	pthread_mutex_destroy(&page->lock);
	pthread_cond_destroy(&page->cond);
}

/* Puts a command with no tail. */
static void
page_put(
	struct page *page,
	enum webgpu_op op,
	const void *command,
	uint32_t size)
{
	webgpu_client_put(page->client, op, command, size, NULL, 0);
}

/* A new handle of a kind. */
static void *
page_object(
	enum webgpu_kind kind)
{
	struct webgpu_object *object;

	object = webgpu_object_make(kind);
	if (object == NULL)
		abort();

	return object;
}

/* Lets the page's hold of a handle go. */
static void
page_release(
	struct page *page,
	void *object)
{
	struct webgpu_command_release command;

	memset(&command, 0, sizeof(command));
	command.object = object;
	page_put(page, WEBGPU_OP_RELEASE, &command, sizeof(command));
}

/* A module of a source and a compute pipeline of it with an "auto" layout. */
static void
page_shader(
	struct page *page,
	const char *source,
	struct webgpu_module **module,
	struct webgpu_compute_pipeline **pipeline)
{
	struct webgpu_stage_descriptor stage;
	char *copy;
	size_t length;
	int error;

	length = strlen(source);
	copy = malloc(length + 1U);
	if (copy == NULL)
		abort();
	memcpy(copy, source, length + 1U);
	*module = page_object(WEBGPU_KIND_MODULE);
	error = webgpu_client_module_create(page->client, *module, page->device, copy, length, "shader");
	check(error == 0, "a module is asked for");

	memset(&stage, 0, sizeof(stage));
	stage.module = *module;
	stage.text = "";
	*pipeline = page_object(WEBGPU_KIND_COMPUTE_PIPELINE);
	error = webgpu_client_compute_pipeline_create(page->client, *pipeline, page->device, NULL, &stage, "pipeline", NULL);
	check(error == 0, "a pipeline is asked for");
}

/* onSubmittedWorkDone, waited for. */
static int
page_done(
	struct page *page)
{
	struct webgpu_command_promise command;
	struct webgpu_event event;
	int given;

	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.promise = webgpu_client_promise(page->client, WEBGPU_REPLY_DONE);
	page_put(page, WEBGPU_OP_QUEUE_DONE, &command, sizeof(command));
	given = page_await(page, WEBGPU_REPLY_DONE, command.promise, &event);
	if (given != 0) {
		free(event.text);
		free(event.data);
	}

	return given;
}

/* pushErrorScope of validation errors. */
static void
page_scope_push(
	struct page *page)
{
	struct webgpu_command_errors_push command;

	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.filter = WEBGPU_ERROR_VALIDATION;
	page_put(page, WEBGPU_OP_ERRORS_PUSH, &command, sizeof(command));
}

/* popErrorScope; returns the promise. */
static uint64_t
page_scope_pop(
	struct page *page)
{
	struct webgpu_command_promise command;

	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.promise = webgpu_client_promise(page->client, WEBGPU_REPLY_SCOPE);
	page_put(page, WEBGPU_OP_ERRORS_POP, &command, sizeof(command));

	return command.promise;
}

/* createBuffer on a device, mappedAtCreation when mapped. */
static void
page_buffer(
	struct page *page,
	struct webgpu_client_buffer *buffer,
	struct webgpu_device *device,
	uint64_t token,
	uint64_t size,
	uint32_t usage,
	int mapped)
{
	struct webgpu_buffer_descriptor descriptor;
	int error;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	descriptor.mapped = (uint8_t)mapped;
	error = webgpu_client_buffer_create(page->client, buffer, page_object(WEBGPU_KIND_BUFFER), device, token, &descriptor);
	check(error == 0, "a buffer is asked for");
}

/* writeBuffer of a copy of some bytes, which the command takes over. */
static void
page_write(
	struct page *page,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_command_write_buffer command;
	uint8_t *copy;

	copy = malloc((size_t)size);
	if (copy == NULL)
		abort();
	memcpy(copy, bytes, (size_t)size);
	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.buffer = buffer;
	command.offset = offset;
	command.data.bytes = copy;
	command.data.size = size;
	page_put(page, WEBGPU_OP_WRITE_BUFFER, &command, sizeof(command));
}

/* createTexture of two dimensions with one sample. */
static struct webgpu_texture *
page_texture(
	struct page *page,
	struct webgpu_device *device,
	enum webgpu_format format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t levels,
	uint32_t usage)
{
	struct webgpu_command_texture command;

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.texture = page_object(WEBGPU_KIND_TEXTURE);
	command.descriptor.shape.size.width = width;
	command.descriptor.shape.size.height = height;
	command.descriptor.shape.size.layers = layers;
	command.descriptor.shape.levels = levels;
	command.descriptor.shape.samples = 1U;
	command.descriptor.shape.usage = usage;
	command.descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	command.descriptor.shape.format = format;
	page_put(page, WEBGPU_OP_TEXTURE, &command, sizeof(command));

	return command.texture;
}

/* GPUTexture.destroy. */
static void
page_texture_destroy(
	struct page *page,
	struct webgpu_texture *texture)
{
	struct webgpu_command_texture_destroy command;

	memset(&command, 0, sizeof(command));
	command.texture = texture;
	page_put(page, WEBGPU_OP_TEXTURE_DESTROY, &command, sizeof(command));
}

/* writeTexture of one layer's rectangle. */
static void
page_write_texture(
	struct page *page,
	struct webgpu_texture *texture,
	uint32_t level,
	uint32_t x,
	uint32_t y,
	uint32_t z,
	const void *bytes,
	uint64_t size,
	uint32_t row_bytes,
	uint32_t width,
	uint32_t height)
{
	struct webgpu_command_write_texture command;
	uint8_t *copy;

	copy = malloc((size_t)size);
	if (copy == NULL)
		abort();
	memcpy(copy, bytes, (size_t)size);
	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.write.target.texture = texture;
	command.write.target.level = level;
	command.write.target.origin.width = x;
	command.write.target.origin.height = y;
	command.write.target.origin.layers = z;
	command.write.layout.row_bytes = row_bytes;
	command.write.layout.rows = height;
	command.write.size.width = width;
	command.write.size.height = height;
	command.write.size.layers = 1U;
	command.data.bytes = copy;
	command.data.size = size;
	page_put(page, WEBGPU_OP_WRITE_TEXTURE, &command, sizeof(command));
}

/* createView of one level and one layer. */
static struct webgpu_view *
page_view(
	struct page *page,
	struct webgpu_texture *texture,
	enum webgpu_format format,
	uint32_t level,
	uint32_t layer)
{
	struct webgpu_command_view command;

	memset(&command, 0, sizeof(command));
	command.texture = texture;
	command.view = page_object(WEBGPU_KIND_VIEW);
	command.descriptor.shape.format = format;
	command.descriptor.shape.dimension = WEBGPU_VIEW_2D;
	command.descriptor.shape.base_level = level;
	command.descriptor.shape.levels = 1U;
	command.descriptor.shape.base_layer = layer;
	command.descriptor.shape.layers = 1U;
	page_put(page, WEBGPU_OP_VIEW, &command, sizeof(command));

	return command.view;
}

/* createBindGroup with a pipeline's layout 0; the page keeps only the group. */
static struct webgpu_group *
page_group(
	struct page *page,
	unsigned pipeline_shader,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_object **resources,
	uint32_t count)
{
	struct webgpu_command_group command;
	struct webgpu_binding_value values[2];
	struct webgpu_group_layout *layout;
	struct webgpu_tail tail;
	uint32_t binding;
	int error;

	(void)pipeline_shader;
	layout = page_object(WEBGPU_KIND_GROUP_LAYOUT);
	error = webgpu_client_pipeline_group_layout(page->client, (struct webgpu_object *)pipeline, 0U, layout);
	check(error == 0, "a layout of a pipeline is asked for");

	memset(values, 0, sizeof(values));
	for (binding = 0U; binding < count; binding++) {
		values[binding].binding = binding;
		values[binding].resource = resources[binding];
		values[binding].size = UINT64_MAX;
	}

	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.layout = layout;
	command.group = page_object(WEBGPU_KIND_GROUP);
	command.count = count;
	tail.bytes = values;
	tail.size = count * sizeof(values[0]);
	tail.place = (uint32_t)offsetof(struct webgpu_command_group, values);
	webgpu_client_put(page->client, WEBGPU_OP_GROUP, &command, sizeof(command), &tail, 1);
	page_release(page, layout);

	return command.group;
}

/* The open encoder, made when there is none. */
static struct webgpu_encoder *
page_encoder(
	struct page *page)
{
	struct webgpu_command_encoder command;

	if (page->encoder != NULL)
		return page->encoder;
	memset(&command, 0, sizeof(command));
	command.device = page->device;
	command.encoder = page_object(WEBGPU_KIND_ENCODER);
	page_put(page, WEBGPU_OP_ENCODER, &command, sizeof(command));
	page->encoder = command.encoder;

	return page->encoder;
}

/* The open compute pass, begun when there is none. */
static struct webgpu_compute_pass *
page_pass(
	struct page *page)
{
	struct webgpu_command_compute_pass command;

	if (page->pass != NULL)
		return page->pass;
	memset(&command, 0, sizeof(command));
	command.encoder = page_encoder(page);
	command.pass = page_object(WEBGPU_KIND_COMPUTE_PASS);
	page_put(page, WEBGPU_OP_COMPUTE_PASS, &command, sizeof(command));
	page->pass = command.pass;

	return page->pass;
}

/* Ends the open pass, if there is one. */
static void
page_end_pass(
	struct page *page)
{
	struct webgpu_command_compute_end command;

	if (page->pass == NULL)
		return;
	memset(&command, 0, sizeof(command));
	command.pass = page->pass;
	page_put(page, WEBGPU_OP_COMPUTE_END, &command, sizeof(command));
	page_release(page, page->pass);
	page->pass = NULL;
}

/* setPipeline, setBindGroup at a slot and dispatchWorkgroups in the open pass. */
static void
page_dispatch(
	struct page *page,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_group *group,
	uint32_t index,
	uint32_t x,
	uint32_t y)
{
	struct webgpu_command_compute_pipeline_set set;
	struct webgpu_command_compute_group bind;
	struct webgpu_command_dispatch dispatch;

	memset(&set, 0, sizeof(set));
	set.pass = page_pass(page);
	set.pipeline = pipeline;
	page_put(page, WEBGPU_OP_COMPUTE_SET_PIPELINE, &set, sizeof(set));

	memset(&bind, 0, sizeof(bind));
	bind.pass = set.pass;
	bind.group = group;
	bind.index = index;
	page_put(page, WEBGPU_OP_COMPUTE_SET_GROUP, &bind, sizeof(bind));

	memset(&dispatch, 0, sizeof(dispatch));
	dispatch.pass = set.pass;
	dispatch.count[0] = x;
	dispatch.count[1] = y;
	dispatch.count[2] = 1U;
	page_put(page, WEBGPU_OP_DISPATCH, &dispatch, sizeof(dispatch));
}

/*
 * Finishes the open encoder and submits its command buffer, listed `listed`
 * times in the submit, `times` submits; nothing is done without an encoder.
 */
static void
page_submit(
	struct page *page,
	unsigned listed,
	unsigned times)
{
	struct webgpu_command_finish finish;
	struct webgpu_command_submit command;
	struct webgpu_commands *commands[2];
	struct webgpu_tail tail;
	unsigned time;

	if (page->encoder == NULL)
		return;
	page_end_pass(page);
	memset(&finish, 0, sizeof(finish));
	finish.encoder = page->encoder;
	finish.commands = page_object(WEBGPU_KIND_COMMANDS);
	page_put(page, WEBGPU_OP_ENCODER_FINISH, &finish, sizeof(finish));

	commands[0] = finish.commands;
	commands[1] = finish.commands;
	for (time = 0U; time < times; time++) {
		memset(&command, 0, sizeof(command));
		command.device = page->device;
		command.count = listed;
		tail.bytes = commands;
		tail.size = listed * sizeof(commands[0]);
		tail.place = (uint32_t)offsetof(struct webgpu_command_submit, commands);
		webgpu_client_put(page->client, WEBGPU_OP_SUBMIT, &command, sizeof(command), &tail, 1);
	}

	page_release(page, finish.commands);
	page_release(page, page->encoder);
	page->encoder = NULL;
}

/* copyBufferToBuffer. */
static void
page_copy_buffer(
	struct page *page,
	struct webgpu_buffer *source,
	uint64_t source_offset,
	struct webgpu_buffer *target,
	uint64_t target_offset,
	uint64_t size)
{
	struct webgpu_command_copy_buffer command;

	page_end_pass(page);
	memset(&command, 0, sizeof(command));
	command.encoder = page_encoder(page);
	command.source = source;
	command.source_offset = source_offset;
	command.target = target;
	command.target_offset = target_offset;
	command.size = size;
	command.has_size = 1U;
	page_put(page, WEBGPU_OP_COPY_BUFFER, &command, sizeof(command));
}

/* clearBuffer. */
static void
page_clear(
	struct page *page,
	struct webgpu_buffer *target,
	uint64_t offset,
	uint64_t size)
{
	struct webgpu_command_clear_buffer command;

	page_end_pass(page);
	memset(&command, 0, sizeof(command));
	command.encoder = page_encoder(page);
	command.target = target;
	command.offset = offset;
	command.size = size;
	command.has_size = 1U;
	page_put(page, WEBGPU_OP_CLEAR_BUFFER, &command, sizeof(command));
}

/* copyBufferToTexture and copyTextureToBuffer of one layer's rectangle. */
static void
page_copy_texel(
	struct page *page,
	enum webgpu_op op,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint32_t row_bytes,
	uint32_t rows,
	struct webgpu_texture *texture,
	uint32_t level,
	uint32_t x,
	uint32_t y,
	uint32_t z,
	uint32_t width,
	uint32_t height)
{
	struct webgpu_command_copy_texel command;

	page_end_pass(page);
	memset(&command, 0, sizeof(command));
	command.encoder = page_encoder(page);
	command.buffer.buffer = buffer;
	command.buffer.layout.offset = offset;
	command.buffer.layout.row_bytes = row_bytes;
	command.buffer.layout.rows = rows;
	command.texture.texture = texture;
	command.texture.level = level;
	command.texture.origin.width = x;
	command.texture.origin.height = y;
	command.texture.origin.layers = z;
	command.size.width = width;
	command.size.height = height;
	command.size.layers = 1U;
	page_put(page, op, &command, sizeof(command));
}

/* copyTextureToTexture of one layer's rectangle. */
static void
page_copy_texture(
	struct page *page,
	struct webgpu_texture *source,
	uint32_t source_level,
	uint32_t source_x,
	uint32_t source_y,
	uint32_t source_z,
	struct webgpu_texture *target,
	uint32_t target_level,
	uint32_t target_x,
	uint32_t target_y,
	uint32_t target_z,
	uint32_t width,
	uint32_t height)
{
	struct webgpu_command_copy_texture command;

	page_end_pass(page);
	memset(&command, 0, sizeof(command));
	command.encoder = page_encoder(page);
	command.source.texture = source;
	command.source.level = source_level;
	command.source.origin.width = source_x;
	command.source.origin.height = source_y;
	command.source.origin.layers = source_z;
	command.target.texture = target;
	command.target.level = target_level;
	command.target.origin.width = target_x;
	command.target.origin.height = target_y;
	command.target.origin.layers = target_z;
	command.size.width = width;
	command.size.height = height;
	command.size.layers = 1U;
	page_put(page, WEBGPU_OP_COPY_TEXTURE, &command, sizeof(command));
}

/* mapAsync for reading, waited for; NULL when it fails. */
static const uint8_t *
page_map(
	struct page *page,
	struct webgpu_client_buffer *buffer)
{
	struct webgpu_event event;
	uint64_t promise;
	uint64_t length;
	void *address;
	int error;
	int given;
	int mapped;

	promise = 0;
	error = webgpu_client_buffer_map(page->client, buffer, WEBGPU_MAP_READ, 0, 0, 0, &promise);
	check(error == 0, "a map is asked for");
	given = page_await(page, WEBGPU_REPLY_MAPPED, promise, &event);
	if (given == 0)
		return NULL;
	free(event.text);
	free(event.data);
	if (event.error != WEBGPU_ERROR_NONE)
		return NULL;

	address = NULL;
	length = 0;
	mapped = webgpu_client_buffer_range(page->client, buffer, 0, 0, 0, &address, &length);
	check(mapped == 0 && length == buffer->size, "the whole mapping is given");

	return address;
}

/* unmap. */
static void
page_unmap(
	struct page *page,
	struct webgpu_client_buffer *buffer)
{
	webgpu_client_buffer_unmap(page->client, buffer, &unmapping);
}

/* A cancelled map is not looked at here. */
static void
ignore_abort(
	void *context,
	uint64_t promise)
{
	(void)context;
	(void)promise;
}

/* A detached range is not looked at here. */
static void
ignore_detach(
	void *context,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *address)
{
	(void)context;
	(void)buffer;
	(void)offset;
	(void)size;
	(void)address;
}

/* A number below limit from the page's generator. */
static uint32_t
roll(
	struct play *play,
	uint32_t limit)
{
	uint32_t number;

	number = whole_random(&play->random, limit);

	return number;
}

/* Reports a random page's failure with its seed and command, once per page. */
static void
play_fail(
	struct play *play,
	const char *what)
{
	if (play->failed != 0)
		return;
	play->failed = 1;
	printf("FAIL: seed %llu command %u (mode %d): %s; last error: %s\n", (unsigned long long)play->seed, play->command, play->mode, what, play->page.last_error);
	__atomic_add_fetch(&failures, 1, __ATOMIC_SEQ_CST);
}

/* Submits the open encoder and does the same to the model. */
static void
play_flush(
	struct play *play,
	unsigned listed,
	unsigned times)
{
	unsigned extra;

	if (play->page.encoder == NULL)
		return;
	page_submit(&play->page, listed, times);

	/* A command buffer listed twice does not run, and one submitted again raises one more error. */
	if (listed == 2U) {
		play->model.errors += 1U;
		if (play->model.poisoned != 0)
			play->model.errors += 1U;
		whole_model_drop(&play->model);
		return;
	}

	extra = times - 1U;
	whole_model_submit(&play->model);
	play->model.errors += extra;
}

/* Ends the open pass before a command that is not of a pass. */
static void
play_end_pass(
	struct play *play)
{
	page_end_pass(&play->page);
}

/* A live buffer's slot, 0 when there is none. */
static int
play_pick_buffer(
	struct play *play,
	unsigned *slot)
{
	unsigned first;
	unsigned index;
	unsigned at;

	first = roll(play, WHOLE_BUFFERS);
	for (index = 0U; index < WHOLE_BUFFERS; index++) {
		at = (first + index) % WHOLE_BUFFERS;
		if (play->model.buffers[at].alive != 0) {
			*slot = at;
			return 1;
		}
	}

	return 0;
}

/* A live texture's slot, 0 when there is none. */
static int
play_pick_texture(
	struct play *play,
	unsigned *slot)
{
	unsigned first;
	unsigned index;
	unsigned at;

	first = roll(play, WHOLE_TEXTURES);
	for (index = 0U; index < WHOLE_TEXTURES; index++) {
		at = (first + index) % WHOLE_TEXTURES;
		if (play->model.textures[at].alive != 0) {
			*slot = at;
			return 1;
		}
	}

	return 0;
}

/* createBuffer in a slot, letting the old one go; a wrong one is refused and kept nowhere. */
static void
command_buffer(
	struct play *play,
	int wrong)
{
	struct webgpu_client_buffer refused;
	struct page *page;
	uint64_t size;
	uint32_t usage;
	uint32_t words;
	uint32_t choice;
	unsigned slot;

	page = &play->page;
	usage = WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_STORAGE;
	if (wrong != 0) {
		choice = roll(play, 3U);
		size = 64U;
		if (choice == 0U)
			usage = 0U;
		if (choice == 1U)
			size = 1ULL << 53;
		if (choice == 2U)
			usage = WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_STORAGE;
		page_buffer(page, &refused, page->device, 7U, size, usage, 0);
		webgpu_client_buffer_release(page->client, &refused);
		play->model.errors++;
		return;
	}

	/* The old buffer goes after the commands that use it are submitted. */
	slot = roll(play, WHOLE_BUFFERS);
	if (play->buffers_made[slot] != 0) {
		play_flush(play, 1U, 1U);
		webgpu_client_buffer_destroy(page->client, &play->buffers[slot], &unmapping);
		webgpu_client_buffer_release(page->client, &play->buffers[slot]);
		play->buffer_generations[slot]++;
	}

	words = 1U + roll(play, WHOLE_WORDS);
	page_buffer(page, &play->buffers[slot], page->device, 7U, (uint64_t)words * 4U, usage, 0);
	play->buffers_made[slot] = 1;
	play->buffer_generations[slot]++;
	whole_model_buffer(&play->model, slot, words);
}

/* GPUBuffer.destroy; a wrong one destroys a buffer the open encoder still uses. */
static void
command_destroy_buffer(
	struct play *play,
	int wrong)
{
	const struct whole_op *op;
	struct page *page;
	unsigned slot;
	unsigned index;
	int found;

	found = play_pick_buffer(play, &slot);
	if (!found)
		return;
	page = &play->page;
	if (wrong == 0)
		play_flush(play, 1U, 1U);

	/* The open encoder's submit is refused when it uses the buffer. */
	for (index = 0U; index < play->model.op_count; index++) {
		op = &play->model.ops[index];
		if ((op->kind == WHOLE_COPY_BUFFER && (op->source == slot || op->target == slot)) ||
		    (op->kind == WHOLE_CLEAR && op->target == slot) ||
		    (op->kind == WHOLE_BUFFER_TEXTURE && op->source == slot) ||
		    (op->kind == WHOLE_TEXTURE_BUFFER && op->target == slot) ||
		    (op->kind == WHOLE_ADD && op->target == slot) ||
		    (op->kind == WHOLE_COPY && (op->source == slot || op->target == slot)) ||
		    (op->kind == WHOLE_STORE && op->source == slot) ||
		    (op->kind == WHOLE_LOAD && op->target == slot))
			play->model.refused = 1;
	}

	webgpu_client_buffer_destroy(page->client, &play->buffers[slot], &unmapping);
	play->model.buffers[slot].alive = 0;
	play->buffer_generations[slot]++;
}

/* createTexture in a slot, letting the old one go; a wrong one is refused and kept nowhere. */
static void
command_texture(
	struct play *play,
	int wrong)
{
	struct webgpu_texture *texture;
	struct page *page;
	uint32_t usage;
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t levels;
	uint32_t most;
	uint32_t side;
	uint32_t choice;
	unsigned slot;

	page = &play->page;
	usage = WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST | WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_STORAGE_BINDING;
	if (wrong != 0) {
		width = 8U;
		height = 8U;
		levels = 1U;
		choice = roll(play, 4U);
		if (choice == 0U)
			width = 0U;
		if (choice == 1U)
			width = 0x80000000U;
		if (choice == 2U)
			levels = 100U;
		if (choice == 3U)
			usage = 0U;
		texture = page_texture(page, page->device, WEBGPU_FORMAT_R32UINT, width, height, 1U, levels, usage);
		page_release(page, texture);
		play->model.errors++;
		return;
	}

	slot = roll(play, WHOLE_TEXTURES);
	if (play->textures[slot] != NULL) {
		play_flush(play, 1U, 1U);
		page_texture_destroy(page, play->textures[slot]);
		page_release(page, play->textures[slot]);
		play->texture_generations[slot]++;
	}

	width = 1U + roll(play, WHOLE_SIDE);
	height = 1U + roll(play, WHOLE_SIDE);
	layers = 1U + roll(play, WHOLE_LAYERS);
	side = width;
	if (height > side)
		side = height;
	most = 1U;
	while (most < WHOLE_LEVELS && (side >> most) != 0U)
		most++;
	levels = 1U + roll(play, most);
	play->textures[slot] = page_texture(page, page->device, WEBGPU_FORMAT_R32UINT, width, height, layers, levels, usage);
	play->texture_generations[slot]++;
	whole_model_texture(&play->model, slot, width, height, levels, layers);
}

/* GPUTexture.destroy; a wrong one destroys a texture the open encoder still uses. */
static void
command_destroy_texture(
	struct play *play,
	int wrong)
{
	const struct whole_op *op;
	unsigned slot;
	unsigned index;
	int found;

	found = play_pick_texture(play, &slot);
	if (!found)
		return;
	if (wrong == 0)
		play_flush(play, 1U, 1U);

	for (index = 0U; index < play->model.op_count; index++) {
		op = &play->model.ops[index];
		if ((op->kind == WHOLE_BUFFER_TEXTURE && op->to.texture == slot) ||
		    (op->kind == WHOLE_TEXTURE_BUFFER && op->from.texture == slot) ||
		    (op->kind == WHOLE_TEXTURE_TEXTURE && (op->from.texture == slot || op->to.texture == slot)) ||
		    (op->kind == WHOLE_STORE && op->to.texture == slot) ||
		    (op->kind == WHOLE_LOAD && op->from.texture == slot))
			play->model.refused = 1;
	}

	page_texture_destroy(&play->page, play->textures[slot]);
	play->model.textures[slot].alive = 0;
	play->texture_generations[slot]++;
}

/* writeBuffer of random words; a wrong one writes nothing and raises an error. */
static void
command_write(
	struct play *play,
	int wrong)
{
	uint32_t words[WHOLE_WORDS];
	struct webgpu_buffer *target;
	struct page *page;
	uint64_t offset;
	uint64_t size;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	uint32_t choice;
	unsigned slot;
	int found;

	found = play_pick_buffer(play, &slot);
	if (!found) {
		command_buffer(play, 0);
		return;
	}

	page = &play->page;
	first = roll(play, play->model.buffers[slot].words);
	count = 1U + roll(play, play->model.buffers[slot].words - first);
	for (index = 0U; index < count; index++)
		words[index] = roll(play, 0x7fffffffU);
	if (wrong == 0) {
		page_write(page, play->buffers[slot].handle, (uint64_t)first * 4U, words, (uint64_t)count * 4U);
		whole_model_write(&play->model, slot, first, words, count);
		return;
	}

	target = play->buffers[slot].handle;
	offset = (uint64_t)first * 4U;
	size = (uint64_t)count * 4U;
	choice = roll(play, 7U);
	if (choice == 0U)
		offset += 2U;
	if (choice == 1U)
		offset = 1ULL << 53;
	if (choice == 2U)
		offset = UINT64_MAX - 3U;
	if (choice == 3U)
		size = 6U;
	if (choice == 4U)
		target = play->dead_buffer.handle;
	if (choice == 5U)
		target = play->invalid_buffer.handle;
	if (choice == 6U)
		target = play->foreign_buffer.handle;
	if (size > sizeof(words))
		size = sizeof(words);
	page_write(page, target, offset, words, size);
	play->model.errors++;
}

/* writeTexture of a random rectangle of a level; a wrong one raises an error. */
static void
command_write_texture(
	struct play *play,
	int wrong)
{
	uint32_t words[(WHOLE_SIDE + 2U) * WHOLE_SIDE];
	struct whole_spot spot;
	struct webgpu_texture *target;
	const struct whole_texture *texture;
	struct page *page;
	uint32_t side_width;
	uint32_t side_height;
	uint32_t width;
	uint32_t height;
	uint32_t row_words;
	uint32_t level;
	uint32_t x;
	uint32_t index;
	uint32_t choice;
	uint64_t size;
	unsigned slot;
	int found;

	found = play_pick_texture(play, &slot);
	if (!found) {
		command_texture(play, 0);
		return;
	}

	page = &play->page;
	texture = &play->model.textures[slot];
	spot.texture = slot;
	spot.level = roll(play, texture->levels);
	spot.layer = roll(play, texture->layers);
	side_width = whole_level_side(texture->width, spot.level);
	side_height = whole_level_side(texture->height, spot.level);
	spot.x = roll(play, side_width);
	spot.y = roll(play, side_height);
	width = 1U + roll(play, side_width - spot.x);
	height = 1U + roll(play, side_height - spot.y);
	row_words = width + roll(play, 3U);
	for (index = 0U; index < row_words * height; index++)
		words[index] = roll(play, 0x7fffffffU);
	size = (uint64_t)(row_words * (height - 1U) + width) * 4U;
	if (wrong == 0) {
		page_write_texture(page, play->textures[slot], spot.level, spot.x, spot.y, spot.layer, words, size, row_words * 4U, width, height);
		whole_model_write_texture(&play->model, &spot, width, height, words, row_words);
		return;
	}

	target = play->textures[slot];
	level = spot.level;
	x = spot.x;
	choice = roll(play, 7U);
	if (choice == 0U)
		level = 0xffffffffU;
	if (choice == 1U)
		x = 0x80000000U;
	if (choice == 2U)
		width = 0xffffffffU;
	if (choice == 3U)
		target = play->dead_texture;
	if (choice == 4U)
		target = play->invalid_texture;
	if (choice == 5U)
		target = play->foreign_texture;
	if (choice == 6U) {
		page_write_texture(page, target, level, x, spot.y, spot.layer, words, sizeof(words), 1U, width, 2U);
	} else {
		page_write_texture(page, target, level, x, spot.y, spot.layer, words, size, row_words * 4U, width, height);
	}

	play->model.errors++;
}

/* A mappedAtCreation buffer filled by the page, copied into a buffer, and let go. */
static void
command_upload(
	struct play *play)
{
	struct webgpu_client_buffer staging;
	uint32_t words[UPLOAD_WORDS];
	struct whole_op op;
	struct page *page;
	void *address;
	uint64_t length;
	uint32_t count;
	uint32_t offset;
	uint32_t index;
	unsigned slot;
	int error;
	int found;
	int kept;

	found = play_pick_buffer(play, &slot);
	if (!found) {
		command_buffer(play, 0);
		return;
	}

	page = &play->page;
	count = play->model.buffers[slot].words;
	if (count > UPLOAD_WORDS)
		count = UPLOAD_WORDS;
	count = 1U + roll(play, count);
	offset = roll(play, play->model.buffers[slot].words - count + 1U);
	page_buffer(page, &staging, page->device, 7U, (uint64_t)count * 4U, WEBGPU_BUFFER_COPY_SRC, 1);
	address = NULL;
	length = 0;
	error = webgpu_client_buffer_range(page->client, &staging, 0, 0, 0, &address, &length);
	check(error == 0 && length == (uint64_t)count * 4U, "a mapping at creation is given");
	for (index = 0U; index < count; index++)
		words[index] = roll(play, 0x7fffffffU);
	if (address != NULL)
		memcpy(address, words, (size_t)count * 4U);
	page_unmap(page, &staging);
	page_copy_buffer(page, staging.handle, 0U, play->buffers[slot].handle, (uint64_t)offset * 4U, (uint64_t)count * 4U);
	webgpu_client_buffer_release(page->client, &staging);

	/* The copy happens after the encoder's earlier commands, so they are submitted and it follows them. */
	kept = 0;
	if (play->model.poisoned == 0 && play->model.refused == 0)
		kept = 1;
	play_flush(play, 1U, 1U);
	if (kept) {
		memset(&op, 0, sizeof(op));
		whole_model_write(&play->model, slot, offset, words, count);
	}
}

/* copyBufferToBuffer between two buffers. */
static void
command_copy_buffer(
	struct play *play,
	int wrong)
{
	struct whole_op op;
	struct page *page;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	uint64_t source_offset;
	uint64_t target_offset;
	uint64_t size;
	uint32_t words;
	uint32_t choice;
	unsigned from;
	unsigned to;
	int found;

	found = play_pick_buffer(play, &from);
	if (!found) {
		command_buffer(play, 0);
		return;
	}
	found = play_pick_buffer(play, &to);
	if (!found || to == from) {
		command_buffer(play, 0);
		return;
	}

	page = &play->page;
	words = play->model.buffers[from].words;
	if (play->model.buffers[to].words < words)
		words = play->model.buffers[to].words;
	words = 1U + roll(play, words);
	memset(&op, 0, sizeof(op));
	op.kind = WHOLE_COPY_BUFFER;
	op.source = from;
	op.target = to;
	op.words = words;
	op.source_offset = roll(play, play->model.buffers[from].words - words + 1U);
	op.target_offset = roll(play, play->model.buffers[to].words - words + 1U);
	source = play->buffers[from].handle;
	target = play->buffers[to].handle;
	source_offset = (uint64_t)op.source_offset * 4U;
	target_offset = (uint64_t)op.target_offset * 4U;
	size = (uint64_t)op.words * 4U;
	if (wrong == 0) {
		page_copy_buffer(page, source, source_offset, target, target_offset, size);
		whole_model_record(&play->model, &op);
		return;
	}

	choice = roll(play, 7U);
	if (choice == 0U)
		source_offset += 2U;
	if (choice == 1U)
		size = 1ULL << 53;
	if (choice == 2U)
		target_offset = 0xffffffffULL;
	if (choice == 3U)
		target = source;
	if (choice == 4U)
		source = play->foreign_buffer.handle;
	if (choice == 5U)
		source = play->invalid_buffer.handle;
	if (choice == 6U) {
		source = play->dead_buffer.handle;
		source_offset = 0U;
		size = 4U;
	}
	page_copy_buffer(page, source, source_offset, target, target_offset, size);
	if (choice == 6U) {
		play->model.refused = 1;
	} else {
		play->model.poisoned = 1;
	}
}

/* clearBuffer of a range. */
static void
command_clear(
	struct play *play,
	int wrong)
{
	struct whole_op op;
	struct webgpu_buffer *target;
	uint64_t offset;
	uint64_t size;
	uint32_t choice;
	unsigned slot;
	int found;

	found = play_pick_buffer(play, &slot);
	if (!found) {
		command_buffer(play, 0);
		return;
	}

	memset(&op, 0, sizeof(op));
	op.kind = WHOLE_CLEAR;
	op.target = slot;
	op.words = 1U + roll(play, play->model.buffers[slot].words);
	op.target_offset = roll(play, play->model.buffers[slot].words - op.words + 1U);
	target = play->buffers[slot].handle;
	offset = (uint64_t)op.target_offset * 4U;
	size = (uint64_t)op.words * 4U;
	if (wrong == 0) {
		page_clear(&play->page, target, offset, size);
		whole_model_record(&play->model, &op);
		return;
	}

	choice = roll(play, 4U);
	if (choice == 0U)
		offset += 2U;
	if (choice == 1U)
		size = 1ULL << 53;
	if (choice == 2U) {
		target = play->dead_buffer.handle;
		offset = 0U;
		size = 4U;
	}
	if (choice == 3U)
		target = play->invalid_buffer.handle;
	page_clear(&play->page, target, offset, size);
	if (choice == 2U) {
		play->model.refused = 1;
	} else {
		play->model.poisoned = 1;
	}
}

/* copyBufferToTexture or copyTextureToBuffer of a rectangle of a level. */
static void
command_copy_texel(
	struct play *play,
	enum webgpu_op kind,
	int wrong)
{
	struct whole_op op;
	struct whole_spot spot;
	struct webgpu_buffer *buffer;
	struct webgpu_texture *texture;
	const struct whole_texture *model;
	uint64_t offset;
	uint32_t row_bytes;
	uint32_t words;
	uint32_t width;
	uint32_t height;
	uint32_t side_width;
	uint32_t side_height;
	uint32_t level;
	uint32_t x;
	uint32_t choice;
	uint32_t span;
	unsigned slot;
	unsigned at;
	int found;

	found = play_pick_buffer(play, &slot);
	if (!found) {
		command_buffer(play, 0);
		return;
	}
	found = play_pick_texture(play, &at);
	if (!found) {
		command_texture(play, 0);
		return;
	}

	model = &play->model.textures[at];
	words = play->model.buffers[slot].words;
	spot.texture = at;
	spot.level = roll(play, model->levels);
	spot.layer = roll(play, model->layers);
	side_width = whole_level_side(model->width, spot.level);
	side_height = whole_level_side(model->height, spot.level);
	spot.x = roll(play, side_width);
	spot.y = roll(play, side_height);
	width = 1U + roll(play, side_width - spot.x);
	if (width > words)
		width = words;
	height = 1U + roll(play, side_height - spot.y);
	if (height > 1U + (words - width) / ROW_WORDS)
		height = 1U + (words - width) / ROW_WORDS;
	span = ROW_WORDS * (height - 1U) + width;

	memset(&op, 0, sizeof(op));
	op.width = width;
	op.height = height;
	op.row_words = ROW_WORDS;
	if (kind == WEBGPU_OP_COPY_BUFFER_TEXTURE) {
		op.kind = WHOLE_BUFFER_TEXTURE;
		op.source = slot;
		op.source_offset = roll(play, words - span + 1U);
		op.to = spot;
		offset = (uint64_t)op.source_offset * 4U;
	} else {
		op.kind = WHOLE_TEXTURE_BUFFER;
		op.target = slot;
		op.target_offset = roll(play, words - span + 1U);
		op.from = spot;
		offset = (uint64_t)op.target_offset * 4U;
	}

	buffer = play->buffers[slot].handle;
	texture = play->textures[at];
	row_bytes = ROW_BYTES;
	level = spot.level;
	x = spot.x;
	if (wrong == 0) {
		page_copy_texel(&play->page, kind, buffer, offset, row_bytes, height, texture, level, x, spot.y, spot.layer, width, height);
		whole_model_record(&play->model, &op);
		return;
	}

	choice = roll(play, 6U);
	if (choice == 0U)
		row_bytes = 100U;
	if (choice == 1U)
		level = 0x80000000U;
	if (choice == 2U)
		x = 0xffffffffU;
	if (choice == 3U) {
		texture = play->dead_texture;
		level = 0U;
		x = 0U;
		spot.y = 0U;
		spot.layer = 0U;
		width = 1U;
		height = 1U;
		offset = 0U;
	}
	if (choice == 4U) {
		buffer = play->dead_buffer.handle;
		offset = 0U;
	}
	if (choice == 5U) {
		buffer = play->foreign_buffer.handle;
		offset = 0U;
	}
	page_copy_texel(&play->page, kind, buffer, offset, row_bytes, height, texture, level, x, spot.y, spot.layer, width, height);
	if (choice == 3U || choice == 4U) {
		play->model.refused = 1;
	} else {
		play->model.poisoned = 1;
	}
}

/* copyTextureToTexture between two subresources that are not the same one. */
static void
command_copy_texture(
	struct play *play,
	int wrong)
{
	struct whole_op op;
	const struct whole_texture *source;
	const struct whole_texture *target;
	struct webgpu_texture *from;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t target_width;
	uint32_t target_height;
	uint32_t width;
	uint32_t height;
	uint32_t origin;
	uint32_t choice;
	unsigned first;
	unsigned second;
	int found;

	found = play_pick_texture(play, &first);
	if (!found) {
		command_texture(play, 0);
		return;
	}
	found = play_pick_texture(play, &second);
	if (!found) {
		command_texture(play, 0);
		return;
	}

	source = &play->model.textures[first];
	target = &play->model.textures[second];
	memset(&op, 0, sizeof(op));
	op.kind = WHOLE_TEXTURE_TEXTURE;
	op.from.texture = first;
	op.to.texture = second;
	op.from.level = roll(play, source->levels);
	op.from.layer = roll(play, source->layers);
	op.to.level = roll(play, target->levels);
	op.to.layer = roll(play, target->layers);
	if (first == second && op.from.level == op.to.level && op.from.layer == op.to.layer) {
		command_write_texture(play, 0);
		return;
	}

	source_width = whole_level_side(source->width, op.from.level);
	source_height = whole_level_side(source->height, op.from.level);
	target_width = whole_level_side(target->width, op.to.level);
	target_height = whole_level_side(target->height, op.to.level);
	width = source_width;
	if (target_width < width)
		width = target_width;
	height = source_height;
	if (target_height < height)
		height = target_height;
	op.width = 1U + roll(play, width);
	op.height = 1U + roll(play, height);
	op.from.x = roll(play, source_width - op.width + 1U);
	op.from.y = roll(play, source_height - op.height + 1U);
	op.to.x = roll(play, target_width - op.width + 1U);
	op.to.y = roll(play, target_height - op.height + 1U);
	from = play->textures[first];
	if (wrong == 0) {
		page_copy_texture(&play->page, from, op.from.level, op.from.x, op.from.y, op.from.layer, play->textures[second], op.to.level, op.to.x, op.to.y, op.to.layer, op.width, op.height);
		whole_model_record(&play->model, &op);
		return;
	}

	origin = op.from.x;
	choice = roll(play, 3U);
	if (choice == 0U) {
		page_copy_texture(&play->page, from, op.from.level, origin, op.from.y, op.from.layer, from, op.from.level, origin, op.from.y, op.from.layer, op.width, op.height);
		play->model.poisoned = 1;
		return;
	}

	if (choice == 1U) {
		origin = 0xffffffffU;
		play->model.poisoned = 1;
		page_copy_texture(&play->page, from, op.from.level, origin, op.from.y, op.from.layer, play->textures[second], op.to.level, op.to.x, op.to.y, op.to.layer, op.width, op.height);
		return;
	}

	page_copy_texture(&play->page, play->dead_texture, 0U, 0U, 0U, 0U, play->textures[second], op.to.level, op.to.x, op.to.y, op.to.layer, 1U, 1U);
	play->model.refused = 1;
}

/* createBindGroup of one of the shaders; a wrong one binds what a group may not or a dead texture. */
static void
command_group(
	struct play *play,
	int wrong)
{
	struct kept_group *group;
	struct webgpu_object *resources[2];
	struct webgpu_view *view;
	struct page *page;
	const struct whole_texture *texture;
	struct webgpu_texture *viewed;
	uint32_t choice;
	uint32_t count;
	uint32_t place;
	unsigned shader;
	int found;

	page = &play->page;
	shader = roll(play, SHADERS);
	group = &play->groups[roll(play, GROUPS)];
	if (group->handle != NULL)
		page_release(page, group->handle);
	memset(group, 0, sizeof(*group));
	group->shader = shader;
	found = play_pick_buffer(play, &group->source);
	if (!found) {
		command_buffer(play, 0);
		return;
	}
	found = play_pick_buffer(play, &group->target);
	if (!found) {
		command_buffer(play, 0);
		return;
	}
	found = play_pick_texture(play, &group->texture);
	if (!found) {
		command_texture(play, 0);
		return;
	}
	texture = &play->model.textures[group->texture];
	group->level = roll(play, texture->levels);
	group->layer = roll(play, texture->layers);

	/* A copy shader reads and writes two buffers, which must not be one. */
	if (shader == SHADER_COPY && group->source == group->target) {
		if (wrong == 0)
			return;
		group->conflict = 1;
	}

	view = NULL;
	viewed = play->textures[group->texture];
	choice = 3U;
	if (wrong != 0 && group->conflict == 0) {
		choice = roll(play, 3U);
		if (choice == 2U && shader != SHADER_STORE && shader != SHADER_LOAD)
			choice = 0U;
		if (choice == 2U) {
			viewed = play->dead_texture;
			group->level = 0U;
			group->layer = 0U;
		}
	}

	count = 1U;
	switch (shader) {
	case SHADER_ADD:
		resources[0] = (struct webgpu_object *)play->buffers[group->target].handle;
		break;
	case SHADER_COPY:
		resources[0] = (struct webgpu_object *)play->buffers[group->source].handle;
		resources[1] = (struct webgpu_object *)play->buffers[group->target].handle;
		count = 2U;
		break;
	case SHADER_STORE:
		view = page_view(page, viewed, WEBGPU_FORMAT_R32UINT, group->level, group->layer);
		resources[0] = (struct webgpu_object *)play->buffers[group->source].handle;
		resources[1] = (struct webgpu_object *)view;
		count = 2U;
		break;
	default:
		view = page_view(page, viewed, WEBGPU_FORMAT_R32UINT, group->level, group->layer);
		resources[0] = (struct webgpu_object *)view;
		resources[1] = (struct webgpu_object *)play->buffers[group->target].handle;
		count = 2U;
		break;
	}

	/* The buffer of the group that is replaced by a wrong one. */
	if (choice == 0U || choice == 1U) {
		place = 0U;
		if (shader == SHADER_LOAD)
			place = 1U;
		resources[place] = (struct webgpu_object *)(choice == 0U ? play->invalid_buffer.handle : play->foreign_buffer.handle);
		group->invalid = 1;
		play->model.errors++;
	}

	group->handle = page_group(page, shader, page->pipelines[shader], resources, count);
	if (view != NULL)
		page_release(page, view);
	group_generations(play, group, group->generations);

	/* A group of a destroyed texture is made, but its submit is refused; it never counts as current. */
	if (choice == 2U)
		group->generations[2] = UINT64_MAX;
}

/* The generations of what a group binds, 0 for what its shader does not bind. */
static void
group_generations(
	const struct play *play,
	const struct kept_group *group,
	uint64_t *generations)
{
	generations[0] = 0U;
	generations[1] = 0U;
	generations[2] = 0U;
	if (group->shader == SHADER_COPY || group->shader == SHADER_STORE)
		generations[0] = play->buffer_generations[group->source];
	if (group->shader != SHADER_STORE)
		generations[1] = play->buffer_generations[group->target];
	if (group->shader == SHADER_STORE || group->shader == SHADER_LOAD)
		generations[2] = play->texture_generations[group->texture];
}

/* Tells whether what a group binds is still what it bound. */
static int
group_current(
	const struct play *play,
	const struct kept_group *group)
{
	uint64_t generations[3];
	int differs;

	group_generations(play, group, generations);
	differs = memcmp(generations, group->generations, sizeof(generations));
	if (differs != 0)
		return 0;

	return 1;
}

/* A dispatch of a kept group; a wrong one asks too much, or binds what may not be bound. */
static void
command_dispatch(
	struct play *play,
	int wrong)
{
	struct kept_group *group;
	struct whole_op op;
	struct page *page;
	const struct whole_texture *texture;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t index;
	uint32_t choice;
	uint32_t first;
	uint32_t ends;
	unsigned at;
	int current;
	int sound;

	page = &play->page;
	first = roll(play, GROUPS);
	choice = 0U;
	if (wrong != 0)
		choice = 1U + roll(play, 4U);

	/* The group: a sound one, or for a wrong dispatch a stale, refused or conflicting one. */
	group = NULL;
	for (at = 0U; at < GROUPS; at++) {
		index = (first + at) % GROUPS;
		if (play->groups[index].handle == NULL)
			continue;
		current = group_current(play, &play->groups[index]);
		sound = 0;
		if (current != 0 && play->groups[index].invalid == 0 && play->groups[index].conflict == 0)
			sound = 1;
		if (choice <= 2U && sound)
			group = &play->groups[index];
		if (choice == 3U && current == 0 && play->groups[index].invalid == 0 && play->groups[index].conflict == 0)
			group = &play->groups[index];
		if (choice == 4U && (play->groups[index].invalid != 0 || play->groups[index].conflict != 0))
			group = &play->groups[index];
		if (group != NULL)
			break;
	}

	if (group == NULL) {
		command_group(play, 0);
		return;
	}

	if (play->model.op_count + 1U >= WHOLE_OPS)
		play_flush(play, 1U, 1U);

	memset(&op, 0, sizeof(op));
	op.source = group->source;
	op.target = group->target;
	texture = &play->model.textures[group->texture];
	x = 1U + roll(play, play->model.buffers[group->target].words / WHOLE_GROUP + 2U);
	y = 1U;
	switch (group->shader) {
	case SHADER_ADD:
		op.kind = WHOLE_ADD;
		break;
	case SHADER_COPY:
		op.kind = WHOLE_COPY;
		break;
	case SHADER_STORE:
		op.kind = WHOLE_STORE;
		op.to.texture = group->texture;
		op.to.level = group->level;
		op.to.layer = group->layer;
		x = 1U + roll(play, 5U);
		y = 1U + roll(play, 5U);
		break;
	default:
		op.kind = WHOLE_LOAD;
		op.from.texture = group->texture;
		op.from.level = group->level;
		op.from.layer = group->layer;
		width = whole_level_side(texture->width, group->level);
		height = whole_level_side(texture->height, group->level);
		x = 1U + roll(play, width * height / WHOLE_GROUP + 2U);
		break;
	}

	op.groups_x = x;
	op.groups_y = y;
	index = 0U;
	if (choice == 1U)
		x = 0xffffffffU;
	if (choice == 2U)
		index = 10U;
	page_dispatch(page, page->pipelines[group->shader], group->handle, index, x, y);
	if (choice == 1U || choice == 2U || choice == 4U) {
		play->model.poisoned = 1;
	} else if (choice == 3U) {
		play->model.refused = 1;
	} else {
		whole_model_record(&play->model, &op);
	}

	/* One dispatch in three is the last of its pass. */
	ends = roll(play, 3U);
	if (ends == 0U)
		play_end_pass(play);
}

/* Reads a buffer back through a map and compares it with the model. */
static void
compare_buffer(
	struct play *play,
	unsigned slot)
{
	struct webgpu_client_buffer staging;
	struct page *page;
	const uint8_t *mapped;
	uint32_t words;
	int same;

	page = &play->page;
	words = play->model.buffers[slot].words;
	page_buffer(page, &staging, page->device, 7U, (uint64_t)words * 4U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	page_copy_buffer(page, play->buffers[slot].handle, 0U, staging.handle, 0U, (uint64_t)words * 4U);
	page_submit(page, 1U, 1U);
	mapped = page_map(page, &staging);
	if (play->undecided == 0) {
		if (mapped == NULL) {
			play_fail(play, "a buffer is not read back");
		} else {
			same = memcmp(mapped, play->model.buffers[slot].data, (size_t)words * 4U);
			if (same != 0)
				play_fail(play, "a buffer holds other words than the model");
		}
	}
	if (mapped != NULL)
		page_unmap(page, &staging);
	webgpu_client_buffer_release(page->client, &staging);
}

/* Reads a level of a layer of a texture back and compares it with the model. */
static void
compare_texture(
	struct play *play,
	unsigned slot,
	uint32_t level,
	uint32_t layer)
{
	const struct whole_texture *texture;
	struct webgpu_client_buffer staging;
	struct page *page;
	const uint8_t *mapped;
	uint32_t width;
	uint32_t height;
	uint32_t y;
	int same;

	page = &play->page;
	texture = &play->model.textures[slot];
	width = whole_level_side(texture->width, level);
	height = whole_level_side(texture->height, level);
	page_buffer(page, &staging, page->device, 7U, (uint64_t)height * ROW_BYTES, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	page_copy_texel(page, WEBGPU_OP_COPY_TEXTURE_BUFFER, staging.handle, 0U, ROW_BYTES, height, play->textures[slot], level, 0U, 0U, layer, width, height);
	page_submit(page, 1U, 1U);
	mapped = page_map(page, &staging);
	if (play->undecided == 0) {
		if (mapped == NULL) {
			play_fail(play, "a texture is not read back");
		} else {
			for (y = 0U; y < height; y++) {
				same = memcmp(mapped + (size_t)y * ROW_BYTES, &texture->texels[level][layer][y * WHOLE_SIDE], (size_t)width * 4U);
				if (same != 0) {
					play_fail(play, "a texture holds other texels than the model");
					break;
				}
			}
		}
	}
	if (mapped != NULL)
		page_unmap(page, &staging);
	webgpu_client_buffer_release(page->client, &staging);
}

/* Compares the errors heard of so far with the model's. */
static void
compare_errors(
	struct play *play)
{
	char text[96];

	if (play->undecided != 0)
		return;
	if (play->page.errors == play->model.errors)
		return;
	(void)snprintf(text, sizeof(text), "the page heard of %lu errors, the model says %lu", play->page.errors, play->model.errors);
	play_fail(play, text);
}

/* A map of one buffer or one subresource, with the errors compared. */
static void
command_map(
	struct play *play)
{
	const struct whole_texture *texture;
	uint32_t level;
	uint32_t layer;
	uint32_t pick;
	unsigned slot;
	int found;
	int done;

	play_flush(play, 1U, 1U);
	found = 0;
	pick = roll(play, 2U);
	if (pick == 0U) {
		found = play_pick_buffer(play, &slot);
		if (found)
			compare_buffer(play, slot);
	} else {
		found = play_pick_texture(play, &slot);
		if (found) {
			texture = &play->model.textures[slot];
			level = roll(play, texture->levels);
			layer = roll(play, texture->layers);
			compare_texture(play, slot, level, layer);
		}
	}

	/* With nothing to read back, the errors raised so far are waited for. */
	if (!found) {
		done = page_done(&play->page);
		if (done == 0)
			play_fail(play, "the work is not done");
	}

	compare_errors(play);
}

/* The objects the wrong commands use: destroyed, refused and of another device. */
static void
play_bad_objects(
	struct play *play)
{
	struct page *page;
	uint32_t usage;
	uint32_t uses;

	page = &play->page;
	usage = WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_STORAGE;
	uses = WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST | WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_STORAGE_BINDING;
	play->other = page_device(page, 8U);
	page_buffer(page, &play->dead_buffer, page->device, 7U, 4096U, usage, 0);
	webgpu_client_buffer_destroy(page->client, &play->dead_buffer, &unmapping);
	page_buffer(page, &play->invalid_buffer, page->device, 7U, 4096U, 0U, 0);
	play->model.errors++;
	page_buffer(page, &play->foreign_buffer, play->other, 8U, 4096U, usage, 0);
	play->dead_texture = page_texture(page, page->device, WEBGPU_FORMAT_R32UINT, WHOLE_SIDE, WHOLE_SIDE, 1U, 1U, uses);
	page_texture_destroy(page, play->dead_texture);
	play->invalid_texture = page_texture(page, page->device, WEBGPU_FORMAT_R32UINT, 0U, 1U, 1U, 1U, uses);
	play->model.errors++;
	play->foreign_texture = page_texture(page, play->other, WEBGPU_FORMAT_R32UINT, WHOLE_SIDE, WHOLE_SIDE, 1U, 1U, uses);
}

/* Puts in a lost GPU, a refused submit or refused allocations. */
static void
play_inject(
	struct play *play)
{
	uint32_t choice;

	choice = roll(play, 3U);
	if (choice == 0U)
		__atomic_store_n(&inject_submit, (int)VK_ERROR_DEVICE_LOST, __ATOMIC_SEQ_CST);
	if (choice == 1U)
		__atomic_store_n(&inject_submit, (int)VK_ERROR_OUT_OF_HOST_MEMORY, __ATOMIC_SEQ_CST);
	if (choice == 2U)
		__atomic_store_n(&inject_allocations, 1U + roll(play, 3U), __ATOMIC_SEQ_CST);
	play->undecided = 1;
}

/* One command of a random page. */
static void
play_command(
	struct play *play)
{
	uint32_t pick;
	int wrong;

	/* One command in ten of a wrong page is given a wrong argument. */
	wrong = 0;
	if (play->mode != MODE_RIGHT) {
		pick = roll(play, 10U);
		if (pick == 0U)
			wrong = 1;
	}

	/* The weights of the kinds of command, out of 100. */
	pick = roll(play, 100U);
	if (pick < 8U) {
		command_buffer(play, wrong);
	} else if (pick < 11U) {
		command_destroy_buffer(play, wrong);
	} else if (pick < 16U) {
		command_texture(play, wrong);
	} else if (pick < 18U) {
		command_destroy_texture(play, wrong);
	} else if (pick < 30U) {
		command_write(play, wrong);
	} else if (pick < 38U) {
		command_write_texture(play, wrong);
	} else if (pick < 41U) {
		command_upload(play);
	} else if (pick < 49U) {
		command_copy_buffer(play, wrong);
	} else if (pick < 53U) {
		command_clear(play, wrong);
	} else if (pick < 60U) {
		command_copy_texel(play, WEBGPU_OP_COPY_BUFFER_TEXTURE, wrong);
	} else if (pick < 67U) {
		command_copy_texel(play, WEBGPU_OP_COPY_TEXTURE_BUFFER, wrong);
	} else if (pick < 73U) {
		command_copy_texture(play, wrong);
	} else if (pick < 81U) {
		command_group(play, wrong);
	} else if (pick < 95U) {
		command_dispatch(play, wrong);
	} else if (pick < 98U) {
		/* A submit, wrong by listing the command buffer twice or submitting it twice. */
		if (wrong == 0) {
			play_flush(play, 1U, 1U);
		} else {
			pick = roll(play, 2U);
			if (pick == 0U) {
				play_flush(play, 2U, 1U);
			} else {
				play_flush(play, 1U, 2U);
			}
		}
	} else {
		command_map(play);
	}
}

/* Lets everything of a random page go and closes it. */
static void
play_close(
	struct play *play)
{
	struct page *page;
	unsigned index;

	page = &play->page;
	for (index = 0U; index < GROUPS; index++) {
		if (play->groups[index].handle != NULL)
			page_release(page, play->groups[index].handle);
	}
	for (index = 0U; index < WHOLE_BUFFERS; index++) {
		if (play->buffers_made[index] != 0)
			webgpu_client_buffer_release(page->client, &play->buffers[index]);
	}
	for (index = 0U; index < WHOLE_TEXTURES; index++) {
		if (play->textures[index] != NULL)
			page_release(page, play->textures[index]);
	}
	if (play->mode != MODE_RIGHT) {
		webgpu_client_buffer_release(page->client, &play->dead_buffer);
		webgpu_client_buffer_release(page->client, &play->invalid_buffer);
		webgpu_client_buffer_release(page->client, &play->foreign_buffer);
		page_release(page, play->dead_texture);
		page_release(page, play->invalid_texture);
		page_release(page, play->foreign_texture);
		page_release(page, play->other);
	}
	page_close(page);
}

/* A random page of a seed: its commands, then a last compare of everything. */
static int
play_seed(
	uint64_t seed,
	unsigned commands,
	int mode,
	const char *origin)
{
	struct play *play;
	uint32_t injected;
	uint32_t level;
	uint32_t layer;
	unsigned index;
	int opened;
	int failed;

	play = calloc(1U, sizeof(*play));
	if (play == NULL)
		abort();
	play->seed = seed;
	play->mode = mode;
	play->random = seed * 0x9e3779b97f4a7c15ULL + (uint64_t)mode + 1U;
	opened = page_open(&play->page, origin);
	if (!opened) {
		free(play);
		return 1;
	}

	if (mode != MODE_RIGHT)
		play_bad_objects(play);
	injected = commands;
	if (mode == MODE_LOSS)
		injected = 50U + roll(play, commands / 2U);
	for (play->command = 0U; play->command < commands && play->failed == 0; play->command++) {
		if (play->command == injected)
			play_inject(play);
		play_command(play);
	}

	play_flush(play, 1U, 1U);
	for (index = 0U; index < WHOLE_BUFFERS; index++) {
		if (play->model.buffers[index].alive != 0)
			compare_buffer(play, index);
	}
	for (index = 0U; index < WHOLE_TEXTURES; index++) {
		if (play->model.textures[index].alive == 0)
			continue;
		for (level = 0U; level < play->model.textures[index].levels; level++) {
			for (layer = 0U; layer < play->model.textures[index].layers; layer++)
				compare_texture(play, index, level, layer);
		}
	}
	page_done(&play->page);
	compare_errors(play);

	/* What was put in and not taken is taken back before the next page. */
	__atomic_store_n(&inject_submit, (int)VK_SUCCESS, __ATOMIC_SEQ_CST);
	__atomic_store_n(&inject_allocations, 0U, __ATOMIC_SEQ_CST);
	failed = play->failed;
	play_close(play);
	free(play);

	return failed;
}

/* The random pages of count seeds from first, of one mode. */
static void
test_random(
	uint64_t first,
	uint32_t count,
	int mode)
{
	char origin[128];
	uint64_t seed;
	double started;
	uint32_t index;
	unsigned wrong;

	started = seconds();
	wrong = 0U;
	for (index = 0U; index < count; index++) {
		seed = first + index;
		(void)snprintf(origin, sizeof(origin), "https://random-%d-%llu.example", mode, (unsigned long long)seed);
		wrong += (unsigned)play_seed(seed, RANDOM_COMMANDS, mode, origin);
		if (wrong > 2U)
			break;
	}

	printf("random mode %d: %u seeds from %llu, %u failed, %.1f s\n", mode, (unsigned)count, (unsigned long long)first, wrong, seconds() - started);
}

/* The pages of one thread of the eight. */
static void *
thread_main(
	void *context)
{
	char origin[128];
	uint64_t seed;
	uint32_t index;
	unsigned number;

	number = *(unsigned *)context;
	for (index = 0U; index < THREAD_SEEDS; index++) {
		seed = 2000U + number * 100U + index;
		(void)snprintf(origin, sizeof(origin), "https://thread-%u-%u.example", number, index);
		(void)play_seed(seed, THREAD_COMMANDS, index % 2U == 0U ? MODE_RIGHT : MODE_WRONG, origin);
		usleep((useconds_t)((number * 37U % THREADS) * 1000U));
	}

	return NULL;
}

/* Eight runs at once, then eight closed in another order with work still in flight. */
static void
test_threads(void)
{
	static struct page pages[THREADS];
	pthread_t threads[THREADS];
	unsigned numbers[THREADS];
	char origin[64];
	struct webgpu_client_buffer buffer;
	uint32_t words[16];
	double started;
	unsigned index;
	unsigned at;
	int error;
	int opened;

	started = seconds();
	for (index = 0U; index < THREADS; index++) {
		numbers[index] = index;
		error = pthread_create(&threads[index], NULL, thread_main, &numbers[index]);
		if (error != 0)
			abort();
	}
	for (index = 0U; index < THREADS; index++)
		(void)pthread_join(threads[index], NULL);

	/* Eight pages at once, each with work sent and not waited for, closed in a shuffled order. */
	memset(words, 0, sizeof(words));
	for (index = 0U; index < THREADS; index++) {
		(void)snprintf(origin, sizeof(origin), "https://closing-%u.example", index);
		opened = page_open(&pages[index], origin);
		if (!opened)
			return;
		page_buffer(&pages[index], &buffer, pages[index].device, 7U, sizeof(words), WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC, 0);
		page_write(&pages[index], buffer.handle, 0U, words, sizeof(words));
		page_clear(&pages[index], buffer.handle, 0U, sizeof(words));
		page_submit(&pages[index], 1U, 1U);
		webgpu_client_buffer_release(pages[index].client, &buffer);
		webgpu_client_flush(pages[index].client);
	}
	for (index = 0U; index < THREADS; index++) {
		at = (index * 5U + 3U) % THREADS;
		page_close(&pages[at]);
	}

	printf("threads: %u runs, %.1f s\n", THREADS, seconds() - started);
}

/* An image uploaded, blurred, brought down three levels and read back, inside an error scope. */
static void
test_vertical(void)
{
	static uint8_t image[IMAGE_SIDE * IMAGE_SIDE * 4U];
	static uint8_t wanted[IMAGE_LEVELS][IMAGE_SIDE * IMAGE_SIDE * 4U];
	static struct page page;
	struct webgpu_client_buffer read[IMAGE_LEVELS];
	struct webgpu_texture *source;
	struct webgpu_texture *levels;
	struct webgpu_module *blur_module;
	struct webgpu_module *mip_module;
	struct webgpu_compute_pipeline *blur;
	struct webgpu_compute_pipeline *mip;
	struct webgpu_view *views[2];
	struct webgpu_object *resources[2];
	struct webgpu_group *group;
	struct webgpu_event event;
	const uint8_t *mapped;
	uint64_t seed;
	uint64_t scope;
	uint32_t side;
	uint32_t level;
	uint32_t row;
	uint32_t index;
	unsigned off;
	int opened;
	int given;

	seed = 77U;
	for (index = 0U; index < sizeof(image); index++)
		image[index] = (uint8_t)whole_random(&seed, 256U);
	blur_model(image, wanted[0]);
	side = IMAGE_SIDE;
	for (level = 1U; level < IMAGE_LEVELS; level++) {
		mip_model(wanted[level - 1U], wanted[level], side);
		side /= 2U;
	}

	opened = page_open(&page, "https://image.example");
	if (!opened)
		return;
	page_scope_push(&page);
	source = page_texture(&page, page.device, WEBGPU_FORMAT_RGBA8UNORM, IMAGE_SIDE, IMAGE_SIDE, 1U, 1U, WEBGPU_TEXTURE_COPY_DST | WEBGPU_TEXTURE_TEXTURE_BINDING);
	levels = page_texture(&page, page.device, WEBGPU_FORMAT_RGBA8UNORM, IMAGE_SIDE, IMAGE_SIDE, 1U, IMAGE_LEVELS, WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_STORAGE_BINDING);
	page_write_texture(&page, source, 0U, 0U, 0U, 0U, image, sizeof(image), IMAGE_SIDE * 4U, IMAGE_SIDE, IMAGE_SIDE);
	page_shader(&page, blur_shader, &blur_module, &blur);
	page_shader(&page, mip_shader, &mip_module, &mip);

	/* The blur into level 0, then each level from the one above, in one pass. */
	views[0] = page_view(&page, source, WEBGPU_FORMAT_RGBA8UNORM, 0U, 0U);
	views[1] = page_view(&page, levels, WEBGPU_FORMAT_RGBA8UNORM, 0U, 0U);
	resources[0] = (struct webgpu_object *)views[0];
	resources[1] = (struct webgpu_object *)views[1];
	group = page_group(&page, 0U, blur, resources, 2U);
	page_dispatch(&page, blur, group, 0U, IMAGE_SIDE / 8U, IMAGE_SIDE / 8U);
	page_release(&page, group);
	page_release(&page, views[0]);
	page_release(&page, views[1]);
	for (level = 1U; level < IMAGE_LEVELS; level++) {
		views[0] = page_view(&page, levels, WEBGPU_FORMAT_RGBA8UNORM, level - 1U, 0U);
		views[1] = page_view(&page, levels, WEBGPU_FORMAT_RGBA8UNORM, level, 0U);
		resources[0] = (struct webgpu_object *)views[0];
		resources[1] = (struct webgpu_object *)views[1];
		group = page_group(&page, 0U, mip, resources, 2U);
		side = IMAGE_SIDE >> level;
		page_dispatch(&page, mip, group, 0U, (side + 3U) / 4U, (side + 3U) / 4U);
		page_release(&page, group);
		page_release(&page, views[0]);
		page_release(&page, views[1]);
	}

	for (level = 0U; level < IMAGE_LEVELS; level++) {
		side = IMAGE_SIDE >> level;
		page_buffer(&page, &read[level], page.device, 7U, (uint64_t)side * ROW_BYTES, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
		page_copy_texel(&page, WEBGPU_OP_COPY_TEXTURE_BUFFER, read[level].handle, 0U, ROW_BYTES, side, levels, level, 0U, 0U, 0U, side, side);
	}
	page_submit(&page, 1U, 1U);
	scope = page_scope_pop(&page);
	given = page_await(&page, WEBGPU_REPLY_SCOPE, scope, &event);
	check(given != 0 && event.error == WEBGPU_ERROR_NONE, "the scope of the image holds no error");
	if (given != 0) {
		free(event.text);
		free(event.data);
	}
	given = page_done(&page);
	check(given != 0, "the image's work is done");

	for (level = 0U; level < IMAGE_LEVELS; level++) {
		side = IMAGE_SIDE >> level;
		mapped = page_map(&page, &read[level]);
		check(mapped != NULL, "a level is read back");
		if (mapped == NULL)
			continue;
		off = 0U;
		for (row = 0U; row < side; row++)
			off += texel_off(mapped + (size_t)row * ROW_BYTES, wanted[level] + (size_t)row * side * 4U, (size_t)side * 4U);
		check(off == 0U, "a level holds the image within one step of a channel");
		page_unmap(&page, &read[level]);
	}
	check(page.errors == 0U, "the image raises no error");

	for (level = 0U; level < IMAGE_LEVELS; level++)
		webgpu_client_buffer_release(page.client, &read[level]);
	page_release(&page, source);
	page_release(&page, levels);
	page_release(&page, blur);
	page_release(&page, mip);
	page_release(&page, blur_module);
	page_release(&page, mip_module);
	page_close(&page);
}

/* The average of each texel and its eight neighbours, the edges clamped, each channel rounded to a step. */
static void
blur_model(
	const uint8_t *source,
	uint8_t *target)
{
	int x;
	int y;
	int dx;
	int dy;
	int at_x;
	int at_y;
	int channel;
	int total;
	int side;

	side = (int)IMAGE_SIDE;
	for (y = 0; y < side; y++) {
		for (x = 0; x < side; x++) {
			for (channel = 0; channel < 4; channel++) {
				total = 0;
				for (dy = -1; dy <= 1; dy++) {
					for (dx = -1; dx <= 1; dx++) {
						at_x = x + dx;
						if (at_x < 0)
							at_x = 0;
						if (at_x >= side)
							at_x = side - 1;
						at_y = y + dy;
						if (at_y < 0)
							at_y = 0;
						if (at_y >= side)
							at_y = side - 1;
						total += source[(at_y * side + at_x) * 4 + channel];
					}
				}
				target[(y * side + x) * 4 + channel] = (uint8_t)((total + 4) / 9);
			}
		}
	}
}

/* The average of four texels of a level of side texels, into the level below. */
static void
mip_model(
	const uint8_t *source,
	uint8_t *target,
	uint32_t side)
{
	uint32_t x;
	uint32_t y;
	uint32_t channel;
	uint32_t total;
	uint32_t at;

	for (y = 0U; y < side / 2U; y++) {
		for (x = 0U; x < side / 2U; x++) {
			for (channel = 0U; channel < 4U; channel++) {
				at = (y * 2U * side + x * 2U) * 4U + channel;
				total = (uint32_t)source[at] + source[at + 4U] + source[at + side * 4U] + source[at + side * 4U + 4U];
				target[(y * (side / 2U) + x) * 4U + channel] = (uint8_t)((total + 2U) / 4U);
			}
		}
	}
}

/* The bytes that are more than one step from what is wanted. */
static unsigned
texel_off(
	const uint8_t *got,
	const uint8_t *wanted,
	size_t size)
{
	size_t index;
	unsigned off;
	int difference;

	off = 0U;
	for (index = 0U; index < size; index++) {
		difference = (int)got[index] - (int)wanted[index];
		if (difference > 1 || difference < -1)
			off++;
	}

	return off;
}

/* The time of many small dispatches and writes, for the record. */
static void
test_speed(void)
{
	static struct page page;
	struct webgpu_client_buffer buffer;
	struct webgpu_object *resources[1];
	struct webgpu_group *group;
	static uint8_t bytes[1024];
	double started;
	double put;
	unsigned index;
	int opened;
	int done;

	opened = page_open(&page, "https://speed.example");
	if (!opened)
		return;
	page_buffer(&page, &buffer, page.device, 7U, 4096U, WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_STORAGE, 0);
	resources[0] = (struct webgpu_object *)buffer.handle;
	group = page_group(&page, SHADER_ADD, page.pipelines[SHADER_ADD], resources, 1U);
	done = page_done(&page);
	check(done != 0, "the page is ready");

	started = seconds();
	for (index = 0U; index < SPEED_TIMES; index++)
		page_dispatch(&page, page.pipelines[SHADER_ADD], group, 0U, 1U, 1U);
	page_submit(&page, 1U, 1U);
	webgpu_client_flush(page.client);
	put = seconds() - started;
	done = page_done(&page);
	check(done != 0, "the dispatches are done");
	printf("speed: %u dispatches: page %.3f s, all %.3f s\n", SPEED_TIMES, put, seconds() - started);

	started = seconds();
	for (index = 0U; index < SPEED_TIMES; index++)
		page_write(&page, buffer.handle, 0U, bytes, sizeof(bytes));
	webgpu_client_flush(page.client);
	put = seconds() - started;
	done = page_done(&page);
	check(done != 0, "the writes are done");
	printf("speed: %u writeBuffer of 1 KiB: page %.3f s, all %.3f s\n", SPEED_TIMES, put, seconds() - started);

	check(page.errors == 0U, "the speed page raises no error");
	page_release(&page, group);
	webgpu_client_buffer_release(page.client, &buffer);
	page_close(&page);
}

/* Makes one Vulkan call that is wrong, for the layer to speak of. */
static int
provoke(void)
{
	struct webgpu_run_options options;
	struct webgpu_run run;
	VkBufferCreateInfo create;
	VkBuffer buffer;
	VkResult result;
	int error;

	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 1;
	memset(&options, 0, sizeof(options));
	memset(&run, 0, sizeof(run));
	options.origin = "https://provoke.example";
	error = webgpu_run_device_open(&options, &run);
	if (error != 0)
		return 1;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	result = vkCreateBuffer(run.device, &create, NULL, &buffer);
	if (result == VK_SUCCESS)
		vkDestroyBuffer(run.device, buffer, NULL);
	webgpu_run_device_close(&run);

	/* The layer's message is what the script looks for. */
	return 0;
}
