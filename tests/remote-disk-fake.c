/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The disk that loses bytes (remote-disk-fake.h).  It keeps, per watched
 * file, the bytes that last reached the disk and the number of its latest
 * failure, and per descriptor the number it was last told.
 */

#include "tests/remote-disk-fake.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most watched files and the highest descriptor. */
#define FAKE_FILES		64
#define FAKE_DESCRIPTORS	4096

/* One watched file, kept until the next reset. */
struct fake_file {
	dev_t device;
	ino_t inode;
	char path[1500];
	unsigned char *bytes;		/* what last reached the disk */
	size_t size;
	uint64_t number;		/* of the latest failure; 0: none */
	int error;			/* of that failure */
	int told;			/* somebody was told of it */
};

/* What one descriptor on a watched file was told. */
struct fake_descriptor {
	int used;
	int file;			/* index in fake_files */
	uint64_t seen;			/* the latest failure it need not hear of */
};

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fake_file fake_files[FAKE_FILES];
static int fake_file_count;
static struct fake_descriptor fake_descriptors[FAKE_DESCRIPTORS];
static char fake_directory[1200];	/* "" : nothing is watched */
static int fake_error;
static uint64_t fake_from;
static uint64_t fake_size;
static unsigned fake_times;		/* flushes still to fail */
static unsigned fake_told;

int __real_open(const char *path, int flags, ...);
int __real_close(int descriptor);
int __real_fsync(int descriptor);
int __wrap_open(const char *path, int flags, ...);
int __wrap_close(int descriptor);

static int fake_watched(const char *path);
static int fake_passing(int error);
static void fake_snapshot(struct fake_file *file);
static void fake_lose(struct fake_file *file);
static void fake_track(int descriptor, const char *path);

void
disk_fake_arm(
	const char *directory,
	int error,
	uint64_t lose_from,
	uint64_t lose_size,
	unsigned times)
{
	/* Keeps the plan and the directory it is about. */
	(void)pthread_mutex_lock(&fake_lock);

	snprintf(fake_directory, sizeof(fake_directory), "%s", directory);
	fake_error = error;
	fake_from = lose_from;
	fake_size = lose_size;
	fake_times = times;

	(void)pthread_mutex_unlock(&fake_lock);
}

void
disk_fake_write_back(void)
{
	struct fake_file *file;
	int index;
	int passing;

	/* A failure that only passes leaves nothing to see. */
	(void)pthread_mutex_lock(&fake_lock);

	passing = fake_passing(fake_error);
	for (index = 0; index < fake_file_count && fake_times != 0 && passing == 0; index++) {
		file = &fake_files[index];
		fake_times--;
		file->number++;
		file->error = fake_error;
		file->told = 0;
		fake_lose(file);
	}

	(void)pthread_mutex_unlock(&fake_lock);
}

void
disk_fake_reset(void)
{
	int index;

	/* Forgets every file and descriptor, and the plan. */
	(void)pthread_mutex_lock(&fake_lock);

	for (index = 0; index < fake_file_count; index++)
		free(fake_files[index].bytes);
	memset(fake_files, 0, sizeof(fake_files));
	memset(fake_descriptors, 0, sizeof(fake_descriptors));
	fake_file_count = 0;
	fake_directory[0] = '\0';
	fake_times = 0;
	fake_told = 0;

	(void)pthread_mutex_unlock(&fake_lock);
}

unsigned
disk_fake_failures(void)
{
	unsigned told;

	(void)pthread_mutex_lock(&fake_lock);
	told = fake_told;
	(void)pthread_mutex_unlock(&fake_lock);
	return told;
}

int
disk_fake_fsync(
	int descriptor)
{
	struct fake_descriptor *here;
	struct fake_file *file;
	int error;
	int result;

	/* A descriptor that is not on a watched file flushes as it is. */
	(void)pthread_mutex_lock(&fake_lock);

	if (descriptor < 0 || descriptor >= FAKE_DESCRIPTORS || fake_descriptors[descriptor].used == 0) {
		(void)pthread_mutex_unlock(&fake_lock);
		result = __real_fsync(descriptor);
		return result;
	}
	here = &fake_descriptors[descriptor];
	file = &fake_files[here->file];

	/* A failure that only passes is told and changes nothing. */
	if (fake_times != 0 && fake_passing(fake_error) != 0) {
		fake_times--;
		fake_told++;
		error = fake_error;
		(void)pthread_mutex_unlock(&fake_lock);
		errno = error;
		return -1;
	}

	/* Writing back fails: the bytes go, and the file has a new failure. */
	if (fake_times != 0) {
		fake_times--;
		file->number++;
		file->error = fake_error;
		file->told = 0;
		fake_lose(file);
	}

	/* This description hears of a failure it was not told yet, once. */
	if (here->seen < file->number) {
		here->seen = file->number;
		file->told = 1;
		fake_told++;
		error = file->error;
		(void)pthread_mutex_unlock(&fake_lock);
		errno = error;
		return -1;
	}

	/* The file as it is now is what reached the disk. */
	result = __real_fsync(descriptor);
	if (result == 0)
		fake_snapshot(file);

	(void)pthread_mutex_unlock(&fake_lock);
	return result;
}

