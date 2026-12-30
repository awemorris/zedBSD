/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's answer to the loss of the GPU.
 *
 * The kernel resets a GPU only once every open of its node is closed, so a
 * compositor that keeps its device open through a reset holds the reset
 * back until the kernel gives up on it.  The compositor therefore lets go
 * of every GPU object and open when it finds the device lost, asks
 * whether the device is back, and builds the compositor's GPU state again
 * when it is.  The clients stay connected meanwhile, so the session goes
 * on.
 *
 * This file holds the finding of a loss (a failed call that names it, or a
 * failure that the frame fences show to be one) and the state the main
 * thread follows afterwards (enum kwl_gpu_state in kwl.h):
 *
 *   RUNNING -> LOST_PENDING -> RELEASED -> PROBING -> RUNNING
 *
 * Only the main thread finds a loss and moves the state.
 *
 * A compositor that sessiond started and that finds no physical device at
 * its start (kwl_compose_open answers ENODEV) opens again with the same
 * waits for a bounded time before it gives up (kwl_gpu_start_wait); this
 * happens before RUNNING, so it does not touch the state.
 */

#include "kwl.h"
#include "compose.h"
#include "netdisp.h"
#include "record.h"
#include "desktop.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* How long the compositor waits for the device to come back before it gives up, in milliseconds. */
#define GPU_LOST_LIMIT_MS	60000U

/*
 * How long a compositor that sessiond started waits at its start for a GPU
 * to be openable, in milliseconds.  A GPU that failed and is still held
 * open by a process that has not gone yet is reset by the first open after
 * the last holder left, so the start asks again until then.  The time runs
 * from the wait's beginning, after the start's first open, and the last
 * open, which may itself run the recovery reset (about 7 s on a Radeon),
 * begins before the limit and ends after it.  The longest start is
 * therefore the first open, plus this limit, plus the last open (about 29 s
 * on such a hardware, with the startup before it): it ends inside the 60 s
 * that sessiond waits for the greeter's and a session's READY, and may pass
 * the 30 s wait for a greeter after a Log Out (GREETER_READY_MS) only when
 * the GPU failed and nobody holds it.
 */
#define GPU_START_LIMIT_MS	15000U

/* The most questions the start asks, so that a clock that fails (all looks equal) cannot make the wait endless. */
#define GPU_START_TRIES_MAX	32U

/* The wait before the second question, and the longest wait between questions (milliseconds); the wait doubles from the first to the longest. */
#define GPU_PROBE_FIRST_MS	250U
#define GPU_PROBE_LONGEST_MS	2000U

/*
 * The question thread's record, shared by the main thread and the one
 * thread that asks (never more than one runs): idle, asking, or answered.
 * The record is static because a thread blocked in the kernel while the
 * compositor ends is left to the process's end.
 */
#define GPU_PROBE_IDLE		0U
#define GPU_PROBE_ASKING	1U
#define GPU_PROBE_ANSWERED	2U

static pthread_mutex_t gpu_probe_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned gpu_probe_phase;
static unsigned gpu_probe_devices;
static int gpu_probe_result;
static int gpu_probe_wake;

static void gpu_drop_client(struct kwl_server *server, struct kwl_client *client);
static void gpu_drop_surface(struct kwl_server *server, struct kwl_object *surface);
static void gpu_reconfigure(struct kwl_server *server);
static void gpu_probe_start(struct kwl_server *server);
static void *gpu_probe_run(void *argument);
static int gpu_probe_take(unsigned *devices, int *result);
static unsigned gpu_backoff_next(unsigned backoff);
static void gpu_restore(struct kwl_server *server, uint64_t now);

/*
 * Records that the GPU was lost and wakes the event loop to let go of it.
 *
 * A loss found while the state is not RUNNING is already being answered
 * and changes nothing.  site names the call that found it and result is
 * what that call reported; both are only for the log.
 */
