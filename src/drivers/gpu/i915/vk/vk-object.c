/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Vulkan object table (see vk-object.h).
 *
 * The table is a growable flat array with a hash index of its entries by
 * session, kind and identity: a browser keeps thousands of objects and
 * looks one up for every descriptor it writes and every object it binds,
 * so a lookup, an insert and a removal do not scan the array (walks of a
 * kind still do).  It belongs to the executor of one device and holds the
 * objects of all its sessions; each entry is keyed by the session that
 * created it too, because every process numbers its objects from the same
 * start.
 */

#include "vk-object.h"
#include <drivers/kapi/kcrt.h>

#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>

#include <uapi/errno.h>
#include <stddef.h>

static int i915_object_insert_unlocked(struct i915_render_session *session, enum i915_vk_object_kind kind, i915_vk_handle handle, void *object);
static void *i915_object_lookup_unlocked(struct i915_render_session *session, enum i915_vk_object_kind kind, i915_vk_handle handle);
static void i915_object_remove_unlocked(struct i915_render_session *session, enum i915_vk_object_kind kind, i915_vk_handle handle);
static void *i915_object_take_unlocked(struct i915_render_session *session, enum i915_vk_object_kind kind, int (*match)(void *object, void *argument), void *argument);
static void i915_object_forget_unlocked(struct i915_render_session *session);
static unsigned i915_object_bucket(const struct i915_object_table *table, const struct i915_render_session *session, enum i915_vk_object_kind kind, i915_vk_handle handle);
static unsigned i915_object_find_unlocked(const struct i915_object_table *table, const struct i915_render_session *session, enum i915_vk_object_kind kind, i915_vk_handle handle);
static void i915_object_link_unlocked(struct i915_object_table *table, unsigned index);
static unsigned *i915_object_link_of(struct i915_object_table *table, unsigned index);
static void i915_object_remove_at_unlocked(struct i915_object_table *table, unsigned index);
static int i915_object_grow_unlocked(struct i915_object_table *table);
static void i915_object_reindex_unlocked(struct i915_object_table *table);

/* What a find reports when no entry has the key. */
#define I915_OBJECT_NONE	0xffffffffU

/*
 * One live Vulkan object under its wire identity.
 *
 * It is a slot of the table's array and lives from the object's creation
 * to its destruction.
 */
struct i915_object_entry {
	/* The session that created the object; a lookup from another session does not find it. */
	struct i915_render_session *owner;

	/* The kind the object was created as; a lookup of another kind does not find it. */
	enum i915_vk_object_kind kind;

	/* The identity libvulkan gave the object. */
	i915_vk_handle handle;

	/* The object, owned by the part that created it. */
	void *object;

	/* The next entry of its bucket of the hash index, plus one; 0 ends the chain. */
	unsigned hash_next;
};

/*
 * The object table of one executor.
 *
 * It is created at attach and released at detach; only the index storage
 * belongs to it.
 */
struct i915_object_table {
	/*
	 * Serializes every use of the entries: the sessions of the table's
	 * device run their command streams at once on different CPUs, and an
	 * insert that grows the array or fills a slot races a removal that
	 * moves the last entry, losing an object.
	 */
	struct mutex lock;

	/* The entries; NULL until the first insert. */
	struct i915_object_entry *entries;

	/* How many entries are live and how many fit. */
	unsigned count;
	unsigned capacity;

	/*
	 * The hash index: one chain per bucket of the entries whose key
	 * hashes there, each head the first entry's index plus one (0 for an
	 * empty bucket); as many buckets as the array has room for entries,
	 * a power of two.  NULL until the first insert.
	 */
	unsigned *buckets;
};

/*
 * Creates the empty object table of an executor.
 */
int
drv_i915_object_table_create(
	struct i915_object_table **out)
{
	struct i915_object_table *table;
	int error;

	/* The caller receives nothing on failure. */
	*out = NULL;

	/* Allocates the table. */
	table = kern_calloc(1U, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* The lock its sessions take around each use. */
	error = mutex_init(&table->lock, LOCK_RANK_DEVICE, "i915 vk objects");
	if (error != 0) {
		kern_free(table);
		return error;
	}

	/* An empty table owns no storage until the first insert. */
	table->entries = NULL;
	table->count = 0U;
	table->capacity = 0U;
	table->buckets = NULL;

	/* Succeeded: the executor can register objects. */
	*out = table;
	return 0;
}

/*
 * Releases the object table.
 *
 * The objects themselves are freed by the parts that created them.
 */
void
drv_i915_object_table_destroy(
	struct i915_object_table *table)
{
	/* A table never created is nothing to release. */
	if (table == NULL)
		return;

