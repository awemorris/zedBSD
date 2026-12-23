/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how the browser reads where an HTTP/1.1 response ends
 * (net/http.c), with the inputs a server may send wrongly or in pieces.
 *
 * Each row is a response's bytes and what the reading of them must say.  A
 * row is fed three ways, which must all say the same: all at once, a byte
 * more at a time, and in two pieces cut at every place (a long row at some
 * places).  As the loader does, the feeding stops once the response is done
 * or its chunks are malformed.  Each row has a few seconds, so that a walk
 * that does not end fails the check.
 *
 * A chunked body is also decoded by the parse of the whole response, which
 * must give the body the row says.
 */

#include "net/net.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The seconds a row may take. */
#define ROW_SECONDS	3U

/* The bytes past which a row is cut only at some places. */
#define EVERY_CUT	4096U

/* How a row's reading ends: done, not done, or not done with malformed chunks. */
enum end {
	OPEN,
	DONE,
	BROKEN
};

/*
 * One response: its bytes (head, then repeat written count times, then tail),
 * and what its reading must say.  keep is the connection kept, rest the bytes
 * left after the end of a done response, and body the body a chunked response
 * decodes to (NULL: not checked).
 */
struct row {
	const char *name;
	const char *head;
	const char *repeat;
	size_t count;
	const char *tail;
	enum end end;
	int keep;
	const char *rest;
	const char *body;
};

#define OK	"HTTP/1.1 200 OK\r\n"
#define CHUNKED	OK "Transfer-Encoding: chunked\r\n\r\n"

