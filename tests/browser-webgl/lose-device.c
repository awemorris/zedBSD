/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A library the site refusal test loads before the Vulkan loader
 * (LD_PRELOAD): it stands in for GPU resets.  The devices the EGL and
 * OpenGL ES libraries make are counted as their queues are taken; each of the
 * first WEBGL_LOSE_DEVICES of them refuses, with VK_ERROR_DEVICE_LOST, every
 * submission from its WEBGL_LOSE_AFTER-th on.  Other submissions, the
 * page's drawing among them, are passed on.
 */

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

/* The most queues counted. */
#define QUEUES		64

/* One queue of the EGL libraries: the place of its device among them, and its submissions. */
struct queue {
	VkQueue handle;
	unsigned device;
	unsigned submits;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct queue queues[QUEUES];
static unsigned devices;

static int from_gles(void *address);
static unsigned setting(const char *name, unsigned otherwise);

VKAPI_ATTR void VKAPI_CALL
vkGetDeviceQueue(
	VkDevice device,
	uint32_t family,
	uint32_t index,
	VkQueue *queue)
{
	static PFN_vkGetDeviceQueue next;
	unsigned at;
	int ours;

	if (next == NULL)
		*(void **)&next = dlsym(RTLD_NEXT, "vkGetDeviceQueue");
	next(device, family, index, queue);
	ours = from_gles(__builtin_return_address(0));
	if (!ours)
		return;

	/* A new device's queue, at an old handle's place when the loader reuses one. */
	pthread_mutex_lock(&lock);
	for (at = 0U; at < QUEUES - 1U; at++) {
		if (queues[at].handle == NULL || queues[at].handle == *queue)
			break;
	}
	queues[at].handle = *queue;
	queues[at].device = ++devices;
	queues[at].submits = 0U;
	pthread_mutex_unlock(&lock);
}

VKAPI_ATTR VkResult VKAPI_CALL
vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	static PFN_vkQueueSubmit next;
	unsigned losing;
	unsigned after;
	unsigned at;
	int lost;

	if (next == NULL)
		*(void **)&next = dlsym(RTLD_NEXT, "vkQueueSubmit");
	losing = setting("WEBGL_LOSE_DEVICES", 0U);
	after = setting("WEBGL_LOSE_AFTER", 8U);

	/* One of the counted devices, past its last good submission. */
	lost = 0;
	pthread_mutex_lock(&lock);
	for (at = 0U; at < QUEUES; at++) {
		if (queues[at].handle != queue)
			continue;
		queues[at].submits++;
		if (queues[at].device <= losing && queues[at].submits >= after)
			lost = 1;
		if (lost && queues[at].submits == after)
			fprintf(stderr, "lose-device: device %u is lost\n", queues[at].device);
		break;
	}
	pthread_mutex_unlock(&lock);
	if (lost)
		return VK_ERROR_DEVICE_LOST;

	return next(queue, count, submits, fence);
}

/* Tells whether the caller is the EGL or the OpenGL ES library of this tree. */
static int
from_gles(
	void *address)
{
	Dl_info info;
	int found;

	found = dladdr(address, &info);
	if (!found || info.dli_fname == NULL)
		return 0;
	return strstr(info.dli_fname, "zed-egl") != NULL || strstr(info.dli_fname, "zed-gles") != NULL;
}

/* A number of the environment. */
static unsigned
setting(
	const char *name,
	unsigned otherwise)
{
	const char *value;

	value = getenv(name);
	if (value == NULL)
		return otherwise;
	return (unsigned)strtoul(value, NULL, 10);
}
