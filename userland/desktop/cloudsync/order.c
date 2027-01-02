/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Dependency ordering and patch coalescing for queued cloud changes (order.h).
 */

#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/names.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define ORDER_FNV_OFFSET	14695981039346656037ULL
#define ORDER_FNV_PRIME		1099511628211ULL

struct order_obj;

/*
 * One copied queued change stored in order, along with its resolved effective
 * parent, name, and replacement target within its object's change sequence.
 */
struct order_entry {
	struct cl_change change;
	struct cl_edit edit_copy;
	struct order_obj *owner;
	char *eff_parent;
	char *eff_name;
	char *eff_replaces;
};

/*
 * Per-object list of pending changes sorted by ascending sequence number.
 */
struct order_obj {
	char *object;
	uint64_t hash;
	struct order_entry **entries;
	size_t count;
	size_t cap;
	uint64_t visit_gen;
};

/*
 * Hash slot mapping a persistent or temporary object id to its order_obj.
 */
struct order_obj_slot {
	char *key;
	uint64_t hash;
	struct order_obj *obj;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Hash slot mapping sequence number seq to its order_entry.
 */
struct order_seq_slot {
	uint64_t seq;
	struct order_entry *entry;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Hash slot mapping a (resolved parent, folded name) pair to entries targeting
 * or formerly sent at that directory name.
 */
struct order_name_slot {
	char *parent;
	char *folded_name;
	uint64_t hash;
	struct order_entry **items;
	size_t count;
	size_t cap;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Hash slot mapping a resolved identifier (parent folder or replacement target)
 * to entries referencing it.
 */
struct order_id_slot {
	char *id;
	uint64_t hash;
	struct order_entry **items;
	size_t count;
	size_t cap;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * One mapping entry recording that temporary id from became persistent id to.
 */
struct order_became_entry {
	char *from;
	char *to;
	uint64_t hash;
	int used;
};

/*
 * Hash slot counting how many "new-" identifiers resolved to a target id.
 */
struct order_target_slot {
	char *target;
	uint64_t hash;
	size_t count;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Complete change ordering state and multi-key indexes.
 */
struct cl_order {
	struct cl_order_view view;
	int broken;
	uint64_t visit_gen;

	struct order_became_entry *became;
	size_t became_count;
	size_t became_cap;

	struct order_target_slot *targets;
	size_t target_cap;
	size_t target_count;
	size_t target_used;

	struct order_seq_slot *seq_map;
	size_t seq_cap;
	size_t seq_count;
	size_t seq_used;

	struct order_obj_slot *obj_map;
	size_t obj_cap;
	size_t obj_count;
	size_t obj_used;

	struct order_name_slot *target_name_map;
	size_t target_name_cap;
	size_t target_name_count;
	size_t target_name_used;

	struct order_name_slot *sent_name_map;
	size_t sent_name_cap;
	size_t sent_name_count;
	size_t sent_name_used;

	struct order_id_slot *inside_map;
	size_t inside_cap;
	size_t inside_count;
	size_t inside_used;

	struct order_id_slot *replaces_map;
	size_t replaces_cap;
	size_t replaces_count;
	size_t replaces_used;
};

static char *order_strdup(const char *text);
static char *order_strdup_opt(const char *text, int *error);
static int order_ascii_lower(int ch);
static char *order_fold_dup(const char *text);
static uint64_t order_hash_str(const char *text);
static uint64_t order_hash_u64(uint64_t value);
static uint64_t order_hash_name_key(const char *parent, const char *folded);
static const char *order_became_lookup_one(const struct cl_order *order, const char *id);
static const char *order_resolve(const struct cl_order *order, const char *id);
static int order_became_grow(struct cl_order *order);
static int order_became_insert(struct cl_order *order, const char *from, const char *to);
static int order_target_add(struct cl_order *order, const char *target, size_t delta);
static void order_target_sub(struct cl_order *order, const char *target, size_t delta);
static size_t order_target_count(const struct cl_order *order, const char *target);
static int order_seq_grow(struct cl_order *order, size_t need);
static struct order_entry *order_seq_find(const struct cl_order *order, uint64_t seq);
static int order_seq_insert(struct cl_order *order, uint64_t seq, struct order_entry *entry);
static void order_seq_remove(struct cl_order *order, uint64_t seq);
static int order_obj_grow(struct cl_order *order, size_t need);
static struct order_obj *order_obj_find(const struct cl_order *order, const char *key);
static int order_obj_ensure(struct cl_order *order, const char *key, struct order_obj **out);
static void order_obj_remove(struct cl_order *order, const char *key);
static int order_name_map_grow(struct order_name_slot **tbl, size_t *cap, size_t count, size_t *used, size_t need);
static int order_name_map_add(struct order_name_slot **tbl, size_t *cap, size_t *count, size_t *used, const char *parent, const char *name, struct order_entry *entry);
static void order_name_map_remove(struct order_name_slot *tbl, size_t cap, size_t *count, const char *parent, const char *name, struct order_entry *entry);
static const struct order_name_slot *order_name_map_find(const struct order_name_slot *tbl, size_t cap, const char *parent, const char *name);
static int order_id_map_grow(struct order_id_slot **tbl, size_t *cap, size_t count, size_t *used, size_t need);
static int order_id_map_add(struct order_id_slot **tbl, size_t *cap, size_t *count, size_t *used, const char *id, struct order_entry *entry);
static void order_id_map_remove(struct order_id_slot *tbl, size_t cap, size_t *count, const char *id, struct order_entry *entry);
static const struct order_id_slot *order_id_map_find(const struct order_id_slot *tbl, size_t cap, const char *id);
static void order_free_edit_fields(struct cl_edit *edit);
static void order_free_entry(struct order_entry *entry);
static int order_copy_edit(const struct cl_edit *src, struct cl_edit *dst);
static int order_copy_entry(const struct cl_change *src, struct order_entry **out);
static void order_detach_entry_indexes(struct cl_order *order, struct order_entry *entry);
static int order_attach_sent_and_replaces(struct cl_order *order, struct order_entry *entry);
static int order_reindex_object(struct cl_order *order, struct order_obj *obj);
static int order_obj_insert_entry(struct order_obj *obj, struct order_entry *entry);
static void order_obj_remove_entry(struct order_obj *obj, struct order_entry *entry);
static void order_compute_dest_at(const struct cl_order *order, const struct order_obj *obj, const struct cl_edit *edit, uint64_t up_to_seq, const char **dest_parent_out, const char **dest_name_out, const char **cur_parent_out, const char **cur_name_out);
static uint64_t order_find_parent_make(const struct cl_order *order, const char *parent_id, int *found_out);
static uint64_t order_find_slot_wait(struct cl_order *order, struct order_obj *self_obj, const char *self_id, const char *dest_parent, const char *dest_name, uint64_t min_seq, uint64_t max_seq);
static uint64_t order_find_inside_wait(struct cl_order *order, const char *folder, int recursive, uint64_t min_seq, uint64_t max_seq, int allow_held);
static int order_str_opt_eq(const char *a, const char *b);
static int order_sent_eq(const struct cl_sent *a, const struct cl_sent *b);
static int order_append_sent_unique(struct cl_edit *dst, const char *parent, const char *name, const char *version);

/*
 * Allocates and initializes a new change-order tracker backed by view.
 */
int
cl_order_new(
	const struct cl_order_view *view,
	struct cl_order **order)
{
	struct cl_order *created;

	/* Rejects missing view callbacks or output pointers. */
	if (view == NULL || view->at == NULL || view->holder == NULL ||
	    view->inside == NULL || order == NULL)
		return EINVAL;
	*order = NULL;

	/* Allocates the order container and stores the read-only service view. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->view = *view;

	/* Succeeded: caller owns the initialized change-order tracker. */
	*order = created;
	return 0;
}

/*
 * Inserts or updates a queued change in all lookup indexes.
 */
int
cl_order_put(
	struct cl_order *order,
	const struct cl_change *change)
{
	struct order_entry *copied;
	struct order_entry *old_entry;
	struct order_obj *obj;
	const char *res_obj;
	int error;

	/* Validates input fields and refuses missing patch structures. */
	if (order == NULL || change == NULL || change->object == NULL ||
	    change->object[0] == '\0' || change->edit == NULL)
		return EINVAL;

	/* Duplicates the incoming change and edit before touching existing indexes. */
	copied = NULL;
	error = order_copy_entry(change, &copied);
	if (error != 0) {
		order->broken = 1;
		return error;
	}

	/* Pre-grows core tables so an allocation failure leaves indexes intact. */
	error = order_seq_grow(order, order->seq_used + 1U);
	if (error == 0)
		error = order_obj_grow(order, order->obj_used + 1U);
	if (error != 0) {
		order_free_entry(copied);
		order->broken = 1;
		return error;
	}

	/* Resolves object identity and ensures its per-object change list exists. */
	res_obj = order_resolve(order, change->object);
	error = order_obj_ensure(order, res_obj, &obj);
	if (error != 0) {
		order_free_entry(copied);
		order->broken = 1;
		return error;
	}

	/* Replaces any prior entry with the same seq before indexing the new one. */
	old_entry = order_seq_find(order, change->seq);
	if (old_entry != NULL) {
		order_seq_remove(order, change->seq);
		order_detach_entry_indexes(order, old_entry);
		order_obj_remove_entry(old_entry->owner, old_entry);
		if (old_entry->owner != obj && old_entry->owner->count == 0U)
			order_obj_remove(order, old_entry->owner->object);
		order_free_entry(old_entry);
	}

	copied->owner = obj;
	error = order_obj_insert_entry(obj, copied);
	if (error == 0)
		error = order_seq_insert(order, change->seq, copied);
	if (error == 0)
		error = order_attach_sent_and_replaces(order, copied);
	if (error == 0)
		error = order_reindex_object(order, obj);
	if (error != 0) {
		order->broken = 1;
		return error;
	}

	/* Succeeded: change is indexed by seq, object, target name, and replaces. */
	return 0;
}

/*
 * Removes the queued change identified by seq from all indexes.
 */
void
cl_order_drop(
	struct cl_order *order,
	uint64_t seq)
{
	struct order_entry *entry;
	struct order_obj *owner;

	/* Ignores unknown sequence numbers safely. */
	if (order == NULL)
		return;
	entry = order_seq_find(order, seq);
	if (entry == NULL)
		return;

	/* Unlinks the entry from seq, object, name, inside, replaces, and sent indexes. */
	owner = entry->owner;
	order_seq_remove(order, seq);
	order_detach_entry_indexes(order, entry);
	order_obj_remove_entry(owner, entry);
	order_free_entry(entry);

	/* Recomputes effective target names for remaining changes on owner, or frees owner. */
	if (owner->count == 0U)
		order_obj_remove(order, owner->object);
	else if (order_reindex_object(order, owner) != 0)
		order->broken = 1;
}

/*
 * Looks up again where the service has the object, and indexes its queued
 * changes under the parent and the name that follow from it.
 */
int
cl_order_look(
	struct cl_order *order,
	const char *object)
{
	struct order_obj *obj;
	int error;

	/* Refuses missing inputs. */
	if (order == NULL || object == NULL || object[0] == '\0')
		return EINVAL;

	/* An object with nothing queued is in no index. */
	obj = order_obj_find(order, order_resolve(order, object));
	if (obj == NULL)
		return 0;

	/* Moves its changes to where they belong now. */
	error = order_reindex_object(order, obj);
	if (error != 0) {
		order->broken = 1;
		return error;
	}

	/* Succeeded: the changes are found under the place of now. */
	return 0;
}

/*
 * Removes all queued changes while preserving became identity mappings.
 */
void
cl_order_clear(
	struct cl_order *order)
{
	size_t idx;

