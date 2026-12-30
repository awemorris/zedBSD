/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the changes of names and attributes of a userfs mount:
 * creation, mkdir, unlink, rmdir, rename and setattr, the answers of each,
 * and what they do to the attributes the kernel keeps.
 *
 * The test thread is the daemon.  It keeps a tree of nodes and, unless a test
 * answers a request by hand, makes each change to that tree the way the
 * protocol says a daemon makes it.  A call of the program runs in a job.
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
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include "kern/pmem.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/waitq.h"
#include "kern/fs/userfs-internal.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/rename.h>
#include <uapi/stat.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "tests/userfs-host-stubs.h"

#define OWNER_UID		1000U
#define OTHER_UID		1001U
#define BACKING_COUNT		12U
#define BACKING_ROOM		8192U
#define ORD_NODE_MAX		(4U + BACKING_COUNT)
#define DNODE_MAX		96U
#define RELEASE_MAX		128U
#define ENTRY_MAX		8U

/* The descriptors of the daemon: the backings. */
#define FD_BACKING		10

/* The node numbers of the daemon's tree at the start. */
#define NODE_ROOT		1U
#define NODE_A			2U
#define NODE_B			3U
#define NODE_D			4U
#define NODE_DE			5U

/* The realtime of the stubs, and one the root's times are set away from. */
#define REALTIME		1700000000LL

/* How many 1 ms steps of waiting for a request make a hang. */
#define PUMP_STEPS		20000U

struct ord_node {
	ino_t ino;
	ino_t parent_ino;
	enum inode_type type;
	mode_t mode;
	uid_t uid;
	const char *name;
	int backing;		/* index of the data, or -1 */
};

/* One node of the daemon's tree. */
struct dnode {
	uint64_t id;
	uint64_t parent;
	char name[USERFS_NAME_MAX + 1U];
	uint32_t mode;
	uint64_t size;
	uint32_t nlink;
	int64_t atime;
	int64_t mtime;
	int64_t ctime;
	int linked;		/* nonzero while a name leads to it */
};

/* A backing and the content that uses it, 0 while it is free. */
struct backing_use {
	uint64_t content;
};

struct test_env {
	struct mount *root_m;
	struct cwdinfo ctx;
	struct ucred owner_cred;
	struct ucred root_cred;
	struct process daemon_proc;
	struct process app_proc;
	struct process root_proc;
	struct thread main_thr;
	unsigned setup_allocs;
	unsigned setup_files;
	unsigned setup_refs;
};

/* One daemon: its channel, its mount and what it received. */
struct daemon_state {
	struct process *process;
	struct file *devf;
	struct userfs_connection *conn;
	const char *path;
	struct userfs_request releases[RELEASE_MAX];
	unsigned release_count;
	unsigned lookups;
	unsigned getattrs;
	unsigned creates;
	unsigned changes;
};

/* One request taken by the daemon. */
struct taken {
	struct userfs_request request;
	char name[USERFS_NAME_MAX + 1U];
	char name2[USERFS_NAME_MAX + 1U];
};

/* A call of the program, run in its own thread. */
struct job {
	struct thread thr;
	void *handle;
	int (*run)(struct job *job);
	const char *path;
	const char *path2;
	struct inode *inode;
	int flags;
	mode_t mode;
	unsigned mask;
	struct stat status;
	struct file *file;
	int error;
	int done;
};

static unsigned test_checks;
static unsigned test_failures;
static struct ord_node ord_nodes[ORD_NODE_MAX];
static unsigned ord_count;
static unsigned char backing_data[BACKING_COUNT][BACKING_ROOM];
static off_t backing_size[BACKING_COUNT];
static struct inode *backing_inode[BACKING_COUNT];
static struct file *backing_file[BACKING_COUNT];
static struct backing_use backings[BACKING_COUNT];
static struct dnode dnodes[DNODE_MAX];
static unsigned dnode_count;
static struct test_env g_env;
static struct daemon_state g_daemon;
static char backing_names[BACKING_COUNT][4];
static struct userfs_reply last_reply;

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
static int ord_dir_readdir(struct file *file, struct dirent *entry, int *eof);
static ssize_t ord_reg_pread(struct file *file, void *buffer, size_t length, off_t offset);

#define CHECK(expr) check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b) check_eq_u64((uint64_t)(a), (uint64_t)(b), #a " == " #b, __LINE__)

static const struct inode_ops ord_inode_ops = {
	.lookup = ord_lookup,
};

/* getcwd walks the parents by reading them, to name the mount point. */
static const struct file_ops ord_dir_ops = {
	.readdir = ord_dir_readdir,
};

static const struct file_ops ord_reg_ops = {
	.pread = ord_reg_pread,
};

static const struct filesystem_type ord_fs_type = {
	.fs_name = "ordinary",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = ord_mount,
	.unmount = ord_unmount,
};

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

/* Stops the whole test when it cannot go on. */
static void
give_up(
	const char *why)
{
	userfs_stub_printf("FAIL: %s\n", why);
	userfs_stub_printf("userfs-names-host-test: FAIL\n");
	userfs_stub_abort();
}

static void
pause_briefly(void)
{
	userfs_stub_sleep_ms(1U);
}

/*
 * The ordinary file system under the mount points: directories and the
 * files that serve as backings.
 */
static struct ord_node *
ord_add(
	ino_t parent_ino,
	const char *name,
	mode_t mode,
	uid_t uid,
	int backing)
{
	struct ord_node *node;

	node = &ord_nodes[ord_count];
	node->ino = (ino_t)(ord_count + 1U);
	node->parent_ino = parent_ino;
	node->type = INODE_DIR;
	node->mode = S_IFDIR | mode;
	node->backing = backing;
	if (backing >= 0) {
		node->type = INODE_REG;
		node->mode = S_IFREG | mode;
	}
	node->uid = uid;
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
	inode->i_fop = &ord_dir_ops;
	if (node->backing >= 0) {
		inode->i_fop = &ord_reg_ops;
		inode->i_size = backing_size[node->backing];
		backing_inode[node->backing] = inode;
	}
	inode->i_mode = node->mode;
	inode->i_uid = node->uid;
	inode->i_gid = node->uid;
	inode->i_linkcount = 1U;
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
ord_dir_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	unsigned i;
	unsigned count;

	*eof = 0;
	count = 0U;
	for (i = 1U; i < ord_count; i++) {
		if (ord_nodes[i].parent_ino != file->f_inode->i_ino)
			continue;
		if (count == (unsigned)file->f_offset) {
			kern_memset(entry, 0, sizeof(*entry));
			entry->d_ino = ord_nodes[i].ino;
			entry->d_type = ord_nodes[i].type;
			kern_strcpy(entry->d_name, ord_nodes[i].name);
			file->f_offset++;
			return 0;
		}
		count++;
	}
	*eof = 1;
	return 0;
}

/* Reads a backing's bytes, as far as the inode's size says there are any. */
static ssize_t
ord_reg_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	struct ord_node *node;
	off_t size;
	size_t left;

	node = (struct ord_node *)file->f_inode->i_data;
	size = file->f_inode->i_size;
	if (size > (off_t)BACKING_ROOM)
		size = (off_t)BACKING_ROOM;
	if (offset < 0 || offset >= size)
		return 0;
	left = (size_t)(size - offset);
	if (left > length)
		left = length;
	kern_memcpy(buffer, &backing_data[node->backing][offset], left);
	return (ssize_t)left;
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

static void
as_app(void)
{
	set_caller(&g_env.app_proc, &g_env.owner_cred);
}

/*
 * The daemon's tree.
 */
static struct dnode *
dn_by_id(
	uint64_t id)
{
	unsigned i;

	for (i = 0U; i < dnode_count; i++) {
		if (dnodes[i].id == id)
			return &dnodes[i];
	}
	return NULL;
}

/* The child of a directory with a name, compared byte for byte. */
static struct dnode *
dn_child(
	uint64_t parent,
	const char *name)
{
	unsigned i;

	for (i = 0U; i < dnode_count; i++) {
		if (dnodes[i].linked != 0 && dnodes[i].parent == parent &&
		    dnodes[i].id != NODE_ROOT && kern_strcmp(dnodes[i].name, name) == 0)
			return &dnodes[i];
	}
	return NULL;
}

static unsigned
dn_children(
	uint64_t parent)
{
	unsigned i;
	unsigned count;

	count = 0U;
	for (i = 0U; i < dnode_count; i++) {
		if (dnodes[i].linked != 0 && dnodes[i].parent == parent &&
		    dnodes[i].id != NODE_ROOT)
			count++;
	}
	return count;
}

