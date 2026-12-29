/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The storage areas of Web Storage: the window's host callbacks behind
 * sessionStorage and localStorage.
 *
 * An area belongs to an origin: an http or https page's origin, one for
 * every file: page, and one for the pages without either (about:blank),
 * which is never saved.  A session area belongs to the page's view (its
 * top-level browsing context, page_set_session_areas), whose pages and
 * their frames see it and another view's do not, and lasts as long as the
 * view; a local area belongs to the page's instance (storage/instance.h),
 * which its views share.  The pages of the instance's views and their
 * frames of other agents use both from threads of their own, one at a time
 * under the instance's storage lock (each call of the table holds it).  A
 * local area is read from the instance's storage backend the first time it
 * is used and written back (behind, through the instance's storage queue)
 * after each change.  Its
 * record (BROWSER_STORAGE_LOCAL, storage/records.h) is kept under the key
 * of the origin's bytes; the record holds the origin, so that a record of
 * another origin under the same key (a hash collision of a long origin)
 * is passed over for the next collision number.  A record of the earlier
 * format, which does not hold its origin, is read under the key of a short
 * origin (its old file name) and written again in the new format at the
 * next change.  An instance without a backend keeps its local areas in
 * memory only, as does an area whose record could not be written.  The
 * items are kept in the order of their keys' code units, which key(n)
 * reports.  An origin's area holds at most STORAGE_QUOTA_BYTES of keys
 * and values counted as UTF-16.
 */

#include "page/page.h"
#include "base/os-time.h"
#include "net/net.h"
#include "storage/instance.h"
#include "storage/queue.h"
#include "storage/records.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most an origin's area holds: its keys' and values' UTF-16, in bytes (5 MiB, as other browsers). */
#define STORAGE_QUOTA_BYTES	(5UL * 1024UL * 1024UL)

/* The most collision numbers tried for the key of a local area's record. */
#define STORAGE_COLLISIONS	16U

/* Minimum interval between retries when reading an unread localStorage record before saving (5 s). */
#define STORAGE_RETRY_NS	UINT64_C(5000000000)

/*
 * One item: its key and its value, UTF-16 in memory of its own.
 */
struct storage_item {
	uint16_t *key;
	size_t key_length;
	uint16_t *value;
	size_t value_length;
};

/*
 * One origin's storage area of an instance: the origin, which area it is
 * (BIND_STORAGE_*), whether it is saved (a local area of a web or file:
 * page whose record has a key), whether its existing disk record is still
 * unread, whether unsaved in-memory mutations are waiting to be written
 * (dirty), the instance's queue it is saved through and the key of its
 * record, its items in the order of their keys, and the bytes they take.
 * It lives as long as its instance (page_storage_release).
 */
struct storage_area {
	char *origin;
	int area;
	int saved;
	int unread;
	int dirty;
	unsigned collision;
	uint64_t retry_ns;
	int read_error;
	struct wb_storage_queue *queue;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	struct wb_vector items;
	size_t bytes;
};

static int storage_length(void *context, const struct bind_origin *origin, int area, size_t *count);
static int storage_key(void *context, const struct bind_origin *origin, int area, size_t index, struct wb_units *key, int *found);
static int storage_get(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, struct wb_units *value, int *found);
static int storage_set(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, const uint16_t *value, size_t value_length);
static int storage_remove(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length);
static int storage_clear(void *context, const struct bind_origin *origin, int area);
static int storage_call_length(void *context, const struct bind_origin *origin, int area, size_t *count);
static int storage_call_key(void *context, const struct bind_origin *origin, int area, size_t index, struct wb_units *key, int *found);
static int storage_call_get(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, struct wb_units *value, int *found);
static int storage_call_set(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, const uint16_t *value, size_t value_length);
static int storage_call_remove(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length);
static int storage_call_clear(void *context, const struct bind_origin *origin, int area);
static struct wb_mutex *storage_lock(void *context);
static int storage_area_of(struct page *page, const struct bind_origin *from, int area, struct storage_area **found);
static int storage_origin(const struct bind_origin *from, char **origin, int *saved);
static int storage_find(const struct storage_area *area, const uint16_t *key, size_t key_length, size_t *index);
static int storage_compare(const uint16_t *left, size_t left_length, const uint16_t *right, size_t right_length);
static int storage_insert(struct storage_area *area, size_t index, const uint16_t *key, size_t key_length, const uint16_t *value, size_t value_length);
static void storage_remove_at(struct storage_area *area, size_t index);
static void storage_empty(struct storage_area *area);
static uint16_t *storage_copy_units(const uint16_t *units, size_t length);
static void storage_load(struct storage_area *area);
static int storage_retry_load(struct storage_area *area, int force, int record_error);
static int storage_load_item(void *context, const uint16_t *key, size_t key_length, const uint16_t *value, size_t value_length);
static void storage_save(struct storage_area *area);
static void storage_save_area(struct storage_area *area, int force_retry);

/*
 * The callbacks of the window's host for Web Storage, each under the
 * instance's storage lock.  The table is constant for the life of the
 * program.
 */
static const struct bind_storage_calls storage_calls = {
	storage_call_length,
	storage_call_key,
	storage_call_get,
	storage_call_set,
	storage_call_remove,
	storage_call_clear
};

/*
 * Reports the window's host callbacks for Web Storage (the page is their
 * context).
 */
const struct bind_storage_calls *
page_storage_calls(void)
{
	/* The table. */
	return &storage_calls;
}

/*
 * Flushes localStorage areas that have unsaved in-memory changes before the
 * instance's storage queue closes.
 *
 * Each dirty local area (one the queue refused, or whose disk record was
 * still unread) is tried once.  An unread area reads its record without the
 * five-second throttle, merges disk keys missing from memory, and queues the
 * combined record; if reading still fails the area is left unwritten.
 */
void
page_storage_flush(
	struct browser_instance *instance)
{
	struct storage_area **list;
	size_t index;

	/* Ignores a missing instance. */
	if (instance == NULL)
		return;

	/* Retries each dirty local area once under the storage lock. */
	wb_mutex_lock(&instance->storage_lock);

	list = instance->storage_areas.items;
	for (index = 0; index < instance->storage_areas.count; index++) {
		if (list[index]->saved == 0)
			continue;
		if (list[index]->dirty == 0)
			continue;
		storage_save_area(list[index], 1);
	}

	wb_mutex_unlock(&instance->storage_lock);
}

/*
 * Frees the Web Storage areas of an instance or a view (a vector of
 * struct storage_area pointers), leaving the vector empty.  Their records
 * stay in the storage.
 */
void
page_storage_release(
	struct wb_vector *areas)
{
	struct storage_area **list;
	size_t index;

	/* Each area's items, origin and memory. */
	list = areas->items;
	for (index = 0; index < areas->count; index++) {
		storage_empty(list[index]);
		wb_vector_release(&list[index]->items);
		free(list[index]->origin);
		free(list[index]);
	}

	/* The vector holds none. */
	wb_vector_clear(areas);
}

/*
 * Copies the sessionStorage areas of a view into the (empty) areas of
 * another view of the instance: the area of one origin, or all of them when
 * origin is NULL.  A copy is deep and unsaved (a session area never is); the
 * two views share nothing afterwards.  Takes the instance's storage lock.
 * Returns 0 or ENOMEM (the areas copied before stay in the table).
 */
int
page_storage_copy_session(
	struct browser_instance *instance,
	const struct wb_vector *from,
	const char *origin,
	struct wb_vector *to)
{
	struct storage_area *const *list;
	struct storage_area *made;
	const struct storage_item *items;
	size_t index;
	size_t item;
	int error;

	/* The areas, under the lock the pages' calls hold. */
	error = 0;
	wb_mutex_lock(&instance->storage_lock);

	list = from->items;
	for (index = 0; index < from->count && error == 0; index++) {
		if (list[index]->area != BIND_STORAGE_SESSION)
			continue;
		if (origin != NULL && strcmp(list[index]->origin, origin) != 0)
			continue;

		/* A new area of the origin, with the items in their order. */
		made = calloc(1, sizeof(*made));
		if (made == NULL) {
			error = ENOMEM;
			break;
		}
		made->origin = strdup(list[index]->origin);
		made->area = BIND_STORAGE_SESSION;
		made->queue = instance->queue;
		wb_vector_init(&made->items, sizeof(struct storage_item));
		if (made->origin != NULL)
			error = wb_vector_push(to, &made);
		else
			error = ENOMEM;
		if (error != 0) {
			free(made->origin);
			wb_vector_release(&made->items);
			free(made);
			error = ENOMEM;
			break;
		}
		items = list[index]->items.items;
		for (item = 0; item < list[index]->items.count && error == 0; item++)
			error = storage_insert(made, made->items.count, items[item].key, items[item].key_length, items[item].value, items[item].value_length);
		made->bytes = list[index]->bytes;
	}

	wb_mutex_unlock(&instance->storage_lock);
	return error;
}

/*
 * Gives a page the sessionStorage areas of its view (a vector of
 * struct storage_area pointers that outlives the page); a page without
 * them keeps its session areas in its instance.
 */
void
page_set_session_areas(
	struct page *page,
	struct wb_vector *areas)
{
	/* The areas the page's sessionStorage is found in from now on. */
	page->session_areas = areas;
}

/*
 * Finds the instance's storage lock of a page and takes it (NULL when the
 * page has no instance for lack of memory).
 */
static struct wb_mutex *
storage_lock(
	void *context)
{
	struct browser_instance *instance;

	/* The page's instance. */
	instance = page_instance(context);
	if (instance == NULL)
		return NULL;

	/* Succeeded: its lock, held. */
	wb_mutex_lock(&instance->storage_lock);
	return &instance->storage_lock;
}

/* Reports how many items an area has, under the instance's storage lock. */
static int
storage_call_length(
	void *context,
	const struct bind_origin *origin,
	int area,
	size_t *count)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_length(context, origin, area, count);
	wb_mutex_unlock(lock);
	return error;
}