void
kwl_gpu_lost(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	/* The loss already being answered is not found again. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return;

	/*
	 * LOST_PENDING asks the next pass of the event loop to let go of the
	 * device; the passes before it only stop using it.
	 */
	server->gpu_state = KWL_GPU_LOST_PENDING;
	server->gpu_lost_ms = kwl_milliseconds();
	server->gpu_lost_site = site;
	server->gpu_lost_result = (int)result;
	server->gpu_lost_count++;
	printf("KWL GPU lost site=%s result=%d\n", site, (int)result);

	/* The loop may be asleep in its poll; the let-go waits for a pass. */
	kwl_thread_wake(server->wake[1]);
}

/*
 * Tells whether the frame fences show the device lost: 1 when any frame
 * slot's fence reports VK_ERROR_DEVICE_LOST, otherwise 0.
 *
 * A call that fails after the loss may report an ordinary error (the
 * wrappers of libvulkan turn a loss into the error the command lists), so
 * the fences, which always name a loss, settle what such a failure was.
 */
int
kwl_gpu_lost_confirm(
	struct kwl_compose *compose)
{
	VkResult status;
	unsigned index;

	/* Without a device nothing can be asked. */
	if (compose == NULL || compose->device == VK_NULL_HANDLE)
		return 0;

	/* Each frame slot's fence in turn. */
	for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
		/* A slot with no fence made has nothing to tell. */
		if (compose->slots[index].fence == VK_NULL_HANDLE)
			continue;

		/* The fence's state, without waiting. */
		status = vkGetFenceStatus(compose->device, compose->slots[index].fence);
		if (status == VK_ERROR_DEVICE_LOST)
			return 1;
	}

	/* Succeeded: no fence names a loss. */
	return 0;
}

/*
 * Tells whether a failed call was the GPU's loss, and records the loss
 * when it was: 1 for a loss (the caller does not fail the compositor), 0
 * for any other failure.
 *
 * A call that reported VK_ERROR_DEVICE_LOST is a loss at once; any other
 * result is a loss when the frame fences say so.  A loss already
 * recorded makes every later failure a part of it.
 */
int
kwl_gpu_lost_check(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	int confirmed;

	/* A headless compositor's device is not reopened: its loss ends the compositor as any failure does. */
	if (server->headless)
		return 0;

	/* A loss being answered already explains every failure after it. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return 1;

	/* The call named the loss itself. */
	if (result == VK_ERROR_DEVICE_LOST) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Any other result is a loss only when the fences show one. */
	confirmed = kwl_gpu_lost_confirm(server->compose);
	if (confirmed) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Succeeded: the failure is not a loss. */
	return 0;
}

/*
 * Lets go of every GPU object and open the compositor holds, so that the
 * kernel may reset the device, and keeps the clients connected.
 *
 * It runs from the top of an event-loop pass while the state is
 * LOST_PENDING.  The frame in flight finishes first (its fence reports the
 * loss at once), then each client's images go, then the compositor's own
 * state with its Vulkan instance.  The clients' buffers stay as buffers
 * without an image, keeping their size (kwl_buffer_size); a wl_shm
 * surface is copied again when the GPU is back.
 * The state is RELEASED when it returns, and every window is configured
 * again so that its client draws and finds its own GPU lost.
 */
void
kwl_gpu_release(
	struct kwl_server *server)
{
	struct kwl_client *client;
	uint64_t started;

	/* The let-go is timed from here. */
	started = kwl_milliseconds();

	/* The frame in flight completes (it fails at once on a lost device) before the clients' images it samples go. */
	kwl_compose_quiesce(server);

	/* The captures give back what they hold of the device. */
	kwl_shot_close(server);
	kwl_screenshot_close(server);
	kwl_record_gpu_gone(server);

	/* Each client's images and copies of its wl_shm images go; the clients stay connected. */
	for (client = server->clients; client != NULL; client = client->next)
		gpu_drop_client(server, client);