static struct dnode *
dn_add(
	uint64_t parent,
	const char *name,
	uint32_t mode,
	uint64_t size)
{
	struct dnode *node;

	CHECK(dnode_count < DNODE_MAX);
	node = &dnodes[dnode_count];
	kern_memset(node, 0, sizeof(*node));
	node->id = (uint64_t)dnode_count + 1U;
	node->parent = parent;
	kern_strncpy(node->name, name, USERFS_NAME_MAX);
	node->mode = mode;
	node->size = size;
	node->nlink = (mode & S_IFMT) == S_IFDIR ? 2U : 1U;
	node->atime = 100;
	node->mtime = 200;
	node->ctime = 300;
	node->linked = 1;
	dnode_count++;
	return node;
}

static void
dn_attr(
	struct userfs_attr *attr,
	const struct dnode *node)
{
	kern_memset(attr, 0, sizeof(*attr));
	attr->node = node->id;
	attr->mode = node->mode;
	attr->size = node->size;
	attr->blocks = (node->size + 511U) / 512U;
	attr->nlink = node->nlink;
	attr->atime = node->atime;
	attr->mtime = node->mtime;
	attr->ctime = node->ctime;
}

/* Gives a backing to an OPEN, with the node's size. */
static int
backing_for(
	const struct userfs_request *request)
{
	struct dnode *node;
	unsigned i;

	node = dn_by_id(request->node);
	for (i = 0U; i < BACKING_COUNT; i++) {
		if (backings[i].content == 0U) {
			backings[i].content = request->content;
			backing_size[i] = (off_t)node->size;
			backing_inode[i]->i_size = (off_t)node->size;
			return FD_BACKING + (int)i;
		}
	}
	give_up("no backing is free");
	return -1;
}

static void
reply_init(
	struct userfs_reply *reply,
	uint64_t id)
{
	kern_memset(reply, 0, sizeof(*reply));
	reply->size = (uint32_t)sizeof(*reply);
	reply->id = id;
	reply->descriptor = -1;
}

/* Tells whether directory is node or lies below it. */
static int
dn_below(
	uint64_t directory,
	uint64_t node)
{
	unsigned steps;

	for (steps = 0U; steps < DNODE_MAX; steps++) {
		if (directory == node)
			return 1;
		if (directory == NODE_ROOT)
			return 0;
		directory = dn_by_id(directory)->parent;
	}
	return 0;
}

/* Makes the change of a request in the tree and fills the answer. */
static void
model_serve(
	const struct taken *taken,
	struct userfs_reply *reply)
{
	const struct userfs_request *request;
	struct dnode *node;
	struct dnode *dir;
	struct dnode *target;
	struct dnode *created;

	request = &taken->request;
	reply_init(reply, request->id);
	switch (request->kind) {
	case USERFS_LOOKUP:
		if (kern_strcmp(taken->name, "..") == 0) {
			node = dn_by_id(dn_by_id(request->node)->parent);
		} else {
			node = dn_child(request->node, taken->name);
		}
		if (node == NULL)
			reply->error = ENOENT;
		else
			dn_attr(&reply->attr, node);
		break;
	case USERFS_GETATTR:
		node = dn_by_id(request->node);
		if (node == NULL)
			reply->error = ESTALE;
		else
			dn_attr(&reply->attr, node);
		break;
	case USERFS_SETATTR:
		node = dn_by_id(request->node);
		if (node == NULL) {
			reply->error = ESTALE;
			break;
		}
		if ((request->flags & USERFS_SET_MODE) != 0U)
			node->mode = request->attr.mode;
		if ((request->flags & USERFS_SET_ATIME) != 0U)
			node->atime = request->attr.atime;
		if ((request->flags & USERFS_SET_MTIME) != 0U)
			node->mtime = request->attr.mtime;
		node->ctime++;
		dn_attr(&reply->attr, node);
		break;
	case USERFS_CREATE:
	case USERFS_MKDIR:
		dir = dn_by_id(request->node);
		if (dir == NULL || dir->linked == 0) {
			reply->error = ENOENT;
		} else if (dn_child(request->node, taken->name) != NULL) {
			reply->error = EEXIST;
		} else {
			created = dn_add(request->node, taken->name,
					 (request->kind == USERFS_CREATE ? S_IFREG : S_IFDIR) | request->mode,
					 0U);
			dn_attr(&reply->attr, created);
		}
		break;
	case USERFS_UNLINK:
	case USERFS_RMDIR:
		node = dn_child(request->node, taken->name);
		if (node == NULL) {
			reply->error = ENOENT;
		} else if (request->kind == USERFS_UNLINK && (node->mode & S_IFMT) == S_IFDIR) {
			reply->error = EISDIR;
		} else if (request->kind == USERFS_RMDIR && (node->mode & S_IFMT) != S_IFDIR) {
			reply->error = ENOTDIR;
		} else if (request->kind == USERFS_RMDIR && dn_children(node->id) != 0U) {
			reply->error = ENOTEMPTY;
		} else {
			node->linked = 0;
			node->nlink = 0U;
			dn_attr(&reply->attr, node);
		}
		break;
	case USERFS_RENAME:
		node = dn_child(request->node, taken->name);
		target = dn_child(request->node2, taken->name2);
		if (node == NULL) {
			reply->error = ENOENT;
		} else if (target != NULL && (request->flags & USERFS_RENAME_NOREPLACE) != 0U) {
			reply->error = EEXIST;
		} else if ((node->mode & S_IFMT) == S_IFDIR && dn_below(request->node2, node->id)) {
			reply->error = EINVAL;
		} else if (target != NULL && target != node &&
			   (node->mode & S_IFMT) != S_IFDIR && (target->mode & S_IFMT) == S_IFDIR) {
			reply->error = EISDIR;
		} else if (target != NULL && target != node &&
			   (node->mode & S_IFMT) == S_IFDIR && (target->mode & S_IFMT) != S_IFDIR) {
			reply->error = ENOTDIR;
		} else if (target != NULL && target != node && dn_children(target->id) != 0U) {
			reply->error = ENOTEMPTY;
		} else {
			if (target != NULL && target != node) {
				target->linked = 0;
				target->nlink = 0U;
				reply->replaced = target->id;
				reply->replaced_nlink = 0U;
			}
			node->parent = request->node2;
			kern_strncpy(node->name, taken->name2, USERFS_NAME_MAX);
			node->ctime++;
			dn_attr(&reply->attr, node);
		}
		break;
	case USERFS_OPEN:
		node = dn_by_id(request->node);
		reply->descriptor = backing_for(request);
		reply->flags = USERFS_REPLY_PRESENT;
		dn_attr(&reply->attr, node);
		break;
	default:
		give_up("a request the test does not serve");
	}
}

/* An ioctl of a daemon on its channel. */
static int
daemon_ioctl(
	struct daemon_state *daemon,
	unsigned long command,
	const void *argument)
{
	int error;

	set_caller(daemon->process, &g_env.owner_cred);
	error = userfs_channel_ioctl_test(daemon->devf, command, (uintptr_t)argument);
	as_app();
	return error;
}

/*
 * Takes one request without waiting: 0, or EAGAIN when none is queued.  While
 * a request waits for its answer, no thread may hold the namespace gate; the
 * test takes it for a moment, which hangs when a caller kept it.
 */
static int
daemon_take(
	struct daemon_state *daemon,
	struct taken *out)
{
	struct userfs_buffer buffer;
	static uint64_t message[USERFS_MESSAGE_MAX / sizeof(uint64_t)];
	const struct userfs_request *request;
	int error;

	buffer.address = (uint64_t)(uintptr_t)message;
	buffer.length = USERFS_MESSAGE_MAX;
	buffer.reserved = 0U;
	error = daemon_ioctl(daemon, USERFS_IOC_RECEIVE, &buffer);
	if (error != 0)
		return error;

	request = (const struct userfs_request *)message;
	out->request = *request;
	out->name[0] = '\0';
	out->name2[0] = '\0';
	if (request->name_offset != 0U) {
		kern_memcpy(out->name, (const char *)message + request->name_offset,
			    request->name_length);
		out->name[request->name_length] = '\0';
	}
	if (request->name2_offset != 0U) {
		kern_memcpy(out->name2, (const char *)message + request->name2_offset,
			    request->name2_length);
		out->name2[request->name2_length] = '\0';
	}
	if (request->id != 0U) {
		mount_vfs_transaction_enter(g_env.root_m);
		mount_vfs_transaction_leave(g_env.root_m);
		CHECK(request->name_offset == 0U || request->name_length != 0U);
	}
	return 0;
}

/* Sends one reply; returns what REPLY returned. */
static int
send_reply(
	struct daemon_state *daemon,
	const struct userfs_reply *reply)
{
	struct userfs_buffer buffer;

	last_reply = *reply;
	buffer.address = (uint64_t)(uintptr_t)&last_reply;
	buffer.length = (uint32_t)sizeof(last_reply);
	buffer.reserved = 0U;
	return daemon_ioctl(daemon, USERFS_IOC_REPLY, &buffer);
}

