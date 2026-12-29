/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for fetching: a file whose bytes are not all in its local file,
 * the FETCH a read or a mapping sends, the FILL of the daemon, the threads
 * that wait for both, and the life of a content while they are under way.
 *
 * The test thread is the daemon.  The bytes of a unit that has not been
 * filled are 0xEE, and no byte of the right content is 0xEE, so a byte read
 * from a hole shows.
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
static unsigned char read_buffer[BACKING_ROOM];
static unsigned char remote[BACKING_ROOM];
static unsigned write_hold;
static unsigned write_held;
static unsigned write_count;
static int write_error;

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
	.read = ord_reg_read,
	.pread = ord_reg_pread,
	.pwrite = ord_reg_pwrite,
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
	userfs_stub_printf("userfs-file-host-test: FAIL\n");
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
	return (ssize_t)length;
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
	attr->mtime = 2222;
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

/* Opens a file whose OPEN the daemon answers well. */
static struct file *
open_good(
	struct daemon_state *daemon,
	const char *path,
	struct taken *request)
{
	static struct job job;

	open_start(&job, path, O_RDONLY);
	expect_request(daemon, USERFS_OPEN, request);
	answer_open(daemon, request);
	CHECK_EQ(job_join(daemon, &job), 0);
	CHECK(job.file != NULL);
	return job.file;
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

/* Opens node a, size bytes long, none of them in its local file. */
static struct file *
open_absent(
	uint64_t size,
	uint64_t *content)
{
	struct taken request;
	struct file *file;

	set_file(NODE_A, size);
	file = open_good(&g_daemon, "/work/mp/a", &request);
	*content = request.request.content;
	return file;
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

/* Reads a range through the guarded file and counts the bytes that are wrong. */
static void
check_bytes(
	struct file *file,
	uint64_t offset,
	uint64_t length)
{
	struct file *inner;
	ssize_t got;
	uint64_t position;
	uint64_t end;
	size_t i;
	size_t want;
	size_t bad;

	inner = NULL;
	CHECK_EQ(file_content_get(file, FILE_PREPARE_NONE, 0, 0U, &inner), 0);
	end = offset + length;
	bad = 0U;
	for (position = offset; position < end; position += (uint64_t)got) {
		want = 4096U;
		if (end - position < want)
			want = (size_t)(end - position);
		got = file_pread(inner, read_buffer, want, (off_t)position);
		CHECK(got > 0);
		if (got <= 0)
			break;
		for (i = 0U; i < (size_t)got; i++) {
			if (read_buffer[i] != right_byte(NODE_A, position + i))
				bad++;
		}
	}
	CHECK_EQ(bad, 0U);
	(void)file_close(inner);
}

/* Checks that exactly the units of [start, end) of the local file have their bytes. */
static void
check_units(
	uint64_t size,
	uint64_t start,
	uint64_t end)
{
	uint64_t position;
	uint64_t stop;
	size_t bad;
	unsigned char expected;

	bad = 0U;
	for (position = 0U; position < size; position++) {
		stop = position;
		expected = HOLE;
		if (stop >= start && stop < end)
			expected = right_byte(NODE_A, position);
		if (backing_data[BACKING_A][position] != expected)
			bad++;
	}
	CHECK_EQ(bad, 0U);
}

/* Reads of 0 to 65537 bytes around the edges of the units. */
static void
test_ranges(void)
{
	static const uint64_t lengths[] = { 0U, 1U, 65535U, 65536U, 65537U };
	static const uint64_t positions[] = { 0U, 65535U, 65536U, 65537U, 131071U,
					      FILE_SIZE - 1U, FILE_SIZE, FILE_SIZE + 10U };
	static struct job job;
	struct taken request;
	struct file *file;
	uint64_t content;
	uint64_t start;
	uint64_t end;
	uint64_t length;
	uint64_t position;
	unsigned i;
	unsigned j;

	env_start();

	for (i = 0U; i < sizeof(positions) / sizeof(positions[0]); i++) {
		for (j = 0U; j < sizeof(lengths) / sizeof(lengths[0]); j++) {
			position = positions[i];
			length = lengths[j];
			file = open_absent(FILE_SIZE, &content);
			prepare_start(&job, file, FILE_PREPARE_READ, (off_t)position, (size_t)length);
			start = 0U;
			end = 0U;
			if (length != 0U && position < FILE_SIZE) {
				start = position / UNIT * UNIT;
				end = (position + length + UNIT - 1U) / UNIT * UNIT;
				if (end > FILE_SIZE)
					end = FILE_SIZE;
				expect_fetch(content, start, end - start, &request);
				serve_fetch(&request);
			}
			CHECK_EQ(job_join(&g_daemon, &job), 0);
			check_units(FILE_SIZE, start, end);
			if (position < FILE_SIZE) {
				if (length > FILE_SIZE - position)
					length = FILE_SIZE - position;
				check_bytes(file, position, length);
			}
			close_content(file, content);
		}
	}

	env_stop();
}

/* Positions and lengths at the ends of their types, and the shared position. */
static void
test_extremes(void)
{
	static struct job job;
	struct taken request;
	struct file *file;
	struct file *inner;
	uint64_t content;

	env_start();

	/* A length of SIZE_MAX reaches the end of the file without overflowing. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_MAP, 0, SIZE_MAX);
	expect_fetch(content, 0U, FILE_SIZE, &request);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	check_units(FILE_SIZE, 0U, FILE_SIZE);
	check_bytes(file, 0U, FILE_SIZE);
	close_content(file, content);

	file = open_absent(FILE_SIZE, &content);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, OFF_MAXIMUM - 1, SIZE_MAX), 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, OFF_MAXIMUM, SIZE_MAX), 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_MAP, FILE_SIZE, SIZE_MAX), 0);
	prepare_start(&job, file, FILE_PREPARE_READ, 4096, SIZE_MAX);
	expect_fetch(content, 0U, FILE_SIZE, &request);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	close_content(file, content);

	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 4096, (size_t)INT64_MAX);
	expect_fetch(content, 0U, FILE_SIZE, &request);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	close_content(file, content);

	/* -1 is the shared position of the open. */
	file = open_absent(FILE_SIZE, &content);
	inner = NULL;
	CHECK_EQ(file_content_get(file, FILE_PREPARE_NONE, 0, 0U, &inner), 0);
	CHECK_EQ(file_seek(inner, 70000, SEEK_SET), 70000);
	prepare_start(&job, file, FILE_PREPARE_READ, -1, 10U);
	expect_fetch(content, UNIT, UNIT, &request);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	(void)file_close(inner);

	/* Writing is not prepared, and nothing is asked for it. */
	CHECK_EQ(file_prepare(file, FILE_PREPARE_WRITE, 0, 10U), EROFS);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_MAP_WRITE, 0, 10U), EROFS);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_NONE, 0, 10U), 0);
	close_content(file, content);

	env_stop();
}

