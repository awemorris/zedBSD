/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's bookmarks (bookmark.c, bookmark-store.c): a tree of folders
 * and pages kept as one line of text each, after one line of header, and the
 * changes made to it.  bookmark.c touches no file and no window, so that a
 * host test runs it; bookmark-store.c applies changes to the file of the
 * library's folder under the folder's lock.
 *
 * A file of version 1 ('F' a folder, 'B' a page, the parent 0 the root):
 *   keiland-bookmarks 1 <generation> <bar 0|1> <last folder added to> <next id>
 *   F<TAB><id><TAB><parent><TAB><added, ms><TAB><title>
 *   B<TAB><id><TAB><parent><TAB><added, ms><TAB><url><TAB><title>
 * A folder comes before what is in it, and the lines of one folder's items
 * are in the order they show.
 */

#ifndef KEILAND_BROWSER_SHELL_BOOKMARK_H
#define KEILAND_BROWSER_SHELL_BOOKMARK_H

#include <stddef.h>
#include <stdint.h>

/* In a change's parent: the folder the change of this number (in the same call) made. */
#define BOOKMARK_MADE		0x80000000U

/* The version of the file's form. */
#define BOOKMARK_VERSION	1U

/* The id of the root, which no line has. */
#define BOOKMARK_ROOT		0U

/* The most bookmarks and folders, and how deep they go (a child of the root is 1). */
#define BOOKMARK_MOST		20000U
#define BOOKMARK_DEEPEST	32U

/* One bookmark (url) or folder (url NULL). */
struct bookmark {
	uint32_t id;
	uint32_t parent;
	int64_t added_ms;
	char *url;
	char *title;
};

/* All of them, a folder before what is in it, and those of one folder in their order. */
struct bookmark_list {
	struct bookmark *items;
	size_t count;
	size_t room;
	uint64_t generation;	/* the file's, which grows as it is written anew */
	uint32_t next_id;
	uint32_t last_folder;	/* the folder the last addition went to */
	int bar;		/* the bar of bookmarks shows */
	size_t skipped;		/* lines that could not be read */
};

/* How a reading of another browser's file of bookmarks went, for what is said. */
enum bookmark_import {
	BOOKMARK_IMPORTED,		/* the bookmarks are in */
	BOOKMARK_IMPORT_TOO_MANY,	/* more than are kept */
	BOOKMARK_IMPORT_NONE,		/* the file has no bookmark */
	BOOKMARK_IMPORT_UNREADABLE,	/* the file is too large or cannot be read */
	BOOKMARK_IMPORT_FAILED		/* anything else */
};

/* The kinds of change. */
enum bookmark_change_kind {
	BOOKMARK_ADD,		/* parent, before, url (NULL: a folder), title, when_ms */
	BOOKMARK_EDIT,		/* id, url (NULL: kept), title */
	BOOKMARK_MOVE,		/* id, parent, before */
	BOOKMARK_REMOVE,	/* id */
	BOOKMARK_BAR		/* bar */
};

/* One change to the tree; its words are the caller's. */
struct bookmark_change {
	enum bookmark_change_kind kind;
	uint32_t id;		/* also the one BOOKMARK_ADD made */
	uint32_t parent;
	uint32_t before;	/* the one it goes before, or 0 for the last place */
	int64_t when_ms;
	const char *url;
	const char *title;
	int bar;
};

/*
 * Reads a file's bytes into a list the caller has set to zero.  Lines that
 * cannot be read are counted in the list and skipped.  Returns 0, ENOTSUP for
 * another version, or ENOMEM.
 */
int bookmark_parse(struct bookmark_list *list, const char *data, size_t length);

/* Writes a list as a whole file's bytes; the caller frees *text.  Returns 0 or ENOMEM. */
int bookmark_text(const struct bookmark_list *list, char **text, size_t *length);

/*
 * Makes one change.  Returns 0; ENOENT for an id that is not there, EINVAL
 * for what cannot be done, ENOSPC beyond the most kept or the deepest, or
 * ENOMEM.  The list is changed only when 0 is returned.
 */
int bookmark_apply(struct bookmark_list *list, struct bookmark_change *change);

/* The bookmark or folder of an id, or NULL. */
const struct bookmark *bookmark_find(const struct bookmark_list *list, uint32_t id);

/* The first bookmark of a URL, or NULL. */
const struct bookmark *bookmark_of_url(const struct bookmark_list *list, const char *url);

/* Frees what a list holds and sets it to zero. */
void bookmark_release(struct bookmark_list *list);

/*
 * Reads the bookmarks of folder into list, which the call sets to zero first; a
 * folder or file that is not there gives an empty list.  Returns 0, ENOTSUP,
 * EFBIG for a file too large to read, or an errno.
 */
int bookmark_store_load(const char *folder, struct bookmark_list *list);

/*
 * Makes changes to the bookmarks of folder, all of them or none, on the file
 * as it is now.  Gives the new whole list, which the caller releases.  A file
 * with lines that cannot be read is first copied to "bookmarks.saved".
 * Returns 0 or an errno with the file as it was.
 */
int bookmark_store_change(const char *folder, struct bookmark_change *changes, size_t count, struct bookmark_list *list);

/*
 * Reads another browser's file of bookmarks (the NETSCAPE-Bookmark-file-1
 * form) into changes for bookmark_store_change: the first makes a folder of
 * the root named folder, and each later one has the number of the change that
 * makes its folder as BOOKMARK_MADE | number.  A moment the file does not say
 * is now_ms.  Returns 0 with the changes the caller frees; ENOENT when the file
 * has no page, ENOSPC when it has more than are kept, or ENOMEM.
 */
int bookmark_html_read(const char *data, size_t length, const char *folder, int64_t now_ms, struct bookmark_change **changes, size_t *count);

/* Frees what bookmark_html_read gave. */
void bookmark_changes_free(struct bookmark_change *changes, size_t count);

/* Writes a list as such a file's bytes; the caller frees *text.  Returns 0 or ENOMEM. */
int bookmark_html_write(const struct bookmark_list *list, char **text, size_t *length);

#endif
