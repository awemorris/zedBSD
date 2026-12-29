/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads or makes accountd's machine key, and reads and replaces the private
 * files of the store (key.h).
 *
 * A file is replaced by writing a temporary one with mode 0600, flushing it,
 * renaming it over the old one and flushing the directory, so that a failure
 * leaves the old file.  A key that cannot be read, or whose size or head is
 * wrong, is left where it is and reported; only a missing key is made.
 */

#include "key.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The names of the key's file and of the one it is written to first. */
#define KEY_NAME	"key"
#define KEY_TEMPORARY	"key.new"

/* The head of the key's file, without a zero, and the file's whole size. */
#define KEY_HEAD_SIZE	8U
#define KEY_FILE_SIZE	(KEY_HEAD_SIZE + AC_KEY_SIZE)

/*
 * The 8 bytes a key file starts with.  It is constant.
 */
static const unsigned char key_head[KEY_HEAD_SIZE] = { 'K', 'L', 'A', 'C', 'K', 'E', 'Y', '1' };

static int key_read(int directory, unsigned char *key);
static int key_make(int directory, unsigned char *key);
static int key_zero(const unsigned char *key);
static int write_all(int file, const void *data, size_t size);

/*
 * Gives the machine key, making it when there is none yet.
 *
 * Returns 0, or an errno value: EINVAL for a file that is not a key, which is
 * left as it is.  The key is durable before this returns.
 */
int
ac_key_open(
	int directory,
	unsigned char key[32])
{
	int error;

	/* Reads the key that is there. */
	error = key_read(directory, key);
	if (error == 0)
		return 0;

	/* Makes a key only when there is none; anything else is reported. */
	if (error != ENOENT)
		return error;
	error = key_make(directory, key);
	if (error != 0)
		return error;

	/* Succeeded: the key is new and saved. */
	return 0;
}

/*
 * Opens a regular file of the directory for reading.
 *
 * Returns 0 with the file and its state, ENOENT when there is none, EINVAL for
 * something that is not a regular file, or the errno of the failure.  A
 * symbolic link is not followed.
 */
int
ac_file_open(
	int directory,
	const char *name,
	int *file,
	struct stat *state)
{
	int opened;
	int result;
	int error;

	/* Opens without following a link or waiting on a pipe. */
	opened = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* Takes the state of the file that was opened. */
	result = fstat(opened, state);
	if (result != 0) {
		error = errno;
		(void)close(opened);
		return error;
	}

	/* Refuses a directory or another kind of file. */
	if (!S_ISREG(state->st_mode)) {
		(void)close(opened);
		return EINVAL;
	}

	/* Succeeded: the caller reads and closes the file. */
	*file = opened;
	return 0;
}

/*
 * Reads exactly size bytes of a file.
 *
 * Returns 0, EIO when the file ends first, or the errno of the failure.
 */
