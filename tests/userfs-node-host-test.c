/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the names and attributes of a userfs mount: LOOKUP and
 * GETATTR against a daemon thread, the short use of an answer's attributes,
 * the checks on what the daemon gives, and the life of the nodes.
 *
 * The expected values come from the design of userfs, not from the code.
 */

#include "kern/cred.h"
#include "kern/vfs.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/kcrt.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include "kern/pmem.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/waitq.h"
#include "kern/fs/userfs-internal.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/stat.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "tests/userfs-host-stubs.h"

#define ORD_NODE_MAX		32U
#define TREE_NODE_MAX		16U
#define MANY_FIRST_NODE		1000U
#define MANY_COUNT		1000U
#define OWNER_UID		1000U

#ifdef KERN_USER_ABI_LP64
#define SIZE_FITS_3G		1
#else
#define SIZE_FITS_3G		0
#endif

#define THREE_GIB		(3ULL << 30)
#define HUGE_BLOCKS		(1ULL << 40)

struct ord_node {
	ino_t ino;
	ino_t parent_ino;
	enum inode_type type;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	const char *name;
};

/* One node of the daemon's tree. */
struct tree_node {
	uint64_t id;
	uint64_t parent;
	const char *name;
	uint32_t mode;
	uint64_t size;
	uint64_t blocks;
};

/* The daemon thread and what the test tells it to do. */
struct daemon_state {
	struct file *devf;
	struct userfs_connection *conn;
	void *thread;
	unsigned lookups;
	unsigned getattrs;
	unsigned fail_left;
	int fail_error;
	unsigned bump_sequence;
	unsigned override_armed;
	struct userfs_attr override;
	unsigned generate_many;
};

struct test_env {
	struct mount *root_m;
	struct path work_dir;
	struct cwdinfo ctx;
	struct ucred owner_cred;
	struct ucred other_cred;
	struct ucred root_cred;
	struct process daemon_proc;
	struct process app_proc;
	struct process other_proc;
	struct process root_proc;
	struct thread main_thr;
	struct mount *mp;
	unsigned setup_allocs;
};

/* One thread of the race for the inode of one node. */
struct race_arg {
	struct mount *mountp;
	struct userfs_attr attr;
	struct inode *inode;
	int error;
};

static unsigned test_checks;
static unsigned test_failures;
static struct ord_node ord_nodes[ORD_NODE_MAX];
static unsigned ord_count;
static struct test_env g_env;
static struct daemon_state g_daemon;
static struct tree_node tree[TREE_NODE_MAX];
static unsigned tree_count;

/* Set while the test watches inode_alloc(): the lock that must be free, and a barrier. */
static struct userfs_connection *alloc_watch_conn;
static void *alloc_barrier;
static unsigned alloc_held_node_lock;
static unsigned alloc_watched_calls;

/* Required by file_pool_init() in host builds. */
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

static void check_cond(int cond, const char *expr, int line);
static void check_eq_u64(uint64_t actual, uint64_t expected, const char *expr, int line);
static int ord_mount(struct mount *mountp);
static void ord_unmount(struct mount *mountp);
static int ord_lookup(struct inode *dir, const struct componentname *name, struct inode **result);
static int ord_materialize(struct mount *mountp, struct ord_node *node, struct inode **out);
static int ord_file_readdir(struct file *file, struct dirent *entry, int *eof);

#define CHECK(expr) check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b) check_eq_u64((uint64_t)(a), (uint64_t)(b), #a " == " #b, __LINE__)

static const struct inode_ops ord_inode_ops = {
	.lookup = ord_lookup,
};

/* getcwd walks the parents by reading them, to name the mount point. */
static const struct file_ops ord_file_ops = {
	.readdir = ord_file_readdir,
};

static const struct filesystem_type ord_fs_type = {
	.fs_name = "ordinary",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = ord_mount,
	.unmount = ord_unmount,
};

int __real_inode_alloc(struct mount *mountp, struct inode **result);
int __wrap_inode_alloc(struct mount *mountp, struct inode **result);

/* The linker sends every call of inode_alloc() here. */
int
__wrap_inode_alloc(
	struct mount *mountp,
	struct inode **result)
{
	if (alloc_watch_conn != NULL && mountp != NULL && mountp->m_data == alloc_watch_conn) {
		__atomic_add_fetch(&alloc_watched_calls, 1U, __ATOMIC_SEQ_CST);
		if (mutex_owned(&alloc_watch_conn->node_lock) != 0)
			__atomic_add_fetch(&alloc_held_node_lock, 1U, __ATOMIC_SEQ_CST);
		if (alloc_barrier != NULL)
			userfs_stub_barrier_wait(alloc_barrier);
	}
	return __real_inode_alloc(mountp, result);
}

static void
check_cond(
	int cond,
	const char *expr,
	int line)
{
	test_checks++;
	if (cond == 0) {
		userfs_stub_printf("FAIL %s:%d: %s\n", __FILE__, line, expr);
		test_failures++;
	}
}

