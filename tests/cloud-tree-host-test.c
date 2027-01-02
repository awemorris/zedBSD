/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the pure cloud visible tree (tree.h) and change
 * dependency ordering / patch coalescing (order.h).
 */

#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/names.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TEST_FUZZ_SEEDS		200U
#define TEST_FUZZ_STEPS		2000U
#define TEST_POOL_MAX		24U
#define TEST_PERF_ITEMS		300000U
#define TEST_PERF_BIG_FOLDER	50000U
#define TEST_PERF_CHANGES	100000U
#define TEST_REFUSE_ITEMS	30000U
#define TEST_REFUSE_FOLDERS	50U
#define TEST_REFUSE_NAME	140U
#define TEST_REFUSE_PIECE	(1024U * 1024U)
#define TEST_SAME_NAMES		5000U
#define TEST_LIST_POOL		192U
#define TEST_LIST_FOLDERS	6U
#define TEST_LIST_BECOME	120U
#define TEST_LIST_STEPS		2000U
#define TEST_NUMBER_SERVICE	80U
#define TEST_NUMBER_SLOTS	40U
#define TEST_NUMBER_NEW		4096U
#define TEST_NUMBER_STEPS	10000U
#define TEST_NUMBER_GONE	64U
#define TEST_NUMBER_START	7ULL
#define TEST_ANSWERS		8U
#define TEST_ROUND_STEPS	64U

/*
 * Simulated object state used by the slow rebuild-from-scratch reference model.
 */
struct ref_obj {
	char id[48];
	int has_item;
	struct cl_item item;
	struct cl_edit *edits;
	uint64_t *seqs;
	uint64_t *sizes;
	int *sending;
	unsigned *held;
	size_t change_count;
	int has_write;
	struct cl_write write;

	/* Computed local overlay state. */
	int exists;
	int removed_locally;
	int has_local_content;
	int local_name_priority;
	unsigned kind;
	uint64_t size;
	int64_t modified;
	int64_t created;
	int read_only;
	unsigned waiting;
	char parent[48];
	char name[128];
	char version[64];
	char url[128];
	char replaces[48];
	int suppressed[16];
	int in_service_ring;
	int replaced;
	int visible;
	char shown_parent[48];
	char shown_name[256];
};

/*
 * Complete state of one randomized test universe for slow vs fast verification.
 */
struct ref_world {
	char root_id[16];
	struct ref_obj objs[TEST_POOL_MAX];
	char became_from[32][48];
	char became_to[32][48];
	size_t became_count;
	uint64_t next_seq;
};

/*
 * What the service holds of one object of the service-list test.
 */
struct list_model {
	int present;
	unsigned parent;		/* the folder's place in list_folders */
	const char *name;		/* NULL: the service gave none */
};

/* The moves the number test counts, each of which must happen. */
enum numbers_kind {
	NUMBERS_RENUMBERED,
	NUMBERS_TAKEN,
	NUMBERS_TAKEN_ALREADY,
	NUMBERS_FORKED,
	NUMBERS_REKEYED,
	NUMBERS_MERGED,
	NUMBERS_KINDS
};

/*
 * What the number test's model knows of one id.
 */
struct number_record {
	int exists;		/* the tree holds an object under this id */
	int present;		/* the object is to be seen */
	uint64_t node;		/* its number; 0: none */
	unsigned alias;		/* 0: none; else one more than the id this one became */
};

/*
 * The number test's model: every id ever used, the ids now in the slots of
 * those made here, and the numbers lately lost.
 */
struct number_model {
	struct number_record ids[TEST_NUMBER_SERVICE + TEST_NUMBER_NEW];
	unsigned slots[TEST_NUMBER_SLOTS];
	unsigned made;			/* ids made here so far */
	uint32_t next;			/* the low half of the next number */
	uint64_t gone[TEST_NUMBER_GONE];
	unsigned gone_at;
	unsigned long done[NUMBERS_KINDS];
};

/*
 * One answer of the tree about one id, copied so that it can be compared later.
 */
struct answer {
	int error;
	uint64_t node;
	char parent[64];
	char name[256];
	char version[64];
	char url[128];
	unsigned kind;
	unsigned waiting;
	uint64_t size;
	int64_t modified;
	int read_only;
};

/* The folders of the service-list test; the first is the top. */
static const char *const list_folders[TEST_LIST_FOLDERS] = { "root", "d1", "d2", "d3", "d4", "big-real" };

/*
 * Total failed assertions across all test sections.
 */
static int test_failures;

#ifdef CL_TREE_TEST_HOOKS
/* While set, the tree is refused a wider table of chains. */
static int test_refuse_grow;

/* How many times the tree has asked for a wider table. */
static unsigned long test_grow_calls;

int cl_tree_test_grow(void);
int cl_tree_test_chains(const struct cl_tree *tree);

/* The request for a thing's record of changes to refuse, counted from 1; 0: none. */
static unsigned long test_refuse_local;

/* How many times the tree has asked for such a record. */
static unsigned long test_local_calls;

int cl_tree_test_local(void);
size_t cl_tree_test_locals(const struct cl_tree *tree);
void cl_tree_test_counts(struct cl_tree *tree, uint32_t value);

/* Where a new tree's pass counts begin; the build can set them near the end. */
#ifndef TEST_TREE_GEN
#define TEST_TREE_GEN		0U
#endif
uint32_t cl_tree_test_gen = TEST_TREE_GEN;
#endif

#ifdef CL_ARENA_TEST_HOOKS
/* The request for a new piece to refuse, counted from 1; 0: none. */
static unsigned long test_refuse_piece;

/* How many times the tree has asked for a new piece. */
static unsigned long test_piece_calls;

int cl_arena_test_piece(void);
#endif

static void fail_msg(const char *section, const char *detail);
static uint64_t rng_next(uint64_t *state);
static double monotonic_sec(void);
static char *xstrdup(const char *s);
static void free_edit(struct cl_edit *e);
static void clear_ref_obj(struct ref_obj *o);
static void clear_ref_world(struct ref_world *w);
static const char *ref_resolve(const struct ref_world *w, const char *id);
static int ref_find_idx(const struct ref_world *w, const char *id);
static void ref_compute_overlay_one(const struct ref_world *w, struct ref_obj *o);
static void ref_solve_world(struct ref_world *w);
static void test_tree_rules(void);
static void test_tree_texts(void);
static void test_tree_given_back(void);
static void loop_put(struct cl_tree *tree, const char *object, const char *parent, unsigned op, uint64_t seq, int stored);
static void test_tree_loop_became(unsigned op);
static void same_name(char *name, const char *base, unsigned number);
static unsigned same_count(struct cl_tree *tree, const char *name, unsigned char *found);
static void same_check(struct cl_tree *tree, unsigned renamed, unsigned dropped, const char *section);
static void chains_check(const struct cl_tree *tree, const char *section);
static void test_service_same_names(void);
static void list_id(unsigned number, char *id);
static int list_number(const char *id);
static void list_put(struct cl_tree *tree, struct list_model *model, unsigned number, const char *parent);
static void list_check_one(struct cl_tree *tree, const struct list_model *model, unsigned folder, const char *name, const char *section);
static void list_check(struct cl_tree *tree, const struct list_model *model, const char *section);
static void test_service_lists(void);
static void test_service_narrow(void);
static void gone_put(struct cl_tree *tree, const char *object, const char *parent, int present);
static void test_service_gone(void);
static void numbers_id(unsigned index, char *id);
static unsigned numbers_resolve(const struct number_model *model, unsigned index);
static uint64_t numbers_next(struct number_model *model);
static void numbers_gone(struct number_model *model, uint64_t number);
static unsigned numbers_live(const struct number_model *model, unsigned at);
static int numbers_holder(const struct number_model *model, uint64_t number);
static void numbers_expect(struct cl_tree *tree, const struct number_model *model, uint64_t number);
static void numbers_expect_id(struct cl_tree *tree, const struct number_model *model, unsigned asked);
static void numbers_check(struct cl_tree *tree, const struct number_model *model, uint64_t *rng);
static unsigned numbers_pick(const struct number_model *model, uint64_t *rng);
static void numbers_put(struct cl_tree *tree, struct number_model *model, unsigned index, uint64_t *rng);
static void numbers_renumber(struct cl_tree *tree, struct number_model *model, unsigned asked);
static void numbers_take(struct cl_tree *tree, struct number_model *model, unsigned asked, uint64_t *rng);
static void numbers_forked(struct cl_tree *tree, struct number_model *model, unsigned asked, unsigned other);
static void numbers_became(struct cl_tree *tree, struct number_model *model, uint64_t *rng);
static void test_tree_numbers(void);
static void test_tree_numbers_narrow(void);
static void expect_named(struct cl_tree *tree, const char *object, const char *name, const char *section);
#ifdef CL_ARENA_TEST_HOOKS
static void refuse_name(char *name, unsigned number);
static int refuse_put(struct cl_tree *tree, unsigned number);
static void refuse_check(struct cl_tree *tree, unsigned count, unsigned long *refused_gets);
static void test_tree_refusal(void);
static void test_tree_reuse(void);
#endif
#ifdef CL_TREE_TEST_HOOKS
static void record_put(struct cl_tree *tree, const char *object, const char *parent, const char *name, const struct cl_change *change, const struct cl_write *write, const char *section);
static void record_answers(struct cl_tree *tree, const char *const *ids, unsigned count, struct answer *answers);
static void record_same(struct cl_tree *tree, const char *const *ids, unsigned count, const struct answer *before, const char *section);
static void record_expect(struct cl_tree *tree, const char *object, int error, size_t locals, const char *section);
static void test_tree_replacement_chain(void);
static void test_tree_record_refusal(void);
static void test_tree_record_marks(void);
static void test_tree_round_reload(void);
#endif
static void test_tree_named_scenarios(void);
static void test_tree_fuzz(uint64_t *rng);
static void test_order_join_table(void);
static void test_order_waits_and_early(void);
static void test_order_look(void);
static void test_order_queue_simulation(uint64_t *rng);
static void test_performance(void);

/*
 * Runs all cloud-tree tests and prints the final PASS/FAIL line.
 */
int
main(
	int argc,
	char **argv)
{
	uint64_t seed;
	uint64_t rng;

	/* Uses an explicit seed argument when provided for reproducible fuzzing. */
	seed = 0x73eed147002bULL;
	if (argc >= 2 && argv[1] != NULL && argv[1][0] != '\0')
		seed = (uint64_t)strtoull(argv[1], NULL, 0);
	if (seed == 0ULL)
		seed = 1ULL;
	rng = seed;
	printf("cloud-tree: seed=0x%llx\n", (unsigned long long)seed);

	/* Executes unit, named-scenario, randomized, simulation, and scale tests. */
	test_failures = 0;
	test_tree_rules();
	test_tree_texts();
	test_tree_given_back();
	test_tree_loop_became(CL_MOVE);
	test_tree_loop_became(CL_MAKE);
	test_service_same_names();
	test_service_lists();
	test_service_narrow();
	test_service_gone();
	test_tree_numbers();
	test_tree_numbers_narrow();
#ifdef CL_ARENA_TEST_HOOKS
	test_tree_refusal();
	test_tree_reuse();
#endif
#ifdef CL_TREE_TEST_HOOKS
	test_tree_replacement_chain();
	test_tree_record_refusal();
	test_tree_record_marks();
	test_tree_round_reload();
#endif
	test_tree_named_scenarios();
	test_tree_fuzz(&rng);
	test_order_join_table();
	test_order_waits_and_early();
	test_order_look();
	test_order_queue_simulation(&rng);
	test_performance();

	/* Reports final pass/fail line in the host-test convention. */
	if (test_failures != 0) {
		printf("cloud-tree: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: all tree and order checks passed. */
	printf("cloud-tree: PASS\n");
	return 0;
}

/* Records one test failure with section name and detail message. */
static void
fail_msg(
	const char *section,
	const char *detail)
{
	printf("FAIL [%s]: %s\n", section, detail);
	test_failures++;
}

/* Generates a 64-bit xorshift* pseudo-random number. */
static uint64_t
rng_next(
	uint64_t *state)
{
	uint64_t x;

	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;
	return x * 0x2545f4914f6cdd1dULL;
}

/* Reads monotonic wall-clock seconds for performance measurements. */
static double
monotonic_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* Duplicates a string for test fixtures. */
static char *
xstrdup(
	const char *s)
{
	size_t len;
	char *out;

	if (s == NULL)
		return NULL;
	len = strlen(s);
	out = malloc(len + 1U);
	if (out != NULL)
		memcpy(out, s, len + 1U);
	return out;
}

/* Releases owned strings inside a test cl_edit. */
static void
free_edit(
	struct cl_edit *e)
{
	unsigned i;

	free(e->parent);
	free(e->name);
	free(e->version);
	free(e->replaces);
	free(e->replaces_version);
	for (i = 0U; i < CL_SENT_MAX; i++) {
		free(e->sent[i].parent);
		free(e->sent[i].name);
		free(e->sent[i].version);
	}
	memset(e, 0, sizeof(*e));
}

/* Clears one reference object's allocated data. */
static void
clear_ref_obj(
	struct ref_obj *o)
{
	size_t i;

	cl_item_clear(&o->item);
	for (i = 0U; i < o->change_count; i++)
		free_edit(&o->edits[i]);
	free(o->edits);
	free(o->seqs);
	free(o->sizes);
	free(o->sending);
	free(o->held);
	cl_write_clear(&o->write);
	o->edits = NULL;
	o->seqs = NULL;
	o->sizes = NULL;
	o->sending = NULL;
	o->held = NULL;
	o->change_count = 0U;
	o->has_item = 0;
	o->has_write = 0;
}

/* Clears all objects in the reference universe. */
static void
clear_ref_world(
	struct ref_world *w)
{
	size_t i;

	for (i = 0U; i < TEST_POOL_MAX; i++)
		clear_ref_obj(&w->objs[i]);
	memset(w, 0, sizeof(*w));
}

/* Resolves id through became mappings in the reference model. */
static const char *
ref_resolve(
	const struct ref_world *w,
	const char *id)
{
	const char *cur;
	size_t step;
	size_t i;

	if (id == NULL)
		return NULL;
	cur = id;
	for (step = 0U; step <= w->became_count; step++) {
		int moved;

		moved = 0;
		for (i = 0U; i < w->became_count; i++) {
			if (strcmp(w->became_from[i], cur) == 0) {
				cur = w->became_to[i];
				moved = 1;
				break;
			}
		}
		if (moved == 0)
			return cur;
	}
	return cur;
}

/* Finds the index of resolved id in w->objs, or -1 if absent. */
static int
ref_find_idx(
	const struct ref_world *w,
	const char *id)
{
	const char *res;
	size_t i;

	res = ref_resolve(w, id);
	if (res == NULL || res[0] == '\0')
		return -1;
	for (i = 0U; i < TEST_POOL_MAX; i++) {
		if (strcmp(w->objs[i].id, res) == 0)
			return (int)i;
	}
	return -1;
}

/* Computes one reference object's overlay while skipping suppressed moves. */
static void
ref_compute_overlay_one(
	const struct ref_world *w,
	struct ref_obj *o)
{
	size_t i;

	o->exists = 0;
	o->removed_locally = 0;
	o->has_local_content = 0;
	o->local_name_priority = 0;
	o->kind = CL_FILE;
	o->size = 0ULL;
	o->modified = 0;
	o->created = 0;
	o->read_only = 0;
	o->waiting = (o->change_count > 0U || o->has_write != 0) ? 1U : 0U;
	o->parent[0] = '\0';
	o->name[0] = '\0';
	o->version[0] = '\0';
	o->url[0] = '\0';
	o->replaces[0] = '\0';

	if (o->has_item != 0) {
		o->exists = 1;
		o->kind = o->item.kind;
		o->size = o->item.size;
		o->modified = o->item.modified;
		o->created = o->item.created;
		o->read_only = o->item.read_only;
		if (o->item.parent != NULL)
			snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, o->item.parent));
		if (o->item.name != NULL)
			snprintf(o->name, sizeof(o->name), "%s", o->item.name);
		if (o->item.version != NULL)
			snprintf(o->version, sizeof(o->version), "%s", o->item.version);
		if (o->item.url != NULL)
			snprintf(o->url, sizeof(o->url), "%s", o->item.url);
	}

	for (i = 0U; i < o->change_count; i++) {
		const struct cl_edit *ed;

		if (o->suppressed[i] != 0)
			continue;
		ed = &o->edits[i];
		if (ed->op == CL_MAKE) {
			o->exists = 1;
			o->removed_locally = 0;
			o->has_local_content = 1;
			o->kind = ed->folder != 0 ? CL_FOLDER : CL_FILE;
			o->size = o->sizes[i];
			o->version[0] = '\0';
			if (ed->version != NULL)
				snprintf(o->version, sizeof(o->version), "%s", ed->version);
			if (ed->modified >= 0)
				o->modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				snprintf(o->name, sizeof(o->name), "%s", ed->name);
				o->local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				snprintf(o->replaces, sizeof(o->replaces), "%s", ref_resolve(w, ed->replaces));
		} else if (ed->op == CL_CONTENT) {
			o->exists = 1;
			o->removed_locally = 0;
			o->has_local_content = 1;
			o->size = o->sizes[i];
			o->version[0] = '\0';
			if (ed->version != NULL)
				snprintf(o->version, sizeof(o->version), "%s", ed->version);
			if (ed->modified >= 0)
				o->modified = ed->modified;
			if (ed->parent != NULL && ed->parent[0] != '\0')
				snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				snprintf(o->name, sizeof(o->name), "%s", ed->name);
				o->local_name_priority = 1;
			}
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				snprintf(o->replaces, sizeof(o->replaces), "%s", ref_resolve(w, ed->replaces));
		} else if (ed->op == CL_MOVE) {
			if (ed->parent != NULL && ed->parent[0] != '\0')
				snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, ed->parent));
			if (ed->name != NULL && ed->name[0] != '\0') {
				snprintf(o->name, sizeof(o->name), "%s", ed->name);
				o->local_name_priority = 1;
			}
			if (o->exists != 0 && ed->modified >= 0)
				o->modified = ed->modified;
			if (ed->replaces != NULL && ed->replaces[0] != '\0')
				snprintf(o->replaces, sizeof(o->replaces), "%s", ref_resolve(w, ed->replaces));
		} else if (ed->op == CL_REMOVE) {
			o->exists = 0;
			o->removed_locally = 1;
			o->has_local_content = 0;
			o->local_name_priority = 0;
			o->replaces[0] = '\0';
		}
	}

	if (o->has_write != 0) {
		int base_empty;

		o->exists = 1;
		o->removed_locally = 0;
		o->has_local_content = 1;
		o->version[0] = '\0';
		if (o->write.modified >= 0)
			o->modified = o->write.modified;
		base_empty = (o->write.base == NULL || o->write.base[0] == '\0') ? 1 : 0;
		if (base_empty != 0) {
			if (o->write.parent != NULL && o->write.parent[0] != '\0')
				snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, o->write.parent));
			if (o->write.name != NULL && o->write.name[0] != '\0') {
				snprintf(o->name, sizeof(o->name), "%s", o->write.name);
				o->local_name_priority = 1;
			}
		} else {
			if (o->parent[0] == '\0' && o->write.parent != NULL && o->write.parent[0] != '\0')
				snprintf(o->parent, sizeof(o->parent), "%s", ref_resolve(w, o->write.parent));
			if (o->name[0] == '\0' && o->write.name != NULL && o->write.name[0] != '\0') {
				snprintf(o->name, sizeof(o->name), "%s", o->write.name);
				o->local_name_priority = 1;
			}
		}
		if (o->write.replaces != NULL && o->write.replaces[0] != '\0')
			snprintf(o->replaces, sizeof(o->replaces), "%s", ref_resolve(w, o->write.replaces));
	}

	if (o->exists == 0)
		o->replaces[0] = '\0';
}

