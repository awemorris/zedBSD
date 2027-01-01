/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the compositor's backend: which records of /dev/system tell
 * that a mounted volume stopped taking writes, and what the host's callback
 * is given.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uapi/system.h>

static void volume_stopped(void *data, const char *place);
static void post(int descriptor, uint32_t action, const char *detail);
static void poll_once(struct kl_backend *backend);
static void expect(const char *name, int holds);

/* How many times the callback was called, and the last path it was given. */
static unsigned told;
static char told_place[64];

/* The conditions that did not hold. */
static unsigned failures;

/*
 * Posts the records and looks at what was told.
 */
int
main(void)
{
	struct kl_backend_options options;
	struct kl_backend_host host;
	struct kl_backend *backend;
	int pipes[2];
	int error;
	int same;

	/* The backend with the one callback; the host has no /dev/system. */
	memset(&options, 0, sizeof(options));
	options.greeter_descriptor = -1;
	options.session_descriptor = -1;
	memset(&host, 0, sizeof(host));
	host.volume_stopped = volume_stopped;
	error = kl_backend_open(&options, &host, &backend);
	expect("the backend opens", error == 0);
	if (error != 0)
		return 1;

	/* A pipe in its place, read without waiting. */
	error = pipe(pipes);
	expect("the pipe", error == 0);
	(void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	backend->events_descriptor = pipes[0];

	/* Disks that come and go are not the compositor's. */
	post(pipes[1], KERN_SYSTEM_EVENT_ADD, "parent=da0 removable=1 block=512 blocks=100");
	post(pipes[1], KERN_SYSTEM_EVENT_REMOVE, "parent=da0 removable=1 block=512 blocks=100");
	poll_once(backend);
	expect("a disk that comes or goes tells nothing", told == 0U);

	/* A volume that stopped, with a space in its path. */
	post(pipes[1], KERN_SYSTEM_EVENT_CHANGE, "stopped=1 mount=/media/My Disk");
	poll_once(backend);
	same = strcmp(told_place, "/media/My Disk");
	expect("a stopped volume is told once", told == 1U);
	expect("with the path of its mount", same == 0);

	/* Another change of a disk. */
	post(pipes[1], KERN_SYSTEM_EVENT_CHANGE, "blocks=100");
	poll_once(backend);
	expect("another change tells nothing", told == 1U);

	/* The backend closes its end of the pipe. */
	kl_backend_close(backend);
	(void)close(pipes[1]);

	/* A condition that did not hold fails the test. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every condition held. */
	return 0;
}

/* The host's callback: counted, with its path. */
static void
volume_stopped(
	void *data,
	const char *place)
{
	(void)data;
	told++;
	(void)snprintf(told_place, sizeof(told_place), "%s", place);
}

/* Writes one DISK record into the pipe. */
static void
post(
	int descriptor,
	uint32_t action,
	const char *detail)
{
	struct system_event event;
	ssize_t written;

	/* The record, whole. */
	memset(&event, 0, sizeof(event));
	event.size = sizeof(event);
	event.class_bit = KERN_SYSTEM_EVENT_DISK;
	event.action = action;
	event.value = 1;
	(void)snprintf(event.subject, sizeof(event.subject), "%s", "da0s1");
	(void)snprintf(event.detail, sizeof(event.detail), "%s", detail);
	written = write(descriptor, &event, sizeof(event));
	expect("a record written", written == (ssize_t)sizeof(event));
}

/* Has the backend read what waits, as the event loop does after its poll. */
static void
poll_once(
	struct kl_backend *backend)
{
	struct pollfd descriptors[4];

	memset(descriptors, 0, sizeof(descriptors));
	kl_backend_poll_fill(backend, descriptors);
	descriptors[0].revents = POLLIN;
	kl_backend_poll_done(backend, descriptors);
}

/* Notes a condition that does not hold. */
static void
expect(
	const char *name,
	int holds)
{
	if (holds) {
		printf("ok   %s\n", name);
		return;
	}

	printf("FAIL %s\n", name);
	failures++;
}
