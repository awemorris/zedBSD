/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure visible cloud hierarchy derived from remote items, pending queue edits,
 * and active local writes (tree.h).
 */

#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/cloudsync/arena.h"
#include "userland/desktop/cloudsync/names.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TREE_ITEM_LIMIT		500000U
#define TREE_FNV_OFFSET		14695981039346656037ULL
#define TREE_FNV_PRIME		1099511628211ULL

struct tree_obj;

/*
 * One mapping entry recording that a temporary "new-" identifier became a
 * persistent service identifier.
 */
struct tree_became_entry {
	char *from;
	char *to;
	uint64_t hash;
	int used;
};

/*
 * Copied change entry stored on a tree object so cycles can suppress and
 * restore local moves without losing the object's patch history.
 */
struct tree_edit {
	uint64_t seq;
	uint64_t size;
	unsigned op;
	int folder;
	int64_t modified;
	char *parent;
	char *name;
	char *version;
	char *replaces;
	int suppressed;
};

/*
 * Copied active local write record held only while a file is being written or
 * waiting to be settled.
 */
struct tree_write {
	char *base;
	char *parent;
	char *name;
	char *replaces;
	int64_t modified;
};

/*
 * Staging buffer holding newly duplicated metadata before a tree update is
 * committed so ENOMEM never leaves partial state behind.
 */
struct tree_stage {
	int has_item;
	unsigned item_kind;
	uint64_t item_size;
	int64_t item_modified;
	int64_t item_created;
	int item_read_only;
	uint32_t item_name;
	uint32_t item_version;
	uint32_t item_url;
	struct tree_obj *svc_parent_obj;
	struct tree_edit *edits;
	size_t edit_count;
	struct tree_write *write_rec;
};

/*
 * Hash slot in the case-folded service name index mapping (parent, folded name)
 * to the list of service items currently occupying that name.
 */
struct tree_svc_slot {
	struct tree_obj *parent;
	char *folded_name;
	uint64_t hash;
	struct tree_obj **items;
	size_t count;
	size_t cap;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Hash slot mapping a persistent or temporary object identifier to its object
 * node in the tree.
 */
struct tree_obj_slot {
	const char *key;
	uint64_t hash;
	struct tree_obj *obj;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Hash slot mapping a runtime 64-bit node number to its tree object.
 */
struct tree_node_slot {
	uint64_t node;
	struct tree_obj *obj;
	int state;	/* 0: empty, 1: occupied, 2: tombstone */
};

/*
 * Temporary hash slot used while resolving folder name collisions.
 */
struct tree_name_slot {
	const char *name;
	uint64_t hash;
	int used;
};

/*
 * Per-entry working record sorted during lazy folder cache construction.
 */
struct tree_cache_work {
	struct tree_obj *obj;
	const char *object;
	char base_name[256];
	char final_name[256];
};

/*
 * Single tracked object (or parent/replacement placeholder) in the cloud tree.
 *
 * It is a record of the tree's arena and stays where it is until it is freed.
 * A record given back reads its number as 0.
 */
struct tree_obj {
	uint64_t node;
	uint32_t number;		/* its own in the arena; 0: a free one */
	uint32_t object;		/* the texts are numbers of the arena's */
	uint64_t put_gen;

	/* Stored remote snapshot, local edits, and active write. */
	int has_entry;
	int has_item;
	unsigned item_kind;
	uint64_t item_size;
	int64_t item_modified;
	int64_t item_created;
	int item_read_only;
	uint32_t item_name;
	uint32_t item_version;
	uint32_t item_url;
	struct tree_obj *svc_parent_obj;
	size_t svc_parent_idx;
	struct tree_obj **svc_children;
	size_t svc_children_count;
	size_t svc_children_cap;

	struct tree_edit *edits;
	size_t edit_count;
	struct tree_write *write_rec;

	/* Effective overlay state derived from item, non-suppressed edits, and write. */
	int exists;
	int removed_locally;
	int has_local_content;
	int local_name_priority;
	unsigned eff_kind;
	uint64_t eff_size;
	int64_t eff_modified;
	int64_t eff_created;
	int eff_read_only;
	unsigned eff_waiting;
	const char *eff_name;
	const char *eff_version;
	const char *eff_url;
	struct tree_obj *eff_parent_obj;
	struct tree_obj *replaces_obj;

	/* Intrusive effective-parent children list for subtree walks. */
	struct tree_obj *eff_children_head;
	struct tree_obj *eff_prev;
	struct tree_obj *eff_next;

	/* Intrusive replacement-target tracking list. */
	struct tree_obj *repl_head;
	struct tree_obj *repl_prev;
	struct tree_obj *repl_next;
	size_t replaced_by_count;

	/* Placement and cycle-tracking flags. */
	int in_service_ring;
	int in_suppressed_list;
	int in_ring_list;
	int reachable_from_root;	/* 2: through a folder made here that shows at the top */
	int subtree_removed_locally;
	int was_removed;
	int was_stopped;		/* 1: nothing below shows through it; 2: it has local content */
	uint64_t visit_gen;
	uint64_t work_gen;
	uint64_t bfs_gen;
	uint64_t walk_pos;

	/* Visible placement and per-folder lazy disambiguated name cache. */
	struct tree_obj *shown_parent;
	struct tree_obj *shown_children_head;
	struct tree_obj *shown_prev;
	struct tree_obj *shown_next;
	size_t shown_children_count;
	uint32_t shown_name;		/* the stored name's own number while they are the same text */

	struct tree_obj **cache;
	size_t cache_count;
	int cache_dirty;
	uint64_t changed;
};

/*
 * Complete visible cloud tree state, indexes, and identity mapping tables.
 */
struct cl_tree {
	struct cl_arena *arena;		/* the objects and their texts */
	char *root_id;
	struct tree_obj *root;
	uint64_t start;
	uint32_t next_seq;
	uint64_t visit_gen;
	uint64_t bfs_gen;
	uint64_t work_gen;
	uint64_t again_gen;
	int in_again;
	size_t service_item_count;
	size_t visible_count;

	struct tree_became_entry *became;
	size_t became_count;
	size_t became_cap;

	struct tree_obj_slot *obj_map;
	size_t obj_cap;
	size_t obj_count;
	size_t obj_used;

	struct tree_node_slot *node_map;
	size_t node_cap;
	size_t node_count;
	size_t node_used;

	struct tree_svc_slot *svc_map;
	size_t svc_cap;
	size_t svc_count;
	size_t svc_used;

	struct tree_obj **suppressed_objs;
	size_t suppressed_count;
	size_t suppressed_cap;

	struct tree_obj **ring_objs;
	size_t ring_count;
	size_t ring_cap;
};

static char *tree_strdup(const char *text);
static char *tree_strdup_opt(const char *text, int *error);
static const char *tree_text(const struct cl_tree *tree, uint32_t number);
static void tree_item_name_set(struct cl_tree *tree, struct tree_obj *obj, uint32_t name);
static void tree_item_text_set(struct cl_tree *tree, uint32_t *field, uint32_t text);
static void tree_shown_name_set(struct cl_tree *tree, struct tree_obj *obj, uint32_t name);
static uint64_t tree_hash_str(const char *text);
static uint64_t tree_hash_folded(const char *text);
static uint64_t tree_hash_svc_key(const struct tree_obj *parent, const char *folded);
static uint64_t tree_hash_u64(uint64_t value);
static int tree_ascii_lower(int ch);
static char *tree_fold_dup(const char *text);
static const char *tree_became_lookup_one(const struct cl_tree *tree, const char *id);
static const char *tree_resolve(const struct cl_tree *tree, const char *id);
static int tree_became_grow(struct cl_tree *tree);
static int tree_became_insert(struct cl_tree *tree, const char *from, const char *to);
static int tree_obj_map_grow(struct cl_tree *tree, size_t need);
static struct tree_obj *tree_obj_find(const struct cl_tree *tree, const char *key);
static int tree_obj_insert(struct cl_tree *tree, struct tree_obj *obj);
static void tree_obj_remove_key(struct cl_tree *tree, const char *key);
static int tree_node_map_grow(struct cl_tree *tree, size_t need);
static struct tree_obj *tree_node_find(const struct cl_tree *tree, uint64_t node);
static int tree_node_insert(struct cl_tree *tree, uint64_t node, struct tree_obj *obj);
static void tree_node_remove(struct cl_tree *tree, uint64_t node);
static int tree_svc_map_grow(struct cl_tree *tree, size_t need);
static int tree_svc_name_add(struct cl_tree *tree, struct tree_obj *parent, const char *name, struct tree_obj *obj);
static void tree_svc_name_remove(struct cl_tree *tree, struct tree_obj *parent, const char *name, struct tree_obj *obj);
static int tree_svc_child_add(struct tree_obj *parent, struct tree_obj *child);
static void tree_svc_child_remove(struct tree_obj *parent, struct tree_obj *child);
static int tree_obj_new(struct cl_tree *tree, const char *key, struct tree_obj **out);
static int tree_obj_ensure(struct cl_tree *tree, const char *key, struct tree_obj **out);
static void tree_free_stage(struct cl_tree *tree, struct tree_stage *stage);
static void tree_free_edits(struct tree_edit *edits, size_t count);
static void tree_free_write(struct tree_write *write_rec);
static void tree_free_obj(struct cl_tree *tree, struct tree_obj *obj);
static int tree_edit_cmp(const void *a, const void *b);
static int tree_stage_input(struct cl_tree *tree, const struct cl_item *item, const struct cl_change *changes, size_t count, const struct cl_write *write, struct tree_stage *stage);
static void tree_eff_attach(struct tree_obj *parent, struct tree_obj *child);
static void tree_eff_detach(struct tree_obj *child);
static void tree_repl_attach(struct tree_obj *target, struct tree_obj *replacer);
static void tree_repl_detach(struct tree_obj *replacer);
static void tree_shown_attach(struct tree_obj *parent, struct tree_obj *child);
static void tree_shown_detach(struct tree_obj *child);
static void tree_mark_folder_dirty(struct tree_obj *folder, int bump_changed);
static void tree_compute_overlay(struct cl_tree *tree, struct tree_obj *obj, struct tree_obj **old_eff_parent_out, struct tree_obj **old_repl_out, int *repl_changed_out);
static int tree_add_suppressed(struct cl_tree *tree, struct tree_obj *obj);
static int tree_add_ring(struct cl_tree *tree, struct tree_obj *obj);
static int tree_resolve_cycles_from(struct cl_tree *tree, struct tree_obj *start_obj, struct tree_obj ***touched, size_t *touched_count, size_t *touched_cap, uint64_t wgen);
static int tree_push_work(struct tree_obj ***list, size_t *count, size_t *cap, struct tree_obj *obj);
static int tree_push_unique(struct tree_obj ***list, size_t *count, size_t *cap, struct tree_obj *obj, uint64_t wgen);
static void tree_recompute_placement(struct cl_tree *tree, struct tree_obj *obj);
static int tree_propagate_subtree(struct cl_tree *tree, struct tree_obj *root_sub);
static int tree_cache_work_cmp(const void *a, const void *b);
static int tree_cache_final_cmp(const void *a, const void *b);
static int tree_build_folder_cache(struct cl_tree *tree, struct tree_obj *folder);
static void tree_fill_seen(const struct cl_tree *tree, const struct tree_obj *obj, struct cl_seen *seen);
static int tree_alloc_node(struct cl_tree *tree, struct tree_obj *obj);
static void tree_try_gc_obj(struct cl_tree *tree, struct tree_obj *obj);
static int tree_update_after_mutation(struct cl_tree *tree, struct tree_obj **seeds, size_t seed_count);

/*
 * Allocates and initializes a new empty cloud tree with root at node 1.
 */
int
cl_tree_new(
	const char *root,
	uint64_t start,
	struct cl_tree **tree)
{
	struct cl_tree *created;
	struct tree_obj *root_obj;
	int error;

	/* Rejects null outputs or an empty root identifier. */
	if (root == NULL || root[0] == '\0' || tree == NULL)
		return EINVAL;
	*tree = NULL;

	/* Allocates the tree container and duplicates the root identifier. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->root_id = tree_strdup(root);
	if (created->root_id == NULL) {
		free(created);
		return ENOMEM;
	}
	created->start = start;
	created->next_seq = 2U;
	created->again_gen = 1ULL;

	/* Makes the place the objects and their texts are kept in. */
	error = cl_arena_new(sizeof(struct tree_obj), &created->arena);
	if (error != 0) {
		cl_tree_free(created);
		return error;
	}

	/* Initializes the root object node and maps its identifier and node 1. */
	error = tree_obj_new(created, root, &root_obj);
	if (error != 0) {
		cl_tree_free(created);
		return error;
	}
	root_obj->node = 1ULL;
	root_obj->has_entry = 1;
	root_obj->exists = 1;
	root_obj->eff_kind = CL_FOLDER;
	root_obj->item_kind = CL_FOLDER;
	root_obj->reachable_from_root = 1;
	root_obj->cache_dirty = 1;
	root_obj->changed = 1ULL;
	created->root = root_obj;

	/* Inserts root into the object and node indexes. */
	error = tree_obj_insert(created, root_obj);
	if (error == 0)
		error = tree_node_insert(created, 1ULL, root_obj);
	if (error != 0) {
		cl_tree_free(created);
		return error;
	}

