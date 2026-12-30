/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file of what the user chose for the calendars (choices.h).
 *
 * The whole JSON tree of the file is kept, so that members this version does
 * not know are written back.  A change is written by replacing the file, and
 * only after reading it again if another program wrote it meanwhile.  A file
 * that cannot be read is copied to "<path>.bad" before it is replaced, and a
 * file of a later version is never written.
 */

#include "userland/desktop/calendar/choices.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The largest file that is read, and the version this code writes. */
#define CHOICES_BYTES_MAX	(1024L * 1024L)
#define CHOICES_VERSION		1

/* Where the user's file is, under the home directory. */
#define CHOICES_FILE		".config/keiland/calendar.json"

/* How many links in a row are followed to find the file to replace. */
#define CHOICES_LINKS_MAX	16

/* The bytes copied at a time when a broken file is kept. */
#define CHOICES_CHUNK		4096U

/*
 * The file as it was last seen, to tell whether another program wrote it
 * since.  exists is 0 when there was no file.
 */
struct choices_stamp {
	int exists;
	dev_t device;
	ino_t inode;
	off_t size;
	struct timespec modified;
};

/*
 * The choices of one user as the window holds them.  tree is always an
 * object.  broken means the file on disk cannot be read and must be copied
 * before it is replaced; newer means a later version wrote it and it must
 * not be replaced at all.
 */
struct cal_choices {
	char path[PATH_MAX];
	struct mj_value *tree;
	struct choices_stamp stamp;
	int broken;
	int newer;
};

static int choices_path(const char *path, char *named);
static int choices_load(const char *path, struct mj_value **tree, struct choices_stamp *stamp, int *broken, int *newer);
static int choices_read_bytes(const char *path, char **bytes, size_t *length);
static void choices_stamp_of(const char *path, struct choices_stamp *stamp);
static int choices_same_stamp(const struct choices_stamp *a, const struct choices_stamp *b);
static struct mj_value *choices_entry(const struct cal_choices *choices, const char *key);
static int choices_number(struct mj_value *entry, const char *field, int64_t *number);
static int choices_hex(char letter);
static int choices_check_text(const char *text);
static int choices_object(struct mj_value *parent, const char *key, struct mj_value **child);
static int choices_apply(struct mj_value *tree, const char *key, const char *field, int type, const char *text);
static int choices_move(struct mj_value *tree, const char *from, const char *to);
static void choices_drop(struct mj_value *tree, const char *key);
static struct mj_value *choices_detach(struct mj_value *object, const char *key);
static int choices_store(struct cal_choices *choices, const char *key, const char *field, int type, const char *text);
static int choices_keep_copy(const char *path);
static int choices_target(const char *path, char *target);
static int choices_make_parents(const char *path);
static int choices_write_file(const char *target, const char *bytes, size_t length);
static int choices_write_all(int descriptor, const char *bytes, size_t length);
static int choices_sync_parent(const char *path);
static int choices_same_tree(const struct mj_value *a, const struct mj_value *b);

/*
 * Opens the choices kept in a file.
 *
 * A file that is missing or cannot be read leaves nothing chosen.
 */
int
cal_choices_open(
	const char *path,
	struct cal_choices **choices)
{
	struct cal_choices *created;
	int error;

	/* Gives the caller nothing on every failure. */
	if (choices == NULL)
		return EINVAL;
	*choices = NULL;

	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Names the file, the user's own unless the caller names one. */
	error = choices_path(path, created->path);
	if (error != 0) {
		free(created);
		return error;
	}

	/* Reads what the file holds now. */
	error = choices_load(created->path, &created->tree, &created->stamp, &created->broken, &created->newer);
	if (error != 0) {
		free(created);
		return error;
	}

	*choices = created;

	/* Succeeded: the caller owns the choices. */
	return 0;
}

/*
 * Releases the choices; the file is left as it is.
 */
