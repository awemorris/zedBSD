/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A face's companions: the files a desktop installs beside its font,
 * which the face draws with as if they were one font.
 *
 * The bold companion holds the face's own glyphs in a bold weight, in
 * the same order (the desktop's Mahora Regular and Mahora Bold):
 * while the face is bold, a glyph of its own is drawn from it as it
 * is, not widened.  The next companion draws the characters the face
 * lacks (the desktop's monospaced fallback, for the characters Mahora
 * does not have): truetype_glyph_index finds
 * them there and numbers them after the face's own glyphs, and every
 * call given such a number draws from the companion at the face's
 * size and weight (widened when bold).  The calls in design units
 * scale a companion's units to the face's em.  A caller that has the font of
 * the Latin, Greek and Cyrillic letters takes those letters from it instead
 * (truetype_script_letter): the monospaced companion would space them wider
 * than the letters around them.
 *
 * The face's line (truetype_metrics, truetype_design_metrics) stays
 * its own, so that whether a companion is installed never moves a
 * layout.  A companion that cannot be read is left out: the face
 * draws what it has.
 */

#include "internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _MSC_VER
#include <io.h>
#else
#include <unistd.h>
#endif

/* The largest companion file read, in bytes. */
#define COMPANION_FILE_MAX	(64U * 1024U * 1024U)

/*
 * The flags of a companion's open.  The Windows C runtime has no
 * close-on-exec and opens a file in text mode (turning CR LF into LF and
 * stopping at a ^Z) unless told O_BINARY; a system without one of the
 * flags gets 0 for it.
 */
#ifndef O_CLOEXEC
#define O_CLOEXEC	0
#endif
#ifndef O_BINARY
#define O_BINARY	0
#endif

/* A range of code points, from first to last. */
struct companion_span {
	uint32_t first;
	uint32_t last;
};

/*
 * The blocks of the Latin, Greek and Cyrillic letters, from first to last:
 * Latin-1 to the modifier letters; Greek, Coptic and Cyrillic; Cyrillic
 * Extended-C; the phonetic extensions; Latin Extended Additional and Greek
 * Extended; Latin Extended-C; Cyrillic Extended-A and -B; Latin Extended-D and
 * -E.  The combining marks (U+0300 to U+036F) are left out: a mark stands on a
 * letter of another font.
 */
static const struct companion_span companion_letters[] = {
	{ 0x00a0U, 0x02ffU },
	{ 0x0370U, 0x052fU },
	{ 0x1c80U, 0x1c8fU },
	{ 0x1d00U, 0x1dbfU },
	{ 0x1e00U, 0x1fffU },
	{ 0x2c60U, 0x2c7fU },
	{ 0x2de0U, 0x2dffU },
	{ 0xa640U, 0xa69fU },
	{ 0xa720U, 0xa7ffU },
	{ 0xab30U, 0xab6fU }
};

static int companion_open(const char *path, struct truetype_face **face);
static int companion_same_widths(const struct truetype_face *face, const struct truetype_face *bold);
static int companion_read(const char *path, void **data, size_t *size);

/*
 * Opens a face's companions from their files: bold_path, the same glyphs in
 * a bold weight, and next_path, the face that draws the characters this one
 * lacks.  Either may be NULL.  A file that is missing or unreadable, and a
 * bold face whose glyphs are not the face's (another count, em or width:
 * Mahora Bold is no bold of Mahora Mono), is left out.  Returns 0, or EINVAL for a missing face or one that has
 * companions already.
 */
int
truetype_open_companions(
	struct truetype_face *face,
	const char *bold_path,
	const char *next_path)
{
	struct truetype_face *bold;
	struct truetype_face *next;
	int error;
	int same;

	/* A face without companions yet. */
	if (face == NULL)
		return EINVAL;
	if (face->bold_face != NULL || face->next != NULL)
		return EINVAL;

	/* The bold face, kept only when its glyphs are the face's own. */
	bold = NULL;
	if (bold_path != NULL) {
		error = companion_open(bold_path, &bold);
		if (error != 0)
			bold = NULL;
	}
	if (bold != NULL) {
		same = companion_same_widths(face, bold);
		if (!same) {
			truetype_close(bold);
			bold = NULL;
		}
	}

	/* The face for the characters this one lacks. */
	next = NULL;
	if (next_path != NULL) {
		error = companion_open(next_path, &next);
		if (error != 0)
			next = NULL;
	}

	/* Both take the face's size and weight from now on (the bold face draws without widening). */
	if (bold != NULL)
		bold->pixels = face->pixels;
	if (next != NULL) {
		next->pixels = face->pixels;
		next->bold = face->bold;
	}

	/* Succeeded: the face draws with them. */
	face->bold_face = bold;
	face->next = next;
	return 0;
}

/*
 * Tells whether a glyph number of a face is drawn from its bold companion
 * while the face is bold (1: drawn as it is, not widened), or not (0: a
 * glyph of the next companion's, or a face without a bold one).
 */
int
truetype_glyph_bold_face(
	const struct truetype_face *face,
	unsigned glyph)
{
	/* A face without a bold companion, or a glyph not of its own. */
	if (face == NULL || face->bold_face == NULL)
		return 0;
	if (glyph >= face->glyph_count)
		return 0;

	/* Succeeded: the bold companion has the glyph. */
	return 1;
}

/*
 * Names the script whose font draws a letter that a face has only from its
 * next companion, or TRUETYPE_SCRIPT_NONE.  glyph is the face's glyph of the
 * code point (truetype_glyph_index).
 */
enum truetype_script
truetype_script_letter(
	const struct truetype_face *face,
	unsigned glyph,
	uint32_t code_point)
{
	unsigned narrow_glyph;
	unsigned wide_glyph;
	size_t index;
	int narrow;
	int wide;
	int error;

	/* The ASCII letters are every face's own. */
	if (code_point < companion_letters[0].first)
		return TRUETYPE_SCRIPT_NONE;

	/* Only a glyph that is not the face's own, of a face with a next companion. */
	if (face == NULL || face->next == NULL)
		return TRUETYPE_SCRIPT_NONE;
	if (glyph != 0U && glyph < face->glyph_count)
		return TRUETYPE_SCRIPT_NONE;

	/* The block the code point is in. */
	for (index = 0; index < sizeof(companion_letters) / sizeof(companion_letters[0]); index++) {
		if (code_point >= companion_letters[index].first && code_point <= companion_letters[index].last)
			break;
	}
	if (index == sizeof(companion_letters) / sizeof(companion_letters[0]))
		return TRUETYPE_SCRIPT_NONE;

	/* A monospaced face, whose i is as wide as its M, keeps the companion's letter, which is as wide too. */
	narrow_glyph = truetype_glyph_index(face, 'i');
	wide_glyph = truetype_glyph_index(face, 'M');
	error = truetype_glyph_design_advance(face, narrow_glyph, &narrow);
	if (error != 0)
		return TRUETYPE_SCRIPT_NONE;
	error = truetype_glyph_design_advance(face, wide_glyph, &wide);
	if (error != 0)
		return TRUETYPE_SCRIPT_NONE;
	if (narrow == wide)
		return TRUETYPE_SCRIPT_NONE;

	/* The font of the Latin, Greek and Cyrillic letters. */
	return TRUETYPE_SCRIPT_LATIN;
}

/*
 * Finds the face that draws a glyph number of a face: a number past the
 * face's own glyphs is the next companion's (less the face's count), and
 * while the face is bold, one of its own is its bold companion's.  *glyph
 * becomes the number in the face found.
 */
struct truetype_face *
truetype_resolve(
	struct truetype_face *face,
	unsigned *glyph)
{
	/* Past each face's own glyphs, into the next one. */
	while (*glyph >= face->glyph_count && face->next != NULL) {
		*glyph -= face->glyph_count;
		face = face->next;
	}

	/* A glyph of the face's own, drawn bold: the bold face's. */
	if (face->bold != 0U && face->bold_face != NULL)
		face = face->bold_face;

	/* Succeeded: the face that draws it. */
	return face;
}

/*
 * The same as truetype_resolve, for the calls that only read a face.
 */
const struct truetype_face *
truetype_resolve_const(
	const struct truetype_face *face,
	unsigned *glyph)
{
	/* Past each face's own glyphs, into the next one. */
	while (*glyph >= face->glyph_count && face->next != NULL) {
		*glyph -= face->glyph_count;
		face = face->next;
	}

	/* A glyph of the face's own, drawn bold: the bold face's. */
	if (face->bold != 0U && face->bold_face != NULL)
		face = face->bold_face;

	/* Succeeded: the face that draws it. */
	return face;
}

/* Tells whether a bold face has the face's glyphs: as many, in the same em, each as wide (1), or not (0). */
static int
companion_same_widths(
	const struct truetype_face *face,
	const struct truetype_face *bold)
{
	unsigned glyph;
	int regular_width;
	int bold_width;
	int error;

	/* The same count and em. */
	if (bold->glyph_count != face->glyph_count)
		return 0;
	if (bold->units_per_em != face->units_per_em)
		return 0;

	/* Each glyph as wide in both. */
	for (glyph = 0; glyph < face->glyph_count; glyph++) {
		error = truetype_glyph_design_advance(face, glyph, &regular_width);
		if (error != 0)
			return 0;
		error = truetype_glyph_design_advance(bold, glyph, &bold_width);
		if (error != 0)
			return 0;
		if (regular_width != bold_width)
			return 0;
	}

	/* Succeeded: the bold face draws the same glyphs. */
	return 1;
}

/* Opens a companion's file as a face that owns the bytes it reads. */
static int
companion_open(
	const char *path,
	struct truetype_face **face)
{
	void *data;
	size_t size;
	int error;

	/* The whole file. */
	data = NULL;
	size = 0;
	error = companion_read(path, &data, &size);
	if (error != 0)
		return error;

	/* Its face, which frees the bytes when it closes. */
	error = truetype_open(data, size, 0U, face);
	if (error != 0) {
		free(data);
		return error;
	}
	(*face)->owned = data;

	/* Succeeded: the companion is open. */
	return 0;
}

/* Reads a whole file into memory of its own (at most COMPANION_FILE_MAX bytes). */
static int
companion_read(
	const char *path,
	void **data,
	size_t *size)
{
	struct stat status;
	unsigned char *bytes;
	size_t length;
	ssize_t got;
	int descriptor;
	int error;

	/* The file. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_BINARY);
	if (descriptor < 0)
		return errno;

	/* Its size, which has to be a font's. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		close(descriptor);
		return error;
	}
	if (status.st_size <= 0 || (unsigned long long)status.st_size > COMPANION_FILE_MAX) {
		close(descriptor);
		return EINVAL;
	}
	length = (size_t)status.st_size;

	/* The memory for it. */
	bytes = malloc(length);
	if (bytes == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Every byte, as the reads return them. */
	*size = 0;
	while (*size < length) {
		got = read(descriptor, bytes + *size, length - *size);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		*size += (size_t)got;
	}
	close(descriptor);

	/* A file that ended early (it changed while read). */
	if (*size != length) {
		free(bytes);
		return EIO;
	}

	/* Succeeded: the caller owns the bytes. */
	*data = bytes;
	return 0;
}
