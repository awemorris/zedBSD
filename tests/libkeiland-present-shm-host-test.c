/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what keiui_shm_present (userland/desktop/libkeiland/ui/
 * present-shm.c) reports: 0 for a frame given to the compositor, EBUSY when
 * the compositor still reads both buffers (never EAGAIN, which asks for a
 * resize), the buffer's own errno value when it cannot be made, and 0 again
 * once the compositor gave a buffer back.  The wayland calls are stubs.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/libkeiland/ui -Iuserland/desktop/include \
 *    tests/libkeiland-present-shm-host-test.c -o <out> && <out>
 */

#include "userland/desktop/libkeiland/ui/present-shm.c"

#include <stdlib.h>

/* The stubs' state: what the pool's creation answers, what was shown, and the release listener of the last buffer made. */
static int stub_pool_fails;
static unsigned stub_commits;
static unsigned stub_made;
static const struct wl_buffer_listener *stub_listener;
static void *stub_listener_data[4];
static struct wl_buffer *stub_buffers[4];
static unsigned stub_wakes;

/* The checks made and the checks that failed. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *name);

struct wl_shm_pool *
wl_shm_create_pool(
	struct wl_shm *object,
	int32_t fd,
	int32_t size)
{
	(void)object;
	(void)fd;
	(void)size;
	if (stub_pool_fails)
		return NULL;
	return (struct wl_shm_pool *)(uintptr_t)0x10U;
}

struct wl_buffer *
wl_shm_pool_create_buffer(
	struct wl_shm_pool *object,
	int32_t offset,
	int32_t width,
	int32_t height,
	int32_t stride,
	uint32_t format)
{
	(void)object;
	(void)offset;
	(void)width;
	(void)height;
	(void)stride;
	(void)format;
	stub_made++;
	return (struct wl_buffer *)(uintptr_t)(0x100U + stub_made);
}

void
wl_shm_pool_destroy(
	struct wl_shm_pool *object)
{
	(void)object;
}

int
wl_buffer_add_listener(
	struct wl_buffer *object,
	const struct wl_buffer_listener *listener,
	void *data)
{
	unsigned slot;

	slot = stub_made - 1U;
	stub_listener = listener;
	stub_listener_data[slot] = data;
	stub_buffers[slot] = object;
	return 0;
}

void
wl_buffer_destroy(
	struct wl_buffer *object)
{
	(void)object;
}

void
wl_surface_attach(
	struct wl_surface *object,
	struct wl_buffer *buffer,
	int32_t x,
	int32_t y)
{
	(void)object;
	(void)buffer;
	(void)x;
	(void)y;
}

void
wl_surface_damage_buffer(
	struct wl_surface *object,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)object;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
wl_surface_commit(
	struct wl_surface *object)
{
	(void)object;
	stub_commits++;
}

void
keiui_window_wake(
	struct kl_window *window)
{
	(void)window;
	stub_wakes++;
}

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	static uint32_t pixels[8 * 8];
	struct kl_window *window;
	int error;

	window = calloc(1, sizeof(*window));
	if (window == NULL)
		return 1;
	window->shm = (struct wl_shm *)(uintptr_t)0x1U;
	window->shm_width = 8U;
	window->shm_height = 8U;

	/* Two frames fit the two buffers. */
	error = keiui_shm_present(window, pixels, 8U);
	check(error == 0, "first frame is shown");
	error = keiui_shm_present(window, pixels, 8U);
	check(error == 0, "second frame is shown");
	check(stub_commits == 2U, "both frames were committed");

	/* A third one has no buffer: EBUSY, nothing committed, and not the swapchain's EAGAIN. */
	error = keiui_shm_present(window, pixels, 8U);
	check(error == EBUSY, "third frame is EBUSY");
	check(error != EAGAIN, "busy is not EAGAIN");
	check(stub_commits == 2U, "a busy frame commits nothing");
	error = keiui_shm_present(window, pixels, 8U);
	check(error == EBUSY, "a busy window stays EBUSY until a buffer is given back");

	/* The compositor gives a buffer back: the next frame is shown. */
	check(stub_listener != NULL && stub_listener->release != NULL, "the buffers listen for the release");
	stub_listener->release(stub_listener_data[0], stub_buffers[0]);
	check(stub_wakes == 1U, "a release wakes the window");
	error = keiui_shm_present(window, pixels, 8U);
	check(error == 0, "a frame is shown after a release");
	check(stub_commits == 3U, "that frame was committed");

	/* A buffer that cannot be made reports why (a size change remakes the freed one). */
	stub_listener->release(stub_listener_data[1], stub_buffers[1]);
	window->shm_width = 4U;
	window->shm_height = 4U;
	stub_pool_fails = 1;
	error = keiui_shm_present(window, pixels, 8U);
	check(error == ENOMEM, "a pool that cannot be made is ENOMEM");
	check(error != EAGAIN && error != EBUSY, "that is neither EAGAIN nor EBUSY");
	stub_pool_fails = 0;
	error = keiui_shm_present(window, pixels, 8U);
	check(error == 0, "the buffer is made once the pool can be");

	/* The result. */
	printf("%s: %u checks, %u failures\n", failures == 0U ? "PASS" : "FAIL", checks, failures);
	return failures == 0U ? 0 : 1;
}

/*
 * Counts a check and tells when it failed.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", name);
	}
}