/* Threads that wait for the same bytes, and one that leaves. */
static void
test_waiters(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	struct taken next;
	struct file *file;
	uint64_t content;

	env_start();

	/* Two readers of one unit share one FETCH. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&first, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	prepare_start(&second, file, FILE_PREPARE_READ, 100, 100U);
	settle(&g_daemon, 2U);
	CHECK_EQ(job_done(&first), 0);
	CHECK_EQ(job_done(&second), 0);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &first), 0);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	close_content(file, content);

	/* The thread that sent the FETCH may leave; the other one is still served by it. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&first, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	prepare_start(&second, file, FILE_PREPARE_READ, 0, 10U);
	settle(&g_daemon, 2U);
	userfs_stub_set_signal_fatal(&first.thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_join(&g_daemon, &first), EINTR);
	settle(&g_daemon, 1U);
	CHECK_EQ(job_done(&second), 0);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	check_bytes(file, 0U, 10U);
	close_content(file, content);

	/* A wider read waits for the FETCH of its first part, then asks for the rest. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&first, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	prepare_start(&second, file, FILE_PREPARE_READ, 0, 3U * UNIT);
	settle(&g_daemon, 2U);
	serve_fetch(&request);
	expect_fetch(content, UNIT, 2U * UNIT, &next);
	serve_fetch(&next);
	CHECK_EQ(job_join(&g_daemon, &first), 0);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	check_bytes(file, 0U, 3U * UNIT);
	close_content(file, content);

	env_stop();
}

/* A FETCH nobody waits for any more, answered after the content is gone. */
static void
test_late_answers(void)
{
	static struct job job;
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned mark;

	env_start();

	/* Delivered, then answered after the RELEASE was taken. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_join(&g_daemon, &job), EINTR);
	close_content(file, content);
	CHECK_EQ(daemon_fill(content, 0U, UNIT), ENOENT);
	reply_fetch(&request, 0);

	/* Still queued when the content ends: the FETCH comes first, then the RELEASE. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	while (userfs_stub_waiters_count() != 1U)
		pause_briefly();
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_end(&job), EINTR);
	mark = g_daemon.release_count;
	CHECK_EQ(file_close(file), 0);
	CHECK_EQ(daemon_take(&g_daemon, &request), 0);
	CHECK_EQ(request.request.kind, USERFS_FETCH);
	CHECK_EQ(g_daemon.release_count, mark);
	expect_release(&g_daemon, mark, content, 0U);
	reply_fetch(&request, EIO);

	/* A later thread uses the FETCH left behind. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_join(&g_daemon, &job), EINTR);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	settle(&g_daemon, 1U);
	serve_fetch(&request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	close_content(file, content);

	env_stop();

	/* The daemon dies with an unanswered FETCH of an ended content. */
	env_start();
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	userfs_stub_set_signal_fatal(&job.thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_join(&g_daemon, &job), EINTR);
	close_content(file, content);
	daemon_dies(&g_daemon);

	/* With nothing open the mount goes with the daemon, so only the leaks are left to check. */
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
	CHECK_EQ(file_count(), g_env.setup_files);
	CHECK_EQ(userfs_stub_live_file_refs(), g_env.setup_refs);
}

/* Answers that bring all, part or none of the bytes, and FILLs nobody asked for. */
static void
test_answers(void)
{
	static struct job job;
	struct taken request;
	struct taken next;
	struct file *file;
	uint64_t content;
	unsigned writes;

	env_start();

	/* A good answer that brought nothing is a broken daemon. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), EIO);

	/* The daemon's errno is the reader's. */
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	reply_fetch(&request, ENETUNREACH);
	CHECK_EQ(job_join(&g_daemon, &job), ENETUNREACH);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 10U);
	expect_fetch(content, 0U, UNIT, &request);
	reply_fetch(&request, ENOSYS);
	CHECK_EQ(job_join(&g_daemon, &job), EOPNOTSUPP);
	check_units(FILE_SIZE, 0U, 0U);

	/* Half of what was asked: the rest is asked for again. */
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 2U * UNIT);
	expect_fetch(content, 0U, 2U * UNIT, &request);
	CHECK_EQ(daemon_fill(content, 0U, UNIT), 0);
	reply_fetch(&request, 0);
	expect_fetch(content, UNIT, UNIT, &next);
	serve_fetch(&next);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	check_units(FILE_SIZE, 0U, 2U * UNIT);

	/* A FILL past what was asked saves the later FETCH. */
	CHECK_EQ(daemon_fill(content, 3U * UNIT, UNIT), 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, 3U * UNIT, UNIT), 0);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, SIZE_MAX);
	expect_fetch(content, 2U * UNIT, UNIT, &request);
	serve_fetch(&request);
	expect_fetch(content, 4U * UNIT, FILE_SIZE - 4U * UNIT, &next);
	serve_fetch(&next);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	check_units(FILE_SIZE, 0U, FILE_SIZE);

	/* The same bytes again are not written again, whatever they are now. */
	writes = write_count;
	backing_data[BACKING_A][5] = 0x5aU;
	CHECK_EQ(daemon_fill(content, 0U, UNIT), 0);
	CHECK_EQ(write_count, writes);
	CHECK_EQ(backing_data[BACKING_A][5], 0x5aU);
	CHECK_EQ(daemon_present(content, 0U, FILE_SIZE), 0);
	CHECK_EQ(write_count, writes);
	close_content(file, content);

	/* A FILL for an ended content finds nothing. */
	CHECK_EQ(daemon_fill(content, 0U, UNIT), ENOENT);
	CHECK_EQ(daemon_present(content, 0U, UNIT), ENOENT);

	env_stop();
}

