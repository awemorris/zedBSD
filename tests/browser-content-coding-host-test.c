/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what a request offers in Accept-Encoding (net/http.c) and
 * of the decoder of a body that comes in pieces (net/coding.c).
 *
 *   test offers                       the Accept-Encoding line by URL
 *   test decoder PLAIN CODED          CODED is PLAIN in brotli
 *
 * tests/browser-content-coding-host-test.sh builds and runs it.  Each failure
 * prints a line that begins with FAIL; the exit status is 0 without any.
 */

#include "net/net.h"
#include "net/coding.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The line of a request that offers brotli, and of one that does not. */
#define WITH_BR		"Accept-Encoding: gzip, deflate, br\r\n"
#define WITHOUT_BR	"Accept-Encoding: gzip, deflate\r\n"

/* The limit that no body of these checks reaches. */
#define NO_LIMIT	((size_t)1 << 30)

static int offers(void);
static int decoder(const char *plain_path, const char *coded_path);
static int fed(const char *what, const unsigned char *coded, size_t length, size_t piece, size_t limit, int want_error, int want_ended, const unsigned char *plain, size_t want_length);
static int read_file(const char *path, struct wb_buffer *out);

/* The URLs and the line each request to them must write. */
static const struct {
	const char *url;
	const char *line;
} offered[] = {
	{ "http://example.test/", WITHOUT_BR },
	{ "http://127.example.test/", WITHOUT_BR },
	{ "http://localhost.example.test/", WITHOUT_BR },
	{ "http://192.0.2.1/", WITHOUT_BR },
	{ "https://example.test/", WITH_BR },
	{ "http://localhost/", WITH_BR },
	{ "http://a.localhost/", WITH_BR },
	{ "http://127.0.0.1:8080/", WITH_BR },
	{ "http://[::1]/", WITH_BR }
};

/* Runs the check the first argument names. */
int
main(
	int argc,
	char **argv)
{
	int differs;
	int failures;

	/* The lines a request offers. */
	if (argc == 2) {
		differs = strcmp(argv[1], "offers");
		if (differs == 0) {
			failures = offers();
			return failures != 0;
		}
	}

	/* The decoder, over a stream the caller made. */
	if (argc == 4) {
		differs = strcmp(argv[1], "decoder");
		if (differs == 0) {
			failures = decoder(argv[2], argv[3]);
			return failures != 0;
		}
	}

	/* Anything else is a wrong call. */
	fprintf(stderr, "usage: %s offers | decoder PLAIN CODED\n", argv[0]);
	return 2;
}

/* Writes a request for each URL and checks its Accept-Encoding line.  Returns the number of failures. */
static int
offers(void)
{
	struct net_url url;
	struct wb_buffer request;
	const char *text;
	const char *found;
	size_t index;
	int error;
	int failures;

	/* Each URL, as a document's request of its own. */
	failures = 0;
	for (index = 0; index < sizeof(offered) / sizeof(offered[0]); index++) {
		memset(&url, 0, sizeof(url));
		error = net_url_parse(offered[index].url, strlen(offered[index].url), NULL, &url);
		if (error != 0) {
			printf("FAIL offers: %s does not parse\n", offered[index].url);
			failures++;
			continue;
		}
		wb_buffer_init(&request);
		error = net_http_request_text_send(NULL, &url, &request, 1, NULL, NET_FETCH_DOCUMENT, NULL);

		/* The one line must be there. */
		text = wb_buffer_string(&request);
		found = NULL;
		if (error == 0)
			found = strstr(text, offered[index].line);
		if (found == NULL) {
			printf("FAIL offers: %s does not write %s", offered[index].url, offered[index].line);
			failures++;
		}
		wb_buffer_release(&request);
		net_url_release(&url);
	}

	/* Succeeded when none failed. */
	if (failures == 0)
		printf("ok   offers: %zu URLs\n", sizeof(offered) / sizeof(offered[0]));
	return failures;
}