	/* Releases every stored change and clears all change indexes. */
	if (order == NULL)
		return;
	for (idx = 0U; idx < order->obj_cap; idx++) {
		if (order->obj_map[idx].state == 1) {
			struct order_obj *obj;
			size_t j;

			obj = order->obj_map[idx].obj;
			for (j = 0U; j < obj->count; j++)
				order_free_entry(obj->entries[j]);
			free(obj->entries);
			free(obj->object);
			free(obj);
		}
	}
	free(order->obj_map);
	order->obj_map = NULL;
	order->obj_cap = 0U;
	order->obj_count = 0U;
	order->obj_used = 0U;

	free(order->seq_map);
	order->seq_map = NULL;
	order->seq_cap = 0U;
	order->seq_count = 0U;
	order->seq_used = 0U;

	for (idx = 0U; idx < order->target_name_cap; idx++) {
		if (order->target_name_map[idx].state == 1) {
			free(order->target_name_map[idx].parent);
			free(order->target_name_map[idx].folded_name);
			free(order->target_name_map[idx].items);
		}
	}
	free(order->target_name_map);
	order->target_name_map = NULL;
	order->target_name_cap = 0U;
	order->target_name_count = 0U;
	order->target_name_used = 0U;

	for (idx = 0U; idx < order->sent_name_cap; idx++) {
		if (order->sent_name_map[idx].state == 1) {
			free(order->sent_name_map[idx].parent);
			free(order->sent_name_map[idx].folded_name);
			free(order->sent_name_map[idx].items);
		}
	}
	free(order->sent_name_map);
	order->sent_name_map = NULL;
	order->sent_name_cap = 0U;
	order->sent_name_count = 0U;
	order->sent_name_used = 0U;

	for (idx = 0U; idx < order->inside_cap; idx++) {
		if (order->inside_map[idx].state == 1) {
			free(order->inside_map[idx].id);
			free(order->inside_map[idx].items);
		}
	}
	free(order->inside_map);
	order->inside_map = NULL;
	order->inside_cap = 0U;
	order->inside_count = 0U;
	order->inside_used = 0U;

	for (idx = 0U; idx < order->replaces_cap; idx++) {
		if (order->replaces_map[idx].state == 1) {
			free(order->replaces_map[idx].id);
			free(order->replaces_map[idx].items);
		}
	}
	free(order->replaces_map);
	order->replaces_map = NULL;
	order->replaces_cap = 0U;
	order->replaces_count = 0U;
	order->replaces_used = 0U;

