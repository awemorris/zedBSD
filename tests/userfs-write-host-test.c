/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for writing the content of a file: the fetch of every byte and
 * the MODIFY before the first change, O_TRUNC, truncation through a
 * descriptor and by path, the size and the times the node takes back, the
 * RELEASE that says the file was modified, and fsync.
 *
 * The test thread is the daemon.  model[] holds what the file must be after
 * each step: the bytes of the daemon's copy, then the bytes the program wrote
 * over them.  The bytes of a unit that has not been filled are 0xEE.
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
#include "kern/clock.h"
#include "kern/fs/userfs-internal.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/stat.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "tests/userfs-host-stubs.h"

#define OWNER_UID		1000U
#define BACKING_COUNT		12U
#define BACKING_ROOM		(6U * 1024U * 1024U)
#define ORD_NODE_MAX		(4U + BACKING_COUNT)
#define TREE_NODE_MAX		8U
#define RELEASE_MAX		64U
#define ENTRY_MAX		8U

#define UNIT			65536ULL
#define HOLE			0xeeU

/* The bytes of the file most tests read: four units and a little. */
#define FILE_SIZE		(4U * 65536U + 100U)

/* The descriptors of the daemon: the backings, then the bad ones. */
#define FD_BACKING		10
#define FD_DIRECTORY		40
#define FD_PSEUDO		41
#define FD_READONLY		42
#define FD_WRITEONLY		43

/* The backings of the two files of the tree and of the list. */
#define BACKING_A		0U
#define BACKING_B		1U
#define BACKING_LIST		2U
#define BACKING_SPARE		3U

/* The node numbers of the daemon's tree. */
#define NODE_A			2U
#define NODE_B			3U
#define NODE_DIR		4U

/* How many 1 ms steps of waiting for a request make a hang. */
#define PUMP_STEPS		20000U

#ifdef KERN_USER_ABI_LP64
#define OFF_LIMIT		((uint64_t)INT64_MAX)
#else
#define OFF_LIMIT		((uint64_t)INT32_MAX)
#endif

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
struct tree_node {
	uint64_t id;
	const char *name;
	uint32_t mode;
	uint64_t size;
	int64_t mtime;
	int64_t ctime;
	uint32_t ctime_nsec;
	unsigned backing;
};

struct test_env {
	struct mount *root_m;
	struct cwdinfo ctx;
	struct ucred owner_cred;
	struct ucred root_cred;
	struct process daemon_proc;
	struct process daemon2_proc;
	struct process app_proc;
	struct process root_proc;
	struct thread main_thr;
	unsigned setup_allocs;
	unsigned setup_files;
	unsigned setup_refs;
};

/* One daemon: its channel, its mount and the RELEASEs it received. */
struct daemon_state {
	struct process *process;
	struct file *devf;
	struct userfs_connection *conn;
	const char *path;
	struct userfs_request releases[RELEASE_MAX];
	unsigned release_count;
	unsigned lookups;
	unsigned getattrs;
	unsigned answer_errors;
};

/* One request taken by the daemon. */
struct taken {
	struct userfs_request request;
	char name[USERFS_NAME_MAX + 1U];
};

/* A call of the program or of the daemon, run in its own thread. */
struct job {
	struct process *process;	/* NULL for the program */
	struct userfs_fill fill;
	off_t offset;
	size_t length;
	unsigned how;
	unsigned refuse_wait;
	struct thread thr;
	void *handle;
	int (*run)(struct job *job);
	const char *path;
	int flags;
	struct file *file;
	int error;
	int done;
	/* For a readdir job. */
	unsigned limit;
	unsigned entries;
	int eof;
	/* For a write, a truncation, a SETATTR or a stat. */
	const unsigned char *data;
	uint64_t growth_limit;
	int64_t seconds;
	ssize_t written;
	int exceeded;
	struct stat status;
};

/* One name the program read. */
struct seen_entry {
	uint64_t ino;
	unsigned type;
	off_t position;		/* the position after it */
	char name[24];
};

/* What the copyout hook does when the OPEN is being copied out. */
struct copy_hook {
	struct job *job;
	int fail;
	unsigned fired;
};

static unsigned test_checks;
static unsigned test_failures;
static struct ord_node ord_nodes[ORD_NODE_MAX];
static unsigned ord_count;
static unsigned char backing_data[BACKING_COUNT][BACKING_ROOM];
static off_t backing_size[BACKING_COUNT];
static struct inode *backing_inode[BACKING_COUNT];
static struct file *backing_file[BACKING_COUNT];
static struct file *bad_files[4];
static struct tree_node tree[TREE_NODE_MAX];
static unsigned tree_count;
static struct test_env g_env;
static struct daemon_state g_daemon;
static char backing_names[BACKING_COUNT][4];
static struct userfs_reply last_reply;
static unsigned char remote[BACKING_ROOM];
static unsigned write_hold;
static unsigned write_held;
static unsigned write_count;
static int write_error;
static unsigned inner_fsyncs;
static unsigned mount_flags;
static unsigned char model[BACKING_ROOM];
static uint64_t model_size;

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
static ssize_t ord_reg_pwrite(struct file *file, const void *buffer, size_t length, off_t offset);
static ssize_t ord_reg_pread(struct file *file, void *buffer, size_t length, off_t offset);
static ssize_t ord_reg_read(struct file *file, void *buffer, size_t length);
static ssize_t ord_reg_write(struct file *file, const void *buffer, size_t length);
static int ord_reg_fsync(struct file *file);
static int ord_truncate(struct inode *inode, off_t size);
static int ord_setattr(struct inode *inode, const struct stat *status, unsigned mask);
static void touch_backing(struct inode *inode);

#define CHECK(expr) check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b) check_eq_u64((uint64_t)(a), (uint64_t)(b), #a " == " #b, __LINE__)

static const struct inode_ops ord_inode_ops = {
	.lookup = ord_lookup,
	.truncate = ord_truncate,
	.setattr = ord_setattr,
};

/* getcwd walks the parents by reading them, to name the mount point. */
static const struct file_ops ord_dir_ops = {
	.readdir = ord_dir_readdir,
};

static const struct file_ops ord_reg_ops = {
	.read = ord_reg_read,
	.pread = ord_reg_pread,
	.pwrite = ord_reg_pwrite,
	.write = ord_reg_write,
	.fsync = ord_reg_fsync,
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
	userfs_stub_printf("userfs-write-host-test: FAIL\n");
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

/* Reads a backing at the position of the open. */
static ssize_t
ord_reg_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	ssize_t got;

	got = ord_reg_pread(file, buffer, length, file->f_offset);
	if (got > 0)
		file->f_offset += (off_t)got;
	return got;
}

/* Writes a backing, which a test may stop or fail. */
static ssize_t
ord_reg_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	struct ord_node *node;

	node = (struct ord_node *)file->f_inode->i_data;
	if (__atomic_load_n(&write_hold, __ATOMIC_SEQ_CST) != 0U) {
		__atomic_store_n(&write_held, 1U, __ATOMIC_SEQ_CST);
		while (__atomic_load_n(&write_hold, __ATOMIC_SEQ_CST) != 0U)
			userfs_stub_sleep_ms(1U);
	}

	__atomic_add_fetch(&write_count, 1U, __ATOMIC_SEQ_CST);
	if (write_error != 0)
		return -write_error;
	if (offset < 0 || (uint64_t)offset + length > BACKING_ROOM)
		return -EFBIG;
	kern_memcpy(&backing_data[node->backing][offset], buffer, length);
	if (offset + (off_t)length > file->f_inode->i_size) {
		file->f_inode->i_size = offset + (off_t)length;
		backing_size[node->backing] = file->f_inode->i_size;
	}
	touch_backing(file->f_inode);
	return (ssize_t)length;
}

/* Puts the time of a change on a backing. */
static void
touch_backing(
	struct inode *inode)
{
	struct inode_time now;

	clock_realtime(&now.tv_sec, &now.tv_nsec);
	inode->i_mtime = now;
	inode->i_ctime = now;
}