static void
reply_error(
	struct daemon_state *daemon,
	const struct taken *request,
	int error)
{
	struct userfs_reply reply;

	reply_init(&reply, request->request.id);
	reply.error = (uint32_t)error;
	CHECK_EQ(send_reply(daemon, &reply), 0);
}

/* Answers one request from the tree, or notes a RELEASE. */
static void
daemon_auto(
	struct daemon_state *daemon,
	const struct taken *taken)
{
	struct userfs_reply reply;
	unsigned i;

	if (taken->request.kind == USERFS_RELEASE) {
		CHECK(daemon->release_count < RELEASE_MAX);
		if (daemon->release_count < RELEASE_MAX) {
			daemon->releases[daemon->release_count] = taken->request;
			daemon->release_count++;
		}
		for (i = 0U; i < BACKING_COUNT; i++) {
			if (backings[i].content == taken->request.content)
				backings[i].content = 0U;
		}
		return;
	}

	if (taken->request.kind == USERFS_LOOKUP)
		daemon->lookups++;
	if (taken->request.kind == USERFS_GETATTR)
		daemon->getattrs++;
	if (taken->request.kind == USERFS_CREATE || taken->request.kind == USERFS_MKDIR)
		daemon->creates++;
	if (taken->request.kind == USERFS_SETATTR || taken->request.kind == USERFS_UNLINK ||
	    taken->request.kind == USERFS_RMDIR || taken->request.kind == USERFS_RENAME)
		daemon->changes++;

	model_serve(taken, &reply);
	CHECK_EQ(send_reply(daemon, &reply), 0);
}

/* Waits for a request of one kind, answering the others on the way. */
static void
expect_request(
	struct daemon_state *daemon,
	uint32_t kind,
	struct taken *out)
{
	unsigned steps;
	int error;

	for (steps = 0U; steps < PUMP_STEPS; steps++) {
		error = daemon_take(daemon, out);
		if (error == EAGAIN) {
			pause_briefly();
			continue;
		}
		if (error != 0)
			give_up("RECEIVE failed");
		if (out->request.kind == kind) {
			if (kind == USERFS_RELEASE)
				daemon_auto(daemon, out);
			return;
		}
		daemon_auto(daemon, out);
	}
	give_up("a request did not come");
}

/* Takes everything that is queued now. */
static void
drain_daemon(
	struct daemon_state *daemon)
{
	struct taken taken;

	while (daemon_take(daemon, &taken) == 0)
		daemon_auto(daemon, &taken);
}

/*
 * Calls of the program.
 */
static void *
job_main(
	void *arg)
{
	struct job *job;

	job = (struct job *)arg;
	userfs_stub_init_thread(&job->thr, &g_env.app_proc);
	userfs_stub_bind_thread(&job->thr, &g_env.app_proc);
	userfs_stub_set_cred(&job->thr, &g_env.owner_cred);
	job->error = job->run(job);
	__atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
	return NULL;
}

static void
job_start(
	struct job *job)
{
	__atomic_store_n(&job->done, 0, __ATOMIC_SEQ_CST);
	userfs_stub_set_signal_fatal(&job->thr, SIGNAL_FATAL_NONE);
	CHECK(userfs_stub_thread_create(&job->handle, job_main, job) == 0);
}

static int
job_done(
	const struct job *job)
{
	return __atomic_load_n(&job->done, __ATOMIC_SEQ_CST);
}

/* Waits for a job to end without serving the daemon. */
static int
job_end(
	struct job *job)
{
	unsigned steps;

	for (steps = 0U; steps < PUMP_STEPS && job_done(job) == 0; steps++)
		pause_briefly();
	if (job_done(job) == 0)
		give_up("a job did not end");
	userfs_stub_thread_join(job->handle);
	userfs_stub_set_signal_fatal(&job->thr, SIGNAL_FATAL_NONE);
	return job->error;
}

/* Serves the daemon until a job ends, and gives its error. */
static int
job_join(
	struct job *job)
{
	struct taken taken;
	unsigned steps;

	for (steps = 0U; steps < PUMP_STEPS && job_done(job) == 0; steps++) {
		if (daemon_take(&g_daemon, &taken) != 0) {
			pause_briefly();
			continue;
		}
		daemon_auto(&g_daemon, &taken);
	}
	return job_end(job);
}

static int
run_open(
	struct job *job)
{
	job->file = NULL;
	return file_openat_cred(&g_env.ctx, &g_env.owner_cred, job->path, job->flags,
				job->mode, &job->file);
}

static int
run_mkdir(
	struct job *job)
{
	struct inode_creation_request request;
	struct componentname last;
	struct path parent;
	struct inode *made;
	char storage[NAME_MAX + 1U];
	int error;

	error = namei_parent_path_at(&g_env.ctx, job->path, &parent, &last, storage);
	if (error != 0)
		return error;
	error = inode_creation_request_system(INODE_DIR, job->mode, OTHER_UID, OTHER_UID, 0, &request);
	made = NULL;
	if (error == 0)
		error = inode_mkdir(parent.p_inode, &last, &request, &made);
	if (made != NULL)
		inode_release(made);
	path_release(&parent);
	return error;
}

static int
run_remove(
	struct job *job)
{
	struct componentname last;
	struct path parent;
	char storage[NAME_MAX + 1U];
	int error;

	error = namei_parent_path_at(&g_env.ctx, job->path, &parent, &last, storage);
	if (error != 0)
		return error;
	if (job->flags != 0)
		error = inode_rmdir(parent.p_inode, &last);
	else
		error = inode_unlink(parent.p_inode, &last);
	path_release(&parent);
	return error;
}

static int
run_rename(
	struct job *job)
{
	struct componentname old_last;
	struct componentname new_last;
	struct path old_parent;
	struct path new_parent;
	char old_storage[NAME_MAX + 1U];
	char new_storage[NAME_MAX + 1U];
	int error;

	error = namei_parent_path_at(&g_env.ctx, job->path, &old_parent, &old_last, old_storage);
	if (error != 0)
		return error;
	error = namei_parent_path_at(&g_env.ctx, job->path2, &new_parent, &new_last, new_storage);
	if (error == 0) {
		error = inode_rename(old_parent.p_inode, &old_last, new_parent.p_inode, &new_last,
				     (unsigned)job->flags);
		path_release(&new_parent);
	}
	path_release(&old_parent);
	return error;
}

static int
run_setattr(
	struct job *job)
{
	return inode_setattr(job->inode, &job->status, job->mask);
}

static int
run_getattr(
	struct job *job)
{
	kern_memset(&job->status, 0, sizeof(job->status));
	return inode_getattr(job->inode, &job->status);
}

static int
run_lookup(
	struct job *job)
{
	struct path found;
	int error;

	error = namei_path_at(&g_env.ctx, job->path, &found);
	if (error != 0)
		return error;
	kern_memset(&job->status, 0, sizeof(job->status));
	error = inode_getattr(found.p_inode, &job->status);
	path_release(&found);
	return error;
}

/* The calls a test makes while the daemon answers from its tree. */
static struct job g_job;

static int
call_open(
	const char *path,
	int flags,
	mode_t mode,
	struct file **file)
{
	g_job.run = run_open;
	g_job.path = path;
	g_job.flags = flags;
	g_job.mode = mode;
	job_start(&g_job);
	(void)job_join(&g_job);
	if (file != NULL)
		*file = g_job.file;
	else if (g_job.error == 0)
		CHECK_EQ(file_close(g_job.file), 0);
	return g_job.error;
}

static int
call_mkdir(
	const char *path,
	mode_t mode)
{
	g_job.run = run_mkdir;
	g_job.path = path;
	g_job.mode = mode;
	job_start(&g_job);
	return job_join(&g_job);
}

static int
call_unlink(
	const char *path)
{
	g_job.run = run_remove;
	g_job.path = path;
	g_job.flags = 0;
	job_start(&g_job);
	return job_join(&g_job);
}

static int
call_rmdir(
	const char *path)
{
	g_job.run = run_remove;
	g_job.path = path;
	g_job.flags = 1;
	job_start(&g_job);
	return job_join(&g_job);
}

static int
call_rename(
	const char *path,
	const char *path2,
	unsigned flags)
{
	g_job.run = run_rename;
	g_job.path = path;
	g_job.path2 = path2;
	g_job.flags = (int)flags;
	job_start(&g_job);
	return job_join(&g_job);
}

static int
call_setattr(
	struct inode *inode,
	const struct stat *status,
	unsigned mask)
{
	g_job.run = run_setattr;
	g_job.inode = inode;
	g_job.status = *status;
	g_job.mask = mask;
	job_start(&g_job);
	return job_join(&g_job);
}

static int
call_getattr(
	struct inode *inode,
	struct stat *status)
{
	int error;