	/* Succeeded: caller owns the initialized tree. */
	*tree = created;
	return 0;
}

/*
 * Updates all known remote, queued, and active write state for one object.
 */
int
cl_tree_put(
	struct cl_tree *tree,
	const char *object,
	const struct cl_item *item,
	const struct cl_change *changes,
	size_t count,
	const struct cl_write *write)
{
	struct tree_obj *obj;
	struct tree_obj *old_shown_parent;
	struct tree_obj *old_eff_parent;
	struct tree_obj *old_repl;
	struct tree_obj *seeds[4];
	size_t seed_count;
	struct tree_stage stage;
	int old_has_item;
	unsigned old_kind;
	uint64_t old_size;
	int64_t old_modified;
	int64_t old_created;
	int old_read_only;
	unsigned old_waiting;
	int old_prio;
	char *old_eff_name;
	char *old_eff_ver;
	char *old_eff_url;
	uint64_t old_node;
	int repl_changed;
	int visible_changed;
	int error;

	/* Validates arguments and ignores updates to the top root folder itself. */
	if (tree == NULL || object == NULL || object[0] == '\0')
		return EINVAL;
	if (count > 0U && changes == NULL)
		return EINVAL;
	if (tree_became_lookup_one(tree, object) != NULL)
		return 0;
	if (strcmp(object, tree->root_id) == 0)
		return 0;

	/* Checks the 500,000 service-item cap before allocating new state. */
	obj = tree_obj_find(tree, object);
	if (item != NULL &&
	    (obj == NULL || obj->has_item == 0) &&
	    tree->service_item_count >= TREE_ITEM_LIMIT)
		return ENOSPC;

	/* Stages all input copies and parent placeholders before mutating the tree. */
	memset(&stage, 0, sizeof(stage));
	error = tree_stage_input(tree, item, changes, count, write, &stage);
	if (error != 0) {
		tree_free_stage(tree, &stage);
		return error;
	}

	/* Ensures the object node exists and reserves index slots for mutation. */
	error = tree_obj_ensure(tree, object, &obj);
	if (error != 0) {
		tree_free_stage(tree, &stage);
		return error;
	}
	if (stage.has_item != 0 && stage.svc_parent_obj != NULL && stage.item_name != 0U) {
		error = tree_svc_map_grow(tree, tree->svc_used + 1U);
		if (error != 0) {
			tree_free_stage(tree, &stage);
			tree_try_gc_obj(tree, obj);
			return error;
		}
	}

	/* Pre-duplicates the previous visible attributes to detect folder changes. */
	old_shown_parent = obj->shown_parent;
	old_kind = obj->eff_kind;
	old_size = obj->eff_size;
	old_modified = obj->eff_modified;
	old_created = obj->eff_created;
	old_read_only = obj->eff_read_only;
	old_waiting = obj->eff_waiting;
	old_prio = obj->local_name_priority;
	old_node = obj->node;
	old_eff_name = NULL;
	old_eff_ver = NULL;
	old_eff_url = NULL;
	if (old_shown_parent != NULL) {
		error = 0;
		old_eff_name = tree_strdup_opt(obj->eff_name, &error);
		if (error == 0)
			old_eff_ver = tree_strdup_opt(obj->eff_version, &error);
		if (error == 0)
			old_eff_url = tree_strdup_opt(obj->eff_url, &error);
		if (error != 0) {
			free(old_eff_name);
			free(old_eff_ver);
			free(old_eff_url);
			tree_free_stage(tree, &stage);
			return ENOMEM;
		}
	}

	/* Removes the previous service index entry before replacing item fields. */
	if (obj->has_item != 0 && obj->svc_parent_obj != NULL) {
		if (obj->item_name != 0U)
			tree_svc_name_remove(tree, obj->svc_parent_obj, tree_text(tree, obj->item_name), obj);
		tree_svc_child_remove(obj->svc_parent_obj, obj);
	}

	/* Updates service item counters and replaces stored item, edit, and write records. */
	old_has_item = obj->has_item;
	if (old_has_item != 0 && stage.has_item == 0) {
		tree->service_item_count--;
	} else if (old_has_item == 0 && stage.has_item != 0) {
		tree->service_item_count++;
	}
	tree_free_edits(obj->edits, obj->edit_count);
	tree_free_write(obj->write_rec);

	obj->has_item = stage.has_item;
	obj->item_kind = stage.item_kind;
	obj->item_size = stage.item_size;
	obj->item_modified = stage.item_modified;
	obj->item_created = stage.item_created;
	obj->item_read_only = stage.item_read_only;
	tree_item_name_set(tree, obj, stage.item_name);
	tree_item_text_set(tree, &obj->item_version, stage.item_version);
	tree_item_text_set(tree, &obj->item_url, stage.item_url);
	obj->svc_parent_obj = stage.svc_parent_obj;
	obj->edits = stage.edits;
	obj->edit_count = stage.edit_count;
	obj->write_rec = stage.write_rec;
	obj->has_entry = (stage.has_item != 0 || stage.edit_count > 0U || stage.write_rec != NULL) ? 1 : 0;
	obj->put_gen = tree->again_gen;

	/* Inserts the updated service item into parent and case-folded name indexes. */
	if (obj->has_item != 0 && obj->svc_parent_obj != NULL) {
		error = tree_svc_child_add(obj->svc_parent_obj, obj);
		if (error == 0 && obj->item_name != 0U)
			error = tree_svc_name_add(tree, obj->svc_parent_obj, tree_text(tree, obj->item_name), obj);
		if (error != 0) {
			free(old_eff_name);
			free(old_eff_ver);
			free(old_eff_url);
			return error;
		}
	}

	/* Recomputes the object's overlay and resolves any cycles or placement changes. */
	old_eff_parent = NULL;
	old_repl = NULL;
	repl_changed = 0;
	tree_compute_overlay(tree, obj, &old_eff_parent, &old_repl, &repl_changed);
	seed_count = 0U;
	seeds[seed_count++] = obj;
	if (old_repl != NULL && old_repl != obj)
		seeds[seed_count++] = old_repl;
	if (obj->replaces_obj != NULL && obj->replaces_obj != obj && obj->replaces_obj != old_repl)
		seeds[seed_count++] = obj->replaces_obj;
	if (old_eff_parent != NULL && old_eff_parent != obj && old_eff_parent != tree->root)
		seeds[seed_count++] = old_eff_parent;

	error = tree_update_after_mutation(tree, seeds, seed_count);
	if (error != 0) {
		free(old_eff_name);
		free(old_eff_ver);
		free(old_eff_url);
		return error;
	}

	/* Allocates a stable node number once the object becomes visible. */
	if (obj->shown_parent != NULL && obj->node == 0ULL) {
		error = tree_alloc_node(tree, obj);
		if (error != 0) {
			free(old_eff_name);
			free(old_eff_ver);
			free(old_eff_url);
			return error;
		}
	}

	/* Bumps the parent folder change counter when visible attributes changed. */
	if (old_shown_parent != NULL && obj->shown_parent == old_shown_parent) {
		visible_changed = 0;
		if (old_kind != obj->eff_kind ||
		    old_size != obj->eff_size ||
		    old_modified != obj->eff_modified ||
		    old_created != obj->eff_created ||
		    old_read_only != obj->eff_read_only ||
		    old_waiting != obj->eff_waiting ||
		    old_prio != obj->local_name_priority ||
		    old_node != obj->node) {
			visible_changed = 1;
		} else if ((old_eff_name == NULL) != (obj->eff_name == NULL) ||
			   (old_eff_name != NULL && strcmp(old_eff_name, obj->eff_name) != 0)) {
			visible_changed = 1;
		} else if ((old_eff_ver == NULL) != (obj->eff_version == NULL) ||
			   (old_eff_ver != NULL && strcmp(old_eff_ver, obj->eff_version) != 0)) {
			visible_changed = 1;
		} else if ((old_eff_url == NULL) != (obj->eff_url == NULL) ||
			   (old_eff_url != NULL && strcmp(old_eff_url, obj->eff_url) != 0)) {
			visible_changed = 1;
		}
		if (visible_changed != 0)
			tree_mark_folder_dirty(obj->shown_parent, 1);
	}

	free(old_eff_name);
	free(old_eff_ver);
	free(old_eff_url);

	/* Reclaims the object record if it now holds no entry, children, or replacers. */
	tree_try_gc_obj(tree, obj);

	/* Succeeded: tree placement and indexes reflect the object update. */
	return 0;
}

/*
 * Finds a visible child by exact shown name bytes inside parent.
 */
int
cl_tree_find(
	struct cl_tree *tree,
	const char *parent,
	const char *name,
	struct cl_seen *seen)
{
	const char *resolved;
	struct tree_obj *folder;
	size_t low;
	size_t high;
	size_t mid;
	int cmp;
	int error;

	/* Validates arguments and resolves the parent through became mappings. */
	if (tree == NULL || parent == NULL || name == NULL || seen == NULL)
		return EINVAL;
	resolved = tree_resolve(tree, parent);
	folder = tree_obj_find(tree, resolved);
	if (folder == NULL)
		return ENOENT;
	if (folder != tree->root && folder->shown_parent == NULL)
		return ENOENT;

	/* Rebuilds the folder's disambiguated name cache if dirty. */
	if (folder->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, folder);
		if (error != 0)
			return error;
	}

	/* Searches the sorted cache entries by exact UTF-8 byte order. */
	low = 0U;
	high = folder->cache_count;
	while (low < high) {
		mid = low + (high - low) / 2U;
		cmp = strcmp(tree_text(tree, folder->cache[mid]->shown_name), name);
		if (cmp == 0) {
			tree_fill_seen(tree, folder->cache[mid], seen);
			return 0;
		}
		if (cmp < 0)
			low = mid + 1U;
		else
			high = mid;
	}

	/* Reports that no visible child in parent has that shown name. */
	return ENOENT;
}

/*
 * Looks up a visible entry by its object identifier.
 */
int
cl_tree_get(
	struct cl_tree *tree,
	const char *object,
	struct cl_seen *seen)
{
	const char *resolved;
	struct tree_obj *obj;
	int error;

	/* Validates arguments and resolves the object identifier. */
	if (tree == NULL || object == NULL || object[0] == '\0' || seen == NULL)
		return EINVAL;
	resolved = tree_resolve(tree, object);
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL)
		return ENOENT;
	if (obj != tree->root && obj->shown_parent == NULL)
		return ENOENT;

	/* Ensures the parent folder's disambiguated shown names are current. */
	if (obj->shown_parent != NULL && obj->shown_parent->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, obj->shown_parent);
		if (error != 0)
			return error;
	}

	/* Succeeded: populates the resolved visible entry. */
	tree_fill_seen(tree, obj, seen);
	return 0;
}

/*
 * Looks up a visible entry by its runtime 64-bit node number.
 */
int
cl_tree_node(
	struct cl_tree *tree,
	uint64_t node,
	struct cl_seen *seen)
{
	struct tree_obj *obj;
	int error;

	/* Validates arguments and searches the runtime node index. */
	if (tree == NULL || node == 0ULL || seen == NULL)
		return EINVAL;
	obj = tree_node_find(tree, node);
	if (obj == NULL)
		return ENOENT;
	if (obj != tree->root && obj->shown_parent == NULL)
		return ENOENT;

	/* Ensures the parent folder's disambiguated shown names are current. */
	if (obj->shown_parent != NULL && obj->shown_parent->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, obj->shown_parent);
		if (error != 0)
			return error;
	}

	/* Succeeded: populates the resolved visible entry. */
	tree_fill_seen(tree, obj, seen);
	return 0;
}

/*
 * Assigns a fresh runtime node number to object while leaving the old number
 * with any open handle that still refers to it.
 */
int
cl_tree_renumber(
	struct cl_tree *tree,
	const char *object)
{
	const char *resolved;
	struct tree_obj *obj;
	uint64_t old_node;
	int error;

	/* Rejects invalid inputs and refuses renumbering the root node. */
	if (tree == NULL || object == NULL || object[0] == '\0')
		return EINVAL;
	resolved = tree_resolve(tree, object);
	if (strcmp(resolved, tree->root_id) == 0)
		return EINVAL;
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL || obj->shown_parent == NULL)
		return ENOENT;

	/* Detaches the previous node number and assigns a new sequence number. */
	old_node = obj->node;
	obj->node = 0ULL;
	if (old_node != 0ULL)
		tree_node_remove(tree, old_node);
	error = tree_alloc_node(tree, obj);
	if (error != 0) {
		if (old_node != 0ULL) {
			obj->node = old_node;
			(void)tree_node_insert(tree, old_node, obj);
		}
		return error;
	}
	obj->shown_parent->changed++;

	/* Succeeded: object now carries a fresh node number. */
	return 0;
}

/*
 * Moves an existing open node number onto object if no other object holds it.
 */
int
cl_tree_take(
	struct cl_tree *tree,
	const char *object,
	uint64_t node)
{
	const char *resolved;
	struct tree_obj *holder;
	struct tree_obj *obj;
	uint64_t old_node;
	uint32_t low_seq;
	int error;

	/* Validates arguments and checks that node is not root or held elsewhere. */
	if (tree == NULL || object == NULL || object[0] == '\0' || node <= 1ULL)
		return EINVAL;
	resolved = tree_resolve(tree, object);
	if (strcmp(resolved, tree->root_id) == 0)
		return EINVAL;
	holder = tree_node_find(tree, node);
	if (holder != NULL && strcmp(tree_text(tree, holder->object), resolved) != 0)
		return EEXIST;

	/* Ensures an object record exists and binds node to it. */
	error = tree_obj_ensure(tree, resolved, &obj);
	if (error != 0)
		return error;
	if (obj->node == node)
		return 0;
	error = tree_node_map_grow(tree, tree->node_used + 1U);
	if (error != 0) {
		tree_try_gc_obj(tree, obj);
		return error;
	}

	old_node = obj->node;
	if (old_node != 0ULL)
		tree_node_remove(tree, old_node);
	error = tree_node_insert(tree, node, obj);
	if (error != 0) {
		if (old_node != 0ULL)
			(void)tree_node_insert(tree, old_node, obj);
		tree_try_gc_obj(tree, obj);
		return error;
	}
	obj->node = node;
	if ((node >> 32) == tree->start) {
		low_seq = (uint32_t)(node & 0xffffffffULL);
		if (low_seq >= tree->next_seq)
			tree->next_seq = low_seq + 1U;
	}
	if (obj->shown_parent != NULL)
		obj->shown_parent->changed++;

	/* Succeeded: object now carries the requested node number. */
	return 0;
}

