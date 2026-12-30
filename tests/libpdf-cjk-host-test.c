/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libpdf's Chinese, Japanese and Korean fonts that a PDF does
 * not embed (ISO 32000-1 sections 9.7 and 9.10): the Uni* CMaps (UCS-2 and
 * UTF-16), Identity with a ToUnicode CMap, the widths by CID, vertical
 * writing, and the text read back.  The substitute faces are given in
 * memory, as keiland-pdf gives them.  The expected pictures are pictures of
 * the same glyphs drawn another way (an embedded program with Identity, or
 * the same characters placed by hand).
 *
 *   libpdf-cjk-host-test VL_GOTHIC DROID_FALLBACK GOTHIC_A1 SANS [--no-fonts|--no-hangul]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>
#include <truetype/truetype.h>

#define PAGE_SIZE 200
#define TEXT_SIZE 48

struct buffer {
	unsigned char *data;
	size_t size;
	size_t capacity;
};

struct picture {
	uint32_t pixels[PAGE_SIZE * PAGE_SIZE];
	unsigned flags;
	int rendered;
};

/* One composite font of a test page. */
struct font_spec {
	const char *encoding;
	const char *ordering;
	const char *base_font;
	const char *widths;
	const char *embedded;
	const char *tounicode;
};

static unsigned char *vl_data;
static size_t vl_size;
static unsigned char *droid_data;
static size_t droid_size;
static struct truetype_face *vl_face;
static struct truetype_face *droid_face;
static unsigned char *gothic_data;
static size_t gothic_size;
static struct truetype_face *gothic_face;
static unsigned char *sans_data;
static size_t sans_size;
static int failures;

/* Appends bytes to a buffer; a test cannot go on without memory. */
static void
append(struct buffer *buffer, const void *bytes, size_t size)
{
	unsigned char *grown;
	size_t capacity;

	if (buffer->size + size > buffer->capacity) {
		capacity = buffer->capacity == 0 ? 4096 : buffer->capacity;
		while (capacity < buffer->size + size)
			capacity *= 2;
		grown = realloc(buffer->data, capacity);
		if (grown == NULL) {
			fprintf(stderr, "out of memory\n");
			exit(2);
		}
		buffer->data = grown;
		buffer->capacity = capacity;
	}
	if (size != 0)
		memcpy(buffer->data + buffer->size, bytes, size);
	buffer->size += size;
}

static void
printf_append(struct buffer *buffer, const char *format, ...)
{
	char text[1024];
	va_list args;
	int length;

	va_start(args, format);
	length = vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	append(buffer, text, (size_t)length);
}

/* Records a check. */
static void
check(int passed, const char *name)
{
	if (!passed) {
		printf("FAIL %s\n", name);
		failures++;
		return;
	}
	printf("ok %s\n", name);
}