	order->broken = 0;
}

/*
 * Records that temporary id from became persistent id to and merges or
 * refreshes any indexed changes referencing from.
 */
int
cl_order_became(
	struct cl_order *order,
	const char *from,
	const char *to)
{
	const char *existing;
	const char *final_to;
	size_t from_targets;
	struct order_obj *obj_from;
	struct order_obj *obj_to;
	struct order_entry **affected;
	size_t affected_count;
	size_t affected_cap;
	size_t idx;
	int error;

	/* Validates arguments: from must start with "new-" and cannot form a cycle. */
	if (order == NULL || from == NULL || to == NULL ||
	    from[0] == '\0' || to[0] == '\0')
		return EINVAL;
	if (strncmp(from, "new-", 4U) != 0)
		return EINVAL;
	if (strcmp(from, to) == 0)
		return EINVAL;

	final_to = order_resolve(order, to);
	if (strcmp(final_to, from) == 0)
		return EINVAL;
	existing = order_became_lookup_one(order, from);
	if (existing != NULL) {
		if (strcmp(order_resolve(order, existing), final_to) == 0)
			return 0;
		return EINVAL;
	}

	/* Records the became mapping and updates the target-count table for cl_order_taken. */
	from_targets = order_target_count(order, from);
	error = order_became_insert(order, from, to);
	if (error != 0) {
		order->broken = 1;
		return error;
	}
	if (from_targets > 0U) {
		order_target_sub(order, from, from_targets);
		error = order_target_add(order, final_to, from_targets + 1U);
	} else {
		error = order_target_add(order, final_to, 1U);
	}
	if (error != 0) {
		order->broken = 1;
		return error;
	}

	/* Collects entries whose parent, replaces, or sent parent used from. */
	affected = NULL;
	affected_count = 0U;
	affected_cap = 0U;
	{
		const struct order_id_slot *slot;

		slot = order_id_map_find(order->inside_map, order->inside_cap, from);
		if (slot != NULL) {
			for (idx = 0U; idx < slot->count; idx++) {
				if (affected_count == affected_cap) {
					struct order_entry **grown;
					size_t new_cap;

					new_cap = affected_cap == 0U ? 8U : affected_cap * 2U;
					grown = realloc(affected, new_cap * sizeof(*grown));
					if (grown == NULL) {
						free(affected);
						order->broken = 1;
						return ENOMEM;
					}
					affected = grown;
					affected_cap = new_cap;
				}
				affected[affected_count++] = slot->items[idx];
			}
		}
		slot = order_id_map_find(order->replaces_map, order->replaces_cap, from);
		if (slot != NULL) {
			for (idx = 0U; idx < slot->count; idx++) {
				if (affected_count == affected_cap) {
					struct order_entry **grown;
					size_t new_cap;

					new_cap = affected_cap == 0U ? 8U : affected_cap * 2U;
					grown = realloc(affected, new_cap * sizeof(*grown));
					if (grown == NULL) {
						free(affected);
						order->broken = 1;
						return ENOMEM;
					}
					affected = grown;
					affected_cap = new_cap;
				}
				affected[affected_count++] = slot->items[idx];
			}
		}
	}

	/* Also checks any sent entries whose parent was from across sent_name_map. */
	for (idx = 0U; idx < order->sent_name_cap; idx++) {
		size_t j;

		if (order->sent_name_map[idx].state != 1)
			continue;
		if (strcmp(order->sent_name_map[idx].parent, from) != 0)
			continue;
		for (j = 0U; j < order->sent_name_map[idx].count; j++) {
			if (affected_count == affected_cap) {
				struct order_entry **grown;
				size_t new_cap;

				new_cap = affected_cap == 0U ? 8U : affected_cap * 2U;
				grown = realloc(affected, new_cap * sizeof(*grown));
				if (grown == NULL) {
					free(affected);
					order->broken = 1;
					return ENOMEM;
				}
				affected = grown;
				affected_cap = new_cap;
			}
			affected[affected_count++] = order->sent_name_map[idx].items[j];
		}
	}

	/* Merges obj_from's changes into obj_to if obj_from exists. */
	obj_from = order_obj_find(order, from);
	if (obj_from != NULL) {
		obj_to = order_obj_find(order, final_to);
		if (obj_to == NULL) {
			char *new_key;

			new_key = order_strdup(final_to);
			if (new_key == NULL) {
				free(affected);
				order->broken = 1;
				return ENOMEM;
			}
			error = order_obj_grow(order, order->obj_used + 1U);
			if (error != 0) {
				free(new_key);
				free(affected);
				order->broken = 1;
				return error;
			}
			order_obj_remove(order, from);
			free(obj_from->object);
			obj_from->object = new_key;
			obj_from->hash = order_hash_str(new_key);
			{
				struct order_obj *dummy;
				size_t mask;
				size_t pos;

				dummy = obj_from;
				mask = order->obj_cap - 1U;
				pos = (size_t)dummy->hash & mask;
				while (order->obj_map[pos].state == 1)
					pos = (pos + 1U) & mask;
				if (order->obj_map[pos].state == 0)
					order->obj_used++;
				order->obj_map[pos].key = dummy->object;
				order->obj_map[pos].hash = dummy->hash;
				order->obj_map[pos].obj = dummy;
				order->obj_map[pos].state = 1;
				order->obj_count++;
			}
			error = order_reindex_object(order, obj_from);
			if (error != 0) {
				free(affected);
				order->broken = 1;
				return error;
			}
		} else {
			for (idx = 0U; idx < obj_from->count; idx++) {
				struct order_entry *entry;

				entry = obj_from->entries[idx];
				entry->owner = obj_to;
				error = order_obj_insert_entry(obj_to, entry);
				if (error != 0) {
					free(affected);
					order->broken = 1;
					return error;
				}
			}
			free(obj_from->entries);
			free(obj_from->object);
			order_obj_remove(order, from);
			free(obj_from);
			error = order_reindex_object(order, obj_to);
			if (error != 0) {
				free(affected);
				order->broken = 1;
				return error;
			}
		}
	}

	/* Re-indexes every entry whose parent, replaces, or sent parent changed. */
	for (idx = 0U; idx < affected_count; idx++) {
		struct order_entry *entry;

		entry = affected[idx];
		order_detach_entry_indexes(order, entry);
		error = order_attach_sent_and_replaces(order, entry);
		if (error == 0)
			error = order_reindex_object(order, entry->owner);
		if (error != 0) {
			free(affected);
			order->broken = 1;
			return error;
		}
	}
	free(affected);

	/* Succeeded: all change indexes now resolve from to final_to. */
	return 0;
}

/*
 * Enumerates queued changes for object (under old and new names) sorted by seq.
 */
int
cl_order_of(
	struct cl_order *order,
	const char *object,
	size_t *at,
	const struct cl_change **change)
{
	const char *resolved;
	struct order_obj *obj;

	/* Validates arguments and resolves object across became mappings. */
	if (order == NULL || object == NULL || object[0] == '\0' ||
	    at == NULL || change == NULL)
		return EINVAL;
	resolved = order_resolve(order, object);
	obj = order_obj_find(order, resolved);
	if (obj == NULL || *at >= obj->count)
		return ENOENT;

	/* Returns the next change pointer in ascending sequence order. */
	*change = &obj->entries[*at]->change;
	(*at)++;

	/* Succeeded: delivered the next queued change for object. */
	return 0;
}

/*
 * Returns the sequence number of an earlier change that seq must wait for,
 * 0 if ready to send, or UINT64_MAX when dependency order cannot be decided.
 */
uint64_t
cl_order_waits(
	struct cl_order *order,
	uint64_t seq)
{
	struct order_entry *entry;
	const struct cl_edit *ed;
	const char *self_id;
	const char *dest_parent;
	const char *dest_name;
	const char *cur_parent;
	const char *cur_name;
	const char *res_rep;
	uint64_t best;
	uint64_t cand;
	int found_make;

	/* Refuses when index is broken or seq is missing from the index. */
	if (order == NULL || order->broken != 0)
		return UINT64_MAX;
	entry = order_seq_find(order, seq);
	if (entry == NULL)
		return UINT64_MAX;

	ed = &entry->edit_copy;
	self_id = entry->owner->object;
	best = 0ULL;

	/* Computes the object's state right before seq and its destination after seq. */
	order_compute_dest_at(order,
			      entry->owner,
			      ed,
			      seq,
			      &dest_parent,
			      &dest_name,
			      &cur_parent,
			      &cur_name);

	/* Rule 1: waits for a MAKE creating dest_parent (even when held). */
	if ((ed->op == CL_MAKE || ed->op == CL_MOVE ||
	     (ed->op == CL_CONTENT && ed->parent != NULL && ed->parent[0] != '\0')) &&
	    dest_parent != NULL && strncmp(dest_parent, "new-", 4U) == 0) {
		cand = order_find_parent_make(order, dest_parent, &found_make);
		if (found_make != 0) {
			if (cand > seq)
				return UINT64_MAX;
			if (cand != 0ULL && (best == 0ULL || cand < best))
				best = cand;
		}
	}

	/* Rule 2: waits for the latest earlier change vacating dest (parent, name). */
	if ((ed->op == CL_MAKE ||
	     ((ed->op == CL_MOVE || ed->op == CL_CONTENT) &&
	      ((ed->parent != NULL && ed->parent[0] != '\0') ||
	       (ed->name != NULL && ed->name[0] != '\0')))) &&
	    dest_parent != NULL && dest_name != NULL) {
		cand = order_find_slot_wait(order,
					    entry->owner,
					    self_id,
					    dest_parent,
					    dest_name,
					    0ULL,
					    seq);
		if (cand != 0ULL && (best == 0ULL || cand < best))
			best = cand;
	}

	/* Rule 3: folder REMOVE waits for earlier changes inside it (even when held). */
	if (ed->op == CL_REMOVE && ed->folder != 0) {
		cand = order_find_inside_wait(order,
					      self_id,
					      ed->tree != 0,
					      0ULL,
					      seq,
					      1);
		if (cand != 0ULL && (best == 0ULL || cand < best))
			best = cand;
	}

	/* Rule 4: replaces = R waits for sending changes on R and R's MAKE (even when held). */
	if (ed->replaces != NULL && ed->replaces[0] != '\0') {
		struct order_obj *rep_obj;
		size_t idx;

		res_rep = order_resolve(order, ed->replaces);
		rep_obj = order_obj_find(order, res_rep);
		if (rep_obj != NULL) {
			for (idx = 0U; idx < rep_obj->count; idx++) {
				struct order_entry *r;

				r = rep_obj->entries[idx];
				if (r->change.seq >= seq)
					break;
				if (r->change.sending != 0 || r->edit_copy.op == CL_MAKE) {
					if (best == 0ULL || r->change.seq < best)
						best = r->change.seq;
				}
			}
		}
	}

	/* Succeeded: reports the earliest blocking dependency or 0 if clear. */
	return best;
}

/*
 * Reports 1 when edit may safely coalesce onto object's last queued change
 * without bypassing any dependency added after that last change.
 */
int
cl_order_early(
	struct cl_order *order,
	const char *object,
	const struct cl_edit *edit)
{
	const char *res_obj;
	struct order_obj *obj;
	struct order_entry *last;
	uint64_t e_seq;
	const char *dest_parent;
	const char *dest_name;
	const char *cur_parent;
	const char *cur_name;
	int has_parent_change;
	int has_name_change;
	int has_replaces;

	/* Returns 0 conservatively on invalid arguments or broken index. */
	if (order == NULL || order->broken != 0 ||
	    object == NULL || object[0] == '\0' || edit == NULL)
		return 0;

	has_parent_change = (edit->parent != NULL && edit->parent[0] != '\0') ? 1 : 0;
	has_name_change = (edit->name != NULL && edit->name[0] != '\0') ? 1 : 0;
	has_replaces = (edit->replaces != NULL && edit->replaces[0] != '\0') ? 1 : 0;

	/* Pure content edits and file removals never introduce ordering hazards. */
	if (edit->op == CL_CONTENT && has_parent_change == 0 &&
	    has_name_change == 0 && has_replaces == 0)
		return 1;
	if (edit->op == CL_REMOVE && edit->folder == 0)
		return 1;

	/* Resolves object and finds its latest existing queued change E. */
	res_obj = order_resolve(order, object);
	obj = order_obj_find(order, res_obj);
	if (obj == NULL || obj->count == 0U)
		return 1;
	last = obj->entries[obj->count - 1U];
	e_seq = last->change.seq;

	order_compute_dest_at(order,
			      obj,
			      edit,
			      UINT64_MAX,
			      &dest_parent,
			      &dest_name,
			      &cur_parent,
			      &cur_name);

	/* Checks whether a new-parent MAKE was queued after E. */
	if ((edit->op == CL_MAKE || edit->op == CL_MOVE ||
	     (edit->op == CL_CONTENT && has_parent_change != 0)) &&
	    dest_parent != NULL && strncmp(dest_parent, "new-", 4U) == 0) {
		int found_make;
		uint64_t make_seq;

		make_seq = order_find_parent_make(order, dest_parent, &found_make);
		if (found_make != 0 && make_seq > e_seq)
			return 0;
	}

	/* Checks whether a change after E vacates the target (parent, name). */
	if ((edit->op == CL_MAKE ||
	     ((edit->op == CL_MOVE || edit->op == CL_CONTENT) &&
	      (has_parent_change != 0 || has_name_change != 0))) &&
	    dest_parent != NULL && dest_name != NULL) {
		uint64_t vac_seq;

		vac_seq = order_find_slot_wait(order,
					       obj,
					       res_obj,
					       dest_parent,
					       dest_name,
					       e_seq,
					       UINT64_MAX);
		if (vac_seq != 0ULL)
			return 0;
	}

	/* Checks whether a MAKE for edit->replaces was queued after E. */
	if (has_replaces != 0) {
		const char *res_rep;
		struct order_obj *rep_obj;
		size_t idx;

		res_rep = order_resolve(order, edit->replaces);
		rep_obj = order_obj_find(order, res_rep);
		if (rep_obj != NULL) {
			for (idx = 0U; idx < rep_obj->count; idx++) {
				if (rep_obj->entries[idx]->edit_copy.op == CL_MAKE &&
				    rep_obj->entries[idx]->change.seq > e_seq)
					return 0;
			}
		}
	}

	/* Checks whether a folder REMOVE would jump ahead of child edits added after E. */
	if (edit->op == CL_REMOVE && edit->folder != 0) {
		uint64_t child_seq;

		child_seq = order_find_inside_wait(order,
						   res_obj,
						   edit->tree != 0,
						   e_seq,
						   UINT64_MAX,
						   1);
		if (child_seq != 0ULL)
			return 0;
	}

	/* Succeeded: no dependency after E stands in the way of coalescing. */
	return 1;
}

/*
 * Reports 1 when service identifier id belongs to another local change, is
 * replaced by another object, or was created from a different "new-" object.
 */
int
cl_order_taken(
	struct cl_order *order,
	const char *id,
	const char *self)
{
	const char *res_id;
	const char *res_self;
	const struct order_id_slot *rep_slot;
	size_t idx;

	/* Rejects missing inputs safely. */
	if (order == NULL || id == NULL || id[0] == '\0')
		return 0;
	res_id = order_resolve(order, id);
	res_self = (self != NULL && self[0] != '\0') ? order_resolve(order, self) : NULL;

	/* Checks whether any change of another object replaces res_id. */
	rep_slot = order_id_map_find(order->replaces_map, order->replaces_cap, res_id);
	if (rep_slot != NULL) {
		for (idx = 0U; idx < rep_slot->count; idx++) {
			const char *owner_id;

			owner_id = rep_slot->items[idx]->owner->object;
			if (res_self == NULL || strcmp(owner_id, res_self) != 0)
				return 1;
		}
	}

	/* If res_id differs from resolved self, checks waiting changes and became targets. */
	if (res_self == NULL || strcmp(res_id, res_self) != 0) {
		if (order_obj_find(order, res_id) != NULL)
			return 1;
		if (order_target_count(order, res_id) > 0U)
			return 1;
	}

	/* Reports that id is free or belongs solely to self. */
	return 0;
}

/*
 * Returns the seq of a queued change whose replaces target is object, or 0.
 */
uint64_t
cl_order_replaced(
	struct cl_order *order,
	const char *object)
{
	const char *res_obj;
	const struct order_id_slot *slot;

	/* Rejects missing inputs safely. */
	if (order == NULL || object == NULL || object[0] == '\0')
		return 0ULL;
	res_obj = order_resolve(order, object);
	slot = order_id_map_find(order->replaces_map, order->replaces_cap, res_obj);
	if (slot == NULL || slot->count == 0U)
		return 0ULL;

	/* Succeeded: returns the change seq replacing object. */
	return slot->items[0]->change.seq;
}

/*
 * Coalesces later into earlier when permitted by operation, early, stuck, and
 * replaces rules, returning 1 on join and setting *keep for base and bytes.
 */
int
cl_order_join(
	struct cl_edit *earlier,
	unsigned how,
	const struct cl_edit *later,
	unsigned *keep)
{
	int stuck;
	int with_sent;
	int e_rep;
	int l_rep;
	unsigned next_op;
	int next_folder;
	int next_tree;
	int64_t next_modified;
	char *next_parent;
	char *next_name;
	char *next_version;
	char *next_replaces;
	char *next_replaces_ver;
	unsigned next_keep;
	struct cl_edit sent_stage;
	int drop_earlier_rep;
	int move_changes_loc;
	int error;

	/* Validates input pointers and initializes outputs safely. */
	if (earlier == NULL || later == NULL || keep == NULL)
		return 0;
	*keep = 0U;

	stuck = (how & CL_JOIN_STUCK) != 0U ? 1 : 0;
	with_sent = (how & CL_JOIN_SENT) != 0U ? 1 : 0;

	/* Refuses invalid op combinations and stuck removals. */
	if (later->op == CL_MAKE)
		return 0;
	if (earlier->op == CL_MAKE && later->op == CL_REMOVE)
		return 0;
	if (earlier->op == CL_REMOVE) {
		if (stuck != 0)
			return 0;
		if (later->op != CL_REMOVE)
			return 0;
	}
	if (stuck == 0 && later->early == 0)
		return 0;

	/* Enforces replaces rules for unstuck vs stuck joins. */
	e_rep = (earlier->replaces != NULL && earlier->replaces[0] != '\0') ? 1 : 0;
	l_rep = (later->replaces != NULL && later->replaces[0] != '\0') ? 1 : 0;
	drop_earlier_rep = 0;
	if (e_rep != 0 && ((later->op == CL_MOVE && l_rep != 0) || later->op == CL_REMOVE)) {
		if (stuck == 0)
			return 0;
		drop_earlier_rep = 1;
	}
	if (e_rep == 0 && l_rep != 0 &&
	    (earlier->op == CL_CONTENT || earlier->op == CL_MOVE || earlier->op == CL_MAKE)) {
		if (stuck == 0)
			return 0;
	}

	/* Stages any new strings and optional sent snapshot before mutating earlier. */
	error = 0;
	next_parent = NULL;
	next_name = NULL;
	next_version = NULL;
	next_replaces = NULL;
	next_replaces_ver = NULL;
	memset(&sent_stage, 0, sizeof(sent_stage));
	for (error = 0; (unsigned)error < earlier->sent_count; error++) {
		int cp_err;

		cp_err = 0;
		sent_stage.sent[error].parent = order_strdup_opt(earlier->sent[error].parent, &cp_err);
		if (cp_err == 0)
			sent_stage.sent[error].name = order_strdup_opt(earlier->sent[error].name, &cp_err);
		if (cp_err == 0)
			sent_stage.sent[error].version = order_strdup_opt(earlier->sent[error].version, &cp_err);
		if (cp_err != 0) {
			order_free_edit_fields(&sent_stage);
			return 0;
		}
		sent_stage.sent_count++;
	}
	error = 0;

	if (with_sent != 0 && (earlier->op == CL_CONTENT || earlier->op == CL_MAKE)) {
		const char *sp;
		const char *sn;
		const char *sv;

		sp = earlier->op == CL_MAKE ? earlier->parent : NULL;
		sn = earlier->op == CL_MAKE ? earlier->name : NULL;
		sv = (earlier->op == CL_MAKE && earlier->folder != 0) ? NULL : earlier->version;
		if ((sp != NULL && sp[0] != '\0') ||
		    (sn != NULL && sn[0] != '\0') ||
		    (sv != NULL && sv[0] != '\0')) {
			error = order_append_sent_unique(&sent_stage, sp, sn, sv);
			if (error != 0) {
				order_free_edit_fields(&sent_stage);
				return 0;
			}
		}
	}

	/*
	 * The later one may carry versions of its own that it may find: a
	 * removal of a thing whose bytes wait to be sent names the version they
	 * will leave there, which joining must not lose.
	 */
	for (error = 0; (unsigned)error < later->sent_count; error++) {
		const struct cl_sent *st;

		st = &later->sent[error];
		if (order_append_sent_unique(&sent_stage, st->parent, st->name, st->version) != 0) {
			order_free_edit_fields(&sent_stage);
			return 0;
		}
	}
	error = 0;

	/* Computes the resulting operation, fields, and keep mask per the join table. */
	next_op = earlier->op;
	next_folder = earlier->folder;
	next_tree = earlier->tree;
	next_modified = earlier->modified;
	next_keep = 0U;
	move_changes_loc = ((later->parent != NULL && later->parent[0] != '\0') ||
			    (later->name != NULL && later->name[0] != '\0')) ? 1 : 0;

	if (earlier->op == CL_MAKE && later->op == CL_CONTENT) {
		next_op = CL_MAKE;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0)
			next_version = order_strdup_opt(later->version, &error);
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = CL_KEEP_BASE;
	} else if (earlier->op == CL_MAKE && later->op == CL_MOVE) {
		next_op = CL_MAKE;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0)
			next_version = order_strdup_opt(earlier->version, &error);
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = CL_KEEP_BASE | CL_KEEP_BYTES;
	} else if (earlier->op == CL_CONTENT && later->op == CL_CONTENT) {
		next_op = CL_CONTENT;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0)
			next_version = order_strdup_opt(later->version, &error);
		if (error == 0)
			next_replaces = order_strdup_opt(earlier->replaces, &error);
		if (error == 0)
			next_replaces_ver = order_strdup_opt(earlier->replaces_version, &error);
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = CL_KEEP_BASE;
	} else if (earlier->op == CL_CONTENT && later->op == CL_MOVE) {
		next_op = CL_CONTENT;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0)
			next_version = order_strdup_opt(earlier->version, &error);
		if (error == 0) {
			if (l_rep != 0) {
				next_replaces = order_strdup_opt(later->replaces, &error);
				if (error == 0)
					next_replaces_ver = order_strdup_opt(later->replaces_version, &error);
			} else if (drop_earlier_rep == 0 && move_changes_loc == 0) {
				next_replaces = order_strdup_opt(earlier->replaces, &error);
				if (error == 0)
					next_replaces_ver = order_strdup_opt(earlier->replaces_version, &error);
			}
		}
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = CL_KEEP_BASE | CL_KEEP_BYTES;
	} else if (earlier->op == CL_CONTENT && later->op == CL_REMOVE) {
		next_op = CL_REMOVE;
		next_folder = later->folder;
		next_tree = later->tree;
		next_modified = -1;
		next_keep = CL_KEEP_BASE;
	} else if (earlier->op == CL_MOVE && later->op == CL_CONTENT) {
		next_op = CL_CONTENT;
		next_folder = 0;
		next_tree = 0;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0)
			next_version = order_strdup_opt(later->version, &error);
		if (error == 0)
			next_replaces = order_strdup_opt(earlier->replaces, &error);
		if (error == 0)
			next_replaces_ver = order_strdup_opt(earlier->replaces_version, &error);
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = 0U;
	} else if (earlier->op == CL_MOVE && later->op == CL_MOVE) {
		next_op = CL_MOVE;
		next_parent = order_strdup_opt(
			(later->parent != NULL && later->parent[0] != '\0') ? later->parent : earlier->parent,
			&error);
		if (error == 0) {
			next_name = order_strdup_opt(
				(later->name != NULL && later->name[0] != '\0') ? later->name : earlier->name,
				&error);
		}
		if (error == 0) {
			if (l_rep != 0) {
				next_replaces = order_strdup_opt(later->replaces, &error);
				if (error == 0)
					next_replaces_ver = order_strdup_opt(later->replaces_version, &error);
			} else if (drop_earlier_rep == 0 && move_changes_loc == 0) {
				next_replaces = order_strdup_opt(earlier->replaces, &error);
				if (error == 0)
					next_replaces_ver = order_strdup_opt(earlier->replaces_version, &error);
			}
		}
		if (later->modified >= 0)
			next_modified = later->modified;
		next_keep = CL_KEEP_BASE | CL_KEEP_BYTES;
	} else if (earlier->op == CL_MOVE && later->op == CL_REMOVE) {
		next_op = CL_REMOVE;
		next_folder = earlier->folder != 0 ? earlier->folder : later->folder;
		next_tree = later->tree;
		next_modified = -1;
		next_keep = 0U;
	} else if (earlier->op == CL_REMOVE && later->op == CL_REMOVE) {
		next_op = CL_REMOVE;
		next_folder = (earlier->folder != 0 || later->folder != 0) ? 1 : 0;
		next_tree = (earlier->tree != 0 || later->tree != 0) ? 1 : 0;
		next_modified = -1;
		next_keep = CL_KEEP_BASE;
	} else {
		order_free_edit_fields(&sent_stage);
		return 0;
	}