/*
 * Records that temporary identifier from became persistent identifier to,
 * transferring or preserving the visible node number and moving child links.
 */
int
cl_tree_became(
	struct cl_tree *tree,
	const char *from,
	const char *to)
{
	const char *existing;
	const char *final_to;
	struct tree_obj *obj_from;
	struct tree_obj *obj_to;
	struct tree_obj *child;
	struct tree_obj *next;
	struct tree_obj *repl;
	struct tree_obj *seeds[2];
	uint32_t new_object;
	size_t idx;
	int error;

	/* Validates arguments: from must start with "new-" and cannot loop. */
	if (tree == NULL || from == NULL || to == NULL || from[0] == '\0' || to[0] == '\0')
		return EINVAL;
	if (strncmp(from, "new-", 4U) != 0)
		return EINVAL;
	if (strcmp(from, to) == 0)
		return EINVAL;

	/* Detects idempotent repeats and rejects conflicting mappings or cycles. */
	final_to = tree_resolve(tree, to);
	if (strcmp(final_to, from) == 0)
		return EINVAL;
	existing = tree_became_lookup_one(tree, from);
	if (existing != NULL) {
		if (strcmp(tree_resolve(tree, existing), final_to) == 0)
			return 0;
		return EINVAL;
	}

	/* Inserts the mapping before transferring object state. */
	error = tree_became_insert(tree, from, to);
	if (error != 0)
		return error;

	/* Checks whether objects exist for from and final_to. */
	obj_from = tree_obj_find(tree, from);
	if (obj_from == NULL)
		return 0;
	obj_to = tree_obj_find(tree, final_to);

	/* Re-keys obj_from directly to final_to when final_to has no entry yet. */
	if (obj_to == NULL) {
		error = cl_arena_text(tree->arena, final_to, &new_object);
		if (error != 0)
			return error;
		error = tree_obj_map_grow(tree, tree->obj_used + 1U);
		if (error != 0) {
			cl_arena_drop(tree->arena, new_object);
			return error;
		}

		/* The old key leaves the table before its text is given back. */
		tree_obj_remove_key(tree, from);
		cl_arena_drop(tree->arena, obj_from->object);
		obj_from->object = new_object;
		(void)tree_obj_insert(tree, obj_from);
		if (obj_from->shown_parent != NULL)
			tree_mark_folder_dirty(obj_from->shown_parent, 1);
		return 0;
	}

	/* Transfers node number from obj_from only when obj_to has none yet. */
	if (obj_to->node == 0ULL && obj_from->node != 0ULL) {
		error = tree_node_map_grow(tree, tree->node_used + 1U);
		if (error != 0)
			return error;
		tree_node_remove(tree, obj_from->node);
		(void)tree_node_insert(tree, obj_from->node, obj_to);
		obj_to->node = obj_from->node;
		obj_from->node = 0ULL;
		if (obj_to->shown_parent != NULL)
			obj_to->shown_parent->changed++;
	} else if (obj_from->node != 0ULL) {
		tree_node_remove(tree, obj_from->node);
		obj_from->node = 0ULL;
	}

	/* Moves all effective-parent children from obj_from to obj_to. */
	child = obj_from->eff_children_head;
	while (child != NULL) {
		next = child->eff_next;
		tree_eff_detach(child);
		tree_eff_attach(obj_to, child);
		child = next;
	}

	/* Moves all service children and updates their case-folded service index keys. */
	for (idx = obj_from->svc_children_count; idx > 0U; idx--) {
		child = obj_from->svc_children[idx - 1U];
		if (child->item_name != 0U)
			tree_svc_name_remove(tree, obj_from, tree_text(tree, child->item_name), child);
		tree_svc_child_remove(obj_from, child);
		child->svc_parent_obj = obj_to;
		error = tree_svc_child_add(obj_to, child);
		if (error == 0 && child->item_name != 0U)
			error = tree_svc_name_add(tree, obj_to, tree_text(tree, child->item_name), child);
		if (error != 0)
			return error;
	}

	/* Moves all replacement-target references from obj_from to obj_to. */
	repl = obj_from->repl_head;
	while (repl != NULL) {
		next = repl->repl_next;
		tree_repl_detach(repl);
		tree_repl_attach(obj_to, repl);
		repl = next;
	}

	/* Moves visible children over and drops obj_from from indexes. */
	child = obj_from->shown_children_head;
	while (child != NULL) {
		next = child->shown_next;
		tree_shown_detach(child);
		tree_shown_attach(obj_to, child);
		child = next;
	}
	if (obj_from->shown_parent != NULL) {
		tree_mark_folder_dirty(obj_from->shown_parent, 1);
		tree_shown_detach(obj_from);
		tree->visible_count--;
	}
	if (obj_from->has_item != 0 && obj_from->svc_parent_obj != NULL) {
		if (obj_from->item_name != 0U)
			tree_svc_name_remove(tree, obj_from->svc_parent_obj, tree_text(tree, obj_from->item_name), obj_from);
		tree_svc_child_remove(obj_from->svc_parent_obj, obj_from);
		tree->service_item_count--;
	}
	tree_eff_detach(obj_from);
	tree_repl_detach(obj_from);
	tree_obj_remove_key(tree, from);
	tree_free_obj(tree, obj_from);

	/* Recomputes placement across obj_to's updated subtree. */
	seeds[0] = obj_to;
	error = tree_update_after_mutation(tree, seeds, 1U);
	if (error != 0)
		return error;
	for (child = obj_to->eff_children_head; child != NULL; child = child->eff_next) {
		error = tree_propagate_subtree(tree, child);
		if (error != 0)
			return error;
	}

	/* Succeeded: all references to from now resolve to to. */
	return 0;
}

/*
 * Splits a conflict by transferring object's runtime node number to fresh and
 * assigning a brand-new node number to object without creating a became map.
 */
int
cl_tree_forked(
	struct cl_tree *tree,
	const char *object,
	const char *fresh)
{
	const char *res_obj;
	const char *res_fresh;
	struct tree_obj *obj;
	struct tree_obj *fresh_obj;
	uint64_t old_node;
	int error;

	/* Validates arguments and forbids splitting the root folder. */
	if (tree == NULL || object == NULL || fresh == NULL ||
	    object[0] == '\0' || fresh[0] == '\0')
		return EINVAL;
	res_obj = tree_resolve(tree, object);
	res_fresh = tree_resolve(tree, fresh);
	if (strcmp(res_obj, res_fresh) == 0 ||
	    strcmp(res_obj, tree->root_id) == 0 ||
	    strcmp(res_fresh, tree->root_id) == 0)
		return EINVAL;

	/* Ensures object exists and holds a node number to transfer. */
	obj = tree_obj_find(tree, res_obj);
	if (obj == NULL || obj->node == 0ULL)
		return ENOENT;
	error = tree_obj_ensure(tree, res_fresh, &fresh_obj);
	if (error != 0)
		return error;
	error = tree_node_map_grow(tree, tree->node_used + 2U);
	if (error != 0) {
		tree_try_gc_obj(tree, fresh_obj);
		return error;
	}

	/* Transfers object's node to fresh and gives object a fresh node number. */
	old_node = obj->node;
	if (fresh_obj->node != 0ULL && fresh_obj->node != old_node)
		tree_node_remove(tree, fresh_obj->node);
	tree_node_remove(tree, old_node);
	obj->node = 0ULL;
	fresh_obj->node = old_node;
	(void)tree_node_insert(tree, old_node, fresh_obj);
	error = tree_alloc_node(tree, obj);
	if (error != 0)
		return error;
	if (fresh_obj->shown_parent != NULL)
		fresh_obj->shown_parent->changed++;
	if (obj->shown_parent != NULL)
		obj->shown_parent->changed++;

	/* Succeeded: fresh inherits the open node while object continues with a new one. */
	return 0;
}

/*
 * Iterates visible children of parent in ascending shown-name byte order.
 */
int
cl_tree_each(
	struct cl_tree *tree,
	const char *parent,
	size_t *at,
	struct cl_seen *seen)
{
	const char *resolved;
	struct tree_obj *folder;
	int error;

	/* Validates arguments and resolves the parent folder. */
	if (tree == NULL || parent == NULL || at == NULL || seen == NULL)
		return EINVAL;
	resolved = tree_resolve(tree, parent);
	folder = tree_obj_find(tree, resolved);
	if (folder == NULL)
		return ENOENT;
	if (folder != tree->root && folder->shown_parent == NULL)
		return ENOENT;

	/* Rebuilds the folder's sorted visible cache if dirty. */
	if (folder->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, folder);
		if (error != 0)
			return error;
	}

	/* Returns ENOENT once all visible children have been enumerated. */
	if (*at >= folder->cache_count)
		return ENOENT;
	tree_fill_seen(tree, folder->cache[*at], seen);
	(*at)++;

	/* Succeeded: delivered the next visible child in name order. */
	return 0;
}

/*
 * Reports 1 when object is folder or lies beneath folder in the visible tree.
 */
int
cl_tree_below(
	struct cl_tree *tree,
	const char *object,
	const char *folder)
{
	const char *res_obj;
	const char *res_folder;
	struct tree_obj *cur;
	struct tree_obj *target;
	size_t steps;
	size_t limit;

	/* Rejects null arguments and resolves both identifiers. */
	if (tree == NULL || object == NULL || folder == NULL ||
	    object[0] == '\0' || folder[0] == '\0')
		return 0;
	res_obj = tree_resolve(tree, object);
	res_folder = tree_resolve(tree, folder);
	cur = tree_obj_find(tree, res_obj);
	target = tree_obj_find(tree, res_folder);
	if (cur == NULL || target == NULL)
		return 0;
	if (cur != tree->root && cur->shown_parent == NULL)
		return 0;
	if (target != tree->root && target->shown_parent == NULL)
		return 0;

	/* Walks visible ancestors with a strict step bound. */
	limit = tree->visible_count + 2U;
	for (steps = 0U; cur != NULL && steps < limit; steps++) {
		if (cur == target)
			return 1;
		cur = cur->shown_parent;
	}

	/* Reports that object does not lie under folder. */
	return 0;
}

/*
 * Formats the visible path of object from the top folder using '/'.
 */
int
cl_tree_path(
	struct cl_tree *tree,
	const char *object,
	char *path,
	size_t room)
{
	const char *resolved;
	struct tree_obj *obj;
	struct tree_obj *cur;
	struct tree_obj **stack;
	size_t depth;
	size_t cap;
	size_t pos;
	size_t idx;
	size_t name_len;
	int error;

	/* Validates arguments and handles the top root folder directly. */
	if (tree == NULL || object == NULL || object[0] == '\0' || path == NULL || room == 0U)
		return EINVAL;
	resolved = tree_resolve(tree, object);
	if (strcmp(resolved, tree->root_id) == 0) {
		if (room < 2U)
			return ERANGE;
		path[0] = '/';
		path[1] = '\0';
		return 0;
	}
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL || obj->shown_parent == NULL)
		return ENOENT;

	/* Collects visible ancestors up to root while ensuring shown names exist. */
	cap = 16U;
	depth = 0U;
	stack = malloc(cap * sizeof(*stack));
	if (stack == NULL)
		return ENOMEM;
	cur = obj;
	while (cur != NULL && cur != tree->root) {
		if (depth > tree->visible_count + 1U) {
			free(stack);
			return ELOOP;
		}
		if (cur->shown_parent != NULL && cur->shown_parent->cache_dirty != 0) {
			error = tree_build_folder_cache(tree, cur->shown_parent);
			if (error != 0) {
				free(stack);
				return error;
			}
		}
		if (depth == cap) {
			struct tree_obj **grown;

			cap *= 2U;
			grown = realloc(stack, cap * sizeof(*grown));
			if (grown == NULL) {
				free(stack);
				return ENOMEM;
			}
			stack = grown;
		}
		stack[depth++] = cur;
		cur = cur->shown_parent;
	}
	if (cur != tree->root) {
		free(stack);
		return ENOENT;
	}

	/* Emits components from top down, reporting ERANGE if room is exceeded. */
	pos = 0U;
	for (idx = depth; idx > 0U; idx--) {
		const char *part;

		part = tree_text(tree, stack[idx - 1U]->shown_name);
		if (part == NULL)
			part = "";
		name_len = strlen(part);
		if (pos + 1U + name_len + 1U > room) {
			free(stack);
			return ERANGE;
		}
		path[pos++] = '/';
		if (name_len > 0U) {
			memcpy(path + pos, part, name_len);
			pos += name_len;
		}
	}
	path[pos] = '\0';
	free(stack);

	/* Succeeded: formatted the full visible path from root. */
	return 0;
}

/*
 * Returns the monotonic change counter for parent's visible directory listing.
 */
uint64_t
cl_tree_changed(
	struct cl_tree *tree,
	const char *parent)
{
	const char *resolved;
	struct tree_obj *folder;

	/* Returns 0 when the tree or parent folder is absent. */
	if (tree == NULL || parent == NULL || parent[0] == '\0')
		return 0ULL;
	resolved = tree_resolve(tree, parent);
	folder = tree_obj_find(tree, resolved);
	if (folder == NULL)
		return 0ULL;

	/* Succeeded: returns the folder's current change generation. */
	return folder->changed;
}

/*
 * Returns the number of visible items currently in the tree, excluding root.
 */
size_t
cl_tree_count(
	const struct cl_tree *tree)
{
	/* Guards against a null tree pointer. */
	if (tree == NULL)
		return 0U;

	/* Succeeded: returns visible non-root count. */
	return tree->visible_count;
}

/*
 * Begins a full tree reload pass; objects not put again before
 * cl_tree_again_end are removed while surviving objects keep their nodes.
 */
