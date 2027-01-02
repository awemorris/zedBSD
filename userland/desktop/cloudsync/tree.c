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
#define TREE_HEADS		64U	/* the heads of each table of chains at first; always a power of two */

#ifdef CL_TREE_TEST_HOOKS
extern int cl_tree_test_grow(void);
extern int cl_tree_test_local(void);
extern uint32_t cl_tree_test_gen;
int cl_tree_test_chains(const struct cl_tree *tree);
size_t cl_tree_test_locals(const struct cl_tree *tree);
void cl_tree_test_counts(struct cl_tree *tree, uint32_t value);
#endif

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
 * What only a thing with a waiting change, a write, or a replacement has.  A
 * thing without it shows what the service holds of it.
 */
struct tree_local {
	struct tree_edit *edits;
	size_t edit_count;
	struct tree_write *write_rec;

	/* What shows of the thing: its item with the changes and the write over it. */
	const char *eff_name;
	const char *eff_version;
	const char *eff_url;
	uint64_t eff_size;
	int64_t eff_modified;
	int64_t eff_created;
	unsigned eff_kind;
	int eff_read_only;
	unsigned eff_waiting;

	/* The thing it stands for, and those that stand for it. */
	uint32_t replaces;
	uint32_t repl_head;
	uint32_t repl_prev;
	uint32_t repl_next;
	uint32_t replaced_by_count;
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
 * A record given back reads its number as 0.  Its links to other objects, and
 * the next one in each table of chains it is in, are numbers of the arena's;
 * 0 is none.  It leaves every chain and list before it is given back.
 */
struct tree_obj {
	uint64_t node;
	uint32_t number;		/* its own in the arena; 0: a free one */
	uint32_t object;		/* the texts are numbers of the arena's */

	/* The item as the service holds it; all zero, and a file, when it holds none. */
	uint64_t item_size;
	int64_t item_modified;
	int64_t item_created;
	uint64_t changed;

	struct tree_local *local;	/* NULL: no change, write or replacement */
	uint32_t *cache;		/* the numbers of the listed children, in the order of their names */

	uint32_t item_name;
	uint32_t item_version;
	uint32_t item_url;
	uint32_t shown_name;		/* the stored name's own number while they are the same text */

	/* The folder the service has it in, and the objects it has in this one. */
	uint32_t svc_parent;		/* 0: none */
	uint32_t svc_head;
	uint32_t svc_prev;
	uint32_t svc_next;
	uint32_t name_next;		/* the next in the chain of its folder and folded name; 0: the last */
	uint32_t name_prev;		/* the one before in that chain; 0: the head */

	/* Intrusive effective-parent children list for subtree walks. */
	uint32_t eff_parent;		/* the folder it lies in once the changes are laid over; 0: none */
	uint32_t eff_children_head;
	uint32_t eff_prev;
	uint32_t eff_next;

	/* Where it is listed, and what is listed in it. */
	uint32_t shown_parent;		/* the folder it is listed in; 0: not to be seen */
	uint32_t shown_children_head;
	uint32_t shown_prev;
	uint32_t shown_next;
	uint32_t shown_children_count;

	uint32_t object_hash;		/* rules others out on a chain without reading their text */
	uint32_t object_next;		/* the next in the chain of its identifier; 0: the last */
	uint32_t node_next;		/* the next in the chain of its node number; 0: the last */

	/* The marks of passes over the tree. */
	uint32_t put_gen;
	uint32_t visit_gen;
	uint32_t work_gen;
	uint32_t bfs_gen;
	uint32_t walk_pos;
	uint32_t cache_count;

	/* What is stored of it. */
	uint8_t has_entry;
	uint8_t has_item;
	uint8_t item_kind;
	uint8_t item_read_only;

	/* What the item, the changes not set aside, and the write come to. */
	uint8_t exists;
	uint8_t removed_locally;
	uint8_t has_local_content;
	uint8_t local_name_priority;

	/* Placement and cycle-tracking flags. */
	uint8_t in_service_ring;
	uint8_t in_suppressed_list;
	uint8_t in_ring_list;
	uint8_t reachable_from_root;	/* 2: through a folder made here that shows at the top */
	uint8_t subtree_removed_locally;	/* placement: it or a folder above it was removed here */
	uint8_t was_removed;
	uint8_t was_stopped;		/* 1: nothing below shows through it; 2: it has local content */
	uint8_t cache_dirty;
};

/* The objects are most of the tree's memory: on a 64-bit machine one is 192 bytes. */
_Static_assert(sizeof(void *) != 8U || sizeof(struct tree_obj) == 192U, "a tree object keeps its size");

/*
 * Complete visible cloud tree state, indexes, and identity mapping tables.
 */
struct cl_tree {
	struct cl_arena *arena;		/* the objects and their texts */
	char *root_id;
	struct tree_obj *root;
	uint64_t start;
	uint32_t next_seq;
	uint32_t visit_gen;
	uint32_t bfs_gen;
	uint32_t work_gen;
	uint32_t again_gen;
	int in_again;
	size_t service_item_count;
	size_t visible_count;

	struct tree_became_entry *became;
	size_t became_count;
	size_t became_cap;

	/* Every object, chained by its identifier; a head of 0 has none. */
	uint32_t *object_heads;
	size_t object_cap;
	size_t object_count;

	/* The objects with a node number, chained by the number; a head of 0 has none. */
	uint32_t *node_heads;
	size_t node_cap;
	size_t node_count;

	/* The objects the service has, chained by folder and folded name; a head of 0 has none. */
	uint32_t *name_heads;
	size_t name_cap;
	size_t name_count;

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
static uint64_t tree_hash_name(const struct tree_obj *parent, const char *name);
static uint64_t tree_hash_u64(uint64_t value);
static int tree_ascii_lower(int ch);
static struct tree_obj *tree_at(const struct cl_tree *tree, uint32_t number);
static uint32_t tree_next_gen(struct cl_tree *tree, uint32_t *gen, size_t field);
static unsigned tree_eff_kind(const struct tree_obj *obj);
static uint64_t tree_eff_size(const struct tree_obj *obj);
static int64_t tree_eff_modified(const struct tree_obj *obj);
static int64_t tree_eff_created(const struct tree_obj *obj);
static int tree_eff_read_only(const struct tree_obj *obj);
static unsigned tree_eff_waiting(const struct tree_obj *obj);
static const char *tree_eff_name(const struct cl_tree *tree, const struct tree_obj *obj);
static const char *tree_eff_version(const struct cl_tree *tree, const struct tree_obj *obj);
static const char *tree_eff_url(const struct cl_tree *tree, const struct tree_obj *obj);
static uint32_t tree_replaces(const struct tree_obj *obj);
static size_t tree_replaced_by_count(const struct tree_obj *obj);
static size_t tree_edit_count(const struct tree_obj *obj);
static const char *tree_became_lookup_one(const struct cl_tree *tree, const char *id);
static const char *tree_resolve(const struct cl_tree *tree, const char *id);
static int tree_became_grow(struct cl_tree *tree);
static int tree_became_insert(struct cl_tree *tree, const char *from, const char *to);
static void tree_object_grow(struct cl_tree *tree);
static struct tree_obj *tree_obj_find(const struct cl_tree *tree, const char *key);
static void tree_object_link(struct cl_tree *tree, struct tree_obj *obj);
static void tree_object_unlink(struct cl_tree *tree, struct tree_obj *obj);
static void tree_node_grow(struct cl_tree *tree);
static struct tree_obj *tree_node_find(const struct cl_tree *tree, uint64_t node);
static void tree_node_set(struct cl_tree *tree, struct tree_obj *obj, uint64_t node);
static void tree_name_grow(struct cl_tree *tree);
static void tree_svc_attach(struct cl_tree *tree, struct tree_obj *parent, struct tree_obj *child);
static void tree_svc_detach(struct cl_tree *tree, struct tree_obj *child);
static int tree_obj_new(struct cl_tree *tree, const char *key, struct tree_obj **out);
static int tree_obj_ensure(struct cl_tree *tree, const char *key, struct tree_obj **out);
static void tree_free_stage(struct cl_tree *tree, struct tree_stage *stage);
static void tree_free_edits(struct tree_edit *edits, size_t count);
static void tree_free_write(struct tree_write *write_rec);
static void tree_free_obj(struct cl_tree *tree, struct tree_obj *obj);
static int tree_edit_cmp(const void *a, const void *b);
static int tree_stage_input(struct cl_tree *tree, const struct cl_item *item, const struct cl_change *changes, size_t count, const struct cl_write *write, struct tree_stage *stage);
static void tree_eff_attach(struct cl_tree *tree, struct tree_obj *parent, struct tree_obj *child);
static void tree_eff_detach(struct cl_tree *tree, struct tree_obj *child);
static void tree_repl_attach(struct cl_tree *tree, struct tree_obj *target, struct tree_obj *replacer);
static void tree_repl_detach(struct cl_tree *tree, struct tree_obj *replacer);
static void tree_shown_attach(struct cl_tree *tree, struct tree_obj *parent, struct tree_obj *child);
static void tree_shown_detach(struct cl_tree *tree, struct tree_obj *child);
static void tree_mark_folder_dirty(struct cl_tree *tree, struct tree_obj *folder, int bump_changed);
static int tree_compute_overlay(struct cl_tree *tree, struct tree_obj *obj, struct tree_obj **old_eff_parent_out, struct tree_obj **old_repl_out, int *repl_changed_out);
static void tree_local_show_service(const struct cl_tree *tree, struct tree_obj *obj);
static int tree_local_ensure(struct cl_tree *tree, struct tree_obj *obj);
static void tree_local_trim(struct tree_obj *obj);
static int tree_local_ensure_named(struct cl_tree *tree, const char *id);
static void tree_local_trim_named(struct cl_tree *tree, const char *id);
static int tree_local_reserve(struct cl_tree *tree, struct tree_obj *obj, const struct tree_stage *stage);
static void tree_local_trim_targets(struct cl_tree *tree, const struct tree_edit *edits, size_t count, const struct tree_write *write_rec);
static int tree_add_suppressed(struct cl_tree *tree, struct tree_obj *obj);
static size_t tree_drop_listed(struct tree_obj **list, size_t count, const struct tree_obj *obj);
static int tree_add_ring(struct cl_tree *tree, struct tree_obj *obj);
static int tree_resolve_cycles_from(struct cl_tree *tree, struct tree_obj *start_obj, struct tree_obj ***touched, size_t *touched_count, size_t *touched_cap, uint32_t wgen);
static int tree_push_work(struct tree_obj ***list, size_t *count, size_t *cap, struct tree_obj *obj);
static int tree_push_unique(struct tree_obj ***list, size_t *count, size_t *cap, struct tree_obj *obj, uint32_t wgen);
static void tree_recompute_placement(struct cl_tree *tree, struct tree_obj *obj);
static int tree_propagate_subtree(struct cl_tree *tree, struct tree_obj *root_sub);
static int tree_cache_work_cmp(const void *a, const void *b);
static int tree_cache_final_cmp(const void *a, const void *b);
static int tree_build_folder_cache(struct cl_tree *tree, struct tree_obj *folder);
static void tree_fill_seen(const struct cl_tree *tree, const struct tree_obj *obj, struct cl_seen *seen);
static void tree_alloc_node(struct cl_tree *tree, struct tree_obj *obj);
static void tree_try_gc_obj(struct cl_tree *tree, struct tree_obj *obj);
static int tree_update_after_mutation(struct cl_tree *tree, struct tree_obj **seeds, size_t seed_count);
static int tree_update_walk(struct cl_tree *tree, struct tree_obj **seeds, size_t seed_count);
static void tree_mark_listed(struct cl_tree *tree);
#ifdef CL_TREE_TEST_HOOKS
static int tree_test_object_chains(const struct cl_tree *tree);
static int tree_test_node_chains(const struct cl_tree *tree);
#endif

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
	created->again_gen = 1U;
#ifdef CL_TREE_TEST_HOOKS
	/* Lets a test start three of the pass counts near where they come round. */
	created->visit_gen = cl_tree_test_gen;
	created->bfs_gen = cl_tree_test_gen;
	created->work_gen = cl_tree_test_gen;
#endif

