/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the PDF helper (keiland-pdf) and the program that starts it say to
 * each other.  The helper reads a PDF document it does not trust in a
 * process that can do nothing but compute, and the program asks it for
 * the pages' sizes, for tiles of pages drawn into memory, for a page's
 * links and text, for the document's outline and for the picture at a
 * point of a page.
 *
 * The program writes requests to the helper's fd 0 and reads the answers
 * from its fd 1; a tile's pixels pass through a file with no name that
 * both hold (fd 3 in the helper, two slots of PDFP_SLOT_BYTES).  Every
 * message is a header of PDFP_HEADER_SIZE bytes, little endian, and after
 * it the payload the header names:
 *
 *   offset 0   "KPDF"
 *          4   the version, PDFP_VERSION
 *          8   the kind (enum pdfp_kind)
 *         12   the sequence number, which an answer repeats
 *         16   the length of the payload
 *         20   the fields of the kind (below); the rest is zero
 *
 *   OPEN         20 file length (64 bits), 28 password length; the payload
 *                is the password, and after it exactly the file's bytes
 *                (which the payload length does not count)
 *   OPENED       20 status, 24 the number of pages (0 unless the status
 *                is PDFP_OK)
 *   SIZES        20 first page, 24 count (1 to PDFP_SIZES_MAX); the pages
 *                named are the document's
 *   SIZES_REPLY  20 first page, 24 count; the payload is count entries of
 *                two 32-bit floats, a page's width and height in points
 *                (0 and 0 for a page whose size cannot be read)
 *   TILE         20 page, 24 scale (float, pixels a point), 28 left and 32
 *                top of the tile in the page's pixels, 36 width, 40 height,
 *                44 slot
 *   TILE_REPLY   20 status, 24 the display list's flags (PDFP_TILE_FLAGS_KNOWN),
 *                28 blank, 32 slot, 36 page; flags and blank are 0 unless
 *                the status is PDFP_OK
 *   LINKS        20 page
 *   LINKS_REPLY  20 status, 24 page, 28 count, 32 the length of the URIs; the
 *                payload is count entries of PDFP_LINK_ENTRY bytes, then the
 *                URIs one after another
 *   TEXT         20 page
 *   TEXT_REPLY   20 status, 24 page, 28 count; the payload is count entries of
 *                PDFP_CHARACTER_ENTRY bytes
 *   OUTLINE      (no fields)
 *   OUTLINE_REPLY 20 status, 24 how the document asks to be shown (0 to
 *                PDFP_PAGE_MODE_MAX, also when the status is not PDFP_OK),
 *                28 count, 32 the length of the titles; the payload is count
 *                entries of PDFP_ROW_ENTRY bytes, then the titles one after
 *                another
 *   IMAGE        20 page, 24 x and 28 y (floats) of a point of the page as
 *                shown, in points from its top left
 *   IMAGE_REPLY  20 status, 24 page, 28 found; the payload, when found is 1,
 *                is the eight floats of the corners of the image there
 *
 * A tile's pixels are width by height 32-bit values 0xffRRGGBB in the
 * machine's order, the top row first, with no padding, at slot times
 * PDFP_SLOT_BYTES of the shared file.  A blank tile (all white) is not
 * written there.
 *
 * Neither side trusts the other: a message that is not as this file says
 * ends the conversation (the helper exits, the program kills the helper).
 * Everything here is pure: it touches no file, no system and no library.
 */

#ifndef KEILAND_PDF_PROTOCOL_H
#define KEILAND_PDF_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

/* The size of a message's header, and the version of this protocol. */
#define PDFP_HEADER_SIZE	64U
#define PDFP_VERSION		3U

/* The helper's descriptors. */
#define PDFP_FD_REQUEST		0
#define PDFP_FD_REPLY		1
#define PDFP_FD_SLOTS		3

/* The largest document sent, and the longest password, in bytes. */
#define PDFP_FILE_MAX		((uint64_t)256 * 1024 * 1024)
#define PDFP_PASSWORD_MAX	127U

/* The most pages a document has (the reader's limit). */
#define PDFP_PAGES_MAX		1048576U

/* The most pages one SIZES asks for, and the bytes of one of its entries. */
#define PDFP_SIZES_MAX		4096U
#define PDFP_SIZES_ENTRY	8U

/* A page's side as the program accepts it from the helper, in points. */
#define PDFP_SIDE_MIN		1.0f
#define PDFP_SIDE_MAX		20000.0f