	g_job.run = run_getattr;
	g_job.inode = inode;
	job_start(&g_job);
	error = job_join(&g_job);
	*status = g_job.status;
	return error;
}

static int
call_stat(
	const char *path,
	struct stat *status)
{
	int error;

	g_job.run = run_lookup;
	g_job.path = path;
	job_start(&g_job);
	error = job_join(&g_job);
	*status = g_job.status;
	return error;
}

/* Holds the inode a path names, as an open descriptor would. */
static struct inode *
hold(
	const char *path)
{
	static struct job job;
	struct file *file;

	job.run = run_open;
	job.path = path;
	job.flags = O_RDONLY;
	job.mode = 0;
	job_start(&job);
	CHECK_EQ(job_join(&job), 0);
	file = job.file;
	CHECK(file != NULL);
	inode_ref(file->f_inode);
	{
		struct inode *inode;

		inode = file->f_inode;
		CHECK_EQ(file_close(file), 0);
		drain_daemon(&g_daemon);
		return inode;
	}
}

static uint64_t
sequence(void)
{
	return g_daemon.conn->change_sequence;
}

/* Mounts a daemon on a path, with its channel in non-blocking mode. */
static void
mount_daemon(
	struct daemon_state *daemon,
	struct process *process,
	const char *path,
	uint32_t flags)
{
	struct userfs_mount req;
	struct file *dir;
	struct mount *mp;

	kern_memset(daemon, 0, sizeof(*daemon));
	daemon->process = process;
	daemon->path = path;

	set_caller(process, &g_env.owner_cred);
	dir = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, path,
				  O_RDONLY | O_DIRECTORY, 0, &dir), 0);
	CHECK(userfs_stub_bind_fd(process, 3, dir) == 0);
	daemon->devf = userfs_stub_alloc_file(O_RDWR | O_NONBLOCK);
	CHECK(daemon->devf != NULL);
	CHECK_EQ(userfs_channel_open_test(daemon->devf), 0);
	kern_memset(&req, 0, sizeof(req));
	req.version = USERFS_VERSION;
	req.flags = flags;
	req.directory = 3;
	kern_strncpy(req.name, "cloud", sizeof(req.name) - 1U);
	CHECK_EQ(userfs_channel_ioctl_test(daemon->devf, USERFS_IOC_MOUNT, (uintptr_t)&req), 0);
	userfs_stub_unbind_fd(process, 3);
	(void)file_close(dir);

	mp = mount_find_ref(path);
	CHECK(mp != NULL);
	daemon->conn = (struct userfs_connection *)mp->m_data;
	mount_release(mp);
	as_app();
}

static void
env_start(
	uint32_t mount_flags)
{
	struct ord_node *work;
	struct file *walk;
	struct path root_path;
	char path[24];
	unsigned i;
	int error;

	userfs_stub_reset_all();
	ord_count = 0U;
	dnode_count = 0U;
	kern_memset(backings, 0, sizeof(backings));
	mount_reset();
	CHECK_EQ(file_pool_init(), 0);
	CHECK_EQ(filesystem_register(&ord_fs_type), 0);
	CHECK_EQ(userfs_init(), 0);

	init_cred_val(&g_env.root_cred, 0U);
	init_cred_val(&g_env.owner_cred, OWNER_UID);
	userfs_stub_init_process(&g_env.daemon_proc, 100, 1ULL);
	userfs_stub_init_process(&g_env.app_proc, 101, 1ULL);
	userfs_stub_init_process(&g_env.root_proc, 1, 1ULL);
	g_env.daemon_proc.cred = &g_env.owner_cred;
	g_env.app_proc.cred = &g_env.owner_cred;
	g_env.root_proc.cred = &g_env.root_cred;
	userfs_stub_init_thread(&g_env.main_thr, &g_env.daemon_proc);
	set_caller(&g_env.daemon_proc, &g_env.owner_cred);

	(void)ord_add(1U, "", 0755U, 0U, -1);
	work = ord_add(1U, "work", 0777U, 0U, -1);
	(void)ord_add(work->ino, "mp", 0500U, OWNER_UID, -1);
	for (i = 0U; i < BACKING_COUNT; i++) {
		backing_names[i][0] = 'b';
		backing_names[i][1] = (char)('a' + i);
		backing_names[i][2] = '\0';
		backing_size[i] = 0;
		backing_inode[i] = NULL;
		(void)ord_add(work->ino, backing_names[i], 0600U, OWNER_UID, (int)i);
	}

	g_env.root_m = NULL;
	CHECK_EQ(mount_root_create("ordinary", 0, NULL, &g_env.root_m), 0);

	path_init(&root_path);
	path_set(&root_path, g_env.root_m, g_env.root_m->m_root);
	CHECK_EQ(cwdinfo_init(&g_env.ctx, &root_path), 0);
	path_release(&root_path);

	/* The daemon's tree: two files, a directory and a directory in it. */
	(void)dn_add(NODE_ROOT, "", S_IFDIR | 0700U, 0U);
	(void)dn_add(NODE_ROOT, "a", S_IFREG | 0644U, 100U);
	(void)dn_add(NODE_ROOT, "b", S_IFREG | 0755U, 300U);
	(void)dn_add(NODE_ROOT, "d", S_IFDIR | 0755U, 0U);
	(void)dn_add(NODE_D, "e", S_IFDIR | 0755U, 0U);

	for (i = 0U; i < BACKING_COUNT; i++) {
		kern_strcpy(path, "/work/");
		kern_strcpy(path + 6, backing_names[i]);
		backing_file[i] = NULL;
		error = file_openat_cred(&g_env.ctx, &g_env.owner_cred, path, O_RDWR, 0,
					 &backing_file[i]);
		CHECK_EQ(error, 0);
		if (error != 0)
			give_up("a backing did not open");

		/* An inode left by an earlier mount of the table takes this run's size. */
		backing_inode[i] = backing_file[i]->f_inode;
		backing_inode[i]->i_size = backing_size[i];
		backing_inode[i]->i_flags &= ~(INODE_SWAPFILE | INODE_LOOPFILE);
		CHECK(userfs_stub_bind_fd(&g_env.daemon_proc, FD_BACKING + (int)i,
					  backing_file[i]) == 0);
	}

	/* Walks to the mount point once, so that its inode is there before counting. */
	walk = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &walk), 0);
	CHECK_EQ(file_close(walk), 0);
	as_app();

	g_env.setup_allocs = userfs_stub_live_allocs();
	g_env.setup_files = (unsigned)file_count();
	g_env.setup_refs = userfs_stub_live_file_refs();

	mount_daemon(&g_daemon, &g_env.daemon_proc, "/work/mp", mount_flags);
}

/* Unmounts, closes the channel and checks that nothing stays behind. */
static void
env_stop(void)
{
	struct taken taken;
	int error;

	if (g_daemon.devf != NULL) {
		drain_daemon(&g_daemon);
		CHECK_EQ(g_daemon.conn->contents, 0U);
		set_caller(&g_env.root_proc, &g_env.root_cred);
		error = unmount_context_flags(&g_env.ctx, g_daemon.path, 0, &g_env.root_cred);
		CHECK_EQ(error, 0);
		as_app();
		CHECK_EQ(daemon_take(&g_daemon, &taken), ENODEV);
		CHECK_EQ(userfs_channel_close_test(g_daemon.devf), 0);
		userfs_stub_free_file(g_daemon.devf);
		g_daemon.devf = NULL;
	}
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
	CHECK_EQ(file_count(), g_env.setup_files);
	CHECK_EQ(userfs_stub_live_file_refs(), g_env.setup_refs);
}

/* Closes the daemon's channel, which ends the connection as a dead daemon does. */
static void
daemon_dies(
	struct daemon_state *daemon)
{
	set_caller(daemon->process, &g_env.owner_cred);
	CHECK_EQ(userfs_channel_close_test(daemon->devf), 0);
	userfs_stub_free_file(daemon->devf);
	daemon->devf = NULL;
	as_app();
}

/*
 * The tests.
 */