/* Writes a backing at the position of the open, as the program's write does. */
static ssize_t
ord_reg_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	struct ord_node *node;
	off_t offset;
	off_t end;

	node = (struct ord_node *)file->f_inode->i_data;
	offset = file->f_offset;
	if (write_error != 0)
		return -write_error;
	if (offset < 0 || (uint64_t)offset + length > BACKING_ROOM)
		return -EFBIG;
	kern_memcpy(&backing_data[node->backing][offset], buffer, length);
	end = offset + (off_t)length;
	if (end > file->f_inode->i_size) {
		file->f_inode->i_size = end;
		backing_size[node->backing] = end;
	}
	touch_backing(file->f_inode);
	file->f_offset = end;
	return (ssize_t)length;
}

static int
ord_reg_fsync(
	struct file *file)
{
	(void)file;
	__atomic_add_fetch(&inner_fsyncs, 1U, __ATOMIC_SEQ_CST);
	return 0;
}

/* Cuts or grows a backing; what comes back after a cut is zero. */
static int
ord_truncate(
	struct inode *inode,
	off_t size)
{
	struct ord_node *node;
	off_t old;

	node = (struct ord_node *)inode->i_data;
	if (node->backing < 0 || size < 0 || (uint64_t)size > BACKING_ROOM)
		return EFBIG;
	old = inode->i_size;
	if (size < old)
		kern_memset(&backing_data[node->backing][size], 0, (size_t)(old - size));
	backing_size[node->backing] = size;
	return 0;
}

/* A backing keeps the times it is given; the generic code holds them. */
static int
ord_setattr(
	struct inode *inode,
	const struct stat *status,
	unsigned mask)
{
	(void)inode;
	(void)status;
	(void)mask;
	return 0;
}

/* Gives a backing a new size, in the inode that is already open too. */
static void
resize_backing(
	unsigned backing,
	off_t size)
{
	backing_size[backing] = size;
	if (backing_inode[backing] != NULL)
		backing_inode[backing]->i_size = size;
}

static struct tree_node *
tree_add(
	uint64_t id,
	const char *name,
	uint32_t mode,
	unsigned backing)
{
	struct tree_node *node;

	node = &tree[tree_count];
	node->id = id;
	node->name = name;
	node->mode = mode;
	node->size = 0U;
	node->mtime = 2222;
	node->backing = backing;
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

/* The right byte of a node at a position: never the byte of a hole. */
static unsigned char
right_byte(
	uint64_t id,
	uint64_t position)
{
	unsigned char byte;

	byte = (unsigned char)(position * 7U + (position >> 16) * 3U + id);
	if (byte == HOLE)
		byte = 0x11U;
	return byte;
}

/* Makes a file of the tree size bytes long, all of them still only remote. */
static void
set_file(
	uint64_t id,
	uint64_t size)
{
	struct tree_node *node;
	size_t i;
	size_t room;

	node = tree_by_id(id);
	node->size = size;
	room = (size_t)size;
	if (size > BACKING_ROOM)
		room = BACKING_ROOM;
	for (i = 0U; i < room; i++) {
		backing_data[node->backing][i] = HOLE;
		if (id == NODE_A)
			remote[i] = right_byte(id, i);
	}
	resize_backing(node->backing, (off_t)size);
}

static void
fill_attr(
	struct userfs_attr *attr,
	const struct tree_node *node)
{
	kern_memset(attr, 0, sizeof(*attr));
	attr->node = node->id;
	attr->mode = node->mode;
	attr->size = node->size;
	attr->blocks = (node->size + 511U) / 512U;
	attr->nlink = 1U;
	attr->mtime = node->mtime;
	attr->ctime = node->ctime;
	attr->ctime_nsec = node->ctime_nsec;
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

/* Takes one request without waiting: 0, or EAGAIN when none is queued. */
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
	if (request->name_offset != 0U) {
		kern_memcpy(out->name, (const char *)message + request->name_offset,
			    request->name_length);
		out->name[request->name_length] = '\0';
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
reply_init(
	struct userfs_reply *reply,
	uint64_t id)
{
	kern_memset(reply, 0, sizeof(*reply));
	reply->size = (uint32_t)sizeof(*reply);
	reply->id = id;
	reply->descriptor = -1;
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

/* The good answer to an OPEN of a node of the tree. */
static void
open_reply(
	const struct taken *request,
	struct userfs_reply *reply)
{
	struct tree_node *node;

	node = tree_by_id(request->request.node);
	reply_init(reply, request->request.id);
	reply->descriptor = FD_BACKING + (int)node->backing;
	reply->flags = 0U;
	fill_attr(&reply->attr, node);
}

static void
answer_open(
	struct daemon_state *daemon,
	const struct taken *request)
{
	struct userfs_reply reply;

	open_reply(request, &reply);
	CHECK_EQ(send_reply(daemon, &reply), 0);
}

/* Answers the names and attributes, and notes each RELEASE. */
static int
daemon_auto(
	struct daemon_state *daemon,
	const struct taken *taken)
{
	struct userfs_reply reply;
	struct tree_node *node;
	unsigned i;

	if (taken->request.kind == USERFS_RELEASE) {
		/* A modified file's size and times are the daemon's new ones. */
		node = tree_by_id(taken->request.node);
		if (node != NULL && (taken->request.flags & USERFS_RELEASE_MODIFIED) != 0U) {
			node->size = taken->request.attr.size;
			node->mtime = taken->request.attr.mtime;
			node->ctime = taken->request.attr.ctime;
			node->ctime_nsec = taken->request.attr.ctime_nsec;
		}
		CHECK(daemon->release_count < RELEASE_MAX);
		if (daemon->release_count < RELEASE_MAX) {
			daemon->releases[daemon->release_count] = taken->request;
			daemon->release_count++;
		}
		return 1;
	}

	reply_init(&reply, taken->request.id);
	node = NULL;
	if (taken->request.kind == USERFS_GETATTR) {
		daemon->getattrs++;
		node = tree_by_id(taken->request.node);
	} else if (taken->request.kind == USERFS_LOOKUP) {
		daemon->lookups++;
		for (i = 0U; i < tree_count; i++) {
			if (kern_strcmp(tree[i].name, taken->name) == 0)
				node = &tree[i];
		}
	} else {
		return 0;
	}

	if (node == NULL)
		reply.error = ENOENT;
	else
		fill_attr(&reply.attr, node);

	/* A REPLY may fail for a test that starves the kernel of memory; it is sent again. */
	if (send_reply(daemon, &reply) != 0) {
		daemon->answer_errors++;
		CHECK_EQ(send_reply(daemon, &reply), 0);
	}
	return 1;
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
				(void)daemon_auto(daemon, out);
			return;
		}
		if (daemon_auto(daemon, out) == 0)
			give_up("an unexpected request");
	}
	give_up("a request did not come");
}

/* Takes every RELEASE and name request that is queued now. */
static void
drain_daemon(
	struct daemon_state *daemon)
{
	struct taken taken;

	while (daemon_take(daemon, &taken) == 0) {
		if (daemon_auto(daemon, &taken) == 0)
			give_up("a request was not expected");
	}
}

/*
 * Waits until waiters threads sleep and nothing more is queued, so that a
 * program that would send a request has sent it.
 */
static void
settle(
	struct daemon_state *daemon,
	unsigned waiters)
{
	struct taken taken;
	unsigned steps;
	unsigned quiet;
	int error;

	quiet = 0U;
	for (steps = 0U; steps < PUMP_STEPS && quiet < 30U; steps++) {
		error = daemon_take(daemon, &taken);
		if (error == 0) {
			if (daemon_auto(daemon, &taken) == 0)
				give_up("a request was not expected while settling");
			quiet = 0U;
			continue;
		}
		if (userfs_stub_waiters_count() == waiters)
			quiet++;
		else
			quiet = 0U;
		pause_briefly();
	}
	if (quiet < 30U)
		give_up("the threads did not settle");
}

/* The program's side of a job. */
static void *
job_main(
	void *arg)
{
	struct job *job;

	job = (struct job *)arg;
	{
		struct process *process;

		process = job->process;
		if (process == NULL)
			process = &g_env.app_proc;
		userfs_stub_init_thread(&job->thr, process);
		userfs_stub_bind_thread(&job->thr, process);
		job->thr.external_wait_refused = job->refuse_wait;
	}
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

/* Waits for a job to end, serving the names it asks for, and gives its error. */
static int
job_join(
	struct daemon_state *daemon,
	struct job *job)
{
	struct taken taken;
	unsigned steps;

	for (steps = 0U; steps < PUMP_STEPS && job_done(job) == 0; steps++) {
		if (daemon_take(daemon, &taken) != 0) {
			pause_briefly();
			continue;
		}
		if (daemon_auto(daemon, &taken) == 0) {
			CHECK_EQ(taken.request.kind, 0U);
			reply_error(daemon, &taken, EIO);
		}
	}
	if (job_done(job) == 0)
		give_up("a job did not end");
	userfs_stub_thread_join(job->handle);
	userfs_stub_set_signal_fatal(&job->thr, SIGNAL_FATAL_NONE);
	return job->error;
}

static int
run_open(
	struct job *job)
{
	job->file = NULL;
	return file_openat_cred(&g_env.ctx, &g_env.owner_cred, job->path, job->flags,
				0, &job->file);
}

static void
open_start(
	struct job *job,
	const char *path,
	int flags)
{
	job->run = run_open;
	job->path = path;
	job->flags = flags;
	job_start(job);
}

/* The one RELEASE that should have come since mark. */
static void
expect_release(
	struct daemon_state *daemon,
	unsigned mark,
	uint64_t content,
	uint32_t flags)
{
	struct taken taken;

	if (daemon->release_count == mark)
		expect_request(daemon, USERFS_RELEASE, &taken);
	CHECK_EQ(daemon->release_count, mark + 1U);
	if (daemon->release_count > mark) {
		CHECK_EQ(daemon->releases[mark].content, content);
		CHECK_EQ(daemon->releases[mark].flags, flags);
		CHECK_EQ(daemon->releases[mark].id, 0U);
	}
}

/* Mounts a daemon on a path, with its channel in non-blocking mode. */
static void
mount_daemon(
	struct daemon_state *daemon,
	struct process *process,
	const char *path)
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
	req.flags = mount_flags;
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

/* Gives each daemon the same descriptors for the backings and the bad files. */
static void
bind_descriptors(
	struct process *process)
{
	unsigned i;

	for (i = 0U; i < BACKING_COUNT; i++)
		CHECK(userfs_stub_bind_fd(process, FD_BACKING + (int)i, backing_file[i]) == 0);
	CHECK(userfs_stub_bind_fd(process, FD_DIRECTORY, bad_files[0]) == 0);
	CHECK(userfs_stub_bind_fd(process, FD_PSEUDO, bad_files[1]) == 0);
	CHECK(userfs_stub_bind_fd(process, FD_READONLY, bad_files[2]) == 0);
	CHECK(userfs_stub_bind_fd(process, FD_WRITEONLY, bad_files[3]) == 0);
}

static void
env_start(void)
{
	struct ord_node *work;
	struct file *walk;
	struct path root_path;
	char path[24];
	unsigned i;
	int error;

	userfs_stub_reset_all();
	ord_count = 0U;
	tree_count = 0U;
	write_error = 0;
	inner_fsyncs = 0U;
	userfs_stub_realtime_set(5000, 0);
	mount_reset();
	CHECK_EQ(file_pool_init(), 0);
	CHECK_EQ(filesystem_register(&ord_fs_type), 0);
	CHECK_EQ(userfs_init(), 0);

	init_cred_val(&g_env.root_cred, 0U);
	init_cred_val(&g_env.owner_cred, OWNER_UID);
	userfs_stub_init_process(&g_env.daemon_proc, 100, 1ULL);
	userfs_stub_init_process(&g_env.daemon2_proc, 102, 1ULL);
	userfs_stub_init_process(&g_env.app_proc, 101, 1ULL);
	userfs_stub_init_process(&g_env.root_proc, 1, 1ULL);
	g_env.daemon_proc.cred = &g_env.owner_cred;
	g_env.daemon2_proc.cred = &g_env.owner_cred;
	g_env.app_proc.cred = &g_env.owner_cred;
	g_env.root_proc.cred = &g_env.root_cred;
	userfs_stub_init_thread(&g_env.main_thr, &g_env.daemon_proc);
	set_caller(&g_env.daemon_proc, &g_env.owner_cred);

	(void)ord_add(1U, "", 0755U, 0U, -1);
	work = ord_add(1U, "work", 0777U, 0U, -1);
	(void)ord_add(work->ino, "mp", 0500U, OWNER_UID, -1);
	(void)ord_add(work->ino, "mp2", 0500U, OWNER_UID, -1);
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

	/* The daemon's tree: two files and a directory. */
	(void)tree_add(1U, "", S_IFDIR | 0700U, 0U);
	(void)tree_add(NODE_A, "a", S_IFREG | 0644U, BACKING_A);
	(void)tree_add(NODE_B, "b", S_IFREG | 0755U, BACKING_B);
	(void)tree_add(NODE_DIR, "d", S_IFDIR | 0755U, 0U);
	set_file(NODE_A, 100U);
	set_file(NODE_B, 300U);

	/* The daemon's local files, kept open so that their inodes stay. */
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
	}
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work",
				  O_RDONLY | O_DIRECTORY, 0, &bad_files[0]), 0);
	bad_files[1] = userfs_stub_alloc_file(O_RDWR);
	CHECK(bad_files[1] != NULL);
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/bd", O_RDONLY, 0,
				  &bad_files[2]), 0);
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/bd", O_WRONLY, 0,
				  &bad_files[3]), 0);
	bind_descriptors(&g_env.daemon_proc);
	bind_descriptors(&g_env.daemon2_proc);

	/* Walks to each mount point once, so that their inodes are there before counting. */
	walk = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &walk), 0);
	CHECK_EQ(file_close(walk), 0);
	walk = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp2",
				  O_RDONLY | O_DIRECTORY, 0, &walk), 0);
	CHECK_EQ(file_close(walk), 0);
	as_app();

	g_env.setup_allocs = userfs_stub_live_allocs();
	g_env.setup_files = (unsigned)file_count();
	g_env.setup_refs = userfs_stub_live_file_refs();

	mount_daemon(&g_daemon, &g_env.daemon_proc, "/work/mp");
}

