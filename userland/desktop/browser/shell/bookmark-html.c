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
#include "shell/history.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a moment written in digits, and the spaces one folder is set in by. */
#define HTML_NUMBER_ROOM	32U
#define HTML_INDENT		"    "

/* The most bytes of a title read before it is cleaned, of a tag's name, and of a reference's name. */
#define HTML_TITLE_RAW		8192U
#define HTML_NAME_ROOM		8U
#define HTML_REFERENCE_MOST	10U

/* The latest moment a file may say, the end of the year 9999 in seconds. */
#define HTML_DATE_MOST		253402300799LL

/* The tags a file is read for; any other is HTML_OTHER, and HTML_END is the file's end. */
enum html_kind {
	HTML_END,
	HTML_H3,
	HTML_H3_END,
	HTML_A,
	HTML_A_END,
	HTML_DL,
	HTML_DL_END,
	HTML_DT,
	HTML_DD,
	HTML_OTHER
};

/* One tag, with the values of the attributes read (into the file's bytes; NULL when not there). */
struct html_tag {
	enum html_kind kind;
	const char *href;
	size_t href_length;
	const char *date;
	size_t date_length;
};

/* A folder being filled: the change that makes it, and how deep it is in the tree. */
struct html_level {
	size_t folder;
	unsigned depth;
};

/* One reading of a file. */
struct html_reader {
	const char *data;
	size_t length;
	size_t at;
	const char *text;		/* the text before the tag read last */
	size_t text_length;

	struct bookmark_change *changes;
	size_t count;
	size_t room;
	size_t pages;
	int64_t now_ms;

	struct html_level *levels;	/* the folders of the lists open around this one */
	size_t open;
	size_t levels_room;
	struct html_level folder;	/* the folder of the list being read */
	struct html_level pending;	/* the folder of the H3 last read, whose list may follow */
	int has_pending;

	struct html_tag item;		/* the H3 or A whose title is being read */
	int collecting;
	char title[HTML_TITLE_RAW];
	size_t title_length;
};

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
static int html_read_all(struct html_reader *reader, const char *folder);
static void html_next(struct html_reader *reader, struct html_tag *tag);
static int html_tag_at(struct html_reader *reader, struct html_tag *tag);
static int html_attributes(struct html_reader *reader, struct html_tag *tag);
static void html_skip_past(struct html_reader *reader, const char *mark);
static int html_space(char byte);
static int html_letter(char byte);
static int html_same(const char *word, size_t length, const char *name);
static enum html_kind html_kind_of(const char *word, size_t length, int closing);
static void html_collect(struct html_reader *reader);
static int html_finish(struct html_reader *reader);
static int html_finish_folder(struct html_reader *reader, const char *title);
static int html_finish_page(struct html_reader *reader, const char *title);
static int html_add(struct html_reader *reader, size_t parent, const char *url, const char *title, int64_t when_ms);
static int64_t html_moment(const struct html_reader *reader, const struct html_tag *tag);
static int html_open(struct html_reader *reader);
static void html_close(struct html_reader *reader);
static size_t html_decode(const char *data, size_t length, char *out);
static size_t html_reference(const char *data, size_t length, char *out, size_t *written);
static size_t html_utf8(uint32_t code, char *out);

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
	struct html_reader *reader;
	int error;

	/* Nothing until the whole file is read. */
	*changes = NULL;
	*count = 0U;
	reader = calloc(1U, sizeof(*reader));
	if (reader == NULL)
		return ENOMEM;

	/* What is read, and when. */
	reader->data = data;
	reader->length = length;
	reader->now_ms = now_ms;

	/* One pass, forward only. */
	error = html_read_all(reader, folder);
	if (error == 0 && reader->pages == 0U)
		error = ENOENT;

	/* The open folders are done with. */
	free(reader->levels);
	if (error != 0) {
		bookmark_changes_free(reader->changes, reader->count);
		free(reader);
		return error;
	}

	/* Succeeded: the changes are the caller's. */
	*changes = reader->changes;
	*count = reader->count;
	free(reader);
	return 0;
}

