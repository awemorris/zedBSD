/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversation of the PDF helper (protocol.h): one document, opened
 * once from the bytes that follow the first request, then the sizes of its
 * pages, tiles of them, their links and text, the document's outline and
 * the picture at a point of a page.  The process holds nothing of the
 * program that started it and computes only: every request is checked, and
 * a request that is not as the protocol says ends it.
 *
 * The bytes of the document are read straight into one allocation of
 * their length, which libpdf takes over.  The display lists of the last
 * pages drawn are kept (SERVE_PAGES_MAX of them, SERVE_LISTS_MAX bytes,
 * a single larger one excepted), so that the tiles of a page are drawn
 * from one reading of it.
 */

#include "userland/desktop/pdfhelper/serve.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <math.h>
#include <pdf.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* The display lists kept: their number, and the bytes of all of them. */
#define SERVE_PAGES_MAX		8U
#define SERVE_LISTS_MAX		((uint64_t)64 * 1024 * 1024)

/*
 * The bytes one item of a display list is counted as, besides its path and
 * its picture: the item and the bounds and start the library keeps behind
 * it are about 216 bytes (its arrays, which grow by doubling, may hold up
 * to twice that; the limit of memory is what holds in the end).
 */
#define SERVE_ITEM_BYTES	256U

/* A step that leaves the conversation going; any other value is the exit status. */
#define SERVE_GO_ON		(-1)

/* A page's display list kept for its next tile; list is NULL for a free entry. */
struct serve_page {
	struct pdf_display_list *list;
	uint32_t page;
	uint64_t bytes;
	uint64_t used;		/* the clock when it was last wanted */
};

/*
 * The state of one conversation: its pipes, the one document, the lists
 * kept and the buffers a request is answered from.  It lives from
 * pdfh_serve()'s start to its end.
 */
struct serve {
	int request_fd;
	int reply_fd;
	int slot_fd;
	struct pdf_document *document;
	uint32_t page_count;
	struct serve_page pages[SERVE_PAGES_MAX];
	uint64_t clock;
	uint32_t *tile;		/* one slot's worth, made at the first tile */
	unsigned flags;		/* the flags of the list the last tile was drawn from */
	unsigned char sizes[PDFP_SIZES_MAX * PDFP_SIZES_ENTRY];
};

/* Forward declarations. */
static int serve_open(struct serve *serve);
static int serve_opened(struct serve *serve, const struct pdfp_message *request, uint32_t status);
static int serve_request(struct serve *serve);
static int serve_ended(int ended);
static int serve_sizes(struct serve *serve, const struct pdfp_message *request);
static float serve_side(double side);
static int serve_tile(struct serve *serve, const struct pdfp_message *request);
static int serve_draw(struct serve *serve, const struct pdfp_message *request);
static int serve_blank(uint32_t *tile, size_t count);
static int serve_links(struct serve *serve, const struct pdfp_message *request);
static int serve_links_payload(const struct serve *serve, const struct pdf_page_links *links, unsigned char **payload, uint32_t *count, uint32_t *uris_length);
static int serve_text(struct serve *serve, const struct pdfp_message *request);
static int serve_text_payload(const struct pdf_page_text *text, unsigned char **payload, uint32_t *count);
static int serve_outline(struct serve *serve, const struct pdfp_message *request);
static int serve_outline_payload(const struct serve *serve, const struct pdf_document_outline *outline, unsigned char **payload, uint32_t *count, uint32_t *titles_length);
static size_t serve_title_length(const char *title);
static int serve_image(struct serve *serve, const struct pdfp_message *request);
static float serve_coordinate(double coordinate);
static float serve_place(double place);
static int serve_page_list(struct serve *serve, uint32_t page, struct pdf_display_list **list);
static struct serve_page *serve_oldest(struct serve *serve, const struct serve_page *except);
static void serve_trim(struct serve *serve, const struct serve_page *keep);
static void serve_drop(struct serve_page *entry);
static void serve_drop_others(struct serve *serve, uint32_t page);
static uint64_t serve_list_bytes(const struct pdf_display_list *list);
static uint32_t serve_status(int error);
static int serve_answer(struct serve *serve, const struct pdfp_message *message, const unsigned char *payload);
static int serve_read(int descriptor, void *bytes, size_t length);
static int serve_write(int descriptor, const unsigned char *bytes, size_t length);
static int serve_write_at(int descriptor, const unsigned char *bytes, size_t length, off_t offset);
static void serve_wipe(void *bytes, size_t length);

/*
 * Answers the requests of one conversation until they end.
 */