/* Recomputes visibility, cycles, and shown names for the entire reference universe. */
static void
ref_solve_world(
	struct ref_world *w)
{
	size_t i;
	size_t j;
	int changed;

	for (i = 0U; i < TEST_POOL_MAX; i++) {
		memset(w->objs[i].suppressed, 0, sizeof(w->objs[i].suppressed));
		w->objs[i].in_service_ring = 0;
		ref_compute_overlay_one(w, &w->objs[i]);
	}

	/* Recomputes replacements, breaks local MOVE cycles, and marks service rings. */
	do {
		changed = 0;
		for (i = 0U; i < TEST_POOL_MAX; i++)
			w->objs[i].replaced = 0;
		for (i = 0U; i < TEST_POOL_MAX; i++) {
			if (w->objs[i].exists != 0 && w->objs[i].replaces[0] != '\0') {
				int ridx;

				ridx = ref_find_idx(w, w->objs[i].replaces);
				if (ridx >= 0)
					w->objs[ridx].replaced = 1;
			}
		}

		for (i = 0U; i < TEST_POOL_MAX; i++) {
			int visited[TEST_POOL_MAX];
			int path[TEST_POOL_MAX];
			size_t plen;
			int cur;

			if (w->objs[i].exists == 0 || w->objs[i].replaced != 0)
				continue;
			memset(visited, 0, sizeof(visited));
			plen = 0U;
			cur = (int)i;
			while (cur >= 0 && w->objs[cur].exists != 0 && w->objs[cur].replaced == 0) {
				if (visited[cur] != 0) {
					size_t cs;
					int best_o;
					size_t best_c;
					uint64_t best_seq;

					cs = 0U;
					while (path[cs] != cur)
						cs++;
					best_o = -1;
					best_c = 0U;
					best_seq = 0ULL;
					for (; cs < plen; cs++) {
						int node_idx;
						size_t ci;

						node_idx = path[cs];
						for (ci = 0U; ci < w->objs[node_idx].change_count; ci++) {
							if (w->objs[node_idx].edits[ci].op == CL_MOVE &&
							    w->objs[node_idx].suppressed[ci] == 0) {
								if (best_o < 0 || w->objs[node_idx].seqs[ci] > best_seq) {
									best_o = node_idx;
									best_c = ci;
									best_seq = w->objs[node_idx].seqs[ci];
								}
							}
						}
					}
					if (best_o >= 0) {
						w->objs[best_o].suppressed[best_c] = 1;
						ref_compute_overlay_one(w, &w->objs[best_o]);
						changed = 1;
					} else {
						cs = 0U;
						while (path[cs] != cur)
							cs++;
						for (; cs < plen; cs++)
							w->objs[path[cs]].in_service_ring = 1;
					}
					break;
				}
				visited[cur] = 1;
				path[plen++] = cur;
				if (strcmp(w->objs[cur].parent, w->root_id) == 0)
					break;
				cur = ref_find_idx(w, w->objs[cur].parent);
			}
			if (changed != 0)
				break;
		}
	} while (changed != 0);

	/* Computes shown_parent for every object using Rules 1-3. */
	for (i = 0U; i < TEST_POOL_MAX; i++) {
		struct ref_obj *o;
		int cur;
		int seen[TEST_POOL_MAX];
		int reached_root;
		int hit_removed;
		int under_local;

		o = &w->objs[i];
		o->visible = 0;
		o->shown_parent[0] = '\0';
		o->shown_name[0] = '\0';
		if (o->exists == 0 || o->replaced != 0)
			continue;

		memset(seen, 0, sizeof(seen));
		reached_root = 0;
		under_local = 0;
		hit_removed = o->removed_locally;
		if (strcmp(o->parent, w->root_id) == 0) {
			reached_root = 1;
		} else {
			cur = ref_find_idx(w, o->parent);
			while (cur >= 0) {
				if (seen[cur] != 0) {
					under_local = 0;
					break;
				}
				seen[cur] = 1;
				if (w->objs[cur].removed_locally != 0) {
					hit_removed = 1;
					break;
				}
				if (w->objs[cur].exists == 0 ||
				    w->objs[cur].replaced != 0 ||
				    w->objs[cur].in_service_ring != 0)
					break;
				if (w->objs[cur].has_local_content != 0)
					under_local = 1;
				if (strcmp(w->objs[cur].parent, w->root_id) == 0) {
					reached_root = 1;
					break;
				}
				cur = ref_find_idx(w, w->objs[cur].parent);
			}
		}

		if (reached_root != 0 || (hit_removed == 0 && under_local != 0)) {
			o->visible = 1;
			memcpy(o->shown_parent, o->parent, sizeof(o->shown_parent));
		} else if (hit_removed == 0 && o->has_local_content != 0) {
			o->visible = 1;
			memcpy(o->shown_parent, w->root_id, sizeof(w->root_id));
		}
	}

	/* Disambiguates visible names within each folder independently. */
	for (i = 0U; i <= TEST_POOL_MAX; i++) {
		const char *folder_id;
		size_t members[TEST_POOL_MAX];
		char base_names[TEST_POOL_MAX][256];
		char final_names[TEST_POOL_MAX][256];
		size_t mcount;

		if (i == TEST_POOL_MAX) {
			folder_id = w->root_id;
		} else {
			if (w->objs[i].visible == 0)
				continue;
			folder_id = w->objs[i].id;
		}

		mcount = 0U;
		for (j = 0U; j < TEST_POOL_MAX; j++) {
			if (w->objs[j].visible != 0 && strcmp(w->objs[j].shown_parent, folder_id) == 0)
				members[mcount++] = j;
		}
		if (mcount == 0U)
			continue;

		for (j = 0U; j < mcount; j++) {
			char shown_buf[256];
			const struct ref_obj *mo;

			mo = &w->objs[members[j]];
			cl_name_shown(mo->name, mo->id, shown_buf);
			if (mo->kind == CL_DOCUMENT || mo->kind == CL_SHORTCUT)
				cl_name_link(shown_buf, base_names[j]);
			else
				snprintf(base_names[j], sizeof(base_names[j]), "%s", shown_buf);
			final_names[j][0] = '\0';
		}

		/* Sorts members by (base_name, local_prio desc, created asc, id asc). */
		for (j = 0U; j < mcount; j++) {
			size_t k;

			for (k = j + 1U; k < mcount; k++) {
				const struct ref_obj *a;
				const struct ref_obj *b;
				int swap;
				int cmp;

				a = &w->objs[members[j]];
				b = &w->objs[members[k]];
				swap = 0;
				cmp = strcmp(base_names[j], base_names[k]);
				if (cmp > 0) {
					swap = 1;
				} else if (cmp == 0) {
					if (a->local_name_priority != b->local_name_priority) {
						if (b->local_name_priority > a->local_name_priority)
							swap = 1;
					} else if (a->created != b->created) {
						if (b->created < a->created)
							swap = 1;
					} else if (strcmp(b->id, a->id) < 0) {
						swap = 1;
					}
				}
				if (swap != 0) {
					size_t tmp_m;
					char tmp_n[256];

					tmp_m = members[j];
					members[j] = members[k];
					members[k] = tmp_m;
					memcpy(tmp_n, base_names[j], 256U);
					memcpy(base_names[j], base_names[k], 256U);
					memcpy(base_names[k], tmp_n, 256U);
				}
			}
		}

		for (j = 0U; j < mcount; j++) {
			if (j == 0U || strcmp(base_names[j], base_names[j - 1U]) != 0)
				memcpy(final_names[j], base_names[j], 256U);
		}

		for (j = 0U; j < mcount; j++) {
			static const unsigned steps[3] = { 4U, 8U, 16U };
			unsigned s;
			unsigned seq;
			int done;

			if (final_names[j][0] != '\0')
				continue;
			done = 0;
			for (s = 0U; s < 3U; s++) {
				char cand[256];
				size_t k;
				int clash;

				cl_name_numbered(base_names[j], w->objs[members[j]].id, steps[s], cand);
				clash = 0;
				for (k = 0U; k < mcount; k++) {
					if (final_names[k][0] != '\0' && strcmp(final_names[k], cand) == 0) {
						clash = 1;
						break;
					}
				}
				if (clash == 0) {
					memcpy(final_names[j], cand, 256U);
					done = 1;
					break;
				}
			}
			if (done == 0) {
				char cand16[256];

				cl_name_numbered(base_names[j], w->objs[members[j]].id, 16U, cand16);
				for (seq = 2U; ; seq++) {
					char tag[24];
					char cand[256];
					size_t k;
					int clash;

					snprintf(tag, sizeof(tag), "%u", seq);
					cl_name_beside(cand16, w->objs[members[j]].kind == CL_FOLDER ? 1 : 0, tag, cand);
					clash = 0;
					for (k = 0U; k < mcount; k++) {
						if (final_names[k][0] != '\0' && strcmp(final_names[k], cand) == 0) {
							clash = 1;
							break;
						}
					}
					if (clash == 0) {
						memcpy(final_names[j], cand, 256U);
						break;
					}
				}
			}
		}

		for (j = 0U; j < mcount; j++)
			memcpy(w->objs[members[j]].shown_name, final_names[j], 256U);
	}
}

/* Tests tree visibility Rules 1-4, overlay precedence, and collision disambiguation. */
static void
test_tree_rules(void)
{
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_edit ed;
	struct cl_change ch[2];
	struct cl_write wr;
	struct cl_seen seen;
	char buf[256];
	int err;

	tree = NULL;
	err = cl_tree_new("root-1", 5ULL, &tree);
	if (err != 0 || tree == NULL) {
		fail_msg("tree_rules", "cl_tree_new failed");
		return;
	}

	/* Root is node 1 and path "/". */
	if (cl_tree_node(tree, 1ULL, &seen) != 0 || strcmp(seen.object, "root-1") != 0)
		fail_msg("tree_rules", "root node 1 lookup failed");
	if (cl_tree_path(tree, "root-1", buf, sizeof(buf)) != 0 || strcmp(buf, "/") != 0)
		fail_msg("tree_rules", "root path mismatch");

	/* Rule 1 & 2: hidden parent hides service item, promotes CONTENT/MAKE/write unless local REMOVE. */
	memset(&item, 0, sizeof(item));
	item.parent = "missing-dir";
	item.name = "svc-only.txt";
	item.kind = CL_FILE;
	item.size = 10ULL;
	if (cl_tree_put(tree, "f-svc", &item, NULL, 0U, NULL) != 0)
		fail_msg("tree_rules", "put f-svc failed");
	if (cl_tree_get(tree, "f-svc", &seen) != ENOENT)
		fail_msg("tree_rules", "service orphan should not be visible");

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_CONTENT;
	ed.version = "v2";
	ch[0].seq = 1ULL;
	ch[0].object = "f-orphan-edit";
	ch[0].edit = &ed;
	ch[0].size = 20ULL;
	ch[0].sending = 0;
	ch[0].held = 0U;
	item.name = "edited-orphan.txt";
	if (cl_tree_put(tree, "f-orphan-edit", &item, ch, 1U, NULL) != 0)
		fail_msg("tree_rules", "put f-orphan-edit failed");
	if (cl_tree_get(tree, "f-orphan-edit", &seen) != 0 || strcmp(seen.parent, "root-1") != 0)
		fail_msg("tree_rules", "Rule 2 failed to promote orphan with CONTENT to top");
	if ((seen.node >> 32) != 5ULL || (uint32_t)seen.node < 2U)
		fail_msg("tree_rules", "node high half or sequence wrong");

	/* Rule 2 exception: parent removed locally suppresses children even with CONTENT. */
	memset(&item, 0, sizeof(item));
	item.parent = "root-1";
	item.name = "rem-dir";
	item.kind = CL_FOLDER;
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_REMOVE;
	ed.folder = 1;
	ch[0].seq = 2ULL;
	ch[0].object = "rem-dir";
	ch[0].edit = &ed;
	ch[0].size = 0ULL;
	if (cl_tree_put(tree, "rem-dir", &item, ch, 1U, NULL) != 0)
		fail_msg("tree_rules", "put rem-dir failed");

	memset(&item, 0, sizeof(item));
	item.parent = "rem-dir";
	item.name = "child.txt";
	item.kind = CL_FILE;
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_CONTENT;
	ed.version = "v3";
	ch[0].seq = 3ULL;
	ch[0].object = "rem-child";
	ch[0].edit = &ed;
	ch[0].size = 30ULL;
	if (cl_tree_put(tree, "rem-child", &item, ch, 1U, NULL) != 0)
		fail_msg("tree_rules", "put rem-child failed");
	if (cl_tree_get(tree, "rem-child", &seen) != ENOENT)
		fail_msg("tree_rules", "Rule 2 exception failed for child under locally removed parent");

	/* Rule 4: .url link, local priority, created order, and collision against literal numbered name. */
	memset(&item, 0, sizeof(item));
	item.parent = "root-1";
	item.name = "Doc";
	item.kind = CL_DOCUMENT;
	item.url = "https://example.com/doc";
	item.read_only = 1;
	if (cl_tree_put(tree, "doc-1", &item, NULL, 0U, NULL) != 0)
		fail_msg("tree_rules", "put doc-1 failed");
	if (cl_tree_get(tree, "doc-1", &seen) != 0 || strcmp(seen.name, "Doc.url") != 0)
		fail_msg("tree_rules", "CL_DOCUMENT .url suffix mismatch");

	memset(&item, 0, sizeof(item));
	item.parent = "root-1";
	item.name = "map.pdf";
	item.kind = CL_FILE;
	item.created = 10;
	if (cl_tree_put(tree, "id-first", &item, NULL, 0U, NULL) != 0)
		fail_msg("tree_rules", "put id-first failed");

	item.created = 20;
	if (cl_tree_put(tree, "id-second", &item, NULL, 0U, NULL) != 0)
		fail_msg("tree_rules", "put id-second failed");

	/* Literal file with the exact 4-digit numbered name of id-second forces id-second to 8 digits. */
	cl_name_numbered("map.pdf", "id-second", 4U, buf);
	item.name = buf;
	item.created = 100;
	if (cl_tree_put(tree, "id-literal", &item, NULL, 0U, NULL) != 0)
		fail_msg("tree_rules", "put id-literal failed");

	if (cl_tree_get(tree, "id-literal", &seen) != 0 || strcmp(seen.name, buf) != 0)
		fail_msg("tree_rules", "literal numbered name was unexpectedly altered");
	cl_name_numbered("map.pdf", "id-second", 8U, buf);
	if (cl_tree_get(tree, "id-second", &seen) != 0 || strcmp(seen.name, buf) != 0)
		fail_msg("tree_rules", "colliding numbered name did not advance to 8 digits");

	/* Local MAKE/MOVE/write name beats older service item on collision. */
	memset(&wr, 0, sizeof(wr));
	wr.file = 10ULL;
	wr.object = "id-third";
	wr.base = "";
	wr.parent = "root-1";
	wr.name = "map.pdf";
	wr.modified = 500;
	if (cl_tree_put(tree, "id-third", NULL, NULL, 0U, &wr) != 0)
		fail_msg("tree_rules", "put id-third write failed");
	if (cl_tree_get(tree, "id-third", &seen) != 0 || strcmp(seen.name, "map.pdf") != 0)
		fail_msg("tree_rules", "local write name did not take bare name priority");

	cl_tree_free(tree);
}

/* Expects the object and the shown name in the top folder to answer with that name. */
static void
expect_named(
	struct cl_tree *tree,
	const char *object,
	const char *name,
	const char *section)
{
	struct cl_seen seen;
	int error;
	int differs;

	/* The object is found by its id and carries the name. */
	error = cl_tree_get(tree, object, &seen);
	if (error != 0) {
		fail_msg(section, "the object is not there");
		return;
	}
	differs = strcmp(seen.name, name);
	if (differs != 0)
		fail_msg(section, "the object is shown under another name");

	/* The top folder finds the same object by that name. */
	error = cl_tree_find(tree, "root", name, &seen);
	if (error != 0) {
		fail_msg(section, "the name is not found in the folder");
		return;
	}
	differs = strcmp(seen.object, object);
	if (differs != 0)
		fail_msg(section, "the name leads to another object");
}

/* Checks that the texts of an object merged into another are given back once each. */
static void
test_tree_given_back(void)
{
	static char gone[] = "the-name-of-the-one-that-goes-away-a.txt";
	static char third[] = "the-name-of-the-one-that-comes-later.txt";
	static char fourth[] = "the-name-of-the-one-that-comes-after.txt";
	struct cl_tree *tree;
	struct cl_item item;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("given back", "tree_new failed");
		return;
	}

	/* The object that will go has one text for its stored and shown name. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = gone;
	item.kind = CL_FILE;
	item.version = "v1";
	(void)cl_tree_put(tree, "new-one", &item, NULL, 0U, NULL);
	item.name = "other.txt";
	(void)cl_tree_put(tree, "two", &item, NULL, 0U, NULL);

	/* Shown names are made when asked for, so ask before the merge. */
	expect_named(tree, "new-one", gone, "given back");
	error = cl_tree_became(tree, "new-one", "two");
	if (error != 0)
		fail_msg("given back", "the merge failed");

	/*
	 * Two names of the same length come next.  A place given back twice would
	 * be handed to both, and the later would write over the earlier.
	 */
	item.name = third;
	(void)cl_tree_put(tree, "three", &item, NULL, 0U, NULL);
	item.name = fourth;
	(void)cl_tree_put(tree, "four", &item, NULL, 0U, NULL);
	expect_named(tree, "three", third, "given back");
	expect_named(tree, "four", fourth, "given back");
	cl_tree_free(tree);
}

/* Puts a folder that a change made here has in parent; stored: the service has it too, in the top. */
static void
loop_put(
	struct cl_tree *tree,
	const char *object,
	const char *parent,
	unsigned op,
	uint64_t seq,
	int stored)
{
	struct cl_item item;
	struct cl_edit edits[2];
	struct cl_change changes[2];
	size_t count;
	int error;

	/* What the service has. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = (char *)object;
	item.kind = CL_FOLDER;
	item.version = "v1";

	/* A folder the service does not have is made here first. */
	memset(edits, 0, sizeof(edits));
	memset(changes, 0, sizeof(changes));
	count = 0U;
	if (stored == 0) {
		edits[count].op = CL_MAKE;
		edits[count].folder = 1;
		edits[count].parent = op == CL_MAKE ? (char *)parent : "root";
		edits[count].name = (char *)object;
		edits[count].modified = -1;
		changes[count].seq = seq;
		count++;
	}

	/* A move is a change of its own, after the making. */
	if (op == CL_MOVE) {
		edits[count].op = CL_MOVE;
		edits[count].parent = (char *)parent;
		edits[count].modified = -1;
		changes[count].seq = seq + 1U;
		count++;
	}
	changes[0].object = object;
	changes[0].edit = &edits[0];
	changes[1].object = object;
	changes[1].edit = &edits[1];
	error = cl_tree_put(tree, object, stored != 0 ? &item : NULL, changes, count, NULL);
	if (error != 0)
		fail_msg("loop became", "put failed");
}

/*
 * Checks a folder made here that lies in a loop of folders when it turns out to
 * be one the service has already told of.  The tree remembers the folders of a
 * loop to look at them again, and must not remember the one that is gone.
 */