/* Reports the key at a place of an area, under the instance's storage lock. */
static int
storage_call_key(
	void *context,
	const struct bind_origin *origin,
	int area,
	size_t index,
	struct wb_units *key,
	int *found)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_key(context, origin, area, index, key, found);
	wb_mutex_unlock(lock);
	return error;
}

/* Reports a key's value in an area, under the instance's storage lock. */
static int
storage_call_get(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length,
	struct wb_units *value,
	int *found)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_get(context, origin, area, key, key_length, value, found);
	wb_mutex_unlock(lock);
	return error;
}

/* Sets a key's value in an area, under the instance's storage lock. */
static int
storage_call_set(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length,
	const uint16_t *value,
	size_t value_length)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_set(context, origin, area, key, key_length, value, value_length);
	wb_mutex_unlock(lock);
	return error;
}

/* Removes a key from an area, under the instance's storage lock. */
static int
storage_call_remove(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_remove(context, origin, area, key, key_length);
	wb_mutex_unlock(lock);
	return error;
}

/* Removes every item of an area, under the instance's storage lock. */
static int
storage_call_clear(
	void *context,
	const struct bind_origin *origin,
	int area)
{
	struct wb_mutex *lock;
	int error;

	/* The call, the lock held. */
	lock = storage_lock(context);
	if (lock == NULL)
		return ENOMEM;
	error = storage_clear(context, origin, area);
	wb_mutex_unlock(lock);
	return error;
}

