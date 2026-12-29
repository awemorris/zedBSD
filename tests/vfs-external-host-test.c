/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for external (userland-waiting) VFS mount semantics.
 *
 * Links the real kernel VFS sources (mount.c, inode.c, namei.c, file.c,
 * namecache.c, path-buffer.c, cred.c, overlayfs.c) against two in-memory
 * stub filesystems -- an ordinary one and one marked FILESYSTEM_EXTERNAL --
 * to verify lock avoidance, access checks, mount/update/unmount lifecycle,
 * O_TRUNC skipping, rename flags, ancestry bounds, atomic dirseq updates,
 * and ESTALE path retries.
 */

#include "kern/cred.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/kcrt.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/overlayfs.h"
#include "kern/pmem.h"
#include "kern/thread.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/mountinfo.h>
#include <uapi/rename.h>
#include <uapi/statvfs.h>
#include <uapi/unistd.h>

/* Capacity of the in-memory stub node and entry tables per mount. */
#define STUB_NODE_MAX		256U
#define STUB_ENTRY_MAX		512U

/* Starting inode number for synthetic ancestry chain tests. */
#define SYNTH_CHAIN_BASE	100000U
#define SYNTH_CHAIN_INFINITE	200000U

/* Host runtime helpers provided by vfs-external-host-stubs.c. */
extern int host_thread_create(void **handle_out, void *(*fn)(void *), void *arg);
extern void host_thread_join(void *handle);
extern void host_barrier_init(void **handle_out, unsigned count);
extern void host_barrier_wait(void *handle);
extern void host_barrier_destroy(void *handle);
extern void host_mutex_create(void **handle_out);
extern void host_mutex_lock_raw(void *handle);
extern void host_mutex_unlock_raw(void *handle);
extern void host_mutex_destroy(void *handle);
extern uint64_t host_gate_lock_count(void);
extern void host_gate_lock_count_reset(void);
extern void host_clock_set(int64_t sec, long nsec);
extern void host_clock_advance(int64_t sec);
extern void host_printf(const char *fmt, ...);
extern void host_abort(void);
extern void *host_calloc(size_t count, size_t size);
extern void host_free(void *ptr);

/* One in-memory object stored by a stub filesystem mount. */
struct stub_node {
	ino_t ino;
	ino_t parent_ino;
	enum inode_type type;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	off_t size;
	int alive;
	int legacy_truncate;
};

/* One directory entry stored by a stub filesystem mount. */
struct stub_entry {
	ino_t parent_ino;
	ino_t child_ino;
	char name[NAME_MAX + 1U];
	int alive;
};

/* Per-mount state for both the ordinary and external stub filesystems. */
struct stub_fs {
	void *mu;
	int is_external;
	uid_t owner_uid;
	gid_t owner_gid;
	ino_t next_ino;
	struct stub_node nodes[STUB_NODE_MAX];
	struct stub_entry entries[STUB_ENTRY_MAX];

	/* Operation call counters and lock-observation counters. */
	unsigned lookup_calls;
	unsigned create_calls;
	unsigned mkdir_calls;
	unsigned unlink_calls;
	unsigned rmdir_calls;
	unsigned rename_calls;
	unsigned getattr_calls;
	unsigned setattr_calls;
	unsigned setattr_unlocked_calls;
	unsigned truncate_calls;
	unsigned truncate_unlocked_calls;
	unsigned readdir_calls;
	unsigned open_calls;
	unsigned access_calls;
	unsigned unmount_calls;

	unsigned saw_gate_owned;
	unsigned saw_gate_unowned;
	unsigned saw_io_lock_owned;
	unsigned saw_io_lock_unowned;

	unsigned last_rename_flags;
	int last_open_flags;
	unsigned seq_counter;
	unsigned last_trunc_seq;
	unsigned last_open_seq;

	/* Fault-injection controls for targeted failure and retry tests. */
	int mount_fail_error;
	unsigned reserve_wrong_count;
	const char *reserve_wrong_name;
	ino_t reserve_decoy_ino;

	unsigned lookup_estale_count;
	unsigned dotdot_estale_count;
	unsigned create_estale_count;
	unsigned open_estale_count;
	int open_estale_unlink_on_fail;
	unsigned trunc_estale_count;

	unsigned synth_chain_depth;
	int synth_chain_infinite;
};

/* Argument for concurrent external namespace-mutation worker threads. */
struct mut_worker_arg {
	struct inode *dir;
	void *barrier;
	unsigned worker_id;
	unsigned iterations;
	int error;
};

/* Argument for concurrent mount_unmount_external worker threads. */
struct unmount_worker_arg {
	const struct filesystem_type *type;
	const void *data;
	void *barrier;
	int result;
};

/* Argument for concurrent inode_dir_changed worker threads. */
struct dirseq_worker_arg {
	struct inode *dir;
	void *barrier;
	unsigned iterations;
};

/* Argument for concurrent find_child_name (fs_getcwd) reader thread. */
struct getcwd_reader_arg {
	struct cwdinfo *ctx;
	void *barrier;
	volatile unsigned *stop;
	unsigned iterations;
	int error;
};

/* Total assertion comparisons executed and failures observed. */
static volatile unsigned test_checks;
static volatile unsigned test_failures;

/* Active thread record returned by thread_current() for cred lookups. */
static struct thread test_thread;
static struct ucred owner_cred;
static struct ucred other_cred;
static struct ucred root_cred;

/* Global stub filesystem states for the root ordinary mount and tests. */
static struct stub_fs ord_fs;
static struct stub_fs ext_fs;
static struct stub_fs sub_fs;

/* Forward declarations of stub filesystem callbacks. */
static int stub_mount(struct mount *mountp);
static void stub_unmount(struct mount *mountp);
static int stub_statvfs(struct mount *mountp, struct statvfs *result);
static int ext_access_check(const struct inode *inode, const struct ucred *cred, int requested);
static int stub_lookup(struct inode *dir, const struct componentname *name, struct inode **result);
static int stub_create(struct inode *dir, const struct componentname *name, const struct inode_creation_request *req, struct inode **result);
static int stub_mkdir(struct inode *dir, const struct componentname *name, const struct inode_creation_request *req, struct inode **result);
static int stub_unlink(struct inode *dir, const struct componentname *name);
static int stub_rmdir(struct inode *dir, const struct componentname *name);
static int stub_rename(struct inode *od, const struct componentname *on, struct inode *nd, const struct componentname *nn, unsigned flags);
static int stub_getattr(struct inode *inode, struct stat *st);
static int stub_setattr(struct inode *inode, const struct stat *st, unsigned mask);
static int stub_setattr_unlocked(struct inode *inode, const struct stat *st, unsigned mask);
static int stub_truncate(struct inode *inode, off_t size);
static int stub_truncate_unlocked(struct inode *inode, const struct inode_truncate_request *req, struct inode_truncate_result *res);
static int stub_file_open(struct file *file);
static int stub_file_readdir(struct file *file, struct dirent *entry, int *eof);
static int stub_file_close(struct file *file);

/* Forward declarations of test helpers and test cases. */
static void check_cond(int cond, const char *expr, int line);
static void check_eq_int(int actual, int expected, const char *expr, int line);
static void stub_fs_reset(struct stub_fs *fs, int is_external, uid_t uid, gid_t gid);
static void stub_fs_destroy(struct stub_fs *fs);
static struct stub_node *stub_node_find_locked(struct stub_fs *fs, ino_t ino);
static struct stub_node *stub_node_add_locked(struct stub_fs *fs, ino_t parent_ino, const char *name, enum inode_type type, mode_t mode, uid_t uid, gid_t gid);
static struct stub_entry *stub_entry_find_locked(struct stub_fs *fs, ino_t parent_ino, const char *name, size_t len);
static int stub_materialize_inode(struct mount *mountp, struct stub_fs *fs, struct stub_node *node, struct inode **result);
static void stub_observe_locks(struct stub_fs *fs, struct inode *inode, int check_io);
static void init_creds(void);
static void make_comp(struct componentname *cn, const char *name);
static void *mut_worker_fn(void *arg);
static void *unmount_worker_fn(void *arg);
static void *dirseq_worker_fn(void *arg);
static void *getcwd_reader_fn(void *arg);
static void test_1_external_callbacks_and_touch(struct mount *root_m, struct path *work_dir);
static void test_2_ordinary_unchanged(struct mount *root_m, struct path *work_dir);
static void test_3_forbid_on_external(struct mount *root_m, struct path *work_dir);
static void test_4_access_hook(struct mount *root_m, struct path *work_dir);
static void test_5_mount_external_lifecycle(struct mount *root_m, struct path *work_dir);
static void test_6_mount_failure_cleanup(struct mount *root_m, struct path *work_dir);
static void test_7_otrunc_behavior(struct mount *root_m, struct path *work_dir);
static void test_8_rename_flags_and_ancestor_depth(struct mount *root_m, struct path *work_dir);
static void test_9_dirseq_and_find_child_name(struct mount *root_m, struct path *work_dir);
static void test_10_estale_retries(struct mount *root_m, struct path *work_dir);

/* Operation tables for ordinary stub filesystems. */
static const struct inode_ops ord_inode_ops = {
	.lookup = stub_lookup,
	.create = stub_create,
	.mkdir = stub_mkdir,
	.unlink = stub_unlink,
	.rmdir = stub_rmdir,
	.rename = stub_rename,
	.getattr = stub_getattr,
	.setattr = stub_setattr,
	.truncate = stub_truncate,
};

/* Operation tables for external stub filesystems (unlocked setattr/truncate). */
static const struct inode_ops ext_inode_ops = {
	.lookup = stub_lookup,
	.create = stub_create,
	.mkdir = stub_mkdir,
	.unlink = stub_unlink,
	.rmdir = stub_rmdir,
	.rename = stub_rename,
	.getattr = stub_getattr,
	.setattr_unlocked = stub_setattr_unlocked,
	.truncate_unlocked = stub_truncate_unlocked,
};

/* Operation table for an external regular file using legacy truncate (for O_TRUNC ESTALE test). */
static const struct inode_ops ext_legacy_trunc_inode_ops = {
	.lookup = stub_lookup,
	.getattr = stub_getattr,
	.setattr_unlocked = stub_setattr_unlocked,
	.truncate = stub_truncate,
};

/* Shared file operations for both stub filesystems. */
static const struct file_ops stub_file_ops = {
	.open = stub_file_open,
	.readdir = stub_file_readdir,
	.close = stub_file_close,
};

/* Registered ordinary filesystem type. */
static const struct filesystem_type ord_fs_type = {
	.fs_name = "ordinary",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = stub_mount,
	.statvfs = stub_statvfs,
	.unmount = stub_unmount,
};

/* Registered external filesystem type. */
static const struct filesystem_type ext_fs_type = {
	.fs_name = "external",
	.fs_flags = FILESYSTEM_NODEV | FILESYSTEM_EXTERNAL,
	.mount = stub_mount,
	.statvfs = stub_statvfs,
	.unmount = stub_unmount,
	.access = ext_access_check,
};

/*
 * Returns the active test thread so cred_current() and cred_current_ref() work.
 */
struct thread *
thread_current(
	void)
{
	return &test_thread;
}

/*
 * Reports simulated physical memory to size the open-file pool.
 */
void
kern_memstat(
	struct kern_memstat *statistics)
{
	if (statistics == NULL)
		return;
	kern_memset(statistics, 0, sizeof(*statistics));
	statistics->physical_total = 64ULL * 1024ULL * 1024ULL;
	statistics->physical_free = 32ULL * 1024ULL * 1024ULL;
}

#define CHECK(expr) check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b) check_eq_int((int)(a), (int)(b), #a " == " #b, __LINE__)

/*
 * Entry point running all external-mount VFS verification suites.
 */