/* The guard of ready(): no byte of a hole is moved. */
static void
test_guard(void)
{
	struct file *file;
	struct file *inner;
	uint64_t content;

	env_start();
	file = open_absent(FILE_SIZE, &content);
	inner = NULL;
	CHECK_EQ(file_content_get(file, FILE_PREPARE_NONE, 0, 0U, &inner), 0);

	CHECK_EQ(file_pread(inner, read_buffer, 10U, 0), -(ssize_t)EAGAIN);
	CHECK_EQ(daemon_fill(content, 0U, UNIT), 0);
	CHECK_EQ(file_pread(inner, read_buffer, 10U, 0), 10);
	CHECK_EQ(file_pread(inner, read_buffer, 100U, UNIT - 10U), 10);
	CHECK_EQ(file_pread(inner, read_buffer, 10U, UNIT), -(ssize_t)EAGAIN);
	CHECK_EQ(file_pread(inner, read_buffer, 10U, FILE_SIZE), 0);
	CHECK_EQ(daemon_fill(content, 4U * UNIT, FILE_SIZE - 4U * UNIT), 0);
	CHECK_EQ(file_pread(inner, read_buffer, 200U, 4U * UNIT), 100);
	CHECK_EQ(file_pread(inner, read_buffer, 10U, 3U * UNIT), -(ssize_t)EAGAIN);

	(void)file_close(inner);
	close_content(file, content);
	env_stop();
}

