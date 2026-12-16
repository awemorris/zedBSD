/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the identity table and the inode slot table of the overlay filesystem
 * on the host with several threads.
 *
 * The kernel source src/kern/fs/overlayfs.c is included (the file named by
 * OVERLAY_SOURCE, src/kern/fs/overlayfs.c by default), so overlay_lookup and
 * overlay_make_inode run as they are built.  What they call outside the file
 * is a small model of the VFS inode cache whose operations are serialized by
 * one host mutex; the driver's own table lock is a real host mutex, every
 * other kernel mutex does nothing.  The lower layer is a fake directory of
 * regular files named f0, f1, ...
 *
 * Deterministic cases (hooks of the model run another lookup, or a reclaim,
 * at the one moment that matters):
 *
 *   D1  a lookup of a new path allocates its inode; inside the allocation the
 *       same path is looked up again and finishes first.  Both lookups return
 *       the same inode, the mount has one inode for the path, and the
 *       identity is counted once.
 *   D2  a lookup finds the identity of a cached inode, the inode leaves the
 *       cache, and its reclaim runs before the lookup has published its own
 *       inode.  The inode the lookup returns still has an active identity
 *       with its number and path.
 *   D3  a path looked up twice and released leaves nothing behind once the
 *       cache is evicted.
 *
 * Probabilistic cases (three threads and the main thread):
 *
 *   P1  every round the three threads look up one new path together and hold
 *       the result: all get the same inode.
 *   P2  every round they look up three different new paths: no two get the
 *       same inode and each inode has the path that was asked for.
 *   P3  each thread looks up and releases its own paths 20000 times while the
 *       main thread evicts the cache, yielding between taking an inode out of
 *       the cache and destroying it.
 *
 * After P1 to P3 every live inode of the mount has an active identity with
 * its number and path, no two share a number or an identity, the identities
 * in use are exactly those of the live inodes, and after the cache is
 * evicted only the root's identity is left.
 *
 * tests/overlayfs-identity-smp-host-test.sh builds and runs this with gcc and
 * clang.  It prints "FAIL ..." for each check that does not hold and ends
 * with "overlayfs-identity-smp-host-test: PASS" (exit 0) or ": FAIL" (exit 1).
 */

#ifndef OVERLAY_SOURCE
#define OVERLAY_SOURCE "src/kern/fs/overlayfs.c"
#endif
#include <pthread.h>
#include <sched.h>
#include OVERLAY_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODEL_CACHE_MAX 16384U
#define NAMES 8000U
#define THREADS 3U
#define ROUNDS 300U
#define CHURN_LOOKUPS 20000U
#define CHURN_NAMES 4U
#define EVICT_YIELDS 50
#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("FAIL %s:%d: ", __func__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			failures++; \
		} \
	} while (0)

#define RESERVED ((struct inode *)1)

static pthread_mutex_t model_lock = PTHREAD_MUTEX_INITIALIZER;
#ifdef OVERLAY_HAS_TABLE_LOCK
static pthread_mutex_t table_host_lock = PTHREAD_MUTEX_INITIALIZER;
#endif
static struct inode *model_cache[MODEL_CACHE_MAX];
static unsigned failures;
static void (*get_hook)(void);
static void (*alloc_hook)(void);

/* ---- kernel primitives the overlay calls ---- */
void *kern_calloc(size_t n, size_t s) { return calloc(n, s); }
void *kern_malloc(size_t s) { return malloc(s); }
void kern_free(void *p) { free(p); }
int mutex_init(struct mutex *m, enum lock_rank r, const char *n) { (void)m; (void)r; (void)n; return 0; }
int mutex_owned(struct mutex *m) { (void)m; return 1; }

void
mutex_lock(struct mutex *m)
{
#ifdef OVERLAY_HAS_TABLE_LOCK
	if (m == &overlay_table_lock)
		pthread_mutex_lock(&table_host_lock);
#else
	(void)m;
#endif
}