	/* The gone clients' buffers still waiting are let go before the device. */
	kwl_retire_flush(server);

	/* The network displays' discovery ends, and the swapchain and the device go with their instance: no open of the GPU is left. */
	kwl_netdisp_stop(server);
	kwl_compose_close(server);

	/* Nothing is drawn until the device is back; the frame the loss left owed is not. */
	server->dirty = 0;
	server->damaged = 0;
	server->gpu_state = KWL_GPU_RELEASED;

	/* No output is open: the output the next opening makes is the first of a new device, and the desktop answers its callbacks meanwhile. */
	server->windowed = 0;
	printf("KWL GPU released ms=%llu\n", (unsigned long long)(kwl_milliseconds() - started));

	/* The first question is asked at once: the open of an idle node is what makes the kernel reset it. */
	server->gpu_released_ms = kwl_milliseconds();
	server->gpu_probe_ms = server->gpu_released_ms;
	server->gpu_backoff_ms = GPU_PROBE_FIRST_MS;

	/* The windows are asked to draw, so that their clients present and find their own GPU lost. */
	gpu_reconfigure(server);
}

/*
 * Lets go of the images of every buffer and surface of a client.
 */
static void
gpu_drop_client(
	struct kwl_server *server,
	struct kwl_client *client)
{
	struct kwl_object *object;

	/* Each object of the client. */
	for (object = client->objects; object != NULL; object = object->next) {
		/* A GPU buffer's image and its overlay hold go; the buffer stays, without an image. */
		if (object->kind == KWL_BUFFER && object->import != NULL) {
			kwl_overlay_buffer_release(server, object);
			kwl_import_destroy(object);
		}

		/* The count of drawings that read a buffer was of the compositor that is gone; the next one counts from zero again. */
		if (object->kind == KWL_BUFFER)
			object->read_drawing = 0U;

		/* A surface's copy of its wl_shm image goes. */
		if (object->kind == KWL_SURFACE)
			gpu_drop_surface(server, object);
	}
}

/*
 * Lets go of a surface's copy of its wl_shm image and marks the image to
 * be copied again from its buffer when the GPU is back.
 */
static void
gpu_drop_surface(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	/* The copy the frames sampled. */
	kwl_shm_image_destroy(server, surface);

	/* The committed buffer is the picture to copy again, when it is a wl_shm one. */
	if (surface->current != NULL && surface->current->shm != NULL)
		surface->shm_upload = 1;
}

/*
 * Sends every configured window its configure again.
 */
static void
gpu_reconfigure(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *top;
	int error;

	/* The desktop's surface has its own configure. */
	kwl_desktop_reconfigure(server);

	/* Each client that can hear. */
	for (client = server->clients; client != NULL; client = client->next) {
		/* A failed client hears nothing. */
		if (client->fatal)
			continue;

		/* Each of its configured windows. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* Only a configured toplevel's surface. */
			if (surface->kind != KWL_SURFACE || surface->dead || surface->role == NULL || !surface->configured)
				continue;
			top = surface->role->top;
			if (top == NULL || top->kind != KWL_TOPLEVEL)
				continue;

			/* The configure with the size the window has; a client that cannot take it is failed at its next request. */
			error = kwl_window_send_configure(surface);
			if (error != 0)
				printf("KWL GPU configure errno=%d\n", error);
		}
	}
}

/*
 * Follows the device's return from the top of each event-loop pass.
 *
 * While the state is RELEASED a thread is started when the next question
 * is due; while it is PROBING the thread's answer is taken: a device found
 * builds the compositor's GPU state again, any other answer waits longer
 * (250 ms doubling to 2 s) and asks again.  A device still away after
 * GPU_LOST_LIMIT_MS ends the compositor as a lost GPU did before.
 */