/*
 * Frees what a reading gave.
 */
void
bookmark_changes_free(
	struct bookmark_change *changes,
	size_t count)
{
	size_t i;

	/* The words are the reading's own copies. */
	for (i = 0U; i < count; i++) {
		free((char *)changes[i].url);
		free((char *)changes[i].title);
	}

	/* Frees the array. */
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

		/* Grows until the bytes fit. */
		while (length > room - out->length) {
			if (room > SIZE_MAX / 2U) {
				out->failed = 1;
				return;
			}

			/* Doubles the room. */
			room *= 2U;
		}

		/* Takes the longer buffer. */
		grown = realloc(out->data, room);
		if (grown == NULL) {
			out->failed = 1;
			return;
		}

		/* The buffer from here on. */
		out->data = grown;
		out->room = room;
	}

	/* Appends the bytes. */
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

	/* Appends the word without its end. */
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

	/* Writes one indent for each level. */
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

	/* Writes the date in seconds. */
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

		/* Indents the item's line. */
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

		/* A folder: its heading, then its list. */
		html_word(out, "<DT><H3");
		html_date(out, item->added_ms);
		html_word(out, ">");
		html_escaped(out, item->title);
		html_word(out, "</H3>\n");
		html_indent(out, depth);
		html_word(out, "<DL><p>\n");
		if (depth < BOOKMARK_DEEPEST)
			html_folder(out, list, item->id, depth + 1U);

		/* Closes the folder's list. */
		html_indent(out, depth);
		html_word(out, "</DL><p>\n");
	}
}

/* Makes the folder of the reading, then takes the file tag by tag. */
static int
html_read_all(
	struct html_reader *reader,
	const char *folder)
{
	struct html_tag tag;
	int ends;
	int error;

	/* The folder everything goes into is the first change. */
	error = html_add(reader, 0U, NULL, folder, reader->now_ms);
	if (error != 0)
		return error;

	/* What follows goes into that folder. */
	reader->folder.folder = 0U;
	reader->folder.depth = 1U;

	/* A title runs up to the next tag of the form; the other tags inside it are left out. */
	for (;;) {
		html_next(reader, &tag);
		if (reader->collecting) {
			html_collect(reader);
			ends = tag.kind != HTML_OTHER;
			if (ends) {
				error = html_finish(reader);
				if (error != 0)
					return error;
			}
		}

		/* The end of the file ends the reading. */
		if (tag.kind == HTML_END)
			break;

		/* A title begins, a list opens or one closes. */
		if (tag.kind == HTML_H3 || tag.kind == HTML_A) {
			reader->item = tag;
			reader->collecting = 1;
			reader->title_length = 0U;
		} else if (tag.kind == HTML_DL) {
			error = html_open(reader);
			if (error != 0)
				return error;
		} else if (tag.kind == HTML_DL_END) {
			html_close(reader);
		}
	}

	/* Succeeded: the file is read as far as it goes. */
	return 0;
}

/* Gives the next tag and the text before it; an unfinished tag at the end is the file's end. */
static void
html_next(
	struct html_reader *reader,
	struct html_tag *tag)
{
	size_t start;
	size_t mark;
	int found;

	/* Looks for a '<' that begins a tag; any other is text. */
	start = reader->at;
	memset(tag, 0, sizeof(*tag));
	while (reader->at < reader->length) {
		if (reader->data[reader->at] != '<') {
			reader->at++;
			continue;
		}

		/* Reads the tag at this '<'; one that is no tag is text. */
		mark = reader->at;
		found = html_tag_at(reader, tag);
		if (!found) {
			reader->at = mark + 1U;
			continue;
		}

		/* The text before the tag. */
		reader->text = reader->data + start;
		reader->text_length = mark - start;
		return;
	}

