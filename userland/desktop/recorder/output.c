/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder's file (output.h).
 *
 * The file is made with O_EXCL and mode 0600, as a screenshot is, under a
 * name of the local time (-2, -3, ... when taken).  libmedia's writer writes
 * it in fragments, so a program or a machine that dies leaves a file that
 * plays; the thread syncs it every ten seconds.  When a write fails, the file
 * is cut at the writer's last whole fragment, and a file without a picture is
 * removed.  No file is made on a disk that is nearly full.  A file moved or
 * removed while it was written is written to the end and reported so.
 */

#include "userland/desktop/recorder/output.h"
#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>

/* How often the file is made durable, and how long a last picture lasts without an end. */
#define OUTPUT_SYNC_SECONDS	10
#define OUTPUT_LAST_US		33333

static int output_room(const char *directory);
static int output_create(struct record_output *output, const struct tm *local);
static int output_name(struct record_output *output, const struct tm *local, unsigned number);
static int output_write_at(void *context, uint64_t offset, const void *data, size_t size);
static int output_sync(void *context);
static int output_thread_start(struct record_output *output);
static void output_thread_stop(struct record_output *output);
static void *output_thread(void *argument);
static void output_keep(struct record_output *output, struct record_result *result);
static uint32_t output_name_flags(struct record_output *output);
static void output_remove(struct record_output *output);

/*
 * Makes the file of a recording and its writer.
 */
int
record_output_open(
	struct record_output *output,
	const char *home,
	time_t now,
	const struct media_writer_config *config)
{
	struct media_writer_sink sink;
	struct tm local;
	struct tm *converted;
	int length;
	int made;
	int error;

	/* Nothing is held until each part is made. */
	memset(output, 0, sizeof(*output));
	output->descriptor = -1;

	/* A home that is not an absolute path holds no file. */
	if (home == NULL || home[0] != '/')
		return ENOENT;

	/* The recordings go to ~/Videos, made when it is not there. */
	length = snprintf(output->directory, sizeof(output->directory), "%s/Videos", home);
	if (length < 0 || (size_t)length >= sizeof(output->directory))
		return ENAMETOOLONG;

	/* Makes the directory; one already there is kept. */
	made = mkdir(output->directory, 0755);
	if (made != 0 && errno != EEXIST)
		return errno;

	/* A disk nearly full takes no recording. */
	error = output_room(output->directory);
	if (error != 0)
		return error;

	/* The name is made of the local time of the start. */
	converted = localtime_r(&now, &local);
	if (converted == NULL)
		return EINVAL;

	/* The file, under the first name not taken. */
	error = output_create(output, &local);
	if (error != 0)
		return error;

	/* The writer's bytes go to the file. */
	sink.write_at = output_write_at;
	sink.sync = output_sync;
	sink.context = output;
	error = media_writer_open(&sink, config, &output->writer);
	if (error != 0) {
		output_remove(output);
		return error;
	}

	/* The size of the file before its first picture. */
	output->head_size = media_writer_size(output->writer);

	/* The thread that makes the file durable. */
	error = output_thread_start(output);
	if (error != 0) {
		media_writer_close(output->writer);
		output->writer = NULL;
		output_remove(output);
		return error;
	}

	/* Succeeded: the file takes pictures. */
	return 0;
}

/*
 * Writes one encoded picture at the encoder's time.
 */
int
record_output_picture(
	struct record_output *output,
	const void *data,
	size_t size,
	int64_t time_us,
	int key)
{
	uint64_t before;
	uint64_t after;
	int64_t relative;
	int error;

	/* A writer that failed takes nothing more. */
	if (output->error != 0)
		return output->error;

	/* The file starts with a key picture, at time 0; one before it is left out. */
	if (!output->timed) {
		if (!key)
			return 0;

		/* This picture is the file's first. */
		output->timed = 1;
		output->base_us = time_us;
	}

	/* The picture's time on the file's clock. */
	relative = time_us - output->base_us;

	/* Hands the picture to the writer, which may write a fragment of the earlier ones. */
	before = media_writer_size(output->writer);
	error = media_writer_picture(output->writer, data, size, relative, key);
	if (error != 0) {
		output->error = error;
		return error;
	}

	/* A fragment written ends where this picture starts. */
	after = media_writer_size(output->writer);
	if (after > before)
		output->written_us = relative;

	/* Counts the picture. */
	output->last_us = relative;
	output->pictures++;

	/* Succeeded: the picture is the writer's. */
	return 0;
}