static void
test_tree_loop_became(
	unsigned op)
{
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_seen seen;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("loop became", "tree_new failed");
		return;
	}

	/* Two folders lie in each other, the one that will go by the later change. */
	loop_put(tree, "new-other", "new-gone", op, 10ULL, 0);
	loop_put(tree, "new-gone", "new-other", op, 20ULL, 0);

	/* The service tells of the folder before its making is answered. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "real";
	item.kind = CL_FOLDER;
	item.version = "v1";
	error = cl_tree_put(tree, "real", &item, NULL, 0U, NULL);
	if (error != 0)
		fail_msg("loop became", "put of the real folder failed");
	error = cl_tree_became(tree, "new-gone", "real");
	if (error != 0)
		fail_msg("loop became", "the merge failed");
	chains_check(tree, "loop became");

	/* A folder that comes next may take the place of the one that is gone. */
	loop_put(tree, "next", "real", CL_MOVE, 30ULL, 1);
	loop_put(tree, "last", "next", CL_MOVE, 40ULL, 1);
	chains_check(tree, "loop after");

	/* The loop is open: the other folder lies in the real one, which is in the top. */
	expect_named(tree, "real", "real", "loop became");
	error = cl_tree_get(tree, "new-other", &seen);
	if (error != 0 || strcmp(seen.parent, "real") != 0)
		fail_msg("loop became", "the other folder is not in the real one");
	error = cl_tree_get(tree, "last", &seen);
	if (error != 0 || strcmp(seen.parent, "next") != 0)
		fail_msg("loop became", "a later folder is not where it was moved");
	cl_tree_free(tree);
}

/* Tests the texts a tree keeps: names shared with the shown ones, versions and URLs. */
static void
test_tree_texts(void)
{
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_item other;
	struct cl_edit ed;
	struct cl_change ch;
	struct cl_seen seen;
	int error;
	int differs;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("texts", "tree_new failed");
		return;
	}

	/* A local rename onto the stored name, so that the shown name is the stored one's text. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "shared-name.txt";
	item.kind = CL_FILE;
	item.version = "v1";
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MOVE;
	ed.name = "shared-name.txt";
	memset(&ch, 0, sizeof(ch));
	ch.seq = 1ULL;
	ch.object = "one";
	ch.edit = &ed;
	(void)cl_tree_put(tree, "one", &item, &ch, 1U, NULL);
	expect_named(tree, "one", "shared-name.txt", "texts");

	/*
	 * The service renames it while the local rename still hides that: the shown
	 * name does not change, and the text it shows must not be given back.  A
	 * later name of the same length would take a place given back wrongly.
	 */
	item.name = "another-name.tx";
	(void)cl_tree_put(tree, "one", &item, &ch, 1U, NULL);
	memset(&other, 0, sizeof(other));
	other.parent = "missing";
	other.name = "overwriter-name";
	other.kind = CL_FILE;
	(void)cl_tree_put(tree, "two", &other, NULL, 0U, NULL);
	expect_named(tree, "one", "shared-name.txt", "texts");

	/* Back to the stored name again, then a rebuild of the folder. */
	item.name = "shared-name.txt";
	(void)cl_tree_put(tree, "one", &item, &ch, 1U, NULL);
	other.parent = "root";
	(void)cl_tree_put(tree, "two", &other, NULL, 0U, NULL);
	expect_named(tree, "one", "shared-name.txt", "texts");
	expect_named(tree, "two", "overwriter-name", "texts");

	/* The local rename goes: the stored name shows. */
	item.name = "another-name.tx";
	(void)cl_tree_put(tree, "one", &item, NULL, 0U, NULL);
	expect_named(tree, "one", "another-name.tx", "texts");

	/* A local content change keeps the name when the service drops the item. */
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_CONTENT;
	ed.version = "v1";
	ed.parent = "root";
	ed.name = "another-name.tx";
	(void)cl_tree_put(tree, "one", &item, &ch, 1U, NULL);
	expect_named(tree, "one", "another-name.tx", "texts");
	(void)cl_tree_put(tree, "one", NULL, &ch, 1U, NULL);
	item.name = "overwriter-name";
	item.parent = "missing";
	(void)cl_tree_put(tree, "three", &item, NULL, 0U, NULL);
	expect_named(tree, "one", "another-name.tx", "texts");

	/* No version and an empty version stay different. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "plain";
	item.kind = CL_FILE;
	(void)cl_tree_put(tree, "plain", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "plain", &seen);
	if (error != 0 || seen.version != NULL)
		fail_msg("texts", "no version is not NULL");
	item.version = "";
	(void)cl_tree_put(tree, "plain", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "plain", &seen);
	if (error != 0 || seen.version == NULL || seen.version[0] != '\0')
		fail_msg("texts", "an empty version is not empty");

	/* A service gives a page for every file; only a link's is kept. */
	item.version = NULL;
	item.url = "https://example.com/page";
	(void)cl_tree_put(tree, "plain", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "plain", &seen);
	if (error != 0 || seen.url != NULL)
		fail_msg("texts", "a file has a URL");
	item.name = "folder";
	item.kind = CL_FOLDER;
	(void)cl_tree_put(tree, "folder", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "folder", &seen);
	if (error != 0 || seen.url != NULL)
		fail_msg("texts", "a folder has a URL");
	item.name = "document";
	item.kind = CL_DOCUMENT;
	(void)cl_tree_put(tree, "document", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "document", &seen);
	if (error != 0 || seen.url == NULL) {
		fail_msg("texts", "a document has no URL");
	} else {
		differs = strcmp(seen.url, "https://example.com/page");
		if (differs != 0)
			fail_msg("texts", "a document has another URL");
	}
	item.name = "shortcut";
	item.kind = CL_SHORTCUT;
	(void)cl_tree_put(tree, "shortcut", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "shortcut", &seen);
	if (error != 0 || seen.url == NULL)
		fail_msg("texts", "a shortcut has no URL");

	/* A file that becomes a document gets its URL. */
	item.name = "plain";
	item.kind = CL_DOCUMENT;
	(void)cl_tree_put(tree, "plain", &item, NULL, 0U, NULL);
	error = cl_tree_get(tree, "plain", &seen);
	if (error != 0 || seen.url == NULL)
		fail_msg("texts", "a file become a document has no URL");
	cl_tree_free(tree);
}

/* Writes base with the letters capitalised that the bits of number choose. */
static void
same_name(
	char *name,
	const char *base,
	unsigned number)
{
	size_t at;
	unsigned bit;

	/* Takes one bit of the number for each letter in turn. */
	bit = 0U;
	for (at = 0U; base[at] != '\0'; at++) {
		name[at] = base[at];
		if (base[at] < 'a' || base[at] > 'z')
			continue;
		if (bit < 16U && ((number >> bit) & 1U) != 0U)
			name[at] = (char)(base[at] - 'a' + 'A');
		bit++;
	}
	name[at] = '\0';
}

/* Counts what the folder holds under name, marking each object; a second answer for one is a failure. */
static unsigned
same_count(
	struct cl_tree *tree,
	const char *name,
	unsigned char *found)
{
	const char *object;
	unsigned long number;
	unsigned count;
	size_t at;
	int error;

	memset(found, 0, TEST_SAME_NAMES);
	at = 0U;
	count = 0U;
	for (;;) {
		error = name != NULL ?
		    cl_tree_service_holder(tree, "same-dir", name, &at, &object) :
		    cl_tree_service_inside(tree, "same-dir", &at, &object);
		if (error != 0)
			break;
		number = strtoul(object + 1, NULL, 10);
		if (object[0] != 's' || number >= TEST_SAME_NAMES || found[number] != 0U) {
			fail_msg("same names", "an object was given twice or is not one");
			break;
		}
		found[number] = 1U;
		count++;
	}
	if (error != 0 && error != ENOENT)
		fail_msg("same names", "the walk ended with another error");
	return count;
}

/* Checks that the tree's chains of names, identifiers and node numbers are whole. */
static void
chains_check(
	const struct cl_tree *tree,
	const char *section)
{
#ifdef CL_TREE_TEST_HOOKS
	int broken;

	broken = cl_tree_test_chains(tree);
	if (broken != 0)
		fail_msg(section, "a chain of the tree is broken");
#else
	static int said;

	/* A build without the hook says once that the chains were not looked at. */
	(void)tree;
	(void)section;
	if (said == 0)
		printf("cloud-tree: skipped the chain checks, which need CL_TREE_TEST_HOOKS\n");
	said = 1;
#endif
}

/*
 * Checks the three lists: the even numbers below renamed hold the other name,
 * and the objects below dropped that are odd have gone.
 */
static void
same_check(
	struct cl_tree *tree,
	unsigned renamed,
	unsigned dropped,
	const char *section)
{
	static unsigned char first[TEST_SAME_NAMES];
	static unsigned char second[TEST_SAME_NAMES];
	static unsigned char all[TEST_SAME_NAMES];
	unsigned number;
	unsigned in_first;
	unsigned in_second;
	unsigned gone;

	chains_check(tree, section);
	(void)same_count(tree, "THE-SAME-NAME-OF-ALL.TXT", first);
	(void)same_count(tree, "The-Other-Name.txt", second);
	(void)same_count(tree, NULL, all);
	for (number = 0U; number < TEST_SAME_NAMES; number++) {
		gone = number % 2U == 1U && number < dropped;
		in_second = number % 2U == 0U && number < renamed;
		in_first = gone == 0U && in_second == 0U;
		if (first[number] != in_first || second[number] != in_second || all[number] != (gone == 0U)) {
			fail_msg(section, "a list of the folder is wrong");
			return;
		}
	}
}

/* Gives five thousand objects of one folder one name in many cases, then renames and drops half. */
static void
test_service_same_names(void)
{
	struct cl_tree *tree;
	struct cl_item item;
	char id[32];
	char name[32];
	unsigned number;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("same names", "tree_new failed");
		return;
	}

	/* Fills the folder; no two stored names need to be the same bytes. */
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "same-dir";
	item.kind = CL_FOLDER;
	(void)cl_tree_put(tree, "same-dir", &item, NULL, 0U, NULL);
	item.parent = "same-dir";
	item.kind = CL_FILE;
	item.name = name;
	for (number = 0U; number < TEST_SAME_NAMES; number++) {
		snprintf(id, sizeof(id), "s%u", number);
		same_name(name, "the-same-name-of-all.txt", number);
		error = cl_tree_put(tree, id, &item, NULL, 0U, NULL);
		if (error != 0) {
			fail_msg("same names", "a put failed");
			cl_tree_free(tree);
			return;
		}
	}
	same_check(tree, 0U, 0U, "same names filled");

	/* Renames every even one, which takes it out of the middle of the name. */
	for (number = 0U; number < TEST_SAME_NAMES; number += 2U) {
		snprintf(id, sizeof(id), "s%u", number);
		same_name(name, "the-other-name.txt", number);
		(void)cl_tree_put(tree, id, &item, NULL, 0U, NULL);
	}
	same_check(tree, TEST_SAME_NAMES, 0U, "same names renamed");

	/* Drops every odd one of the lower half. */
	for (number = 1U; number < TEST_SAME_NAMES / 2U; number += 2U) {
		snprintf(id, sizeof(id), "s%u", number);
		(void)cl_tree_put(tree, id, NULL, NULL, 0U, NULL);
	}
	same_check(tree, TEST_SAME_NAMES, TEST_SAME_NAMES / 2U, "same names dropped");
	cl_tree_free(tree);
}

/* Writes the id of object number: the first are the folders themselves. */
static void
list_id(
	unsigned number,
	char *id)
{
	if (number + 1U < TEST_LIST_FOLDERS)
		snprintf(id, 32U, "%s", list_folders[number + 1U]);
	else
		snprintf(id, 32U, "l%u", number);
}

/* Reads the number back from an id; -1: not one of the test's. */
static int
list_number(
	const char *id)
{
	unsigned number;
	char made[32];

	for (number = 0U; number + 1U < TEST_LIST_FOLDERS; number++) {
		if (strcmp(id, list_folders[number + 1U]) == 0)
			return (int)number;
	}
	if (id[0] != 'l')
		return -1;
	number = (unsigned)strtoul(id + 1, NULL, 10);
	if (number >= TEST_LIST_POOL)
		return -1;
	list_id(number, made);
	if (strcmp(id, made) != 0)
		return -1;
	return (int)number;
}

/* Tells the tree what the model holds of one object; parent overrides the folder's id. */
static void
list_put(
	struct cl_tree *tree,
	struct list_model *model,
	unsigned number,
	const char *parent)
{
	struct cl_item item;
	char id[32];
	int error;

	list_id(number, id);
	if (model[number].present == 0) {
		error = cl_tree_put(tree, id, NULL, NULL, 0U, NULL);
	} else {
		memset(&item, 0, sizeof(item));
		item.parent = (char *)(parent != NULL ? parent : list_folders[model[number].parent]);
		item.name = (char *)model[number].name;
		item.kind = number + 1U < TEST_LIST_FOLDERS ? CL_FOLDER : CL_FILE;
		error = cl_tree_put(tree, id, &item, NULL, 0U, NULL);
	}
	if (error != 0)
		fail_msg("service lists", "a put failed");
}

/* Compares one list, of all in the folder or of those under name, with the model. */
static void
list_check_one(
	struct cl_tree *tree,
	const struct list_model *model,
	unsigned folder,
	const char *name,
	const char *section)
{
	unsigned char found[TEST_LIST_POOL];
	const char *object;
	unsigned number;
	unsigned wanted;
	size_t at;
	int made;
	int error;

	/* Walks the list, refusing a second answer for one object. */
	memset(found, 0, sizeof(found));
	at = 0U;
	for (;;) {
		if (name != NULL)
			error = cl_tree_service_holder(tree, list_folders[folder], name, &at, &object);
		else
			error = cl_tree_service_inside(tree, list_folders[folder], &at, &object);
		if (error != 0)
			break;
		made = list_number(object);
		if (made < 0 || found[made] != 0U) {
			fail_msg(section, "an object was given twice or is not one");
			return;
		}
		found[made] = 1U;
	}
	if (error != ENOENT) {
		fail_msg(section, "the walk ended with another error");
		return;
	}

	/* Every object of the model is there exactly when it should be. */
	for (number = 0U; number < TEST_LIST_POOL; number++) {
		wanted = model[number].present != 0 && model[number].parent == folder;
		if (wanted != 0U && name != NULL)
			wanted = model[number].name != NULL && cl_name_same_folded(model[number].name, name) != 0;
		if (found[number] != wanted) {
			fail_msg(section, name != NULL ? "a holder list is wrong" : "an inside list is wrong");
			return;
		}
	}
}

/* Compares every list of every folder with the model. */
static void
list_check(
	struct cl_tree *tree,
	const struct list_model *model,
	const char *section)
{
	static const char *const asked[4] = { "aLPHA", "beta", "GAMMA.TXT", "absent" };
	unsigned folder;
	unsigned name;

	chains_check(tree, section);
	for (folder = 0U; folder < TEST_LIST_FOLDERS; folder++) {
		list_check_one(tree, model, folder, NULL, section);
		for (name = 0U; name < 4U; name++)
			list_check_one(tree, model, folder, asked[name], section);
	}
}

/*
 * Moves a folder of many onto another with cl_tree_became, then changes objects
 * at random, comparing the service lists with a plain model after each step.
 */
static void
test_service_lists(void)
{
	static const char *const names[7] = { "alpha", "Alpha", "ALPHA", "beta", "Beta", "gamma.txt", NULL };
	static struct list_model model[TEST_LIST_POOL];
	struct cl_tree *tree;
	struct cl_item item;
	uint64_t state;
	const char *object;
	unsigned number;
	unsigned parent;
	unsigned step;
	unsigned count;
	size_t at;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("service lists", "tree_new failed");
		return;
	}
	memset(model, 0, sizeof(model));

	/* Makes the folders, and a folder made here that has many in it and many beside. */
	for (number = 0U; number + 1U < TEST_LIST_FOLDERS; number++) {
		model[number].present = 1;
		model[number].parent = 0U;
		model[number].name = names[number % 6U];
		list_put(tree, model, number, NULL);
	}
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "becoming";
	item.kind = CL_FOLDER;
	(void)cl_tree_put(tree, "new-big", &item, NULL, 0U, NULL);
	for (number = TEST_LIST_FOLDERS - 1U; number < TEST_LIST_FOLDERS - 1U + TEST_LIST_BECOME; number++) {
		model[number].present = 1;
		model[number].parent = TEST_LIST_FOLDERS - 1U;
		model[number].name = names[number % 7U];
		list_put(tree, model, number, number % 4U != 0U ? "new-big" : NULL);
	}

	/* The made folder becomes the other, and all in it are found there. */
	error = cl_tree_became(tree, "new-big", "big-real");
	if (error != 0)
		fail_msg("service lists", "became failed");
	list_check(tree, model, "lists after became");
	at = 0U;
	count = 0U;
	while (cl_tree_service_inside(tree, "new-big", &at, &object) == 0)
		count++;
	if (count != TEST_LIST_BECOME)
		fail_msg("service lists", "the old id does not list the folder");

	/* Adds, renames, moves and drops at random, a folder among them now and then. */
	state = 0x5a17c0de11557ULL;
	for (step = 0U; step < TEST_LIST_STEPS && test_failures == 0; step++) {
		number = (unsigned)(rng_next(&state) % TEST_LIST_POOL);
		parent = (unsigned)(rng_next(&state) % TEST_LIST_FOLDERS);
		if (number + 1U < TEST_LIST_FOLDERS && parent == number + 1U)
			parent = 0U;
		model[number].present = rng_next(&state) % 5U != 0U;
		model[number].parent = parent;
		model[number].name = names[rng_next(&state) % 7U];
		list_put(tree, model, number, NULL);
		list_check(tree, model, "lists at random");
	}
	cl_tree_free(tree);
}

#ifdef CL_TREE_TEST_HOOKS
/*
 * Refuses the tree a wider table of chains while the test asks for it.
 */
int
cl_tree_test_grow(void)
{
	/* Counts the request whether it is refused or not. */
	test_grow_calls++;

	/* Reports whether the table is to stay as it is. */
	return test_refuse_grow;
}
#endif

/* Runs the service-list test again with the first small table of name chains kept. */
static void
test_service_narrow(void)
{
#ifdef CL_TREE_TEST_HOOKS
	test_grow_calls = 0UL;
	test_refuse_grow = 1;
	test_service_lists();
	test_refuse_grow = 0;
	if (test_grow_calls == 0UL)
		fail_msg("service lists", "the tree never asked for a wider table");
#else
	printf("cloud-tree: skipped the refused-table run, which needs CL_TREE_TEST_HOOKS\n");
#endif
}

/* Puts object under the one name of the gone test in parent, or drops it. */
static void
gone_put(
	struct cl_tree *tree,
	const char *object,
	const char *parent,
	int present)
{
	struct cl_item item;
	int error;

	memset(&item, 0, sizeof(item));
	item.parent = (char *)parent;
	item.name = "twin";
	item.kind = CL_FILE;
	error = cl_tree_put(tree, object, present != 0 ? &item : NULL, NULL, 0U, NULL);
	if (error != 0)
		fail_msg("gone", "a put failed");
}

/*
 * A walk whose last object has gone or left the folder ends: with three of a
 * name, the first given is dropped, moved, or kept only as a folder of another.
 * The walk is by name, then of all in the folder.
 */