int
main(
	void)
{
	struct mount *root_m;
	struct path work_dir;
	struct stub_node *work_node;
	struct inode *work_inode;
	int error;

	/* Initializes credentials, VFS tables, and the open-file pool. */
	init_creds();
	mount_reset();
	error = file_pool_init();
	CHECK(error == 0);
	error = filesystem_register(&ord_fs_type);
	CHECK(error == 0);
	error = filesystem_register(&ext_fs_type);
	CHECK(error == 0);
	error = overlayfs_init();
	CHECK(error == 0);

	/* Mounts the ordinary in-memory filesystem as the namespace root. */
	stub_fs_reset(&ord_fs, 0, 0U, 0U);
	root_m = NULL;
	error = mount_root_create("ordinary", 0, &ord_fs, &root_m);
	CHECK(error == 0);
	CHECK(root_m != NULL);

	/* Creates /work owned by the test user with search and write permission. */
	host_mutex_lock_raw(ord_fs.mu);
	work_node = stub_node_add_locked(&ord_fs, 1U, "work", INODE_DIR,
					 0755U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(work_node != NULL);

	work_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, work_node, &work_inode);
	CHECK(error == 0);
	path_init(&work_dir);
	path_set(&work_dir, root_m, work_inode);
	inode_release(work_inode);

	/* Runs every scenario in order. */
	test_1_external_callbacks_and_touch(root_m, &work_dir);
	test_2_ordinary_unchanged(root_m, &work_dir);
	test_3_forbid_on_external(root_m, &work_dir);
	test_4_access_hook(root_m, &work_dir);
	test_5_mount_external_lifecycle(root_m, &work_dir);
	test_6_mount_failure_cleanup(root_m, &work_dir);
	test_7_otrunc_behavior(root_m, &work_dir);
	test_8_rename_flags_and_ancestor_depth(root_m, &work_dir);
	test_9_dirseq_and_find_child_name(root_m, &work_dir);
	test_10_estale_retries(root_m, &work_dir);

	/* Releases fixtures and destroys stub mutexes. */
	path_release(&work_dir);
	stub_fs_destroy(&ext_fs);
	stub_fs_destroy(&sub_fs);
	stub_fs_destroy(&ord_fs);

	/* Reports check count and final pass/fail line. */
	host_printf("checks: %u\n", (unsigned)test_checks);
	if (test_failures != 0U) {
		host_printf("vfs-external-host-test: FAIL (%u failures)\n",
			    (unsigned)test_failures);
		return 1;
	}

	host_printf("vfs-external-host-test: PASS\n");
	return 0;
}

/* Records one assertion check and logs any failure. */
static void
check_cond(
	int cond,
	const char *expr,
	int line)
{
	(void)atomic_raw_fetch_add_relaxed(&test_checks, 1U);
	if (!cond) {
		(void)atomic_raw_fetch_add_relaxed(&test_failures, 1U);
		host_printf("FAIL line %d: %s\n", line, expr);
	}
}

/* Records an integer equality check, logging both values on failure. */
static void
check_eq_int(
	int actual,
	int expected,
	const char *expr,
	int line)
{
	(void)atomic_raw_fetch_add_relaxed(&test_checks, 1U);
	if (actual != expected) {
		(void)atomic_raw_fetch_add_relaxed(&test_failures, 1U);
		host_printf("FAIL line %d: %s (got %d, want %d)\n",
			    line, expr, actual, expected);
	}
}

/* Initializes root, owner, and unprivileged peer credentials. */
static void
init_creds(
	void)
{
	kern_memset(&root_cred, 0, sizeof(root_cred));
	refcount_init(&root_cred.refs, 100U);

	kern_memset(&owner_cred, 0, sizeof(owner_cred));
	refcount_init(&owner_cred.refs, 100U);
	owner_cred.ruid = 1000U;
	owner_cred.euid = 1000U;
	owner_cred.suid = 1000U;
	owner_cred.rgid = 1000U;
	owner_cred.egid = 1000U;
	owner_cred.sgid = 1000U;

	kern_memset(&other_cred, 0, sizeof(other_cred));
	refcount_init(&other_cred.refs, 100U);
	other_cred.ruid = 2000U;
	other_cred.euid = 2000U;
	other_cred.suid = 2000U;
	other_cred.rgid = 2000U;
	other_cred.egid = 2000U;
	other_cred.sgid = 2000U;

	kern_memset(&test_thread, 0, sizeof(test_thread));
	test_thread.cred = &owner_cred;
}

/* Fills a componentname from a NUL-terminated string. */
static void
make_comp(
	struct componentname *cn,
	const char *name)
{
	cn->cn_nameptr = name;
	cn->cn_namelen = kern_strlen(name);
	cn->cn_flags = COMPONENT_LAST;
}

/* Resets a stub filesystem instance to an empty root directory. */
static void
stub_fs_reset(
	struct stub_fs *fs,
	int is_external,
	uid_t uid,
	gid_t gid)
{
	void *mu;

	/* Keeps an existing mutex or allocates one on first use. */
	mu = fs->mu;
	if (mu == NULL)
		host_mutex_create(&mu);

	kern_memset(fs, 0, sizeof(*fs));
	fs->mu = mu;
	fs->is_external = is_external;
	fs->owner_uid = uid;
	fs->owner_gid = gid;
	fs->next_ino = 2U;

	/* Populates inode 1 as the root directory. */
	fs->nodes[0].ino = 1U;
	fs->nodes[0].parent_ino = 1U;
	fs->nodes[0].type = INODE_DIR;
	fs->nodes[0].mode = S_IFDIR | 0755U;
	fs->nodes[0].uid = uid;
	fs->nodes[0].gid = gid;
	fs->nodes[0].alive = 1;
}

/* Releases the host mutex held by a stub filesystem instance. */
static void
stub_fs_destroy(
	struct stub_fs *fs)
{
	if (fs->mu != NULL) {
		host_mutex_destroy(fs->mu);
		fs->mu = NULL;
	}
}

/* Finds a live node record by inode number; caller holds fs->mu. */
static struct stub_node *
stub_node_find_locked(
	struct stub_fs *fs,
	ino_t ino)
{
	unsigned i;

	for (i = 0U; i < STUB_NODE_MAX; i++) {
		if (fs->nodes[i].alive && fs->nodes[i].ino == ino)
			return &fs->nodes[i];
	}

	return NULL;
}

/* Finds a live directory entry by parent and name; caller holds fs->mu. */
static struct stub_entry *
stub_entry_find_locked(
	struct stub_fs *fs,
	ino_t parent_ino,
	const char *name,
	size_t len)
{
	unsigned i;

	for (i = 0U; i < STUB_ENTRY_MAX; i++) {
		if (!fs->entries[i].alive)
			continue;
		if (fs->entries[i].parent_ino != parent_ino)
			continue;
		if (kern_strlen(fs->entries[i].name) == len &&
		    kern_memcmp(fs->entries[i].name, name, len) == 0)
			return &fs->entries[i];
	}

	return NULL;
}

/* Inserts a new node and directory entry; caller holds fs->mu. */
static struct stub_node *
stub_node_add_locked(
	struct stub_fs *fs,
	ino_t parent_ino,
	const char *name,
	enum inode_type type,
	mode_t mode,
	uid_t uid,
	gid_t gid)
{
	struct stub_node *node;
	struct stub_entry *ent;
	unsigned i;

	/* Finds a free node slot. */
	node = NULL;
	for (i = 0U; i < STUB_NODE_MAX; i++) {
		if (!fs->nodes[i].alive) {
			node = &fs->nodes[i];
			break;
		}
	}
	if (node == NULL)
		return NULL;

	/* Finds a free directory entry slot. */
	ent = NULL;
	for (i = 0U; i < STUB_ENTRY_MAX; i++) {
		if (!fs->entries[i].alive) {
			ent = &fs->entries[i];
			break;
		}
	}
	if (ent == NULL)
		return NULL;

	/* Initializes the node record. */
	kern_memset(node, 0, sizeof(*node));
	node->ino = fs->next_ino++;
	node->parent_ino = parent_ino;
	node->type = type;
	node->mode = inode_type_mode(type) | (mode & 07777U);
	node->uid = uid;
	node->gid = gid;
	node->alive = 1;

	/* Links the directory entry to the new node. */
	kern_memset(ent, 0, sizeof(*ent));
	ent->parent_ino = parent_ino;
	ent->child_ino = node->ino;
	kern_strncpy(ent->name, name, NAME_MAX);
	ent->name[NAME_MAX] = '\0';
	ent->alive = 1;

	return node;
}

/* Looks up or allocates the kernel inode for a stub node record. */
static int
stub_materialize_inode(
	struct mount *mountp,
	struct stub_fs *fs,
	struct stub_node *node,
	struct inode **result)
{
	struct inode *inode;
	int error;

	/* Reuses an already-cached inode when present. */
	inode = NULL;
	error = inode_get(mountp, node->ino, &inode);
	if (error == 0) {
		*result = inode;
		return 0;
	}

	/* Allocates and initializes a new inode outside fs->mu. */
	error = inode_alloc(mountp, &inode);
	if (error != 0)
		return error;

	inode->i_type = node->type;
	inode->i_mode = node->mode;
	inode->i_uid = node->uid;
	inode->i_gid = node->gid;
	inode->i_size = node->size;
	inode->i_linkcount = node->type == INODE_DIR ? 2U : 1U;
	inode->i_fop = &stub_file_ops;
	if (fs->is_external) {
		if (node->legacy_truncate)
			inode->i_op = &ext_legacy_trunc_inode_ops;
		else
			inode->i_op = &ext_inode_ops;
		if (node->type == INODE_DIR)
			inode->i_flags |= INODE_NOCACHE_CHILDREN;
	} else {
		inode->i_op = &ord_inode_ops;
	}
	if (node->ino == 1U)
		inode->i_flags |= INODE_ROOT;
	inode_set_number(inode, node->ino);
	*result = inode;

	/* Succeeded. */
	return 0;
}

/* Records whether the namespace gate or inode I/O lock is held inside a callback. */
static void
stub_observe_locks(
	struct stub_fs *fs,
	struct inode *inode,
	int check_io)
{
	int gate_owned;
	int io_owned;

	gate_owned = mount_namespace_gate_owned();
	if (gate_owned)
		(void)atomic_raw_fetch_add_relaxed(&fs->saw_gate_owned, 1U);
	else
		(void)atomic_raw_fetch_add_relaxed(&fs->saw_gate_unowned, 1U);

	if (check_io && inode != NULL) {
		io_owned = mutex_owned(&inode->i_io_lock);
		if (io_owned)
			(void)atomic_raw_fetch_add_relaxed(&fs->saw_io_lock_owned, 1U);
		else
			(void)atomic_raw_fetch_add_relaxed(&fs->saw_io_lock_unowned, 1U);
	}
}

/* Mount callback shared by ordinary and external stub filesystems. */
static int
stub_mount(
	struct mount *mountp)
{
	struct stub_fs *fs;
	struct inode *root;
	int error;

	fs = mountp->m_data;
	if (fs == NULL)
		return EINVAL;
	if (fs->mount_fail_error != 0)
		return fs->mount_fail_error;

	/* Creates the root inode and sets external ownership metadata. */
	root = NULL;
	error = stub_materialize_inode(mountp, fs, &fs->nodes[0], &root);
	if (error != 0)
		return error;
	mountp->m_root = root;
	if (fs->is_external) {
		mountp->m_owner_uid = fs->owner_uid;
		mountp->m_owner_set = 1U;
	}

	/* Succeeded. */
	return 0;
}

/* Unmount callback recording teardown. */
static void
stub_unmount(
	struct mount *mountp)
{
	struct stub_fs *fs;