	/* The file ends in text. */
	reader->text = reader->data + start;
	reader->text_length = reader->length - start;
	tag->kind = HTML_END;
}

/* Reads the tag at a '<': 1 when one begins there, leaving the reader after it, else 0. */
static int
html_tag_at(
	struct html_reader *reader,
	struct html_tag *tag)
{
	const char *data;
	size_t length;
	size_t at;
	size_t name;
	int closing;
	int letter;
	int comment;
	int differs;
	int whole;

	/* A comment, to its end. */
	data = reader->data;
	length = reader->length;
	at = reader->at + 1U;
	comment = 0;
	if (length - reader->at >= 4U) {
		differs = memcmp(data + reader->at, "<!--", 4U);
		if (differs == 0)
			comment = 1;
	}

	/* A comment is skipped whole. */
	if (comment) {
		reader->at += 4U;
		html_skip_past(reader, "-->");
		tag->kind = HTML_OTHER;
		return 1;
	}

	/* The declaration of the document, to its '>'. */
	if (at < length && (data[at] == '!' || data[at] == '?')) {
		reader->at = at;
		html_skip_past(reader, ">");
		tag->kind = HTML_OTHER;
		return 1;
	}

	/* A name, after '/' for a closing tag. */
	closing = 0;
	if (at < length && data[at] == '/') {
		closing = 1;
		at++;
	}

	/* A '<' at the end is no tag. */
	if (at >= length)
		return 0;

	/* A tag begins with a letter. */
	letter = html_letter(data[at]);
	if (!letter)
		return 0;

	/* Takes the name, letters and digits. */
	name = at;
	while (at < length) {
		letter = html_letter(data[at]);
		if (!letter && (data[at] < '0' || data[at] > '9'))
			break;

		/* Passes the byte between the attributes. */
		at++;
	}

	/* The kind of the tag. */
	tag->kind = html_kind_of(data + name, at - name, closing);
	reader->at = at;

	/* Its attributes, to its '>'. */
	whole = html_attributes(reader, tag);
	if (!whole) {
		tag->kind = HTML_END;
		reader->at = length;
	}

	/* Succeeded: a tag began here. */
	return 1;
}

/* Reads a tag's attributes through its '>': 1 when it ends, 0 when the file ends first. */
static int
html_attributes(
	struct html_reader *reader,
	struct html_tag *tag)
{
	const char *data;
	size_t length;
	size_t at;
	size_t name;
	size_t name_length;
	size_t value;
	size_t value_length;
	char quote;
	int space;
	int href;
	int date;

	/* The reader's data and place. */
	data = reader->data;
	length = reader->length;
	at = reader->at;
	for (;;) {
		/* The spaces and slashes between attributes. */
		while (at < length) {
			space = html_space(data[at]);
			if (!space && data[at] != '/')
				break;

			/* Passes the name's byte. */
			at++;
		}

		/* A tag cut off at the end of the file is none. */
		if (at >= length)
			return 0;

		/* The '>' ends the tag. */
		if (data[at] == '>')
			break;

		/* The name, up to its '=' or its end. */
		name = at;
		while (at < length) {
			space = html_space(data[at]);
			if (space || data[at] == '=' || data[at] == '>' || data[at] == '/')
				break;

			/* Passes the space. */
			at++;
		}

		/* The attribute's name, then the space after it. */
		name_length = at - name;
		while (at < length) {
			space = html_space(data[at]);
			if (!space)
				break;

			/* Passes the space. */
			at++;
		}

		/* A tag cut off at the end of the file is none. */
		if (at >= length)
			return 0;

		/* An attribute without a value. */
		if (data[at] != '=')
			continue;

		/* Skips the space before the value. */
		at++;
		while (at < length) {
			space = html_space(data[at]);
			if (!space)
				break;

			/* Passes the closing quote. */
			at++;
		}

		/* A tag cut off at the end of the file is none. */
		if (at >= length)
			return 0;

		/* The value, in quotes or up to a space or the tag's end. */
		quote = data[at];
		if (quote == '"' || quote == '\'') {
			at++;
			value = at;
			while (at < length && data[at] != quote)
				at++;

			/* A quote never closed ends the tag. */
			if (at >= length)
				return 0;

			/* The value between the quotes. */
			value_length = at - value;
			at++;
		} else {
			value = at;
			while (at < length) {
				space = html_space(data[at]);
				if (space || data[at] == '>')
					break;

				/* Passes the value's byte. */
				at++;
			}

			/* The value up to the space. */
			value_length = at - value;
		}

		/* The two attributes that are kept. */
		href = html_same(data + name, name_length, "href");
		date = html_same(data + name, name_length, "add_date");
		if (href) {
			tag->href = data + value;
			tag->href_length = value_length;
		} else if (date) {
			tag->date = data + value;
			tag->date_length = value_length;
		}
	}