static void
test_service_gone(void)
{
	static const char *const ids[3] = { "g0", "g1", "g2" };
	struct cl_tree *tree;
	const char *object;
	char first[32];
	unsigned turn;
	unsigned way;
	unsigned whole;
	unsigned number;
	size_t at;
	int error;

	for (turn = 0U; turn < 6U; turn++) {
		way = turn % 3U;
		whole = turn / 3U;
		error = cl_tree_new("root", 1ULL, &tree);
		if (error != 0) {
			fail_msg("gone", "tree_new failed");
			return;
		}
		for (number = 0U; number < 3U; number++)
			gone_put(tree, ids[number], "root", 1);
		at = 0U;
		error = whole != 0U ?
		    cl_tree_service_inside(tree, "root", &at, &object) :
		    cl_tree_service_holder(tree, "root", "TWIN", &at, &object);
		if (error != 0) {
			fail_msg("gone", "the walk did not begin");
			cl_tree_free(tree);
			return;
		}
		snprintf(first, sizeof(first), "%s", object);

		/* The third way leaves the object as a folder that holds another. */
		if (way == 2U)
			gone_put(tree, "inner", first, 1);
		gone_put(tree, first, way == 1U ? "elsewhere" : "root", way == 1U);
		error = whole != 0U ?
		    cl_tree_service_inside(tree, "root", &at, &object) :
		    cl_tree_service_holder(tree, "root", "TWIN", &at, &object);
		if (error != ENOENT)
			fail_msg("gone", "a walk went on from an object that left");
		cl_tree_free(tree);
	}
}

/* Writes the id of index: the service's first, then those made here. */
static void
numbers_id(
	unsigned index,
	char *id)
{
	if (index < TEST_NUMBER_SERVICE)
		snprintf(id, 32U, "t%u", index);
	else
		snprintf(id, 32U, "new-%u", index - TEST_NUMBER_SERVICE);
}

/* Follows what an id became to the id it means now. */
static unsigned
numbers_resolve(
	const struct number_model *model,
	unsigned index)
{
	while (model->ids[index].alias != 0U)
		index = model->ids[index].alias - 1U;
	return index;
}

/* Gives the next number of this run. */
static uint64_t
numbers_next(
	struct number_model *model)
{
	uint64_t number;

	/* The start is the high half; the low half counts up. */
	number = (TEST_NUMBER_START << 32) | (uint64_t)model->next;
	model->next++;
	return number;
}

/* Keeps a number that an object has just lost, to be asked about later. */
static void
numbers_gone(
	struct number_model *model,
	uint64_t number)
{
	if (number == 0ULL)
		return;
	model->gone[model->gone_at % TEST_NUMBER_GONE] = number;
	model->gone_at++;
}

/*
 * The ids that can hold an object: every id of the service and the id in each
 * slot.  An id that left a slot means another one, which is among these.
 */
static unsigned
numbers_live(
	const struct number_model *model,
	unsigned at)
{
	if (at < TEST_NUMBER_SERVICE)
		return at;
	return model->slots[at - TEST_NUMBER_SERVICE];
}

/* Finds the object that holds number; -1: none. */
static int
numbers_holder(
	const struct number_model *model,
	uint64_t number)
{
	unsigned index;
	unsigned at;

	for (at = 0U; at < TEST_NUMBER_SERVICE + TEST_NUMBER_SLOTS; at++) {
		index = numbers_live(model, at);
		if (model->ids[index].exists != 0 && model->ids[index].node == number)
			return (int)index;
	}
	return -1;
}

/* Checks the answer for one number: the object to be seen that holds it, or none. */
static void
numbers_expect(
	struct cl_tree *tree,
	const struct number_model *model,
	uint64_t number)
{
	struct cl_seen seen;
	char id[32];
	int holder;
	int error;
	int differs;

	holder = numbers_holder(model, number);
	error = cl_tree_node(tree, number, &seen);
	if (holder < 0 || model->ids[holder].present == 0) {
		if (error != ENOENT)
			fail_msg("numbers", "a number with nothing to be seen is found");
		return;
	}
	if (error != 0) {
		fail_msg("numbers", "a number of an object is not found");
		return;
	}
	numbers_id((unsigned)holder, id);
	differs = strcmp(seen.object, id);
	if (differs != 0)
		fail_msg("numbers", "a number gives another object");
}

/* Checks the answer for an id, which may be one that became another. */
static void
numbers_expect_id(
	struct cl_tree *tree,
	const struct number_model *model,
	unsigned asked)
{
	struct cl_seen seen;
	char id[32];
	unsigned index;
	int error;
	int differs;

	index = numbers_resolve(model, asked);
	numbers_id(asked, id);
	error = cl_tree_get(tree, id, &seen);
	if (model->ids[index].exists == 0 || model->ids[index].present == 0) {
		if (error != ENOENT)
			fail_msg("numbers", "an object not to be seen is found");
		return;
	}
	if (error != 0) {
		fail_msg("numbers", "an object is not found");
		return;
	}
	numbers_id(index, id);
	differs = strcmp(seen.object, id);
	if (differs != 0 || seen.node != model->ids[index].node)
		fail_msg("numbers", "an object has another id or number");
}

/* Asks about every number held, those lately lost, and every id that may hold an object. */
static void
numbers_check(
	struct cl_tree *tree,
	const struct number_model *model,
	uint64_t *rng)
{
	struct cl_seen seen;
	unsigned index;
	unsigned at;
	size_t count;
	int error;

	count = 0U;
	for (at = 0U; at < TEST_NUMBER_SERVICE + TEST_NUMBER_SLOTS; at++) {
		index = numbers_live(model, at);
		numbers_expect_id(tree, model, index);
		if (model->ids[index].exists != 0 && model->ids[index].node != 0ULL)
			numbers_expect(tree, model, model->ids[index].node);
		if (model->ids[index].present != 0)
			count++;
	}
	for (at = 0U; at < TEST_NUMBER_GONE; at++) {
		if (model->gone[at] != 0ULL)
			numbers_expect(tree, model, model->gone[at]);
	}

	/* A few ids that have left their slot. */
	for (at = 0U; at < 4U; at++)
		numbers_expect_id(tree, model, TEST_NUMBER_SERVICE + (unsigned)(rng_next(rng) % model->made));

	/* The top keeps number 1, and the count is of the objects to be seen. */
	error = cl_tree_node(tree, 1ULL, &seen);
	if (error != 0 || cl_tree_count(tree) != count)
		fail_msg("numbers", "the top or the count is wrong");
	chains_check(tree, "numbers");
}

/* Picks an id: most of the service's and of the slots, some of those that left. */
static unsigned
numbers_pick(
	const struct number_model *model,
	uint64_t *rng)
{
	uint64_t roll;

	roll = rng_next(rng) % 100U;
	if (roll < 55U)
		return (unsigned)(rng_next(rng) % TEST_NUMBER_SERVICE);
	if (roll < 92U)
		return model->slots[rng_next(rng) % TEST_NUMBER_SLOTS];
	return TEST_NUMBER_SERVICE + (unsigned)(rng_next(rng) % model->made);
}

/* Puts an object as it is at the service or made here, or drops all that is known of it. */
static void
numbers_put(
	struct cl_tree *tree,
	struct number_model *model,
	unsigned index,
	uint64_t *rng)
{
	struct cl_item item;
	struct cl_edit edit;
	struct cl_change change;
	struct number_record *record;
	char id[32];
	char name[32];
	int present;
	int error;

	numbers_id(index, id);
	snprintf(name, sizeof(name), "name-%u", index);
	present = rng_next(rng) % 10U < 7U;
	if (present == 0) {
		error = cl_tree_put(tree, id, NULL, NULL, 0U, NULL);
	} else if (index < TEST_NUMBER_SERVICE) {
		memset(&item, 0, sizeof(item));
		item.parent = "root";
		item.name = name;
		item.kind = CL_FILE;
		error = cl_tree_put(tree, id, &item, NULL, 0U, NULL);
	} else {
		memset(&edit, 0, sizeof(edit));
		edit.op = CL_MAKE;
		edit.parent = "root";
		edit.name = name;
		edit.version = "v1";
		memset(&change, 0, sizeof(change));
		change.seq = (uint64_t)index + 1ULL;
		change.object = id;
		change.edit = &edit;
		error = cl_tree_put(tree, id, NULL, &change, 1U, NULL);
	}
	if (error != 0)
		fail_msg("numbers", "a put failed");

	/* An id that became another is not touched. */
	record = &model->ids[index];
	if (record->alias != 0U)
		return;
	if (present == 0) {
		numbers_gone(model, record->node);
		record->exists = 0;
		record->present = 0;
		record->node = 0ULL;
		return;
	}
	record->exists = 1;
	record->present = 1;
	if (record->node == 0ULL)
		record->node = numbers_next(model);
}

/* Gives an object a new number. */
static void
numbers_renumber(
	struct cl_tree *tree,
	struct number_model *model,
	unsigned asked)
{
	struct number_record *record;
	char id[32];
	int wanted;
	int error;

	numbers_id(asked, id);
	record = &model->ids[numbers_resolve(model, asked)];
	wanted = ENOENT;
	if (record->exists != 0 && record->present != 0)
		wanted = 0;
	error = cl_tree_renumber(tree, id);
	if (error != wanted)
		fail_msg("numbers", "renumber answered wrongly");
	if (wanted != 0)
		return;
	numbers_gone(model, record->node);
	record->node = numbers_next(model);
	model->done[NUMBERS_RENUMBERED]++;
}

/* Moves onto an object a number held, lost, not yet given, or of another run. */
static void
numbers_take(
	struct cl_tree *tree,
	struct number_model *model,
	unsigned asked,
	uint64_t *rng)
{
	struct number_record *record;
	uint64_t number;
	uint64_t roll;
	unsigned index;
	unsigned from;
	char id[32];
	int holder;
	int wanted;
	int error;

	roll = rng_next(rng) % 100U;
	if (roll < 40U) {
		from = numbers_live(model, (unsigned)(rng_next(rng) % (TEST_NUMBER_SERVICE + TEST_NUMBER_SLOTS)));
		number = model->ids[from].node;
	} else if (roll < 70U) {
		number = model->gone[rng_next(rng) % TEST_NUMBER_GONE];
	} else if (roll < 85U) {
		number = (TEST_NUMBER_START << 32) | (uint64_t)(model->next + (uint32_t)(rng_next(rng) % 5U));
	} else if (roll < 97U) {
		number = ((TEST_NUMBER_START - 1ULL) << 32) | (2ULL + rng_next(rng) % 40ULL);
	} else {
		number = rng_next(rng) % 2U;
	}

	numbers_id(asked, id);
	index = numbers_resolve(model, asked);
	record = &model->ids[index];
	holder = numbers_holder(model, number);
	if (number <= 1ULL)
		wanted = EINVAL;
	else if (holder >= 0 && (unsigned)holder != index)
		wanted = EEXIST;
	else
		wanted = 0;
	error = cl_tree_take(tree, id, number);
	if (error != wanted)
		fail_msg("numbers", "take answered wrongly");
	if (wanted == EEXIST)
		model->done[NUMBERS_TAKEN_ALREADY]++;
	if (wanted != 0)
		return;
	record->exists = 1;
	if (record->node == number)
		return;
	numbers_gone(model, record->node);
	record->node = number;
	if (number >> 32 == TEST_NUMBER_START && (uint32_t)number >= model->next)
		model->next = (uint32_t)number + 1U;
	model->done[NUMBERS_TAKEN]++;
}

/* Lets another object take an object's number, which gets a new one. */
static void
numbers_forked(
	struct cl_tree *tree,
	struct number_model *model,
	unsigned asked,
	unsigned other)
{
	struct number_record *record;
	struct number_record *fresh;
	char id[32];
	char second[32];
	int wanted;
	int error;

	numbers_id(asked, id);
	numbers_id(other, second);
	record = &model->ids[numbers_resolve(model, asked)];
	fresh = &model->ids[numbers_resolve(model, other)];
	wanted = 0;
	if (record == fresh)
		wanted = EINVAL;
	else if (record->exists == 0 || record->node == 0ULL)
		wanted = ENOENT;
	error = cl_tree_forked(tree, id, second);
	if (error != wanted)
		fail_msg("numbers", "forked answered wrongly");
	if (wanted != 0)
		return;
	numbers_gone(model, fresh->node);
	fresh->exists = 1;
	fresh->node = record->node;
	record->node = numbers_next(model);
	model->done[NUMBERS_FORKED]++;
}

/* Makes an id made here become another, and gives its slot a new id most times. */
static void
numbers_became(
	struct cl_tree *tree,
	struct number_model *model,
	uint64_t *rng)
{
	struct number_record *record;
	struct number_record *target;
	unsigned slot;
	unsigned from;
	unsigned to;
	unsigned final;
	char id[32];
	char second[32];
	int wanted;
	int error;

	slot = (unsigned)(rng_next(rng) % TEST_NUMBER_SLOTS);
	from = model->slots[slot];
	if (rng_next(rng) % 10U == 0U)
		from = TEST_NUMBER_SERVICE + (unsigned)(rng_next(rng) % model->made);
	to = numbers_pick(model, rng);
	numbers_id(from, id);
	numbers_id(to, second);

	/* An id cannot become itself or what is already it; a second time must agree. */
	record = &model->ids[from];
	final = numbers_resolve(model, to);
	wanted = 0;
	if (from == to || final == from)
		wanted = EINVAL;
	else if (record->alias != 0U && numbers_resolve(model, from) != final)
		wanted = EINVAL;
	error = cl_tree_became(tree, id, second);
	if (error != wanted)
		fail_msg("numbers", "became answered wrongly");
	if (wanted != 0 || record->alias != 0U)
		return;

	/* The object goes to an id with none, or hands its number to one that has none. */
	record->alias = to + 1U;
	target = &model->ids[final];
	if (record->exists != 0) {
		if (target->exists == 0) {
			target->exists = 1;
			target->present = record->present;
			target->node = record->node;
			model->done[NUMBERS_REKEYED]++;
		} else if (target->node == 0ULL) {
			target->node = record->node;
		} else {
			numbers_gone(model, record->node);
			model->done[NUMBERS_MERGED]++;
		}
		record->exists = 0;
		record->present = 0;
		record->node = 0ULL;
	}
	if (model->slots[slot] == from && model->made < TEST_NUMBER_NEW && rng_next(rng) % 5U != 0U) {
		model->slots[slot] = TEST_NUMBER_SERVICE + model->made;
		model->made++;
	}
}

/*
 * Mixes take, renumber, forked and became at random, with puts that make and
 * drop the objects, and compares every number with a plain model after each step.
 */
static void
test_tree_numbers(void)
{
	static struct number_model model;
	struct cl_tree *tree;
	uint64_t rng;
	uint64_t roll;
	unsigned asked;
	unsigned step;
	unsigned at;
	int error;

	error = cl_tree_new("root", TEST_NUMBER_START, &tree);
	if (error != 0) {
		fail_msg("numbers", "tree_new failed");
		return;
	}
	memset(&model, 0, sizeof(model));
	model.next = 2U;
	for (at = 0U; at < TEST_NUMBER_SLOTS; at++)
		model.slots[at] = TEST_NUMBER_SERVICE + at;
	model.made = TEST_NUMBER_SLOTS;

	rng = 0x1d0f5eed4e0bULL;
	for (step = 0U; step < TEST_NUMBER_STEPS && test_failures == 0; step++) {
		roll = rng_next(&rng) % 100U;
		if (roll < 38U) {
			asked = numbers_pick(&model, &rng);
			numbers_put(tree, &model, asked, &rng);
		} else if (roll < 50U) {
			numbers_renumber(tree, &model, numbers_pick(&model, &rng));
		} else if (roll < 70U) {
			asked = numbers_pick(&model, &rng);
			numbers_take(tree, &model, asked, &rng);
		} else if (roll < 83U) {
			asked = numbers_pick(&model, &rng);
			numbers_forked(tree, &model, asked, numbers_pick(&model, &rng));
		} else {
			numbers_became(tree, &model, &rng);
		}
		numbers_check(tree, &model, &rng);
	}

	/* Every kind of move happened. */
	for (at = 0U; at < NUMBERS_KINDS; at++) {
		if (model.done[at] == 0UL)
			fail_msg("numbers", "a kind of move never happened");
	}
	cl_tree_free(tree);
}

/* Runs the number test again with the first small tables of chains kept. */
static void
test_tree_numbers_narrow(void)
{
#ifdef CL_TREE_TEST_HOOKS
	test_grow_calls = 0UL;
	test_refuse_grow = 1;
	test_tree_numbers();
	test_refuse_grow = 0;
	if (test_grow_calls == 0UL)
		fail_msg("numbers", "the tree never asked for a wider table");
#else
	printf("cloud-tree: skipped the refused-table number run, which needs CL_TREE_TEST_HOOKS\n");
#endif
}

#ifdef CL_ARENA_TEST_HOOKS
/*
 * Refuses the tree the one new piece the test chose, and counts the requests.
 */
int
cl_arena_test_piece(void)
{
	/* Counts the request whether it is refused or not. */
	test_piece_calls++;

	/* Reports whether this request is the one to refuse. */
	if (test_refuse_piece != 0UL && test_piece_calls == test_refuse_piece)
		return 1;
	return 0;
}

/* Writes the long stored name of item number; two items in a row share one name. */
static void
refuse_name(
	char *name,
	unsigned number)
{
	size_t i;

	/* The same name for each pair of items makes the second one need a numbered name. */
	snprintf(name, 16U, "n%08u-", number / 2U);
	for (i = strlen(name); i < TEST_REFUSE_NAME; i++)
		name[i] = 'x';
	name[TEST_REFUSE_NAME] = '\0';
}

/* Puts item number into the folder it belongs to. */
static int
refuse_put(
	struct cl_tree *tree,
	unsigned number)
{
	struct cl_item item;
	char id[32];
	char parent[32];
	char version[32];
	char name[TEST_REFUSE_NAME + 1U];
	int error;

	/* Pairs share a folder, and every other item of them is a document. */
	refuse_name(name, number);
	snprintf(id, sizeof(id), "i%08u", number);
	snprintf(parent, sizeof(parent), "dir-%02u", (number / 2U) % TEST_REFUSE_FOLDERS);
	snprintf(version, sizeof(version), "v%08u", number);
	memset(&item, 0, sizeof(item));
	item.parent = parent;
	item.name = name;
	item.version = version;
	item.kind = CL_FILE;
	item.created = (int64_t)number;
	if (number % 2U == 1U) {
		item.kind = CL_DOCUMENT;
		item.url = "https://example.com/doc";
	}
	error = cl_tree_put(tree, id, &item, NULL, 0U, NULL);
	return error;
}

/* Checks the answers for the first count items, retrying a get the arena refused. */
static void
refuse_check(
	struct cl_tree *tree,
	unsigned count,
	unsigned long *refused_gets)
{
	struct cl_seen seen;
	char id[32];
	char version[32];
	char name[TEST_REFUSE_NAME + 1U];
	unsigned number;
	int error;
	int differs;

	/* Asks about each item put so far. */
	for (number = 0U; number < count; number++) {
		snprintf(id, sizeof(id), "i%08u", number);
		error = cl_tree_get(tree, id, &seen);
		if (error == ENOMEM) {
			(*refused_gets)++;
			error = cl_tree_get(tree, id, &seen);
		}
		if (error != 0) {
			fail_msg("refusal", "a put item is not there");
			return;
		}

		/* The first of a pair keeps the stored name; the second differs from it. */
		refuse_name(name, number);
		differs = strcmp(seen.name, name);
		if (number % 2U == 0U && differs != 0) {
			fail_msg("refusal", "a stored name changed");
			return;
		}
		if (number % 2U == 1U && differs == 0) {
			fail_msg("refusal", "a second name of a pair is not numbered");
			return;
		}
		snprintf(version, sizeof(version), "v%08u", number);
		differs = strcmp(seen.version, version);
		if (differs != 0) {
			fail_msg("refusal", "a version changed");
			return;
		}
	}
}

