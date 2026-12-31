/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Remaining ISO C stdio interfaces and common BSD conveniences.
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>

int vfprintf(FILE *stream, const char *format, va_list ap)
{
	va_list copy; va_copy(copy, ap); int length = vsnprintf(NULL, 0, format, copy); va_end(copy);
	if (length < 0) return EOF;
	char local[256], *buffer = local;
	if ((size_t)length >= sizeof(local) && (buffer = malloc((size_t)length + 1)) == NULL) return EOF;
	(void)vsnprintf(buffer, (size_t)length + 1, format, ap);
	size_t written = fwrite(buffer, 1, (size_t)length, stream);
	if (buffer != local) free(buffer);
	return written == (size_t)length ? length : EOF;
}
int vprintf(const char *format, va_list ap) { return vfprintf(stdout, format, ap); }
int sprintf(char *buffer, const char *format, ...)
{ va_list ap; va_start(ap, format); int n = vsprintf(buffer, format, ap); va_end(ap); return n; }
int vsprintf(char *buffer, const char *format, va_list ap)
{ return vsnprintf(buffer, (size_t)-1, format, ap); }
int fputs(const char *s, FILE *stream)
{ size_t n = strlen(s); return fwrite(s, 1, n, stream) == n ? 0 : EOF; }
int getchar(void) { return fgetc(stdin); }
int putc(int c, FILE *stream) { return fputc(c, stream); }

/*
 * Writes a prefix and the text of errno to the standard error.
 *
 * The text is made in a buffer of this call by strerror_r, so that a number
 * that is not an error number does not write to storage that other threads
 * share.
 */
void
perror(
	const char *prefix)
{
	char text[128];
	int saved;

	/* Takes the number before anything here can change it. */
	saved = errno;
	(void)strerror_r(saved, text, sizeof(text));

	/* Writes the prefix when there is one, then the text. */
	if (prefix != NULL && *prefix != '\0')
		(void)fprintf(stderr, "%s: %s\n", prefix, text);
	else
		(void)fprintf(stderr, "%s\n", text);
}
int fgetpos(FILE *stream, fpos_t *position)
{ long at = ftell(stream); if (at < 0) return -1; *position = at; return 0; }
int fsetpos(FILE *stream, const fpos_t *position) { return fseek(stream, *position, SEEK_SET); }
void rewind(FILE *stream) { clearerr(stream); (void)fseek(stream, 0, SEEK_SET); }
int
remove(const char *path)
{
	struct stat status;
	int error;

	/* Removes a file; success needs no further work. */
	if (unlink(path) == 0)
		return 0;
	error = errno;

	/* Only a directory refused by unlink is retried with rmdir. */
	if (error != EPERM && error != EISDIR)
		return -1;
	if (lstat(path, &status) != 0 || !S_ISDIR(status.st_mode)) {
		errno = error;
		return -1;
	}
	return rmdir(path);
}

