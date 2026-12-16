/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware file access of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

#include "ace-fw.h"

/*
 * The longest time one wait for the root file system lasts before the stop
 * request is looked at again, in milliseconds.
 */
#define ACE_FW_WAIT_SLICE_MS 100U

/*
 * The most bytes one read asks the file system for.  A larger file is read
 * in several steps, so one call never has to be satisfied in a single piece.
 */
#define ACE_FW_READ_CHUNK ((size_t)65536)

/*
 * The directory the amplifier firmware files live in.
 */
#define ACE_FW_CS35L56_DIRECTORY "/lib/firmware/cirrus/"

/*
 * The number of names the patch path returns: the program image and the
 * tuning, each with and without the side qualifier.
 */
#define ACE_FW_CS35L56_NAMES 4U

/*
 * The number of names the reinit path returns: the tuning with and without
 * the side qualifier.
 */
#define ACE_FW_CS35L56_NAMES_REINIT 2U

/*
 * The largest chip revision byte, the largest firmware version and the
 * highest side an amplifier key may carry.
 */
#define ACE_FW_REV_MAX 0xFFU
#define ACE_FW_VERSION_MAX 0xFFFFFFU
#define ACE_FW_SIDE_MAX 1U

/*
 * The size of the scratch strings the name builder composes parts into.
 */
#define ACE_FW_PART_MAX 40U

static int ace_fw_cancel_stop(const struct ace_cancel *cancel);
static int ace_fw_name_build(const struct cs35l56_fw_key *key, unsigned with_side, const char *extension, char *name);

/*
 * Waits until the root file system is mounted.
 *
 * The wait is made of slices of 100 ms so that a stop request is seen at
 * least that often, and the whole wait ends at one deadline fixed on entry.
 */
int
ace_fw_wait_root(
	const struct ace_cancel *cancel,
	unsigned timeout_ms)
{
	uint64_t now;
	uint64_t wait_ticks;
	uint64_t deadline;
	uint64_t slice_ticks;
	uint64_t slice_end;
	int stopped;
	int error;

	/*
	 * Fixes the deadline of the whole wait.  A time too large to add to
	 * the clock saturates, so the deadline never wraps into the past.
	 */
	now = clock_ticks();
	wait_ticks = kern_ms_to_ticks(timeout_ms);
	deadline = UINT64_MAX;
	if (wait_ticks < UINT64_MAX - now) {
		deadline = now + wait_ticks;
	}

	/* Converts the length of one slice into clock ticks. */
	slice_ticks = kern_ms_to_ticks(ACE_FW_WAIT_SLICE_MS);

	/*
	 * Looks for the root file system one slice at a time, asking for a
	 * stop between slices.  The root is looked at once even when the
	 * time is zero.
	 */
	error = ETIMEDOUT;
	for (;;) {
		/* Leaves at once when the job was asked to stop. */
		stopped = ace_fw_cancel_stop(cancel);
		if (stopped != 0) {
			error = ECANCELED;
			break;
		}

		/* Ends this slice at the deadline or one slice from now. */
		now = clock_ticks();
		slice_end = deadline;
		if (now < deadline && deadline - now > slice_ticks) {
			slice_end = now + slice_ticks;
		}

		/* Waits for the root file system until the slice ends. */
		error = kern_root_wait(slice_end);
		if (error == 0) {
			break;
		}

		/* Gives up once the deadline of the whole wait has passed. */
		now = clock_ticks();
		if (now >= deadline) {
			error = ETIMEDOUT;
			break;
		}
	}

	/* Reports a stop or a timeout. */
	if (error != 0) {
		return error;
	}

	/* Succeeded: the root file system is mounted. */
	return 0;
}

/*
 * Reads a firmware file into memory.
 *
 * The size is taken from the open file and checked against the limit before
 * any memory is allocated, and the bytes are read in pieces of at most 64 KiB.
 */
int
ace_fw_load(
	const char *path,
	size_t max_bytes,
	struct ace_fw_image *image)
{
	struct kern_firmware_file *file;
	uint64_t file_size;
	uint8_t *buffer;
	size_t total;
	size_t offset;
	size_t want;
	ssize_t got;
	int error;

	/* Refuses a call without the place to put the image. */
	if (image == NULL) {
		return EINVAL;
	}