/* Refuses each new piece in turn while a tree fills; what was there stays as it was. */
static void
test_tree_refusal(void)
{
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_seen seen;
	static char huge[TEST_REFUSE_PIECE];
	unsigned long refused_puts;
	unsigned long refused_gets;
	unsigned long refused_new;
	unsigned long at;
	char parent[32];
	unsigned number;
	unsigned count;
	int error;
	int differs;

	refused_puts = 0UL;
	refused_gets = 0UL;
	refused_new = 0UL;

	/* Refuses the first piece, then the second, until a run asks for no more. */
	for (at = 1UL; test_failures == 0; at++) {
		test_piece_calls = 0UL;
		test_refuse_piece = at;
		error = cl_tree_new("root", 1ULL, &tree);
		if (error == ENOMEM) {
			refused_new++;
			continue;
		}
		if (error != 0) {
			fail_msg("refusal", "tree_new failed");
			break;
		}

		/* Makes the folders, then fills them until a put is refused. */
		memset(&item, 0, sizeof(item));
		item.parent = "root";
		item.kind = CL_FOLDER;
		for (number = 0U; number < TEST_REFUSE_FOLDERS; number++) {
			snprintf(parent, sizeof(parent), "dir-%02u", number);
			item.name = parent;
			error = cl_tree_put(tree, parent, &item, NULL, 0U, NULL);
			if (error == ENOMEM) {
				refused_puts++;
				error = cl_tree_put(tree, parent, &item, NULL, 0U, NULL);
			}
		}
		count = 0U;
		for (number = 0U; number < TEST_REFUSE_ITEMS; number++) {
			error = refuse_put(tree, number);
			if (error != 0)
				break;
			count = number + 1U;
		}
		if (error == ENOMEM)
			refused_puts++;
		else if (error != 0)
			fail_msg("refusal", "a put failed with another error");

		/* Everything put before the refusal answers as it did. */
		refuse_check(tree, count, &refused_gets);
		cl_tree_free(tree);

		/* A run that asked for fewer pieces than the one refused ends the series. */
		if (test_piece_calls < at)
			break;
	}
	test_refuse_piece = 0UL;
	printf("cloud-tree: refused pieces in new %lu, put %lu, get %lu\n", refused_new, refused_puts, refused_gets);
	if (refused_new == 0UL || refused_puts == 0UL || refused_gets == 0UL)
		fail_msg("refusal", "not every kind of call was refused");

	/* A put refused for a name that needs a piece of its own leaves the object as it was. */
	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("refusal", "tree_new failed");
		return;
	}
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "short.txt";
	item.version = "v1";
	item.kind = CL_FILE;
	(void)cl_tree_put(tree, "kept", &item, NULL, 0U, NULL);
	memset(huge, 'h', sizeof(huge) - 1U);
	huge[sizeof(huge) - 1U] = '\0';
	item.name = huge;
	item.version = "v2";
	test_piece_calls = 0UL;
	test_refuse_piece = 1UL;
	error = cl_tree_put(tree, "kept", &item, NULL, 0U, NULL);
	test_refuse_piece = 0UL;
	if (error != ENOMEM)
		fail_msg("refusal", "a refused long name is not ENOMEM");
	error = cl_tree_get(tree, "kept", &seen);
	if (error != 0) {
		fail_msg("refusal", "the object went with a refused put");
	} else {
		differs = strcmp(seen.name, "short.txt");
		if (differs != 0)
			fail_msg("refusal", "a refused put changed the name");
		differs = strcmp(seen.version, "v1");
		if (differs != 0)
			fail_msg("refusal", "a refused put changed the version");
	}
	cl_tree_free(tree);
}

/* Checks that objects put after others went take their places, with no new piece. */
static void
test_tree_reuse(void)
{
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_seen seen;
	unsigned long calls;
	unsigned long first_calls;
	unsigned number;
	unsigned round;
	char id[32];
	char name[32];
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("reuse", "tree_new failed");
		return;
	}

	/* Fills, empties and fills again with other ids and names of the same lengths. */
	test_piece_calls = 0UL;
	first_calls = 0UL;
	for (round = 0U; round < 3U; round++) {
		cl_tree_again(tree);
		for (number = 0U; number < 20000U; number++) {
			snprintf(id, sizeof(id), "r%u-%08u", round, number);
			snprintf(name, sizeof(name), "r%u-%08u.bin", round, number);
			memset(&item, 0, sizeof(item));
			item.parent = "root";
			item.name = name;
			item.version = id;
			item.kind = CL_FILE;
			error = cl_tree_put(tree, id, &item, NULL, 0U, NULL);
			if (error != 0) {
				fail_msg("reuse", "put failed");
				cl_tree_free(tree);
				return;
			}
		}
		error = cl_tree_again_end(tree);
		if (error != 0)
			fail_msg("reuse", "again_end failed");
		error = cl_tree_get(tree, id, &seen);
		if (error != 0)
			fail_msg("reuse", "the last item is not there");

		/* The second round holds both sets until the first is dropped; the third needs nothing new. */
		calls = test_piece_calls;
		if (round == 1U)
			first_calls = calls;
		if (round == 2U && calls != first_calls)
			fail_msg("reuse", "places given back were not used again");
	}
	cl_tree_free(tree);
}
#endif

#ifdef CL_TREE_TEST_HOOKS
/*
 * Refuses the tree the one record of changes the test chose, and counts the
 * requests.
 */
int
cl_tree_test_local(void)
{
	/* Counts the request whether it is refused or not. */
	test_local_calls++;

	/* Reports whether this request is the one to refuse. */
	if (test_refuse_local != 0UL && test_local_calls == test_refuse_local)
		return 1;
	return 0;
}

/* Puts a file the service holds, or none when parent is NULL, with a change and a write. */
static void
record_put(
	struct cl_tree *tree,
	const char *object,
	const char *parent,
	const char *name,
	const struct cl_change *change,
	const struct cl_write *write,
	const char *section)
{
	struct cl_item item;
	size_t count;
	int error;

	memset(&item, 0, sizeof(item));
	item.parent = (char *)parent;
	item.name = (char *)name;
	item.version = "v1";
	item.kind = CL_FILE;
	count = 0U;
	if (change != NULL)
		count = 1U;
	error = cl_tree_put(tree, object, parent != NULL ? &item : NULL, change, count, write);
	if (error != 0)
		fail_msg(section, "put failed");
}

/* Copies what the tree answers about each id. */
static void
record_answers(
	struct cl_tree *tree,
	const char *const *ids,
	unsigned count,
	struct answer *answers)
{
	struct cl_seen seen;
	struct cl_seen found;
	unsigned at;
	int differs;
	int error;

	for (at = 0U; at < count; at++) {
		memset(&answers[at], 0, sizeof(answers[at]));
		answers[at].error = cl_tree_get(tree, ids[at], &seen);
		if (answers[at].error != 0)
			continue;
		answers[at].node = seen.node;
		snprintf(answers[at].parent, sizeof(answers[at].parent), "%s", seen.parent != NULL ? seen.parent : "");
		snprintf(answers[at].name, sizeof(answers[at].name), "%s", seen.name);
		snprintf(answers[at].version, sizeof(answers[at].version), "%s", seen.version != NULL ? seen.version : "(none)");
		snprintf(answers[at].url, sizeof(answers[at].url), "%s", seen.url != NULL ? seen.url : "(none)");
		answers[at].kind = seen.kind;
		answers[at].waiting = seen.waiting;
		answers[at].size = seen.size;
		answers[at].modified = seen.modified;
		answers[at].read_only = seen.read_only;

		/* The name finds the same object; the top has no folder to look in. */
		if (seen.parent == NULL)
			continue;
		error = cl_tree_find(tree, answers[at].parent, answers[at].name, &found);
		if (error != 0) {
			fail_msg("records", "a shown name finds nothing");
			continue;
		}
		differs = strcmp(found.object, seen.object);
		if (differs != 0)
			fail_msg("records", "a shown name finds another object");
	}
}

/* Checks that the tree answers about each id as it did. */
static void
record_same(
	struct cl_tree *tree,
	const char *const *ids,
	unsigned count,
	const struct answer *before,
	const char *section)
{
	struct answer now[TEST_ANSWERS];
	int differs;

	record_answers(tree, ids, count, now);
	differs = memcmp(now, before, count * sizeof(now[0]));
	if (differs != 0)
		fail_msg(section, "an answer changed");
}

/* Checks one get and how many objects have a record of changes. */
static void
record_expect(
	struct cl_tree *tree,
	const char *object,
	int error,
	size_t locals,
	const char *section)
{
	struct cl_seen seen;
	size_t held;
	int got;

	got = cl_tree_get(tree, object, &seen);
	if (got != error)
		fail_msg(section, "get answers wrongly");
	held = cl_tree_test_locals(tree);
	if (held != locals)
		fail_msg(section, "the count of records is wrong");
}

/*
 * B takes A's place by a move and C takes B's by a write; once both are
 * settled, in any order, no object keeps a record.
 */
static void
test_tree_replacement_chain(void)
{
	struct cl_tree *tree;
	struct cl_edit move;
	struct cl_change change;
	struct cl_write write;
	unsigned order;
	int error;

	memset(&move, 0, sizeof(move));
	move.op = CL_MOVE;
	move.name = "a";
	move.replaces = "A";
	memset(&change, 0, sizeof(change));
	change.seq = 1ULL;
	change.object = "B";
	change.edit = &move;
	memset(&write, 0, sizeof(write));
	write.base = "";
	write.parent = "root";
	write.name = "a";
	write.replaces = "B";
	write.modified = 5;

	for (order = 0U; order < 3U; order++) {
		error = cl_tree_new("root", 1ULL, &tree);
		if (error != 0) {
			fail_msg("chain", "tree_new failed");
			return;
		}
		record_put(tree, "A", "root", "a", NULL, NULL, "chain");
		record_put(tree, "B", "root", "b", NULL, NULL, "chain");
		record_put(tree, "C", "root", "c", NULL, NULL, "chain");
		record_expect(tree, "A", 0, 0U, "chain");
		record_put(tree, "B", "root", "b", &change, NULL, "chain");
		record_expect(tree, "A", ENOENT, 2U, "chain");
		record_put(tree, "C", "root", "c", NULL, &write, "chain");
		record_expect(tree, "B", ENOENT, 3U, "chain");
		record_expect(tree, "C", 0, 3U, "chain");

		if (order == 0U) {
			/* The move is settled first: A shows again, B is still taken. */
			record_put(tree, "B", "root", "b", NULL, NULL, "chain");
			record_expect(tree, "A", 0, 2U, "chain");
			record_expect(tree, "B", ENOENT, 2U, "chain");
			record_put(tree, "C", "root", "c", NULL, NULL, "chain");
			record_expect(tree, "B", 0, 0U, "chain");
		} else if (order == 1U) {
			/* The write is settled first: B shows again, A is still taken. */
			record_put(tree, "C", "root", "c", NULL, NULL, "chain");
			record_expect(tree, "B", 0, 2U, "chain");
			record_expect(tree, "A", ENOENT, 2U, "chain");
			record_put(tree, "B", "root", "b", NULL, NULL, "chain");
			record_expect(tree, "A", 0, 0U, "chain");
		} else {
			/* The service drops A while it is taken. */
			record_put(tree, "A", NULL, NULL, NULL, NULL, "chain");
			record_expect(tree, "A", ENOENT, 3U, "chain");
			record_put(tree, "B", "root", "b", NULL, NULL, "chain");
			record_expect(tree, "B", ENOENT, 2U, "chain");
			record_put(tree, "C", "root", "c", NULL, NULL, "chain");
			record_expect(tree, "B", 0, 0U, "chain");
			record_expect(tree, "A", ENOENT, 0U, "chain");
		}
		record_expect(tree, "C", 0, 0U, "chain");
		chains_check(tree, "chain");
		cl_tree_free(tree);
	}
}

/* Refuses each record in turn to a put and to a became; the answers stay as they were. */
static void
test_tree_record_refusal(void)
{
	static const char *const ids[TEST_ANSWERS] = { "A", "B", "D", "R", "new-n", "new-f", "E", "root" };
	struct answer before[TEST_ANSWERS];
	struct cl_tree *tree;
	struct cl_edit move;
	struct cl_edit make;
	struct cl_change change;
	struct cl_write write;
	const char *object;
	const struct cl_change *changes;
	const struct cl_write *writes;
	struct cl_item item;
	unsigned long refused;
	size_t count_before;
	size_t count_now;
	size_t held_before;
	size_t held_now;
	unsigned kind;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("record_refusal", "tree_new failed");
		return;
	}
	record_put(tree, "A", "root", "a", NULL, NULL, "record_refusal");
	record_put(tree, "B", "root", "b", NULL, NULL, "record_refusal");
	record_put(tree, "D", "root", "d", NULL, NULL, "record_refusal");

	memset(&move, 0, sizeof(move));
	move.op = CL_MOVE;
	move.name = "moved";
	move.replaces = "A";
	memset(&make, 0, sizeof(make));
	make.op = CL_MAKE;
	make.parent = "root";
	make.name = "made";
	make.version = "v2";
	make.replaces = "A";
	memset(&write, 0, sizeof(write));
	write.base = "v1";
	write.parent = "root";
	write.name = "a";
	write.replaces = "A";
	write.modified = 5;
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "b2";
	item.version = "v9";
	item.kind = CL_FILE;

	/* A move that replaces, a write that replaces, and a new thing that replaces. */
	for (kind = 0U; kind < 3U; kind++) {
		object = "B";
		changes = &change;
		writes = NULL;
		memset(&change, 0, sizeof(change));
		change.seq = 1ULL;
		change.object = "B";
		change.edit = &move;
		if (kind == 1U) {
			changes = NULL;
			writes = &write;
		}
		if (kind == 2U) {
			object = "new-n";
			change.object = "new-n";
			change.edit = &make;
		}
		record_answers(tree, ids, TEST_ANSWERS, before);
		count_before = cl_tree_count(tree);
		held_before = cl_tree_test_locals(tree);
		for (refused = 1UL; refused < 8UL; refused++) {
			test_local_calls = 0UL;
			test_refuse_local = refused;
			error = cl_tree_put(tree, object, kind == 2U ? NULL : &item, changes, changes != NULL ? 1U : 0U, writes);
			test_refuse_local = 0UL;
			if (error == 0)
				break;
			if (error != ENOMEM)
				fail_msg("record_refusal", "a refused put is not ENOMEM");
			record_same(tree, ids, TEST_ANSWERS, before, "record_refusal put");
			count_now = cl_tree_count(tree);
			held_now = cl_tree_test_locals(tree);
			if (count_now != count_before || held_now != held_before)
				fail_msg("record_refusal", "a refused put left something behind");
			chains_check(tree, "record_refusal");
		}

		/* Both sides of the replacement were refused once, and then it went in. */
		if (refused != 3UL)
			fail_msg("record_refusal", "a put did not ask for two records");
		record_expect(tree, "A", ENOENT, 2U, "record_refusal");

		/* Settled again, as the start of the next kind. */
		if (kind == 2U)
			record_put(tree, object, NULL, NULL, NULL, NULL, "record_refusal");
		else
			record_put(tree, object, "root", "b", NULL, NULL, "record_refusal");
		record_expect(tree, "A", 0, 0U, "record_refusal");
	}

	/* A new folder that D replaces gets its id; the record of "R" is refused. */
	record_put(tree, "R", "root", "r", NULL, NULL, "record_refusal");
	make.folder = 1;
	make.name = "f";
	make.replaces = NULL;
	change.seq = 2ULL;
	change.object = "new-f";
	change.edit = &make;
	record_put(tree, "new-f", NULL, NULL, &change, NULL, "record_refusal");
	move.replaces = "new-f";
	change.seq = 3ULL;
	change.object = "D";
	change.edit = &move;
	record_put(tree, "D", "root", "d", &change, NULL, "record_refusal");
	record_answers(tree, ids, TEST_ANSWERS, before);
	held_before = cl_tree_test_locals(tree);
	test_local_calls = 0UL;
	test_refuse_local = 1UL;
	error = cl_tree_became(tree, "new-f", "R");
	test_refuse_local = 0UL;
	if (error != ENOMEM)
		fail_msg("record_refusal", "a refused became is not ENOMEM");
	record_same(tree, ids, TEST_ANSWERS, before, "record_refusal became");
	held_now = cl_tree_test_locals(tree);
	if (held_now != held_before)
		fail_msg("record_refusal", "a refused became left a record");

	/* Without the refusal the same call goes in, and D takes R's place. */
	error = cl_tree_became(tree, "new-f", "R");
	if (error != 0)
		fail_msg("record_refusal", "became failed");
	record_expect(tree, "R", ENOENT, 2U, "record_refusal");
	record_expect(tree, "D", 0, 2U, "record_refusal");
	chains_check(tree, "record_refusal");
	cl_tree_free(tree);
}

/*
 * A record refused while the set-aside moves are looked at again leaves them
 * all marked: an object still listed is not reclaimed under the list.
 */
static void
test_tree_record_marks(void)
{
	static const char *const ids[TEST_ANSWERS] = { "M1", "C1", "S2", "C2", "T", "X", "root", "none" };
	struct answer before[TEST_ANSWERS];
	struct cl_tree *tree;
	struct cl_item item;
	struct cl_edit move1;
	struct cl_edit move2;
	struct cl_change change1;
	struct cl_change change2;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("record_marks", "tree_new failed");
		return;
	}

	/* Two folders, each moved into its own child; S2's move also replaces T. */
	memset(&item, 0, sizeof(item));
	item.kind = CL_FOLDER;
	item.parent = "root";
	item.name = "m1";
	(void)cl_tree_put(tree, "M1", &item, NULL, 0U, NULL);
	item.name = "s2";
	(void)cl_tree_put(tree, "S2", &item, NULL, 0U, NULL);
	item.parent = "M1";
	item.name = "c1";
	(void)cl_tree_put(tree, "C1", &item, NULL, 0U, NULL);
	item.parent = "S2";
	item.name = "c2";
	(void)cl_tree_put(tree, "C2", &item, NULL, 0U, NULL);
	record_put(tree, "T", "root", "t", NULL, NULL, "record_marks");

	memset(&move1, 0, sizeof(move1));
	move1.op = CL_MOVE;
	move1.parent = "C1";
	memset(&change1, 0, sizeof(change1));
	change1.seq = 1ULL;
	change1.object = "M1";
	change1.edit = &move1;
	item.parent = "root";
	item.name = "m1";
	(void)cl_tree_put(tree, "M1", &item, &change1, 1U, NULL);
	memset(&move2, 0, sizeof(move2));
	move2.op = CL_MOVE;
	move2.parent = "C2";
	move2.replaces = "T";
	memset(&change2, 0, sizeof(change2));
	change2.seq = 2ULL;
	change2.object = "S2";
	change2.edit = &move2;
	item.name = "s2";
	(void)cl_tree_put(tree, "S2", &item, &change2, 1U, NULL);
	record_expect(tree, "T", 0, 2U, "record_marks");

	/* A put of another object looks at both again and is refused T's record. */
	record_answers(tree, ids, 5U, before);
	test_local_calls = 0UL;
	test_refuse_local = 1UL;
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "x";
	item.kind = CL_FILE;
	error = cl_tree_put(tree, "X", &item, NULL, 0U, NULL);
	test_refuse_local = 0UL;
	if (error != ENOMEM)
		fail_msg("record_marks", "a put that looks again is not refused");
	record_same(tree, ids, 5U, before, "record_marks put");
	chains_check(tree, "record_marks");

	/*
	 * A reload without M1 and C1.  T is put last, so that it ends without a
	 * record and the end of the reload has to ask for one.
	 */
	cl_tree_again(tree);
	item.kind = CL_FOLDER;
	item.name = "s2";
	(void)cl_tree_put(tree, "S2", &item, &change2, 1U, NULL);
	item.parent = "S2";
	item.name = "c2";
	(void)cl_tree_put(tree, "C2", &item, NULL, 0U, NULL);
	record_put(tree, "X", "root", "x", NULL, NULL, "record_marks");
	record_put(tree, "T", "root", "t", NULL, NULL, "record_marks");
	test_local_calls = 0UL;
	test_refuse_local = 1UL;
	error = cl_tree_again_end(tree);
	test_refuse_local = 0UL;
	if (error != ENOMEM)
		fail_msg("record_marks", "the end of the reload is not refused");
	record_answers(tree, ids, 5U, before);
	chains_check(tree, "record_marks");

	/* The next puts walk the list again; every object on it must still be there. */
	item.kind = CL_FOLDER;
	item.parent = "root";
	item.name = "s2";
	error = cl_tree_put(tree, "S2", &item, NULL, 0U, NULL);
	if (error != 0)
		fail_msg("record_marks", "the put after the refusal failed");
	error = cl_tree_put(tree, "M1", NULL, NULL, 0U, NULL);
	if (error != 0)
		fail_msg("record_marks", "the last drop failed");
	record_expect(tree, "M1", ENOENT, 0U, "record_marks");
	record_expect(tree, "S2", 0, 0U, "record_marks");
	record_expect(tree, "T", 0, 0U, "record_marks");
	chains_check(tree, "record_marks");
	cl_tree_free(tree);
}