	/* Only the index storage belongs to the table. */
	if (table->entries != NULL)
		kern_free(table->entries);
	kern_free(table->buckets);

	kern_free(table);
}

/*
 * Records a live object under its identity.
 *
 * An identity the session already recorded for the same kind names one
 * object until it is removed: recording that object again changes nothing,
 * and another object is refused (EEXIST), because the first one would be
 * left without a name and nothing would free it.
 *
 * The caller holds the table's lock.
 */
static int
i915_object_insert_unlocked(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle,
	void *object)
{
	struct i915_object_table *table;
	unsigned index;
	int error;

	/* An identity in use keeps the object it names. */
	table = session->vk->objects;
	index = i915_object_find_unlocked(table, session, kind, handle);
	if (index != I915_OBJECT_NONE) {
		if (table->entries[index].object != object)
			return EEXIST;
		return 0;
	}

	/* Grows a full table geometrically, so inserts amortize to constant time. */
	if (table->count == table->capacity) {
		error = i915_object_grow_unlocked(table);
		if (error != 0)
			return error;
	}

	/* Records the new entry in the next free slot and indexes it. */
	index = table->count;
	table->entries[index].owner = session;
	table->entries[index].kind = kind;
	table->entries[index].handle = handle;
	table->entries[index].object = object;
	table->count++;
	i915_object_link_unlocked(table, index);

	/* Succeeded: the identity now resolves to this object. */
	return 0;
}

/*
 * Returns the object the session recorded under an identity of the given
 * kind, or NULL.
 *
 * The caller holds the table's lock.
 */
static void *
i915_object_lookup_unlocked(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	struct i915_object_table *table;
	unsigned index;

	/* Finds the entry of the session, the kind and the identity in the index. */
	table = session->vk->objects;
	index = i915_object_find_unlocked(table, session, kind, handle);
	if (index == I915_OBJECT_NONE)
		return NULL;

	/* Succeeded: the object recorded under it. */
	return table->entries[index].object;
}

/*
 * Drops an identity from the table.
 *
 * The last entry moves into the freed slot, so the order of the entries is
 * not kept.
 *
 * The caller holds the table's lock.
 */
static void
i915_object_remove_unlocked(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	struct i915_object_table *table;
	unsigned index;

	/* Finds the entry and fills its slot with the last one. */
	table = session->vk->objects;
	index = i915_object_find_unlocked(table, session, kind, handle);
	if (index != I915_OBJECT_NONE)
		i915_object_remove_at_unlocked(table, index);
}

/*
 * Takes one object of a kind out of the session's entries and returns it,
 * or NULL when none is left.
 *
 * `match`, when not NULL, picks the objects that may be taken: it is given
 * the object and `argument` and answers nonzero for one to take.  The caller
 * owns the taken object from here on.
 *
 * The caller holds the table's lock.
 */
static void *
i915_object_take_unlocked(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	int (*match)(void *object, void *argument),
	void *argument)
{
	struct i915_object_table *table;
	void *object;
	unsigned index;
	int picked;

	/* Scans the entries for one of the session and the kind that the condition picks. */
	table = session->vk->objects;
	for (index = 0U; index < table->count; index++) {
		if (table->entries[index].owner != session)
			continue;
		if (table->entries[index].kind != kind)
			continue;
		if (match != NULL) {
			picked = match(table->entries[index].object, argument);
			if (picked == 0)
				continue;
		}

		/* The last entry takes the freed slot. */
		object = table->entries[index].object;
		i915_object_remove_at_unlocked(table, index);
		return object;
	}

	/* The session has no such object left. */
	return NULL;
}

/*
 * Drops every identity a closing session recorded.
 *
 * The objects themselves were released before (drv_i915_gfx_objects_release);
 * what is left are tokens, which own nothing.  A later session opened at the
 * same address never finds them.  The caller holds the table's lock.
 */
static void
i915_object_forget_unlocked(
	struct i915_render_session *session)
{
	struct i915_object_table *table;
	unsigned index;