	/* Succeeded: the reader is after the '>'. */
	reader->at = at + 1U;
	return 1;
}

/* Moves the reader past the next mark, or to the file's end. */
static void
html_skip_past(
	struct html_reader *reader,
	const char *mark)
{
	size_t length;
	int differs;

	/* One byte at a time, forward only. */
	length = strlen(mark);
	while (reader->length - reader->at >= length) {
		differs = memcmp(reader->data + reader->at, mark, length);
		if (!differs) {
			reader->at += length;
			return;
		}

		/* Goes on to the next byte. */
		reader->at++;
	}

	/* Nothing matched: the rest is skipped. */
	reader->at = reader->length;
}

/* Tells whether a byte is HTML's white space. */
static int
html_space(
	char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' || byte == '\f';
}

/* Tells whether a byte is an ASCII letter. */
static int
html_letter(
	char byte)
{
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
}

/* Tells whether a word is a name (written in lower case), whatever the case of its letters. */
static int
html_same(
	const char *word,
	size_t length,
	const char *name)
{
	size_t i;
	char byte;

	/* Byte by byte, to the name's end. */
	for (i = 0U; i < length; i++) {
		byte = word[i];
		if (byte >= 'A' && byte <= 'Z')
			byte = (char)(byte - 'A' + 'a');

		/* Compares letter case apart. */
		if (name[i] == '\0' || byte != name[i])
			return 0;
	}

	/* Succeeded: the word is the whole name. */
	return name[length] == '\0';
}

/* The kind of a tag's name; a closing one of H3, A and DL ends what the opening one began. */
static enum html_kind
html_kind_of(
	const char *word,
	size_t length,
	int closing)
{
	static const struct {
		const char *name;
		enum html_kind opening;
		enum html_kind closing;
	} kinds[] = {
		{ "h3", HTML_H3, HTML_H3_END },
		{ "a", HTML_A, HTML_A_END },
		{ "dl", HTML_DL, HTML_DL_END },
		{ "dt", HTML_DT, HTML_DT },
		{ "dd", HTML_DD, HTML_DD }
	};
	size_t i;
	int same;

	/* The tags the reading looks for. */
	for (i = 0U; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		same = html_same(word, length, kinds[i].name);
		if (!same)
			continue;

		/* The tag's kind, opening or closing. */
		if (closing)
			return kinds[i].closing;

		/* The opening tag's kind. */
		return kinds[i].opening;
	}

	/* Succeeded: a tag of no matter to the reading. */
	return HTML_OTHER;
}

/* Adds the text before the tag read last to the title, as far as it has room. */
static void
html_collect(
	struct html_reader *reader)
{
	size_t i;
	char byte;

