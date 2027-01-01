/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a PDF page's links and text through the reader's process: the
 * messages written and read, the client with the real reader, and the client
 * with a reader that fails.  The expected places come from the documents the
 * shell script makes.
 *
 *   host-pdf-details protocol
 *   host-pdf-details real HELPER PDF
 *   host-pdf-details fake DIRECTORY PDF
 *
 * Started under a name that begins "fake-", it is that reader: the client
 * runs it with its own arguments, and the name says how it fails.
 */

#include "base/base.h"
#include "pdf/pdf-client.h"
#include "shell/shell.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The pages a fake reader says it has, and the pages whose tiles end it. */
#define FAKE_PAGES	10U

static int failures;
static unsigned long checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void
pause_ms(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

/* The messages of links and text, written and read, and what is refused of them. */
static void
reply_header(unsigned char *header, const struct pdfp_message *message)
{
	pdfp_encode(message, header);
}

static int
refused_reply(const struct pdfp_message *message)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message out;

	reply_header(header, message);
	return pdfp_decode_reply(header, &out) != 0;
}

static void
test_messages(void)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message message;
	struct pdfp_message out;
	struct pdfp_message request;
	uint32_t kind;
	int error;

	/* The requests. */
	for (kind = PDFP_TEXT; kind <= PDFP_LINKS; kind++) {
		memset(&message, 0, sizeof(message));
		message.kind = kind;
		message.sequence = 7;
		message.page = 41;
		pdfp_encode(&message, header);
		error = pdfp_decode_request(header, &out);
		CHECK(error == 0 && out.kind == kind && out.page == 41 && out.sequence == 7, "request %u", kind);
		header[24] = 1;
		CHECK(pdfp_decode_request(header, &out) != 0, "unused byte %u", kind);
		message.page = PDFP_PAGES_MAX;
		pdfp_encode(&message, header);
		CHECK(pdfp_decode_request(header, &out) != 0, "page past the most %u", kind);
		message.page = 0;
		pdfp_encode(&message, header);
		header[4] = 1;
		CHECK(pdfp_decode_request(header, &out) != 0, "old version %u", kind);
	}
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_OUTLINE;
	message.sequence = 7;
	pdfp_encode(&message, header);
	error = pdfp_decode_request(header, &out);
	CHECK(error == 0 && out.kind == PDFP_OUTLINE && out.sequence == 7, "outline request");
	header[24] = 1;
	CHECK(pdfp_decode_request(header, &out) != 0, "outline unused byte");
	pdfp_encode(&message, header);
	header[4] = 1;
	CHECK(pdfp_decode_request(header, &out) != 0, "outline old version");

	/* A links answer. */
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_LINKS_REPLY;
	message.sequence = 9;
	message.page = 3;
	message.count = 2;
	message.uris_length = 20;
	pdfp_encode(&message, header);
	error = pdfp_decode_reply(header, &out);
	CHECK(error == 0 && out.count == 2 && out.uris_length == 20 && out.page == 3, "links answer");
	CHECK(out.payload_length == 2 * PDFP_LINK_ENTRY + 20, "links payload %u", out.payload_length);
	header[36] = 1;
	CHECK(pdfp_decode_reply(header, &out) != 0, "links unused byte");
	pdfp_encode(&message, header);
	header[16]++;
	CHECK(pdfp_decode_reply(header, &out) != 0, "links payload length");
	message.status = PDFP_PASSWORD;
	message.count = 0;
	message.uris_length = 0;
	CHECK(refused_reply(&message), "links password status");
	message.status = PDFP_UNSUPPORTED + 1;
	CHECK(refused_reply(&message), "links unknown status");
	message.status = PDFP_FORMAT;
	message.count = 1;
	CHECK(refused_reply(&message), "links failed with a count");
	message.status = PDFP_OK;
	message.count = PDFP_LINKS_MAX + 1;
	CHECK(refused_reply(&message), "links count");
	message.count = 1;
	message.uris_length = PDFP_URIS_MAX + 1;
	CHECK(refused_reply(&message), "links uris length");
	message.count = 0;
	message.uris_length = 1;
	CHECK(refused_reply(&message), "uris without links");
	message.uris_length = 0;
	message.page = PDFP_PAGES_MAX;
	CHECK(refused_reply(&message), "links page");

	/* A text answer. */
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_TEXT_REPLY;
	message.page = 2;
	message.count = 4;
	pdfp_encode(&message, header);
	error = pdfp_decode_reply(header, &out);
	CHECK(error == 0 && out.count == 4 && out.payload_length == 4 * PDFP_CHARACTER_ENTRY, "text answer");
	message.count = PDFP_CHARACTERS_MAX + 1;
	CHECK(refused_reply(&message), "text count");
	message.count = 1;
	message.status = PDFP_NOMEM;
	CHECK(refused_reply(&message), "text failed with a count");
	message.status = PDFP_PASSWORD;
	message.count = 0;
	CHECK(refused_reply(&message), "text password status");
	message.status = PDFP_OK;
	message.page = PDFP_PAGES_MAX;
	CHECK(refused_reply(&message), "text page");

	/* The answer that answers a request. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_LINKS;
	request.sequence = 1;
	request.page = 5;
	memset(&message, 0, sizeof(message));
	message.kind = PDFP_LINKS_REPLY;
	message.sequence = 1;
	message.page = 5;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 1, "links match");
	message.page = 4;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 0, "another page");
	message.page = 5;
	message.kind = PDFP_TEXT_REPLY;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 0, "another kind");
	request.kind = PDFP_TEXT;
	CHECK(pdfp_reply_matches(&request, &message, 6) == 1, "text match");
}

/* A link as the protocol allows it, to a page or to a URI. */
static struct pdfp_link
good_link(uint32_t kind)
{
	struct pdfp_link link;

	memset(&link, 0, sizeof(link));
	link.left = 10.0f;
	link.top = 20.0f;
	link.right = 30.0f;
	link.bottom = 40.0f;
	link.kind = kind;
	if (kind == PDFP_LINK_URI) {
		link.value = 4;
		link.length = 6;
	} else {
		link.value = 2;
		link.page_top = -1.0f;
	}
	return link;
}