void
cl_tree_again(
	struct cl_tree *tree)
{
	/* Advances the put generation so untouched entries are detected at end. */
	if (tree == NULL)
		return;
	tree->again_gen++;
	tree->in_again = 1;
	tree->root->put_gen = tree->again_gen;
}

/*
 * Completes a full tree reload pass, dropping objects not put since cl_tree_again.
 */
int
cl_tree_again_end(
	struct cl_tree *tree)
{
	struct tree_obj **stale;
	struct tree_obj **seeds;
	size_t stale_count;
	size_t stale_cap;
	size_t seed_count;
	size_t seed_cap;
	size_t idx;
	struct tree_obj *obj;
	int error;

	/* Treats calling end outside an active reload pass as a safe no-op. */
	if (tree == NULL)
		return EINVAL;
	if (tree->in_again == 0)
		return 0;
	tree->in_again = 0;

	/* Collects every stored object entry that was not refreshed in this pass. */
	stale = NULL;
	stale_count = 0U;
	stale_cap = 0U;
	for (idx = 0U; idx < tree->obj_cap; idx++) {
		if (tree->obj_map[idx].state != 1)
			continue;
		obj = tree->obj_map[idx].obj;
		if (obj == tree->root || obj->has_entry == 0)
			continue;
		if (obj->put_gen != tree->again_gen) {
			error = tree_push_work(&stale, &stale_count, &stale_cap, obj);
			if (error != 0) {
				free(stale);
				return error;
			}
		}
	}

	/* Clears all stale entries and gathers propagation seeds. */
	seeds = NULL;
	seed_count = 0U;
	seed_cap = 0U;
	for (idx = 0U; idx < stale_count; idx++) {
		obj = stale[idx];
		if (obj->replaces_obj != NULL) {
			error = tree_push_work(&seeds, &seed_count, &seed_cap, obj->replaces_obj);
			if (error != 0) {
				free(stale);
				free(seeds);
				return error;
			}
		}
		if (obj->shown_parent != NULL) {
			tree_mark_folder_dirty(obj->shown_parent, 1);
			tree_shown_detach(obj);
			tree->visible_count--;
		}
		if (obj->has_item != 0) {
			if (obj->svc_parent_obj != NULL) {
				if (obj->item_name != 0U)
					tree_svc_name_remove(tree, obj->svc_parent_obj, tree_text(tree, obj->item_name), obj);
				tree_svc_child_remove(obj->svc_parent_obj, obj);
			}
			tree->service_item_count--;
		}
		tree_item_name_set(tree, obj, 0U);
		tree_item_text_set(tree, &obj->item_version, 0U);
		tree_item_text_set(tree, &obj->item_url, 0U);
		obj->svc_parent_obj = NULL;
		obj->has_item = 0;
		tree_free_edits(obj->edits, obj->edit_count);
		obj->edits = NULL;
		obj->edit_count = 0U;
		tree_free_write(obj->write_rec);
		obj->write_rec = NULL;
		obj->has_entry = 0;
		obj->exists = 0;
		obj->removed_locally = 0;
		obj->has_local_content = 0;
		obj->local_name_priority = 0;
		obj->eff_name = NULL;
		obj->eff_version = NULL;
		obj->eff_url = NULL;
		tree_eff_detach(obj);
		tree_repl_detach(obj);
		if (obj->node != 0ULL) {
			tree_node_remove(tree, obj->node);
			obj->node = 0ULL;
		}
		error = tree_push_work(&seeds, &seed_count, &seed_cap, obj);
		if (error != 0) {
			free(stale);
			free(seeds);
			return error;
		}
	}

	/* Recomputes affected subtrees and reclaims unreferenced stale objects. */
	error = tree_update_after_mutation(tree, seeds, seed_count);
	for (idx = 0U; idx < stale_count; idx++)
		tree_try_gc_obj(tree, stale[idx]);
	free(stale);
	free(seeds);
	if (error != 0)
		return error;

	/* Succeeded: stale objects removed and surviving node numbers retained. */
	return 0;
}

/*
 * Frees all memory owned by tree, including mappings, indexes, and objects.
 */
void
cl_tree_free(
	struct cl_tree *tree)
{
	size_t idx;

	/* Allows freeing a null pointer safely. */
	if (tree == NULL)
		return;

	/* Releases every object node stored in the object hash map. */
	for (idx = 0U; idx < tree->obj_cap; idx++) {
		if (tree->obj_map[idx].state == 1)
			tree_free_obj(tree, tree->obj_map[idx].obj);
	}
	free(tree->obj_map);
	free(tree->node_map);

	/* Releases the case-folded service name index slots. */
	for (idx = 0U; idx < tree->svc_cap; idx++) {
		if (tree->svc_map[idx].state == 1) {
			free(tree->svc_map[idx].folded_name);
			free(tree->svc_map[idx].items);
		}
	}
	free(tree->svc_map);

	/* Releases became mapping entries and auxiliary arrays. */
	for (idx = 0U; idx < tree->became_cap; idx++) {
		if (tree->became[idx].used != 0) {
			free(tree->became[idx].from);
			free(tree->became[idx].to);
		}
	}
	free(tree->became);
	free(tree->suppressed_objs);
	free(tree->ring_objs);
	free(tree->root_id);
	cl_arena_free(tree->arena);
	free(tree);
}

/*
 * Queries the service-only parent and name of object without local overlay.
 */
int
cl_tree_service_at(
	void *context,
	const char *object,
	const char **parent,
	const char **name)
{
	struct cl_tree *tree;
	const char *resolved;
	struct tree_obj *obj;

	/* Validates arguments and resolves object against became mappings. */
	if (context == NULL || object == NULL || object[0] == '\0' ||
	    parent == NULL || name == NULL)
		return EINVAL;
	tree = (struct cl_tree *)context;
	resolved = tree_resolve(tree, object);
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL || obj->has_item == 0)
		return ENOENT;

	/* Returns the stored service parent identifier and raw service name. */
	*parent = NULL;
	if (obj->svc_parent_obj != NULL)
		*parent = tree_text(tree, obj->svc_parent_obj->object);
	*name = tree_text(tree, obj->item_name);

	/* Succeeded: located object in the service list. */
	return 0;
}

/*
 * Iterates service items under parent whose raw name matches name case-folded.
 */
int
cl_tree_service_holder(
	void *context,
	const char *parent,
	const char *name,
	size_t *at,
	const char **object)
{
	struct cl_tree *tree;
	const char *resolved;
	struct tree_obj *parent_obj;
	char *folded;
	uint64_t hash;
	size_t mask;
	size_t idx;

	/* Validates arguments and locates the parent folder in the tree. */
	if (context == NULL || parent == NULL || name == NULL ||
	    at == NULL || object == NULL)
		return EINVAL;
	tree = (struct cl_tree *)context;
	resolved = tree_resolve(tree, parent);
	parent_obj = tree_obj_find(tree, resolved);
	if (parent_obj == NULL || tree->svc_cap == 0U)
		return ENOENT;

	/* Probes the case-folded service name table for matching items. */
	folded = tree_fold_dup(name);
	if (folded == NULL)
		return ENOMEM;
	hash = tree_hash_svc_key(parent_obj, folded);
	mask = tree->svc_cap - 1U;
	idx = (size_t)hash & mask;
	for (;;) {
		struct tree_svc_slot *slot;

		slot = &tree->svc_map[idx];
		if (slot->state == 0) {
			free(folded);
			return ENOENT;
		}
		if (slot->state == 1 &&
		    slot->hash == hash &&
		    slot->parent == parent_obj &&
		    strcmp(slot->folded_name, folded) == 0) {
			free(folded);
			if (*at >= slot->count)
				return ENOENT;
			*object = tree_text(tree, slot->items[*at]->object);
			(*at)++;
			return 0;
		}
		idx = (idx + 1U) & mask;
	}
}

/*
 * Iterates service items directly inside folder without local overlay.
 */
int
cl_tree_service_inside(
	void *context,
	const char *folder,
	size_t *at,
	const char **object)
{
	struct cl_tree *tree;
	const char *resolved;
	struct tree_obj *folder_obj;

	/* Validates arguments and locates the folder's service child array. */
	if (context == NULL || folder == NULL || at == NULL || object == NULL)
		return EINVAL;
	tree = (struct cl_tree *)context;
	resolved = tree_resolve(tree, folder);
	folder_obj = tree_obj_find(tree, resolved);
	if (folder_obj == NULL || *at >= folder_obj->svc_children_count)
		return ENOENT;

	/* Delivers the next direct child id in the service list. */
	*object = tree_text(tree, folder_obj->svc_children[*at]->object);
	(*at)++;

	/* Succeeded: delivered one direct service child. */
	return 0;
}

/* Duplicates a non-null NUL-terminated string. */
static char *
tree_strdup(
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

/* Duplicates an optional string, leaving NULL intact and flagging ENOMEM. */
static char *
tree_strdup_opt(
	const char *text,
	int *error)
{
	char *copy;

	if (text == NULL)
		return NULL;
	copy = tree_strdup(text);
	if (copy == NULL)
		*error = ENOMEM;
	return copy;
}

/* Reads a text of the arena's by its number; NULL for 0. */
static const char *
tree_text(
	const struct cl_tree *tree,
	uint32_t number)
{
	const char *text;

	/* The bytes stay where they are until the number is dropped. */
	text = cl_arena_read(tree->arena, number);
	return text;
}

/* Puts a new stored name in place; the shown name keeps the old text if it is the same one. */
static void
tree_item_name_set(
	struct cl_tree *tree,
	struct tree_obj *obj,
	uint32_t name)
{
	const char *held;
	const char *given;
	int differs;

	/* A name of the same bytes keeps the number it has, and the new copy goes back. */
	held = tree_text(tree, obj->item_name);
	given = tree_text(tree, name);
	if (held != NULL && given != NULL) {
		differs = strcmp(held, given);
		if (differs == 0) {
			cl_arena_drop(tree->arena, name);
			return;
		}
	}

	/* The old text goes back unless the shown name still uses it, which then owns it. */
	if (obj->item_name != obj->shown_name)
		cl_arena_drop(tree->arena, obj->item_name);
	obj->item_name = name;
}

/* Puts a new stored text in a field that has no other user, keeping the number of the same bytes. */
static void
tree_item_text_set(
	struct cl_tree *tree,
	uint32_t *field,
	uint32_t text)
{
	const char *held;
	const char *given;
	int differs;

	/* A text of the same bytes keeps the number it has, so that a listing does not move it. */
	held = tree_text(tree, *field);
	given = tree_text(tree, text);
	if (held != NULL && given != NULL) {
		differs = strcmp(held, given);
		if (differs == 0) {
			cl_arena_drop(tree->arena, text);
			return;
		}
	}

	/* The old text goes back and the field takes the new one. */
	cl_arena_drop(tree->arena, *field);
	*field = text;
}

/* Puts a new shown name in place. */
static void
tree_shown_name_set(
	struct cl_tree *tree,
	struct tree_obj *obj,
	uint32_t name)
{
	/* A shown name of its own goes back; the stored name's is left to it. */
	if (obj->shown_name != obj->item_name)
		cl_arena_drop(tree->arena, obj->shown_name);
	obj->shown_name = name;
}

/* Computes FNV-1a 64-bit hash over a NUL-terminated string. */
static uint64_t
tree_hash_str(
	const char *text)
{
	uint64_t hash;
	const unsigned char *cursor;

	hash = TREE_FNV_OFFSET;
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		hash ^= (uint64_t)(*cursor);
		hash *= TREE_FNV_PRIME;
	}
	return hash;
}

/* Computes FNV-1a 64-bit hash over an already-folded name string. */
static uint64_t
tree_hash_folded(
	const char *text)
{
	return tree_hash_str(text);
}

/* Combines parent pointer identity and folded name hash for service name lookup. */
static uint64_t
tree_hash_svc_key(
	const struct tree_obj *parent,
	const char *folded)
{
	uint64_t hash;
	uintptr_t ptr_val;
	size_t byte;

	hash = tree_hash_folded(folded);
	ptr_val = (uintptr_t)parent;
	for (byte = 0U; byte < sizeof(ptr_val); byte++) {
		hash ^= (uint64_t)((ptr_val >> (byte * 8U)) & 0xffU);
		hash *= TREE_FNV_PRIME;
	}
	return hash;
}

/* Mixes a 64-bit integer node identifier into a well-distributed hash. */
static uint64_t
tree_hash_u64(
	uint64_t value)
{
	value ^= value >> 33;
	value *= 0xff51afd7ed558ccdULL;
	value ^= value >> 33;
	value *= 0xc4ceb9fe1a85ec53ULL;
	value ^= value >> 33;
	return value;
}

/* Lowers ASCII uppercase letters only, matching cl_name_same_folded. */
static int
tree_ascii_lower(
	int ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');
	return ch;
}

/* Allocates an ASCII case-folded copy of text. */
static char *
tree_fold_dup(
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
		out[idx] = (char)tree_ascii_lower((unsigned char)text[idx]);
	out[len] = '\0';
	return out;
}

/* Looks up one hop in the became mapping table, returning NULL if unmapped. */
static const char *
tree_became_lookup_one(
	const struct cl_tree *tree,
	const char *id)
{
	uint64_t hash;
	size_t mask;
	size_t idx;

	if (tree->became_cap == 0U || strncmp(id, "new-", 4U) != 0)
		return NULL;
	hash = tree_hash_str(id);
	mask = tree->became_cap - 1U;
	idx = (size_t)hash & mask;
	for (;;) {
		const struct tree_became_entry *entry;

		entry = &tree->became[idx];
		if (entry->used == 0)
			return NULL;
		if (entry->hash == hash && strcmp(entry->from, id) == 0)
			return entry->to;
		idx = (idx + 1U) & mask;
	}
}