static unsigned char *
read_file(const char *path, size_t *size)
{
	unsigned char *data;
	FILE *file;
	long length;

	file = fopen(path, "rb");
	if (file == NULL) {
		fprintf(stderr, "cannot open %s\n", path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	data = malloc((size_t)length);
	if (data == NULL || fread(data, 1, (size_t)length, file) != (size_t)length) {
		fprintf(stderr, "cannot read %s\n", path);
		exit(2);
	}
	fclose(file);
	*size = (size_t)length;
	return data;
}

/*
 * Builds a one-page PDF: the page's content is the given text objects, and
 * its font /F1 is the composite font of the specification.
 */
static void
build_pdf(struct buffer *pdf, const struct font_spec *spec, const char *content, const char *descendants)
{
	size_t offsets[16];
	struct buffer stream;
	const unsigned char *program;
	size_t program_size;
	size_t xref;
	int count;
	int index;

	memset(pdf, 0, sizeof(*pdf));
	memset(offsets, 0, sizeof(offsets));
	append(pdf, "%PDF-1.7\n", 9);
	count = 8;

	offsets[1] = pdf->size;
	printf_append(pdf, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
	offsets[2] = pdf->size;
	printf_append(pdf, "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
	offsets[3] = pdf->size;
	printf_append(pdf, "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>\nendobj\n", PAGE_SIZE, PAGE_SIZE);
	offsets[4] = pdf->size;
	printf_append(pdf, "4 0 obj\n<< /Length %zu >>\nstream\n", strlen(content));
	append(pdf, content, strlen(content));
	printf_append(pdf, "\nendstream\nendobj\n");

	offsets[5] = pdf->size;
	printf_append(pdf, "5 0 obj\n<< /Type /Font /Subtype /Type0 /BaseFont /%s /Encoding /%s /DescendantFonts %s%s >>\nendobj\n",
	    spec->base_font == NULL ? "MS-Mincho" : spec->base_font, spec->encoding,
	    descendants == NULL ? "[6 0 R]" : descendants,
	    spec->tounicode == NULL ? "" : " /ToUnicode 8 0 R");

	offsets[6] = pdf->size;
	printf_append(pdf, "6 0 obj\n<< /Type /Font /Subtype /CIDFontType2 /BaseFont /MS-Mincho /CIDSystemInfo << /Registry (Adobe) /Ordering (%s) /Supplement 0 >> /FontDescriptor 7 0 R %s >>\nendobj\n",
	    spec->ordering, spec->widths == NULL ? "/DW 1000" : spec->widths);

	offsets[7] = pdf->size;
	printf_append(pdf, "7 0 obj\n<< /Type /FontDescriptor /FontName /MS-Mincho /Flags 4 %s >>\nendobj\n",
	    spec->embedded == NULL ? "" : "/FontFile2 9 0 R");

	if (spec->tounicode != NULL) {
		count = 9;
		offsets[8] = pdf->size;
		memset(&stream, 0, sizeof(stream));
		printf_append(&stream, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n%s\nendcmap\nend\nend\n", spec->tounicode);
		printf_append(pdf, "8 0 obj\n<< /Length %zu >>\nstream\n", stream.size);
		append(pdf, stream.data, stream.size);
		printf_append(pdf, "\nendstream\nendobj\n");
		free(stream.data);
	}

	if (spec->embedded != NULL) {
		count = 10;
		program = vl_data;
		program_size = vl_size;
		if (strcmp(spec->embedded, "droid") == 0) {
			program = droid_data;
			program_size = droid_size;
		}
		if (strcmp(spec->embedded, "gothic") == 0) {
			program = gothic_data;
			program_size = gothic_size;
		}
		if (strcmp(spec->embedded, "broken") == 0) {
			program = (const unsigned char *)"not a font";
			program_size = 10;
		}
		offsets[9] = pdf->size;
		printf_append(pdf, "9 0 obj\n<< /Length %zu >>\nstream\n", program_size);
		append(pdf, program, program_size);
		printf_append(pdf, "\nendstream\nendobj\n");
	}

	xref = pdf->size;
	printf_append(pdf, "xref\n0 %d\n0000000000 65535 f \n", count);
	for (index = 1; index < count; index++) {
		if (offsets[index] == 0) {
			printf_append(pdf, "0000000000 65535 f \n");
			continue;
		}
		printf_append(pdf, "%010zu 00000 n \n", offsets[index]);
	}
	printf_append(pdf, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n", count, xref);
}

/* Renders the page of a PDF built from a specification into a white picture. */
static void
render(struct picture *picture, const struct font_spec *spec, const char *content, const char *descendants)
{
	struct pdf_document *document;
	struct pdf_display_list *list;
	struct buffer pdf;
	int error;

	memset(picture, 0, sizeof(*picture));
	memset(picture->pixels, 0xff, sizeof(picture->pixels));
	build_pdf(&pdf, spec, content, descendants);
	error = pdf_document_open_memory(pdf.data, pdf.size, &document);
	if (error != 0) {
		printf("FAIL open error %d\n", error);
		failures++;
		free(pdf.data);
		return;
	}
	list = NULL;
	error = pdf_page_render(document, 0, &list);
	if (error == 0) {
		picture->flags = list->flags;
		error = pdf_display_list_rasterize(list, picture->pixels, PAGE_SIZE, PAGE_SIZE, PAGE_SIZE, 1.0, 0.0, 0.0);
		pdf_display_list_destroy(list);
	}
	if (error == 0)
		picture->rendered = 1;
	pdf_document_close(document);
	free(pdf.data);
}

/* A picture of one string at (x, y). */
static void
render_text(struct picture *picture, const struct font_spec *spec, int x, int y, const char *hex)
{
	char content[512];

	snprintf(content, sizeof(content), "BT /F1 %d Tf %d %d Td <%s> Tj ET", TEXT_SIZE, x, y, hex);
	render(picture, spec, content, NULL);
}

/* The dark pixels of a picture inside a box (the whole page by default). */
static size_t
dark_in(const struct picture *picture, int left, int top, int right, int bottom)
{
	size_t count;
	int x;
	int y;

	count = 0;
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			if (x < 0 || y < 0 || x >= PAGE_SIZE || y >= PAGE_SIZE)
				continue;
			if ((picture->pixels[y * PAGE_SIZE + x] & 0xff) < 0x80)
				count++;
		}
	}
	return count;
}

static size_t
dark(const struct picture *picture)
{
	return dark_in(picture, 0, 0, PAGE_SIZE, PAGE_SIZE);
}

static int
same(const struct picture *one, const struct picture *other)
{
	return memcmp(one->pixels, other->pixels, sizeof(one->pixels)) == 0;
}

/* The width of the box around a picture's dark pixels. */
static int
dark_width(const struct picture *picture, int *height)
{
	int left;
	int right;
	int top;
	int bottom;
	int x;
	int y;

	left = PAGE_SIZE;
	right = -1;
	top = PAGE_SIZE;
	bottom = -1;
	for (y = 0; y < PAGE_SIZE; y++) {
		for (x = 0; x < PAGE_SIZE; x++) {
			if ((picture->pixels[y * PAGE_SIZE + x] & 0xff) >= 0x80)
				continue;
			if (x < left)
				left = x;
			if (x > right)
				right = x;
			if (y < top)
				top = y;
			if (y > bottom)
				bottom = y;
		}
	}
	if (height != NULL)
		*height = right < 0 ? 0 : bottom - top + 1;
	return right < 0 ? 0 : right - left + 1;
}

/* The hexadecimal string of the glyph numbers a face gives to characters. */
static void
glyph_hex(struct truetype_face *face, const uint32_t *characters, size_t count, char *hex)
{
	size_t index;

	for (index = 0; index < count; index++)
		snprintf(hex + index * 4, 5, "%04X", truetype_glyph_index(face, characters[index]) & 0xffffU);
}

/* The page's text, without the spaces and line ends the reader adds. */
static size_t
page_characters(const struct font_spec *spec, const char *hex, uint32_t *characters, size_t capacity)
{
	struct pdf_document *document;
	struct pdf_page_text *text;
	struct buffer pdf;
	char content[512];
	size_t count;
	size_t index;
	int error;

	snprintf(content, sizeof(content), "BT /F1 %d Tf 10 100 Td <%s> Tj ET", TEXT_SIZE, hex);
	build_pdf(&pdf, spec, content, NULL);
	count = 0;
	error = pdf_document_open_memory(pdf.data, pdf.size, &document);
	if (error != 0) {
		free(pdf.data);
		return 0;
	}
	text = NULL;
	error = pdf_page_text_open(document, 0, &text);
	if (error == 0) {
		for (index = 0; index < text->count && count < capacity; index++) {
			if (text->characters[index].character == ' ')
				continue;
			characters[count] = text->characters[index].character;
			count++;
		}
		pdf_page_text_close(text);
	}
	pdf_document_close(document);
	free(pdf.data);
	return count;
}

static int
characters_are(const struct font_spec *spec, const char *hex, const uint32_t *expected, size_t expected_count)
{
	uint32_t characters[32];
	size_t count;

	count = page_characters(spec, hex, characters, 32);
	if (count != expected_count)
		return 0;
	return memcmp(characters, expected, count * sizeof(characters[0])) == 0;
}

/* Scenes 1, 2, 8 and 10: the Uni CMaps draw with the substitute faces. */
static void
test_unicode(void)
{
	static struct picture picture;
	static struct picture reference;
	static const uint32_t nihongo[3] = { 0x65e5, 0x672c, 0x8a9e };
	static const uint32_t direct[1] = { 0x76f4 };
	struct font_spec spec = { "UniJIS-UCS2-H", "Japan1", NULL, NULL, NULL, NULL };
	struct font_spec embedded = { "Identity-H", "Identity", NULL, NULL, "vl", NULL };
	char glyphs[64];
	char name[64];
	int index;

	glyph_hex(vl_face, nihongo, 3, glyphs);
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	render_text(&reference, &embedded, 20, 100, glyphs);
	for (index = 0; index < 3; index++) {
		snprintf(name, sizeof(name), "A: character %d is drawn", index);
		check(dark_in(&picture, 20 + TEXT_SIZE * index, 40, 20 + TEXT_SIZE * (index + 1), 120) > 50, name);
	}
	check(same(&picture, &reference), "A: UniJIS-UCS2-H draws the glyphs an embedded Identity-H draws");
	check((picture.flags & PDF_DISPLAY_SKIPPED) == 0, "A: a substituted CJK font marks nothing");

	embedded.embedded = "droid";
	spec.encoding = "UniJIS-UCS2-H";
	spec.embedded = "droid";
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	render_text(&reference, &embedded, 20, 100, glyphs);
	spec.embedded = NULL;
	render_text(&reference, &spec, 20, 100, "65E5672C8A9E");
	check(same(&picture, &reference), "A: an embedded program of a Uni CMap is not used");

	glyph_hex(droid_face, direct, 1, glyphs);
	spec.encoding = "UniGB-UCS2-H";
	spec.ordering = "GB1";
	render_text(&picture, &spec, 20, 100, "76F4");
	render_text(&reference, &embedded, 20, 100, glyphs);
	check(same(&picture, &reference), "A: a GB1 font draws with keiland-fallback");

	spec.encoding = "UniJIS-UTF16-H";
	spec.ordering = "Japan1";
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	spec.encoding = "UniJIS-UCS2-H";
	render_text(&reference, &spec, 20, 100, "65E5672C8A9E");
	check(same(&picture, &reference), "A: UniJIS-UTF16-H draws as UCS2");

	spec.encoding = "UniJIS2004-UTF16-H";
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	check(same(&picture, &reference), "A: UniJIS2004-UTF16-H draws as UCS2");

	spec.encoding = "UniJIS-UCS2-HW-H";
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	check(same(&picture, &reference), "A: UniJIS-UCS2-HW-H draws");

	spec.encoding = "UniJIS-UCS2-H";
	spec.base_font = "MS-Mincho,Bold";
	render_text(&picture, &spec, 20, 100, "65E5672C8A9E");
	check(dark(&picture) > dark(&reference), "A: a bold name thickens the substitute");
}

/* Scenes 6 (surrogates) and 1: a pair is one character, a lone surrogate draws nothing. */
static void
test_surrogates(void)
{
	static struct picture picture;
	static struct picture reference;
	struct font_spec spec = { "UniJIS-UTF16-H", "Japan1", NULL, NULL, NULL, NULL };
	static const uint32_t expected[2] = { 0x20b9f, 0x65e5 };
	static const uint32_t lone[2] = { 0xfffd, 0x65e5 };
	static const uint32_t trailing[2] = { 0x65e5, 0xfffd };

	/* U+3000 draws nothing and takes one em. */
	render_text(&reference, &spec, 20, 100, "300065E5");
	render_text(&picture, &spec, 20, 100, "D842DF9F65E5");
	check(dark_in(&picture, 20 + TEXT_SIZE, 40, 20 + TEXT_SIZE * 2, 120) == dark_in(&reference, 20 + TEXT_SIZE, 40, 20 + TEXT_SIZE * 2, 120),
	    "B: the character after a surrogate pair stays in place");
	render_text(&picture, &spec, 20, 100, "D84265E5");
	check(same(&picture, &reference), "B: a lone high surrogate takes one em and draws nothing");
	render_text(&picture, &spec, 20, 100, "DC0065E5");
	check(same(&picture, &reference), "B: a lone low surrogate takes one em and draws nothing");
	render_text(&reference, &spec, 20, 100, "65E5");
	render_text(&picture, &spec, 20, 100, "65E5D842");
	check(same(&picture, &reference), "B: a trailing high surrogate draws nothing");
	check(characters_are(&spec, "D842DF9F65E5", expected, 2), "G: the text holds the supplementary character");
	check(characters_are(&spec, "D84265E5", lone, 2), "G: a lone surrogate reads as U+FFFD");
	check(characters_are(&spec, "65E5D842", trailing, 2), "G: a trailing surrogate reads as U+FFFD");
}

/* Scene 6: /W is read by CID, which the reader's table gives. */
static void
test_widths(void)
{
	static struct picture picture;
	static struct picture reference;
	static struct picture wide;
	struct font_spec spec = { "UniJIS-UCS2-H", "Japan1", NULL, "/W [1 [500]]", NULL, NULL };
	struct font_spec plain = { "UniJIS-UCS2-H", "Japan1", NULL, NULL, NULL, NULL };
	int narrow_width;
	int full_width;

	render_text(&reference, &plain, 20 + TEXT_SIZE / 2, 100, "65E5");
	render_text(&picture, &spec, 20, 100, "002065E5");
	check(same(&picture, &reference), "C: /W [1 [500]] is the width of U+0020");
	render_text(&wide, &plain, 20, 100, "002065E5");
	check(!same(&wide, &reference), "C: without /W a space takes DW");

	spec.encoding = "UniJIS-UCS2-HW-H";
	spec.widths = "/W [231 [500]]";
	render_text(&picture, &spec, 20, 100, "002065E5");
	check(same(&picture, &reference), "C: the half-width CMap has U+0020 at CID 231");

	spec.encoding = "UniJIS-UCS2-H";
	spec.widths = "/W [327 389 500]";
	render_text(&picture, &spec, 20, 100, "FF7165E5");
	check(dark_in(&picture, 20 + TEXT_SIZE / 2, 40, 20 + TEXT_SIZE * 2, 120) > 50, "C: the character after a half-width katakana is drawn");
	render_text(&wide, &plain, 20, 100, "FF7165E5");
	check(!same(&picture, &wide), "C: a half-width katakana takes its CID's width");
	render_text(&reference, &plain, 20 + TEXT_SIZE / 2, 100, "65E5");
	check(dark_in(&picture, 20 + TEXT_SIZE / 2, 40, PAGE_SIZE, 120) >= dark(&reference), "C: the katakana moved by half an em");

	spec.widths = "/DW 500";
	render_text(&picture, &spec, 20, 100, "65E5");
	render_text(&wide, &plain, 20, 100, "65E5");
	narrow_width = dark_width(&picture, NULL);
	full_width = dark_width(&wide, NULL);
	check(narrow_width < full_width * 3 / 4, "C: a glyph wider than its width is narrowed");
}

/* Scene 5: a -V CMap writes downward. */
static void
test_vertical(void)
{
	static struct picture picture;
	struct font_spec spec = { "UniJIS-UCS2-V", "Japan1", NULL, NULL, NULL, NULL };
	int width;
	int height;

	render_text(&picture, &spec, 100, 190, "65E565E5");
	width = dark_width(&picture, &height);
	check(width > 0 && width <= TEXT_SIZE && height > TEXT_SIZE, "D: -V writes downward");
}

/* Scenes 3 and 4: Identity without a program, read through ToUnicode. */
static void
test_identity(void)
{
	static struct picture picture;
	static struct picture reference;
	static const char *const map = "2 beginbfchar\n<0005> <65E5>\n<0006> <672C>\nendbfchar";
	static const uint32_t expected[3] = { 0x65e5, 0x672c, 0xfffd };
	struct font_spec spec = { "Identity-H", "Japan1", NULL, NULL, NULL, NULL };
	struct font_spec unicode = { "UniJIS-UCS2-H", "Japan1", NULL, NULL, NULL, NULL };

	render_text(&picture, &spec, 20, 100, "000500060007");
	check(dark(&picture) == 0, "E: Identity without ToUnicode stays white");
	check((picture.flags & PDF_DISPLAY_SKIPPED) != 0, "E: and marks the list");

	spec.tounicode = map;
	render_text(&picture, &spec, 20, 100, "000500060007");
	render_text(&reference, &unicode, 20, 100, "65E5672C");
	check(dark(&picture) > 50, "E: Identity with ToUnicode is drawn");
	check(same(&picture, &reference), "E: a CID not in ToUnicode draws nothing");
	check((picture.flags & PDF_DISPLAY_SKIPPED) == 0, "E: a substitute marks nothing");
	check(characters_are(&spec, "000500060007", expected, 3), "G: Identity reads the text of ToUnicode");

	spec.ordering = "Identity";
	unicode.encoding = "UniGB-UCS2-H";
	unicode.ordering = "GB1";
	render_text(&picture, &spec, 20, 100, "00050006");
	render_text(&reference, &unicode, 20, 100, "65E5672C");
	check(same(&picture, &reference), "E: an Identity ordering draws with keiland-fallback");

	spec.encoding = "Identity-V";
	render_text(&picture, &spec, 100, 190, "00050006");
	check(dark(&picture) > 50, "E: Identity-V is drawn");

	spec.encoding = "Identity-H";
	spec.embedded = "broken";
	render_text(&picture, &spec, 20, 100, "00050006");
	check(same(&picture, &reference), "E: an unreadable program is substituted");
}

/* Scene 8: the other three collections. */
static void
test_collections(void)
{
	static struct picture picture;
	static const struct {
		const char *encoding;
		const char *ordering;
		const char *hex;
		uint32_t character;
	} cases[3] = {
		{ "UniGB-UCS2-H", "GB1", "4E2D", 0x4e2d },
		{ "UniCNS-UTF16-H", "CNS1", "570B", 0x570b },
		{ "UniKS-UCS2-H", "Korea1", "D55C", 0xd55c }
	};
	struct font_spec spec = { "UniGB-UCS2-H", "GB1", NULL, NULL, NULL, NULL };
	char name[64];
	int index;

	for (index = 0; index < 3; index++) {
		spec.encoding = cases[index].encoding;
		spec.ordering = cases[index].ordering;
		render_text(&picture, &spec, 20, 100, cases[index].hex);
		snprintf(name, sizeof(name), "F: %s draws", cases[index].encoding);
		check(dark(&picture) > 50, name);
		snprintf(name, sizeof(name), "G: %s reads its character", cases[index].encoding);
		check(characters_are(&spec, cases[index].hex, &cases[index].character, 1), name);
	}
}

/*
 * Korean text draws Hangul with the Hangul face (the fallback has none),
 * Chinese characters with the fallback, and a Latin letter the fallback
 * lacks with the sans.
 */
static void
test_korean(void)
{
	static struct picture picture;
	static struct picture reference;
	static const uint32_t hangul[3] = { 0xd55c, 0xad6d, 0xc5b4 };
	static const uint32_t page[4] = { 0xd55c, 0x97d3, 0x0041, 0xc5b4 };
	struct font_spec spec = { "UniKS-UCS2-H", "Korea1", NULL, NULL, NULL, NULL };
	struct font_spec embedded = { "Identity-H", "Identity", NULL, NULL, "gothic", NULL };
	struct font_spec identity = { "Identity-H", "Korea1", NULL, NULL, NULL,
	    "1 beginbfrange\n<0001> <0001> <D55C>\nendbfrange" };
	char glyphs[64];

	glyph_hex(gothic_face, hangul, 3, glyphs);
	render_text(&picture, &spec, 20, 100, "D55CAD6DC5B4");
	render_text(&reference, &embedded, 20, 100, glyphs);
	check(dark(&picture) > 150, "K: a Korean page draws its Hangul");
	check(same(&picture, &reference), "K: with the glyphs of the Hangul face");
	check((picture.flags & PDF_DISPLAY_SKIPPED) == 0, "K: nothing marked");
	render_text(&picture, &spec, 20, 100, "97D3");
	check(dark(&picture) > 50, "K: a Chinese character comes from the fallback");
	check(characters_are(&spec, "D55C97D30041C5B4", page, 4), "K: the text is read");
	render_text(&picture, &identity, 20, 100, "0001");
	render_text(&reference, &spec, 20, 100, "D55C");
	check(same(&picture, &reference), "K: an Identity font of Korea1 draws Hangul");

	spec.encoding = "UniGB-UCS2-H";
	spec.ordering = "GB1";
	render_text(&picture, &spec, 20, 100, "0041");
	check(dark(&picture) > 30, "K: a Latin letter the fallback lacks is drawn");
	render_text(&picture, &spec, 20, 100, "D55C");
	check(dark(&picture) == 0, "K: a Chinese collection has no Hangul face");
}

/* A system without the Hangul face draws what the fallback has. */
static void
test_no_hangul(void)
{
	static struct picture picture;
	struct font_spec spec = { "UniKS-UCS2-H", "Korea1", NULL, NULL, NULL, NULL };

	render_text(&picture, &spec, 20, 100, "97D3");
	check(dark(&picture) > 50, "no hangul: a Chinese character is drawn");
	render_text(&picture, &spec, 20, 100, "D55C");
	check(dark(&picture) == 0 && picture.rendered, "no hangul: Hangul stays white");
}

/* A picture of one string at (x, 100) in a given size, with an optional operator before Tj. */
static void
render_sized(struct picture *picture, const struct font_spec *spec, int size, const char *operators, int x, const char *hex)
{
	char content[512];

	snprintf(content, sizeof(content), "BT /F1 %d Tf %s %d 100 Td <%s> Tj ET", size, operators, x, hex);
	render(picture, spec, content, NULL);
}

/*
 * The national CMaps: each draws what the Uni CMap of the same characters
 * draws, takes the widths by the CIDs of its collection, and does not
 * shift what follows bytes that stand for nothing.
 */
static void
test_national(void)
{
	static struct picture picture;
	static struct picture reference;
	static struct picture other;
	static const uint32_t shift_jis_text[9] = { 0x65e5, 0x672c, 0x8a9e, 0x41, 0x42, 0x43, 0xff71, 0xff72, 0xff73 };
	static const uint32_t mapped[1] = { 'X' };
	static const struct {
		const char *encoding;
		const char *ordering;
		const char *hex;
		const char *uni_encoding;
		const char *uni_hex;
	} cases[5] = {
		{ "EUC-H", "Japan1", "C6FCCBDCB8EC", "UniJIS-UCS2-H", "65E5672C8A9E" },
		{ "H", "Japan1", "467C4B5C386C", "UniJIS-UCS2-H", "65E5672C8A9E" },
		{ "GBK-EUC-H", "GB1", "D6D0CEC4", "UniGB-UCS2-H", "4E2D6587" },
		{ "ETen-B5-H", "CNS1", "A4A4A4E5", "UniCNS-UCS2-H", "4E2D6587" },
		{ "KSCms-UHC-H", "Korea1", "C7D1B1B9", "UniKS-UCS2-H", "D55CAD6D" }
	};
	static const char *const widths = "/W [231 325 500 327 389 500]";
	struct font_spec spec = { "90ms-RKSJ-H", "Japan1", NULL, NULL, NULL, NULL };
	struct font_spec uni = { "UniJIS-UCS2-HW-H", "Japan1", NULL, NULL, NULL, NULL };
	char name[64];
	int index;

	spec.widths = widths;
	uni.widths = widths;
	render_sized(&picture, &spec, 16, "", 4, "93FA967B8CEA41424320B1B2B3");
	render_sized(&reference, &uni, 16, "", 4, "65E5672C8A9E0041004200430020FF71FF72FF73");
	check(dark(&picture) > 100, "N: 90ms-RKSJ-H draws");
	check(same(&picture, &reference), "N: as UniJIS-UCS2-HW-H does, with /W by CID");
	spec.widths = NULL;
	render_sized(&other, &spec, 16, "", 4, "93FA967B8CEA41424320B1B2B3");
	check(!same(&picture, &other), "N: without /W the half-width characters take DW");
	check(characters_are(&spec, "93FA967B8CEA41424320B1B2B3", shift_jis_text, 9), "G: 90ms-RKSJ reads the text");

	spec.tounicode = "1 beginbfchar\n<93FA> <0058>\nendbfchar";
	render_text(&picture, &spec, 20, 100, "93FA");
	spec.tounicode = NULL;
	render_text(&reference, &spec, 20, 100, "93FA");
	check(same(&picture, &reference), "N: the glyph is the coding's, not ToUnicode's");
	spec.tounicode = "1 beginbfchar\n<93FA> <0058>\nendbfchar";
	check(characters_are(&spec, "93FA", mapped, 1), "G: ToUnicode gives the text first");
	spec.tounicode = NULL;

	/* Word spacing is for a one-byte space only. */
	render_sized(&picture, &spec, 16, "20 Tw", 4, "2093FA");
	render_sized(&reference, &spec, 16, "", 24, "2093FA");
	check(same(&picture, &reference), "N: word spacing follows a one-byte space");

	for (index = 0; index < 5; index++) {
		spec.encoding = cases[index].encoding;
		spec.ordering = cases[index].ordering;
		uni.encoding = cases[index].uni_encoding;
		uni.ordering = cases[index].ordering;
		uni.widths = NULL;
		render_text(&picture, &spec, 20, 100, cases[index].hex);
		render_text(&reference, &uni, 20, 100, cases[index].uni_hex);
		snprintf(name, sizeof(name), "N: %s draws as %s", cases[index].encoding, cases[index].uni_encoding);
		check(dark(&picture) > 50 && same(&picture, &reference), name);
	}

	/* GBK-EUC's U+0020 is CID 7716, the rest of ASCII from 814. */
	spec.encoding = "GBK-EUC-H";
	spec.ordering = "GB1";
	spec.widths = "/W [7716 [500]]";
	uni.encoding = "UniGB-UCS2-H";
	uni.widths = NULL;
	render_text(&picture, &spec, 20, 100, "20D6D0");
	render_text(&reference, &uni, 20 + TEXT_SIZE / 2, 100, "4E2D");
	check(same(&picture, &reference), "N: GBK-EUC's space takes CID 7716");

	spec.widths = NULL;
	spec.encoding = "90ms-RKSJ-V";
	spec.ordering = "Japan1";
	render_text(&picture, &spec, 100, 190, "93FA93FA");
	{
		int width;
		int height;

		width = dark_width(&picture, &height);
		check(width > 0 && width <= TEXT_SIZE && height > TEXT_SIZE, "N: 90ms-RKSJ-V writes downward");
	}

	/* Bytes that stand for nothing. */
	spec.encoding = "90ms-RKSJ-H";
	render_text(&reference, &spec, 20, 100, "93FA");
	render_text(&picture, &spec, 20, 100, "93FA93");
	check(same(&picture, &reference), "N: a lone lead byte at the end draws nothing");
	render_text(&reference, &spec, 20, 100, "814093FA");
	render_text(&picture, &spec, 20, 100, "854093FA");
	check(same(&picture, &reference), "N: a pair not in the table takes its two bytes");
	spec.encoding = "GBK2K-H";
	spec.ordering = "GB1";
	render_text(&reference, &spec, 20, 100, "A1A1D6D0");
	render_text(&picture, &spec, 20, 100, "81308130D6D0");
	check(same(&picture, &reference), "N: a four-byte GB 18030 character takes four bytes");
}

/* Scene H: broken strings and fonts do not fail the page. */
static void
test_broken(void)
{
	static struct picture picture;
	static const char *const descendants[4] = { "5", "[]", "[3]", "[9 0 R]" };
	static const char *const strings[5] = { "65", "65E565", "D842DF", "D842", "000000" };
	struct font_spec spec = { "UniJIS-UCS2-H", "Japan1", NULL, NULL, NULL, NULL };
	char name[64];
	char content[256];
	int index;

	for (index = 0; index < 5; index++) {
		spec.encoding = "UniJIS-UTF16-H";
		render_text(&picture, &spec, 20, 100, strings[index]);
		snprintf(name, sizeof(name), "H: the string <%s> renders", strings[index]);
		check(picture.rendered, name);
	}
	spec.encoding = "UniJIS-UCS2-H";
	snprintf(content, sizeof(content), "BT /F1 %d Tf 20 100 Td <65E5> Tj ET", TEXT_SIZE);
	for (index = 0; index < 4; index++) {
		render(&picture, &spec, content, descendants[index]);
		snprintf(name, sizeof(name), "H: /DescendantFonts %s renders white", descendants[index]);
		check(picture.rendered && dark(&picture) == 0, name);
	}
	spec.encoding = "UniJIS-";
	render_text(&picture, &spec, 20, 100, "65E5");
	check(picture.rendered && dark(&picture) == 0 && (picture.flags & PDF_DISPLAY_SKIPPED) != 0, "H: UniJIS- alone is not read");
}

/* Scene 12: a system with no substitute face places the text and marks the list. */
static void
test_no_fonts(void)
{
	static struct picture picture;
	struct font_spec spec = { "UniJIS-UCS2-H", "Japan1", NULL, NULL, NULL, NULL };
	static const uint32_t expected[1] = { 0x65e5 };

	render_text(&picture, &spec, 20, 100, "65E5");
	check(picture.rendered && dark(&picture) == 0, "no fonts: white");
	check((picture.flags & PDF_DISPLAY_SKIPPED) != 0, "no fonts: the list is marked");
	check(characters_are(&spec, "65E5", expected, 1), "no fonts: the text is still read");
}

int
main(int argc, char **argv)
{
	if (argc < 5) {
		fprintf(stderr, "usage: %s VL DROID GOTHIC SANS [--no-fonts|--no-hangul]\n", argv[0]);
		return 2;
	}
	vl_data = read_file(argv[1], &vl_size);
	droid_data = read_file(argv[2], &droid_size);
	gothic_data = read_file(argv[3], &gothic_size);
	sans_data = read_file(argv[4], &sans_size);
	if (truetype_open(vl_data, vl_size, 0, &vl_face) != 0 ||
	    truetype_open(droid_data, droid_size, 0, &droid_face) != 0 ||
	    truetype_open(gothic_data, gothic_size, 0, &gothic_face) != 0) {
		fprintf(stderr, "cannot read the fonts\n");
		return 2;
	}
	if (argc > 5 && strcmp(argv[5], "--no-fonts") == 0) {
		test_no_fonts();
	} else if (argc > 5) {
		if (pdf_font_memory_add("keiland-fallback.ttf", droid_data, droid_size) != 0) {
			fprintf(stderr, "cannot give the fonts\n");
			return 2;
		}
		test_no_hangul();
	} else {
		if (pdf_font_memory_add("keiland.ttf", sans_data, sans_size) != 0 ||
		    pdf_font_memory_add("keiland-fallback-ja.ttf", vl_data, vl_size) != 0 ||
		    pdf_font_memory_add("keiland-fallback.ttf", droid_data, droid_size) != 0 ||
		    pdf_font_memory_add("keiland-hangul.ttf", gothic_data, gothic_size) != 0) {
			fprintf(stderr, "cannot give the fonts\n");
			return 2;
		}
		test_unicode();
		test_surrogates();
		test_widths();
		test_vertical();
		test_identity();
		test_collections();
		test_korean();
		test_national();
		test_broken();
	}
	printf("libpdf-cjk-host-test: %s (%d failed)\n", failures == 0 ? "PASS" : "FAIL", failures);
	return failures == 0 ? 0 : 1;
}
