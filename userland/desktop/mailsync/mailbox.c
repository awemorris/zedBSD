/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of an account's table of Mail: one message, one folder, and what
 * the service can do (mailbox.h).  What is written is made fit first (texts
 * are cleaned and cut, names that are too long are left out), and what is read
 * is refused when it does not have the shape or passes the limits.
 */

#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The keys of the folders' records, and of what the service can do. */
#define FOLDER_PREFIX		"k/folder/"
#define SERVICE_KEY		"k/service"

/* Room of a folder's key: the prefix, the stream and the end. */
#define FOLDER_KEY_ROOM		(sizeof(FOLDER_PREFIX) - 1U + MB_STREAM_ROOM)

/*
 * One folder's record made ready before the batch is touched: its key and the
 * bytes that will stand under it.  The value is owned.
 */
struct folder_record {
	char key[FOLDER_KEY_ROOM];
	char *value;
	size_t length;
};

/*
 * The words the roles of folders are written with, indexed by enum mb_role.
 * MB_ROLE_NONE is never written, so its place is empty.  Constant.
 */
static const char *const role_words[] = {
	NULL,
	"inbox",
	"sent",
	"drafts",
	"archive",
	"trash",
	"junk"
};

/* U+FFFD, which stands for one byte that is not part of a character.  Constant. */
static const unsigned char replacement_character[] = { 0xefU, 0xbfU, 0xbdU };

static size_t text_character(const unsigned char *bytes, size_t left, unsigned *code);
static int text_hex(char byte);
static int record_clean(const char *text, size_t most, int cut, char **clean);
static int record_put_text(struct mj_value *object, const char *key, const char *text, size_t most);
static int record_put_name(struct mj_value *object, const char *key, const char *text, size_t most);
static int record_string(const char *text, struct mj_value **node);
static int record_parse(const void *value, size_t length, struct mj_value **root);
static int record_number(struct mj_value *object, const char *key, int64_t fallback, int64_t lowest, int64_t highest, int64_t *number);
static int record_text(struct mj_value *object, const char *key, size_t most, char **text);
static int person_clean(const struct mb_person *person, char **name, char **address, int *too_long);
static int person_pair(const char *name, const char *address, struct mj_value **pair);
static int item_put_sender(struct mj_value *root, const struct mb_person *sender);
static int item_put_receiver(struct mj_value *array, const struct mb_person *person, size_t *left, int64_t *more);
static int item_put_receivers(struct mj_value *root, const char *key, const struct mb_person *people, size_t count, size_t *left, int64_t *more);
static int item_put_people(struct mj_value *root, const struct mb_item *item);
static int item_put_flags(struct mj_value *root, const struct mb_item *item);
static int item_put_labels(struct mj_value *root, const struct mb_item *item);
static int person_read(struct mj_value *pair, struct mb_person *person);
static int item_read_receivers(struct mj_value *root, const char *key, struct mb_person **people, size_t *count, size_t *total);
static int item_read_people(struct mj_value *root, struct mb_item *item);
static int item_read_words(struct mj_value *root, struct mb_item *item);
static int item_read_labels(struct mj_value *root, struct mb_item *item);
static int item_read_numbers(struct mj_value *root, struct mb_item *item);
static int folder_record_make(const struct mb_folder *folder, struct folder_record *record);
static int folder_record_put(struct ol_db *db, struct ol_batch *batch, const struct folder_record *record);
static int folders_remove_gone(struct ol_db *db, struct ol_batch *batch, const struct folder_record *records, size_t count);
static int folder_read(const void *value, size_t length, struct mb_folder *folder);
static int folder_read_parent(struct mj_value *root, struct mb_folder *folder);
static int folder_read_role(struct mj_value *root, struct mb_folder *folder);
static int folder_list_add(struct mb_folder **list, size_t *used, size_t *room, const struct mb_folder *folder);
static void folder_clear(struct mb_folder *folder);
static int folder_order(const void *one, const void *other);

/*
 * Makes a text of a service fit for a record.
 *
 * The result is valid UTF-8 without control characters (each becomes a space,
 * and each byte that is not part of a character becomes U+FFFD), cut before
 * the first character that would pass most bytes.  NULL bytes give an empty
 * text.  The result is the caller's.
 */
int
mb_text_clean(
	const char *bytes,
	size_t length,
	size_t most,
	char **text)
{
	const unsigned char *data;
	const unsigned char *piece;
	char *clean;
	size_t room;
	size_t at;
	size_t used;
	size_t step;
	size_t piece_length;
	unsigned code;

	/* Clears the result, and reads nothing when there are no bytes. */
	if (text == NULL)
		return EINVAL;
	*text = NULL;
	if (bytes == NULL)
		length = 0U;

	/* Takes room for the longest the result can be. */
	if (length > most / 3U)
		room = most + 1U;
	else
		room = length * 3U + 1U;
	clean = malloc(room);
	if (clean == NULL)
		return ENOMEM;

	/* Copies one character after another while it still fits. */
	data = (const unsigned char *)bytes;
	used = 0U;
	for (at = 0U; at < length; at += step) {
		/* Finds the character that starts here. */
		step = text_character(data + at, length - at, &code);
		piece = data + at;
		piece_length = step;

		/* A broken byte becomes U+FFFD, a control character a space. */
		if (step == 0U) {
			step = 1U;
			piece = replacement_character;
			piece_length = sizeof(replacement_character);
		} else if (code < 0x20U || (code >= 0x7fU && code <= 0x9fU)) {
			piece = (const unsigned char *)" ";
			piece_length = 1U;
		}

		/* Stops before a character that would pass the limit. */
		if (piece_length > most - used)
			break;

		memcpy(clean + used, piece, piece_length);
		used += piece_length;
	}

	/* Ends the text. */
	clean[used] = '\0';

	/* Succeeded: the caller owns the text. */
	*text = clean;
	return 0;
}

/*
 * Gives the name of a folder's stream in the table's keys: the first sixteen
 * hex digits of the SHA-256 of the folder's id.
 */