/* Unmounts, closes the channel and checks that nothing stays behind. */
static void
unmount_daemon(
	struct daemon_state *daemon)
{
	struct taken taken;
	int error;

	set_caller(&g_env.root_proc, &g_env.root_cred);
	error = unmount_context_flags(&g_env.ctx, daemon->path, 0, &g_env.root_cred);
	CHECK_EQ(error, 0);
	as_app();

	/* A daemon that still has its channel is told the mount is over. */
	if (daemon->devf != NULL) {
		error = daemon_take(daemon, &taken);
		CHECK_EQ(error, ENODEV);
		CHECK_EQ(userfs_channel_close_test(daemon->devf), 0);
		userfs_stub_free_file(daemon->devf);
		daemon->devf = NULL;
	}
}

static void
env_stop(void)
{
	if (g_daemon.devf != NULL) {
		drain_daemon(&g_daemon);
		CHECK_EQ(g_daemon.conn->contents, 0U);
	}
	unmount_daemon(&g_daemon);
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

#define OFF_MAXIMUM		((off_t)(sizeof(off_t) == 8U ? INT64_MAX : INT32_MAX))

/* The FILL a daemon sends for bytes it keeps in its memory. */
static int
daemon_fill(
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	struct userfs_fill fill;

	fill.content = content;
	fill.offset = offset;
	fill.length = length;
	fill.address = (uint64_t)(uintptr_t)&remote[offset];
	return daemon_ioctl(&g_daemon, USERFS_IOC_FILL, &fill);
}

/* The FILL that says the bytes are in the local file already. */
static int
daemon_present(
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	struct userfs_fill fill;

	fill.content = content;
	fill.offset = offset;
	fill.length = length;
	fill.address = 0U;
	return daemon_ioctl(&g_daemon, USERFS_IOC_FILL, &fill);
}

static void
reply_fetch(
	const struct taken *request,
	int error)
{
	struct userfs_reply reply;

	reply_init(&reply, request->request.id);
	reply.error = (uint32_t)error;
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
}

/* Waits for the FETCH of a run and checks what it asks for. */
static void
expect_fetch(
	uint64_t content,
	uint64_t offset,
	uint64_t length,
	struct taken *request)
{
	expect_request(&g_daemon, USERFS_FETCH, request);
	CHECK_EQ(request->request.content, content);
	CHECK_EQ(request->request.node, NODE_A);
	CHECK_EQ(request->request.offset, offset);
	CHECK_EQ(request->request.length, length);
}

/* Fills what a FETCH asks for and answers it. */
static void
serve_fetch(
	const struct taken *request)
{
	CHECK_EQ(daemon_fill(request->request.content, request->request.offset,
			     request->request.length), 0);
	reply_fetch(request, 0);
}

static int
run_prepare(
	struct job *job)
{
	return file_prepare(job->file, job->how, job->offset, job->length);
}

static void
prepare_start(
	struct job *job,
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	job->process = NULL;
	job->run = run_prepare;
	job->file = file;
	job->how = how;
	job->offset = offset;
	job->length = length;
	job_start(job);
}

static int
run_fill(
	struct job *job)
{
	return userfs_channel_ioctl_test(g_daemon.devf, USERFS_IOC_FILL, (uintptr_t)&job->fill);
}

/* Starts a FILL in a thread of the daemon's, which a test can stop in the write. */
static void
fill_start(
	struct job *job,
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	job->process = &g_env.daemon_proc;
	job->run = run_fill;
	job->fill.content = content;
	job->fill.offset = offset;
	job->fill.length = length;
	job->fill.address = (uint64_t)(uintptr_t)&remote[offset];
	job_start(job);
}

/* Waits for a job that asks nothing of the daemon. */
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

/* Closes the last file of a content and takes its RELEASE. */
static void
close_content(
	struct file *file,
	uint64_t content)
{
	unsigned mark;

	mark = g_daemon.release_count;
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, content, 0U);
}

