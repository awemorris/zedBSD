/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bookmarks as the HTML file other browsers write and read (the
 * NETSCAPE-Bookmark-file-1 form): a folder is an H3 followed by a DL with
 * what is in it, a page is an A with HREF and ADD_DATE.
 */

#include "shell/bookmark.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a moment written in digits, and the spaces one folder is set in by. */
#define HTML_NUMBER_ROOM	32U
#define HTML_INDENT		"    "

/* The bytes being written; failed once no more room could be made. */
struct html_out {
	char *data;
	size_t length;
	size_t room;
	int failed;
};

static void html_put(struct html_out *out, const char *bytes, size_t length);
static void html_word(struct html_out *out, const char *word);
static void html_escaped(struct html_out *out, const char *text);
static void html_indent(struct html_out *out, unsigned depth);
static void html_date(struct html_out *out, int64_t added_ms);
static void html_folder(struct html_out *out, const struct bookmark_list *list, uint32_t parent, unsigned depth);

/*
 * Reads another browser's file of bookmarks into changes.
 */
int
bookmark_html_read(
	const char *data,
	size_t length,
	const char *folder,
	int64_t now_ms,
	struct bookmark_change **changes,
	size_t *count)
{
	(void)data;
	(void)length;
	(void)folder;
	(void)now_ms;
	*changes = NULL;
	*count = 0U;
	return ENOTSUP;
}

/*
 * Frees what a reading gave.
 */
void
bookmark_changes_free(
	struct bookmark_change *changes,
	size_t count)
{
	(void)count;
	free(changes);
}

/*
 * Writes a list as such a file.
 */
int
bookmark_html_write(
	const struct bookmark_list *list,
	char **text,
	size_t *length)
{
	struct html_out out;

	/* The head every browser writes, then the root's list. */
	*text = NULL;
	*length = 0U;
	memset(&out, 0, sizeof(out));
	html_word(&out, "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n");
	html_word(&out, "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n");
	html_word(&out, "<TITLE>Bookmarks</TITLE>\n");
	html_word(&out, "<H1>Bookmarks</H1>\n");
	html_word(&out, "<DL><p>\n");
	html_folder(&out, list, BOOKMARK_ROOT, 1U);
	html_word(&out, "</DL><p>\n");
	if (out.failed) {
		free(out.data);
		return ENOMEM;
	}

	/* Succeeded: the bytes are the caller's. */
	*text = out.data;
	*length = out.length;
	return 0;
}

/* Appends bytes, making room by doubling. */
static void
html_put(
	struct html_out *out,
	const char *bytes,
	size_t length)
{
	char *grown;
	size_t room;

	/* Nothing more once it failed. */
	if (out->failed || length == 0U)
		return;

	/* Room for them. */
	if (length > out->room - out->length) {
		room = out->room;
		if (room == 0U)
			room = 4096U;
		while (length > room - out->length) {
			if (room > SIZE_MAX / 2U) {
				out->failed = 1;
				return;
			}
			room *= 2U;
		}
		grown = realloc(out->data, room);
		if (grown == NULL) {
			out->failed = 1;
			return;
		}
		out->data = grown;
		out->room = room;
	}
	memcpy(out->data + out->length, bytes, length);
	out->length += length;
}

/* Appends a string as it is. */
static void
html_word(
	struct html_out *out,
	const char *word)
{
	size_t length;

	length = strlen(word);
	html_put(out, word, length);
}

/* Appends a title or a URL, with the characters the form keeps for itself written as references. */
static void
html_escaped(
	struct html_out *out,
	const char *text)
{
	const char *scan;

	/* A byte at a time; the ones of UTF-8 above ASCII go as they are. */
	for (scan = text; *scan != '\0'; scan++) {
		if (*scan == '&')
			html_word(out, "&amp;");
		else if (*scan == '<')
			html_word(out, "&lt;");
		else if (*scan == '>')
			html_word(out, "&gt;");
		else if (*scan == '"')
			html_word(out, "&quot;");
		else
			html_put(out, scan, 1U);
	}
}

/* Appends the spaces of a depth. */
static void
html_indent(
	struct html_out *out,
	unsigned depth)
{
	unsigned i;

	for (i = 0U; i < depth; i++)
		html_word(out, HTML_INDENT);
}

/* Appends the ADD_DATE attribute, in seconds. */
static void
html_date(
	struct html_out *out,
	int64_t added_ms)
{
	char number[HTML_NUMBER_ROOM];

	(void)snprintf(number, sizeof(number), "%lld", (long long)(added_ms / 1000));
	html_word(out, " ADD_DATE=\"");
	html_word(out, number);
	html_word(out, "\"");
}

/* Appends what is in one folder, in its order; the folders of a list are never deeper than the most. */
static void
html_folder(
	struct html_out *out,
	const struct bookmark_list *list,
	uint32_t parent,
	unsigned depth)
{
	const struct bookmark *item;
	size_t i;

	/* Each item of the folder, a folder with its own list under it. */
	for (i = 0U; i < list->count; i++) {
		item = &list->items[i];
		if (item->parent != parent)
			continue;
		html_indent(out, depth);
		if (item->url != NULL) {
			html_word(out, "<DT><A HREF=\"");
			html_escaped(out, item->url);
			html_word(out, "\"");
			html_date(out, item->added_ms);
			html_word(out, ">");
			html_escaped(out, item->title);
			html_word(out, "</A>\n");
			continue;
		}
		html_word(out, "<DT><H3");
		html_date(out, item->added_ms);
		html_word(out, ">");
		html_escaped(out, item->title);
		html_word(out, "</H3>\n");
		html_indent(out, depth);
		html_word(out, "<DL><p>\n");
		if (depth < BOOKMARK_DEEPEST)
			html_folder(out, list, item->id, depth + 1U);
		html_indent(out, depth);
		html_word(out, "</DL><p>\n");
	}
}