void
kwl_gpu_tick(
	struct kwl_server *server,
	uint64_t now)
{
	unsigned devices;
	int result;
	int answered;
	uint64_t limit;
	uint64_t at;

	/* Only the passes between the let-go and the return. */
	if (server->gpu_state != KWL_GPU_RELEASED && server->gpu_state != KWL_GPU_PROBING)
		return;

	/* The limit: the device has not come back. */
	limit = server->gpu_released_ms + GPU_LOST_LIMIT_MS;
	if (now >= limit) {
		kwl_fatal("KWL FAILED site=gpu-lost errno=%d waited_ms=%llu", ENODEV, (unsigned long long)(now - server->gpu_released_ms));
		server->failed = 1;
		return;
	}

	/* The answer of the question asked. */
	if (server->gpu_state == KWL_GPU_PROBING) {
		answered = gpu_probe_take(&devices, &result);

		/* The thread is still asking (the kernel makes it wait while it resets the device); the limit's time wakes the loop. */
		if (!answered) {
			kwl_timer_wake_at(server, &server->gpu_probe_timer, "gpu-probe", limit);
			return;
		}

		/* A device was found: the compositor is built on it again. */
		if (devices != 0U) {
			gpu_restore(server, now);
			return;
		}

		/* None yet (an open of the node remains, or the reset is not done): asks again later. */
		printf("KWL GPU probe devices=0 result=%d waited_ms=%llu\n", result, (unsigned long long)(now - server->gpu_released_ms));
		server->gpu_state = KWL_GPU_RELEASED;
		server->gpu_probe_ms = now + server->gpu_backoff_ms;
		server->gpu_backoff_ms = gpu_backoff_next(server->gpu_backoff_ms);
	}

	/* The question is due: a thread asks it. */
	if (now >= server->gpu_probe_ms) {
		gpu_probe_start(server);
		kwl_timer_wake_at(server, &server->gpu_probe_timer, "gpu-probe", limit);
		return;
	}

	/* The loop wakes when the next question is due, or at the limit. */
	at = server->gpu_probe_ms;
	if (at > limit)
		at = limit;
	kwl_timer_wake_at(server, &server->gpu_probe_timer, "gpu-probe", at);
}

/*
 * Starts the thread that asks whether the device is back.  A thread that
 * cannot be made counts as an answer of no device, so that the question is
 * asked again later.
 */
static void
gpu_probe_start(
	struct kwl_server *server)
{
	int error;

	/* The record is made ready before the thread can use it. */
	pthread_mutex_lock(&gpu_probe_lock);

	gpu_probe_phase = GPU_PROBE_ASKING;
	gpu_probe_devices = 0U;
	gpu_probe_result = 0;
	gpu_probe_wake = server->wake[1];

	pthread_mutex_unlock(&gpu_probe_lock);
	server->gpu_state = KWL_GPU_PROBING;

	/* The thread: the kernel's open of the node may wait for a reset, which the event loop must not do. */
	error = kwl_thread_start_detached("gpu-probe", gpu_probe_run, NULL);
	if (error != 0) {
		/* Answered as no device; the loop's next pass asks again after the wait. */
		pthread_mutex_lock(&gpu_probe_lock);

		gpu_probe_phase = GPU_PROBE_ANSWERED;
		gpu_probe_result = -error;

		pthread_mutex_unlock(&gpu_probe_lock);
		kwl_thread_wake(server->wake[1]);
	}
}

/*
 * The question thread: makes an instance with no extension, counts its
 * physical devices, destroys the instance, and tells the main thread.  An
 * instance is what opens the node, so the kernel resets a device nobody
 * holds when this opens it.
 */
