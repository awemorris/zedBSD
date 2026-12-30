/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages being written for an account (draft.h).  Every file is written
 * under a temporary name, flushed and renamed into place.  An attachment is
 * put before the draft that names it, and a file the draft no longer names is
 * removed only after the new draft is flushed.
 */

#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/waiting.h"

#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* The directory of the drafts in an account's. */
#define DRAFT_DIRECTORY		"drafts"

/* Limits: the text of a message, the drafts of an account, and what is attached (as Mail's ML_ATTACH_*). */
#define DRAFT_BODY_MAX		((size_t)1024 * 1024)
#define DRAFT_COUNT_MAX		1000U
#define DRAFT_FILES_MAX		16U
#define DRAFT_FILES_BYTES_MAX	((int64_t)25 * 1024 * 1024)

/* The largest draft file read: the text escaped, and room for the rest. */
#define DRAFT_JSON_MAX		((size_t)8 * 1024 * 1024)

/* The version of the draft files. */
#define DRAFT_VERSION		1

/* Room of a file's name in drafts/: a uuid, a dot and a number, or a temporary name. */
#define DRAFT_NAME_ROOM		64

/* How old a file left behind is before it is removed. */
#define DRAFT_STALE_SECONDS	86400

/* The points where a test stops the process or makes a step fail. */
#ifdef MB_DRAFT_TEST_HOOKS
extern int mb_draft_test_point(const char *point);
#define DRAFT_POINT(point)	mb_draft_test_point(point)
#else
#define DRAFT_POINT(point)	0
#endif

/* One file of drafts/ in a mark. */
struct draft_print {
	char *name;
	uint64_t size;
	char hex[SHA256_DIGEST_STRING_LENGTH];
};

/* The files gathered for a mark. */
struct mb_prints {
	struct draft_print *items;
	size_t count;
	size_t room;
};

static int draft_open(const char *directory, int make, int *descriptor);
static int draft_uuid_valid(const char *uuid);
static int draft_name_read(const char *name, char uuid[37], unsigned *number);
static int draft_temporary_name(const char *name);
static int draft_write(int drafts, const char *name, const void *bytes, size_t length);
static int draft_write_all(int descriptor, const unsigned char *bytes, size_t length);
static int draft_read_file(int drafts, const char *name, size_t most, unsigned char **bytes, size_t *length);
static int draft_text_copy(char **to, const char *text);
static int draft_text_read(struct mj_value *root, const char *key, char **text);
static int draft_json(const struct mb_draft *draft, char **text, size_t *length);
static int draft_json_text(struct mj_value *root, const char *key, const char *text);
static int draft_json_send(struct mj_value *root, const struct mb_draft *draft);
static void draft_parse_send(struct mj_value *root, struct mb_draft *draft);
static int draft_json_files(struct mj_value *root, const struct mb_draft *draft);
static int draft_parse(int drafts, const char *uuid, struct mb_draft *draft);
static int draft_parse_files(struct mj_value *root, struct mb_draft *draft);
static int draft_files_check(int drafts, const struct mb_draft *draft);
static int draft_count_others(int drafts, const char *uuid, unsigned *count);
static unsigned draft_disk_number(int drafts, const char *uuid);
static void draft_drop_unnamed(int drafts, const struct mb_draft *draft);
static int draft_named(const struct mb_draft *draft, unsigned number);
static int draft_compare(const void *first, const void *second);
static int draft_print_compare(const void *first, const void *second);
static int draft_change_waits(const struct ol_change *changes, size_t count, const char *uuid);
static int draft_change_sends(const struct ol_change *changes, size_t count, const char *draft);

/* Makes a draft empty. */
void
mb_draft_init(
	struct mb_draft *draft)
{
	if (draft == NULL)
		return;
	memset(draft, 0, sizeof(*draft));
	draft->next_number = 1U;
}

/* Frees what a draft owns and makes it empty. */
void
mb_draft_clear(
	struct mb_draft *draft)
{
	size_t index;

	if (draft == NULL)
		return;
	for (index = 0U; index < draft->file_count; index++) {
		free(draft->files[index].name);
		free(draft->files[index].type);
	}
	free(draft->files);
	free(draft->to);
	free(draft->cc);
	free(draft->subject);
	free(draft->body);
	free(draft->reply_id);
	free(draft->reply_key);
	mb_draft_init(draft);
}

/*
 * Adds an attachment to a draft in memory and gives its number, which the
 * draft never uses again; its bytes are put with mb_draft_put_file.
 */
int
mb_draft_new_file(
	struct mb_draft *draft,
	const char *name,
	const char *type,
	size_t length,
	unsigned *number)
{
	struct mb_draft_file *files;
	struct mb_draft_file *file;
	struct mj_value *probe;
	int64_t total;
	size_t index;
	size_t at;
	int error;

	/* The request, and the limits of a message's attachments. */
	if (draft == NULL || name == NULL || number == NULL)
		return EINVAL;
	*number = 0U;
	if (draft->file_count >= DRAFT_FILES_MAX || length > (size_t)DRAFT_FILES_BYTES_MAX)
		return EMSGSIZE;
	total = (int64_t)length;
	for (index = 0U; index < draft->file_count; index++)
		total += draft->files[index].size;
	if (total > DRAFT_FILES_BYTES_MAX)
		return EMSGSIZE;
	if (draft->uuid[0] == '\0') {
		error = mb_uuid_new(draft->uuid);
		if (error != 0)
			return error;
	}

	/* One more file. */
	files = realloc(draft->files, (draft->file_count + 1U) * sizeof(*files));
	if (files == NULL)
		return ENOMEM;
	draft->files = files;
	file = &files[draft->file_count];
	memset(file, 0, sizeof(*file));
	file->size = (int64_t)length;
	file->name = strdup(name);
	if (type == NULL)
		type = "";
	file->type = strdup(type);
	if (file->name == NULL || file->type == NULL) {
		free(file->name);
		free(file->type);
		return ENOMEM;
	}

	/* A file name that is not UTF-8 keeps its plain letters. */
	probe = mj_new(MJ_OBJECT);
	if (probe != NULL) {
		error = ol_json_set_text(probe, "name", file->name);
		mj_free(probe);
		for (at = 0U; error == EINVAL && file->name[at] != '\0'; at++) {
			if ((unsigned char)file->name[at] >= 0x80U)
				file->name[at] = '?';
		}
	}
	if (draft->next_number == 0U)
		draft->next_number = 1U;
	file->number = draft->next_number++;
	draft->file_count++;

	/* Succeeded: the draft names the file. */
	*number = file->number;
	return 0;
}