void
mutex_unlock(struct mutex *m)
{
#ifdef OVERLAY_HAS_TABLE_LOCK
	if (m == &overlay_table_lock)
		pthread_mutex_unlock(&table_host_lock);
#else
	(void)m;
#endif
}

void inode_ref(struct inode *i) { if (i != NULL) refcount_get(&i->i_refs); }

static void
model_destroy(struct inode *inode)
{
	if (inode->i_mount != NULL && inode->i_mount->m_type == &overlay_filesystem_type) {
		overlay_reclaim(inode);
		overlay_free_inode(inode);
	} else {
		free(inode);
	}
}

static int evict_yields;

/* The eviction of src/kern/vfs/inode.c: an unreferenced inode of the type. */
static int
model_evict(const struct filesystem_type *type)
{
	unsigned i;
	struct inode *inode;
	int k;

	pthread_mutex_lock(&model_lock);
	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		inode = model_cache[i];
		if (inode == NULL || inode == RESERVED || inode->i_mount == NULL ||
		    inode->i_mount->m_type != type)
			continue;
		if (refcount_load(&inode->i_refs) != 1)
			continue;
		if (inode->i_flags & (INODE_DIRTY | INODE_ROOT | INODE_DEAD))
			continue;
		model_cache[i] = NULL;
		(void)refcount_put(&inode->i_refs);
		pthread_mutex_unlock(&model_lock);
		for (k = 0; k < evict_yields; k++)
			sched_yield();
		model_destroy(inode);
		return 1;
	}
	pthread_mutex_unlock(&model_lock);
	return 0;
}

int
inode_alloc(struct mount *mountp, struct inode **result)
{
	struct inode *inode;
	unsigned i, slot;
	int error;
	void (*hook)(void);

	pthread_mutex_lock(&model_lock);
	for (slot = 0; slot < MODEL_CACHE_MAX; slot++)
		if (model_cache[slot] == NULL)
			break;
	if (slot == MODEL_CACHE_MAX) {
		pthread_mutex_unlock(&model_lock);
		return ENFILE;
	}
	model_cache[slot] = RESERVED;
	hook = alloc_hook;
	alloc_hook = NULL;
	pthread_mutex_unlock(&model_lock);
	if (hook != NULL)
		hook();
	inode = NULL;
	error = ENOMEM;
	for (i = 0; i <= 4U; i++) {
		error = mountp->m_type->alloc_inode(mountp, &inode);
		if (error == 0)
			break;
		if (i == 4U || !model_evict(mountp->m_type)) {
			pthread_mutex_lock(&model_lock);
			model_cache[slot] = NULL;
			pthread_mutex_unlock(&model_lock);
			return error;
		}
	}
	refcount_init(&inode->i_refs, 2U);
	inode->i_mount = mountp;
	pthread_mutex_lock(&model_lock);
	model_cache[slot] = inode;
	pthread_mutex_unlock(&model_lock);
	*result = inode;
	return 0;
}

void
inode_set_number(struct inode *inode, ino_t ino)
{
	pthread_mutex_lock(&model_lock);
	inode->i_ino = ino;
	pthread_mutex_unlock(&model_lock);
}

int
inode_get(struct mount *mountp, ino_t ino, struct inode **result)
{
	unsigned i;
	void (*hook)(void);

	pthread_mutex_lock(&model_lock);
	hook = get_hook;
	get_hook = NULL;
	pthread_mutex_unlock(&model_lock);
	if (hook != NULL) {
		/* The hook takes the answer away: the inode leaves the cache first. */
		hook();
		return ENOENT;
	}
	pthread_mutex_lock(&model_lock);
	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		struct inode *inode = model_cache[i];

		if (inode != NULL && inode != RESERVED && inode->i_mount == mountp &&
		    inode->i_ino == ino && !(inode->i_flags & INODE_DEAD)) {
			inode_ref(inode);
			*result = inode;
			pthread_mutex_unlock(&model_lock);
			return 0;
		}
	}
	pthread_mutex_unlock(&model_lock);
	return ENOENT;
}