/* What FILL refuses, and what a failed one leaves behind. */
static void
test_fill_refusals(void)
{
	static const uint64_t big = 5U * 1024U * 1024U;
	struct userfs_fill fill;
	struct file *file;
	struct file *unmounted;
	uint64_t content;
	unsigned writes;

	env_start();
	file = open_absent(big, &content);

	CHECK_EQ(daemon_fill(content, 0U, 0U), EINVAL);
	CHECK_EQ(daemon_present(content, 0U, 0U), EINVAL);
	CHECK_EQ(daemon_fill(content, 0U, USERFS_FILL_MAX + UNIT), EINVAL);
	CHECK_EQ(daemon_fill(content, 1U, UNIT), EINVAL);
	CHECK_EQ(daemon_fill(content, 0U, 100U), EINVAL);
	CHECK_EQ(daemon_present(content, 0U, UNIT + 1U), EINVAL);
	CHECK_EQ(daemon_present(content, big, UNIT), EINVAL);
	CHECK_EQ(daemon_present(content, UINT64_MAX - 100U, 200U), EINVAL);
	CHECK_EQ(daemon_present(content + 100U, 0U, UNIT), ENOENT);
#ifndef KERN_USER_ABI_LP64
	fill.content = content;
	fill.offset = 0U;
	fill.length = UNIT;
	fill.address = 1ULL << 32;
	CHECK_EQ(daemon_ioctl(&g_daemon, USERFS_IOC_FILL, &fill), EFAULT);
#endif

	/* Before a mount there is nothing to fill. */
	unmounted = userfs_stub_alloc_file(O_RDWR);
	CHECK_EQ(userfs_channel_open_test(unmounted), 0);
	kern_memset(&fill, 0, sizeof(fill));
	CHECK_EQ(userfs_channel_ioctl_test(unmounted, USERFS_IOC_FILL, (uintptr_t)&fill), ENXIO);
	CHECK_EQ(userfs_channel_close_test(unmounted), 0);
	userfs_stub_free_file(unmounted);

	/* A full disk and a bad buffer fail the FILL, which may be sent again. */
	write_error = ENOSPC;
	CHECK_EQ(daemon_fill(content, 0U, UNIT), ENOSPC);
	write_error = 0;
	check_units(UNIT, 0U, 0U);
	userfs_stub_fail_copyin(2U, EFAULT);
	CHECK_EQ(daemon_fill(content, 0U, UNIT), EFAULT);
	userfs_stub_clear_copy_controls();
	CHECK_EQ(file_prepare(file, FILE_PREPARE_NONE, 0, 1U), 0);
	CHECK_EQ(daemon_fill(content, 0U, UNIT), 0);
	check_units(2U * UNIT, 0U, UNIT);

	/* A failure after the first unit keeps the first one. */
	userfs_stub_fail_copyin(3U, EFAULT);
	CHECK_EQ(daemon_fill(content, UNIT, 2U * UNIT), EFAULT);
	userfs_stub_clear_copy_controls();
	check_units(4U * UNIT, 0U, 2U * UNIT);
	writes = write_count;
	CHECK_EQ(daemon_fill(content, 0U, 3U * UNIT), 0);
	CHECK_EQ(write_count, writes + 1U);
	check_units(4U * UNIT, 0U, 3U * UNIT);

	/* An address of 0 marks more than one FILL may copy. */
	writes = write_count;
	CHECK_EQ(daemon_present(content, 0U, big), 0);
	CHECK_EQ(write_count, writes);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_MAP, 0, SIZE_MAX), 0);
	close_content(file, content);

	env_stop();
}