/* Puts the bytes of an attachment on the disk, before a draft naming it is stored. */
int
mb_draft_put_file(
	const char *directory,
	const char *uuid,
	unsigned number,
	const void *bytes,
	size_t length)
{
	char name[DRAFT_NAME_ROOM];
	int drafts;
	int valid;
	int error;

	/* The request. */
	valid = draft_uuid_valid(uuid);
	if (directory == NULL || !valid || number == 0U || (bytes == NULL && length != 0U))
		return EINVAL;
	if (length > (size_t)DRAFT_FILES_BYTES_MAX)
		return EMSGSIZE;

	/* Written under its number. */
	error = draft_open(directory, 1, &drafts);
	if (error != 0)
		return error;
	(void)snprintf(name, sizeof(name), "%s.%u", uuid, number);
	error = draft_write(drafts, name, bytes, length);
	(void)close(drafts);

	/* Succeeded when 0: the bytes are on the disk. */
	return error;
}

/*
 * Stores a draft once every file it names is on the disk, then removes the
 * files it no longer names.
 */
int
mb_draft_store(
	const char *directory,
	struct mb_draft *draft)
{
	char name[DRAFT_NAME_ROOM];
	char *text;
	size_t length;
	unsigned others;
	int drafts;
	int valid;
	int failed;
	struct stat status;
	int error;

	/* The request. */
	if (directory == NULL || draft == NULL)
		return EINVAL;
	if (draft->body != NULL && strlen(draft->body) > DRAFT_BODY_MAX)
		return EMSGSIZE;
	if (draft->uuid[0] == '\0') {
		error = mb_uuid_new(draft->uuid);
		if (error != 0)
			return error;
	}
	valid = draft_uuid_valid(draft->uuid);
	if (!valid)
		return EINVAL;
	draft->saved = (int64_t)time(NULL);
	(void)snprintf(name, sizeof(name), "%s.json", draft->uuid);

	/* A new draft only while there is room for one. */
	error = draft_open(directory, 1, &drafts);
	if (error != 0)
		return error;
	failed = fstatat(drafts, name, &status, AT_SYMLINK_NOFOLLOW);
	if (failed != 0) {
		error = draft_count_others(drafts, draft->uuid, &others);
		if (error == 0 && others >= DRAFT_COUNT_MAX)
			error = EDQUOT;
	}

	/* The files it names, then the draft itself. */
	if (error == 0)
		error = draft_files_check(drafts, draft);
	text = NULL;
	length = 0U;
	if (error == 0)
		error = draft_json(draft, &text, &length);
	if (error == 0)
		error = draft_write(drafts, name, text, length);
	free(text);
	if (error != 0) {
		(void)close(drafts);
		return error;
	}

	/* What it names no more goes, now that the new draft is on the disk. */
	draft_drop_unnamed(drafts, draft);
	(void)close(drafts);

	/* Succeeded: the draft is on the disk. */
	return 0;
}

/* Reads a draft, whose named files must all be there with their sizes. */
int
mb_draft_read(
	const char *directory,
	const char *uuid,
	struct mb_draft *draft)
{
	unsigned disk;
	size_t index;
	int drafts;
	int valid;
	int error;

	/* The request. */
	if (directory == NULL || draft == NULL)
		return EINVAL;
	mb_draft_init(draft);
	valid = draft_uuid_valid(uuid);
	if (!valid)
		return EINVAL;

	/* The draft and its files. */
	error = draft_open(directory, 0, &drafts);
	if (error != 0)
		return error;
	error = draft_parse(drafts, uuid, draft);
	if (error == 0)
		error = draft_files_check(drafts, draft);
	if (error != 0) {
		(void)close(drafts);
		mb_draft_clear(draft);
		return error;
	}

	/* The next number is past every one named or left on the disk. */
	disk = draft_disk_number(drafts, uuid);
	(void)close(drafts);
	draft->next_number = disk + 1U;
	for (index = 0U; index < draft->file_count; index++) {
		if (draft->files[index].number >= draft->next_number)
			draft->next_number = draft->files[index].number + 1U;
	}

	/* Succeeded: the draft is filled. */
	return 0;
}

/*
 * Reads a draft from the text of its file, which the caller has read; the
 * files it names are not looked at.  A draft that cannot be read is left
 * empty: EIO when damaged, ENOTSUP when a newer version wrote it.
 */
int
mb_draft_parse(
	const void *bytes,
	size_t length,
	const char *uuid,
	struct mb_draft *draft)
{
	struct mj_value *root;
	struct mj_value *value;
	char *from_change;
	int64_t number;
	int valid;
	int error;