int
pdfh_serve(
	int request_fd,
	int reply_fd,
	int slot_fd)
{
	struct serve *serve;
	unsigned index;
	int status;

	/* The state, zeroed: no document and no list yet. */
	serve = calloc(1, sizeof(*serve));
	if (serve == NULL)
		return PDFP_EXIT_IO;
	serve->request_fd = request_fd;
	serve->reply_fd = reply_fd;
	serve->slot_fd = slot_fd;

	/* The document first, then the requests about it. */
	status = serve_open(serve);
	while (status == SERVE_GO_ON)
		status = serve_request(serve);

	/* Frees each list, the document and the buffers. */
	for (index = 0; index < SERVE_PAGES_MAX; index++)
		serve_drop(&serve->pages[index]);
	if (serve->document != NULL)
		pdf_document_close(serve->document);
	free(serve->tile);
	free(serve);

	/* Reports how the conversation ended. */
	return status;
}

/* Reads the OPEN request and the document's bytes, opens it and answers. */
static int
serve_open(
	struct serve *serve)
{
	unsigned char header[PDFP_HEADER_SIZE];
	char password[PDFP_PASSWORD_MAX + 1U];
	struct pdfp_message request;
	void *bytes;
	size_t length;
	size_t count;
	int ended;
	int error;
	int fits;
	int status;
	uint32_t opened;

	/* The first request's header; the requests may end before it. */
	ended = serve_read(serve->request_fd, header, sizeof(header));
	if (ended != 0) {
		status = serve_ended(ended);
		return status;
	}

	/* It opens the document, or it is not of this conversation. */
	error = pdfp_decode_request(header, &request);
	if (error != 0 || request.kind != PDFP_OPEN)
		return PDFP_EXIT_BAD_REQUEST;

	/* The password, ended by a NUL. */
	memset(password, 0, sizeof(password));
	ended = serve_read(serve->request_fd, password, request.password_length);
	if (ended != 0) {
		serve_wipe(password, sizeof(password));
		status = serve_ended(ended);
		return status;
	}

	/* A document too large is told so before any of its bytes is read. */
	fits = pdfp_file_fits(request.file_length);
	if (!fits) {
		serve_wipe(password, sizeof(password));
		status = serve_opened(serve, &request, PDFP_NOMEM);
		return status;
	}

	/* One allocation of the document's length (none for an empty one). */
	length = (size_t)request.file_length;
	bytes = NULL;
	if (length != 0U) {
		bytes = malloc(length);
		if (bytes == NULL) {
			serve_wipe(password, sizeof(password));
			status = serve_opened(serve, &request, PDFP_NOMEM);
			return status;
		}
	}

	/* Exactly the document's bytes; what follows them is the next request. */
	ended = serve_read(serve->request_fd, bytes, length);
	if (ended != 0) {
		free(bytes);
		serve_wipe(password, sizeof(password));
		status = serve_ended(ended);
		return status;
	}

	/* The library takes the bytes over, whatever it says. */
	error = pdf_document_open_owned(bytes, length, password, &serve->document);
	serve_wipe(password, sizeof(password));

	/* A document that did not open ends the conversation after it is told. */
	if (error != 0) {
		opened = serve_status(error);
		status = serve_opened(serve, &request, opened);
		return status;
	}

	/* The pages it has (the reader allows no more than the protocol does). */
	count = pdf_document_page_count(serve->document);
	serve->page_count = (uint32_t)count;

	/* Succeeded: the conversation goes on. */
	status = serve_opened(serve, &request, PDFP_OK);
	return status;
}