/* Follows became mappings to the final identifier for id. */
static const char *
tree_resolve(
	const struct cl_tree *tree,
	const char *id)
{
	const char *cur;
	const char *next;
	size_t steps;

	if (id == NULL)
		return NULL;
	cur = id;
	for (steps = 0U; steps <= tree->became_count; steps++) {
		next = tree_became_lookup_one(tree, cur);
		if (next == NULL)
			return cur;
		cur = next;
	}
	return cur;
}

/* Doubles the became hash table capacity and rehashes existing mappings. */
static int
tree_became_grow(
	struct cl_tree *tree)
{
	size_t new_cap;
	struct tree_became_entry *new_tbl;
	size_t idx;
	size_t mask;

	new_cap = tree->became_cap == 0U ? 32U : tree->became_cap * 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < tree->became_cap; idx++) {
		size_t pos;

		if (tree->became[idx].used == 0)
			continue;
		pos = (size_t)tree->became[idx].hash & mask;
		while (new_tbl[pos].used != 0)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = tree->became[idx];
	}
	free(tree->became);
	tree->became = new_tbl;
	tree->became_cap = new_cap;
	return 0;
}

/* Inserts a validated from -> to mapping into tree->became. */
static int
tree_became_insert(
	struct cl_tree *tree,
	const char *from,
	const char *to)
{
	char *from_dup;
	char *to_dup;
	uint64_t hash;
	size_t mask;
	size_t pos;
	int error;

	if ((tree->became_count + 1U) * 2U > tree->became_cap) {
		error = tree_became_grow(tree);
		if (error != 0)
			return error;
	}
	from_dup = tree_strdup(from);
	to_dup = tree_strdup(to);
	if (from_dup == NULL || to_dup == NULL) {
		free(from_dup);
		free(to_dup);
		return ENOMEM;
	}
	hash = tree_hash_str(from);
	mask = tree->became_cap - 1U;
	pos = (size_t)hash & mask;
	while (tree->became[pos].used != 0)
		pos = (pos + 1U) & mask;
	tree->became[pos].from = from_dup;
	tree->became[pos].to = to_dup;
	tree->became[pos].hash = hash;
	tree->became[pos].used = 1;
	tree->became_count++;
	return 0;
}

/* Ensures the object hash map can hold at least need used slots cleanly. */
static int
tree_obj_map_grow(
	struct cl_tree *tree,
	size_t need)
{
	size_t new_cap;
	struct tree_obj_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (tree->obj_cap > 0U && need * 10U <= tree->obj_cap * 7U)
		return 0;
	new_cap = tree->obj_cap == 0U ? 64U : tree->obj_cap;
	while ((tree->obj_count + 1U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < tree->obj_cap; idx++) {
		size_t pos;

		if (tree->obj_map[idx].state != 1)
			continue;
		pos = (size_t)tree->obj_map[idx].hash & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = tree->obj_map[idx];
	}
	free(tree->obj_map);
	tree->obj_map = new_tbl;
	tree->obj_cap = new_cap;
	tree->obj_used = tree->obj_count;
	return 0;
}

/* Finds an object entry in obj_map by exact key string. */
static struct tree_obj *
tree_obj_find(
	const struct cl_tree *tree,
	const char *key)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (tree->obj_cap == 0U || key == NULL)
		return NULL;
	hash = tree_hash_str(key);
	mask = tree->obj_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		const struct tree_obj_slot *slot;

		slot = &tree->obj_map[pos];
		if (slot->state == 0)
			return NULL;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->key, key) == 0)
			return slot->obj;
		pos = (pos + 1U) & mask;
	}
}