static void
test_entries(void)
{
	unsigned char bytes[PDFP_LINK_ENTRY];
	struct pdfp_link link;
	struct pdfp_link back;
	struct pdfp_character character;
	struct pdfp_character read;

	link = good_link(PDFP_LINK_URI);
	pdfp_link_encode(bytes, &link);
	pdfp_link_decode(bytes, &back);
	CHECK(memcmp(&link, &back, sizeof(link)) == 0, "link round trip");
	CHECK(pdfp_link_valid(&link, 10, 3), "uri link");
	CHECK(!pdfp_link_valid(&link, 9, 3), "uri past the uris");
	link.value = 0xffffffffU;
	CHECK(!pdfp_link_valid(&link, 10, 3), "uri sum in 32 bits");
	link = good_link(PDFP_LINK_URI);
	link.length = 0;
	CHECK(!pdfp_link_valid(&link, 10, 3), "empty uri");
	link.length = PDFP_URI_MAX + 1;
	CHECK(!pdfp_link_valid(&link, PDFP_URIS_MAX, 3), "long uri");
	link = good_link(PDFP_LINK_URI);
	link.page_top = -1.0f;
	CHECK(!pdfp_link_valid(&link, 10, 3), "uri with a place");
	link = good_link(PDFP_LINK_PAGE);
	CHECK(pdfp_link_valid(&link, 0, 3), "page link");
	link.page_top = 100.0f;
	CHECK(pdfp_link_valid(&link, 0, 3), "page link with a place");
	CHECK(!pdfp_link_valid(&link, 0, 2), "page past the document");
	link.page_top = -0.5f;
	CHECK(!pdfp_link_valid(&link, 0, 3), "page top below 0");
	link.page_top = PDFP_SIDE_MAX + 1.0f;
	CHECK(!pdfp_link_valid(&link, 0, 3), "page top too far");
	link.page_top = NAN;
	CHECK(!pdfp_link_valid(&link, 0, 3), "page top not a number");
	link = good_link(PDFP_LINK_PAGE);
	link.length = 1;
	CHECK(!pdfp_link_valid(&link, 10, 3), "page link with a length");
	link = good_link(PDFP_LINK_PAGE);
	link.right = link.left;
	CHECK(!pdfp_link_valid(&link, 0, 3), "no width");
	link = good_link(PDFP_LINK_PAGE);
	link.left = -1.0f;
	CHECK(!pdfp_link_valid(&link, 0, 3), "left of the page");
	link = good_link(PDFP_LINK_PAGE);
	link.right = PDFP_SIDE_MAX + 1.0f;
	CHECK(!pdfp_link_valid(&link, 0, 3), "past the largest");
	link = good_link(PDFP_LINK_PAGE);
	link.top = NAN;
	CHECK(!pdfp_link_valid(&link, 0, 3), "not a number");
	link = good_link(3);
	CHECK(!pdfp_link_valid(&link, 0, 3), "unknown kind");

	memset(&character, 0, sizeof(character));
	character.character = 0x3042;
	character.line_end = 1;
	character.left = 1.0f;
	character.top = 2.0f;
	character.right = 3.0f;
	character.bottom = 4.0f;
	pdfp_character_encode(bytes, &character);
	pdfp_character_decode(bytes, &read);
	CHECK(memcmp(&character, &read, sizeof(character)) == 0, "character round trip");
	CHECK(pdfp_character_valid(&read), "character");
	bytes[2] |= 0x40;
	pdfp_character_decode(bytes, &read);
	CHECK(!pdfp_character_valid(&read), "a spare bit");
	read = character;
	read.character = 0;
	CHECK(!pdfp_character_valid(&read), "code 0");
	read.character = 0xd800;
	CHECK(!pdfp_character_valid(&read), "surrogate");
	read.character = 0x110000;
	CHECK(!pdfp_character_valid(&read), "past the last code");
	read = character;
	read.left = 5.0f;
	CHECK(!pdfp_character_valid(&read), "inside out");
	read = character;
	read.bottom = NAN;
	CHECK(!pdfp_character_valid(&read), "character box not a number");
	read = character;
	read.right = read.left;
	CHECK(pdfp_character_valid(&read), "an empty box is a character's");
}