	/* Makes the place the objects and their texts are kept in. */
	error = cl_arena_new(sizeof(struct tree_obj), &created->arena);
	if (error != 0) {
		cl_tree_free(created);
		return error;
	}

	/* Takes the smallest table of name chains, which a later put only widens. */
	created->name_heads = calloc(TREE_HEADS, sizeof(*created->name_heads));
	if (created->name_heads == NULL) {
		cl_tree_free(created);
		return ENOMEM;
	}
	created->name_cap = TREE_HEADS;

	/* Takes the smallest table of identifier chains, which is widened the same way. */
	created->object_heads = calloc(TREE_HEADS, sizeof(*created->object_heads));
	if (created->object_heads == NULL) {
		cl_tree_free(created);
		return ENOMEM;
	}
	created->object_cap = TREE_HEADS;

	/* Takes the smallest table of node number chains, which is widened the same way. */
	created->node_heads = calloc(TREE_HEADS, sizeof(*created->node_heads));
	if (created->node_heads == NULL) {
		cl_tree_free(created);
		return ENOMEM;
	}
	created->node_cap = TREE_HEADS;

	/* Initializes the root object node and maps its identifier and node 1. */
	error = tree_obj_new(created, root, &root_obj);
	if (error != 0) {
		cl_tree_free(created);
		return error;
	}
	root_obj->has_entry = 1;
	root_obj->exists = 1;
	root_obj->item_kind = CL_FOLDER;
	root_obj->reachable_from_root = 1;
	root_obj->cache_dirty = 1;
	root_obj->changed = 1ULL;
	created->root = root_obj;

	/* Inserts root into the object index and gives it node number 1. */
	tree_object_link(created, root_obj);
	tree_node_set(created, root_obj, 1ULL);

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
	struct tree_obj *repl;
	struct tree_obj *seeds[4];
	uint32_t replaces;
	size_t seed_count;
	struct tree_stage stage;
	int fresh;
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
	const char *new_eff_name;
	const char *new_eff_ver;
	const char *new_eff_url;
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
	fresh = 0;
	if (obj == NULL)
		fresh = 1;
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

	/* Pre-duplicates the previous visible attributes to detect folder changes. */
	old_shown_parent = tree_at(tree, obj->shown_parent);
	old_kind = tree_eff_kind(obj);
	old_size = tree_eff_size(obj);
	old_modified = tree_eff_modified(obj);
	old_created = tree_eff_created(obj);
	old_read_only = tree_eff_read_only(obj);
	old_waiting = tree_eff_waiting(obj);
	old_prio = obj->local_name_priority;
	old_node = obj->node;
	old_eff_name = NULL;
	old_eff_ver = NULL;
	old_eff_url = NULL;
	if (old_shown_parent != NULL) {
		error = 0;
		old_eff_name = tree_strdup_opt(tree_eff_name(tree, obj), &error);
		if (error == 0)
			old_eff_ver = tree_strdup_opt(tree_eff_version(tree, obj), &error);
		if (error == 0)
			old_eff_url = tree_strdup_opt(tree_eff_url(tree, obj), &error);
		if (error != 0) {
			free(old_eff_name);
			free(old_eff_ver);
			free(old_eff_url);
			tree_free_stage(tree, &stage);
			return ENOMEM;
		}
	}

	/*
	 * Takes the records the update needs while nothing of the object has
	 * changed yet, so that a failure leaves every answer as it was.
	 */
	error = tree_local_reserve(tree, obj, &stage);
	if (error != 0) {
		tree_local_trim_targets(tree, stage.edits, stage.edit_count, stage.write_rec);
		tree_local_trim(obj);
		free(old_eff_name);
		free(old_eff_ver);
		free(old_eff_url);
		tree_free_stage(tree, &stage);
		if (fresh != 0)
			tree_try_gc_obj(tree, obj);
		return error;
	}

	/* Takes the object out of the service's lists before its name or folder changes. */
	tree_svc_detach(tree, obj);

	/* Updates service item counters and replaces stored item, edit, and write records. */
	old_has_item = obj->has_item;
	if (old_has_item != 0 && stage.has_item == 0) {
		tree->service_item_count--;
	} else if (old_has_item == 0 && stage.has_item != 0) {
		tree->service_item_count++;
	}
	if (obj->local != NULL) {
		tree_free_edits(obj->local->edits, obj->local->edit_count);
		tree_free_write(obj->local->write_rec);
		obj->local->edits = stage.edits;
		obj->local->edit_count = stage.edit_count;
		obj->local->write_rec = stage.write_rec;
	}

	obj->has_item = stage.has_item;
	obj->item_kind = stage.item_kind;
	if (stage.has_item == 0)
		obj->item_kind = CL_FILE;
	obj->item_size = stage.item_size;
	obj->item_modified = stage.item_modified;
	obj->item_created = stage.item_created;
	obj->item_read_only = stage.item_read_only;
	tree_item_name_set(tree, obj, stage.item_name);
	tree_item_text_set(tree, &obj->item_version, stage.item_version);
	tree_item_text_set(tree, &obj->item_url, stage.item_url);
	obj->has_entry = (stage.has_item != 0 || stage.edit_count > 0U || stage.write_rec != NULL) ? 1 : 0;
	obj->put_gen = tree->again_gen;

	/* Puts the object in its folder's list and in the chain of its name. */
	if (stage.svc_parent_obj != NULL)
		tree_svc_attach(tree, stage.svc_parent_obj, obj);

	/* Recomputes the object's overlay and resolves any cycles or placement changes. */
	old_eff_parent = NULL;
	old_repl = NULL;
	repl_changed = 0;
	error = tree_compute_overlay(tree, obj, &old_eff_parent, &old_repl, &repl_changed);
	if (error != 0) {
		free(old_eff_name);
		free(old_eff_ver);
		free(old_eff_url);
		return error;
	}
	seed_count = 0U;
	seeds[seed_count++] = obj;
	if (old_repl != NULL && old_repl != obj)
		seeds[seed_count++] = old_repl;
	replaces = tree_replaces(obj);
	repl = tree_at(tree, replaces);
	if (repl != NULL && repl != obj && repl != old_repl)
		seeds[seed_count++] = repl;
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
	if (obj->shown_parent != 0U && obj->node == 0ULL)
		tree_alloc_node(tree, obj);

	/* Bumps the parent folder change counter when visible attributes changed. */
	if (old_shown_parent != NULL && obj->shown_parent == old_shown_parent->number) {
		visible_changed = 0;
		new_eff_name = tree_eff_name(tree, obj);
		new_eff_ver = tree_eff_version(tree, obj);
		new_eff_url = tree_eff_url(tree, obj);
		if (old_kind != tree_eff_kind(obj) ||
		    old_size != tree_eff_size(obj) ||
		    old_modified != tree_eff_modified(obj) ||
		    old_created != tree_eff_created(obj) ||
		    old_read_only != tree_eff_read_only(obj) ||
		    old_waiting != tree_eff_waiting(obj) ||
		    old_prio != obj->local_name_priority ||
		    old_node != obj->node) {
			visible_changed = 1;
		} else if ((old_eff_name == NULL) != (new_eff_name == NULL) ||
			   (old_eff_name != NULL && strcmp(old_eff_name, new_eff_name) != 0)) {
			visible_changed = 1;
		} else if ((old_eff_ver == NULL) != (new_eff_ver == NULL) ||
			   (old_eff_ver != NULL && strcmp(old_eff_ver, new_eff_ver) != 0)) {
			visible_changed = 1;
		} else if ((old_eff_url == NULL) != (new_eff_url == NULL) ||
			   (old_eff_url != NULL && strcmp(old_eff_url, new_eff_url) != 0)) {
			visible_changed = 1;
		}
		if (visible_changed != 0)
			tree_mark_folder_dirty(tree, old_shown_parent, 1);
	}

	free(old_eff_name);
	free(old_eff_ver);
	free(old_eff_url);

	/* Gives back the records that hold nothing now, the former target's and the unused ones'. */
	if (obj->local != NULL)
		tree_local_trim_targets(tree, obj->local->edits, obj->local->edit_count, obj->local->write_rec);
	if (old_repl != NULL)
		tree_local_trim(old_repl);
	tree_local_trim(obj);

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
	struct tree_obj *child;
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
	if (folder != tree->root && folder->shown_parent == 0U)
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
		child = tree_at(tree, folder->cache[mid]);
		cmp = strcmp(tree_text(tree, child->shown_name), name);
		if (cmp == 0) {
			tree_fill_seen(tree, child, seen);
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
	struct tree_obj *folder;
	int error;

	/* Validates arguments and resolves the object identifier. */
	if (tree == NULL || object == NULL || object[0] == '\0' || seen == NULL)
		return EINVAL;
	resolved = tree_resolve(tree, object);
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL)
		return ENOENT;
	if (obj != tree->root && obj->shown_parent == 0U)
		return ENOENT;

	/* Ensures the parent folder's disambiguated shown names are current. */
	folder = tree_at(tree, obj->shown_parent);
	if (folder != NULL && folder->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, folder);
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
	struct tree_obj *folder;
	int error;

	/* Validates arguments and searches the runtime node index. */
	if (tree == NULL || node == 0ULL || seen == NULL)
		return EINVAL;
	obj = tree_node_find(tree, node);
	if (obj == NULL)
		return ENOENT;
	if (obj != tree->root && obj->shown_parent == 0U)
		return ENOENT;