/* The exported eviction: refuses an inode that is referenced or dirty. */
void
inode_free(struct inode *inode)
{
	unsigned i;

	if (inode == NULL || refcount_load(&inode->i_refs) != 1 || (inode->i_flags & INODE_DIRTY))
		return;
	pthread_mutex_lock(&model_lock);
	if (refcount_load(&inode->i_refs) != 1) {
		pthread_mutex_unlock(&model_lock);
		return;
	}
	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		if (model_cache[i] == inode) {
			model_cache[i] = NULL;
			(void)refcount_put(&inode->i_refs);
			pthread_mutex_unlock(&model_lock);
			model_destroy(inode);
			return;
		}
	}
	pthread_mutex_unlock(&model_lock);
}

void
inode_release(struct inode *inode)
{
	unsigned remaining;

	if (inode == NULL)
		return;
	remaining = refcount_put_not_last(&inode->i_refs);
	if (remaining == 1 && (inode->i_flags & INODE_DEAD) && !(inode->i_flags & (INODE_DIRTY | INODE_ROOT)))
		inode_free(inode);
}

void path_init(struct path *p) { p->p_mount = NULL; p->p_inode = NULL; }
void path_set(struct path *p, struct mount *m, struct inode *i) { p->p_mount = m; p->p_inode = i; inode_ref(i); }
void path_release(struct path *p) { if (p->p_inode != NULL) inode_release(p->p_inode); path_init(p); }

/* ---- the real layers: a lower directory of many regular files ---- */
static struct mount real_mount;
static struct inode lower_root_inode, upper_root_inode;
static struct inode *lower_children[NAMES];

int
inode_lookup(struct inode *directory, const struct componentname *name, struct inode **result)
{
	unsigned n;
	char text[NAME_MAX + 1U];

	if (directory != &lower_root_inode)
		return ENOENT;
	memcpy(text, name->cn_nameptr, name->cn_namelen);
	text[name->cn_namelen] = '\0';
	if (sscanf(text, "f%u", &n) != 1 || n >= NAMES)
		return ENOENT;
	inode_ref(lower_children[n]);
	*result = lower_children[n];
	return 0;
}

/* What the lookup path must never reach is in overlayfs-identity-evict-host-stubs.c. */

/* ---- one overlay mount with its root ---- */
struct world {
	struct mount ovl;
	struct overlay_mount_state *state;
	struct inode *root;
};

static struct world W;

static int
lookup_name(struct world *w, unsigned n, struct inode **out)
{
	char text[16];
	struct componentname c;

	snprintf(text, sizeof(text), "f%u", n);
	c.cn_nameptr = text;
	c.cn_namelen = strlen(text);
	c.cn_flags = COMPONENT_LAST;
	return overlay_lookup(w->root, &c, out);
}

static unsigned
identities_used(const struct world *w)
{
	unsigned i, used = 0;

	for (i = 0; i < OVERLAY_IDENTITY_MAX; i++)
		if (w->state->identities[i].state != OVERLAY_ID_FREE)
			used++;
	return used;
}

static unsigned
live_inodes(const struct world *w)
{
	unsigned k, live = 0;

	for (k = 0; k < OVERLAY_INODE_MAX; k++)
		if (overlay_inodes[k].used && overlay_inodes[k].inode.i_mount == &w->ovl)
			live++;
	return live;
}

static void
world_new(struct world *w)
{
	struct path upper, lower;
	int error;

	memset(w, 0, sizeof(*w));
	if (overlay_inodes_prepare() != 0)
		abort();
	w->state = calloc(1, sizeof(*w->state));
	w->ovl.m_type = &overlay_filesystem_type;
	w->ovl.m_data = w->state;
	w->state->owner = &w->ovl;
	w->state->next_ino = 2;
	w->state->identities[0].state = OVERLAY_ID_ACTIVE;
	w->state->identities[0].ino = 1;
	path_init(&upper);
	path_init(&lower);
	upper.p_mount = lower.p_mount = &real_mount;
	upper.p_inode = &upper_root_inode;
	lower.p_inode = &lower_root_inode;
	error = overlay_make_inode(&w->ovl, "", &upper, &lower, &w->root);
	if (error != 0)
		abort();
	w->root->i_flags |= INODE_ROOT;
}