	/* The request. */
	if (draft == NULL || (bytes == NULL && length != 0U))
		return EINVAL;
	mb_draft_init(draft);
	valid = draft_uuid_valid(uuid);
	if (!valid)
		return EINVAL;

	/* The text, as JSON. */
	root = NULL;
	error = ol_json_parse(bytes, length, &root);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		return EIO;
	}

	/* Its version. */
	error = ol_json_integer(root, "v", &number);
	if (error == 0 && number > DRAFT_VERSION)
		error = ENOTSUP;
	else if (error != 0 || number != DRAFT_VERSION)
		error = EIO;

	/* The texts and the files. */
	if (error == 0)
		error = draft_text_read(root, "to", &draft->to);
	if (error == 0)
		error = draft_text_read(root, "cc", &draft->cc);
	if (error == 0)
		error = draft_text_read(root, "subject", &draft->subject);
	if (error == 0)
		error = draft_text_read(root, "body", &draft->body);
	if (error == 0)
		error = draft_text_read(root, "reply_id", &draft->reply_id);
	if (error == 0)
		error = draft_text_read(root, "reply_key", &draft->reply_key);
	if (error == 0)
		error = draft_parse_files(root, draft);

	/* When it was saved, the doubt, and the send it comes from. */
	if (error == 0)
		error = ol_json_integer(root, "saved", &draft->saved);
	value = mj_get(root, "unsure");
	if (error == 0 && value != NULL) {
		error = ol_json_integer(root, "unsure", &number);
		if (error == 0 && number != 0)
			draft->unsure = 1;
	}
	from_change = NULL;
	if (error == 0)
		error = draft_text_read(root, "from_change", &from_change);
	if (error == 0 && from_change != NULL) {
		valid = draft_uuid_valid(from_change);
		if (!valid)
			error = EIO;
		else
			(void)snprintf(draft->from_change, sizeof(draft->from_change), "%s", from_change);
	}
	free(from_change);

	/* The send of it that may be there already. */
	if (error == 0)
		draft_parse_send(root, draft);
	mj_free(root);
	if (error != 0) {
		mb_draft_clear(draft);
		if (error != ENOMEM && error != ENOTSUP)
			error = EIO;
		return error;
	}
	(void)snprintf(draft->uuid, sizeof(draft->uuid), "%s", uuid);

	/* Succeeded: the draft is filled. */
	return 0;
}

/* Reads the bytes of the attachment at index; the caller frees them. */
int
mb_draft_file_bytes(
	const char *directory,
	const struct mb_draft *draft,
	size_t index,
	unsigned char **bytes,
	size_t *length)
{
	char name[DRAFT_NAME_ROOM];
	int drafts;
	int error;

	/* The request. */
	if (directory == NULL || draft == NULL || bytes == NULL || length == NULL || index >= draft->file_count)
		return EINVAL;
	*bytes = NULL;
	*length = 0U;

	/* The whole file, of the size the draft says. */
	error = draft_open(directory, 0, &drafts);
	if (error != 0)
		return error;
	(void)snprintf(name, sizeof(name), "%s.%u", draft->uuid, draft->files[index].number);
	error = draft_read_file(drafts, name, (size_t)DRAFT_FILES_BYTES_MAX, bytes, length);
	(void)close(drafts);
	if (error == ENOENT)
		return EIO;
	if (error != 0)
		return error;
	if ((int64_t)*length != draft->files[index].size) {
		free(*bytes);
		*bytes = NULL;
		*length = 0U;
		return EIO;
	}

	/* Succeeded: the caller has the bytes. */
	return 0;
}

/* Removes a draft, its text first and its files after; nothing there is done already. */
int
mb_draft_remove(
	const char *directory,
	const char *uuid)
{
	struct mb_draft none;
	char name[DRAFT_NAME_ROOM];
	int drafts;
	int valid;
	int removed;
	int failed;
	int error;

	/* The request. */
	valid = draft_uuid_valid(uuid);
	if (directory == NULL || !valid)
		return EINVAL;
	error = draft_open(directory, 0, &drafts);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* The text, so that no draft is left naming a file that goes. */
	(void)snprintf(name, sizeof(name), "%s.json", uuid);
	failed = DRAFT_POINT("remove_json");
	if (failed != 0) {
		(void)close(drafts);
		return failed;
	}
	removed = unlinkat(drafts, name, 0);
	if (removed != 0 && errno != ENOENT) {
		error = errno;
		(void)close(drafts);
		return error;
	}
	failed = DRAFT_POINT("remove_dirsync");
	if (failed == 0) {
		removed = fsync(drafts);
		if (removed != 0)
			failed = errno;
	}
	if (failed != 0) {
		(void)close(drafts);
		return failed;
	}

	/* Then every file of it: it names none now. */
	mb_draft_init(&none);
	(void)snprintf(none.uuid, sizeof(none.uuid), "%s", uuid);
	draft_drop_unnamed(drafts, &none);
	(void)close(drafts);

	/* Succeeded: the draft is gone. */
	return 0;
}

/*
 * Reads every draft of an account, the newest first; the damaged ones are
 * counted and left out.
 */