/* The responses. */
static const struct row rows[] = {
	{ "chunk plain", CHUNKED "5\r\nhello\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "hello" },
	{ "chunk two and rest", CHUNKED "2\r\nab\r\n3\r\ncde\r\n0\r\n\r\nHTTP", NULL, 0, "", DONE, 1, "HTTP", "abcde" },
	{ "chunk extension", CHUNKED "5;name=\"v\"\r\nhello\r\n0;x\r\n\r\n", NULL, 0, "", DONE, 1, "", "hello" },
	{ "chunk space after size", CHUNKED "5  \t\r\nhello\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "hello" },
	{ "chunk upper hex", CHUNKED "A\r\n0123456789\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "0123456789" },
	{ "chunk LF only", CHUNKED "5\nhello\n0\n\n", NULL, 0, "", DONE, 1, "", "hello" },
	{ "chunk trailers", CHUNKED "5\r\nhello\r\n0\r\nX-A: 1\r\nX-B: 2\r\n\r\n", NULL, 0, "", DONE, 1, "", "hello" },
	{ "chunk no digits", CHUNKED "5\r\nhello\r\nzz\r\n\r\n", NULL, 0, "", BROKEN, 0, NULL, "hello" },
	{ "chunk empty size line", CHUNKED "\r\n", NULL, 0, "", BROKEN, 0, NULL, "" },
	{ "chunk size then word", CHUNKED "5 x\r\nhello\r\n0\r\n\r\n", NULL, 0, "", BROKEN, 0, NULL, "" },
	{ "chunk data junk", CHUNKED "5\r\nhelloA\r\n5\r\nworld\r\n0\r\n\r\n", NULL, 0, "", BROKEN, 0, NULL, "hello" },
	{ "chunk data two CR", CHUNKED "5\r\nhello\r\r\n0\r\n\r\n", NULL, 0, "", BROKEN, 0, NULL, "hello" },
	{ "chunk size wraps to 0", CHUNKED "10000000000000000\r\n\r\nabc", NULL, 0, "", BROKEN, 0, NULL, "" },
	{ "chunk size wraps back", CHUNKED "ffffffffffffffed\r\nabc", NULL, 0, "", BROKEN, 0, NULL, "" },
	{ "chunk cut in data", CHUNKED "5\r\nhel", NULL, 0, "", OPEN, 1, NULL, "hel" },
	{ "chunk cut after zero", CHUNKED "5\r\nhello\r\n0\r\n", NULL, 0, "", OPEN, 1, NULL, "hello" },
	{ "chunk cut in zero line", CHUNKED "5\r\nhello\r\n0", NULL, 0, "", OPEN, 1, NULL, "hello" },
	{ "chunk cut in trailer", CHUNKED "5\r\nhello\r\n0\r\nX-A: 1\r\n", NULL, 0, "", OPEN, 1, NULL, "hello" },
	{ "chunk long size line", CHUNKED "5;", "xxxxxxxx", 2100U, "\r\nhello\r\n0\r\n\r\n", BROKEN, 0, NULL, "" },
	{ "chunk long zeros", CHUNKED, "00000000", 2100U, "5\r\nhello\r\n0\r\n\r\n", BROKEN, 0, NULL, "" },
	{ "chunk trailers too long", CHUNKED "5\r\nhello\r\n0\r\n", "X-A: 0123456789012345678901234567890\r\n", 7100U, "\r\n", BROKEN, 0, NULL, "hello" },
	{ "length", OK "Content-Length: 3\r\n\r\nabcEXTRA", NULL, 0, "", DONE, 1, "EXTRA", "abc" },
	{ "length list same", OK "Content-Length: 5, 5\r\n\r\nhello", NULL, 0, "", DONE, 1, "", "hello" },
	{ "length list differs", OK "Content-Length: 5, 6\r\n\r\nhello!", NULL, 0, "", DONE, 1, "!", NULL },
	{ "length lines differ", OK "Content-Length: 3\r\nContent-Length: 10\r\n\r\nabc", NULL, 0, "", DONE, 1, "", NULL },
	{ "length lines same", OK "Content-Length: 3\r\nContent-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, 1, "", "abc" },
	{ "length 2^64-1", OK "Content-Length: 18446744073709551615\r\n\r\nabc", NULL, 0, "", OPEN, 1, NULL, "abc" },
	{ "length 30 digits", OK "Content-Length: 999999999999999999999999999999\r\n\r\nabc", NULL, 0, "", OPEN, 1, NULL, "abc" },
	{ "length at the limit", OK "Content-Length: 268435456\r\n\r\nabc", NULL, 0, "", OPEN, 1, NULL, "abc" },
	{ "length a word", OK "Content-Length: abc\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "length plus sign", OK "Content-Length: +5\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "length trailing x", OK "Content-Length: 5x\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "length empty", OK "Content-Length:\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "length ignored line", OK "Content-Length: x\r\nContent-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, 1, "", "abc" },
	{ "coding two lines", OK "Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "ab" },
	{ "coding list", OK "Transfer-Encoding: gzip, chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "ab" },
	{ "coding upper", OK "Transfer-Encoding: CHUNKED\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, 1, "", "ab" },
	{ "coding xchunked", OK "Transfer-Encoding: xchunked\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "coding chunked first", OK "Transfer-Encoding: chunked, gzip\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "coding and length", OK "Content-Length: 100\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, 0, "", "ab" },
	{ "coding and two lengths", OK "Content-Length: 1\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, 0, "", "ab" },
	{ "other coding and length", OK "Content-Length: 1\r\nTransfer-Encoding: gzip\r\n\r\nabc", NULL, 0, "", OPEN, 0, NULL, "abc" },
	{ "lines LF only", "HTTP/1.1 200 OK\nContent-Length: 3\n\nabc", NULL, 0, "", DONE, 1, "", "abc" },
	{ "lines LF then CR LF", "HTTP/1.1 200 OK\r\nContent-Length: 3\n\r\nabc", NULL, 0, "", DONE, 1, "", "abc" },
	{ "lines CR LF then LF", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\nabc", NULL, 0, "", DONE, 1, "", "abc" },
	{ "lines cut", OK "Cache-Control: max-age=600\r\nConte", NULL, 0, "", OPEN, 0, NULL, NULL },
	{ "lines too long", OK, "X-A: 0123456789012345678901234567890\r\n", 7100U, "", DONE, 0, NULL, NULL },
	{ "connection close in list", OK "Connection: foo, Close\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, 0, "", "" },
	{ "connection second line", OK "Connection: foo\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, 0, "", "" },
	{ "version 1.0", "HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, 0, "", "" },
	{ "no content", "HTTP/1.1 204 No Content\r\nContent-Length: 5\r\n\r\n", NULL, 0, "", DONE, 1, "", NULL },
	{ "not modified", "HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n", NULL, 0, "", DONE, 1, "", NULL }
};

static unsigned char *row_bytes(const struct row *row, size_t *length);
static int feed(struct net_http_framing *framing, const unsigned char *bytes, size_t length, size_t first, size_t step);
static int check(const struct row *row, const char *way, const struct net_http_framing *framing, const unsigned char *bytes, size_t length);
static int check_body(const struct row *row, const unsigned char *bytes, size_t length);
static int work(void);

/* Checks every row the three ways, and the work of a long response. */
int
main(void)
{
	struct net_http_framing framing;
	const struct row *row;
	unsigned char *bytes;
	size_t length;
	size_t cut;
	size_t stride;
	size_t index;
	int failures;

	/* Every row. */
	failures = 0;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		row = &rows[index];
		bytes = row_bytes(row, &length);
		if (bytes == NULL) {
			printf("FAIL (no memory)\n");
			return 1;
		}

		/* A row that hangs ends the program with SIGALRM. */
		alarm(ROW_SECONDS);

		/* All at once. */
		feed(&framing, bytes, length, length, length);
		failures += check(row, "whole", &framing, bytes, length);

		/* A byte more at a time. */
		feed(&framing, bytes, length, 1U, 1U);
		failures += check(row, "bytewise", &framing, bytes, length);

		/* Two pieces, cut at every place (a long row at some places). */
		stride = 1U;
		if (length > EVERY_CUT)
			stride = length / 251U;
		for (cut = 1U; cut < length; cut += stride) {
			feed(&framing, bytes, length, cut, length);
			failures += check(row, "two pieces", &framing, bytes, length);
			if (failures != 0)
				break;
		}

		/* The parse of the whole response decodes the same body. */
		if (row->body != NULL)
			failures += check_body(row, bytes, length);
		alarm(0U);
		free(bytes);
	}

	/* A long response fed a byte at a time is walked once. */
	failures += work();

	/* The last line says how it went. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Makes a row's bytes (NULL without memory). */
static unsigned char *
row_bytes(
	const struct row *row,
	size_t *length)
{
	unsigned char *bytes;
	size_t head;
	size_t repeat;
	size_t tail;
	size_t at;
	size_t index;

	/* The sizes of the three parts. */
	head = strlen(row->head);
	repeat = 0;
	if (row->repeat != NULL)
		repeat = strlen(row->repeat);
	tail = strlen(row->tail);
	*length = head + repeat * row->count + tail;

	/* The parts in their order. */
	bytes = malloc(*length + 1U);
	if (bytes == NULL)
		return NULL;
	memcpy(bytes, row->head, head);
	at = head;
	for (index = 0; index < row->count; index++) {
		memcpy(bytes + at, row->repeat, repeat);
		at += repeat;
	}
	memcpy(bytes + at, row->tail, tail);
	bytes[*length] = 0;
	return bytes;
}

/* Feeds the bytes as they would come: first bytes, then step more at a time, until the response is done or broken. */
static int
feed(
	struct net_http_framing *framing,
	const unsigned char *bytes,
	size_t length,
	size_t first,
	size_t step)
{
	size_t come;

	/* The bytes that have come grow to all of them. */
	net_http_framing_init(framing);
	come = first;
	for (;;) {
		if (come > length)
			come = length;
		net_http_framing_update(framing, bytes, come);
		if (framing->done || framing->chunks.state == NET_HTTP_CHUNK_MALFORMED)
			break;
		if (come == length)
			break;
		come += step;
	}

	/* The framing says how far it went. */
	return 0;
}

/* Compares what a reading says with its row; 1 when it differs. */
static int
check(
	const struct row *row,
	const char *way,
	const struct net_http_framing *framing,
	const unsigned char *bytes,
	size_t length)
{
	enum end end;
	size_t rest;
	int differs;

	/* How it ended. */
	end = OPEN;
	if (framing->done)
		end = DONE;
	if (framing->chunks.state == NET_HTTP_CHUNK_MALFORMED)
		end = BROKEN;
	if (end != row->end || framing->keep_alive != row->keep) {
		printf("%s (%s): end %d keep %d, want %d %d\n", row->name, way, (int)end, framing->keep_alive, (int)row->end, row->keep);
		return 1;
	}

	/* The bytes after the end. */
	if (row->rest != NULL) {
		rest = strlen(row->rest);
		differs = 1;
		if (framing->body_end <= length && length - framing->body_end == rest)
			differs = memcmp(bytes + framing->body_end, row->rest, rest) != 0;
		if (differs) {
			printf("%s (%s): the response ends at %zu of %zu\n", row->name, way, framing->body_end, length);
			return 1;
		}
	}
	return 0;
}

/* Parses the whole response and compares its body with the row's; 1 when it differs. */
static int
check_body(
	const struct row *row,
	const unsigned char *bytes,
	size_t length)
{
	struct net_response response;
	struct wb_buffer raw;
	struct wb_buffer location;
	struct net_url url;
	size_t want;
	int error;
	int differs;

	/* The response's bytes, and the URL they came from. */
	net_response_init(&response);
	wb_buffer_init(&raw);
	wb_buffer_init(&location);
	error = net_url_parse("http://127.0.0.1/", strlen("http://127.0.0.1/"), NULL, &url);
	if (error != 0)
		return 1;
	error = wb_buffer_append(&raw, bytes, length);
	if (error == 0)
		error = net_http_parse_response(NULL, &url, 0, &raw, &response, &location);

	/* The body the parse decoded. */
	want = strlen(row->body);
	differs = 1;
	if (error == 0 && response.body.length == want)
		differs = want != 0 && memcmp(response.body.data, row->body, want) != 0;
	if (differs)
		printf("%s (parse): error %d, body of %zu bytes, want %zu\n", row->name, error, response.body.length, want);

	/* What the parse made. */
	net_url_release(&url);
	wb_buffer_release(&raw);
	wb_buffer_release(&location);
	net_response_release(&response);
	return differs;
}

/* A response of many chunks, a byte at a time, within a second: nothing is walked twice; 1 when it takes longer. */
static int
work(void)
{
	static const char chunk[] = "10\r\n0123456789abcdef\r\n";
	struct row row;
	struct net_http_framing framing;
	unsigned char *bytes;
	size_t length;
	clock_t start;
	double seconds;

	/* 1 MiB of chunks. */
	memset(&row, 0, sizeof(row));
	row.head = CHUNKED;
	row.repeat = chunk;
	row.count = 1048576U / strlen(chunk);
	row.tail = "0\r\n\r\n";
	bytes = row_bytes(&row, &length);
	if (bytes == NULL)
		return 1;

	/* Fed a byte at a time. */
	alarm(ROW_SECONDS);
	start = clock();
	feed(&framing, bytes, length, 1U, 1U);
	seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
	alarm(0U);
	free(bytes);

	/* Done, and soon. */
	if (!framing.done || seconds > 1.0) {
		printf("long response: done %d in %.2f s\n", framing.done, seconds);
		return 1;
	}
	return 0;
}