static void
check_eq_u64(
	uint64_t actual,
	uint64_t expected,
	const char *expr,
	int line)
{
	test_checks++;
	if (actual != expected) {
		userfs_stub_printf("FAIL %s:%d: %s (got %llu, expected %llu)\n",
				   __FILE__, line, expr,
				   (unsigned long long)actual,
				   (unsigned long long)expected);
		test_failures++;
	}
}

/* The ordinary file system under the mount point: a root, "work" and "work/mp". */
static struct ord_node *
ord_add(
	ino_t parent_ino,
	const char *name,
	mode_t mode,
	uid_t uid)
{
	struct ord_node *node;

	node = &ord_nodes[ord_count];
	node->ino = (ino_t)(ord_count + 1U);
	node->parent_ino = parent_ino;
	node->type = INODE_DIR;
	node->mode = S_IFDIR | mode;
	node->uid = uid;
	node->gid = uid;
	node->name = name;
	ord_count++;
	return node;
}

static int
ord_materialize(
	struct mount *mountp,
	struct ord_node *node,
	struct inode **out)
{
	struct inode *inode;
	int error;

	error = inode_get(mountp, node->ino, out);
	if (error == 0)
		return 0;

	error = inode_alloc(mountp, &inode);
	if (error != 0)
		return error;
	inode->i_type = node->type;
	inode_set_number(inode, node->ino);
	inode->i_op = &ord_inode_ops;
	inode->i_fop = &ord_file_ops;
	inode->i_mode = node->mode;
	inode->i_uid = node->uid;
	inode->i_gid = node->gid;
	inode->i_linkcount = 2U;
	inode->i_data = node;
	*out = inode;
	return 0;
}

static int
ord_mount(
	struct mount *mountp)
{
	struct inode *root;
	int error;

	error = ord_materialize(mountp, &ord_nodes[0], &root);
	if (error != 0)
		return error;
	root->i_flags |= INODE_ROOT;
	mountp->m_root = root;
	return 0;
}

static void
ord_unmount(
	struct mount *mountp)
{
	(void)mountp;
}

static int
ord_lookup(
	struct inode *dir,
	const struct componentname *name,
	struct inode **result)
{
	struct ord_node *node;
	unsigned i;

	/* getcwd walks up with "..". */
	if (name->cn_namelen == 2U && kern_memcmp(name->cn_nameptr, "..", 2U) == 0) {
		node = (struct ord_node *)dir->i_data;
		return ord_materialize(dir->i_mount, &ord_nodes[node->parent_ino - 1U], result);
	}

	for (i = 0U; i < ord_count; i++) {
		if (ord_nodes[i].parent_ino == dir->i_ino &&
		    ord_nodes[i].ino != dir->i_ino &&
		    kern_strlen(ord_nodes[i].name) == name->cn_namelen &&
		    kern_memcmp(ord_nodes[i].name, name->cn_nameptr, name->cn_namelen) == 0)
			return ord_materialize(dir->i_mount, &ord_nodes[i], result);
	}
	return ENOENT;
}

static int
ord_file_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	unsigned i;
	unsigned seen;

	*eof = 0;
	seen = 0U;
	for (i = 1U; i < ord_count; i++) {
		if (ord_nodes[i].parent_ino != file->f_inode->i_ino)
			continue;
		if (seen == (unsigned)file->f_offset) {
			kern_memset(entry, 0, sizeof(*entry));
			entry->d_ino = ord_nodes[i].ino;
			entry->d_type = ord_nodes[i].type;
			kern_strcpy(entry->d_name, ord_nodes[i].name);
			file->f_offset++;
			return 0;
		}
		seen++;
	}
	*eof = 1;
	return 0;
}

/* Adds a node to the daemon's tree. */
static struct tree_node *
tree_add(
	uint64_t id,
	uint64_t parent,
	const char *name,
	uint32_t mode,
	uint64_t size)
{
	struct tree_node *node;

	node = &tree[tree_count];
	node->id = id;
	node->parent = parent;
	node->name = name;
	node->mode = mode;
	node->size = size;
	node->blocks = (size + 511U) / 512U;
	tree_count++;
	return node;
}

static struct tree_node *
tree_by_id(
	uint64_t id)
{
	unsigned i;

	for (i = 0U; i < tree_count; i++) {
		if (tree[i].id == id)
			return &tree[i];
	}
	return NULL;
}

static struct tree_node *
tree_child(
	uint64_t parent,
	const char *name)
{
	unsigned i;

	for (i = 0U; i < tree_count; i++) {
		if (tree[i].parent == parent && kern_strcmp(tree[i].name, name) == 0)
			return &tree[i];
	}
	return NULL;
}

static void
fill_attr(
	struct userfs_attr *attr,
	uint64_t id,
	uint32_t mode,
	uint64_t size,
	uint64_t blocks)
{
	kern_memset(attr, 0, sizeof(*attr));
	attr->node = id;
	attr->mode = mode;
	attr->size = size;
	attr->blocks = blocks;
	attr->nlink = 1U;
	attr->atime = 1111;
	attr->mtime = 2222;
	attr->ctime = 3333;
	attr->atime_nsec = 11U;
	attr->mtime_nsec = 22U;
	attr->ctime_nsec = 33U;
}