	/* Gathers the title's bytes, a NUL as a space. */
	for (i = 0U; i < reader->text_length && reader->title_length < sizeof(reader->title); i++) {
		byte = reader->text[i];
		if (byte == '\0')
			byte = ' ';

		/* Takes the byte. */
		reader->title[reader->title_length] = byte;
		reader->title_length++;
	}
}

/* The title is over: makes the folder or the page of it. */
static int
html_finish(
	struct html_reader *reader)
{
	char cleaned[HISTORY_TITLE_MAX];
	char decoded[HTML_TITLE_RAW + 1U];
	int error;

	/* The title as a line of the file of bookmarks holds it. */
	reader->collecting = 0;
	(void)html_decode(reader->title, reader->title_length, decoded);
	history_title_clean(decoded, cleaned, sizeof(cleaned));
	if (reader->item.kind == HTML_H3)
		error = html_finish_folder(reader, cleaned);
	else
		error = html_finish_page(reader, cleaned);

	/* Reports why the item could not be made. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Makes a folder, unless it would be too deep to hold anything; its list may follow. */
static int
html_finish_folder(
	struct html_reader *reader,
	const char *title)
{
	int64_t when_ms;
	int error;

	/* Deeper than is kept: what is in it goes into the folder around it. */
	reader->has_pending = 1;
	reader->pending = reader->folder;
	if (reader->folder.depth + 1U >= BOOKMARK_DEEPEST)
		return 0;

	/* The folder, in the one being filled. */
	when_ms = html_moment(reader, &reader->item);
	error = html_add(reader, reader->folder.folder, NULL, title, when_ms);
	if (error != 0)
		return error;

	/* The list that follows this heading is this folder's. */
	reader->pending.folder = reader->count - 1U;
	reader->pending.depth = reader->folder.depth + 1U;

	/* Succeeded: it is made. */
	return 0;
}

/* Makes a page of an address that bookmarks are made of; any other is left out. */
static int
html_finish_page(
	struct html_reader *reader,
	const char *title)
{
	const char *href;
	const char *nul;
	char *address;
	char *kept;
	char *start;
	size_t length;
	int64_t when_ms;
	int space;
	int error;

	/* A page ends the wait for a folder's list; one with no address is left out. */
	reader->has_pending = 0;
	href = reader->item.href;
	length = reader->item.href_length;
	if (href == NULL)
		return 0;

	/* A URL with a NUL is not taken. */
	nul = memchr(href, '\0', length);
	if (nul != NULL)
		return 0;

	/* The address as it is written, without the spaces around it. */
	address = malloc(length + 1U);
	if (address == NULL)
		return ENOMEM;

	/* Decodes the references and trims the space after. */
	length = html_decode(href, length, address);
	while (length > 0U) {
		space = html_space(address[length - 1U]);
		if (!space)
			break;

		/* Drops the space at the end. */
		length--;
		address[length] = '\0';
	}

	/* Skips the space before. */
	start = address;
	while (*start != '\0') {
		space = html_space(*start);
		if (!space)
			break;

		/* Passes the space at the start. */
		start++;
	}

	/* A path without a scheme, in a file from elsewhere, names no page. */
	if (start[0] == '/') {
		free(address);
		return 0;
	}

	/* The same addresses as adding a bookmark takes. */
	kept = NULL;
	error = history_url_keep(start, &kept);
	free(address);
	if (error == ENOTSUP)
		return 0;

	/* Another failure ends the reading. */
	if (error != 0)
		return error;

	/* The page, in the folder being filled. */
	when_ms = html_moment(reader, &reader->item);
	error = html_add(reader, reader->folder.folder, kept, title, when_ms);
	free(kept);
	if (error != 0)
		return error;

	/* Counts the page made. */
	reader->pages++;

	/* Succeeded: it is made. */
	return 0;
}

/* Adds one change that makes a folder (url NULL) or a page; the first is the root's. */
static int
html_add(
	struct html_reader *reader,
	size_t parent,
	const char *url,
	const char *title,
	int64_t when_ms)
{
	struct bookmark_change *grown;
	struct bookmark_change *change;
	size_t room;
	char *url_copy;
	char *title_copy;

	/* No more than are kept. */
	if (reader->count >= BOOKMARK_MOST)
		return ENOSPC;

	/* Room for one more. */
	if (reader->count == reader->room) {
		room = reader->room * 2U;
		if (room == 0U)
			room = 64U;

		/* Takes a longer array. */
		grown = realloc(reader->changes, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The changes' array from here on. */
		reader->changes = grown;
		reader->room = room;
	}

	/* Its words are the change's own. */
	title_copy = strdup(title);
	if (title_copy == NULL)
		return ENOMEM;

	/* Copies a page's URL. */
	url_copy = NULL;
	if (url != NULL) {
		url_copy = strdup(url);
		if (url_copy == NULL) {
			free(title_copy);
			return ENOMEM;
		}
	}

	/* The change, whose folder is the one an earlier change makes. */
	change = &reader->changes[reader->count];
	memset(change, 0, sizeof(*change));
	change->kind = BOOKMARK_ADD;
	change->parent = BOOKMARK_ROOT;
	if (reader->count != 0U)
		change->parent = BOOKMARK_MADE | (uint32_t)parent;

	/* The item's moment, URL and title. */
	change->when_ms = when_ms;
	change->url = url_copy;
	change->title = title_copy;
	reader->count++;

	/* Succeeded: it is added. */
	return 0;
}

/* The moment a tag's ADD_DATE says, in ms; the reading's when it says none that can be. */
static int64_t
html_moment(
	const struct html_reader *reader,
	const struct html_tag *tag)
{
	int64_t seconds;
	size_t i;
	char byte;

	/* Digits only, and no more than the latest moment. */
	seconds = 0;
	for (i = 0U; i < tag->date_length; i++) {
		byte = tag->date[i];
		if (byte < '0' || byte > '9')
			return reader->now_ms;

		/* A date beyond the most is not taken. */
		seconds = seconds * 10 + (byte - '0');
		if (seconds > HTML_DATE_MOST)
			return reader->now_ms;
	}

	/* A date of zero is none. */
	if (seconds == 0)
		return reader->now_ms;

	/* Succeeded: the file's moment. */
	return seconds * 1000;
}

/* A list opens: it is the pending folder's, or more of the same folder. */
static int
html_open(
	struct html_reader *reader)
{
	struct html_level *grown;
	size_t room;

	/* Keeps the folder around it. */
	if (reader->open == reader->levels_room) {
		room = reader->levels_room * 2U;
		if (room == 0U)
			room = 64U;

		/* Takes a longer array. */
		grown = realloc(reader->levels, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The levels' array from here on. */
		reader->levels = grown;
		reader->levels_room = room;
	}

	/* Keeps the folder around the list and goes into the heading's. */
	reader->levels[reader->open] = reader->folder;
	reader->open++;
	if (reader->has_pending)
		reader->folder = reader->pending;

	/* The heading is used. */
	reader->has_pending = 0;

	/* Succeeded: the list's folder is set. */
	return 0;
}

/* A list closes; a close with no list open leaves the folder of the reading. */
static void
html_close(
	struct html_reader *reader)
{
	reader->has_pending = 0;
	if (reader->open == 0U)
		return;

	/* Goes back to the folder around. */
	reader->open--;
	reader->folder = reader->levels[reader->open];
}

/* Copies text with its references taken, ended; out has room for length + 1 bytes. */
static size_t
html_decode(
	const char *data,
	size_t length,
	char *out)
{
	size_t at;
	size_t used;
	size_t taken;
	size_t written;

	/* A reference it knows is replaced; any other '&' stays as it is. */
	at = 0U;
	used = 0U;
	while (at < length) {
		taken = 0U;
		written = 0U;
		if (data[at] == '&')
			taken = html_reference(data + at, length - at, out + used, &written);

		/* A reference gives what it stands for. */
		if (taken != 0U) {
			at += taken;
			used += written;
			continue;
		}

		/* Takes the byte as it is. */
		out[used] = data[at];
		used++;
		at++;
	}

	/* Ends the bytes. */
	out[used] = '\0';

	/* Succeeded: the bytes written, never more than were read. */
	return used;
}

/* Writes what the reference at data stands for: the bytes it took, or 0 for one not known. */
static size_t
html_reference(
	const char *data,
	size_t length,
	char *out,
	size_t *written)
{
	static const struct {
		const char *name;
		char byte;
	} named[] = {
		{ "&amp;", '&' },
		{ "&lt;", '<' },
		{ "&gt;", '>' },
		{ "&quot;", '"' }
	};
	size_t i;
	size_t size;
	size_t at;
	uint32_t code;
	uint32_t base;
	uint32_t digit;
	int differs;
	char byte;

	/* The four names. */
	for (i = 0U; i < sizeof(named) / sizeof(named[0]); i++) {
		size = strlen(named[i].name);
		if (length < size)
			continue;

		/* Compares the reference's name. */
		differs = memcmp(data, named[i].name, size);
		if (differs)
			continue;

		/* The character it stands for. */
		out[0] = named[i].byte;
		*written = 1U;
		return size;
	}

	/* A number, in ten or in sixteen. */
	if (length < 4U || data[1] != '#')
		return 0U;

	/* The base the digits are in. */
	at = 2U;
	base = 10U;
	if (data[at] == 'x' || data[at] == 'X') {
		base = 16U;
		at++;
	}

	/* Reads the digits. */
	code = 0U;
	size = at;
	for (; at < length && at < HTML_REFERENCE_MOST; at++) {
		byte = data[at];
		digit = base;
		if (byte >= '0' && byte <= '9')
			digit = (uint32_t)(byte - '0');
		else if (byte >= 'a' && byte <= 'f')
			digit = (uint32_t)(byte - 'a') + 10U;
		else if (byte >= 'A' && byte <= 'F')
			digit = (uint32_t)(byte - 'A') + 10U;

		/* A byte that is no digit ends the number. */
		if (digit >= base)
			break;

		/* Takes the digit in, up to the last character. */
		code = code * base + digit;
		if (code > 0x10ffffU)
			return 0U;
	}

	/* Refuses a reference without digits or its ';'. */
	if (at == size || at >= length || data[at] != ';')
		return 0U;

	/* Not the NUL, nor the halves of a pair, which are no characters. */
	if (code == 0U || (code >= 0xd800U && code <= 0xdfffU))
		return 0U;

	/* Writes the character in UTF-8. */
	*written = html_utf8(code, out);

	/* Succeeded: the reference and its ';'. */
	return at + 1U;
}

/* Writes a character as UTF-8; gives the bytes, at most four. */
static size_t
html_utf8(
	uint32_t code,
	char *out)
{
	if (code < 0x80U) {
		out[0] = (char)code;
		return 1U;
	}

	/* Two bytes. */
	if (code < 0x800U) {
		out[0] = (char)(0xc0U | (code >> 6));
		out[1] = (char)(0x80U | (code & 0x3fU));
		return 2U;
	}

	/* Three bytes. */
	if (code < 0x10000U) {
		out[0] = (char)(0xe0U | (code >> 12));
		out[1] = (char)(0x80U | ((code >> 6) & 0x3fU));
		out[2] = (char)(0x80U | (code & 0x3fU));
		return 3U;
	}

	/* Four bytes. */
	out[0] = (char)(0xf0U | (code >> 18));
	out[1] = (char)(0x80U | ((code >> 12) & 0x3fU));
	out[2] = (char)(0x80U | ((code >> 6) & 0x3fU));
	out[3] = (char)(0x80U | (code & 0x3fU));
	return 4U;
}