	fs = mountp->m_data;
	if (fs != NULL)
		(void)atomic_raw_fetch_add_relaxed(&fs->unmount_calls, 1U);
}

/* Statvfs callback returning synthetic geometry. */
static int
stub_statvfs(
	struct mount *mountp,
	struct statvfs *result)
{
	(void)mountp;
	result->f_bsize = 4096U;
	result->f_frsize = 4096U;
	result->f_blocks = 1024U;
	result->f_bfree = 512U;
	result->f_bavail = 512U;
	result->f_namemax = NAME_MAX;

	/* Succeeded. */
	return 0;
}

/* External filesystem access hook restricting access to the mount owner. */
static int
ext_access_check(
	const struct inode *inode,
	const struct ucred *cred,
	int requested)
{
	struct stub_fs *fs;

	(void)requested;
	fs = inode->i_mount->m_data;
	if (fs != NULL)
		(void)atomic_raw_fetch_add_relaxed(&fs->access_calls, 1U);

	/* Denies every credential except the mount owner, including root. */
	if (inode->i_mount->m_owner_set != 0U &&
	    cred->euid != inode->i_mount->m_owner_uid)
		return EACCES;

	/* Permits normal mode-bit checks to run for the owner. */
	return 0;
}

/* Lookup callback supporting normal entries, ESTALE injection, and synthetic chains. */
static int
stub_lookup(
	struct inode *dir,
	const struct componentname *name,
	struct inode **result)
{
	struct stub_fs *fs;
	struct stub_node *node;
	struct stub_node snapshot;
	struct stub_entry *ent;
	struct inode *inode;
	ino_t parent_ino;
	int is_dotdot;
	int error;

	fs = dir->i_mount->m_data;
	stub_observe_locks(fs, dir, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->lookup_calls, 1U);

	is_dotdot = name->cn_namelen == 2U &&
	    kern_memcmp(name->cn_nameptr, "..", 2U) == 0;

	/* Handles fault injection and synthetic parent chains under fs->mu. */
	host_mutex_lock_raw(fs->mu);

	if (is_dotdot && fs->dotdot_estale_count > 0U) {
		fs->dotdot_estale_count--;
		host_mutex_unlock_raw(fs->mu);
		return ESTALE;
	}
	if (!is_dotdot && fs->lookup_estale_count > 0U) {
		fs->lookup_estale_count--;
		host_mutex_unlock_raw(fs->mu);
		return ESTALE;
	}

	/* Serves synthetic deep or infinite ".." parent chains for ancestry tests. */
	if (is_dotdot && dir->i_ino >= SYNTH_CHAIN_BASE) {
		if (fs->synth_chain_infinite) {
			parent_ino = dir->i_ino + 1U;
		} else if (dir->i_ino > SYNTH_CHAIN_BASE) {
			parent_ino = dir->i_ino - 1U;
		} else {
			parent_ino = 1U;
		}
		kern_memset(&snapshot, 0, sizeof(snapshot));
		snapshot.ino = parent_ino;
		snapshot.parent_ino = 1U;
		snapshot.type = INODE_DIR;
		snapshot.mode = S_IFDIR | 0755U;
		snapshot.uid = fs->owner_uid;
		snapshot.gid = fs->owner_gid;
		snapshot.alive = 1;
		host_mutex_unlock_raw(fs->mu);
		error = stub_materialize_inode(dir->i_mount, fs, &snapshot, result);
		return error;
	}

	/* Injects a wrong covered inode during reserve_mount() when armed. */
	if (fs->reserve_wrong_count > 0U &&
	    fs->reserve_wrong_name != NULL &&
	    mount_namespace_gate_owned() &&
	    name->cn_namelen == kern_strlen(fs->reserve_wrong_name) &&
	    kern_memcmp(name->cn_nameptr, fs->reserve_wrong_name,
			name->cn_namelen) == 0) {
		fs->reserve_wrong_count--;
		node = stub_node_find_locked(fs, fs->reserve_decoy_ino);
		if (node == NULL) {
			host_mutex_unlock_raw(fs->mu);
			return ENOENT;
		}
		snapshot = *node;
		host_mutex_unlock_raw(fs->mu);
		error = stub_materialize_inode(dir->i_mount, fs, &snapshot, result);
		return error;
	}

	if (is_dotdot) {
		node = stub_node_find_locked(fs, dir->i_ino);
		if (node == NULL) {
			host_mutex_unlock_raw(fs->mu);
			return ENOENT;
		}
		node = stub_node_find_locked(fs, node->parent_ino);
		if (node == NULL) {
			host_mutex_unlock_raw(fs->mu);
			return ENOENT;
		}
		snapshot = *node;
		host_mutex_unlock_raw(fs->mu);
		error = stub_materialize_inode(dir->i_mount, fs, &snapshot, result);
		return error;
	}

	ent = stub_entry_find_locked(fs, dir->i_ino, name->cn_nameptr,
				     name->cn_namelen);
	if (ent == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOENT;
	}
	node = stub_node_find_locked(fs, ent->child_ino);
	if (node == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOENT;
	}
	snapshot = *node;

	host_mutex_unlock_raw(fs->mu);

	/* Materializes the found node outside fs->mu. */
	inode = NULL;
	error = stub_materialize_inode(dir->i_mount, fs, &snapshot, &inode);
	if (error != 0)
		return error;
	*result = inode;

	/* Succeeded. */
	return 0;
}

/* Create callback making a regular file in the stub tree. */
static int
stub_create(
	struct inode *dir,
	const struct componentname *name,
	const struct inode_creation_request *req,
	struct inode **result)
{
	struct stub_fs *fs;
	struct stub_node *node;
	struct stub_node snapshot;
	char buf[NAME_MAX + 1U];
	int error;

	fs = dir->i_mount->m_data;
	stub_observe_locks(fs, dir, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->create_calls, 1U);

	kern_memcpy(buf, name->cn_nameptr, name->cn_namelen);
	buf[name->cn_namelen] = '\0';

	host_mutex_lock_raw(fs->mu);

	if (fs->create_estale_count > 0U) {
		fs->create_estale_count--;
		host_mutex_unlock_raw(fs->mu);
		return ESTALE;
	}
	if (stub_entry_find_locked(fs, dir->i_ino, buf, name->cn_namelen) != NULL) {
		host_mutex_unlock_raw(fs->mu);
		return EEXIST;
	}
	node = stub_node_add_locked(fs, dir->i_ino, buf, INODE_REG,
				    req->mode, req->uid, req->gid);
	if (node == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOSPC;
	}
	snapshot = *node;

	host_mutex_unlock_raw(fs->mu);