void
cal_choices_close(
	struct cal_choices *choices)
{
	/* Nothing was opened. */
	if (choices == NULL)
		return;

	mj_free(choices->tree);
	free(choices);
}

/*
 * Tells whether a calendar is shown, or the caller's value when not chosen.
 */
int
cal_choices_shown(
	const struct cal_choices *choices,
	const char *key,
	int otherwise)
{
	struct mj_value *entry;
	int64_t hidden;
	int chosen;

	/* The file says hidden, so that a calendar hidden by default can stay shown. */
	entry = choices_entry(choices, key);
	chosen = choices_number(entry, "hidden", &hidden);
	if (chosen == 0)
		return otherwise;

	/* A calendar is shown unless it was hidden. */
	if (hidden == 0)
		return 1;
	return 0;
}

/*
 * Gives the color the user chose for a calendar.
 */
int
cal_choices_color(
	const struct cal_choices *choices,
	const char *key,
	uint32_t *color)
{
	struct mj_value *entry;
	struct mj_value *member;
	uint32_t value;
	size_t length;
	int digit;
	size_t i;

	/* Only "#rrggbb" counts; anything else means the calendar's own color. */
	entry = choices_entry(choices, key);
	member = mj_get(entry, "color");
	if (member == NULL || member->type != MJ_STRING)
		return 0;

	length = strlen(member->text);
	if (length != 7U || member->text[0] != '#')
		return 0;

	/* Reads the six digits. */
	value = 0U;
	for (i = 1U; i < 7U; i++) {
		digit = choices_hex(member->text[i]);
		if (digit < 0)
			return 0;
		value = value * 16U + (uint32_t)digit;
	}

	if (color != NULL)
		*color = value;

	/* The user chose this color. */
	return 1;
}

/*
 * Tells whether a calendar's alarms are silent.
 */
int
cal_choices_quiet(
	const struct cal_choices *choices,
	const char *key)
{
	struct mj_value *entry;
	int64_t quiet;
	int chosen;

	entry = choices_entry(choices, key);
	chosen = choices_number(entry, "quiet", &quiet);

	/* Alarms are given unless the user silenced them. */
	if (chosen == 0 || quiet == 0)
		return 0;
	return 1;
}

/*
 * Gives the calendar a new event goes into.
 *
 * The text is borrowed until the next change or refresh.
 */
const char *
cal_choices_first(
	const struct cal_choices *choices)
{
	struct mj_value *member;

	/* Nothing opened, nothing chosen. */
	if (choices == NULL)
		return NULL;

	member = mj_get(choices->tree, "first");
	if (member == NULL || member->type != MJ_STRING)
		return NULL;
	if (member->text[0] == '\0')
		return NULL;

	/* The calendar the user chose. */
	return member->text;
}

/*
 * Shows or hides a calendar.
 */
int
cal_choices_show(
	struct cal_choices *choices,
	const char *key,
	int shown)
{
	const char *hidden;
	int error;

	/* "Shown" is written too, so that it holds against a default of hidden. */
	hidden = "0";
	if (shown == 0)
		hidden = "1";

	error = choices_check_text(key);
	if (error != 0)
		return error;

	error = choices_store(choices, key, "hidden", MJ_NUMBER, hidden);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the choice. */
	return 0;
}

/*
 * Chooses a calendar's color, or gives it back the calendar's own.
 */
int
cal_choices_set_color(
	struct cal_choices *choices,
	const char *key,
	const uint32_t *color)
{
	char text[8];
	int error;

	/* A color is 24 bits. */
	if (color != NULL && *color > 0xffffffU)
		return EINVAL;

	error = choices_check_text(key);
	if (error != 0)
		return error;

	/* A null member reads as not chosen. */
	if (color == NULL) {
		error = choices_store(choices, key, "color", MJ_LITERAL, "null");
	} else {
		(void)snprintf(text, sizeof(text), "#%06x", (unsigned)*color);
		error = choices_store(choices, key, "color", MJ_STRING, text);
	}
	if (error != 0)
		return error;

	/* Succeeded: the file holds the choice. */
	return 0;
}