int
mb_drafts_read(
	const char *directory,
	struct mb_draft **drafts,
	size_t *count,
	size_t *damaged)
{
	const struct dirent *entry;
	struct mb_draft *list;
	struct mb_draft *grown;
	DIR *stream;
	char uuid[37];
	size_t room;
	size_t used;
	size_t broken;
	unsigned number;
	int descriptor;
	int named;
	int differs;
	int error;

	/* The request. */
	if (directory == NULL || drafts == NULL || count == NULL || damaged == NULL)
		return EINVAL;
	*drafts = NULL;
	*count = 0U;
	*damaged = 0U;
	error = draft_open(directory, 0, &descriptor);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	stream = fdopendir(descriptor);
	if (stream == NULL) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Each <uuid>.json; one damaged does not stop the others. */
	list = NULL;
	room = 0U;
	used = 0U;
	broken = 0U;
	error = 0;
	while (error == 0) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		named = draft_name_read(entry->d_name, uuid, &number);
		differs = 1;
		if (named && number == 0U)
			differs = 0;
		if (differs != 0)
			continue;
		if (used == room) {
			room = room * 2U + 8U;
			grown = realloc(list, room * sizeof(*list));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			list = grown;
		}
		mb_draft_init(&list[used]);
		error = mb_draft_read(directory, uuid, &list[used]);
		if (error == 0) {
			used++;
			continue;
		}
		if (error == ENOMEM)
			break;
		if (error != ENOENT)
			broken++;
		error = 0;
	}
	(void)closedir(stream);
	if (error != 0) {
		mb_drafts_free(list, used);
		return error;
	}
	if (used > 1U)
		qsort(list, used, sizeof(*list), draft_compare);

	/* Succeeded: the caller has the list. */
	*drafts = list;
	*count = used;
	*damaged = broken;
	return 0;
}

/* Frees a list of drafts. */
void
mb_drafts_free(
	struct mb_draft *drafts,
	size_t count)
{
	size_t index;

	for (index = 0U; index < count; index++)
		mb_draft_clear(&drafts[index]);
	free(drafts);
}

/*
 * Removes the temporary files and the attachments no draft names, older than
 * a day; a damaged draft keeps its files.
 */
void
mb_drafts_sweep(
	const char *directory)
{
	struct mb_draft draft;
	struct stat status;
	const struct dirent *entry;
	DIR *stream;
	char uuid[37];
	unsigned number;
	time_t now;
	int descriptor;
	int temporary;
	int named;
	int failed;
	int drop;
	int error;

	if (directory == NULL)
		return;
	error = draft_open(directory, 0, &descriptor);
	if (error != 0)
		return;
	stream = fdopendir(descriptor);
	if (stream == NULL) {
		(void)close(descriptor);
		return;
	}
	now = time(NULL);
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		temporary = draft_temporary_name(entry->d_name);
		number = 0U;
		named = draft_name_read(entry->d_name, uuid, &number);
		if (!temporary && (!named || number == 0U))
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISREG(status.st_mode) || now - status.st_mtime <= DRAFT_STALE_SECONDS)
			continue;

		/* A file of a draft goes only when the draft is gone or does not name it. */
		drop = temporary;
		if (!temporary) {
			mb_draft_init(&draft);
			error = draft_parse(dirfd(stream), uuid, &draft);
			if (error == ENOENT)
				drop = 1;
			else if (error == 0 && !draft_named(&draft, number))
				drop = 1;
			mb_draft_clear(&draft);
		}
		if (drop)
			(void)unlinkat(dirfd(stream), entry->d_name, 0);
	}
	(void)closedir(stream);
}

/* Tells what a draft is next to the changes that wait, and whether it may have been sent. */
int
mb_draft_state(
	struct ol_db *db,
	const struct ol_change *changes,
	size_t count,
	const struct mb_draft *draft,
	unsigned *state,
	int *unsure)
{
	char sender[37];
	unsigned record;
	int64_t at;
	int waits;
	int sends;
	int failed;
	int error;

	/* The request. */
	if (db == NULL || draft == NULL || state == NULL || unsure == NULL || (changes == NULL && count != 0U))
		return EINVAL;
	*state = MB_DRAFT_MINE;
	*unsure = draft->unsure;

	/* A send of it waits: the send has it. */
	sends = draft_change_sends(changes, count, draft->uuid);
	if (sends) {
		*state = MB_DRAFT_GOING;
		return 0;
	}

	/* One never stored has no other mark. */
	if (draft->uuid[0] == '\0')
		return 0;

	/* A send of it was taken and not discarded: it has gone. */
	failed = DRAFT_POINT("record");
	if (failed != 0)
		return failed;
	error = mb_sent_draft_read(db, draft->uuid, sender, &at);
	if (error != 0 && error != ENOENT)
		return error;
	if (error == 0) {
		error = ol_queue_record(db, sender, &record);
		if (error != 0)
			return error;
		if (record != OL_RECORD_DISCARDED) {
			*state = MB_DRAFT_GOING;
			return 0;
		}
	}
	if (draft->from_change[0] == '\0')
		return 0;

	/* Taken back from a send: while it waits it is still the send's. */
	waits = draft_change_waits(changes, count, draft->from_change);
	if (waits) {
		*state = MB_DRAFT_MOVING;
		return 0;
	}
	error = ol_queue_record(db, draft->from_change, &record);
	if (error != 0)
		return error;
	if (record == OL_RECORD_DONE)
		*state = MB_DRAFT_GOING;
	else if (record == OL_RECORD_QUEUED)
		*state = MB_DRAFT_MOVING;
	else if (record != OL_RECORD_DISCARDED)
		*unsure = 1;

	/* Succeeded: the state is told. */
	return 0;
}

