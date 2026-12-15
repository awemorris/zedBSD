/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the identity table of the overlay filesystem (BUG-899) on the host.
 *
 * The kernel source src/kern/fs/overlayfs.c is included (the file named by
 * OVERLAY_SOURCE, src/kern/fs/overlayfs.c by default), so overlay_lookup and
 * overlay_make_inode run as they are built.  Only what they call outside the
 * file is replaced: the VFS inode cache is a small model of inode_alloc (when
 * the driver has no slot left, it evicts an unreferenced inode of the same
 * type, at most four times), and the lower layer is a fake directory of
 * regular files named f0, f1, ...
 *
 * An overlay inode takes its identity before its slot, and the identity table
 * is as big as the slot table.  The table must not stay full of the identities
 * of inodes nobody uses: a name looked up and released again gives its
 * identity back when a new name needs one.
 *
 *   T1  6000 names, each looked up and released at once, all succeed
 *       (the table holds 4096).
 *   T2  after that, names seen before and names never seen succeed.
 *   T3  with every slot held the next name is refused with ENFILE; the held
 *       inodes keep their numbers and paths, numbers are not shared, and the
 *       identities in use are exactly those of the live inodes.
 *   T4  after the held inodes are released, new names succeed.
 *
 * Build and run from the top of the tree (tests/overlayfs-identity-evict-host-test.sh
 * does this with gcc and clang):
 *   cc -std=gnu11 -O1 -g -DO_EXEC=0x0003 -DKERN_OVERLAY_CONTENT_HOST_TEST \
 *      -I. -Iinclude -Isrc -Isrc/kern -fsanitize=address,undefined \
 *      tests/overlayfs-identity-evict-host-test.c \
 *      tests/overlayfs-identity-evict-host-stubs.c \
 *      -o build/tmp/overlayfs-identity-evict-host-test
 *   build/tmp/overlayfs-identity-evict-host-test
 *
 * Prints "FAIL ..." for each check that does not hold and ends with
 * "overlayfs-identity-evict-host-test: PASS" (exit 0) or ": FAIL" (exit 1).
 */

#ifndef OVERLAY_SOURCE
#define OVERLAY_SOURCE "src/kern/fs/overlayfs.c"
#endif
#include OVERLAY_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODEL_CACHE_MAX 16384U
#define NAMES 8000U
#define CHURN 6000U
#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("FAIL %s:%d: ", __func__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			failures++; \
		} \
	} while (0)

static struct inode *model_cache[MODEL_CACHE_MAX];
static unsigned model_evictions;
static unsigned failures;

/* ---- kernel primitives the overlay calls ---- */
void *kern_calloc(size_t n, size_t s) { return calloc(n, s); }
void *kern_malloc(size_t s) { return malloc(s); }
void kern_free(void *p) { free(p); }
int mutex_init(struct mutex *m, enum lock_rank r, const char *n) { (void)m; (void)r; (void)n; return 0; }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }
int mutex_owned(struct mutex *m) { (void)m; return 1; }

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

/* The eviction of src/kern/vfs/inode.c: an unreferenced inode of the type. */
static int
model_evict(const struct filesystem_type *type)
{
	unsigned i;
	struct inode *inode;

	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		inode = model_cache[i];
		if (inode == NULL || inode->i_mount == NULL || inode->i_mount->m_type != type)
			continue;
		if (refcount_load(&inode->i_refs) != 1)
			continue;
		if (inode->i_flags & (INODE_DIRTY | INODE_ROOT | INODE_DEAD))
			continue;
		model_cache[i] = NULL;
		(void)refcount_put(&inode->i_refs);
		model_destroy(inode);
		return 1;
	}
	return 0;
}

int
inode_alloc(struct mount *mountp, struct inode **result)
{
	struct inode *inode;
	unsigned i, slot;
	int error;

	for (slot = 0; slot < MODEL_CACHE_MAX; slot++)
		if (model_cache[slot] == NULL)
			break;
	if (slot == MODEL_CACHE_MAX)
		return ENFILE;
	inode = NULL;
	error = ENOMEM;
	for (i = 0; i <= 4U; i++) {
		error = mountp->m_type->alloc_inode(mountp, &inode);
		if (error == 0)
			break;
		if (i == 4U || !model_evict(mountp->m_type))
			return error;
		model_evictions++;
	}
	refcount_init(&inode->i_refs, 2U);
	inode->i_mount = mountp;
	model_cache[slot] = inode;
	*result = inode;
	return 0;
}

void inode_set_number(struct inode *inode, ino_t ino) { inode->i_ino = ino; }

int
inode_get(struct mount *mountp, ino_t ino, struct inode **result)
{
	unsigned i;

	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		struct inode *inode = model_cache[i];
		if (inode != NULL && inode->i_mount == mountp && inode->i_ino == ino &&
		    !(inode->i_flags & INODE_DEAD)) {
			inode_ref(inode);
			*result = inode;
			return 0;
		}
	}
	return ENOENT;
}