int vasprintf(char **result, const char *format, va_list ap)
{
	va_list copy; va_copy(copy, ap); int n = vsnprintf(NULL, 0, format, copy); va_end(copy);
	if (result == NULL) { errno = EINVAL; return -1; }
	if (n < 0 || (*result = malloc((size_t)n + 1)) == NULL) { *result = NULL; return -1; }
	(void)vsnprintf(*result, (size_t)n + 1, format, ap); return n;
}
int asprintf(char **result, const char *format, ...)
{ va_list ap; va_start(ap, format); int n = vasprintf(result, format, ap); va_end(ap); return n; }
void setbuffer(FILE *stream, char *buffer, int size)
{ (void)setvbuf(stream, buffer, buffer ? _IOFBF : _IONBF, buffer ? (size_t)size : 0); }
int setlinebuf(FILE *stream) { return setvbuf(stream, NULL, _IOLBF, BUFSIZ); }
__attribute__((weak)) int fpurge(FILE *stream) { clearerr(stream); return 0; }
/* Reads a line into static storage while the stream lock is held. */
static char *
fgetln_locked(
	FILE *stream,
	size_t *length)
{
	static char *buffer;
	static size_t capacity;
	size_t used;
	int character;
	int ended;
	size_t next;
	char *grown;

	used = 0;
	if (!buffer && (buffer = malloc(BUFSIZ)) != NULL)
		capacity = BUFSIZ;
	if (!buffer)
		return NULL;

	/* Reads bytes until a newline, end of file, or error. */
	while ((character = fgetc(stream)) != EOF) {
		if (used == capacity) {
			next = capacity <= SIZE_MAX / 2 ? capacity * 2 : 0;
			grown = next ? realloc(buffer, next) : NULL;
			if (!grown) {
				errno = ENOMEM;
				return NULL;
			}
			buffer = grown;
			capacity = next;
		}
		buffer[used++] = (char)character;
		if (character == '\n')
			break;
	}

	/*
	 * A read that failed gives no line.  The end-of-file indicator tells that
	 * apart from the last line of the input; the error indicator may be left
	 * from before.
	 */
	if (character == EOF) {
		ended = feof(stream);
		if (ended == 0)
			return NULL;
	}

	/* The input has ended and nothing was left of it. */
	if (used == 0)
		return NULL;
	if (length)
		*length = used;

	return buffer;
}

/*
 * Implements the fgetln operation.
 *
 * Holds the stream lock across reading and checking end of file so a
 * concurrent reader cannot turn a failed read into a truncated line.
 */
char *
fgetln(
	FILE *stream,
	size_t *length)
{
	int cancel_state;
	int saved_errno;
	char *result;

	/* Refuses a missing stream before locking it. */
	if (stream == NULL)
		return NULL;

	/* Holds the stream lock across the read loop and the feof check. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);
	flockfile(stream);

	result = fgetln_locked(stream, length);
	saved_errno = errno;

	funlockfile(stream);
	(void)pthread_setcancelstate(cancel_state, NULL);
	errno = saved_errno;

	/* Returns the line storage or NULL on failure or end of file. */
	return result;
}
static int formats_compatible(const char *a, const char *b)
{
	for (;;) { while (*a && *a != '%') a++; while (*b && *b != '%') b++;
		if (!*a || !*b)
			return *a == *b;
		a++;
		b++;
		if (*a == '%') { a++; if (*b++ != '%') return 0; continue; }
		while (*a && !strchr("diouxXfFeEgGaAcspn", *a))
			a++;
		while (*b && !strchr("diouxXfFeEgGaAcspn", *b))
			b++;
		if (*a++ != *b++) return 0; }
}
const char *fmtcheck(const char *user, const char *safe)
{ return user && safe && formats_compatible(user, safe) ? user : safe; }

/*
 * Reopens a stream on a file and keeps the descriptor number it had, as the
 * strong definition in posix.c does: the new file is moved onto the old
 * number with dup2 and the stream is made again over that number.
 */
__attribute__((weak)) FILE *freopen(const char *path, const char *mode, FILE *stream)
{
	FILE *next;
	int oldfd, newfd;

	if (stream == NULL) { errno = EINVAL; return NULL; }
	oldfd = fileno(stream);
	(void)fflush(stream);
	(void)fclose(stream);
	next = fopen(path, mode);
	if (next == NULL || oldfd < 0) return next;
	newfd = fileno(next);
	if (newfd < 0 || newfd == oldfd) return next;
	if (dup2(newfd, oldfd) < 0) return next;
	(void)fclose(next);
	return fdopen(oldfd, mode);
}

/*
 * Writes the next temporary name into a buffer of L_tmpnam bytes.
 *
 * The counter is shared by every thread; each call takes its own number with
 * an atomic add, so that no two calls make the same name.
 */
static void
tmpnam_next(
	char *out)
{
	static unsigned counter;
	unsigned number;

	/* Takes a number that no other caller takes. */
	number = __atomic_fetch_add(&counter, 1U, __ATOMIC_RELAXED);
	(void)snprintf(out, L_tmpnam, "/tmp/z%u-%u", (unsigned)getpid(), number);
}

