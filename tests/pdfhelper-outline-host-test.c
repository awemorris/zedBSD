/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the PDF helper's answers for a document's outline and for the
 * picture at a point of a page: the real helper's conversation, run on a
 * thread over two pipes without its sandbox, and the messages' checks.  The
 * documents are made by the shell script; the expected values come from them
 * and from the protocol.
 *
 *   host-pdfhelper-outline DIRECTORY
 */

#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/pdfhelper/serve.h"

#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static unsigned long checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* One helper: the thread it runs on, the ends of its pipes and its shared file. */
struct helper {
	pthread_t thread;
	int request[2];
	int reply[2];
	int slots;
	int status;
	int joined;
	uint32_t sequence;
	uint32_t page_count;
};

/* One row of an expected outline; page is PDFP_NO_PAGE for none. */
struct expected_row {
	uint32_t depth;
	uint32_t flags;
	uint32_t page;
	float top;
	const char *title;
};

/* The outline of tree.pdf, as libpdf's own test expects it. */
static const struct expected_row tree_rows[] = {
	{ 0, 0, 0, 0.0f, "Chapter 1" },
	{ 1, 0, 0, 192.0f, "Section 1.1" },
	{ 1, 0, 1, 392.0f, "Section 1.2" },
	{ 0, PDFP_ROW_CLOSED, 1, 692.0f, "\xe7\xac\xac" "2" "\xe7\xab\xa0" },
	{ 1, 0, PDFP_NO_PAGE, -1.0f, "\xe2\x80\x9c" "A" "\xe2\x80\x9d \xe2\x80\x93 \xe2\x82\xac" },
	{ 1, 0, PDFP_NO_PAGE, -1.0f, "line break" },
	{ 0, 0, 2, -1.0f, "" },
	{ 1, 0, PDFP_NO_PAGE, -1.0f, "" },
	{ 1, 0, 1, -1.0f, "caf\xc3\xa9" }
};

/* Runs the helper's conversation, then closes its ends of the pipes as its process's end would. */
static void *
helper_thread(void *argument)
{
	struct helper *helper = argument;

	helper->status = pdfh_serve(helper->request[0], helper->reply[1], helper->slots);
	close(helper->request[0]);
	close(helper->reply[1]);
	return NULL;
}

/* Writes all of a request's bytes; a failure ends the test. */
static void
write_all(int descriptor, const void *bytes, size_t length)
{
	const unsigned char *at = bytes;
	size_t done = 0;
	ssize_t got;

	while (done < length) {
		got = write(descriptor, at + done, length - done);
		if (got <= 0) {
			printf("  FAIL write\n");
			exit(1);
		}
		done += (size_t)got;
	}
}

/* Reads exactly length bytes of an answer; 0, or -1 when they do not come. */
static int
read_all(int descriptor, void *bytes, size_t length)
{
	unsigned char *at = bytes;
	size_t done = 0;
	ssize_t got;

	while (done < length) {
		got = read(descriptor, at + done, length - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}
	return 0;
}

/* Reads a whole file of the test's directory. */
static unsigned char *
read_file(const char *directory, const char *name, size_t *length)
{
	char path[1024];
	unsigned char *bytes;
	FILE *file;
	long size;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("  FAIL open %s\n", path);
		exit(1);
	}
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	bytes = malloc((size_t)size + 1);
	if (bytes == NULL || fread(bytes, 1, (size_t)size, file) != (size_t)size) {
		printf("  FAIL read %s\n", path);
		exit(1);
	}
	fclose(file);
	*length = (size_t)size;
	return bytes;
}

/* Sends a request's header with the next sequence number. */
static void
send_message(struct helper *helper, struct pdfp_message *message)
{
	unsigned char header[PDFP_HEADER_SIZE];

	message->sequence = ++helper->sequence;
	pdfp_encode(message, header);
	write_all(helper->request[1], header, sizeof(header));
}

/* Reads an answer and its payload (the caller frees it). */
static int
receive(struct helper *helper, const struct pdfp_message *request, struct pdfp_message *reply, unsigned char **payload)
{
	unsigned char header[PDFP_HEADER_SIZE];

	*payload = NULL;
	if (read_all(helper->reply[0], header, sizeof(header)) != 0)
		return -1;
	if (pdfp_decode_reply(header, reply) != 0)
		return -1;
	if (!pdfp_reply_matches(request, reply, helper->page_count))
		return -1;
	if (reply->payload_length > PDFP_REPLY_PAYLOAD_MAX)
		return -1;
	*payload = malloc((size_t)reply->payload_length + 1);
	if (*payload == NULL)
		return -1;
	return read_all(helper->reply[0], *payload, reply->payload_length);
}