/* The fake reader: reads a whole message's header, payload and file from fd 0. */
static int
read_all(int fd, void *bytes, size_t length)
{
	unsigned char *at = bytes;
	ssize_t got;
	size_t done;

	for (done = 0; done < length; done += (size_t)got) {
		got = read(fd, at + done, length - done);
		if (got <= 0)
			return -1;
	}
	return 0;
}

static void
write_all(const void *bytes, size_t length)
{
	const unsigned char *at = bytes;
	ssize_t wrote;
	size_t done;

	for (done = 0; done < length; done += (size_t)wrote) {
		wrote = write(1, at + done, length - done);
		if (wrote <= 0)
			_exit(5);
	}
}

static void
answer(struct pdfp_message *reply, const void *payload)
{
	unsigned char header[PDFP_HEADER_SIZE];

	pdfp_encode(reply, header);
	write_all(header, sizeof(header));
	write_all(payload, pdfp_payload_length(reply));
}

static void
fake_links(const char *how, const struct pdfp_message *request)
{
	static unsigned char payload[4 * PDFP_LINK_ENTRY + 64];
	struct pdfp_message reply;
	struct pdfp_link link;
	const char *uri;

	if (strcmp(how, "fake-die") == 0)
		_exit(0);
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_LINKS_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.count = 1;
	link = good_link(PDFP_LINK_URI);
	link.value = 0;
	uri = "http://a/b";
	if (strcmp(how, "fake-rect") == 0)
		link.left = 30000.0f;
	if (strcmp(how, "fake-uri") == 0)
		uri = "http://a\nb";
	link.length = (uint32_t)strlen(uri);
	reply.uris_length = link.length;
	if (strcmp(how, "fake-overlap") == 0) {
		reply.count = 2;
		pdfp_link_encode(payload + PDFP_LINK_ENTRY, &link);
	}
	pdfp_link_encode(payload, &link);
	memcpy(payload + reply.count * PDFP_LINK_ENTRY, uri, link.length);
	answer(&reply, payload);
}