int
mb_stream(
	const char *folder_id,
	char stream[MB_STREAM_ROOM])
{
	char digest[SHA256_DIGEST_STRING_LENGTH];
	size_t length;

	/* A folder needs an id to have a stream. */
	if (stream == NULL)
		return EINVAL;
	stream[0] = '\0';
	if (folder_id == NULL || folder_id[0] == '\0')
		return EINVAL;

	/* Takes the start of the digest of the id. */
	length = strlen(folder_id);
	SHA256Data((const uint8_t *)folder_id, length, digest);
	memcpy(stream, digest, MB_STREAM_ROOM - 1U);
	stream[MB_STREAM_ROOM - 1U] = '\0';

	/* Succeeded: the stream's name is filled. */
	return 0;
}

/*
 * Makes the key of a message of a stream.
 *
 * An id too long for a key gives EMSGSIZE; the caller passes that message
 * over.
 */
int
mb_key(
	const char *stream,
	const char *id,
	char key[MB_KEY_ROOM])
{
	int error;

	/* Lets the sync's key form the key, so that both read the same. */
	error = ol_key(key, MB_KEY_ROOM, stream, id);
	if (error != 0)
		return error;

	/* Succeeded: the key is filled. */
	return 0;
}

/*
 * Splits a message's key into its stream and its id.
 *
 * Both are left empty on failure.  EMSGSIZE means the id does not fit in room.
 */
int
mb_key_split(
	const char *key,
	char stream[MB_STREAM_ROOM],
	char *id,
	size_t room)
{
	const char *start;
	const char *slash;
	const char *at;
	size_t stream_length;
	size_t used;
	int compare;
	int high;
	int low;
	int byte;

	/* Leaves both texts empty until the whole key is read. */
	if (key == NULL || stream == NULL || id == NULL || room == 0U)
		return EINVAL;
	stream[0] = '\0';
	id[0] = '\0';

	/* A key starts with i/ and a stream of one to sixteen bytes. */
	compare = strncmp(key, "i/", 2U);
	if (compare != 0)
		return EINVAL;
	start = key + 2;
	slash = strchr(start, '/');
	if (slash == NULL)
		return EINVAL;
	stream_length = (size_t)(slash - start);
	if (stream_length == 0U || stream_length > MB_STREAM_ROOM - 1U)
		return EINVAL;

	/* Turns every %XX of the id back into its byte. */
	used = 0U;
	at = slash + 1;
	while (*at != '\0') {
		byte = (unsigned char)*at;
		if (byte == '%') {
			high = text_hex(at[1]);
			if (high < 0)
				goto refused;
			low = text_hex(at[2]);
			if (low < 0)
				goto refused;
			byte = high * 16 + low;
			if (byte == 0)
				goto refused;
			at += 3;
		} else {
			at++;
		}

		/* Stops when the id and its end no longer fit. */
		if (used + 1U >= room) {
			id[0] = '\0';
			return EMSGSIZE;
		}

		id[used] = (char)byte;
		used++;
	}

	/* A key has an id. */
	if (used == 0U)
		goto refused;

	/* Succeeded: both texts are filled. */
	id[used] = '\0';
	memcpy(stream, start, stream_length);
	stream[stream_length] = '\0';
	return 0;

refused:
	id[0] = '\0';
	return EINVAL;
}

/*
 * Gives the path of a file of a message's body, under the account's directory.
 *
 * The name comes from the SHA-256 of the whole key.  No directory is made.
 */