/* Feeds a stream to the decoder in several ways.  Returns the number of failures. */
static int
decoder(
	const char *plain_path,
	const char *coded_path)
{
	static const unsigned char bad[] = "bad br body";
	struct net_decoder *made;
	struct wb_buffer plain;
	struct wb_buffer coded;
	struct wb_buffer longer;
	struct wb_buffer out;
	int knows;
	int error;
	int failures;

	/* The two files. */
	wb_buffer_init(&plain);
	wb_buffer_init(&coded);
	error = read_file(plain_path, &plain);
	if (error == 0)
		error = read_file(coded_path, &coded);
	if (error != 0 || plain.length < 2U || coded.length < 2U) {
		printf("FAIL decoder: the files cannot be read\n");
		return 1;
	}

	/* Brotli is known, and nothing that is decoded another way. */
	failures = 0;
	knows = net_decoder_knows(NET_HTTP_CODING_BR);
	if (!knows) {
		printf("FAIL decoder: brotli is not known\n");
		failures++;
	}
	knows = net_decoder_knows(NET_HTTP_CODING_GZIP);
	made = net_decoder_new(NET_HTTP_CODING_GZIP);
	if (knows || made != NULL) {
		printf("FAIL decoder: gzip is taken\n");
		failures++;
	}
	net_decoder_free(NULL);

	/* Whole, a byte at a time, and in pieces; the limit at the length is enough. */
	failures += fed("whole", coded.data, coded.length, coded.length, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed("bytes", coded.data, coded.length, 1U, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed("pieces", coded.data, coded.length, 977U, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed("exact limit", coded.data, coded.length, coded.length, plain.length, 0, 1, plain.data, plain.length);

	/* One byte more than the limit allows. */
	failures += fed("over the limit", coded.data, coded.length, coded.length, plain.length - 1U, EFBIG, -1, plain.data, 0);
	failures += fed("limit zero", coded.data, coded.length, coded.length, 0U, EFBIG, -1, plain.data, 0);

	/* Half of the stream: no error, not ended, what came is the start. */
	failures += fed("cut", coded.data, coded.length / 2U, coded.length, NO_LIMIT, 0, 0, plain.data, SIZE_MAX);

	/* Bytes behind the end are dropped, in the same call and in later ones. */
	wb_buffer_init(&longer);
	error = wb_buffer_append(&longer, coded.data, coded.length);
	if (error == 0)
		error = wb_buffer_append(&longer, bad, sizeof(bad));
	if (error == 0) {
		failures += fed("behind the end", longer.data, longer.length, longer.length, NO_LIMIT, 0, 1, plain.data, plain.length);
		failures += fed("behind the end, bytes", longer.data, longer.length, 1U, NO_LIMIT, 0, 1, plain.data, plain.length);
	}
	wb_buffer_release(&longer);

	/* A body that is no stream. */
	made = net_decoder_new(NET_HTTP_CODING_BR);
	wb_buffer_init(&out);
	error = ENOMEM;
	if (made != NULL)
		error = net_decoder_feed(made, bad, sizeof(bad) - 1U, NO_LIMIT, &out);
	if (error != EILSEQ) {
		printf("FAIL decoder: a damaged body gives %d, not EILSEQ\n", error);
		failures++;
	}
	wb_buffer_release(&out);
	net_decoder_free(made);

	/* The two buffers. */
	wb_buffer_release(&plain);
	wb_buffer_release(&coded);

	/* Succeeded when none failed. */
	if (failures == 0)
		printf("ok   decoder\n");
	return failures;
}

/*
 * Feeds length bytes in pieces of piece bytes, each with the limit, up to the
 * first error.  want_ended is -1 when it is not looked at, and want_length
 * SIZE_MAX for any start of the plain bytes.  Returns 1 on a failure.
 */
static int
fed(
	const char *what,
	const unsigned char *coded,
	size_t length,
	size_t piece,
	size_t limit,
	int want_error,
	int want_ended,
	const unsigned char *plain,
	size_t want_length)
{
	struct net_decoder *made;
	struct wb_buffer out;
	size_t at;
	size_t count;
	int ended;
	int error;
	int differs;
	int failed;

	/* A decoder of its own. */
	made = net_decoder_new(NET_HTTP_CODING_BR);
	if (made == NULL) {
		printf("FAIL decoder %s: no decoder\n", what);
		return 1;
	}

	/* The pieces. */
	wb_buffer_init(&out);
	error = 0;
	for (at = 0; at < length && error == 0; at += count) {
		count = length - at;
		if (count > piece)
			count = piece;
		error = net_decoder_feed(made, coded + at, count, limit, &out);
	}

	/* The error, the end and the bytes. */
	failed = 0;
	ended = net_decoder_ended(made);
	if (error != want_error) {
		printf("FAIL decoder %s: error %d, want %d\n", what, error, want_error);
		failed = 1;
	}
	if (want_ended >= 0 && ended != want_ended) {
		printf("FAIL decoder %s: ended %d, want %d\n", what, ended, want_ended);
		failed = 1;
	}
	if (want_error == 0) {
		differs = 0;
		if (out.length != 0)
			differs = memcmp(out.data, plain, out.length);
		if (differs != 0 || (want_length != SIZE_MAX && out.length != want_length)) {
			printf("FAIL decoder %s: %zu bytes that differ from the plain ones\n", what, out.length);
			failed = 1;
		}
	}
	if (want_error == EFBIG && out.length > limit) {
		printf("FAIL decoder %s: %zu bytes past the limit\n", what, out.length);
		failed = 1;
	}
	wb_buffer_release(&out);
	net_decoder_free(made);

	/* Succeeded unless a line above said otherwise. */
	return failed;
}

/* Reads a whole file into a buffer.  Returns 0, EIO or ENOMEM. */
static int
read_file(
	const char *path,
	struct wb_buffer *out)
{
	unsigned char bytes[4096];
	FILE *file;
	size_t count;
	int error;
	int bad;

	/* The file, a piece at a time. */
	file = fopen(path, "rb");
	if (file == NULL)
		return EIO;
	error = 0;
	for (;;) {
		count = fread(bytes, 1, sizeof(bytes), file);
		if (count == 0)
			break;
		error = wb_buffer_append(out, bytes, count);
		if (error != 0)
			break;
	}
	bad = ferror(file);
	fclose(file);
	if (bad != 0)
		return EIO;

	/* Succeeded, or the buffer could not grow. */
	return error;
}
