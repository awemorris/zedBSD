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
 *   test decoder br|zstd PLAIN CODED  CODED is PLAIN in that coding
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

/* The line of a request that offers brotli and zstd, and of one that does not. */
#define WITH_BOTH	"Accept-Encoding: gzip, deflate, br, zstd\r\n"
#define WITH_NEITHER	"Accept-Encoding: gzip, deflate\r\n"

/* The limit that no body of these checks reaches. */
#define NO_LIMIT	((size_t)1 << 30)

static int offers(void);
static int decoder(int coding, const char *plain_path, const char *coded_path);
static int zstd_frames(const struct wb_buffer *plain, const struct wb_buffer *coded);
static int flushed(void);
static int fed(int coding, const char *what, const unsigned char *coded, size_t length, size_t piece, size_t limit, int want_error, int want_ended, const unsigned char *plain, size_t want_length);
static int read_file(const char *path, struct wb_buffer *out);

/* The URLs and the line each request to them must write. */
static const struct {
	const char *url;
	const char *line;
} offered[] = {
	{ "http://example.test/", WITH_NEITHER },
	{ "http://127.example.test/", WITH_NEITHER },
	{ "http://localhost.example.test/", WITH_NEITHER },
	{ "http://192.0.2.1/", WITH_NEITHER },
	{ "https://example.test/", WITH_BOTH },
	{ "http://localhost/", WITH_BOTH },
	{ "http://a.localhost/", WITH_BOTH },
	{ "http://127.0.0.1:8080/", WITH_BOTH },
	{ "http://[::1]/", WITH_BOTH }
};