int
ac_file_read(
	int file,
	void *data,
	size_t size)
{
	unsigned char *bytes;
	size_t done;
	ssize_t taken;

	/* Reads until the whole size has come, over short reads and signals. */
	bytes = data;
	done = 0;
	while (done < size) {
		taken = read(file, bytes + done, size - done);
		if (taken < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (taken == 0)
			return EIO;
		done += (size_t)taken;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Replaces a file of the directory with new content of mode 0600.
 *
 * The content goes to the temporary name, is flushed, is renamed over the
 * name, and the directory is flushed.  Returns 0 with the new file's state, or
 * the errno of the step that failed; before the rename the old file is as it
 * was.
 */
int
ac_file_replace(
	int directory,
	const char *name,
	const char *temporary,
	const void *data,
	size_t size,
	struct stat *state)
{
	int file;
	int result;
	int error;

	/* Opens the temporary file, emptying one a failure left behind. */
	file = openat(directory, temporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (file < 0)
		return errno;

	/* Sets the mode of a leftover file too. */
	result = fchmod(file, 0600);
	if (result != 0) {
		error = errno;
		(void)close(file);
		return error;
	}

	/* Writes the content. */
	error = write_all(file, data, size);
	if (error != 0) {
		(void)close(file);
		return error;
	}

	/* Makes the content durable. */
	result = fsync(file);
	if (result != 0) {
		error = errno;
		(void)close(file);
		return error;
	}

	/* Takes the inode and the time the file will have under its name. */
	result = fstat(file, state);
	if (result != 0) {
		error = errno;
		(void)close(file);
		return error;
	}

	/* Closes the file, which may still report a failed write. */
	result = close(file);
	if (result != 0)
		return errno;

	/* Puts the new content in place of the old at once. */
	result = renameat(directory, temporary, directory, name);
	if (result != 0)
		return errno;

	/* Makes the rename durable. */
	result = fsync(directory);
	if (result != 0)
		return errno;

	/* Succeeded: the new content is saved. */
	return 0;
}

/* Reads the key from its file, refusing a file that is not a key. */
static int
key_read(
	int directory,
	unsigned char *key)
{
	unsigned char content[KEY_FILE_SIZE];
	struct stat state;
	int file;
	int differs;
	int zero;
	int error;

	/* Opens the key's file. */
	error = ac_file_open(directory, KEY_NAME, &file, &state);
	if (error != 0)
		return error;

	/* Refuses a file of another size. */
	if (state.st_size != (off_t)KEY_FILE_SIZE) {
		(void)close(file);
		return EINVAL;
	}

	/* Reads the whole file. */
	error = ac_file_read(file, content, sizeof(content));
	(void)close(file);
	if (error != 0) {
		pk_crypto_wipe(content, sizeof(content));
		return error;
	}

	/* Refuses another head, and a key of zeros. */
	differs = memcmp(content, key_head, KEY_HEAD_SIZE);
	zero = key_zero(content + KEY_HEAD_SIZE);
	if (differs != 0 || zero != 0) {
		pk_crypto_wipe(content, sizeof(content));
		return EINVAL;
	}

	/* Gives the key and wipes the file's copy. */
	memcpy(key, content + KEY_HEAD_SIZE, AC_KEY_SIZE);
	pk_crypto_wipe(content, sizeof(content));

	/* Succeeded. */
	return 0;
}

/* Makes a new random key and saves it. */
static int
key_make(
	int directory,
	unsigned char *key)
{
	unsigned char content[KEY_FILE_SIZE];
	struct stat state;
	int zero;
	int error;

	/* Puts the head and random bytes together. */
	memcpy(content, key_head, KEY_HEAD_SIZE);
	error = pk_crypto_random(content + KEY_HEAD_SIZE, AC_KEY_SIZE);
	if (error != 0) {
		pk_crypto_wipe(content, sizeof(content));
		return EIO;
	}

	/* Refuses a generator that gave only zeros. */
	zero = key_zero(content + KEY_HEAD_SIZE);
	if (zero != 0) {
		pk_crypto_wipe(content, sizeof(content));
		return EIO;
	}

	/* Saves the key before anyone uses it. */
	error = ac_file_replace(directory, KEY_NAME, KEY_TEMPORARY, content, sizeof(content), &state);
	if (error != 0) {
		pk_crypto_wipe(content, sizeof(content));
		return error;
	}

	/* Gives the key and wipes the file's copy. */
	memcpy(key, content + KEY_HEAD_SIZE, AC_KEY_SIZE);
	pk_crypto_wipe(content, sizeof(content));

	/* Succeeded. */
	return 0;
}

/* Tells whether every byte of a key is zero (1) or not (0). */
static int
key_zero(
	const unsigned char *key)
{
	unsigned char any;
	size_t i;

	/* Gathers the bits of every byte. */
	any = 0;
	for (i = 0; i < AC_KEY_SIZE; i++)
		any |= key[i];

	/* Reports a key of zeros. */
	if (any == 0)
		return 1;

	/* Reports a key with something in it. */
	return 0;
}

/* Writes all the bytes, over short writes and signals. */
static int
write_all(
	int file,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	size_t done;
	ssize_t written;

	/* Writes until nothing remains. */
	bytes = data;
	done = 0;
	while (done < size) {
		written = write(file, bytes + done, size - done);
		if (written < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (written == 0)
			return EIO;
		done += (size_t)written;
	}

	/* Succeeded. */
	return 0;
}