/* A tile's largest size in pixels, the slots of the shared file and their sizes in bytes. */
#define PDFP_TILE_WIDTH_MAX	1024U
#define PDFP_TILE_HEIGHT_MAX	512U
#define PDFP_SLOTS		2U
#define PDFP_SLOT_BYTES		((size_t)PDFP_TILE_WIDTH_MAX * PDFP_TILE_HEIGHT_MAX * 4)
#define PDFP_SLOT_FILE_BYTES	(PDFP_SLOT_BYTES * PDFP_SLOTS)

/* The flags a tile's answer may carry: the reader's PDF_DISPLAY_SKIPPED, DAMAGED and LIMITED. */
#define PDFP_TILE_FLAGS_KNOWN	0x7U

/* The scales a tile may be asked at, in pixels a point. */
#define PDFP_SCALE_MIN		0.01f
#define PDFP_SCALE_MAX		64.0f

/* The most links and bytes of URIs one answer has, the longest URI, and the bytes of an entry. */
#define PDFP_LINKS_MAX		2048U
#define PDFP_URIS_MAX		(256U * 1024U)
#define PDFP_URI_MAX		4096U
#define PDFP_LINK_ENTRY		32U

/* The most characters one answer has, and the bytes of an entry. */
#define PDFP_CHARACTERS_MAX	32768U
#define PDFP_CHARACTER_ENTRY	20U

/*
 * The most rows of an outline one answer has, the bytes of a row's entry,
 * the most bytes of all the titles and of one, and the depth every row is
 * under.
 */
#define PDFP_ROWS_MAX		10000U
#define PDFP_ROW_ENTRY		24U
#define PDFP_TITLES_MAX		(384U * 1024U)
#define PDFP_TITLE_MAX		1024U
#define PDFP_DEPTH_MAX		32U

/* The page of a row that goes to none, and the flag of a row whose children are shown closed. */
#define PDFP_NO_PAGE		0xffffffffU
#define PDFP_ROW_CLOSED		1U

/* The largest way a document asks to be shown: the reader's largest PDF_PAGE_MODE_*. */
#define PDFP_PAGE_MODE_MAX	2U

/*
 * The bytes of an image's corners (eight floats), and the largest size of a
 * coordinate of a point or a corner (an image may reach outside its page).
 */
#define PDFP_QUAD_BYTES		32U
#define PDFP_PLACE_MAX		1000000.0f

/* The longest payload of an answer. */
#define PDFP_REPLY_PAYLOAD_MAX	(PDFP_CHARACTERS_MAX * PDFP_CHARACTER_ENTRY)

/* What a link goes to. */
#define PDFP_LINK_URI		1U
#define PDFP_LINK_PAGE		2U

/* The exit statuses of the helper. */
#define PDFP_EXIT_OK		0	/* the conversation ended (also after an OPENED that is not PDFP_OK) */
#define PDFP_EXIT_BAD_REQUEST	1	/* a request that is not as the protocol says */
#define PDFP_EXIT_IO		2	/* a pipe or the shared file failed */
#define PDFP_EXIT_USAGE		64	/* the descriptors or the arguments are wrong */
#define PDFP_EXIT_NO_SANDBOX	70	/* the system's confinement could not be entered */

/* The kinds of message. */
enum pdfp_kind {
	PDFP_OPEN = 1,
	PDFP_OPENED = 2,
	PDFP_SIZES = 3,
	PDFP_SIZES_REPLY = 4,
	PDFP_TILE = 5,
	PDFP_TILE_REPLY = 6,
	PDFP_TEXT = 7,
	PDFP_LINKS = 8,
	PDFP_OUTLINE = 9,
	PDFP_LINKS_REPLY = 10,
	PDFP_TEXT_REPLY = 11,
	PDFP_OUTLINE_REPLY = 12,
	PDFP_IMAGE = 13,
	PDFP_IMAGE_REPLY = 14
};

/* How a document opened or a tile was drawn. */
enum pdfp_status {
	PDFP_OK = 0,
	PDFP_PASSWORD = 1,	/* a password is needed, or the one given is wrong */
	PDFP_FORMAT = 2,	/* not a PDF, or a damaged one */
	PDFP_NOMEM = 3,		/* the document is too large for the helper */
	PDFP_UNSUPPORTED = 4	/* a PDF the reader does not read */
};

/*
 * One message's header, decoded or to be encoded.  Only the fields of its
 * kind are meaningful.
 */
struct pdfp_message {
	uint32_t kind;
	uint32_t sequence;
	uint32_t payload_length;	/* filled by decoding; encoding works it out */
	uint64_t file_length;
	uint32_t password_length;
	uint32_t status;
	uint32_t page_count;
	uint32_t first;
	uint32_t count;
	uint32_t page;
	float scale;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t slot;
	uint32_t flags;
	uint32_t blank;
	uint32_t uris_length;
	uint32_t mode;
	uint32_t titles_length;
	uint32_t found;
	float place_x;
	float place_y;
};