static void *
gpu_probe_run(
	void *argument)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkInstance instance;
	VkResult result;
	uint32_t count;
	int wake;

	/* The instance, in Vulkan 1.0 as the compositor's own is. */
	(void)argument;
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "wayland-probe";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	instance = VK_NULL_HANDLE;
	count = 0U;
	result = vkCreateInstance(&info, NULL, &instance);

	/* The devices it can see (none while another open of the node remains). */
	if (result == VK_SUCCESS) {
		result = vkEnumeratePhysicalDevices(instance, &count, NULL);
		vkDestroyInstance(instance, NULL);
	}

	/* Told to the main thread, with the wake pipe saved before the answer lets it start another. */
	pthread_mutex_lock(&gpu_probe_lock);

	wake = gpu_probe_wake;
	gpu_probe_devices = count;
	gpu_probe_result = (int)result;
	gpu_probe_phase = GPU_PROBE_ANSWERED;

	pthread_mutex_unlock(&gpu_probe_lock);
	kwl_thread_wake(wake);
	kwl_thread_ended("gpu-probe");

	/* Succeeded: the thread ends. */
	return NULL;
}

/*
 * Takes the answer of the question, when there is one: returns 1 with the
 * number of devices and the result, or 0 while the thread still asks.  The
 * record is idle after an answer taken.
 */
static int
gpu_probe_take(
	unsigned *devices,
	int *result)
{
	int answered;

	/* The record under its lock. */
	answered = 0;
	pthread_mutex_lock(&gpu_probe_lock);

	if (gpu_probe_phase == GPU_PROBE_ANSWERED) {
		*devices = gpu_probe_devices;
		*result = gpu_probe_result;
		gpu_probe_phase = GPU_PROBE_IDLE;
		answered = 1;
	}

	pthread_mutex_unlock(&gpu_probe_lock);
	return answered;
}

/*
 * The wait after one that was this long (milliseconds): twice as long, up
 * to the longest.
 */
static unsigned
gpu_backoff_next(
	unsigned backoff)
{
	/* Twice as long. */
	backoff *= 2U;

	/* Not longer than the longest. */
	if (backoff > GPU_PROBE_LONGEST_MS)
		backoff = GPU_PROBE_LONGEST_MS;

	/* Succeeded: the next wait. */
	return backoff;
}

/*
 * Waits once for a number of milliseconds; an interrupted wait ends early,
 * and the caller looks at the time again.
 */
static void
gpu_start_pause(
	unsigned milliseconds)
{
	struct timespec length;

	/* The length as seconds and nanoseconds. */
	length.tv_sec = (time_t)(milliseconds / 1000U);
	length.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&length, NULL);
}

/*
 * Asks again for a device at the compositor's start, after
 * kwl_compose_open found none (ENODEV), for up to GPU_START_LIMIT_MS: the
 * waits are the questions' (250 ms doubling to 2 s), and the open that
 * follows each one is the question, run here because no client or loop
 * exists yet.  Only a compositor that sessiond started waits (a greeter or
 * one with a control descriptor), and not when the system names why there
 * is no GPU (permission, a start that was held back) or when the compositor
 * is headless.  stopped answers whether the compositor was asked to end.
 * Succeeded: 0 with the compositor open.  ENODEV: no device within the
 * limit (or none worth waiting for).  EINTR: stopped.  Any other value is
 * the open's own failure, which is not waited for.
 */