/* Gives every inode of the mount back, whatever its references, and the mount. */
static void
world_drop(struct world *w)
{
	unsigned i;
	struct inode *inode;

	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		inode = model_cache[i];
		if (inode == NULL || inode == RESERVED || inode->i_mount != &w->ovl)
			continue;
		inode->i_flags &= ~(INODE_ROOT | INODE_DIRTY);
		refcount_init(&inode->i_refs, 1U);
		model_cache[i] = NULL;
		model_destroy(inode);
	}
	free(w->state);
}

/* Takes every unreferenced inode of the mount out of the cache. */
static void
evict_all(void)
{
	while (model_evict(&overlay_filesystem_type))
		;
}

/* The state every case must leave: consistent identities, nothing leaked. */
static void
check_tables(const struct world *w, const char *label)
{
	unsigned k, j, dup_ino = 0, dup_identity = 0, mismatch = 0, live;
	const struct overlay_identity *id;

	for (k = 0; k < OVERLAY_INODE_MAX; k++) {
		const struct overlay_inode_slot *s = &overlay_inodes[k];

		if (!s->used || s->inode.i_mount != &w->ovl || s->inode.i_data == NULL)
			continue;
		id = &w->state->identities[s->info.identity_index];
		if (id->state != OVERLAY_ID_ACTIVE || id->ino != s->inode.i_ino ||
		    strcmp(id->path, s->info.path) != 0)
			mismatch++;
		for (j = k + 1U; j < OVERLAY_INODE_MAX; j++) {
			const struct overlay_inode_slot *u = &overlay_inodes[j];

			if (!u->used || u->inode.i_mount != &w->ovl || u->inode.i_data == NULL)
				continue;
			if (u->inode.i_ino == s->inode.i_ino)
				dup_ino++;
			if (u->info.identity_index == s->info.identity_index)
				dup_identity++;
		}
	}
	CHECK(mismatch == 0, "%s: %u live inodes do not match their identity (state, number or path)",
	    label, mismatch);
	CHECK(dup_ino == 0, "%s: %u pairs of live inodes share a number", label, dup_ino);
	CHECK(dup_identity == 0, "%s: %u pairs of live inodes share an identity", label, dup_identity);
	live = live_inodes(w);
	CHECK(identities_used(w) == live, "%s: %u identities in use for %u live inodes",
	    label, identities_used(w), live);
}

static void
check_drained(const struct world *w, const char *label)
{
	evict_all();
	CHECK(live_inodes(w) == 1U, "%s: %u live inodes after the cache was evicted (only the root expected)",
	    label, live_inodes(w));
	CHECK(identities_used(w) == 1U, "%s: %u identities in use after the cache was evicted (only the root expected)",
	    label, identities_used(w));
}

/* ---- D1 ---- */
static struct inode *nested_result;
static int nested_error;

static void
nested_lookup(void)
{
	nested_error = lookup_name(&W, 7, &nested_result);
}

static void
test_d1(void)
{
	struct inode *outer = NULL;
	int error;

	world_new(&W);
	nested_result = NULL;
	alloc_hook = nested_lookup;
	error = lookup_name(&W, 7, &outer);
	CHECK(error == 0 && nested_error == 0, "D1: lookups failed (outer %d, nested %d)", error, nested_error);
	if (error == 0 && nested_error == 0) {
		CHECK(outer == nested_result, "D1: the two lookups of one path returned different inodes");
		CHECK(live_inodes(&W) == 2U, "D1: %u live inodes for one path and the root (2 expected)",
		    live_inodes(&W));
#ifdef OVERLAY_HAS_USERS
		CHECK(W.state->identities[overlay_info(outer)->identity_index].users == 1U,
		    "D1: the identity is counted %u times (1 expected)",
		    W.state->identities[overlay_info(outer)->identity_index].users);
#endif
		check_tables(&W, "D1");
		inode_release(outer);
		inode_release(nested_result);
		check_drained(&W, "D1");
	}
	alloc_hook = NULL;
	world_drop(&W);
}