/* The exported eviction: refuses an inode that is referenced or dirty. */
void
inode_free(struct inode *inode)
{
	unsigned i;

	if (inode == NULL || refcount_load(&inode->i_refs) != 1 || (inode->i_flags & INODE_DIRTY))
		return;
	for (i = 0; i < MODEL_CACHE_MAX; i++) {
		if (model_cache[i] == inode) {
			model_cache[i] = NULL;
			(void)refcount_put(&inode->i_refs);
			model_destroy(inode);
			return;
		}
	}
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
	if (lower_children[n] == NULL) {
		lower_children[n] = calloc(1, sizeof(struct inode));
		lower_children[n]->i_type = INODE_REG;
		lower_children[n]->i_mount = &real_mount;
		lower_children[n]->i_ino = 1000U + n;
		refcount_init(&lower_children[n]->i_refs, 1U);
	}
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
		if (inode == NULL || inode->i_mount != &w->ovl)
			continue;
		inode->i_flags &= ~(INODE_ROOT | INODE_DIRTY);
		refcount_init(&inode->i_refs, 1U);
		model_cache[i] = NULL;
		model_destroy(inode);
	}
	free(w->state);
}

static void
test_released(void)
{
	struct world w;
	struct inode *child;
	unsigned n, first_bad = NAMES;
	int error = 0, bad_error = 0;

	world_new(&w);
	/* T1: look each name up and release it at once (nothing is held). */
	for (n = 0; n < CHURN; n++) {
		error = lookup_name(&w, n, &child);
		if (error != 0) {
			first_bad = n;
			bad_error = error;
			break;
		}
		inode_release(child);
	}
	CHECK(first_bad == NAMES, "T1: name %u failed with errno %d (identities in use %u of %u)",
	    first_bad, bad_error, identities_used(&w), OVERLAY_IDENTITY_MAX);
	CHECK(identities_used(&w) <= OVERLAY_IDENTITY_MAX, "T1: identities in use %u", identities_used(&w));

	/* T2: an old name and names never seen. */
	error = lookup_name(&w, 5, &child);
	CHECK(error == 0, "T2: old name f5 failed with errno %d", error);
	if (error == 0)
		inode_release(child);
	error = lookup_name(&w, CHURN - 1U, &child);
	CHECK(error == 0, "T2: old name f%u failed with errno %d", CHURN - 1U, error);
	if (error == 0)
		inode_release(child);
	for (n = CHURN; n < NAMES; n++) {
		error = lookup_name(&w, n, &child);
		if (error != 0)
			break;
		inode_release(child);
	}
	CHECK(n == NAMES, "T2: new name f%u failed with errno %d", n, error);
	world_drop(&w);
}

static struct inode *held[NAMES];
static ino_t held_ino[NAMES];

static void
test_held(void)
{
	struct world w;
	struct inode *child;
	unsigned h, k, j, changed = 0, dup = 0, live;
	int error = 0;

	world_new(&w);
	/* T3: keep every reference, as open files do, until nothing is left. */
	for (h = 0; h < NAMES; h++) {
		error = lookup_name(&w, h, &held[h]);
		if (error != 0)
			break;
		held_ino[h] = held[h]->i_ino;
	}
	CHECK(h == OVERLAY_INODE_MAX - 1U, "T3: %u names held (the root takes one slot of %u)",
	    h, OVERLAY_INODE_MAX);
	CHECK(error == ENFILE, "T3: the name after the last slot gave errno %d, expected ENFILE (%d)",
	    error, ENFILE);
	for (k = 0; k < h; k++) {
		char text[16];

		snprintf(text, sizeof(text), "f%u", k);
		if (held[k]->i_ino != held_ino[k] || overlay_info(held[k]) == NULL ||
		    strstr(overlay_info(held[k])->path, text) == NULL)
			changed++;
	}
	CHECK(changed == 0, "T3: %u held inodes changed their number or path", changed);
	live = live_inodes(&w);
	for (k = 0; k < OVERLAY_INODE_MAX; k++) {
		if (!overlay_inodes[k].used || overlay_inodes[k].inode.i_mount != &w.ovl)
			continue;
		for (j = k + 1U; j < OVERLAY_INODE_MAX; j++)
			if (overlay_inodes[j].used && overlay_inodes[j].inode.i_mount == &w.ovl &&
			    overlay_inodes[j].inode.i_ino == overlay_inodes[k].inode.i_ino)
				dup++;
	}
	CHECK(dup == 0, "T3: %u inode numbers are shared", dup);
	CHECK(identities_used(&w) == live, "T3: %u identities in use for %u live inodes",
	    identities_used(&w), live);

	/* T4: everything released: new names are accepted again. */
	for (k = 0; k < h; k++)
		inode_release(held[k]);
	for (k = 0; k < 100U; k++) {
		error = lookup_name(&w, NAMES - 1U - k, &child);
		if (error != 0)
			break;
		inode_release(child);
	}
	CHECK(k == 100U, "T4: new name %u after releasing everything gave errno %d", k, error);
	world_drop(&w);
}

int
main(void)
{
	lower_root_inode.i_type = INODE_DIR;
	upper_root_inode.i_type = INODE_DIR;
	lower_root_inode.i_mount = upper_root_inode.i_mount = &real_mount;
	refcount_init(&lower_root_inode.i_refs, 1U);
	refcount_init(&upper_root_inode.i_refs, 1U);

	test_released();
	test_held();
	printf("evictions by the model VFS: %u\n", model_evictions);
	if (failures != 0) {
		printf("overlayfs-identity-evict-host-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("overlayfs-identity-evict-host-test: PASS\n");
	return 0;
}