/* Starts a helper and opens a document in it. */
static void
helper_start(struct helper *helper, const char *directory, const char *name)
{
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char *bytes;
	unsigned char *payload;
	char path[1024];
	size_t length;

	memset(helper, 0, sizeof(*helper));
	snprintf(path, sizeof(path), "%s/slots.XXXXXX", directory);
	helper->slots = mkstemp(path);
	if (helper->slots < 0 || pipe(helper->request) != 0 || pipe(helper->reply) != 0 ||
	    pthread_create(&helper->thread, NULL, helper_thread, helper) != 0) {
		printf("  FAIL start\n");
		exit(1);
	}

	bytes = read_file(directory, name, &length);
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_OPEN;
	request.file_length = length;
	send_message(helper, &request);
	write_all(helper->request[1], bytes, length);
	free(bytes);

	CHECK(receive(helper, &request, &reply, &payload) == 0 && reply.status == PDFP_OK, "open %s", name);
	helper->page_count = reply.page_count;
	free(payload);
}

/* Ends the requests and reports the status the helper ended with. */
static int
helper_end(struct helper *helper)
{
	close(helper->request[1]);
	pthread_join(helper->thread, NULL);
	close(helper->reply[0]);
	close(helper->slots);
	return helper->status;
}

/*
 * Asks for the outline and checks what every answer must be: the count and
 * titles of the payload, and each row valid.  The caller frees the payload.
 */
static unsigned char *
ask_outline(struct helper *helper, const char *name, struct pdfp_message *reply)
{
	struct pdfp_message request;
	struct pdfp_row row;
	unsigned char *payload;
	uint32_t at;
	int error;

	memset(&request, 0, sizeof(request));
	request.kind = PDFP_OUTLINE;
	send_message(helper, &request);
	error = receive(helper, &request, reply, &payload);
	CHECK(error == 0 && reply->status == PDFP_OK, "%s: outline answer", name);
	if (error != 0) {
		printf("  FAIL %s: no answer\n", name);
		exit(1);
	}
	CHECK(reply->payload_length == reply->count * PDFP_ROW_ENTRY + reply->titles_length, "%s: payload %u", name, reply->payload_length);
	for (at = 0; at < reply->count; at++) {
		pdfp_row_decode(payload + (size_t)at * PDFP_ROW_ENTRY, &row);
		if (!pdfp_row_valid(&row, reply->titles_length, helper->page_count))
			break;
	}
	CHECK(at == reply->count, "%s: row %u is not valid", name, at);
	return payload;
}

/* The rows of tree.pdf: depth, flags, page, top and title. */
static void
test_tree(const char *directory)
{
	struct helper helper;
	struct pdfp_message reply;
	struct pdfp_row row;
	const struct expected_row *expected;
	const unsigned char *titles;
	unsigned char *payload;
	size_t length;
	uint32_t at;

	helper_start(&helper, directory, "tree.pdf");
	payload = ask_outline(&helper, "tree", &reply);
	CHECK(reply.count == 9, "tree rows %u", reply.count);
	CHECK(reply.mode == 1, "tree mode %u", reply.mode);
	titles = payload + (size_t)reply.count * PDFP_ROW_ENTRY;
	for (at = 0; at < reply.count && at < 9; at++) {
		expected = &tree_rows[at];
		pdfp_row_decode(payload + (size_t)at * PDFP_ROW_ENTRY, &row);
		length = strlen(expected->title);
		CHECK(row.depth == expected->depth, "row %u depth %u", at, row.depth);
		CHECK(row.flags == expected->flags, "row %u flags %u", at, row.flags);
		CHECK(row.page == expected->page, "row %u page %u", at, row.page);
		CHECK(fabsf(row.top - expected->top) < 0.01f, "row %u top %f", at, row.top);
		CHECK(row.title_length == length && memcmp(titles + row.title, expected->title, length) == 0, "row %u title", at);
	}
	free(payload);
	CHECK(helper_end(&helper) == PDFP_EXIT_OK, "tree end");
}

/* A document without an outline, more rows than one answer has, and more titles than one answer has. */
static void
test_counts(const char *directory)
{
	struct helper helper;
	struct pdfp_message reply;
	unsigned char *payload;

	helper_start(&helper, directory, "none.pdf");
	payload = ask_outline(&helper, "none", &reply);
	CHECK(reply.count == 0 && reply.titles_length == 0 && reply.mode == 0, "none: %u rows, mode %u", reply.count, reply.mode);
	free(payload);
	CHECK(helper_end(&helper) == PDFP_EXIT_OK, "none end");

	helper_start(&helper, directory, "many.pdf");
	payload = ask_outline(&helper, "many", &reply);
	CHECK(reply.count == 10000, "many: %u rows", reply.count);
	free(payload);
	CHECK(helper_end(&helper) == PDFP_EXIT_OK, "many end");

	/* 393 titles of 1000 bytes are 393000, within 393216; one more is not. */
	helper_start(&helper, directory, "long.pdf");
	payload = ask_outline(&helper, "long", &reply);
	CHECK(reply.count == 393, "long: %u rows", reply.count);
	CHECK(reply.titles_length == 393000, "long: titles %u", reply.titles_length);
	free(payload);
	CHECK(helper_end(&helper) == PDFP_EXIT_OK, "long end");
}

