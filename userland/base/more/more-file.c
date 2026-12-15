/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the files the more command shows and keeps the index of their lines.
 */

#include "userland/base/more/more.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* How many bytes are read from a file each time the index has to grow. */
#define MORE_FILE_CHUNK 65536U

static int more_file_add_line(struct more_file *file, off_t start);
static int more_file_fill(struct more_file *file);
static int more_file_spill(struct more_file *file);

/*
 * Starts a scan for lines at the beginning of a text.
 */
void
more_scan_start(
	struct more_scan *scan)
{
	/* The first byte of a text begins a line, and no line has been seen. */
	scan->at_start = 1;
	scan->last_empty = 0;
}

/*
 * Tells what the next byte of a text is to the scan for lines.
 *
 * With squeezing, an empty line that follows an empty line is dropped.  A
 * line of only a carriage return is not empty.
 */
int
more_scan_step(
	struct more_scan *scan,
	int squeeze,
	unsigned char byte)
{
	/* A byte inside a line only tells whether the line ends. */
	if (!scan->at_start) {
		if (byte == '\n')
			scan->at_start = 1;

		/* Succeeded: the byte is part of a line. */
		return MORE_SCAN_INSIDE;
	}

	/* A newline ends the line this byte begins, and begins the next. */
	scan->at_start = (byte == '\n');

	/* An empty line after an empty line is squeezed out. */
	if (squeeze && byte == '\n' && scan->last_empty)
		return MORE_SCAN_DROP;

	/* Remembers whether the line that begins here is empty. */
	scan->last_empty = (byte == '\n');

	/* Succeeded: this byte begins a line that is kept. */
	return MORE_SCAN_START;
}

/*
 * Opens a file to show.  A lone minus is the standard input.  Gives 0, or
 * the error number.
 */
int
more_file_open(
	struct more_file *file,
	const char *operand,
	int squeeze)
{
	struct stat status;
	int descriptor;
	off_t position;
	int error;
	int is_standard_input;
	int status_result;
	int is_directory;
	int is_regular;

	/* Starts from a file that has read nothing. */
	memset(file, 0, sizeof(*file));
	file->fd = -1;
	file->source = -1;
	file->total = -1;
	file->squeeze = squeeze;
	file->scan_at_start = 1;

	/* Tells whether the operand names the standard input. */
	is_standard_input = (strcmp(operand, "-") == 0);

	/* The standard input is read where it is, a file is opened. */
	if (is_standard_input) {
		file->name = "(standard input)";
		file->is_stdin = 1;
		descriptor = STDIN_FILENO;
	} else {
		file->name = operand;
		descriptor = open(operand, O_RDONLY | O_CLOEXEC);
		if (descriptor < 0)
			return errno;
	}

	/* Learns what the descriptor is. */
	status_result = fstat(descriptor, &status);
	if (status_result != 0) {
		error = errno;
		if (!file->is_stdin)
			close(descriptor);

		/* Reports why the file could not be examined. */
		return error;
	}

	/* A directory cannot be shown. */
	is_directory = S_ISDIR(status.st_mode);
	if (is_directory) {
		if (!file->is_stdin)
			close(descriptor);

		/* Reports that a directory cannot be shown. */
		return EISDIR;
	}

	/* A regular file that can be read again at any offset is read in place. */
	position = -1;
	is_regular = S_ISREG(status.st_mode);
	if (is_regular)
		position = lseek(descriptor, 0, SEEK_CUR);

	/* Reads a file that can be read again in place. */
	if (position >= 0) {
		file->seekable = 1;
		file->fd = descriptor;
		file->total = status.st_size;

		/* Succeeded: the file is read in place. */
		return 0;
	}

	/* Anything else is copied into a temporary file as it is read. */
	file->source = descriptor;
	file->own_source = !file->is_stdin;
	error = more_file_spill(file);
	if (error != 0) {
		more_file_close(file);
		return error;
	}

	/* Succeeded: the bytes will be copied as they come. */
	return 0;
}