	/* Fills the slot of each of the session's entries with the last one, and looks at the slot again. */
	table = session->vk->objects;
	index = 0U;
	while (index < table->count) {
		if (table->entries[index].owner != session) {
			index++;
			continue;
		}

		/* The last entry takes the freed slot. */
		i915_object_remove_at_unlocked(table, index);
	}
}

/*
 * Records a live object under its identity.
 *
 * An identity the session already recorded for the same kind names one
 * object until it is removed: recording that object again changes nothing,
 * and another object is refused (EEXIST), because the first one would be
 * left without a name and nothing would free it.
 */
int
drv_i915_object_insert(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle,
	void *object)
{
	struct i915_object_table *table;
	int error;

	/* Records the entry. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	error = i915_object_insert_unlocked(session, kind, handle, object);

	mutex_unlock(&table->lock);

	/* Reports whether the identity resolves to the object now. */
	return error;
}

/*
 * Returns the object the session recorded under an identity of the given
 * kind, or NULL.
 */
void *
drv_i915_object_lookup(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	struct i915_object_table *table;
	void *object;

	/* Finds the entry. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	object = i915_object_lookup_unlocked(session, kind, handle);

	mutex_unlock(&table->lock);

	/* The object, or NULL. */
	return object;
}

/*
 * Drops an identity from the table.
 *
 * The last entry moves into the freed slot, so the order of the entries is
 * not kept.
 */
void
drv_i915_object_remove(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	struct i915_object_table *table;

	/* Drops the entry. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	i915_object_remove_unlocked(session, kind, handle);

	mutex_unlock(&table->lock);
}

/*
 * Takes one object of a kind out of the session's entries and returns it,
 * or NULL when none is left.
 *
 * `match`, when not NULL, picks the objects that may be taken: it is given
 * the object and `argument` and answers nonzero for one to take (under the
 * table's lock: it only looks at the object).  The caller owns the taken
 * object from here on.
 */
void *
drv_i915_object_take(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	int (*match)(void *object, void *argument),
	void *argument)
{
	struct i915_object_table *table;
	void *object;

	/* Takes the entry out. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	object = i915_object_take_unlocked(session, kind, match, argument);

	mutex_unlock(&table->lock);

	/* The object, or NULL. */
	return object;
}

/*
 * Visits every object of a kind the session recorded.
 *
 * `visit` is given each object and `argument` under the table's lock: it
 * may change the object (a buffer or an image let go of an
 * allocation being freed), but not the table, and takes no lock of its own.
 */
void
drv_i915_object_each(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	void (*visit)(void *object, void *argument),
	void *argument)
{
	struct i915_object_table *table;
	unsigned index;

	/* Each entry of the session and the kind, under the lock. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	for (index = 0U; index < table->count; index++) {
		if (table->entries[index].owner != session)
			continue;
		if (table->entries[index].kind != kind)
			continue;
		visit(table->entries[index].object, argument);
	}

	mutex_unlock(&table->lock);
}

/*
 * Drops every identity a closing session recorded.
 *
 * The objects themselves were released before (drv_i915_gfx_objects_release);
 * what is left are tokens, which own nothing.
 */
void
drv_i915_object_forget(
	struct i915_render_session *session)
{
	struct i915_object_table *table;

	/* Drops the session's entries. */
	table = session->vk->objects;
	mutex_lock(&table->lock);

	i915_object_forget_unlocked(session);

	mutex_unlock(&table->lock);
}

/* Picks the bucket of the hash index a key falls in; the table has buckets. */
static unsigned
i915_object_bucket(
	const struct i915_object_table *table,
	const struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	uint64_t mixed;

	/* Mixes the three parts of the key and keeps the high bits that the bucket count can hold. */
	mixed = (uint64_t)handle;
	mixed ^= (uint64_t)(uintptr_t)session >> 4;
	mixed ^= (uint64_t)kind << 56;
	mixed *= 0x9e3779b97f4a7c15ULL;
	mixed ^= mixed >> 29;

	/* Succeeded: the bucket. */
	return (unsigned)(mixed & (uint64_t)(table->capacity - 1U));
}

/* Finds the entry of a key: its index, or I915_OBJECT_NONE.  The caller holds the table's lock. */
static unsigned
i915_object_find_unlocked(
	const struct i915_object_table *table,
	const struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	const struct i915_object_entry *entry;
	unsigned link;

	/* An empty table has no index yet. */
	if (table->buckets == NULL)
		return I915_OBJECT_NONE;

	/* Walks the chain of the key's bucket. */
	link = table->buckets[i915_object_bucket(table, session, kind, handle)];
	while (link != 0U) {
		entry = &table->entries[link - 1U];
		if (entry->owner == session && entry->kind == kind && entry->handle == handle)
			return link - 1U;
		link = entry->hash_next;
	}

	/* No entry has the key. */
	return I915_OBJECT_NONE;
}

/* Puts an entry at the head of its bucket's chain.  The caller holds the table's lock. */
static void
i915_object_link_unlocked(
	struct i915_object_table *table,
	unsigned index)
{
	struct i915_object_entry *entry;
	unsigned bucket;

	/* The entry leads its bucket's chain. */
	entry = &table->entries[index];
	bucket = i915_object_bucket(table, entry->owner, entry->kind, entry->handle);
	entry->hash_next = table->buckets[bucket];
	table->buckets[bucket] = index + 1U;
}

/*
 * Finds the link that refers to an entry in its bucket's chain (the
 * bucket's head or the previous entry's hash_next); NULL when the chain
 * does not hold it, which would mean the index lost the entry.  The caller
 * holds the table's lock.
 */
static unsigned *
i915_object_link_of(
	struct i915_object_table *table,
	unsigned index)
{
	struct i915_object_entry *entry;
	unsigned *link;

	/* Walks the chain of the entry's bucket to the link that holds it. */
	entry = &table->entries[index];
	link = &table->buckets[i915_object_bucket(table, entry->owner, entry->kind, entry->handle)];
	while (*link != index + 1U) {
		if (*link == 0U)
			return NULL;
		link = &table->entries[*link - 1U].hash_next;
	}

	/* Succeeded: the link. */
	return link;
}

/*
 * Removes the entry at an index: it leaves its chain, and the last entry
 * moves into its slot and is relinked there, so the order of the entries
 * is not kept.  The caller holds the table's lock.
 */
static void
i915_object_remove_at_unlocked(
	struct i915_object_table *table,
	unsigned index)
{
	unsigned *link;
	unsigned last;
	int lost;

	/* The entry leaves its chain. */
	lost = 0;
	link = i915_object_link_of(table, index);
	if (link != NULL)
		*link = table->entries[index].hash_next;
	else
		lost = 1;

	/* The last entry takes the slot, and whatever referred to it refers to the slot. */
	last = table->count - 1U;
	if (index != last) {
		link = i915_object_link_of(table, last);
		if (link != NULL)
			*link = index + 1U;
		else
			lost = 1;
		table->entries[index] = table->entries[last];
	}
	table->count--;

	/* An index that had lost an entry is built again from the array, which is right. */
	if (lost) {
		kern_logf("i915: vk: the object table's index lost an entry; it is rebuilt\n");
		i915_object_reindex_unlocked(table);
	}
}

/* Builds the hash index again from the entries.  The caller holds the table's lock. */
static void
i915_object_reindex_unlocked(
	struct i915_object_table *table)
{
	unsigned index;

	/* Empties every bucket, then links every entry. */
	kern_memset(table->buckets, 0, (size_t)table->capacity * sizeof(*table->buckets));
	for (index = 0U; index < table->count; index++)
		i915_object_link_unlocked(table, index);
}

/*
 * Doubles the room of the table (sixteen entries at first) and rebuilds
 * the hash index for as many buckets.  The caller holds the table's lock.
 */
static int
i915_object_grow_unlocked(
	struct i915_object_table *table)
{
	struct i915_object_entry *grown;
	unsigned *buckets;
	unsigned capacity;
	unsigned index;

	/* The first array holds sixteen entries; each later one twice the last. */
	if (table->capacity == 0U) {
		capacity = 16U;
	} else {
		capacity = table->capacity * 2U;
	}

	/* Allocates the larger array and its index. */
	grown = kern_calloc(capacity, sizeof(*grown));
	buckets = kern_calloc(capacity, sizeof(*buckets));
	if (grown == NULL || buckets == NULL) {
		kern_free(grown);
		kern_free(buckets);
		return ENOMEM;
	}

	/* Moves the existing entries to the larger array before it replaces them. */
	if (table->entries != NULL) {
		kern_memcpy(grown, table->entries, (size_t)table->count * sizeof(*grown));
		kern_free(table->entries);
	}
	kern_free(table->buckets);
	table->entries = grown;
	table->buckets = buckets;
	table->capacity = capacity;

	/* Indexes every entry again for the new bucket count (the new buckets are empty). */
	for (index = 0U; index < table->count; index++)
		i915_object_link_unlocked(table, index);

	/* Succeeded: the table has room. */
	return 0;
}