/* Reports how many items an area of the document's origin has. */
static int
storage_length(
	void *context,
	const struct bind_origin *origin,
	int area,
	size_t *count)
{
	struct storage_area *found;
	int error;

	/* The area. */
	error = storage_area_of(context, origin, area, &found);
	if (error != 0)
		return error;

	/* Succeeded: its count. */
	*count = found->items.count;
	return 0;
}

/* Reports the key at a place of an area, in the order of the keys. */
static int
storage_key(
	void *context,
	const struct bind_origin *origin,
	int area,
	size_t index,
	struct wb_units *key,
	int *found)
{
	struct storage_area *storage;
	struct storage_item *item;
	int error;

	/* The area. */
	*found = 0;
	error = storage_area_of(context, origin, area, &storage);
	if (error != 0)
		return error;

	/* A place past the last item has no key. */
	if (index >= storage->items.count)
		return 0;

	/* Succeeded: the key. */
	item = wb_vector_at(&storage->items, index);
	error = wb_units_append(key, item->key, item->key_length);
	if (error != 0)
		return error;
	*found = 1;
	return 0;
}

/* Reports a key's value in an area. */
static int
storage_get(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length,
	struct wb_units *value,
	int *found)
{
	struct storage_area *storage;
	struct storage_item *item;
	size_t index;
	int present;
	int error;

	/* The area. */
	*found = 0;
	error = storage_area_of(context, origin, area, &storage);
	if (error != 0)
		return error;

	/* A key not there has no value. */
	present = storage_find(storage, key, key_length, &index);
	if (!present)
		return 0;

	/* Succeeded: the value. */
	item = wb_vector_at(&storage->items, index);
	error = wb_units_append(value, item->value, item->value_length);
	if (error != 0)
		return error;
	*found = 1;
	return 0;
}