/* The bytes of the file most tests write: three units and a little. */
#define WFILE_SIZE		(3U * 65536U + 100U)

#define RANDOM_ROUNDS		700U

static struct daemon_state g_second;

static unsigned char
pattern_byte(
	unsigned seed,
	size_t position)
{
	unsigned char byte;

	byte = (unsigned char)(seed * 31U + position * 5U + 1U);
	if (byte == HOLE)
		byte = 0x22U;
	return byte;
}

/* The daemon's copy of a size bytes long file is what the model starts as. */
static void
model_reset(
	uint64_t size)
{
	kern_memset(model, 0, sizeof(model));
	if (size != 0U)
		kern_memcpy(model, remote, (size_t)size);
	model_size = size;
}

static void
model_write(
	uint64_t offset,
	const unsigned char *data,
	size_t length)
{
	kern_memcpy(&model[offset], data, length);
	if (offset + length > model_size)
		model_size = offset + length;
}

static void
model_resize(
	uint64_t size)
{
	if (size < model_size)
		kern_memset(&model[size], 0, (size_t)(model_size - size));
	model_size = size;
}

/* The local file holds exactly the model. */
static void
check_backing(void)
{
	size_t i;
	size_t bad;

	CHECK_EQ(backing_inode[BACKING_A]->i_size, model_size);
	bad = 0U;
	for (i = 0U; i < (size_t)model_size; i++) {
		if (backing_data[BACKING_A][i] != model[i])
			bad++;
	}
	CHECK_EQ(bad, 0U);
}

static int
run_write(
	struct job *job)
{
	struct file *content;
	ssize_t got;
	int error;

	job->written = 0;
	content = job->file;
	file_ref(content);
	error = file_content_enter(&content, FILE_PREPARE_WRITE, (off_t)-1, job->length);
	if (error == 0) {
		if (job->offset >= 0)
			got = file_pwrite(content, job->data, job->length, job->offset);
		else
			got = file_write(content, job->data, job->length);
		if (got < 0)
			error = (int)-got;
		else
			job->written = got;
	}
	(void)file_close(content);
	return error;
}

/* offset -1 writes at the position of the open. */
static void
write_start(
	struct job *job,
	struct file *file,
	off_t offset,
	const unsigned char *data,
	size_t length)
{
	job->process = NULL;
	job->run = run_write;
	job->file = file;
	job->offset = offset;
	job->data = data;
	job->length = length;
	job_start(job);
}

static int
run_ftruncate(
	struct job *job)
{
	job->exceeded = 0;
	return file_truncate_limited_cred(job->file, job->offset, job->growth_limit,
					  &g_env.owner_cred, &job->exceeded);
}

static void
ftruncate_start(
	struct job *job,
	struct file *file,
	off_t size,
	uint64_t growth_limit)
{
	job->process = NULL;
	job->run = run_ftruncate;
	job->file = file;
	job->offset = size;
	job->growth_limit = growth_limit;
	job_start(job);
}

/* truncate(2): the path is walked and the inode truncated. */
static int
run_truncate_path(
	struct job *job)
{
	struct path path;
	struct inode *inode;
	int error;

	job->exceeded = 0;
	error = namei_path_at(&g_env.ctx, job->path, &path);
	if (error != 0)
		return error;
	inode = path.p_inode;
	error = vfs_access(inode, &g_env.owner_cred, W_OK);
	if (error == 0)
		error = inode_write_access_begin(inode);
	if (error == 0) {
		error = inode_truncate_limited_cred(inode, job->offset, job->growth_limit,
						    &g_env.owner_cred, &job->exceeded);
		inode_write_access_end(inode);
	}
	path_release(&path);
	return error;
}

static void
truncate_path_start(
	struct job *job,
	const char *path,
	off_t size,
	uint64_t growth_limit)
{
	job->process = NULL;
	job->run = run_truncate_path;
	job->path = path;
	job->offset = size;
	job->growth_limit = growth_limit;
	job_start(job);
}

static int
run_stat(
	struct job *job)
{
	struct path path;
	int error;

	error = namei_path_at(&g_env.ctx, job->path, &path);
	if (error != 0)
		return error;
	error = inode_getattr(path.p_inode, &job->status);
	path_release(&path);
	return error;
}

static void
stat_path(
	const char *path,
	struct stat *status)
{
	static struct job job;

	job.process = NULL;
	job.run = run_stat;
	job.path = path;
	job_start(&job);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	*status = job.status;
}

/* utimes(2) of the modification time. */
static int
run_set_mtime(
	struct job *job)
{
	struct path path;
	struct stat times;
	int error;

	error = namei_path_at(&g_env.ctx, job->path, &path);
	if (error != 0)
		return error;
	kern_memset(&times, 0, sizeof(times));
	times.st_mtime = job->seconds;
	error = inode_setattr(path.p_inode, &times, INODE_ATTR_MTIME);
	path_release(&path);
	return error;
}

static void
set_mtime_start(
	struct job *job,
	int64_t seconds)
{
	job->process = NULL;
	job->run = run_set_mtime;
	job->path = "/work/mp/a";
	job->seconds = seconds;
	job_start(job);
}

static int
run_fsync(
	struct job *job)
{
	return file_fsync(job->file);
}

static void
fsync_start(
	struct job *job,
	struct file *file)
{
	job->process = NULL;
	job->run = run_fsync;
	job->file = file;
	job_start(job);
}

/* Opens a path whose OPEN the daemon answers well. */
static struct file *
open_flags(
	const char *path,
	int flags,
	struct taken *request)
{
	static struct job job;

