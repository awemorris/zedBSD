/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * POSIX memory streams on top of funopen: fmemopen, open_memstream and
 * open_wmemstream.
 *
 * Every stream is a funopen stream whose cookie owns the memory, so nothing
 * here looks inside a FILE.
 *
 * fmemopen works on a buffer of fixed size.  The stream is unbuffered, so a
 * byte written is in the buffer at once and no unread input is left in a
 * stdio buffer that a relative seek would have to take into account.
 *
 * open_memstream works on a buffer that grows.  Each write, seek and close
 * stores the buffer's address and size where the caller asked for them, so
 * the caller finds them current after fflush and fclose.
 *
 * open_wmemstream is open_memstream counted in wide characters.  stdio
 * hands the cookie the multibyte form of what was written, and the cookie
 * converts it back with mbrtowc, keeping the state of a character that is
 * split between two writes.
 *
 * Limits of this implementation:
 * - After a read, a write on an a+ fmemopen stream goes to the end of the
 *   contents.  The stdio position (ftell) then counts the bytes written from
 *   the earlier position, so it differs from the cookie's.  A stream that is
 *   not both read and written after the first write is not affected.
 * - ftell of an open_wmemstream stream counts bytes, not wide characters,
 *   when a character outside ASCII was written.  fseek takes its offset as a
 *   number of wide characters.
 */

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* How many bytes an open_memstream buffer holds at first. */
#define MEMORY_STREAM_FIRST_CAPACITY 64

/* How many wide characters an open_wmemstream buffer holds at first. */
#define WIDE_MEMORY_STREAM_FIRST_CAPACITY 16

/*
 * The state of one fmemopen stream.
 *
 * The stream's close function frees it, and frees buffer too when fmemopen
 * allocated it.
 */
struct memory_file {
	char *buffer;
	size_t size;          /* the max_size argument */
	size_t position;      /* the current position */
	size_t end;           /* the end of the contents */
	int append;           /* the mode begins with 'a' */
	int owned;            /* fmemopen allocated the buffer */
};

/*
 * The state of one open_memstream stream.
 *
 * The stream's close function frees it; the buffer stays, because the caller
 * owns it from then on.
 */
struct memory_stream {
	char **bufp;
	size_t *sizep;
	char *buffer;
	size_t capacity;      /* bytes allocated, always more than length */
	size_t length;        /* the current buffer length */
	size_t position;
};

/*
 * The state of one open_wmemstream stream.
 *
 * The stream's close function frees it; the buffer stays, because the caller
 * owns it from then on.
 */
struct wide_memory_stream {
	wchar_t **bufp;
	size_t *sizep;
	wchar_t *buffer;
	size_t capacity;      /* wide characters allocated, always more than length */
	size_t length;        /* in wide characters */
	size_t position;      /* in wide characters */
	mbstate_t state;      /* a character split between two writes */
};

static int memory_mode(const char *mode, int *kind, int *update);
static int memory_seek_target(size_t position, size_t end, fpos_t offset, int whence, size_t limit, int excess_error, size_t *target);
static int memory_file_read(void *cookie, char *out, int count);
static int memory_file_write(void *cookie, const char *in, int count);
static fpos_t memory_file_seek(void *cookie, fpos_t offset, int whence);
static int memory_file_close(void *cookie);
static void memory_stream_publish(struct memory_stream *stream);
static int memory_stream_grow(struct memory_stream *stream, size_t need);
static int memory_stream_write(void *cookie, const char *in, int count);
static fpos_t memory_stream_seek(void *cookie, fpos_t offset, int whence);
static int memory_stream_close(void *cookie);
static void wide_memory_stream_publish(struct wide_memory_stream *stream);
static int wide_memory_stream_grow(struct wide_memory_stream *stream, size_t need);
static int wide_memory_stream_write(void *cookie, const char *in, int count);
static fpos_t wide_memory_stream_seek(void *cookie, fpos_t offset, int whence);
static int wide_memory_stream_close(void *cookie);

/*
 * Opens a stream on a buffer of fixed size.
 *
 * The mode is one of r, w, a, each with an optional b and an optional +, in
 * either order.  The standard leaves any other mode undefined; this
 * implementation refuses it with EINVAL.  The b has no effect.  A buffer
 * size of zero is refused with EINVAL.  A null buffer is allocated, zeroed
 * and freed at fclose, whether or not the mode has a +.
 */
