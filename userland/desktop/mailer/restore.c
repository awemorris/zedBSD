/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A draft made from a message as this Mail writes it (compose.c), so that a
 * message that could not be sent can be written further: its receivers and
 * subject decoded, its words as they were typed, and each attached file with
 * its bytes.  Only that form is read: a text/plain body, alone or first in
 * multipart/mixed, followed by the attachments.  Another message is refused,
 * so that nothing of it is lost by being turned into a draft.
 */

#include "mailer.h"
#include "mime-internal.h"
#include "parts.h"
#include "userland/desktop/mailsync/local.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most bytes of the words of a draft made from a message. */
#define RESTORE_WORDS_MAX	((int64_t)1024 * 1024)

/* The most bytes of an attached file, the same as the message's limit. */
#define RESTORE_FILE_MAX	((int64_t)ML_ATTACH_TOTAL_MAX)

static int restore_head(const struct mime_part *mime, struct mb_draft *draft);
static int restore_list(const char *value, char **list);
static int restore_item(const char *item, char *decoded, size_t room, char *list, size_t list_room, size_t *used);
static int restore_text(const char *value, char **text);
static int restore_body(const char *raw, const struct ml_part *part, int multipart, char **body);
static int restore_files(const char *raw, const struct ml_part *parts, size_t count, struct mb_draft *draft, struct ml_kept_file **files);
static int restore_decode(const char *raw, const struct ml_part *part, int64_t limit, unsigned char **bytes, size_t *length);
static int restore_temporary(int *descriptor);
static int restore_read(int descriptor, unsigned char *bytes, size_t length);

/*
 * Makes a draft of a message this Mail wrote: to, cc, subject, words, the
 * Message-ID it answers and its attached files.  The draft has a new name of
 * its own once it has a file, else none; the key of the message answered is
 * the caller's to set.  Returns 0 with *files holding one entry for each file
 * of the draft (NULL when there are none; the caller frees them and their
 * bytes), EINVAL for a message of another form, EMSGSIZE for one too large,
 * or an errno value; the draft is then empty.
 */
int
ml_draft_from_raw(
	const char *raw,
	size_t length,
	struct mb_draft *draft,
	struct ml_kept_file **files)
{
	struct mime_part mime;
	struct ml_part *parts;
	size_t count;
	int multipart;
	int differs;
	int error;

	mb_draft_init(draft);
	*files = NULL;

	/* The head of the message, and whether it has parts. */
	error = ml_mime_split(raw, length, &mime);
	if (error != 0)
		return EINVAL;
	ml_mime_part_describe(&mime);
	differs = strncmp(mime.type, "multipart/", 10U);
	multipart = differs == 0;

	/* Its leaves: the words first, which this Mail always writes. */
	parts = malloc(ML_PARTS_MAX * sizeof(*parts));
	if (parts == NULL)
		return ENOMEM;
	count = 0;
	error = ml_parts_read(raw, length, parts, ML_PARTS_MAX, &count);
	if (error == 0 && (count == 0U || count >= ML_PARTS_MAX || parts[0].file || parts[0].image))
		error = EINVAL;
	if (error == 0) {
		differs = strcmp(parts[0].type, "text/plain");
		if (differs != 0)
			error = EINVAL;
	}

	/* The receivers, subject and message replied to, then the words and files. */
	if (error == 0)
		error = restore_head(&mime, draft);
	if (error == 0)
		error = restore_body(raw, &parts[0], multipart, &draft->body);
	if (error == 0)
		error = restore_files(raw, parts, count, draft, files);
	free(parts);
	if (error != 0) {
		mb_draft_clear(draft);
		return error;
	}

	/* Succeeded: the draft says what the message says. */
	return 0;
}

/* Takes the fields of the head that a draft keeps. */
static int
restore_head(
	const struct mime_part *mime,
	struct mb_draft *draft)
{
	char *value;
	size_t room;
	int found;
	int error;

	room = mime->header_length + 1U;
	value = malloc(room);
	if (value == NULL)
		return ENOMEM;

	/* The receivers, each name decoded. */
	error = 0;
	found = ml_mime_field(mime->header, mime->header_length, "to", value, room);
	if (found)
		error = restore_list(value, &draft->to);
	found = 0;
	if (error == 0)
		found = ml_mime_field(mime->header, mime->header_length, "cc", value, room);
	if (found)
		error = restore_list(value, &draft->cc);

	/* The subject, decoded. */
	found = 0;
	if (error == 0)
		found = ml_mime_field(mime->header, mime->header_length, "subject", value, room);
	if (found)
		error = restore_text(value, &draft->subject);

