/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The index of one directory of licenses.
 *
 * A directory under /usr/share/licenses (and, for added packages,
 * /usr/local/share/licenses) holds the license texts of one package or of
 * one license, and beside them a small file named +LICENSE that says what
 * the texts cover (licenses(5) is its form).  This part turns the bytes of
 * that file, together with the list of what the directory holds, into a
 * table of items.  It draws nothing, opens no file and starts no thread:
 * the caller reads the directory and the files, so the host tests build
 * licenses.c alone (tests/license-index/ holds their examples).
 *
 * A fault of an index drops as little as can be and never hides a text.
 * A wrong item is dropped and counted; a file that only dropped items
 * named is reported with the files that no item names.  A directory with
 * no usable index has no items, and everything it holds is reported that
 * way.
 *
 * The strings are not made safe to draw.  The names of others are the
 * bytes the directory gave: they may hold newlines and other control
 * characters, and bytes that are not UTF-8.  The strings of an item are
 * UTF-8 with no byte below 0x20 and no 0x7f, but the C1 controls (U+0080
 * to U+009F) and the controls of text direction pass.  Whoever draws any
 * of them cleans them first.
 */

#ifndef SETTINGS_LICENSES_H
#define SETTINGS_LICENSES_H

#include <stddef.h>

/* The name of the index in its directory. */
#define SE_LICENSE_INDEX_NAME	"+LICENSE"

/* The most bytes of one line (without its newline) and of the whole index. */
#define SE_LICENSE_LINE_MAX	1023
#define SE_LICENSE_INDEX_MAX	65536

/* The most items one index holds, the wrong ones counted. */
#define SE_LICENSE_ITEM_MAX	256

/*
 * What a name in a directory of licenses is.  The caller finds it without
 * following a link; only SE_LICENSE_FILE has a text to show.
 */
enum se_license_kind {
	SE_LICENSE_FILE,
	SE_LICENSE_UNREADABLE,
	SE_LICENSE_LINK,
	SE_LICENSE_DIRECTORY,
	SE_LICENSE_SPECIAL
};

/* One name of a directory of licenses, and what it is. */
struct se_license_entry {
	const char *name;
	enum se_license_kind kind;
};

/*
 * One thing that has a license, as an index tells it.  version, www and
 * note are "" when the index gives none.  files are the texts in the order
 * the index names them, extras the files beside them that hold no terms.
 * The strings live as long as the table that holds the item.
 */
struct se_license_item {
	const char *name;
	const char *version;
	const char *license;
	const char *www;
	const char *note;
	struct se_license_entry *files;
	size_t file_count;
	struct se_license_entry *extras;
	size_t extra_count;
};

/*
 * One directory of licenses, read.  indexed is 0 when it has no usable
 * index; there are no items then.  others are the names that no item
 * names (every name of the directory, +LICENSE among them, when indexed is
 * 0), in the order of their bytes; an index that could not be read is
 * among them as SE_LICENSE_UNREADABLE.
 *
 * dropped_count is the number of items that a fault dropped, at most
 * SE_LICENSE_ITEM_MAX.  It is not 0 with indexed 0 when every item was
 * wrong, and it is 0 when the index could not be used as a whole.  An item
 * whose files other items name too leaves no trace but this count.
 *
 * text and names hold the strings that the items and the others point to,
 * and belong to the table.
 */
struct se_license_table {
	int indexed;
	struct se_license_item *items;
	size_t item_count;
	struct se_license_entry *others;
	size_t other_count;
	size_t dropped_count;
	char *text;
	char *names;
};

/*
 * The whole bytes of one license text, for comparing two items.  bytes is
 * NULL when the file was not read whole.
 */
struct se_license_text {
	const char *bytes;
	size_t length;
};

/*
 * Reads one directory of licenses into a table.
 *
 * index is the bytes of +LICENSE, or NULL when there is none or it was not
 * read; reading SE_LICENSE_INDEX_MAX + 1 bytes of a longer one is enough
 * for it to be refused.  entries are the names the directory holds, "."
 * and ".." left out, in any order; the table does not point into them or
 * into index.  Returns 0 (with or without an index) or ENOMEM, and leaves
 * the table empty on failure.
 */
int se_license_table_read(struct se_license_table *table, const char *index, size_t length, const struct se_license_entry *entries, size_t entry_count);

/* Frees what a table holds and leaves it empty; an empty table may be freed again. */
void se_license_table_free(struct se_license_table *table);

/*
 * Tells whether two items are shown as one: the same name, version,
 * license, www and note, the same texts byte for byte in their order, and
 * no extra files.  The texts arrays have one element for each file of their
 * item.  The caller asks only about items of different directories under
 * the same root.  Returns 1 when they are one, 0 when not.
 */
int se_license_item_same(const struct se_license_item *item, const struct se_license_text *texts, const struct se_license_item *other, const struct se_license_text *other_texts);

#endif