/* Answers one request from the tree, honouring what the test asked for. */
static void
daemon_answer(
	struct daemon_state *daemon,
	const struct userfs_request *request,
	const char *name,
	struct userfs_reply *reply)
{
	struct tree_node *node;
	uint64_t number;
	unsigned long irq;
	unsigned i;

	kern_memset(reply, 0, sizeof(*reply));
	reply->size = (uint32_t)sizeof(*reply);
	reply->id = request->id;
	reply->descriptor = -1;

	if (request->kind == USERFS_LOOKUP)
		__atomic_add_fetch(&daemon->lookups, 1U, __ATOMIC_SEQ_CST);
	if (request->kind == USERFS_GETATTR)
		__atomic_add_fetch(&daemon->getattrs, 1U, __ATOMIC_SEQ_CST);

	/* A change of this side that happens while the request is out. */
	if (daemon->bump_sequence != 0U) {
		daemon->bump_sequence--;
		irq = spin_lock_irqsave(&daemon->conn->lock);
		daemon->conn->change_sequence++;
		spin_unlock_irqrestore(&daemon->conn->lock, irq);
	}

	if (daemon->fail_left != 0U) {
		daemon->fail_left--;
		reply->error = (uint32_t)daemon->fail_error;
		return;
	}

	node = NULL;
	if (request->kind == USERFS_GETATTR) {
		node = tree_by_id(request->node);
	} else if (request->kind == USERFS_LOOKUP) {
		if (kern_strcmp(name, "..") == 0) {
			node = tree_by_id(request->node);
			if (node != NULL)
				node = tree_by_id(node->parent);
		} else {
			node = tree_child(request->node, name);
			if (node == NULL && daemon->generate_many != 0U &&
			    request->node == USERFS_ROOT_NODE && name[0] == 'f') {
				number = 0U;
				for (i = 1U; name[i] >= '0' && name[i] <= '9'; i++)
					number = number * 10U + (uint64_t)(name[i] - '0');
				if (i > 1U && name[i] == '\0' && number < MANY_COUNT) {
					fill_attr(&reply->attr, MANY_FIRST_NODE + number,
						  S_IFREG | 0644U, number, 1U);
					return;
				}
			}
		}
	} else {
		reply->error = ENOSYS;
		return;
	}

	if (daemon->override_armed != 0U) {
		daemon->override_armed = 0U;
		reply->attr = daemon->override;
		return;
	}

	if (node == NULL) {
		reply->error = ENOENT;
		return;
	}
	fill_attr(&reply->attr, node->id, node->mode, node->size, node->blocks);
}

/* The daemon: takes requests until the mount is gone. */
static void *
daemon_main(
	void *arg)
{
	struct daemon_state *daemon;
	struct thread thr;
	struct userfs_buffer buffer;
	struct userfs_reply reply;
	uint64_t message[USERFS_MESSAGE_MAX / sizeof(uint64_t)];
	const struct userfs_request *request;
	const char *name;
	int error;

	daemon = (struct daemon_state *)arg;
	userfs_stub_init_thread(&thr, &g_env.daemon_proc);
	userfs_stub_bind_thread(&thr, &g_env.daemon_proc);
	userfs_stub_set_cred(&thr, &g_env.owner_cred);

	for (;;) {
		buffer.address = (uint64_t)(uintptr_t)message;
		buffer.length = USERFS_MESSAGE_MAX;
		buffer.reserved = 0U;
		error = userfs_channel_ioctl_test(daemon->devf, USERFS_IOC_RECEIVE,
						  (uintptr_t)&buffer);
		if (error != 0)
			break;

		request = (const struct userfs_request *)message;
		if (request->id == 0U)
			continue;
		name = "";
		if (request->name_offset != 0U)
			name = (const char *)message + request->name_offset;

		daemon_answer(daemon, request, name, &reply);

		buffer.address = (uint64_t)(uintptr_t)&reply;
		buffer.length = (uint32_t)sizeof(reply);
		buffer.reserved = 0U;
		(void)userfs_channel_ioctl_test(daemon->devf, USERFS_IOC_REPLY,
						(uintptr_t)&buffer);
	}
	return NULL;
}

static void
init_cred_val(
	struct ucred *c,
	uid_t uid)
{
	kern_memset(c, 0, sizeof(*c));
	refcount_init(&c->refs, 100U);
	c->ruid = uid;
	c->euid = uid;
	c->suid = uid;
	c->rgid = uid;
	c->egid = uid;
	c->sgid = uid;
}

static void
set_caller(
	struct process *process,
	struct ucred *cred)
{
	userfs_stub_bind_thread(&g_env.main_thr, process);
	userfs_stub_set_cred(&g_env.main_thr, cred);
}

/* The program that looks at the mount: the owner, but not the daemon's process. */
static void
as_app(void)
{
	set_caller(&g_env.app_proc, &g_env.owner_cred);
}

