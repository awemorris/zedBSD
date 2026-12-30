/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of WebGL's layer (userland/desktop/libbrowser/webgl/), with
 * zedBSD's EGL and OpenGL ES over the host's Vulkan (lavapipe).  A second
 * Vulkan device stands for the page's renderer: it makes the maker of shared
 * images, and reads the images the layer presents.  Built and run by
 * webgl-core-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The device that stands for the page's renderer. */
struct reader {
	VkInstance instance;
	VkPhysicalDevice physical;
};

/* What a thread of the session cases finds: its own session, and the one it was told of. */
struct opened {
	struct gpu_share *share;
	const struct webgl_session *other;
	int differs;
};

/* The checks that failed. */
static unsigned failures;

static void check(int passed, const char *name);
static int reader_open(struct reader *reader);
static void reader_close(struct reader *reader);
static void attributes_all(struct webgl_attributes *attributes);
static void *session_on_thread(void *argument);
static void test_sessions(struct gpu_share *share);
static void test_attributes(struct gpu_share *share);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	struct reader reader;
	struct gpu_share *share;
	int error;

	/* The page's device and the maker on it. */
	error = reader_open(&reader);
	if (error != 0) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	error = gpu_share_open(reader.instance, reader.physical, &share);
	if (error != 0) {
		printf("gpu_share_open: %s\n", strerror(error));
		return 1;
	}

	/* The cases. */
	test_sessions(share);
	test_attributes(share);

	/* The end. */
	gpu_share_close(share);
	reader_close(&reader);
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/* Counts a check that failed and names it. */
static void
check(
	int passed,
	const char *name)
{
	/* One line a check. */
	if (passed) {
		printf("ok: %s\n", name);
		return;
	}
	failures++;
	printf("FAIL: %s\n", name);
}

/* Makes the reader's instance, with the extensions of sharing, and takes its first physical device. */
static int
reader_open(
	struct reader *reader)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	uint32_t count;
	VkResult result;

	memset(reader, 0, sizeof(*reader));
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, &reader->instance);
	if (result != VK_SUCCESS)
		return EIO;
	count = 1U;
	result = vkEnumeratePhysicalDevices(reader->instance, &count, &reader->physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U)
		return ENODEV;

	/* Succeeded: the device is chosen. */
	return 0;
}

/* Ends the reader. */
static void
reader_close(
	struct reader *reader)
{
	vkDestroyInstance(reader->instance, NULL);
}

/* Attributes that ask for everything. */
static void
attributes_all(
	struct webgl_attributes *attributes)
{
	memset(attributes, 0, sizeof(*attributes));
	attributes->alpha = 1;
	attributes->depth = 1;
	attributes->stencil = 1;
	attributes->premultiplied_alpha = 1;
}

/* Another thread's session of the same origin is another one. */
static void *
session_on_thread(
	void *argument)
{
	struct opened *opened;
	struct webgl_session *session;
	int error;

	opened = argument;
	error = webgl_session_open(opened->share, "https://a.example", &session);
	if (error != 0)
		return NULL;
	if (session != opened->other)
		opened->differs = 1;
	webgl_session_close(session);
	return NULL;
}

/* One session an origin and thread, counted, eight at most. */
static void
test_sessions(
	struct gpu_share *share)
{
	struct webgl_session *sessions[WEBGL_SESSIONS];
	struct webgl_session *first;
	struct webgl_session *again;
	struct webgl_session *other;
	struct webgl_session *ninth;
	struct opened opened;
	pthread_t thread;
	char origin[64];
	unsigned index;
	unsigned opens;
	int error;

	/* The same origin and thread give the same session, another origin another. */
	error = webgl_session_open(share, "https://a.example", &first);
	check(error == 0, "a session opens");
	error = webgl_session_open(share, "https://a.example", &again);
	check(error == 0 && again == first, "the same origin and thread give the same session");
	error = webgl_session_open(share, "https://b.example", &other);
	check(error == 0 && other != first, "another origin gives another session");

	/* Another thread. */
	memset(&opened, 0, sizeof(opened));
	opened.share = share;
	opened.other = first;
	pthread_create(&thread, NULL, session_on_thread, &opened);
	pthread_join(thread, NULL);
	check(opened.differs == 1, "another thread gives another session");
	webgl_session_close(first);
	webgl_session_close(again);
	webgl_session_close(other);

	/* Eight are open at once, the ninth is refused, and closing one makes room. */
	opens = 0U;
	for (index = 0U; index < WEBGL_SESSIONS; index++) {
		snprintf(origin, sizeof(origin), "https://%u.example", index);
		error = webgl_session_open(share, origin, &sessions[index]);
		if (error == 0)
			opens++;
	}
	check(opens == WEBGL_SESSIONS, "eight sessions open");
	error = webgl_session_open(share, "https://ninth.example", &ninth);
	check(error == EBUSY && ninth == NULL, "the ninth session is EBUSY");
	webgl_session_close(sessions[3]);
	error = webgl_session_open(share, "https://ninth.example", &ninth);
	check(error == 0, "a closed one makes room");
	sessions[3] = ninth;
	for (index = 0U; index < WEBGL_SESSIONS; index++)
		webgl_session_close(sessions[index]);
}

/* Contexts of both versions with each attribute, which are really given. */
static void
test_attributes(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_attributes given;
	char name[96];
	unsigned version;
	unsigned which;
	int error;
	int same;

	/* A session for the contexts. */
	error = webgl_session_open(share, "https://a.example", &session);
	check(error == 0, "a session for the contexts");
	if (error != 0)
		return;

	/* Each version with each attribute alone. */
	for (version = 1U; version <= 2U; version++) {
		for (which = 0U; which < 6U; which++) {
			memset(&wanted, 0, sizeof(wanted));
			if (which == 0U)
				wanted.alpha = 1;
			if (which == 1U)
				wanted.antialias = 1;
			if (which == 2U)
				wanted.premultiplied_alpha = 1;
			if (which == 3U)
				wanted.preserve_drawing_buffer = 1;
			if (which == 4U)
				wanted.depth = 1;
			if (which == 5U)
				wanted.stencil = 1;
			error = webgl_context_create(session, version, &wanted, 300U, 150U, &context);
			same = 0;
			if (error == 0) {
				webgl_context_attributes(context, &given);
				if (memcmp(&wanted, &given, sizeof(wanted)) == 0)
					same = 1;
				webgl_context_destroy(context);
			}
			snprintf(name, sizeof(name), "a WebGL %u context with attribute set %u is made and given as asked", version, which);
			check(error == 0 && same, name);
		}
	}

	/* A version there is not. */
	attributes_all(&wanted);
	error = webgl_context_create(session, 3U, &wanted, 1U, 1U, &context);
	check(error == ENOTSUP && context == NULL, "a version that is not there is ENOTSUP");
	webgl_session_close(session);
}