/* Inserts obj into tree->obj_map under obj->object. */
static int
tree_obj_insert(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	const char *key;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = tree_obj_map_grow(tree, tree->obj_used + 1U);
	if (error != 0)
		return error;

	/* The table keeps a pointer to the object's own text, which does not move. */
	key = tree_text(tree, obj->object);
	hash = tree_hash_str(key);
	mask = tree->obj_cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct tree_obj_slot *slot;

		slot = &tree->obj_map[pos];
		if (slot->state == 0) {
			if (have_tomb != 0)
				pos = tomb;
			else
				tree->obj_used++;
			tree->obj_map[pos].key = key;
			tree->obj_map[pos].hash = hash;
			tree->obj_map[pos].obj = obj;
			tree->obj_map[pos].state = 1;
			tree->obj_count++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 && slot->hash == hash && strcmp(slot->key, key) == 0) {
			slot->obj = obj;
			slot->key = key;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes key from tree->obj_map using a tombstone slot. */
static void
tree_obj_remove_key(
	struct cl_tree *tree,
	const char *key)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	if (tree->obj_cap == 0U || key == NULL)
		return;
	hash = tree_hash_str(key);
	mask = tree->obj_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct tree_obj_slot *slot;

		slot = &tree->obj_map[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->hash == hash && strcmp(slot->key, key) == 0) {
			slot->state = 2;
			slot->key = NULL;
			slot->obj = NULL;
			tree->obj_count--;
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Ensures the node-number hash map has capacity for need slots. */
static int
tree_node_map_grow(
	struct cl_tree *tree,
	size_t need)
{
	size_t new_cap;
	struct tree_node_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (tree->node_cap > 0U && need * 10U <= tree->node_cap * 7U)
		return 0;
	new_cap = tree->node_cap == 0U ? 64U : tree->node_cap;
	while ((tree->node_count + 2U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < tree->node_cap; idx++) {
		size_t pos;

		if (tree->node_map[idx].state != 1)
			continue;
		pos = (size_t)tree_hash_u64(tree->node_map[idx].node) & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = tree->node_map[idx];
	}
	free(tree->node_map);
	tree->node_map = new_tbl;
	tree->node_cap = new_cap;
	tree->node_used = tree->node_count;
	return 0;
}

/* Finds a tree object by its 64-bit node number. */
static struct tree_obj *
tree_node_find(
	const struct cl_tree *tree,
	uint64_t node)
{
	size_t mask;
	size_t pos;

	if (tree->node_cap == 0U || node == 0ULL)
		return NULL;
	mask = tree->node_cap - 1U;
	pos = (size_t)tree_hash_u64(node) & mask;
	for (;;) {
		const struct tree_node_slot *slot;

		slot = &tree->node_map[pos];
		if (slot->state == 0)
			return NULL;
		if (slot->state == 1 && slot->node == node)
			return slot->obj;
		pos = (pos + 1U) & mask;
	}
}

/* Inserts a node -> obj mapping into tree->node_map. */
static int
tree_node_insert(
	struct cl_tree *tree,
	uint64_t node,
	struct tree_obj *obj)
{
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = tree_node_map_grow(tree, tree->node_used + 1U);
	if (error != 0)
		return error;
	mask = tree->node_cap - 1U;
	pos = (size_t)tree_hash_u64(node) & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct tree_node_slot *slot;

		slot = &tree->node_map[pos];
		if (slot->state == 0) {
			if (have_tomb != 0)
				pos = tomb;
			else
				tree->node_used++;
			tree->node_map[pos].node = node;
			tree->node_map[pos].obj = obj;
			tree->node_map[pos].state = 1;
			tree->node_count++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 && slot->node == node) {
			slot->obj = obj;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes a node number mapping from tree->node_map. */
static void
tree_node_remove(
	struct cl_tree *tree,
	uint64_t node)
{
	size_t mask;
	size_t pos;

	if (tree->node_cap == 0U || node == 0ULL)
		return;
	mask = tree->node_cap - 1U;
	pos = (size_t)tree_hash_u64(node) & mask;
	for (;;) {
		struct tree_node_slot *slot;

		slot = &tree->node_map[pos];
		if (slot->state == 0)
			return;
		if (slot->state == 1 && slot->node == node) {
			slot->state = 2;
			slot->node = 0ULL;
			slot->obj = NULL;
			tree->node_count--;
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Ensures the case-folded service name hash map has capacity for need slots. */
static int
tree_svc_map_grow(
	struct cl_tree *tree,
	size_t need)
{
	size_t new_cap;
	struct tree_svc_slot *new_tbl;
	size_t idx;
	size_t mask;

	if (tree->svc_cap > 0U && need * 10U <= tree->svc_cap * 7U)
		return 0;
	new_cap = tree->svc_cap == 0U ? 64U : tree->svc_cap;
	while ((tree->svc_count + 2U) * 10U > new_cap * 7U)
		new_cap *= 2U;
	new_tbl = calloc(new_cap, sizeof(*new_tbl));
	if (new_tbl == NULL)
		return ENOMEM;
	mask = new_cap - 1U;
	for (idx = 0U; idx < tree->svc_cap; idx++) {
		size_t pos;

		if (tree->svc_map[idx].state != 1)
			continue;
		pos = (size_t)tree->svc_map[idx].hash & mask;
		while (new_tbl[pos].state == 1)
			pos = (pos + 1U) & mask;
		new_tbl[pos] = tree->svc_map[idx];
	}
	free(tree->svc_map);
	tree->svc_map = new_tbl;
	tree->svc_cap = new_cap;
	tree->svc_used = tree->svc_count;
	return 0;
}

/* Adds obj to the case-folded service name bucket for (parent, name). */
static int
tree_svc_name_add(
	struct cl_tree *tree,
	struct tree_obj *parent,
	const char *name,
	struct tree_obj *obj)
{
	char *folded;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t tomb;
	int have_tomb;
	int error;

	error = tree_svc_map_grow(tree, tree->svc_used + 1U);
	if (error != 0)
		return error;
	folded = tree_fold_dup(name);
	if (folded == NULL)
		return ENOMEM;
	hash = tree_hash_svc_key(parent, folded);
	mask = tree->svc_cap - 1U;
	pos = (size_t)hash & mask;
	tomb = 0U;
	have_tomb = 0;
	for (;;) {
		struct tree_svc_slot *slot;

		slot = &tree->svc_map[pos];
		if (slot->state == 0) {
			if (have_tomb != 0)
				pos = tomb;
			else
				tree->svc_used++;
			slot = &tree->svc_map[pos];
			slot->items = malloc(sizeof(*slot->items));
			if (slot->items == NULL) {
				free(folded);
				return ENOMEM;
			}
			slot->parent = parent;
			slot->folded_name = folded;
			slot->hash = hash;
			slot->items[0] = obj;
			slot->count = 1U;
			slot->cap = 1U;
			slot->state = 1;
			tree->svc_count++;
			return 0;
		}
		if (slot->state == 2 && have_tomb == 0) {
			tomb = pos;
			have_tomb = 1;
		} else if (slot->state == 1 &&
			   slot->hash == hash &&
			   slot->parent == parent &&
			   strcmp(slot->folded_name, folded) == 0) {
			struct tree_obj **grown;
			size_t new_cap;

			free(folded);
			if (slot->count == slot->cap) {
				new_cap = slot->cap * 2U;
				grown = realloc(slot->items, new_cap * sizeof(*grown));
				if (grown == NULL)
					return ENOMEM;
				slot->items = grown;
				slot->cap = new_cap;
			}
			slot->items[slot->count++] = obj;
			return 0;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Removes obj from the case-folded service name bucket for (parent, name). */
static void
tree_svc_name_remove(
	struct cl_tree *tree,
	struct tree_obj *parent,
	const char *name,
	struct tree_obj *obj)
{
	char *folded;
	uint64_t hash;
	size_t mask;
	size_t pos;
	size_t idx;

	if (tree->svc_cap == 0U || parent == NULL || name == NULL)
		return;
	folded = tree_fold_dup(name);
	if (folded == NULL)
		return;
	hash = tree_hash_svc_key(parent, folded);
	mask = tree->svc_cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		struct tree_svc_slot *slot;

		slot = &tree->svc_map[pos];
		if (slot->state == 0) {
			free(folded);
			return;
		}
		if (slot->state == 1 &&
		    slot->hash == hash &&
		    slot->parent == parent &&
		    strcmp(slot->folded_name, folded) == 0) {
			free(folded);
			for (idx = 0U; idx < slot->count; idx++) {
				if (slot->items[idx] == obj) {
					slot->items[idx] = slot->items[slot->count - 1U];
					slot->count--;
					break;
				}
			}
			if (slot->count == 0U) {
				free(slot->folded_name);
				free(slot->items);
				slot->folded_name = NULL;
				slot->items = NULL;
				slot->parent = NULL;
				slot->cap = 0U;
				slot->state = 2;
				tree->svc_count--;
			}
			return;
		}
		pos = (pos + 1U) & mask;
	}
}

/* Appends child to parent's direct service-children array. */
static int
tree_svc_child_add(
	struct tree_obj *parent,
	struct tree_obj *child)
{
	struct tree_obj **grown;
	size_t new_cap;

	if (parent->svc_children_count == parent->svc_children_cap) {
		new_cap = parent->svc_children_cap == 0U ? 4U : parent->svc_children_cap * 2U;
		grown = realloc(parent->svc_children, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		parent->svc_children = grown;
		parent->svc_children_cap = new_cap;
	}
	child->svc_parent_idx = parent->svc_children_count;
	parent->svc_children[parent->svc_children_count++] = child;
	return 0;
}

/* Removes child from parent's direct service-children array in O(1). */
static void
tree_svc_child_remove(
	struct tree_obj *parent,
	struct tree_obj *child)
{
	size_t idx;
	struct tree_obj *last;

	if (parent == NULL || parent->svc_children_count == 0U)
		return;
	idx = child->svc_parent_idx;
	if (idx >= parent->svc_children_count || parent->svc_children[idx] != child)
		return;
	last = parent->svc_children[parent->svc_children_count - 1U];
	parent->svc_children[idx] = last;
	last->svc_parent_idx = idx;
	parent->svc_children_count--;
}

/* Takes a record of zeroes from the arena for the identifier. */
static int
tree_obj_new(
	struct cl_tree *tree,
	const char *key,
	struct tree_obj **out)
{
	struct tree_obj *obj;
	uint32_t number;
	int error;

	/* Takes the record; it stays where it is until it is given back. */
	*out = NULL;
	error = cl_arena_take(tree->arena, &number);
	if (error != 0)
		return error;
	obj = cl_arena_at(tree->arena, number);
	obj->number = number;

	/* Keeps the identifier with it. */
	error = cl_arena_text(tree->arena, key, &obj->object);
	if (error != 0) {
		cl_arena_give(tree->arena, number);
		return error;
	}

	/* Succeeded: the object is not in any table yet. */
	*out = obj;
	return 0;
}

/* Looks up key in tree->obj_map or allocates a placeholder tree_obj for it. */
static int
tree_obj_ensure(
	struct cl_tree *tree,
	const char *key,
	struct tree_obj **out)
{
	struct tree_obj *obj;
	int error;

	*out = NULL;
	obj = tree_obj_find(tree, key);
	if (obj != NULL) {
		*out = obj;
		return 0;
	}
	error = tree_obj_new(tree, key, &obj);
	if (error != 0)
		return error;
	obj->cache_dirty = 1;
	obj->changed = 1ULL;
	error = tree_obj_insert(tree, obj);
	if (error != 0) {
		tree_free_obj(tree, obj);
		return error;
	}
	*out = obj;
	return 0;
}

/* Releases all allocations owned by a failed staging buffer. */
static void
tree_free_stage(
	struct cl_tree *tree,
	struct tree_stage *stage)
{
	cl_arena_drop(tree->arena, stage->item_name);
	cl_arena_drop(tree->arena, stage->item_version);
	cl_arena_drop(tree->arena, stage->item_url);
	tree_free_edits(stage->edits, stage->edit_count);
	tree_free_write(stage->write_rec);
	memset(stage, 0, sizeof(*stage));
}

/* Releases an array of copied edit structures. */
static void
tree_free_edits(
	struct tree_edit *edits,
	size_t count)
{
	size_t idx;

	if (edits == NULL)
		return;
	for (idx = 0U; idx < count; idx++) {
		free(edits[idx].parent);
		free(edits[idx].name);
		free(edits[idx].version);
		free(edits[idx].replaces);
	}
	free(edits);
}

/* Releases an active write copy structure. */
static void
tree_free_write(
	struct tree_write *write_rec)
{
	if (write_rec == NULL)
		return;
	free(write_rec->base);
	free(write_rec->parent);
	free(write_rec->name);
	free(write_rec->replaces);
	free(write_rec);
}

/* Frees all memory owned by a single tree_obj. */
static void
tree_free_obj(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	if (obj == NULL)
		return;
	free(obj->svc_children);
	tree_free_edits(obj->edits, obj->edit_count);
	tree_free_write(obj->write_rec);
	free(obj->cache);

	/* The shown name is a text of its own only when it is not the stored one. */
	if (obj->shown_name != obj->item_name)
		cl_arena_drop(tree->arena, obj->shown_name);
	cl_arena_drop(tree->arena, obj->item_name);
	cl_arena_drop(tree->arena, obj->item_version);
	cl_arena_drop(tree->arena, obj->item_url);
	cl_arena_drop(tree->arena, obj->object);

	/* The record is used again for the next object. */
	cl_arena_give(tree->arena, obj->number);
}

/* Orders copied edits by ascending sequence number. */
static int
tree_edit_cmp(
	const void *a,
	const void *b)
{
	const struct tree_edit *left;
	const struct tree_edit *right;

	left = (const struct tree_edit *)a;
	right = (const struct tree_edit *)b;
	if (left->seq < right->seq)
		return -1;
	if (left->seq > right->seq)
		return 1;
	return 0;
}

/* Validates and duplicates item, changes, and write into stage before mutation. */
static int
tree_stage_input(
	struct cl_tree *tree,
	const struct cl_item *item,
	const struct cl_change *changes,
	size_t count,
	const struct cl_write *write,
	struct tree_stage *stage)
{
	size_t idx;
	int error;

	error = 0;
	if (item != NULL) {
		const char *res_parent;

		stage->has_item = 1;
		stage->item_kind = item->kind;
		stage->item_size = item->size;
		stage->item_modified = item->modified;
		stage->item_created = item->created;
		stage->item_read_only = item->read_only;
		error = cl_arena_text(tree->arena, item->name, &stage->item_name);
		if (error == 0)
			error = cl_arena_text(tree->arena, item->version, &stage->item_version);
		if (error != 0)
			return error;

		/*
		 * Keeps the URL of a document or a shortcut only: a service gives a
		 * page for every file, but only a link's is ever read.
		 */
		if (item->kind == CL_DOCUMENT || item->kind == CL_SHORTCUT) {
			error = cl_arena_text(tree->arena, item->url, &stage->item_url);
			if (error != 0)
				return error;
		}
		if (item->parent != NULL && item->parent[0] != '\0') {
			res_parent = tree_resolve(tree, item->parent);
			error = tree_obj_ensure(tree, res_parent, &stage->svc_parent_obj);
			if (error != 0)
				return error;
		}
	}

	if (count > 0U) {
		stage->edits = calloc(count, sizeof(*stage->edits));
		if (stage->edits == NULL)
			return ENOMEM;
		stage->edit_count = count;
		for (idx = 0U; idx < count; idx++) {
			const struct cl_edit *ed;
			struct tree_obj *dummy;

			ed = changes[idx].edit;
			if (ed == NULL)
				return EINVAL;
			stage->edits[idx].seq = changes[idx].seq;
			stage->edits[idx].size = changes[idx].size;
			stage->edits[idx].op = ed->op;
			stage->edits[idx].folder = ed->folder;
			stage->edits[idx].modified = ed->modified;
			stage->edits[idx].parent = tree_strdup_opt(ed->parent, &error);
			if (error == 0)
				stage->edits[idx].name = tree_strdup_opt(ed->name, &error);
			if (error == 0)
				stage->edits[idx].version = tree_strdup_opt(ed->version, &error);
			if (error == 0)
				stage->edits[idx].replaces = tree_strdup_opt(ed->replaces, &error);
			if (error != 0)
				return error;
			if (ed->parent != NULL && ed->parent[0] != '\0') {
				error = tree_obj_ensure(tree, tree_resolve(tree, ed->parent), &dummy);
				if (error != 0)
					return error;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0') {
				error = tree_obj_ensure(tree, tree_resolve(tree, ed->replaces), &dummy);
				if (error != 0)
					return error;
			}
		}
		if (count > 1U)
			qsort(stage->edits, count, sizeof(*stage->edits), tree_edit_cmp);
	}

	if (write != NULL) {
		struct tree_obj *dummy;

		stage->write_rec = calloc(1U, sizeof(*stage->write_rec));
		if (stage->write_rec == NULL)
			return ENOMEM;
		stage->write_rec->modified = write->modified;
		stage->write_rec->base = tree_strdup_opt(write->base, &error);
		if (error == 0)
			stage->write_rec->parent = tree_strdup_opt(write->parent, &error);
		if (error == 0)
			stage->write_rec->name = tree_strdup_opt(write->name, &error);
		if (error == 0)
			stage->write_rec->replaces = tree_strdup_opt(write->replaces, &error);
		if (error != 0)
			return error;
		if (write->parent != NULL && write->parent[0] != '\0') {
			error = tree_obj_ensure(tree, tree_resolve(tree, write->parent), &dummy);
			if (error != 0)
				return error;
		}
		if (write->replaces != NULL && write->replaces[0] != '\0') {
			error = tree_obj_ensure(tree, tree_resolve(tree, write->replaces), &dummy);
			if (error != 0)
				return error;
		}
	}

	return 0;
}

/* Links child into parent's intrusive effective-children list. */
static void
tree_eff_attach(
	struct tree_obj *parent,
	struct tree_obj *child)
{
	if (child->eff_parent_obj == parent)
		return;
	tree_eff_detach(child);
	child->eff_parent_obj = parent;
	if (parent == NULL)
		return;
	child->eff_prev = NULL;
	child->eff_next = parent->eff_children_head;
	if (parent->eff_children_head != NULL)
		parent->eff_children_head->eff_prev = child;
	parent->eff_children_head = child;
}

/* Unlinks child from its current effective-parent list. */
static void
tree_eff_detach(
	struct tree_obj *child)
{
	struct tree_obj *parent;

	parent = child->eff_parent_obj;
	if (parent == NULL)
		return;
	if (child->eff_prev != NULL)
		child->eff_prev->eff_next = child->eff_next;
	else
		parent->eff_children_head = child->eff_next;
	if (child->eff_next != NULL)
		child->eff_next->eff_prev = child->eff_prev;
	child->eff_prev = NULL;
	child->eff_next = NULL;
	child->eff_parent_obj = NULL;
}

/* Links replacer into target's intrusive replacement list. */
static void
tree_repl_attach(
	struct tree_obj *target,
	struct tree_obj *replacer)
{
	if (replacer->replaces_obj == target)
		return;
	tree_repl_detach(replacer);
	replacer->replaces_obj = target;
	if (target == NULL)
		return;
	replacer->repl_prev = NULL;
	replacer->repl_next = target->repl_head;
	if (target->repl_head != NULL)
		target->repl_head->repl_prev = replacer;
	target->repl_head = replacer;
	target->replaced_by_count++;
}

/* Unlinks replacer from its current replacement target. */
static void
tree_repl_detach(
	struct tree_obj *replacer)
{
	struct tree_obj *target;

	target = replacer->replaces_obj;
	if (target == NULL)
		return;
	if (replacer->repl_prev != NULL)
		replacer->repl_prev->repl_next = replacer->repl_next;
	else
		target->repl_head = replacer->repl_next;
	if (replacer->repl_next != NULL)
		replacer->repl_next->repl_prev = replacer->repl_prev;
	replacer->repl_prev = NULL;
	replacer->repl_next = NULL;
	replacer->replaces_obj = NULL;
	if (target->replaced_by_count > 0U)
		target->replaced_by_count--;
}

/* Links child into parent's intrusive visible-children list. */
static void
tree_shown_attach(
	struct tree_obj *parent,
	struct tree_obj *child)
{
	if (child->shown_parent == parent)
		return;
	tree_shown_detach(child);
	child->shown_parent = parent;
	if (parent == NULL)
		return;
	child->shown_prev = NULL;
	child->shown_next = parent->shown_children_head;
	if (parent->shown_children_head != NULL)
		parent->shown_children_head->shown_prev = child;
	parent->shown_children_head = child;
	parent->shown_children_count++;
}

/* Unlinks child from its current visible-parent list. */
static void
tree_shown_detach(
	struct tree_obj *child)
{
	struct tree_obj *parent;

	parent = child->shown_parent;
	if (parent == NULL)
		return;
	if (child->shown_prev != NULL)
		child->shown_prev->shown_next = child->shown_next;
	else
		parent->shown_children_head = child->shown_next;
	if (child->shown_next != NULL)
		child->shown_next->shown_prev = child->shown_prev;
	child->shown_prev = NULL;
	child->shown_next = NULL;
	child->shown_parent = NULL;
	if (parent->shown_children_count > 0U)
		parent->shown_children_count--;
}

/* Invalidates folder's cached name table and optionally increments its change counter. */
static void
tree_mark_folder_dirty(
	struct tree_obj *folder,
	int bump_changed)
{
	if (folder == NULL)
		return;
	folder->cache_dirty = 1;
	if (bump_changed != 0)
		folder->changed++;
}

/* Recomputes obj's overlay state from item, non-suppressed edits, and write. */
static void
tree_compute_overlay(
	struct cl_tree *tree,
	struct tree_obj *obj,
	struct tree_obj **old_eff_parent_out,
	struct tree_obj **old_repl_out,
	int *repl_changed_out)
{
	struct tree_obj *eff_parent;
	struct tree_obj *eff_replaces;
	struct tree_obj *prev_eff_parent;
	struct tree_obj *prev_repl;
	size_t idx;
	size_t prev_repl_count_old;
	size_t prev_repl_count_new;

	prev_eff_parent = obj->eff_parent_obj;
	prev_repl = obj->replaces_obj;
	if (old_eff_parent_out != NULL)
		*old_eff_parent_out = prev_eff_parent;
	if (old_repl_out != NULL)
		*old_repl_out = prev_repl;

	obj->exists = 0;
	obj->removed_locally = 0;
	obj->has_local_content = 0;
	obj->local_name_priority = 0;
	obj->eff_kind = CL_FILE;
	obj->eff_size = 0ULL;
	obj->eff_modified = 0;
	obj->eff_created = 0;
	obj->eff_read_only = 0;
	obj->eff_waiting = (obj->edit_count > 0U || obj->write_rec != NULL) ? 1U : 0U;
	obj->eff_name = NULL;
	obj->eff_version = NULL;
	obj->eff_url = NULL;
	eff_parent = NULL;
	eff_replaces = NULL;

	if (obj->has_item != 0) {
		obj->exists = 1;
		obj->eff_kind = obj->item_kind;
		obj->eff_size = obj->item_size;
		obj->eff_modified = obj->item_modified;
		obj->eff_created = obj->item_created;
		obj->eff_read_only = obj->item_read_only;
		obj->eff_name = tree_text(tree, obj->item_name);
		obj->eff_version = tree_text(tree, obj->item_version);
		obj->eff_url = tree_text(tree, obj->item_url);
		eff_parent = obj->svc_parent_obj;
	}

	/* Overlays non-suppressed changes in seq order. */
	for (idx = 0U; idx < obj->edit_count; idx++) {
		const struct tree_edit *ed;

		ed = &obj->edits[idx];
		if (ed->suppressed != 0)
			continue;
		if (ed->op == CL_MAKE) {
			obj->exists = 1;
			obj->removed_locally = 0;
			obj->has_local_content = 1;
			obj->eff_kind = ed->folder != 0 ? CL_FOLDER : CL_FILE;
			obj->eff_size = ed->size;
			obj->eff_version = ed->version;
			if (ed->modified >= 0)
				obj->eff_modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				obj->eff_name = ed->name;
				obj->local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_CONTENT) {
			obj->exists = 1;
			obj->removed_locally = 0;
			obj->has_local_content = 1;
			obj->eff_size = ed->size;
			obj->eff_version = ed->version;
			if (ed->modified >= 0)
				obj->eff_modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				obj->eff_name = ed->name;
				obj->local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_MOVE) {
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				obj->eff_name = ed->name;
				obj->local_name_priority = 1;
			}
			if (obj->exists != 0 && ed->modified >= 0)
				obj->eff_modified = ed->modified;
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_REMOVE) {
			obj->exists = 0;
			obj->removed_locally = 1;
			obj->has_local_content = 0;
			obj->local_name_priority = 0;
			eff_replaces = NULL;
		}
	}

	/* Overlays any active local write record on top of queued changes. */
	if (obj->write_rec != NULL) {
		int base_empty;

		obj->exists = 1;
		obj->removed_locally = 0;
		obj->has_local_content = 1;
		obj->eff_version = "";
		if (obj->write_rec->modified >= 0)
			obj->eff_modified = obj->write_rec->modified;
		base_empty = (obj->write_rec->base == NULL || obj->write_rec->base[0] == '\0') ? 1 : 0;
		if (base_empty != 0) {
			if (obj->write_rec->parent != NULL && obj->write_rec->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, obj->write_rec->parent));
			if (obj->write_rec->name != NULL && obj->write_rec->name[0] != '\0') {
				obj->eff_name = obj->write_rec->name;
				obj->local_name_priority = 1;
			}
		} else {
			if (eff_parent == NULL &&
			    obj->write_rec->parent != NULL &&
			    obj->write_rec->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, obj->write_rec->parent));
			if ((obj->eff_name == NULL || obj->eff_name[0] == '\0') &&
			    obj->write_rec->name != NULL &&
			    obj->write_rec->name[0] != '\0') {
				obj->eff_name = obj->write_rec->name;
				obj->local_name_priority = 1;
			}
		}
		if (obj->write_rec->replaces != NULL && obj->write_rec->replaces[0] != '\0')
			eff_replaces = tree_obj_find(tree, tree_resolve(tree, obj->write_rec->replaces));
	}

	if (obj->exists == 0)
		eff_replaces = NULL;

	/* Updates parent and replacement linkage while tracking whether replacement visibility toggled. */
	if (eff_parent != prev_eff_parent) {
		tree_eff_detach(obj);
		tree_eff_attach(eff_parent, obj);
	}
	prev_repl_count_old = prev_repl != NULL ? prev_repl->replaced_by_count : 0U;
	prev_repl_count_new = eff_replaces != NULL ? eff_replaces->replaced_by_count : 0U;
	if (eff_replaces != prev_repl) {
		tree_repl_detach(obj);
		tree_repl_attach(eff_replaces, obj);
	}
	if (repl_changed_out != NULL) {
		*repl_changed_out = 0;
		if (prev_repl != NULL && ((prev_repl_count_old > 0U) != (prev_repl->replaced_by_count > 0U)))
			*repl_changed_out = 1;
		if (eff_replaces != NULL && ((prev_repl_count_new > 0U) != (eff_replaces->replaced_by_count > 0U)))
			*repl_changed_out = 1;
	}
}

/* Appends obj to tree->suppressed_objs if not already tracked there. */
static int
tree_add_suppressed(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	int error;

	if (obj->in_suppressed_list != 0)
		return 0;
	error = tree_push_work(&tree->suppressed_objs,
			       &tree->suppressed_count,
			       &tree->suppressed_cap,
			       obj);
	if (error != 0)
		return error;
	obj->in_suppressed_list = 1;
	return 0;
}

/* Appends obj to tree->ring_objs if not already tracked there. */
static int
tree_add_ring(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	int error;

	if (obj->in_ring_list != 0)
		return 0;
	error = tree_push_work(&tree->ring_objs,
			       &tree->ring_count,
			       &tree->ring_cap,
			       obj);
	if (error != 0)
		return error;
	obj->in_ring_list = 1;
	return 0;
}

/* Appends obj to a dynamic worklist array. */
static int
tree_push_work(
	struct tree_obj ***list,
	size_t *count,
	size_t *cap,
	struct tree_obj *obj)
{
	if (*count == *cap) {
		struct tree_obj **grown;
		size_t new_cap;

		new_cap = *cap == 0U ? 8U : (*cap * 2U);
		grown = realloc(*list, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*list = grown;
		*cap = new_cap;
	}
	(*list)[(*count)++] = obj;
	return 0;
}

/* Appends obj to a dynamic worklist array only once per wgen pass. */
static int
tree_push_unique(
	struct tree_obj ***list,
	size_t *count,
	size_t *cap,
	struct tree_obj *obj,
	uint64_t wgen)
{
	if (obj == NULL || obj->work_gen == wgen)
		return 0;
	obj->work_gen = wgen;
	return tree_push_work(list, count, cap, obj);
}

/* Breaks any parent cycle reachable from start_obj by suppressing the latest local MOVE. */
static int
tree_resolve_cycles_from(
	struct cl_tree *tree,
	struct tree_obj *start_obj,
	struct tree_obj ***touched,
	size_t *touched_count,
	size_t *touched_cap,
	uint64_t wgen)
{
	struct tree_obj **path;
	size_t path_cap;
	size_t path_len;
	int error;

	path = NULL;
	path_cap = 0U;
	for (;;) {
		struct tree_obj *cur;
		struct tree_obj *best_owner;
		size_t best_edit_idx;
		uint64_t best_seq;
		int found_move;
		size_t cycle_start;
		size_t idx;
		uint64_t gen;

		tree->visit_gen++;
		gen = tree->visit_gen;
		path_len = 0U;
		cur = start_obj;
		cycle_start = 0U;
		found_move = 0;

		/* Walks active parent links until root, gap, ring, or a repeated object. */
		while (cur != NULL && cur != tree->root &&
		       cur->exists != 0 && cur->replaced_by_count == 0U &&
		       cur->in_service_ring == 0) {
			if (cur->visit_gen == gen) {
				cycle_start = cur->walk_pos;
				found_move = 1;
				break;
			}
			cur->visit_gen = gen;
			cur->walk_pos = path_len;
			error = tree_push_work(&path, &path_len, &path_cap, cur);
			if (error != 0) {
				free(path);
				return error;
			}
			cur = cur->eff_parent_obj;
		}
		if (found_move == 0)
			break;

		/* Scans the detected cycle for the local MOVE with the largest seq. */
		best_owner = NULL;
		best_edit_idx = 0U;
		best_seq = 0ULL;
		found_move = 0;
		for (idx = cycle_start; idx < path_len; idx++) {
			struct tree_obj *node;
			size_t eidx;

			node = path[idx];
			for (eidx = 0U; eidx < node->edit_count; eidx++) {
				if (node->edits[eidx].op == CL_MOVE &&
				    node->edits[eidx].suppressed == 0) {
					if (found_move == 0 || node->edits[eidx].seq > best_seq) {
						found_move = 1;
						best_seq = node->edits[eidx].seq;
						best_owner = node;
						best_edit_idx = eidx;
					}
				}
			}
		}

		/* Suppresses the latest local MOVE, or marks a service-only ring. */
		if (found_move != 0) {
			struct tree_obj *old_rep;

			old_rep = NULL;
			best_owner->edits[best_edit_idx].suppressed = 1;
			error = tree_add_suppressed(tree, best_owner);
			if (error == 0)
				error = tree_push_unique(touched, touched_count, touched_cap, best_owner, wgen);
			if (error != 0) {
				free(path);
				return error;
			}
			tree_compute_overlay(tree, best_owner, NULL, &old_rep, NULL);
			if (best_owner->shown_parent != NULL)
				tree_mark_folder_dirty(best_owner->shown_parent, 1);
			error = tree_push_unique(touched, touched_count, touched_cap, old_rep, wgen);
			if (error == 0)
				error = tree_push_unique(touched, touched_count, touched_cap, best_owner->replaces_obj, wgen);
			if (error != 0) {
				free(path);
				return error;
			}
			continue;
		}
		for (idx = cycle_start; idx < path_len; idx++) {
			path[idx]->in_service_ring = 1;
			error = tree_add_ring(tree, path[idx]);
			if (error == 0)
				error = tree_push_unique(touched, touched_count, touched_cap, path[idx], wgen);
			if (error != 0) {
				free(path);
				return error;
			}
		}
		break;
	}
	free(path);
	return 0;
}

/* Recomputes obj's visible parent and root-reachability state. */
static void
tree_recompute_placement(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	struct tree_obj *old_shown_parent;
	struct tree_obj *new_shown_parent;
	struct tree_obj *cur;
	uint64_t gen;
	int hit_removed;
	int reached_root;
	int under_local;

	if (obj == tree->root) {
		obj->reachable_from_root = 1;
		obj->subtree_removed_locally = 0;
		return;
	}

	old_shown_parent = obj->shown_parent;
	new_shown_parent = NULL;
	reached_root = 0;
	hit_removed = obj->removed_locally;

	/*
	 * Determines whether obj can reach root cleanly or has an ancestor removed
	 * locally.  A folder made here whose own parent is gone shows at the top,
	 * and what lies under it is reached through it.
	 */
	under_local = 0;
	tree->visit_gen++;
	gen = tree->visit_gen;
	if (obj->exists != 0 && obj->replaced_by_count == 0U) {
		cur = obj->eff_parent_obj;
		while (cur != NULL) {
			if (cur == tree->root) {
				reached_root = 1;
				break;
			}
			if (cur->visit_gen == gen) {
				under_local = 0;
				break;
			}
			cur->visit_gen = gen;
			if (cur->removed_locally != 0) {
				hit_removed = 1;
				break;
			}
			if (cur->exists == 0 || cur->replaced_by_count > 0U || cur->in_service_ring != 0)
				break;
			if (cur->has_local_content != 0)
				under_local = 1;
			cur = cur->eff_parent_obj;
		}
		if (reached_root == 0 && hit_removed == 0 && under_local != 0)
			reached_root = 2;
		if (reached_root != 0)
			new_shown_parent = obj->eff_parent_obj;
		else if (hit_removed == 0 && obj->has_local_content != 0)
			new_shown_parent = tree->root;
	} else if (obj->removed_locally == 0) {
		cur = obj->eff_parent_obj;
		while (cur != NULL && cur != tree->root) {
			if (cur->visit_gen == gen)
				break;
			cur->visit_gen = gen;
			if (cur->removed_locally != 0) {
				hit_removed = 1;
				break;
			}
			cur = cur->eff_parent_obj;
		}
	}

	obj->reachable_from_root = reached_root;
	obj->subtree_removed_locally = hit_removed;

	if (new_shown_parent != old_shown_parent) {
		if (old_shown_parent != NULL) {
			tree_mark_folder_dirty(old_shown_parent, 1);
			tree_shown_detach(obj);
			tree->visible_count--;
		}
		if (new_shown_parent != NULL) {
			tree_shown_attach(new_shown_parent, obj);
			tree_mark_folder_dirty(new_shown_parent, 1);
			tree->visible_count++;
		}
	}
}

/* Updates placement down root_sub's effective subtree when ancestor visibility changed. */
static int
tree_propagate_subtree(
	struct cl_tree *tree,
	struct tree_obj *root_sub)
{
	struct tree_obj **queue;
	size_t head;
	size_t tail;
	size_t cap;
	uint64_t bfs_gen;
	int error;

	queue = NULL;
	head = 0U;
	tail = 0U;
	cap = 0U;
	tree->bfs_gen++;
	bfs_gen = tree->bfs_gen;

	error = tree_push_work(&queue, &tail, &cap, root_sub);
	if (error != 0)
		return error;
	root_sub->bfs_gen = bfs_gen;

	/* Traverses descendants via eff_children using walk_pos to guard against cycles. */
	while (head < tail) {
		struct tree_obj *cur;
		struct tree_obj *child;
		int old_reach;
		int old_rem;
		int old_self_rem;
		int old_stopped;
		int new_stopped;

		cur = queue[head++];
		old_reach = cur->reachable_from_root;
		old_rem = cur->subtree_removed_locally;
		old_self_rem = cur->was_removed;
		old_stopped = cur->was_stopped;
		tree_recompute_placement(tree, cur);
		new_stopped = (cur->exists == 0 || cur->replaced_by_count > 0U || cur->in_service_ring != 0) ? 1 : 0;
		if (cur->has_local_content != 0)
			new_stopped |= 2;
		cur->was_removed = cur->removed_locally;
		cur->was_stopped = new_stopped;
		if (cur->shown_parent != NULL && cur->node == 0ULL) {
			error = tree_alloc_node(tree, cur);
			if (error != 0) {
				free(queue);
				return error;
			}
		}
		if (cur == root_sub ||
		    cur->reachable_from_root != old_reach ||
		    cur->subtree_removed_locally != old_rem ||
		    cur->was_removed != old_self_rem ||
		    cur->was_stopped != old_stopped) {
			for (child = cur->eff_children_head; child != NULL; child = child->eff_next) {
				if (child->bfs_gen != bfs_gen) {
					child->bfs_gen = bfs_gen;
					error = tree_push_work(&queue, &tail, &cap, child);
					if (error != 0) {
						free(queue);
						return error;
					}
				}
			}
		}
	}

	free(queue);
	return 0;
}

/* Re-evaluates cycles and subtree placements starting from seeds. */
static int
tree_update_after_mutation(
	struct cl_tree *tree,
	struct tree_obj **seeds,
	size_t seed_count)
{
	struct tree_obj **work;
	size_t work_count;
	size_t work_cap;
	uint64_t wgen;
	size_t idx;
	int error;

	work = NULL;
	work_count = 0U;
	work_cap = 0U;
	tree->work_gen++;
	wgen = tree->work_gen;

	/* Re-evaluates any previously suppressed MOVE objects whose cycle may have opened. */
	for (idx = 0U; idx < tree->suppressed_count; idx++) {
		struct tree_obj *obj;
		struct tree_obj *old_rep;
		size_t eidx;

		obj = tree->suppressed_objs[idx];
		obj->in_suppressed_list = 0;
		for (eidx = 0U; eidx < obj->edit_count; eidx++)
			obj->edits[eidx].suppressed = 0;
		old_rep = NULL;
		tree_compute_overlay(tree, obj, NULL, &old_rep, NULL);
		if (obj->shown_parent != NULL)
			tree_mark_folder_dirty(obj->shown_parent, 1);
		error = tree_push_unique(&work, &work_count, &work_cap, obj, wgen);
		if (error == 0)
			error = tree_push_unique(&work, &work_count, &work_cap, old_rep, wgen);
		if (error == 0)
			error = tree_push_unique(&work, &work_count, &work_cap, obj->replaces_obj, wgen);
		if (error != 0) {
			free(work);
			return error;
		}
	}
	tree->suppressed_count = 0U;

	/* Clears old service-ring markers before checking current parent links. */
	for (idx = 0U; idx < tree->ring_count; idx++) {
		struct tree_obj *obj;

		obj = tree->ring_objs[idx];
		obj->in_service_ring = 0;
		obj->in_ring_list = 0;
		error = tree_push_unique(&work, &work_count, &work_cap, obj, wgen);
		if (error != 0) {
			free(work);
			return error;
		}
	}
	tree->ring_count = 0U;

	for (idx = 0U; idx < seed_count; idx++) {
		if (seeds[idx] != NULL) {
			error = tree_push_unique(&work, &work_count, &work_cap, seeds[idx], wgen);
			if (error != 0) {
				free(work);
				return error;
			}
		}
	}

	/* Breaks cycles reachable from every affected seed. */
	for (idx = 0U; idx < work_count; idx++) {
		error = tree_resolve_cycles_from(tree, work[idx], &work, &work_count, &work_cap, wgen);
		if (error != 0) {
			free(work);
			return error;
		}
	}

	/* Propagates reachability and local-remove status down each affected subtree. */
	for (idx = 0U; idx < work_count; idx++) {
		struct tree_obj *obj;
		int old_reach;
		int old_rem;
		int old_self_rem;
		int old_stopped;
		int new_stopped;

		obj = work[idx];
		old_reach = obj->reachable_from_root;
		old_rem = obj->subtree_removed_locally;
		old_self_rem = obj->was_removed;
		old_stopped = obj->was_stopped;
		tree_recompute_placement(tree, obj);
		new_stopped = (obj->exists == 0 || obj->replaced_by_count > 0U || obj->in_service_ring != 0) ? 1 : 0;
		if (obj->has_local_content != 0)
			new_stopped |= 2;
		obj->was_removed = obj->removed_locally;
		obj->was_stopped = new_stopped;
		if (obj->shown_parent != NULL && obj->node == 0ULL && obj != tree->root) {
			error = tree_alloc_node(tree, obj);
			if (error != 0) {
				free(work);
				return error;
			}
		}
		if (obj->eff_children_head != NULL &&
		    (obj->reachable_from_root != old_reach ||
		     obj->subtree_removed_locally != old_rem ||
		     obj->was_removed != old_self_rem ||
		     obj->was_stopped != old_stopped ||
		     obj->in_service_ring != 0)) {
			struct tree_obj *child;

			for (child = obj->eff_children_head; child != NULL; child = child->eff_next) {
				error = tree_propagate_subtree(tree, child);
				if (error != 0) {
					free(work);
					return error;
				}
			}
		}
	}

	free(work);
	return 0;
}

/* Sorts folder entries by base name, local-name priority, created timestamp, and object id. */
static int
tree_cache_work_cmp(
	const void *a,
	const void *b)
{
	const struct tree_cache_work *left;
	const struct tree_cache_work *right;
	int cmp;

	left = (const struct tree_cache_work *)a;
	right = (const struct tree_cache_work *)b;
	cmp = strcmp(left->base_name, right->base_name);
	if (cmp != 0)
		return cmp;
	if (left->obj->local_name_priority != right->obj->local_name_priority)
		return left->obj->local_name_priority > right->obj->local_name_priority ? -1 : 1;
	if (left->obj->eff_created < right->obj->eff_created)
		return -1;
	if (left->obj->eff_created > right->obj->eff_created)
		return 1;
	return strcmp(left->object, right->object);
}

/* Sorts folder entries by ascending final shown name. */
static int
tree_cache_final_cmp(
	const void *a,
	const void *b)
{
	const struct tree_cache_work *left;
	const struct tree_cache_work *right;

	left = (const struct tree_cache_work *)a;
	right = (const struct tree_cache_work *)b;
	return strcmp(left->final_name, right->final_name);
}

/* Inserts name into the temporary disambiguation set, reporting 1 if newly claimed. */
static int
tree_name_set_claim(
	struct tree_name_slot *set,
	size_t cap,
	const char *name)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	hash = tree_hash_str(name);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		if (set[pos].used == 0) {
			set[pos].name = name;
			set[pos].hash = hash;
			set[pos].used = 1;
			return 1;
		}
		if (set[pos].hash == hash && strcmp(set[pos].name, name) == 0)
			return 0;
		pos = (pos + 1U) & mask;
	}
}

/* Checks whether name is already present in the temporary disambiguation set. */
static int
tree_name_set_has(
	const struct tree_name_slot *set,
	size_t cap,
	const char *name)
{
	uint64_t hash;
	size_t mask;
	size_t pos;

	hash = tree_hash_str(name);
	mask = cap - 1U;
	pos = (size_t)hash & mask;
	for (;;) {
		if (set[pos].used == 0)
			return 0;
		if (set[pos].hash == hash && strcmp(set[pos].name, name) == 0)
			return 1;
		pos = (pos + 1U) & mask;
	}
}

/* Builds and caches the disambiguated, sorted visible child array for folder. */
static int
tree_build_folder_cache(
	struct cl_tree *tree,
	struct tree_obj *folder)
{
	size_t count;
	struct tree_cache_work *work;
	struct tree_obj **cache;
	struct tree_name_slot *used;
	size_t used_cap;
	struct tree_obj *child;
	size_t idx;
	size_t undo;
	uint32_t *new_names;
	const char *stored;
	int differs;
	int error;

	count = folder->shown_children_count;
	if (count == 0U) {
		free(folder->cache);
		folder->cache = NULL;
		folder->cache_count = 0U;
		folder->cache_dirty = 0;
		return 0;
	}

	work = calloc(count, sizeof(*work));
	cache = malloc(count * sizeof(*cache));
	new_names = calloc(count, sizeof(*new_names));
	used_cap = 16U;
	while (used_cap < count * 4U)
		used_cap *= 2U;
	used = calloc(used_cap, sizeof(*used));
	if (work == NULL || cache == NULL || new_names == NULL || used == NULL) {
		free(work);
		free(cache);
		free(new_names);
		free(used);
		return ENOMEM;
	}

	/* Computes base shown names (with .url for documents and shortcuts). */
	idx = 0U;
	for (child = folder->shown_children_head; child != NULL; child = child->shown_next) {
		char shown_buf[256];

		work[idx].obj = child;
		work[idx].object = tree_text(tree, child->object);
		cl_name_shown(child->eff_name != NULL ? child->eff_name : "", work[idx].object, shown_buf);
		if (child->eff_kind == CL_DOCUMENT || child->eff_kind == CL_SHORTCUT)
			cl_name_link(shown_buf, work[idx].base_name);
		else
			memcpy(work[idx].base_name, shown_buf, strlen(shown_buf) + 1U);
		idx++;
	}

	/* Orders groups by base name and winner priority. */
	qsort(work, count, sizeof(*work), tree_cache_work_cmp);

	/* Phase 1: gives each distinct base name's highest-priority entry its bare name. */
	for (idx = 0U; idx < count; idx++) {
		if (idx == 0U || strcmp(work[idx].base_name, work[idx - 1U].base_name) != 0) {
			memcpy(work[idx].final_name, work[idx].base_name, strlen(work[idx].base_name) + 1U);
			(void)tree_name_set_claim(used, used_cap, work[idx].final_name);
		}
	}

	/* Phase 2: disambiguates collisions with 4/8/16-digit id marks, then " 2", " 3"... */
	for (idx = 0U; idx < count; idx++) {
		static const unsigned digit_steps[3] = { 4U, 8U, 16U };
		char cand16[256];
		char cand[256];
		unsigned step;
		unsigned seq;
		int claimed;

		if (work[idx].final_name[0] != '\0')
			continue;
		claimed = 0;
		for (step = 0U; step < 3U; step++) {
			cl_name_numbered(work[idx].base_name, work[idx].object, digit_steps[step], cand);
			if (tree_name_set_has(used, used_cap, cand) == 0) {
				memcpy(work[idx].final_name, cand, strlen(cand) + 1U);
				(void)tree_name_set_claim(used, used_cap, work[idx].final_name);
				claimed = 1;
				break;
			}
		}
		if (claimed == 0) {
			cl_name_numbered(work[idx].base_name, work[idx].object, 16U, cand16);
			for (seq = 2U; ; seq++) {
				char num_tag[24];

				snprintf(num_tag, sizeof(num_tag), "%u", seq);
				cl_name_beside(cand16, work[idx].obj->eff_kind == CL_FOLDER ? 1 : 0, num_tag, cand);
				if (tree_name_set_has(used, used_cap, cand) == 0) {
					memcpy(work[idx].final_name, cand, strlen(cand) + 1U);
					(void)tree_name_set_claim(used, used_cap, work[idx].final_name);
					break;
				}
			}
		}
	}

	/* Takes every final name, the stored name's own text where they are the same, before changing any child. */
	for (idx = 0U; idx < count; idx++) {
		stored = tree_text(tree, work[idx].obj->item_name);
		differs = 1;
		if (stored != NULL)
			differs = strcmp(stored, work[idx].final_name);
		if (differs == 0) {
			new_names[idx] = work[idx].obj->item_name;
			continue;
		}
		error = cl_arena_text(tree->arena, work[idx].final_name, &new_names[idx]);
		if (error != 0) {
			/* Gives back the copies already made; the stored names stay. */
			for (undo = 0U; undo < idx; undo++) {
				if (new_names[undo] != work[undo].obj->item_name)
					cl_arena_drop(tree->arena, new_names[undo]);
			}
			free(new_names);
			free(work);
			free(cache);
			free(used);
			return error;
		}
	}
	for (idx = 0U; idx < count; idx++)
		tree_shown_name_set(tree, work[idx].obj, new_names[idx]);

	/* Lists the children in the byte order of their final names. */
	qsort(work, count, sizeof(*work), tree_cache_final_cmp);
	for (idx = 0U; idx < count; idx++)
		cache[idx] = work[idx].obj;

	free(folder->cache);
	folder->cache = cache;
	folder->cache_count = count;
	folder->cache_dirty = 0;
	free(new_names);
	free(work);
	free(used);
	return 0;
}

/* Populates caller's cl_seen structure from a visible tree_obj. */
static void
tree_fill_seen(
	const struct cl_tree *tree,
	const struct tree_obj *obj,
	struct cl_seen *seen)
{
	if (obj == tree->root) {
		seen->node = 1ULL;
		seen->object = tree->root_id;
		seen->parent = NULL;
		seen->name = "";
		seen->kind = CL_FOLDER;
		seen->size = 0ULL;
		seen->modified = 0;
		seen->version = NULL;
		seen->url = NULL;
		seen->read_only = 0;
		seen->waiting = 0U;
		return;
	}
	seen->node = obj->node;
	seen->object = tree_text(tree, obj->object);
	seen->parent = NULL;
	if (obj->shown_parent != NULL)
		seen->parent = tree_text(tree, obj->shown_parent->object);
	seen->name = tree_text(tree, obj->shown_name);
	if (seen->name == NULL)
		seen->name = "";
	seen->kind = obj->eff_kind;
	seen->size = obj->eff_size;
	seen->modified = obj->eff_modified;
	seen->version = obj->eff_version;
	seen->url = obj->eff_url;
	seen->read_only = obj->eff_read_only;
	seen->waiting = obj->eff_waiting;
}

/* Allocates and indexes a fresh 64-bit node number for obj. */
static int
tree_alloc_node(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	uint64_t num;
	int error;

	if (obj->node != 0ULL)
		return 0;
	num = (tree->start << 32) | (uint64_t)tree->next_seq;
	error = tree_node_insert(tree, num, obj);
	if (error != 0)
		return error;
	obj->node = num;
	tree->next_seq++;
	return 0;
}

/* Reclaims obj when it holds no entry, children, replacers, or active visibility. */
static void
tree_try_gc_obj(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	if (obj == NULL || obj == tree->root)
		return;
	if (obj->has_entry != 0 ||
	    obj->eff_children_head != NULL ||
	    obj->svc_children_count > 0U ||
	    obj->replaced_by_count > 0U ||
	    obj->shown_children_head != NULL)
		return;
	if (obj->in_suppressed_list != 0 || obj->in_ring_list != 0)
		return;
	if (obj->shown_parent != NULL) {
		tree_mark_folder_dirty(obj->shown_parent, 1);
		tree_shown_detach(obj);
		tree->visible_count--;
	}
	tree_eff_detach(obj);
	tree_repl_detach(obj);
	if (obj->node != 0ULL) {
		tree_node_remove(tree, obj->node);
		obj->node = 0ULL;
	}
	tree_obj_remove_key(tree, tree_text(tree, obj->object));
	tree_free_obj(tree, obj);
}
