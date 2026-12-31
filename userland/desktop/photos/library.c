/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library in memory (photos.h): the photos the database
 * and the imports gave, in the order of their dates (the newest first,
 * then of their paths), and the albums in the order of their names, each
 * with the sorted ids of its photos.  The lists the view shows (every
 * photo, the favourites, an album's) are made from them.
 *
 * An album deleted, and a photo taken out of an album, are also noted
 * apart from the library (the rows of ph_unlinked_row): the database is
 * told only what changed, and a removal cannot be told by the albums that
 * are left.  A row is noted until the update that carried it is saved.
 */

#include "photos.h"
#include "userland/desktop/picture/media-kind.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/*
 * The library: the photos and the albums, with the room allocated for
 * each.
 */
struct library {
	struct ph_photo *photos;
	size_t photo_count;
	size_t photo_room;
	struct ph_album *albums;
	size_t album_count;
	size_t album_room;
};

/* The library of the program. */
static struct library library;

/*
 * One removal the database has not saved yet: the album, the photo taken
 * out of it (empty when the album itself was deleted), and whether the
 * update now under way carries it.
 */
struct library_unlinked {
	char album[PH_ID_SIZE];
	char photo[PH_ID_SIZE];
	int sending;
};

/* The removals, apart from the library so that reading it again keeps them. */
static struct library_unlinked *unlinked;
static size_t unlinked_count;
static size_t unlinked_room;

static int library_compare_photos(const void *left, const void *right);
static int library_compare_albums(const void *left, const void *right);
static int library_compare_ids(const void *left, const void *right);
static char *library_copy(const char *text);
static int library_name_check(const char *name);
static int library_unlinked_room(void);
static void library_unlinked_add(const char *album, const char *photo);

/*
 * Adds a photo (its id, hash, dates, marks; its file under the library's
 * folder and the name it was imported with).  The order is made again by
 * ph_library_sort.  Returns 0, ENOSPC when the library is full, ENOMEM.
 */
int
ph_library_add(
	const struct ph_photo *photo,
	const char *root,
	const char *relative,
	const char *original)
{
	struct ph_photo *grown;
	struct ph_photo *added;
	const char *slash;
	size_t length;
	size_t room;

	/* The library is full. */
	if (library.photo_count == PH_PHOTOS_MAX)
		return ENOSPC;

	/* Room for it. */
	if (library.photo_count == library.photo_room) {
		room = library.photo_room * 2U;
		if (room == 0U)
			room = 64U;
		grown = realloc(library.photos, room * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		library.photos = grown;
		library.photo_room = room;
	}

	/* The photo, its path the root's and the relative part's. */
	added = &library.photos[library.photo_count];
	*added = *photo;
	length = strlen(root) + 1U + strlen(relative) + 1U;
	added->path = malloc(length);
	added->original = library_copy(original);
	if (added->path == NULL || added->original == NULL) {
		free(added->path);
		free(added->original);
		return ENOMEM;
	}

	/* Its parts point into its path. */
	(void)snprintf(added->path, length, "%s/%s", root, relative);
	added->relative = added->path + strlen(root) + 1U;
	slash = strrchr(added->path, '/');
	added->name = slash + 1;
	library.photo_count++;
	return 0;
}

/*
 * Removes one media identity and its album memberships from the in-memory model.
 */
int
ph_library_remove(
	const char *id)
{
	long found;
	size_t index;
	size_t album;
	size_t member;
	struct ph_album *chosen;
	char identity[PH_ID_SIZE];
	int same;

	/* Resolves the identity before freeing strings shared by its path fields. */
	found = ph_library_find_id(id);
	if (found < 0)
		return ENOENT;

	/* Keep a private identity even when the caller borrowed it from the shifted array. */
	memcpy(identity, library.photos[found].id, sizeof(identity));
	index = (size_t)found;
	free(library.photos[index].path);
	free(library.photos[index].original);
	library.photo_count--;
	if (index < library.photo_count)
		memmove(library.photos + index, library.photos + index + 1U, (library.photo_count - index) * sizeof(library.photos[0]));

	/* An album survives removal, but no longer contains the deleted identity. */
	for (album = 0U; album < library.album_count; album++) {
		chosen = &library.albums[album];
		for (member = 0U; member < chosen->count; member++) {
			same = strcmp(chosen->members[member], identity);
			if (same != 0)
				continue;
			chosen->count--;
			if (member < chosen->count)
				memmove(chosen->members + member, chosen->members + member + 1U, (chosen->count - member) * sizeof(chosen->members[0]));
			chosen->changed = 1;
			break;
		}
	}

	/* Succeeded: the model no longer exposes this media or dangling memberships. */
	return 0;
}

/*
 * Puts the photos in the order of their dates (the newest first, then of
 * their paths) and the albums in the order of their names.
 */
void
ph_library_sort(void)
{
	/* Both lists. */
	if (library.photo_count > 1U)
		qsort(library.photos, library.photo_count, sizeof(library.photos[0]), library_compare_photos);
	if (library.album_count > 1U)
		qsort(library.albums, library.album_count, sizeof(library.albums[0]), library_compare_albums);
}

/*
 * Reports the photos, in order.
 */
struct ph_photo *
ph_photos(
	size_t *count)
{
	/* The array. */
	*count = library.photo_count;
	return library.photos;
}

/*
 * Reports the albums, in the order of their names.
 */
struct ph_album *
ph_albums(
	size_t *count)
{
	/* The array. */
	*count = library.album_count;
	return library.albums;
}

/*
 * Finds the photo of a content's hash: its index, or -1.
 */
long
ph_library_find_hash(
	const char *hash)
{
	size_t index;
	int same;

	/* Each photo. */
	for (index = 0; index < library.photo_count; index++) {
		same = strcmp(library.photos[index].hash, hash);
		if (same == 0)
			return (long)index;
	}

	/* None. */
	return -1;
}

/*
 * Finds the photo of an id: its index, or -1.
 */
long
ph_library_find_id(
	const char *id)
{
	size_t index;
	int same;

	/* Each photo. */
	for (index = 0; index < library.photo_count; index++) {
		same = strcmp(library.photos[index].id, id);
		if (same == 0)
			return (long)index;
	}

	/* None. */
	return -1;
}

/*
 * Lists the photos of a list (PH_LIST_*; an album's index for
 * PH_LIST_ALBUM), in order.  Returns how many indices are stored, at most
 * the capacity.
 */
size_t
ph_library_list(
	int list,
	size_t album,
	size_t *indices,
	size_t capacity)
{
	const struct ph_photo *photo;
	size_t count;
	size_t index;
	int member;

	/* An album that is not there lists nothing. */
	if (list == PH_LIST_ALBUM && album >= library.album_count)
		return 0;

	/* Each photo, in order. */
	count = 0;
	for (index = 0; index < library.photo_count && count < capacity; index++) {
		photo = &library.photos[index];
		if (list == PH_LIST_FAVORITES && !photo->favorite)
			continue;
		if (list == PH_LIST_ALBUM) {
			member = ph_album_has(&library.albums[album], photo->id);
			if (!member)
				continue;
		}

		/* Listed. */
		indices[count] = index;
		count++;
	}

	/* The photos listed. */
	return count;
}

/*
 * Adds an album of an id and a name (from its file), without photos.
 * Returns 0 with its index (the order is made again by ph_library_sort),
 * or ENOMEM.
 */
int
ph_album_new(
	const char *id,
	const char *name,
	size_t *album)
{
	struct ph_album *grown;
	size_t room;

	/* Room for it. */
	if (library.album_count == library.album_room) {
		room = library.album_room * 2U;
		if (room == 0U)
			room = 16U;
		grown = realloc(library.albums, room * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		library.albums = grown;
		library.album_room = room;
	}

	/* The album. */
	*album = library.album_count;
	memset(&library.albums[*album], 0, sizeof(library.albums[0]));
	(void)snprintf(library.albums[*album].id, sizeof(library.albums[0].id), "%s", id);
	(void)snprintf(library.albums[*album].name, sizeof(library.albums[0].name), "%s", name);
	library.album_count++;
	return 0;
}

/*
 * Makes a new album of a name, with a new random id, to be written.
 * Returns 0 with its index in the order of the names, EINVAL for an empty
 * or blank name or one with a control byte, ENAMETOOLONG, EIO, or ENOMEM.
 */
int
ph_album_create(
	const char *name,
	size_t *album)
{
	unsigned char random[16];
	char id[PH_ID_SIZE];
	size_t index;
	int error;
	int same;

	/* A name an album can have. */
	error = library_name_check(name);
	if (error != 0)
		return error;

	/* A new id. */
	error = getentropy(random, sizeof(random));
	if (error != 0)
		return EIO;
	for (index = 0; index < sizeof(random); index++)
		(void)snprintf(id + index * 2U, 3U, "%02x", random[index]);

	/* The album, to be written, and its place in the order. */
	error = ph_album_new(id, name, album);
	if (error != 0)
		return error;
	library.albums[*album].changed = 1;
	ph_library_sort();

	/* Its index after the sort. */
	for (index = 0; index < library.album_count; index++) {
		same = strcmp(library.albums[index].id, id);
		if (same == 0)
			*album = index;
	}

	/* Made. */
	return 0;
}

/*
 * Adds a photo's id to an album (nothing when it is there already).
 * Returns 0, EINVAL for an album that is not there, or ENOMEM.
 */
int
ph_album_add(
	size_t album,
	const char *id)
{
	struct ph_album *chosen;
	char (*grown)[PH_ID_SIZE];
	size_t room;
	int member;

	/* The album, and the id not in it yet. */
	if (album >= library.album_count)
		return EINVAL;
	chosen = &library.albums[album];
	member = ph_album_has(chosen, id);
	if (member)
		return 0;

	/* Room for one more. */
	if (chosen->count == chosen->room) {
		room = chosen->room * 2U;
		if (room == 0U)
			room = 16U;
		grown = realloc(chosen->members, room * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		chosen->members = grown;
		chosen->room = room;
	}

	/* Added and sorted, the album to be written. */
	(void)snprintf(chosen->members[chosen->count], PH_ID_SIZE, "%s", id);
	chosen->count++;
	qsort(chosen->members, chosen->count, sizeof(chosen->members[0]), library_compare_ids);
	chosen->changed = 1;
	return 0;
}

/*
 * Tells whether an album holds a photo's id.
 */
int
ph_album_has(
	const struct ph_album *album,
	const char *id)
{
	const void *found;

	/* The sorted ids. */
	if (album->count == 0U)
		return 0;
	found = bsearch(id, album->members, album->count, sizeof(album->members[0]), library_compare_ids);
	return found != NULL;
}

/*
 * Gives an album another name, to be written; the albums are put in the
 * order of their names again, so its index may change.  Returns 0, EINVAL
 * for an album that is not there or an empty or blank name or one with a
 * control byte, or ENAMETOOLONG.
 */
int
ph_album_rename(
	size_t album,
	const char *name)
{
	int error;

	/* The album, and a name it can have. */
	if (album >= library.album_count)
		return EINVAL;
	error = library_name_check(name);
	if (error != 0)
		return error;

	/* Renamed, to be written, in its place in the order. */
	(void)snprintf(library.albums[album].name, sizeof(library.albums[0].name), "%s", name);
	library.albums[album].changed = 1;
	ph_library_sort();

	/* Succeeded: the album is known by its id, whatever its index is now. */
	return 0;
}

/*
 * Takes a photo's id out of an album and notes it for the database; the
 * photo itself stays in the library.  The album is not marked to be
 * written, so no update can make an album deleted elsewhere again.
 * Returns 0, ENOENT for an album or a member that is not there, or ENOMEM.
 */
int
ph_album_drop(
	size_t album,
	const char *id)
{
	struct ph_album *chosen;
	char (*found)[PH_ID_SIZE];
	size_t member;
	int error;

	/* The album and the photo in it. */
	if (album >= library.album_count)
		return ENOENT;
	chosen = &library.albums[album];
	if (chosen->count == 0U)
		return ENOENT;
	found = bsearch(id, chosen->members, chosen->count, sizeof(chosen->members[0]), library_compare_ids);
	if (found == NULL)
		return ENOENT;

	/* Room to note it first: a removal that cannot be saved is not made. */
	error = library_unlinked_room();
	if (error != 0)
		return error;
	library_unlinked_add(chosen->id, *found);

	/* Out of the sorted ids. */
	member = (size_t)(found - chosen->members);
	chosen->count--;
	if (member < chosen->count)
		memmove(chosen->members + member, chosen->members + member + 1U, (chosen->count - member) * sizeof(chosen->members[0]));

	/* Succeeded: the album no longer holds the photo. */
	return 0;
}

/*
 * Deletes an album and notes it for the database; its photos stay in the
 * library.  The albums after it move down one.  Returns 0, ENOENT for an
 * album that is not there, or ENOMEM.
 */
int
ph_album_delete(
	size_t album)
{
	int error;

	/* The album. */
	if (album >= library.album_count)
		return ENOENT;

	/* Room to note it first. */
	error = library_unlinked_room();
	if (error != 0)
		return error;
	library_unlinked_add(library.albums[album].id, "");

	/* Out of the albums, with its ids. */
	free(library.albums[album].members);
	library.album_count--;
	if (album < library.album_count)
		memmove(library.albums + album, library.albums + album + 1U, (library.album_count - album) * sizeof(library.albums[0]));

	/* Succeeded: only the album is gone. */
	return 0;
}

/*
 * Reports the removal of an index that the database has not saved: the
 * album's id and the photo's (empty for an album deleted).  Returns 0 past
 * the last one.
 */
int
ph_unlinked_row(
	size_t index,
	const char **album,
	const char **photo)
{
	/* Past the rows. */
	if (index >= unlinked_count)
		return 0;

	/* The row. */
	*album = unlinked[index].album;
	*photo = unlinked[index].photo;
	return 1;
}

/*
 * Says that the update now sent carries every removal noted; those noted
 * while it is under way wait for the next one.
 */
void
ph_unlinked_sending(void)
{
	size_t index;

	/* Each row. */
	for (index = 0U; index < unlinked_count; index++)
		unlinked[index].sending = 1;
}

/*
 * Forgets the removals the update under way carried: the database saved
 * them.
 */
void
ph_unlinked_saved(void)
{
	size_t index;
	size_t kept;

	/* The rows noted since stay. */
	kept = 0U;
	for (index = 0U; index < unlinked_count; index++) {
		if (unlinked[index].sending)
			continue;
		unlinked[kept] = unlinked[index];
		kept++;
	}
	unlinked_count = kept;
}

/*
 * Keeps the removals the update under way carried, which failed, for the
 * next one.
 */
void
ph_unlinked_failed(void)
{
	size_t index;

	/* Each row. */
	for (index = 0U; index < unlinked_count; index++)
		unlinked[index].sending = 0;
}

/*
 * Frees the library.  The removals not saved yet stay.
 */
void
ph_library_release(void)
{
	size_t index;

	/* Each photo's strings. */
	for (index = 0; index < library.photo_count; index++) {
		free(library.photos[index].path);
		free(library.photos[index].original);
	}

	/* Each album's ids. */
	for (index = 0; index < library.album_count; index++)
		free(library.albums[index].members);

	/* The arrays. */
	free(library.photos);
	free(library.albums);
	memset(&library, 0, sizeof(library));
}

/*
 * Tells what a file's first bytes say it is (PH_KIND_*).
 */
int
ph_picture_kind(
	const unsigned char *data,
	size_t size)
{
	int kind;

	/* Shares import classification with other media consumers. */
	kind = kl_media_kind(data, size);

	/* Succeeded: the classifier includes unsupported contents as PH_KIND_NONE. */
	return kind;
}

/* Orders two photos: the newest first, then by path. */
static int
library_compare_photos(
	const void *left,
	const void *right)
{
	const struct ph_photo *one;
	const struct ph_photo *other;

	/* The dates. */
	one = left;
	other = right;
	if (one->taken > other->taken)
		return -1;
	if (one->taken < other->taken)
		return 1;

	/* The paths. */
	return strcmp(one->path, other->path);
}

/* Orders two albums by their names, without regard to case, then by their ids. */
static int
library_compare_albums(
	const void *left,
	const void *right)
{
	const struct ph_album *one;
	const struct ph_album *other;
	int order;

	/* The names, then the ids. */
	one = left;
	other = right;
	order = strcasecmp(one->name, other->name);
	if (order != 0)
		return order;
	return strcmp(one->id, other->id);
}

/* Orders two ids. */
static int
library_compare_ids(
	const void *left,
	const void *right)
{
	/* As text. */
	return strcmp(left, right);
}

/*
 * Tells whether a text can be an album's name: not empty nor all blanks
 * (the space, the no-break space and the ideographic space), without
 * control characters, and short enough to be kept whole.
 */
static int
library_name_check(
	const char *name)
{
	const unsigned char *at;
	size_t length;
	int blank;

	/* Kept whole, with its NUL. */
	length = strlen(name);
	if (length >= PH_NAME_MAX)
		return ENAMETOOLONG;

	/* Each character; a later byte of UTF-8 never looks like a first one. */
	blank = 1;
	for (at = (const unsigned char *)name; *at != '\0'; at++) {
		/* The C0 and C1 controls and DEL (a tab or a line's end would break the update's rows). */
		if (*at < 0x20U || *at == 0x7fU)
			return EINVAL;
		if (at[0] == 0xc2U && at[1] >= 0x80U && at[1] <= 0x9fU)
			return EINVAL;

		/* The blanks. */
		if (*at == ' ')
			continue;
		if (at[0] == 0xc2U && at[1] == 0xa0U) {
			at++;
			continue;
		}
		if (at[0] == 0xe3U && at[1] == 0x80U && at[2] == 0x80U) {
			at += 2;
			continue;
		}
		blank = 0;
	}

	/* Nothing to read. */
	if (blank)
		return EINVAL;

	/* Succeeded: a name. */
	return 0;
}

/* Makes room for one more removal: 0 or ENOMEM. */
static int
library_unlinked_room(void)
{
	struct library_unlinked *grown;
	size_t room;

	/* There is room. */
	if (unlinked_count < unlinked_room)
		return 0;

	/* Twice as much. */
	room = unlinked_room * 2U;
	if (room == 0U)
		room = 16U;
	grown = realloc(unlinked, room * sizeof(grown[0]));
	if (grown == NULL)
		return ENOMEM;
	unlinked = grown;
	unlinked_room = room;

	/* Succeeded: one more row fits. */
	return 0;
}

/* Notes a removal; the room was made. */
static void
library_unlinked_add(
	const char *album,
	const char *photo)
{
	struct library_unlinked *row;

	/* The row, not sent yet. */
	row = &unlinked[unlinked_count];
	(void)snprintf(row->album, sizeof(row->album), "%s", album);
	(void)snprintf(row->photo, sizeof(row->photo), "%s", photo);
	row->sending = 0;
	unlinked_count++;
}

/* Copies a string (NULL when there is no room). */
static char *
library_copy(
	const char *text)
{
	size_t length;
	char *copy;

	/* The bytes and the NUL. */
	length = strlen(text) + 1U;
	copy = malloc(length);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	return copy;
}