	/* Ensures the parent folder's disambiguated shown names are current. */
	folder = tree_at(tree, obj->shown_parent);
	if (folder != NULL && folder->cache_dirty != 0) {
		error = tree_build_folder_cache(tree, folder);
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
	struct tree_obj *folder;

	/* Rejects invalid inputs and refuses renumbering the root node. */
	if (tree == NULL || object == NULL || object[0] == '\0')
		return EINVAL;
	resolved = tree_resolve(tree, object);
	if (strcmp(resolved, tree->root_id) == 0)
		return EINVAL;
	obj = tree_obj_find(tree, resolved);
	if (obj == NULL || obj->shown_parent == 0U)
		return ENOENT;

	/* Detaches the previous node number and assigns a new sequence number. */
	tree_node_set(tree, obj, 0ULL);
	tree_alloc_node(tree, obj);
	folder = tree_at(tree, obj->shown_parent);
	folder->changed++;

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
	struct tree_obj *folder;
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

	/* Moves the object to the chain of the number, which it holds from now on. */
	tree_node_set(tree, obj, node);
	if ((node >> 32) == tree->start) {
		low_seq = (uint32_t)(node & 0xffffffffULL);
		if (low_seq >= tree->next_seq)
			tree->next_seq = low_seq + 1U;
	}
	folder = tree_at(tree, obj->shown_parent);
	if (folder != NULL)
		folder->changed++;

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
	struct tree_obj *folder;
	uint64_t moved;
	uint32_t new_object;
	size_t replacers;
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

	/* Looks up the objects of both identifiers. */
	obj_from = tree_obj_find(tree, from);
	obj_to = tree_obj_find(tree, final_to);

	/*
	 * Takes the record that "to" needs for the replacements moved to it while
	 * nothing has changed yet.
	 */
	if (obj_from != NULL && obj_to != NULL) {
		replacers = tree_replaced_by_count(obj_from);
		if (replacers > 0U) {
			error = tree_local_ensure(tree, obj_to);
			if (error != 0)
				return error;
		}
	}

	/* Inserts the mapping before transferring object state. */
	error = tree_became_insert(tree, from, to);
	if (error != 0) {
		if (obj_to != NULL)
			tree_local_trim(obj_to);
		return error;
	}

	/* An object that was never told of has no state to transfer. */
	if (obj_from == NULL)
		return 0;

	/* Re-keys obj_from directly to final_to when final_to has no entry yet. */
	if (obj_to == NULL) {
		error = cl_arena_text(tree->arena, final_to, &new_object);
		if (error != 0)
			return error;

		/* The object leaves its chain before the text it is chained by is given back. */
		tree_object_unlink(tree, obj_from);
		cl_arena_drop(tree->arena, obj_from->object);
		obj_from->object = new_object;
		obj_from->object_hash = (uint32_t)tree_hash_str(final_to);
		tree_object_link(tree, obj_from);
		folder = tree_at(tree, obj_from->shown_parent);
		tree_mark_folder_dirty(tree, folder, 1);
		return 0;
	}

	/* Transfers node number from obj_from only when obj_to has none yet. */
	if (obj_to->node == 0ULL && obj_from->node != 0ULL) {
		moved = obj_from->node;
		tree_node_set(tree, obj_from, 0ULL);
		tree_node_set(tree, obj_to, moved);
		folder = tree_at(tree, obj_to->shown_parent);
		if (folder != NULL)
			folder->changed++;
	} else {
		tree_node_set(tree, obj_from, 0ULL);
	}

	/* Moves all effective-parent children from obj_from to obj_to. */
	child = tree_at(tree, obj_from->eff_children_head);
	while (child != NULL) {
		next = tree_at(tree, child->eff_next);
		tree_eff_detach(tree, child);
		tree_eff_attach(tree, obj_to, child);
		child = next;
	}

	/* Moves all service children, whose names are then chained under obj_to. */
	while (obj_from->svc_head != 0U) {
		child = tree_at(tree, obj_from->svc_head);
		tree_svc_detach(tree, child);
		tree_svc_attach(tree, obj_to, child);
	}

	/* Moves all replacement-target references from obj_from to obj_to. */
	repl = NULL;
	if (obj_from->local != NULL)
		repl = tree_at(tree, obj_from->local->repl_head);
	while (repl != NULL) {
		next = tree_at(tree, repl->local->repl_next);
		tree_repl_detach(tree, repl);
		tree_repl_attach(tree, obj_to, repl);
		repl = next;
	}

	/* Moves visible children over and drops obj_from from indexes. */
	child = tree_at(tree, obj_from->shown_children_head);
	while (child != NULL) {
		next = tree_at(tree, child->shown_next);
		tree_shown_detach(tree, child);
		tree_shown_attach(tree, obj_to, child);
		child = next;
	}
	if (obj_from->shown_parent != 0U) {
		folder = tree_at(tree, obj_from->shown_parent);
		tree_mark_folder_dirty(tree, folder, 1);
		tree_shown_detach(tree, obj_from);
		tree->visible_count--;
	}
	tree_svc_detach(tree, obj_from);
	if (obj_from->has_item != 0)
		tree->service_item_count--;
	tree_eff_detach(tree, obj_from);
	tree_repl_detach(tree, obj_from);
	tree_object_unlink(tree, obj_from);

	/* The objects to look at again must not lead to the one that goes. */
	tree->suppressed_count = tree_drop_listed(tree->suppressed_objs, tree->suppressed_count, obj_from);
	tree->ring_count = tree_drop_listed(tree->ring_objs, tree->ring_count, obj_from);
	tree_free_obj(tree, obj_from);

	/* Recomputes placement across obj_to's updated subtree. */
	seeds[0] = obj_to;
	error = tree_update_after_mutation(tree, seeds, 1U);
	if (error != 0)
		return error;
	for (child = tree_at(tree, obj_to->eff_children_head); child != NULL; child = tree_at(tree, child->eff_next)) {
		error = tree_propagate_subtree(tree, child);
		if (error != 0)
			return error;
	}

	/* Gives back the record of "to" if the moves left it nothing to hold. */
	tree_local_trim(obj_to);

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
	struct tree_obj *folder;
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

	/* Transfers object's node to fresh and gives object a fresh node number. */
	old_node = obj->node;
	tree_node_set(tree, obj, 0ULL);
	tree_node_set(tree, fresh_obj, old_node);
	tree_alloc_node(tree, obj);
	folder = tree_at(tree, fresh_obj->shown_parent);
	if (folder != NULL)
		folder->changed++;
	folder = tree_at(tree, obj->shown_parent);
	if (folder != NULL)
		folder->changed++;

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
	struct tree_obj *child;
	int error;

	/* Validates arguments and resolves the parent folder. */
	if (tree == NULL || parent == NULL || at == NULL || seen == NULL)
		return EINVAL;
	resolved = tree_resolve(tree, parent);
	folder = tree_obj_find(tree, resolved);
	if (folder == NULL)
		return ENOENT;
	if (folder != tree->root && folder->shown_parent == 0U)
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
	child = tree_at(tree, folder->cache[*at]);
	tree_fill_seen(tree, child, seen);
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
	if (cur != tree->root && cur->shown_parent == 0U)
		return 0;
	if (target != tree->root && target->shown_parent == 0U)
		return 0;

	/* Walks visible ancestors with a strict step bound. */
	limit = tree->visible_count + 2U;
	for (steps = 0U; cur != NULL && steps < limit; steps++) {
		if (cur == target)
			return 1;
		cur = tree_at(tree, cur->shown_parent);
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
	struct tree_obj *folder;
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
	if (obj == NULL || obj->shown_parent == 0U)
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
		folder = tree_at(tree, cur->shown_parent);
		if (folder != NULL && folder->cache_dirty != 0) {
			error = tree_build_folder_cache(tree, folder);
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
		cur = folder;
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
	(void)tree_next_gen(tree, &tree->again_gen, offsetof(struct tree_obj, put_gen));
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
	uint32_t number;
	uint32_t last;
	uint32_t replaces;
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
	last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		/* A record given back reads its number as 0. */
		obj = tree_at(tree, number);
		if (obj->number == 0U)
			continue;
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
		replaces = tree_replaces(obj);
		if (replaces != 0U) {
			error = tree_push_work(&seeds, &seed_count, &seed_cap, tree_at(tree, replaces));
			if (error != 0) {
				free(stale);
				free(seeds);
				return error;
			}
		}
		if (obj->shown_parent != 0U) {
			tree_mark_folder_dirty(tree, tree_at(tree, obj->shown_parent), 1);
			tree_shown_detach(tree, obj);
			tree->visible_count--;
		}
		tree_svc_detach(tree, obj);
		if (obj->has_item != 0)
			tree->service_item_count--;
		tree_item_name_set(tree, obj, 0U);
		tree_item_text_set(tree, &obj->item_version, 0U);
		tree_item_text_set(tree, &obj->item_url, 0U);
		obj->has_item = 0;
		obj->item_kind = CL_FILE;
		obj->item_size = 0ULL;
		obj->item_modified = 0;
		obj->item_created = 0;
		obj->item_read_only = 0;
		if (obj->local != NULL) {
			tree_free_edits(obj->local->edits, obj->local->edit_count);
			obj->local->edits = NULL;
			obj->local->edit_count = 0U;
			tree_free_write(obj->local->write_rec);
			obj->local->write_rec = NULL;
		}
		obj->has_entry = 0;
		obj->exists = 0;
		obj->removed_locally = 0;
		obj->has_local_content = 0;
		obj->local_name_priority = 0;

		/* A record kept for a replacement shows the nothing that is left. */
		if (obj->local != NULL)
			tree_local_show_service(tree, obj);
		tree_eff_detach(tree, obj);
		tree_repl_detach(tree, obj);
		tree_node_set(tree, obj, 0ULL);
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
	struct tree_obj *obj;
	uint32_t number;
	uint32_t last;
	size_t idx;

	/* Allows freeing a null pointer safely. */
	if (tree == NULL)
		return;

	/* Releases what every object still in use holds; a tree whose place was never made has none. */
	last = 0U;
	if (tree->arena != NULL)
		last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		obj = tree_at(tree, number);
		if (obj->number != 0U)
			tree_free_obj(tree, obj);
	}

	/* Releases the heads of the tables of chains; the chains are in the objects. */
	free(tree->object_heads);
	free(tree->node_heads);
	free(tree->name_heads);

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
	struct tree_obj *folder;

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
	if (obj->svc_parent != 0U) {
		folder = tree_at(tree, obj->svc_parent);
		*parent = tree_text(tree, folder->object);
	}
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
	struct tree_obj *obj;
	uint64_t hash;
	uint32_t number;
	int same;

	/* Validates arguments and locates the parent folder in the tree. */
	if (context == NULL || parent == NULL || name == NULL ||
	    at == NULL || object == NULL)
		return EINVAL;
	tree = (struct cl_tree *)context;
	resolved = tree_resolve(tree, parent);
	parent_obj = tree_obj_find(tree, resolved);
	if (parent_obj == NULL)
		return ENOENT;

	/*
	 * Starts at the head of the chain, or past the object given last, which
	 * must still be there and in this folder.
	 */
	if (*at == 0U) {
		hash = tree_hash_name(parent_obj, name);
		number = tree->name_heads[(size_t)hash & (tree->name_cap - 1U)];
	} else {
		obj = tree_at(tree, (uint32_t)*at);
		if (obj == NULL || obj->number == 0U || obj->svc_parent != parent_obj->number)
			return ENOENT;
		number = obj->name_next;
	}

	/* A chain also holds other folders and names, which are passed over. */
	while (number != 0U) {
		obj = tree_at(tree, number);
		if (obj->svc_parent == parent_obj->number) {
			same = cl_name_same_folded(tree_text(tree, obj->item_name), name);
			if (same != 0) {
				*object = tree_text(tree, obj->object);
				*at = number;
				return 0;
			}
		}
		number = obj->name_next;
	}

	/* Reports that no other object there has the name. */
	return ENOENT;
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
	struct tree_obj *obj;
	uint32_t number;

	/* Validates arguments and locates the folder. */
	if (context == NULL || folder == NULL || at == NULL || object == NULL)
		return EINVAL;
	tree = (struct cl_tree *)context;
	resolved = tree_resolve(tree, folder);
	folder_obj = tree_obj_find(tree, resolved);
	if (folder_obj == NULL)
		return ENOENT;

	/*
	 * Starts at the folder's first, or past the object given last, which must
	 * still be there and in this folder.
	 */
	if (*at == 0U) {
		number = folder_obj->svc_head;
	} else {
		obj = tree_at(tree, (uint32_t)*at);
		if (obj == NULL || obj->number == 0U || obj->svc_parent != folder_obj->number)
			return ENOENT;
		number = obj->svc_next;
	}
	if (number == 0U)
		return ENOENT;

	/* Succeeded: delivered one direct service child. */
	obj = tree_at(tree, number);
	*object = tree_text(tree, obj->object);
	*at = number;
	return 0;
}

#ifdef CL_TREE_TEST_HOOKS
/*
 * For the tests: 0 when every name chain is linked both ways, its heads have
 * none before them, each object is under its own head, the count is right, and
 * the identifier and node number chains are whole too.
 */
int
cl_tree_test_chains(
	const struct cl_tree *tree)
{
	struct tree_obj *obj;
	struct tree_obj *folder;
	uint64_t hash;
	size_t idx;
	size_t seen;
	uint32_t number;
	uint32_t before;
	int broken;

	/* Checks the chains every object is in by its identifier. */
	broken = tree_test_object_chains(tree);
	if (broken != 0)
		return 1;

	/* Checks the chains of the objects that have a node number. */
	broken = tree_test_node_chains(tree);
	if (broken != 0)
		return 1;

	/* Walks every name chain, stopping one that goes round. */
	seen = 0U;
	for (idx = 0U; idx < tree->name_cap; idx++) {
		before = 0U;
		for (number = tree->name_heads[idx]; number != 0U; number = obj->name_next) {
			obj = tree_at(tree, number);
			if (obj == NULL || obj->name_prev != before || obj->svc_parent == 0U)
				return 1;
			folder = tree_at(tree, obj->svc_parent);
			hash = tree_hash_name(folder, tree_text(tree, obj->item_name));
			if (((size_t)hash & (tree->name_cap - 1U)) != idx)
				return 1;
			seen++;
			if (seen > tree->name_count)
				return 1;
			before = number;
		}
	}
	if (seen != tree->name_count)
		return 1;

	/* Succeeded: the chains are whole. */
	return 0;
}

/*
 * For the tests: how many objects have a record of a change, a write or a
 * replacement.
 */
size_t
cl_tree_test_locals(
	const struct cl_tree *tree)
{
	const struct tree_obj *obj;
	size_t held;
	uint32_t number;
	uint32_t last;

	/* Counts the records of the objects in use. */
	held = 0U;
	last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		obj = tree_at(tree, number);
		if (obj->number != 0U && obj->local != NULL)
			held++;
	}

	/* Succeeded: counted them. */
	return held;
}

/*
 * For the tests: moves the pass counts of a tree forward to value, between two
 * calls, so that they can be made to come round often.  A count already past
 * value stays: a count moved back would give a mark a second time.
 */
void
cl_tree_test_counts(
	struct cl_tree *tree,
	uint32_t value)
{
	if (tree->visit_gen < value)
		tree->visit_gen = value;
	if (tree->bfs_gen < value)
		tree->bfs_gen = value;
	if (tree->work_gen < value)
		tree->work_gen = value;
	if (tree->again_gen < value)
		tree->again_gen = value;
}

/* Checks that every object in use is in the chain of its identifier, and nothing else is. */
static int
tree_test_object_chains(
	const struct cl_tree *tree)
{
	struct tree_obj *obj;
	const char *key;
	size_t idx;
	size_t seen;
	size_t used;
	uint32_t number;
	uint32_t last;
	uint32_t hash;

	/* Walks every chain, stopping one that goes round or meets a record given back. */
	seen = 0U;
	for (idx = 0U; idx < tree->object_cap; idx++) {
		for (number = tree->object_heads[idx]; number != 0U; number = obj->object_next) {
			obj = tree_at(tree, number);
			if (obj == NULL || obj->number != number)
				return 1;
			key = tree_text(tree, obj->object);
			hash = (uint32_t)tree_hash_str(key);
			if (obj->object_hash != hash || ((size_t)hash & (tree->object_cap - 1U)) != idx)
				return 1;
			seen++;
			if (seen > tree->object_count)
				return 1;
		}
	}

	/* Counts the objects in use, which are the ones the chains must hold. */
	used = 0U;
	last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		obj = tree_at(tree, number);
		if (obj->number != 0U)
			used++;
	}
	if (seen != tree->object_count || used != tree->object_count)
		return 1;