/* Runs the check the first argument names. */
int
main(
	int argc,
	char **argv)
{
	int coding;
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
	if (argc == 5) {
		differs = strcmp(argv[1], "decoder");
		if (differs == 0) {
			coding = NET_HTTP_CODING_BR;
			differs = strcmp(argv[2], "zstd");
			if (differs == 0)
				coding = NET_HTTP_CODING_ZSTD;
			failures = decoder(coding, argv[3], argv[4]);
			return failures != 0;
		}
	}

	/* Anything else is a wrong call. */
	fprintf(stderr, "usage: %s offers | decoder br|zstd PLAIN CODED\n", argv[0]);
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
	int coding,
	const char *plain_path,
	const char *coded_path)
{
	static const unsigned char bad[] = "bad br body";
	struct net_decoder *made;
	struct wb_buffer plain;
	struct wb_buffer coded;
	struct wb_buffer longer;
	struct wb_buffer out;
	int behind;
	int behind_ended;
	int knows;
	int error;
	size_t plain_length;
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

	/* Brotli and zstd are known, and nothing that is decoded another way. */
	failures = 0;
	knows = net_decoder_knows(coding);
	if (!knows) {
		printf("FAIL decoder: coding %d is not known\n", coding);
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
	failures += fed(coding, "whole", coded.data, coded.length, coded.length, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed(coding, "bytes", coded.data, coded.length, 1U, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed(coding, "pieces", coded.data, coded.length, 977U, NO_LIMIT, 0, 1, plain.data, plain.length);
	failures += fed(coding, "exact limit", coded.data, coded.length, coded.length, plain.length, 0, 1, plain.data, plain.length);

	/* One byte more than the limit allows. */
	failures += fed(coding, "over the limit", coded.data, coded.length, coded.length, plain.length - 1U, EFBIG, -1, plain.data, 0);
	failures += fed(coding, "limit zero", coded.data, coded.length, coded.length, 0U, EFBIG, -1, plain.data, 0);

	/* Half of the stream: no error, not ended, what came is the start. */
	failures += fed(coding, "cut", coded.data, coded.length / 2U, coded.length, NO_LIMIT, 0, 0, plain.data, SIZE_MAX);

	/* Bytes behind the end, in the same call and in later ones: brotli drops them, zstd reads them as a next frame. */
	behind = 0;
	behind_ended = 1;
	if (coding == NET_HTTP_CODING_ZSTD) {
		behind = EILSEQ;
		behind_ended = -1;
	}
	wb_buffer_init(&longer);
	error = wb_buffer_append(&longer, coded.data, coded.length);
	if (error == 0)
		error = wb_buffer_append(&longer, bad, sizeof(bad));
	if (error == 0) {
		failures += fed(coding, "behind the end", longer.data, longer.length, longer.length, NO_LIMIT, behind, behind_ended, plain.data, plain.length);
		failures += fed(coding, "behind the end, bytes", longer.data, longer.length, 1U, NO_LIMIT, behind, behind_ended, plain.data, plain.length);
	}
	wb_buffer_release(&longer);

	/* A body that is no stream. */
	made = net_decoder_new(coding);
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

	/* What only zstd has: more than one frame, and frames written by hand. */
	if (coding == NET_HTTP_CODING_ZSTD) {
		failures += zstd_frames(&plain, &coded);
		failures += flushed();
	}

	/* The two buffers. */
	plain_length = plain.length;
	wb_buffer_release(&plain);
	wb_buffer_release(&coded);

	/* Succeeded when none failed. */
	if (failures == 0)
		printf("ok   decoder %d, %zu bytes\n", coding, plain_length);
	return failures;
}

/* Two frames one after the other are read as their contents joined.  Returns the number of failures. */
static int
zstd_frames(
	const struct wb_buffer *plain,
	const struct wb_buffer *coded)
{
	struct wb_buffer frames;
	struct wb_buffer joined;
	int error;
	int failures;

	/* The frames, and what they make. */
	wb_buffer_init(&frames);
	wb_buffer_init(&joined);
	error = wb_buffer_append(&frames, coded->data, coded->length);
	if (error == 0)
		error = wb_buffer_append(&frames, coded->data, coded->length);
	if (error == 0)
		error = wb_buffer_append(&joined, plain->data, plain->length);
	if (error == 0)
		error = wb_buffer_append(&joined, plain->data, plain->length);
	if (error != 0) {
		printf("FAIL decoder two frames: no memory\n");
		wb_buffer_release(&frames);
		wb_buffer_release(&joined);
		return 1;
	}

	/* Whole, a byte at a time, in pieces, and cut within the second frame. */
	failures = 0;
	failures += fed(NET_HTTP_CODING_ZSTD, "two frames", frames.data, frames.length, frames.length, NO_LIMIT, 0, 1, joined.data, joined.length);
	failures += fed(NET_HTTP_CODING_ZSTD, "two frames, bytes", frames.data, frames.length, 1U, NO_LIMIT, 0, 1, joined.data, joined.length);
	failures += fed(NET_HTTP_CODING_ZSTD, "two frames, at the frame", frames.data, frames.length, coded->length, NO_LIMIT, 0, 1, joined.data, joined.length);
	failures += fed(NET_HTTP_CODING_ZSTD, "second frame begun", frames.data, coded->length + 5U, coded->length + 5U, NO_LIMIT, 0, 0, joined.data, plain->length);
	wb_buffer_release(&frames);
	wb_buffer_release(&joined);

	/* Succeeded when none failed. */
	return failures;
}

/*
 * Frames written by hand from RFC 8878: the magic number, the frame header
 * descriptor, the window descriptor (the window's exponent less 10 in its upper
 * five bits) and blocks, each with a header of 3 bytes (the size times 8, the
 * type times 2, and 1 for the last).  Returns the number of failures.
 */
static int
flushed(void)
{
	/* One frame of two raw blocks, "first " and "second". */
	static const unsigned char two_blocks[] = {
		0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x38,
		0x30, 0x00, 0x00, 'f', 'i', 'r', 's', 't', ' ',
		0x31, 0x00, 0x00, 's', 'e', 'c', 'o', 'n', 'd'
	};
	/* An empty frame with a window of 8 MiB, one with 16 MiB, and one that names dictionary 7. */
	static const unsigned char window_23[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x68, 0x01, 0x00, 0x00 };
	static const unsigned char window_24[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x70, 0x01, 0x00, 0x00 };
	static const unsigned char dictionary[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x21, 0x07, 0x00, 0x01, 0x00, 0x00 };
	static const unsigned char joined[] = "first second";
	struct net_decoder *made;
	struct wb_buffer out;
	int differs;
	int ended;
	int error;
	int failures;

	/* The first block's bytes come as soon as it has: the frame goes on. */
	failures = 0;
	made = net_decoder_new(NET_HTTP_CODING_ZSTD);
	if (made == NULL) {
		printf("FAIL decoder blocks: no decoder\n");
		return 1;
	}
	wb_buffer_init(&out);
	error = net_decoder_feed(made, two_blocks, 15U, NO_LIMIT, &out);
	ended = net_decoder_ended(made);
	differs = 1;
	if (out.length == 6U)
		differs = memcmp(out.data, joined, 6U);
	if (error != 0 || ended != 0 || differs != 0) {
		printf("FAIL decoder blocks: the first block gives error %d, ended %d, %zu bytes\n", error, ended, out.length);
		failures++;
	}

	/* The second block ends it, and nothing more changes that. */
	error = net_decoder_feed(made, two_blocks + 15, sizeof(two_blocks) - 15U, NO_LIMIT, &out);
	if (error == 0)
		error = net_decoder_feed(made, two_blocks, 0U, NO_LIMIT, &out);
	ended = net_decoder_ended(made);
	differs = 1;
	if (out.length == 12U)
		differs = memcmp(out.data, joined, 12U);
	if (error != 0 || ended != 1 || differs != 0) {
		printf("FAIL decoder blocks: the whole frame gives error %d, ended %d, %zu bytes\n", error, ended, out.length);
		failures++;
	}
	wb_buffer_release(&out);
	net_decoder_free(made);

	/* The largest window of the web, one past it, and a dictionary. */
	failures += fed(NET_HTTP_CODING_ZSTD, "window of 8 MiB", window_23, sizeof(window_23), sizeof(window_23), NO_LIMIT, 0, 1, joined, 0U);
	failures += fed(NET_HTTP_CODING_ZSTD, "window of 16 MiB", window_24, sizeof(window_24), sizeof(window_24), NO_LIMIT, EILSEQ, 0, joined, 0U);
	failures += fed(NET_HTTP_CODING_ZSTD, "dictionary", dictionary, sizeof(dictionary), sizeof(dictionary), NO_LIMIT, EILSEQ, 0, joined, 0U);

	/* Succeeded when none failed. */
	return failures;
}

/*
 * Feeds length bytes in pieces of piece bytes, each with the limit, up to the
 * first error.  want_ended is -1 when it is not looked at, and want_length
 * SIZE_MAX for any start of the plain bytes.  Returns 1 on a failure.
 */
static int
fed(
	int coding,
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
	made = net_decoder_new(coding);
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