/*
 * Silences a calendar's alarms, or lets them sound.
 */
int
cal_choices_set_quiet(
	struct cal_choices *choices,
	const char *key,
	int quiet)
{
	const char *text;
	int error;

	text = "0";
	if (quiet != 0)
		text = "1";

	error = choices_check_text(key);
	if (error != 0)
		return error;

	error = choices_store(choices, key, "quiet", MJ_NUMBER, text);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the choice. */
	return 0;
}

/*
 * Chooses the calendar a new event goes into.
 */
int
cal_choices_set_first(
	struct cal_choices *choices,
	const char *key)
{
	int error;

	error = choices_check_text(key);
	if (error != 0)
		return error;

	error = choices_store(choices, NULL, "first", MJ_STRING, key);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the choice. */
	return 0;
}

/*
 * Gives a renamed calendar's choices, those this version does not know too,
 * to its new name; a new event goes on into it.  Choices left under the new
 * name are dropped.
 */
int
cal_choices_rename(
	struct cal_choices *choices,
	const char *from,
	const char *to)
{
	int error;

	error = choices_check_text(from);
	if (error != 0)
		return error;
	error = choices_check_text(to);
	if (error != 0)
		return error;

	/* A change without a field moves the calendar's object. */
	error = choices_store(choices, from, NULL, MJ_STRING, to);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the choice. */
	return 0;
}

/*
 * Drops what was chosen for a calendar that was removed, so that a later one
 * of its name starts anew; "first" goes too when it names it.
 */
int
cal_choices_forget(
	struct cal_choices *choices,
	const char *key)
{
	int error;

	error = choices_check_text(key);
	if (error != 0)
		return error;

	/* A change without a field and a name drops the calendar's object. */
	error = choices_store(choices, key, NULL, MJ_LITERAL, NULL);
	if (error != 0)
		return error;

	/* Succeeded: nothing of it is left in the file. */
	return 0;
}

/*
 * Tells whether the calendars' folders were seen once: also 1 when what the
 * file says cannot be read, or is a later version's and never written.
 */
int
cal_choices_looked(
	const struct cal_choices *choices)
{
	int64_t looked;
	int chosen;

	if (choices == NULL || choices->broken != 0 || choices->newer != 0)
		return 1;
	chosen = choices_number(choices->tree, "looked", &looked);
	if (chosen == 1 && looked != 0)
		return 1;

	/* Not seen yet. */
	return 0;
}

/*
 * Keeps that the calendars' folders were seen once.
 */
int
cal_choices_set_looked(
	struct cal_choices *choices)
{
	int error;

	error = choices_store(choices, NULL, "looked", MJ_NUMBER, "1");
	if (error != 0)
		return error;

	/* Succeeded: the file holds it. */
	return 0;
}

/*
 * Reads the file again if another program wrote it.
 */
int
cal_choices_refresh(
	struct cal_choices *choices)
{
	struct choices_stamp now;
	struct choices_stamp stamp;
	struct mj_value *tree;
	int same;
	int broken;
	int newer;
	int error;

	/* Nothing opened, nothing to read. */
	if (choices == NULL)
		return 0;

	/* The same file as last time holds the same choices. */
	choices_stamp_of(choices->path, &now);
	same = choices_same_stamp(&now, &choices->stamp);
	if (same != 0)
		return 0;

	/* Reads it; without memory the choices stay as they are. */
	error = choices_load(choices->path, &tree, &stamp, &broken, &newer);
	if (error != 0)
		return 0;

	same = choices_same_tree(tree, choices->tree);
	mj_free(choices->tree);
	choices->tree = tree;
	choices->stamp = stamp;
	choices->broken = broken;
	choices->newer = newer;

	/* Tells whether what the window shows has changed. */
	if (same != 0)
		return 0;
	return 1;
}