/* Mounts userfs on /work/mp with a daemon thread, and leaves the caller as the app. */
static void
env_start(void)
{
	struct ord_node *work;
	struct inode *work_inode;
	struct path root_path;
	struct path mp_path;
	struct userfs_mount req;
	struct file *dir;
	int error;

	userfs_stub_reset_all();
	ord_count = 0U;
	tree_count = 0U;
	kern_memset(&g_daemon, 0, sizeof(g_daemon));
	mount_reset();
	error = file_pool_init();
	CHECK_EQ(error, 0);
	error = filesystem_register(&ord_fs_type);
	CHECK_EQ(error, 0);
	error = userfs_init();
	CHECK_EQ(error, 0);

	init_cred_val(&g_env.root_cred, 0U);
	init_cred_val(&g_env.owner_cred, OWNER_UID);
	init_cred_val(&g_env.other_cred, 2000U);
	userfs_stub_init_process(&g_env.daemon_proc, 100, 1ULL);
	userfs_stub_init_process(&g_env.app_proc, 101, 1ULL);
	userfs_stub_init_process(&g_env.other_proc, 200, 1ULL);
	userfs_stub_init_process(&g_env.root_proc, 1, 1ULL);
	g_env.daemon_proc.cred = &g_env.owner_cred;
	g_env.app_proc.cred = &g_env.owner_cred;
	g_env.other_proc.cred = &g_env.other_cred;
	g_env.root_proc.cred = &g_env.root_cred;
	userfs_stub_init_thread(&g_env.main_thr, &g_env.daemon_proc);
	set_caller(&g_env.daemon_proc, &g_env.owner_cred);

	(void)ord_add(1U, "", 0755U, 0U);
	work = ord_add(1U, "work", 0777U, 0U);
	(void)ord_add(work->ino, "mp", 0500U, OWNER_UID);

	g_env.root_m = NULL;
	error = mount_root_create("ordinary", 0, NULL, &g_env.root_m);
	CHECK_EQ(error, 0);

	work_inode = NULL;
	error = ord_materialize(g_env.root_m, work, &work_inode);
	CHECK_EQ(error, 0);
	path_init(&g_env.work_dir);
	path_set(&g_env.work_dir, g_env.root_m, work_inode);
	inode_release(work_inode);

	path_init(&root_path);
	path_set(&root_path, g_env.root_m, g_env.root_m->m_root);
	error = cwdinfo_init(&g_env.ctx, &root_path);
	CHECK_EQ(error, 0);
	path_release(&root_path);

	/* The daemon's tree: a file, a directory in a directory, and two odd files. */
	(void)tree_add(1U, 1U, "", S_IFDIR | 0700U, 0U);
	(void)tree_add(2U, 1U, "a", S_IFREG | 0644U, 100U);
	(void)tree_add(3U, 1U, "d", S_IFDIR | 0755U, 0U);
	(void)tree_add(4U, 3U, "e", S_IFDIR | 0755U, 0U);
	(void)tree_add(5U, 4U, "f", S_IFREG | 0644U, 5U);
	(void)tree_add(6U, 1U, "big", S_IFREG | 0644U, THREE_GIB);
	tree_by_id(6U)->blocks = HUGE_BLOCKS;
	(void)tree_add(7U, 1U, "suid", S_IFREG | 06755U, 1U);

	/* Mounts from the daemon's process. */
	error = file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				 O_RDONLY | O_DIRECTORY, 0, &dir);
	CHECK_EQ(error, 0);
	CHECK(userfs_stub_bind_fd(&g_env.daemon_proc, 3, dir) == 0);

	g_daemon.devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(g_daemon.devf != NULL);
	CHECK_EQ(userfs_channel_open_test(g_daemon.devf), 0);
	kern_memset(&req, 0, sizeof(req));
	req.version = USERFS_VERSION;
	req.directory = 3;
	kern_strncpy(req.name, "cloud", sizeof(req.name) - 1U);
	CHECK_EQ(userfs_channel_ioctl_test(g_daemon.devf, USERFS_IOC_MOUNT, (uintptr_t)&req), 0);
	userfs_stub_unbind_fd(&g_env.daemon_proc, 3);
	(void)file_close(dir);

	g_env.mp = mount_find_ref("/work/mp");
	CHECK(g_env.mp != NULL);
	g_daemon.conn = (struct userfs_connection *)g_env.mp->m_data;
	mount_release(g_env.mp);

	path_init(&mp_path);
	error = namei_path_at(&g_env.ctx, "/work/mp", &mp_path);
	CHECK_EQ(error, 0);
	CHECK(mp_path.p_mount == g_env.mp);
	path_release(&mp_path);

	CHECK(userfs_stub_thread_create(&g_daemon.thread, daemon_main, &g_daemon) == 0);
	g_env.setup_allocs = userfs_stub_live_allocs();
	as_app();
}

/* Ends the daemon and the mount, and checks that nothing stays allocated. */
static void
env_stop(void)
{
	int error;

	set_caller(&g_env.root_proc, &g_env.root_cred);
	error = unmount_context_flags(&g_env.ctx, "/work/mp", 0, &g_env.root_cred);
	CHECK_EQ(error, 0);

	/* A normal unmount lets RECEIVE answer ENODEV, so the daemon ends. */
	userfs_stub_thread_join(g_daemon.thread);
	CHECK_EQ(userfs_channel_close_test(g_daemon.devf), 0);
	userfs_stub_free_file(g_daemon.devf);
	as_app();
}