int
kwl_gpu_start_wait(
	struct kwl_server *server,
	int (*stopped)(void))
{
	char reason[256];
	uint64_t started;
	uint64_t waited;
	unsigned backoff;
	unsigned pause;
	unsigned tries;
	int error;

	/* Only a start by sessiond waits, and only when no reason for the lack of a GPU is known. */
	if (server->headless)
		return ENODEV;
	if (!server->greeter && server->control_fd < 0)
		return ENODEV;
	if (kl_backend_gpu_unavailable_reason(reason, sizeof(reason)) == 0)
		return ENODEV;

	/* The questions start at once with the first wait. */
	started = kwl_milliseconds();
	backoff = GPU_PROBE_FIRST_MS;
	tries = 0U;
	for (;;) {
		/* The limit. */
		waited = kwl_milliseconds() - started;
		if (waited >= GPU_START_LIMIT_MS || tries >= GPU_START_TRIES_MAX)
			break;

		/* The wait before the next question, not past the limit. */
		pause = backoff;
		if ((uint64_t)pause > GPU_START_LIMIT_MS - waited)
			pause = (unsigned)(GPU_START_LIMIT_MS - waited);
		printf("KWL GPU start-wait devices=0 tries=%u waited_ms=%llu next_ms=%u\n", tries, (unsigned long long)waited, pause);
		gpu_start_pause(pause);

		/* A request to end ends the wait. */
		if (stopped() != 0) {
			printf("KWL GPU start-wait stopped tries=%u\n", tries);
			return EINTR;
		}

		/* The question: the open itself, which runs the device's recovery when it is the first after the last holder left. */
		backoff = gpu_backoff_next(backoff);
		tries++;
		error = kwl_compose_open(server);
		if (error == 0) {
			waited = kwl_milliseconds() - started;
			printf("KWL GPU start-found tries=%u waited_ms=%llu\n", tries, (unsigned long long)waited);
			return 0;
		}

		/* A failure other than the lack of a device is the start's failure. */
		if (error != ENODEV)
			return error;

		/* Nothing is to be left behind between the questions. */
		if (server->compose != NULL)
			kwl_compose_close(server);
	}

	/* A request to end that came during the last open is the end's, not a lack of a GPU. */
	if (stopped() != 0) {
		printf("KWL GPU start-wait stopped tries=%u\n", tries);
		return EINTR;
	}

	/* The limit came: the start fails, with the reason in the log and on the terminal. */
	printf("KWL GPU start-gave-up tries=%u waited_ms=%llu\n", tries, (unsigned long long)waited);
	printf("KWL COMPOSE reason=\"no GPU could be opened for %u s (a GPU that failed and is still in use, or whose reset failed, is one possible cause)\"\n", GPU_START_LIMIT_MS / 1000U);
	fprintf(stderr, "wayland: the desktop cannot start: no GPU could be opened for %u s (a GPU that failed and is still in use, or whose reset failed, is one possible cause)\n", GPU_START_LIMIT_MS / 1000U);
	return ENODEV;
}

/*
 * Builds the compositor's GPU state again on the device that came back, the
 * way the start did: the Vulkan device and its objects, the capture's
 * socket and the network displays.  The output opens at the next pass of
 * the scheduler (windowed is 0), the wl_shm images are copied again there,
 * and every window is configured again to draw.  A device that cannot be
 * opened is let go of at once and asked about again later.
 */
static void
gpu_restore(
	struct kwl_server *server,
	uint64_t now)
{
	int error;

	/* The device and what is made on it; the open is the same one the start does. */
	error = kwl_compose_open(server);
	if (error != 0) {
		/* Whatever was made is let go of, so that no open of the node is left behind. */
		printf("KWL GPU restore failed errno=%d waited_ms=%llu\n", error, (unsigned long long)(now - server->gpu_released_ms));
		kwl_compose_close(server);
		server->gpu_state = KWL_GPU_RELEASED;
		server->gpu_probe_ms = now + server->gpu_backoff_ms;
		server->gpu_backoff_ms = gpu_backoff_next(server->gpu_backoff_ms);
		return;
	}

	/* The capture's socket and the network displays, as at the start. */
	kwl_shot_open(server);
	if (!server->headless && !server->greeter)
		kwl_netdisp_start(server);

	/* The next pass opens the output and draws the whole scene. */
	server->gpu_state = KWL_GPU_RUNNING;
	server->gpu_backoff_ms = GPU_PROBE_FIRST_MS;
	kwl_timer_wake_at(server, &server->gpu_probe_timer, "gpu-probe", UINT64_MAX);
	server->dirty = 1;
	server->damaged = 1;
	printf("KWL GPU restored ms=%llu waited_ms=%llu\n", (unsigned long long)(now - server->gpu_lost_ms), (unsigned long long)(now - server->gpu_released_ms));

	/* The windows draw again (a wl_shm window's copy is made at that pass). */
	gpu_reconfigure(server);
}