/*
 * Writes one access unit of the sound.
 */
int
record_output_sound(
	struct record_output *output,
	const void *data,
	size_t size)
{
	int error;

	/* A writer that failed takes nothing more. */
	if (output->error != 0)
		return output->error;

	/* The unit goes out with the next fragment of pictures. */
	error = media_writer_sound(output->writer, data, size);
	if (error != 0) {
		output->error = error;
		return error;
	}

	/* Succeeded: the unit is the writer's. */
	return 0;
}

/*
 * Answers when the last picture ends on the file's clock.
 */
int64_t
record_output_end(
	const struct record_output *output,
	int64_t end_us)
{
	int64_t end;

	/* The end given, on the file's times, else a thirtieth of a second after the last picture, as the file's finish. */
	end = -1;
	if (end_us >= 0)
		end = end_us - output->base_us;

	/* The end never falls before the last picture's own end. */
	if (end <= output->last_us)
		end = output->last_us + OUTPUT_LAST_US;

	/* Succeeded: the time in microseconds. */
	return end;
}

/*
 * Answers a failed write or sync.
 */
int
record_output_error(
	struct record_output *output)
{
	int sync_error;

	/* A failed write is the caller's own. */
	if (output->error != 0)
		return output->error;

	/* A failed sync is the thread's. */
	pthread_mutex_lock(&output->lock);

	sync_error = output->sync_error;

	pthread_mutex_unlock(&output->lock);

	/* A sync that failed is answered. */
	if (sync_error != 0)
		return sync_error;

	/* Succeeded: every write and sync went well. */
	return 0;
}

/*
 * Reads how far the recording got.
 */
void
record_output_progress(
	struct record_output *output,
	struct record_progress *progress)
{
	struct statvfs disk;
	int status;

	/* What the file holds, and what was given to it. */
	progress->bytes = media_writer_size(output->writer);
	progress->duration_us = output->last_us;
	progress->pictures = output->pictures;

	/* The room left on the file's disk, asked of the file itself so that a moved one still tells; unknown otherwise. */
	progress->disk_free = UINT64_MAX;
	status = fstatvfs(output->descriptor, &disk);
	if (status == 0)
		progress->disk_free = (uint64_t)disk.f_bavail * (uint64_t)disk.f_frsize;
}

/*
 * Ends the recording and closes the file.
 */
void
record_output_finish(
	struct record_output *output,
	int64_t end_us,
	int reason,
	struct record_result *result)
{
	uint64_t before;
	uint64_t size;
	int64_t end;
	int error;

	/* Nothing is kept until it is shown to be. */
	memset(result, 0, sizeof(*result));

	/* The last write is the main thread's own, after the sync thread ended. */
	error = record_output_error(output);
	output_thread_stop(output);
	if (error == 0)
		error = output->sync_error;

	/* A recording without a picture leaves no file. */
	if (output->pictures == 0U) {
		if (error == 0)
			error = reason;

		/* Ended as asked, with nothing to keep. */
		if (error == 0)
			error = ENODATA;

		/* The result says why no file was kept. */
		result->error = error;
		output_remove(output);
		return;
	}

	/* A file that could not be written ends at its last whole fragment. */
	if (error != 0) {
		result->error = error;
		result->duration_us = output->written_us;
		output_keep(output, result);
		return;
	}

	/* The end after the last picture, on the file's times. */
	end = -1;
	if (end_us >= 0)
		end = end_us - output->base_us;

	/* The whole file's movie box makes it an ordinary MP4. */
	before = media_writer_size(output->writer);
	error = media_writer_finish(output->writer, end);
	if (end <= output->last_us)
		end = output->last_us + OUTPUT_LAST_US;

	/* A finish that failed may still have written the last fragment. */
	if (error != 0) {
		result->error = error;
		size = media_writer_size(output->writer);
		result->duration_us = output->written_us;
		if (size > before)
			result->duration_us = end;

		/* Keeps what is whole of it. */
		output_keep(output, result);
		return;
	}

	/* Succeeded: the whole file is kept, with why it ended. */
	result->error = reason;
	result->duration_us = end;
	output_keep(output, result);
}