static unsigned
daemon_lookups(void)
{
	return __atomic_load_n(&g_daemon.lookups, __ATOMIC_SEQ_CST);
}

static unsigned
daemon_getattrs(void)
{
	return __atomic_load_n(&g_daemon.getattrs, __ATOMIC_SEQ_CST);
}

/* Looks a path up as the current caller and holds the result. */
static int
look(
	const char *path,
	struct path *found)
{
	path_init(found);
	return namei_path_at(&g_env.ctx, path, found);
}

static void
test_lookup_and_cached_attributes(void)
{
	struct path found;
	struct path again;
	struct stat st;
	struct userfs_node *node;
	unsigned lookups;

	env_start();

	/* One LOOKUP for one name, and the attributes answer getattr for 50 ms. */
	CHECK_EQ(look("/work/mp/a", &found), 0);
	CHECK_EQ(daemon_lookups(), 1U);
	CHECK(found.p_inode->i_type == INODE_REG);
	CHECK_EQ(found.p_inode->i_ino, 2U);
	CHECK_EQ(found.p_inode->i_mode, S_IFREG | 0644U);
	CHECK_EQ(found.p_inode->i_size, 100);
	CHECK_EQ(found.p_inode->i_uid, OWNER_UID);

	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 0U);
	CHECK_EQ(st.st_ino, 2U);
	CHECK_EQ(st.st_mode, S_IFREG | 0644U);
	CHECK_EQ(st.st_size, 100);
	CHECK_EQ(st.st_uid, OWNER_UID);
	CHECK_EQ(st.st_gid, OWNER_UID);
	CHECK_EQ(st.st_nlink, 1U);
	CHECK_EQ(st.st_blksize, 65536);
	CHECK_EQ(st.st_blocks, 1);
	CHECK_EQ(st.st_atime, 1111);
	CHECK_EQ(st.st_mtime, 2222);
	CHECK_EQ(st.st_ctime, 3333);
	CHECK_EQ(st.st_atim.tv_nsec, 11);
	CHECK_EQ(st.st_mtim.tv_nsec, 22);
	CHECK_EQ(st.st_ctim.tv_nsec, 33);
	CHECK_EQ(st.st_dev, mount_device_number(g_env.mp));

	/* At 50 ms the answer still holds; at 51 ms it does not. */
	userfs_stub_clock_advance(50U);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 0U);
	userfs_stub_clock_advance(1U);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 1U);

	/* The GETATTR answer is used for 50 ms in turn. */
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 1U);

	/* A change on this side makes the answer old at once. */
	spin_lock(&g_daemon.conn->lock);
	g_daemon.conn->change_sequence++;
	spin_unlock(&g_daemon.conn->lock);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 2U);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 2U);

	/*
	 * A reply that a change overtook answers this call but does not go
	 * into the node.
	 */
	tree_by_id(2U)->size = 200U;
	userfs_stub_clock_advance(51U);
	g_daemon.bump_sequence = 1U;
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 3U);
	CHECK_EQ(st.st_size, 200);
	node = (struct userfs_node *)found.p_inode->i_data;
	CHECK_EQ(node->attr.size, 100U);
	CHECK_EQ(found.p_inode->i_size, 100);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 4U);
	CHECK_EQ(node->attr.size, 200U);
	CHECK_EQ(found.p_inode->i_size, 200);

	/* The same for a LOOKUP of a node that already has its inode. */
	tree_by_id(2U)->size = 300U;
	g_daemon.bump_sequence = 1U;
	lookups = daemon_lookups();
	CHECK_EQ(look("/work/mp/a", &again), 0);
	CHECK_EQ(daemon_lookups(), lookups + 1U);
	CHECK(again.p_inode == found.p_inode);
	CHECK_EQ(node->attr.size, 200U);
	path_release(&again);
	path_release(&found);

	env_stop();
}

static void
test_stale_new_node_asks(void)
{
	struct path found;
	struct stat st;

	env_start();

	/* A LOOKUP overtaken by a change: the next getattr goes to the daemon. */
	g_daemon.bump_sequence = 1U;
	CHECK_EQ(look("/work/mp/a", &found), 0);
	CHECK_EQ(found.p_inode->i_size, 100);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(daemon_getattrs(), 1U);
	CHECK_EQ(st.st_size, 100);
	path_release(&found);

	env_stop();
}