static void
fake_text(const struct pdfp_message *request)
{
	unsigned char payload[PDFP_CHARACTER_ENTRY];
	struct pdfp_message reply;
	struct pdfp_character character;

	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_TEXT_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.count = 1;
	memset(&character, 0, sizeof(character));
	character.character = 0xd800;
	character.right = 1.0f;
	character.bottom = 1.0f;
	pdfp_character_encode(payload, &character);
	answer(&reply, payload);
}

static int
fake_reader(const char *how)
{
	static uint32_t tile[PDFP_TILE_WIDTH_MAX * PDFP_TILE_HEIGHT_MAX];
	static unsigned char sizes[PDFP_SIZES_MAX * PDFP_SIZES_ENTRY];
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char byte;
	uint64_t left;
	size_t pixels;
	size_t index;
	uint32_t page;

	if (read_all(0, header, sizeof(header)) != 0 || pdfp_decode_request(header, &request) != 0)
		return 5;
	for (left = request.password_length + request.file_length; left > 0; left--) {
		if (read_all(0, &byte, 1) != 0)
			return 5;
	}
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_OPENED;
	reply.sequence = request.sequence;
	reply.page_count = FAKE_PAGES;
	answer(&reply, NULL);
	for (;;) {
		if (read_all(0, header, sizeof(header)) != 0)
			return 0;
		if (pdfp_decode_request(header, &request) != 0)
			return 5;
		memset(&reply, 0, sizeof(reply));
		reply.sequence = request.sequence;
		switch (request.kind) {
		case PDFP_SIZES:
			reply.kind = PDFP_SIZES_REPLY;
			reply.first = request.first;
			reply.count = request.count;
			for (page = 0; page < request.count; page++)
				pdfp_size_encode(sizes + page * PDFP_SIZES_ENTRY, 612.0f, 792.0f);
			answer(&reply, sizes);
			break;
		case PDFP_TILE:
			if (request.page == 1 || request.page == 2)
				_exit(3);
			pixels = (size_t)request.width * request.height;
			for (index = 0; index < pixels; index++)
				tile[index] = 0xffff0000U;
			if (pwrite(PDFP_FD_SLOTS, tile, pixels * 4, (off_t)request.slot * (off_t)PDFP_SLOT_BYTES) != (ssize_t)(pixels * 4))
				return 5;
			reply.kind = PDFP_TILE_REPLY;
			reply.page = request.page;
			reply.slot = request.slot;
			answer(&reply, NULL);
			break;
		case PDFP_LINKS:
			fake_links(how, &request);
			break;
		case PDFP_TEXT:
			fake_text(&request);
			break;
		default:
			return 5;
		}
	}
}

/* The client's side. */
struct seen {
	int state;
	int failed;
};

static void
on_wake(void *context)
{
	(void)context;
}

static void
release_all(struct wb_pdf_answer *answers, unsigned count)
{
	unsigned index;

	for (index = 0; index < count; index++)
		wb_pdf_answer_release(&answers[index]);
}