	/* The message replied to. */
	found = 0;
	if (error == 0)
		found = ml_mime_field(mime->header, mime->header_length, "in-reply-to", value, room);
	if (found && value[0] != '\0') {
		draft->reply_id = strdup(value);
		if (draft->reply_id == NULL)
			error = ENOMEM;
	}
	free(value);
	return error;
}

/*
 * A list of receivers as it was typed: split at the commas outside quotes
 * (as compose.c splits it), each item decoded and joined again with ", ".
 * NULL when there is no item.
 */
static int
restore_list(
	const char *value,
	char **list)
{
	char *item;
	char *decoded;
	char *made;
	size_t length;
	size_t list_room;
	size_t start;
	size_t index;
	size_t used;
	int quoted;
	int ends;
	int error;

	/* Room for the items as they were, decoded, and quoted again. */
	length = strlen(value);
	list_room = length * 4U + 16U;
	item = malloc(length + 1U);
	decoded = malloc(length * 3U + 1U);
	made = malloc(list_room);
	if (item == NULL || decoded == NULL || made == NULL) {
		free(item);
		free(decoded);
		free(made);
		return ENOMEM;
	}

	/* Each item between commas outside quotes. */
	made[0] = '\0';
	used = 0;
	start = 0;
	quoted = 0;
	error = 0;
	for (index = 0; error == 0; index++) {
		if (value[index] == '"')
			quoted = !quoted;
		ends = value[index] == '\0' || (!quoted && value[index] == ',');
		if (!ends)
			continue;

		/* Without the spaces before it; an empty one is left out. */
		while (start < index && (value[start] == ' ' || value[start] == '\t'))
			start++;
		if (start < index) {
			memcpy(item, value + start, index - start);
			item[index - start] = '\0';
			error = restore_item(item, decoded, length * 3U + 1U, made, list_room, &used);
		}

		/* The value's end. */
		if (value[index] == '\0')
			break;
		start = index + 1U;
	}
	free(item);
	free(decoded);
	if (error != 0 || used == 0U) {
		free(made);
		return error;
	}

	/* Succeeded: the list is the caller's. */
	*list = made;
	return 0;
}

/*
 * Appends one receiver, decoded.  A name that had encoded words and holds a
 * comma is quoted, so that it is not taken for two receivers when sent.
 */
static int
restore_item(
	const char *item,
	char *decoded,
	size_t room,
	char *list,
	size_t list_room,
	size_t *used)
{
	const char *separator;
	char *angle;
	char *comma;
	size_t name_length;
	int written;
	int differs;
	int error;

	error = ml_mime_words(item, decoded, room);
	if (error != 0)
		return error;

	/* The name before the address, when it is one that had to be decoded. */
	separator = "";
	if (*used != 0U)
		separator = ", ";
	differs = strcmp(item, decoded);
	angle = strrchr(decoded, '<');
	comma = NULL;
	if (differs != 0 && angle != NULL)
		comma = memchr(decoded, ',', (size_t)(angle - decoded));

	/* As it is, or the name in quotes. */
	if (comma == NULL) {
		written = snprintf(list + *used, list_room - *used, "%s%s", separator, decoded);
	} else {
		name_length = (size_t)(angle - decoded);
		while (name_length > 0U && decoded[name_length - 1U] == ' ')
			name_length--;
		written = snprintf(list + *used, list_room - *used, "%s\"%.*s\" %s", separator, (int)name_length, decoded, angle);
	}
	if (written < 0 || (size_t)written >= list_room - *used)
		return EMSGSIZE;
	*used += (size_t)written;

	/* Succeeded: the receiver is in the list. */
	return 0;
}

/* One field's words decoded; NULL when empty. */
static int
restore_text(
	const char *value,
	char **text)
{
	char *decoded;
	size_t room;
	int error;

	room = strlen(value) * 3U + 1U;
	decoded = malloc(room);
	if (decoded == NULL)
		return ENOMEM;
	error = ml_mime_words(value, decoded, room);
	if (error != 0 || decoded[0] == '\0') {
		free(decoded);
		return error;
	}

	/* Succeeded: the text is the caller's. */
	*text = decoded;
	return 0;
}

/*
 * The words as typed: decoded, in UTF-8, with line feeds only.  compose.c ends
 * the words with one line end; in multipart the boundary takes it, else it is
 * taken off here.  NULL when empty.
 */