/*
 * Makes a name for a temporary file.
 *
 * With a buffer of the caller, the name is written there.  With NULL the name
 * is written to a buffer that all callers share, as ISO C says.
 */
char *
tmpnam(
	char *result)
{
	static char storage[L_tmpnam];
	char *out;

	/* Chooses the buffer. */
	out = result;
	if (out == NULL)
		out = storage;

	/* Writes the next name. */
	tmpnam_next(out);

	/* Succeeded: the buffer. */
	return out;
}

/*
 * Creates a temporary file that is removed when it is closed.
 *
 * The file is created exclusively, so that a name another thread or process
 * has made is never opened: on EEXIST the next name is tried, up to TMP_MAX
 * names.  The name is unlinked once the file is open.
 */
FILE *
tmpfile(void)
{
	char path[L_tmpnam];
	FILE *stream;
	int descriptor;
	int attempt;
	int saved;

	/* Tries one name after another until one is made new. */
	descriptor = -1;
	for (attempt = 0; attempt < TMP_MAX; attempt++) {
		tmpnam_next(path);
		descriptor = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (descriptor >= 0)
			break;

		/* Any failure but a name already in use ends the search. */
		if (errno != EEXIST)
			return NULL;
	}

	/* Reports that every name was in use. */
	if (descriptor < 0) {
		errno = EEXIST;
		return NULL;
	}

	/* The name is no longer needed: the file lives as long as it is open. */
	(void)unlink(path);

	/* Makes the stream over the descriptor. */
	stream = fdopen(descriptor, "w+");
	if (stream == NULL) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;
		return NULL;
	}

	/* Succeeded: the stream. */
	return stream;
}

__attribute__((weak)) FILE *funopen(const void *cookie, int (*readfn)(void *, char *, int),
    int (*writefn)(void *, const char *, int), fpos_t (*seekfn)(void *, fpos_t, int), int (*closefn)(void *))
{ (void)cookie; (void)readfn; (void)writefn; (void)seekfn; (void)closefn; errno = ENOSYS; return NULL; }

/*
 * Writes formatted output to a file descriptor (POSIX vdprintf).
 *
 * The text is formatted into memory first and then written whole, going on
 * after a short write or an interrupted one.  Reports the bytes written, or
 * -1 with errno when the text cannot be formatted or written.
 */
int
vdprintf(
	int descriptor,
	const char *format,
	va_list arguments)
{
	char *text;
	size_t done;
	ssize_t wrote;
	int length;
	int failure;

	/* Formats the whole text. */
	length = vasprintf(&text, format, arguments);
	if (length < 0)
		return -1;

	/* Writes it all, going on after short and interrupted writes. */
	done = 0U;
	failure = 0;
	while (done < (size_t)length) {
		wrote = write(descriptor, text + done, (size_t)length - done);
		if (wrote < 0 && errno == EINTR)
			continue;

		/* Any other failure stops the output; errno says why. */
		if (wrote < 0) {
			failure = errno;
			break;
		}

		/* Counts what was written and goes on with the rest. */
		done += (size_t)wrote;
	}

	/* The text is no longer needed. */
	free(text);

	/* Reports a write that failed. */
	if (failure != 0) {
		errno = failure;
		return -1;
	}

	/* Succeeded: the bytes written. */
	return length;
}

/* Writes formatted output to a file descriptor (POSIX dprintf). */
int
dprintf(
	int descriptor,
	const char *format,
	...)
{
	va_list arguments;
	int written;

	/* Formats and writes through vdprintf. */
	va_start(arguments, format);
	written = vdprintf(descriptor, format, arguments);
	va_end(arguments);

	/* Reports a failure, errno set. */
	if (written < 0)
		return -1;

	/* Succeeded: the bytes written. */
	return written;
}