/* A FILL stopped in its write keeps the content, and one RELEASE follows it. */
static void
test_fill_holds_content(void)
{
	static struct job filler;
	static struct job opener;
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned mark;
	unsigned writes;
	unsigned how;

	env_start();

	for (how = 0U; how < 3U; how++) {
		file = open_absent(FILE_SIZE, &content);
		mark = g_daemon.release_count;
		__atomic_store_n(&write_held, 0U, __ATOMIC_SEQ_CST);
		__atomic_store_n(&write_hold, 1U, __ATOMIC_SEQ_CST);
		fill_start(&filler, content, 0U, 2U * UNIT);
		while (__atomic_load_n(&write_held, __ATOMIC_SEQ_CST) == 0U)
			pause_briefly();

		CHECK_EQ(file_close(file), 0);
		settle(&g_daemon, 0U);
		CHECK_EQ(g_daemon.release_count, mark);

		file = NULL;
		if (how == 1U) {
			/* A new open joins the same content; no OPEN is sent. */
			open_start(&opener, "/work/mp/a", O_RDONLY);
			CHECK_EQ(job_join(&g_daemon, &opener), 0);
			file = opener.file;
			CHECK_EQ(g_daemon.release_count, mark);
		}

		/* A copyin that fails as the last holder still ends the content once. */
		if (how == 2U)
			userfs_stub_fail_copyin(1U, EFAULT);
		__atomic_store_n(&write_hold, 0U, __ATOMIC_SEQ_CST);
		if (how == 2U)
			CHECK_EQ(job_end(&filler), EFAULT);
		else
			CHECK_EQ(job_end(&filler), 0);
		userfs_stub_clear_copy_controls();

		if (how == 1U) {
			settle(&g_daemon, 0U);
			CHECK_EQ(g_daemon.release_count, mark);
			check_bytes(file, 0U, 2U * UNIT);
			close_content(file, content);
		} else {
			expect_release(&g_daemon, mark, content, 0U);
		}

		/* The RELEASE comes once, and nothing is written after it. */
		writes = write_count;
		CHECK_EQ(daemon_fill(content, 0U, UNIT), ENOENT);
		settle(&g_daemon, 0U);
		CHECK_EQ(g_daemon.release_count, mark + 1U);
		CHECK_EQ(write_count, writes);
	}

	(void)request;
	env_stop();
}