FILE *
fmemopen(
	void *buffer,
	size_t size,
	const char *mode)
{
	struct memory_file *file;
	FILE *stream;
	char *found;
	int kind;
	int update;
	int saved_errno;
	int status;
	int (*readfn)(void *, char *, int);
	int (*writefn)(void *, const char *, int);

	/* Refuses a mode the standard does not define. */
	status = memory_mode(mode, &kind, &update);
	if (status != 0) {
		errno = EINVAL;
		return NULL;
	}

	/* Refuses a buffer of no size. */
	if (size == 0) {
		errno = EINVAL;
		return NULL;
	}

	/* Allocates the state of the stream. */
	file = calloc(1, sizeof(*file));
	if (file == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Takes the caller's buffer, or allocates a zeroed one. */
	file->buffer = buffer;
	file->size = size;
	if (buffer == NULL) {
		file->buffer = calloc(1, size);
		if (file->buffer == NULL) {
			free(file);
			errno = ENOMEM;
			return NULL;
		}

		/* The buffer is ours, so close frees it. */
		file->owned = 1;
	}

	/* Sets the position and the end of the contents by the mode. */
	if (kind == 'r') {
		file->position = 0;
		file->end = size;
	} else if (kind == 'w') {
		file->buffer[0] = '\0';
		file->position = 0;
		file->end = 0;
	} else {
		file->append = 1;
		file->end = 0;
		if (buffer != NULL) {
			/* The contents end at the first null byte, or fill the buffer. */
			file->end = size;
			found = memchr(buffer, '\0', size);
			if (found != NULL) {
				file->end = (size_t)(found - (char *)buffer);
			}
		}

		/* An append stream starts at the end of the contents. */
		file->position = file->end;
	}

	/* Chooses which directions the stream has. */
	readfn = NULL;
	writefn = NULL;
	if (kind == 'r' || update) {
		readfn = memory_file_read;
	}

	/* A stream that only reads has no write function. */
	if (kind != 'r' || update) {
		writefn = memory_file_write;
	}

	/* Creates the stream. */
	stream = funopen(file, readfn, writefn, memory_file_seek, memory_file_close);
	if (stream == NULL) {
		saved_errno = errno;
		if (file->owned) {
			free(file->buffer);
		}

		/* Frees the state, and reports why the stream was not made. */
		free(file);
		errno = saved_errno;
		return NULL;
	}

	/*
	 * Takes away the stdio buffer.  Bytes written are then in the buffer at
	 * once, and a relative seek has no unread input to account for.
	 */
	(void)setvbuf(stream, NULL, _IONBF, 0);

	/*
	 * Moves the stdio position, which starts at zero, to where the cookie
	 * is.  Only an append stream starts elsewhere.
	 */
	if (file->position != 0) {
		if (file->position > (size_t)LONG_MAX) {
			(void)fclose(stream);
			errno = EOVERFLOW;
			return NULL;
		}

		/* Seeks, which takes the cookie there as well. */
		status = fseek(stream, (long)file->position, SEEK_SET);
		if (status != 0) {
			saved_errno = errno;
			(void)fclose(stream);
			errno = saved_errno;
			return NULL;
		}
	}

	/* Returns the stream. */
	return stream;
}

/*
 * Opens a byte stream that writes to a growing memory buffer.
 *
 * After fflush and fclose, *bufp is the buffer and *sizep the smaller of
 * the length of the contents and the file position.  The buffer always has
 * a null byte after the contents; the caller frees it after fclose.
 */
FILE *
open_memstream(
	char **bufp,
	size_t *sizep)
{
	struct memory_stream *cookie;
	FILE *stream;
	int saved_errno;

	/* Refuses a missing place to report the buffer. */
	if (bufp == NULL || sizep == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Allocates the state of the stream. */
	cookie = calloc(1, sizeof(*cookie));
	if (cookie == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Allocates the first buffer, which holds nothing but zeros. */
	cookie->buffer = calloc(1, MEMORY_STREAM_FIRST_CAPACITY);
	if (cookie->buffer == NULL) {
		free(cookie);
		errno = ENOMEM;
		return NULL;
	}

	/* Fills in the state. */
	cookie->bufp = bufp;
	cookie->sizep = sizep;
	cookie->capacity = MEMORY_STREAM_FIRST_CAPACITY;
	cookie->length = 0;
	cookie->position = 0;

	/* Creates the stream, which only writes. */
	stream = funopen(cookie, NULL, memory_stream_write, memory_stream_seek, memory_stream_close);
	if (stream == NULL) {
		saved_errno = errno;
		free(cookie->buffer);
		free(cookie);
		errno = saved_errno;
		return NULL;
	}

	/* Reports the empty buffer, and makes the stream byte-oriented. */
	memory_stream_publish(cookie);
	(void)fwide(stream, -1);

	/* Returns the stream. */
	return stream;
}

/*
 * Opens a wide stream that writes to a growing memory buffer.
 *
 * It is open_memstream counted in wide characters: *sizep is a number of
 * wide characters, and a null wide character follows the contents.
 */
FILE *
open_wmemstream(
	wchar_t **bufp,
	size_t *sizep)
{
	struct wide_memory_stream *cookie;
	FILE *stream;
	int saved_errno;

	/* Refuses a missing place to report the buffer. */
	if (bufp == NULL || sizep == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Allocates the state of the stream. */
	cookie = calloc(1, sizeof(*cookie));
	if (cookie == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Allocates the first buffer, which holds nothing but zeros. */
	cookie->buffer = calloc(WIDE_MEMORY_STREAM_FIRST_CAPACITY, sizeof(wchar_t));
	if (cookie->buffer == NULL) {
		free(cookie);
		errno = ENOMEM;
		return NULL;
	}

	/* Fills in the state; the conversion state is zero from calloc. */
	cookie->bufp = bufp;
	cookie->sizep = sizep;
	cookie->capacity = WIDE_MEMORY_STREAM_FIRST_CAPACITY;
	cookie->length = 0;
	cookie->position = 0;

	/* Creates the stream, which only writes. */
	stream = funopen(cookie, NULL, wide_memory_stream_write, wide_memory_stream_seek, wide_memory_stream_close);
	if (stream == NULL) {
		saved_errno = errno;
		free(cookie->buffer);
		free(cookie);
		errno = saved_errno;
		return NULL;
	}

	/* Reports the empty buffer, and makes the stream wide-oriented. */
	wide_memory_stream_publish(cookie);
	(void)fwide(stream, 1);

	/* Returns the stream. */
	return stream;
}

/*
 * Reads an fmemopen mode: r, w or a, then b and + each at most once in
 * either order.  Reports the first letter in *kind and whether there was a +
 * in *update; returns -1 for any other string.
 */
static int
memory_mode(
	const char *mode,
	int *kind,
	int *update)
{
	int binary_seen;
	int index;
	char letter;

	/* Refuses a missing or empty mode. */
	if (mode == NULL) {
		return -1;
	}

	/* The first letter says how the stream is opened. */
	if (mode[0] != 'r' && mode[0] != 'w' && mode[0] != 'a') {
		return -1;
	}

	/* Reads the letters after the first. */
	*kind = mode[0];
	*update = 0;
	binary_seen = 0;
	for (index = 1; mode[index] != '\0'; index++) {
		letter = mode[index];
		if (letter == 'b') {
			/* A b is accepted once, and means nothing. */
			if (binary_seen) {
				return -1;
			}

			/* Remembers the b, so that a second one is refused. */
			binary_seen = 1;
		} else if (letter == '+') {
			/* A + is accepted once, and makes the stream read and write. */
			if (*update) {
				return -1;
			}

			/* Remembers the +, so that a second one is refused. */
			*update = 1;
		} else {
			return -1;
		}
	}

	/* The mode is valid. */
	return 0;
}

/*
 * Works out where a seek ends.
 *
 * The offset counts from the start, the current position or the end of the
 * contents.  A result below zero fails with EINVAL, one above limit with
 * excess_error, and one that fpos_t cannot hold with EOVERFLOW.  The sums are
 * made so that none of them overflows.
 */
static int
memory_seek_target(
	size_t position,
	size_t end,
	fpos_t offset,
	int whence,
	size_t limit,
	int excess_error,
	size_t *target)
{
	size_t base;
	size_t magnitude;
	size_t result;

	/* Chooses the place the offset counts from. */
	if (whence == SEEK_SET) {
		base = 0;
	} else if (whence == SEEK_CUR) {
		base = position;
	} else if (whence == SEEK_END) {
		base = end;
	} else {
		errno = EINVAL;
		return -1;
	}

	/* Moves back from the base, or forward from it. */
	if (offset < 0) {
		magnitude = (size_t)(-(offset + 1)) + 1;
		if (magnitude > base) {
			errno = EINVAL;
			return -1;
		}

		/* The result is the base less the distance moved back. */
		result = base - magnitude;
	} else {
		if (base > limit || (size_t)offset > limit - base) {
			errno = excess_error;
			return -1;
		}

		/* The result is the base plus the distance moved forward. */
		result = base + (size_t)offset;
	}

	/* Refuses a position the caller could not ask ftell for. */
	if (result > (size_t)LONG_MAX) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Reports the position. */
	*target = result;
	return 0;
}

/*
 * Reads from an fmemopen buffer, up to the end of the contents.
 */
static int
memory_file_read(
	void *cookie,
	char *out,
	int count)
{
	struct memory_file *file;
	size_t available;
	size_t length;

	/* Refuses a count stdio never gives. */
	if (count < 0) {
		errno = EINVAL;
		return -1;
	}

	/* Reports end-of-file at the end of the contents. */
	file = cookie;
	if (file->position >= file->end)
		return 0;

	/* Copies what is left, or what was asked for if that is less. */
	available = file->end - file->position;
	length = (size_t)count;
	if (length > available) {
		length = available;
	}

	/* Copies the bytes out and moves the position. */
	memcpy(out, file->buffer + file->position, length);
	file->position += length;

	/* Returns the number of bytes copied. */
	return (int)length;
}

/*
 * Writes to an fmemopen buffer, never past its size.
 *
 * A short write is reported as such; stdio calls again for the rest, and
 * that call fails with ENOSPC.
 */
static int
memory_file_write(
	void *cookie,
	const char *in,
	int count)
{
	struct memory_file *file;
	size_t room;
	size_t length;

	/* Refuses a count stdio never gives, and accepts an empty write. */
	if (count < 0) {
		errno = EINVAL;
		return -1;
	}

	/* An empty write has nothing to store. */
	if (count == 0) {
		return 0;
	}

	/* An append stream always writes at the end of the contents. */
	file = cookie;
	if (file->append)
		file->position = file->end;

	/* Works out how many bytes fit before the end of the buffer. */
	room = 0;
	if (file->position < file->size) {
		room = file->size - file->position;
	}

	/* Takes as many bytes as fit. */
	length = (size_t)count;
	if (length > room) {
		length = room;
	}

	/* Fails when nothing fits. */
	if (length == 0) {
		errno = ENOSPC;
		return -1;
	}

	/* Stores the bytes and moves the position. */
	memcpy(file->buffer + file->position, in, length);
	file->position += length;

	/* Moves the end of the contents, and ends them with a null byte if it fits. */
	if (file->position > file->end) {
		file->end = file->position;
		if (file->end < file->size)
			file->buffer[file->end] = '\0';
	}

	/* Returns the number of bytes stored. */
	return (int)length;
}

/*
 * Moves the position of an fmemopen stream within the buffer.
 */
static fpos_t
memory_file_seek(
	void *cookie,
	fpos_t offset,
	int whence)
{
	struct memory_file *file;
	size_t target;
	int status;

	/* Works out the new position, which must lie in the buffer. */
	file = cookie;
	status = memory_seek_target(file->position, file->end, offset, whence, file->size, EINVAL, &target);
	if (status != 0)
		return -1;

	/* Moves to it. */
	file->position = target;
	return (fpos_t)target;
}

/*
 * Frees what an fmemopen stream owns.
 */
static int
memory_file_close(
	void *cookie)
{
	struct memory_file *file;

	/* Frees the buffer only if fmemopen allocated it. */
	file = cookie;
	if (file->owned) {
		free(file->buffer);
	}

	/* Frees the state. */
	free(file);

	/* Closing cannot fail. */
	return 0;
}

/*
 * Stores the buffer and the size where the caller of open_memstream asked
 * for them: the smaller of the length and the position.
 */
static void
memory_stream_publish(
	struct memory_stream *stream)
{
	size_t size;

	/* Takes the smaller of the length and the position. */
	size = stream->length;
	if (stream->position < size)
		size = stream->position;

	/* Stores the buffer, which may have moved, and the size. */
	*stream->bufp = stream->buffer;
	*stream->sizep = size;
}

/*
 * Makes the buffer hold a length of need bytes and a null byte after them.
 *
 * The new bytes are zero.  On failure the buffer is as it was.
 */
static int
memory_stream_grow(
	struct memory_stream *stream,
	size_t need)
{
	size_t capacity;
	char *buffer;

	/* Does nothing when the buffer is already big enough. */
	if (need < stream->capacity)
		return 0;

	/* Doubles the capacity until the length and a null byte fit. */
	capacity = stream->capacity;
	while (capacity <= need) {
		if (capacity > SIZE_MAX / 2) {
			errno = ENOMEM;
			return -1;
		}

		/* The capacity doubles. */
		capacity *= 2;
	}

	/* Reallocates; the old buffer stays valid if this fails. */
	buffer = realloc(stream->buffer, capacity);
	if (buffer == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Zeroes the added bytes, so a gap or the null byte after the contents reads as zero. */
	memset(buffer + stream->capacity, 0, capacity - stream->capacity);
	stream->buffer = buffer;
	stream->capacity = capacity;

	/* The buffer is big enough. */
	return 0;
}

/*
 * Writes to an open_memstream buffer at the current position.
 */
static int
memory_stream_write(
	void *cookie,
	const char *in,
	int count)
{
	struct memory_stream *stream;
	size_t length;
	size_t need;
	int status;

	/* Refuses a count stdio never gives. */
	if (count < 0) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses a write whose end, plus a null byte, does not fit in a size_t. */
	stream = cookie;
	length = (size_t)count;
	if (length > SIZE_MAX - stream->position - 1) {
		errno = ENOMEM;
		return -1;
	}

	/* Makes room for the bytes and the null byte after them. */
	need = stream->position + length;
	status = memory_stream_grow(stream, need);
	if (status != 0)
		return -1;

	/*
	 * Stores the bytes.  Bytes beyond the length are always zero, so a gap
	 * left by a seek past the length reads as zero, and so does the byte
	 * after the new length.
	 */
	memcpy(stream->buffer + stream->position, in, length);
	stream->position = need;
	if (stream->position > stream->length)
		stream->length = stream->position;

	/* Reports the new buffer and size. */
	memory_stream_publish(stream);
	return count;
}

/*
 * Moves the position of an open_memstream stream.
 *
 * SEEK_END counts from the current length.  A seek past the length does not
 * extend the buffer; a later write fills the gap with zeros.
 */
static fpos_t
memory_stream_seek(
	void *cookie,
	fpos_t offset,
	int whence)
{
	struct memory_stream *stream;
	size_t target;
	int status;

	/* Works out the new position. */
	stream = cookie;
	status = memory_seek_target(stream->position, stream->length, offset, whence, SIZE_MAX, EOVERFLOW, &target);
	if (status != 0)
		return -1;

	/* Moves to it and reports the size that goes with it. */
	stream->position = target;
	memory_stream_publish(stream);
	return (fpos_t)target;
}

/*
 * Ends an open_memstream stream.
 *
 * The buffer is left for the caller, who frees it.
 */
static int
memory_stream_close(
	void *cookie)
{
	struct memory_stream *stream;

	/* Reports the final buffer and size, then frees the state. */
	stream = cookie;
	memory_stream_publish(stream);
	free(stream);

	/* Closing cannot fail. */
	return 0;
}

/*
 * Stores the buffer and the size where the caller of open_wmemstream asked
 * for them: the smaller of the length and the position, in wide characters.
 */
static void
wide_memory_stream_publish(
	struct wide_memory_stream *stream)
{
	size_t size;

	/* Takes the smaller of the length and the position. */
	size = stream->length;
	if (stream->position < size)
		size = stream->position;

	/* Stores the buffer, which may have moved, and the size. */
	*stream->bufp = stream->buffer;
	*stream->sizep = size;
}

/*
 * Makes the buffer hold a length of need wide characters and a null wide
 * character after them.
 *
 * The new characters are zero.  On failure the buffer is as it was.
 */
static int
wide_memory_stream_grow(
	struct wide_memory_stream *stream,
	size_t need)
{
	size_t capacity;
	wchar_t *buffer;

	/* Does nothing when the buffer is already big enough. */
	if (need < stream->capacity)
		return 0;

	/* Doubles the capacity until the length and a null character fit. */
	capacity = stream->capacity;
	while (capacity <= need) {
		if (capacity > SIZE_MAX / 2) {
			errno = ENOMEM;
			return -1;
		}

		/* The capacity doubles. */
		capacity *= 2;
	}

	/* Refuses a buffer whose size in bytes does not fit in a size_t. */
	if (capacity > SIZE_MAX / sizeof(wchar_t)) {
		errno = ENOMEM;
		return -1;
	}

	/* Reallocates; the old buffer stays valid if this fails. */
	buffer = realloc(stream->buffer, capacity * sizeof(wchar_t));
	if (buffer == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Zeroes the added characters, so a gap or the null character after the contents reads as zero. */
	memset(buffer + stream->capacity, 0, (capacity - stream->capacity) * sizeof(wchar_t));
	stream->buffer = buffer;
	stream->capacity = capacity;

	/* The buffer is big enough. */
	return 0;
}

/*
 * Writes to an open_wmemstream buffer at the current position.
 *
 * stdio gives the multibyte form of the wide characters written.  The bytes
 * are converted back one character at a time; a character cut off at the
 * end of the bytes is kept in the conversion state for the next write.
 */
static int
wide_memory_stream_write(
	void *cookie,
	const char *in,
	int count)
{
	struct wide_memory_stream *stream;
	size_t total;
	size_t used;
	size_t converted;
	wchar_t character;
	int status;

	/* Refuses a count stdio never gives. */
	if (count < 0) {
		errno = EINVAL;
		return -1;
	}

	/* Converts the bytes one wide character at a time. */
	stream = cookie;
	total = (size_t)count;
	used = 0;
	while (used < total) {
		converted = mbrtowc(&character, in + used, total - used, &stream->state);

		/* The rest of the bytes is the start of a character; the state keeps it. */
		if (converted == (size_t)-2) {
			used = total;
			break;
		}

		/* The bytes are not a character: report what was taken before them. */
		if (converted == (size_t)-1) {
			errno = EILSEQ;
			memset(&stream->state, 0, sizeof(stream->state));
			wide_memory_stream_publish(stream);
			if (used > 0) {
				return (int)used;
			}

			/* Nothing was taken. */
			return -1;
		}

		/* A null wide character takes one byte. */
		if (converted == 0)
			converted = 1;

		/* Makes room for the character and the null character after it. */
		status = wide_memory_stream_grow(stream, stream->position + 1);
		if (status != 0) {
			wide_memory_stream_publish(stream);
			if (used > 0) {
				return (int)used;
			}

			/* Nothing was taken. */
			return -1;
		}

		/* Stores the character and moves the position and the length. */
		stream->buffer[stream->position] = character;
		stream->position++;
		if (stream->position > stream->length) {
			stream->length = stream->position;
		}

		/* Counts the bytes the character took. */
		used += converted;
	}

	/* Reports the new buffer and size. */
	wide_memory_stream_publish(stream);
	return count;
}

/*
 * Moves the position of an open_wmemstream stream, in wide characters.
 *
 * SEEK_END counts from the current length.  A seek past the length does not
 * extend the buffer; a later write fills the gap with null characters.
 */
static fpos_t
wide_memory_stream_seek(
	void *cookie,
	fpos_t offset,
	int whence)
{
	struct wide_memory_stream *stream;
	size_t target;
	int status;

	/* Works out the new position. */
	stream = cookie;
	status = memory_seek_target(stream->position, stream->length, offset, whence, SIZE_MAX, EOVERFLOW, &target);
	if (status != 0)
		return -1;

	/* Moves to it and reports the size that goes with it. */
	stream->position = target;
	wide_memory_stream_publish(stream);
	return (fpos_t)target;
}

/*
 * Ends an open_wmemstream stream.
 *
 * The buffer is left for the caller, who frees it.
 */
static int
wide_memory_stream_close(
	void *cookie)
{
	struct wide_memory_stream *stream;

	/* Reports the final buffer and size, then frees the state. */
	stream = cookie;
	wide_memory_stream_publish(stream);
	free(stream);

	/* Closing cannot fail. */
	return 0;
}