/* Answers OPENED; the conversation goes on after PDFP_OK and ends after any other status. */
static int
serve_opened(
	struct serve *serve,
	const struct pdfp_message *request,
	uint32_t status)
{
	struct pdfp_message reply;
	int error;

	/* The answer. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_OPENED;
	reply.sequence = request->sequence;
	reply.status = status;
	if (status == PDFP_OK)
		reply.page_count = serve->page_count;

	/* Sends it. */
	error = serve_answer(serve, &reply, NULL);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* A document that did not open has nothing more to be asked. */
	if (status != PDFP_OK)
		return PDFP_EXIT_OK;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/* Reads one request about the document and answers it. */
static int
serve_request(
	struct serve *serve)
{
	unsigned char header[PDFP_HEADER_SIZE];
	struct pdfp_message request;
	int ended;
	int error;
	int status;

	/* The requests end here when the program closes its end. */
	ended = serve_read(serve->request_fd, header, sizeof(header));
	if (ended != 0) {
		status = serve_ended(ended);
		return status;
	}

	/* A request of the protocol. */
	error = pdfp_decode_request(header, &request);
	if (error != 0)
		return PDFP_EXIT_BAD_REQUEST;

	/* Carries it out; the document is opened once only. */
	switch (request.kind) {
	case PDFP_SIZES:
		status = serve_sizes(serve, &request);
		break;
	case PDFP_TILE:
		status = serve_tile(serve, &request);
		break;
	case PDFP_LINKS:
		status = serve_links(serve, &request);
		break;
	case PDFP_TEXT:
		status = serve_text(serve, &request);
		break;
	case PDFP_OUTLINE:
		status = serve_outline(serve, &request);
		break;
	case PDFP_IMAGE:
		status = serve_image(serve, &request);
		break;
	default:
		status = PDFP_EXIT_BAD_REQUEST;
		break;
	}

	/* Reports whether the conversation goes on. */
	return status;
}

/* The exit status for a read that did not get its bytes: the end of the requests, or a failed pipe. */
static int
serve_ended(
	int ended)
{
	/* The program closed its end; nothing failed. */
	if (ended > 0)
		return PDFP_EXIT_OK;
	return PDFP_EXIT_IO;
}

/* Answers the sizes of the pages asked for. */
static int
serve_sizes(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	struct pdf_page_box box;
	uint64_t end;
	uint32_t index;
	float width;
	float height;
	int error;

	/* The pages named are the document's. */
	end = (uint64_t)request->first + (uint64_t)request->count;
	if (end > (uint64_t)serve->page_count)
		return PDFP_EXIT_BAD_REQUEST;

	/* Each page's size; 0 by 0 for a page whose box cannot be read. */
	for (index = 0; index < request->count; index++) {
		width = 0.0f;
		height = 0.0f;
		error = pdf_document_page_box(serve->document, (size_t)request->first + index, &box);
		if (error == 0) {
			width = serve_side(box.width);
			height = serve_side(box.height);
		}
		pdfp_size_encode(serve->sizes + (size_t)index * PDFP_SIZES_ENTRY, width, height);
	}

	/* The answer. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_SIZES_REPLY;
	reply.sequence = request->sequence;
	reply.first = request->first;
	reply.count = request->count;
	error = serve_answer(serve, &reply, serve->sizes);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/* A page's side as a float; 0 for a value no page can have. */
static float
serve_side(
	double side)
{
	/* Written so that a value that is not a number fails too. */
	if (!(side >= 0.0 && side <= 1e9))
		return 0.0f;
	return (float)side;
}

/* Draws the tile asked for into its slot and answers. */
static int
serve_tile(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	size_t pixels;
	off_t offset;
	int error;
	int failed;

	/* The page is the document's. */
	if (request->page >= serve->page_count)
		return PDFP_EXIT_BAD_REQUEST;

	/* Draws it; with no memory, the other pages' lists are let go and it is tried once more. */
	error = serve_draw(serve, request);
	if (error == ENOMEM) {
		serve_drop_others(serve, request->page);
		error = serve_draw(serve, request);
	}

	/* The answer, without flags or pixels for a tile that could not be drawn. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_TILE_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.slot = request->slot;
	reply.status = serve_status(error);

	/* A tile all white is told so and not written. */
	pixels = (size_t)request->width * (size_t)request->height;
	if (error == 0) {
		reply.flags = serve->flags & PDFP_TILE_FLAGS_KNOWN;
		reply.blank = (uint32_t)serve_blank(serve->tile, pixels);
	}

	/* The pixels into the slot. */
	if (error == 0 && !reply.blank) {
		offset = (off_t)request->slot * (off_t)PDFP_SLOT_BYTES;
		failed = serve_write_at(serve->slot_fd, (const unsigned char *)serve->tile, pixels * sizeof(*serve->tile), offset);
		if (failed != 0)
			return PDFP_EXIT_IO;
	}

	/* Sends the answer. */
	error = serve_answer(serve, &reply, NULL);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/* Draws the tile into the buffer, on white; 0 or an errno value. */
static int
serve_draw(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdf_display_list *list;
	size_t pixels;
	size_t index;
	int error;

	/* The page's list. */
	error = serve_page_list(serve, request->page, &list);
	if (error != 0)
		return error;

	/* The buffer, made at the first tile. */
	if (serve->tile == NULL) {
		serve->tile = malloc(PDFP_SLOT_BYTES);
		if (serve->tile == NULL)
			return ENOMEM;
	}

	/* White, as paper is, where the page draws nothing. */
	pixels = (size_t)request->width * (size_t)request->height;
	for (index = 0; index < pixels; index++)
		serve->tile[index] = 0xffffffffU;

	/* The page's content, moved so that the tile's corner is at the buffer's. */
	error = pdf_display_list_rasterize(list, serve->tile, request->width, request->width, request->height,
					   (double)request->scale, -(double)request->x, -(double)request->y);
	if (error != 0)
		return error;

	/* Succeeded: the buffer holds the tile. */
	serve->flags = list->flags;
	return 0;
}

/* Makes every pixel opaque and reports whether all of them are white. */
static int
serve_blank(
	uint32_t *tile,
	size_t count)
{
	size_t index;
	int blank;

	/* Each pixel. */
	blank = 1;
	for (index = 0; index < count; index++) {
		tile[index] |= 0xff000000U;
		if (tile[index] != 0xffffffffU)
			blank = 0;
	}

	/* Reports whether the tile is all white. */
	return blank;
}

/* Answers the links of a page. */
static int
serve_links(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	struct pdf_page_links *links;
	unsigned char *payload;
	int error;

	/* The page is the document's. */
	if (request->page >= serve->page_count)
		return PDFP_EXIT_BAD_REQUEST;

	/* Reads the links; with no memory, the other pages' lists are let go and it is tried once more. */
	links = NULL;
	error = pdf_page_links_open(serve->document, (size_t)request->page, &links);
	if (error == ENOMEM) {
		serve_drop_others(serve, request->page);
		error = pdf_page_links_open(serve->document, (size_t)request->page, &links);
	}

	/* The entries and URIs, without any for a page that could not be read. */
	memset(&reply, 0, sizeof(reply));
	payload = NULL;
	if (error == 0)
		error = serve_links_payload(serve, links, &payload, &reply.count, &reply.uris_length);
	pdf_page_links_close(links);

	/* The answer. */
	reply.kind = PDFP_LINKS_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.status = serve_status(error);
	error = serve_answer(serve, &reply, payload);
	free(payload);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/*
 * Makes a LINKS answer's payload: the entries, then the URIs.  A link past
 * what one answer holds is left out, and so is one the program would refuse.
 * 0 or ENOMEM; count and uris_length are 0 on a failure.
 */
static int
serve_links_payload(
	const struct serve *serve,
	const struct pdf_page_links *links,
	unsigned char **payload,
	uint32_t *count,
	uint32_t *uris_length)
{
	const struct pdf_link *link;
	struct pdfp_link entry;
	unsigned char *bytes;
	size_t total;
	size_t uris;
	size_t wanted;
	size_t length;
	size_t at;
	uint32_t made;
	uint32_t used;
	int valid;

	/* Nothing yet, and a page without links has no payload. */
	*payload = NULL;
	*count = 0U;
	*uris_length = 0U;
	total = links->count;
	if (total > PDFP_LINKS_MAX)
		total = PDFP_LINKS_MAX;
	if (total == 0U)
		return 0;

	/* Room for every entry and for as many of the URIs as one answer holds. */
	wanted = 0U;
	for (at = 0U; at < total; at++) {
		if (links->links[at].kind == PDF_LINK_URI)
			wanted += strlen(links->links[at].uri);
	}

	if (wanted > PDFP_URIS_MAX)
		wanted = PDFP_URIS_MAX;
	bytes = malloc(total * PDFP_LINK_ENTRY + wanted);
	if (bytes == NULL)
		return ENOMEM;

	/* The URIs go after the room of every entry, and are moved up once the entries are counted. */
	uris = total * PDFP_LINK_ENTRY;
	made = 0U;
	used = 0U;
	for (at = 0U; at < total; at++) {
		link = &links->links[at];
		memset(&entry, 0, sizeof(entry));
		entry.left = serve_coordinate(link->left);
		entry.top = serve_coordinate(link->top);
		entry.right = serve_coordinate(link->right);
		entry.bottom = serve_coordinate(link->bottom);

		/* What the link goes to. */
		length = 0U;
		if (link->kind == PDF_LINK_URI) {
			length = strlen(link->uri);
			if (length > wanted - used)
				break;
			entry.kind = PDFP_LINK_URI;
			entry.value = used;
			entry.length = (uint32_t)length;
		} else {
			entry.kind = PDFP_LINK_PAGE;
			entry.value = (uint32_t)link->page;
			entry.page_top = -1.0f;
			if (link->page_top >= 0.0)
				entry.page_top = serve_coordinate(link->page_top);
		}

		/* One the program would refuse is not sent. */
		valid = pdfp_link_valid(&entry, used + (uint32_t)length, serve->page_count);
		if (!valid)
			continue;
		if (link->kind == PDF_LINK_URI)
			memcpy(bytes + uris + used, link->uri, length);
		used += (uint32_t)length;
		pdfp_link_encode(bytes + (size_t)made * PDFP_LINK_ENTRY, &entry);
		made++;
	}

	/* The URIs right after the last entry. */
	memmove(bytes + (size_t)made * PDFP_LINK_ENTRY, bytes + uris, used);

	/* Succeeded: the payload is the caller's to free. */
	*payload = bytes;
	*count = made;
	*uris_length = used;
	return 0;
}

/* Answers the text of a page. */
static int
serve_text(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	struct pdf_page_text *text;
	unsigned char *payload;
	int error;

	/* The page is the document's. */
	if (request->page >= serve->page_count)
		return PDFP_EXIT_BAD_REQUEST;

	/* Reads the text; with no memory, the other pages' lists are let go and it is tried once more. */
	text = NULL;
	error = pdf_page_text_open(serve->document, (size_t)request->page, &text);
	if (error == ENOMEM) {
		serve_drop_others(serve, request->page);
		error = pdf_page_text_open(serve->document, (size_t)request->page, &text);
	}

	/* The entries, without any for a page that could not be read. */
	memset(&reply, 0, sizeof(reply));
	payload = NULL;
	if (error == 0)
		error = serve_text_payload(text, &payload, &reply.count);
	pdf_page_text_close(text);

	/* The answer. */
	reply.kind = PDFP_TEXT_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.status = serve_status(error);
	error = serve_answer(serve, &reply, payload);
	free(payload);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/*
 * Makes a TEXT answer's payload: each character's code and the box of its
 * four corners.  Characters past what one answer holds are cut off, the last
 * one kept marked as ending its line.  0 or ENOMEM; count is 0 on a failure.
 */
static int
serve_text_payload(
	const struct pdf_page_text *text,
	unsigned char **payload,
	uint32_t *count)
{
	const struct pdf_text_character *character;
	struct pdfp_character entry;
	unsigned char *bytes;
	size_t total;
	size_t at;
	size_t corner;
	float across;
	float down;

	/* Nothing yet, and a page without text has no payload. */
	*payload = NULL;
	*count = 0U;
	total = text->count;
	if (total > PDFP_CHARACTERS_MAX)
		total = PDFP_CHARACTERS_MAX;
	if (total == 0U)
		return 0;
	bytes = malloc(total * PDFP_CHARACTER_ENTRY);
	if (bytes == NULL)
		return ENOMEM;

	/* Each character, its corners' extremes. */
	for (at = 0U; at < total; at++) {
		character = &text->characters[at];
		memset(&entry, 0, sizeof(entry));
		entry.left = serve_coordinate(character->quad[0]);
		entry.right = entry.left;
		entry.top = serve_coordinate(character->quad[1]);
		entry.bottom = entry.top;
		for (corner = 1U; corner < 4U; corner++) {
			across = serve_coordinate(character->quad[2U * corner]);
			down = serve_coordinate(character->quad[2U * corner + 1U]);
			if (across < entry.left)
				entry.left = across;
			if (across > entry.right)
				entry.right = across;
			if (down < entry.top)
				entry.top = down;
			if (down > entry.bottom)
				entry.bottom = down;
		}

		/* A code no text has is shown as the replacement character. */
		entry.character = character->character;
		if (entry.character == 0U ||
		    entry.character > 0x10ffffU ||
		    (entry.character >= 0xd800U && entry.character <= 0xdfffU))
			entry.character = 0xfffdU;

		/* The line's end, also where the text is cut off. */
		if ((character->flags & PDF_TEXT_LINE_END) != 0U)
			entry.line_end = 1U;
		if (at + 1U == total && total < text->count)
			entry.line_end = 1U;
		pdfp_character_encode(bytes + at * PDFP_CHARACTER_ENTRY, &entry);
	}

	/* Succeeded: the payload is the caller's to free. */
	*payload = bytes;
	*count = (uint32_t)total;
	return 0;
}

/* Answers the document's outline and how it asks to be shown. */
static int
serve_outline(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	struct pdf_document_outline *outline;
	unsigned char *payload;
	unsigned index;
	unsigned mode;
	int error;

	/* Reads the outline; with no memory, every page's list is let go and it is tried once more. */
	outline = NULL;
	error = pdf_document_outline_open(serve->document, &outline);
	if (error == ENOMEM) {
		for (index = 0; index < SERVE_PAGES_MAX; index++)
			serve_drop(&serve->pages[index]);
		error = pdf_document_outline_open(serve->document, &outline);
	}

	/* The rows and titles, without any for an outline that could not be read. */
	memset(&reply, 0, sizeof(reply));
	payload = NULL;
	if (error == 0)
		error = serve_outline_payload(serve, outline, &payload, &reply.count, &reply.titles_length);

	/* How the document asks to be shown; a way the protocol has no number for is none. */
	mode = pdf_document_page_mode(serve->document);
	if (mode > PDFP_PAGE_MODE_MAX)
		mode = 0U;

	/* The answer. */
	reply.kind = PDFP_OUTLINE_REPLY;
	reply.sequence = request->sequence;
	reply.mode = mode;
	reply.status = serve_status(error);
	error = serve_answer(serve, &reply, payload);
	free(payload);
	pdf_document_outline_close(outline);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/*
 * Makes an OUTLINE answer's payload: the entries, then the titles.  From the
 * first row whose title no longer fits one answer, every row is left out, so
 * that no row is missing from the middle of the tree.  0 or ENOMEM; count and
 * titles_length are 0 on a failure.
 */
static int
serve_outline_payload(
	const struct serve *serve,
	const struct pdf_document_outline *outline,
	unsigned char **payload,
	uint32_t *count,
	uint32_t *titles_length)
{
	const struct pdf_outline_row *row;
	struct pdfp_row entry;
	unsigned char *bytes;
	size_t total;
	size_t wanted;
	size_t length;
	size_t titles;
	size_t made;
	size_t used;
	size_t at;

	/* Nothing yet, and a document without an outline has no payload. */
	*payload = NULL;
	*count = 0U;
	*titles_length = 0U;
	if (outline == NULL)
		return 0;
	total = outline->count;
	if (total > PDFP_ROWS_MAX)
		total = PDFP_ROWS_MAX;

	/* Counts the rows whose titles fit, and the bytes of their titles. */
	wanted = 0U;
	for (made = 0U; made < total; made++) {
		length = serve_title_length(outline->rows[made].title);
		if (length > PDFP_TITLES_MAX - wanted)
			break;
		wanted += length;
	}

	/* An outline without rows has no payload. */
	if (made == 0U)
		return 0;
	titles = made * PDFP_ROW_ENTRY;
	bytes = malloc(titles + wanted);
	if (bytes == NULL)
		return ENOMEM;

	/* Writes each row's entry, and its title after those of the rows before. */
	used = 0U;
	for (at = 0U; at < made; at++) {
		row = &outline->rows[at];
		length = serve_title_length(row->title);
		memset(&entry, 0, sizeof(entry));
		entry.title = (uint32_t)used;
		entry.title_length = (uint32_t)length;

		/* A page of the document and a place on it when said, or no page and no place. */
		entry.page = PDFP_NO_PAGE;
		entry.top = -1.0f;
		if (row->page != PDF_OUTLINE_NO_PAGE && row->page < (size_t)serve->page_count) {
			entry.page = (uint32_t)row->page;
			if (row->top >= 0.0)
				entry.top = serve_coordinate(row->top);
		}

		/* How the row sits in the tree; the depth stays under the protocol's. */
		entry.depth = row->depth;
		if (entry.depth >= PDFP_DEPTH_MAX)
			entry.depth = PDFP_DEPTH_MAX - 1U;
		if ((row->flags & PDF_OUTLINE_CLOSED) != 0U)
			entry.flags = PDFP_ROW_CLOSED;

		/* Puts the title and the entry in their places. */
		memcpy(bytes + titles + used, row->title, length);
		used += length;
		pdfp_row_encode(bytes + at * PDFP_ROW_ENTRY, &entry);
	}

	/* Succeeded: the payload is the caller's to free. */
	*payload = bytes;
	*count = (uint32_t)made;
	*titles_length = (uint32_t)used;
	return 0;
}

/* The bytes of a title that are sent: all of it, or cut between two characters at PDFP_TITLE_MAX or before. */
static size_t
serve_title_length(
	const char *title)
{
	size_t length;

	/* A title that fits is sent whole. */
	length = strlen(title);
	if (length <= PDFP_TITLE_MAX)
		return length;

	/* Steps back while the first byte left out continues a character of UTF-8. */
	length = PDFP_TITLE_MAX;
	while (length > 0U && ((unsigned char)title[length] & 0xc0U) == 0x80U)
		length--;

	/* Reports where the title is cut. */
	return length;
}

/* Answers whether a picture is at a point of a page, and its corners. */
static int
serve_image(
	struct serve *serve,
	const struct pdfp_message *request)
{
	struct pdfp_message reply;
	struct pdf_page_editor *editor;
	struct pdf_edit_object object;
	unsigned char payload[PDFP_QUAD_BYTES];
	float quad[8];
	size_t index;
	size_t corner;
	int error;
	int missed;

	/* The page is the document's. */
	if (request->page >= serve->page_count)
		return PDFP_EXIT_BAD_REQUEST;

	/* The page's objects; only a page that cannot be read makes the status an error. */
	memset(&reply, 0, sizeof(reply));
	editor = NULL;
	error = pdf_page_editor_open(serve->document, (size_t)request->page, &editor);
	if (error == 0) {
		/* The object at the point; nothing there is an answer, not a failure. */
		memset(&object, 0, sizeof(object));
		object.size = sizeof(object);
		missed = pdf_page_editor_hit(editor, (double)request->place_x, (double)request->place_y, &index);
		if (missed == 0)
			missed = pdf_page_editor_object(editor, index, &object);

		/* Only a picture is answered, with its corners. */
		if (missed == 0 && object.kind == PDF_EDIT_IMAGE) {
			for (corner = 0U; corner < 8U; corner++)
				quad[corner] = serve_place(object.quad[corner]);
			pdfp_quad_encode(payload, quad);
			reply.found = 1U;
		}

		/* The editor is done with. */
		pdf_page_editor_close(editor);
	}

	/* The answer. */
	reply.kind = PDFP_IMAGE_REPLY;
	reply.sequence = request->sequence;
	reply.page = request->page;
	reply.status = serve_status(error);
	error = serve_answer(serve, &reply, payload);
	if (error != 0)
		return PDFP_EXIT_IO;

	/* Succeeded: the next request may come. */
	return SERVE_GO_ON;
}

/* A place on the shown page as a float within a page's largest size; 0 for one that is not a finite number. */
static float
serve_coordinate(
	double coordinate)
{
	/* Not a number and no page's place. */
	if (!isfinite(coordinate) || coordinate < 0.0)
		return 0.0f;
	if (coordinate > (double)PDFP_SIDE_MAX)
		return PDFP_SIDE_MAX;
	return (float)coordinate;
}

/* A corner of an image as a float within the protocol's places, which may be outside the page; 0 for one that is not a finite number. */
static float
serve_place(
	double place)
{
	/* Not a number has no place. */
	if (!isfinite(place))
		return 0.0f;

	/* An image far outside the page is brought to the protocol's edge. */
	if (place < -(double)PDFP_PLACE_MAX)
		return -PDFP_PLACE_MAX;
	if (place > (double)PDFP_PLACE_MAX)
		return PDFP_PLACE_MAX;
	return (float)place;
}

/* Finds a page's display list, reading the page when it is not kept; 0 or an errno value. */
static int
serve_page_list(
	struct serve *serve,
	uint32_t page,
	struct pdf_display_list **list)
{
	struct serve_page *entry;
	unsigned index;
	int error;

	/* A list kept from an earlier tile. */
	for (index = 0; index < SERVE_PAGES_MAX; index++) {
		entry = &serve->pages[index];
		if (entry->list == NULL || entry->page != page)
			continue;
		serve->clock++;
		entry->used = serve->clock;
		*list = entry->list;
		return 0;
	}

	/* Reads the page. */
	error = pdf_page_render(serve->document, (size_t)page, list);
	if (error != 0)
		return error;

	/* Keeps it in a free entry, or in the place of the one wanted longest ago. */
	entry = NULL;
	for (index = 0; index < SERVE_PAGES_MAX; index++) {
		if (serve->pages[index].list == NULL) {
			entry = &serve->pages[index];
			break;
		}
	}
	if (entry == NULL) {
		entry = serve_oldest(serve, NULL);
		serve_drop(entry);
	}
	serve->clock++;
	entry->list = *list;
	entry->page = page;
	entry->bytes = serve_list_bytes(*list);
	entry->used = serve->clock;

	/* Lets older ones go while the whole is too large. */
	serve_trim(serve, entry);

	/* Succeeded: the list is kept and may be drawn. */
	return 0;
}

/* The kept list wanted longest ago, or NULL when none but except is kept. */
static struct serve_page *
serve_oldest(
	struct serve *serve,
	const struct serve_page *except)
{
	struct serve_page *oldest;
	struct serve_page *entry;
	unsigned index;

	/* Each entry that holds a list. */
	oldest = NULL;
	for (index = 0; index < SERVE_PAGES_MAX; index++) {
		entry = &serve->pages[index];
		if (entry->list == NULL || entry == except)
			continue;
		if (oldest == NULL || entry->used < oldest->used)
			oldest = entry;
	}

	/* Reports the oldest, or that there is none. */
	return oldest;
}

/* Lets lists go, oldest first, until the whole fits; keep is never let go. */
static void
serve_trim(
	struct serve *serve,
	const struct serve_page *keep)
{
	struct serve_page *oldest;
	uint64_t total;
	unsigned index;

	/* One list at a time, until the total fits or only keep is left. */
	for (;;) {
		total = 0;
		for (index = 0; index < SERVE_PAGES_MAX; index++) {
			if (serve->pages[index].list != NULL)
				total += serve->pages[index].bytes;
		}
		if (total <= SERVE_LISTS_MAX)
			return;
		oldest = serve_oldest(serve, keep);
		if (oldest == NULL)
			return;
		serve_drop(oldest);
	}
}

/* Frees an entry's list, if it holds one, and leaves it free. */
static void
serve_drop(
	struct serve_page *entry)
{
	/* A free entry is left as it is. */
	if (entry->list == NULL)
		return;
	pdf_display_list_destroy(entry->list);
	memset(entry, 0, sizeof(*entry));
}

/* Lets go of every list but the page's. */
static void
serve_drop_others(
	struct serve *serve,
	uint32_t page)
{
	unsigned index;

	/* Each entry of another page. */
	for (index = 0; index < SERVE_PAGES_MAX; index++) {
		if (serve->pages[index].list != NULL && serve->pages[index].page != page)
			serve_drop(&serve->pages[index]);
	}
}

/* An estimate, on the large side, of the memory a display list holds. */
static uint64_t
serve_list_bytes(
	const struct pdf_display_list *list)
{
	const struct pdf_display_item *item;
	uint64_t bytes;
	size_t index;

	/* Each item: its share of the list, its path and its picture. */
	bytes = 0;
	for (index = 0; index < list->count; index++) {
		item = &list->items[index];
		bytes += SERVE_ITEM_BYTES;
		bytes += (uint64_t)item->verb_count;
		bytes += (uint64_t)item->point_count * sizeof(struct pdf_point);
		if (item->pixels != NULL)
			bytes += (uint64_t)item->image_width * (uint64_t)item->image_height * 4U;
	}

	/* Reports the estimate. */
	return bytes;
}

/* The protocol's status for what libpdf reported. */
static uint32_t
serve_status(
	int error)
{
	/* Each errno value the reader gives. */
	switch (error) {
	case 0:
		return PDFP_OK;
	case PDF_EPASSWORD:
		return PDFP_PASSWORD;
	case ENOMEM:
	case EFBIG:
		return PDFP_NOMEM;
	case ENOTSUP:
		return PDFP_UNSUPPORTED;
	default:
		return PDFP_FORMAT;
	}
}

/* Writes an answer's header and payload; 0, or -1 when the pipe fails. */
static int
serve_answer(
	struct serve *serve,
	const struct pdfp_message *message,
	const unsigned char *payload)
{
	unsigned char header[PDFP_HEADER_SIZE];
	size_t length;
	int error;

	/* The header. */
	pdfp_encode(message, header);
	error = serve_write(serve->reply_fd, header, sizeof(header));
	if (error != 0)
		return -1;

	/* The payload, if the kind has one. */
	length = pdfp_payload_length(message);
	if (length == 0U)
		return 0;
	error = serve_write(serve->reply_fd, payload, length);
	if (error != 0)
		return -1;

	/* Succeeded: the answer is sent. */
	return 0;
}

/* Reads exactly length bytes; 0, 1 when the file ended first, or -1 on a failure. */
static int
serve_read(
	int descriptor,
	void *bytes,
	size_t length)
{
	unsigned char *at;
	ssize_t got;
	size_t done;

	/* Piece by piece, as a pipe gives them. */
	at = bytes;
	for (done = 0; done < length; done += (size_t)got) {
		got = read(descriptor, at + done, length - done);
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got < 0)
			return -1;
		if (got == 0)
			return 1;
	}

	/* Succeeded: all the bytes are there. */
	return 0;
}

/* Writes all of length bytes; 0, or -1 on a failure. */
static int
serve_write(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	ssize_t written;
	size_t done;

	/* Piece by piece. */
	for (done = 0; done < length; done += (size_t)written) {
		written = write(descriptor, bytes + done, length - done);
		if (written < 0 && errno == EINTR) {
			written = 0;
			continue;
		}
		if (written <= 0)
			return -1;
	}

	/* Succeeded: all the bytes are written. */
	return 0;
}

/* Writes all of length bytes at an offset of the shared file; 0, or -1 on a failure. */
static int
serve_write_at(
	int descriptor,
	const unsigned char *bytes,
	size_t length,
	off_t offset)
{
	ssize_t written;
	size_t done;

	/* Piece by piece, without the file's position, which the other side shares. */
	for (done = 0; done < length; done += (size_t)written) {
		written = pwrite(descriptor, bytes + done, length - done, offset + (off_t)done);
		if (written < 0 && errno == EINTR) {
			written = 0;
			continue;
		}
		if (written <= 0)
			return -1;
	}

	/* Succeeded: all the bytes are in the file. */
	return 0;
}

/* Fills a buffer with zeros in a way the compiler may not leave out. */
static void
serve_wipe(
	void *bytes,
	size_t length)
{
	volatile unsigned char *at;
	size_t index;

	/* One byte at a time, through a pointer that says each write matters. */
	at = bytes;
	for (index = 0; index < length; index++)
		at[index] = 0;
}