/* Names the file: the caller's, or calendar.json under the user's home. */
static int
choices_path(
	const char *path,
	char *named)
{
	const char *home;
	int written;

	/* The user's file; without a home there is none, and nothing is written. */
	if (path == NULL) {
		named[0] = '\0';
		home = getenv("HOME");
		if (home == NULL || home[0] == '\0')
			return 0;
		written = snprintf(named, PATH_MAX, "%s/%s", home, CHOICES_FILE);
	} else {
		written = snprintf(named, PATH_MAX, "%s", path);
	}

	if (written < 0 || written >= PATH_MAX)
		return ENAMETOOLONG;

	/* Succeeded: named holds the file. */
	return 0;
}

/* Reads the file into a tree; only a lack of memory is an error. */
static int
choices_load(
	const char *path,
	struct mj_value **tree,
	struct choices_stamp *stamp,
	int *broken,
	int *newer)
{
	struct mj_value *root;
	char *bytes;
	size_t length;
	int64_t version;
	int error;

	*tree = NULL;
	*broken = 0;
	*newer = 0;

	/* Seen before reading, so that a write during the read is noticed later. */
	choices_stamp_of(path, stamp);

	root = NULL;
	bytes = NULL;
	length = 0U;
	error = choices_read_bytes(path, &bytes, &length);
	if (error == 0) {
		error = ol_json_parse(bytes, length, &root);
		free(bytes);
	}
	if (error == ENOMEM)
		return ENOMEM;

	/* Anything that cannot be read, but a missing file, is broken. */
	if (error != 0 && error != ENOENT)
		*broken = 1;
	if (root != NULL && root->type != MJ_OBJECT) {
		mj_free(root);
		root = NULL;
		*broken = 1;
	}

	/* A missing or unreadable file leaves nothing chosen. */
	if (root == NULL) {
		root = mj_new(MJ_OBJECT);
		if (root == NULL)
			return ENOMEM;
	}

	/* A later version's file is read where it can be, and never written. */
	error = ol_json_integer(root, "v", &version);
	if (error == 0 && version > CHOICES_VERSION)
		*newer = 1;

	*tree = root;

	/* Succeeded: tree holds what can be read. */
	return 0;
}

/* Reads a regular file of at most CHOICES_BYTES_MAX bytes. */
static int
choices_read_bytes(
	const char *path,
	char **bytes,
	size_t *length)
{
	struct stat status;
	char *buffer;
	size_t done;
	ssize_t got;
	int descriptor;
	int result;
	int error;

	/* A FIFO in the file's place must not stall the window. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return errno;

	result = fstat(descriptor, &status);
	if (result != 0 || !S_ISREG(status.st_mode)) {
		(void)close(descriptor);
		return EINVAL;
	}
	if (status.st_size > CHOICES_BYTES_MAX) {
		(void)close(descriptor);
		return EFBIG;
	}

	buffer = malloc((size_t)status.st_size + 1U);
	if (buffer == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Reads the whole file. */
	done = 0U;
	while (done < (size_t)status.st_size) {
		got = read(descriptor, buffer + done, (size_t)status.st_size - done);
		if (got == 0)
			break;
		if (got < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			(void)close(descriptor);
			free(buffer);
			return error;
		}
		done += (size_t)got;
	}
	(void)close(descriptor);

	*bytes = buffer;
	*length = done;

	/* Succeeded: the caller releases the bytes. */
	return 0;
}

/* Takes the identity of the file; exists stays 0 when there is none. */
static void
choices_stamp_of(
	const char *path,
	struct choices_stamp *stamp)
{
	struct stat status;
	int result;

	memset(stamp, 0, sizeof(*stamp));
	result = stat(path, &status);
	if (result != 0)
		return;

	stamp->exists = 1;
	stamp->device = status.st_dev;
	stamp->inode = status.st_ino;
	stamp->size = status.st_size;
	stamp->modified = status.st_mtim;
}