	if (error != 0) {
		free(next_parent);
		free(next_name);
		free(next_version);
		free(next_replaces);
		free(next_replaces_ver);
		order_free_edit_fields(&sent_stage);
		return 0;
	}

	/* Commits the staged fields and sent history atomically onto earlier. */
	order_free_edit_fields(earlier);
	earlier->op = next_op;
	earlier->folder = next_folder;
	earlier->tree = next_tree;
	earlier->modified = next_modified;
	earlier->parent = next_parent;
	earlier->name = next_name;
	earlier->version = next_version;
	earlier->replaces = next_replaces;
	earlier->replaces_version = next_replaces_ver;
	memcpy(earlier->sent, sent_stage.sent, sizeof(earlier->sent));
	earlier->sent_count = sent_stage.sent_count;
	*keep = next_keep;

	/* Succeeded: earlier now represents both operations. */
	return 1;
}

/*
 * Releases all memory owned by order, including changes and became mappings.
 */
void
cl_order_free(
	struct cl_order *order)
{
	size_t idx;

	/* Allows freeing a null pointer safely. */
	if (order == NULL)
		return;
	cl_order_clear(order);

	for (idx = 0U; idx < order->became_cap; idx++) {
		if (order->became[idx].used != 0) {
			free(order->became[idx].from);
			free(order->became[idx].to);
		}
	}
	free(order->became);

	for (idx = 0U; idx < order->target_cap; idx++) {
		if (order->targets[idx].state == 1)
			free(order->targets[idx].target);
	}
	free(order->targets);
	free(order);
}

/* Duplicates a non-null NUL-terminated string. */
static char *
order_strdup(
	const char *text)
{
	size_t len;
	char *copy;

	len = strlen(text);
	copy = malloc(len + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, len + 1U);
	return copy;
}

/* Duplicates an optional string, setting *error to ENOMEM on allocation failure. */
static char *
order_strdup_opt(
	const char *text,
	int *error)
{
	char *copy;

	if (text == NULL)
		return NULL;
	copy = order_strdup(text);
	if (copy == NULL)
		*error = ENOMEM;
	return copy;
}

/* Lowers ASCII uppercase letters only, matching cl_name_same_folded. */
static int
order_ascii_lower(
	int ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');
	return ch;
}

/* Allocates an ASCII case-folded copy of text. */
static char *
order_fold_dup(
	const char *text)
{
	size_t len;
	size_t idx;
	char *out;

	len = strlen(text);
	out = malloc(len + 1U);
	if (out == NULL)
		return NULL;
	for (idx = 0U; idx < len; idx++)
		out[idx] = (char)order_ascii_lower((unsigned char)text[idx]);
	out[len] = '\0';
	return out;
}

/* Computes FNV-1a 64-bit hash over a NUL-terminated string. */
static uint64_t
order_hash_str(
	const char *text)
{
	uint64_t hash;
	const unsigned char *cursor;

	hash = ORDER_FNV_OFFSET;
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		hash ^= (uint64_t)(*cursor);
		hash *= ORDER_FNV_PRIME;
	}
	return hash;
}

/* Mixes a 64-bit integer key into a distributed hash value. */
static uint64_t
order_hash_u64(
	uint64_t value)
{
	value ^= value >> 33;
	value *= 0xff51afd7ed558ccdULL;
	value ^= value >> 33;
	value *= 0xc4ceb9fe1a85ec53ULL;
	value ^= value >> 33;
	return value;
}

/* Combines parent id and folded name into a 64-bit lookup hash. */
static uint64_t
order_hash_name_key(
	const char *parent,
	const char *folded)
{
	uint64_t hash;
	const unsigned char *cursor;

	hash = order_hash_str(parent);
	hash ^= 0xffU;
	hash *= ORDER_FNV_PRIME;
	for (cursor = (const unsigned char *)folded; *cursor != '\0'; cursor++) {
		hash ^= (uint64_t)(*cursor);
		hash *= ORDER_FNV_PRIME;
	}
	return hash;
}

/* Looks up one hop in order->became, returning NULL when unmapped. */
static const char *
order_became_lookup_one(
	const struct cl_order *order,
	const char *id)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (order->became_cap == 0U || strncmp(id, "new-", 4U) != 0)
		return NULL;
	hash = order_hash_str(id);
	mask = order->became_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct order_became_entry *entry;

		entry = &order->became[pos];
		if (entry->used == 0)
			return NULL;
		if (entry->hash == hash && strcmp(entry->from, id) == 0)
			return entry->to;
		pos = (pos + 1U) & mask;
	}
}

/* Follows became mappings to the final identifier for id. */
static const char *
order_resolve(
	const struct cl_order *order,
	const char *id)
{
	const char *cur;
	const char *next;
	size_t steps;

	if (id == NULL)
		return NULL;
	cur = id;
	for (steps = 0U; steps <= order->became_count; steps++) {
		next = order_became_lookup_one(order, cur);
		if (next == NULL)
			return cur;
		cur = next;
	}
	return cur;
}