/*
 * Sets a key's value in an area, within the origin's quota (ENOSPC past
 * it), and saves a local area.
 */
static int
storage_set(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length,
	const uint16_t *value,
	size_t value_length)
{
	struct storage_area *storage;
	struct storage_item *item;
	uint16_t *copy;
	size_t index;
	size_t bytes;
	int present;
	int error;

	/* The area and where the key is, or goes. */
	error = storage_area_of(context, origin, area, &storage);
	if (error != 0)
		return error;
	present = storage_find(storage, key, key_length, &index);

	/* The bytes the area would take with the item. */
	bytes = storage->bytes + (key_length + value_length) * 2U;
	if (present) {
		item = wb_vector_at(&storage->items, index);
		bytes -= (item->key_length + item->value_length) * 2U;
	}

	/* An item that would take the area past its quota is refused. */
	if (bytes > STORAGE_QUOTA_BYTES)
		return ENOSPC;

	/* A new key is inserted in its place. */
	if (!present) {
		error = storage_insert(storage, index, key, key_length, value, value_length);
		if (error != 0)
			return error;
	} else {
		/* A key there takes the new value. */
		copy = storage_copy_units(value, value_length);
		if (copy == NULL)
			return ENOMEM;
		item = wb_vector_at(&storage->items, index);
		free(item->value);
		item->value = copy;
		item->value_length = value_length;
	}

	/* The area's bytes with the item. */
	storage->bytes = bytes;

	/* Succeeded: the item is set, and a local area saved. */
	if (storage->saved)
		storage_save(storage);
	return 0;
}

/* Removes a key from an area, and saves a local area. */
static int
storage_remove(
	void *context,
	const struct bind_origin *origin,
	int area,
	const uint16_t *key,
	size_t key_length)
{
	struct storage_area *storage;
	size_t index;
	int present;
	int error;

	/* The area. */
	error = storage_area_of(context, origin, area, &storage);
	if (error != 0)
		return error;

	/* A key not there changes nothing. */
	present = storage_find(storage, key, key_length, &index);
	if (!present)
		return 0;

	/* Succeeded: the item goes, and a local area is saved. */
	storage_remove_at(storage, index);
	if (storage->saved)
		storage_save(storage);
	return 0;
}

/* Removes every item of an area, and saves a local area. */
static int
storage_clear(
	void *context,
	const struct bind_origin *origin,
	int area)
{
	struct storage_area *storage;
	int error;

	/* The area. */
	error = storage_area_of(context, origin, area, &storage);
	if (error != 0)
		return error;

	/* An empty area stays as it is. */
	if (storage->items.count == 0)
		return 0;

	/* Each item. */
	storage_empty(storage);

	/* Succeeded: the area is empty, and a local area saved. */
	if (storage->saved)
		storage_save(storage);
	return 0;
}

/*
 * Finds the area of a kind for an origin (NULL: the page's), a session
 * area in the page's view and a local one in its instance, made (and a
 * local area read from the instance's storage) the first time.
 */
static int
storage_area_of(
	struct page *page,
	const struct bind_origin *from,
	int area,
	struct storage_area **found)
{
	struct browser_instance *instance;
	struct storage_area **areas;
	struct storage_area *made;
	struct wb_vector *list;
	char *origin;
	size_t index;
	int saved;
	int same;
	int ready;
	int error;

	/* The instance whose areas the page sees. */
	instance = page_instance(page);
	if (instance == NULL)
		return ENOMEM;

	/* The origin. */
	error = storage_origin(from != NULL ? from : &page->origin, &origin, &saved);
	if (error != 0)
		return error;

	/* The areas of its kind: a session area is the view's. */
	list = &instance->storage_areas;
	if (area == BIND_STORAGE_SESSION && page->session_areas != NULL)
		list = page->session_areas;

