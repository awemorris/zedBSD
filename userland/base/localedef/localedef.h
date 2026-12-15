/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the internal types shared by the parts of the localedef command.
 */

#ifndef KERN_USERLAND_LOCALEDEF_LOCALEDEF_H
#define KERN_USERLAND_LOCALEDEF_LOCALEDEF_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * The exit status of the command (XCU localedef).  Anything above 3 means
 * that an error was found and that no locale was written.
 */
#define LOCALEDEF_EXIT_OK	0	/* the locale was written */
#define LOCALEDEF_EXIT_WARNING	1	/* the locale was written despite warnings */
#define LOCALEDEF_EXIT_LIMIT	2	/* a limit was exceeded or a code set is unsupported */
#define LOCALEDEF_EXIT_ERROR	4	/* an error was found; nothing was written */

/*
 * The most symbolic names a character map may define.
 *
 * Every name costs memory in the table that translates names to code points,
 * so a map that defines more is refused instead of grown without bound.
 */
#define CHARMAP_SYMBOL_MAX	65536U

/*
 * The coded character sets that the command can write a locale in.
 *
 * A locale record stores its strings in one of these, so a name or an
 * encoding of any other set cannot be turned into bytes of the record.
 */
enum charmap_codeset {
	CHARMAP_CODESET_ASCII,
	CHARMAP_CODESET_UTF8
};

/* What a failed charmap operation means for the exit status. */
enum charmap_status {
	CHARMAP_OK,
	CHARMAP_ERROR,		/* a syntax or input error: exit 4 */
	CHARMAP_UNSUPPORTED	/* an unsupported code set or a limit: exit 2 */
};

/* What charmap_encode reports when it cannot write a code point. */
#define CHARMAP_ENCODE_UNREPRESENTABLE	(-1)	/* the code set has no such character */
#define CHARMAP_ENCODE_INVALID		(-2)	/* not a character at all (NUL, a surrogate, beyond 10FFFF) */

/*
 * One symbolic name of a character map and the character it stands for.
 *
 * The character is the code point of the encoding in the map's own code
 * set, so a name can be rewritten into any code set the command supports.
 */
struct charmap_symbol {
	char *name;
	uint32_t codepoint;
	unsigned long line;
};

/*
 * A character map: the table that turns the symbolic names of a locale
 * source into characters.
 *
 * It is either the one the command knows without a file (the portable
 * character set and the <Uxxxx> names) or the contents of a map file.  The
 * symbols are kept sorted by name, so a lookup is a binary search.
 */
struct charmap {
	enum charmap_codeset codeset;
	int has_codeset;
	unsigned long mb_cur_max;
	unsigned long mb_cur_min;
	int escape_char;
	int comment_char;
	struct charmap_symbol *symbols;
	size_t count;
	size_t capacity;
	int warnings;
};

void charmap_init(struct charmap *map);
void charmap_free(struct charmap *map);
int charmap_codeset_find(const char *name, enum charmap_codeset *codeset);
const char *charmap_codeset_name(enum charmap_codeset codeset);
int charmap_builtin(struct charmap *map);
enum charmap_status charmap_load(struct charmap *map, const char *path);
int charmap_lookup(const struct charmap *map, const char *name, size_t length, uint32_t *codepoint);
int charmap_encode(enum charmap_codeset codeset, uint32_t codepoint, char *output);

/*
 * What the reader of the LC_CTYPE keywords reports about one keyword.
 *
 * NOT_CTYPE means the keyword is none of its own, so the caller tries the
 * other keywords.  LIMIT is an implementation limit passed (exit status 2).
 */
enum ctype_status {
	CTYPE_OK,
	CTYPE_NOT_CTYPE,
	CTYPE_ERROR,
	CTYPE_LIMIT
};

/* The binary tables of LC_CTYPE, in the order of the keys of the record. */
#define CTYPE_TABLE_COUNT	4U

struct ctype_source;

struct ctype_source *ctype_source_new(void);
void ctype_source_free(struct ctype_source *ctype);
enum ctype_status ctype_keyword(struct ctype_source *ctype, const struct charmap *map, int escape, const char *keyword, const char *value);
enum ctype_status ctype_finish(struct ctype_source *ctype, unsigned char *tables[CTYPE_TABLE_COUNT], size_t sizes[CTYPE_TABLE_COUNT]);

/*
 * What the reader of the LC_COLLATE lines reports about one line.
 *
 * NOT_COLLATE means the keyword is none of its own, so the caller tries the
 * other keywords.  LIMIT is an implementation limit passed (exit status 2).
 */
enum collate_status {
	COLLATE_OK,
	COLLATE_NOT_COLLATE,
	COLLATE_ERROR,
	COLLATE_LIMIT
};

/*
 * The most levels of weights a locale may have.  It is the value of
 * COLL_WEIGHTS_MAX of the C library the locales are read by.
 */
#define COLLATE_LEVEL_MAX	2U

/* The binary tables of LC_COLLATE, in the order of the keys of the record: header, characters, elements. */
#define COLLATE_TABLE_COUNT	3U

struct collate_source;

struct collate_source *collate_source_new(void);
void collate_source_free(struct collate_source *collate);
enum collate_status collate_keyword(struct collate_source *collate, const struct charmap *map, int escape, const char *keyword, const char *value);
enum collate_status collate_finish(struct collate_source *collate, const struct charmap *map, unsigned char *tables[COLLATE_TABLE_COUNT], size_t sizes[COLLATE_TABLE_COUNT], int *warnings);

#endif
