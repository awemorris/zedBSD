/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a drawing fence whose reset finds no memory: the
 * compositor's own operations, render thread, loss check and lines
 * (compose.c, render-thread.c, gpu-lost.c, memory-short.c) against a fake
 * queue whose vkResetFences refuses on chosen calls.  A refusal after a
 * job's fence was waited for leaves the job done and the reset for the
 * slot's next submission; the number said matches the refusals; a reset
 * that is refused again before a submission fails that job by its part, or
 * lets go of a GPU whose fences show it lost.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wall -Wextra -Werror -g -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all -Wl,--wrap=syslog -Wl,--wrap=openlog \
 *    -fsanitize=address,undefined tests/wayland-memory-reset-host-test.c \
 *    userland/desktop/wayland/render-thread.c userland/desktop/wayland/gpu-lost.c \
 *    userland/desktop/wayland/memory-short.c -o <out> -pthread -lm && ASAN_OPTIONS=detect_leaks=0 <out>
 */

#include "userland/desktop/wayland/compose.c"

#include <fcntl.h>
#include <stdarg.h>
#include <time.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The server and the compositor's state under test. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;

/* The reset calls made, how many the fake still refuses, with what, and whether it refuses only the odd ones. */
static unsigned test_resets;
static unsigned test_refusals;
static VkResult test_refusal;
static unsigned test_odd_only;

/* What the fake queue saw and the compositor told. */
static unsigned test_submits;
static unsigned test_fatals;
static char test_fatal_line[256];
static VkResult test_status;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fake queue, device and compositor parts. */
VkResult vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo *i) { (void)c; (void)i; return VK_SUCCESS; }
VkResult vkEndCommandBuffer(VkCommandBuffer c) { (void)c; return VK_SUCCESS; }
VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { (void)q; (void)n; (void)s; (void)f; test_submits++; return VK_SUCCESS; }
VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 a, uint64_t t) { (void)d; (void)n; (void)f; (void)a; (void)t; return VK_SUCCESS; }
VkResult vkGetFenceStatus(VkDevice d, VkFence f) { (void)d; (void)f; return test_status; }
void vkFreeCommandBuffers(VkDevice d, VkCommandPool p, uint32_t n, const VkCommandBuffer *c) { (void)d; (void)p; (void)n; (void)c; }
void vkDestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) { (void)d; (void)f; (void)a; }
void kwl_list_replay(const struct kwl_list *l, VkCommandBuffer c) { (void)l; (void)c; }
uint32_t kwl_list_things(const struct kwl_list *l) { (void)l; return 0U; }
void kwl_buffers_returned(struct kwl_server *s) { (void)s; }
void kwl_overlay_frame_done(struct kwl_server *s, struct kwl_frame_slot *slot, int r) { (void)s; (void)slot; (void)r; }
void kwl_heads_frame_skipped(struct kwl_server *s) { (void)s; }
void kwl_layers_complete(struct kwl_server *s, uint64_t g) { (void)s; (void)g; }
int kwl_log_frames(struct kwl_server *s) { (void)s; return 0; }
int kwl_input_secret(struct kwl_server *s) { (void)s; return 0; }
uint64_t kwl_log_count(uint64_t c, uint64_t s) { (void)s; return c; }
uint64_t kwl_milliseconds(void) { struct timespec n; (void)clock_gettime(CLOCK_MONOTONIC, &n); return (uint64_t)n.tv_sec * 1000U + (uint64_t)n.tv_nsec / 1000000U; }
uint64_t kwl_microseconds(void) { return kwl_milliseconds() * 1000U; }
uint64_t kwl_log_us(void) { return kwl_microseconds(); }
uint64_t kwl_cycles(void) { return kwl_microseconds(); }
void kwl_thread_wake(int d) { (void)d; }
void __wrap_openlog(const char *i, int o, int f) { (void)i; (void)o; (void)f; }
void __wrap_syslog(int priority, const char *format, ...) { (void)priority; (void)format; }

/* Keeps the last fatal line. */
void
kwl_fatal(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(test_fatal_line, sizeof(test_fatal_line), format, arguments);
	va_end(arguments);
	printf("%s\n", test_fatal_line);
	test_fatals++;
}