static void
test_bad_answers(void)
{
	struct path held;
	struct path found;
	struct stat st;
	struct inode *inode;
	struct userfs_attr attr;

	env_start();

	/* Node 0 is refused. */
	fill_attr(&g_daemon.override, 0U, S_IFREG | 0644U, 1U, 1U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/a", &found), EIO);

	/* The root's number must name a directory. */
	fill_attr(&g_daemon.override, USERFS_ROOT_NODE, S_IFREG | 0644U, 1U, 1U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/a", &found), EIO);

	/* With a directory it is the root itself. */
	fill_attr(&g_daemon.override, USERFS_ROOT_NODE, S_IFDIR | 0700U, 0U, 0U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/d", &found), 0);
	CHECK(found.p_inode == g_env.mp->m_root);
	path_release(&found);

	/* A device node and an unknown attribute flag are refused. */
	fill_attr(&g_daemon.override, 2U, 0020000U | 0644U, 1U, 1U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/a", &found), EIO);
	fill_attr(&g_daemon.override, 2U, S_IFREG | 0644U, 1U, 1U);
	g_daemon.override.flags = 1U;
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/a", &found), EIO);

	/* A node that was a file may not come back as a directory. */
	CHECK_EQ(look("/work/mp/a", &held), 0);
	fill_attr(&g_daemon.override, 2U, S_IFDIR | 0755U, 0U, 0U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(look("/work/mp/a", &found), EIO);
	CHECK(held.p_inode->i_type == INODE_REG);

	/* A GETATTR answer must be of the same node and the same type. */
	userfs_stub_clock_advance(51U);
	fill_attr(&g_daemon.override, 3U, S_IFREG | 0644U, 1U, 1U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(inode_getattr(held.p_inode, &st), EIO);
	fill_attr(&g_daemon.override, 2U, S_IFDIR | 0755U, 0U, 0U);
	g_daemon.override_armed = 1U;
	CHECK_EQ(inode_getattr(held.p_inode, &st), EIO);
	CHECK_EQ(held.p_inode->i_mode, S_IFREG | 0644U);
	path_release(&held);

	/* userfs_node_get() refuses the same values handed to it directly. */
	fill_attr(&attr, 0U, S_IFREG | 0644U, 1U, 1U);
	inode = NULL;
	CHECK_EQ(userfs_node_get(g_env.mp, &attr, g_daemon.conn->change_sequence, &inode), EIO);
	CHECK(inode == NULL);

	env_stop();
}

static void
test_dot_and_dotdot(void)
{
	struct path found;
	struct path dir;
	struct componentname name;
	struct inode *child;
	unsigned lookups;

	env_start();

	CHECK_EQ(look("/work/mp/d/.", &found), 0);
	CHECK_EQ(found.p_inode->i_ino, 3U);
	path_release(&found);

	/* ".." below the root asks the daemon, and names the parent's inode. */
	CHECK_EQ(look("/work/mp/d", &dir), 0);
	lookups = daemon_lookups();
	CHECK_EQ(look("/work/mp/d/e/..", &found), 0);
	CHECK(found.p_inode == dir.p_inode);
	CHECK_EQ(daemon_lookups(), lookups + 3U);
	path_release(&found);

	/* The parent of a top directory is the root inode. */
	CHECK_EQ(look("/work/mp/d/..", &found), 0);
	CHECK(found.p_inode == g_env.mp->m_root);
	path_release(&found);

	/* The root's own ".." asks nobody. */
	name.cn_nameptr = "..";
	name.cn_namelen = 2U;
	name.cn_flags = 0U;
	lookups = daemon_lookups();
	child = NULL;
	CHECK_EQ(inode_lookup(g_env.mp->m_root, &name, &child), 0);
	CHECK(child == g_env.mp->m_root);
	CHECK_EQ(daemon_lookups(), lookups);
	inode_release(child);

	/* A name that is not there is ENOENT. */
	CHECK_EQ(look("/work/mp/nothing", &found), ENOENT);
	path_release(&dir);

	env_stop();
}

static void
test_names_are_not_kept(void)
{
	struct path dir;
	struct path found;
	struct componentname name;
	struct inode *cached;
	unsigned lookups;

	env_start();

	CHECK_EQ(look("/work/mp/d/e", &dir), 0);
	CHECK((dir.p_inode->i_flags & INODE_NOCACHE_CHILDREN) != 0U);
	CHECK((g_env.mp->m_root->i_flags & INODE_NOCACHE_CHILDREN) != 0U);

	/* Each walk asks for every name again. */
	lookups = daemon_lookups();
	CHECK_EQ(look("/work/mp/d/e/f", &found), 0);
	CHECK_EQ(daemon_lookups(), lookups + 3U);
	path_release(&found);
	CHECK_EQ(look("/work/mp/d/e/f", &found), 0);
	CHECK_EQ(daemon_lookups(), lookups + 6U);

	name.cn_nameptr = "f";
	name.cn_namelen = 1U;
	name.cn_flags = 0U;
	cached = NULL;
	CHECK(namecache_lookup(dir.p_inode, &name, &cached) != 0);
	CHECK(cached == NULL);
	path_release(&found);
	path_release(&dir);

	env_stop();
}

static void
test_permissions_and_root_after_death(void)
{
	struct path held;
	struct path found;
	struct stat st;
	struct file *directory;

	env_start();

	/* Only the user who mounted may walk into the mount, root included. */
	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(look("/work/mp/a", &found), EACCES);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(look("/work/mp/a", &found), EACCES);
	CHECK_EQ(daemon_lookups(), 0U);

	/* The owner holds the mount point while the daemon dies. */
	as_app();
	CHECK_EQ(look("/work/mp", &held), 0);
	CHECK(held.p_inode == g_env.mp->m_root);
	CHECK_EQ(userfs_channel_close_test(g_daemon.devf), 0);
	userfs_stub_thread_join(g_daemon.thread);

	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(look("/work/mp", &found), 0);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(st.st_ino, USERFS_ROOT_NODE);
	CHECK_EQ(st.st_mode, S_IFDIR | 0700U);
	CHECK_EQ(st.st_uid, OWNER_UID);
	CHECK_EQ(st.st_blksize, 65536);
	path_release(&found);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(inode_getattr(held.p_inode, &st), 0);
	CHECK_EQ(st.st_mode, S_IFDIR | 0700U);

	/* The owner may still open the directory, and names give EIO. */
	as_app();
	CHECK_EQ(inode_getattr(held.p_inode, &st), 0);
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &directory), 0);
	(void)file_close(directory);
	CHECK_EQ(look("/work/mp/a", &found), EIO);
	path_release(&held);

	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/mp", 0, &g_env.root_cred), 0);
	userfs_stub_free_file(g_daemon.devf);
	as_app();
}

static void *
race_get_fn(
	void *arg)
{
	struct race_arg *race;
	struct thread thr;

	race = (struct race_arg *)arg;
	userfs_stub_init_thread(&thr, &g_env.app_proc);
	userfs_stub_bind_thread(&thr, &g_env.app_proc);
	userfs_stub_set_cred(&thr, &g_env.owner_cred);
	race->error = userfs_node_get(race->mountp, &race->attr, 0U, &race->inode);
	return NULL;
}

static void
test_one_node_one_inode(void)
{
	struct race_arg race[2];
	void *thread[2];
	struct userfs_attr attr;
	struct inode *first;
	struct inode *again;
	unsigned allocs;
	unsigned i;
	unsigned fail_at;
	int error;

	env_start();

	/* Two threads that both miss the cache end up with one inode. */
	alloc_watched_calls = 0U;
	alloc_held_node_lock = 0U;
	alloc_watch_conn = g_daemon.conn;
	userfs_stub_barrier_init(&alloc_barrier, 2U);
	for (i = 0U; i < 2U; i++) {
		race[i].mountp = g_env.mp;
		race[i].inode = NULL;
		fill_attr(&race[i].attr, 40U, S_IFDIR | 0755U, 0U, 0U);
		CHECK(userfs_stub_thread_create(&thread[i], race_get_fn, &race[i]) == 0);
	}
	for (i = 0U; i < 2U; i++)
		userfs_stub_thread_join(thread[i]);
	userfs_stub_barrier_destroy(alloc_barrier);
	alloc_barrier = NULL;
	CHECK_EQ(race[0].error, 0);
	CHECK_EQ(race[1].error, 0);
	CHECK(race[0].inode != NULL);
	CHECK(race[0].inode == race[1].inode);
	CHECK_EQ(alloc_watched_calls, 2U);
	CHECK_EQ(alloc_held_node_lock, 0U);
	inode_release(race[0].inode);
	inode_release(race[1].inode);

	/* A number already held needs no new inode. */
	fill_attr(&attr, 41U, S_IFREG | 0644U, 7U, 1U);
	first = NULL;
	again = NULL;
	CHECK_EQ(userfs_node_get(g_env.mp, &attr, 0U, &first), 0);
	allocs = userfs_stub_live_allocs();
	CHECK_EQ(userfs_node_get(g_env.mp, &attr, 0U, &again), 0);
	CHECK(first == again);
	CHECK_EQ(userfs_stub_live_allocs(), allocs);
	inode_release(again);
	inode_release(first);
	alloc_watch_conn = NULL;

	/* Each allocation that fails gives ENOMEM and leaves nothing behind. */
	allocs = userfs_stub_live_allocs();
	error = ENOMEM;
	for (fail_at = 1U; fail_at <= 4U && error != 0; fail_at++) {
		fill_attr(&attr, 50U + fail_at, S_IFREG | 0644U, 7U, 1U);
		first = NULL;
		userfs_stub_fail_alloc_on(userfs_stub_alloc_call_count() + fail_at);
		error = userfs_node_get(g_env.mp, &attr, 0U, &first);
		userfs_stub_fail_alloc_on(0U);
		if (error != 0) {
			CHECK_EQ(error, ENOMEM);
			CHECK(first == NULL);
			CHECK_EQ(userfs_stub_live_allocs(), allocs);
		} else {
			inode_release(first);
		}
	}
	CHECK_EQ(error, 0);

	env_stop();
}

static void
test_modes_and_sizes(void)
{
	struct path found;
	struct stat st;
	struct file *file;

	env_start();

	/* Set-user-ID, set-group-ID and sticky never show. */
	CHECK_EQ(look("/work/mp/suid", &found), 0);
	CHECK_EQ(found.p_inode->i_mode, S_IFREG | 0755U);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(st.st_mode, S_IFREG | 0755U);
	userfs_stub_clock_advance(51U);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	CHECK_EQ(st.st_mode, S_IFREG | 0755U);
	path_release(&found);

	/* A file of 3 GiB and 2^40 blocks, in off_t of either width. */
	CHECK_EQ(look("/work/mp/big", &found), 0);
	CHECK(found.p_inode->i_size > 0);
	if (SIZE_FITS_3G != 0) {
		CHECK_EQ(found.p_inode->i_size, THREE_GIB);
		CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
		CHECK_EQ(st.st_size, THREE_GIB);
		CHECK_EQ(st.st_blocks, HUGE_BLOCKS);
		userfs_stub_clock_advance(51U);
		CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
		CHECK_EQ(st.st_size, THREE_GIB);
	} else {
		CHECK_EQ(found.p_inode->i_size, INT32_MAX);
		CHECK_EQ(inode_getattr(found.p_inode, &st), EOVERFLOW);
		userfs_stub_clock_advance(51U);
		CHECK_EQ(inode_getattr(found.p_inode, &st), EOVERFLOW);
		CHECK_EQ(found.p_inode->i_size, INT32_MAX);
	}
	path_release(&found);

	file = NULL;
	if (SIZE_FITS_3G != 0) {
		CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp/big",
					  O_RDONLY, 0, &file), EOPNOTSUPP);
	} else {
		CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp/big",
					  O_RDONLY, 0, &file), EOVERFLOW);
	}

	/* A block count past blkcnt_t is rounded down where the size fits. */
	tree_by_id(2U)->blocks = HUGE_BLOCKS;
	CHECK_EQ(look("/work/mp/a", &found), 0);
	CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
	if (SIZE_FITS_3G != 0)
		CHECK_EQ(st.st_blocks, HUGE_BLOCKS);
	else
		CHECK_EQ(st.st_blocks, INT32_MAX);
	path_release(&found);

	env_stop();
}