static void
test_create(void)
{
	struct file *file;
	struct file *second;
	struct taken taken;
	struct userfs_reply reply;
	struct stat status;
	struct stat other;
	uint64_t before;
	unsigned creates;
	static struct job first;
	static struct job rival;
	struct taken first_create;
	struct taken rival_create;
	unsigned i;

	env_start(0U);

	/* A new file: LOOKUP, then CREATE with the cut mode, then OPEN. */
	before = sequence();
	g_job.run = run_open;
	g_job.path = "/work/mp/new";
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 07644;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	CHECK_EQ(taken.request.node, NODE_ROOT);
	CHECK_EQ(taken.request.node2, 0U);
	CHECK_EQ(taken.request.mode, 0644U);
	CHECK_EQ(taken.request.flags, 0U);
	CHECK(kern_strcmp(taken.name, "new") == 0);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	file = g_job.file;
	CHECK(file != NULL);
	CHECK(sequence() > before);
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(status.st_mode, S_IFREG | 0644U);
	CHECK_EQ(status.st_size, 0);
	CHECK_EQ(status.st_uid, OWNER_UID);
	CHECK_EQ(status.st_gid, OWNER_UID);
	CHECK_EQ(status.st_nlink, 1U);
	CHECK_EQ(file_close(file), 0);
	drain_daemon(&g_daemon);
	CHECK(dn_child(NODE_ROOT, "new") != NULL);

	/* O_CREAT of an existing name opens it without CREATE. */
	creates = g_daemon.creates;
	CHECK_EQ(call_open("/work/mp/a", O_RDONLY | O_CREAT, 0600, NULL), 0);
	CHECK_EQ(g_daemon.creates, creates);
	CHECK_EQ(call_open("/work/mp/a", O_RDONLY | O_CREAT | O_EXCL, 0600, NULL), EEXIST);
	CHECK_EQ(g_daemon.creates, creates);
	drain_daemon(&g_daemon);

	/* A directory: MKDIR, and the maker is the mount's owner whoever asked. */
	before = sequence();
	CHECK_EQ(call_mkdir("/work/mp/x", 01750), 0);
	CHECK(sequence() > before);
	CHECK(dn_child(NODE_ROOT, "x") != NULL);
	CHECK_EQ(dn_child(NODE_ROOT, "x")->mode, S_IFDIR | 0750U);
	CHECK_EQ(call_stat("/work/mp/x", &status), 0);
	CHECK_EQ(status.st_mode, S_IFDIR | 0750U);
	CHECK_EQ(status.st_uid, OWNER_UID);
	CHECK_EQ(call_mkdir("/work/mp/x/y", 0700), 0);
	CHECK(dn_child(dn_child(NODE_ROOT, "x")->id, "y") != NULL);
	CHECK_EQ(call_mkdir("/work/mp/x", 0700), EEXIST);

	/* The daemon's refusals of a creation reach the caller. */
	g_job.run = run_mkdir;
	g_job.path = "/work/mp/full";
	g_job.mode = 0700;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_MKDIR, &taken);
	before = sequence();
	reply_error(&g_daemon, &taken, ENOSPC);
	CHECK_EQ(job_join(&g_job), ENOSPC);
	CHECK_EQ(sequence(), before + 1U);

	g_job.run = run_open;
	g_job.path = "/work/mp/full";
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	before = sequence();
	reply_error(&g_daemon, &taken, EACCES);
	CHECK_EQ(job_join(&g_job), EACCES);
	CHECK_EQ(sequence(), before + 1U);
	CHECK(dn_child(NODE_ROOT, "full") == NULL);

	/* Replies the kernel refuses: the wrong type, a size, the root, no node. */
	for (i = 0U; i < 5U; i++) {
		g_job.run = run_open;
		g_job.path = "/work/mp/bad";
		g_job.flags = O_RDONLY | O_CREAT;
		g_job.mode = 0600;
		job_start(&g_job);
		expect_request(&g_daemon, USERFS_CREATE, &taken);
		reply_init(&reply, taken.request.id);
		reply.attr.node = 90U;
		reply.attr.mode = S_IFREG | 0600U;
		reply.attr.nlink = 1U;
		if (i == 0U)
			reply.attr.size = 5U;
		else if (i == 1U)
			reply.attr.mode = S_IFDIR | 0700U;
		else if (i == 2U)
			reply.attr.node = NODE_ROOT;
		else if (i == 3U)
			reply.attr.node = 0U;
		else
			reply.attr.mtime_nsec = 1000000000U;
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		CHECK_EQ(job_join(&g_job), EIO);
	}

	g_job.run = run_mkdir;
	g_job.path = "/work/mp/bad";
	g_job.mode = 0700;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_MKDIR, &taken);
	reply_init(&reply, taken.request.id);
	reply.attr.node = 91U;
	reply.attr.mode = S_IFREG | 0700U;
	reply.attr.nlink = 1U;
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(job_join(&g_job), EIO);

	/* ESTALE from CREATE is retried from the head of the path, at most nine times. */
	g_job.run = run_open;
	g_job.path = "/work/mp/stale";
	g_job.flags = O_RDONLY | O_CREAT | O_EXCL;
	g_job.mode = 0600;
	job_start(&g_job);
	for (i = 0U; i < 9U; i++) {
		expect_request(&g_daemon, USERFS_CREATE, &taken);
		reply_error(&g_daemon, &taken, ESTALE);
	}
	CHECK_EQ(job_join(&g_job), ENOENT);

	/* A name made by somebody else between LOOKUP and CREATE. */
	g_job.run = run_open;
	g_job.path = "/work/mp/raced";
	g_job.flags = O_RDONLY | O_CREAT | O_EXCL;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	(void)dn_add(NODE_ROOT, "raced", S_IFREG | 0600U, 0U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), EEXIST);

	g_job.run = run_open;
	g_job.path = "/work/mp/raced2";
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	(void)dn_add(NODE_ROOT, "raced2", S_IFREG | 0600U, 0U);
	creates = g_daemon.creates;
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(g_daemon.creates, creates + 1U);
	file = g_job.file;
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(status.st_ino, dn_child(NODE_ROOT, "raced2")->id);
	CHECK_EQ(file_close(file), 0);
	drain_daemon(&g_daemon);

	/* Two creators of one name, both without O_EXCL, end up with one node. */
	first.run = run_open;
	first.path = "/work/mp/twin";
	first.flags = O_RDONLY | O_CREAT;
	first.mode = 0600;
	job_start(&first);
	expect_request(&g_daemon, USERFS_CREATE, &first_create);
	rival.run = run_open;
	rival.path = "/work/mp/twin";
	rival.flags = O_RDONLY | O_CREAT;
	rival.mode = 0600;
	job_start(&rival);
	expect_request(&g_daemon, USERFS_CREATE, &rival_create);
	daemon_auto(&g_daemon, &first_create);
	daemon_auto(&g_daemon, &rival_create);
	CHECK_EQ(job_join(&first), 0);
	CHECK_EQ(job_join(&rival), 0);
	file = first.file;
	second = rival.file;
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(call_getattr(second->f_inode, &other), 0);
	CHECK_EQ(status.st_ino, other.st_ino);
	CHECK(file->f_inode == second->f_inode);
	CHECK_EQ(file_close(file), 0);
	CHECK_EQ(file_close(second), 0);
	drain_daemon(&g_daemon);

	env_stop();
}

/* The OPEN after an exclusive creation is refused with ESTALE. */
static void
test_open_stale(void)
{
	struct taken taken;
	struct file *file;
	unsigned creates;

	env_start(0U);

	creates = g_daemon.creates;
	g_job.run = run_open;
	g_job.path = "/work/mp/gone";
	g_job.flags = O_RDONLY | O_CREAT | O_EXCL;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_OPEN, &taken);
	reply_error(&g_daemon, &taken, ESTALE);
	CHECK_EQ(job_join(&g_job), ENOENT);
	CHECK_EQ(g_daemon.creates, creates + 1U);

	/* Without O_EXCL the open goes back to the head of the path and succeeds. */
	g_job.run = run_open;
	g_job.path = "/work/mp/again";
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 0600;
	job_start(&g_job);
	creates = g_daemon.creates;
	expect_request(&g_daemon, USERFS_OPEN, &taken);
	reply_error(&g_daemon, &taken, ESTALE);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(g_daemon.creates, creates + 1U);
	file = g_job.file;
	CHECK_EQ(file_close(file), 0);
	drain_daemon(&g_daemon);

	env_stop();
}

