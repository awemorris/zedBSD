/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is taken from Gmail one message at a time, the whole message into a
 * file, and what the service finds when asked to search the mailbox.
 *
 * The service gives a whole message as base64url text inside JSON, which for
 * one with files is many megabytes.  The JSON goes into a file of its own,
 * unlinked as soon as it is made, and is decoded from there a piece at a time
 * without being held in memory.
 */

#include "userland/desktop/mailsync/gmail-internal.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/waiting.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* The longest JSON of a whole message: base64 of a 64 MiB message and more. */
#define GM_RAW_MAX		(96ULL * 1024ULL * 1024ULL)

/* The piece read and the piece written at a time. */
#define GM_PIECE		65536U

/* The most results of one search, and the longest text searched for. */
#define GM_FOUND_MAX		25U
#define GM_SEARCH_MAX		500U

/* Where the decoding of the JSON is. */
struct gm_raw {
	int output;
	unsigned char out[GM_PIECE + 4U];
	size_t out_length;
	uint64_t written;
	uint32_t bits;		/* of base64 not yet given */
	unsigned bit_count;
	uint64_t letters;	/* of base64 seen */
	unsigned padding;
	unsigned depth;
	int in_string;
	int escaped;
	int expect_key;		/* at depth 1: the next string is a name */
	int in_key;		/* the string being read is a name at depth 1 */
	char key[4];		/* the name's start; longer names never match */
	size_t key_length;
	int raw_next;		/* the last name at depth 1 is "raw" */
	int in_raw;		/* the string being read is its value */
	unsigned unicode;	/* bytes of "u003d" still to come, 0 none */
	int found;		/* the value of "raw" has ended */
	int closed;		/* the whole object has ended */
};

static int raw_take(struct gm_raw *raw, char byte);
static int raw_value_take(struct gm_raw *raw, char byte);
static int raw_structure_take(struct gm_raw *raw, char byte);
static int raw_letter(char byte);
static int raw_put(struct gm_raw *raw, unsigned byte);
static int raw_flush(struct gm_raw *raw);
static int raw_end(struct gm_raw *raw);
static int search_words(const char *text, char words[GM_SEARCH_MAX + 1U]);
static void search_apply(struct mail_line *line, const char *id, const struct mb_folder *folders, size_t count, int64_t serial,
			 struct ol_batch *batch, struct ol_outcome *outcome);
static const char *search_folder(const struct gm_message *message, const struct mb_folder *folders, size_t count);
static int search_put(struct mail_line *line, const char *id, struct gm_message *message, const char *folder, int64_t serial,
		      struct ol_batch *batch);

/*
 * Decodes the message inside a reply of format=raw: the "raw" member of the
 * object in the file json of length bytes, base64url, into the file output
 * from its start.  *written is how many bytes the message has.  Returns 0,
 * EBADMSG when the file is not such a reply, or the error of a file.
 */