static void
test_stale_retries(void)
{
	struct path found;
	struct stat st;
	unsigned lookups;

	env_start();

	/* A path walk starts again up to 8 times, then gives ENOENT. */
	g_daemon.fail_error = ESTALE;
	g_daemon.fail_left = 8U;
	CHECK_EQ(look("/work/mp/a", &found), 0);
	CHECK_EQ(daemon_lookups(), 9U);
	path_release(&found);

	lookups = daemon_lookups();
	g_daemon.fail_left = 9U;
	CHECK_EQ(look("/work/mp/a", &found), ENOENT);
	CHECK_EQ(daemon_lookups(), lookups + 9U);

	/* A call on an inode it already holds reports ESTALE. */
	CHECK_EQ(look("/work/mp/a", &found), 0);
	userfs_stub_clock_advance(51U);
	g_daemon.fail_left = 1U;
	CHECK_EQ(inode_getattr(found.p_inode, &st), ESTALE);
	CHECK_EQ(daemon_getattrs(), 1U);

	/* Another error of the daemon is passed on as it is. */
	g_daemon.fail_error = ENETUNREACH;
	g_daemon.fail_left = 1U;
	CHECK_EQ(inode_getattr(found.p_inode, &st), ENETUNREACH);
	path_release(&found);

	env_stop();
}

