/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keeps the copy of the usual configuration on the root partition up to date.
 *
 * The copy is written only after a start has come to the login, only from a
 * usual file that is valid and names a partition as the root, and only while
 * nothing is being tried.  The bytes are written into a second file, made
 * durable and read back, and that file then takes the name of the copy.  The
 * loader does not replay the journal of the root file system, so everything is
 * sent to the disk before the rename and after it.
 *
 * A failure is only logged: it changes neither the confirmation nor the start.
 */

#include "copy.h"

#include "bootloader/common/boot-files.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* The name of the copy, the one the usual file has, and the name it is written under. */
#define COPY_NAME ZBL_BOOT_NAME_ZEDBSD
#define COPY_NAME_NEW ZBL_BOOT_NAME_ZEDBSD ".new"

/* What the line of a usual file that may be copied starts its root with. */
#define COPY_ROOT_PREFIX "PARTUUID="
#define COPY_ROOT_PREFIX_LENGTH 9U

/*
 * The bytes of the file read last, one more than a configuration may have.
 * One thread uses it, and it holds nothing between two calls.
 */
static unsigned char copy_buffer[ZBL_KERN_CONFIG_FILE_MAX + 1U];

static int copy_holds(int directory, const char *name, const void *bytes, size_t size);
static int copy_bytes(int descriptor, const void *bytes, size_t size);
static int copy_directory_sync(int directory);

/*
 * Copies the usual file to the root partition once this start has come to the
 * login.
 *
 * Nothing is waited for and nothing is written when the copy is already what it
 * should be.  login_reached answers as for confirm_run, and a negative answer
 * leaves the copy as it was.  Returns 0 or the error of what failed, which has
 * been logged.
 */
int
copy_run(
	struct confirm_volume *volume,
	int root_directory,
	int (*login_reached)(void *context),
	void *context)
{
	static struct confirm_state state;
	int wanted;
	int answer;
	int error;

	/* Looks first, so that a start with nothing to copy ends without a wait. */
	(void)confirm_state_read(volume, &state);
	wanted = copy_wanted(&state, root_directory);
	if (!wanted)
		return 0;

	/* Only a start that came to the login shows that the usual file is good. */
	do {
		answer = login_reached(context);
	} while (answer == 0);
	if (answer < 0)
		return 0;

	/* Keeps the steps and a person's command from changing the files meanwhile. */
	error = confirm_lock(volume);
	if (error != 0) {
		syslog(LOG_WARNING, "the copy of %s on the root partition could not be written: cannot lock: %s", COPY_NAME, strerror(error));
		return error;
	}

	/* A person may have changed the files during the wait, so they are read again. */
	(void)confirm_state_read(volume, &state);
	wanted = copy_wanted(&state, root_directory);
	error = 0;
	if (wanted)
		error = copy_write(&state.zedbsd, root_directory);

	confirm_unlock(volume);

	/* A root file system mounted read only is not something to report. */
	if (error == EROFS)
		return error;
	if (error != 0) {
		syslog(LOG_WARNING, "the copy of %s on the root partition could not be written: %s", COPY_NAME, strerror(error));
		return error;
	}

	/* Says that the copy changed, when it did. */
	if (wanted)
		syslog(LOG_INFO, "%s was copied to the root partition", COPY_NAME);

	/* Succeeded: the copy is what it should be. */
	return 0;
}

/*
 * Reports whether the copy on the root partition should be written from what
 * was read.
 *
 * It should when the usual file is valid and names a partition as the root,
 * nothing is being tried or marked, and the copy is not the same bytes.
 */