int
gm_raw_decode(
	int json,
	uint64_t length,
	int output,
	uint64_t *written)
{
	struct gm_raw *raw;
	char *piece;
	uint64_t at;
	size_t wanted;
	size_t index;
	ssize_t got;
	int error;

	/* The state and a piece of the JSON. */
	*written = 0U;
	raw = calloc(1U, sizeof(*raw));
	piece = malloc(GM_PIECE);
	if (raw == NULL || piece == NULL) {
		free(raw);
		free(piece);
		return ENOMEM;
	}
	raw->output = output;

	/* One piece after another through the state. */
	error = 0;
	for (at = 0U; at < length && error == 0; at += (uint64_t)got) {
		wanted = GM_PIECE;
		if (length - at < (uint64_t)wanted)
			wanted = (size_t)(length - at);
		got = pread(json, piece, wanted, (off_t)at);
		if (got < 0) {
			got = 0;
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (got == 0) {
			error = EBADMSG;
			break;
		}
		for (index = 0U; index < (size_t)got && error == 0; index++)
			error = raw_take(raw, piece[index]);
	}

	/* The end of the object and of the text. */
	if (error == 0)
		error = raw_end(raw);
	if (error == 0)
		*written = raw->written;
	free(piece);
	free(raw);
	return error;
}

/*
 * Writes the whole message of an id into a file (struct mail_remote's body).
 *
 * The file output is written from its start and then has the length of the
 * message; on anything but OL_DONE it is left empty.  OL_MISSING: the
 * service has it no more.
 */
void
gm_body(
	struct mail_line *line,
	const char *id,
	int output,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char path[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	uint64_t written;
	uint64_t received;
	int json;
	int length;
	int good;
	int status;
	int error;

	memset(outcome, 0, sizeof(*outcome));

	/* The file holds nothing until the whole message is in it. */
	status = ftruncate(output, 0);
	if (status != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}

	/* Only an id of the service's form is asked for. */
	good = gm_id_good(id);
	if (!good) {
		gm_outcome_end(outcome, OL_REFUSED, "");
		return;
	}
	error = gm_url(line, url, sizeof(url), GM_USER "/messages/%s?format=raw", id);
	if (error != 0) {
		gm_outcome_end(outcome, OL_REFUSED, "");
		return;
	}

	/* The JSON's file has no name from the start, so none is ever left. */
	length = snprintf(path, sizeof(path), "%s/raw.XXXXXX", line->directory);
	json = -1;
	if (length > 0 && (size_t)length < sizeof(path))
		json = mkstemp(path);
	if (json < 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}
	(void)unlink(path);

	/* The reply goes into it; a retry writes from the start again. */
	gm_call_begin(line, &call, url, 0U, GM_COST_BODY);
	call.request.output = json;
	call.request.output_offset = 0;
	call.request.output_max = GM_RAW_MAX;
	ol_session_call(line->session, line->http, &call, outcome);
	received = outcome->reply.received;
	ol_reply_clear(&outcome->reply);

	/* The message out of it. */
	written = 0U;
	if (outcome->kind == OL_DONE) {
		error = gm_raw_decode(json, received, output, &written);
		if (error == EBADMSG)
			gm_outcome_end(outcome, OL_BROKEN, "");
		else if (error != 0)
			gm_outcome_end(outcome, OL_FAILED, "");
	}
	(void)close(json);

	/* The file has the message's length, or nothing. */
	if (outcome->kind != OL_DONE)
		written = 0U;
	status = ftruncate(output, (off_t)written);
	if (status != 0 && outcome->kind == OL_DONE)
		gm_outcome_end(outcome, OL_FAILED, "");
}

/*
 * Looks for text in the whole mailbox (struct mail_remote's search).
 *
 * Puts at most GM_FOUND_MAX records under k/found/<serial>/ into the batch,
 * which the caller commits.  more is set when the service has others.  Text
 * with nothing to look for is refused without a request.
 */
void
gm_search(
	struct mail_line *line,
	const char *text,
	int64_t serial,
	struct ol_batch *batch,
	int *more,
	struct ol_outcome *outcome)
{
	char words[GM_SEARCH_MAX + 1U];
	char encoded[GM_SEARCH_MAX * 3U + 1U];
	char url[OL_HTTP_URL_MAX + 1U];
	struct mb_folder *folders;
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *id;
	const char *next;
	size_t count;
	int good;
	int error;

	*more = 0;
	memset(outcome, 0, sizeof(*outcome));

	/* The words as they are written; the service reads its own forms. */
	error = search_words(text, words);
	if (error == 0)
		error = gm_encode(words, encoded, sizeof(encoded));
	if (error == 0)
		error = gm_url(line, url, sizeof(url), GM_USER "/messages?maxResults=%u&q=%s", GM_FOUND_MAX, encoded);
	if (error != 0) {
		gm_outcome_end(outcome, OL_REFUSED, "");
		return;
	}

	/* The user labels of the account, to say in which folder a result is. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(line->db, &folders, &count);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}

	root = NULL;
	gm_get(line, url, 0U, GM_COST_LIST, &root, outcome);
	if (outcome->kind != OL_DONE) {
		mb_folders_free(folders, count);
		return;
	}

	/* Each message found, as far as they can be read. */
	list = ol_json_array(root, "messages");
	element = NULL;
	if (list != NULL)
		element = list->child;
	for (; element != NULL && outcome->kind == OL_DONE; element = element->next) {
		id = ol_json_text(element, "id");
		good = gm_id_good(id);
		if (good)
			search_apply(line, id, folders, count, serial, batch, outcome);
	}

	/* A next page means there are others. */
	next = ol_json_text(root, "nextPageToken");
	if (outcome->kind == OL_DONE && next != NULL && next[0] != '\0')
		*more = 1;
	mj_free(root);
	mb_folders_free(folders, count);
}

/* One byte of the JSON into the state. */
static int
raw_take(
	struct gm_raw *raw,
	char byte)
{
	int error;

	/* Inside the value: its letters. */
	if (raw->in_raw) {
		error = raw_value_take(raw, byte);
		return error;
	}

	/* Inside another string: only its end matters, and a name's bytes. */
	if (raw->in_string) {
		if (raw->escaped) {
			raw->escaped = 0;
			return 0;
		}
		if (byte == '\\') {
			raw->escaped = 1;
			raw->key_length = sizeof(raw->key);
			return 0;
		}
		if (byte == '"') {
			raw->in_string = 0;
			if (raw->in_key)
				raw->raw_next = raw->key_length == 3U && memcmp(raw->key, "raw", 3U) == 0;
			raw->in_key = 0;
			return 0;
		}
		if (raw->in_key && raw->key_length < sizeof(raw->key)) {
			raw->key[raw->key_length] = byte;
			raw->key_length++;
		}
		return 0;
	}

	error = raw_structure_take(raw, byte);
	return error;
}

/* One byte of the value of "raw": a letter of base64url, padding or its end. */
static int
raw_value_take(
	struct gm_raw *raw,
	char byte)
{
	static const char padding_escape[] = "u003d";
	int letter;
	int error;

	/* The rest of the one escape that means "=". */
	if (raw->unicode != 0U) {
		if (byte != padding_escape[sizeof(padding_escape) - 1U - raw->unicode])
			return EBADMSG;
		raw->unicode--;
		if (raw->unicode == 0U)
			raw->padding++;
		return 0;
	}
	if (byte == '\\') {
		raw->unicode = (unsigned)(sizeof(padding_escape) - 1U);
		return 0;
	}

	/* The end of the value. */
	if (byte == '"') {
		raw->in_raw = 0;
		raw->found = 1;
		return 0;
	}
	if (byte == '=') {
		raw->padding++;
		return 0;
	}

	/* A letter; none may follow padding. */
	letter = raw_letter(byte);
	if (letter < 0 || raw->padding != 0U)
		return EBADMSG;
	raw->letters++;
	raw->bits = (raw->bits << 6) | (uint32_t)letter;
	raw->bit_count += 6U;
	if (raw->bit_count < 8U)
		return 0;
	raw->bit_count -= 8U;
	error = raw_put(raw, (raw->bits >> raw->bit_count) & 0xffU);
	return error;
}

/* One byte outside the strings: the depth and the names at depth 1. */
static int
raw_structure_take(
	struct gm_raw *raw,
	char byte)
{
	/* Only space may follow the object. */
	if (byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n')
		return 0;
	if (raw->closed)
		return EBADMSG;
	if (raw->depth == 0U && byte != '{')
		return EBADMSG;

	/* The value of "raw" must be a text. */
	if (raw->raw_next && raw->depth == 1U && byte != ':' && byte != '"')
		return EBADMSG;

	switch (byte) {
	case '{':
	case '[':
		raw->depth++;
		if (raw->depth == 1U)
			raw->expect_key = 1;
		return 0;
	case '}':
	case ']':
		raw->depth--;
		if (raw->depth == 0U)
			raw->closed = 1;
		return 0;
	case ',':
		if (raw->depth == 1U)
			raw->expect_key = 1;
		return 0;
	case ':':
		if (raw->depth == 1U)
			raw->expect_key = 0;
		return 0;
	case '"':
		if (raw->depth == 1U && raw->raw_next && !raw->expect_key) {
			if (raw->found)
				return EBADMSG;
			raw->raw_next = 0;
			raw->in_raw = 1;
			return 0;
		}
		raw->in_string = 1;
		raw->in_key = 0;
		if (raw->depth == 1U && raw->expect_key) {
			raw->in_key = 1;
			raw->key_length = 0U;
		}
		return 0;
	default:
		break;
	}

	/* A number or a word of another member. */
	return 0;
}

/* The value of a letter of base64url, or -1. */
static int
raw_letter(
	char byte)
{
	if (byte >= 'A' && byte <= 'Z')
		return byte - 'A';
	if (byte >= 'a' && byte <= 'z')
		return byte - 'a' + 26;
	if (byte >= '0' && byte <= '9')
		return byte - '0' + 52;
	if (byte == '-')
		return 62;
	if (byte == '_')
		return 63;
	return -1;
}

/* One byte of the message, written a piece at a time. */
static int
raw_put(
	struct gm_raw *raw,
	unsigned byte)
{
	int error;

	raw->out[raw->out_length] = (unsigned char)byte;
	raw->out_length++;
	if (raw->out_length < GM_PIECE)
		return 0;
	error = raw_flush(raw);
	return error;
}

/* Writes what is waiting. */
static int
raw_flush(
	struct gm_raw *raw)
{
	size_t done;
	ssize_t put;

	for (done = 0U; done < raw->out_length; done += (size_t)put) {
		put = pwrite(raw->output, raw->out + done, raw->out_length - done, (off_t)(raw->written + done));
		if (put < 0) {
			put = 0;
			if (errno == EINTR)
				continue;
			return errno;
		}
	}
	raw->written += raw->out_length;
	raw->out_length = 0U;

	/* Succeeded: all of it is in the file. */
	return 0;
}

/* Checks that the object ended and the value was whole, and writes the rest. */
static int
raw_end(
	struct gm_raw *raw)
{
	uint64_t over;
	int error;

	/* The whole object, with a value of "raw" in it. */
	if (!raw->closed || raw->in_string || raw->in_raw || !raw->found)
		return EBADMSG;

	/* One letter over makes no byte; padding, when there, fills four. */
	over = raw->letters % 4U;
	if (over == 1U)
		return EBADMSG;
	if (raw->padding != 0U && (raw->padding > 2U || (over + raw->padding) % 4U != 0U))
		return EBADMSG;

	error = raw_flush(raw);
	return error;
}

/*
 * The words searched for: the text with its controls made spaces, without
 * space around it, cut at GM_SEARCH_MAX bytes between characters.  EINVAL
 * when nothing is left.
 */
static int
search_words(
	const char *text,
	char words[GM_SEARCH_MAX + 1U])
{
	size_t length;
	size_t at;
	unsigned char byte;
	int good;

	/* The space in front. */
	while (*text != '\0' && ((unsigned char)*text <= 0x20U || *text == 0x7f))
		text++;

	/* The bytes that fit. */
	for (length = 0U; text[length] != '\0' && length < GM_SEARCH_MAX; length++) {
		byte = (unsigned char)text[length];
		if (byte < 0x20U || byte == 0x7fU)
			byte = ' ';
		words[length] = (char)byte;
	}

	/* A character cut in two goes whole. */
	good = ((unsigned char)text[length] & 0xc0U) != 0x80U;
	for (at = length; !good && at > 0U; at--) {
		good = ((unsigned char)words[at - 1U] & 0xc0U) != 0x80U;
		length = at - 1U;
	}

	/* The space behind. */
	while (length > 0U && words[length - 1U] == ' ')
		length--;
	words[length] = '\0';
	if (length == 0U)
		return EINVAL;

	/* Succeeded: there is something to look for. */
	return 0;
}

/* Takes one message found into the batch; one gone or unreadable is passed over. */
static void
search_apply(
	struct mail_line *line,
	const char *id,
	const struct mb_folder *folders,
	size_t count,
	int64_t serial,
	struct ol_batch *batch,
	struct ol_outcome *outcome)
{
	struct gm_message message;
	const char *folder;
	int unreadable;
	int error;

	gm_message_get(line, id, 0, &message, outcome);
	if (outcome->kind == OL_MISSING) {
		gm_outcome_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind == OL_BROKEN) {
		unreadable = strcmp(outcome->word, GM_UNREADABLE) == 0;
		if (unreadable)
			gm_outcome_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* One in no folder of the window is not a result. */
	folder = search_folder(&message, folders, count);
	error = 0;
	if (folder != NULL)
		error = search_put(line, id, &message, folder, serial, batch);
	gm_message_clear(&message);
	if (error != 0)
		gm_outcome_end(outcome, OL_FAILED, "");
}

/* The folder a result is told in: the first of the places it is in. */
static const char *
search_folder(
	const struct gm_message *message,
	const struct mb_folder *folders,
	size_t count)
{
	static const char *const places[] = { "INBOX", "SENT", "DRAFT" };
	size_t at;
	int in;

	for (at = 0U; at < sizeof(places) / sizeof(places[0]); at++) {
		in = gm_message_in(message, places[at]);
		if (in)
			return places[at];
	}
	for (at = 0U; at < count; at++) {
		if (folders[at].role != MB_ROLE_NONE)
			continue;
		in = gm_message_in(message, folders[at].id);
		if (in)
			return folders[at].id;
	}
	in = gm_message_in(message, GM_ARCHIVE);
	if (in)
		return GM_ARCHIVE;
	return NULL;
}

/* Puts one result's record into the batch; one whose id makes no key is passed over. */
static int
search_put(
	struct mail_line *line,
	const char *id,
	struct gm_message *message,
	const char *folder,
	int64_t serial,
	struct ol_batch *batch)
{
	char key[MB_KEY_ROOM];
	char found[MB_KEY_ROOM + 32];
	char stream[MB_STREAM_ROOM];
	char *value;
	size_t length;
	int error;

	error = mb_stream(folder, stream);
	if (error == 0)
		error = mb_key(stream, id, key);
	if (error == 0)
		error = mb_found_key(serial, key, found, sizeof(found));
	if (error == EINVAL || error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;

	/* The record is a message's own, without the head of a synced item. */
	if (message->item.date == 0)
		message->item.date = mail_line_now(line);
	value = NULL;
	length = 0U;
	error = mb_item_write(&message->item, &value, &length);
	if (error == EINVAL || error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;
	error = ol_batch_put(batch, found, value, length);
	free(value);
	return error;
}