/* Doubles order->became capacity and rehashes mappings. */
static int
order_became_grow(
	struct cl_order *order)
{
	size_t new_cap;
	struct order_became_entry *new_tbl;
	size_t idx;
	size_t mask;

	new_cap = order->became_cap == 0U ? 32U : order->became_cap * 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < order->became_cap; idx++) {
		size_t pos;

		if (order->became[idx].used == 0)
			continue;
		pos = (size_t)order->became[idx].hash & mask;
		while (new_tbl[pos].used != 0)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = order->became[idx];
	}
	free(order->became);
	order->became = new_tbl;
	order->became_cap = new_cap;
	return 0;
}

/* Inserts a validated from -> to became mapping. */
static int
order_became_insert(
	struct cl_order *order,
	const char *from,
	const char *to)
{
	char *from_dup;
	char *to_dup;
	uint64_t hash;
	size_t mask;
	size_t pos;
	int error;

	if ((order->became_count + 1U) * 2U > order->became_cap) {
		error = order_became_grow(order);
		if (error != 0)
			return error;
	}
	from_dup = order_strdup(from);
	to_dup = order_strdup(to);
	if (from_dup == NULL || to_dup == NULL) {
		free(from_dup);
		free(to_dup);
		return ENOMEM;
	}
	hash = order_hash_str(from);
	mask = order->became_cap - 1U;
	pos = (size_t)hash & mask;
	while (order->became[pos].used != 0)
		pos = (pos + 1U) & mask;
	order->became[pos].from = from_dup;
	order->became[pos].to = to_dup;
	order->became[pos].hash = hash;
	order->became[pos].used = 1;
	order->became_count++;
	return 0;
}

/* Increments the count of "new-" ids pointing to target. */
static int
order_target_add(
	struct cl_order *order,
	const char *target,
	size_t delta)
{
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;

	if (order->target_cap == 0U || (order->target_used + 1U) * 10U > order->target_cap * 7U) {
		size_t new_cap;
		struct order_target_slot *new_tbl;
		size_t idx;

		new_cap = order->target_cap == 0U ? 32U : order->target_cap;
		while ((order->target_count + 1U) * 10U > new_cap * 7U)
			new_cap *= 2U;
		new_tbl = calloc(new_cap, sizeof(*new_tbl));
		if (new_tbl == NULL)
			return ENOMEM;
		mask = new_cap - 1U;
		for (idx = 0U; idx < order->target_cap; idx++) {
			if (order->targets[idx].state != 1)
				continue;
			pos = (size_t)order->targets[idx].hash & mask;
			while (new_tbl[pos].state == 1)
				pos = (pos + 1U) & mask;
			new_tbl[pos] = order->targets[idx];
		}
		free(order->targets);
		order->targets = new_tbl;
		order->target_cap = new_cap;
		order->target_used = order->target_count;
	}

	hash = order_hash_str(target);
	mask = order->target_cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct order_target_slot *slot;

		slot = &order->targets[pos];
		if (slot->state == 0) {
			char *dup;

			dup = order_strdup(target);
			if (dup == NULL)
				return ENOMEM;
			if (have_tomb != 0)
				pos = tomb;
			else
				order->target_used++;
			order->targets[pos].target = dup;
			order->targets[pos].hash = hash;
			order->targets[pos].count = delta;
			order->targets[pos].state = 1;
			order->target_count++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 && slot->hash == hash && strcmp(slot->target, target) == 0) {
			slot->count += delta;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Decrements the count of "new-" ids pointing to target. */
static void
order_target_sub(
	struct cl_order *order,
	const char *target,
	size_t delta)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (order->target_cap == 0U)
		return;
	hash = order_hash_str(target);
	mask = order->target_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct order_target_slot *slot;

		slot = &order->targets[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->target, target) == 0) {
			if (slot->count > delta) {
				slot->count -= delta;
			} else {
				free(slot->target);
				slot->target = NULL;
				slot->count = 0U;
				slot->state = 2;
				order->target_count--;
			}
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Returns how many "new-" identifiers currently resolve to target. */
static size_t
order_target_count(
	const struct cl_order *order,
	const char *target)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (order->target_cap == 0U)
		return 0U;
	hash = order_hash_str(target);
	mask = order->target_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct order_target_slot *slot;

		slot = &order->targets[pos];
		if (slot->state == 0)
			return 0U;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->target, target) == 0)
			return slot->count;
		pos = (pos + 1U) & mask;
	}
}