/*
 * Reads far enough that the index holds a line and tells where the next
 * line starts, or the end of the file, so that the line is whole.  A line
 * of SIZE_MAX asks for the whole file.  Gives 0, or the error number.
 */
int
more_file_need(
	struct more_file *file,
	size_t line)
{
	size_t target;
	int error;

	/* The line after the wanted one tells where the wanted one ends. */
	target = SIZE_MAX;
	if (line != SIZE_MAX)
		target = line + 1U;

	/* Reads more until the index reaches the target or the file ends. */
	while (!file->complete && (target == SIZE_MAX || file->lines <= target)) {
		error = more_file_fill(file);
		if (error != 0)
			return error;
	}

	/* Succeeded: the index covers the wanted line. */
	return 0;
}

/*
 * Reads the bytes of a line, without its newline.  A carriage return that
 * ends the line is dropped unless the caller keeps it.  A line longer than
 * the room is cut.  Gives the length, or -1 on a read error.
 */
ssize_t
more_file_line(
	struct more_file *file,
	size_t line,
	unsigned char *buffer,
	size_t size,
	int keep_cr)
{
	off_t start;
	size_t amount;
	ssize_t got;
	unsigned char *newline;
	size_t length;

	/* A line the index does not have is empty. */
	if (line >= file->lines)
		return 0;

	/* Decides how much of the line to read: no more than is known, nor than fits. */
	start = file->line[line];
	amount = size;
	if (amount > MORE_LINE_READ_MAX)
		amount = MORE_LINE_READ_MAX;

	/* Never reads past what is known of the file. */
	if ((off_t)amount > file->size - start)
		amount = (size_t)(file->size - start);

	/* Reads the line from the file, again if a signal interrupts. */
	do {
		got = pread(file->fd, buffer, amount, start);
	} while (got < 0 && errno == EINTR);
	if (got < 0)
		return -1;

	/* The line ends at its newline. */
	length = (size_t)got;
	newline = (unsigned char *)memchr(buffer, '\n', length);
	if (newline != NULL)
		length = (size_t)(newline - buffer);

	/* A carriage return before the newline is part of the line ending. */
	if (!keep_cr && length > 0 && buffer[length - 1U] == '\r')
		length--;

	/* Succeeded: reports the length of the line. */
	return (ssize_t)length;
}

/*
 * Forgets the index and starts it over, for a file that may have changed.  A
 * file that is copied as it is read cannot be read again, and is left.
 */
int
more_file_reload(
	struct more_file *file)
{
	struct stat status;
	int status_result;

	/* A file that was copied cannot be read a second time. */
	if (!file->seekable)
		return 0;

	/* Forgets the lines and starts reading from the beginning. */
	file->lines = 0;
	file->size = 0;
	file->complete = 0;
	file->scan_at_start = 1;
	file->scan_last_empty = 0;

	/* Takes the size the file has now. */
	status_result = fstat(file->fd, &status);
	if (status_result == 0)
		file->total = status.st_size;

	/* Succeeded: the index is empty and grows again as it is needed. */
	return 0;
}

/*
 * Closes a file and frees its index.
 */
void
more_file_close(
	struct more_file *file)
{
	/* Closes the descriptor the lines are read from, unless it is the standard input. */
	if (file->fd >= 0 && !(file->is_stdin && file->seekable))
		close(file->fd);

	/* Forgets the descriptor. */
	file->fd = -1;

	/* Closes the descriptor the bytes came from when this file opened it. */
	if (file->source >= 0 && file->own_source)
		close(file->source);

	/* Forgets the source. */
	file->source = -1;

	/* Frees the index. */
	free(file->line);
	file->line = NULL;
	file->lines = 0;
	file->capacity = 0;
}

/*
 * Adds the start of a line to the index.
 */