static void
test_many_names(void)
{
	struct path found;
	struct stat st;
	char path[32];
	unsigned number;
	unsigned digits;
	unsigned value;
	unsigned length;
	char reversed[8];

	env_start();
	g_daemon.generate_many = 1U;

	/* 1,000 lookups and lstats cost 1,000 requests. */
	for (number = 0U; number < MANY_COUNT; number++) {
		kern_strcpy(path, "/work/mp/f");
		length = (unsigned)kern_strlen(path);
		value = number;
		digits = 0U;
		do {
			reversed[digits] = (char)('0' + value % 10U);
			digits++;
			value /= 10U;
		} while (value != 0U);
		while (digits != 0U) {
			digits--;
			path[length] = reversed[digits];
			length++;
		}
		path[length] = '\0';
		CHECK_EQ(look(path, &found), 0);
		CHECK_EQ(inode_getattr(found.p_inode, &st), 0);
		CHECK_EQ(st.st_ino, MANY_FIRST_NODE + number);
		path_release(&found);
	}
	CHECK_EQ(daemon_lookups(), MANY_COUNT);
	CHECK_EQ(daemon_getattrs(), 0U);

	env_stop();
}

int
main(void)
{
	char *buffers[8];
	unsigned i;

	/* Fills the path buffer cache first, so that its buffers do not count as leaks. */
	for (i = 0U; i < 8U; i++)
		buffers[i] = kern_path_buffer_get();
	for (i = 0U; i < 8U; i++)
		kern_path_buffer_put(buffers[i]);

	test_lookup_and_cached_attributes();
	test_stale_new_node_asks();
	test_bad_answers();
	test_dot_and_dotdot();
	test_names_are_not_kept();
	test_permissions_and_root_after_death();
	test_one_node_one_inode();
	test_modes_and_sizes();
	test_stale_retries();
	test_many_names();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-node-host-test: FAIL\n");
		return 1;
	}
	userfs_stub_printf("userfs-node-host-test: PASS\n");
	return 0;
}