/* The picture at a point: on it, off it, and on a page that is not there. */
static void
test_image(const char *directory)
{
	struct helper helper;
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char *payload;
	float quad[8];
	float left;
	float right;
	float top;
	float bottom;
	int corner;

	helper_start(&helper, directory, "image.pdf");

	/* The picture covers 100 to 200 across and, on the 792 points high page, 592 to 692 down. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_IMAGE;
	request.page = 0;
	request.place_x = 150.0f;
	request.place_y = 642.0f;
	send_message(&helper, &request);
	CHECK(receive(&helper, &request, &reply, &payload) == 0 && reply.status == PDFP_OK && reply.found == 1, "on the picture");
	if (reply.found == 1 && reply.payload_length == PDFP_QUAD_BYTES) {
		pdfp_quad_decode(payload, quad);
		CHECK(pdfp_quad_valid(quad), "corners valid");
		left = quad[0];
		right = quad[0];
		top = quad[1];
		bottom = quad[1];
		for (corner = 0; corner < 4; corner++) {
			CHECK(fabsf(quad[2 * corner] - 100.0f) < 0.01f || fabsf(quad[2 * corner] - 200.0f) < 0.01f, "corner %d x %f", corner, quad[2 * corner]);
			CHECK(fabsf(quad[2 * corner + 1] - 592.0f) < 0.01f || fabsf(quad[2 * corner + 1] - 692.0f) < 0.01f, "corner %d y %f", corner, quad[2 * corner + 1]);
			if (quad[2 * corner] < left)
				left = quad[2 * corner];
			if (quad[2 * corner] > right)
				right = quad[2 * corner];
			if (quad[2 * corner + 1] < top)
				top = quad[2 * corner + 1];
			if (quad[2 * corner + 1] > bottom)
				bottom = quad[2 * corner + 1];
		}
		CHECK(fabsf(left - 100.0f) < 0.01f && fabsf(right - 200.0f) < 0.01f, "across %f %f", left, right);
		CHECK(fabsf(top - 592.0f) < 0.01f && fabsf(bottom - 692.0f) < 0.01f, "down %f %f", top, bottom);
	}
	free(payload);

	/* Nothing there. */
	request.place_x = 10.0f;
	request.place_y = 10.0f;
	send_message(&helper, &request);
	CHECK(receive(&helper, &request, &reply, &payload) == 0 && reply.status == PDFP_OK && reply.found == 0 && reply.payload_length == 0, "off the picture");
	free(payload);

	/* A page past the document's ends the conversation. */
	request.page = helper.page_count;
	send_message(&helper, &request);
	CHECK(helper_end(&helper) == PDFP_EXIT_BAD_REQUEST, "page past the end");
}

/* Reports whether a request, as encoded, is refused by the helper's reader. */
static int
refused_request(const struct pdfp_message *message)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message out;

	pdfp_encode(message, header);
	return pdfp_decode_request(header, &out) != 0;
}

/* Reports whether an answer, as encoded, is refused by the program's reader. */
static int
refused_reply(const struct pdfp_message *message)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message out;

	pdfp_encode(message, header);
	return pdfp_decode_reply(header, &out) != 0;
}