	/* Starts with an empty image, so every failure leaves nothing to free. */
	kern_memset(image, 0, sizeof(*image));

	/* Refuses a call without a path. */
	if (path == NULL) {
		return EINVAL;
	}

	/* Opens the file and learns its size. */
	file = NULL;
	file_size = 0;
	error = kern_firmware_file_open(path, 0U, &file, &file_size);
	if (error == ENOENT) {
		/* A missing file and an unmounted root look the same. */
		return ENOENT;
	}
	if (error == ENOMEM) {
		return ENOMEM;
	}
	if (error == EINVAL) {
		return EINVAL;
	}
	if (error != 0) {
		/* Any other refusal of the open means the file cannot be read. */
		return EIO;
	}

	/* Refuses an empty file, which cannot be firmware. */
	if (file_size == 0) {
		kern_firmware_file_close(file);
		return EIO;
	}

	/* Refuses a file larger than the caller accepts, before allocating. */
	if (file_size > (uint64_t)max_bytes) {
		kern_firmware_file_close(file);
		return EFBIG;
	}

	/* Allocates the buffer that will hold the whole file. */
	total = (size_t)file_size;
	buffer = kern_malloc(total);
	if (buffer == NULL) {
		kern_firmware_file_close(file);
		return ENOMEM;
	}

	/*
	 * Reads the file in pieces until the whole size is in the buffer.  A
	 * read that fails, ends early or returns more than was asked ends
	 * the load.
	 */
	error = 0;
	offset = 0;
	while (offset < total) {
		want = total - offset;
		if (want > ACE_FW_READ_CHUNK) {
			want = ACE_FW_READ_CHUNK;
		}

		/* Reads the next piece of the file. */
		got = kern_firmware_file_pread(file, buffer + offset, want, (uint64_t)offset);
		if (got <= 0) {
			error = EIO;
			break;
		}
		if ((size_t)got > want) {
			error = EIO;
			break;
		}

		offset += (size_t)got;
	}

	/* Ends the lease on the file whatever the read did. */
	kern_firmware_file_close(file);

	/* Throws the partial bytes away when the read failed. */
	if (error != 0) {
		kern_free(buffer);
		return error;
	}

	/* Hands the bytes to the image, which now owns them. */
	image->data = buffer;
	image->size = total;

	/* Succeeded: the image holds the whole file. */
	return 0;
}

/*
 * Frees a loaded firmware file.
 *
 * The image is left empty, so a second call does nothing.
 */
void
ace_fw_free(
	struct ace_fw_image *image)
{
	/* Accepts a missing image as already empty. */
	if (image == NULL) {
		return;
	}

	/* Returns the bytes when there are any. */
	if (image->data != NULL) {
		kern_free(image->data);
	}

	/* Leaves the image empty. */
	kern_memset(image, 0, sizeof(*image));
}

/*
 * Builds the list of file names an amplifier tries, in the order it tries
 * them.
 *
 * The patch path returns four names in this order: the program image with
 * the side qualifier, the program image without it, the tuning with the
 * side qualifier and the tuning without it.  The reinit path returns the
 * last two only.  A caller that found the program image under the name with
 * the side qualifier accepts only the tuning with it.  Every name is a
 * complete path.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/wm_adsp.c
 * (wm_adsp_request_firmware_files, the order of the name with and without
 * the qualifier).
 */