int
copy_wanted(
	const struct confirm_state *state,
	int root_directory)
{
	const char *value;
	size_t length;
	int difference;
	int held;

	/* Only a valid usual file with no trial and no mark is copied. */
	if (state->files.zedbsd != ZBL_BOOT_FILE_GOOD)
		return 0;
	if (state->files.trial != ZBL_BOOT_FILE_ABSENT)
		return 0;
	if (state->files.mark != ZBL_BOOT_FILE_ABSENT)
		return 0;

	/* The loader finds the copy through the partition it names as the root. */
	length = zbl_config_get(&state->zedbsd, "rootpart", 0U, &value);
	if (length < COPY_ROOT_PREFIX_LENGTH)
		return 0;
	difference = memcmp(value, COPY_ROOT_PREFIX, COPY_ROOT_PREFIX_LENGTH);
	if (difference != 0)
		return 0;

	/* A copy with the same bytes is left alone. */
	held = copy_holds(root_directory, COPY_NAME, state->zedbsd.text, state->zedbsd.size);
	if (held)
		return 0;

	/* The copy is missing, cannot be read or differs. */
	return 1;
}

/*
 * Writes the copy on the root partition from the usual file's bytes.
 *
 * Returns 0 or an errno value.  A failure before the rename leaves the old copy
 * as it was; one after it leaves the new copy, which may not yet be durable.
 */
int
copy_write(
	const struct zbl_config *zedbsd,
	int root_directory)
{
	int descriptor;
	int status;
	int held;
	int error;

	/* Writes into a second file, over one an earlier run may have left. */
	descriptor = openat(root_directory, COPY_NAME_NEW, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (descriptor < 0)
		return errno;

	/* Sends every byte to the medium before closing. */
	error = copy_bytes(descriptor, zedbsd->text, zedbsd->size);
	if (error == 0) {
		status = fsync(descriptor);
		if (status != 0)
			error = errno;
	}
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* Reads it back, since a write that reported success may not have happened. */
	held = copy_holds(root_directory, COPY_NAME_NEW, zedbsd->text, zedbsd->size);
	if (!held)
		return EIO;

	/* The loader reads no journal, so the file is on the disk before it gets the name. */
	sync();

	/* Gives the new file the name of the copy. */
	status = renameat(root_directory, COPY_NAME_NEW, root_directory, COPY_NAME);
	if (status != 0)
		return errno;

	/* Makes the new name durable. */
	error = copy_directory_sync(root_directory);
	if (error != 0)
		return error;

	/* And puts it where the loader reads it. */
	sync();

	/* Succeeded: the copy holds the usual file's bytes. */
	return 0;
}

/* Reports whether the file of that name is a file holding exactly these bytes. */
static int
copy_holds(
	int directory,
	const char *name,
	const void *bytes,
	size_t size)
{
	ssize_t got;
	size_t used;
	int descriptor;
	int difference;

	/* A file that cannot be opened holds nothing that is known. */
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return 0;

	/* Reads until the end of the file or the buffer is full. */
	used = 0;
	while (used < sizeof(copy_buffer)) {
		got = read(descriptor, copy_buffer + used, sizeof(copy_buffer) - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			(void)close(descriptor);
			return 0;
		}
		if (got == 0)
			break;
		used += (size_t)got;
	}
	(void)close(descriptor);

	/* Another length is another content. */
	if (used != size)
		return 0;
	difference = memcmp(copy_buffer, bytes, size);
	if (difference != 0)
		return 0;

	/* The file holds the bytes. */
	return 1;
}

/* Writes all the bytes, in as many writes as it takes. */
static int
copy_bytes(
	int descriptor,
	const void *bytes,
	size_t size)
{
	const unsigned char *from;
	size_t done;
	ssize_t written;

	/* Writes what is left until nothing is. */
	from = bytes;
	done = 0;
	while (done < size) {
		written = write(descriptor, from + done, size - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
		done += (size_t)written;
	}

	/* Succeeded: every byte was taken. */
	return 0;
}

/* Syncs the directory; a volume that cannot sync one is let be. */
static int
copy_directory_sync(
	int directory)
{
	int status;

	/* Asks for the entries to be made durable. */
	status = fsync(directory);
	if (status != 0 && errno != EINVAL && errno != EOPNOTSUPP)
		return errno;

	/* Succeeded: nothing more can be asked. */
	return 0;
}
