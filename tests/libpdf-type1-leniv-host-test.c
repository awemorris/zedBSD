/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libpdf's Type 1 font reader with lenIV = 4, 0, and -1.
 *
 * Builds minimal synthetic Type 1 font programs in memory (Adobe Type 1 Font
 * Format, Version 1.1: Section 5.1 "Private Dictionary" and Section 7.2
 * "Charstring Encryption") with a subroutine and a glyph outline, and verifies
 * that lenIV = 4 (encrypted with 4 random bytes), lenIV = 0 (encrypted with 0
 * random bytes), and lenIV = -1 (unencrypted charstrings and subroutines) all
 * yield the same advance width and path steps.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "charstrings.h"

#define EEXEC_KEY 55665U
#define CHARSTRING_KEY 4330U
#define CRYPT_C1 52845U
#define CRYPT_C2 22719U

struct path_step {
	enum pdf_path_verb verb;
	double coords[6];
	size_t count;
};

struct path_record {
	struct path_step steps[32];
	size_t count;
	int overflow;
};

struct byte_buf {
	unsigned char *data;
	size_t size;
	size_t cap;
};

static int
buf_append(struct byte_buf *buf, const void *src, size_t n)
{
	unsigned char *grown;
	size_t cap;

	if (n == 0)
		return 0;
	if (buf->size + n > buf->cap) {
		cap = buf->cap == 0 ? 1024 : buf->cap * 2;
		while (cap < buf->size + n)
			cap *= 2;
		grown = realloc(buf->data, cap);
		if (grown == NULL)
			return -1;
		buf->data = grown;
		buf->cap = cap;
	}
	memcpy(buf->data + buf->size, src, n);
	buf->size += n;
	return 0;
}

static int
buf_append_str(struct byte_buf *buf, const char *s)
{
	return buf_append(buf, s, strlen(s));
}

static void
encrypt_bytes(unsigned char *data, size_t size, unsigned initial_key)
{
	unsigned key;
	unsigned char cipher;
	size_t i;

	key = initial_key;
	for (i = 0; i < size; i++) {
		cipher = (unsigned char)(data[i] ^ (key >> 8));
		data[i] = cipher;
		key = ((cipher + key) * CRYPT_C1 + CRYPT_C2) & 0xffffU;
	}
}

static int
append_charstring_entry(
	struct byte_buf *priv,
	const char *prefix,
	const unsigned char *plain,
	size_t plain_len,
	int len_iv,
	const char *suffix)
{
	unsigned char encoded[128];
	char header[128];
	size_t total;
	size_t iv_len;
	size_t i;

	iv_len = len_iv > 0 ? (size_t)len_iv : 0;
	total = iv_len + plain_len;
	if (total > sizeof(encoded))
		return -1;

	for (i = 0; i < iv_len; i++)
		encoded[i] = (unsigned char)(0x55U + i * 17U);
	memcpy(encoded + iv_len, plain, plain_len);

	/* Adobe Type 1 Font Format, Section 7.2: lenIV >= 0 encrypts; lenIV == -1 does not. */
	if (len_iv >= 0)
		encrypt_bytes(encoded, total, CHARSTRING_KEY);

	snprintf(header, sizeof(header), "%s %zu RD ", prefix, total);
	if (buf_append_str(priv, header) != 0)
		return -1;
	if (buf_append(priv, encoded, total) != 0)
		return -1;
	if (buf_append_str(priv, suffix) != 0)
		return -1;
	return 0;
}

/*
 * Builds a minimal Type 1 font program with:
 * - FontMatrix [0.001 0 0 0.001 0 0]
 * - /Subrs 1 array, Subr 0 = hlineto(200); return
 * - /CharStrings:
 *   /.notdef: hsbw(0, 250); endchar
 *   /A: hsbw(50, 500); rmoveto(0, 0); 0 callsubr; vlineto(300); hlineto(-200); closepath; endchar
 */