static void
test_remove(void)
{
	struct file *file;
	struct taken taken;
	struct userfs_reply reply;
	struct stat status;
	uint64_t before;
	unsigned changes;
	unsigned i;

	env_start(0U);

	before = sequence();
	g_job.run = run_remove;
	g_job.path = "/work/mp/a";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_UNLINK, &taken);
	CHECK_EQ(taken.request.node, NODE_ROOT);
	CHECK(kern_strcmp(taken.name, "a") == 0);
	CHECK_EQ(taken.request.mode, 0U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK(sequence() > before);
	CHECK_EQ(call_stat("/work/mp/a", &status), ENOENT);
	CHECK_EQ(call_unlink("/work/mp/a"), ENOENT);

	/* A file that is open keeps working, and fstat shows no link. */
	CHECK_EQ(call_open("/work/mp/b", O_RDONLY, 0, &file), 0);
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(status.st_nlink, 1U);
	CHECK_EQ(call_unlink("/work/mp/b"), 0);
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(status.st_nlink, 0U);
	CHECK_EQ(status.st_size, 300);
	CHECK_EQ(file->f_inode->i_linkcount, 0U);
	CHECK_EQ(file_close(file), 0);
	drain_daemon(&g_daemon);

	/* Directories: unlink refuses them, rmdir refuses a full one and a file. */
	CHECK_EQ(call_unlink("/work/mp/d"), EPERM);
	CHECK_EQ(call_rmdir("/work/mp/d"), ENOTEMPTY);
	CHECK_EQ(call_mkdir("/work/mp/empty", 0700), 0);
	CHECK_EQ(call_rmdir("/work/mp/d/e"), 0);
	CHECK_EQ(call_rmdir("/work/mp/d"), 0);
	CHECK_EQ(call_rmdir("/work/mp/empty"), 0);
	CHECK_EQ(call_stat("/work/mp/d", &status), ENOENT);
	CHECK_EQ(call_open("/work/mp/f", O_RDONLY | O_CREAT, 0600, NULL), 0);
	drain_daemon(&g_daemon);
	CHECK_EQ(call_rmdir("/work/mp/f"), ENOTDIR);

	/* A held directory that is removed shows no link. */
	CHECK_EQ(call_mkdir("/work/mp/held", 0700), 0);
	{
		struct inode *held;

		held = hold("/work/mp/held");
		CHECK_EQ(call_rmdir("/work/mp/held"), 0);
		CHECK_EQ(held->i_linkcount, 0U);
		inode_release(held);
	}

	/* The daemon's view can differ from the kernel's, and its answers stand. */
	CHECK_EQ(call_open("/work/mp/g", O_RDONLY | O_CREAT, 0600, NULL), 0);
	drain_daemon(&g_daemon);
	changes = g_daemon.changes;
	g_job.run = run_remove;
	g_job.path = "/work/mp/g";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_UNLINK, &taken);
	before = sequence();
	reply_error(&g_daemon, &taken, EISDIR);
	CHECK_EQ(job_join(&g_job), EISDIR);
	CHECK_EQ(sequence(), before + 1U);
	CHECK_EQ(g_daemon.changes, changes);

	for (i = 0U; i < 4U; i++) {
		CHECK_EQ(call_mkdir("/work/mp/h", 0700), i == 0U ? 0 : EEXIST);
		g_job.run = run_remove;
		g_job.path = i < 2U ? "/work/mp/g" : "/work/mp/h";
		g_job.flags = i < 2U ? 0 : 1;
		job_start(&g_job);
		expect_request(&g_daemon, i < 2U ? USERFS_UNLINK : USERFS_RMDIR, &taken);
		reply_init(&reply, taken.request.id);
		reply.attr.node = 60U;
		reply.attr.nlink = 0U;
		if (i == 0U)
			reply.attr.mode = S_IFDIR | 0700U;
		else if (i == 1U)
			reply.attr.node = NODE_ROOT;
		else if (i == 2U)
			reply.attr.mode = S_IFREG | 0600U;
		else
			reply.attr.mode = 0U;
		if (i == 1U)
			reply.attr.mode = S_IFREG | 0600U;
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		CHECK_EQ(job_join(&g_job), EIO);
	}

	env_stop();
}

static void
test_rename(void)
{
	struct file *file;
	struct file *victim;
	struct taken taken;
	struct userfs_reply reply;
	struct stat status;
	uint64_t before;
	uint64_t a_ino;
	unsigned changes;
	unsigned i;

	env_start(0U);

	/* The same name does nothing and asks nothing. */
	changes = g_daemon.changes;
	CHECK_EQ(call_rename("/work/mp/a", "/work/mp/a", 0U), 0);
	CHECK_EQ(g_daemon.changes, changes);

	before = sequence();
	g_job.run = run_rename;
	g_job.path = "/work/mp/a";
	g_job.path2 = "/work/mp/c";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_RENAME, &taken);
	CHECK_EQ(taken.request.node, NODE_ROOT);
	CHECK_EQ(taken.request.node2, NODE_ROOT);
	CHECK_EQ(taken.request.flags, 0U);
	CHECK(kern_strcmp(taken.name, "a") == 0);
	CHECK(kern_strcmp(taken.name2, "c") == 0);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK(sequence() > before);
	CHECK_EQ(call_stat("/work/mp/c", &status), 0);
	CHECK_EQ(status.st_ino, NODE_A);
	CHECK_EQ(call_stat("/work/mp/a", &status), ENOENT);

	/* Into another directory, and back. */
	g_job.run = run_rename;
	g_job.path = "/work/mp/c";
	g_job.path2 = "/work/mp/d/c";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_RENAME, &taken);
	CHECK_EQ(taken.request.node, NODE_ROOT);
	CHECK_EQ(taken.request.node2, NODE_D);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(call_stat("/work/mp/d/c", &status), 0);
	CHECK_EQ(status.st_ino, NODE_A);
	CHECK_EQ(call_rename("/work/mp/d/c", "/work/mp/c", 0U), 0);

	/* The moved file stays open and known. */
	CHECK_EQ(call_open("/work/mp/c", O_RDONLY, 0, &file), 0);
	a_ino = file->f_inode->i_ino;
	CHECK_EQ(call_rename("/work/mp/c", "/work/mp/moved", 0U), 0);
	CHECK_EQ(call_getattr(file->f_inode, &status), 0);
	CHECK_EQ(status.st_ino, a_ino);
	CHECK_EQ(status.st_ctime, dn_by_id(NODE_A)->ctime);
	CHECK_EQ(file_close(file), 0);
	drain_daemon(&g_daemon);

	/* A replaced file that is open shows no link. */
	CHECK_EQ(call_open("/work/mp/b", O_RDONLY, 0, &victim), 0);
	CHECK_EQ(call_rename("/work/mp/moved", "/work/mp/b", 0U), 0);
	CHECK_EQ(call_getattr(victim->f_inode, &status), 0);
	CHECK_EQ(status.st_nlink, 0U);
	CHECK_EQ(victim->f_inode->i_linkcount, 0U);
	CHECK_EQ(call_stat("/work/mp/b", &status), 0);
	CHECK_EQ(status.st_ino, NODE_A);
	CHECK_EQ(file_close(victim), 0);
	drain_daemon(&g_daemon);

	/* NOREPLACE: the generic check, and the daemon when the name came later. */
	CHECK_EQ(call_open("/work/mp/t", O_RDONLY | O_CREAT, 0600, NULL), 0);
	drain_daemon(&g_daemon);
	changes = g_daemon.changes;
	CHECK_EQ(call_rename("/work/mp/b", "/work/mp/t", RENAME_NOREPLACE), EEXIST);
	CHECK_EQ(g_daemon.changes, changes);
	g_job.run = run_rename;
	g_job.path = "/work/mp/b";
	g_job.path2 = "/work/mp/later";
	g_job.flags = (int)RENAME_NOREPLACE;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_RENAME, &taken);
	CHECK_EQ(taken.request.flags, USERFS_RENAME_NOREPLACE);
	(void)dn_add(NODE_ROOT, "later", S_IFREG | 0600U, 0U);
	before = sequence();
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), EEXIST);
	CHECK_EQ(sequence(), before + 1U);
	CHECK_EQ(call_rename("/work/mp/b", "/work/mp/b2", RENAME_NOREPLACE), 0);

	/* A change of case alone is a rename, because LOOKUP tells the two apart. */
	changes = g_daemon.changes;
	CHECK_EQ(call_rename("/work/mp/t", "/work/mp/T", 0U), 0);
	CHECK_EQ(g_daemon.changes, changes + 1U);
	CHECK(dn_child(NODE_ROOT, "T") != NULL);
	CHECK(dn_child(NODE_ROOT, "t") == NULL);

	/* Into its own descendant: the generic walk, and the daemon's answer. */
	changes = g_daemon.changes;
	CHECK_EQ(call_rename("/work/mp/d", "/work/mp/d/e/d", 0U), EINVAL);
	CHECK_EQ(g_daemon.changes, changes);
	CHECK_EQ(call_mkdir("/work/mp/p", 0700), 0);
	g_job.run = run_rename;
	g_job.path = "/work/mp/p";
	g_job.path2 = "/work/mp/d/p";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_RENAME, &taken);
	reply_error(&g_daemon, &taken, EINVAL);
	CHECK_EQ(job_join(&g_job), EINVAL);

	/* Types that do not match, and a full directory in the way. */
	CHECK_EQ(call_rename("/work/mp/T", "/work/mp/p", 0U), EISDIR);
	CHECK_EQ(call_rename("/work/mp/p", "/work/mp/T", 0U), ENOTDIR);
	CHECK_EQ(call_rename("/work/mp/p", "/work/mp/d", 0U), ENOTEMPTY);
	CHECK_EQ(call_rename("/work/mp/d", "/work/mp/p", 0U), 0);
	CHECK_EQ(call_rename("/work/mp/p", "/work/mp/d", 0U), 0);
	CHECK_EQ(call_rename("/work/mp/nothing", "/work/mp/z", 0U), ENOENT);

	/* Replies the kernel refuses. */
	for (i = 0U; i < 3U; i++) {
		g_job.run = run_rename;
		g_job.path = "/work/mp/T";
		g_job.path2 = "/work/mp/U";
		g_job.flags = 0;
		job_start(&g_job);
		expect_request(&g_daemon, USERFS_RENAME, &taken);
		reply_init(&reply, taken.request.id);
		reply.attr.node = 50U;
		reply.attr.mode = S_IFREG | 0600U;
		reply.attr.nlink = 1U;
		if (i == 0U)
			reply.attr.node = NODE_ROOT;
		else if (i == 1U)
			reply.replaced = 50U;
		else
			reply.replaced = NODE_ROOT;
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		CHECK_EQ(job_join(&g_job), EIO);
	}

	env_stop();
}