/*
 * One link of a LINKS answer's payload: its place on the page as shown (in
 * points, the top left the origin, y downward) and what it goes to (kind).
 * For a URI, value is where it starts among the URIs after the entries and
 * length its bytes, page_top 0; for a page, value is the page, length 0, and
 * page_top how far down that page its place is (-1 when not said).
 */
struct pdfp_link {
	float left;
	float top;
	float right;
	float bottom;
	uint32_t kind;
	uint32_t value;
	uint32_t length;
	float page_top;
};

/* One character of a TEXT answer's payload: its code, whether it ends a line, and its box on the page as shown. */
struct pdfp_character {
	uint32_t character;
	uint32_t line_end;
	float left;
	float top;
	float right;
	float bottom;
};

/*
 * One row of an OUTLINE answer's payload: where its title is among the
 * titles, the page it goes to (or PDFP_NO_PAGE) and how far down it (-1
 * when not said), its depth and PDFP_ROW_CLOSED.
 */
struct pdfp_row {
	uint32_t title;
	uint32_t title_length;
	uint32_t page;
	float top;
	uint32_t depth;
	uint32_t flags;
};

/* Writes a message's header; the payload length follows from the kind and its fields. */
void pdfp_encode(const struct pdfp_message *message, unsigned char header[PDFP_HEADER_SIZE]);

/* The length of the payload a message has, by its kind and fields. */
uint32_t pdfp_payload_length(const struct pdfp_message *message);

/*
 * Reads a header as the helper does (a request) and as the program does
 * (an answer).  Each returns 0, or -1 for a header that is not one of its
 * side's kinds with fields in range; message is then not to be used.
 */
int pdfp_decode_request(const unsigned char header[PDFP_HEADER_SIZE], struct pdfp_message *message);
int pdfp_decode_reply(const unsigned char header[PDFP_HEADER_SIZE], struct pdfp_message *message);

/* 1 when a document of length bytes may be sent, 0 when it is too large. */
int pdfp_file_fits(uint64_t length);

/*
 * 1 when an answer (as decoded) answers a request the program sent, 0 when
 * it does not: the sequence number, the pages, the slot and the number of
 * pages of the document (page_count, as OPENED gave it; unused for OPEN).
 */
int pdfp_reply_matches(const struct pdfp_message *request, const struct pdfp_message *reply, uint32_t page_count);

/* 1 when a page's size as answered is usable, 0 when it is not (the program then shows a plain page). */
int pdfp_page_size_valid(float width, float height);

/* Writes and reads one entry of a SIZES answer's payload. */
void pdfp_size_encode(unsigned char entry[PDFP_SIZES_ENTRY], float width, float height);
void pdfp_size_decode(const unsigned char entry[PDFP_SIZES_ENTRY], float *width, float *height);

/*
 * Writes and reads one entry of a LINKS answer's payload, and says whether a
 * link as read is usable (1) or not (0): uris_length is the answer's, and
 * page_count the document's pages.
 */
void pdfp_link_encode(unsigned char entry[PDFP_LINK_ENTRY], const struct pdfp_link *link);
void pdfp_link_decode(const unsigned char entry[PDFP_LINK_ENTRY], struct pdfp_link *link);
int pdfp_link_valid(const struct pdfp_link *link, uint32_t uris_length, uint32_t page_count);

/* Writes and reads one entry of a TEXT answer's payload, and says whether a character as read is usable. */
void pdfp_character_encode(unsigned char entry[PDFP_CHARACTER_ENTRY], const struct pdfp_character *character);
void pdfp_character_decode(const unsigned char entry[PDFP_CHARACTER_ENTRY], struct pdfp_character *character);
int pdfp_character_valid(const struct pdfp_character *character);

/*
 * Writes and reads one entry of an OUTLINE answer's payload, and says whether
 * a row as read is usable (1) or not (0): titles_length is the answer's, and
 * page_count the document's pages.
 */
void pdfp_row_encode(unsigned char entry[PDFP_ROW_ENTRY], const struct pdfp_row *row);
void pdfp_row_decode(const unsigned char entry[PDFP_ROW_ENTRY], struct pdfp_row *row);
int pdfp_row_valid(const struct pdfp_row *row, uint32_t titles_length, uint32_t page_count);

/* Writes and reads the corners of an IMAGE answer's payload, and says whether corners as read are usable. */
void pdfp_quad_encode(unsigned char bytes[PDFP_QUAD_BYTES], const float quad[8]);
void pdfp_quad_decode(const unsigned char bytes[PDFP_QUAD_BYTES], float quad[8]);
int pdfp_quad_valid(const float quad[8]);

#endif