	open_start(&job, path, flags);
	expect_request(&g_daemon, USERFS_OPEN, request);
	answer_open(&g_daemon, request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK(job.file != NULL);
	return job.file;
}

/* Opens a path while its content is in use: nothing is asked. */
static struct file *
open_again(
	const char *path,
	int flags)
{
	static struct job job;

	open_start(&job, path, flags);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK(job.file != NULL);
	return job.file;
}

/* Opens node a for writing, size bytes long, none of them in its local file. */
static struct file *
open_rw(
	uint64_t size,
	uint64_t *content)
{
	struct taken request;
	struct file *file;

	set_file(NODE_A, size);
	model_reset(size);
	file = open_flags("/work/mp/a", O_RDWR, &request);
	CHECK_EQ(request.request.flags, 0U);
	*content = request.request.content;
	return file;
}

static void
expect_modify(
	uint64_t content,
	struct taken *request)
{
	expect_request(&g_daemon, USERFS_MODIFY, request);
	CHECK_EQ(request->request.content, content);
	CHECK_EQ(request->request.node, NODE_A);
}

/* Serves the FETCH of the whole file and the MODIFY that follows. */
static void
serve_modify(
	uint64_t content,
	uint64_t size)
{
	struct taken request;

	if (size != 0U) {
		expect_fetch(content, 0U, size, &request);
		serve_fetch(&request);
	}
	expect_modify(content, &request);
	reply_fetch(&request, 0);
}

/* Takes the SETATTR of a time and answers with the node as the daemon has it. */
static void
serve_setattr(
	int64_t seconds)
{
	struct userfs_reply reply;
	struct tree_node *node;
	struct taken request;

	expect_request(&g_daemon, USERFS_SETATTR, &request);
	node = tree_by_id(request.request.node);
	node->mtime = seconds;
	reply_init(&reply, request.request.id);
	fill_attr(&reply.attr, node);
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
}

/* Closes the last file of a modified content and checks what its RELEASE says. */
static void
close_modified(
	struct file *file,
	uint64_t content,
	uint64_t size,
	int64_t mtime)
{
	unsigned mark;

	mark = g_daemon.release_count;
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, content, USERFS_RELEASE_MODIFIED);
	if (g_daemon.release_count > mark) {
		CHECK_EQ(g_daemon.releases[mark].attr.size, size);
		CHECK_EQ(g_daemon.releases[mark].attr.mtime, mtime);
	}
}