static int
build_synthetic_type1(int len_iv, struct byte_buf *out)
{
	/* Subr 0: 200 hlineto return */
	static const unsigned char subr0[] = {
		247, 92, /* 200 */
		6,       /* hlineto */
		11       /* return */
	};
	/* /.notdef: 0 250 hsbw endchar */
	static const unsigned char cs_notdef[] = {
		139,      /* 0 */
		247, 142, /* 250 */
		13,       /* hsbw */
		14        /* endchar */
	};
	/* /A: 50 500 hsbw 0 0 rmoveto 0 callsubr 300 vlineto -200 hlineto closepath endchar */
	static const unsigned char cs_a[] = {
		189,      /* 50 */
		248, 136, /* 500 */
		13,       /* hsbw */
		139, 139, /* 0, 0 */
		21,       /* rmoveto */
		139,      /* 0 */
		10,       /* callsubr */
		247, 192, /* 300 */
		7,        /* vlineto */
		251, 92,  /* -200 */
		6,        /* hlineto */
		9,        /* closepath */
		14        /* endchar */
	};
	struct byte_buf priv;
	char line[64];
	char hex[3];
	size_t i;

	memset(&priv, 0, sizeof(priv));
	memset(out, 0, sizeof(*out));

	/* Clear-text portion. */
	if (buf_append_str(out,
		"%!PS-AdobeFont-1.0: SynthType1 001.000\n"
		"11 dict begin\n"
		"/FontName /SynthType1 def\n"
		"/FontType 1 def\n"
		"/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n"
		"/Encoding StandardEncoding def\n"
		"currentdict end\n"
		"currentfile eexec\n") != 0) {
		free(out->data);
		return -1;
	}

	/* Four random bytes at the start of eexec plaintext. */
	if (buf_append(&priv, "\x12\x34\x56\x78", 4) != 0)
		goto fail;
	if (buf_append_str(&priv,
		"dup /Private 8 dict dup begin\n"
		"/RD {string currentfile exch readstring pop} executeonly def\n"
		"/ND {noaccess def} executeonly def\n"
		"/NP {noaccess put} executeonly def\n") != 0)
		goto fail;

	snprintf(line, sizeof(line), "/lenIV %d def\n", len_iv);
	if (buf_append_str(&priv, line) != 0)
		goto fail;

	if (buf_append_str(&priv, "/Subrs 1 array\n") != 0)
		goto fail;
	if (append_charstring_entry(&priv, "dup 0", subr0, sizeof(subr0), len_iv, " NP\n") != 0)
		goto fail;
	if (buf_append_str(&priv, "ND\n2 index /CharStrings 2 dict dup begin\n") != 0)
		goto fail;
	if (append_charstring_entry(&priv, "/.notdef", cs_notdef, sizeof(cs_notdef), len_iv, " ND\n") != 0)
		goto fail;
	if (append_charstring_entry(&priv, "/A", cs_a, sizeof(cs_a), len_iv, " ND\n") != 0)
		goto fail;
	if (buf_append_str(&priv, "end\nend\nreadonly put\nnoaccess put\ndup/FontName get exch definefont pop\nmark currentfile closefile\n") != 0)
		goto fail;

	/* Encrypt eexec block and emit as hexadecimal text. */
	encrypt_bytes(priv.data, priv.size, EEXEC_KEY);
	for (i = 0; i < priv.size; i++) {
		snprintf(hex, sizeof(hex), "%02x", priv.data[i]);
		if (buf_append(out, hex, 2) != 0)
			goto fail;
	}
	if (buf_append_str(out, "\n") != 0)
		goto fail;

	free(priv.data);
	return 0;

fail:
	free(priv.data);
	free(out->data);
	out->data = NULL;
	out->size = 0;
	return -1;
}

static int
record_emit(
	void *context,
	enum pdf_path_verb verb,
	const double *coordinates,
	size_t count)
{
	struct path_record *rec;
	struct path_step *step;
	size_t i;

	rec = (struct path_record *)context;
	if (rec->count >= 32) {
		rec->overflow = 1;
		return 0;
	}
	step = &rec->steps[rec->count++];
	step->verb = verb;
	step->count = count;
	for (i = 0; i < count * 2 && i < 6; i++)
		step->coords[i] = coordinates[i];
	return 0;
}

static int
near(double a, double b)
{
	return fabs(a - b) < 1e-9;
}

