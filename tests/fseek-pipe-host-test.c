/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the error indicator after a seek or a flush that cannot be
 * done on a pipe (BUG-778).
 *
 * fseek, fflush, fclose, stream_flush_locked and stream_write_direct of
 * src/libc/posix.c are cut out of that file and compiled here over the zedBSD
 * stream structure (src/libc/stdio-internal.h), with the stream lock, the
 * registry and the descriptor lookup replaced by stand-ins and write, lseek
 * and close taken from the host.  It checks POSIX: the error indicator is set
 * by a read or write error only.  fseek on a pipe returns -1 with ESPIPE and
 * leaves the stream as it was, and fflush and fclose of a pipe that was read
 * succeed (fflush keeps the unread bytes, because there is nowhere to give
 * them back to and fflush(NULL) reaches a pipe that is still being read: BUG-796),
 * while a failed write of the buffer, or a seek-back that fails for any other
 * reason, still sets the indicator.  fread and fwrite are cut out as well.
 *
 * Build and run with tests/fseek-pipe-host-test.sh (SRC is the posix.c to
 * test; the script builds the cut-out files and applies the mutations).
 */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The host fpos_t is a structure; the zedBSD stream keeps an integer. */
#define fpos_t long
#include "stdio-internal.h"

#define FILE struct __stdio_file
#define fseek zed_fseek
#define fflush zed_fflush
#define fclose zed_fclose
#define fread zed_fread
#define fwrite zed_fwrite
#define flockfile zed_flockfile
#define funlockfile zed_funlockfile

/* How many checks failed. */
static int failures;

/* The registry the cut-out fflush and fclose walk, always empty here. */
static FILE *stream_registry;

static int stream_flush_locked(FILE *stream);
static int stream_write_direct(FILE *stream, const unsigned char *buffer,
			       size_t length, size_t *written);
static ssize_t stream_read_direct(FILE *stream, void *buffer, size_t length);
static int stream_ensure_buffer(FILE *stream);
static int stream_fd(FILE *stream);
static void stream_enter(FILE *stream, int *cancel_state);
static void stream_leave(FILE *stream, int cancel_state);
static void stream_registry_acquire(void);
static void stream_registry_release(void);
static void stream_unregister_locked(FILE *stream);
static void zed_flockfile(FILE *stream);
static void zed_funlockfile(FILE *stream);

/* Stand-ins: the lock and the registry are not what this test is about. */
static void zed_flockfile(FILE *stream) { (void)stream; }
static void zed_funlockfile(FILE *stream) { (void)stream; }
static void stream_registry_acquire(void) {}
static void stream_registry_release(void) {}
static void stream_unregister_locked(FILE *stream) { (void)stream; }
static int stream_fd(FILE *stream) { return (int)(intptr_t)stream->context - 1; }

static void
stream_enter(FILE *stream, int *cancel_state)
{
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, cancel_state);
	zed_flockfile(stream);
}

static void
stream_leave(FILE *stream, int cancel_state)
{
	zed_funlockfile(stream);
	(void)pthread_setcancelstate(cancel_state, NULL);
}

#include FSEEK_BODY
#include FLUSH_BODY
#include WRITE_BODY
#include FFLUSH_BODY
#include FCLOSE_BODY
#include READ_BODY
#include ENSURE_BODY
#include FREAD_BODY
#include FWRITE_BODY