/* ---- D2 ---- */
static struct inode *victim;

static void
take_victim_out(void)
{
	unsigned i;

	pthread_mutex_lock(&model_lock);
	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		if (model_cache[i] == victim) {
			model_cache[i] = NULL;
			(void)refcount_put(&victim->i_refs);
			break;
		}
	}
	pthread_mutex_unlock(&model_lock);
}

static void
reclaim_victim(void)
{
	model_destroy(victim);
}

static void
test_d2(void)
{
	struct inode *first = NULL, *second = NULL;
	const struct overlay_identity *id;
	int error;

	world_new(&W);
	error = lookup_name(&W, 11, &first);
	if (error != 0)
		abort();
	victim = first;
	inode_release(first);
	get_hook = take_victim_out;
	alloc_hook = reclaim_victim;
	error = lookup_name(&W, 11, &second);
	CHECK(error == 0, "D2: the lookup failed with errno %d", error);
	if (error == 0) {
		id = &W.state->identities[overlay_info(second)->identity_index];
		CHECK(id->state == OVERLAY_ID_ACTIVE, "D2: the identity of the returned inode is not active (state %d)",
		    (int)id->state);
		CHECK(id->ino == second->i_ino, "D2: the identity has number %lu, the inode %lu",
		    (unsigned long)id->ino, (unsigned long)second->i_ino);
		CHECK(strcmp(id->path, "f11") == 0, "D2: the identity has path \"%s\", not \"f11\"", id->path);
#ifdef OVERLAY_HAS_USERS
		CHECK(id->users == 1U, "D2: the identity is counted %u times (1 expected)", id->users);
#endif
		check_tables(&W, "D2");
		inode_release(second);
		check_drained(&W, "D2");
	}
	get_hook = NULL;
	alloc_hook = NULL;
	world_drop(&W);
}

/* ---- D3 ---- */
static void
test_d3(void)
{
	struct inode *child;
	unsigned round, n;
	int error;

	world_new(&W);
	for (round = 0; round < 2U; round++) {
		for (n = 20; n < 24U; n++) {
			error = lookup_name(&W, n, &child);
			if (error != 0)
				abort();
			inode_release(child);
		}
	}
	check_tables(&W, "D3");
	check_drained(&W, "D3");
	world_drop(&W);
}

/* ---- P1 and P2: the threads look up together, round by round ---- */
static pthread_barrier_t round_barrier;
static struct inode *got[THREADS];
static int got_error[THREADS];
static int same_path;

static void *
round_worker(void *arg)
{
	unsigned t = (unsigned)(uintptr_t)arg, r;

	for (r = 0; r < ROUNDS; r++) {
		pthread_barrier_wait(&round_barrier);
		got_error[t] = lookup_name(&W, same_path ? r : r * THREADS + t, &got[t]);
		pthread_barrier_wait(&round_barrier);
		pthread_barrier_wait(&round_barrier);
		if (got_error[t] == 0)
			inode_release(got[t]);
	}
	return NULL;
}