	/* Succeeded: the chains hold every object once. */
	return 0;
}

/* Checks that every object with a node number is in the chain of it, and nothing else is. */
static int
tree_test_node_chains(
	const struct cl_tree *tree)
{
	struct tree_obj *obj;
	size_t idx;
	size_t seen;
	size_t used;
	uint32_t number;
	uint32_t last;

	/* Walks every chain, stopping one that goes round or meets a record given back. */
	seen = 0U;
	for (idx = 0U; idx < tree->node_cap; idx++) {
		for (number = tree->node_heads[idx]; number != 0U; number = obj->node_next) {
			obj = tree_at(tree, number);
			if (obj == NULL || obj->number != number || obj->node == 0ULL)
				return 1;
			if (((size_t)tree_hash_u64(obj->node) & (tree->node_cap - 1U)) != idx)
				return 1;
			seen++;
			if (seen > tree->node_count)
				return 1;
		}
	}

	/* Counts the objects in use that have a number. */
	used = 0U;
	last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		obj = tree_at(tree, number);
		if (obj->number != 0U && obj->node != 0ULL)
			used++;
	}
	if (seen != tree->node_count || used != tree->node_count)
		return 1;

	/* Succeeded: the chains hold every numbered object once. */
	return 0;
}
#endif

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

/* Hashes the ASCII-folded name together with the number of its folder. */
static uint64_t
tree_hash_name(
	const struct tree_obj *parent,
	const char *name)
{
	const unsigned char *cursor;
	uint64_t hash;
	uint32_t number;
	unsigned byte;

	/* Takes the bytes of the name as cl_name_same_folded compares them. */
	hash = TREE_FNV_OFFSET;
	for (cursor = (const unsigned char *)name; *cursor != '\0'; cursor++) {
		hash ^= (uint64_t)tree_ascii_lower(*cursor);
		hash *= TREE_FNV_PRIME;
	}

	/* Adds the folder, so that one name in many folders spreads over the chains. */
	number = parent->number;
	for (byte = 0U; byte < 4U; byte++) {
		hash ^= (uint64_t)((number >> (byte * 8U)) & 0xffU);
		hash *= TREE_FNV_PRIME;
	}

	/* The hash of the pair. */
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

/* Finds the object of a number of the arena's; NULL for 0. */
static struct tree_obj *
tree_at(
	const struct cl_tree *tree,
	uint32_t number)
{
	struct tree_obj *obj;

	/* A link of 0 has no object behind it. */
	obj = cl_arena_at(tree->arena, number);
	return obj;
}

/*
 * Begins the next pass of one kind and gives its mark; field is the place in an
 * object of that kind's mark.  When the count comes round, the marks of the kind
 * are cleared on every object, so that an old one cannot be taken for a new one.
 * The other kinds' marks, which an outer pass may be using, are left alone.
 */
static uint32_t
tree_next_gen(
	struct cl_tree *tree,
	uint32_t *gen,
	size_t field)
{
	struct tree_obj *obj;
	uint32_t *mark;
	uint32_t number;
	uint32_t last;

	/* 0 is the mark of an object no pass has been to, so it is never given. */
	(*gen)++;
	if (*gen != 0U)
		return *gen;

	/* Clears the mark of the kind on every object in use. */
	last = cl_arena_last(tree->arena);
	for (number = 1U; number <= last; number++) {
		obj = tree_at(tree, number);
		if (obj->number == 0U)
			continue;
		mark = (uint32_t *)((unsigned char *)obj + field);
		*mark = 0U;
	}

	/* Succeeded: the count goes on from its first value. */
	*gen = 1U;
	return 1U;
}

/* The kind the object shows as. */
static unsigned
tree_eff_kind(
	const struct tree_obj *obj)
{
	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_kind;

	/* Without one the service's own shows. */
	return obj->item_kind;
}

/* The size the object shows. */
static uint64_t
tree_eff_size(
	const struct tree_obj *obj)
{
	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_size;

	/* Without one the service's own shows. */
	return obj->item_size;
}

/* The time of change the object shows. */
static int64_t
tree_eff_modified(
	const struct tree_obj *obj)
{
	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_modified;

	/* Without one the service's own shows. */
	return obj->item_modified;
}

/* The time of making the object shows. */
static int64_t
tree_eff_created(
	const struct tree_obj *obj)
{
	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_created;

	/* Without one the service's own shows. */
	return obj->item_created;
}

/* Whether the object shows as one that cannot be written. */
static int
tree_eff_read_only(
	const struct tree_obj *obj)
{
	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_read_only;

	/* Without one the service's own shows. */
	return obj->item_read_only;
}

/* Whether a change or a write of the object waits for the service. */
static unsigned
tree_eff_waiting(
	const struct tree_obj *obj)
{
	/* Only a record can hold something that waits. */
	if (obj->local != NULL)
		return obj->local->eff_waiting;

	/* Nothing waits. */
	return 0U;
}

/* The name the object shows before it is made unlike its neighbours'; NULL: none. */
static const char *
tree_eff_name(
	const struct cl_tree *tree,
	const struct tree_obj *obj)
{
	const char *text;

	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_name;

	/* Without one the service's own shows. */
	text = tree_text(tree, obj->item_name);
	return text;
}

/* The version the object shows; NULL: none. */
static const char *
tree_eff_version(
	const struct cl_tree *tree,
	const struct tree_obj *obj)
{
	const char *text;

	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_version;

	/* Without one the service's own shows. */
	text = tree_text(tree, obj->item_version);
	return text;
}

/* The address the object shows; NULL: none. */
static const char *
tree_eff_url(
	const struct cl_tree *tree,
	const struct tree_obj *obj)
{
	const char *text;

	/* A record holds what shows with the changes laid over. */
	if (obj->local != NULL)
		return obj->local->eff_url;

	/* Without one the service's own shows. */
	text = tree_text(tree, obj->item_url);
	return text;
}

/* The number of the object this one takes the place of; 0: none. */
static uint32_t
tree_replaces(
	const struct tree_obj *obj)
{
	/* Only a record can name one. */
	if (obj->local != NULL)
		return obj->local->replaces;

	/* The object takes no one's place. */
	return 0U;
}

/* How many objects take the place of this one. */
static size_t
tree_replaced_by_count(
	const struct tree_obj *obj)
{
	/* Only a record can count them. */
	if (obj->local != NULL)
		return obj->local->replaced_by_count;

	/* No object takes its place. */
	return 0U;
}

/* How many waiting changes the object has. */
static size_t
tree_edit_count(
	const struct tree_obj *obj)
{
	/* Only a record can hold changes. */
	if (obj->local != NULL)
		return obj->local->edit_count;

	/* The object has none. */
	return 0U;
}

/* Sets what the object's record shows to what the service holds of it. */
static void
tree_local_show_service(
	const struct cl_tree *tree,
	struct tree_obj *obj)
{
	struct tree_local *local;

	/* The same values as are read from an object without a record. */
	local = obj->local;
	local->eff_kind = obj->item_kind;
	local->eff_size = obj->item_size;
	local->eff_modified = obj->item_modified;
	local->eff_created = obj->item_created;
	local->eff_read_only = obj->item_read_only;
	local->eff_waiting = 0U;
	local->eff_name = tree_text(tree, obj->item_name);
	local->eff_version = tree_text(tree, obj->item_version);
	local->eff_url = tree_text(tree, obj->item_url);
}

/*
 * Gives obj its record of what only a thing with a waiting change, a write or a
 * replacement has, if it has none.  A new one shows what the service holds, so
 * taking it changes no answer.
 */
static int
tree_local_ensure(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	struct tree_local *local;
#ifdef CL_TREE_TEST_HOOKS
	int refused;
#endif

	/* One record serves all of them. */
	if (obj->local != NULL)
		return 0;

#ifdef CL_TREE_TEST_HOOKS
	/* Lets a test refuse the record. */
	refused = cl_tree_test_local();
	if (refused != 0)
		return ENOMEM;
#endif

	/* Takes a record of zeroes: no change, no write, no replacement. */
	local = calloc(1U, sizeof(*local));
	if (local == NULL)
		return ENOMEM;
	obj->local = local;
	tree_local_show_service(tree, obj);

	/* Succeeded: the object has its record. */
	return 0;
}

/*
 * Frees obj's record if it holds no change, write or replacement.  Never called
 * while a list of replacers is walked.
 */
static void
tree_local_trim(
	struct tree_obj *obj)
{
	struct tree_local *local;

	/* An object without a record has nothing to give back. */
	local = obj->local;
	if (local == NULL)
		return;

	/* Anything still held keeps the record. */
	if (local->edit_count > 0U)
		return;
	if (local->write_rec != NULL)
		return;
	if (local->replaces != 0U)
		return;
	if (local->replaced_by_count > 0U)
		return;

	/* What the object shows is read from the service's fields from now on. */
	free(local);
	obj->local = NULL;
}

/* Gives a record to the object id names as replaced; no name or no object: nothing. */
static int
tree_local_ensure_named(
	struct cl_tree *tree,
	const char *id)
{
	const char *resolved;
	struct tree_obj *target;
	int error;

	/* No name replaces nothing. */
	if (id == NULL || id[0] == '\0')
		return 0;

	/* Finds the object as the overlay does. */
	resolved = tree_resolve(tree, id);
	target = tree_obj_find(tree, resolved);
	if (target == NULL)
		return 0;

	/* Takes its record. */
	error = tree_local_ensure(tree, target);
	if (error != 0)
		return error;

	/* Succeeded: the object can be linked to without another allocation. */
	return 0;
}

/* Gives back the record of the object id names as replaced, if it holds nothing. */
static void
tree_local_trim_named(
	struct cl_tree *tree,
	const char *id)
{
	const char *resolved;
	struct tree_obj *target;

	/* No name replaces nothing. */
	if (id == NULL || id[0] == '\0')
		return;

	/* Finds the object as the overlay does. */
	resolved = tree_resolve(tree, id);
	target = tree_obj_find(tree, resolved);
	if (target != NULL)
		tree_local_trim(target);
}

/*
 * Takes every record that laying stage over obj can need: obj's own for the
 * changes and the write, and one for each object they name as replaced.
 */
static int
tree_local_reserve(
	struct cl_tree *tree,
	struct tree_obj *obj,
	const struct tree_stage *stage)
{
	size_t idx;
	int error;

	/* A thing with neither a waiting change nor a write needs none. */
	if (stage->edit_count == 0U && stage->write_rec == NULL)
		return 0;
	error = tree_local_ensure(tree, obj);
	if (error != 0)
		return error;

	/* The overlay links the object to one of the things its changes name. */
	for (idx = 0U; idx < stage->edit_count; idx++) {
		error = tree_local_ensure_named(tree, stage->edits[idx].replaces);
		if (error != 0)
			return error;
	}

	/* The write can name one too. */
	if (stage->write_rec != NULL) {
		error = tree_local_ensure_named(tree, stage->write_rec->replaces);
		if (error != 0)
			return error;
	}

	/* Succeeded: laying the changes over obj allocates no record. */
	return 0;
}

/* Gives back the records of the objects the changes and the write name, where they hold nothing. */
static void
tree_local_trim_targets(
	struct cl_tree *tree,
	const struct tree_edit *edits,
	size_t count,
	const struct tree_write *write_rec)
{
	size_t idx;

	/* A target the object is linked to still counts it and keeps its record. */
	for (idx = 0U; idx < count; idx++)
		tree_local_trim_named(tree, edits[idx].replaces);
	if (write_rec != NULL)
		tree_local_trim_named(tree, write_rec->replaces);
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

/* Doubles the heads of the identifier chains; without memory the table stays as it is. */
static void
tree_object_grow(
	struct cl_tree *tree)
{
	uint32_t *heads;
	struct tree_obj *obj;
	size_t cap;
	size_t idx;
	size_t pos;
	uint32_t number;
	uint32_t next;
#ifdef CL_TREE_TEST_HOOKS
	int refused;

	/* Lets a test refuse the wider table. */
	refused = cl_tree_test_grow();
	if (refused != 0)
		return;
#endif

	/* Takes a table of twice the heads; longer chains still answer rightly. */
	cap = tree->object_cap * 2U;
	heads = calloc(cap, sizeof(*heads));
	if (heads == NULL)
		return;

	/* Moves every chained object to its head in the wider table. */
	for (idx = 0U; idx < tree->object_cap; idx++) {
		for (number = tree->object_heads[idx]; number != 0U; number = next) {
			obj = tree_at(tree, number);
			next = obj->object_next;
			pos = (size_t)obj->object_hash & (cap - 1U);
			obj->object_next = heads[pos];
			heads[pos] = number;
		}
	}

	/* The wider table takes the old one's place. */
	free(tree->object_heads);
	tree->object_heads = heads;
	tree->object_cap = cap;
}

/* Finds an object by the exact bytes of its identifier. */
static struct tree_obj *
tree_obj_find(
	const struct cl_tree *tree,
	const char *key)
{
	struct tree_obj *obj;
	const char *held;
	uint32_t number;
	uint32_t hash;
	size_t pos;
	int differs;

	/* No identifier names no object. */
	if (key == NULL)
		return NULL;

	/* Walks the chain of the identifier. */
	hash = (uint32_t)tree_hash_str(key);
	pos = (size_t)hash & (tree->object_cap - 1U);
	for (number = tree->object_heads[pos]; number != 0U; number = obj->object_next) {
		obj = tree_at(tree, number);
		if (obj->object_hash != hash)
			continue;
		held = tree_text(tree, obj->object);
		differs = strcmp(held, key);
		if (differs == 0)
			return obj;
	}

	/* Reports that no object has the identifier. */
	return NULL;
}

/* Puts obj, whose identifier no other object has, at the head of its identifier's chain. */
static void
tree_object_link(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	size_t pos;

	/* Widens the table so that there is no more than one object for each head. */
	if (tree->object_count >= tree->object_cap)
		tree_object_grow(tree);

	/* Puts the object at the head of its chain. */
	pos = (size_t)obj->object_hash & (tree->object_cap - 1U);
	obj->object_next = tree->object_heads[pos];
	tree->object_heads[pos] = obj->number;
	tree->object_count++;
}

/*
 * Takes obj out of the chain of its identifier.  Its hash must still be the one
 * it was put in with, or its chain would not be found.
 */
static void
tree_object_unlink(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	struct tree_obj *other;
	uint32_t *link;
	size_t pos;

	/* Walks the chain to the link that leads to the object and joins past it. */
	pos = (size_t)obj->object_hash & (tree->object_cap - 1U);
	link = &tree->object_heads[pos];
	while (*link != 0U) {
		if (*link == obj->number) {
			*link = obj->object_next;
			obj->object_next = 0U;
			tree->object_count--;
			return;
		}
		other = tree_at(tree, *link);
		link = &other->object_next;
	}
}

/* Doubles the heads of the node number chains; without memory the table stays as it is. */
static void
tree_node_grow(
	struct cl_tree *tree)
{
	uint32_t *heads;
	struct tree_obj *obj;
	size_t cap;
	size_t idx;
	size_t pos;
	uint32_t number;
	uint32_t next;
#ifdef CL_TREE_TEST_HOOKS
	int refused;

	/* Lets a test refuse the wider table. */
	refused = cl_tree_test_grow();
	if (refused != 0)
		return;
#endif

	/* Takes a table of twice the heads; longer chains still answer rightly. */
	cap = tree->node_cap * 2U;
	heads = calloc(cap, sizeof(*heads));
	if (heads == NULL)
		return;

	/* Moves every chained object to its head in the wider table. */
	for (idx = 0U; idx < tree->node_cap; idx++) {
		for (number = tree->node_heads[idx]; number != 0U; number = next) {
			obj = tree_at(tree, number);
			next = obj->node_next;
			pos = (size_t)tree_hash_u64(obj->node) & (cap - 1U);
			obj->node_next = heads[pos];
			heads[pos] = number;
		}
	}

	/* The wider table takes the old one's place. */
	free(tree->node_heads);
	tree->node_heads = heads;
	tree->node_cap = cap;
}

/* Finds a tree object by its 64-bit node number. */
static struct tree_obj *
tree_node_find(
	const struct cl_tree *tree,
	uint64_t node)
{
	struct tree_obj *obj;
	uint32_t number;
	size_t pos;

	/* No object has number 0. */
	if (node == 0ULL)
		return NULL;

	/* Walks the chain of the number. */
	pos = (size_t)tree_hash_u64(node) & (tree->node_cap - 1U);
	for (number = tree->node_heads[pos]; number != 0U; number = obj->node_next) {
		obj = tree_at(tree, number);
		if (obj->node == node)
			return obj;
	}

	/* Reports that no object holds the number. */
	return NULL;
}

/*
 * Gives obj its node number, 0 for none, and keeps the number chains with it.
 * Nothing else writes a node number.
 */
static void
tree_node_set(
	struct cl_tree *tree,
	struct tree_obj *obj,
	uint64_t node)
{
	struct tree_obj *other;
	uint32_t *link;
	size_t pos;

	/* Takes the object out of the chain of the number it has. */
	if (obj->node != 0ULL) {
		pos = (size_t)tree_hash_u64(obj->node) & (tree->node_cap - 1U);
		link = &tree->node_heads[pos];
		while (*link != 0U) {
			if (*link == obj->number) {
				*link = obj->node_next;
				tree->node_count--;
				break;
			}
			other = tree_at(tree, *link);
			link = &other->node_next;
		}
		obj->node_next = 0U;
	}

	/* Writes the new number; an object with none is in no chain. */
	obj->node = node;
	if (node == 0ULL)
		return;

	/* Widens the table so that there is no more than one object for each head. */
	if (tree->node_count >= tree->node_cap)
		tree_node_grow(tree);

	/* Puts the object at the head of its chain. */
	pos = (size_t)tree_hash_u64(node) & (tree->node_cap - 1U);
	obj->node_next = tree->node_heads[pos];
	tree->node_heads[pos] = obj->number;
	tree->node_count++;
}

/* Doubles the heads of the name chains; without memory the table stays as it is. */
static void
tree_name_grow(
	struct cl_tree *tree)
{
	uint32_t *heads;
	struct tree_obj *obj;
	struct tree_obj *head;
	struct tree_obj *folder;
	uint64_t hash;
	size_t cap;
	size_t idx;
	size_t pos;
	uint32_t number;
	uint32_t next;
#ifdef CL_TREE_TEST_HOOKS
	int refused;

	/* Lets a test refuse the wider table. */
	refused = cl_tree_test_grow();
	if (refused != 0)
		return;
#endif

	/* Takes a table of twice the heads; longer chains still answer rightly. */
	cap = tree->name_cap * 2U;
	heads = calloc(cap, sizeof(*heads));
	if (heads == NULL)
		return;

	/* Moves every chained object to its head in the wider table. */
	for (idx = 0U; idx < tree->name_cap; idx++) {
		for (number = tree->name_heads[idx]; number != 0U; number = next) {
			obj = tree_at(tree, number);
			next = obj->name_next;
			folder = tree_at(tree, obj->svc_parent);
			hash = tree_hash_name(folder, tree_text(tree, obj->item_name));
			pos = (size_t)hash & (cap - 1U);
			obj->name_prev = 0U;
			obj->name_next = heads[pos];
			if (heads[pos] != 0U) {
				head = tree_at(tree, heads[pos]);
				head->name_prev = number;
			}
			heads[pos] = number;
		}
	}

	/* The wider table takes the old one's place. */
	free(tree->name_heads);
	tree->name_heads = heads;
	tree->name_cap = cap;
}

/*
 * Makes parent the service folder of child, in its list, and, when child has a
 * stored name, puts child in the chain of the folder and the name.
 */
static void
tree_svc_attach(
	struct cl_tree *tree,
	struct tree_obj *parent,
	struct tree_obj *child)
{
	struct tree_obj *first;
	const char *name;
	uint64_t hash;
	size_t pos;

	/* Says where the service has it. */
	child->svc_parent = parent->number;

	/* Puts the object at the head of the folder's list. */
	child->svc_prev = 0U;
	child->svc_next = parent->svc_head;
	if (parent->svc_head != 0U) {
		first = tree_at(tree, parent->svc_head);
		first->svc_prev = child->number;
	}
	parent->svc_head = child->number;

	/* An object without a name is in no chain. */
	name = tree_text(tree, child->item_name);
	if (name == NULL)
		return;

	/* Widens the table so that there is no more than one object for each head. */
	if (tree->name_count >= tree->name_cap)
		tree_name_grow(tree);

	/* Puts the object at the head of its chain. */
	hash = tree_hash_name(parent, name);
	pos = (size_t)hash & (tree->name_cap - 1U);
	child->name_prev = 0U;
	child->name_next = tree->name_heads[pos];
	if (child->name_next != 0U) {
		first = tree_at(tree, child->name_next);
		first->name_prev = child->number;
	}
	tree->name_heads[pos] = child->number;
	tree->name_count++;
}

/*
 * Takes child out of its service folder, if it is in one.  Its stored name and
 * folder must still be the ones it was attached with, or its chain would not be
 * found.
 */
static void
tree_svc_detach(
	struct cl_tree *tree,
	struct tree_obj *child)
{
	struct tree_obj *parent;
	struct tree_obj *other;
	const char *name;
	uint64_t hash;

	/* An object in no service folder is in no chain either. */
	parent = tree_at(tree, child->svc_parent);
	if (parent == NULL)
		return;

	/*
	 * Joins its neighbours in the chain of its name.  Only the first of a chain
	 * needs the name's hash, to find the head.
	 */
	name = tree_text(tree, child->item_name);
	if (name != NULL) {
		if (child->name_prev != 0U) {
			other = tree_at(tree, child->name_prev);
			other->name_next = child->name_next;
		} else {
			hash = tree_hash_name(parent, name);
			tree->name_heads[(size_t)hash & (tree->name_cap - 1U)] = child->name_next;
		}
		if (child->name_next != 0U) {
			other = tree_at(tree, child->name_next);
			other->name_prev = child->name_prev;
		}
		child->name_prev = 0U;
		child->name_next = 0U;
		tree->name_count--;
	}

	/* Joins its neighbours in the folder's list. */
	if (child->svc_prev != 0U) {
		other = tree_at(tree, child->svc_prev);
		other->svc_next = child->svc_next;
	} else {
		parent->svc_head = child->svc_next;
	}
	if (child->svc_next != 0U) {
		other = tree_at(tree, child->svc_next);
		other->svc_prev = child->svc_prev;
	}
	child->svc_prev = 0U;
	child->svc_next = 0U;

	/* The service's folder is left. */
	child->svc_parent = 0U;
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
	obj->object_hash = (uint32_t)tree_hash_str(key);

	/* Succeeded: the object is not in any table yet. */
	*out = obj;
	return 0;
}

/* Looks up the object of key or makes a placeholder tree_obj for it. */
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
	tree_object_link(tree, obj);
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
	if (obj->local != NULL) {
		tree_free_edits(obj->local->edits, obj->local->edit_count);
		tree_free_write(obj->local->write_rec);
		free(obj->local);
		obj->local = NULL;
	}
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
		stage->item_read_only = 0;
		if (item->read_only != 0)
			stage->item_read_only = 1;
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
	struct cl_tree *tree,
	struct tree_obj *parent,
	struct tree_obj *child)
{
	struct tree_obj *first;
	uint32_t number;

	/* A child already there stays where it is in the list; no folder is number 0. */
	number = 0U;
	if (parent != NULL)
		number = parent->number;
	if (child->eff_parent == number)
		return;

	/* Leaves the old folder's list and takes the new folder. */
	tree_eff_detach(tree, child);
	child->eff_parent = number;
	if (parent == NULL)
		return;

	/* Puts the child at the head of the folder's list. */
	child->eff_prev = 0U;
	child->eff_next = parent->eff_children_head;
	if (parent->eff_children_head != 0U) {
		first = tree_at(tree, parent->eff_children_head);
		first->eff_prev = child->number;
	}
	parent->eff_children_head = child->number;
}

/* Unlinks child from its current effective-parent list. */
static void
tree_eff_detach(
	struct cl_tree *tree,
	struct tree_obj *child)
{
	struct tree_obj *parent;
	struct tree_obj *other;

	/* An object with no folder is in no list. */
	parent = tree_at(tree, child->eff_parent);
	if (parent == NULL)
		return;

	/* Joins its neighbours, or gives the folder the next one as its first. */
	if (child->eff_prev != 0U) {
		other = tree_at(tree, child->eff_prev);
		other->eff_next = child->eff_next;
	} else {
		parent->eff_children_head = child->eff_next;
	}
	if (child->eff_next != 0U) {
		other = tree_at(tree, child->eff_next);
		other->eff_prev = child->eff_prev;
	}
	child->eff_prev = 0U;
	child->eff_next = 0U;

	/* The folder is left. */
	child->eff_parent = 0U;
}

/* Links replacer into target's intrusive replacement list. */
static void
tree_repl_attach(
	struct cl_tree *tree,
	struct tree_obj *target,
	struct tree_obj *replacer)
{
	struct tree_obj *first;
	struct tree_local *local;
	struct tree_local *held;
	uint32_t number;
	uint32_t replaces;

	/* A replacer already on the target stays where it is; no target is number 0. */
	number = 0U;
	if (target != NULL)
		number = target->number;
	replaces = tree_replaces(replacer);
	if (replaces == number)
		return;

	/* Leaves the old target's list; the callers have given both sides their records. */
	tree_repl_detach(tree, replacer);
	if (target == NULL)
		return;
	local = replacer->local;
	held = target->local;
	local->replaces = number;

	/* Puts the replacer at the head of the target's list. */
	local->repl_prev = 0U;
	local->repl_next = held->repl_head;
	if (held->repl_head != 0U) {
		first = tree_at(tree, held->repl_head);
		first->local->repl_prev = replacer->number;
	}
	held->repl_head = replacer->number;
	held->replaced_by_count++;
}

/* Unlinks replacer from its current replacement target. */
static void
tree_repl_detach(
	struct cl_tree *tree,
	struct tree_obj *replacer)
{
	struct tree_obj *target;
	struct tree_obj *other;
	struct tree_local *local;
	struct tree_local *held;
	uint32_t replaces;

	/* An object that replaces nothing is in no list. */
	replaces = tree_replaces(replacer);
	target = tree_at(tree, replaces);
	if (target == NULL)
		return;
	local = replacer->local;
	held = target->local;

	/* Joins its neighbours, or gives the target the next one as its first. */
	if (local->repl_prev != 0U) {
		other = tree_at(tree, local->repl_prev);
		other->local->repl_next = local->repl_next;
	} else {
		held->repl_head = local->repl_next;
	}
	if (local->repl_next != 0U) {
		other = tree_at(tree, local->repl_next);
		other->local->repl_prev = local->repl_prev;
	}
	local->repl_prev = 0U;
	local->repl_next = 0U;

	/* The target is left, and counts one replacer fewer. */
	local->replaces = 0U;
	if (held->replaced_by_count > 0U)
		held->replaced_by_count--;
}

/* Links child into parent's intrusive visible-children list. */
static void
tree_shown_attach(
	struct cl_tree *tree,
	struct tree_obj *parent,
	struct tree_obj *child)
{
	struct tree_obj *first;
	uint32_t number;

	/* A child already listed there stays where it is; no folder is number 0. */
	number = 0U;
	if (parent != NULL)
		number = parent->number;
	if (child->shown_parent == number)
		return;

	/* Leaves the old folder's list and takes the new folder. */
	tree_shown_detach(tree, child);
	child->shown_parent = number;
	if (parent == NULL)
		return;

	/* Puts the child at the head of the folder's list. */
	child->shown_prev = 0U;
	child->shown_next = parent->shown_children_head;
	if (parent->shown_children_head != 0U) {
		first = tree_at(tree, parent->shown_children_head);
		first->shown_prev = child->number;
	}
	parent->shown_children_head = child->number;
	parent->shown_children_count++;
}

/* Unlinks child from its current visible-parent list. */
static void
tree_shown_detach(
	struct cl_tree *tree,
	struct tree_obj *child)
{
	struct tree_obj *parent;
	struct tree_obj *other;

	/* An object that is listed nowhere is in no list. */
	parent = tree_at(tree, child->shown_parent);
	if (parent == NULL)
		return;

	/* Joins its neighbours, or gives the folder the next one as its first. */
	if (child->shown_prev != 0U) {
		other = tree_at(tree, child->shown_prev);
		other->shown_next = child->shown_next;
	} else {
		parent->shown_children_head = child->shown_next;
	}
	if (child->shown_next != 0U) {
		other = tree_at(tree, child->shown_next);
		other->shown_prev = child->shown_prev;
	}
	child->shown_prev = 0U;
	child->shown_next = 0U;

	/* The folder is left, and lists one fewer. */
	child->shown_parent = 0U;
	if (parent->shown_children_count > 0U)
		parent->shown_children_count--;
}

/* Invalidates folder's cached name table and optionally increments its change counter. */
static void
tree_mark_folder_dirty(
	struct cl_tree *tree,
	struct tree_obj *folder,
	int bump_changed)
{
	/* The folder is given itself, and nothing of the tree's is looked up. */
	(void)tree;
	if (folder == NULL)
		return;
	folder->cache_dirty = 1;
	if (bump_changed != 0)
		folder->changed++;
}

/*
 * Recomputes obj's overlay state from item, non-suppressed edits, and write.
 * ENOMEM: nothing of obj has been written.
 */
static int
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
	struct tree_local next;
	struct tree_local *local;
	const struct tree_write *write_rec;
	uint32_t replaces;
	int exists;
	int removed_locally;
	int has_local_content;
	int local_name_priority;
	size_t idx;
	size_t edit_count;
	size_t prev_repl_count_old;
	size_t prev_repl_count_new;
	size_t count_now;
	int error;

	prev_eff_parent = tree_at(tree, obj->eff_parent);
	replaces = tree_replaces(obj);
	prev_repl = tree_at(tree, replaces);
	if (old_eff_parent_out != NULL)
		*old_eff_parent_out = prev_eff_parent;
	if (old_repl_out != NULL)
		*old_repl_out = prev_repl;

	/* The changes and the write are read from the record; without one there are none. */
	edit_count = tree_edit_count(obj);
	write_rec = NULL;
	if (obj->local != NULL)
		write_rec = obj->local->write_rec;

	/* The result is built here and written only once nothing can fail. */
	memset(&next, 0, sizeof(next));
	exists = 0;
	removed_locally = 0;
	has_local_content = 0;
	local_name_priority = 0;
	next.eff_kind = CL_FILE;
	next.eff_size = 0ULL;
	next.eff_modified = 0;
	next.eff_created = 0;
	next.eff_read_only = 0;
	next.eff_waiting = (edit_count > 0U || write_rec != NULL) ? 1U : 0U;
	next.eff_name = NULL;
	next.eff_version = NULL;
	next.eff_url = NULL;
	eff_parent = NULL;
	eff_replaces = NULL;

	if (obj->has_item != 0) {
		exists = 1;
		next.eff_kind = obj->item_kind;
		next.eff_size = obj->item_size;
		next.eff_modified = obj->item_modified;
		next.eff_created = obj->item_created;
		next.eff_read_only = obj->item_read_only;
		next.eff_name = tree_text(tree, obj->item_name);
		next.eff_version = tree_text(tree, obj->item_version);
		next.eff_url = tree_text(tree, obj->item_url);
		eff_parent = tree_at(tree, obj->svc_parent);
	}

	/* Overlays non-suppressed changes in seq order. */
	for (idx = 0U; idx < edit_count; idx++) {
		const struct tree_edit *ed;

		ed = &obj->local->edits[idx];
		if (ed->suppressed != 0)
			continue;
		if (ed->op == CL_MAKE) {
			exists = 1;
			removed_locally = 0;
			has_local_content = 1;
			next.eff_kind = ed->folder != 0 ? CL_FOLDER : CL_FILE;
			next.eff_size = ed->size;
			next.eff_version = ed->version;
			if (ed->modified >= 0)
				next.eff_modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				next.eff_name = ed->name;
				local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_CONTENT) {
			exists = 1;
			removed_locally = 0;
			has_local_content = 1;
			next.eff_size = ed->size;
			next.eff_version = ed->version;
			if (ed->modified >= 0)
				next.eff_modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				next.eff_name = ed->name;
				local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_MOVE) {
			if (ed->parent != NULL && ed->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				next.eff_name = ed->name;
				local_name_priority = 1;
			}
			if (exists != 0 && ed->modified >= 0)
				next.eff_modified = ed->modified;
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				eff_replaces = tree_obj_find(tree, tree_resolve(tree, ed->replaces));
		} else if (ed->op == CL_REMOVE) {
			exists = 0;
			removed_locally = 1;
			has_local_content = 0;
			local_name_priority = 0;
			eff_replaces = NULL;
		}
	}

	/* Overlays any active local write record on top of queued changes. */
	if (write_rec != NULL) {
		int base_empty;

		exists = 1;
		removed_locally = 0;
		has_local_content = 1;
		next.eff_version = "";
		if (write_rec->modified >= 0)
			next.eff_modified = write_rec->modified;
		base_empty = (write_rec->base == NULL || write_rec->base[0] == '\0') ? 1 : 0;
		if (base_empty != 0) {
			if (write_rec->parent != NULL && write_rec->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, write_rec->parent));
			if (write_rec->name != NULL && write_rec->name[0] != '\0') {
				next.eff_name = write_rec->name;
				local_name_priority = 1;
			}
		} else {
			if (eff_parent == NULL &&
			    write_rec->parent != NULL &&
			    write_rec->parent[0] != '\0')
				eff_parent = tree_obj_find(tree, tree_resolve(tree, write_rec->parent));
			if ((next.eff_name == NULL || next.eff_name[0] == '\0') &&
			    write_rec->name != NULL &&
			    write_rec->name[0] != '\0') {
				next.eff_name = write_rec->name;
				local_name_priority = 1;
			}
		}
		if (write_rec->replaces != NULL && write_rec->replaces[0] != '\0')
			eff_replaces = tree_obj_find(tree, tree_resolve(tree, write_rec->replaces));
	}

	if (exists == 0)
		eff_replaces = NULL;

	/* A replacement is linked through the records of both sides, taken before anything is written. */
	if (eff_replaces != NULL) {
		error = tree_local_ensure(tree, obj);
		if (error != 0)
			return error;
		error = tree_local_ensure(tree, eff_replaces);
		if (error != 0)
			return error;
	}

	/*
	 * Writes the result.  Without a record there is no change and no write, so
	 * what shows is the service's own, which is read from the object itself.
	 */
	obj->exists = exists;
	obj->removed_locally = removed_locally;
	obj->has_local_content = has_local_content;
	obj->local_name_priority = local_name_priority;
	local = obj->local;
	if (local != NULL) {
		local->eff_kind = next.eff_kind;
		local->eff_size = next.eff_size;
		local->eff_modified = next.eff_modified;
		local->eff_created = next.eff_created;
		local->eff_read_only = next.eff_read_only;
		local->eff_waiting = next.eff_waiting;
		local->eff_name = next.eff_name;
		local->eff_version = next.eff_version;
		local->eff_url = next.eff_url;
	}

	/* Updates parent and replacement linkage while tracking whether replacement visibility toggled. */
	if (eff_parent != prev_eff_parent) {
		tree_eff_detach(tree, obj);
		tree_eff_attach(tree, eff_parent, obj);
	}
	prev_repl_count_old = 0U;
	if (prev_repl != NULL)
		prev_repl_count_old = tree_replaced_by_count(prev_repl);
	prev_repl_count_new = 0U;
	if (eff_replaces != NULL)
		prev_repl_count_new = tree_replaced_by_count(eff_replaces);
	if (eff_replaces != prev_repl) {
		tree_repl_detach(tree, obj);
		tree_repl_attach(tree, eff_replaces, obj);
	}
	if (repl_changed_out != NULL) {
		*repl_changed_out = 0;
		if (prev_repl != NULL) {
			count_now = tree_replaced_by_count(prev_repl);
			if ((prev_repl_count_old > 0U) != (count_now > 0U))
				*repl_changed_out = 1;
		}
		if (eff_replaces != NULL) {
			count_now = tree_replaced_by_count(eff_replaces);
			if ((prev_repl_count_new > 0U) != (count_now > 0U))
				*repl_changed_out = 1;
		}
	}

	/* Succeeded: the object shows its item with the changes and the write over it. */
	return 0;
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