int
ace_fw_cs35l56_names(
	const struct cs35l56_fw_key *key,
	char names[][ACE_FW_NAME_MAX],
	unsigned max,
	unsigned *count)
{
	unsigned wanted;
	unsigned first;
	int error;

	/* Refuses a call without the places to put the answer. */
	if (count == NULL) {
		return EINVAL;
	}
	*count = 0;
	if (key == NULL || names == NULL) {
		return EINVAL;
	}

	/* Refuses a key no real amplifier can have. */
	if (key->rev > ACE_FW_REV_MAX) {
		return EINVAL;
	}
	if (key->side > ACE_FW_SIDE_MAX) {
		return EINVAL;
	}
	if (key->reinit != 0 && key->fw_version > ACE_FW_VERSION_MAX) {
		return EINVAL;
	}

	/*
	 * The patch path looks for the program image and the tuning, the
	 * reinit path for the tuning alone.
	 */
	wanted = ACE_FW_CS35L56_NAMES;
	first = 0;
	if (key->reinit != 0) {
		wanted = ACE_FW_CS35L56_NAMES_REINIT;
		first = 2;
	}

	/* Refuses a list that cannot hold every name. */
	if (max < wanted) {
		return ENOMEM;
	}

	/* Builds the program image names, which only the patch path has. */
	if (first == 0) {
		error = ace_fw_name_build(key, 1U, "wmfw", names[0]);
		if (error != 0) {
			return error;
		}

		error = ace_fw_name_build(key, 0U, "wmfw", names[1]);
		if (error != 0) {
			return error;
		}
	}

	/* Builds the tuning names, with the qualifier first. */
	error = ace_fw_name_build(key, 1U, "bin", names[2 - first]);
	if (error != 0) {
		return error;
	}

	error = ace_fw_name_build(key, 0U, "bin", names[3 - first]);
	if (error != 0) {
		return error;
	}

	/* Publishes the number of names written. */
	*count = wanted;

	/* Succeeded: the names are in the order they are tried. */
	return 0;
}

/* Tells whether the stop hook of a cancel port reports a stop. */
static int
ace_fw_cancel_stop(
	const struct ace_cancel *cancel)
{
	/* A missing port or hook never asks to stop. */
	if (cancel == NULL) {
		return 0;
	}
	if (cancel->requested == NULL) {
		return 0;
	}

	/* Asks the hook whether a stop was requested. */
	if (cancel->requested(cancel->context) != 0) {
		return 1;
	}

	/* No stop was requested. */
	return 0;
}

/*
 * Composes one amplifier firmware path into name.
 *
 * The name is the directory, the part, the chip and firmware version, the
 * kind, the subsystem identifier, the speaker identifier when there is one,
 * the side qualifier when with_side is set, and the extension.  The text is
 * lower case.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs35l56.c
 * (cs35l56_dsp_work, cs35l56_set_fw_name) and Linux 7.1
 * sound/soc/codecs/wm_adsp.c (wm_adsp_request_firmware_file), for the order
 * of the parts of a name.
 */
static int
ace_fw_name_build(
	const struct cs35l56_fw_key *key,
	unsigned with_side,
	const char *extension,
	char *name)
{
	char version[ACE_FW_PART_MAX];
	char system[ACE_FW_PART_MAX];
	const char *secured_text;
	const char *side_text;
	int length;

	/*
	 * Composes the version part.  A firmware that has to be downloaded is
	 * named by the chip revision alone.  A firmware that already runs
	 * has files that match its version, and a secured chip says so.
	 */
	if (key->reinit != 0) {
		secured_text = "";
		if (key->secured != 0) {
			secured_text = "-s";
		}

		length = kern_snprintf(version, sizeof(version), "%02x%s-%06x-dsp1",
				       key->rev, secured_text,
				       (unsigned)key->fw_version);
	} else {
		length = kern_snprintf(version, sizeof(version), "%02x-dsp1",
				       key->rev);
	}
	if (length < 0 || (size_t)length >= sizeof(version)) {
		return EINVAL;
	}

	/*
	 * Composes the machine part: the subsystem identifier, with the
	 * speaker identifier when the machine has more than one speaker set.
	 */
	if (key->speaker_id >= 0) {
		length = kern_snprintf(system, sizeof(system), "%08x-spkid%d",
				       (unsigned)key->ssid, key->speaker_id);
	} else {
		length = kern_snprintf(system, sizeof(system), "%08x",
				       (unsigned)key->ssid);
	}
	if (length < 0 || (size_t)length >= sizeof(system)) {
		return EINVAL;
	}

	/* Picks the side qualifier, which is empty for the shared name. */
	side_text = "";
	if (with_side != 0) {
		side_text = "-ampl";
		if (key->side != 0) {
			side_text = "-ampr";
		}
	}

	/* Composes the whole path. */
	length = kern_snprintf(name, ACE_FW_NAME_MAX, "%scs35l56-%s-misc-%s%s.%s",
			       ACE_FW_CS35L56_DIRECTORY, version, system,
			       side_text, extension);
	if (length < 0 || (size_t)length >= ACE_FW_NAME_MAX) {
		return EINVAL;
	}

	/* Succeeded: name holds a complete path. */
	return 0;
}