static int
restore_body(
	const char *raw,
	const struct ml_part *part,
	int multipart,
	char **body)
{
	struct mime_text text;
	unsigned char *bytes;
	size_t length;
	size_t at;
	size_t kept;
	int error;

	error = restore_decode(raw, part, RESTORE_WORDS_MAX, &bytes, &length);
	if (error != 0)
		return error;
	memset(&text, 0, sizeof(text));
	error = ml_mime_to_utf8((const char *)bytes, length, part->charset, &text);
	free(bytes);
	if (error != 0) {
		free(text.bytes);
		return error;
	}

	/* Without the carriage returns. */
	kept = 0;
	for (at = 0; at < text.length; at++) {
		if (text.bytes[at] == '\r')
			continue;
		text.bytes[kept] = text.bytes[at];
		kept++;
	}

	/* The line end compose.c added after a message of one part. */
	if (!multipart && kept > 0U && text.bytes[kept - 1U] == '\n')
		kept--;
	if (kept == 0U) {
		free(text.bytes);
		return 0;
	}
	text.bytes[kept] = '\0';

	/* Succeeded: the words are the caller's. */
	*body = text.bytes;
	return 0;
}

/*
 * The attached files, in their order, each with its bytes.  Every leaf after
 * the words must be a file.
 */
static int
restore_files(
	const char *raw,
	const struct ml_part *parts,
	size_t count,
	struct mb_draft *draft,
	struct ml_kept_file **files)
{
	struct ml_kept_file *kept;
	unsigned char *bytes;
	size_t index;
	size_t at;
	size_t length;
	unsigned number;
	int error;

	/* No more files than a message takes. */
	for (index = 1; index < count; index++) {
		if (!parts[index].file)
			return EINVAL;
	}
	if (count - 1U > ML_ATTACH_MAX)
		return EINVAL;
	if (count == 1U)
		return 0;
	kept = calloc(count - 1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;

	/* Each file, with a number of the draft. */
	error = 0;
	for (index = 1; index < count && error == 0; index++) {
		at = index - 1U;
		error = restore_decode(raw, &parts[index], RESTORE_FILE_MAX, &bytes, &length);
		if (error != 0)
			break;
		number = 0;
		error = mb_draft_new_file(draft, parts[index].name, parts[index].type, length, &number);
		if (error != 0) {
			free(bytes);
			break;
		}
		kept[at].number = number;
		kept[at].bytes = bytes;
		kept[at].length = length;
	}
	if (error != 0) {
		for (at = 0; at < count - 1U; at++)
			free(kept[at].bytes);
		free(kept);
		return error;
	}

	/* Succeeded: the files are the caller's. */
	*files = kept;
	return 0;
}

/*
 * The bytes of a part decoded, at most limit, with a NUL after them (so that
 * an empty part has bytes too).  The caller frees them.
 */
static int
restore_decode(
	const char *raw,
	const struct ml_part *part,
	int64_t limit,
	unsigned char **bytes,
	size_t *length)
{
	unsigned char *made;
	size_t size;
	int descriptor;
	off_t back;
	int error;

	*bytes = NULL;
	*length = 0;
	if (part->size < 0 || part->size > limit)
		return EMSGSIZE;
	size = (size_t)part->size;
	made = malloc(size + 1U);
	if (made == NULL)
		return ENOMEM;

	/* Decoded into a file of no name, and read back. */
	error = restore_temporary(&descriptor);
	if (error != 0) {
		free(made);
		return error;
	}
	error = ml_part_write(raw, part, descriptor);
	if (error == 0) {
		back = lseek(descriptor, 0, SEEK_SET);
		if (back != 0)
			error = errno;
	}
	if (error == 0)
		error = restore_read(descriptor, made, size);
	(void)close(descriptor);
	if (error != 0) {
		free(made);
		return error;
	}
	made[size] = '\0';

	/* Succeeded: the bytes are the caller's. */
	*bytes = made;
	*length = size;
	return 0;
}

/* A file of our own beside the mail kept on the computer, whose name goes at once. */
static int
restore_temporary(
	int *descriptor)
{
	char root[MB_LOCAL_PATH_ROOM];
	char path[MB_LOCAL_PATH_ROOM + 32];
	int made;
	int removed;
	int error;

	error = mb_local_root(root, sizeof(root));
	if (error != 0)
		return error;
	(void)snprintf(path, sizeof(path), "%s/.mail-restore-XXXXXX", root);
	made = mkstemp(path);
	if (made < 0)
		return errno;
	removed = unlink(path);
	if (removed != 0) {
		error = errno;
		(void)close(made);
		return error;
	}

	/* Succeeded: the file is the caller's. */
	*descriptor = made;
	return 0;
}

/* Reads exactly length bytes; EIO when the file is shorter. */
static int
restore_read(
	int descriptor,
	unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t got;

	for (done = 0; done < length; done += (size_t)got) {
		got = read(descriptor, bytes + done, length - done);
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got < 0)
			return errno;
		if (got == 0)
			return EIO;
	}

	/* Succeeded: every byte came. */
	return 0;
}