	/* An area of the origin made before. */
	areas = list->items;
	for (index = 0; index < list->count; index++) {
		if (areas[index]->area != area)
			continue;
		same = strcmp(areas[index]->origin, origin);
		if (same == 0) {
			free(origin);

			/* Retries reading an unread local area at most once every five seconds and writes pending changes if readable. */
			if (areas[index]->saved != 0 && areas[index]->unread != 0) {
				ready = storage_retry_load(areas[index], 0, 0);
				if (ready != 0 && areas[index]->dirty != 0)
					storage_save_area(areas[index], 0);
			}

			*found = areas[index];
			return 0;
		}
	}

	/* A new one, which keeps the origin. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		free(origin);
		return ENOMEM;
	}

	/* Its origin and kind; only a local area of a web or file: page is saved. */
	made->origin = origin;
	made->area = area;
	made->saved = 0;
	if (area == BIND_STORAGE_LOCAL)
		made->saved = saved;
	made->queue = instance->queue;
	wb_vector_init(&made->items, sizeof(struct storage_item));

	/* In the table of its kind. */
	error = wb_vector_push(list, &made);
	if (error != 0) {
		free(made->origin);
		free(made);
		return ENOMEM;
	}

	/* A local area has what the storage kept; a record that cannot be read is an empty area. */
	if (made->saved)
		storage_load(made);

	/* Succeeded: the area. */
	*found = made;
	return 0;
}

/*
 * Finds the name an origin's storage belongs to (an allocated string):
 * a tuple origin's text, "file://" for the file profile, and the
 * empty string for any other (an opaque origin has none; the window's
 * script is refused before it gets here); saved says whether
 * its local area is kept in a file.
 */
static int
storage_origin(
	const struct bind_origin *from,
	char **origin,
	int *saved)
{
	const char *text;

	/* The origin of a document, fixed when it was made. */
	*saved = 0;
	text = "";
	if (from->kind == BIND_ORIGIN_TUPLE) {
		text = from->text;
		*saved = 1;
	} else if (from->kind == BIND_ORIGIN_FILE) {
		text = "file://";
		*saved = 1;
	}

	/* The origin's own copy. */
	*origin = strdup(text);
	if (*origin == NULL)
		return ENOMEM;

	/* Succeeded: the origin. */
	return 0;
}

/*
 * Finds a key in an area's items (in the order of their keys): reports
 * whether it is there, and its place or the place it would go.
 */
static int
storage_find(
	const struct storage_area *area,
	const uint16_t *key,
	size_t key_length,
	size_t *index)
{
	const struct storage_item *items;
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* A binary search of the keys. */
	items = area->items.items;
	low = 0;
	high = area->items.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = storage_compare(items[middle].key, items[middle].key_length, key, key_length);
		if (order == 0) {
			*index = middle;
			return 1;
		}

		/* The half the key is in. */
		if (order < 0) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Succeeded: it is not there, and would go at low. */
	*index = low;
	return 0;
}

/* Orders two keys by their code units, a shorter one first when it is the other's start. */
static int
storage_compare(
	const uint16_t *left,
	size_t left_length,
	const uint16_t *right,
	size_t right_length)
{
	size_t index;

	/* The first unit that differs. */
	for (index = 0; index < left_length && index < right_length; index++) {
		if (left[index] < right[index])
			return -1;
		if (left[index] > right[index])
			return 1;
	}

	/* The shorter one first. */
	if (left_length < right_length)
		return -1;
	if (left_length > right_length)
		return 1;

	/* Succeeded: they are the same. */
	return 0;
}

/* Inserts an item at a place of an area's items. */
static int
storage_insert(
	struct storage_area *area,
	size_t index,
	const uint16_t *key,
	size_t key_length,
	const uint16_t *value,
	size_t value_length)
{
	struct storage_item item;
	struct storage_item *items;
	int error;

	/* The item's own copies. */
	memset(&item, 0, sizeof(item));
	item.key = storage_copy_units(key, key_length);
	if (item.key == NULL)
		return ENOMEM;
	item.value = storage_copy_units(value, value_length);
	if (item.value == NULL) {
		free(item.key);
		return ENOMEM;
	}

	/* Their lengths. */
	item.key_length = key_length;
	item.value_length = value_length;

	/* A place at the end, then the later items moved up to make room at index. */
	error = wb_vector_push(&area->items, &item);
	if (error != 0) {
		free(item.key);
		free(item.value);
		return ENOMEM;
	}

	/* The item at index, the later ones one place up. */
	items = area->items.items;
	memmove(&items[index + 1U], &items[index], (area->items.count - 1U - index) * sizeof(*items));
	items[index] = item;

	/* Succeeded: the item is in its place. */
	return 0;
}