/* A reload whose count comes round still drops what was not put again. */
static void
test_tree_round_reload(void)
{
	struct cl_tree *tree;
	int error;

	error = cl_tree_new("root", 1ULL, &tree);
	if (error != 0) {
		fail_msg("round_reload", "tree_new failed");
		return;
	}

	/* A first reload that comes round marks all three with the count's first value. */
	cl_tree_test_counts(tree, UINT32_MAX);
	cl_tree_again(tree);
	record_put(tree, "A", "root", "a", NULL, NULL, "round_reload");
	record_put(tree, "B", "root", "b", NULL, NULL, "round_reload");
	record_put(tree, "C", "root", "c", NULL, NULL, "round_reload");
	error = cl_tree_again_end(tree);
	if (error != 0)
		fail_msg("round_reload", "the first reload failed");
	cl_tree_test_counts(tree, UINT32_MAX);

	/* The second comes round to the first's value; B and C are not put again. */
	cl_tree_again(tree);
	record_put(tree, "A", "root", "a", NULL, NULL, "round_reload");
	error = cl_tree_again_end(tree);
	if (error != 0)
		fail_msg("round_reload", "the second reload failed");
	record_expect(tree, "A", 0, 0U, "round_reload");
	record_expect(tree, "B", ENOENT, 0U, "round_reload");
	record_expect(tree, "C", ENOENT, 0U, "round_reload");
	cl_tree_free(tree);
}
#endif

/* Changes put before the tree has the object, and an object the service moves while they wait. */
static void
test_order_look(void)
{
	struct cl_tree *tree;
	struct cl_order_view view;
	struct cl_order *order;
	struct cl_item item;
	struct cl_edit content;
	struct cl_edit gone;
	struct cl_change ch;

	if (cl_tree_new("root", 1ULL, &tree) != 0) {
		fail_msg("order_look", "tree_new failed");
		return;
	}
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = tree;
	if (cl_order_new(&view, &order) != 0) {
		cl_tree_free(tree);
		fail_msg("order_look", "order_new failed");
		return;
	}

	/* A start: the changes come first, and the tree is empty. */
	memset(&content, 0, sizeof(content));
	content.op = CL_CONTENT;
	content.version = "v2";
	memset(&ch, 0, sizeof(ch));
	ch.seq = 1ULL;
	ch.object = "file";
	ch.edit = &content;
	if (cl_order_put(order, &ch) != 0)
		fail_msg("order_look", "content not put");
	memset(&gone, 0, sizeof(gone));
	gone.op = CL_REMOVE;
	gone.folder = 1;
	gone.tree = 1;
	ch.seq = 2ULL;
	ch.object = "folder";
	ch.edit = &gone;
	if (cl_order_put(order, &ch) != 0)
		fail_msg("order_look", "removal not put");

	/* Then the service's list: the file is in the folder. */
	memset(&item, 0, sizeof(item));
	item.kind = CL_FOLDER;
	item.parent = "root";
	item.name = "f";
	(void)cl_tree_put(tree, "folder", &item, NULL, 0U, NULL);
	item.kind = CL_FILE;
	item.parent = "folder";
	item.name = "a";
	item.version = "v1";
	(void)cl_tree_put(tree, "file", &item, NULL, 0U, NULL);
	if (cl_order_look(order, "file") != 0 || cl_order_look(order, "folder") != 0)
		fail_msg("order_look", "look failed");
	if (cl_order_waits(order, 2ULL) != 1ULL)
		fail_msg("order_look", "the removal does not wait for the file inside");

	/* The service moves the file out while both wait. */
	item.parent = "root";
	(void)cl_tree_put(tree, "file", &item, NULL, 0U, NULL);
	if (cl_order_look(order, "file") != 0)
		fail_msg("order_look", "second look failed");
	if (cl_order_waits(order, 2ULL) != 0ULL)
		fail_msg("order_look", "the removal waits for a file that is elsewhere");

	/* Nothing queued, and nothing given. */
	if (cl_order_look(order, "other") != 0 || cl_order_look(order, "") != EINVAL)
		fail_msg("order_look", "wrong answer for an object with nothing queued");

	cl_order_free(order);
	cl_tree_free(tree);
}

/* Tests folder_became_real, forked_keeps_both, folder_given_up, removed_there_while_written, and rings. */
static void
test_tree_named_scenarios(void)
{
	struct cl_tree *tree;
	struct cl_tree *rebuilt;
	struct cl_order_view view;
	struct cl_order *order;
	struct cl_item item;
	struct cl_edit ed;
	struct cl_edit ed2;
	struct cl_change ch;
	struct cl_write wr;
	struct cl_seen seen;
	uint64_t child_nodes[20];
	char id_buf[32];
	char name_buf[32];
	size_t i;

	/* folder_became_real: 1 new folder + 20 children (with subfolder) -> became -> same nodes & paths. */
	if (cl_tree_new("root", 1ULL, &tree) != 0) {
		fail_msg("folder_became_real", "tree_new failed");
		return;
	}
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = tree;
	if (cl_order_new(&view, &order) != 0) {
		cl_tree_free(tree);
		fail_msg("folder_became_real", "order_new failed");
		return;
	}

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.folder = 1;
	ed.parent = "root";
	ed.name = "newdir";
	ch.seq = 1ULL;
	ch.object = "new-dir-1";
	ch.edit = &ed;
	ch.size = 0ULL;
	ch.sending = 0;
	ch.held = 0U;
	(void)cl_tree_put(tree, "new-dir-1", NULL, &ch, 1U, NULL);
	(void)cl_order_put(order, &ch);

	memset(&ed2, 0, sizeof(ed2));
	ed2.op = CL_MAKE;
	ed2.folder = 1;
	ed2.parent = "new-dir-1";
	ed2.name = "sub";
	ch.seq = 2ULL;
	ch.object = "new-sub-1";
	ch.edit = &ed2;
	(void)cl_tree_put(tree, "new-sub-1", NULL, &ch, 1U, NULL);
	(void)cl_order_put(order, &ch);

	for (i = 0U; i < 20U; i++) {
		snprintf(id_buf, sizeof(id_buf), "new-ch-%zu", i);
		snprintf(name_buf, sizeof(name_buf), "f-%02zu.txt", i);
		memset(&ed2, 0, sizeof(ed2));
		ed2.op = CL_MAKE;
		ed2.folder = 0;
		ed2.parent = (i < 10U) ? "new-dir-1" : "new-sub-1";
		ed2.name = name_buf;
		ed2.version = "v1";
		ch.seq = 3ULL + (uint64_t)i;
		ch.object = id_buf;
		ch.edit = &ed2;
		ch.size = 100ULL + (uint64_t)i;
		(void)cl_tree_put(tree, id_buf, NULL, &ch, 1U, NULL);
		(void)cl_order_put(order, &ch);
		if (cl_tree_get(tree, id_buf, &seen) != 0)
			fail_msg("folder_became_real", "child missing before became");
		child_nodes[i] = seen.node;
	}

	if (cl_tree_became(tree, "new-dir-1", "real-dir-1") != 0 ||
	    cl_order_became(order, "new-dir-1", "real-dir-1") != 0)
		fail_msg("folder_became_real", "became failed");
	cl_order_drop(order, 1ULL);
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.name = "newdir";
	item.kind = CL_FOLDER;
	(void)cl_tree_put(tree, "real-dir-1", &item, NULL, 0U, NULL);
	/* Putting old new-dir-1 with NULL must be a no-op and not erase real-dir-1. */
	if (cl_tree_put(tree, "new-dir-1", NULL, NULL, 0U, NULL) != 0)
		fail_msg("folder_became_real", "put on old name failed");
	if (cl_tree_get(tree, "real-dir-1", &seen) != 0)
		fail_msg("folder_became_real", "real-dir-1 vanished");

	for (i = 0U; i < 20U; i++) {
		char pbuf[256];

		snprintf(id_buf, sizeof(id_buf), "new-ch-%zu", i);
		if (cl_tree_get(tree, id_buf, &seen) != 0 || seen.node != child_nodes[i])
			fail_msg("folder_became_real", "child node changed after became");
		if (cl_tree_path(tree, id_buf, pbuf, sizeof(pbuf)) != 0 ||
		    (i < 10U && strncmp(pbuf, "/newdir/f-", 10U) != 0) ||
		    (i >= 10U && strncmp(pbuf, "/newdir/sub/f-", 14U) != 0))
			fail_msg("folder_became_real", "child path escaped to top");
	}

	/* Adds a folder REMOVE on real-dir-1 and verifies waits sees children under old parent. */
	memset(&ed2, 0, sizeof(ed2));
	ed2.op = CL_REMOVE;
	ed2.folder = 1;
	ch.seq = 50ULL;
	ch.object = "real-dir-1";
	ch.edit = &ed2;
	ch.size = 0ULL;
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 50ULL) == 0ULL)
		fail_msg("folder_became_real", "folder REMOVE missed child whose patch still named new-dir-1");

	/* cl_tree_again + rebuild from fresh tree (became loaded first) produce identical paths. */
	cl_tree_again(tree);
	(void)cl_tree_put(tree, "real-dir-1", &item, NULL, 0U, NULL);
	if (cl_tree_again_end(tree) != 0)
		fail_msg("folder_became_real", "again_end failed");
	if (cl_tree_get(tree, "real-dir-1", &seen) != 0)
		fail_msg("folder_became_real", "real-dir-1 lost on again");

	if (cl_tree_new("root", 1ULL, &rebuilt) == 0) {
		(void)cl_tree_became(rebuilt, "new-dir-1", "real-dir-1");
		(void)cl_tree_put(rebuilt, "real-dir-1", &item, NULL, 0U, NULL);
		if (cl_tree_get(rebuilt, "new-dir-1", &seen) != 0 ||
		    strcmp(seen.object, "real-dir-1") != 0)
			fail_msg("folder_became_real", "rebuilt became lookup failed");
		cl_tree_free(rebuilt);
	}
	cl_order_free(order);
	cl_tree_free(tree);

	/* forked_keeps_both: forked transfers old node to fresh and renumbers object. */
	if (cl_tree_new("root", 1ULL, &tree) == 0) {
		uint64_t orig_node;

		memset(&item, 0, sizeof(item));
		item.parent = "root";
		item.name = "shared.txt";
		item.kind = CL_FILE;
		(void)cl_tree_put(tree, "srv-1", &item, NULL, 0U, NULL);
		(void)cl_tree_get(tree, "srv-1", &seen);
		orig_node = seen.node;

		memset(&ed, 0, sizeof(ed));
		ed.op = CL_MAKE;
		ed.parent = "root";
		ed.name = "shared (conflict).txt";
		ch.seq = 1ULL;
		ch.object = "new-fork-1";
		ch.edit = &ed;
		ch.size = 50ULL;
		(void)cl_tree_put(tree, "new-fork-1", NULL, &ch, 1U, NULL);
		if (cl_tree_forked(tree, "srv-1", "new-fork-1") != 0)
			fail_msg("forked_keeps_both", "cl_tree_forked failed");
		if (cl_tree_node(tree, orig_node, &seen) != 0 ||
		    strcmp(seen.object, "new-fork-1") != 0)
			fail_msg("forked_keeps_both", "old node did not point to fresh");
		if (cl_tree_get(tree, "srv-1", &seen) != 0 || seen.node == orig_node)
			fail_msg("forked_keeps_both", "srv-1 did not get a new node");
		cl_tree_free(tree);
	}

	/* folder_given_up: discarding parent MAKE promotes child to top and waits returns 0. */
	if (cl_tree_new("root", 1ULL, &tree) == 0) {
		view.context = tree;
		(void)cl_order_new(&view, &order);
		memset(&ed, 0, sizeof(ed));
		ed.op = CL_MAKE;
		ed.parent = "new-gone-dir";
		ed.name = "orphan.txt";
		ed.version = "v1";
		ch.seq = 10ULL;
		ch.object = "new-orphan";
		ch.edit = &ed;
		ch.size = 12ULL;
		(void)cl_tree_put(tree, "new-orphan", NULL, &ch, 1U, NULL);
		(void)cl_order_put(order, &ch);
		if (cl_tree_get(tree, "new-orphan", &seen) != 0 ||
		    strcmp(seen.parent, "root") != 0)
			fail_msg("folder_given_up", "orphan child not visible at top");
		if (cl_order_waits(order, 10ULL) != 0ULL)
			fail_msg("folder_given_up", "waits did not return 0 when parent MAKE is absent");

		/* A folder made in the same place shows at the top with its own child in it, not beside it. */
		ed.folder = 1;
		ed.name = "kept";
		ch.seq = 11ULL;
		ch.object = "new-kept";
		(void)cl_tree_put(tree, "new-kept", NULL, &ch, 1U, NULL);
		ed.folder = 0;
		ed.parent = "new-kept";
		ed.name = "inside.txt";
		ch.seq = 12ULL;
		ch.object = "new-inside";
		(void)cl_tree_put(tree, "new-inside", NULL, &ch, 1U, NULL);
		if (cl_tree_get(tree, "new-inside", &seen) != 0 || strcmp(seen.parent, "new-kept") != 0 ||
		    cl_tree_below(tree, "new-inside", "new-kept") != 1)
			fail_msg("folder_given_up", "child of a folder at the top is not shown in it");
		cl_order_free(order);
		cl_tree_free(tree);
	}

	/* removed_there_while_written: fallback location, and MOVE name when renamed. */
	if (cl_tree_new("root", 1ULL, &tree) == 0) {
		memset(&wr, 0, sizeof(wr));
		wr.file = 7ULL;
		wr.object = "srv-w";
		wr.base = "v1";
		wr.parent = "root";
		wr.name = "fallback.txt";
		wr.modified = 99;
		(void)cl_tree_put(tree, "srv-w", NULL, NULL, 0U, &wr);
		if (cl_tree_get(tree, "srv-w", &seen) != 0 ||
		    strcmp(seen.name, "fallback.txt") != 0)
			fail_msg("removed_there_while_written", "write fallback name not shown");

		memset(&ed, 0, sizeof(ed));
		ed.op = CL_MOVE;
		ed.name = "moved-name.txt";
		ch.seq = 1ULL;
		ch.object = "srv-w";
		ch.edit = &ed;
		ch.size = 0ULL;
		(void)cl_tree_put(tree, "srv-w", NULL, &ch, 1U, &wr);
		if (cl_tree_get(tree, "srv-w", &seen) != 0 ||
		    strcmp(seen.name, "moved-name.txt") != 0)
			fail_msg("removed_there_while_written", "MOVE name did not override write fallback");
		cl_tree_free(tree);
	}

	/* rings: 6 ring configurations including 2-node, 3-node, self, below, CONTENT, and local MOVE. */
	if (cl_tree_new("root", 1ULL, &tree) == 0) {
		memset(&item, 0, sizeof(item));
		item.kind = CL_FOLDER;

		/* 2-node service ring: A <-> B */
		item.parent = "rB";
		item.name = "rA";
		(void)cl_tree_put(tree, "rA", &item, NULL, 0U, NULL);
		item.parent = "rA";
		item.name = "rB";
		(void)cl_tree_put(tree, "rB", &item, NULL, 0U, NULL);

		/* 3-node service ring: C -> D -> E -> C */
		item.parent = "rD";
		item.name = "rC";
		(void)cl_tree_put(tree, "rC", &item, NULL, 0U, NULL);
		item.parent = "rE";
		item.name = "rD";
		(void)cl_tree_put(tree, "rD", &item, NULL, 0U, NULL);
		item.parent = "rC";
		item.name = "rE";
		(void)cl_tree_put(tree, "rE", &item, NULL, 0U, NULL);

		/* Self-parent ring: S -> S */
		item.parent = "rS";
		item.name = "rS";
		(void)cl_tree_put(tree, "rS", &item, NULL, 0U, NULL);

		/* Subfolder below ring, and CONTENT inside ring. */
		item.parent = "rA";
		item.name = "below";
		(void)cl_tree_put(tree, "rBelow", &item, NULL, 0U, NULL);

		item.kind = CL_FILE;
		item.parent = "rBelow";
		item.name = "edited.txt";
		memset(&ed, 0, sizeof(ed));
		ed.op = CL_CONTENT;
		ed.version = "v2";
		ch.seq = 1ULL;
		ch.object = "rEdit";
		ch.edit = &ed;
		ch.size = 42ULL;
		(void)cl_tree_put(tree, "rEdit", &item, &ch, 1U, NULL);

		if (cl_tree_get(tree, "rA", &seen) != ENOENT ||
		    cl_tree_get(tree, "rC", &seen) != ENOENT ||
		    cl_tree_get(tree, "rS", &seen) != ENOENT ||
		    cl_tree_get(tree, "rBelow", &seen) != ENOENT)
			fail_msg("rings", "service-only ring items should be hidden");
		if (cl_tree_get(tree, "rEdit", &seen) != 0 ||
		    strcmp(seen.parent, "root") != 0)
			fail_msg("rings", "CONTENT below service-only ring should appear at top");
		if (cl_tree_below(tree, "rEdit", "rA") != 0)
			fail_msg("rings", "cl_tree_below failed on ring");

		/* Local MOVE cycle: M1 under root, M2 under M1, local MOVE moves M1 under M2. */
		item.kind = CL_FOLDER;
		item.parent = "root";
		item.name = "M1";
		memset(&ed, 0, sizeof(ed));
		ed.op = CL_MOVE;
		ed.parent = "M2";
		ch.seq = 9ULL;
		ch.object = "M1";
		ch.edit = &ed;
		ch.size = 0ULL;
		(void)cl_tree_put(tree, "M1", &item, &ch, 1U, NULL);
		item.parent = "M1";
		item.name = "M2";
		(void)cl_tree_put(tree, "M2", &item, NULL, 0U, NULL);
		if (cl_tree_get(tree, "M1", &seen) != 0 ||
		    strcmp(seen.parent, "root") != 0 ||
		    cl_tree_get(tree, "M2", &seen) != 0 ||
		    strcmp(seen.parent, "M1") != 0)
			fail_msg("rings", "local MOVE cycle was not broken to item parent");

		cl_tree_free(tree);
	}
}