/* Marks what all the drafts of an account look like. */
int
mb_drafts_mark(
	const char *directory,
	char mark[65])
{
	struct mb_prints *prints;
	struct stat status;
	const struct dirent *entry;
	DIR *stream;
	unsigned char *bytes;
	size_t length;
	int descriptor;
	int failed;
	int error;

	/* The request. */
	if (directory == NULL || mark == NULL)
		return EINVAL;
	mark[0] = '\0';
	error = mb_prints_new(&prints);
	if (error != 0)
		return error;

	/* Every file of drafts/ but the hidden ones; no drafts/ is no file. */
	stream = NULL;
	error = draft_open(directory, 0, &descriptor);
	if (error == 0) {
		stream = fdopendir(descriptor);
		if (stream == NULL) {
			error = errno;
			(void)close(descriptor);
		}
	} else if (error == ENOENT) {
		error = 0;
	}
	while (error == 0 && stream != NULL) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		if (entry->d_name[0] == '.')
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISREG(status.st_mode))
			continue;
		error = draft_read_file(dirfd(stream), entry->d_name, (size_t)DRAFT_FILES_BYTES_MAX, &bytes, &length);
		if (error != 0)
			break;
		error = mb_prints_add(prints, entry->d_name, bytes, length);
		free(bytes);
	}
	if (stream != NULL)
		(void)closedir(stream);
	if (error == 0)
		error = mb_prints_mark(prints, mark);
	mb_prints_free(prints);

	/* Succeeded when 0: the mark is filled. */
	return error;
}

/* Makes an empty gathering of files for a mark. */
int
mb_prints_new(
	struct mb_prints **prints)
{
	if (prints == NULL)
		return EINVAL;
	*prints = calloc(1U, sizeof(**prints));
	if (*prints == NULL)
		return ENOMEM;
	return 0;
}