/* Removes the item at a place of an area's items, and the bytes it took. */
static void
storage_remove_at(
	struct storage_area *area,
	size_t index)
{
	struct storage_item *items;

	/* The item's memory and bytes. */
	items = area->items.items;
	area->bytes -= (items[index].key_length + items[index].value_length) * 2U;
	free(items[index].key);
	free(items[index].value);

	/* The later items move down. */
	memmove(&items[index], &items[index + 1U], (area->items.count - 1U - index) * sizeof(*items));
	area->items.count--;
}

/* Returns an allocated copy of UTF-16 units (one unit when there are none), or NULL without memory. */
static uint16_t *
storage_copy_units(
	const uint16_t *units,
	size_t length)
{
	uint16_t *copy;

	/* Room for them, never nothing. */
	copy = malloc((length + 1U) * sizeof(*copy));
	if (copy == NULL)
		return NULL;

	/* Succeeded: the copy. */
	if (length > 0)
		memcpy(copy, units, length * sizeof(*copy));
	return copy;
}

/* Removes every item of an area and the bytes they took. */
static void
storage_empty(
	struct storage_area *area)
{
	/* Each item, from the last. */
	while (area->items.count > 0)
		storage_remove_at(area, area->items.count - 1U);
}

/*
 * Reads a local area's items from the instance's storage, and finds the
 * key its record is kept under: the first collision number whose record
 * is missing, or is this origin's.  A read failure is retried once at
 * once; if it still fails the record is left intact and the area is marked
 * unread (starting empty in memory without advancing the collision number)
 * so later saves will not overwrite the disk until the record can be read.
 * A record that does not decode is removed.  An area for which no key is
 * left, or that cannot be read for lack of memory, is not saved.
 */
static void
storage_load(
	struct storage_area *area)
{
	struct wb_buffer bytes;
	const unsigned char *origin;
	size_t origin_length;
	size_t length;
	unsigned collision;
	int found;
	int differs;
	int error;

	/* Each collision number until a key is this origin's. */
	length = strlen(area->origin);
	wb_buffer_init(&bytes);
	for (collision = 0; collision < STORAGE_COLLISIONS; collision++) {
		/* The key of this try. */
		error = wb_storage_key_text(area->origin, length, collision, area->key);
		if (error != 0)
			break;

		/* The record under it; a non-ENOMEM failure is retried once immediately. */
		wb_buffer_clear(&bytes);
		found = 0;
		error = wb_storage_queue_read(area->queue, BROWSER_STORAGE_LOCAL, area->key, &bytes, &found);
		if (error != 0 && error != ENOMEM) {
			wb_buffer_clear(&bytes);
			found = 0;
			error = wb_storage_queue_read(area->queue, BROWSER_STORAGE_LOCAL, area->key, &bytes, &found);
		}
		if (error == ENOMEM)
			break;

		/* A record that still cannot be read is kept intact; mark the area unread and stay at this collision. */
		if (error != 0) {
			area->unread = 1;
			area->collision = collision;
			area->read_error = error;
			area->retry_ns = wb_os_monotonic_ns() + STORAGE_RETRY_NS;
			wb_buffer_release(&bytes);
			return;
		}

		/* No record: the key is free, and the area empty. */
		if (!found) {
			wb_buffer_release(&bytes);
			return;
		}

		/* The record's items into the area. */
		origin = NULL;
		origin_length = 0;
		error = wb_storage_local_decode(bytes.data, bytes.length, &origin, &origin_length, storage_load_item, area);
		if (error == ENOMEM) {
			storage_empty(area);
			break;
		}

		/* A record that does not decode is removed, and its key taken. */
		if (error != 0) {
			storage_empty(area);
			(void)wb_storage_queue_remove(area->queue, BROWSER_STORAGE_LOCAL, area->key);
			wb_buffer_release(&bytes);
			return;
		}

		/* A record of this origin. */
		differs = 1;
		if (origin != NULL && origin_length == length)
			differs = memcmp(origin, area->origin, length);
		if (differs == 0) {
			wb_buffer_release(&bytes);
			return;
		}

		/*
		 * A record of the earlier format holds no origin: it is this
		 * origin's under the key its old file was named by (a short
		 * origin's bytes in hexadecimal).
		 */
		if (origin == NULL && collision == 0 && strlen(area->key) == length * 2U) {
			wb_buffer_release(&bytes);
			return;
		}

		/* Another origin's record: its items go, and the next key is tried. */
		storage_empty(area);
	}