/* The whole file is fetched and MODIFY answered before a byte changes. */
static void
test_first_write(void)
{
	static struct job job;
	static unsigned char data[10];
	struct taken request;
	struct stat status;
	struct file *file;
	uint64_t content;
	unsigned getattrs;
	unsigned i;

	env_start();
	file = open_rw(WFILE_SIZE, &content);
	settle(&g_daemon, 0U);

	for (i = 0U; i < sizeof(data); i++)
		data[i] = pattern_byte(1U, i);
	write_start(&job, file, 100, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	settle(&g_daemon, 1U);
	CHECK(job_done(&job) == 0);
	CHECK_EQ(backing_data[BACKING_A][100], HOLE);
	serve_fetch(&request);
	expect_modify(content, &request);
	settle(&g_daemon, 1U);
	CHECK(job_done(&job) == 0);
	check_backing();
	userfs_stub_realtime_set(5000, 0);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(job.written, sizeof(data));
	model_write(100U, data, sizeof(data));
	check_backing();

	/* The next write asks for nothing. */
	userfs_stub_realtime_set(6000, 777);
	write_start(&job, file, (off_t)(2U * UNIT), data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	model_write(2U * UNIT, data, sizeof(data));
	check_backing();
	settle(&g_daemon, 0U);

	/* The size and the time are the local file's while it is in use. */
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, WFILE_SIZE);
	CHECK_EQ(status.st_mtime, 6000);

	/* A FILL that comes late writes nothing over what was written. */
	CHECK_EQ(daemon_fill(content, 0U, WFILE_SIZE), 0);
	check_backing();
	CHECK_EQ(daemon_fill(content, 0U, UNIT), 0);
	check_backing();

	close_modified(file, content, WFILE_SIZE, 6000);
	getattrs = g_daemon.getattrs;
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, WFILE_SIZE);
	CHECK_EQ(status.st_mtime, 6000);

	/* The daemon answers the times its RELEASE gave, which are those of the last write. */
	CHECK_EQ(status.st_ctime, 6000);
	CHECK_EQ(status.st_ctim.tv_nsec, 777);
	CHECK_EQ(g_daemon.getattrs, getattrs);

	/* A new content fetches again, and a write past the end grows the file. */
	file = open_flags("/work/mp/a", O_RDWR, &request);
	content = request.request.content;
	write_start(&job, file, (off_t)(WFILE_SIZE + 10U), data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	CHECK_EQ(daemon_present(content, 0U, WFILE_SIZE), 0);
	reply_fetch(&request, 0);
	expect_modify(content, &request);
	userfs_stub_realtime_set(6500, 0);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_write(WFILE_SIZE + 10U, data, sizeof(data));
	check_backing();
	close_modified(file, content, WFILE_SIZE + 20U, 6500);

	/* An empty file has nothing to fetch, only MODIFY. */
	file = open_rw(0U, &content);
	write_start(&job, file, -1, data, sizeof(data));
	expect_modify(content, &request);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_write(0U, data, sizeof(data));

	/* The position moves on for the next write. */
	write_start(&job, file, -1, data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	model_write(sizeof(data), data, sizeof(data));
	check_backing();
	close_modified(file, content, 2U * sizeof(data), 6500);

	env_stop();
}

/* Opening, writing nothing, reading and private mapping send no MODIFY. */
static void
test_no_change(void)
{
	static struct job job;
	static unsigned char data[1];
	struct taken request;
	struct stat status;
	struct file *file;
	struct file *reader;
	uint64_t content;

	env_start();

	file = open_rw(WFILE_SIZE, &content);
	close_content(file, content);

	set_file(NODE_A, WFILE_SIZE);
	model_reset(WFILE_SIZE);
	file = open_flags("/work/mp/a", O_WRONLY, &request);
	content = request.request.content;
	write_start(&job, file, -1, data, 0U);
	CHECK_EQ(job_end(&job), 0);
	CHECK_EQ(job.written, 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_WRITE, 0, 0U), 0);
	settle(&g_daemon, 0U);
	close_content(file, content);

	/* A mapping of a descriptor that cannot write, or a private one. */
	file = open_rw(WFILE_SIZE, &content);
	reader = open_again("/work/mp/a", O_RDONLY);
	prepare_start(&job, reader, FILE_PREPARE_MAP, 0, WFILE_SIZE);
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	prepare_start(&job, file, FILE_PREPARE_MAP, 0, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(file_close(reader), 0);

	/* A shared mapping of a writable descriptor changes the node, not its time. */
	userfs_stub_realtime_set(9000, 0);
	prepare_start(&job, file, FILE_PREPARE_MAP_WRITE, 0, UNIT);
	expect_modify(content, &request);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 2222);
	CHECK_EQ(status.st_size, WFILE_SIZE);
	prepare_start(&job, file, FILE_PREPARE_MAP_WRITE, 0, UNIT);
	CHECK_EQ(job_end(&job), 0);
	close_modified(file, content, WFILE_SIZE, 2222);

	env_stop();
}

/* A MODIFY that fails leaves the file as it was, and the next one asks again. */
static void
test_modify_failures(void)
{
	static const int errors[] = { ENOSPC, EIO, EACCES, EROFS };
	static struct job job;
	static struct job other;
	static unsigned char data[100];
	struct taken request;
	struct taken second;
	struct file *file;
	uint64_t content;
	unsigned i;

	env_start();
	for (i = 0U; i < sizeof(data); i++)
		data[i] = pattern_byte(2U, i);

	file = open_rw(WFILE_SIZE, &content);
	write_start(&job, file, 0, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	serve_fetch(&request);
	expect_modify(content, &request);
	reply_fetch(&request, ENOSPC);
	CHECK_EQ(job_join(&g_daemon, &job), ENOSPC);
	check_backing();

	for (i = 0U; i < sizeof(errors) / sizeof(errors[0]); i++) {
		write_start(&job, file, 0, data, sizeof(data));
		expect_modify(content, &request);
		reply_fetch(&request, errors[i]);
		CHECK_EQ(job_join(&g_daemon, &job), errors[i]);
		check_backing();
	}

	/* No answer in time, then an answer nobody waits for. */
	write_start(&job, file, 0, data, sizeof(data));
	expect_modify(content, &request);
	settle(&g_daemon, 1U);
	userfs_stub_clock_advance(61000U);
	CHECK_EQ(job_join(&g_daemon, &job), ETIMEDOUT);
	check_backing();
	reply_fetch(&request, 0);

	/* A killed thread gives up its MODIFY. */
	write_start(&job, file, 0, data, sizeof(data));
	expect_modify(content, &request);
	settle(&g_daemon, 1U);
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_KILL);
	CHECK_EQ(job_join(&g_daemon, &job), EINTR);
	check_backing();
	reply_fetch(&request, 0);

	/* A second writer waits for the first's MODIFY and asks anew when it fails. */
	write_start(&job, file, 0, data, sizeof(data));
	expect_modify(content, &request);
	write_start(&other, file, (off_t)UNIT, data, sizeof(data));
	settle(&g_daemon, 2U);
	check_backing();
	reply_fetch(&request, ENOSPC);
	expect_modify(content, &second);
	CHECK(second.request.id != request.request.id);
	CHECK_EQ(job_join(&g_daemon, &job), ENOSPC);
	check_backing();
	reply_fetch(&second, 0);
	CHECK_EQ(job_join(&g_daemon, &other), 0);
	model_write(UNIT, data, sizeof(data));
	check_backing();
	close_modified(file, content, WFILE_SIZE, model_size != 0U ? 5000 : 0);

	/* A second writer of a MODIFY that succeeds asks for nothing. */
	file = open_rw(WFILE_SIZE, &content);
	write_start(&job, file, 0, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	serve_fetch(&request);
	expect_modify(content, &request);
	write_start(&other, file, (off_t)UNIT, data, sizeof(data));
	settle(&g_daemon, 2U);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(job_join(&g_daemon, &other), 0);
	model_write(0U, data, sizeof(data));
	model_write(UNIT, data, sizeof(data));
	check_backing();
	close_modified(file, content, WFILE_SIZE, 5000);

	/* A FETCH that fails writes nothing and sends no MODIFY. */
	file = open_rw(WFILE_SIZE, &content);
	write_start(&job, file, 0, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	reply_fetch(&request, ENOSPC);
	CHECK_EQ(job_join(&g_daemon, &job), ENOSPC);
	settle(&g_daemon, 0U);
	CHECK_EQ(backing_data[BACKING_A][0], HOLE);
	close_content(file, content);

	/* A write the local file refuses gives its error. */
	file = open_rw(WFILE_SIZE, &content);
	write_start(&job, file, 0, data, sizeof(data));
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_write(0U, data, sizeof(data));
	write_error = ENOSPC;
	write_start(&job, file, 200, data, sizeof(data));
	CHECK_EQ(job_end(&job), ENOSPC);
	write_error = 0;
	check_backing();
	close_modified(file, content, WFILE_SIZE, 5000);

	env_stop();
}

/* A daemon that dies after MODIFY leaves the writes going to a whole local file. */
static void
test_daemon_death(void)
{
	static struct job job;
	static unsigned char data[50];
	struct taken request;
	struct userfs_reply reply;
	struct file *file;
	struct file *again;
	uint64_t content;
	unsigned i;
	unsigned mark;

	env_start();
	for (i = 0U; i < sizeof(data); i++)
		data[i] = pattern_byte(3U, i);
	mount_daemon(&g_second, &g_env.daemon2_proc, "/work/mp2");

	/* Dead before MODIFY: the write fails and nothing changes. */
	file = open_rw(WFILE_SIZE, &content);
	write_start(&job, file, 0, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	serve_fetch(&request);
	expect_modify(content, &request);
	daemon_dies(&g_daemon);
	CHECK_EQ(job_end(&job), EIO);
	check_backing();
	CHECK_EQ(file_close(file), 0);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/mp", 0, &g_env.root_cred), 0);
	as_app();
	mount_daemon(&g_daemon, &g_env.daemon_proc, "/work/mp");

	/* Dead after MODIFY: shrinking, writing and growing go on. */
	file = open_rw(WFILE_SIZE, &content);
	ftruncate_start(&job, file, 1000, UINT64_MAX);
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_resize(1000U);
	check_backing();
	daemon_dies(&g_daemon);
	write_start(&job, file, 500, data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	model_write(500U, data, sizeof(data));
	write_start(&job, file, 2000, data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	model_write(2000U, data, sizeof(data));
	check_backing();

	/* The local file is the content's until its end. */
	open_start(&job, "/work/mp2/a", O_RDONLY);
	expect_request(&g_second, USERFS_OPEN, &request);
	open_reply(&request, &reply);
	mark = g_second.release_count;
	CHECK_EQ(send_reply(&g_second, &reply), 0);
	CHECK_EQ(job_join(&g_second, &job), EIO);
	expect_release(&g_second, mark, request.request.content, USERFS_RELEASE_UNUSED);
	check_backing();

	CHECK_EQ(file_close(file), 0);
	tree_by_id(NODE_A)->size = (uint64_t)backing_inode[BACKING_A]->i_size;
	open_start(&job, "/work/mp2/a", O_RDONLY);
	expect_request(&g_second, USERFS_OPEN, &request);
	answer_open(&g_second, &request);
	CHECK_EQ(job_join(&g_second, &job), 0);
	again = job.file;
	mark = g_second.release_count;
	CHECK_EQ(file_close(again), 0);
	expect_release(&g_second, mark, request.request.content, 0U);

	unmount_daemon(&g_second);
	env_stop();
}

/* A FILL under way when the file is closed, opened again and written. */
static void
test_paused_fill(void)
{
	static struct job job;
	static struct job fill;
	static unsigned char data[20];
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned i;

	env_start();
	for (i = 0U; i < sizeof(data); i++)
		data[i] = pattern_byte(4U, i);

	file = open_rw(WFILE_SIZE, &content);
	__atomic_store_n(&write_held, 0U, __ATOMIC_SEQ_CST);
	__atomic_store_n(&write_hold, 1U, __ATOMIC_SEQ_CST);
	fill_start(&fill, content, 0U, WFILE_SIZE);
	for (i = 0U; i < PUMP_STEPS && __atomic_load_n(&write_held, __ATOMIC_SEQ_CST) == 0U; i++)
		pause_briefly();
	CHECK_EQ(__atomic_load_n(&write_held, __ATOMIC_SEQ_CST), 1U);

	CHECK_EQ(file_close(file), 0);
	settle(&g_daemon, 0U);
	file = open_again("/work/mp/a", O_RDWR);
	write_start(&job, file, 10, data, sizeof(data));
	expect_fetch(content, 0U, WFILE_SIZE, &request);
	settle(&g_daemon, 1U);
	__atomic_store_n(&write_hold, 0U, __ATOMIC_SEQ_CST);
	CHECK_EQ(job_end(&fill), 0);
	reply_fetch(&request, 0);
	expect_modify(content, &request);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_write(10U, data, sizeof(data));
	check_backing();
	close_modified(file, content, WFILE_SIZE, 5000);

	env_stop();
}

/* O_TRUNC with no content asks for an empty local file; else it cuts it. */
static void
test_open_truncate(void)
{
	static struct job job;
	static unsigned char data[5] = { 1U, 2U, 3U, 4U, 5U };
	struct taken request;
	struct userfs_reply reply;
	struct stat status;
	struct file *file;
	struct file *writer;
	uint64_t content;
	unsigned mark;

	env_start();

	/* No content: one OPEN that asks to truncate, no FETCH and no MODIFY. */
	set_file(NODE_A, WFILE_SIZE);
	open_start(&job, "/work/mp/a", O_WRONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	CHECK_EQ(request.request.flags, USERFS_OPEN_TRUNCATE);
	content = request.request.content;
	resize_backing(BACKING_A, 0);
	tree_by_id(NODE_A)->size = 0U;
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	file = job.file;
	model_reset(0U);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, 0);
	write_start(&job, file, -1, data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	model_write(0U, data, sizeof(data));
	check_backing();
	close_modified(file, content, sizeof(data), 5000);

	/* A local file that is not empty is refused. */
	set_file(NODE_A, WFILE_SIZE);
	open_start(&job, "/work/mp/a", O_WRONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	open_reply(&request, &reply);
	mark = g_daemon.release_count;
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(job_join(&g_daemon, &job), EIO);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	CHECK_EQ(backing_inode[BACKING_A]->i_size, WFILE_SIZE);

	/* A content in use is modified, then cut. */
	file = open_rw(WFILE_SIZE, &content);
	open_start(&job, "/work/mp/a", O_WRONLY | O_TRUNC);
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	writer = job.file;
	model_resize(0U);
	check_backing();
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, 0);
	CHECK_EQ(file_close(writer), 0);
	close_modified(file, content, 0U, 5000);

	/* O_RDONLY with O_TRUNC truncates nothing. */
	set_file(NODE_A, WFILE_SIZE);
	open_start(&job, "/work/mp/a", O_RDONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	CHECK_EQ(request.request.flags, 0U);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(backing_inode[BACKING_A]->i_size, WFILE_SIZE);
	close_content(job.file, request.request.content);

	/* A truncating OPEN left behind releases its content unused. */
	set_file(NODE_A, WFILE_SIZE);
	open_start(&job, "/work/mp/a", O_RDWR | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	settle(&g_daemon, 1U);
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_KILL);
	CHECK_EQ(job_join(&g_daemon, &job), EINTR);
	resize_backing(BACKING_A, 0);
	mark = g_daemon.release_count;
	answer_open(&g_daemon, &request);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	set_file(NODE_A, WFILE_SIZE);
	file = open_flags("/work/mp/a", O_RDONLY, &request);
	close_content(file, request.request.content);

	env_stop();
}

/* A read-only mount refuses every change and needs no SYNC. */
static void
test_read_only(void)
{
	static struct job job;
	struct taken request;
	struct file *file;

	mount_flags = USERFS_MOUNT_READONLY;
	env_start();
	set_file(NODE_A, 100U);

	open_start(&job, "/work/mp/a", O_WRONLY);
	CHECK_EQ(job_join(&g_daemon, &job), EROFS);
	open_start(&job, "/work/mp/a", O_RDWR);
	CHECK_EQ(job_join(&g_daemon, &job), EROFS);
	open_start(&job, "/work/mp/a", O_RDONLY | O_TRUNC);
	CHECK_EQ(job_join(&g_daemon, &job), EROFS);
	truncate_path_start(&job, "/work/mp/a", 0, UINT64_MAX);
	CHECK_EQ(job_join(&g_daemon, &job), EROFS);
	settle(&g_daemon, 0U);

	file = open_flags("/work/mp/a", O_RDONLY, &request);
	fsync_start(&job, file);
	CHECK_EQ(job_end(&job), 0);
	settle(&g_daemon, 0U);
	close_content(file, request.request.content);

	env_stop();
	mount_flags = 0U;
}

/* ftruncate(2) through a descriptor. */
static void
test_ftruncate(void)
{
	static struct job job;
	struct file *file;
	struct file *reader;
	uint64_t content;

	env_start();
	file = open_rw(WFILE_SIZE, &content);

	/* A growth past the limit asks for nothing. */
	ftruncate_start(&job, file, (off_t)(WFILE_SIZE + 100U), WFILE_SIZE + 50U);
	CHECK_EQ(job_end(&job), EFBIG);
	CHECK_EQ(job.exceeded, 1);
	settle(&g_daemon, 0U);
	CHECK_EQ(backing_inode[BACKING_A]->i_size, WFILE_SIZE);

	reader = open_again("/work/mp/a", O_RDONLY);
	ftruncate_start(&job, reader, 0, UINT64_MAX);
	CHECK(job_end(&job) != 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(file_close(reader), 0);

	ftruncate_start(&job, file, 100, UINT64_MAX);
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(job.exceeded, 0);
	model_resize(100U);
	check_backing();

	ftruncate_start(&job, file, 5000, 5000U);
	CHECK_EQ(job_end(&job), 0);
	model_resize(5000U);
	check_backing();
	ftruncate_start(&job, file, 6000, 5500U);
	CHECK_EQ(job_end(&job), EFBIG);
	CHECK_EQ(job.exceeded, 1);
	check_backing();
	close_modified(file, content, 5000U, 5000);

	env_stop();
}

/* truncate(2) of a path, with and without a content in use. */
static void
test_truncate_path(void)
{
	static struct job job;
	struct taken request;
	struct stat status;
	struct file *file;
	uint64_t content;
	unsigned mark;

	env_start();

	set_file(NODE_A, WFILE_SIZE);
	model_reset(WFILE_SIZE);
	truncate_path_start(&job, "/work/mp/a", 10, UINT64_MAX);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	CHECK_EQ(request.request.flags, 0U);
	content = request.request.content;
	mark = g_daemon.release_count;
	answer_open(&g_daemon, &request);
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_resize(10U);
	check_backing();
	expect_release(&g_daemon, mark, content, USERFS_RELEASE_MODIFIED);
	CHECK_EQ(g_daemon.releases[mark].attr.size, 10U);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, 10);

	/* To nothing: the daemon is asked for an empty local file. */
	truncate_path_start(&job, "/work/mp/a", 0, UINT64_MAX);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	CHECK_EQ(request.request.flags, USERFS_OPEN_TRUNCATE);
	content = request.request.content;
	resize_backing(BACKING_A, 0);
	mark = g_daemon.release_count;
	tree_by_id(NODE_A)->size = 0U;
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	expect_release(&g_daemon, mark, content, USERFS_RELEASE_MODIFIED);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_size, 0);

	/* A growth past the limit asks for nothing at all. */
	truncate_path_start(&job, "/work/mp/a", 1000, 500U);
	CHECK_EQ(job_join(&g_daemon, &job), EFBIG);
	CHECK_EQ(job.exceeded, 1);
	settle(&g_daemon, 0U);

	/* The content in use is cut; it ends at its own last close. */
	set_file(NODE_A, WFILE_SIZE);
	model_reset(WFILE_SIZE);
	tree_by_id(NODE_A)->mtime = 2223;
	userfs_stub_clock_advance(100U);
	file = open_flags("/work/mp/a", O_RDONLY, &request);
	content = request.request.content;
	truncate_path_start(&job, "/work/mp/a", 5, UINT64_MAX);
	serve_modify(content, WFILE_SIZE);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_resize(5U);
	check_backing();
	close_modified(file, content, 5U, 5000);

	env_stop();
}

/* The times of a modified file, and a time set on purpose. */
static void
test_times(void)
{
	static struct job job;
	static struct job setter;
	static unsigned char data[8] = { 9U, 9U, 9U, 9U, 9U, 9U, 9U, 9U };
	struct taken request;
	struct taken modify;
	struct stat status;
	struct file *file;
	uint64_t content;
	unsigned getattrs;

	env_start();

	/* A time set after a write stands to the end. */
	file = open_rw(100U, &content);
	write_start(&job, file, 0, data, sizeof(data));
	serve_modify(content, 100U);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	set_mtime_start(&setter, 1234);
	serve_setattr(1234);
	CHECK_EQ(job_join(&g_daemon, &setter), 0);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 1234);

	/* A later write moves the time on. */
	userfs_stub_realtime_set(7000, 0);
	write_start(&job, file, 0, data, sizeof(data));
	CHECK_EQ(job_end(&job), 0);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 7000);
	set_mtime_start(&setter, 1235);
	serve_setattr(1235);
	CHECK_EQ(job_join(&g_daemon, &setter), 0);
	close_modified(file, content, 100U, 1235);
	getattrs = g_daemon.getattrs;
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 1235);
	(void)getattrs;

	/* A time set while the MODIFY is out stands. */
	file = open_rw(100U, &content);
	prepare_start(&job, file, FILE_PREPARE_MAP_WRITE, 0, 100U);
	expect_fetch(content, 0U, 100U, &request);
	serve_fetch(&request);
	expect_modify(content, &modify);
	set_mtime_start(&setter, 4321);
	serve_setattr(4321);
	CHECK_EQ(job_join(&g_daemon, &setter), 0);
	reply_fetch(&modify, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 4321);
	close_modified(file, content, 100U, 4321);

	/* A SETATTR under way at the last close. */
	file = open_rw(100U, &content);
	write_start(&job, file, 0, data, sizeof(data));
	serve_modify(content, 100U);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	set_mtime_start(&setter, 4444);
	expect_request(&g_daemon, USERFS_SETATTR, &request);
	close_modified(file, content, 100U, 7000);
	{
		struct userfs_reply reply;

		tree_by_id(NODE_A)->mtime = 4444;
		reply_init(&reply, request.request.id);
		fill_attr(&reply.attr, tree_by_id(NODE_A));
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	}
	CHECK_EQ(job_join(&g_daemon, &setter), 0);
	stat_path("/work/mp/a", &status);
	CHECK_EQ(status.st_mtime, 4444);
	CHECK_EQ(status.st_size, 100);

	env_stop();
}

/* fsync makes the local file durable, then asks the daemon to. */
static void
test_fsync(void)
{
	static struct job job;
	static struct job writer;
	static unsigned char data[8] = { 7U, 7U, 7U, 7U, 7U, 7U, 7U, 7U };
	struct taken request;
	struct file *file;
	struct file *dir;
	uint64_t content;

	env_start();
	file = open_rw(100U, &content);
	write_start(&job, file, 0, data, sizeof(data));
	serve_modify(content, 100U);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	model_write(0U, data, sizeof(data));

	inner_fsyncs = 0U;
	fsync_start(&job, file);
	expect_request(&g_daemon, USERFS_SYNC, &request);
	CHECK_EQ(inner_fsyncs, 1U);
	CHECK_EQ(request.request.content, content);
	CHECK_EQ(request.request.node, NODE_A);
	write_start(&writer, file, 50, data, sizeof(data));
	CHECK_EQ(job_end(&writer), 0);
	model_write(50U, data, sizeof(data));
	check_backing();
	CHECK(job_done(&job) == 0);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);

	fsync_start(&job, file);
	expect_request(&g_daemon, USERFS_SYNC, &request);
	reply_fetch(&request, ENOSPC);
	CHECK_EQ(job_join(&g_daemon, &job), ENOSPC);

	fsync_start(&job, file);
	expect_request(&g_daemon, USERFS_SYNC, &request);
	settle(&g_daemon, 1U);
	userfs_stub_clock_advance(61000U);
	CHECK_EQ(job_join(&g_daemon, &job), ETIMEDOUT);
	reply_fetch(&request, 0);

	/* A directory has no content to name. */
	dir = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &dir), 0);
	fsync_start(&job, dir);
	expect_request(&g_daemon, USERFS_SYNC, &request);
	CHECK_EQ(request.request.content, 0U);
	CHECK_EQ(request.request.node, 1U);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(file_close(dir), 0);

	fsync_start(&job, file);
	expect_request(&g_daemon, USERFS_SYNC, &request);
	daemon_dies(&g_daemon);
	CHECK_EQ(job_end(&job), EIO);
	fsync_start(&job, file);
	CHECK_EQ(job_end(&job), EIO);
	CHECK_EQ(file_close(file), 0);

	env_stop();
}

/* Two appending writers, and a mapping while the file is being modified. */
static void
test_append(void)
{
	static struct job first;
	static struct job second;
	static unsigned char a[8];
	static unsigned char b[8];
	struct taken request;
	struct taken modify;
	struct file *one;
	struct file *two;
	struct file *reader;
	uint64_t content;
	uint64_t size;
	unsigned as;
	unsigned bs;
	unsigned round;
	size_t i;
	size_t bad;

	env_start();
	kern_memset(a, 'A', sizeof(a));
	kern_memset(b, 'B', sizeof(b));

	set_file(NODE_A, 100U);
	model_reset(100U);
	one = open_flags("/work/mp/a", O_WRONLY | O_APPEND, &request);
	content = request.request.content;
	two = open_again("/work/mp/a", O_WRONLY | O_APPEND);
	reader = open_again("/work/mp/a", O_RDONLY);

	write_start(&first, one, -1, a, sizeof(a));
	expect_fetch(content, 0U, 100U, &request);
	serve_fetch(&request);
	expect_modify(content, &modify);

	/* Every byte is here, so a mapping does not wait for the MODIFY. */
	prepare_start(&second, reader, FILE_PREPARE_MAP, 0, 100U);
	CHECK_EQ(job_end(&second), 0);
	CHECK(job_done(&first) == 0);
	reply_fetch(&modify, 0);
	CHECK_EQ(job_join(&g_daemon, &first), 0);

	for (round = 0U; round < 20U; round++) {
		write_start(&first, one, -1, a, sizeof(a));
		write_start(&second, two, -1, b, sizeof(b));
		CHECK_EQ(job_end(&first), 0);
		CHECK_EQ(job_end(&second), 0);
	}

	size = 100U + 8U + 40U * 8U;
	CHECK_EQ(backing_inode[BACKING_A]->i_size, size);
	as = 0U;
	bs = 0U;
	bad = 0U;
	for (i = 100U; i < (size_t)size; i += 8U) {
		if (kern_memcmp(&backing_data[BACKING_A][i], a, 8U) == 0)
			as++;
		else if (kern_memcmp(&backing_data[BACKING_A][i], b, 8U) == 0)
			bs++;
		else
			bad++;
	}
	CHECK_EQ(as, 21U);
	CHECK_EQ(bs, 20U);
	CHECK_EQ(bad, 0U);
	CHECK_EQ(kern_memcmp(&backing_data[BACKING_A][0], model, 100U), 0);

	CHECK_EQ(file_close(reader), 0);
	CHECK_EQ(file_close(two), 0);
	close_modified(one, content, size, 5000);

	env_stop();
}

/* A fixed pseudo-random sequence of numbers. */
static uint32_t
next_random(
	uint32_t *state)
{
	*state = *state * 1103515245U + 12345U;
	return (*state >> 8) & 0xffffffU;
}

/*
 * Writes, truncations and reopenings in a fixed pseudo-random order, the file
 * compared with the model after each.
 */
static void
test_random(void)
{
	static struct job job;
	static unsigned char data[70000];
	struct taken request;
	struct stat status;
	struct file *file;
	uint64_t content;
	uint64_t offset;
	uint32_t state;
	unsigned round;
	unsigned choice;
	size_t length;
	size_t i;
	int modified;

	env_start();
	state = 1U;
	file = open_rw(200000U, &content);
	modified = 0;

	for (round = 0U; round < RANDOM_ROUNDS; round++) {
		choice = next_random(&state) % 10U;
		userfs_stub_realtime_set(10000 + (int64_t)round, 0);
		if (choice < 6U) {
			offset = next_random(&state) % 250000U;
			length = 1U + next_random(&state) % (choice == 0U ? sizeof(data) : 300U);
			for (i = 0U; i < length; i++)
				data[i] = pattern_byte(round, i);
			write_start(&job, file, (off_t)offset, data, length);
			if (modified == 0)
				serve_modify(content, model_size);
			CHECK_EQ(job_join(&g_daemon, &job), 0);
			model_write(offset, data, length);
			modified = 1;
		} else if (choice < 8U) {
			offset = next_random(&state) % 250000U;
			if (choice == 7U)
				offset = next_random(&state) % 3U;
			ftruncate_start(&job, file, (off_t)offset, UINT64_MAX);
			if (modified == 0)
				serve_modify(content, model_size);
			CHECK_EQ(job_join(&g_daemon, &job), 0);
			model_resize(offset);
			modified = 1;
		} else if (choice == 8U) {
			stat_path("/work/mp/a", &status);
			CHECK_EQ(status.st_size, model_size);
		} else {
			if (modified != 0) {
				CHECK_EQ(file_close(file), 0);
				expect_request(&g_daemon, USERFS_RELEASE, &request);
				CHECK_EQ(request.request.flags, USERFS_RELEASE_MODIFIED);
				CHECK_EQ(request.request.attr.size, model_size);
			} else {
				close_content(file, content);
			}
			file = open_flags("/work/mp/a", O_RDWR, &request);
			content = request.request.content;
			kern_memset(remote, 0, sizeof(remote));
			kern_memcpy(remote, model, (size_t)model_size);
			modified = 0;
			g_daemon.release_count = 0U;
		}
		check_backing();
	}

	CHECK_EQ(file_close(file), 0);
	expect_request(&g_daemon, USERFS_RELEASE, &request);
	g_daemon.release_count = 0U;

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

	userfs_stub_printf("test_first_write\n");
	test_first_write();
	userfs_stub_printf("test_no_change\n");
	test_no_change();
	userfs_stub_printf("test_modify_failures\n");
	test_modify_failures();
	userfs_stub_printf("test_daemon_death\n");
	test_daemon_death();
	userfs_stub_printf("test_paused_fill\n");
	test_paused_fill();
	userfs_stub_printf("test_open_truncate\n");
	test_open_truncate();
	userfs_stub_printf("test_read_only\n");
	test_read_only();
	userfs_stub_printf("test_ftruncate\n");
	test_ftruncate();
	userfs_stub_printf("test_truncate_path\n");
	test_truncate_path();
	userfs_stub_printf("test_times\n");
	test_times();
	userfs_stub_printf("test_fsync\n");
	test_fsync();
	userfs_stub_printf("test_append\n");
	test_append();
	userfs_stub_printf("test_random\n");
	test_random();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-write-host-test: FAIL\n");
		return 1;
	}
	userfs_stub_printf("userfs-write-host-test: PASS\n");
	return 0;
}