/* Takes answers until wanted of them are not states, keeping the states' news; 0 when they did not come in time. */
static int
collect(struct wb_pdf_client *client, struct seen *seen, struct wb_pdf_answer *answers, unsigned wanted)
{
	struct wb_pdf_answer got;
	unsigned count = 0;
	unsigned turns;

	for (turns = 0; turns < 3000 && count < wanted; turns++) {
		if (!wb_pdf_client_take(client, &got)) {
			pause_ms(5);
			continue;
		}
		if (got.kind == WB_PDF_ANSWER_STATE) {
			seen->state = got.state;
			if (got.state == WB_PDF_STATE_FAILED)
				seen->failed = 1;
			continue;
		}
		answers[count++] = got;
	}
	return count == wanted;
}

static struct wb_pdf_client *
client_open(const char *helper, const char *path, struct seen *seen)
{
	struct wb_pdf_client *client;
	struct wb_pdf_limits limits;
	struct wb_pdf_answer got;
	struct wb_buffer body;
	static int owner;
	unsigned turns;
	int error;

	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);
	wb_buffer_init(&body);
	error = wb_file_read(path, &body);
	if (error != 0) {
		printf("read %s %d\n", path, error);
		exit(2);
	}
	error = wb_pdf_client_create(&body, &owner, on_wake, NULL, &client);
	if (error != 0) {
		printf("create %d\n", error);
		exit(2);
	}
	wb_pdf_client_set_visible(client, 1);
	memset(seen, 0, sizeof(*seen));
	for (turns = 0; turns < 3000 && seen->state == 0; turns++) {
		if (wb_pdf_client_take(client, &got) && got.kind == WB_PDF_ANSWER_STATE)
			seen->state = got.state;
		else
			pause_ms(5);
	}
	CHECK(seen->state == WB_PDF_STATE_OPEN, "open %d", seen->state);
	return client;
}

static int
near(double value, double expected)
{
	return fabs(value - expected) < 0.01;
}