/* Opens, and notes a descriptor on a watched file. */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;
	int opened;

	/* The mode is there only when the file may be made. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}

	opened = __real_open(path, flags, mode);
	if (opened >= 0)
		fake_track(opened, path);
	return opened;
}

/* Closes, and forgets what the descriptor was told. */
int
__wrap_close(
	int descriptor)
{
	int result;

	(void)pthread_mutex_lock(&fake_lock);
	if (descriptor >= 0 && descriptor < FAKE_DESCRIPTORS)
		fake_descriptors[descriptor].used = 0;
	(void)pthread_mutex_unlock(&fake_lock);

	result = __real_close(descriptor);
	return result;
}

/* 1 for the bytes of a change in the watched directory.  The lock is held. */
static int
fake_watched(
	const char *path)
{
	size_t length;
	size_t index;
	const char *name;

	length = strlen(fake_directory);
	if (length == 0 || strncmp(path, fake_directory, length) != 0 || path[length] != '/')
		return 0;
	name = path + length + 1U;
	if (strlen(name) != 16U)
		return 0;
	for (index = 0; index < 16U; index++) {
		if (strchr("0123456789abcdef", name[index]) == NULL)
			return 0;
	}
	return 1;
}

/* 1 for a failure that loses nothing. */
static int
fake_passing(
	int error)
{
	return error == ENOMEM || error == EINTR || error == EBUSY || error == EAGAIN;
}

/* Takes the whole file as what is on the disk.  The lock is held. */
static void
fake_snapshot(
	struct fake_file *file)
{
	struct stat status;
	unsigned char *bytes;
	size_t size;
	int opened;

	opened = __real_open(file->path, O_RDONLY);
	if (opened < 0 || fstat(opened, &status) != 0)
		exit(2);
	size = (size_t)status.st_size;
	bytes = malloc(size + 1U);
	if (bytes == NULL || (size != 0 && pread(opened, bytes, size, 0) != (ssize_t)size))
		exit(2);
	(void)__real_close(opened);
	free(file->bytes);
	file->bytes = bytes;
	file->size = size;
}

/* Puts back, in the lost range, what was on the disk; past its end, zeros.  The lock is held. */
static void
fake_lose(
	struct fake_file *file)
{
	struct stat status;
	unsigned char byte;
	uint64_t at;
	uint64_t end;
	int opened;

	opened = __real_open(file->path, O_WRONLY);
	if (opened < 0 || fstat(opened, &status) != 0)
		exit(2);
	end = fake_from + fake_size;
	if (end > (uint64_t)status.st_size)
		end = (uint64_t)status.st_size;
	for (at = fake_from; at < end; at++) {
		byte = 0;
		if (at < file->size)
			byte = file->bytes[at];
		if (pwrite(opened, &byte, 1, (off_t)at) != 1)
			exit(2);
	}
	(void)__real_close(opened);
}

/* Notes a descriptor; a file seen for the first time is on the disk as it is. */
static void
fake_track(
	int descriptor,
	const char *path)
{
	struct stat status;
	struct fake_file *file;
	int index;
	int watched;

	(void)pthread_mutex_lock(&fake_lock);

	watched = fake_watched(path);
	if (descriptor >= FAKE_DESCRIPTORS || watched == 0 || fstat(descriptor, &status) != 0) {
		(void)pthread_mutex_unlock(&fake_lock);
		return;
	}
	for (index = 0; index < fake_file_count; index++) {
		if (fake_files[index].device == status.st_dev && fake_files[index].inode == status.st_ino &&
		    strcmp(fake_files[index].path, path) == 0)
			break;
	}
	if (index == fake_file_count) {
		if (fake_file_count == FAKE_FILES)
			exit(2);
		file = &fake_files[fake_file_count++];
		file->device = status.st_dev;
		file->inode = status.st_ino;
		snprintf(file->path, sizeof(file->path), "%s", path);
		file->told = 1;
		fake_snapshot(file);
	}

	/* A failure nobody was told of is seen by a new description too. */
	file = &fake_files[index];
	fake_descriptors[descriptor].used = 1;
	fake_descriptors[descriptor].file = index;
	fake_descriptors[descriptor].seen = file->number;
	if (file->told == 0)
		fake_descriptors[descriptor].seen = file->number - 1U;

	(void)pthread_mutex_unlock(&fake_lock);
}