/* Refuses a directory whose disk has less room than a recording needs to start; a disk that cannot be asked is taken. */
static int
output_room(
	const char *directory)
{
	struct statvfs disk;
	uint64_t room;
	int descriptor;
	int status;

	/* The directory is opened so that the disk is the one the file goes to. */
	descriptor = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* What an unprivileged program may still write there. */
	status = fstatvfs(descriptor, &disk);
	(void)close(descriptor);
	if (status != 0)
		return 0;

	/* The free bytes of the disk. */
	room = (uint64_t)disk.f_bavail * (uint64_t)disk.f_frsize;
	if (room < RECORD_DISK_STOP_BYTES)
		return ENOSPC;

	/* Succeeded: there is room. */
	return 0;
}

/* Makes the file under the first name not taken. */
static int
output_create(
	struct record_output *output,
	const struct tm *local)
{
	unsigned number;
	int descriptor;
	int error;

	/* O_EXCL makes a new file or refuses, so no other file or link is written to. */
	for (number = 1U; number <= RECORD_NAMES_MAX; number++) {
		error = output_name(output, local, number);
		if (error != 0)
			return error;

		/* Only the owner may read the recording. */
		descriptor = open(output->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (descriptor >= 0) {
			output->descriptor = descriptor;
			break;
		}

		/* Another name helps only against a taken one. */
		if (errno != EEXIST)
			return errno;
	}

	/* Every name is taken. */
	if (number > RECORD_NAMES_MAX)
		return EEXIST;

	/* Succeeded: the file is made and open. */
	return 0;
}

/* Makes the number-th name of the recording's time. */
static int
output_name(
	struct record_output *output,
	const struct tm *local,
	unsigned number)
{
	char stem[64];
	int length;

	/* The stem says when the recording started. */
	length = snprintf(stem, sizeof(stem), "recording-%04d%02d%02d-%02d%02d%02d",
			  local->tm_year + 1900,
			  local->tm_mon + 1,
			  local->tm_mday,
			  local->tm_hour,
			  local->tm_min,
			  local->tm_sec);
	if (length < 0 || (size_t)length >= sizeof(stem))
		return EINVAL;

	/* The number stands before the extension from the second name on. */
	if (number == 1U) {
		length = snprintf(output->path, sizeof(output->path), "%s/%s.mp4", output->directory, stem);
	} else {
		length = snprintf(output->path, sizeof(output->path), "%s/%s-%u.mp4", output->directory, stem, number);
	}

	/* A path cut short is not used. */
	if (length < 0 || (size_t)length >= sizeof(output->path))
		return ENAMETOOLONG;

	/* Succeeded: the path is in the output. */
	return 0;
}

/* Writes all of the writer's bytes at offset (the sink's write_at). */
static int
output_write_at(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	struct record_output *output;
	const unsigned char *bytes;
	size_t done;
	ssize_t count;

	/* The sink's context is the recording's output. */
	output = context;
	bytes = data;

	/* A short or interrupted write is carried on until all of it went. */
	done = 0U;
	while (done < size) {
		count = pwrite(output->descriptor, bytes + done, size - done, (off_t)(offset + done));
		if (count < 0 && errno == EINTR)
			continue;

		/* Any other failure is the writer's to report. */
		if (count < 0)
			return errno;

		/* A write that takes nothing would never end. */
		if (count == 0)
			return EIO;

		/* The bytes that went. */
		done += (size_t)count;
	}

	/* Succeeded: the bytes are in the file. */
	return 0;
}

/* Makes what was written durable (the sink's sync). */
static int
output_sync(
	void *context)
{
	struct record_output *output;
	int status;

	/* The sink's context is the recording's output. */
	output = context;

	/* The file's data and size reach the disk. */
	status = fsync(output->descriptor);
	if (status != 0)
		return errno;

	/* Succeeded: what was written survives a loss of power. */
	return 0;
}

/* Starts the thread that syncs the file, waiting on a clock that does not jump. */
static int
output_thread_start(
	struct record_output *output)
{
	pthread_condattr_t attributes;
	int error;

	/* The lock and the condition the thread sleeps on. */
	error = pthread_mutex_init(&output->lock, NULL);
	if (error != 0)
		return error;

	/* The condition waits on the monotonic clock. */
	error = pthread_condattr_init(&attributes);
	if (error == 0)
		error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);

	/* Makes the condition with that clock. */
	if (error == 0)
		error = pthread_cond_init(&output->wake, &attributes);

	/* The attributes are not needed after it. */
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0) {
		(void)pthread_mutex_destroy(&output->lock);
		return error;
	}

	/* The thread itself. */
	error = pthread_create(&output->thread, NULL, output_thread, output);
	if (error != 0) {
		(void)pthread_cond_destroy(&output->wake);
		(void)pthread_mutex_destroy(&output->lock);
		return error;
	}

	/* Succeeded: the file is synced every ten seconds. */
	return 0;
}