static void
test_rounds(int same, const char *label)
{
	pthread_t thread[THREADS];
	unsigned t, r, a, b, errors = 0, split = 0, shared = 0, wrong_path = 0;
	char text[16];

	same_path = same;
	world_new(&W);
	pthread_barrier_init(&round_barrier, NULL, THREADS + 1U);
	for (t = 0; t < THREADS; t++)
		pthread_create(&thread[t], NULL, round_worker, (void *)(uintptr_t)t);
	for (r = 0; r < ROUNDS; r++) {
		pthread_barrier_wait(&round_barrier);
		pthread_barrier_wait(&round_barrier);
		for (t = 0; t < THREADS; t++) {
			if (got_error[t] != 0) {
				errors++;
				continue;
			}
			snprintf(text, sizeof(text), "f%u", same ? r : r * THREADS + t);
			if (overlay_info(got[t]) == NULL || strcmp(overlay_info(got[t])->path, text) != 0)
				wrong_path++;
		}
		for (a = 0; a < THREADS; a++) {
			for (b = a + 1U; b < THREADS; b++) {
				if (got_error[a] != 0 || got_error[b] != 0)
					continue;
				if (same && got[a] != got[b])
					split++;
				if (!same && got[a] == got[b])
					shared++;
			}
		}
		pthread_barrier_wait(&round_barrier);
	}
	for (t = 0; t < THREADS; t++)
		pthread_join(thread[t], NULL);
	pthread_barrier_destroy(&round_barrier);
	CHECK(errors == 0, "%s: %u lookups failed", label, errors);
	CHECK(wrong_path == 0, "%s: %u lookups returned an inode of another path", label, wrong_path);
	CHECK(split == 0, "%s: %u pairs of lookups of one path returned different inodes", label, split);
	CHECK(shared == 0, "%s: %u pairs of lookups of different paths returned the same inode", label, shared);
	check_tables(&W, label);
	check_drained(&W, label);
	world_drop(&W);
}

/* ---- P3: lookups and releases against the eviction ---- */
static volatile unsigned churn_done;
static volatile unsigned churn_errors;

static void *
churn_worker(void *arg)
{
	unsigned t = (unsigned)(uintptr_t)arg, i;
	unsigned seed = t * 7919U + 1U;
	struct inode *child;

	for (i = 0; i < CHURN_LOOKUPS; i++) {
		seed = seed * 1103515245U + 12345U;
		if (lookup_name(&W, (seed >> 8) % CHURN_NAMES * THREADS + t, &child) == 0)
			inode_release(child);
		else
			__atomic_fetch_add(&churn_errors, 1U, __ATOMIC_RELAXED);
	}
	__atomic_fetch_add(&churn_done, 1U, __ATOMIC_RELEASE);
	return NULL;
}

static void
test_churn(void)
{
	pthread_t thread[THREADS];
	unsigned t;

	world_new(&W);
	churn_done = 0;
	churn_errors = 0;
	evict_yields = EVICT_YIELDS;
	for (t = 0; t < THREADS; t++)
		pthread_create(&thread[t], NULL, churn_worker, (void *)(uintptr_t)t);
	while (__atomic_load_n(&churn_done, __ATOMIC_ACQUIRE) < THREADS)
		(void)model_evict(&overlay_filesystem_type);
	for (t = 0; t < THREADS; t++)
		pthread_join(thread[t], NULL);
	evict_yields = 0;
	CHECK(churn_errors == 0, "P3: %u lookups failed", churn_errors);
	check_tables(&W, "P3");
	check_drained(&W, "P3");
	world_drop(&W);
}

int
main(void)
{
	unsigned n;

	lower_root_inode.i_type = INODE_DIR;
	upper_root_inode.i_type = INODE_DIR;
	lower_root_inode.i_mount = upper_root_inode.i_mount = &real_mount;
	refcount_init(&lower_root_inode.i_refs, 1U);
	refcount_init(&upper_root_inode.i_refs, 1U);
	for (n = 0; n < NAMES; n++) {
		lower_children[n] = calloc(1, sizeof(struct inode));
		lower_children[n]->i_type = INODE_REG;
		lower_children[n]->i_mount = &real_mount;
		lower_children[n]->i_ino = 1000U + n;
		refcount_init(&lower_children[n]->i_refs, 1U);
	}

	test_d1();
	test_d2();
	test_d3();
	test_rounds(1, "P1");
	test_rounds(0, "P2");
	test_churn();
	if (failures != 0) {
		printf("overlayfs-identity-smp-host-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("overlayfs-identity-smp-host-test: PASS\n");
	return 0;
}