	error = stub_materialize_inode(dir->i_mount, fs, &snapshot, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Mkdir callback making a directory in the stub tree. */
static int
stub_mkdir(
	struct inode *dir,
	const struct componentname *name,
	const struct inode_creation_request *req,
	struct inode **result)
{
	struct stub_fs *fs;
	struct stub_node *node;
	struct stub_node snapshot;
	char buf[NAME_MAX + 1U];
	int error;

	fs = dir->i_mount->m_data;
	stub_observe_locks(fs, dir, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->mkdir_calls, 1U);

	kern_memcpy(buf, name->cn_nameptr, name->cn_namelen);
	buf[name->cn_namelen] = '\0';

	host_mutex_lock_raw(fs->mu);

	if (stub_entry_find_locked(fs, dir->i_ino, buf, name->cn_namelen) != NULL) {
		host_mutex_unlock_raw(fs->mu);
		return EEXIST;
	}
	node = stub_node_add_locked(fs, dir->i_ino, buf, INODE_DIR,
				    req->mode, req->uid, req->gid);
	if (node == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOSPC;
	}
	snapshot = *node;

	host_mutex_unlock_raw(fs->mu);

	error = stub_materialize_inode(dir->i_mount, fs, &snapshot, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Unlink callback removing a non-directory entry from the stub tree. */
static int
stub_unlink(
	struct inode *dir,
	const struct componentname *name)
{
	struct stub_fs *fs;
	struct stub_entry *ent;
	struct stub_node *node;

	fs = dir->i_mount->m_data;
	stub_observe_locks(fs, dir, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->unlink_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	ent = stub_entry_find_locked(fs, dir->i_ino, name->cn_nameptr,
				     name->cn_namelen);
	if (ent == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOENT;
	}
	node = stub_node_find_locked(fs, ent->child_ino);
	ent->alive = 0;
	if (node != NULL)
		node->alive = 0;

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* Rmdir callback removing an empty directory entry from the stub tree. */
static int
stub_rmdir(
	struct inode *dir,
	const struct componentname *name)
{
	struct stub_fs *fs;
	struct stub_entry *ent;
	struct stub_node *node;

	fs = dir->i_mount->m_data;
	stub_observe_locks(fs, dir, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->rmdir_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	ent = stub_entry_find_locked(fs, dir->i_ino, name->cn_nameptr,
				     name->cn_namelen);
	if (ent == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOENT;
	}
	node = stub_node_find_locked(fs, ent->child_ino);
	ent->alive = 0;
	if (node != NULL)
		node->alive = 0;

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* Rename callback recording received flags and moving the stub entry. */
static int
stub_rename(
	struct inode *od,
	const struct componentname *on,
	struct inode *nd,
	const struct componentname *nn,
	unsigned flags)
{
	struct stub_fs *fs;
	struct stub_entry *src;
	struct stub_entry *dst;
	struct stub_node *node;

	fs = od->i_mount->m_data;
	stub_observe_locks(fs, od, 1);
	stub_observe_locks(fs, nd, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->rename_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	fs->last_rename_flags = flags;
	src = stub_entry_find_locked(fs, od->i_ino, on->cn_nameptr,
				     on->cn_namelen);
	if (src == NULL) {
		host_mutex_unlock_raw(fs->mu);
		return ENOENT;
	}
	dst = stub_entry_find_locked(fs, nd->i_ino, nn->cn_nameptr,
				     nn->cn_namelen);
	if (dst != NULL) {
		if ((flags & RENAME_NOREPLACE) != 0U) {
			host_mutex_unlock_raw(fs->mu);
			return EEXIST;
		}
		dst->alive = 0;
	}
	src->parent_ino = nd->i_ino;
	kern_memcpy(src->name, nn->cn_nameptr, nn->cn_namelen);
	src->name[nn->cn_namelen] = '\0';
	node = stub_node_find_locked(fs, src->child_ino);
	if (node != NULL)
		node->parent_ino = nd->i_ino;

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* Getattr callback returning stored stub attributes. */
static int
stub_getattr(
	struct inode *inode,
	struct stat *st)
{
	struct stub_fs *fs;
	struct stub_node *node;

	fs = inode->i_mount->m_data;
	stub_observe_locks(fs, inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->getattr_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	node = stub_node_find_locked(fs, inode->i_ino);
	if (node != NULL) {
		st->st_ino = node->ino;
		st->st_mode = node->mode;
		st->st_uid = node->uid;
		st->st_gid = node->gid;
		st->st_size = node->size;
		st->st_nlink = node->type == INODE_DIR ? 2U : 1U;
	}

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* Ordinary setattr callback invoked under i_io_lock. */
static int
stub_setattr(
	struct inode *inode,
	const struct stat *st,
	unsigned mask)
{
	struct stub_fs *fs;
	struct stub_node *node;

	fs = inode->i_mount->m_data;
	stub_observe_locks(fs, inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->setattr_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	node = stub_node_find_locked(fs, inode->i_ino);
	if (node != NULL) {
		if ((mask & INODE_ATTR_MODE) != 0U)
			node->mode = (node->mode & S_IFMT) | (st->st_mode & ~S_IFMT);
		if ((mask & INODE_ATTR_UID) != 0U)
			node->uid = st->st_uid;
		if ((mask & INODE_ATTR_GID) != 0U)
			node->gid = st->st_gid;
	}

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* External setattr_unlocked callback invoked without gate or i_io_lock. */
static int
stub_setattr_unlocked(
	struct inode *inode,
	const struct stat *st,
	unsigned mask)
{
	struct stub_fs *fs;
	struct stub_node *node;

	fs = inode->i_mount->m_data;
	stub_observe_locks(fs, inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->setattr_unlocked_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	node = stub_node_find_locked(fs, inode->i_ino);
	if (node != NULL) {
		if ((mask & INODE_ATTR_MODE) != 0U)
			node->mode = (node->mode & S_IFMT) | (st->st_mode & ~S_IFMT);
		if ((mask & INODE_ATTR_UID) != 0U)
			node->uid = st->st_uid;
		if ((mask & INODE_ATTR_GID) != 0U)
			node->gid = st->st_gid;
	}

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* Ordinary (and legacy external) truncate callback. */
static int
stub_truncate(
	struct inode *inode,
	off_t size)
{
	struct stub_fs *fs;
	struct stub_node *node;

	fs = inode->i_mount->m_data;
	stub_observe_locks(fs, inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->truncate_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	if (fs->trunc_estale_count > 0U) {
		fs->trunc_estale_count--;
		host_mutex_unlock_raw(fs->mu);
		return ESTALE;
	}
	fs->last_trunc_seq = ++fs->seq_counter;
	node = stub_node_find_locked(fs, inode->i_ino);
	if (node != NULL)
		node->size = size;

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* External truncate_unlocked callback invoked without gate or i_io_lock. */
static int
stub_truncate_unlocked(
	struct inode *inode,
	const struct inode_truncate_request *req,
	struct inode_truncate_result *res)
{
	struct stub_fs *fs;
	struct stub_node *node;

	fs = inode->i_mount->m_data;
	stub_observe_locks(fs, inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->truncate_unlocked_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	fs->last_trunc_seq = ++fs->seq_counter;
	node = stub_node_find_locked(fs, inode->i_ino);
	if (node != NULL) {
		if (req->size > node->size &&
		    (uint64_t)req->size > req->growth_limit) {
			res->limit_exceeded = 1;
			res->actual_size = node->size;
			host_mutex_unlock_raw(fs->mu);
			return EFBIG;
		}
		node->size = req->size;
		res->actual_size = node->size;
	}

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* File open callback recording lock state, flags, and ESTALE fault injection. */
static int
stub_file_open(
	struct file *file)
{
	struct stub_fs *fs;
	unsigned i;

	fs = file->f_inode->i_mount->m_data;
	stub_observe_locks(fs, file->f_inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->open_calls, 1U);

	host_mutex_lock_raw(fs->mu);

	fs->last_open_flags = file_status_flags_get(file);
	fs->last_open_seq = ++fs->seq_counter;
	if (fs->open_estale_count > 0U) {
		fs->open_estale_count--;
		if (fs->open_estale_unlink_on_fail) {
			for (i = 0U; i < STUB_ENTRY_MAX; i++) {
				if (fs->entries[i].alive &&
				    fs->entries[i].child_ino == file->f_inode->i_ino) {
					fs->entries[i].alive = 0;
				}
			}
		}
		host_mutex_unlock_raw(fs->mu);
		return ESTALE;
	}

	host_mutex_unlock_raw(fs->mu);

	/* Succeeded. */
	return 0;
}

/* File readdir callback iterating entries of the open directory inode. */
static int
stub_file_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	struct stub_fs *fs;
	struct stub_node *child;
	unsigned index;
	unsigned seen;
	unsigned i;

	fs = file->f_inode->i_mount->m_data;
	stub_observe_locks(fs, file->f_inode, 1);
	(void)atomic_raw_fetch_add_relaxed(&fs->readdir_calls, 1U);

	index = (unsigned)file->f_offset;
	seen = 0U;
	*eof = 0;

	host_mutex_lock_raw(fs->mu);

	for (i = 0U; i < STUB_ENTRY_MAX; i++) {
		if (!fs->entries[i].alive)
			continue;
		if (fs->entries[i].parent_ino != file->f_inode->i_ino)
			continue;
		if (seen == index) {
			child = stub_node_find_locked(fs, fs->entries[i].child_ino);
			kern_memset(entry, 0, sizeof(*entry));
			entry->d_ino = fs->entries[i].child_ino;
			entry->d_type = child != NULL ? child->type : INODE_REG;
			kern_strcpy(entry->d_name, fs->entries[i].name);
			file->f_offset++;
			host_mutex_unlock_raw(fs->mu);
			return 0;
		}
		seen++;
	}

	host_mutex_unlock_raw(fs->mu);

	*eof = 1;
	return 0;
}

/* File close callback. */
static int
stub_file_close(
	struct file *file)
{
	(void)file;

	return 0;
}

/* Worker executing concurrent external mutations on one directory under TSan. */
static void *
mut_worker_fn(
	void *arg)
{
	struct mut_worker_arg *wa;
	struct inode_creation_request req;
	struct componentname cn_a;
	struct componentname cn_b;
	struct componentname cn_d;
	struct inode *child;
	char name_a[32];
	char name_b[32];
	char name_d[32];
	unsigned i;
	int error;

	wa = arg;
	host_barrier_wait(wa->barrier);

	/* Repeatedly creates, renames, unlinks, mkdirs, and rmdirs distinct names. */
	for (i = 0U; i < wa->iterations; i++) {
		name_a[0] = 'f';
		name_a[1] = (char)('0' + (wa->worker_id % 10U));
		name_a[2] = 'a';
		name_a[3] = '\0';
		name_b[0] = 'f';
		name_b[1] = (char)('0' + (wa->worker_id % 10U));
		name_b[2] = 'b';
		name_b[3] = '\0';
		name_d[0] = 'd';
		name_d[1] = (char)('0' + (wa->worker_id % 10U));
		name_d[2] = '\0';

		make_comp(&cn_a, name_a);
		make_comp(&cn_b, name_b);
		make_comp(&cn_d, name_d);

		error = inode_creation_request_system(INODE_REG, 0644U,
						      1000U, 1000U, 0U, &req);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
		child = NULL;
		error = inode_create(wa->dir, &cn_a, &req, &child);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
		inode_release(child);

		error = inode_rename(wa->dir, &cn_a, wa->dir, &cn_b, 0U);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
		error = inode_unlink(wa->dir, &cn_b);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}

		error = inode_creation_request_system(INODE_DIR, 0755U,
						      1000U, 1000U, 0U, &req);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
		child = NULL;
		error = inode_mkdir(wa->dir, &cn_d, &req, &child);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
		inode_release(child);

		error = inode_rmdir(wa->dir, &cn_d);
		if (error != 0) {
			wa->error = error;
			return NULL;
		}
	}

	return NULL;
}

/* Worker invoking mount_unmount_external concurrently with a peer thread. */
static void *
unmount_worker_fn(
	void *arg)
{
	struct unmount_worker_arg *wa;

	wa = arg;
	host_barrier_wait(wa->barrier);
	wa->result = mount_unmount_external(wa->type, wa->data);
	return NULL;
}

/* Worker incrementing inode_dir_changed() in a tight loop. */
static void *
dirseq_worker_fn(
	void *arg)
{
	struct dirseq_worker_arg *wa;
	unsigned i;

	wa = arg;
	host_barrier_wait(wa->barrier);
	for (i = 0U; i < wa->iterations; i++)
		inode_dir_changed(wa->dir);
	return NULL;
}

/* Worker calling fs_getcwd() (which invokes find_child_name) concurrently with writers. */
static void *
getcwd_reader_fn(
	void *arg)
{
	struct getcwd_reader_arg *ra;
	char buf[256];
	int error;

	ra = arg;
	host_barrier_wait(ra->barrier);

	/* Repeatedly exercises find_child_name's atomic i_dirseq loads. */
	while (atomic_raw_load_acquire(ra->stop) == 0U) {
		error = fs_getcwd(ra->ctx, buf, sizeof(buf));
		if (error != 0 && error != EAGAIN) {
			ra->error = error;
			return NULL;
		}
		ra->iterations++;
	}

	return NULL;
}

/*
 * Test 1: every EXTERNAL callback runs without the namespace gate or i_io_lock,
 * and EXTERNAL mutations never write inode->i_mtime/i_ctime locklessly.
 */
static void
test_1_external_callbacks_and_touch(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct inode *mp_inode;
	struct path mp_path;
	struct mount *ext_m;
	struct inode *ext_root;
	struct inode *child;
	struct inode_creation_request req;
	struct componentname cn1;
	struct componentname cn2;
	struct componentname cnd;
	struct stat st;
	struct cwdinfo ctx;
	struct path root_p;
	struct file *fp;
	struct dirent de;
	struct mut_worker_arg wargs[2];
	void *threads[2];
	void *barrier;
	int eof;
	int error;
	unsigned i;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	/* Creates /work/t1_mp on the ordinary root and mounts external there. */
	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t1_mp", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK_EQ(error, 0);
	CHECK(ext_m != NULL);
	if (ext_m == NULL) {
		path_release(&mp_path);
		return;
	}
	CHECK(ext_m->m_vfs_transaction_lock == NULL);
	CHECK(mount_namespace_gate_owned() == 0);

	ext_root = ext_m->m_root;
	/* Sets sentinel timestamps on ext_root to confirm inode_touch is skipped. */
	ext_root->i_mtime.tv_sec = 12345;
	ext_root->i_mtime.tv_nsec = 6789;
	ext_root->i_ctime.tv_sec = 12345;
	ext_root->i_ctime.tv_nsec = 6789;
	host_clock_set(2000000000, 111);

	/* Exercises create, lookup, getattr, setattr_unlocked, truncate_unlocked, open, readdir, rename, unlink, mkdir, rmdir. */
	make_comp(&cn1, "alpha");
	make_comp(&cn2, "beta");
	make_comp(&cnd, "sub");

	error = inode_creation_request_system(INODE_REG, 0644U, 1000U, 1000U, 0U, &req);
	CHECK(error == 0);
	child = NULL;
	error = inode_create(ext_root, &cn1, &req, &child);
	CHECK(error == 0);
	CHECK(child != NULL);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	/* Exercises lookup. */
	inode_release(child);
	child = NULL;
	error = inode_lookup(ext_root, &cn1, &child);
	CHECK(error == 0);
	CHECK(child != NULL);

	/* Exercises getattr. */
	kern_memset(&st, 0, sizeof(st));
	error = inode_getattr(child, &st);
	CHECK(error == 0);
	CHECK(st.st_ino == child->i_ino);

	/* Exercises setattr_unlocked (mode + mtime_now + size combined). */
	st.st_mode = 0600U;
	st.st_size = 4096;
	error = inode_setattr(child, &st,
			      INODE_ATTR_MODE | INODE_ATTR_MTIME_NOW | INODE_ATTR_SIZE);
	CHECK(error == 0);

	/* Exercises truncate_unlocked directly. */
	error = inode_truncate(child, 1024);
	CHECK(error == 0);
	inode_release(child);

	/* Exercises open and readdir through file.c. */
	path_init(&root_p);
	path_set(&root_p, root_m, root_m->m_root);
	error = cwdinfo_init(&ctx, &root_p);
	CHECK(error == 0);

	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t1_mp/alpha",
				 O_RDONLY, 0, &fp);
	CHECK(error == 0);
	CHECK(fp != NULL);
	error = file_close(fp);
	CHECK(error == 0);

	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t1_mp",
				 O_RDONLY | O_DIRECTORY, 0, &fp);
	CHECK(error == 0);
	eof = 0;
	error = file_readdir(fp, &de, &eof);
	CHECK(error == 0);
	CHECK(eof == 0);
	CHECK(kern_strcmp(de.d_name, "alpha") == 0);
	error = file_close(fp);
	CHECK(error == 0);

	/* Exercises rename, unlink, mkdir, and rmdir; verifies sentinel timestamps untouched. */
	host_clock_advance(10);
	error = inode_rename(ext_root, &cn1, ext_root, &cn2, 0U);
	CHECK(error == 0);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	host_clock_advance(10);
	error = inode_unlink(ext_root, &cn2);
	CHECK(error == 0);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	host_clock_advance(10);
	error = inode_creation_request_system(INODE_DIR, 0755U, 1000U, 1000U, 0U, &req);
	CHECK(error == 0);
	child = NULL;
	error = inode_mkdir(ext_root, &cnd, &req, &child);
	CHECK(error == 0);
	inode_release(child);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	host_clock_advance(10);
	error = inode_rmdir(ext_root, &cnd);
	CHECK(error == 0);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	/* Runs concurrent mutations from two threads to confirm zero TSan data race on ext_root timestamps. */
	host_barrier_init(&barrier, 2U);
	for (i = 0U; i < 2U; i++) {
		wargs[i].dir = ext_root;
		wargs[i].barrier = barrier;
		wargs[i].worker_id = i;
		wargs[i].iterations = 25U;
		wargs[i].error = 0;
		error = host_thread_create(&threads[i], mut_worker_fn, &wargs[i]);
		CHECK(error == 0);
	}
	for (i = 0U; i < 2U; i++) {
		host_thread_join(threads[i]);
		CHECK(wargs[i].error == 0);
	}
	host_barrier_destroy(barrier);
	CHECK(ext_root->i_mtime.tv_sec == 12345);
	CHECK(ext_root->i_ctime.tv_sec == 12345);

	/* Confirms every callback ran and NEVER held the gate or i_io_lock. */
	CHECK(ext_fs.lookup_calls > 0U);
	CHECK(ext_fs.create_calls > 0U);
	CHECK(ext_fs.mkdir_calls > 0U);
	CHECK(ext_fs.unlink_calls > 0U);
	CHECK(ext_fs.rmdir_calls > 0U);
	CHECK(ext_fs.rename_calls > 0U);
	CHECK(ext_fs.getattr_calls > 0U);
	CHECK(ext_fs.setattr_unlocked_calls > 0U);
	CHECK(ext_fs.setattr_calls == 0U);
	CHECK(ext_fs.truncate_unlocked_calls > 0U);
	CHECK(ext_fs.truncate_calls == 0U);
	CHECK(ext_fs.readdir_calls > 0U);
	CHECK(ext_fs.open_calls > 0U);
	CHECK(ext_fs.saw_gate_owned == 0U);
	CHECK(ext_fs.saw_io_lock_owned == 0U);

	cwdinfo_destroy(&ctx);
	path_release(&root_p);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 2: ordinary filesystems keep the transaction gate, rename flags == 0,
 * i_io_lock on setattr/truncate, inode_touch updates, and ST_LOCAL.
 */
static void
test_2_ordinary_unchanged(
	struct mount *root_m,
	struct path *work_dir)
{
	struct inode *dir;
	struct inode *child;
	struct inode_creation_request req;
	struct componentname cn1;
	struct componentname cn2;
	struct stat st;
	struct statvfs sv;
	int error;

	dir = work_dir->p_inode;
	ord_fs.saw_gate_owned = 0U;
	ord_fs.saw_gate_unowned = 0U;
	ord_fs.saw_io_lock_owned = 0U;
	ord_fs.saw_io_lock_unowned = 0U;
	ord_fs.last_rename_flags = 99U;

	host_clock_set(1800000000, 0);
	dir->i_mtime.tv_sec = 1;
	dir->i_ctime.tv_sec = 1;

	make_comp(&cn1, "ord_a");
	make_comp(&cn2, "ord_b");

	/* Create on ordinary filesystem must hold gate and touch timestamps. */
	error = inode_creation_request_system(INODE_REG, 0644U, 1000U, 1000U, 0U, &req);
	CHECK(error == 0);
	child = NULL;
	error = inode_create(dir, &cn1, &req, &child);
	CHECK(error == 0);
	CHECK(ord_fs.saw_gate_owned >= 1U);
	CHECK(ord_fs.saw_gate_unowned == 0U);
	CHECK(dir->i_mtime.tv_sec == 1800000000);
	CHECK(dir->i_ctime.tv_sec == 1800000000);

	/* Rename with RENAME_NOREPLACE must hold gate and pass flags == 0 to ordinary op. */
	ord_fs.saw_gate_owned = 0U;
	ord_fs.saw_gate_unowned = 0U;
	error = inode_rename(dir, &cn1, dir, &cn2, RENAME_NOREPLACE);
	CHECK(error == 0);
	CHECK(ord_fs.last_rename_flags == 0U);
	CHECK(ord_fs.saw_gate_owned >= 1U);
	CHECK(ord_fs.saw_gate_unowned == 0U);

	/* Setattr and truncate on ordinary filesystem must hold i_io_lock. */
	ord_fs.saw_io_lock_owned = 0U;
	ord_fs.saw_io_lock_unowned = 0U;
	kern_memset(&st, 0, sizeof(st));
	st.st_mode = 0600U;
	error = inode_setattr(child, &st, INODE_ATTR_MODE);
	CHECK(error == 0);
	CHECK(ord_fs.saw_io_lock_owned >= 1U);
	CHECK(ord_fs.saw_io_lock_unowned == 0U);

	ord_fs.saw_io_lock_owned = 0U;
	ord_fs.saw_io_lock_unowned = 0U;
	error = inode_truncate(child, 512);
	CHECK(error == 0);
	CHECK(ord_fs.saw_io_lock_owned >= 1U);
	CHECK(ord_fs.saw_io_lock_unowned == 0U);

	inode_release(child);

	/* Unlink on ordinary filesystem must hold gate. */
	ord_fs.saw_gate_owned = 0U;
	ord_fs.saw_gate_unowned = 0U;
	error = inode_unlink(dir, &cn2);
	CHECK(error == 0);
	CHECK(ord_fs.saw_gate_owned >= 1U);
	CHECK(ord_fs.saw_gate_unowned == 0U);

	/* Ordinary mount statvfs carries ST_LOCAL. */
	kern_memset(&sv, 0, sizeof(sv));
	error = mount_statvfs(root_m, &sv);
	CHECK(error == 0);
	CHECK((sv.f_flag & ST_LOCAL) != 0U);
}

/*
 * Test 3: mounting, binding, bind-sourcing, and overlay layering on EXTERNAL
 * all return EOPNOTSUPP without acquiring the namespace transaction gate.
 */
static void
test_3_forbid_on_external(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *sub_node;
	struct stub_node *ov_node;
	struct inode *mp_inode;
	struct inode *sub_inode;
	struct inode *ov_inode;
	struct path mp_path;
	struct path ext_root_path;
	struct path ext_sub_path;
	struct path ord_sub_path;
	struct mount *ext_m;
	struct overlay_mount_args args;
	struct statvfs sv;
	struct cwdinfo ctx;
	struct path root_p;
	unsigned ext_lookups_before;
	unsigned ord_creates_before;
	uint64_t before;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t3_mp", INODE_DIR, 0500U, 1000U, 1000U);
	ov_node = stub_node_add_locked(&ord_fs, 1U, "t3_ov", INODE_DIR,
				       0755U, 0U, 0U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);
	CHECK(ov_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	ov_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, ov_node, &ov_inode);
	CHECK(error == 0);
	path_init(&ord_sub_path);
	path_set(&ord_sub_path, root_m, ov_inode);
	inode_release(ov_inode);

	/* Adds a subdirectory inside the external mount. */
	host_mutex_lock_raw(ext_fs.mu);
	sub_node = stub_node_add_locked(&ext_fs, 1U, "inner", INODE_DIR,
					0755U, 1000U, 1000U);
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(sub_node != NULL);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	/* External statvfs must NOT set ST_LOCAL. */
	kern_memset(&sv, 0, sizeof(sv));
	error = mount_statvfs(ext_m, &sv);
	CHECK(error == 0);
	CHECK((sv.f_flag & ST_LOCAL) == 0U);

	path_init(&ext_root_path);
	path_set(&ext_root_path, ext_m, ext_m->m_root);

	sub_inode = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, sub_node, &sub_inode);
	CHECK(error == 0);
	path_init(&ext_sub_path);
	path_set(&ext_sub_path, ext_m, sub_inode);
	inode_release(sub_inode);

	/* 1. mount_at onto external directory -> EOPNOTSUPP, 0 gate locks. */
	before = host_gate_lock_count();
	error = mount_at("ordinary", &ext_root_path, "inner", 0, &sub_fs, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 2. mount_external onto external directory -> EOPNOTSUPP, 0 gate locks. */
	before = host_gate_lock_count();
	error = mount_external(&ext_sub_path, "external", MOUNT_NOSUID, &sub_fs, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 3. mount_bind_at onto external directory -> EOPNOTSUPP, 0 gate locks. */
	before = host_gate_lock_count();
	error = mount_bind_at(&ord_sub_path, &ext_root_path, "inner", NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 4. mount_bind_at from external source -> EOPNOTSUPP, 0 gate locks. */
	before = host_gate_lock_count();
	error = mount_bind_at(&ext_sub_path, work_dir, "t3_bind", NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 5. overlay_mount_at with external upper layer -> EOPNOTSUPP, 0 gate locks. */
	kern_memset(&args, 0, sizeof(args));
	args.upper = ext_root_path;
	args.lower = ord_sub_path;
	args.flags = OVERLAY_READ_WRITE;
	before = host_gate_lock_count();
	error = overlay_mount_at(root_m, "t3_ov", &args, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 6. overlay_mount_at with external lower layer -> EOPNOTSUPP, 0 gate locks. */
	kern_memset(&args, 0, sizeof(args));
	args.upper = ord_sub_path;
	args.lower = ext_root_path;
	args.flags = OVERLAY_READ_ONLY;
	before = host_gate_lock_count();
	error = overlay_mount_at(root_m, "t3_ov", &args, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 7. overlay_mount_at under external namespace root -> EOPNOTSUPP, 0 gate locks. */
	kern_memset(&args, 0, sizeof(args));
	args.upper = ord_sub_path;
	args.lower = *work_dir;
	args.flags = OVERLAY_READ_WRITE;
	before = host_gate_lock_count();
	error = overlay_mount_at(ext_m, "inner", &args, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 8. mount_context mounting on external directory -> EOPNOTSUPP, 0 gate locks. */
	path_init(&root_p);
	path_set(&root_p, root_m, root_m->m_root);
	error = cwdinfo_init(&ctx, &root_p);
	CHECK(error == 0);
	before = host_gate_lock_count();
	error = mount_context(&ctx, "ordinary", "/work/t3_mp/inner", 0, &sub_fs);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == before);

	/* 9. overlay_mount_impl via mount_context with external layer -> EOPNOTSUPP before any layer I/O. */
	kern_memset(&args, 0, sizeof(args));
	args.upper = ext_root_path;
	args.lower = ord_sub_path;
	args.flags = OVERLAY_READ_WRITE;
	ext_lookups_before = ext_fs.lookup_calls;
	error = mount_context(&ctx, "overlay", "/t3_ov", 0, &args);
	CHECK_EQ(error, EOPNOTSUPP);
	CHECK(ext_fs.lookup_calls == ext_lookups_before);

	args.upper = ord_sub_path;
	args.lower = ext_root_path;
	ext_lookups_before = ext_fs.lookup_calls;
	ord_creates_before = ord_fs.create_calls;
	error = mount_context(&ctx, "overlay", "/t3_ov", 0, &args);
	CHECK_EQ(error, EOPNOTSUPP);
	CHECK(ext_fs.lookup_calls == ext_lookups_before);
	/* Verifies overlay_journal_load never ran and created journal files on upper. */
	CHECK(ord_fs.create_calls == ord_creates_before);

	cwdinfo_destroy(&ctx);
	path_release(&root_p);
	path_release(&ext_sub_path);
	path_release(&ext_root_path);
	path_release(&ord_sub_path);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 4: filesystem_type->access runs before F_OK and superuser checks,
 * while ordinary filesystems keep their existing access rules.
 */
static void
test_4_access_hook(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *file_node;
	struct inode *mp_inode;
	struct inode *ext_file;
	struct inode *ord_file;
	struct path mp_path;
	struct mount *ext_m;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t4_mp", INODE_DIR, 0500U, 1000U, 1000U);
	file_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					 "t4_ord", INODE_REG, 0600U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);
	CHECK(file_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	ord_file = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, file_node, &ord_file);
	CHECK(error == 0);

	host_mutex_lock_raw(ext_fs.mu);
	file_node = stub_node_add_locked(&ext_fs, 1U, "secret", INODE_REG,
					 0777U, 1000U, 1000U);
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(file_node != NULL);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	ext_file = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, file_node, &ext_file);
	CHECK(error == 0);

	/* Owner succeeds on F_OK, R_OK, W_OK, X_OK. */
	CHECK(vfs_access(ext_file, &owner_cred, F_OK) == 0);
	CHECK(vfs_access(ext_file, &owner_cred, R_OK | W_OK | X_OK) == 0);

	/* Another user is refused on every check, including F_OK. */
	CHECK(vfs_access(ext_file, &other_cred, F_OK) == EACCES);
	CHECK(vfs_access(ext_file, &other_cred, R_OK) == EACCES);
	CHECK(vfs_access(ext_file, &other_cred, W_OK) == EACCES);
	CHECK(vfs_access(ext_file, &other_cred, X_OK) == EACCES);

	/* Superuser is also refused on every check, including F_OK. */
	CHECK(vfs_access(ext_file, &root_cred, F_OK) == EACCES);
	CHECK(vfs_access(ext_file, &root_cred, R_OK) == EACCES);
	CHECK(vfs_access(ext_file, &root_cred, W_OK) == EACCES);
	CHECK(vfs_access(ext_file, &root_cred, X_OK) == EACCES);

	/* Ordinary filesystem still permits superuser R_OK/W_OK and everyone F_OK. */
	CHECK(vfs_access(ord_file, &root_cred, F_OK) == 0);
	CHECK(vfs_access(ord_file, &root_cred, R_OK | W_OK) == 0);
	CHECK(vfs_access(ord_file, &root_cred, X_OK) == EACCES);
	CHECK(vfs_access(ord_file, &other_cred, F_OK) == 0);
	CHECK(vfs_access(ord_file, &other_cred, R_OK) == EACCES);
	CHECK(vfs_access(ord_file, &owner_cred, R_OK | W_OK) == 0);

	inode_release(ext_file);
	inode_release(ord_file);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 5: 100x mount_external/mount_unmount_external, mode 0500/0400/0000
 * targets, other mount root EOPNOTSUPP, reserve_mount EAGAIN 8 vs 9,
 * mount_external_update + mount_info_snapshot (no fs_getcwd on EXTERNAL),
 * busy EBUSY, wrong data ENOENT, and 2-thread concurrent unmount.
 */
static void
test_5_mount_external_lifecycle(
	struct mount *root_m,
	struct path *work_dir)
{
	static const mode_t modes[3] = { 0500U, 0400U, 0000U };
	static const char *const mode_names[3] = { "t5_m0500", "t5_m0400", "t5_m0000" };
	struct stub_node *mp_node;
	struct stub_node *decoy_node;
	struct stub_node *reg_node;
	struct stub_node *sub_mp_node;
	struct inode *mp_inode;
	struct inode *reg_inode;
	struct inode *sub_mp_inode;
	struct path mp_path;
	struct path reg_path;
	struct path root_path;
	struct path sub_root_path;
	struct mount *ext_m;
	struct mount *sub_m;
	struct kern_mount_info infos[MOUNT_MAX];
	struct unmount_worker_arg uargs[2];
	void *threads[2];
	void *barrier;
	unsigned base_mounts;
	unsigned base_mp_refs;
	unsigned base_root_refs;
	unsigned count;
	unsigned i;
	unsigned j;
	unsigned found_ext;
	unsigned successes;
	unsigned readdir_before;
	unsigned lookup_before;
	uint64_t gate_before;
	int other_tag;
	int error;

	test_thread.cred = &owner_cred;
	base_mounts = mount_count();

	/* 5a: 100 mount_external + mount_unmount_external cycles leak neither slots nor refs. */
	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t5_loop", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	base_mp_refs = refcount_load(&mp_path.p_inode->i_refs);
	base_root_refs = refcount_load(&root_m->m_refs);

	for (i = 0U; i < 100U; i++) {
		stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
		ext_m = NULL;
		error = mount_external(&mp_path, "external", MOUNT_NOSUID,
				       &ext_fs, &ext_m);
		CHECK(error == 0);
		error = mount_unmount_external(&ext_fs_type, &ext_fs);
		CHECK(error == 0);
	}
	namecache_purge_inode(mp_path.p_inode);
	namecache_purge_inode(work_dir->p_inode);
	CHECK(mount_count() == base_mounts);
	CHECK_EQ(refcount_load(&mp_path.p_inode->i_refs), base_mp_refs);
	CHECK_EQ(refcount_load(&root_m->m_refs), base_root_refs);
	path_release(&mp_path);

	/* 5b: directories with modes 0500, 0400, and 0000 all mount cleanly without X_OK. */
	for (i = 0U; i < 3U; i++) {
		host_mutex_lock_raw(ord_fs.mu);
		mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					       mode_names[i], INODE_DIR,
					       modes[i], 1000U, 1000U);
		host_mutex_unlock_raw(ord_fs.mu);
		CHECK(mp_node != NULL);

		mp_inode = NULL;
		error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
		CHECK(error == 0);
		path_init(&mp_path);
		path_set(&mp_path, root_m, mp_inode);
		inode_release(mp_inode);

		stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
		ext_m = NULL;
		error = mount_external(&mp_path, "external", MOUNT_NOSUID,
				       &ext_fs, &ext_m);
		CHECK(error == 0);
		CHECK(ext_m != NULL);
		error = mount_unmount_external(&ext_fs_type, &ext_fs);
		CHECK(error == 0);
		path_release(&mp_path);
	}

	/* 5c: non-directory -> ENOTDIR; root mount and sub-mount root -> EOPNOTSUPP with 0 gate locks. */
	host_mutex_lock_raw(ord_fs.mu);
	reg_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					"t5_reg", INODE_REG, 0644U, 1000U, 1000U);
	sub_mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					   "t5_sub", INODE_DIR, 0755U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(reg_node != NULL);
	CHECK(sub_mp_node != NULL);

	reg_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, reg_node, &reg_inode);
	CHECK(error == 0);
	path_init(&reg_path);
	path_set(&reg_path, root_m, reg_inode);
	inode_release(reg_inode);
	gate_before = host_gate_lock_count();
	error = mount_external(&reg_path, "external", MOUNT_NOSUID, &ext_fs, NULL);
	CHECK(error == ENOTDIR);
	CHECK(host_gate_lock_count() == gate_before);
	path_release(&reg_path);

	path_init(&root_path);
	path_set(&root_path, root_m, root_m->m_root);
	gate_before = host_gate_lock_count();
	error = mount_external(&root_path, "external", MOUNT_NOSUID, &ext_fs, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == gate_before);
	path_release(&root_path);

	stub_fs_reset(&sub_fs, 0, 1000U, 1000U);
	sub_m = NULL;
	error = mount_at("ordinary", work_dir, "t5_sub", 0, &sub_fs, &sub_m);
	CHECK(error == 0);
	CHECK(sub_m != NULL);
	path_init(&sub_root_path);
	path_set(&sub_root_path, sub_m, sub_m->m_root);
	gate_before = host_gate_lock_count();
	error = mount_external(&sub_root_path, "external", MOUNT_NOSUID, &ext_fs, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(host_gate_lock_count() == gate_before);
	path_release(&sub_root_path);
	sub_mp_inode = NULL;
	error = unmount("/work/t5_sub", 0);
	CHECK(error == 0);
	(void)sub_mp_inode;

	/* 5d: reserve_mount EAGAIN succeeds at 8 retries and returns EBUSY on the 9th EAGAIN. */
	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t5_eagain", INODE_DIR, 0500U, 1000U, 1000U);
	decoy_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					  "t5_decoy", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);
	CHECK(decoy_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	/* Prevents namecache from bypassing ord_fs lookup during EAGAIN injection. */
	work_dir->p_inode->i_flags |= INODE_NOCACHE_CHILDREN;
	namecache_purge_inode(work_dir->p_inode);

	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
	ord_fs.reserve_wrong_name = "t5_eagain";
	ord_fs.reserve_decoy_ino = decoy_node->ino;
	ord_fs.reserve_wrong_count = 8U;
	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);
	CHECK(ord_fs.reserve_wrong_count == 0U);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);

	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
	ord_fs.reserve_wrong_count = 9U;
	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == EBUSY);
	CHECK(ord_fs.reserve_wrong_count == 0U);
	CHECK(mount_count() == base_mounts);

	ord_fs.reserve_wrong_name = NULL;
	ord_fs.reserve_wrong_count = 0U;
	work_dir->p_inode->i_flags &= ~INODE_NOCACHE_CHILDREN;

	/* 5e: mount_external_update updates m_flags and m_label; snapshot avoids fs_getcwd on EXTERNAL. */
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	error = mount_external_update(&ext_fs_type, &ext_fs,
				      MOUNT_READ_ONLY | MOUNT_NOEXEC,
				      "cloud-drive");
	CHECK(error == 0);

	readdir_before = ext_fs.readdir_calls;
	lookup_before = ext_fs.lookup_calls;
	count = 0U;
	error = mount_info_snapshot(infos, MOUNT_MAX, &count);
	CHECK(error == 0);
	CHECK(ext_fs.readdir_calls == readdir_before);
	CHECK(ext_fs.lookup_calls == lookup_before);

	found_ext = 0U;
	for (i = 0U; i < count; i++) {
		if (kern_strcmp(infos[i].type, "external") == 0) {
			found_ext++;
			CHECK(kern_strcmp(infos[i].source, "cloud-drive") == 0);
			CHECK(kern_strcmp(infos[i].target, "/work/t5_eagain") == 0);
			CHECK((infos[i].flags & MOUNT_NOSUID) != 0U);
			CHECK((infos[i].flags & MOUNT_READ_ONLY) != 0U);
			CHECK((infos[i].flags & MOUNT_NOEXEC) != 0U);
		}
	}
	CHECK(found_ext == 1U);

	/* Clears READ_ONLY and changes label while preserving MOUNT_NOSUID. */
	error = mount_external_update(&ext_fs_type, &ext_fs, 0, "cloud-2");
	CHECK(error == 0);
	count = 0U;
	error = mount_info_snapshot(infos, MOUNT_MAX, &count);
	CHECK(error == 0);
	found_ext = 0U;
	for (i = 0U; i < count; i++) {
		if (kern_strcmp(infos[i].type, "external") == 0) {
			found_ext++;
			CHECK(kern_strcmp(infos[i].source, "cloud-2") == 0);
			CHECK((infos[i].flags & MOUNT_NOSUID) != 0U);
			CHECK((infos[i].flags & MOUNT_READ_ONLY) == 0U);
			CHECK((infos[i].flags & MOUNT_NOEXEC) == 0U);
		}
	}
	CHECK(found_ext == 1U);

	/* Wrong data returns ENOENT on update and unmount. */
	other_tag = 0;
	CHECK(mount_external_update(&ext_fs_type, &other_tag, 0, "nope") == ENOENT);
	CHECK(mount_unmount_external(&ext_fs_type, &other_tag) == ENOENT);

	/* Busy external mount returns EBUSY until the extra reference is dropped. */
	mount_ref(ext_m);
	CHECK(mount_unmount_external(&ext_fs_type, &ext_fs) == EBUSY);
	mount_release(ext_m);
	CHECK(mount_unmount_external(&ext_fs_type, &ext_fs) == 0);
	CHECK(mount_count() == base_mounts);

	/* 5f: two threads concurrently unmounting the same mount yield exactly one success. */
	host_barrier_init(&barrier, 2U);
	for (j = 0U; j < 20U; j++) {
		stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
		ext_m = NULL;
		error = mount_external(&mp_path, "external", MOUNT_NOSUID,
				       &ext_fs, &ext_m);
		CHECK(error == 0);

		for (i = 0U; i < 2U; i++) {
			uargs[i].type = &ext_fs_type;
			uargs[i].data = &ext_fs;
			uargs[i].barrier = barrier;
			uargs[i].result = -1;
			error = host_thread_create(&threads[i],
						   unmount_worker_fn,
						   &uargs[i]);
			CHECK(error == 0);
		}
		for (i = 0U; i < 2U; i++)
			host_thread_join(threads[i]);

		successes = 0U;
		for (i = 0U; i < 2U; i++) {
			if (uargs[i].result == 0)
				successes++;
			else
				CHECK(uargs[i].result == ENOENT ||
				      uargs[i].result == EBUSY);
		}
		CHECK(successes == 1U);
		CHECK(mount_count() == base_mounts);
	}
	host_barrier_destroy(barrier);
	path_release(&mp_path);
}

/*
 * Test 6: mount failure (type->mount returning ENOMEM) cleans up slots and refs.
 */
static void
test_6_mount_failure_cleanup(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct inode *mp_inode;
	struct path mp_path;
	struct mount *ext_m;
	unsigned base_mounts;
	unsigned base_mp_refs;
	unsigned base_root_refs;
	int error;

	test_thread.cred = &owner_cred;
	base_mounts = mount_count();

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t6_fail", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	base_mp_refs = refcount_load(&mp_path.p_inode->i_refs);
	base_root_refs = refcount_load(&root_m->m_refs);

	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);
	ext_fs.mount_fail_error = ENOMEM;
	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == ENOMEM);
	CHECK(ext_m == NULL);
	namecache_purge_inode(mp_path.p_inode);
	namecache_purge_inode(work_dir->p_inode);
	CHECK(mount_count() == base_mounts);
	CHECK_EQ(refcount_load(&mp_path.p_inode->i_refs), base_mp_refs);
	CHECK_EQ(refcount_load(&root_m->m_refs), base_root_refs);

	/* Subsequent mount on the same directory succeeds after cleanup. */
	ext_fs.mount_fail_error = 0;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);
	CHECK(ext_m != NULL);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	CHECK(mount_count() == base_mounts);
	path_release(&mp_path);
}

/*
 * Test 7: O_TRUNC skips pre-open truncate when truncate_unlocked is set,
 * and still runs pre-open truncate before f_ops->open on ordinary mounts.
 */
static void
test_7_otrunc_behavior(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *ord_reg;
	struct stub_node *ext_reg;
	struct inode *mp_inode;
	struct path mp_path;
	struct path root_p;
	struct mount *ext_m;
	struct cwdinfo ctx;
	struct file *fp;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t7_mp", INODE_DIR, 0500U, 1000U, 1000U);
	ord_reg = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t7_ordreg", INODE_REG, 0644U, 1000U, 1000U);
	if (ord_reg != NULL)
		ord_reg->size = 4096;
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);
	CHECK(ord_reg != NULL);

	host_mutex_lock_raw(ext_fs.mu);
	ext_reg = stub_node_add_locked(&ext_fs, 1U, "t7_extreg", INODE_REG,
				       0644U, 1000U, 1000U);
	if (ext_reg != NULL)
		ext_reg->size = 4096;
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(ext_reg != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	path_init(&root_p);
	path_set(&root_p, root_m, root_m->m_root);
	error = cwdinfo_init(&ctx, &root_p);
	CHECK(error == 0);

	/* External file with truncate_unlocked: no truncate before open, O_TRUNC passed to open. */
	ext_fs.truncate_unlocked_calls = 0U;
	ext_fs.truncate_calls = 0U;
	ext_fs.open_calls = 0U;
	ext_fs.last_open_flags = 0;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t7_mp/t7_extreg",
				 O_WRONLY | O_TRUNC, 0, &fp);
	CHECK(error == 0);
	CHECK(fp != NULL);
	CHECK(ext_fs.truncate_unlocked_calls == 0U);
	CHECK(ext_fs.truncate_calls == 0U);
	CHECK(ext_fs.open_calls == 1U);
	CHECK((ext_fs.last_open_flags & O_TRUNC) != 0);
	error = file_close(fp);
	CHECK(error == 0);

	/* Ordinary file: pre-open truncate runs before f_ops->open. */
	ord_fs.truncate_calls = 0U;
	ord_fs.open_calls = 0U;
	ord_fs.last_trunc_seq = 0U;
	ord_fs.last_open_seq = 0U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t7_ordreg",
				 O_WRONLY | O_TRUNC, 0, &fp);
	CHECK(error == 0);
	CHECK(fp != NULL);
	CHECK(ord_fs.truncate_calls == 1U);
	CHECK(ord_fs.open_calls == 1U);
	CHECK(ord_fs.last_trunc_seq > 0U);
	CHECK(ord_fs.last_open_seq > ord_fs.last_trunc_seq);
	error = file_close(fp);
	CHECK(error == 0);

	cwdinfo_destroy(&ctx);
	path_release(&root_p);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 8: RENAME_NOREPLACE reaches external rename op, and inode_is_ancestor
 * permits 4096 parent steps while returning ELOOP at 4097 steps or cycles.
 */
static void
test_8_rename_flags_and_ancestor_depth(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *other_node;
	struct stub_node synthetic;
	struct inode *mp_inode;
	struct inode *other_dir;
	struct inode *deep_dir;
	struct inode *child;
	struct path mp_path;
	struct mount *ext_m;
	struct inode_creation_request req;
	struct componentname cn1;
	struct componentname cn2;
	int ancestor;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t8_mp", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	host_mutex_lock_raw(ext_fs.mu);
	other_node = stub_node_add_locked(&ext_fs, 1U, "other", INODE_DIR,
					  0755U, 1000U, 1000U);
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(other_node != NULL);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	/* RENAME_NOREPLACE is forwarded verbatim to external rename callback. */
	make_comp(&cn1, "src");
	make_comp(&cn2, "dst");
	error = inode_creation_request_system(INODE_REG, 0644U, 1000U, 1000U, 0U, &req);
	CHECK(error == 0);
	child = NULL;
	error = inode_create(ext_m->m_root, &cn1, &req, &child);
	CHECK(error == 0);
	inode_release(child);

	ext_fs.last_rename_flags = 0U;
	error = inode_rename(ext_m->m_root, &cn1, ext_m->m_root, &cn2,
			     RENAME_NOREPLACE);
	CHECK(error == 0);
	CHECK(ext_fs.last_rename_flags == RENAME_NOREPLACE);

	/* 4096 parent steps: reaches root without ELOOP. */
	other_dir = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, other_node, &other_dir);
	CHECK(error == 0);

	/*
	 * SYNTH_CHAIN_BASE + 4095 walks:
	 *   BASE+4095 -> BASE+4094 -> ... -> BASE (4095 steps) -> 1 (root, 4096th step).
	 */
	kern_memset(&synthetic, 0, sizeof(synthetic));
	synthetic.ino = SYNTH_CHAIN_BASE + 4095U;
	synthetic.parent_ino = 1U;
	synthetic.type = INODE_DIR;
	synthetic.mode = S_IFDIR | 0755U;
	synthetic.uid = 1000U;
	synthetic.gid = 1000U;
	synthetic.alive = 1;
	deep_dir = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, &synthetic, &deep_dir);
	CHECK(error == 0);

	ancestor = -1;
	error = inode_is_ancestor(ext_m->m_root, deep_dir, &ancestor);
	CHECK(error == 0);
	CHECK(ancestor == 1);

	ancestor = -1;
	error = inode_is_ancestor(other_dir, deep_dir, &ancestor);
	CHECK(error == 0);
	CHECK(ancestor == 0);
	inode_release(deep_dir);

	/*
	 * SYNTH_CHAIN_BASE + 4096 takes 4097 steps to reach root -> ELOOP.
	 */
	synthetic.ino = SYNTH_CHAIN_BASE + 4096U;
	deep_dir = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, &synthetic, &deep_dir);
	CHECK(error == 0);

	ancestor = -1;
	error = inode_is_ancestor(other_dir, deep_dir, &ancestor);
	CHECK(error == ELOOP);

	ancestor = -1;
	error = inode_is_ancestor(ext_m->m_root, deep_dir, &ancestor);
	CHECK(error == ELOOP);
	inode_release(deep_dir);

	/* Infinite synthetic parent chain (fresh parent on every "..") -> ELOOP. */
	ext_fs.synth_chain_infinite = 1;
	synthetic.ino = SYNTH_CHAIN_INFINITE;
	deep_dir = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, &synthetic, &deep_dir);
	CHECK(error == 0);
	ancestor = -1;
	error = inode_is_ancestor(other_dir, deep_dir, &ancestor);
	CHECK(error == ELOOP);
	inode_release(deep_dir);
	ext_fs.synth_chain_infinite = 0;

	inode_release(other_dir);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 9: find_child_name matches EXTERNAL children by d_ino without lookup,
 * and 4 threads x 100,000 inode_dir_changed() calls advance i_dirseq by
 * exactly 400,000 while concurrent find_child_name reads safely under TSan.
 */
static void
test_9_dirseq_and_find_child_name(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *sib1;
	struct stub_node *sib2;
	struct stub_node *child_node;
	struct inode *mp_inode;
	struct inode *child_inode;
	struct path mp_path;
	struct path root_p;
	struct mount *ext_m;
	struct cwdinfo ctx;
	struct dirseq_worker_arg wargs[4];
	struct getcwd_reader_arg rarg;
	void *writers[4];
	void *reader;
	void *barrier;
	volatile unsigned stop_reader;
	uint64_t seq_before;
	uint64_t seq_after;
	unsigned lookup_before;
	char buf[256];
	unsigned i;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t9_mp", INODE_DIR, 0500U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	host_mutex_lock_raw(ext_fs.mu);
	sib1 = stub_node_add_locked(&ext_fs, 1U, "sib_a", INODE_DIR,
				    0755U, 1000U, 1000U);
	sib2 = stub_node_add_locked(&ext_fs, 1U, "sib_b", INODE_REG,
				    0644U, 1000U, 1000U);
	child_node = stub_node_add_locked(&ext_fs, 1U, "target_dir", INODE_DIR,
					  0755U, 1000U, 1000U);
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(sib1 != NULL);
	CHECK(sib2 != NULL);
	CHECK(child_node != NULL);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	child_inode = NULL;
	error = stub_materialize_inode(ext_m, &ext_fs, child_node, &child_inode);
	CHECK(error == 0);

	path_init(&root_p);
	path_set(&root_p, root_m, root_m->m_root);
	error = cwdinfo_init(&ctx, &root_p);
	CHECK(error == 0);
	path_release(&ctx.cwd);
	path_set(&ctx.cwd, ext_m, child_inode);

	/* Verifies find_child_name resolves target_dir using only 1 lookup (for ".."), zero child lookups. */
	lookup_before = ext_fs.lookup_calls;
	error = fs_getcwd(&ctx, buf, sizeof(buf));
	CHECK(error == 0);
	CHECK(kern_strcmp(buf, "/work/t9_mp/target_dir") == 0);
	CHECK(ext_fs.lookup_calls == lookup_before + 1U);

	/* 4 writer threads x 100,000 inode_dir_changed() + 1 concurrent find_child_name reader. */
	seq_before = atomic_u64_load_acquire(&ext_m->m_root->i_dirseq);
	stop_reader = 0U;
	host_barrier_init(&barrier, 5U);
	for (i = 0U; i < 4U; i++) {
		wargs[i].dir = ext_m->m_root;
		wargs[i].barrier = barrier;
		wargs[i].iterations = 100000U;
		error = host_thread_create(&writers[i], dirseq_worker_fn, &wargs[i]);
		CHECK(error == 0);
	}
	rarg.ctx = &ctx;
	rarg.barrier = barrier;
	rarg.stop = &stop_reader;
	rarg.iterations = 0U;
	rarg.error = 0;
	error = host_thread_create(&reader, getcwd_reader_fn, &rarg);
	CHECK(error == 0);

	for (i = 0U; i < 4U; i++)
		host_thread_join(writers[i]);
	atomic_raw_store_release(&stop_reader, 1U);
	host_thread_join(reader);
	host_barrier_destroy(barrier);

	seq_after = atomic_u64_load_acquire(&ext_m->m_root->i_dirseq);
	CHECK(seq_after == seq_before + 400000ULL);
	CHECK(rarg.error == 0);
	CHECK(rarg.iterations > 0U);

	/* Verifies UINT64_MAX wraps cleanly back to 1. */
	atomic_u64_store_release(&ext_m->m_root->i_dirseq, UINT64_MAX);
	inode_dir_changed(ext_m->m_root);
	CHECK(atomic_u64_load_acquire(&ext_m->m_root->i_dirseq) == 1ULL);

	inode_release(child_inode);
	cwdinfo_destroy(&ctx);
	path_release(&root_p);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}

/*
 * Test 10: ESTALE retries up to 8 times on EXTERNAL mounts (9th returns ENOENT)
 * in namei_path_at and file_openat_common (lookup, create, O_TRUNC, open,
 * an O_CREAT and O_EXCL file gone before its OPEN), while non-EXTERNAL
 * ESTALE returns ESTALE without retrying.
 */
static void
test_10_estale_retries(
	struct mount *root_m,
	struct path *work_dir)
{
	struct stub_node *mp_node;
	struct stub_node *ext_sub;
	struct stub_node *ext_file;
	struct stub_node *ext_leg;
	struct stub_node *ord_file;
	struct inode *mp_inode;
	struct path mp_path;
	struct path root_p;
	struct path found;
	struct mount *ext_m;
	struct cwdinfo ctx;
	struct file *fp;
	unsigned calls_before;
	unsigned creates_before;
	int error;

	test_thread.cred = &owner_cred;
	stub_fs_reset(&ext_fs, 1, 1000U, 1000U);

	host_mutex_lock_raw(ord_fs.mu);
	mp_node = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
				       "t10_mp", INODE_DIR, 0500U, 1000U, 1000U);
	ord_file = stub_node_add_locked(&ord_fs, work_dir->p_inode->i_ino,
					"t10_ord", INODE_REG, 0644U, 1000U, 1000U);
	host_mutex_unlock_raw(ord_fs.mu);
	CHECK(mp_node != NULL);
	CHECK(ord_file != NULL);

	host_mutex_lock_raw(ext_fs.mu);
	ext_sub = stub_node_add_locked(&ext_fs, 1U, "sub", INODE_DIR,
				       0755U, 1000U, 1000U);
	ext_file = stub_node_add_locked(&ext_fs, ext_sub->ino, "item", INODE_REG,
					0644U, 1000U, 1000U);
	ext_leg = stub_node_add_locked(&ext_fs, 1U, "legacy", INODE_REG,
				       0644U, 1000U, 1000U);
	if (ext_leg != NULL) {
		ext_leg->size = 2048;
		ext_leg->legacy_truncate = 1;
	}
	host_mutex_unlock_raw(ext_fs.mu);
	CHECK(ext_sub != NULL);
	CHECK(ext_file != NULL);
	CHECK(ext_leg != NULL);

	mp_inode = NULL;
	error = stub_materialize_inode(root_m, &ord_fs, mp_node, &mp_inode);
	CHECK(error == 0);
	path_init(&mp_path);
	path_set(&mp_path, root_m, mp_inode);
	inode_release(mp_inode);

	ext_m = NULL;
	error = mount_external(&mp_path, "external", MOUNT_NOSUID, &ext_fs, &ext_m);
	CHECK(error == 0);

	path_init(&root_p);
	path_set(&root_p, root_m, root_m->m_root);
	error = cwdinfo_init(&ctx, &root_p);
	CHECK(error == 0);

	/* 10a: namei_path_at lookup ESTALE 8 times -> succeeds on 9th; 9 times -> ENOENT. */
	ext_fs.lookup_estale_count = 8U;
	path_init(&found);
	error = namei_path_at(&ctx, "/work/t10_mp/sub/item", &found);
	CHECK(error == 0);
	CHECK(ext_fs.lookup_estale_count == 0U);
	CHECK(found.p_inode != NULL && found.p_inode->i_ino == ext_file->ino);
	path_release(&found);

	ext_fs.lookup_estale_count = 9U;
	path_init(&found);
	error = namei_path_at(&ctx, "/work/t10_mp/sub/item", &found);
	CHECK(error == ENOENT);
	CHECK(ext_fs.lookup_estale_count == 0U);

	/* 10b: namei_path_at ".." lookup ESTALE 8 times -> succeeds; 9 times -> ENOENT. */
	ext_fs.dotdot_estale_count = 8U;
	path_init(&found);
	error = namei_path_at(&ctx, "/work/t10_mp/sub/../sub/item", &found);
	CHECK(error == 0);
	CHECK(ext_fs.dotdot_estale_count == 0U);
	path_release(&found);

	ext_fs.dotdot_estale_count = 9U;
	path_init(&found);
	error = namei_path_at(&ctx, "/work/t10_mp/sub/../sub/item", &found);
	CHECK(error == ENOENT);
	CHECK(ext_fs.dotdot_estale_count == 0U);

	/* 10c: file_openat_cred open() ESTALE 8 times -> succeeds; 9 times -> ENOENT. */
	ext_fs.open_estale_count = 8U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/sub/item",
				 O_RDONLY, 0, &fp);
	CHECK(error == 0);
	CHECK(ext_fs.open_estale_count == 0U);
	error = file_close(fp);
	CHECK(error == 0);

	ext_fs.open_estale_count = 9U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/sub/item",
				 O_RDONLY, 0, &fp);
	CHECK(error == ENOENT);
	CHECK(ext_fs.open_estale_count == 0U);

	/* 10d: O_CREAT CREATE->OPEN ESTALE 8 times (re-creating after unlink) -> succeeds; 9 -> ENOENT. */
	ext_fs.open_estale_count = 8U;
	ext_fs.open_estale_unlink_on_fail = 1;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/created_ok",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == 0);
	CHECK(ext_fs.open_estale_count == 0U);
	error = file_close(fp);
	CHECK(error == 0);

	ext_fs.open_estale_count = 9U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/created_fail",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == ENOENT);
	CHECK(ext_fs.open_estale_count == 0U);

	/*
	 * 10e: a name an O_CREAT|O_EXCL open made that leaves before the OPEN
	 * (ESTALE) is reported as ENOENT and not made again; without O_EXCL the
	 * open goes back to the head of the path and makes it again.
	 */
	ext_fs.open_estale_count = 1U;
	creates_before = ext_fs.create_calls;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/excl_gone",
				 O_CREAT | O_EXCL | O_RDWR, 0644U, &fp);
	CHECK(error == ENOENT);
	CHECK(ext_fs.open_estale_count == 0U);
	CHECK(ext_fs.create_calls == creates_before + 1U);

	ext_fs.open_estale_count = 1U;
	creates_before = ext_fs.create_calls;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/made_again",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == 0);
	CHECK(ext_fs.open_estale_count == 0U);
	CHECK(ext_fs.create_calls == creates_before + 2U);
	error = file_close(fp);
	CHECK(error == 0);
	ext_fs.open_estale_unlink_on_fail = 0;

	/* O_CREAT|O_EXCL does not retry EEXIST. */
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/excl_ok",
				 O_CREAT | O_EXCL | O_RDWR, 0644U, &fp);
	CHECK(error == 0);
	error = file_close(fp);
	CHECK(error == 0);

	calls_before = ext_fs.lookup_calls;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/excl_ok",
				 O_CREAT | O_EXCL | O_RDWR, 0644U, &fp);
	CHECK(error == EEXIST);
	CHECK(ext_fs.lookup_calls == calls_before + 1U);

	/* 10f: O_CREAT where inode_create itself returns ESTALE 8 times -> succeeds; 9 -> ENOENT. */
	ext_fs.create_estale_count = 8U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/cr_estale_ok",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == 0);
	CHECK(ext_fs.create_estale_count == 0U);
	error = file_close(fp);
	CHECK(error == 0);

	ext_fs.create_estale_count = 9U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/cr_estale_fail",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == ENOENT);
	CHECK(ext_fs.create_estale_count == 0U);

	/* 10g: O_TRUNC returning ESTALE on external mount retries 8 times -> succeeds; 9 -> ENOENT. */
	ext_fs.trunc_estale_count = 8U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/legacy",
				 O_WRONLY | O_TRUNC, 0, &fp);
	CHECK(error == 0);
	CHECK(ext_fs.trunc_estale_count == 0U);
	error = file_close(fp);
	CHECK(error == 0);

	ext_fs.trunc_estale_count = 9U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_mp/legacy",
				 O_WRONLY | O_TRUNC, 0, &fp);
	CHECK(error == ENOENT);
	CHECK(ext_fs.trunc_estale_count == 0U);

	/* 10h: Non-EXTERNAL (ordinary) ESTALE is returned directly as ESTALE with zero retries. */
	work_dir->p_inode->i_flags |= INODE_NOCACHE_CHILDREN;
	namecache_purge_inode(work_dir->p_inode);

	ord_fs.lookup_estale_count = 2U;
	path_init(&found);
	error = namei_path_at(&ctx, "/work/t10_ord", &found);
	CHECK(error == ESTALE);
	CHECK(ord_fs.lookup_estale_count == 1U);
	ord_fs.lookup_estale_count = 0U;

	ord_fs.open_estale_count = 2U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_ord",
				 O_RDONLY, 0, &fp);
	CHECK(error == ESTALE);
	CHECK(ord_fs.open_estale_count == 1U);
	ord_fs.open_estale_count = 0U;

	ord_fs.create_estale_count = 2U;
	fp = NULL;
	error = file_openat_cred(&ctx, &owner_cred, "/work/t10_ord_new",
				 O_CREAT | O_RDWR, 0644U, &fp);
	CHECK(error == ESTALE);
	CHECK(ord_fs.create_estale_count == 1U);
	ord_fs.create_estale_count = 0U;

	work_dir->p_inode->i_flags &= ~INODE_NOCACHE_CHILDREN;

	cwdinfo_destroy(&ctx);
	path_release(&root_p);
	error = mount_unmount_external(&ext_fs_type, &ext_fs);
	CHECK(error == 0);
	path_release(&mp_path);
}