static int
check_len_iv(int len_iv)
{
	struct byte_buf font_data;
	struct pdf_charstrings *font;
	struct path_record rec;
	unsigned glyph;
	double advance;
	int err;

	if (build_synthetic_type1(len_iv, &font_data) != 0) {
		fprintf(stderr, "FAIL lenIV=%d: build_synthetic_type1\n", len_iv);
		return 1;
	}

	font = NULL;
	err = pdf_type1_open(font_data.data, font_data.size, 0, &font);
	if (err != 0 || font == NULL) {
		fprintf(stderr, "FAIL lenIV=%d: pdf_type1_open returned %d\n", len_iv, err);
		free(font_data.data);
		return 1;
	}

	glyph = 0;
	err = pdf_charstrings_find(font, (const unsigned char *)"A", 1, &glyph);
	if (err != 0) {
		fprintf(stderr, "FAIL lenIV=%d: glyph /A not found (%d)\n", len_iv, err);
		pdf_charstrings_close(font);
		free(font_data.data);
		return 1;
	}

	memset(&rec, 0, sizeof(rec));
	advance = 0.0;
	err = pdf_charstrings_outline(font, glyph, record_emit, &rec, &advance);
	pdf_charstrings_close(font);
	free(font_data.data);

	if (err != 0) {
		fprintf(stderr, "FAIL lenIV=%d: pdf_charstrings_outline returned %d\n", len_iv, err);
		return 1;
	}
	if (rec.overflow || rec.count != 5) {
		fprintf(stderr, "FAIL lenIV=%d: expected 5 path steps, got %zu (overflow=%d, advance=%.6f)\n",
			len_iv, rec.count, rec.overflow, advance);
		return 1;
	}
	if (!near(advance, 0.500)) {
		fprintf(stderr, "FAIL lenIV=%d: expected advance 0.500, got %.6f\n", len_iv, advance);
		return 1;
	}
	if (rec.steps[0].verb != PDF_PATH_MOVE || rec.steps[0].count != 1 ||
	    !near(rec.steps[0].coords[0], 0.050) || !near(rec.steps[0].coords[1], 0.000)) {
		fprintf(stderr, "FAIL lenIV=%d: step 0 mismatch (verb=%d count=%zu x=%.6f y=%.6f)\n",
			len_iv, rec.steps[0].verb, rec.steps[0].count, rec.steps[0].coords[0], rec.steps[0].coords[1]);
		return 1;
	}
	if (rec.steps[1].verb != PDF_PATH_LINE || rec.steps[1].count != 1 ||
	    !near(rec.steps[1].coords[0], 0.250) || !near(rec.steps[1].coords[1], 0.000)) {
		fprintf(stderr, "FAIL lenIV=%d: step 1 (from Subr 0) mismatch (verb=%d count=%zu x=%.6f y=%.6f)\n",
			len_iv, rec.steps[1].verb, rec.steps[1].count, rec.steps[1].coords[0], rec.steps[1].coords[1]);
		return 1;
	}
	if (rec.steps[2].verb != PDF_PATH_LINE || rec.steps[2].count != 1 ||
	    !near(rec.steps[2].coords[0], 0.250) || !near(rec.steps[2].coords[1], 0.300)) {
		fprintf(stderr, "FAIL lenIV=%d: step 2 mismatch (verb=%d count=%zu x=%.6f y=%.6f)\n",
			len_iv, rec.steps[2].verb, rec.steps[2].count, rec.steps[2].coords[0], rec.steps[2].coords[1]);
		return 1;
	}
	if (rec.steps[3].verb != PDF_PATH_LINE || rec.steps[3].count != 1 ||
	    !near(rec.steps[3].coords[0], 0.050) || !near(rec.steps[3].coords[1], 0.300)) {
		fprintf(stderr, "FAIL lenIV=%d: step 3 mismatch (verb=%d count=%zu x=%.6f y=%.6f)\n",
			len_iv, rec.steps[3].verb, rec.steps[3].count, rec.steps[3].coords[0], rec.steps[3].coords[1]);
		return 1;
	}
	if (rec.steps[4].verb != PDF_PATH_CLOSE || rec.steps[4].count != 0) {
		fprintf(stderr, "FAIL lenIV=%d: step 4 mismatch (verb=%d count=%zu)\n",
			len_iv, rec.steps[4].verb, rec.steps[4].count);
		return 1;
	}

	printf("ok lenIV=%d advance=%.3f steps=%zu\n", len_iv, advance, rec.count);
	return 0;
}

int
main(void)
{
	int status;

	status = 0;
	status |= check_len_iv(4);
	status |= check_len_iv(0);
	status |= check_len_iv(-1);

	if (status == 0)
		printf("libpdf-type1-leniv-host-test: PASS\n");
	else
		printf("libpdf-type1-leniv-host-test: FAIL\n");
	return status;
}