/* Wakes the sync thread, waits for it and takes its lock and condition down. */
static void
output_thread_stop(
	struct record_output *output)
{
	/* The thread sees the end and returns. */
	pthread_mutex_lock(&output->lock);

	output->ending = 1;
	pthread_cond_signal(&output->wake);

	pthread_mutex_unlock(&output->lock);

	/* Nothing uses them after the thread ended. */
	(void)pthread_join(output->thread, NULL);
	(void)pthread_cond_destroy(&output->wake);
	(void)pthread_mutex_destroy(&output->lock);
}

/* Syncs the file every ten seconds until the end. */
static void *
output_thread(
	void *argument)
{
	struct record_output *output;
	struct timespec deadline;
	int error;
	int waited;

	/* The thread's argument is the recording's output. */
	output = argument;

	/* Holds the lock but while the disk answers. */
	pthread_mutex_lock(&output->lock);

	/* Sleeps for a period, then syncs without the lock, so the end is not held up by the disk's answer to it. */
	while (!output->ending) {
		clock_gettime(CLOCK_MONOTONIC, &deadline);
		deadline.tv_sec += OUTPUT_SYNC_SECONDS;
		waited = 0;
		while (!output->ending && waited == 0)
			waited = pthread_cond_timedwait(&output->wake, &output->lock, &deadline);

		/* The end has come while it slept. */
		if (output->ending)
			break;

		pthread_mutex_unlock(&output->lock);

		/* Syncs what the file holds. */
		error = output_sync(output);

		/* Takes the lock again to keep what the sync said. */
		pthread_mutex_lock(&output->lock);

		/* The first failed sync is kept. */
		if (error != 0 && output->sync_error == 0)
			output->sync_error = error;
	}

	pthread_mutex_unlock(&output->lock);

	/* The thread has nothing to answer. */
	return NULL;
}

/* Cuts the file to what the writer says is whole, or removes one with nothing on disk, and closes it. */
static void
output_keep(
	struct record_output *output,
	struct record_result *result)
{
	uint64_t size;
	int status;

	/* A file cut at the head holds no picture. */
	size = media_writer_size(output->writer);
	if (size <= output->head_size) {
		result->duration_us = 0;
		output_remove(output);
		return;
	}

	/* Cuts what a failed write left after the last whole fragment (after a finish, nothing). */
	status = ftruncate(output->descriptor, (off_t)size);
	if (status == 0)
		(void)fsync(output->descriptor);

	/* The file is kept under its name, unless it is no longer there under it. */
	result->bytes = size;
	result->flags = output_name_flags(output);
	if (result->flags == 0U)
		(void)snprintf(result->path, sizeof(result->path), "%s", output->path);

	/* The writer and the file are closed. */
	media_writer_close(output->writer);
	output->writer = NULL;
	(void)close(output->descriptor);
	output->descriptor = -1;
}

/* Tells whether the file was removed (no name is left) or moved (its name is no longer this file) while it was written. */
static uint32_t
output_name_flags(
	struct record_output *output)
{
	struct stat held;
	struct stat named;
	int status;

	/* A file the system cannot tell about is taken to be where it was. */
	status = fstat(output->descriptor, &held);
	if (status != 0)
		return 0U;

	/* No name is left of it. */
	if (held.st_nlink == 0)
		return RECORD_DONE_DELETED;

	/* The name leads nowhere or to another file. */
	status = stat(output->path, &named);
	if (status != 0)
		return RECORD_DONE_MOVED;

	/* The name is another file's now. */
	if (named.st_dev != held.st_dev || named.st_ino != held.st_ino)
		return RECORD_DONE_MOVED;

	/* Succeeded: it is where it was made. */
	return 0U;
}

/* Removes the file, unless its name is another file's by now, and closes it. */
static void
output_remove(
	struct record_output *output)
{
	struct stat held;
	struct stat named;
	int status;

	/* The writer first: it has no bytes to keep. */
	media_writer_close(output->writer);
	output->writer = NULL;

	/* Only the file this recording made goes. */
	status = fstat(output->descriptor, &held);
	if (status == 0)
		status = lstat(output->path, &named);

	/* The name still leads to this file. */
	if (status == 0 &&
	    held.st_dev == named.st_dev &&
	    held.st_ino == named.st_ino)
		(void)unlink(output->path);

	/* Closes the file. */
	(void)close(output->descriptor);
	output->descriptor = -1;
}