/* Refuses the calls it was told to. */
VkResult
vkResetFences(
	VkDevice d,
	uint32_t n,
	const VkFence *f)
{
	(void)d;
	(void)n;
	(void)f;

	test_resets++;
	if (test_refusals == 0U)
		return VK_SUCCESS;
	if (test_odd_only && (test_resets & 1U) == 0U)
		return VK_SUCCESS;

	test_refusals--;
	return test_refusal;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Takes the thread's messages until a picture completed (within 10 s), as the main loop applies them. */
static int
completed(
	struct kwl_render_thread *render)
{
	struct kwl_render_message *message;
	struct kwl_render_message *next;
	unsigned tries;
	int found;

	found = 0;
	for (tries = 0U; tries < 5000U && !found; tries++) {
		for (message = kwl_render_take(render); message != NULL; message = next) {
			next = message->next;
			if (message->kind == KWL_RENDER_COMPLETED) {
				found = 1;
				compose_message(&test_server, message);
			}
			free(message);
		}
		usleep(2000);
	}
	return found;
}

/* Draws one layer's picture in slot 0 and waits for its completion. */
static void
picture(
	struct kwl_render_thread *render)
{
	struct kwl_render_message *message;
	struct kwl_render_message *next;
	struct kwl_render_job job;
	uint64_t number;
	unsigned tries;
	int ready;

	/* Wants a picture and waits for the thread to be ready. */
	kwl_render_set_want(render, KWL_RENDER_LAYER, NULL, 0U, &number);
	ready = 0;
	for (tries = 0U; tries < 5000U && !ready; tries++) {
		for (message = kwl_render_take(render); message != NULL; message = next) {
			next = message->next;
			if (message->kind == KWL_RENDER_READY)
				ready = 1;
			free(message);
		}
		usleep(2000);
	}

	check(ready, "the thread is ready");

	/* The list; the picture completes. */
	memset(&job, 0, sizeof(job));
	job.number = number;
	job.kind = KWL_RENDER_LAYER;
	test_compose.slots[0].bake = 1U;
	kwl_render_answer(render, number, KWL_RENDER_ANSWER_LIST, &job);
	check(completed(render), "the picture came back");
}

/* Starts a case from a clean state. */
static void
case_start(
	unsigned refusals,
	VkResult refusal,
	unsigned odd_only,
	VkResult status)
{
	test_server.failed = 0;
	test_server.gpu_state = KWL_GPU_RUNNING;
	test_compose.slots[0].fence_stale = 0U;
	test_resets = 0U;
	test_submits = 0U;
	test_fatals = 0U;
	test_fatal_line[0] = '\0';
	test_refusals = refusals;
	test_refusal = refusal;
	test_odd_only = odd_only;
	test_status = status;
}

int
main(void)
{
	struct kwl_render_ops ops;
	struct kwl_render_thread *render;
	uint32_t before;
	unsigned job;
	int pipes[2];

	/* The compositor's server, the render thread with the compositor's own operations. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	test_server.compose = &test_compose;
	test_compose.resets_short = &test_server.short_count[KWL_SHORT_RESET];
	test_compose.device = (VkDevice)1;
	(void)pthread_mutex_init(&test_compose.queue_lock, NULL);
	memset(&ops, 0, sizeof(ops));
	ops.run = compose_op_run;
	ops.wait = compose_op_wait;
	ops.submit_task = compose_op_submit_task;
	ops.wait_task = compose_op_wait_task;
	ops.now_us = kwl_log_us;
	check(pipe(pipes) == 0, "pipe");
	(void)fcntl(pipes[1], F_SETFL, O_NONBLOCK);
	render = &test_compose.render;
	check(kwl_render_init(render, &ops, &test_compose, pipes[1]) == 0, "init");
	check(kwl_render_start(render) == 0, "start");

	/* No refusal: one reset, nothing counted, nothing said. */
	case_start(0U, VK_SUCCESS, 0U, VK_NOT_READY);
	picture(render);
	kwl_memory_short_report(&test_server);
	check(test_server.failed == 0 && test_submits == 1U && test_resets == 1U, "no refusal: one submission and one reset");
	check(test_server.short_count[KWL_SHORT_RESET] == 0U, "no refusal: nothing counted");

	/* The wait's reset refused three times, device memory: every job goes on, each reset done before its next submission. */
	case_start(3U, VK_ERROR_OUT_OF_DEVICE_MEMORY, 1U, VK_NOT_READY);
	for (job = 0U; job < 4U; job++) {
		picture(render);
		kwl_memory_short_report(&test_server);
	}
	check(test_server.failed == 0 && test_fatals == 0U && test_submits == 4U, "three refusals: the compositor goes on");
	check(test_server.short_count[KWL_SHORT_RESET] == 3U, "three refusals: three counted");
	check(test_resets == 7U && test_compose.slots[0].fence_stale == 0U, "the fence was reset before each following submission");

	/* The same with host memory. */
	before = test_server.short_count[KWL_SHORT_RESET];
	case_start(3U, VK_ERROR_OUT_OF_HOST_MEMORY, 1U, VK_NOT_READY);
	for (job = 0U; job < 4U; job++)
		picture(render);
	check(test_server.failed == 0 && test_server.short_count[KWL_SHORT_RESET] == before + 3U, "host memory: the compositor goes on, three more counted");

	/* Refused always: the job completes, the next one's reset before its submission fails it as a reset. */
	before = test_server.short_count[KWL_SHORT_RESET];
	case_start(1000U, VK_ERROR_OUT_OF_DEVICE_MEMORY, 0U, VK_NOT_READY);
	picture(render);
	check(test_server.failed == 0 && test_fatals == 0U, "the first job still completes");
	picture(render);
	check(test_server.failed != 0 && test_fatals == 1U && test_submits == 1U, "the next job is not submitted and fails");
	check(strstr(test_fatal_line, "operation=reset") != NULL, "the failure names the reset");
	check(test_server.short_count[KWL_SHORT_RESET] == before + 1U, "only the wait's refusal counted");

	/* A lost device can answer the reset so too: the fence's status tells it at once, and the GPU is let go of. */
	before = test_server.short_count[KWL_SHORT_RESET];
	case_start(1U, VK_ERROR_OUT_OF_DEVICE_MEMORY, 0U, VK_ERROR_DEVICE_LOST);
	test_compose.slots[0].fence = (VkFence)1;
	picture(render);
	check(test_server.failed == 0 && test_fatals == 0U && test_server.gpu_state == KWL_GPU_LOST_PENDING, "a lost GPU is let go of");
	check(test_server.short_count[KWL_SHORT_RESET] == before && test_compose.slots[0].fence_stale == 0U, "a lost GPU is no shortage");

	/* The number said at the end is what was counted. */
	kwl_memory_short_total(&test_server);
	check(test_server.short_taken[KWL_SHORT_RESET] == 7U, "seven refusals in all");

	kwl_render_stop(render);
	printf("memory reset host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