static void
test_names(void)
{
	static char long_path[300];
	static char other_path[300];
	static char too_long[300];
	struct taken taken;
	struct stat status;
	size_t length;

	env_start(0U);

	kern_strcpy(long_path, "/work/mp/");
	length = kern_strlen(long_path);
	kern_memset(long_path + length, 'n', 255U);
	long_path[length + 255U] = '\0';
	kern_strcpy(other_path, long_path);
	other_path[length] = 'm';
	kern_strcpy(too_long, long_path);
	too_long[length + 255U] = 'n';
	too_long[length + 256U] = '\0';

	g_job.run = run_open;
	g_job.path = long_path;
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	CHECK_EQ(taken.request.name_length, 255U);
	CHECK_EQ(kern_strlen(taken.name), 255U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(file_close(g_job.file), 0);
	drain_daemon(&g_daemon);
	CHECK_EQ(call_stat(long_path, &status), 0);

	g_job.run = run_rename;
	g_job.path = long_path;
	g_job.path2 = other_path;
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_RENAME, &taken);
	CHECK_EQ(taken.request.name_length, 255U);
	CHECK_EQ(taken.request.name2_length, 255U);
	CHECK_EQ(kern_strlen(taken.name) + kern_strlen(taken.name2), 510U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(call_stat(other_path, &status), 0);
	CHECK_EQ(call_unlink(other_path), 0);

	CHECK_EQ(call_open(too_long, O_RDONLY | O_CREAT, 0600, NULL), ENAMETOOLONG);
	CHECK_EQ(call_mkdir(too_long, 0700), ENAMETOOLONG);
	CHECK_EQ(call_unlink(too_long), ENAMETOOLONG);

	env_stop();
}

static void
test_setattr(void)
{
	struct inode *a;
	struct inode *d;
	struct inode *root;
	struct stat request;
	struct stat status;
	struct taken taken;
	struct userfs_reply reply;
	uint64_t before;
	unsigned changes;
	unsigned getattrs;
	unsigned i;

	env_start(0U);
	a = hold("/work/mp/a");
	d = hold("/work/mp/d");
	root = hold("/work/mp");
	kern_memset(&request, 0, sizeof(request));

	/* A new mode: SETATTR, and the answer serves the stat that follows. */
	request.st_mode = 04755U;
	before = sequence();
	g_job.run = run_setattr;
	g_job.inode = a;
	g_job.status = request;
	g_job.mask = INODE_ATTR_MODE;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_SETATTR, &taken);
	CHECK_EQ(taken.request.node, NODE_A);
	CHECK_EQ(taken.request.flags, USERFS_SET_MODE);
	CHECK_EQ(taken.request.attr.node, NODE_A);
	CHECK_EQ(taken.request.attr.mode, S_IFREG | 0755U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK(sequence() > before);
	getattrs = g_daemon.getattrs;
	CHECK_EQ(call_getattr(a, &status), 0);
	CHECK_EQ(status.st_mode, S_IFREG | 0755U);
	CHECK_EQ(g_daemon.getattrs, getattrs);
	CHECK_EQ(a->i_mode, S_IFREG | 0755U);

	/* Set-id and sticky bits the daemon gives back are dropped. */
	request.st_mode = 0700U;
	dn_by_id(NODE_A)->mode = S_IFREG | 0700U;
	g_job.run = run_setattr;
	g_job.inode = a;
	g_job.status = request;
	g_job.mask = INODE_ATTR_MODE;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_SETATTR, &taken);
	reply_init(&reply, taken.request.id);
	dn_attr(&reply.attr, dn_by_id(NODE_A));
	reply.attr.mode = S_IFREG | 07700U;
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(a->i_mode, S_IFREG | 0700U);

	/* The owner never changes. */
	changes = g_daemon.changes;
	request.st_uid = OWNER_UID;
	request.st_gid = OWNER_UID;
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_UID | INODE_ATTR_GID), 0);
	CHECK_EQ(g_daemon.changes, changes);
	request.st_uid = OTHER_UID;
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_UID), EPERM);
	request.st_uid = OWNER_UID;
	request.st_gid = OTHER_UID;
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_GID), EPERM);
	request.st_mode = 0600U;
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_GID | INODE_ATTR_MODE), EPERM);
	CHECK_EQ(g_daemon.changes, changes);
	CHECK_EQ(a->i_mode, S_IFREG | 0700U);
	request.st_gid = OWNER_UID;

	/* A change of the change time alone asks nothing. */
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_CTIME), 0);
	CHECK_EQ(g_daemon.changes, changes);

	/* The times, given and taken from the clock. */
	request.st_atime = 11;
	request.st_atim.tv_nsec = 12;
	request.st_mtime = 13;
	request.st_mtim.tv_nsec = 14;
	g_job.run = run_setattr;
	g_job.inode = a;
	g_job.status = request;
	g_job.mask = INODE_ATTR_ATIME | INODE_ATTR_MTIME | INODE_ATTR_CTIME;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_SETATTR, &taken);
	CHECK_EQ(taken.request.flags, USERFS_SET_ATIME | USERFS_SET_MTIME);
	CHECK_EQ(taken.request.attr.atime, 11);
	CHECK_EQ(taken.request.attr.atime_nsec, 12U);
	CHECK_EQ(taken.request.attr.mtime, 13);
	CHECK_EQ(taken.request.attr.mtime_nsec, 14U);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	CHECK_EQ(call_getattr(a, &status), 0);
	CHECK_EQ(status.st_atime, 11);
	CHECK_EQ(status.st_mtime, 13);
	userfs_stub_realtime_set(REALTIME + 5, 0);
	g_job.run = run_setattr;
	g_job.inode = a;
	g_job.status = request;
	g_job.mask = INODE_ATTR_ATIME_NOW | INODE_ATTR_MTIME_NOW;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_SETATTR, &taken);
	CHECK_EQ(taken.request.flags, USERFS_SET_ATIME | USERFS_SET_MTIME);
	CHECK_EQ(taken.request.attr.atime, REALTIME + 5);
	CHECK_EQ(taken.request.attr.mtime, REALTIME + 5);
	daemon_auto(&g_daemon, &taken);
	CHECK_EQ(job_join(&g_job), 0);
	userfs_stub_realtime_set(REALTIME, 0);

	/* The root is the kernel's. */
	changes = g_daemon.changes;
	request.st_mode = 0755U;
	CHECK_EQ(call_setattr(root, &request, INODE_ATTR_MODE), EPERM);
	CHECK_EQ(call_setattr(root, &request, INODE_ATTR_UID), EPERM);
	CHECK_EQ(call_setattr(root, &request, INODE_ATTR_MTIME), EPERM);
	CHECK_EQ(g_daemon.changes, changes);

	/* Answers the kernel refuses, and the daemon's refusal. */
	for (i = 0U; i < 4U; i++) {
		g_job.run = run_setattr;
		g_job.inode = a;
		g_job.status = request;
		g_job.mask = INODE_ATTR_MODE;
		job_start(&g_job);
		expect_request(&g_daemon, USERFS_SETATTR, &taken);
		reply_init(&reply, taken.request.id);
		dn_attr(&reply.attr, dn_by_id(NODE_A));
		if (i == 0U)
			reply.attr.node = NODE_B;
		else if (i == 1U)
			reply.attr.mode = S_IFDIR | 0700U;
		else if (i == 2U)
			reply.attr.size = (uint64_t)INT64_MAX + 1U;
		else
			reply.error = EPERM;
		if (i == 3U)
			kern_memset(&reply.attr, 0, sizeof(reply.attr));
		before = sequence();
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		CHECK_EQ(job_join(&g_job), i == 3U ? EPERM : EIO);
		CHECK_EQ(sequence(), before + 1U);
		CHECK_EQ(a->i_mode, S_IFREG | 0700U);
	}

	/* The root's times follow the names made and removed in it. */
	root->i_mtime.tv_sec = 5;
	root->i_ctime.tv_sec = 6;
	CHECK_EQ(call_mkdir("/work/mp/q", 0700), 0);
	CHECK_EQ(call_getattr(root, &status), 0);
	CHECK_EQ(status.st_mtime, REALTIME);
	CHECK_EQ(status.st_ctime, REALTIME);
	CHECK_EQ(status.st_mode, S_IFDIR | 0700U);
	root->i_mtime.tv_sec = 5;
	CHECK_EQ(call_rmdir("/work/mp/q"), 0);
	CHECK_EQ(call_getattr(root, &status), 0);
	CHECK_EQ(status.st_mtime, REALTIME);
	root->i_mtime.tv_sec = 5;
	CHECK_EQ(call_rename("/work/mp/b", "/work/mp/b9", 0U), 0);
	CHECK_EQ(call_getattr(root, &status), 0);
	CHECK_EQ(status.st_mtime, REALTIME);
	root->i_mtime.tv_sec = 5;
	g_job.run = run_mkdir;
	g_job.path = "/work/mp/q";
	g_job.mode = 0700;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_MKDIR, &taken);
	reply_error(&g_daemon, &taken, EROFS);
	CHECK_EQ(job_join(&g_job), EROFS);
	CHECK_EQ(call_getattr(root, &status), 0);
	CHECK_EQ(status.st_mtime, 5);

	/* Another directory is asked again after a name in it. */
	CHECK_EQ(call_getattr(d, &status), 0);
	getattrs = g_daemon.getattrs;
	CHECK_EQ(call_getattr(d, &status), 0);
	CHECK_EQ(g_daemon.getattrs, getattrs);
	CHECK_EQ(call_mkdir("/work/mp/d/r", 0700), 0);
	dn_by_id(NODE_D)->mtime = 999;
	CHECK_EQ(call_getattr(d, &status), 0);
	CHECK_EQ(status.st_mtime, 999);

	inode_release(a);
	inode_release(d);
	inode_release(root);
	env_stop();
}