/* Compares cl_tree against slow reference rebuilds across 200 seeds x 2,000 steps. */
static void
test_tree_fuzz(
	uint64_t *rng)
{
	static struct ref_world world;
	unsigned seed_idx;
	unsigned step;
	size_t i;

	for (seed_idx = 0U; seed_idx < TEST_FUZZ_SEEDS; seed_idx++) {
		struct cl_tree *tree;
		size_t pool_n;

		clear_ref_world(&world);
		snprintf(world.root_id, sizeof(world.root_id), "root");
		world.next_seq = 1ULL;
		pool_n = 14U;
		for (i = 0U; i < pool_n; i++) {
			if (i < 4U)
				snprintf(world.objs[i].id, sizeof(world.objs[i].id), "new-%zu", i);
			else
				snprintf(world.objs[i].id, sizeof(world.objs[i].id), "id-%zu", i);
		}

		if (cl_tree_new(world.root_id, 2ULL, &tree) != 0) {
			fail_msg("tree_fuzz", "tree_new failed");
			return;
		}

		for (step = 0U; step < TEST_FUZZ_STEPS; step++) {
			size_t idx;
			struct ref_obj *o;
			unsigned act;
			int sync_obj;

#ifdef CL_TREE_TEST_HOOKS
			/*
			 * In the build that tries the counts coming round, brings them
			 * to their end again and again, over the small marks left by
			 * the last time.
			 */
			if (cl_tree_test_gen != 0U && step % TEST_ROUND_STEPS == TEST_ROUND_STEPS - 1U)
				cl_tree_test_counts(tree, UINT32_MAX - 2U);
#endif

			idx = (size_t)(rng_next(rng) % pool_n);
			o = &world.objs[idx];
			act = (unsigned)(rng_next(rng) % 100U);
			sync_obj = 1;

			if (act < 28U) {
				/* Add or update service item (including rings). */
				static const char *const names[6] = {
					"alpha.txt", "Alpha.txt", "beta", "doc", "gamma.url", "alpha (dead).txt"
				};
				size_t p_choice;

				cl_item_clear(&o->item);
				o->has_item = 1;
				p_choice = (size_t)(rng_next(rng) % (pool_n + 4U));
				if (p_choice >= pool_n)
					o->item.parent = xstrdup(world.root_id);
				else
					o->item.parent = xstrdup(world.objs[p_choice].id);
				o->item.name = xstrdup(names[rng_next(rng) % 6U]);
				o->item.kind = (unsigned)(rng_next(rng) % 4U);
				if (o->item.kind == CL_DOCUMENT || o->item.kind == CL_SHORTCUT)
					o->item.url = xstrdup("https://example.com/item");
				o->item.version = xstrdup("v1");
				o->item.size = rng_next(rng) % 10000U;
				o->item.modified = (int64_t)(rng_next(rng) % 100000U);
				o->item.created = (int64_t)(rng_next(rng) % 100U);
			} else if (act < 40U) {
				/* Remove item from service. */
				cl_item_clear(&o->item);
				o->has_item = 0;
			} else if (act < 65U && o->change_count < 6U) {
				/* Append a local queued change. */
				size_t ci;
				size_t p_choice;
				static const char *const cnames[5] = {
					"alpha.txt", "renamed.txt", "beta", "sub", "other.txt"
				};

				ci = o->change_count;
				o->edits = realloc(o->edits, (ci + 1U) * sizeof(*o->edits));
				o->seqs = realloc(o->seqs, (ci + 1U) * sizeof(*o->seqs));
				o->sizes = realloc(o->sizes, (ci + 1U) * sizeof(*o->sizes));
				o->sending = realloc(o->sending, (ci + 1U) * sizeof(*o->sending));
				o->held = realloc(o->held, (ci + 1U) * sizeof(*o->held));
				memset(&o->edits[ci], 0, sizeof(o->edits[ci]));
				o->seqs[ci] = world.next_seq++;
				o->sizes[ci] = rng_next(rng) % 5000U;
				o->sending[ci] = 0;
				o->held[ci] = (unsigned)(rng_next(rng) % 3U);
				o->edits[ci].op = (unsigned)(1U + (rng_next(rng) % 4U));
				o->edits[ci].folder = (o->edits[ci].op == CL_MAKE && (rng_next(rng) % 2U) == 0U) ? 1 : 0;
				o->edits[ci].modified = (rng_next(rng) % 2U) == 0U ? (int64_t)(rng_next(rng) % 50000U) : -1;
				if (o->edits[ci].op != CL_REMOVE) {
					p_choice = (size_t)(rng_next(rng) % (pool_n + 4U));
					if (o->edits[ci].op == CL_MAKE || (rng_next(rng) % 2U) == 0U) {
						o->edits[ci].parent = xstrdup(p_choice >= pool_n
							? world.root_id : world.objs[p_choice].id);
					}
					if (o->edits[ci].op == CL_MAKE || (rng_next(rng) % 2U) == 0U)
						o->edits[ci].name = xstrdup(cnames[rng_next(rng) % 5U]);
					if (o->edits[ci].op == CL_MAKE || o->edits[ci].op == CL_CONTENT)
						o->edits[ci].version = xstrdup("v2");
					if (o->edits[ci].op == CL_MOVE && (rng_next(rng) % 5U) == 0U) {
						size_t ridx;

						ridx = (size_t)(rng_next(rng) % pool_n);
						if (ridx != idx)
							o->edits[ci].replaces = xstrdup(world.objs[ridx].id);
					}
				}
				o->change_count++;
			} else if (act < 78U && o->change_count > 0U) {
				/* Settle or discard the earliest change. */
				free_edit(&o->edits[0]);
				if (o->change_count > 1U) {
					memmove(&o->edits[0], &o->edits[1], (o->change_count - 1U) * sizeof(o->edits[0]));
					memmove(&o->seqs[0], &o->seqs[1], (o->change_count - 1U) * sizeof(o->seqs[0]));
					memmove(&o->sizes[0], &o->sizes[1], (o->change_count - 1U) * sizeof(o->sizes[0]));
					memmove(&o->sending[0], &o->sending[1], (o->change_count - 1U) * sizeof(o->sending[0]));
					memmove(&o->held[0], &o->held[1], (o->change_count - 1U) * sizeof(o->held[0]));
				}
				o->change_count--;
			} else if (act < 88U) {
				/* Start or update an active local write. */
				cl_write_clear(&o->write);
				o->has_write = 1;
				o->write.file = (uint64_t)idx + 1ULL;
				o->write.object = xstrdup(o->id);
				snprintf(o->write.boot, sizeof(o->write.boot), "boot1");
				o->write.base = xstrdup((rng_next(rng) % 2U) == 0U ? "" : "v1");
				o->write.parent = xstrdup(world.root_id);
				o->write.name = xstrdup("written.txt");
				o->write.modified = 1234;
			} else if (act < 96U) {
				/* End active write. */
				cl_write_clear(&o->write);
				o->has_write = 0;
			} else {
				/* Became on a new- object, updating real id slot. */
				sync_obj = 0;
				if (strncmp(o->id, "new-", 4U) == 0 && world.became_count < 30U) {
					char new_real[48];
					size_t bi;
					int dup_real;

					snprintf(new_real, sizeof(new_real), "real-%u-%u", seed_idx, step);
					dup_real = 0;
					for (bi = 0U; bi < pool_n; bi++) {
						if (strcmp(world.objs[bi].id, new_real) == 0)
							dup_real = 1;
					}
					if (dup_real == 0) {
						memcpy(world.became_from[world.became_count], o->id, 48U);
						memcpy(world.became_to[world.became_count], new_real, 48U);
						world.became_count++;
						if (cl_tree_became(tree, o->id, new_real) != 0)
							fail_msg("tree_fuzz", "cl_tree_became failed");
						snprintf(o->id, sizeof(o->id), "%s", new_real);
						if (o->has_write != 0) {
							free(o->write.object);
							o->write.object = xstrdup(new_real);
						}
						sync_obj = 1;
					}
				}
			}

			if (sync_obj != 0) {
				struct cl_change ch_arr[8];
				size_t ci;

				for (ci = 0U; ci < o->change_count; ci++) {
					ch_arr[ci].seq = o->seqs[ci];
					ch_arr[ci].object = o->id;
					ch_arr[ci].edit = &o->edits[ci];
					ch_arr[ci].size = o->sizes[ci];
					ch_arr[ci].sending = o->sending[ci];
					ch_arr[ci].held = o->held[ci];
				}
				if (cl_tree_put(tree,
						o->id,
						o->has_item != 0 ? &o->item : NULL,
						o->change_count > 0U ? ch_arr : NULL,
						o->change_count,
						o->has_write != 0 ? &o->write : NULL) != 0) {
					fail_msg("tree_fuzz", "cl_tree_put failed");
					break;
				}
			}

			/* Solves slow reference model and checks invariants against cl_tree. */
			ref_solve_world(&world);
			{
				size_t ref_vis;
				struct cl_seen seen;

				ref_vis = 0U;
				for (i = 0U; i < pool_n; i++) {
					const struct ref_obj *ro;

					ro = &world.objs[i];
					if (ro->visible != 0) {
						ref_vis++;
						if (cl_tree_get(tree, ro->id, &seen) != 0) {
							fail_msg("tree_fuzz", "expected visible item missing in cl_tree_get");
							break;
						}
						if (strcmp(seen.parent, ro->shown_parent) != 0 ||
						    strcmp(seen.name, ro->shown_name) != 0) {
							fail_msg("tree_fuzz", "parent or shown name mismatch vs ref");
							break;
						}
						if (cl_tree_find(tree, ro->shown_parent, ro->shown_name, &seen) != 0 ||
						    strcmp(seen.object, ro->id) != 0) {
							fail_msg("tree_fuzz", "cl_tree_find mismatch");
							break;
						}
					} else {
						if (cl_tree_get(tree, ro->id, &seen) != ENOENT) {
							fail_msg("tree_fuzz", "hidden item visible in cl_tree_get");
							break;
						}
					}
				}
				if (cl_tree_count(tree) != ref_vis) {
					fail_msg("tree_fuzz", "cl_tree_count mismatch vs ref");
					break;
				}
			}
			if (test_failures > 5)
				break;
		}
		cl_tree_free(tree);
		if (test_failures > 5)
			break;
	}
	clear_ref_world(&world);
}

/* Tests every cell of cl_order_join across early, stuck, replaces, and sent rules. */
static void
test_order_join_table(void)
{
	struct cl_edit e;
	struct cl_edit l;
	unsigned keep;
	int i;

	/* MAKE + CONTENT (unstuck & early=1) -> MAKE with later version, CL_KEEP_BASE. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MAKE;
	e.parent = xstrdup("p1");
	e.name = xstrdup("n1");
	e.version = xstrdup("v1");
	e.modified = 10;
	l.op = CL_CONTENT;
	l.version = xstrdup("v2");
	l.modified = 20;
	l.early = 1;
	if (cl_order_join(&e, CL_JOIN_SENT, &l, &keep) != 1 ||
	    e.op != CL_MAKE ||
	    strcmp(e.version, "v2") != 0 ||
	    e.modified != 20 ||
	    keep != CL_KEEP_BASE ||
	    e.sent_count != 1U ||
	    strcmp(e.sent[0].parent, "p1") != 0 ||
	    strcmp(e.sent[0].name, "n1") != 0 ||
	    strcmp(e.sent[0].version, "v1") != 0)
		fail_msg("order_join", "MAKE+CONTENT failed");
	free_edit(&e);
	free_edit(&l);

	/* MAKE + MOVE -> MAKE with later parent/name, CL_KEEP_BASE | CL_KEEP_BYTES. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MAKE;
	e.parent = xstrdup("p1");
	e.name = xstrdup("n1");
	e.version = xstrdup("v1");
	l.op = CL_MOVE;
	l.parent = xstrdup("p2");
	l.name = xstrdup("n2");
	l.modified = 30;
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 1 ||
	    e.op != CL_MAKE ||
	    strcmp(e.parent, "p2") != 0 ||
	    strcmp(e.name, "n2") != 0 ||
	    keep != (CL_KEEP_BASE | CL_KEEP_BYTES))
		fail_msg("order_join", "MAKE+MOVE failed");
	free_edit(&e);
	free_edit(&l);

	/* MAKE + REMOVE -> always 0 even when stuck. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MAKE;
	e.parent = xstrdup("p1");
	e.name = xstrdup("n1");
	l.op = CL_REMOVE;
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 0 ||
	    cl_order_join(&e, CL_JOIN_STUCK, &l, &keep) != 0)
		fail_msg("order_join", "MAKE+REMOVE should return 0");
	free_edit(&e);
	free_edit(&l);

	/* CONTENT + CONTENT -> CONTENT, keeps earlier parent/name/replaces/base. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_CONTENT;
	e.parent = xstrdup("p1");
	e.name = xstrdup("n1");
	e.version = xstrdup("v1");
	e.replaces = xstrdup("r1");
	l.op = CL_CONTENT;
	l.version = xstrdup("v2");
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 1 ||
	    e.op != CL_CONTENT ||
	    strcmp(e.replaces, "r1") != 0 ||
	    strcmp(e.version, "v2") != 0 ||
	    keep != CL_KEEP_BASE)
		fail_msg("order_join", "CONTENT+CONTENT failed");
	free_edit(&e);
	free_edit(&l);

	/* CONTENT + MOVE with early=0: 0 if unstuck, 1 if stuck; replaces preserved/updated properly. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_CONTENT;
	e.version = xstrdup("v1");
	l.op = CL_MOVE;
	l.parent = xstrdup("p2");
	l.name = xstrdup("n2");
	l.early = 0;
	if (cl_order_join(&e, 0U, &l, &keep) != 0)
		fail_msg("order_join", "unstuck early=0 should return 0");
	if (cl_order_join(&e, CL_JOIN_STUCK | CL_JOIN_SENT, &l, &keep) != 1 ||
	    e.op != CL_CONTENT ||
	    strcmp(e.parent, "p2") != 0 ||
	    strcmp(e.name, "n2") != 0 ||
	    strcmp(e.version, "v1") != 0 ||
	    keep != (CL_KEEP_BASE | CL_KEEP_BYTES) ||
	    e.sent_count != 1U)
		fail_msg("order_join", "stuck CONTENT+MOVE failed");
	free_edit(&e);
	free_edit(&l);

	/* CONTENT + REMOVE preserves CL_KEEP_BASE and sent history! */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_CONTENT;
	e.version = xstrdup("v1");
	e.replaces = xstrdup("r1");
	l.op = CL_REMOVE;
	l.early = 1;
	/* Unstuck with earlier replaces + REMOVE -> 0; stuck -> 1 and drops earlier replaces, keeps sent. */
	if (cl_order_join(&e, 0U, &l, &keep) != 0)
		fail_msg("order_join", "CONTENT(replaces)+REMOVE unstuck should be 0");
	if (cl_order_join(&e, CL_JOIN_STUCK | CL_JOIN_SENT, &l, &keep) != 1 ||
	    e.op != CL_REMOVE ||
	    e.replaces != NULL ||
	    keep != CL_KEEP_BASE ||
	    e.sent_count != 1U ||
	    strcmp(e.sent[0].version, "v1") != 0)
		fail_msg("order_join", "CONTENT(replaces)+REMOVE stuck failed");
	free_edit(&e);
	free_edit(&l);

	/* MOVE + CONTENT -> CONTENT with earlier parent/name/replaces and later bytes/base (keep=0). */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MOVE;
	e.parent = xstrdup("p1");
	e.name = xstrdup("n1");
	e.replaces = xstrdup("r1");
	l.op = CL_CONTENT;
	l.version = xstrdup("v2");
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 1 ||
	    e.op != CL_CONTENT ||
	    strcmp(e.parent, "p1") != 0 ||
	    strcmp(e.name, "n1") != 0 ||
	    strcmp(e.replaces, "r1") != 0 ||
	    keep != 0U)
		fail_msg("order_join", "MOVE+CONTENT failed");
	free_edit(&e);
	free_edit(&l);

	/* MOVE + MOVE -> A->B->A does not become no-op. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MOVE;
	e.name = xstrdup("B");
	l.op = CL_MOVE;
	l.name = xstrdup("A");
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 1 ||
	    e.op != CL_MOVE ||
	    strcmp(e.name, "A") != 0)
		fail_msg("order_join", "MOVE+MOVE A->B->A failed");
	free_edit(&e);
	free_edit(&l);

	/* MOVE + REMOVE -> REMOVE with keep=0 (later's base). */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_MOVE;
	e.name = xstrdup("B");
	l.op = CL_REMOVE;
	l.early = 1;
	if (cl_order_join(&e, 0U, &l, &keep) != 1 ||
	    e.op != CL_REMOVE ||
	    keep != 0U)
		fail_msg("order_join", "MOVE+REMOVE failed");
	free_edit(&e);
	free_edit(&l);

	/* REMOVE + anything: stuck returns 0 even for REMOVE+REMOVE; unstuck REMOVE+REMOVE returns 1. */
	memset(&e, 0, sizeof(e));
	memset(&l, 0, sizeof(l));
	e.op = CL_REMOVE;
	l.op = CL_REMOVE;
	l.early = 1;
	if (cl_order_join(&e, CL_JOIN_STUCK, &l, &keep) != 0 ||
	    cl_order_join(&e, 0U, &l, &keep) != 1)
		fail_msg("order_join", "REMOVE+REMOVE stuck/unstuck rule failed");
	l.op = CL_CONTENT;
	if (cl_order_join(&e, 0U, &l, &keep) != 0)
		fail_msg("order_join", "REMOVE+CONTENT should be 0");
	free_edit(&e);
	free_edit(&l);

	/* 9 consecutive joins with CL_JOIN_SENT keep newest 8 and never crash. */
	memset(&e, 0, sizeof(e));
	e.op = CL_CONTENT;
	e.version = xstrdup("v0");
	for (i = 1; i <= 9; i++) {
		char vbuf[16];

		memset(&l, 0, sizeof(l));
		snprintf(vbuf, sizeof(vbuf), "v%d", i);
		l.op = CL_CONTENT;
		l.version = xstrdup(vbuf);
		l.early = 1;
		if (cl_order_join(&e, CL_JOIN_SENT | CL_JOIN_STUCK, &l, &keep) != 1)
			fail_msg("order_join", "9th consecutive join failed");
		free_edit(&l);
	}
	if (e.sent_count != CL_SENT_MAX ||
	    strcmp(e.sent[0].version, "v1") != 0 ||
	    strcmp(e.sent[7].version, "v8") != 0)
		fail_msg("order_join", "sent eviction past 8 failed");
	free_edit(&e);
}