/* Sixty seconds without a FILL, and a daemon that dies in the middle. */
static void
test_timeouts_and_death(void)
{
	static struct job job;
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned i;

	env_start();

	/* Each FILL gives 60 seconds more. */
	file = open_absent(FILE_SIZE, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 3U * UNIT);
	expect_fetch(content, 0U, 3U * UNIT, &request);
	for (i = 0U; i < 3U; i++) {
		userfs_stub_clock_advance(59000U);
		settle(&g_daemon, 1U);
		CHECK_EQ(job_done(&job), 0);
		CHECK_EQ(daemon_fill(content, i * UNIT, UNIT), 0);
		if (i < 2U)
			settle(&g_daemon, 1U);
	}
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	reply_fetch(&request, 0);

	/* Without one, the reader gives up and the FETCH stays for others. */
	prepare_start(&job, file, FILE_PREPARE_READ, 3U * UNIT, UNIT);
	expect_fetch(content, 3U * UNIT, UNIT, &request);
	settle(&g_daemon, 1U);
	userfs_stub_clock_advance(61000U);
	CHECK_EQ(job_join(&g_daemon, &job), ETIMEDOUT);
	prepare_start(&job, file, FILE_PREPARE_READ, 3U * UNIT, UNIT);
	settle(&g_daemon, 1U);
	userfs_stub_clock_advance(61000U);
	CHECK_EQ(job_join(&g_daemon, &job), ETIMEDOUT);
	reply_fetch(&request, 0);

	/* A reader that may not wait is refused, except for bytes that are there. */
	job.refuse_wait = 1U;
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 3U * UNIT);
	CHECK_EQ(job_end(&job), 0);
	prepare_start(&job, file, FILE_PREPARE_READ, 3U * UNIT, UNIT);
	CHECK_EQ(job_end(&job), EACCES);
	job.refuse_wait = 0U;

	/* The daemon dies while a FETCH is out, and what is there stays readable. */
	prepare_start(&job, file, FILE_PREPARE_READ, 3U * UNIT, UNIT);
	expect_fetch(content, 3U * UNIT, UNIT, &request);
	daemon_dies(&g_daemon);
	CHECK_EQ(job_end(&job), EIO);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, 0, 3U * UNIT), 0);
	check_bytes(file, 0U, 3U * UNIT);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, 3U * UNIT, 1U), EIO);
	CHECK_EQ(file_close(file), 0);

	env_stop();
}

/* The cap of one FETCH, and the chunks of the table. */
static void
test_large(void)
{
	static struct job job;
	static const uint64_t mib = 1024U * 1024U;
	struct taken request;
	struct file *file;
	uint64_t content;
	uint64_t offset;
	uint64_t length;

	env_start();

	/* One FETCH asks for at most 8 MiB. */
	file = open_absent(20U * mib, &content);
	prepare_start(&job, file, FILE_PREPARE_MAP, 0, SIZE_MAX);
	for (offset = 0U; offset < 20U * mib; offset += length) {
		length = 20U * mib - offset;
		if (length > 8U * mib)
			length = 8U * mib;
		expect_fetch(content, offset, length, &request);
		CHECK_EQ(daemon_present(content, offset, length), 0);
		reply_fetch(&request, 0);
	}
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	close_content(file, content);

#ifdef KERN_USER_ABI_LP64
	/* A FILL over the edge of a chunk of the table, and a file of 1 TiB. */
	file = open_absent((1ULL << 31) + UNIT, &content);
	CHECK_EQ(daemon_present(content, (1ULL << 31) - UNIT, 2U * UNIT), 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_READ, (off_t)((1ULL << 31) - UNIT), 2U * UNIT), 0);
	prepare_start(&job, file, FILE_PREPARE_READ, 0, 1U);
	expect_fetch(content, 0U, UNIT, &request);
	CHECK_EQ(daemon_present(content, 0U, (1ULL << 31) + UNIT), 0);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(file_prepare(file, FILE_PREPARE_MAP, 0, SIZE_MAX), 0);
	close_content(file, content);

	file = open_absent(1ULL << 40, &content);
	prepare_start(&job, file, FILE_PREPARE_READ, (off_t)((1ULL << 40) - UNIT), UNIT);
	expect_fetch(content, (1ULL << 40) - UNIT, UNIT, &request);
	CHECK_EQ(daemon_present(content, (1ULL << 40) - UNIT, UNIT), 0);
	reply_fetch(&request, 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	close_content(file, content);
#endif

	env_stop();
}

