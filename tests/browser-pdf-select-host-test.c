/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of selecting and copying text in the PDF viewer: the characters'
 * helpers on their own.
 *
 *   host-pdf-select unit
 */

#include "pdf/pdf-client.h"
#include "pdf/pdf-text.h"

#include <stdio.h>
#include <string.h>

static int failures;
static unsigned long checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct wb_pdf_character page[64];
static uint32_t page_count;

/* Adds a character 10 wide and 10 tall. */
static void
add(uint32_t character, float left, float top, int line_end)
{
	struct wb_pdf_character *at;

	at = &page[page_count++];
	at->character = character;
	at->left = left;
	at->top = top;
	at->right = left + 10.0f;
	at->bottom = top + 10.0f;
	at->line_end = line_end;
}

/* Adds a line of characters from a place, the last ending it. */
static void
line(const uint32_t *characters, size_t count, float left, float top)
{
	size_t index;

	for (index = 0; index < count; index++)
		add(characters[index], left + 10.0f * (float)index, top, index + 1 == count);
}

static void
expect_nearest(double x, double y, uint32_t want)
{
	uint32_t index;
	int found;

	index = 999U;
	found = wb_pdf_text_nearest(page, page_count, x, y, &index);
	CHECK(found && index == want, "at %.0f,%.0f: %d %u want %u", x, y, found, index, want);
}

static void
expect_unit(uint32_t index, int unit, uint32_t want_from, uint32_t want_to)
{
	uint32_t from;
	uint32_t to;

	wb_pdf_text_unit(page, page_count, index, unit, &from, &to);
	CHECK(from == want_from && to == want_to, "unit %d at %u: %u-%u want %u-%u", unit, index, from, to, want_from, want_to);
}

static void
expect_text(uint32_t from, uint32_t to, const char *want)
{
	struct wb_buffer out;
	int error;

	wb_buffer_init(&out);
	error = wb_pdf_text_write(page, from, to, &out);
	CHECK(error == 0 && strcmp(wb_buffer_string(&out), want) == 0, "write %u-%u: %d \"%s\"", from, to, error, wb_buffer_string(&out));
	wb_buffer_release(&out);
}

static void
test_unit(void)
{
	static const uint32_t hi[] = { 'H', 'i', ',' };
	static const uint32_t japanese[] = { 0x6f22, 0x5b57, 0x304b, 0x306a, 0x30ab, 0x30ca, 0x30fc, 0x3002 };
	static const uint32_t right[] = { 'c', 'd', ' ', 'e', 'f' };
	static const uint32_t emoji[] = { 0x1f600, 'z' };
	static const uint32_t ab[] = { 'a', 'b' };
	static const uint32_t cd[] = { 'c', 'd' };
	uint32_t index;

	printf("unit\n");
	page_count = 0U;
	line(hi, 3, 10.0f, 10.0f);		/* 0-2 */
	line(japanese, 8, 10.0f, 30.0f);	/* 3-10 */
	line(right, 5, 300.0f, 10.0f);		/* 11-15 */
	line(emoji, 2, 10.0f, 50.0f);		/* 16-17 */
	line(ab, 2, 100.0f, 70.0f);		/* 18-19 */
	line(cd, 2, 100.0f, 90.0f);		/* 20-21 */

	/* Inside a box, beside a line (the other column's is nearer), between lines and below. */
	expect_nearest(15.0, 15.0, 0U);
	expect_nearest(200.0, 15.0, 11U);
	expect_nearest(45.0, 27.0, 6U);
	expect_nearest(5.0, 100.0, 16U);
	CHECK(!wb_pdf_text_nearest(page, 0U, 1.0, 1.0, &index), "no characters");

	/* Words stay within their line and kind. */
	expect_unit(0U, WB_PDF_UNIT_WORD, 0U, 1U);
	expect_unit(2U, WB_PDF_UNIT_WORD, 2U, 2U);
	expect_unit(3U, WB_PDF_UNIT_WORD, 3U, 4U);
	expect_unit(5U, WB_PDF_UNIT_WORD, 5U, 6U);
	expect_unit(7U, WB_PDF_UNIT_WORD, 7U, 9U);
	expect_unit(10U, WB_PDF_UNIT_WORD, 10U, 10U);
	expect_unit(12U, WB_PDF_UNIT_WORD, 11U, 12U);
	expect_unit(13U, WB_PDF_UNIT_WORD, 13U, 13U);
	expect_unit(15U, WB_PDF_UNIT_WORD, 14U, 15U);
	expect_unit(19U, WB_PDF_UNIT_WORD, 18U, 19U);
	expect_unit(20U, WB_PDF_UNIT_WORD, 20U, 21U);
	expect_unit(5U, WB_PDF_UNIT_LINE, 3U, 10U);
	expect_unit(0U, WB_PDF_UNIT_LINE, 0U, 2U);
	expect_unit(21U, WB_PDF_UNIT_LINE, 20U, 21U);
	expect_unit(5U, WB_PDF_UNIT_CHARACTER, 5U, 5U);

	/* A newline between lines, none after the last. */
	expect_text(0U, 15U, "Hi,\n\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\x8b\xe3\x81\xaa\xe3\x82\xab\xe3\x83\x8a\xe3\x83\xbc\xe3\x80\x82\ncd ef");
	expect_text(16U, 17U, "\xf0\x9f\x98\x80z");
	expect_text(1U, 2U, "i,");
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 2 || strcmp(argv[1], "unit") != 0)
		return 2;
	test_unit();
	printf("unit: %lu checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