static void
test_real(const char *helper, const char *path)
{
	static const char *words = "HelloWorld";
	struct wb_pdf_answer answers[4];
	struct wb_pdf_client *client;
	const struct wb_pdf_answer *links = NULL;
	const struct wb_pdf_answer *text = NULL;
	const struct wb_pdf_link *link;
	const struct wb_pdf_character *character;
	struct wb_pdf_tile tile;
	struct seen seen;
	unsigned index;

	client = client_open(helper, path, &seen);

	/* Links, text, sizes and a tile asked together. */
	memset(&tile, 0, sizeof(tile));
	tile.scale = 0.5f;
	tile.width = 64;
	tile.height = 64;
	CHECK(wb_pdf_client_ask_sizes(client, 0, 2) == 0, "ask sizes");
	CHECK(wb_pdf_client_ask_links(client, 0) == 0, "ask links");
	CHECK(wb_pdf_client_ask_text(client, 0) == 0, "ask text");
	CHECK(wb_pdf_client_ask_tile(client, &tile) == 0, "ask tile");
	CHECK(collect(client, &seen, answers, 4), "answers");
	for (index = 0; index < 4; index++) {
		if (answers[index].kind == WB_PDF_ANSWER_LINKS)
			links = &answers[index];
		if (answers[index].kind == WB_PDF_ANSWER_TEXT)
			text = &answers[index];
		if (answers[index].kind == WB_PDF_ANSWER_TILE)
			CHECK(answers[index].drawn, "tile drawn");
	}
	CHECK(links != NULL && text != NULL, "links and text answered");
	if (links != NULL) {
		CHECK(links->read == 1 && links->page == 0 && links->count == 2, "links read %d count %u", links->read, links->count);
		if (links->count == 2) {
			link = &links->links[0];
			CHECK(link->uri != NULL && strcmp(link->uri, "http://example.com/x") == 0, "uri %s", link->uri);
			CHECK(near(link->left, 100) && near(link->top, 72) && near(link->right, 200) && near(link->bottom, 92),
			      "uri box %f %f %f %f", link->left, link->top, link->right, link->bottom);
			link = &links->links[1];
			CHECK(link->uri == NULL && link->page == 1 && near(link->page_top, 192), "page %u top %f", link->page, link->page_top);
			CHECK(near(link->left, 100) && near(link->top, 172) && near(link->right, 200) && near(link->bottom, 192),
			      "page box %f %f %f %f", link->left, link->top, link->right, link->bottom);
		}
	}
	if (text != NULL) {
		CHECK(text->read == 1 && text->count == 10, "text read %d count %u", text->read, text->count);
		for (index = 0; index < text->count && index < 10; index++) {
			character = &text->characters[index];
			CHECK(character->character == (uint32_t)words[index], "character %u is %u", index, character->character);
			CHECK(character->line_end == (index == 4 || index == 9), "line end at %u", index);
			CHECK(character->left < character->right && character->top < character->bottom, "box %u", index);
		}
		if (text->count == 10) {
			/* 12 point letters on the baselines 700 and 680 of a page 792 high: 92 and 112 down. */
			character = &text->characters[0];
			CHECK(character->left > 99 && character->left < 101, "first left %f", character->left);
			CHECK(character->top > 75 && character->top < 92 && character->bottom >= 92 && character->bottom < 100,
			      "first height %f %f", character->top, character->bottom);
			character = &text->characters[5];
			CHECK(character->top > 95 && character->top < 112 && character->bottom >= 112 && character->bottom < 120,
			      "second line %f %f", character->top, character->bottom);
		}
	}
	release_all(answers, 4);

	/* A page with nothing, and a page that is not there. */
	CHECK(wb_pdf_client_ask_links(client, 1) == 0 && wb_pdf_client_ask_text(client, 1) == 0, "ask page 2");
	CHECK(collect(client, &seen, answers, 2), "page 2 answers");
	for (index = 0; index < 2; index++) {
		CHECK(answers[index].read == 1 && answers[index].count == 0 && answers[index].page == 1, "empty page");
		CHECK(answers[index].links == NULL && answers[index].characters == NULL, "no arrays");
	}
	release_all(answers, 2);
	CHECK(wb_pdf_client_ask_links(client, 5) == 0 && wb_pdf_client_ask_text(client, 5) == 0, "ask page 6");
	CHECK(collect(client, &seen, answers, 2), "page 6 answers");
	for (index = 0; index < 2; index++)
		CHECK(answers[index].read == 0 && answers[index].count == 0, "no such page");
	release_all(answers, 2);
	CHECK(wb_pdf_client_ask_links(client, PDFP_PAGES_MAX) != 0, "a page no document has");
	CHECK(!seen.failed && seen.state == WB_PDF_STATE_OPEN, "still open");
	wb_pdf_client_detach(&client);
}

/* A tile of a page, asked and waited for; whether it was drawn red. */
static int
tile_of(struct wb_pdf_client *client, struct seen *seen, uint32_t page, int *drawn)
{
	struct wb_pdf_answer answer;
	struct wb_pdf_tile tile;
	int red = 0;

	memset(&tile, 0, sizeof(tile));
	tile.page = page;
	tile.scale = 0.5f;
	tile.width = 8;
	tile.height = 8;
	*drawn = 0;
	if (wb_pdf_client_ask_tile(client, &tile) != 0 || !collect(client, seen, &answer, 1))
		return 0;
	*drawn = answer.drawn;
	if (answer.drawn && answer.pixels != NULL && answer.pixels[0] == 0xffff0000U)
		red = 1;
	wb_pdf_answer_release(&answer);
	return red;
}

