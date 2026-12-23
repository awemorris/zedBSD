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
 * places).  As the loader does, the bytes go through net_http_frame, which
 * takes interim responses out and ends an answer to HEAD, and the feeding
 * stops once the response is done, its lengths differ or its chunks are
 * malformed.  Each row has a few seconds, so that a walk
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

/* The reading itself was refused (net_http_frame). */
#define FRAME_REFUSED	-1

/*
 * One response: its bytes (head, then repeat written count times, then tail),
 * and what its reading must say.  ended is how it ended (NET_HTTP_ENDED_*, or
 * FRAME_REFUSED), keep the connection kept, rest the bytes left after the end
 * of a done response, and body the body the parse decodes (NULL: not
 * checked).  headless is an answer to HEAD, and dropped the bytes of interim
 * responses taken out of the front.  end, keep and rest are not compared for
 * a response that is refused.
 */
struct row {
	const char *name;
	const char *head;
	const char *repeat;
	size_t count;
	const char *tail;
	enum end end;
	int ended;
	int keep;
	const char *rest;
	const char *body;
	int headless;
	size_t dropped;
};

#define OK	"HTTP/1.1 200 OK\r\n"
#define CHUNKED	OK "Transfer-Encoding: chunked\r\n\r\n"
#define CONTINUE	"HTTP/1.1 100 Continue\r\n\r\n"
#define HINTS	"HTTP/1.1 103 Early Hints\r\nLink: </a.css>\r\n\r\n"

/* What the feeding of a row left: the framing, the bytes kept, the interim bytes dropped, and why it stopped early. */
struct reading {
	struct net_http_framing framing;
	struct wb_buffer raw;
	size_t dropped;
	int error;
};