static int
more_file_add_line(
	struct more_file *file,
	off_t start)
{
	off_t *grown;
	size_t capacity;

	/* Makes room for one more line, doubling so the growth is cheap. */
	if (file->lines == file->capacity) {
		capacity = file->capacity * 2U;
		if (capacity == 0)
			capacity = 1024U;

		/* Grows the index to the new capacity. */
		grown = (off_t *)realloc(file->line, capacity * sizeof(off_t));
		if (grown == NULL)
			return ENOMEM;

		/* Keeps the larger index. */
		file->line = grown;
		file->capacity = capacity;
	}

	/* Records where the line starts. */
	file->line[file->lines] = start;
	file->lines++;

	/* Succeeded: the line is in the index. */
	return 0;
}

/*
 * Reads one more chunk of the file and indexes its lines.  The end of the
 * file marks the index complete.
 */
static int
more_file_fill(
	struct more_file *file)
{
	unsigned char buffer[MORE_FILE_CHUNK];
	ssize_t got;
	ssize_t written;
	size_t done;
	size_t at;
	struct more_scan scan;
	int kind;
	int error;
	int stop;

	/* Reads the next bytes: in place for a regular file, from the source otherwise. */
	do {
		if (file->seekable)
			got = pread(file->fd, buffer, sizeof(buffer), file->size);
		else
			got = read(file->source, buffer, sizeof(buffer));

		/* A signal that stops the command also stops the wait. */
		if (got < 0 && errno == EINTR) {
			stop = more_stop_signal();
			if (stop != 0)
				return EINTR;
		}
	} while (got < 0 && errno == EINTR);
	if (got < 0)
		return errno;

	/* The end of the file completes the index. */
	if (got == 0) {
		file->complete = 1;

		/* Succeeded: nothing more will come. */
		return 0;
	}

	/* Keeps a copy of what was read, so that it can be read again. */
	if (!file->seekable) {
		done = 0;
		while (done < (size_t)got) {
			written = write(file->fd, buffer + done, (size_t)got - done);
			if (written < 0) {
				if (errno == EINTR)
					continue;

				/* Reports why the copy could not be written. */
				return errno;
			}

			/* Counts the bytes that are written. */
			done += (size_t)written;
		}
	}

	/* Finds the lines that begin in these bytes. */
	scan.at_start = file->scan_at_start;
	scan.last_empty = file->scan_last_empty;
	for (at = 0; at < (size_t)got; at++) {
		kind = more_scan_step(&scan, file->squeeze, buffer[at]);
		if (kind != MORE_SCAN_START)
			continue;

		/* Records where the line starts. */
		error = more_file_add_line(file, file->size + (off_t)at);
		if (error != 0)
			return error;
	}

	/* Remembers where the scan stands for the next chunk. */
	file->scan_at_start = scan.at_start;
	file->scan_last_empty = scan.last_empty;
	file->size += (off_t)got;

	/* Succeeded: the index covers the bytes read. */
	return 0;
}

/*
 * Makes the temporary file a pipe's bytes are copied into.  The file is
 * unlinked at once, so it goes away when it is closed.
 */
static int
more_file_spill(
	struct more_file *file)
{
	const char *directory;
	char path[1024];
	int length;
	int descriptor;
	int error;

	/* Chooses the directory the copy goes in. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";

	/* Makes the name of the copy. */
	length = snprintf(path, sizeof(path), "%s/more.XXXXXX", directory);
	if (length < 0 || (size_t)length >= sizeof(path))
		return ENAMETOOLONG;

	/* Creates the copy, then removes its name, so nothing is left behind. */
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return errno;

	/* Removes the name of the copy, so nothing is left behind. */
	unlink(path);

	/* The copy is not inherited by a program the editor starts. */
	error = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (error != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* Succeeded: the copy is where the lines are read back from. */
	file->fd = descriptor;
	return 0;
}