/* Each allocation of a fetch in turn fails, and nothing is lost. */
static void
test_allocations(void)
{
	static struct job job;
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned nth;
	unsigned succeeded;
	int error;
	int got;

	env_start();
	succeeded = 0U;

	for (nth = 1U; nth <= 8U; nth++) {
		file = open_absent(FILE_SIZE, &content);
		userfs_stub_fail_alloc_on(nth);
		prepare_start(&job, file, FILE_PREPARE_READ, 0, UNIT);
		while (job_done(&job) == 0) {
			got = daemon_take(&g_daemon, &request);
			if (got != 0) {
				pause_briefly();
				continue;
			}
			CHECK_EQ(request.request.kind, USERFS_FETCH);
			userfs_stub_fail_alloc_on(0U);
			serve_fetch(&request);
		}
		userfs_stub_fail_alloc_on(0U);
		error = job_end(&job);
		CHECK(error == 0 || error == ENOMEM);
		if (error == 0)
			succeeded++;

		/* The content is as usable as before. */
		prepare_start(&job, file, FILE_PREPARE_READ, UNIT, UNIT);
		expect_fetch(content, UNIT, UNIT, &request);
		serve_fetch(&request);
		CHECK_EQ(job_join(&g_daemon, &job), 0);
		close_content(file, content);
	}
	CHECK(succeeded >= 1U);

	env_stop();
}

#define READS_PER_THREAD	500U
#define READ_ROUNDS		100U

/* Reads through the shared position, as read(2) does, and counts hole bytes. */
static int
run_reader(
	struct job *job)
{
	struct file *inner;
	unsigned char buffer[997];
	ssize_t got;
	unsigned i;
	size_t j;
	int error;

	job->entries = 0U;
	for (i = 0U; i < READS_PER_THREAD; i++) {
		inner = NULL;
		error = file_content_get(job->file, FILE_PREPARE_READ, -1, sizeof(buffer), &inner);
		if (error != 0)
			return error;
		got = file_read(inner, buffer, sizeof(buffer));
		if (got == 0)
			(void)file_seek(inner, 0, SEEK_SET);
		(void)file_close(inner);
		if (got == -(ssize_t)EAGAIN)
			continue;
		if (got < 0)
			return (int)-got;
		for (j = 0U; j < (size_t)got; j++) {
			if (buffer[j] == HOLE)
				job->entries++;
		}
	}
	return 0;
}

/* Two threads read one open at once: no byte of a hole may come out. */
static void
test_shared_position(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	struct file *file;
	uint64_t content;
	unsigned round;

	env_start();

	for (round = 0U; round < READ_ROUNDS; round++) {
		file = open_absent(FILE_SIZE, &content);
		first.process = NULL;
		first.run = run_reader;
		first.file = file;
		job_start(&first);
		second.process = NULL;
		second.run = run_reader;
		second.file = file;
		job_start(&second);
		while (job_done(&first) == 0 || job_done(&second) == 0) {
			if (daemon_take(&g_daemon, &request) != 0) {
				pause_briefly();
				continue;
			}
			if (request.request.kind == USERFS_FETCH)
				serve_fetch(&request);
			else if (daemon_auto(&g_daemon, &request) == 0)
				give_up("an unexpected request while reading");
		}
		CHECK_EQ(job_end(&first), 0);
		CHECK_EQ(job_end(&second), 0);
		CHECK_EQ(first.entries, 0U);
		CHECK_EQ(second.entries, 0U);
		close_content(file, content);
		g_daemon.release_count = 0U;
	}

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

	userfs_stub_printf("test_ranges\n");
	test_ranges();
	userfs_stub_printf("test_extremes\n");
	test_extremes();
	userfs_stub_printf("test_waiters\n");
	test_waiters();
	userfs_stub_printf("test_late_answers\n");
	test_late_answers();
	userfs_stub_printf("test_answers\n");
	test_answers();
	userfs_stub_printf("test_guard\n");
	test_guard();
	userfs_stub_printf("test_fill_refusals\n");
	test_fill_refusals();
	userfs_stub_printf("test_fill_holds_content\n");
	test_fill_holds_content();
	userfs_stub_printf("test_timeouts_and_death\n");
	test_timeouts_and_death();
	userfs_stub_printf("test_large\n");
	test_large();
	userfs_stub_printf("test_allocations\n");
	test_allocations();
	userfs_stub_printf("test_shared_position\n");
	test_shared_position();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-fetch-host-test: FAIL\n");
		return 1;
	}
	userfs_stub_printf("userfs-fetch-host-test: PASS\n");
	return 0;
}