/* Ensures seq_map has capacity for need used slots. */
static int
order_seq_grow(
	struct cl_order *order,
	size_t need)
{
	size_t new_cap;
	struct order_seq_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (order->seq_cap > 0U && need * 10U <= order->seq_cap * 7U)
		return 0;
	new_cap = order->seq_cap == 0U ? 64U : order->seq_cap;
	while ((order->seq_count + 1U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < order->seq_cap; idx++) {
		size_t pos;

		if (order->seq_map[idx].state != 1)
			continue;
		pos = (size_t)order_hash_u64(order->seq_map[idx].seq) & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = order->seq_map[idx];
	}
	free(order->seq_map);
	order->seq_map = new_tbl;
	order->seq_cap = new_cap;
	order->seq_used = order->seq_count;
	return 0;
}

/* Looks up a queued change entry by sequence number. */
static struct order_entry *
order_seq_find(
	const struct cl_order *order,
	uint64_t seq)
{
	size_t mask;
	size_t pos;

	if (order->seq_cap == 0U)
		return NULL;
	mask = order->seq_cap - 1U;
	pos = (size_t)order_hash_u64(seq) & mask;
	for (;;) {
		const struct order_seq_slot *slot;

		slot = &order->seq_map[pos];
		if (slot->state == 0)
			return NULL;
		if (slot->state == 1 && slot->seq == seq)
			return slot->entry;
		pos = (pos + 1U) & mask;
	}
}

/* Inserts a seq -> entry mapping into order->seq_map. */
static int
order_seq_insert(
	struct cl_order *order,
	uint64_t seq,
	struct order_entry *entry)
{
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = order_seq_grow(order, order->seq_used + 1U);
	if (error != 0)
		return error;
	mask = order->seq_cap - 1U;
	pos = (size_t)order_hash_u64(seq) & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct order_seq_slot *slot;

		slot = &order->seq_map[pos];
		if (slot->state == 0) {
			if (have_tomb != 0)
				pos = tomb;
			else
				order->seq_used++;
			order->seq_map[pos].seq = seq;
			order->seq_map[pos].entry = entry;
			order->seq_map[pos].state = 1;
			order->seq_count++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 && slot->seq == seq) {
			slot->entry = entry;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes seq from order->seq_map. */
static void
order_seq_remove(
	struct cl_order *order,
	uint64_t seq)
{
	size_t mask;
	size_t pos;

	if (order->seq_cap == 0U)
		return;
	mask = order->seq_cap - 1U;
	pos = (size_t)order_hash_u64(seq) & mask;
	for (;;) {
		struct order_seq_slot *slot;

		slot = &order->seq_map[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->seq == seq) {
			slot->state = 2;
			slot->entry = NULL;
			order->seq_count--;
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Ensures obj_map has capacity for need used slots. */
static int
order_obj_grow(
	struct cl_order *order,
	size_t need)
{
	size_t new_cap;
	struct order_obj_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (order->obj_cap > 0U && need * 10U <= order->obj_cap * 7U)
		return 0;
	new_cap = order->obj_cap == 0U ? 64U : order->obj_cap;
	while ((order->obj_count + 1U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < order->obj_cap; idx++) {
		size_t pos;

		if (order->obj_map[idx].state != 1)
			continue;
		pos = (size_t)order->obj_map[idx].hash & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = order->obj_map[idx];
	}
	free(order->obj_map);
	order->obj_map = new_tbl;
	order->obj_cap = new_cap;
	order->obj_used = order->obj_count;
	return 0;
}

/* Finds an order_obj by resolved object identifier. */
static struct order_obj *
order_obj_find(
	const struct cl_order *order,
	const char *key)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (order->obj_cap == 0U || key == NULL)
		return NULL;
	hash = order_hash_str(key);
	mask = order->obj_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct order_obj_slot *slot;

		slot = &order->obj_map[pos];
		if (slot->state == 0)
			return NULL;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->key, key) == 0)
			return slot->obj;
		pos = (pos + 1U) & mask;
	}
}

/* Finds or creates an order_obj entry for resolved identifier key. */
static int
order_obj_ensure(
	struct cl_order *order,
	const char *key,
	struct order_obj **out)
{
	struct order_obj *obj;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	*out = NULL;
	obj = order_obj_find(order, key);
	if (obj != NULL) {
		*out = obj;
		return 0;
	}
	error = order_obj_grow(order, order->obj_used + 1U);
	if (error != 0)
		return error;
	obj = calloc(1U, sizeof(*obj));
	if (obj == NULL)
		return ENOMEM;
	obj->object = order_strdup(key);
	if (obj->object == NULL) {
		free(obj);
		return ENOMEM;
	}
	hash = order_hash_str(key);
	obj->hash = hash;

	mask = order->obj_cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct order_obj_slot *slot;

		slot = &order->obj_map[pos];
		if (slot->state == 0) {
			if (have_tomb != 0)
				pos = tomb;
			else
				order->obj_used++;
			order->obj_map[pos].key = obj->object;
			order->obj_map[pos].hash = hash;
			order->obj_map[pos].obj = obj;
			order->obj_map[pos].state = 1;
			order->obj_count++;
			*out = obj;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes key from order->obj_map and frees empty order_obj when requested. */
static void
order_obj_remove(
	struct cl_order *order,
	const char *key)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (order->obj_cap == 0U || key == NULL)
		return;
	hash = order_hash_str(key);
	mask = order->obj_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct order_obj_slot *slot;

		slot = &order->obj_map[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->key, key) == 0) {
			struct order_obj *obj;

			obj = slot->obj;
			slot->state = 2;
			slot->key = NULL;
			slot->obj = NULL;
			order->obj_count--;
			if (obj->count == 0U) {
				free(obj->entries);
				free(obj->object);
				free(obj);
			}
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Grows a (parent, folded name) hash map when load exceeds 70%. */
static int
order_name_map_grow(
	struct order_name_slot **tbl,
	size_t *cap,
	size_t count,
	size_t *used,
	size_t need)
{
	size_t new_cap;
	struct order_name_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (*cap > 0U && need * 10U <= (*cap) * 7U)
		return 0;
	new_cap = *cap == 0U ? 64U : *cap;
	while ((count + 1U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < *cap; idx++) {
		size_t pos;

		if ((*tbl)[idx].state != 1)
			continue;
		pos = (size_t)(*tbl)[idx].hash & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = (*tbl)[idx];
	}
	free(*tbl);
	*tbl = new_tbl;
	*cap = new_cap;
	*used = count;
	return 0;
}

/* Inserts entry into a (parent, folded name) bucket. */
static int
order_name_map_add(
	struct order_name_slot **tbl,
	size_t *cap,
	size_t *count,
	size_t *used,
	const char *parent,
	const char *name,
	struct order_entry *entry)
{
	char *folded;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = order_name_map_grow(tbl, cap, *count, used, *used + 1U);
	if (error != 0)
		return error;
	folded = order_fold_dup(name);
	if (folded == NULL)
		return ENOMEM;
	hash = order_hash_name_key(parent, folded);
	mask = *cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct order_name_slot *slot;

		slot = &(*tbl)[pos];
		if (slot->state == 0) {
			char *parent_dup;

			parent_dup = order_strdup(parent);
			if (parent_dup == NULL) {
				free(folded);
				return ENOMEM;
			}
			if (have_tomb != 0)
				pos = tomb;
			else
				(*used)++;
			slot = &(*tbl)[pos];
			slot->items = malloc(sizeof(*slot->items));
			if (slot->items == NULL) {
				free(parent_dup);
				free(folded);
				return ENOMEM;
			}
			slot->parent = parent_dup;
			slot->folded_name = folded;
			slot->hash = hash;
			slot->items[0] = entry;
			slot->count = 1U;
			slot->cap = 1U;
			slot->state = 1;
			(*count)++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 &&
			   slot->hash == hash &&
			   strcmp(slot->parent, parent) == 0 &&
			   strcmp(slot->folded_name, folded) == 0) {
			size_t idx;

			free(folded);
			for (idx = 0U; idx < slot->count; idx++) {
				if (slot->items[idx] == entry)
					return 0;
			}
			if (slot->count == slot->cap) {
				struct order_entry **grown;
				size_t new_cap;

				new_cap = slot->cap * 2U;
				grown = realloc(slot->items, new_cap * sizeof(*grown));
				if (grown == NULL)
					return ENOMEM;
				slot->items = grown;
				slot->cap = new_cap;
			}
			slot->items[slot->count++] = entry;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes entry from a (parent, folded name) bucket. */
static void
order_name_map_remove(
	struct order_name_slot *tbl,
	size_t cap,
	size_t *count,
	const char *parent,
	const char *name,
	struct order_entry *entry)
{
	char *folded;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t idx;

	if (cap == 0U || parent == NULL || name == NULL)
		return;
	folded = order_fold_dup(name);
	if (folded == NULL)
		return;
	hash = order_hash_name_key(parent, folded);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct order_name_slot *slot;

		slot = &tbl[pos];
		if (slot->state == 0) {
			free(folded);
			return;
		}
		if (slot->state == 1 &&
		    slot->hash == hash &&
		    strcmp(slot->parent, parent) == 0 &&
		    strcmp(slot->folded_name, folded) == 0) {
			free(folded);
			for (idx = 0U; idx < slot->count; idx++) {
				if (slot->items[idx] == entry) {
					slot->items[idx] = slot->items[slot->count - 1U];
					slot->count--;
					break;
				}
			}
			if (slot->count == 0U) {
				free(slot->parent);
				free(slot->folded_name);
				free(slot->items);
				slot->parent = NULL;
				slot->folded_name = NULL;
				slot->items = NULL;
				slot->cap = 0U;
				slot->state = 2;
				(*count)--;
			}
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Looks up a (parent, folded name) bucket without allocating memory. */
static const struct order_name_slot *
order_name_map_find(
	const struct order_name_slot *tbl,
	size_t cap,
	const char *parent,
	const char *name)
{
	char stack_buf[256];
	char *folded;
	int heap_used;
	size_t len;
	size_t idx;
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (cap == 0U || parent == NULL || name == NULL)
		return NULL;
	len = strlen(name);
	heap_used = 0;
	if (len + 1U <= sizeof(stack_buf)) {
		folded = stack_buf;
	} else {
		folded = malloc(len + 1U);
		if (folded == NULL)
			return NULL;
		heap_used = 1;
	}
	for (idx = 0U; idx < len; idx++)
		folded[idx] = (char)order_ascii_lower((unsigned char)name[idx]);
	folded[len] = '\0';

	hash = order_hash_name_key(parent, folded);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct order_name_slot *slot;

		slot = &tbl[pos];
		if (slot->state == 0) {
			if (heap_used != 0)
				free(folded);
			return NULL;
		}
		if (slot->state == 1 &&
		    slot->hash == hash &&
		    strcmp(slot->parent, parent) == 0 &&
		    strcmp(slot->folded_name, folded) == 0) {
			if (heap_used != 0)
				free(folded);
			return slot;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Grows an identifier-keyed bucket hash map when load exceeds 70%. */
static int
order_id_map_grow(
	struct order_id_slot **tbl,
	size_t *cap,
	size_t count,
	size_t *used,
	size_t need)
{
	size_t new_cap;
	struct order_id_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (*cap > 0U && need * 10U <= (*cap) * 7U)
		return 0;
	new_cap = *cap == 0U ? 64U : *cap;
	while ((count + 1U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < *cap; idx++) {
		size_t pos;

		if ((*tbl)[idx].state != 1)
			continue;
		pos = (size_t)(*tbl)[idx].hash & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = (*tbl)[idx];
	}
	free(*tbl);
	*tbl = new_tbl;
	*cap = new_cap;
	*used = count;
	return 0;
}

/* Inserts entry into an identifier-keyed bucket. */
static int
order_id_map_add(
	struct order_id_slot **tbl,
	size_t *cap,
	size_t *count,
	size_t *used,
	const char *id,
	struct order_entry *entry)
{
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = order_id_map_grow(tbl, cap, *count, used, *used + 1U);
	if (error != 0)
		return error;
	hash = order_hash_str(id);
	mask = *cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct order_id_slot *slot;

		slot = &(*tbl)[pos];
		if (slot->state == 0) {
			char *id_dup;

			id_dup = order_strdup(id);
			if (id_dup == NULL)
				return ENOMEM;
			if (have_tomb != 0)
				pos = tomb;
			else
				(*used)++;
			slot = &(*tbl)[pos];
			slot->items = malloc(sizeof(*slot->items));
			if (slot->items == NULL) {
				free(id_dup);
				return ENOMEM;
			}
			slot->id = id_dup;
			slot->hash = hash;
			slot->items[0] = entry;
			slot->count = 1U;
			slot->cap = 1U;
			slot->state = 1;
			(*count)++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 && slot->hash == hash && strcmp(slot->id, id) == 0) {
			size_t idx;

			for (idx = 0U; idx < slot->count; idx++) {
				if (slot->items[idx] == entry)
					return 0;
			}
			if (slot->count == slot->cap) {
				struct order_entry **grown;
				size_t new_cap;

				new_cap = slot->cap * 2U;
				grown = realloc(slot->items, new_cap * sizeof(*grown));
				if (grown == NULL)
					return ENOMEM;
				slot->items = grown;
				slot->cap = new_cap;
			}
			slot->items[slot->count++] = entry;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes entry from an identifier-keyed bucket. */
static void
order_id_map_remove(
	struct order_id_slot *tbl,
	size_t cap,
	size_t *count,
	const char *id,
	struct order_entry *entry)
{
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t idx;

	if (cap == 0U || id == NULL)
		return;
	hash = order_hash_str(id);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct order_id_slot *slot;

		slot = &tbl[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->id, id) == 0) {
			for (idx = 0U; idx < slot->count; idx++) {
				if (slot->items[idx] == entry) {
					slot->items[idx] = slot->items[slot->count - 1U];
					slot->count--;
					break;
				}
			}
			if (slot->count == 0U) {
				free(slot->id);
				free(slot->items);
				slot->id = NULL;
				slot->items = NULL;
				slot->cap = 0U;
				slot->state = 2;
				(*count)--;
			}
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Looks up an identifier-keyed bucket. */
static const struct order_id_slot *
order_id_map_find(
	const struct order_id_slot *tbl,
	size_t cap,
	const char *id)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (cap == 0U || id == NULL)
		return NULL;
	hash = order_hash_str(id);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct order_id_slot *slot;

		slot = &tbl[pos];
		if (slot->state == 0)
			return NULL;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->id, id) == 0)
			return slot;
		pos = (pos + 1U) & mask;
	}
}

/* Releases owned strings inside a cl_edit structure. */
static void
order_free_edit_fields(
	struct cl_edit *edit)
{
	unsigned idx;

	free(edit->parent);
	free(edit->name);
	free(edit->version);
	free(edit->replaces);
	free(edit->replaces_version);
	for (idx = 0U; idx < CL_SENT_MAX; idx++) {
		free(edit->sent[idx].parent);
		free(edit->sent[idx].name);
		free(edit->sent[idx].version);
	}
	memset(edit, 0, sizeof(*edit));
}

/* Frees a single order_entry and all strings it owns. */
static void
order_free_entry(
	struct order_entry *entry)
{
	if (entry == NULL)
		return;
	free((char *)entry->change.object);
	order_free_edit_fields(&entry->edit_copy);
	free(entry->eff_parent);
	free(entry->eff_name);
	free(entry->eff_replaces);
	free(entry);
}

/* Deep-copies a cl_edit structure. */
static int
order_copy_edit(
	const struct cl_edit *src,
	struct cl_edit *dst)
{
	unsigned idx;
	int error;

	memset(dst, 0, sizeof(*dst));
	dst->op = src->op;
	dst->folder = src->folder;
	dst->modified = src->modified;
	dst->tree = src->tree;
	dst->early = src->early;
	if (src->sent_count > CL_SENT_MAX)
		return EINVAL;

	error = 0;
	dst->parent = order_strdup_opt(src->parent, &error);
	if (error == 0)
		dst->name = order_strdup_opt(src->name, &error);
	if (error == 0)
		dst->version = order_strdup_opt(src->version, &error);
	if (error == 0)
		dst->replaces = order_strdup_opt(src->replaces, &error);
	if (error == 0)
		dst->replaces_version = order_strdup_opt(src->replaces_version, &error);
	for (idx = 0U; error == 0 && idx < src->sent_count; idx++) {
		dst->sent[idx].parent = order_strdup_opt(src->sent[idx].parent, &error);
		if (error == 0)
			dst->sent[idx].name = order_strdup_opt(src->sent[idx].name, &error);
		if (error == 0)
			dst->sent[idx].version = order_strdup_opt(src->sent[idx].version, &error);
		if (error == 0)
			dst->sent_count++;
	}
	if (error != 0) {
		order_free_edit_fields(dst);
		return error;
	}
	return 0;
}

/* Deep-copies a cl_change and its patch edit into a new order_entry. */
static int
order_copy_entry(
	const struct cl_change *src,
	struct order_entry **out)
{
	struct order_entry *entry;
	char *obj_dup;
	int error;

	*out = NULL;
	entry = calloc(1U, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	obj_dup = order_strdup(src->object);
	if (obj_dup == NULL) {
		free(entry);
		return ENOMEM;
	}
	error = order_copy_edit(src->edit, &entry->edit_copy);
	if (error != 0) {
		free(obj_dup);
		free(entry);
		return error;
	}
	entry->change.seq = src->seq;
	entry->change.object = obj_dup;
	entry->change.edit = &entry->edit_copy;
	entry->change.size = src->size;
	entry->change.sending = src->sending;
	entry->change.held = src->held;
	*out = entry;
	return 0;
}

/* Detaches entry from target_name_map, inside_map, replaces_map, and sent_name_map. */
static void
order_detach_entry_indexes(
	struct cl_order *order,
	struct order_entry *entry)
{
	unsigned idx;

	if (entry->eff_parent != NULL && entry->eff_name != NULL) {
		order_name_map_remove(order->target_name_map,
				      order->target_name_cap,
				      &order->target_name_count,
				      entry->eff_parent,
				      entry->eff_name,
				      entry);
	}
	if (entry->eff_parent != NULL) {
		order_id_map_remove(order->inside_map,
				    order->inside_cap,
				    &order->inside_count,
				    entry->eff_parent,
				    entry);
	}
	if (entry->eff_replaces != NULL) {
		order_id_map_remove(order->replaces_map,
				    order->replaces_cap,
				    &order->replaces_count,
				    entry->eff_replaces,
				    entry);
	}
	if (entry->edit_copy.op == CL_MAKE) {
		for (idx = 0U; idx < entry->edit_copy.sent_count; idx++) {
			const struct cl_sent *s;

			s = &entry->edit_copy.sent[idx];
			if (s->parent != NULL && s->parent[0] != '\0' &&
			    s->name != NULL && s->name[0] != '\0') {
				order_name_map_remove(order->sent_name_map,
						      order->sent_name_cap,
						      &order->sent_name_count,
						      order_resolve(order, s->parent),
						      s->name,
						      entry);
			}
		}
	}
}

/* Indexes entry's replaces target and MAKE sent names. */
static int
order_attach_sent_and_replaces(
	struct cl_order *order,
	struct order_entry *entry)
{
	unsigned idx;
	int error;

	free(entry->eff_replaces);
	entry->eff_replaces = NULL;
	if (entry->edit_copy.replaces != NULL && entry->edit_copy.replaces[0] != '\0') {
		entry->eff_replaces = order_strdup(order_resolve(order, entry->edit_copy.replaces));
		if (entry->eff_replaces == NULL)
			return ENOMEM;
		error = order_id_map_add(&order->replaces_map,
					 &order->replaces_cap,
					 &order->replaces_count,
					 &order->replaces_used,
					 entry->eff_replaces,
					 entry);
		if (error != 0)
			return error;
	}
	if (entry->edit_copy.op == CL_MAKE) {
		for (idx = 0U; idx < entry->edit_copy.sent_count; idx++) {
			const struct cl_sent *s;

			s = &entry->edit_copy.sent[idx];
			if (s->parent != NULL && s->parent[0] != '\0' &&
			    s->name != NULL && s->name[0] != '\0') {
				error = order_name_map_add(&order->sent_name_map,
							   &order->sent_name_cap,
							   &order->sent_name_count,
							   &order->sent_name_used,
							   order_resolve(order, s->parent),
							   s->name,
							   entry);
				if (error != 0)
					return error;
			}
		}
	}
	return 0;
}

/* Recomputes effective (parent, name) across obj->entries and refreshes target_name_map and inside_map. */
static int
order_reindex_object(
	struct cl_order *order,
	struct order_obj *obj)
{
	const char *svc_parent;
	const char *svc_name;
	const char *cur_parent;
	const char *cur_name;
	size_t idx;
	int error;

	svc_parent = NULL;
	svc_name = NULL;
	if (order->view.at(order->view.context, obj->object, &svc_parent, &svc_name) == 0) {
		if (svc_parent != NULL && svc_parent[0] != '\0')
			cur_parent = order_resolve(order, svc_parent);
		else
			cur_parent = NULL;
		if (svc_name != NULL && svc_name[0] != '\0')
			cur_name = svc_name;
		else
			cur_name = NULL;
	} else {
		cur_parent = NULL;
		cur_name = NULL;
	}

	for (idx = 0U; idx < obj->count; idx++) {
		struct order_entry *entry;
		const struct cl_edit *ed;
		char *new_p;
		char *new_n;

		entry = obj->entries[idx];
		if (entry->eff_parent != NULL && entry->eff_name != NULL) {
			order_name_map_remove(order->target_name_map,
					      order->target_name_cap,
					      &order->target_name_count,
					      entry->eff_parent,
					      entry->eff_name,
					      entry);
		}
		if (entry->eff_parent != NULL) {
			order_id_map_remove(order->inside_map,
					    order->inside_cap,
					    &order->inside_count,
					    entry->eff_parent,
					    entry);
		}

		ed = &entry->edit_copy;
		if (ed->op == CL_MAKE) {
			cur_parent = (ed->parent != NULL && ed->parent[0] != '\0')
				? order_resolve(order, ed->parent) : NULL;
			cur_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name : NULL;
		} else if (ed->op == CL_CONTENT || ed->op == CL_MOVE) {
			if (ed->parent != NULL && ed->parent[0] != '\0')
				cur_parent = order_resolve(order, ed->parent);
			if (ed->name != NULL && ed->name[0] != '\0')
				cur_name = ed->name;
		} else if (ed->op == CL_REMOVE) {
			cur_parent = NULL;
			cur_name = NULL;
		}

		new_p = NULL;
		new_n = NULL;
		if (ed->op != CL_REMOVE && cur_parent != NULL) {
			new_p = order_strdup(cur_parent);
			if (new_p == NULL)
				return ENOMEM;
			if (cur_name != NULL) {
				new_n = order_strdup(cur_name);
				if (new_n == NULL) {
					free(new_p);
					return ENOMEM;
				}
			}
		}
		free(entry->eff_parent);
		free(entry->eff_name);
		entry->eff_parent = new_p;
		entry->eff_name = new_n;

		if (entry->eff_parent != NULL) {
			error = order_id_map_add(&order->inside_map,
						 &order->inside_cap,
						 &order->inside_count,
						 &order->inside_used,
						 entry->eff_parent,
						 entry);
			if (error != 0)
				return error;
			if (entry->eff_name != NULL) {
				error = order_name_map_add(&order->target_name_map,
							   &order->target_name_cap,
							   &order->target_name_count,
							   &order->target_name_used,
							   entry->eff_parent,
							   entry->eff_name,
							   entry);
				if (error != 0)
					return error;
			}
		}
	}

	return 0;
}

/* Inserts entry into obj->entries keeping ascending seq order. */
static int
order_obj_insert_entry(
	struct order_obj *obj,
	struct order_entry *entry)
{
	size_t idx;

	if (obj->count == obj->cap) {
		struct order_entry **grown;
		size_t new_cap;

		new_cap = obj->cap == 0U ? 4U : obj->cap * 2U;
		grown = realloc(obj->entries, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		obj->entries = grown;
		obj->cap = new_cap;
	}
	idx = obj->count;
	while (idx > 0U && obj->entries[idx - 1U]->change.seq > entry->change.seq) {
		obj->entries[idx] = obj->entries[idx - 1U];
		idx--;
	}
	obj->entries[idx] = entry;
	obj->count++;
	return 0;
}

/* Removes entry from obj->entries while preserving ascending seq order. */
static void
order_obj_remove_entry(
	struct order_obj *obj,
	struct order_entry *entry)
{
	size_t idx;

	for (idx = 0U; idx < obj->count; idx++) {
		if (obj->entries[idx] == entry) {
			if (idx + 1U < obj->count) {
				memmove(&obj->entries[idx],
					&obj->entries[idx + 1U],
					(obj->count - idx - 1U) * sizeof(obj->entries[0]));
			}
			obj->count--;
			return;
		}
	}
}

/* Computes object's (parent, name) before up_to_seq and its destination after edit. */
static void
order_compute_dest_at(
	const struct cl_order *order,
	const struct order_obj *obj,
	const struct cl_edit *edit,
	uint64_t up_to_seq,
	const char **dest_parent_out,
	const char **dest_name_out,
	const char **cur_parent_out,
	const char **cur_name_out)
{
	const char *svc_parent;
	const char *svc_name;
	const char *cur_parent;
	const char *cur_name;
	size_t idx;

	cur_parent = NULL;
	cur_name = NULL;
	if (order->view.at(order->view.context, obj->object, &svc_parent, &svc_name) == 0) {
		if (svc_parent != NULL && svc_parent[0] != '\0')
			cur_parent = order_resolve(order, svc_parent);
		if (svc_name != NULL && svc_name[0] != '\0')
			cur_name = svc_name;
	}

	for (idx = 0U; idx < obj->count; idx++) {
		const struct order_entry *e;
		const struct cl_edit *ed;

		e = obj->entries[idx];
		if (e->change.seq >= up_to_seq)
			break;
		ed = &e->edit_copy;
		if (ed->op == CL_MAKE) {
			cur_parent = (ed->parent != NULL && ed->parent[0] != '\0')
				? order_resolve(order, ed->parent) : NULL;
			cur_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name : NULL;
		} else if (ed->op == CL_CONTENT || ed->op == CL_MOVE) {
			if (ed->parent != NULL && ed->parent[0] != '\0')
				cur_parent = order_resolve(order, ed->parent);
			if (ed->name != NULL && ed->name[0] != '\0')
				cur_name = ed->name;
		} else if (ed->op == CL_REMOVE) {
			cur_parent = NULL;
			cur_name = NULL;
		}
	}

	if (cur_parent_out != NULL)
		*cur_parent_out = cur_parent;
	if (cur_name_out != NULL)
		*cur_name_out = cur_name;

	if (edit->op == CL_MAKE) {
		*dest_parent_out = (edit->parent != NULL && edit->parent[0] != '\0')
			? order_resolve(order, edit->parent) : NULL;
		*dest_name_out = (edit->name != NULL && edit->name[0] != '\0') ? edit->name : NULL;
	} else {
		*dest_parent_out = (edit->parent != NULL && edit->parent[0] != '\0')
			? order_resolve(order, edit->parent) : cur_parent;
		*dest_name_out = (edit->name != NULL && edit->name[0] != '\0') ? edit->name : cur_name;
	}
}

/* Finds the seq of the CL_MAKE creating parent_id, if present in order. */
static uint64_t
order_find_parent_make(
	const struct cl_order *order,
	const char *parent_id,
	int *found_out)
{
	const struct order_obj *pobj;
	size_t idx;

	*found_out = 0;
	pobj = order_obj_find(order, parent_id);
	if (pobj == NULL)
		return 0ULL;
	for (idx = 0U; idx < pobj->count; idx++) {
		if (pobj->entries[idx]->edit_copy.op == CL_MAKE) {
			*found_out = 1;
			return pobj->entries[idx]->change.seq;
		}
	}
	return 0ULL;
}

/*
 * Finds the earliest vacating change (or earlier MAKE sent clash) for
 * (dest_parent, dest_name) in (min_seq, max_seq), ignoring blockers with held == 2.
 */
static uint64_t
order_find_slot_wait(
	struct cl_order *order,
	struct order_obj *self_obj,
	const char *self_id,
	const char *dest_parent,
	const char *dest_name,
	uint64_t min_seq,
	uint64_t max_seq)
{
	uint64_t gen;
	uint64_t best;
	struct order_obj **cands;
	size_t cand_count;
	size_t cand_cap;
	size_t at;
	const char *holder_id;
	const struct order_name_slot *slot;
	size_t idx;

	order->visit_gen++;
	gen = order->visit_gen;
	best = 0ULL;
	cands = NULL;
	cand_count = 0U;
	cand_cap = 0U;

	/* Collects candidates from the service's current holder list at (dest_parent, dest_name). */
	at = 0U;
	while (order->view.holder(order->view.context, dest_parent, dest_name, &at, &holder_id) == 0) {
		const char *res_h;
		struct order_obj *hobj;

		res_h = order_resolve(order, holder_id);
		if (strcmp(res_h, self_id) == 0)
			continue;
		hobj = order_obj_find(order, res_h);
		if (hobj == NULL || hobj->visit_gen == gen)
			continue;
		hobj->visit_gen = gen;
		if (cand_count == cand_cap) {
			struct order_obj **grown;
			size_t new_cap;

			new_cap = cand_cap == 0U ? 8U : cand_cap * 2U;
			grown = realloc(cands, new_cap * sizeof(*grown));
			if (grown == NULL) {
				free(cands);
				return UINT64_MAX;
			}
			cands = grown;
			cand_cap = new_cap;
		}
		cands[cand_count++] = hobj;
	}

	/* Collects candidates from indexed MAKE/MOVE/CONTENT targeting (dest_parent, dest_name). */
	slot = order_name_map_find(order->target_name_map,
				   order->target_name_cap,
				   dest_parent,
				   dest_name);
	if (slot != NULL) {
		for (idx = 0U; idx < slot->count; idx++) {
			struct order_entry *ce;
			struct order_obj *cobj;

			ce = slot->items[idx];
			if (ce->change.seq >= max_seq)
				continue;
			cobj = ce->owner;
			if (cobj == self_obj || cobj->visit_gen == gen)
				continue;
			cobj->visit_gen = gen;
			if (cand_count == cand_cap) {
				struct order_obj **grown;
				size_t new_cap;

				new_cap = cand_cap == 0U ? 8U : cand_cap * 2U;
				grown = realloc(cands, new_cap * sizeof(*grown));
				if (grown == NULL) {
					free(cands);
					return UINT64_MAX;
				}
				cands = grown;
				cand_cap = new_cap;
			}
			cands[cand_count++] = cobj;
		}
	}

	/* Simulates each candidate from service state to find its last vacating change. */
	for (idx = 0U; idx < cand_count; idx++) {
		struct order_obj *o;
		const char *svc_p;
		const char *svc_n;
		int in_slot;
		struct order_entry *last_vacate;
		size_t j;

		o = cands[idx];
		in_slot = 0;
		if (order->view.at(order->view.context, o->object, &svc_p, &svc_n) == 0) {
			if (svc_p != NULL && svc_n != NULL &&
			    strcmp(order_resolve(order, svc_p), dest_parent) == 0 &&
			    cl_name_same_folded(svc_n, dest_name) != 0)
				in_slot = 1;
		}

		last_vacate = NULL;
		for (j = 0U; j < o->count; j++) {
			struct order_entry *e;
			int now_in;

			e = o->entries[j];
			if (e->change.seq >= max_seq)
				break;
			if (e->edit_copy.op == CL_REMOVE) {
				if (in_slot != 0)
					last_vacate = e;
				in_slot = 0;
			} else {
				now_in = (e->eff_parent != NULL && e->eff_name != NULL &&
					  strcmp(e->eff_parent, dest_parent) == 0 &&
					  cl_name_same_folded(e->eff_name, dest_name) != 0) ? 1 : 0;
				if (in_slot != 0 && now_in == 0)
					last_vacate = e;
				in_slot = now_in;
			}
		}

		if (last_vacate != NULL &&
		    last_vacate->change.seq > min_seq &&
		    last_vacate->change.held != 2U) {
			if (best == 0ULL || last_vacate->change.seq < best)
				best = last_vacate->change.seq;
		}
	}
	free(cands);

	/* Also checks earlier MAKEs whose uncertain sent history names (dest_parent, dest_name). */
	slot = order_name_map_find(order->sent_name_map,
				   order->sent_name_cap,
				   dest_parent,
				   dest_name);
	if (slot != NULL) {
		for (idx = 0U; idx < slot->count; idx++) {
			struct order_entry *me;

			me = slot->items[idx];
			if (me->owner == self_obj)
				continue;
			if (me->change.seq <= min_seq || me->change.seq >= max_seq)
				continue;
			if (me->change.held == 2U)
				continue;
			if (best == 0ULL || me->change.seq < best)
				best = me->change.seq;
		}
	}

	return best;
}

/*
 * Finds an earlier change on any item inside folder (or recursively beneath it),
 * guarding against service-only cycles with visited tracking.
 */
static uint64_t
order_find_inside_wait(
	struct cl_order *order,
	const char *folder,
	int recursive,
	uint64_t min_seq,
	uint64_t max_seq,
	int allow_held)
{
	char **queue;
	size_t q_head;
	size_t q_tail;
	size_t q_cap;
	struct order_id_slot *vis;
	size_t vis_cap;
	size_t vis_count;
	size_t vis_used;
	uint64_t best;

	queue = NULL;
	q_head = 0U;
	q_tail = 0U;
	q_cap = 0U;
	vis = NULL;
	vis_cap = 0U;
	vis_count = 0U;
	vis_used = 0U;
	best = 0ULL;

	{
		char *root_dup;

		root_dup = order_strdup(folder);
		if (root_dup == NULL)
			return UINT64_MAX;
		queue = malloc(8U * sizeof(*queue));
		if (queue == NULL) {
			free(root_dup);
			return UINT64_MAX;
		}
		q_cap = 8U;
		queue[q_tail++] = root_dup;
		if (order_id_map_add(&vis, &vis_cap, &vis_count, &vis_used, root_dup, NULL) != 0) {
			free(queue[0]);
			free(queue);
			return UINT64_MAX;
		}
	}

	while (q_head < q_tail) {
		const char *cur;
		size_t at;
		const char *child_id;
		const struct order_id_slot *in_slot;
		size_t idx;

		cur = queue[q_head++];

		/* Scans direct children reported by the service list. */
		at = 0U;
		while (order->view.inside(order->view.context, cur, &at, &child_id) == 0) {
			const char *res_child;
			struct order_obj *cobj;

			res_child = order_resolve(order, child_id);
			if (strcmp(res_child, folder) == 0)
				continue;
			cobj = order_obj_find(order, res_child);
			if (cobj != NULL) {
				for (idx = 0U; idx < cobj->count; idx++) {
					const struct order_entry *ce;

					ce = cobj->entries[idx];
					if (ce->change.seq >= max_seq)
						break;
					if (ce->change.seq > min_seq &&
					    (allow_held != 0 || ce->change.held != 2U)) {
						if (best == 0ULL || ce->change.seq < best)
							best = ce->change.seq;
					}
				}
			}
			if (recursive != 0 && order_id_map_find(vis, vis_cap, res_child) == NULL) {
				char *dup;

				dup = order_strdup(res_child);
				if (dup == NULL ||
				    order_id_map_add(&vis, &vis_cap, &vis_count, &vis_used, dup, NULL) != 0) {
					free(dup);
					best = UINT64_MAX;
					goto done;
				}
				if (q_tail == q_cap) {
					char **grown;

					q_cap *= 2U;
					grown = realloc(queue, q_cap * sizeof(*grown));
					if (grown == NULL) {
						best = UINT64_MAX;
						goto done;
					}
					queue = grown;
				}
				queue[q_tail++] = dup;
			}
		}

		/* Scans queued entries targeting cur as parent (not yet on service). */
		in_slot = order_id_map_find(order->inside_map, order->inside_cap, cur);
		if (in_slot != NULL) {
			for (idx = 0U; idx < in_slot->count; idx++) {
				const struct order_entry *ce;
				const struct order_obj *cobj;
				size_t j;

				ce = in_slot->items[idx];
				cobj = ce->owner;
				if (strcmp(cobj->object, folder) == 0)
					continue;
				for (j = 0U; j < cobj->count; j++) {
					const struct order_entry *oe;

					oe = cobj->entries[j];
					if (oe->change.seq >= max_seq)
						break;
					if (oe->change.seq > min_seq &&
					    (allow_held != 0 || oe->change.held != 2U)) {
						if (best == 0ULL || oe->change.seq < best)
							best = oe->change.seq;
					}
				}
				if (recursive != 0 && order_id_map_find(vis, vis_cap, cobj->object) == NULL) {
					char *dup;

					dup = order_strdup(cobj->object);
					if (dup == NULL ||
					    order_id_map_add(&vis, &vis_cap, &vis_count, &vis_used, dup, NULL) != 0) {
						free(dup);
						best = UINT64_MAX;
						goto done;
					}
					if (q_tail == q_cap) {
						char **grown;

						q_cap *= 2U;
						grown = realloc(queue, q_cap * sizeof(*grown));
						if (grown == NULL) {
							best = UINT64_MAX;
							goto done;
						}
						queue = grown;
					}
					queue[q_tail++] = dup;
				}
			}
		}
	}

done:
	for (q_head = 0U; q_head < q_tail; q_head++)
		free(queue[q_head]);
	free(queue);
	for (q_head = 0U; q_head < vis_cap; q_head++) {
		if (vis[q_head].state == 1) {
			free(vis[q_head].id);
			free(vis[q_head].items);
		}
	}
	free(vis);
	return best;
}

/* Compares two optional strings treating NULL and "" as equivalent when empty. */
static int
order_str_opt_eq(
	const char *a,
	const char *b)
{
	int a_empty;
	int b_empty;

	a_empty = (a == NULL || a[0] == '\0') ? 1 : 0;
	b_empty = (b == NULL || b[0] == '\0') ? 1 : 0;
	if (a_empty != 0 && b_empty != 0)
		return 1;
	if (a_empty != 0 || b_empty != 0)
		return 0;
	return strcmp(a, b) == 0;
}

/* Compares two cl_sent attempts for exact match. */
static int
order_sent_eq(
	const struct cl_sent *a,
	const struct cl_sent *b)
{
	if (order_str_opt_eq(a->parent, b->parent) == 0)
		return 0;
	if (order_str_opt_eq(a->name, b->name) == 0)
		return 0;
	if (order_str_opt_eq(a->version, b->version) == 0)
		return 0;
	return 1;
}

/* Appends a sent snapshot to dst->sent without duplicates, evicting oldest past CL_SENT_MAX. */
static int
order_append_sent_unique(
	struct cl_edit *dst,
	const char *parent,
	const char *name,
	const char *version)
{
	struct cl_sent cand;
	unsigned idx;
	int error;

	cand.parent = NULL;
	cand.name = NULL;
	cand.version = NULL;
	error = 0;
	cand.parent = order_strdup_opt(parent, &error);
	if (error == 0)
		cand.name = order_strdup_opt(name, &error);
	if (error == 0)
		cand.version = order_strdup_opt(version, &error);
	if (error != 0) {
		free(cand.parent);
		free(cand.name);
		free(cand.version);
		return error;
	}

	for (idx = 0U; idx < dst->sent_count; idx++) {
		if (order_sent_eq(&dst->sent[idx], &cand) != 0) {
			free(cand.parent);
			free(cand.name);
			free(cand.version);
			return 0;
		}
	}

	if (dst->sent_count >= CL_SENT_MAX) {
		free(dst->sent[0].parent);
		free(dst->sent[0].name);
		free(dst->sent[0].version);
		memmove(&dst->sent[0],
			&dst->sent[1],
			(CL_SENT_MAX - 1U) * sizeof(dst->sent[0]));
		dst->sent_count = CL_SENT_MAX - 1U;
	}
	dst->sent[dst->sent_count++] = cand;
	return 0;
}
