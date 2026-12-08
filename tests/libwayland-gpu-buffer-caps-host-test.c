/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of libwayland's kl_gpu_buffer_v1.overlay_caps event (version
 * 4): the test plays the compositor on one end of a socket pair, writes
 * the event by hand, and checks that the typed listener receives the six
 * uints as sent (with values of 2^31 and more).
 *
 * The Wayland headers are on the include path as for
 * tests/libwayland-generic-host-test.c (INCLUDE is a directory of links to
 * userland/desktop/include/wayland and the headers beside it; SOURCES is
 * every .c file of userland/desktop/libwayland):
 *
 *   CC -std=gnu99 -O2 -Wall -Wextra -Werror -IINCLUDE -I. SOURCES \
 *      tests/libwayland-gpu-buffer-caps-host-test.c \
 *      -lpthread -o build/tmp/libwayland-gpu-buffer-caps-host-test
 *
 * It prints one line for each failed check and
 * "libwayland-gpu-buffer-caps-host-test: PASS (N checks)" or "... FAIL".
 */

#include <wayland/wayland-client.h>
#include "userland/desktop/libwayland/keiland-gpu-buffer-v1-client-protocol.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The identity the test's factory gets: the first after wl_display. */
#define CAPS_OBJECT_ID		2U

/* How long the test may wait for the library, in seconds. */
#define CAPS_TIME_LIMIT		10U

/* How many times the test lets the library read and dispatch the socket. */
#define CAPS_DISPATCH_TRIES	4

/* What the listener saw, and the checks; the listener's data. */
struct caps_state {
	uint32_t values[6];
	int seen;
	int checks;
	int failures;
};

static void caps_overlay(void *data, struct kl_gpu_buffer_v1 *object, uint32_t formats, uint32_t flags, uint32_t max_src_width, uint32_t max_src_height, uint32_t max_dst_width, uint32_t max_dst_height);
static void caps_check(struct caps_state *state, int passed, const char *what);

/* The factory's listener. */
static const struct kl_gpu_buffer_v1_listener caps_listener = {
	caps_overlay,
};

/*
 * Sends the event and checks what the listener received.
 */
int
main(void)
{
	static const uint32_t sent[6] = { 4U, 1U, 0x80000000U, 4320U, 0xffffffffU, 1080U };
	struct caps_state state;
	struct kl_gpu_buffer_v1 *factory;
	struct wl_display *display;
	uint32_t words[8];
	ssize_t written;
	int sockets[2];
	int error;
	int tries;
	int dispatched;
	int index;

	/* Bounds the run, so a library that never delivers cannot hang the test. */
	alarm(CAPS_TIME_LIMIT);

	/* Connects the library to one end of a socket pair; the test is the other end. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, sockets);
	if (error != 0) {
		perror("socketpair");
		return 1;
	}
	display = wl_display_connect_to_fd(sockets[0]);
	if (display == NULL) {
		perror("wl_display_connect_to_fd");
		return 1;
	}

	/* The factory at the interface's version (4), with the typed listener. */
	memset(&state, 0, sizeof(state));
	factory = (struct kl_gpu_buffer_v1 *)wl_proxy_create((struct wl_proxy *)display, &kl_gpu_buffer_v1_interface);
	if (factory == NULL) {
		perror("wl_proxy_create");
		return 1;
	}
	caps_check(&state, kl_gpu_buffer_v1_get_version(factory) == 4U, "factory version 4");
	caps_check(&state, wl_proxy_get_id((struct wl_proxy *)factory) == CAPS_OBJECT_ID, "factory id");
	error = kl_gpu_buffer_v1_add_listener(factory, &caps_listener, &state);
	if (error != 0) {
		fprintf(stderr, "kl_gpu_buffer_v1_add_listener failed\n");
		return 1;
	}

	/* The event: header, then the six uints. */
	words[0] = CAPS_OBJECT_ID;
	words[1] = ((uint32_t)sizeof(words) << 16) | KL_GPU_BUFFER_V1_OVERLAY_CAPS;
	memcpy(&words[2], sent, sizeof(sent));
	written = write(sockets[1], words, sizeof(words));
	if (written != (ssize_t)sizeof(words)) {
		perror("write");
		return 1;
	}

	/* Lets the library read and deliver it. */
	for (tries = 0; tries < CAPS_DISPATCH_TRIES && !state.seen; tries++) {
		dispatched = wl_display_dispatch(display);
		if (dispatched < 0) {
			perror("wl_display_dispatch");
			return 1;
		}
	}

	/* Delivered once, every argument as sent. */
	caps_check(&state, state.seen == 1, "delivered once");
	for (index = 0; index < 6; index++)
		caps_check(&state, state.values[index] == sent[index], "argument as sent");

	/* Releases the factory and the connection. */
	wl_proxy_destroy((struct wl_proxy *)factory);
	wl_display_disconnect(display);
	close(sockets[1]);

	/* Reports the verdict. */
	if (state.failures != 0) {
		printf("libwayland-gpu-buffer-caps-host-test: FAIL (%d of %d checks)\n", state.failures, state.checks);
		return 1;
	}

	/* Succeeded: the event arrived as its listener's type says. */
	printf("libwayland-gpu-buffer-caps-host-test: PASS (%d checks)\n", state.checks);
	return 0;
}

/* Records the overlay_caps event's arguments. */
static void
caps_overlay(
	void *data,
	struct kl_gpu_buffer_v1 *object,
	uint32_t formats,
	uint32_t flags,
	uint32_t max_src_width,
	uint32_t max_src_height,
	uint32_t max_dst_width,
	uint32_t max_dst_height)
{
	struct caps_state *state;

	/* The arguments, in wire order. */
	(void)object;
	state = data;
	state->values[0] = formats;
	state->values[1] = flags;
	state->values[2] = max_src_width;
	state->values[3] = max_src_height;
	state->values[4] = max_dst_width;
	state->values[5] = max_dst_height;
	state->seen++;
}

/* Counts one check and prints a failed one. */
static void
caps_check(
	struct caps_state *state,
	int passed,
	const char *what)
{
	/* Every check counts toward the summary. */
	state->checks++;

	/* A failure is printed and counted. */
	if (!passed) {
		printf("FAIL %s\n", what);
		state->failures++;
	}
}