/* Tests made_removed_made_again, x->p/p->q/y->p, sent MAKE wait, early, held=2, replaces. */
static void
test_order_waits_and_early(void)
{
	struct cl_tree *tree;
	struct cl_order_view view;
	struct cl_order *order;
	struct cl_item item;
	struct cl_edit ed;
	struct cl_change ch;

	if (cl_tree_new("root", 1ULL, &tree) != 0) {
		fail_msg("order_waits", "tree_new failed");
		return;
	}
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = tree;
	if (cl_order_new(&view, &order) != 0) {
		cl_tree_free(tree);
		fail_msg("order_waits", "order_new failed");
		return;
	}

	/* made_removed_made_again: MAKE(sending,1) -> REMOVE(2) -> MAKE(3, same name). */
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "root";
	ed.name = "foo.txt";
	ed.version = "v1";
	ch.seq = 1ULL;
	ch.object = "new-1";
	ch.edit = &ed;
	ch.size = 10ULL;
	ch.sending = 1;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_REMOVE;
	ch.seq = 2ULL;
	ch.object = "new-1";
	ch.edit = &ed;
	ch.size = 0ULL;
	ch.sending = 0;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "root";
	ed.name = "foo.txt";
	ed.version = "v2";
	ch.seq = 3ULL;
	ch.object = "new-2";
	ch.edit = &ed;
	ch.size = 20ULL;
	(void)cl_order_put(order, &ch);

	if (cl_order_waits(order, 3ULL) != 2ULL)
		fail_msg("order_waits", "MAKE->REMOVE->MAKE did not wait on REMOVE");

	/* x->p (seq 10), p->q (seq 11), y->p (seq 12) => y->p waits on p->q (seq 11). */
	cl_order_clear(order);
	memset(&item, 0, sizeof(item));
	item.parent = "root";
	item.kind = CL_FILE;
	item.name = "p";
	(void)cl_tree_put(tree, "id-p", &item, NULL, 0U, NULL);
	item.name = "x";
	(void)cl_tree_put(tree, "id-x", &item, NULL, 0U, NULL);
	item.name = "y";
	(void)cl_tree_put(tree, "id-y", &item, NULL, 0U, NULL);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MOVE;
	ed.name = "p";
	ch.seq = 10ULL;
	ch.object = "id-x";
	ch.edit = &ed;
	ch.size = 0ULL;
	ch.sending = 0;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);

	ed.name = "q";
	ch.seq = 11ULL;
	ch.object = "id-p";
	(void)cl_order_put(order, &ch);

	ed.name = "p";
	ch.seq = 12ULL;
	ch.object = "id-y";
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 12ULL) != 11ULL)
		fail_msg("order_waits", "x->p, p->q, y->p did not wait on p->q");

	/* held=2 blocker is NOT waited on, held=1 IS waited on. */
	ch.seq = 11ULL;
	ch.object = "id-p";
	ed.name = "q";
	ch.held = 2U;
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 12ULL) != 0ULL)
		fail_msg("order_waits", "held=2 blocker should not be waited on");
	ch.held = 1U;
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 12ULL) != 11ULL)
		fail_msg("order_waits", "held=1 blocker should be waited on");

	/* mkdir d (20), rmdir d (21), mkdir d (22), touch d/f (23). */
	cl_order_clear(order);
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.folder = 1;
	ed.parent = "root";
	ed.name = "d";
	ch.seq = 20ULL;
	ch.object = "new-d1";
	ch.edit = &ed;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_REMOVE;
	ed.folder = 1;
	ch.seq = 21ULL;
	ch.object = "new-d1";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.folder = 1;
	ed.parent = "root";
	ed.name = "d";
	ch.seq = 22ULL;
	ch.object = "new-d2";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.folder = 0;
	ed.parent = "new-d2";
	ed.name = "f";
	ch.seq = 23ULL;
	ch.object = "new-f";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	if (cl_order_waits(order, 22ULL) != 21ULL ||
	    cl_order_waits(order, 23ULL) != 22ULL)
		fail_msg("order_waits", "mkdir/rmdir/mkdir/create chain failed");

	/* MAKE with sent naming (root, "ghost") blocks new MAKE at (root, "ghost"). */
	cl_order_clear(order);
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "root";
	ed.name = "moved";
	ed.sent[0].parent = "root";
	ed.sent[0].name = "ghost";
	ed.sent[0].version = "v1";
	ed.sent_count = 1U;
	ch.seq = 30ULL;
	ch.object = "new-m1";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "root";
	ed.name = "ghost";
	ch.seq = 31ULL;
	ch.object = "new-m2";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 31ULL) != 30ULL)
		fail_msg("order_waits", "sent on earlier MAKE did not block");

	/* cl_order_early: MAKE tmp (40), sending MAKE D (41) + REMOVE D (42), MOVE tmp -> D => early 0. */
	cl_order_clear(order);
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "root";
	ed.name = "tmp";
	ch.seq = 40ULL;
	ch.object = "new-tmp";
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	ed.name = "D";
	ch.seq = 41ULL;
	ch.object = "new-D";
	ch.sending = 1;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_REMOVE;
	ch.seq = 42ULL;
	ch.object = "new-D";
	ch.sending = 0;
	ch.edit = &ed;
	(void)cl_order_put(order, &ch);

	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MOVE;
	ed.name = "D";
	if (cl_order_early(order, "new-tmp", &ed) != 0)
		fail_msg("order_waits", "early should be 0 when REMOVE D happened after MAKE tmp");

	/* replaces targeting MAKE-only object: waits on MAKE even when held=2. */
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MOVE;
	ed.replaces = "new-D";
	ch.seq = 43ULL;
	ch.object = "new-tmp";
	ch.edit = &ed;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);
	if (cl_order_waits(order, 43ULL) != 41ULL)
		fail_msg("order_waits", "replaces did not wait on target MAKE");

	/* cl_order_taken flags when another object replaces id, and clears once dropped. */
	(void)cl_order_became(order, "new-D", "real-D");
	if (cl_order_taken(order, "real-D", "new-D") != 1)
		fail_msg("order_waits", "taken failed to flag active replacer");
	cl_order_drop(order, 43ULL);
	if (cl_order_taken(order, "real-D", "new-D") != 0)
		fail_msg("order_waits", "taken falsely flagged self");
	if (cl_order_taken(order, "real-D", "new-other") != 1)
		fail_msg("order_waits", "taken failed to flag other object");
	/* Re-adds seq 43 to verify cl_order_replaced on became id. */
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MOVE;
	ed.replaces = "new-D";
	ch.seq = 43ULL;
	ch.object = "new-tmp";
	ch.edit = &ed;
	ch.held = 0U;
	(void)cl_order_put(order, &ch);
	if (cl_order_replaced(order, "real-D") != 43ULL)
		fail_msg("order_waits", "cl_order_replaced mismatch");

	cl_order_free(order);
	cl_tree_free(tree);
}

/* Simulates parallel 3-wide queue dispatch on a conflict-checking fake service. */
static void
test_order_queue_simulation(
	uint64_t *rng)
{
	struct svc_slot {
		int active;
		int folder;
		char id[32];
		char parent[32];
		char name[32];
	};
	struct q_op {
		int done;
		uint64_t seq;
		char obj[32];
		struct cl_edit edit;
		unsigned held;
	};
	struct cl_tree *tree;
	struct cl_order_view view;
	struct cl_order *order;
	struct svc_slot svc[64];
	struct q_op ops[64];
	size_t svc_n;
	size_t op_n;
	size_t round;
	size_t i;
	size_t j;
	size_t id_seq;

	if (cl_tree_new("root", 1ULL, &tree) != 0) {
		fail_msg("order_sim", "tree_new failed");
		return;
	}
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = tree;
	if (cl_order_new(&view, &order) != 0) {
		cl_tree_free(tree);
		fail_msg("order_sim", "order_new failed");
		return;
	}

	/* Seeds initial service items and builds swap / temp-replace / folder-remove ops. */
	memset(svc, 0, sizeof(svc));
	memset(ops, 0, sizeof(ops));
	svc_n = 0U;
	op_n = 0U;
	id_seq = 1U;

	for (i = 0U; i < 4U; i++) {
		struct cl_item it;

		svc[svc_n].active = 1;
		svc[svc_n].folder = (i == 3U) ? 1 : 0;
		snprintf(svc[svc_n].id, sizeof(svc[svc_n].id), "svc-%zu", i);
		snprintf(svc[svc_n].parent, sizeof(svc[svc_n].parent), "root");
		snprintf(svc[svc_n].name, sizeof(svc[svc_n].name), "n%zu", i);
		memset(&it, 0, sizeof(it));
		it.parent = svc[svc_n].parent;
		it.name = svc[svc_n].name;
		it.kind = svc[svc_n].folder ? CL_FOLDER : CL_FILE;
		(void)cl_tree_put(tree, svc[svc_n].id, &it, NULL, 0U, NULL);
		svc_n++;
	}

	/* Swap n0 <-> n1 via temp, plus folder n3 child create + remove + rmdir + recreate n3. */
	ops[op_n].seq = 1ULL;
	snprintf(ops[op_n].obj, 32U, "svc-0");
	ops[op_n].edit.op = CL_MOVE;
	ops[op_n].edit.name = xstrdup("tmp");
	op_n++;

	ops[op_n].seq = 2ULL;
	snprintf(ops[op_n].obj, 32U, "svc-1");
	ops[op_n].edit.op = CL_MOVE;
	ops[op_n].edit.name = xstrdup("n0");
	op_n++;

	ops[op_n].seq = 3ULL;
	snprintf(ops[op_n].obj, 32U, "svc-0");
	ops[op_n].edit.op = CL_MOVE;
	ops[op_n].edit.name = xstrdup("n1");
	op_n++;

	ops[op_n].seq = 4ULL;
	snprintf(ops[op_n].obj, 32U, "new-child");
	ops[op_n].edit.op = CL_MAKE;
	ops[op_n].edit.parent = xstrdup("svc-3");
	ops[op_n].edit.name = xstrdup("inside");
	op_n++;

	ops[op_n].seq = 5ULL;
	snprintf(ops[op_n].obj, 32U, "new-child");
	ops[op_n].edit.op = CL_REMOVE;
	op_n++;

	ops[op_n].seq = 6ULL;
	snprintf(ops[op_n].obj, 32U, "svc-3");
	ops[op_n].edit.op = CL_REMOVE;
	ops[op_n].edit.folder = 1;
	op_n++;

	ops[op_n].seq = 7ULL;
	snprintf(ops[op_n].obj, 32U, "new-n3");
	ops[op_n].edit.op = CL_MAKE;
	ops[op_n].edit.folder = 1;
	ops[op_n].edit.parent = xstrdup("root");
	ops[op_n].edit.name = xstrdup("n3");
	op_n++;

	for (i = 0U; i < op_n; i++) {
		struct cl_change ch;

		ch.seq = ops[i].seq;
		ch.object = ops[i].obj;
		ch.edit = &ops[i].edit;
		ch.size = 0ULL;
		ch.sending = 0;
		ch.held = ops[i].held;
		(void)cl_order_put(order, &ch);
	}

	/* Dispatches up to 3 ready changes per round, verifying zero service refusals. */
	for (round = 0U; round < 20U; round++) {
		size_t batch[3];
		size_t bcount;

		bcount = 0U;
		for (i = 0U; i < op_n && bcount < 3U; i++) {
			int same_obj_pending;
			uint64_t w;

			if (ops[i].done != 0)
				continue;
			same_obj_pending = 0;
			for (j = 0U; j < i; j++) {
				if (ops[j].done == 0 && strcmp(ops[j].obj, ops[i].obj) == 0)
					same_obj_pending = 1;
			}
			if (same_obj_pending != 0)
				continue;
			w = cl_order_waits(order, ops[i].seq);
			if (w == 0ULL)
				batch[bcount++] = i;
		}
		if (bcount == 0U)
			break;

		/* Executes the batch against the strict fake service (randomly ordered). */
		if (bcount > 1U && (rng_next(rng) % 2U) == 0U) {
			size_t tmp;

			tmp = batch[0];
			batch[0] = batch[bcount - 1U];
			batch[bcount - 1U] = tmp;
		}

		for (j = 0U; j < bcount; j++) {
			struct q_op *op;
			struct cl_item it;

			op = &ops[batch[j]];
			if (op->edit.op == CL_MAKE) {
				size_t k;
				const char *p_res;
				char real_id[32];
				char old_id[32];

				snprintf(old_id, sizeof(old_id), "%s", op->obj);
				p_res = op->edit.parent;
				for (k = 0U; k < svc_n; k++) {
					if (svc[k].active != 0 &&
					    strcmp(svc[k].parent, p_res) == 0 &&
					    cl_name_same_folded(svc[k].name, op->edit.name) != 0)
						fail_msg("order_sim", "service refused duplicate name on MAKE");
				}
				snprintf(real_id, sizeof(real_id), "real-%zu", id_seq++);
				svc[svc_n].active = 1;
				svc[svc_n].folder = op->edit.folder;
				snprintf(svc[svc_n].id, 32U, "%s", real_id);
				snprintf(svc[svc_n].parent, 32U, "%s", p_res);
				snprintf(svc[svc_n].name, 32U, "%s", op->edit.name);
				memset(&it, 0, sizeof(it));
				it.parent = svc[svc_n].parent;
				it.name = svc[svc_n].name;
				it.kind = svc[svc_n].folder ? CL_FOLDER : CL_FILE;
				(void)cl_tree_became(tree, old_id, real_id);
				(void)cl_order_became(order, old_id, real_id);
				(void)cl_tree_put(tree, real_id, &it, NULL, 0U, NULL);
				for (k = 0U; k < op_n; k++) {
					if (strcmp(ops[k].obj, old_id) == 0)
						snprintf(ops[k].obj, 32U, "%s", real_id);
				}
				svc_n++;
			} else if (op->edit.op == CL_MOVE) {
				size_t k;
				int me;

				me = -1;
				for (k = 0U; k < svc_n; k++) {
					if (svc[k].active != 0 && strcmp(svc[k].id, op->obj) == 0)
						me = (int)k;
				}
				if (me < 0) {
					fail_msg("order_sim", "MOVE target missing");
				} else {
					const char *np;
					const char *nn;

					np = op->edit.parent != NULL ? op->edit.parent : svc[me].parent;
					nn = op->edit.name != NULL ? op->edit.name : svc[me].name;
					for (k = 0U; k < svc_n; k++) {
						if ((int)k != me && svc[k].active != 0 &&
						    strcmp(svc[k].parent, np) == 0 &&
						    cl_name_same_folded(svc[k].name, nn) != 0)
							fail_msg("order_sim", "service refused duplicate name on MOVE");
					}
					snprintf(svc[me].parent, 32U, "%s", np);
					snprintf(svc[me].name, 32U, "%s", nn);
					memset(&it, 0, sizeof(it));
					it.parent = svc[me].parent;
					it.name = svc[me].name;
					it.kind = svc[me].folder ? CL_FOLDER : CL_FILE;
					(void)cl_tree_put(tree, svc[me].id, &it, NULL, 0U, NULL);
				}
			} else if (op->edit.op == CL_REMOVE) {
				size_t k;
				int me;

				me = -1;
				for (k = 0U; k < svc_n; k++) {
					if (svc[k].active != 0 && strcmp(svc[k].id, op->obj) == 0)
						me = (int)k;
				}
				if (me >= 0) {
					if (svc[me].folder != 0) {
						for (k = 0U; k < svc_n; k++) {
							if (svc[k].active != 0 && strcmp(svc[k].parent, svc[me].id) == 0)
								fail_msg("order_sim", "service refused non-empty rmdir");
						}
					}
					svc[me].active = 0;
					(void)cl_tree_put(tree, svc[me].id, NULL, NULL, 0U, NULL);
				}
			}
			op->done = 1;
			cl_order_drop(order, op->seq);
		}
	}

	for (i = 0U; i < op_n; i++) {
		if (ops[i].done == 0)
			fail_msg("order_sim", "not all operations completed");
		free_edit(&ops[i].edit);
	}
	cl_order_free(order);
	cl_tree_free(tree);
}

/* Measures 300,000-item tree build/put speed and 100,000-change waits speed. */
static void
test_performance(void)
{
	struct cl_tree *tree;
	struct cl_order_view view;
	struct cl_order *order;
	struct cl_item it;
	struct cl_edit ed;
	struct cl_change ch;
	double t0;
	double t1;
	double build_ms;
	double put_ms;
	double waits_sec;
	size_t i;
	char id[32];
	char name[32];

	if (cl_tree_new("root", 1ULL, &tree) != 0) {
		fail_msg("perf", "tree_new failed");
		return;
	}

	/* Adds a 50,000-item folder and 250,000 more items across sub-folders. */
	memset(&it, 0, sizeof(it));
	it.parent = "root";
	it.name = "big";
	it.kind = CL_FOLDER;
	(void)cl_tree_put(tree, "big-dir", &it, NULL, 0U, NULL);
	for (i = 0U; i < 25U; i++) {
		snprintf(id, sizeof(id), "sub-%zu", i);
		snprintf(name, sizeof(name), "sub-%zu", i);
		it.parent = "root";
		it.name = name;
		(void)cl_tree_put(tree, id, &it, NULL, 0U, NULL);
	}

	t0 = monotonic_sec();
	it.kind = CL_FILE;
	for (i = 0U; i < TEST_PERF_ITEMS; i++) {
		char pbuf[32];

		snprintf(id, sizeof(id), "it-%zu", i);
		snprintf(name, sizeof(name), "f-%zu.bin", i);
		if (i < TEST_PERF_BIG_FOLDER)
			snprintf(pbuf, sizeof(pbuf), "big-dir");
		else
			snprintf(pbuf, sizeof(pbuf), "sub-%zu", i % 25U);
		it.parent = pbuf;
		it.name = name;
		it.size = (uint64_t)i;
		if (cl_tree_put(tree, id, &it, NULL, 0U, NULL) != 0) {
			fail_msg("perf", "300k put failed");
			cl_tree_free(tree);
			return;
		}
	}
	t1 = monotonic_sec();
	build_ms = (t1 - t0) * 1000.0;

	/* Measures single put latency after 300,000 items are loaded. */
	t0 = monotonic_sec();
	it.parent = "sub-0";
	it.name = "single-probe.bin";
	it.size = 999ULL;
	(void)cl_tree_put(tree, "it-probe", &it, NULL, 0U, NULL);
	t1 = monotonic_sec();
	put_ms = (t1 - t0) * 1000.0;
	printf("cloud-tree: 300k build=%.1f ms, 1 put=%.4f ms (count=%zu)\n",
	       build_ms,
	       put_ms,
	       cl_tree_count(tree));

	/* Adds 100,000 changes (creates in one folder) and measures 100,000 waits calls. */
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = tree;
	if (cl_order_new(&view, &order) != 0) {
		cl_tree_free(tree);
		fail_msg("perf", "order_new failed");
		return;
	}
	memset(&ed, 0, sizeof(ed));
	ed.op = CL_MAKE;
	ed.parent = "big-dir";
	for (i = 0U; i < TEST_PERF_CHANGES; i++) {
		snprintf(id, sizeof(id), "new-p-%zu", i);
		snprintf(name, sizeof(name), "c-%zu.txt", i);
		ed.name = name;
		ch.seq = (uint64_t)i + 1ULL;
		ch.object = id;
		ch.edit = &ed;
		ch.size = 10ULL;
		ch.sending = 0;
		ch.held = 0U;
		if (cl_order_put(order, &ch) != 0) {
			fail_msg("perf", "100k order_put failed");
			cl_order_free(order);
			cl_tree_free(tree);
			return;
		}
	}

	t0 = monotonic_sec();
	for (i = 0U; i < TEST_PERF_CHANGES; i++) {
		if (cl_order_waits(order, (uint64_t)i + 1ULL) != 0ULL)
			fail_msg("perf", "unexpected wait in unique 100k creates");
	}
	t1 = monotonic_sec();
	waits_sec = t1 - t0;
	printf("cloud-tree: 100k waits=%.4f s\n", waits_sec);
	if (waits_sec > 1.0)
		fail_msg("perf", "100k waits exceeded 1 second");

	cl_order_free(order);
	cl_tree_free(tree);
}