/* Tells whether two identities are of the same file contents. */
static int
choices_same_stamp(
	const struct choices_stamp *a,
	const struct choices_stamp *b)
{
	if (a->exists != b->exists ||
	    a->device != b->device ||
	    a->inode != b->inode ||
	    a->size != b->size)
		return 0;
	if (a->modified.tv_sec != b->modified.tv_sec ||
	    a->modified.tv_nsec != b->modified.tv_nsec)
		return 0;

	/* Nothing has written it since. */
	return 1;
}

/* Finds a calendar's object, or NULL when nothing was chosen for it. */
static struct mj_value *
choices_entry(
	const struct cal_choices *choices,
	const char *key)
{
	struct mj_value *calendars;
	struct mj_value *entry;

	if (choices == NULL || key == NULL)
		return NULL;

	calendars = ol_json_object(choices->tree, "calendars");
	entry = ol_json_object(calendars, key);

	/* NULL when not there, or not an object. */
	return entry;
}

/* Reads a whole number member; a member of another kind does not count. */
static int
choices_number(
	struct mj_value *entry,
	const char *field,
	int64_t *number)
{
	struct mj_value *member;
	int error;

	member = mj_get(entry, field);
	if (member == NULL || member->type != MJ_NUMBER)
		return 0;

	error = ol_json_integer(entry, field, number);
	if (error != 0)
		return 0;

	/* The member holds a number. */
	return 1;
}