/* The responses. */
static const struct row rows[] = {
	{ "chunk plain", CHUNKED "5\r\nhello\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "chunk two and rest", CHUNKED "2\r\nab\r\n3\r\ncde\r\n0\r\n\r\nHTTP", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "HTTP", "abcde", 0, 0 },
	{ "chunk extension", CHUNKED "5;name=\"v\"\r\nhello\r\n0;x\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "chunk space after size", CHUNKED "5  \t\r\nhello\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "chunk upper hex", CHUNKED "A\r\n0123456789\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "0123456789", 0, 0 },
	{ "chunk LF only", CHUNKED "5\nhello\n0\n\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "chunk trailers", CHUNKED "5\r\nhello\r\n0\r\nX-A: 1\r\nX-B: 2\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "chunk no digits", CHUNKED "5\r\nhello\r\nzz\r\n\r\n", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "hello", 0, 0 },
	{ "chunk empty size line", CHUNKED "\r\n", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk size then word", CHUNKED "5 x\r\nhello\r\n0\r\n\r\n", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk data junk", CHUNKED "5\r\nhelloA\r\n5\r\nworld\r\n0\r\n\r\n", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "hello", 0, 0 },
	{ "chunk data two CR", CHUNKED "5\r\nhello\r\r\n0\r\n\r\n", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "hello", 0, 0 },
	{ "chunk size wraps to 0", CHUNKED "10000000000000000\r\n\r\nabc", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk size wraps back", CHUNKED "ffffffffffffffed\r\nabc", NULL, 0, "", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk cut in data", CHUNKED "5\r\nhel", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "hel", 0, 0 },
	{ "chunk cut after zero", CHUNKED "5\r\nhello\r\n0\r\n", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "hello", 0, 0 },
	{ "chunk cut in zero line", CHUNKED "5\r\nhello\r\n0", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "hello", 0, 0 },
	{ "chunk cut in trailer", CHUNKED "5\r\nhello\r\n0\r\nX-A: 1\r\n", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "hello", 0, 0 },
	{ "chunk long size line", CHUNKED "5;", "xxxxxxxx", 2100U, "\r\nhello\r\n0\r\n\r\n", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk long zeros", CHUNKED, "00000000", 2100U, "5\r\nhello\r\n0\r\n\r\n", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "", 0, 0 },
	{ "chunk trailers too long", CHUNKED "5\r\nhello\r\n0\r\n", "X-A: 0123456789012345678901234567890\r\n", 7100U, "\r\n", BROKEN, NET_HTTP_ENDED_SHORT, 0, NULL, "hello", 0, 0 },
	{ "length", OK "Content-Length: 3\r\n\r\nabcEXTRA", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "EXTRA", "abc", 0, 0 },
	{ "length list same", OK "Content-Length: 5, 5\r\n\r\nhello", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "hello", 0, 0 },
	{ "length list differs", OK "Content-Length: 5, 6\r\n\r\nhello!", NULL, 0, "", DONE, NET_HTTP_ENDED_REFUSED, 1, "!", NULL, 0, 0 },
	{ "length lines differ", OK "Content-Length: 3\r\nContent-Length: 10\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_REFUSED, 1, "", NULL, 0, 0 },
	{ "length lines same", OK "Content-Length: 3\r\nContent-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, 0 },
	{ "length 2^64-1", OK "Content-Length: 18446744073709551615\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "abc", 0, 0 },
	{ "length 30 digits", OK "Content-Length: 999999999999999999999999999999\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "abc", 0, 0 },
	{ "length at the limit", OK "Content-Length: 268435456\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_SHORT, 1, NULL, "abc", 0, 0 },
	{ "length a word", OK "Content-Length: abc\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "length plus sign", OK "Content-Length: +5\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "length trailing x", OK "Content-Length: 5x\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "length empty", OK "Content-Length:\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "length ignored line", OK "Content-Length: x\r\nContent-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, 0 },
	{ "coding two lines", OK "Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "ab", 0, 0 },
	{ "coding list", OK "Transfer-Encoding: gzip, chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "ab", 0, 0 },
	{ "coding upper", OK "Transfer-Encoding: CHUNKED\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "ab", 0, 0 },
	{ "coding xchunked", OK "Transfer-Encoding: xchunked\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "coding chunked first", OK "Transfer-Encoding: chunked, gzip\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "coding and length", OK "Content-Length: 100\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "", "ab", 0, 0 },
	{ "coding and two lengths", OK "Content-Length: 1\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "", "ab", 0, 0 },
	{ "other coding and length", OK "Content-Length: 1\r\nTransfer-Encoding: gzip\r\n\r\nabc", NULL, 0, "", OPEN, NET_HTTP_ENDED_WHOLE, 0, NULL, "abc", 0, 0 },
	{ "lines LF only", "HTTP/1.1 200 OK\nContent-Length: 3\n\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, 0 },
	{ "lines LF then CR LF", "HTTP/1.1 200 OK\r\nContent-Length: 3\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, 0 },
	{ "lines CR LF then LF", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, 0 },
	{ "lines cut", OK "Cache-Control: max-age=600\r\nConte", NULL, 0, "", OPEN, NET_HTTP_ENDED_REFUSED, 0, NULL, NULL, 0, 0 },
	{ "lines too long", OK, "X-A: 0123456789012345678901234567890\r\n", 7100U, "", DONE, NET_HTTP_ENDED_WHOLE, 0, NULL, NULL, 0, 0 },
	{ "connection close in list", OK "Connection: foo, Close\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "", "", 0, 0 },
	{ "connection second line", OK "Connection: foo\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "", "", 0, 0 },
	{ "version 1.0", "HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "", "", 0, 0 },
	{ "no content", "HTTP/1.1 204 No Content\r\nContent-Length: 5\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", NULL, 0, 0 },
	{ "not modified", "HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", NULL, 0, 0 },
	{ "continue alone", CONTINUE, NULL, 0, "", OPEN, NET_HTTP_ENDED_REFUSED, 0, NULL, NULL, 0, sizeof(CONTINUE) - 1U },
	{ "continue then final", CONTINUE OK "Content-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, sizeof(CONTINUE) - 1U },
	{ "early hints then final", HINTS OK "Content-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, sizeof(HINTS) - 1U },
	{ "two interims", CONTINUE HINTS OK "Content-Length: 3\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", "abc", 0, sizeof(CONTINUE) - 1U + sizeof(HINTS) - 1U },
	{ "interim then cut", HINTS OK "Content-Le", NULL, 0, "", OPEN, NET_HTTP_ENDED_REFUSED, 0, NULL, NULL, 0, sizeof(HINTS) - 1U },
	{ "switching protocols", "HTTP/1.1 101 Switching Protocols\r\nUpgrade: x\r\n\r\nabc", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 0, "abc", NULL, 0, 0 },
	{ "interims too many", "", CONTINUE, 11000U, "", OPEN, FRAME_REFUSED, 0, NULL, NULL, 0, 0 },
	{ "head with length", OK "Content-Length: 5\r\n\r\nhello", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "hello", NULL, 1, 0 },
	{ "head with length only", OK "Content-Length: 5\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", NULL, 1, 0 },
	{ "head chunked", CHUNKED, NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", NULL, 1, 0 },
	{ "head chunked with body", CHUNKED "2\r\nab\r\n0\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "2\r\nab\r\n0\r\n\r\n", NULL, 1, 0 },
	{ "head after interim", HINTS OK "Content-Length: 5\r\n\r\n", NULL, 0, "", DONE, NET_HTTP_ENDED_WHOLE, 1, "", NULL, 1, sizeof(HINTS) - 1U },
	{ "head lines cut", OK "Content-Le", NULL, 0, "", OPEN, NET_HTTP_ENDED_REFUSED, 0, NULL, NULL, 1, 0 }
};

static unsigned char *row_bytes(const struct row *row, size_t *length);
static int feed(struct reading *reading, const unsigned char *bytes, size_t length, size_t first, size_t step, int headless);
static int check(const struct row *row, const char *way, const struct reading *reading);
static int check_body(const struct row *row, const unsigned char *bytes, size_t length);
static int reused(void);
static int work(void);

/* Checks every row the three ways, a response parsed after another, and the work of a long response. */
int
main(void)
{
	struct reading reading;
	const struct row *row;
	unsigned char *bytes;
	size_t length;
	size_t cut;
	size_t stride;
	size_t index;
	int failures;

	/* Every row. */
	memset(&reading, 0, sizeof(reading));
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
		feed(&reading, bytes, length, length, length, row->headless);
		failures += check(row, "whole", &reading);

		/* A byte more at a time. */
		feed(&reading, bytes, length, 1U, 1U, row->headless);
		failures += check(row, "bytewise", &reading);

		/* Two pieces, cut at every place (a long row at some places). */
		stride = 1U;
		if (length > EVERY_CUT)
			stride = length / 251U;
		for (cut = 1U; cut < length; cut += stride) {
			feed(&reading, bytes, length, cut, length, row->headless);
			failures += check(row, "two pieces", &reading);
			if (failures != 0)
				break;
		}

		/* The parse of the whole response decodes the same body. */
		if (row->body != NULL)
			failures += check_body(row, bytes + row->dropped, length - row->dropped);
		alarm(0U);
		free(bytes);
	}

	wb_buffer_release(&reading.raw);

	/* A redirect's response leaves nothing in the one parsed after it. */
	failures += reused();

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

/* Feeds the bytes as they would come: first bytes, then step more at a time, until the loader would finish. */
static int
feed(
	struct reading *reading,
	const unsigned char *bytes,
	size_t length,
	size_t first,
	size_t step,
	int headless)
{
	size_t come;
	size_t next;
	int error;

	/* Nothing read yet (the last feeding's bytes go). */
	net_http_framing_init(&reading->framing);
	wb_buffer_release(&reading->raw);
	wb_buffer_init(&reading->raw);
	reading->dropped = 0;
	reading->error = 0;

	/* The bytes that have come grow to all of them. */
	come = 0;
	next = first;
	while (come < length) {
		if (next > length - come)
			next = length - come;
		error = wb_buffer_append(&reading->raw, bytes + come, next);
		if (error == 0)
			error = net_http_frame(&reading->framing, &reading->raw, &reading->dropped, headless);
		if (error != 0) {
			reading->error = error;
			break;
		}
		come += next;
		if (reading->framing.done || reading->framing.conflict || reading->framing.chunks.state == NET_HTTP_CHUNK_MALFORMED)
			break;
		next = step;
	}

	/* The reading says how far it went. */
	return 0;
}

/* Compares what a reading says with its row; 1 when it differs. */
static int
check(
	const struct row *row,
	const char *way,
	const struct reading *reading)
{
	const struct net_http_framing *framing;
	enum end end;
	size_t rest;
	size_t length;
	int ended;
	int differs;

	/* A reading refused while it was fed. */
	framing = &reading->framing;
	ended = FRAME_REFUSED;
	if (reading->error == 0)
		ended = net_http_framing_ended(framing);
	if (ended != row->ended) {
		printf("%s (%s): ended %d (error %d), want %d\n", row->name, way, ended, reading->error, row->ended);
		return 1;
	}
	if (row->ended == NET_HTTP_ENDED_REFUSED || row->ended == FRAME_REFUSED)
		return 0;

	/* How it stopped, and the connection. */
	end = OPEN;
	if (framing->done)
		end = DONE;
	if (framing->chunks.state == NET_HTTP_CHUNK_MALFORMED)
		end = BROKEN;
	if (end != row->end || framing->keep_alive != row->keep || reading->dropped != row->dropped) {
		printf("%s (%s): end %d keep %d dropped %zu, want %d %d %zu\n", row->name, way, (int)end, framing->keep_alive, reading->dropped, (int)row->end, row->keep, row->dropped);
		return 1;
	}

	/* The bytes after the end. */
	if (row->rest != NULL) {
		rest = strlen(row->rest);
		length = reading->raw.length;
		differs = 1;
		if (framing->body_end <= length && length - framing->body_end <= rest)
			differs = memcmp(reading->raw.data + framing->body_end, row->rest, length - framing->body_end) != 0;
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

/* Parses a redirect's response and then the final one into the same response; 1 when something of the first is left. */
static int
reused(void)
{
	static const char first[] = "HTTP/1.1 302 Found\r\nLocation: /b\r\nContent-Type: text/html\r\nETag: \"a\"\r\nCache-Control: no-store, no-cache, max-age=9\r\nContent-Length: 5\r\n\r\nmoved";
	static const char second[] = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nlast";
	struct net_response response;
	struct wb_buffer raw;
	struct wb_buffer location;
	struct net_url url;
	int error;
	int left;

	/* The two responses, as one fetch that follows a redirect parses them. */
	net_response_init(&response);
	wb_buffer_init(&raw);
	wb_buffer_init(&location);
	error = net_url_parse("http://127.0.0.1/", strlen("http://127.0.0.1/"), NULL, &url);
	if (error != 0)
		return 1;
	error = wb_buffer_append(&raw, first, strlen(first));
	if (error == 0)
		error = net_http_parse_response(NULL, &url, 0, &raw, &response, &location);
	wb_buffer_clear(&raw);
	if (error == 0)
		error = wb_buffer_append(&raw, second, strlen(second));
	if (error == 0)
		error = net_http_parse_response(NULL, &url, 0, &raw, &response, &location);

	/* Only the second one's body and nothing its headers did not say. */
	left = error != 0 || response.status != 200 || response.body.length != 4U || memcmp(response.body.data, "last", 4U) != 0;
	if (!left)
		left = response.content_type.length != 0 || response.etag.length != 0 || response.no_store != 0 || response.no_cache != 0 || response.max_age != -1;
	if (left)
		printf("reused response: error %d, status %d, body of %zu bytes, type of %zu, max_age %ld\n", error, response.status, response.body.length, response.content_type.length, response.max_age);

	/* What the parses made. */
	net_url_release(&url);
	wb_buffer_release(&raw);
	wb_buffer_release(&location);
	net_response_release(&response);
	return left;
}

/* A response of many chunks, a byte at a time, within a second: nothing is walked twice; 1 when it takes longer. */
static int
work(void)
{
	static const char chunk[] = "10\r\n0123456789abcdef\r\n";
	struct row row;
	struct reading reading;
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
	memset(&reading, 0, sizeof(reading));
	alarm(ROW_SECONDS);
	start = clock();
	feed(&reading, bytes, length, 1U, 1U, 0);
	seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
	alarm(0U);
	free(bytes);

	/* Done, and soon. */
	wb_buffer_release(&reading.raw);
	if (!reading.framing.done || seconds > 1.0) {
		printf("long response: done %d in %.2f s\n", reading.framing.done, seconds);
		return 1;
	}
	return 0;
}