static void
check(int condition, const char *what)
{
	if (!condition) {
		(void)printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Wraps a descriptor in a stream, with a buffer of its own. */
static void
stream_make(FILE *stream, unsigned char *buffer, size_t size, int fd)
{
	memset(stream, 0, sizeof(*stream));
	stream->context = (void *)(intptr_t)(fd + 1);
	stream->buffer = buffer;
	stream->buffer_size = size;
	stream->buffering_mode = _IOFBF;
	stream->ungot_character = EOF;
}

/* Gives a read stream a buffer of three bytes, the last two unread. */
static void
stream_make_reading(FILE *stream, unsigned char *buffer, size_t size, int fd,
		    uint64_t position)
{
	stream_make(stream, buffer, size, fd);
	memcpy(buffer, "xyz", 3);
	stream->buffer_start = 1;
	stream->buffer_length = 3;
	stream->last_operation = 1;
	stream->position = position;
}

/* Gives a write stream a buffer of three bytes that were not written yet. */
static void
stream_make_writing(FILE *stream, unsigned char *buffer, size_t size, int fd)
{
	stream_make(stream, buffer, size, fd);
	memcpy(buffer, "abc", 3);
	stream->buffer_length = 3;
	stream->last_operation = 2;
	stream->position = 3;
}

int
main(void)
{
	unsigned char buffer[64];
	char file[] = "build-fseek-pipe-XXXXXX";
	char got[16];
	FILE stream;
	int pipe_fd[2], fd, result;
	struct sigaction ignore;
	(void)memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	check(sigaction(SIGPIPE, &ignore, NULL) == 0, "setup: SIGPIPE");

	/* 1. fseek on a pipe writer: the buffer goes out, the seek fails, no error. */
	check(pipe(pipe_fd) == 0, "setup: pipe");
	stream_make_writing(&stream, buffer, sizeof(buffer), pipe_fd[1]);
	errno = 0;
	result = zed_fseek(&stream, 0, SEEK_CUR);
	check(result == -1, "1: fseek on a pipe writer returns -1");
	check(errno == ESPIPE, "1: errno is ESPIPE");
	check(stream.error == 0, "1: error indicator stays clear");
	check(stream.buffer_length == 0, "1: the buffer was written out");
	(void)memset(got, 0, sizeof(got));
	check(read(pipe_fd[0], got, 3) == 3 && memcmp(got, "abc", 3) == 0,
	    "1: the buffered bytes reached the pipe");
	(void)close(pipe_fd[0]);
	(void)close(pipe_fd[1]);

	/* 2. fseek on a pipe reader after ungetc: nothing in the stream changes. */
	check(pipe(pipe_fd) == 0, "setup: pipe");
	stream_make_reading(&stream, buffer, sizeof(buffer), pipe_fd[0], 5);
	stream.ungot_character = 'q';
	stream.eof = 1;
	errno = 0;
	result = zed_fseek(&stream, 0, SEEK_CUR);
	check(result == -1, "2: fseek on a pipe reader returns -1");
	check(errno == ESPIPE, "2: errno is ESPIPE");
	check(stream.error == 0, "2: error indicator stays clear");
	check(stream.ungot_character == 'q', "2: the pushed-back character stays");
	check(stream.eof == 1, "2: the end-of-file indicator stays");
	check(stream.buffer_start == 1 && stream.buffer_length == 3 &&
		  stream.last_operation == 1 && stream.position == 5,
	    "2: the read buffer and position stay");
	(void)close(pipe_fd[0]);
	(void)close(pipe_fd[1]);

	/* 3. fseek on a regular file still works, in each of the three modes. */
	fd = mkstemp(file);
	check(fd >= 0 && write(fd, "0123456789", 10) == 10, "setup: file");
	stream_make(&stream, buffer, sizeof(buffer), fd);
	stream.error = 0;
	stream.ungot_character = 'q';
	stream.eof = 1;
	check(zed_fseek(&stream, 3, SEEK_SET) == 0 && stream.position == 3,
	    "3: SEEK_SET 3 gives position 3");
	check(stream.ungot_character == EOF && stream.eof == 0,
	    "3: a successful seek drops the pushed-back character and the eof");
	check(zed_fseek(&stream, 2, SEEK_CUR) == 0 && stream.position == 5,
	    "3: SEEK_CUR 2 gives position 5");
	check(zed_fseek(&stream, -1, SEEK_END) == 0 && stream.position == 9,
	    "3: SEEK_END -1 gives position 9");
	check(zed_fseek(&stream, -20, SEEK_END) == -1 && errno == EINVAL &&
		  stream.error == 0 && stream.position == 9,
	    "3: a seek before the start fails with EINVAL, no error, position kept");
	check(zed_fseek(&stream, -20, SEEK_CUR) == -1 && errno == EINVAL &&
		  stream.error == 0,
	    "3: SEEK_CUR before the start fails with EINVAL, no error");
	check(stream.error == 0, "3: error indicator stays clear");

	/* 4. fseek when the buffered bytes cannot be written: a write error. */
	check(pipe(pipe_fd) == 0, "setup: pipe");
	(void)close(pipe_fd[0]);
	stream_make_writing(&stream, buffer, sizeof(buffer), pipe_fd[1]);
	errno = 0;
	result = zed_fseek(&stream, 0, SEEK_CUR);
	check(result == -1 && errno == EPIPE, "4: write to a closed pipe fails");
	check(stream.error == 1, "4: the write error sets the indicator");
	(void)close(pipe_fd[1]);

	/* 5. fflush of a pipe reader succeeds and keeps the unread bytes (BUG-796). */
	check(pipe(pipe_fd) == 0, "setup: pipe");
	stream_make_reading(&stream, buffer, sizeof(buffer), pipe_fd[0], 5);
	result = zed_fflush(&stream);
	check(result == 0, "5: fflush of a pipe reader returns 0");
	check(stream.error == 0, "5: fflush leaves the indicator clear");
	check(stream.buffer_start == 1 && stream.buffer_length == 3 &&
		  stream.last_operation == 1,
	    "5: the unread bytes were kept");

	/* 6. fclose of a pipe reader returns 0 and closes the descriptor. */
	stream_make_reading(&stream, buffer, sizeof(buffer), pipe_fd[0], 5);
	errno = 0;
	result = zed_fclose(&stream);
	check(result == 0, "6: fclose of a pipe reader returns 0");
	check(fcntl(pipe_fd[0], F_GETFD) == -1 && errno == EBADF,
	    "6: fclose closed the descriptor");
	(void)close(pipe_fd[1]);

	/* 7. fflush and fclose of a seekable reader still give the bytes back. */
	(void)lseek(fd, 5, SEEK_SET);
	stream_make_reading(&stream, buffer, sizeof(buffer), fd, 5);
	check(zed_fflush(&stream) == 0 && stream.error == 0 &&
		  lseek(fd, 0, SEEK_CUR) == 3,
	    "7: fflush of a file reader moves the offset back by the unread 2");

	/* 8. A seek-back that fails for another reason is still an error. */
	stream_make_reading(&stream, buffer, sizeof(buffer), 1000, 5);
	result = zed_fflush(&stream);
	check(result == EOF && stream.error == 1,
	    "8: fflush with a bad descriptor fails and sets the indicator");
	stream_make_reading(&stream, buffer, sizeof(buffer), 1000, 5);
	result = zed_fclose(&stream);
	check(result == EOF, "8: fclose with a bad descriptor fails");

	/* 9. A write stream's fflush and a failed one keep their behaviour. */
	check(pipe(pipe_fd) == 0, "setup: pipe");
	stream_make_writing(&stream, buffer, sizeof(buffer), pipe_fd[1]);
	check(zed_fflush(&stream) == 0 && stream.error == 0 &&
		  read(pipe_fd[0], got, 3) == 3 && memcmp(got, "abc", 3) == 0,
	    "9: fflush of a pipe writer writes the buffer");
	(void)close(pipe_fd[0]);
	stream_make_writing(&stream, buffer, sizeof(buffer), pipe_fd[1]);
	check(zed_fflush(&stream) == EOF && stream.error == 1,
	    "9: fflush to a closed pipe fails and sets the indicator");
	(void)close(pipe_fd[1]);

	/* 10. Bytes read from a pipe are not lost by fflush(stream) or fflush(NULL). */
	{
		static unsigned char data[20000], all[20000], small[4096];
		size_t total, n, i;
		int round;

		for (i = 0; i < sizeof(data); i++)
			data[i] = (unsigned char)(i * 7 + i / 251);
		for (round = 0; round < 2; round++) {
			check(pipe(pipe_fd) == 0, "setup: pipe");
			check(write(pipe_fd[1], data, sizeof(data)) ==
			    (ssize_t)sizeof(data), "setup: fill the pipe");
			(void)close(pipe_fd[1]);
			stream_make(&stream, small, sizeof(small), pipe_fd[0]);
			total = 0;
			for (i = 0; i < 100; i++)
				total += zed_fread(all + total, 1, 1, &stream);
			if (round == 0) {
				result = zed_fflush(&stream);
			} else {
				stream_registry = &stream;
				result = zed_fflush(NULL);
				stream_registry = NULL;
			}
			check(result == 0 && stream.error == 0,
			    "10: fflush while reading a pipe succeeds");
			while ((n = zed_fread(all + total, 1, sizeof(all) - total,
					      &stream)) != 0)
				total += n;
			check(total == sizeof(data) && memcmp(all, data, total) == 0,
			    round == 0 ?
				"10: no byte lost after fflush(stream) of a pipe reader" :
				"10: no byte lost after fflush(NULL) of a pipe reader");
			(void)close(pipe_fd[0]);
		}
	}

	/* 11. fwrite after a read of a stream that cannot seek writes only its own bytes. */
	{
		int pair[2];

		check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0,
		    "setup: socketpair");
		/* A failure must not leave the read below waiting for ever. */
		(void)fcntl(pair[1], F_SETFL, O_NONBLOCK);
		stream_make_reading(&stream, buffer, sizeof(buffer), pair[0], 5);
		check(zed_fwrite("QQ", 1, 2, &stream) == 2,
		    "11: fwrite after a read returns the count");
		check(stream.last_operation == 2 && stream.buffer_length == 2 &&
			  memcmp(buffer, "QQ", 2) == 0,
		    "11: the read bytes are not in the write buffer");
		check(zed_fflush(&stream) == 0 && stream.error == 0,
		    "11: fflush of the written bytes succeeds");
		(void)memset(got, 0, sizeof(got));
		check(read(pair[1], got, sizeof(got)) == 2 &&
			  memcmp(got, "QQ", 2) == 0,
		    "11: only the written bytes reached the peer");
		(void)close(pair[0]);
		(void)close(pair[1]);
	}

	(void)close(fd);
	(void)unlink(file);
	(void)printf("fseek-pipe-host-test: %s (%d failures)\n",
	    failures == 0 ? "PASS" : "FAIL", failures);
	return failures == 0 ? 0 : 1;
}