int
mb_body_path(
	const char *directory,
	const char *key,
	unsigned what,
	char *path,
	size_t room)
{
	char digest[SHA256_DIGEST_STRING_LENGTH];
	const char *suffix;
	size_t length;
	int written;

	/* Takes the suffix of the file asked for. */
	if (directory == NULL || key == NULL || path == NULL)
		return EINVAL;
	if (what == MB_BODY_WHOLE)
		suffix = "eml";
	else if (what == MB_BODY_WORDS)
		suffix = "txt";
	else
		return EINVAL;

	/* Names the file after the digest of the key. */
	length = strlen(key);
	SHA256Data((const uint8_t *)key, length, digest);
	written = snprintf(path, room, "%s/body/%.2s/%s.%s", directory, digest, digest, suffix);
	if (written < 0)
		return EINVAL;

	/* A cut path would name another file. */
	if ((size_t)written >= room) {
		if (room != 0U)
			path[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Succeeded: the path is filled. */
	return 0;
}

/*
 * Makes an item empty: no texts, no people, and a size that is not known.
 */
void
mb_item_init(
	struct mb_item *item)
{
	memset(item, 0, sizeof(*item));
	item->size = -1;
}

/*
 * Releases everything an item owns and makes it empty again.
 */
void
mb_item_clear(
	struct mb_item *item)
{
	size_t at;

	/* Clearing nothing is allowed. */
	if (item == NULL)
		return;

	/* Releases the sender and the receivers. */
	free(item->from.name);
	free(item->from.address);
	for (at = 0U; item->to != NULL && at < item->to_count; at++) {
		free(item->to[at].name);
		free(item->to[at].address);
	}
	free(item->to);
	for (at = 0U; item->cc != NULL && at < item->cc_count; at++) {
		free(item->cc[at].name);
		free(item->cc[at].address);
	}
	free(item->cc);

	/* Releases the texts and the labels. */
	free(item->subject);
	free(item->message_id);
	free(item->preview);
	free(item->thread);
	for (at = 0U; item->labels != NULL && at < item->label_count; at++)
		free(item->labels[at]);
	free(item->labels);

	/* Leaves nothing behind that points at what was released. */
	mb_item_init(item);
}

/*
 * Reads the record of a message.
 *
 * A record of a newer version gives ENOTSUP; one of a wrong shape or over a
 * limit gives EINVAL.  Fields nobody knows are passed over.
 */
int
mb_item_read(
	const void *value,
	size_t length,
	struct mb_item *item)
{
	struct mj_value *root;
	int error;

	/* Starts from an empty item. */
	if (item == NULL)
		return EINVAL;
	mb_item_init(item);

	/* Parses the record and its version. */
	error = record_parse(value, length, &root);
	if (error != 0)
		return error;

	/* Reads the fields, group by group. */
	error = item_read_people(root, item);
	if (error == 0)
		error = item_read_words(root, item);
	if (error == 0)
		error = item_read_labels(root, item);
	if (error == 0)
		error = item_read_numbers(root, item);
	mj_free(root);

	/* Keeps nothing of a record that was refused. */
	if (error != 0) {
		mb_item_clear(item);
		return error;
	}

	/* Succeeded: the item holds the record. */
	return 0;
}

/*
 * Writes the record of a message.
 *
 * Every text is made fit on the way in; the item itself is not changed.  The
 * value is the caller's.
 */
int
mb_item_write(
	const struct mb_item *item,
	char **value,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Clears the results before anything can fail. */
	if (item == NULL || value == NULL || length == NULL)
		return EINVAL;
	*value = NULL;
	*length = 0U;

	/* Builds the record field by field, in the order it is written. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", MB_RECORD_VERSION);
	if (error == 0)
		error = item_put_people(root, item);
	if (error == 0)
		error = record_put_text(root, "subject", item->subject, MB_SUBJECT_MAX);
	if (error == 0)
		error = ol_json_set_integer(root, "date", item->date);
	if (error == 0)
		error = record_put_name(root, "mid", item->message_id, MB_MESSAGE_ID_MAX);
	if (error == 0)
		error = record_put_text(root, "preview", item->preview, MB_PREVIEW_MAX);
	if (error == 0)
		error = item_put_flags(root, item);
	if (error == 0)
		error = item_put_labels(root, item);
	if (error == 0)
		error = record_put_name(root, "thread", item->thread, MB_THREAD_MAX);
	if (error == 0)
		error = ol_json_write(root, value, length);
	mj_free(root);

	/* Reports why the record could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the value. */
	return 0;
}

/*
 * Reads the folders of an account: those of a role first, in the order of enum
 * mb_role, then the others by name.
 *
 * One record that is broken is passed over; a newer version's record fails the
 * whole read.  The list is the caller's (mb_folders_free).
 */
int
mb_folders_read(
	struct ol_db *db,
	struct mb_folder **folders,
	size_t *count)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	struct mb_folder *list;
	struct mb_folder folder;
	void *value;
	size_t length;
	size_t key_length;
	size_t used;
	size_t room;
	int error;

	/* Clears the results before anything can fail. */
	if (db == NULL || folders == NULL || count == NULL)
		return EINVAL;
	*folders = NULL;
	*count = 0U;

	/* Goes through the folders' records in the order of their keys. */
	list = NULL;
	used = 0U;
	room = 0U;
	after = NULL;
	for (;;) {
		/* Finds the next record. */
		error = ol_db_next(db, FOLDER_PREFIX, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			goto failed;
		key_length = strlen(key);
		memcpy(previous, key, key_length + 1U);
		after = previous;

		/* Takes its bytes; a record removed meanwhile is not there. */
		value = NULL;
		length = 0U;
		error = ol_db_get(db, key, &value, &length);
		if (error == ENOENT)
			continue;
		if (error != 0)
			goto failed;

		/* Reads it, and passes over one that is broken. */
		memset(&folder, 0, sizeof(folder));
		error = folder_read(value, length, &folder);
		free(value);
		if (error == EINVAL || error == EMSGSIZE)
			continue;
		if (error != 0)
			goto failed;

		/* Adds it to the list, which owns its texts from here. */
		error = folder_list_add(&list, &used, &room, &folder);
		if (error != 0) {
			folder_clear(&folder);
			goto failed;
		}
	}

	/* Orders the folders for a window to show. */
	if (used > 1U)
		qsort(list, used, sizeof(*list), folder_order);

	/* Succeeded: the caller owns the list. */
	*folders = list;
	*count = used;
	return 0;

failed:
	mb_folders_free(list, used);
	return error;
}

/*
 * Puts the records of the folders the service told into a batch, and removes
 * those of folders it no longer tells.
 *
 * Every record is made before the batch is touched, and a record that is the
 * same as the table's is not put again.  Nothing is committed here.
 */
int
mb_folders_put(
	struct ol_db *db,
	struct ol_batch *batch,
	const struct mb_folder *folders,
	size_t count)
{
	struct folder_record *records;
	size_t at;
	int error;

	/* Refuses more folders than a table holds. */
	if (db == NULL || batch == NULL || (folders == NULL && count != 0U))
		return EINVAL;
	if (count > MB_FOLDERS_MAX)
		return EMSGSIZE;

	/* Makes every record first, so that one wrong folder changes nothing. */
	records = calloc(count + 1U, sizeof(*records));
	if (records == NULL)
		return ENOMEM;
	error = 0;
	for (at = 0U; at < count && error == 0; at++)
		error = folder_record_make(&folders[at], &records[at]);

	/* Puts the records that differ from the table's. */
	for (at = 0U; at < count && error == 0; at++)
		error = folder_record_put(db, batch, &records[at]);

	/* Removes the records of the folders that are gone. */
	if (error == 0)
		error = folders_remove_gone(db, batch, records, count);

	/* Releases the records made here. */
	for (at = 0U; at < count; at++)
		free(records[at].value);
	free(records);

	/* Reports why the folders could not be put. */
	if (error != 0)
		return error;

	/* Succeeded: the batch holds what changed. */
	return 0;
}

/*
 * Releases a list of folders from mb_folders_read.
 */
void
mb_folders_free(
	struct mb_folder *folders,
	size_t count)
{
	size_t at;

	/* Releasing no list is allowed. */
	if (folders == NULL)
		return;

	/* Releases the texts of each folder, then the list. */
	for (at = 0U; at < count; at++)
		folder_clear(&folders[at]);
	free(folders);
}

/*
 * Reads what the service can do with a message (MB_CAN_*); 0 when nothing is
 * told yet.
 */
int
mb_can_read(
	struct ol_db *db,
	unsigned *can)
{
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t removes;
	int64_t moves;
	int64_t searches;
	int error;

	/* Clears the result before anything can fail. */
	if (db == NULL || can == NULL)
		return EINVAL;
	*can = 0U;

	/* Takes the record; a table without one is told nothing. */
	value = NULL;
	length = 0U;
	error = ol_db_get(db, SERVICE_KEY, &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Parses it and reads its flags. */
	error = record_parse(value, length, &root);
	free(value);
	if (error != 0)
		return error;
	error = record_number(root, "remove", 0, 0, 1, &removes);
	if (error == 0)
		error = record_number(root, "move", 0, 0, 1, &moves);
	if (error == 0)
		error = record_number(root, "search", 0, 0, 1, &searches);
	mj_free(root);
	if (error != 0)
		return error;

	/* Gathers the flags into the bits. */
	if (removes != 0)
		*can |= MB_CAN_REMOVE;
	if (moves != 0)
		*can |= MB_CAN_MOVE;
	if (searches != 0)
		*can |= MB_CAN_SEARCH;

	/* Succeeded: the bits tell what the service can do. */
	return 0;
}

/*
 * Puts what the service can do (MB_CAN_*) into a batch.
 */
int
mb_can_put(
	struct ol_batch *batch,
	unsigned can)
{
	struct mj_value *root;
	char *value;
	size_t length;
	int removes;
	int moves;
	int searches;
	int error;

	/* Takes each bit as a flag of the record. */
	if (batch == NULL)
		return EINVAL;
	removes = 0;
	if ((can & MB_CAN_REMOVE) != 0U)
		removes = 1;
	moves = 0;
	if ((can & MB_CAN_MOVE) != 0U)
		moves = 1;
	searches = 0;
	if ((can & MB_CAN_SEARCH) != 0U)
		searches = 1;

	/* Writes the record. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	error = ol_json_set_integer(root, "v", MB_RECORD_VERSION);
	if (error == 0)
		error = ol_json_set_integer(root, "remove", removes);
	if (error == 0)
		error = ol_json_set_integer(root, "move", moves);
	if (error == 0)
		error = ol_json_set_integer(root, "search", searches);
	if (error == 0)
		error = ol_json_write(root, &value, &length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Puts it under its key. */
	error = ol_batch_put(batch, SERVICE_KEY, value, length);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the record. */
	return 0;
}

/* Gives the length of the UTF-8 character at bytes and its code point, or 0 when there is none. */
static size_t
text_character(
	const unsigned char *bytes,
	size_t left,
	unsigned *code)
{
	unsigned first;
	unsigned value;
	unsigned lowest;
	unsigned highest;
	size_t length;
	size_t at;

	/* One byte of ASCII is a character by itself. */
	first = bytes[0];
	if (first < 0x80U) {
		*code = first;
		return 1U;
	}

	/* The first byte tells the length and limits the second (no long forms, no surrogates). */
	lowest = 0x80U;
	highest = 0xbfU;
	if (first >= 0xc2U && first <= 0xdfU) {
		length = 2U;
		value = first & 0x1fU;
	} else if (first >= 0xe0U && first <= 0xefU) {
		length = 3U;
		value = first & 0x0fU;
		if (first == 0xe0U)
			lowest = 0xa0U;
		if (first == 0xedU)
			highest = 0x9fU;
	} else if (first >= 0xf0U && first <= 0xf4U) {
		length = 4U;
		value = first & 0x07U;
		if (first == 0xf0U)
			lowest = 0x90U;
		if (first == 0xf4U)
			highest = 0x8fU;
	} else {
		return 0U;
	}

	/* A character cut off by the end is not one. */
	if (length > left)
		return 0U;

	/* Takes six bits of each following byte. */
	for (at = 1U; at < length; at++) {
		if (bytes[at] < lowest || bytes[at] > highest)
			return 0U;
		value = (value << 6) | (bytes[at] & 0x3fU);
		lowest = 0x80U;
		highest = 0xbfU;
	}

	/* Succeeded: the character and its length. */
	*code = value;
	return length;
}

/* Gives the value of a hex digit, or -1. */
static int
text_hex(
	char byte)
{
	/* Digits, then letters of either case. */
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;

	/* Not a hex digit. */
	return -1;
}

/*
 * Cleans a text for a record.  A shown text (cut) is cut at most bytes; a text
 * that names something is left out when it is longer.  *clean is NULL when
 * there is nothing to write.
 */
static int
record_clean(
	const char *text,
	size_t most,
	int cut,
	char **clean)
{
	char *made;
	size_t length;
	size_t limit;
	int error;

	/* An absent or empty text is not written. */
	*clean = NULL;
	if (text == NULL)
		return 0;
	length = strlen(text);
	if (length == 0U)
		return 0;

	/* A name is cleaned past its limit, so that one too long shows itself. */
	limit = most;
	if (cut == 0)
		limit = most + 4U;
	made = NULL;
	error = mb_text_clean(text, length, limit, &made);
	if (error != 0)
		return error;

	/* Leaves out a name that is still longer than its limit. */
	length = strlen(made);
	if (length == 0U || length > most) {
		free(made);
		return 0;
	}

	/* Succeeded: the caller owns the text. */
	*clean = made;
	return 0;
}

/* Adds a shown text to a record, cut to its limit. */
static int
record_put_text(
	struct mj_value *object,
	const char *key,
	const char *text,
	size_t most)
{
	char *clean;
	int error;

	/* Cleans and cuts the text. */
	error = record_clean(text, most, 1, &clean);
	if (error != 0)
		return error;
	if (clean == NULL)
		return 0;

	/* Sets it in the record. */
	error = ol_json_set_text(object, key, clean);
	free(clean);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the text. */
	return 0;
}

/* Adds a text that names something to a record, or leaves it out when too long. */
static int
record_put_name(
	struct mj_value *object,
	const char *key,
	const char *text,
	size_t most)
{
	char *clean;
	int error;

	/* Cleans the text. */
	error = record_clean(text, most, 0, &clean);
	if (error != 0)
		return error;
	if (clean == NULL)
		return 0;

	/* Sets it in the record. */
	error = ol_json_set_text(object, key, clean);
	free(clean);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the text. */
	return 0;
}

/* Makes a JSON string node holding a text. */
static int
record_string(
	const char *text,
	struct mj_value **node)
{
	struct mj_value *made;

	/* Makes the node. */
	*node = NULL;
	made = mj_new(MJ_STRING);
	if (made == NULL)
		return ENOMEM;

	/* Gives it its own copy of the text. */
	made->text = strdup(text);
	if (made->text == NULL) {
		mj_free(made);
		return ENOMEM;
	}

	/* Succeeded: the caller owns the node. */
	*node = made;
	return 0;
}

/* Parses a record, which is an object of a version this code reads. */
static int
record_parse(
	const void *value,
	size_t length,
	struct mj_value **root)
{
	struct mj_value *parsed;
	int64_t version;
	int error;

	/* Parses the text. */
	*root = NULL;
	parsed = NULL;
	error = ol_json_parse(value, length, &parsed);
	if (error != 0)
		return error;

	/* Checks the shape and the version. */
	version = 0;
	if (parsed->type != MJ_OBJECT)
		error = EINVAL;
	if (error == 0)
		error = record_number(parsed, "v", 0, 1, INT64_MAX, &version);
	if (error == 0 && version == 0)
		error = EINVAL;
	if (error == 0 && version > MB_RECORD_VERSION)
		error = ENOTSUP;
	if (error != 0) {
		mj_free(parsed);
		return error;
	}

	/* Succeeded: the caller owns the tree. */
	*root = parsed;
	return 0;
}

/* Reads a whole number of a record within its limits; fallback when it is absent. */
static int
record_number(
	struct mj_value *object,
	const char *key,
	int64_t fallback,
	int64_t lowest,
	int64_t highest,
	int64_t *number)
{
	struct mj_value *member;
	int64_t told;
	int error;

	/* An absent member reads as the fallback. */
	*number = fallback;
	member = mj_get(object, key);
	if (member == NULL)
		return 0;

	/* It must be a number, not a string of digits. */
	if (member->type != MJ_NUMBER)
		return EINVAL;
	error = ol_json_integer(object, key, &told);
	if (error != 0)
		return EINVAL;

	/* It must be within its limits. */
	if (told < lowest || told > highest)
		return EINVAL;

	/* Succeeded: the number. */
	*number = told;
	return 0;
}

/* Reads a text of a record, no longer than most; NULL when it is absent or empty. */
static int
record_text(
	struct mj_value *object,
	const char *key,
	size_t most,
	char **text)
{
	struct mj_value *member;
	size_t length;

	/* An absent member reads as no text. */
	*text = NULL;
	member = mj_get(object, key);
	if (member == NULL)
		return 0;

	/* It must be a string within its limit. */
	if (member->type != MJ_STRING)
		return EINVAL;
	length = strlen(member->text);
	if (length > most)
		return EINVAL;
	if (length == 0U)
		return 0;

	/* Copies it for the caller. */
	*text = strdup(member->text);
	if (*text == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Cleans the name and address of a person; too_long tells an address that cannot be kept. */
static int
person_clean(
	const struct mb_person *person,
	char **name,
	char **address,
	int *too_long)
{
	int error;

	/* Cleans the address, which is kept whole or not at all. */
	*name = NULL;
	*address = NULL;
	*too_long = 0;
	error = record_clean(person->address, MB_ADDRESS_MAX, 0, address);
	if (error != 0)
		return error;
	if (*address == NULL && person->address != NULL && person->address[0] != '\0')
		*too_long = 1;

	/* Cleans and cuts the name. */
	error = record_clean(person->name, MB_NAME_MAX, 1, name);
	if (error != 0) {
		free(*address);
		*address = NULL;
		return error;
	}

	/* Succeeded: the caller owns both texts. */
	return 0;
}

/* Makes the array [name, address] of one person; an absent text is written empty. */
static int
person_pair(
	const char *name,
	const char *address,
	struct mj_value **pair)
{
	struct mj_value *array;
	struct mj_value *first;
	struct mj_value *second;
	int error;

	/* Makes the array. */
	*pair = NULL;
	if (name == NULL)
		name = "";
	if (address == NULL)
		address = "";
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;

	/* Adds the name. */
	error = record_string(name, &first);
	if (error != 0) {
		mj_free(array);
		return error;
	}
	mj_append(array, first);

	/* Adds the address. */
	error = record_string(address, &second);
	if (error != 0) {
		mj_free(array);
		return error;
	}
	mj_append(array, second);

	/* Succeeded: the caller owns the array. */
	*pair = array;
	return 0;
}

/* Adds the sender to a record, unless there is nothing to say or the address cannot be kept. */
static int
item_put_sender(
	struct mj_value *root,
	const struct mb_person *sender)
{
	struct mj_value *pair;
	char *name;
	char *address;
	int too_long;
	int error;

	/* Cleans the sender's texts. */
	error = person_clean(sender, &name, &address, &too_long);
	if (error != 0)
		return error;

	/* Writes a sender with a name or an address; a long address writes none. */
	pair = NULL;
	if (too_long == 0 && (name != NULL || address != NULL)) {
		error = person_pair(name, address, &pair);
		if (error == 0) {
			error = mj_attach(root, "from", pair);
			if (error != 0)
				mj_free(pair);
		}
	}
	free(name);
	free(address);
	if (error != 0)
		return error;

	/* Succeeded: the record holds what can be said of the sender. */
	return 0;
}

/* Adds one receiver to a list while there is room, or counts it as left out. */
static int
item_put_receiver(
	struct mj_value *array,
	const struct mb_person *person,
	size_t *left,
	int64_t *more)
{
	struct mj_value *pair;
	char *name;
	char *address;
	int too_long;
	int error;

	/* A receiver past the limit is only counted. */
	if (*left == 0U) {
		if (*more < INT64_MAX)
			(*more)++;
		return 0;
	}

	/* Cleans the receiver's texts. */
	error = person_clean(person, &name, &address, &too_long);
	if (error != 0)
		return error;

	/* A receiver without an address that can be kept is only counted. */
	if (address == NULL) {
		if (*more < INT64_MAX)
			(*more)++;
		free(name);
		return 0;
	}

	/* Adds the receiver to the list. */
	error = person_pair(name, address, &pair);
	free(name);
	free(address);
	if (error != 0)
		return error;
	mj_append(array, pair);
	(*left)--;

	/* Succeeded: the list holds the receiver. */
	return 0;
}

/* Adds the to or the cc list to a record; an empty list is not written. */
static int
item_put_receivers(
	struct mj_value *root,
	const char *key,
	const struct mb_person *people,
	size_t count,
	size_t *left,
	int64_t *more)
{
	struct mj_value *array;
	size_t at;
	int error;

	/* Collects the receivers that can be kept. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = 0;
	for (at = 0U; people != NULL && at < count && error == 0; at++)
		error = item_put_receiver(array, &people[at], left, more);

	/* Puts a list with someone in it into the record, which then owns it. */
	if (error == 0 && array->child != NULL) {
		error = mj_attach(root, key, array);
		if (error == 0)
			array = NULL;
	}
	mj_free(array);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the list. */
	return 0;
}

/* Adds the sender, the receivers and the number left out. */
static int
item_put_people(
	struct mj_value *root,
	const struct mb_item *item)
{
	size_t left;
	int64_t more;
	int error;

	/* Starts from the receivers already known to be left out. */
	more = item->more;
	if (more < 0)
		more = 0;
	left = MB_PEOPLE_MAX;

	/* Adds the sender, then to and cc under one limit. */
	error = item_put_sender(root, &item->from);
	if (error == 0)
		error = item_put_receivers(root, "to", item->to, item->to_count, &left, &more);
	if (error == 0)
		error = item_put_receivers(root, "cc", item->cc, item->cc_count, &left, &more);
	if (error == 0 && more != 0)
		error = ol_json_set_integer(root, "more", more);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the people. */
	return 0;
}

/* Adds the read, draft and file flags and the size. */
static int
item_put_flags(
	struct mj_value *root,
	const struct mb_item *item)
{
	int64_t size;
	int seen;
	int draft;
	int file;
	int error;

	/* Makes each flag 0 or 1, and a size below -1 not known. */
	seen = 0;
	if (item->read != 0)
		seen = 1;
	draft = 0;
	if (item->draft != 0)
		draft = 1;
	file = 0;
	if (item->file != 0)
		file = 1;
	size = item->size;
	if (size < -1)
		size = -1;

	/* Writes them in their order. */
	error = ol_json_set_integer(root, "read", seen);
	if (error == 0)
		error = ol_json_set_integer(root, "draft", draft);
	if (error == 0)
		error = ol_json_set_integer(root, "file", file);
	if (error == 0)
		error = ol_json_set_integer(root, "size", size);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the flags. */
	return 0;
}

/* Adds the first labels that can be kept; an empty list is not written. */
static int
item_put_labels(
	struct mj_value *root,
	const struct mb_item *item)
{
	struct mj_value *array;
	struct mj_value *node;
	char *label;
	size_t at;
	size_t written;
	int error;

	/* Collects the labels up to their limit. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	written = 0U;
	error = 0;
	for (at = 0U; item->labels != NULL && at < item->label_count && written < MB_LABELS_MAX && error == 0; at++) {
		/* A label too long is left out. */
		error = record_clean(item->labels[at], MB_LABEL_MAX, 0, &label);
		if (error != 0 || label == NULL)
			continue;

		/* Adds the label to the list. */
		error = record_string(label, &node);
		free(label);
		if (error != 0)
			continue;
		mj_append(array, node);
		written++;
	}

	/* Puts a list with a label in it into the record, which then owns it. */
	if (error == 0 && array->child != NULL) {
		error = mj_attach(root, "labels", array);
		if (error == 0)
			array = NULL;
	}
	mj_free(array);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the labels. */
	return 0;
}

/* Reads one person from the array [name, address]. */
static int
person_read(
	struct mj_value *pair,
	struct mb_person *person)
{
	struct mj_value *name;
	struct mj_value *address;
	size_t name_length;
	size_t address_length;

	/* The pair holds exactly two strings. */
	if (pair->type != MJ_ARRAY)
		return EINVAL;
	name = pair->child;
	if (name == NULL || name->type != MJ_STRING)
		return EINVAL;
	address = name->next;
	if (address == NULL || address->type != MJ_STRING || address->next != NULL)
		return EINVAL;

	/* Both are within their limits. */
	name_length = strlen(name->text);
	address_length = strlen(address->text);
	if (name_length > MB_NAME_MAX || address_length > MB_ADDRESS_MAX)
		return EINVAL;

	/* Copies the name, when there is one. */
	if (name_length != 0U) {
		person->name = strdup(name->text);
		if (person->name == NULL)
			return ENOMEM;
	}

	/* Copies the address, when there is one. */
	if (address_length != 0U) {
		person->address = strdup(address->text);
		if (person->address == NULL)
			return ENOMEM;
	}

	/* Succeeded: the person holds the texts. */
	return 0;
}

/* Reads the to or the cc list, under the one limit of both (total). */
static int
item_read_receivers(
	struct mj_value *root,
	const char *key,
	struct mb_person **people,
	size_t *count,
	size_t *total)
{
	struct mj_value *array;
	struct mj_value *element;
	size_t members;
	size_t at;
	int error;

	/* An absent list has no one. */
	array = mj_get(root, key);
	if (array == NULL)
		return 0;
	if (array->type != MJ_ARRAY)
		return EINVAL;

	/* Counts the members against what is left of the limit. */
	members = 0U;
	for (element = array->child; element != NULL; element = element->next)
		members++;
	if (members > MB_PEOPLE_MAX - *total)
		return EINVAL;
	if (members == 0U)
		return 0;

	/* Makes the list, which the item's clearing releases from here. */
	*people = calloc(members, sizeof(**people));
	if (*people == NULL)
		return ENOMEM;
	*count = members;
	*total += members;

	/* Reads each person. */
	at = 0U;
	for (element = array->child; element != NULL; element = element->next) {
		error = person_read(element, &(*people)[at]);
		if (error != 0)
			return error;
		at++;
	}

	/* Succeeded: the list holds them all. */
	return 0;
}

/* Reads the sender and the receivers. */
static int
item_read_people(
	struct mj_value *root,
	struct mb_item *item)
{
	struct mj_value *sender;
	size_t total;
	int error;

	/* Reads the sender, when there is one. */
	error = 0;
	sender = mj_get(root, "from");
	if (sender != NULL)
		error = person_read(sender, &item->from);

	/* Reads to and cc. */
	total = 0U;
	if (error == 0)
		error = item_read_receivers(root, "to", &item->to, &item->to_count, &total);
	if (error == 0)
		error = item_read_receivers(root, "cc", &item->cc, &item->cc_count, &total);
	if (error != 0)
		return error;

	/* Succeeded: the item holds the people. */
	return 0;
}

/* Reads the subject, the message's id, the preview and the thread. */
static int
item_read_words(
	struct mj_value *root,
	struct mb_item *item)
{
	int error;

	/* Reads each text within its limit. */
	error = record_text(root, "subject", MB_SUBJECT_MAX, &item->subject);
	if (error == 0)
		error = record_text(root, "mid", MB_MESSAGE_ID_MAX, &item->message_id);
	if (error == 0)
		error = record_text(root, "preview", MB_PREVIEW_MAX, &item->preview);
	if (error == 0)
		error = record_text(root, "thread", MB_THREAD_MAX, &item->thread);
	if (error != 0)
		return error;

	/* Succeeded: the item holds the texts. */
	return 0;
}

/* Reads the labels. */
static int
item_read_labels(
	struct mj_value *root,
	struct mb_item *item)
{
	struct mj_value *array;
	struct mj_value *element;
	size_t members;
	size_t length;

	/* An absent list has no label. */
	array = mj_get(root, "labels");
	if (array == NULL)
		return 0;
	if (array->type != MJ_ARRAY)
		return EINVAL;

	/* Counts the labels against their limit. */
	members = 0U;
	for (element = array->child; element != NULL; element = element->next)
		members++;
	if (members > MB_LABELS_MAX)
		return EINVAL;
	if (members == 0U)
		return 0;

	/* Makes the list. */
	item->labels = calloc(members, sizeof(*item->labels));
	if (item->labels == NULL)
		return ENOMEM;

	/* Copies each label within its limit, passing over an empty one. */
	for (element = array->child; element != NULL; element = element->next) {
		if (element->type != MJ_STRING)
			return EINVAL;
		length = strlen(element->text);
		if (length > MB_LABEL_MAX)
			return EINVAL;
		if (length == 0U)
			continue;
		item->labels[item->label_count] = strdup(element->text);
		if (item->labels[item->label_count] == NULL)
			return ENOMEM;
		item->label_count++;
	}

	/* Succeeded: the item holds the labels. */
	return 0;
}

/* Reads the date, the number left out, the flags and the size. */
static int
item_read_numbers(
	struct mj_value *root,
	struct mb_item *item)
{
	int64_t seen;
	int64_t draft;
	int64_t file;
	int error;

	/* Reads each number within its limits. */
	error = record_number(root, "date", 0, INT64_MIN, INT64_MAX, &item->date);
	if (error == 0)
		error = record_number(root, "more", 0, 0, INT64_MAX, &item->more);
	if (error == 0)
		error = record_number(root, "read", 0, 0, 1, &seen);
	if (error == 0)
		error = record_number(root, "draft", 0, 0, 1, &draft);
	if (error == 0)
		error = record_number(root, "file", 0, 0, 1, &file);
	if (error == 0)
		error = record_number(root, "size", -1, -1, INT64_MAX, &item->size);
	if (error != 0)
		return error;

	/* Keeps the flags. */
	item->read = (int)seen;
	item->draft = (int)draft;
	item->file = (int)file;

	/* Succeeded: the item holds the numbers. */
	return 0;
}

/* Makes the key and the value of one folder's record. */
static int
folder_record_make(
	const struct mb_folder *folder,
	struct folder_record *record)
{
	struct mj_value *root;
	const char *parent_end;
	char stream[MB_STREAM_ROOM];
	size_t length;
	int error;

	/* A folder has an id within its limit. */
	if (folder->id == NULL || folder->id[0] == '\0')
		return EINVAL;
	length = strlen(folder->id);
	if (length > MB_FOLDER_ID_MAX)
		return EINVAL;

	/* Its key comes from the id. */
	error = mb_stream(folder->id, stream);
	if (error != 0)
		return error;
	snprintf(record->key, sizeof(record->key), FOLDER_PREFIX "%s", stream);

	/* Builds the record in its order. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", MB_RECORD_VERSION);
	if (error == 0)
		error = ol_json_set_text(root, "id", folder->id);
	if (error == 0)
		error = record_put_text(root, "name", folder->name, MB_NAME_MAX);
	parent_end = memchr(folder->parent, '\0', MB_STREAM_ROOM);
	if (error == 0 && parent_end == folder->parent + MB_STREAM_ROOM - 1)
		error = ol_json_set_text(root, "parent", folder->parent);
	if (error == 0 && folder->role > MB_ROLE_NONE && folder->role <= MB_ROLE_JUNK)
		error = ol_json_set_text(root, "role", role_words[folder->role]);
	if (error == 0 && folder->unread >= 0)
		error = ol_json_set_integer(root, "unread", folder->unread);
	if (error == 0)
		error = ol_json_write(root, &record->value, &record->length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: the record is ready. */
	return 0;
}

/* Puts a folder's record into the batch when the table's differs. */
static int
folder_record_put(
	struct ol_db *db,
	struct ol_batch *batch,
	const struct folder_record *record)
{
	void *old;
	size_t old_length;
	int compare;
	int same;
	int error;

	/* Compares with what the table has. */
	old = NULL;
	old_length = 0U;
	error = ol_db_get(db, record->key, &old, &old_length);
	if (error != 0 && error != ENOENT)
		return error;
	same = 0;
	if (error == 0 && old_length == record->length) {
		compare = memcmp(old, record->value, record->length);
		if (compare == 0)
			same = 1;
	}
	free(old);
	if (same != 0)
		return 0;

	/* Puts the new record. */
	error = ol_batch_put(batch, record->key, record->value, record->length);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the record. */
	return 0;
}

/* Deletes, in the batch, the records of folders not in the list. */
static int
folders_remove_gone(
	struct ol_db *db,
	struct ol_batch *batch,
	const struct folder_record *records,
	size_t count)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	size_t key_length;
	size_t at;
	int compare;
	int told;
	int error;

	/* Goes through the folders' records of the table. */
	after = NULL;
	for (;;) {
		/* Finds the next record. */
		error = ol_db_next(db, FOLDER_PREFIX, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		key_length = strlen(key);
		memcpy(previous, key, key_length + 1U);
		after = previous;

		/* Looks for its folder in the list. */
		told = 0;
		for (at = 0U; at < count && told == 0; at++) {
			compare = strcmp(records[at].key, key);
			if (compare == 0)
				told = 1;
		}
		if (told != 0)
			continue;

		/* Deletes the record of a folder that is gone. */
		error = ol_batch_delete(batch, key);
		if (error != 0)
			return error;
	}

	/* Succeeded: every folder that is gone is deleted in the batch. */
	return 0;
}

/* Reads the record of one folder. */
static int
folder_read(
	const void *value,
	size_t length,
	struct mb_folder *folder)
{
	struct mj_value *root;
	int error;

	/* Parses the record and its version. */
	error = record_parse(value, length, &root);
	if (error != 0)
		return error;

	/* Reads the id, which a folder must have, and what comes from it. */
	error = record_text(root, "id", MB_FOLDER_ID_MAX, &folder->id);
	if (error == 0 && folder->id == NULL)
		error = EINVAL;
	if (error == 0)
		error = mb_stream(folder->id, folder->stream);

	/* Reads the other fields. */
	if (error == 0)
		error = record_text(root, "name", MB_NAME_MAX, &folder->name);
	if (error == 0)
		error = folder_read_parent(root, folder);
	if (error == 0)
		error = folder_read_role(root, folder);
	if (error == 0)
		error = record_number(root, "unread", -1, 0, INT64_MAX, &folder->unread);
	mj_free(root);

	/* Keeps nothing of a record that was refused. */
	if (error != 0) {
		folder_clear(folder);
		return error;
	}

	/* Succeeded: the folder holds the record. */
	return 0;
}

/* Reads the stream of the folder a folder is in. */
static int
folder_read_parent(
	struct mj_value *root,
	struct mb_folder *folder)
{
	char *parent;
	size_t length;
	int error;

	/* An absent parent is none. */
	error = record_text(root, "parent", MB_STREAM_ROOM - 1U, &parent);
	if (error != 0)
		return error;
	if (parent == NULL)
		return 0;

	/* A parent is a whole stream name. */
	length = strlen(parent);
	if (length != MB_STREAM_ROOM - 1U) {
		free(parent);
		return EINVAL;
	}

	/* Keeps the name of the parent's stream. */
	memcpy(folder->parent, parent, length + 1U);
	free(parent);

	/* Succeeded: the folder knows where it is. */
	return 0;
}

/* Reads the role of a folder; a word nobody knows is none. */
static int
folder_read_role(
	struct mj_value *root,
	struct mb_folder *folder)
{
	struct mj_value *member;
	int role;
	int compare;

	/* An absent role is none. */
	folder->role = MB_ROLE_NONE;
	member = mj_get(root, "role");
	if (member == NULL)
		return 0;
	if (member->type != MJ_STRING)
		return EINVAL;

	/* Finds the word among those of the roles. */
	for (role = MB_ROLE_INBOX; role <= MB_ROLE_JUNK; role++) {
		compare = strcmp(member->text, role_words[role]);
		if (compare == 0)
			folder->role = (enum mb_role)role;
	}

	/* Succeeded: the folder has its role. */
	return 0;
}

/* Adds a folder to a growing list, which takes over its texts. */
static int
folder_list_add(
	struct mb_folder **list,
	size_t *used,
	size_t *room,
	const struct mb_folder *folder)
{
	struct mb_folder *grown;
	size_t wanted;

	/* Grows the list when it is full. */
	if (*used == *room) {
		wanted = *room * 2U + 16U;
		grown = realloc(*list, wanted * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*list = grown;
		*room = wanted;
	}

	/* Puts the folder at the end. */
	(*list)[*used] = *folder;
	(*used)++;

	/* Succeeded: the list holds the folder. */
	return 0;
}

/* Releases the texts of a folder. */
static void
folder_clear(
	struct mb_folder *folder)
{
	/* Releases the two texts and forgets them. */
	free(folder->id);
	free(folder->name);
	folder->id = NULL;
	folder->name = NULL;
}

/* Orders folders: those of a role first, in the order of the roles, then by name. */
static int
folder_order(
	const void *one,
	const void *other)
{
	const struct mb_folder *first;
	const struct mb_folder *second;
	const char *first_name;
	const char *second_name;
	int order;

	/* A folder of a role comes before one without, and roles keep their order. */
	first = one;
	second = other;
	if (first->role != second->role) {
		if (first->role == MB_ROLE_NONE)
			return 1;
		if (second->role == MB_ROLE_NONE)
			return -1;
		if (first->role < second->role)
			return -1;
		return 1;
	}

	/* Then by name, an absent one being empty. */
	first_name = first->name;
	if (first_name == NULL)
		first_name = "";
	second_name = second->name;
	if (second_name == NULL)
		second_name = "";
	order = strcmp(first_name, second_name);
	if (order != 0)
		return order;

	/* Folders of the same name keep a fixed order by their stream. */
	order = strcmp(first->stream, second->stream);
	return order;
}