/* Gives the value of a hexadecimal digit, or -1. */
static int
choices_hex(
	char letter)
{
	if (letter >= '0' && letter <= '9')
		return letter - '0';
	if (letter >= 'a' && letter <= 'f')
		return letter - 'a' + 10;
	if (letter >= 'A' && letter <= 'F')
		return letter - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Refuses a key that could not be written, before the tree holds it. */
static int
choices_check_text(
	const char *text)
{
	struct mj_value *probe;
	int error;

	if (text == NULL || text[0] == '\0')
		return EINVAL;

	/* The JSON helpers refuse a name that is not UTF-8. */
	probe = mj_new(MJ_OBJECT);
	if (probe == NULL)
		return ENOMEM;
	error = ol_json_set_text(probe, text, "");
	mj_free(probe);
	if (error != 0)
		return error;

	/* Succeeded: the text can be written. */
	return 0;
}

/* Finds or makes an object member; one of another kind is replaced. */
static int
choices_object(
	struct mj_value *parent,
	const char *key,
	struct mj_value **child)
{
	struct mj_value *member;
	int error;

	member = mj_get(parent, key);
	if (member == NULL || member->type != MJ_OBJECT) {
		error = mj_set(parent, key, MJ_OBJECT, "");
		if (error != 0)
			return error;
		member = mj_get(parent, key);
	}

	*child = member;

	/* Succeeded: child is an object in parent. */
	return 0;
}

/* Puts one member of the change into a tree. */
static int
choices_apply(
	struct mj_value *tree,
	const char *key,
	const char *field,
	int type,
	const char *text)
{
	struct mj_value *version;
	struct mj_value *calendars;
	struct mj_value *entry;
	struct mj_value *parent;
	int error;

	/* A file this version makes says which version it is. */
	version = mj_get(tree, "v");
	if (version == NULL) {
		error = ol_json_set_integer(tree, "v", CHOICES_VERSION);
		if (error != 0)
			return error;
	}

	/* Without a field, the calendar's object moves to the name in text, or goes. */
	if (field == NULL && text == NULL) {
		choices_drop(tree, key);
		return 0;
	}
	if (field == NULL) {
		error = choices_move(tree, key, text);
		if (error != 0)
			return error;
		return 0;
	}

	/* A calendar's choice goes into its object, others at the top. */
	parent = tree;
	if (key != NULL) {
		error = choices_object(tree, "calendars", &calendars);
		if (error != 0)
			return error;
		error = choices_object(calendars, key, &entry);
		if (error != 0)
			return error;
		parent = entry;
	}

	error = mj_set(parent, field, type, text);
	if (error != 0)
		return error;

	/* Succeeded: the tree holds the choice. */
	return 0;
}

/* Moves a calendar's object from one name to another, and "first" with it. */
static int
choices_move(
	struct mj_value *tree,
	const char *from,
	const char *to)
{
	struct mj_value *calendars;
	struct mj_value *entry;
	struct mj_value *left;
	struct mj_value *first;
	int order;
	int error;

	/* What is under the new name goes; what was under the old one takes its place. */
	calendars = ol_json_object(tree, "calendars");
	if (calendars != NULL) {
		left = choices_detach(calendars, to);
		mj_free(left);
		entry = choices_detach(calendars, from);
		if (entry != NULL) {
			free(entry->key);
			entry->key = NULL;
			error = mj_attach(calendars, to, entry);
			if (error != 0) {
				mj_free(entry);
				return error;
			}
		}
	}

	/* A new event goes on into the calendar under its new name. */
	first = mj_get(tree, "first");
	if (first == NULL || first->type != MJ_STRING)
		return 0;
	order = strcmp(first->text, from);
	if (order != 0)
		return 0;
	error = mj_set(tree, "first", MJ_STRING, to);
	if (error != 0)
		return error;

	/* Succeeded: the choices are under the new name. */
	return 0;
}

/* Removes a calendar's object, and "first" when it names it. */
static void
choices_drop(
	struct mj_value *tree,
	const char *key)
{
	struct mj_value *calendars;
	struct mj_value *first;
	struct mj_value *entry;
	int order;

	calendars = ol_json_object(tree, "calendars");
	if (calendars != NULL) {
		entry = choices_detach(calendars, key);
		mj_free(entry);
	}

	first = mj_get(tree, "first");
	if (first == NULL || first->type != MJ_STRING)
		return;
	order = strcmp(first->text, key);
	if (order != 0)
		return;
	entry = choices_detach(tree, "first");
	mj_free(entry);
}

/* Takes a member out of an object; the caller owns it, or gets NULL. */
static struct mj_value *
choices_detach(
	struct mj_value *object,
	const char *key)
{
	struct mj_value *before;
	struct mj_value *child;
	int order;

	before = NULL;
	for (child = object->child; child != NULL; child = child->next) {
		order = strcmp(child->key, key);
		if (order == 0)
			break;
		before = child;
	}
	if (child == NULL)
		return NULL;

	/* The list goes around it. */
	if (before == NULL)
		object->child = child->next;
	else
		before->next = child->next;
	if (object->tail == child)
		object->tail = before;
	child->next = NULL;

	return child;
}

/* Changes one member and writes the file, over what others wrote meanwhile. */
static int
choices_store(
	struct cal_choices *choices,
	const char *key,
	const char *field,
	int type,
	const char *text)
{
	struct choices_stamp now;
	struct choices_stamp stamp;
	struct mj_value *tree;
	char target[PATH_MAX];
	char *bytes;
	size_t length;
	int same;
	int broken;
	int newer;
	int error;

	if (choices == NULL)
		return EINVAL;

	/* The window sees the change even when it cannot be written. */
	error = choices_apply(choices->tree, key, field, type, text);
	if (error != 0)
		return error;

	/* Without a home there is no file to write. */
	if (choices->path[0] == '\0')
		return ENOENT;

	/* Reads a file another program wrote, and puts only this change on it. */
	choices_stamp_of(choices->path, &now);
	same = choices_same_stamp(&now, &choices->stamp);
	if (same == 0) {
		error = choices_load(choices->path, &tree, &stamp, &broken, &newer);
		if (error != 0)
			return error;

		if (broken != 0) {
			/* The window keeps its own tree; the file is kept below. */
			mj_free(tree);
		} else {
			error = choices_apply(tree, key, field, type, text);
			if (error != 0) {
				mj_free(tree);
				return error;
			}
			mj_free(choices->tree);
			choices->tree = tree;
		}
		choices->stamp = stamp;
		choices->broken = broken;
		choices->newer = newer;
	}

	/* A later version's file is left exactly as it is. */
	if (choices->newer != 0)
		return ENOTSUP;

	/* A broken file is copied first, so that the user loses nothing. */
	if (choices->broken != 0) {
		error = choices_keep_copy(choices->path);
		if (error != 0)
			return error;
	}

	/* Finds where the file really is, so that a link stays a link. */
	error = choices_target(choices->path, target);
	if (error != 0)
		return error;
	error = choices_make_parents(target);
	if (error != 0)
		return error;

	bytes = NULL;
	length = 0U;
	error = ol_json_write(choices->tree, &bytes, &length);
	if (error != 0)
		return error;
	if (length > (size_t)CHOICES_BYTES_MAX) {
		free(bytes);
		return EFBIG;
	}

	/* Replaces the file whole. */
	error = choices_write_file(target, bytes, length);
	free(bytes);
	if (error != 0)
		return error;

	choices->broken = 0;
	choices_stamp_of(choices->path, &choices->stamp);

	/* Succeeded: the file holds the tree. */
	return 0;
}

/* Copies a file that cannot be read to "<path>.bad"; none to copy is fine. */
static int
choices_keep_copy(
	const char *path)
{
	char kept[PATH_MAX];
	char partial[PATH_MAX];
	char chunk[CHOICES_CHUNK];
	ssize_t got;
	int source;
	int copy;
	int written;
	int result;
	int error;

	written = snprintf(kept, sizeof(kept), "%s.bad", path);
	if (written < 0 || (size_t)written >= sizeof(kept))
		return ENAMETOOLONG;
	written = snprintf(partial, sizeof(partial), "%s.bad.new", path);
	if (written < 0 || (size_t)written >= sizeof(partial))
		return ENAMETOOLONG;

	source = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (source < 0) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	copy = open(partial, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (copy < 0) {
		error = errno;
		(void)close(source);
		return error;
	}

	/* Copies all of it, however large it is. */
	error = 0;
	for (;;) {
		got = read(source, chunk, sizeof(chunk));
		if (got == 0)
			break;
		if (got < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			break;
		}
		error = choices_write_all(copy, chunk, (size_t)got);
		if (error != 0)
			break;
	}
	(void)close(source);

	/* The copy must be on disk before the file is replaced. */
	if (error == 0) {
		result = fsync(copy);
		if (result != 0)
			error = errno;
	}
	result = close(copy);
	if (result != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	result = rename(partial, kept);
	if (result != 0)
		return errno;
	error = choices_sync_parent(kept);
	if (error != 0)
		return error;

	/* Succeeded: the broken bytes are kept. */
	return 0;
}

/* Follows links from path to the file that is to be replaced. */
static int
choices_target(
	const char *path,
	char *target)
{
	struct stat status;
	char pointed[PATH_MAX];
	char joined[PATH_MAX];
	char *slash;
	ssize_t length;
	int written;
	int result;
	int error;
	int hop;

	(void)snprintf(target, PATH_MAX, "%s", path);

	/* A link may point at a file that does not exist yet; that one is made. */
	for (hop = 0; hop < CHOICES_LINKS_MAX; hop++) {
		result = lstat(target, &status);
		if (result != 0) {
			error = errno;
			if (error == ENOENT)
				return 0;
			return error;
		}
		if (!S_ISLNK(status.st_mode))
			return 0;

		length = readlink(target, pointed, sizeof(pointed) - 1U);
		if (length < 0)
			return errno;
		pointed[length] = '\0';

		/* A relative link is relative to the directory the link is in. */
		slash = strrchr(target, '/');
		if (pointed[0] == '/' || slash == NULL) {
			written = snprintf(joined, sizeof(joined), "%s", pointed);
		} else {
			slash[1] = '\0';
			written = snprintf(joined, sizeof(joined), "%s%s", target, pointed);
		}
		if (written < 0 || (size_t)written >= sizeof(joined))
			return ENAMETOOLONG;
		(void)snprintf(target, PATH_MAX, "%s", joined);
	}

	/* A chain of links this long is a loop. */
	return ELOOP;
}

/* Makes the missing directories above a file, private to the user. */
static int
choices_make_parents(
	const char *path)
{
	char prefix[PATH_MAX];
	struct stat status;
	char *slash;
	int result;
	int error;

	(void)snprintf(prefix, sizeof(prefix), "%s", path);

	/* Walks each directory of the path, the outermost first. */
	slash = strchr(prefix + 1, '/');
	while (slash != NULL) {
		*slash = '\0';
		result = stat(prefix, &status);
		if (result != 0) {
			error = errno;
			if (error != ENOENT)
				return error;
			result = mkdir(prefix, 0700);
			if (result != 0) {
				error = errno;
				if (error != EEXIST)
					return error;
			}
		}
		*slash = '/';
		slash = strchr(slash + 1, '/');
	}

	/* Succeeded: the file's directory is there. */
	return 0;
}

/* Replaces a file with the bytes: a new file beside it, then a rename. */
static int
choices_write_file(
	const char *target,
	const char *bytes,
	size_t length)
{
	char partial[PATH_MAX];
	int descriptor;
	int written;
	int result;
	int error;

	written = snprintf(partial, sizeof(partial), "%s.new", target);
	if (written < 0 || (size_t)written >= sizeof(partial))
		return ENAMETOOLONG;

	descriptor = open(partial, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* The new contents are on disk before they take the file's place. */
	error = choices_write_all(descriptor, bytes, length);
	if (error == 0) {
		result = fsync(descriptor);
		if (result != 0)
			error = errno;
	}
	result = close(descriptor);
	if (result != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	result = rename(partial, target);
	if (result != 0)
		return errno;
	error = choices_sync_parent(target);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the bytes. */
	return 0;
}

/* Writes all the bytes to a descriptor. */
static int
choices_write_all(
	int descriptor,
	const char *bytes,
	size_t length)
{
	size_t done;
	ssize_t wrote;
	int error;

	done = 0U;
	while (done < length) {
		wrote = write(descriptor, bytes + done, length - done);
		if (wrote < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			return error;
		}
		done += (size_t)wrote;
	}

	/* Succeeded: every byte is written. */
	return 0;
}

/* Makes a rename in a file's directory durable. */
static int
choices_sync_parent(
	const char *path)
{
	char directory[PATH_MAX];
	char *slash;
	int descriptor;
	int result;
	int error;

	(void)snprintf(directory, sizeof(directory), "%s", path);
	slash = strrchr(directory, '/');
	if (slash == NULL) {
		(void)snprintf(directory, sizeof(directory), ".");
	} else if (slash == directory) {
		directory[1] = '\0';
	} else {
		*slash = '\0';
	}

	descriptor = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	error = 0;
	result = fsync(descriptor);
	if (result != 0)
		error = errno;
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the new name is on disk. */
	return 0;
}

/* Tells whether two trees would be written the same. */
static int
choices_same_tree(
	const struct mj_value *a,
	const struct mj_value *b)
{
	char *left;
	char *right;
	size_t length;
	int difference;
	int error;

	left = NULL;
	right = NULL;
	length = 0U;

	/* Trees that cannot be written count as different. */
	error = ol_json_write(a, &left, &length);
	if (error != 0)
		return 0;
	error = ol_json_write(b, &right, &length);
	if (error != 0) {
		free(left);
		return 0;
	}

	difference = strcmp(left, right);
	free(left);
	free(right);

	/* The same text is the same choices. */
	if (difference != 0)
		return 0;
	return 1;
}