/* Takes obj out of a list of objects, keeping the order of the others, and gives how many are left. */
static size_t
tree_drop_listed(
	struct tree_obj **list,
	size_t count,
	const struct tree_obj *obj)
{
	size_t idx;
	size_t kept;

	/* Moves every other object down over the places of obj. */
	kept = 0U;
	for (idx = 0U; idx < count; idx++) {
		if (list[idx] == obj)
			continue;
		list[kept] = list[idx];
		kept++;
	}
	return kept;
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
	uint32_t wgen)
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
	uint32_t wgen)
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
		size_t replacers;
		uint32_t gen;

		gen = tree_next_gen(tree, &tree->visit_gen, offsetof(struct tree_obj, visit_gen));
		path_len = 0U;
		cur = start_obj;
		cycle_start = 0U;
		found_move = 0;

		/* Walks active parent links until root, gap, ring, or a repeated object. */
		while (cur != NULL && cur != tree->root &&
		       cur->exists != 0 && cur->in_service_ring == 0) {
			replacers = tree_replaced_by_count(cur);
			if (replacers > 0U)
				break;
			if (cur->visit_gen == gen) {
				cycle_start = cur->walk_pos;
				found_move = 1;
				break;
			}
			cur->visit_gen = gen;
			cur->walk_pos = (uint32_t)path_len;
			error = tree_push_work(&path, &path_len, &path_cap, cur);
			if (error != 0) {
				free(path);
				return error;
			}
			cur = tree_at(tree, cur->eff_parent);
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
			size_t edit_count;

			node = path[idx];
			edit_count = tree_edit_count(node);
			for (eidx = 0U; eidx < edit_count; eidx++) {
				if (node->local->edits[eidx].op == CL_MOVE &&
				    node->local->edits[eidx].suppressed == 0) {
					if (found_move == 0 || node->local->edits[eidx].seq > best_seq) {
						found_move = 1;
						best_seq = node->local->edits[eidx].seq;
						best_owner = node;
						best_edit_idx = eidx;
					}
				}
			}
		}

		/* Suppresses the latest local MOVE, or marks a service-only ring. */
		if (found_move != 0) {
			struct tree_obj *old_rep;
			uint32_t replaces;

			old_rep = NULL;
			best_owner->local->edits[best_edit_idx].suppressed = 1;
			error = tree_add_suppressed(tree, best_owner);
			if (error == 0)
				error = tree_push_unique(touched, touched_count, touched_cap, best_owner, wgen);
			if (error != 0) {
				free(path);
				return error;
			}
			error = tree_compute_overlay(tree, best_owner, NULL, &old_rep, NULL);
			if (error != 0) {
				free(path);
				return error;
			}
			if (best_owner->shown_parent != 0U)
				tree_mark_folder_dirty(tree, tree_at(tree, best_owner->shown_parent), 1);
			error = tree_push_unique(touched, touched_count, touched_cap, old_rep, wgen);
			if (error == 0) {
				replaces = tree_replaces(best_owner);
				error = tree_push_unique(touched, touched_count, touched_cap, tree_at(tree, replaces), wgen);
			}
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
	uint32_t gen;
	size_t replacers;
	int hit_removed;
	int reached_root;
	int under_local;

	if (obj == tree->root) {
		obj->reachable_from_root = 1;
		obj->subtree_removed_locally = 0;
		return;
	}

	old_shown_parent = tree_at(tree, obj->shown_parent);
	new_shown_parent = NULL;
	reached_root = 0;
	hit_removed = obj->removed_locally;

	/*
	 * Determines whether obj can reach root cleanly or has an ancestor removed
	 * locally.  A folder made here whose own parent is gone shows at the top,
	 * and what lies under it is reached through it.
	 */
	under_local = 0;
	gen = tree_next_gen(tree, &tree->visit_gen, offsetof(struct tree_obj, visit_gen));
	replacers = tree_replaced_by_count(obj);
	if (obj->exists != 0 && replacers == 0U) {
		cur = tree_at(tree, obj->eff_parent);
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
			replacers = tree_replaced_by_count(cur);
			if (cur->exists == 0 || replacers > 0U || cur->in_service_ring != 0)
				break;
			if (cur->has_local_content != 0)
				under_local = 1;
			cur = tree_at(tree, cur->eff_parent);
		}
		if (reached_root == 0 && hit_removed == 0 && under_local != 0)
			reached_root = 2;
		if (reached_root != 0)
			new_shown_parent = tree_at(tree, obj->eff_parent);
		else if (hit_removed == 0 && obj->has_local_content != 0)
			new_shown_parent = tree->root;
	} else if (obj->removed_locally == 0) {
		cur = tree_at(tree, obj->eff_parent);
		while (cur != NULL && cur != tree->root) {
			if (cur->visit_gen == gen)
				break;
			cur->visit_gen = gen;
			if (cur->removed_locally != 0) {
				hit_removed = 1;
				break;
			}
			cur = tree_at(tree, cur->eff_parent);
		}
	}

	obj->reachable_from_root = reached_root;
	obj->subtree_removed_locally = hit_removed;

	if (new_shown_parent != old_shown_parent) {
		if (old_shown_parent != NULL) {
			tree_mark_folder_dirty(tree, old_shown_parent, 1);
			tree_shown_detach(tree, obj);
			tree->visible_count--;
		}
		if (new_shown_parent != NULL) {
			tree_shown_attach(tree, new_shown_parent, obj);
			tree_mark_folder_dirty(tree, new_shown_parent, 1);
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
	uint32_t bfs_gen;
	int error;

	queue = NULL;
	head = 0U;
	tail = 0U;
	cap = 0U;
	bfs_gen = tree_next_gen(tree, &tree->bfs_gen, offsetof(struct tree_obj, bfs_gen));

	error = tree_push_work(&queue, &tail, &cap, root_sub);
	if (error != 0)
		return error;
	root_sub->bfs_gen = bfs_gen;

	/* Traverses descendants via eff_children using walk_pos to guard against cycles. */
	while (head < tail) {
		struct tree_obj *cur;
		struct tree_obj *child;
		size_t replacers;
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
		replacers = tree_replaced_by_count(cur);
		new_stopped = (cur->exists == 0 || replacers > 0U || cur->in_service_ring != 0) ? 1 : 0;
		if (cur->has_local_content != 0)
			new_stopped |= 2;
		cur->was_removed = cur->removed_locally;
		cur->was_stopped = new_stopped;
		if (cur->shown_parent != 0U && cur->node == 0ULL)
			tree_alloc_node(tree, cur);
		if (cur == root_sub ||
		    cur->reachable_from_root != old_reach ||
		    cur->subtree_removed_locally != old_rem ||
		    cur->was_removed != old_self_rem ||
		    cur->was_stopped != old_stopped) {
			for (child = tree_at(tree, cur->eff_children_head); child != NULL; child = tree_at(tree, child->eff_next)) {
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
	int error;

	/* A walk that stops part way leaves the two lists as they were. */
	error = tree_update_walk(tree, seeds, seed_count);
	if (error != 0) {
		tree_mark_listed(tree);
		return error;
	}

	/* Succeeded: cycles and placements are up to date. */
	return 0;
}

/*
 * Gives every object on the two lists its mark back.  An object that lost it
 * could be reclaimed while a list still leads to it.
 */
static void
tree_mark_listed(
	struct cl_tree *tree)
{
	size_t idx;

	/* The objects whose move is set aside. */
	for (idx = 0U; idx < tree->suppressed_count; idx++)
		tree->suppressed_objs[idx]->in_suppressed_list = 1;

	/* The objects in a ring of the service's folders. */
	for (idx = 0U; idx < tree->ring_count; idx++)
		tree->ring_objs[idx]->in_ring_list = 1;
}

/* Does the walk of tree_update_after_mutation. */
static int
tree_update_walk(
	struct cl_tree *tree,
	struct tree_obj **seeds,
	size_t seed_count)
{
	struct tree_obj **work;
	size_t work_count;
	size_t work_cap;
	uint32_t wgen;
	size_t idx;
	int error;

	work = NULL;
	work_count = 0U;
	work_cap = 0U;
	wgen = tree_next_gen(tree, &tree->work_gen, offsetof(struct tree_obj, work_gen));

	/* Re-evaluates any previously suppressed MOVE objects whose cycle may have opened. */
	for (idx = 0U; idx < tree->suppressed_count; idx++) {
		struct tree_obj *obj;
		struct tree_obj *old_rep;
		size_t eidx;
		size_t edit_count;
		uint32_t replaces;

		obj = tree->suppressed_objs[idx];
		obj->in_suppressed_list = 0;
		edit_count = tree_edit_count(obj);
		for (eidx = 0U; eidx < edit_count; eidx++)
			obj->local->edits[eidx].suppressed = 0;
		old_rep = NULL;
		error = tree_compute_overlay(tree, obj, NULL, &old_rep, NULL);
		if (error != 0) {
			free(work);
			return error;
		}
		if (obj->shown_parent != 0U)
			tree_mark_folder_dirty(tree, tree_at(tree, obj->shown_parent), 1);
		error = tree_push_unique(&work, &work_count, &work_cap, obj, wgen);
		if (error == 0)
			error = tree_push_unique(&work, &work_count, &work_cap, old_rep, wgen);
		if (error == 0) {
			replaces = tree_replaces(obj);
			error = tree_push_unique(&work, &work_count, &work_cap, tree_at(tree, replaces), wgen);
		}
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
		size_t replacers;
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
		replacers = tree_replaced_by_count(obj);
		new_stopped = (obj->exists == 0 || replacers > 0U || obj->in_service_ring != 0) ? 1 : 0;
		if (obj->has_local_content != 0)
			new_stopped |= 2;
		obj->was_removed = obj->removed_locally;
		obj->was_stopped = new_stopped;
		if (obj->shown_parent != 0U && obj->node == 0ULL && obj != tree->root)
			tree_alloc_node(tree, obj);
		if (obj->eff_children_head != 0U &&
		    (obj->reachable_from_root != old_reach ||
		     obj->subtree_removed_locally != old_rem ||
		     obj->was_removed != old_self_rem ||
		     obj->was_stopped != old_stopped ||
		     obj->in_service_ring != 0)) {
			struct tree_obj *child;

			for (child = tree_at(tree, obj->eff_children_head); child != NULL; child = tree_at(tree, child->eff_next)) {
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
	if (tree_eff_created(left->obj) < tree_eff_created(right->obj))
		return -1;
	if (tree_eff_created(left->obj) > tree_eff_created(right->obj))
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
	uint32_t *cache;
	struct tree_name_slot *used;
	size_t used_cap;
	struct tree_obj *child;
	size_t idx;
	size_t undo;
	uint32_t *new_names;
	const char *stored;
	const char *eff_name;
	unsigned eff_kind;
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
	for (child = tree_at(tree, folder->shown_children_head); child != NULL; child = tree_at(tree, child->shown_next)) {
		char shown_buf[256];

		work[idx].obj = child;
		work[idx].object = tree_text(tree, child->object);
		eff_name = tree_eff_name(tree, child);
		cl_name_shown(eff_name != NULL ? eff_name : "", work[idx].object, shown_buf);
		eff_kind = tree_eff_kind(child);
		if (eff_kind == CL_DOCUMENT || eff_kind == CL_SHORTCUT)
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
				cl_name_beside(cand16, tree_eff_kind(work[idx].obj) == CL_FOLDER ? 1 : 0, num_tag, cand);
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
		cache[idx] = work[idx].obj->number;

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
	const struct tree_obj *folder;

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
	if (obj->shown_parent != 0U) {
		folder = tree_at(tree, obj->shown_parent);
		seen->parent = tree_text(tree, folder->object);
	}
	seen->name = tree_text(tree, obj->shown_name);
	if (seen->name == NULL)
		seen->name = "";
	seen->kind = tree_eff_kind(obj);
	seen->size = tree_eff_size(obj);
	seen->modified = tree_eff_modified(obj);
	seen->version = tree_eff_version(tree, obj);
	seen->url = tree_eff_url(tree, obj);
	seen->read_only = tree_eff_read_only(obj);
	seen->waiting = tree_eff_waiting(obj);
}

/* Allocates and indexes a fresh 64-bit node number for obj. */
static void
tree_alloc_node(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	uint64_t num;

	/* An object that has a number keeps it. */
	if (obj->node != 0ULL)
		return;

	/* Takes the next number of this run. */
	num = (tree->start << 32) | (uint64_t)tree->next_seq;
	tree_node_set(tree, obj, num);
	tree->next_seq++;
}

/* Reclaims obj when it holds no entry, children, replacers, or active visibility. */
static void
tree_try_gc_obj(
	struct cl_tree *tree,
	struct tree_obj *obj)
{
	size_t replacers;

	if (obj == NULL || obj == tree->root)
		return;
	tree_local_trim(obj);
	replacers = tree_replaced_by_count(obj);
	if (obj->has_entry != 0 ||
	    obj->eff_children_head != 0U ||
	    obj->svc_head != 0U ||
	    replacers > 0U ||
	    obj->shown_children_head != 0U)
		return;
	if (obj->in_suppressed_list != 0 || obj->in_ring_list != 0)
		return;
	if (obj->shown_parent != 0U) {
		tree_mark_folder_dirty(tree, tree_at(tree, obj->shown_parent), 1);
		tree_shown_detach(tree, obj);
		tree->visible_count--;
	}
	tree_eff_detach(tree, obj);
	tree_repl_detach(tree, obj);
	tree_node_set(tree, obj, 0ULL);
	tree_object_unlink(tree, obj);
	tree_free_obj(tree, obj);
}
