/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BCM43455: reading the package's three files from the root file system.
 *
 * The only part of the driver that touches the file system.  The caller
 * holds no lock of the driver: opening and reading take the file system's
 * own locks, which rank below the driver's.  The host test replaces this
 * file with one that hands it the files' bytes.
 */

#include "drivers/wifi/bcm43455/bcm43455-firmware.h"
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

static int read_exact(const char *path, size_t size, uint8_t **bytes);

/*
 * Reads the three files and checks them.
 */
int
bcm43455_files_load(
	struct bcm43455_files *files)
{
	char version[BCM43455_VERSION_TEXT_MAX];
	int error;

	/* Refuses nowhere to put the files, and starts from none. */
	if (files == NULL)
		return EINVAL;
	kern_memset(files, 0, sizeof(*files));

	/*
	 * Reads the firmware, whose absence means the package is not installed.
	 */
	error = read_exact(BCM43455_FIRMWARE_PATH, BCM43455_FIRMWARE_SIZE, &files->firmware);
	if (error != 0)
		goto fail;
	files->firmware_length = BCM43455_FIRMWARE_SIZE;

	/* Reads the regulatory table. */
	error = read_exact(BCM43455_CLM_PATH, BCM43455_CLM_SIZE, &files->clm);
	if (error != 0)
		goto fail;
	files->clm_length = BCM43455_CLM_SIZE;

	/* Reads the board's settings. */
	error = read_exact(BCM43455_NVRAM_PATH, BCM43455_NVRAM_SIZE, &files->nvram);
	if (error != 0)
		goto fail;
	files->nvram_length = BCM43455_NVRAM_SIZE;

	/* Checks that the firmware is the one the package installs. */
	error = bcm43455_firmware_check(files->firmware, files->firmware_length, version, sizeof(version));
	if (error != 0) {
		kern_logf("bcm43455: %s is not the 43455 C0 firmware\n", BCM43455_FIRMWARE_PATH);
		goto fail;
	}

	/* Checks that the regulatory table is a CLM container. */
	error = bcm43455_clm_check(files->clm, files->clm_length);
	if (error != 0) {
		kern_logf("bcm43455: %s is not a CLM container\n", BCM43455_CLM_PATH);
		goto fail;
	}

	/* Checks that the board's settings are NVRAM text. */
	error = bcm43455_nvram_check(files->nvram, files->nvram_length);
	if (error != 0) {
		kern_logf("bcm43455: %s is not NVRAM text\n", BCM43455_NVRAM_PATH);
		goto fail;
	}

	/* Succeeded: the three files are in memory. */
	return 0;

fail:
	/* Gives back what was read. */
	bcm43455_files_release(files);
	return error;
}

/*
 * Reports whether the root file system is mounted.
 */
int
bcm43455_files_root_ready(void)
{
	/* The kernel's answer: mounted or not. */
	return kern_root_mounted() != 0 ? 1 : 0;
}

/*
 * Releases the files' buffers.
 */
void
bcm43455_files_release(
	struct bcm43455_files *files)
{
	/* Nothing to release. */
	if (files == NULL)
		return;

	/*
	 * Frees each buffer; the NVRAM's is cleared first, as settings of the
	 * board.
	 */
	if (files->firmware != NULL)
		kern_free(files->firmware);
	if (files->clm != NULL)
		kern_free(files->clm);
	if (files->nvram != NULL) {
		kern_memset(files->nvram, 0, files->nvram_length);
		kern_free(files->nvram);
	}

	/* Leaves the description empty. */
	kern_memset(files, 0, sizeof(*files));
}

/*
 * Reads a file that must be exactly size bytes into a new buffer.
 * ENOENT for an absent file, EINVAL for another size.
 */
static int
read_exact(
	const char *path,
	size_t size,
	uint8_t **bytes)
{
	void *image;
	size_t length;
	int error;

	/* Reads it whole without following a link, refusing another size. */
	error = kern_firmware_file_read(path, KERN_FIRMWARE_FILE_NOFOLLOW | KERN_FIRMWARE_FILE_EXACT,
	    size, &image, &length);
	if (error != 0) {
		kern_logf("bcm43455: %s not read (%d)\n", path, error);
		return error;
	}

	/* Succeeded: *bytes holds the file. */
	*bytes = image;
	return 0;
}