static void
test_fake(const char *directory, const char *path, const char *how)
{
	static char helper[1024];
	struct wb_pdf_statistics before;
	struct wb_pdf_statistics after;
	struct wb_pdf_answer answers[2];
	struct wb_pdf_client *client;
	struct wb_pdf_tile tile;
	struct seen seen;
	int drawn;

	snprintf(helper, sizeof(helper), "%s/%s", directory, how);
	client = client_open(helper, path, &seen);

	/* The questions that the reader fails at, with a tile beside them. */
	memset(&tile, 0, sizeof(tile));
	tile.scale = 0.5f;
	tile.width = 8;
	tile.height = 8;
	if (strcmp(how, "fake-die") == 0)
		CHECK(wb_pdf_client_ask_tile(client, &tile) == 0, "%s ask tile", how);
	if (strcmp(how, "fake-text") == 0)
		CHECK(wb_pdf_client_ask_text(client, 0) == 0, "%s ask text", how);
	else
		CHECK(wb_pdf_client_ask_links(client, 0) == 0, "%s ask links", how);
	if (strcmp(how, "fake-die") == 0) {
		CHECK(collect(client, &seen, answers, 2), "%s answers", how);
		CHECK(answers[0].kind == WB_PDF_ANSWER_TILE && answers[0].drawn, "%s tile beside", how);
		CHECK(answers[1].kind == WB_PDF_ANSWER_LINKS && answers[1].read == 0 && answers[1].count == 0, "%s links", how);
		release_all(answers, 2);
	} else {
		CHECK(collect(client, &seen, answers, 1), "%s answer", how);
		CHECK(answers[0].read == 0 && answers[0].count == 0, "%s not read", how);
		release_all(answers, 1);
	}

	/* The page is still drawn. */
	CHECK(tile_of(client, &seen, 0, &drawn) && drawn, "%s draws after", how);

	/* Asked again, the answer comes at once and no reader is asked. */
	wb_pdf_client_statistics(&before);
	CHECK(wb_pdf_client_ask_links(client, 0) == 0 && wb_pdf_client_ask_text(client, 3) == 0, "%s ask again", how);
	CHECK(collect(client, &seen, answers, 2), "%s again", how);
	CHECK(answers[0].read == 0 && answers[1].read == 0, "%s again not read", how);
	release_all(answers, 2);
	wb_pdf_client_statistics(&after);
	CHECK(after.spawns == before.spawns, "%s spawns %lu %lu", how, before.spawns, after.spawns);

	/* The failure was not counted as a restart: two tiles that end the reader still leave the document open. */
	(void)tile_of(client, &seen, 1, &drawn);
	CHECK(!drawn, "%s page 2 not drawn", how);
	(void)tile_of(client, &seen, 2, &drawn);
	CHECK(!drawn, "%s page 3 not drawn", how);
	CHECK(tile_of(client, &seen, 3, &drawn) && drawn, "%s draws after two restarts", how);
	CHECK(!seen.failed && seen.state == WB_PDF_STATE_OPEN, "%s still open", how);
	wb_pdf_client_detach(&client);
}

int
main(
	int argc,
	char **argv)
{
	static const char *const fakes[] = { "fake-die", "fake-rect", "fake-uri", "fake-overlap", "fake-text" };
	const char *name;
	unsigned index;

	name = strrchr(argv[0], '/');
	name = name != NULL ? name + 1 : argv[0];
	if (strncmp(name, "fake-", 5) == 0)
		return fake_reader(name);
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2 || browser_threads_set(shell_threads()) != 0)
		return 2;
	if (strcmp(argv[1], "protocol") == 0) {
		test_messages();
		test_entries();
	} else if (strcmp(argv[1], "real") == 0 && argc == 4) {
		test_real(argv[2], argv[3]);
	} else if (strcmp(argv[1], "fake") == 0 && argc == 4) {
		for (index = 0; index < sizeof(fakes) / sizeof(fakes[0]); index++)
			test_fake(argv[2], argv[3], fakes[index]);
	} else {
		return 2;
	}
	while (wb_pdf_client_collect() != 0)
		pause_ms(5);
	printf("%s: %lu checks, %d failed\n", argv[1], checks, failures);
	return failures != 0;
}