/* A GETATTR and changes that cross on their way. */
static void
test_crossing(void)
{
	static struct job reader;
	static struct job writer;
	static struct job second;
	struct inode *a;
	struct stat request;
	struct stat status;
	struct taken get;
	struct taken set;
	struct taken set2;
	struct userfs_reply old_reply;
	unsigned getattrs;
	unsigned order;

	env_start(0U);
	a = hold("/work/mp/a");
	kern_memset(&request, 0, sizeof(request));

	for (order = 0U; order < 2U; order++) {
		userfs_stub_clock_advance(1000U);
		reader.run = run_getattr;
		reader.inode = a;
		job_start(&reader);
		expect_request(&g_daemon, USERFS_GETATTR, &get);
		model_serve(&get, &old_reply);

		request.st_mode = order == 0U ? 0611U : 0622U;
		writer.run = run_setattr;
		writer.inode = a;
		writer.status = request;
		writer.mask = INODE_ATTR_MODE;
		job_start(&writer);
		expect_request(&g_daemon, USERFS_SETATTR, &set);

		if (order == 0U) {
			CHECK_EQ(send_reply(&g_daemon, &old_reply), 0);
			CHECK_EQ(job_end(&reader), 0);
			daemon_auto(&g_daemon, &set);
			CHECK_EQ(job_join(&writer), 0);
		} else {
			daemon_auto(&g_daemon, &set);
			CHECK_EQ(job_join(&writer), 0);
			CHECK_EQ(send_reply(&g_daemon, &old_reply), 0);
			CHECK_EQ(job_end(&reader), 0);
		}

		getattrs = g_daemon.getattrs;
		CHECK_EQ(a->i_mode, S_IFREG | request.st_mode);
		CHECK_EQ(call_getattr(a, &status), 0);
		CHECK_EQ(status.st_mode, S_IFREG | request.st_mode);
		CHECK_EQ(g_daemon.getattrs, getattrs);
	}

	/* Two changes whose answers cross: the kernel asks again. */
	request.st_mode = 0601U;
	writer.run = run_setattr;
	writer.inode = a;
	writer.status = request;
	writer.mask = INODE_ATTR_MODE;
	job_start(&writer);
	expect_request(&g_daemon, USERFS_SETATTR, &set);
	request.st_mode = 0602U;
	second.run = run_setattr;
	second.inode = a;
	second.status = request;
	second.mask = INODE_ATTR_MODE;
	job_start(&second);
	expect_request(&g_daemon, USERFS_SETATTR, &set2);

	/* The daemon makes the second change first, and answers in the other order. */
	{
		struct userfs_reply reply2;
		struct userfs_reply reply1;

		model_serve(&set2, &reply2);
		model_serve(&set, &reply1);
		CHECK_EQ(send_reply(&g_daemon, &reply1), 0);
		CHECK_EQ(job_end(&writer), 0);
		CHECK_EQ(send_reply(&g_daemon, &reply2), 0);
		CHECK_EQ(job_end(&second), 0);
	}
	getattrs = g_daemon.getattrs;
	CHECK_EQ(call_getattr(a, &status), 0);
	CHECK_EQ(status.st_mode, S_IFREG | 0601U);
	CHECK_EQ(g_daemon.getattrs, getattrs + 1U);
	CHECK_EQ(a->i_mode, S_IFREG | 0601U);

	inode_release(a);
	env_stop();
}

/* A caller that gives up, and a daemon that dies. */
static void
test_abandon(void)
{
	struct taken taken;
	struct userfs_reply reply;
	struct stat status;
	uint64_t before;

	env_start(0U);

	before = sequence();
	g_job.run = run_open;
	g_job.path = "/work/mp/late";
	g_job.flags = O_RDONLY | O_CREAT;
	g_job.mode = 0600;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_CREATE, &taken);
	userfs_stub_set_signal_fatal(&g_job.thr, SIGNAL_FATAL_KILL);
	CHECK_EQ(job_end(&g_job), EINTR);
	CHECK(sequence() > before);
	model_serve(&taken, &reply);
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(call_stat("/work/mp/late", &status), 0);
	CHECK_EQ(status.st_mode, S_IFREG | 0600U);

	/* A daemon that answers too late. */
	before = sequence();
	g_job.run = run_mkdir;
	g_job.path = "/work/mp/slow";
	g_job.mode = 0700;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_MKDIR, &taken);
	userfs_stub_clock_advance(60000U);
	CHECK_EQ(job_end(&g_job), ETIMEDOUT);
	CHECK(sequence() > before);
	model_serve(&taken, &reply);
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(call_stat("/work/mp/slow", &status), 0);

	/* The daemon dies with a change on its way. */
	before = sequence();
	g_job.run = run_remove;
	g_job.path = "/work/mp/b";
	g_job.flags = 0;
	job_start(&g_job);
	expect_request(&g_daemon, USERFS_UNLINK, &taken);
	daemon_dies(&g_daemon);
	CHECK_EQ(job_end(&g_job), EIO);
	g_job.run = run_mkdir;
	g_job.path = "/work/mp/after";
	g_job.mode = 0700;
	job_start(&g_job);
	CHECK_EQ(job_end(&g_job), EIO);
}

static void
test_read_only(void)
{
	struct inode *a;
	struct stat request;
	unsigned changes;

	env_start(USERFS_MOUNT_READONLY);
	a = hold("/work/mp/a");
	kern_memset(&request, 0, sizeof(request));
	request.st_mode = 0600U;

	changes = g_daemon.changes + g_daemon.creates;
	CHECK_EQ(call_open("/work/mp/n", O_RDONLY | O_CREAT, 0600, NULL), EROFS);
	CHECK_EQ(call_mkdir("/work/mp/n", 0700), EROFS);
	CHECK_EQ(call_unlink("/work/mp/a"), EROFS);
	CHECK_EQ(call_rmdir("/work/mp/d"), EROFS);
	CHECK_EQ(call_rename("/work/mp/a", "/work/mp/n", 0U), EROFS);
	CHECK_EQ(call_setattr(a, &request, INODE_ATTR_MODE), EROFS);
	CHECK_EQ(g_daemon.changes + g_daemon.creates, changes);

	inode_release(a);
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

	userfs_stub_printf("test_create\n");
	test_create();
	userfs_stub_printf("test_open_stale\n");
	test_open_stale();
	userfs_stub_printf("test_remove\n");
	test_remove();
	userfs_stub_printf("test_rename\n");
	test_rename();
	userfs_stub_printf("test_names\n");
	test_names();
	userfs_stub_printf("test_setattr\n");
	test_setattr();
	userfs_stub_printf("test_crossing\n");
	test_crossing();
	userfs_stub_printf("test_read_only\n");
	test_read_only();
	userfs_stub_printf("test_abandon\n");
	test_abandon();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-names-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}
	userfs_stub_printf("userfs-names-host-test: PASS\n");
	return 0;
}