	/* No key: the area lives in memory only. */
	wb_buffer_release(&bytes);
	area->saved = 0;
	area->key[0] = '\0';
}

/*
 * Retries reading an unread local area (at most once every 5 s unless force
 * is nonzero).  When the disk record becomes readable, merges keys missing
 * from memory into area and returns 1 so the caller can write; otherwise
 * records the error in the queue (when record_error is nonzero) and returns
 * 0 without writing.
 */
static int
storage_retry_load(
	struct storage_area *area,
	int force,
	int record_error)
{
	struct storage_area loaded;
	struct storage_item *items;
	struct wb_buffer bytes;
	const unsigned char *origin;
	size_t origin_length;
	size_t length;
	size_t key_length;
	size_t index;
	uint64_t now;
	unsigned collision;
	int found;
	int differs;
	int error;

	/* Throttles retry reads unless forced on close, so repeated script access does not stall on an unreadable file. */
	if (force == 0) {
		now = wb_os_monotonic_ns();
		if (now < area->retry_ns) {
			if (record_error != 0)
				wb_storage_queue_record_error(area->queue, area->read_error);
			return 0;
		}
	}

	/* Resumes probing from the collision number where the initial read failed. */
	length = strlen(area->origin);
	wb_buffer_init(&bytes);
	for (collision = area->collision; collision < STORAGE_COLLISIONS; collision++) {
		/* The key of this collision try. */
		error = wb_storage_key_text(area->origin, length, collision, area->key);
		if (error != 0)
			break;

		/* Attempts to read the record at this collision number. */
		wb_buffer_clear(&bytes);
		found = 0;
		error = wb_storage_queue_read(area->queue, BROWSER_STORAGE_LOCAL, area->key, &bytes, &found);
		if (error != 0) {
			area->collision = collision;
			area->read_error = error;
			area->retry_ns = wb_os_monotonic_ns() + STORAGE_RETRY_NS;
			if (record_error != 0)
				wb_storage_queue_record_error(area->queue, error);
			wb_buffer_release(&bytes);
			return 0;
		}

		/* Missing record: this key is free and ready to write. */
		if (!found) {
			area->unread = 0;
			area->read_error = 0;
			wb_buffer_release(&bytes);
			return 1;
		}

		/* Decodes into a temporary area first so a corrupt record or hash collision never disturbs memory. */
		memset(&loaded, 0, sizeof(loaded));
		wb_vector_init(&loaded.items, sizeof(struct storage_item));
		origin = NULL;
		origin_length = 0;
		error = wb_storage_local_decode(bytes.data, bytes.length, &origin, &origin_length, storage_load_item, &loaded);
		if (error == ENOMEM) {
			storage_empty(&loaded);
			wb_vector_release(&loaded.items);
			area->collision = collision;
			area->read_error = ENOMEM;
			area->retry_ns = wb_os_monotonic_ns() + STORAGE_RETRY_NS;
			if (record_error != 0)
				wb_storage_queue_record_error(area->queue, ENOMEM);
			wb_buffer_release(&bytes);
			return 0;
		}

		/* A record that does not decode is removed, and the caller writes the current items. */
		if (error != 0) {
			storage_empty(&loaded);
			wb_vector_release(&loaded.items);
			(void)wb_storage_queue_remove(area->queue, BROWSER_STORAGE_LOCAL, area->key);
			area->unread = 0;
			area->read_error = 0;
			wb_buffer_release(&bytes);
			return 1;
		}

		/* Checks whether the decoded record belongs to this origin (or is the v1 format for it). */
		differs = 1;
		if (origin != NULL && origin_length == length)
			differs = memcmp(origin, area->origin, length);
		key_length = strlen(area->key);
		if (differs != 0 && !(origin == NULL && collision == 0 && key_length == length * 2U)) {
			storage_empty(&loaded);
			wb_vector_release(&loaded.items);
			continue;
		}

		/*
		 * Adds disk keys absent from memory (storage_load_item skips keys already set);
		 * items removed by the page while the record was unreadable reappear.
		 */
		items = loaded.items.items;
		error = 0;
		for (index = 0; index < loaded.items.count; index++) {
			error = storage_load_item(area,
						  items[index].key,
						  items[index].key_length,
						  items[index].value,
						  items[index].value_length);
			if (error != 0)
				break;
		}
		storage_empty(&loaded);
		wb_vector_release(&loaded.items);
		wb_buffer_release(&bytes);

		/* Keeps the area unread if merging ran out of memory. */
		if (error != 0) {
			area->collision = collision;
			area->read_error = error;
			area->retry_ns = wb_os_monotonic_ns() + STORAGE_RETRY_NS;
			if (record_error != 0)
				wb_storage_queue_record_error(area->queue, error);
			return 0;
		}

		/* Succeeded: memory now holds the merged state and may be written to disk. */
		area->unread = 0;
		area->read_error = 0;
		return 1;
	}

	/* No collision key is available for this origin: keep it in memory only. */
	wb_buffer_release(&bytes);
	area->saved = 0;
	area->unread = 0;
	area->dirty = 0;
	area->key[0] = '\0';
	return 0;
}