/* Adds one file that was read. */
int
mb_prints_add(
	struct mb_prints *prints,
	const char *name,
	const void *bytes,
	size_t length)
{
	struct draft_print *items;
	struct draft_print *item;
	size_t room;

	/* The request. */
	if (prints == NULL || name == NULL || (bytes == NULL && length != 0U))
		return EINVAL;
	if (prints->count == prints->room) {
		room = prints->room * 2U + 8U;
		items = realloc(prints->items, room * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		prints->items = items;
		prints->room = room;
	}

	/* Its name, size and digest. */
	item = &prints->items[prints->count];
	item->name = strdup(name);
	if (item->name == NULL)
		return ENOMEM;
	item->size = (uint64_t)length;
	if (bytes == NULL)
		bytes = "";
	SHA256Data(bytes, length, item->hex);
	prints->count++;

	/* Succeeded: the file is in. */
	return 0;
}

/* Marks the files gathered, in the order of their names. */
int
mb_prints_mark(
	struct mb_prints *prints,
	char mark[65])
{
	SHA2_CTX sha;
	char line[32];
	size_t index;

	if (prints == NULL || mark == NULL)
		return EINVAL;
	if (prints->count > 1U)
		qsort(prints->items, prints->count, sizeof(*prints->items), draft_print_compare);

	/* "<name>\n<size>\n<hex>\n" for each. */
	SHA256Init(&sha);
	for (index = 0U; index < prints->count; index++) {
		SHA256Update(&sha, (const uint8_t *)prints->items[index].name, strlen(prints->items[index].name));
		(void)snprintf(line, sizeof(line), "\n%llu\n", (unsigned long long)prints->items[index].size);
		SHA256Update(&sha, (const uint8_t *)line, strlen(line));
		SHA256Update(&sha, (const uint8_t *)prints->items[index].hex, strlen(prints->items[index].hex));
		SHA256Update(&sha, (const uint8_t *)"\n", 1U);
	}
	SHA256End(&sha, mark);

	/* Succeeded: the mark is filled. */
	return 0;
}

/* Frees a gathering. */
void
mb_prints_free(
	struct mb_prints *prints)
{
	size_t index;

	if (prints == NULL)
		return;
	for (index = 0U; index < prints->count; index++)
		free(prints->items[index].name);
	free(prints->items);
	free(prints);
}

/*
 * Opens drafts/ of an account's directory, making it when asked; ENOENT when
 * the account's directory (or, not making it, drafts/) is not there.
 */
static int
draft_open(
	const char *directory,
	int make,
	int *descriptor)
{
	int account;
	int made;
	int synced;
	int error;

	*descriptor = -1;
	account = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (account < 0)
		return errno;
	if (make) {
		made = mkdirat(account, DRAFT_DIRECTORY, 0700);
		if (made != 0 && errno != EEXIST) {
			error = errno;
			(void)close(account);
			return error;
		}
		if (made == 0) {
			synced = fsync(account);
			if (synced != 0) {
				error = errno;
				(void)close(account);
				return error;
			}
		}
	}
	*descriptor = openat(account, DRAFT_DIRECTORY, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	error = errno;
	(void)close(account);
	if (*descriptor < 0)
		return error;
	return 0;
}

/* Whether a text is shaped like a uuid. */
static int
draft_uuid_valid(
	const char *uuid)
{
	size_t length;
	size_t span;

	if (uuid == NULL)
		return 0;
	length = strlen(uuid);
	if (length != 36U)
		return 0;
	span = strspn(uuid, "0123456789abcdefABCDEF-");
	return span == length;
}

/*
 * Reads a name of drafts/: <uuid>.json (number 0) or <uuid>.<number>; 0 for
 * any other name.
 */
static int
draft_name_read(
	const char *name,
	char uuid[37],
	unsigned *number)
{
	const char *at;
	unsigned long value;
	size_t length;
	int valid;
	int differs;

	length = strlen(name);
	if (length < 38U || name[36] != '.')
		return 0;
	memcpy(uuid, name, 36U);
	uuid[36] = '\0';
	valid = draft_uuid_valid(uuid);
	if (!valid)
		return 0;
	at = name + 37;
	differs = strcmp(at, "json");
	if (differs == 0) {
		*number = 0U;
		return 1;
	}

	/* A number from 1, written without a leading zero. */
	if (*at < '1' || *at > '9')
		return 0;
	value = 0UL;
	while (*at >= '0' && *at <= '9' && value < 100000000UL) {
		value = value * 10UL + (unsigned long)(*at - '0');
		at++;
	}
	if (*at != '\0')
		return 0;
	*number = (unsigned)value;
	return 1;
}

/* Whether a name is that of a temporary file of this part. */
static int
draft_temporary_name(
	const char *name)
{
	size_t length;
	size_t span;
	int differs;

	length = strlen(name);
	if (length != 21U)
		return 0;
	differs = strncmp(name, ".tmp-", 5U);
	if (differs != 0)
		return 0;
	span = strspn(name + 5, "0123456789abcdef");
	return span == 16U;
}

/* Writes a file of drafts/ whole: temporary, flushed, renamed over, the directory flushed. */
static int
draft_write(
	int drafts,
	const char *name,
	const void *bytes,
	size_t length)
{
	unsigned char random_bytes[8];
	char temporary[DRAFT_NAME_ROOM];
	ssize_t got;
	int descriptor;
	int failed;
	int done;
	int error;

	/* A temporary name of sixteen random hex digits. */
	got = getrandom(random_bytes, sizeof(random_bytes), 0U);
	if (got != (ssize_t)sizeof(random_bytes))
		return EIO;
	(void)snprintf(temporary, sizeof(temporary), ".tmp-%02x%02x%02x%02x%02x%02x%02x%02x",
		       random_bytes[0], random_bytes[1], random_bytes[2], random_bytes[3],
		       random_bytes[4], random_bytes[5], random_bytes[6], random_bytes[7]);
	failed = DRAFT_POINT("open");
	if (failed != 0)
		return failed;
	descriptor = openat(drafts, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* The bytes, flushed and closed. */
	error = DRAFT_POINT("write");
	if (error == 0)
		error = draft_write_all(descriptor, bytes, length);
	if (error == 0)
		error = DRAFT_POINT("sync");
	if (error == 0) {
		done = fsync(descriptor);
		if (done != 0)
			error = errno;
	}
	done = close(descriptor);
	if (error == 0 && done != 0)
		error = errno;

	/* Renamed into place, and the name flushed. */
	if (error == 0)
		error = DRAFT_POINT("rename");
	if (error == 0) {
		done = renameat(drafts, temporary, drafts, name);
		if (done != 0)
			error = errno;
	}
	if (error != 0) {
		(void)unlinkat(drafts, temporary, 0);
		return error;
	}
	error = DRAFT_POINT("dirsync");
	if (error == 0) {
		done = fsync(drafts);
		if (done != 0)
			error = errno;
	}
	return error;
}

/* Writes all of the bytes. */
static int
draft_write_all(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t put;

	done = 0U;
	while (done < length) {
		put = write(descriptor, bytes + done, length - done);
		if (put < 0 && errno == EINTR)
			continue;
		if (put < 0)
			return errno;
		done += (size_t)put;
	}
	return 0;
}

/* Reads a whole plain file of drafts/, at most most bytes; a NUL after it. */
static int
draft_read_file(
	int drafts,
	const char *name,
	size_t most,
	unsigned char **bytes,
	size_t *length)
{
	struct stat status;
	unsigned char *buffer;
	size_t size;
	size_t done;
	ssize_t got;
	int descriptor;
	int failed;

	*bytes = NULL;
	*length = 0U;
	descriptor = openat(drafts, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	failed = fstat(descriptor, &status);
	if (failed != 0 || !S_ISREG(status.st_mode) || status.st_size < 0 || (uint64_t)status.st_size > most) {
		(void)close(descriptor);
		return EIO;
	}
	size = (size_t)status.st_size;
	buffer = malloc(size + 1U);
	if (buffer == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}
	done = 0U;
	while (done < size) {
		got = read(descriptor, buffer + done, size - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		done += (size_t)got;
	}
	(void)close(descriptor);
	if (done != size) {
		free(buffer);
		return EIO;
	}
	buffer[size] = '\0';
	*bytes = buffer;
	*length = size;
	return 0;
}

/* Copies a text of a draft; an empty one stays NULL. */
static int
draft_text_copy(
	char **to,
	const char *text)
{
	if (text == NULL || text[0] == '\0')
		return 0;
	*to = strdup(text);
	if (*to == NULL)
		return ENOMEM;
	return 0;
}

/* Reads a text field, which must be a string when it is there. */
static int
draft_text_read(
	struct mj_value *root,
	const char *key,
	char **text)
{
	struct mj_value *value;
	int error;

	value = mj_get(root, key);
	if (value == NULL)
		return 0;
	if (value->type != MJ_STRING)
		return EIO;
	error = draft_text_copy(text, value->text);
	return error;
}

/* Writes a draft as its file's text. */
static int
draft_json(
	const struct mb_draft *draft,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", DRAFT_VERSION);
	if (error == 0)
		error = draft_json_text(root, "to", draft->to);
	if (error == 0)
		error = draft_json_text(root, "cc", draft->cc);
	if (error == 0)
		error = draft_json_text(root, "subject", draft->subject);
	if (error == 0)
		error = draft_json_text(root, "body", draft->body);
	if (error == 0)
		error = draft_json_text(root, "reply_id", draft->reply_id);
	if (error == 0)
		error = draft_json_text(root, "reply_key", draft->reply_key);
	if (error == 0 && draft->file_count != 0U)
		error = draft_json_files(root, draft);
	if (error == 0)
		error = ol_json_set_integer(root, "saved", draft->saved);
	if (error == 0 && draft->unsure)
		error = ol_json_set_integer(root, "unsure", 1);
	if (error == 0)
		error = draft_json_text(root, "from_change", draft->from_change);
	if (error == 0 && draft->send_uuid[0] != '\0')
		error = draft_json_send(root, draft);
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);
	return error;
}

/* Sets a text field that is not empty. */
static int
draft_json_text(
	struct mj_value *root,
	const char *key,
	const char *text)
{
	int error;

	if (text == NULL || text[0] == '\0')
		return 0;
	error = ol_json_set_text(root, key, text);
	return error;
}

/* Sets the three fields of a send that may be there already. */
static int
draft_json_send(
	struct mj_value *root,
	const struct mb_draft *draft)
{
	char mark[17];
	int error;

	/* The mark as 16 hexadecimal digits, which a number of the file cannot hold whole. */
	(void)snprintf(mark, sizeof(mark), "%016llx", (unsigned long long)draft->send_mark);
	error = draft_json_text(root, "send_uuid", draft->send_uuid);
	if (error == 0)
		error = draft_json_text(root, "send_mark", mark);
	if (error == 0)
		error = draft_json_text(root, "send_draft", draft->send_draft);
	return error;
}

/*
 * Takes the send that may be there already: its three fields together, each of
 * its shape, or none.  A broken one is taken as none, so that the draft is
 * read all the same.
 */
static void
draft_parse_send(
	struct mj_value *root,
	struct mb_draft *draft)
{
	struct mj_value *uuid;
	struct mj_value *mark;
	struct mj_value *named;
	size_t length;
	size_t digits;
	int uuid_valid;
	int named_valid;

	/* A draft without one has none of them. */
	uuid = mj_get(root, "send_uuid");
	mark = mj_get(root, "send_mark");
	named = mj_get(root, "send_draft");
	if (uuid == NULL && mark == NULL && named == NULL)
		return;

	/* All three, as texts. */
	if (uuid == NULL || mark == NULL || named == NULL ||
	    uuid->type != MJ_STRING || mark->type != MJ_STRING || named->type != MJ_STRING) {
		syslog(LOG_WARNING, "mail draft: a note of a send is broken, taken as none");
		return;
	}

	/* The two names, and the mark of 16 hexadecimal digits. */
	uuid_valid = draft_uuid_valid(uuid->text);
	named_valid = draft_uuid_valid(named->text);
	length = strlen(mark->text);
	digits = strspn(mark->text, "0123456789abcdef");
	if (!uuid_valid || !named_valid || length != 16U || digits != 16U) {
		syslog(LOG_WARNING, "mail draft: a note of a send is broken, taken as none");
		return;
	}

	(void)snprintf(draft->send_uuid, sizeof(draft->send_uuid), "%s", uuid->text);
	(void)snprintf(draft->send_draft, sizeof(draft->send_draft), "%s", named->text);
	draft->send_mark = (uint64_t)strtoull(mark->text, NULL, 16);
}

/* Sets the list of attached files. */
static int
draft_json_files(
	struct mj_value *root,
	const struct mb_draft *draft)
{
	struct mj_value *files;
	struct mj_value *file;
	size_t index;
	int error;

	files = mj_new(MJ_ARRAY);
	if (files == NULL)
		return ENOMEM;
	error = 0;
	for (index = 0U; index < draft->file_count && error == 0; index++) {
		file = mj_new(MJ_OBJECT);
		if (file == NULL) {
			error = ENOMEM;
			break;
		}
		error = ol_json_set_integer(file, "n", (int64_t)draft->files[index].number);
		if (error == 0)
			error = ol_json_set_text(file, "name", draft->files[index].name);
		if (error == 0)
			error = draft_json_text(file, "type", draft->files[index].type);
		if (error == 0)
			error = ol_json_set_integer(file, "size", draft->files[index].size);
		if (error != 0) {
			mj_free(file);
			break;
		}
		mj_append(files, file);
	}
	if (error == 0)
		error = mj_attach(root, "files", files);
	if (error != 0)
		mj_free(files);
	return error;
}

/* Reads a draft's text, without looking at its attached files. */
static int
draft_parse(
	int drafts,
	const char *uuid,
	struct mb_draft *draft)
{
	char name[DRAFT_NAME_ROOM];
	unsigned char *bytes;
	size_t length;
	int error;

	/* The file, then what it says. */
	(void)snprintf(name, sizeof(name), "%s.json", uuid);
	error = draft_read_file(drafts, name, DRAFT_JSON_MAX, &bytes, &length);
	if (error != 0)
		return error;
	error = mb_draft_parse(bytes, length, uuid, draft);
	free(bytes);
	return error;
}

/* Reads the list of attached files. */
static int
draft_parse_files(
	struct mj_value *root,
	struct mb_draft *draft)
{
	struct mj_value *files;
	struct mj_value *file;
	struct mb_draft_file *grown;
	struct mb_draft_file *made;
	const char *name;
	const char *type;
	int64_t number;
	int64_t size;
	int64_t total;
	int error;

	files = mj_get(root, "files");
	if (files == NULL)
		return 0;
	if (files->type != MJ_ARRAY)
		return EIO;
	total = 0;
	for (file = files->child; file != NULL; file = file->next) {
		if (file->type != MJ_OBJECT || draft->file_count >= DRAFT_FILES_MAX)
			return EIO;
		error = ol_json_integer(file, "n", &number);
		if (error == 0)
			error = ol_json_integer(file, "size", &size);
		name = ol_json_text(file, "name");
		if (error != 0 || name == NULL || number < 1 || number > 100000000 || size < 0 || size > DRAFT_FILES_BYTES_MAX)
			return EIO;
		total += size;
		if (total > DRAFT_FILES_BYTES_MAX)
			return EIO;
		type = ol_json_text(file, "type");
		if (type == NULL)
			type = "";

		/* One more. */
		grown = realloc(draft->files, (draft->file_count + 1U) * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		draft->files = grown;
		made = &grown[draft->file_count];
		made->number = (unsigned)number;
		made->size = size;
		made->name = strdup(name);
		made->type = strdup(type);
		draft->file_count++;
		if (made->name == NULL || made->type == NULL)
			return ENOMEM;
	}
	return 0;
}

/* Checks that every file a draft names is there with its size. */
static int
draft_files_check(
	int drafts,
	const struct mb_draft *draft)
{
	struct stat status;
	char name[DRAFT_NAME_ROOM];
	size_t index;
	int failed;

	for (index = 0U; index < draft->file_count; index++) {
		(void)snprintf(name, sizeof(name), "%s.%u", draft->uuid, draft->files[index].number);
		failed = fstatat(drafts, name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 && errno != ENOENT)
			return errno;
		if (failed != 0 || !S_ISREG(status.st_mode) || (int64_t)status.st_size != draft->files[index].size)
			return EIO;
	}
	return 0;
}

/* Counts the drafts other than one. */
static int
draft_count_others(
	int drafts,
	const char *uuid,
	unsigned *count)
{
	const struct dirent *entry;
	DIR *stream;
	char other[37];
	unsigned number;
	int own;
	int named;
	int differs;
	int error;

	*count = 0U;
	own = openat(drafts, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return errno;
	stream = fdopendir(own);
	if (stream == NULL) {
		error = errno;
		(void)close(own);
		return error;
	}
	error = 0;
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		named = draft_name_read(entry->d_name, other, &number);
		if (!named || number != 0U)
			continue;
		differs = strcmp(other, uuid);
		if (differs != 0)
			(*count)++;
	}
	(void)closedir(stream);
	return error;
}

/* The largest number of a draft's files left on the disk, or 0. */
static unsigned
draft_disk_number(
	int drafts,
	const char *uuid)
{
	const struct dirent *entry;
	DIR *stream;
	char other[37];
	unsigned number;
	unsigned largest;
	int own;
	int named;
	int differs;

	largest = 0U;
	own = openat(drafts, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return largest;
	stream = fdopendir(own);
	if (stream == NULL) {
		(void)close(own);
		return largest;
	}
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		named = draft_name_read(entry->d_name, other, &number);
		if (!named || number <= largest)
			continue;
		differs = strcmp(other, uuid);
		if (differs == 0)
			largest = number;
	}
	(void)closedir(stream);
	return largest;
}

/* Removes the files of a draft that it does not name. */
static void
draft_drop_unnamed(
	int drafts,
	const struct mb_draft *draft)
{
	const struct dirent *entry;
	DIR *stream;
	char other[37];
	unsigned number;
	int own;
	int named;
	int differs;
	int failed;

	failed = DRAFT_POINT("drop");
	if (failed != 0)
		return;
	own = openat(drafts, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return;
	stream = fdopendir(own);
	if (stream == NULL) {
		(void)close(own);
		return;
	}
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		number = 0U;
		named = draft_name_read(entry->d_name, other, &number);
		if (!named || number == 0U)
			continue;
		differs = strcmp(other, draft->uuid);
		if (differs != 0)
			continue;
		named = draft_named(draft, number);
		if (!named)
			(void)unlinkat(dirfd(stream), entry->d_name, 0);
	}
	(void)closedir(stream);
}

/* Whether a draft names a file of that number. */
static int
draft_named(
	const struct mb_draft *draft,
	unsigned number)
{
	size_t index;

	for (index = 0U; index < draft->file_count; index++) {
		if (draft->files[index].number == number)
			return 1;
	}
	return 0;
}

/* Orders two drafts, the newest first. */
static int
draft_compare(
	const void *first,
	const void *second)
{
	const struct mb_draft *one;
	const struct mb_draft *other;

	one = first;
	other = second;
	if (one->saved > other->saved)
		return -1;
	if (one->saved < other->saved)
		return 1;
	return strcmp(one->uuid, other->uuid);
}

/* Orders two files of a mark by their names. */
static int
draft_print_compare(
	const void *first,
	const void *second)
{
	const struct draft_print *one;
	const struct draft_print *other;

	one = first;
	other = second;
	return strcmp(one->name, other->name);
}

/* Whether a change of that uuid waits. */
static int
draft_change_waits(
	const struct ol_change *changes,
	size_t count,
	const char *uuid)
{
	size_t index;
	int differs;

	for (index = 0U; index < count; index++) {
		differs = strcmp(changes[index].uuid, uuid);
		if (differs == 0)
			return 1;
	}
	return 0;
}

/* Whether a send of that draft waits. */
static int
draft_change_sends(
	const struct ol_change *changes,
	size_t count,
	const char *draft)
{
	const char *sent;
	size_t index;
	int differs;

	if (draft[0] == '\0')
		return 0;
	for (index = 0U; index < count; index++) {
		if (changes[index].op != MB_OP_SEND || changes[index].patch == NULL)
			continue;
		sent = ol_json_text(changes[index].patch, "draft");
		if (sent == NULL)
			continue;
		differs = strcmp(sent, draft);
		if (differs == 0)
			return 1;
	}
	return 0;
}
