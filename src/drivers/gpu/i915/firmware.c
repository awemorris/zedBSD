/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware provider (see firmware.h).
 *
 * A request waits, for a bounded time, until the root file system is live:
 * the device start runs before the kernel mounts the root, and the display
 * probe queues its DMC load while the mount may still be in progress.  The
 * file is then read whole into a new buffer by the kernel.  An absent
 * file, or a root that never came, is ENOENT, as request_firmware() reports
 * it; the caller runs without the firmware.
 */

#include "firmware.h"
#include <drivers/kapi/kcrt.h>

#include <uapi/errno.h>
#include <stddef.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>

/* The directory every firmware name is looked up in. */
#define I915_FIRMWARE_DIRECTORY		"/lib/firmware/"

/* The longest path a request builds, with its terminating NUL. */
#define I915_FIRMWARE_PATH_BYTES	128U

/*
 * The largest image the provider reads.  The DMC programs are under 100 KiB;
 * the bound only refuses a file that cannot be firmware of this driver.
 */
#define I915_FIRMWARE_MAX_BYTES		(1024U * 1024U)

/* How long a request waits for the root file system, in scheduler ticks (30 s). */
#define I915_FIRMWARE_ROOT_WAIT_TICKS	kern_ms_to_ticks(30000U)

/*
 * Test checkpoints.
 *
 * The test build defines the request checkpoint to serve a request with an
 * image of its own, or to report one as absent, while a unit test runs; it
 * sets *served when it answered, and the file system is not consulted.  The
 * image it serves is its own memory: the request leaves the allocation NULL,
 * so the release does not free it.  It is weak so that a production kernel
 * links without it and the call site is a null test.
 */
extern int drv_i915_firmware_test_request(struct i915_firmware *firmware, const char *name, int *served) __attribute__((weak));

static int i915_firmware_path(char *path, const char *name);

/*
 * Reads a firmware image by name, as request_firmware() does.
 *
 * Returns 0 with the image's data and size filled in, ENOENT with data NULL
 * and size 0 when the file does not exist or no root file system came, or
 * another positive errno when the name is too long or the file cannot be
 * read whole (EFBIG for a file larger than any firmware of the driver).
 */
int
drv_i915_firmware_request(
	struct i915_firmware *firmware,
	const char *name)
{
	char path[I915_FIRMWARE_PATH_BYTES];
	void *image;
	size_t size;
	int served;
	int error;

	/* Starts with no image, so every failure hands back no bytes. */
	firmware->data = NULL;
	firmware->size = 0U;
	firmware->allocation = NULL;

	/* A test build may serve the request instead of the file system. */
	if (drv_i915_firmware_test_request != NULL) {
		served = 0;
		error = drv_i915_firmware_test_request(firmware, name, &served);
		if (served != 0) {
			/* The test's answer stands: an absent image or an error. */
			if (error != 0)
				return error;

			/* Succeeded: the test handed back an image it keeps owning. */
			return 0;
		}
	}

	/* Names the file under the firmware directory. */
	error = i915_firmware_path(path, name);
	if (error != 0) {
		kern_logf("i915: firmware %s: name too long\n", name);
		return error;
	}

	/* Waits for the root file system the file lives on. */
	if (kern_root_wait(clock_ticks() + I915_FIRMWARE_ROOT_WAIT_TICKS) != 0) {
		kern_logf("i915: firmware %s: no root file system (error %d)\n", path, ENOENT);
		return ENOENT;
	}

	/* Reads the whole file into a buffer of its own. */
	image = NULL;
	size = 0U;
	error = kern_firmware_file_read(path, 0U, I915_FIRMWARE_MAX_BYTES, &image, &size);
	if (error != 0) {
		kern_logf("i915: firmware %s: not loaded (error %d)\n", path, error);
		return error;
	}

	/* Hands back the image; the release frees the buffer. */
	firmware->data = image;
	firmware->size = (unsigned)size;
	firmware->allocation = image;
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: firmware %s: loaded (%u bytes)\n", path, firmware->size);

	/* Succeeded: the caller holds the image until the release. */
	return 0;
}

/*
 * Drops a firmware image, as release_firmware() does.
 *
 * The buffer a request read the file into is freed; an image the test build
 * served stays where it is.  A handle whose request failed holds nothing.
 */
void
drv_i915_firmware_release(
	struct i915_firmware *firmware)
{
	/* Frees the buffer the provider read the file into. */
	if (firmware->allocation != NULL)
		kern_free(firmware->allocation);

	/* Forgets the image. */
	firmware->allocation = NULL;
	firmware->data = NULL;
	firmware->size = 0U;
}

/* Builds the path of a firmware name under the firmware directory, or ENAMETOOLONG. */
static int
i915_firmware_path(
	char *path,
	const char *name)
{
	size_t directory_length;
	size_t name_length;

	/* Measures both parts. */
	directory_length = kern_strlen(I915_FIRMWARE_DIRECTORY);
	name_length = kern_strlen(name);

	/* Refuses a path that does not fit with its terminating NUL. */
	if (name_length >= I915_FIRMWARE_PATH_BYTES - directory_length)
		return ENAMETOOLONG;

	/* Joins the directory and the name. */
	kern_memcpy(path, I915_FIRMWARE_DIRECTORY, directory_length);
	kern_memcpy(path + directory_length, name, name_length + 1U);

	/* Succeeded: path names the file. */
	return 0;
}