/* Puts an item read from a record into an area (a key given twice keeps the first); wb_storage_local_each. */
static int
storage_load_item(
	void *context,
	const uint16_t *key,
	size_t key_length,
	const uint16_t *value,
	size_t value_length)
{
	struct storage_area *area;
	size_t place;
	int present;
	int error;

	/* A key already read. */
	area = context;
	present = storage_find(area, key, key_length, &place);
	if (present)
		return 0;

	/* The item in its place, and the bytes it takes. */
	error = storage_insert(area, place, key, key_length, value, value_length);
	if (error != 0)
		return error;
	area->bytes += (key_length + value_length) * 2U;

	/* Succeeded: the item is in the area. */
	return 0;
}

/* Queues the write of a local area's record, respecting the five-second read retry interval. */
static void
storage_save(
	struct storage_area *area)
{
	/* Saves through the shared helper with normal retry throttling. */
	storage_save_area(area, 0);
}

/*
 * Queues the write of a local area's record (the origin and the items).
 * An area whose existing disk record could not yet be read retries reading
 * first (ignoring the five-second throttle when force_retry is nonzero) and
 * marks itself dirty without writing while unreadable.
 */
static void
storage_save_area(
	struct storage_area *area,
	int force_retry)
{
	const struct storage_item *items;
	struct wb_storage_local_item *record;
	struct wb_buffer out;
	size_t index;
	int ready;
	int error;

	/* Refuses to overwrite a disk record that has not been read yet, marking unsaved changes for a later save or close. */
	if (area->unread != 0) {
		ready = storage_retry_load(area, force_retry, 1);
		if (ready == 0) {
			if (area->saved != 0)
				area->dirty = 1;
			return;
		}
	}

	/* The items as the record takes them. */
	record = NULL;
	if (area->items.count > 0) {
		record = calloc(area->items.count, sizeof(*record));
		if (record == NULL) {
			area->dirty = 1;
			wb_storage_queue_record_error(area->queue, ENOMEM);
			return;
		}
	}
	items = area->items.items;
	for (index = 0; index < area->items.count; index++) {
		record[index].key = items[index].key;
		record[index].key_length = items[index].key_length;
		record[index].value = items[index].value;
		record[index].value_length = items[index].value_length;
	}

	/* The record's bytes. */
	wb_buffer_init(&out);
	error = wb_storage_local_encode(area->origin, strlen(area->origin), record, area->items.count, &out);
	free(record);

	/* Queued for the storage thread, which writes it behind; clears dirty once queued. */
	if (error == 0) {
		error = wb_storage_queue_write(area->queue, BROWSER_STORAGE_LOCAL, area->key, out.data, out.length);
		if (error == 0) {
			area->dirty = 0;
		} else {
			area->dirty = 1;
		}
	} else {
		area->dirty = 1;
		wb_storage_queue_record_error(area->queue, error);
	}
	wb_buffer_release(&out);
}