/* The headers of the new messages that are taken and refused. */
static void
test_headers(void)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message message;
	struct pdfp_message request;
	struct pdfp_message out;

	/* An IMAGE. */
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_IMAGE;
	message.page = 3;
	message.place_x = -5.0f;
	message.place_y = 7.5f;
	pdfp_encode(&message, header);
	CHECK(pdfp_decode_request(header, &out) == 0 && out.page == 3 && out.place_x == -5.0f && out.place_y == 7.5f, "image request");
	header[32] = 1;
	CHECK(pdfp_decode_request(header, &out) != 0, "image unused byte");
	message.place_x = NAN;
	CHECK(refused_request(&message), "x is not a number");
	message.place_x = 0.0f;
	message.place_y = 2.0f * PDFP_PLACE_MAX;
	CHECK(refused_request(&message), "y past the most");
	message.place_y = 0.0f;
	message.page = PDFP_PAGES_MAX;
	CHECK(refused_request(&message), "image page");

	/* An OUTLINE_REPLY. */
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_OUTLINE_REPLY;
	message.mode = 2;
	message.count = 2;
	message.titles_length = 10;
	pdfp_encode(&message, header);
	CHECK(pdfp_decode_reply(header, &out) == 0 && out.mode == 2 && out.count == 2 && out.titles_length == 10 &&
	      out.payload_length == 2 * PDFP_ROW_ENTRY + 10, "outline answer");
	header[36] = 1;
	CHECK(pdfp_decode_reply(header, &out) != 0, "outline unused byte");
	message.count = PDFP_ROWS_MAX + 1;
	CHECK(refused_reply(&message), "rows past the most");
	message.count = 1;
	message.titles_length = PDFP_TITLES_MAX + 1;
	CHECK(refused_reply(&message), "titles past the most");
	message.count = 0;
	message.titles_length = 1;
	CHECK(refused_reply(&message), "titles without rows");
	message.titles_length = 0;
	message.mode = 3;
	CHECK(refused_reply(&message), "mode 3");
	message.mode = 0;
	message.status = PDFP_NOMEM;
	CHECK(!refused_reply(&message), "a failed outline without rows");
	message.count = 1;
	CHECK(refused_reply(&message), "a failed outline with a row");

	/* An IMAGE_REPLY. */
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_IMAGE_REPLY;
	message.page = 1;
	message.found = 1;
	pdfp_encode(&message, header);
	CHECK(pdfp_decode_reply(header, &out) == 0 && out.found == 1 && out.payload_length == PDFP_QUAD_BYTES, "image answer");
	message.found = 2;
	CHECK(refused_reply(&message), "found 2");
	message.found = 1;
	message.status = PDFP_FORMAT;
	CHECK(refused_reply(&message), "a failed answer that found");

	/* The answer that answers a request. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_OUTLINE;
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_OUTLINE_REPLY;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 1, "outline match");
	request.kind = PDFP_IMAGE;
	request.page = 2;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 0, "another kind");
	message.kind = PDFP_IMAGE_REPLY;
	message.page = 2;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 1, "image match");
	message.page = 1;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 0, "another page");
}

/* A row of titles of 20 bytes in a document of 4 pages, as the protocol allows it. */
static struct pdfp_row
good_row(void)
{
	struct pdfp_row row;

	memset(&row, 0, sizeof(row));
	row.title = 12;
	row.title_length = 8;
	row.page = 3;
	row.top = 10.0f;
	return row;
}

/* The rows and corners written, read and checked. */
static void
test_entries(void)
{
	unsigned char entry[PDFP_ROW_ENTRY];
	unsigned char bytes[PDFP_QUAD_BYTES];
	struct pdfp_row row;
	struct pdfp_row out;
	float quad[8] = { -1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f };
	float read[8];

	row = good_row();
	row.depth = 31;
	row.flags = PDFP_ROW_CLOSED;
	pdfp_row_encode(entry, &row);
	pdfp_row_decode(entry, &out);
	CHECK(out.title == 12 && out.title_length == 8 && out.page == 3 && out.top == 10.0f &&
	      out.depth == 31 && out.flags == PDFP_ROW_CLOSED, "row written and read");
	CHECK(pdfp_row_valid(&row, 20, 4) == 1, "good row");
	CHECK(pdfp_row_valid(&row, 19, 4) == 0, "title past the titles");
	row = good_row();
	row.depth = 32;
	CHECK(pdfp_row_valid(&row, 20, 4) == 0, "depth 32");
	row = good_row();
	row.flags = 2;
	CHECK(pdfp_row_valid(&row, 20, 4) == 0, "flags 2");
	row = good_row();
	row.page = 4;
	CHECK(pdfp_row_valid(&row, 20, 4) == 0, "page past the document");
	row = good_row();
	row.page = PDFP_NO_PAGE;
	row.top = 0.0f;
	CHECK(pdfp_row_valid(&row, 20, 4) == 0, "no page with a place");
	row.top = -1.0f;
	CHECK(pdfp_row_valid(&row, 20, 4) == 1, "no page");

	pdfp_quad_encode(bytes, quad);
	pdfp_quad_decode(bytes, read);
	CHECK(memcmp(quad, read, sizeof(quad)) == 0, "corners written and read");
	CHECK(pdfp_quad_valid(quad) == 1, "good corners");
	quad[7] = NAN;
	CHECK(pdfp_quad_valid(quad) == 0, "a corner is not a number");
	quad[7] = -2.0f * PDFP_PLACE_MAX;
	CHECK(pdfp_quad_valid(quad) == 0, "a corner past the most");
}

/* Runs the checks on the documents in the directory. */
int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}
	signal(SIGPIPE, SIG_IGN);
	alarm(120);

	test_headers();
	test_entries();
	test_tree(argv[1]);
	test_counts(argv[1]);
	test_image(argv[1]);

	printf("checks %lu, failures %d\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
