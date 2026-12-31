/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the open files of a userfs mount: OPEN and the content an
 * open shares, the RELEASE that follows a good answer, opens that are given
 * up, the descriptors the daemon may not give, and the list of a directory.
 *
 * The test thread is the daemon: it takes each request and answers it, while
 * the program that opens runs in a thread of its own.  Nothing is timed; a
 * request that does not come ends the test.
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
#define BACKING_ROOM		(128U * 1024U)
#define ORD_NODE_MAX		(4U + BACKING_COUNT)
#define TREE_NODE_MAX		8U
#define RELEASE_MAX		64U
#define ENTRY_MAX		1100U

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

/* A call of the program, run in its own thread. */
struct job {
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
	/* For a stat job. */
	struct inode *inode;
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
static struct daemon_state g_daemon2;
static struct seen_entry seen[ENTRY_MAX];
static char backing_names[BACKING_COUNT][4];
static struct userfs_reply last_reply;
static unsigned char read_buffer[BACKING_ROOM];

/*
 * The open of an inner file that the next case makes fail: the one asking
 * for the access of fail_open_access (-1 for none), once.  While
 * fail_open_held it waits before it fails, and fail_open_reached says it is
 * there.
 */
static int fail_open_access = -1;
static int fail_open_held;
static int fail_open_reached;

int __real_file_open_resolved_class(const struct path *resolved, int flags, struct file **result, int privileged);
int __wrap_file_open_resolved_class(const struct path *resolved, int flags, struct file **result, int privileged);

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
static int ord_truncate(struct inode *inode, off_t size);
static int ord_setattr(struct inode *inode, const struct stat *status, unsigned mask);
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
	.truncate = ord_truncate,
	.setattr = ord_setattr,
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

/* The same, but it waits for a daemon, for the check of a backing's mount. */
static const struct filesystem_type external_fs_type = {
	.fs_name = "external",
	.fs_flags = FILESYSTEM_NODEV | FILESYSTEM_EXTERNAL,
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

/* Makes a file of the tree hold size bytes, in its backing too. */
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
	if (room > BACKING_ROOM)
		room = BACKING_ROOM;
	for (i = 0U; i < room; i++)
		backing_data[node->backing][i] = (unsigned char)(i * 7U + id);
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
	reply->flags = USERFS_REPLY_PRESENT;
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
run_stat(
	struct job *job)
{
	return inode_getattr(job->inode, &job->status);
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

/* Opens a file for the kernel as file.c does, or fails the one a case names. */
int
__wrap_file_open_resolved_class(
	const struct path *resolved,
	int flags,
	struct file **result,
	int privileged)
{
	int wanted;

	wanted = __atomic_load_n(&fail_open_access, __ATOMIC_SEQ_CST);
	if (wanted != (flags & O_ACCMODE))
		return __real_file_open_resolved_class(resolved, flags, result, privileged);

	/* Only this one open fails; it waits while the case says so. */
	__atomic_store_n(&fail_open_access, -1, __ATOMIC_SEQ_CST);
	__atomic_store_n(&fail_open_reached, 1, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&fail_open_held, __ATOMIC_SEQ_CST) != 0)
		pause_briefly();
	return ENOMEM;
}

/* Reads through the file whose bytes a transfer of an open moves. */
static void
read_and_compare(
	struct file *file,
	uint64_t id,
	off_t size)
{
	struct file *content;
	struct tree_node *node;
	ssize_t got;
	off_t offset;
	size_t i;
	size_t bad;

	node = tree_by_id(id);
	content = NULL;
	CHECK_EQ(file_content_get(file, FILE_PREPARE_READ, 0, BACKING_ROOM, &content), 0);
	CHECK(content == file->f_inner);
	offset = 0;
	bad = 0U;
	for (;;) {
		got = file_pread(content, read_buffer, 4096U, offset);
		CHECK(got >= 0);
		if (got <= 0)
			break;
		for (i = 0U; i < (size_t)got; i++) {
			if (read_buffer[i] != backing_data[node->backing][offset + (off_t)i])
				bad++;
		}
		offset += got;
	}
	CHECK_EQ(bad, 0U);
	CHECK_EQ(offset, size);
	(void)file_close(content);
}

static struct userfs_node *
node_of(
	struct file *file)
{
	return (struct userfs_node *)file->f_inode->i_data;
}

static void
test_open_read_release(void)
{
	static const uint64_t sizes[] = { 0U, 1U, 65535U, 65536U, 65537U };
	struct taken request;
	struct file *file;
	struct stat st;
	unsigned i;
	unsigned mark;

	env_start();

	for (i = 0U; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		set_file(NODE_A, sizes[i]);
		mark = g_daemon.release_count;
		file = open_good(&g_daemon, "/work/mp/a", &request);
		CHECK_EQ(request.request.kind, USERFS_OPEN);
		CHECK_EQ(request.request.node, NODE_A);
		CHECK(request.request.content != 0U);
		CHECK_EQ(request.request.flags, 0U);
		CHECK_EQ(request.request.name_length, 0U);
		CHECK_EQ(g_daemon.conn->contents, 1U);
		CHECK(file->f_inner != NULL);
		CHECK(file->f_inner->f_inode == backing_inode[BACKING_A]);
		CHECK(file->f_inner != backing_file[BACKING_A]);
		CHECK(file_object_file(file->f_inner) != file->f_inner);
		CHECK(file_object_file(file->f_inner) == node_of(file)->content->plain);
		read_and_compare(file, NODE_A, (off_t)sizes[i]);
		CHECK_EQ(inode_getattr(file->f_inode, &st), 0);
		CHECK_EQ(st.st_size, sizes[i]);
		CHECK_EQ(st.st_blocks, (sizes[i] + 511U) / 512U);
		CHECK_EQ(st.st_ino, NODE_A);
		CHECK_EQ(g_daemon.release_count, mark);

		CHECK_EQ(file_close(file), 0);
		expect_release(&g_daemon, mark, request.request.content, 0U);
		CHECK_EQ(g_daemon.releases[mark].node, NODE_A);
		CHECK_EQ(g_daemon.releases[mark].attr.size, sizes[i]);
		CHECK_EQ(g_daemon.releases[mark].attr.node, NODE_A);
		CHECK_EQ(g_daemon.conn->contents, 0U);
	}

	env_stop();
}

static void
test_open_writing(void)
{
	static struct job job;
	static const int flags[] = { O_WRONLY, O_RDWR, O_RDONLY | O_TRUNC,
				     O_WRONLY | O_APPEND };
	struct taken request;
	unsigned i;
	unsigned mark;

	env_start();

	/* An open for writing asks for the content as any open, and changes nothing. */
	for (i = 0U; i < sizeof(flags) / sizeof(flags[0]); i++) {
		mark = g_daemon.release_count;
		open_start(&job, "/work/mp/a", flags[i]);
		expect_request(&g_daemon, USERFS_OPEN, &request);
		CHECK_EQ(request.request.flags, 0U);
		answer_open(&g_daemon, &request);
		CHECK_EQ(job_join(&g_daemon, &job), 0);
		CHECK_EQ(file_prepare(job.file, FILE_PREPARE_WRITE, 0, 0U), 0);
		CHECK_EQ(file_prepare(job.file, FILE_PREPARE_NONE, 0, 10U), 0);
		CHECK_EQ(file_close(job.file), 0);
		expect_release(&g_daemon, mark, request.request.content, 0U);
	}
	CHECK_EQ(g_daemon.conn->contents, 0U);

	env_stop();
}

static void
test_inner_flags(void)
{
	static struct job job;
	struct taken request;
	unsigned mark;
	int flags;

	env_start();

	mark = g_daemon.release_count;
	open_start(&job, "/work/mp/a", O_RDONLY | O_APPEND | O_NONBLOCK | O_SYNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	flags = file_status_flags_get(job.file->f_inner);
	CHECK_EQ(flags & O_ACCMODE, O_RDONLY);
	CHECK(flags & O_APPEND);
	CHECK(flags & O_NONBLOCK);
	CHECK((flags & O_SYNC) == O_SYNC);
	CHECK_EQ(file_close(job.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	/* Execution reads like a plain read. */
	mark = g_daemon.release_count;
	open_start(&job, "/work/mp/b", O_EXEC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(file_status_flags_get(job.file->f_inner) & O_ACCMODE, O_RDONLY);
	CHECK_EQ(file_close(job.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	env_stop();
}

static void
test_shared_content(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	struct file *kept;
	struct userfs_content *content;
	unsigned mark;

	env_start();
	mark = g_daemon.release_count;

	/* The second open waits for the first OPEN and sends none. */
	open_start(&first, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	open_start(&second, "/work/mp/a", O_RDONLY);
	settle(&g_daemon, 2U);
	CHECK_EQ(job_done(&first), 0);
	CHECK_EQ(job_done(&second), 0);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &first), 0);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	CHECK(first.file->f_inner != second.file->f_inner);

	content = node_of(first.file)->content;
	CHECK(content != NULL);
	CHECK_EQ(content->refs, 2U);
	CHECK_EQ(g_daemon.conn->contents, 1U);

	/* A dup keeps the content, and so does a mapping that holds the inner file. */
	file_ref(second.file);
	CHECK_EQ(file_close(first.file), 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);
	CHECK_EQ(content->refs, 1U);
	CHECK_EQ(file_close(second.file), 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);

	kept = second.file->f_inner;
	file_ref(kept);
	CHECK_EQ(file_close(second.file), 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);
	CHECK_EQ(content->refs, 1U);
	CHECK_EQ(g_daemon.conn->contents, 1U);
	CHECK_EQ(file_close(kept), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	/* Once the RELEASE is taken, the same local file may be given again. */
	mark = g_daemon.release_count;
	first.file = open_good(&g_daemon, "/work/mp/a", &request);
	CHECK(request.request.content != g_daemon.releases[mark - 1U].content);
	CHECK_EQ(file_close(first.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	env_stop();
}

static void
test_abandon_queued(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	struct taken lookup;
	unsigned mark;

	env_start();
	mark = g_daemon.release_count;

	/* Given up before the daemon takes it, an OPEN leaves nothing behind. */
	open_start(&first, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_LOOKUP, &lookup);
	(void)daemon_auto(&g_daemon, &lookup);
	while (userfs_stub_waiters_count() != 1U)
		pause_briefly();
	pause_briefly();
	userfs_stub_set_signal_fatal(&first.thr, SIGNAL_FATAL_RETIRE);
	while (job_done(&first) == 0)
		pause_briefly();
	CHECK_EQ(job_join(&g_daemon, &first), EINTR);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.conn->contents, 0U);
	CHECK_EQ(g_daemon.release_count, mark);

	/* The next open asks anew. */
	second.file = open_good(&g_daemon, "/work/mp/a", &request);
	CHECK_EQ(file_close(second.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	env_stop();
}

/* Gives up an OPEN the daemon has taken, and starts another open behind it. */
static void
abandon_delivered(
	struct job *first,
	struct job *second,
	struct taken *request)
{
	open_start(first, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, request);
	userfs_stub_set_signal_fatal(&first->thr, SIGNAL_FATAL_RETIRE);
	CHECK_EQ(job_join(&g_daemon, first), EINTR);

	/* The second open sends nothing until the first one is answered. */
	open_start(second, "/work/mp/a", O_RDONLY);
	settle(&g_daemon, 1U);
	CHECK_EQ(job_done(second), 0);
	CHECK_EQ(g_daemon.conn->contents, 1U);
}

static void
test_abandon_delivered(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	struct taken next;
	unsigned mark;
	int error;

	env_start();

	/* The given-up request still holds the mount, so it cannot be unmounted. */
	mark = g_daemon.release_count;
	abandon_delivered(&first, &second, &request);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	error = unmount_context_flags(&g_env.ctx, "/work/mp", 0, &g_env.root_cred);
	CHECK_EQ(error, EBUSY);
	as_app();

	/* A good answer is followed by RELEASE(UNUSED) before the next OPEN. */
	answer_open(&g_daemon, &request);
	expect_request(&g_daemon, USERFS_OPEN, &next);
	CHECK_EQ(g_daemon.release_count, mark + 1U);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	CHECK(next.request.content != request.request.content);
	answer_open(&g_daemon, &next);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	CHECK_EQ(file_close(second.file), 0);
	expect_release(&g_daemon, mark + 1U, next.request.content, 0U);

	/* An answer with an error is followed by no RELEASE. */
	mark = g_daemon.release_count;
	abandon_delivered(&first, &second, &request);
	reply_error(&g_daemon, &request, ENETUNREACH);
	expect_request(&g_daemon, USERFS_OPEN, &next);
	CHECK_EQ(g_daemon.release_count, mark);
	answer_open(&g_daemon, &next);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	CHECK_EQ(file_close(second.file), 0);
	expect_release(&g_daemon, mark, next.request.content, 0U);
	CHECK_EQ(g_daemon.conn->contents, 0U);

	env_stop();
}

/* Gives the job up while its OPEN is being copied to the daemon. */
static void
copy_hook_fn(
	void *context,
	const void *kernel_addr,
	uintptr_t user_addr,
	size_t size)
{
	struct copy_hook *hook;
	const struct userfs_request *request;

	(void)user_addr;
	(void)size;
	hook = (struct copy_hook *)context;
	request = (const struct userfs_request *)kernel_addr;
	if (hook->fired != 0U || request->kind != USERFS_OPEN)
		return;
	hook->fired = 1U;
	userfs_stub_set_signal_fatal(&hook->job->thr, SIGNAL_FATAL_RETIRE);
	while (job_done(hook->job) == 0)
		pause_briefly();
	if (hook->fail != 0)
		userfs_stub_fail_copyout(1U, EFAULT);
}

static void
test_abandon_copying(void)
{
	static struct job first;
	static struct copy_hook hook;
	struct taken request;
	struct taken lookup;
	struct file *file;
	unsigned mark;
	int fail;
	int error;

	env_start();

	for (fail = 0; fail <= 1; fail++) {
		mark = g_daemon.release_count;
		open_start(&first, "/work/mp/a", O_RDONLY);
		expect_request(&g_daemon, USERFS_LOOKUP, &lookup);
		(void)daemon_auto(&g_daemon, &lookup);
		while (userfs_stub_waiters_count() != 1U)
			pause_briefly();
		pause_briefly();

		hook.job = &first;
		hook.fail = fail;
		hook.fired = 0U;
		userfs_stub_set_copyout_hook(copy_hook_fn, &hook, sizeof(struct userfs_request));
		error = daemon_take(&g_daemon, &request);
		userfs_stub_clear_copy_controls();
		CHECK_EQ(hook.fired, 1U);
		if (fail != 0)
			CHECK_EQ(error, EFAULT);
		else
			CHECK_EQ(error, 0);
		CHECK_EQ(job_join(&g_daemon, &first), EINTR);

		/* A request the daemon got is answered and released; one it did not get is gone. */
		if (fail == 0) {
			answer_open(&g_daemon, &request);
			expect_release(&g_daemon, mark, request.request.content,
				       USERFS_RELEASE_UNUSED);
		} else {
			settle(&g_daemon, 0U);
			CHECK_EQ(g_daemon.release_count, mark);
		}
		CHECK_EQ(g_daemon.conn->contents, 0U);

		mark = g_daemon.release_count;
		file = open_good(&g_daemon, "/work/mp/a", &request);
		CHECK_EQ(file_close(file), 0);
		expect_release(&g_daemon, mark, request.request.content, 0U);
	}

	env_stop();
}

static void
test_abandon_then_daemon_dies(void)
{
	static struct job first;
	static struct job second;
	struct taken request;

	env_start();

	abandon_delivered(&first, &second, &request);
	daemon_dies(&g_daemon);

	/* The drained request lets the waiting open go on, and that open fails. */
	while (job_done(&second) == 0)
		pause_briefly();
	userfs_stub_thread_join(second.handle);
	CHECK(second.error != 0);
	CHECK(second.file == NULL);

	env_stop();
}

/* One bad answer to OPEN, and what the open reports. */
struct bad_case {
	const char *what;
	int descriptor;		/* 0 keeps the good one */
	int error;		/* what the open gets */
	unsigned release;	/* whether a RELEASE(UNUSED) follows */
};

static void
run_bad_case(
	const struct bad_case *bad,
	void (*shape)(struct userfs_reply *reply),
	void (*before)(void),
	void (*after)(void))
{
	static struct job job;
	struct taken request;
	struct userfs_reply reply;
	struct file *file;
	unsigned mark;
	int error;

	mark = g_daemon.release_count;
	if (before != NULL)
		before();
	open_start(&job, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	open_reply(&request, &reply);
	if (bad->descriptor != 0)
		reply.descriptor = bad->descriptor;
	if (shape != NULL)
		shape(&reply);
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	error = job_join(&g_daemon, &job);
	if (after != NULL)
		after();
	if (error != bad->error)
		userfs_stub_printf("FAIL case: %s\n", bad->what);
	CHECK_EQ(error, bad->error);
	CHECK(job.file == NULL);
	if (bad->release != 0U)
		expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	else {
		settle(&g_daemon, 0U);
		CHECK_EQ(g_daemon.release_count, mark);
	}
	CHECK_EQ(g_daemon.conn->contents, 0U);

	/* The node is as usable as before. */
	mark = g_daemon.release_count;
	file = open_good(&g_daemon, "/work/mp/a", &request);
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);
}

static void
before_readonly_mount(void)
{
	g_env.root_m->m_flags |= MOUNT_READ_ONLY;
}

static void
after_readonly_mount(void)
{
	g_env.root_m->m_flags &= ~MOUNT_READ_ONLY;
}

static void
before_external_mount(void)
{
	g_env.root_m->m_type = &external_fs_type;
}

static void
after_external_mount(void)
{
	g_env.root_m->m_type = &ord_fs_type;
}

static void
before_swapfile(void)
{
	backing_inode[BACKING_A]->i_flags |= INODE_SWAPFILE;
}

static void
after_swapfile(void)
{
	backing_inode[BACKING_A]->i_flags &= ~INODE_SWAPFILE;
}

static void
before_loopfile(void)
{
	backing_inode[BACKING_A]->i_flags |= INODE_LOOPFILE;
}

static void
after_loopfile(void)
{
	backing_inode[BACKING_A]->i_flags &= ~INODE_LOOPFILE;
}

static void
before_claim(void)
{
	backing_file[BACKING_A]->f_format_claim = (struct backing_claim *)(void *)&g_env;
}

static void
after_claim(void)
{
	backing_file[BACKING_A]->f_format_claim = NULL;
}

static void
before_stacked(void)
{
	backing_file[BACKING_A]->f_vm_inode = backing_inode[BACKING_B];
}

static void
after_stacked(void)
{
	backing_file[BACKING_A]->f_vm_inode = backing_inode[BACKING_A];
}

static void
shape_lying_size(
	struct userfs_reply *reply)
{
	reply->attr.size++;
}

static void
shape_directory_mode(
	struct userfs_reply *reply)
{
	reply->attr.mode = S_IFDIR | 0755U;
}

static void
shape_other_node(
	struct userfs_reply *reply)
{
	reply->attr.node = NODE_B;
}

static void
shape_huge_absent(
	struct userfs_reply *reply)
{
	reply->flags = 0U;
	reply->attr.size = (1ULL << 40) + 1U;
}

static void
shape_past_off_t(
	struct userfs_reply *reply)
{
	reply->attr.size = OFF_LIMIT + 1U;
}

static void
test_bad_descriptors(void)
{
	static const struct bad_case directory = { "directory", FD_DIRECTORY, EIO, 1U };
	static const struct bad_case pseudo = { "device", FD_PSEUDO, EIO, 1U };
	static const struct bad_case readonly = { "read only", FD_READONLY, EIO, 1U };
	static const struct bad_case writeonly = { "write only", FD_WRITEONLY, EIO, 1U };
	static const struct bad_case ro_mount = { "read-only mount", 0, EIO, 1U };
	static const struct bad_case external = { "external mount", 0, EIO, 1U };
	static const struct bad_case swapfile = { "swap file", 0, EIO, 1U };
	static const struct bad_case loopfile = { "loop file", 0, EIO, 1U };
	static const struct bad_case claimed = { "claimed", 0, EIO, 1U };
	static const struct bad_case stacked = { "stacked", 0, EIO, 1U };
	static const struct bad_case lying = { "lying size", 0, EIO, 1U };
	static const struct bad_case type = { "directory mode", 0, EIO, 1U };
	static const struct bad_case other = { "other node", 0, EIO, 1U };
#ifdef KERN_USER_ABI_LP64
	static const struct bad_case huge = { "huge and missing", 0, EFBIG, 1U };
#else
	static const struct bad_case huge = { "huge and missing", 0, EOVERFLOW, 1U };
	static const struct bad_case past = { "past off_t", 0, EOVERFLOW, 1U };
#endif
	static struct job job;
	struct taken request;
	struct userfs_reply reply;
	struct file *held;
	unsigned mark;

	env_start();

	run_bad_case(&directory, NULL, NULL, NULL);
	run_bad_case(&pseudo, NULL, NULL, NULL);
	run_bad_case(&readonly, NULL, NULL, NULL);
	run_bad_case(&writeonly, NULL, NULL, NULL);
	run_bad_case(&ro_mount, NULL, before_readonly_mount, after_readonly_mount);
	run_bad_case(&external, NULL, before_external_mount, after_external_mount);
	run_bad_case(&swapfile, NULL, before_swapfile, after_swapfile);
	run_bad_case(&loopfile, NULL, before_loopfile, after_loopfile);
	run_bad_case(&claimed, NULL, before_claim, after_claim);
	run_bad_case(&stacked, NULL, before_stacked, after_stacked);
	run_bad_case(&lying, shape_lying_size, NULL, NULL);
	run_bad_case(&type, shape_directory_mode, NULL, NULL);
	run_bad_case(&other, shape_other_node, NULL, NULL);
	run_bad_case(&huge, shape_huge_absent, NULL, NULL);
#ifndef KERN_USER_ABI_LP64
	run_bad_case(&past, shape_past_off_t, NULL, NULL);
#else
	(void)shape_past_off_t;
#endif

	/* An empty file has no missing bytes. */
	set_file(NODE_A, 0U);
	mark = g_daemon.release_count;
	open_start(&job, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	open_reply(&request, &reply);
	reply.flags = 0U;
	CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(file_close(job.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);
	set_file(NODE_A, 100U);

	/* A local file another node's content uses is refused. */
	mark = g_daemon.release_count;
	set_file(NODE_B, 100U);
	held = open_good(&g_daemon, "/work/mp/a", &request);
	tree_by_id(NODE_B)->backing = BACKING_A;
	open_start(&job, "/work/mp/b", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), EIO);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	tree_by_id(NODE_B)->backing = BACKING_B;
	mark = g_daemon.release_count;
	CHECK_EQ(file_close(held), 0);
	drain_daemon(&g_daemon);
	CHECK_EQ(g_daemon.release_count, mark + 1U);

	/* An error of the daemon is passed on, with no RELEASE. */
	mark = g_daemon.release_count;
	open_start(&job, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	reply_error(&g_daemon, &request, ENETUNREACH);
	CHECK_EQ(job_join(&g_daemon, &job), ENETUNREACH);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);
	CHECK_EQ(g_daemon.conn->contents, 0U);

	/* A descriptor the daemon does not have leaves the request to be answered. */
	mark = g_daemon.release_count;
	open_start(&job, "/work/mp/a", O_RDONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	open_reply(&request, &reply);
	reply.descriptor = 99;
	CHECK_EQ(send_reply(&g_daemon, &reply), EBADF);
	CHECK_EQ(job_done(&job), 0);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), 0);
	CHECK_EQ(file_close(job.file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	env_stop();
}

static void
test_limits(void)
{
	static struct job job;
	struct taken request;
	struct taken taken;
	struct file *file;
	unsigned long irq;
	unsigned nth;
	unsigned succeeded;
	unsigned mark;
	int error;

	env_start();

	/* A mount has at most 4096 contents. */
	irq = spin_lock_irqsave(&g_daemon.conn->lock);
	g_daemon.conn->contents = 4096U;
	spin_unlock_irqrestore(&g_daemon.conn->lock, irq);
	open_start(&job, "/work/mp/a", O_RDONLY);
	CHECK_EQ(job_join(&g_daemon, &job), ENFILE);
	CHECK_EQ(g_daemon.conn->contents, 4096U);
	irq = spin_lock_irqsave(&g_daemon.conn->lock);
	g_daemon.conn->contents = 4095U;
	spin_unlock_irqrestore(&g_daemon.conn->lock, irq);
	mark = g_daemon.release_count;
	file = open_good(&g_daemon, "/work/mp/a", &request);
	CHECK_EQ(g_daemon.conn->contents, 4096U);
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);
	irq = spin_lock_irqsave(&g_daemon.conn->lock);
	g_daemon.conn->contents = 0U;
	spin_unlock_irqrestore(&g_daemon.conn->lock, irq);

	/* Each allocation in turn fails; nothing leaks and no RELEASE is owed twice. */
	succeeded = 0U;
	for (nth = 1U; nth <= 16U; nth++) {
		mark = g_daemon.release_count;
		userfs_stub_fail_alloc_on(nth);
		open_start(&job, "/work/mp/a", O_RDONLY);
		request.request.content = 0U;
		while (job_done(&job) == 0) {
			if (daemon_take(&g_daemon, &taken) != 0) {
				pause_briefly();
				continue;
			}
			if (taken.request.kind == USERFS_OPEN) {
				request = taken;
				answer_open(&g_daemon, &request);
			} else if (daemon_auto(&g_daemon, &taken) == 0) {
				give_up("an unexpected request while starving");
			}
		}
		userfs_stub_fail_alloc_on(0U);
		userfs_stub_thread_join(job.handle);
		error = job.error;
		if (error == 0) {
			succeeded++;
			CHECK_EQ(file_close(job.file), 0);
			expect_release(&g_daemon, mark, request.request.content, 0U);
		} else {
			CHECK(error == ENOMEM || error == ENFILE);
			drain_daemon(&g_daemon);
			if (request.request.content != 0U)
				expect_release(&g_daemon, mark, request.request.content,
					       USERFS_RELEASE_UNUSED);
			else
				CHECK_EQ(g_daemon.release_count, mark);
		}
		CHECK_EQ(g_daemon.conn->contents, 0U);
	}
	CHECK(succeeded >= 1U);

	env_stop();
}

/* Makes the next open asking for access fail, after waiting while held. */
static void
fail_next_open(
	int access,
	int held)
{
	__atomic_store_n(&fail_open_reached, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&fail_open_held, held, __ATOMIC_SEQ_CST);
	__atomic_store_n(&fail_open_access, access, __ATOMIC_SEQ_CST);
}

/* Answers an OPEN that asked for an empty local file with one. */
static void
answer_empty(
	struct daemon_state *daemon,
	const struct taken *request)
{
	struct userfs_reply reply;

	CHECK_EQ(request->request.flags, USERFS_OPEN_TRUNCATE);
	open_reply(request, &reply);
	reply.attr.size = 0U;
	reply.attr.blocks = 0U;
	CHECK_EQ(send_reply(daemon, &reply), 0);
}

/*
 * A truncating open that fails after its content was made changes nothing:
 * the RELEASE says the content was never used, and the node's size and time
 * are asked of the daemon again, which kept the old ones.
 */
static void
test_failed_truncating_open(void)
{
	static struct job job;
	static struct job stat_job;
	struct taken request;
	struct taken opened;
	struct file *file;
	struct path held;
	unsigned getattrs;
	unsigned mark;

	env_start();
	file = open_good(&g_daemon, "/work/mp/a", &opened);
	path_init(&held);
	path_set(&held, file->f_path.p_mount, file->f_inode);
	mark = g_daemon.release_count;
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, opened.request.content, 0U);

	mark = g_daemon.release_count;
	resize_backing(BACKING_A, 0);
	fail_next_open(O_WRONLY, 0);
	open_start(&job, "/work/mp/a", O_WRONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_empty(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), ENOMEM);
	CHECK(job.file == NULL);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_UNUSED);
	CHECK_EQ(g_daemon.releases[mark].attr.size, 0U);
	CHECK_EQ(g_daemon.releases[mark].attr.mtime, 0U);
	CHECK_EQ(g_daemon.releases[mark].attr.ctime, 0U);

	getattrs = g_daemon.getattrs;
	stat_job.run = run_stat;
	stat_job.inode = held.p_inode;
	job_start(&stat_job);
	CHECK_EQ(job_join(&g_daemon, &stat_job), 0);
	CHECK_EQ(stat_job.status.st_size, 100);
	CHECK_EQ(stat_job.status.st_mtime, 2222);
	CHECK_EQ(g_daemon.getattrs, getattrs + 1U);
	path_release(&held);

	env_stop();
}

/*
 * A failed truncating open whose content another open joined, and left
 * again, keeps the RELEASE that says it was modified: what that one wrote is
 * not lost.
 */
static void
test_failed_truncating_open_joined(void)
{
	static struct job first;
	static struct job second;
	struct taken request;
	unsigned steps;
	unsigned mark;

	env_start();
	mark = g_daemon.release_count;
	resize_backing(BACKING_A, 0);
	fail_next_open(O_WRONLY, 1);
	open_start(&first, "/work/mp/a", O_WRONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_empty(&g_daemon, &request);
	for (steps = 0U; steps < PUMP_STEPS &&
	     __atomic_load_n(&fail_open_reached, __ATOMIC_SEQ_CST) == 0; steps++)
		pause_briefly();
	if (__atomic_load_n(&fail_open_reached, __ATOMIC_SEQ_CST) == 0)
		give_up("the open did not reach the inner file");

	open_start(&second, "/work/mp/a", O_RDONLY);
	CHECK_EQ(job_join(&g_daemon, &second), 0);
	CHECK_EQ(file_close(second.file), 0);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);

	__atomic_store_n(&fail_open_held, 0, __ATOMIC_SEQ_CST);
	CHECK_EQ(job_join(&g_daemon, &first), ENOMEM);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_MODIFIED);

	env_stop();
}

/* A failed open of a content that was there, or without O_TRUNC, releases as before. */
static void
test_failed_open_keeps(void)
{
	static struct job job;
	struct taken request;
	struct taken modify;
	struct file *file;
	unsigned mark;

	env_start();

	/* Alone and not truncating: nothing was modified. */
	mark = g_daemon.release_count;
	fail_next_open(O_WRONLY, 0);
	open_start(&job, "/work/mp/a", O_WRONLY);
	expect_request(&g_daemon, USERFS_OPEN, &request);
	answer_open(&g_daemon, &request);
	CHECK_EQ(job_join(&g_daemon, &job), ENOMEM);
	expect_release(&g_daemon, mark, request.request.content, 0U);

	/* A truncating open of a content in use cuts it, and the last close tells so. */
	mark = g_daemon.release_count;
	file = open_good(&g_daemon, "/work/mp/a", &request);
	fail_next_open(O_WRONLY, 0);
	open_start(&job, "/work/mp/a", O_WRONLY | O_TRUNC);
	expect_request(&g_daemon, USERFS_MODIFY, &modify);
	reply_error(&g_daemon, &modify, 0);
	CHECK_EQ(job_join(&g_daemon, &job), ENOMEM);
	settle(&g_daemon, 0U);
	CHECK_EQ(g_daemon.release_count, mark);
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, request.request.content, USERFS_RELEASE_MODIFIED);

	env_stop();
}

static void
test_attributes_after_change(void)
{
	struct taken request;
	struct file *file;
	struct path held;
	struct stat st;
	unsigned getattrs;
	unsigned mark;

	env_start();
	mark = g_daemon.release_count;
	file = open_good(&g_daemon, "/work/mp/a", &request);

	/* The local file grows behind the mount; stat shows it while it is open. */
	resize_backing(BACKING_A, 1000);
	CHECK_EQ(inode_getattr(file->f_inode, &st), 0);
	CHECK_EQ(st.st_size, 1000);
	CHECK_EQ(st.st_blocks, 2);
	CHECK_EQ(st.st_blksize, 65536);
	CHECK_EQ(st.st_mtime, 2222);

	/* The last close keeps the figures in the node, so stat asks nothing. */
	path_init(&held);
	path_set(&held, file->f_path.p_mount, file->f_inode);
	getattrs = g_daemon.getattrs;
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon, mark, request.request.content, 0U);
	CHECK_EQ(g_daemon.releases[mark].attr.size, 1000U);
	CHECK_EQ(inode_getattr(held.p_inode, &st), 0);
	CHECK_EQ(st.st_size, 1000);
	CHECK_EQ(st.st_blocks, 2);
	CHECK_EQ(g_daemon.getattrs, getattrs);
	path_release(&held);

	env_stop();
}

static void
test_daemon_death(void)
{
	static struct job job;
	struct taken request;
	struct file *file;
	struct file *root;
	unsigned mark;

	env_start();
	file = open_good(&g_daemon, "/work/mp/a", &request);
	mark = g_daemon.release_count;
	daemon_dies(&g_daemon);

	/* What is open stays readable; a new open needs the daemon. */
	read_and_compare(file, NODE_A, 100);
	open_start(&job, "/work/mp/b", O_RDONLY);
	while (job_done(&job) == 0)
		pause_briefly();
	userfs_stub_thread_join(job.handle);
	CHECK(job.error != 0);

	/* The owner can still open the root, which needs nothing of the daemon. */
	root = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &root), 0);
	CHECK_EQ(file_close(root), 0);

	CHECK_EQ(file_close(file), 0);
	CHECK_EQ(g_daemon.release_count, mark);

	env_stop();
}

static void
test_two_mounts(void)
{
	static struct job job;
	struct taken request;
	struct file *held;
	struct file *file;
	unsigned mark;

	env_start();
	mount_daemon(&g_daemon2, &g_env.daemon2_proc, "/work/mp2");

	held = open_good(&g_daemon, "/work/mp/a", &request);

	/* The same local file is refused to a second mount. */
	open_start(&job, "/work/mp2/a", O_RDONLY);
	expect_request(&g_daemon2, USERFS_OPEN, &request);
	answer_open(&g_daemon2, &request);
	CHECK_EQ(job_join(&g_daemon2, &job), EIO);
	expect_release(&g_daemon2, 0U, request.request.content, USERFS_RELEASE_UNUSED);

	/* Also while the first mount's daemon is gone but its file is still open. */
	daemon_dies(&g_daemon);
	mark = g_daemon2.release_count;
	open_start(&job, "/work/mp2/a", O_RDONLY);
	expect_request(&g_daemon2, USERFS_OPEN, &request);
	answer_open(&g_daemon2, &request);
	CHECK_EQ(job_join(&g_daemon2, &job), EIO);
	expect_release(&g_daemon2, mark, request.request.content, USERFS_RELEASE_UNUSED);

	CHECK_EQ(file_close(held), 0);
	mark = g_daemon2.release_count;
	file = open_good(&g_daemon2, "/work/mp2/a", &request);
	read_and_compare(file, NODE_A, 100);
	CHECK_EQ(file_close(file), 0);
	expect_release(&g_daemon2, mark, request.request.content, 0U);
	CHECK_EQ(g_daemon2.conn->contents, 0U);

	unmount_daemon(&g_daemon2);
	env_stop();
}

/* Appends one record of a list and returns the next position. */
static size_t
list_add(
	size_t position,
	uint64_t node,
	uint32_t type,
	const char *name)
{
	struct userfs_entry entry;
	size_t length;
	size_t size;

	length = kern_strlen(name);
	size = (sizeof(entry) + length + 7U) & ~(size_t)7U;
	kern_memset(&entry, 0, sizeof(entry));
	entry.position = position;
	entry.node = node;
	entry.size = (uint32_t)size;
	entry.type = type;
	entry.name_offset = (uint32_t)sizeof(entry);
	entry.name_length = (uint32_t)length;
	kern_memset(&backing_data[BACKING_LIST][position], 0, size);
	kern_memcpy(&backing_data[BACKING_LIST][position], &entry, sizeof(entry));
	kern_memcpy(&backing_data[BACKING_LIST][position + sizeof(entry)], name, length);
	return position + size;
}

static void
entry_name(
	char *name,
	unsigned number)
{
	unsigned value;
	unsigned digits;
	unsigned i;
	char reversed[8];

	digits = 0U;
	value = number;
	do {
		reversed[digits] = (char)('0' + value % 10U);
		digits++;
		value /= 10U;
	} while (value != 0U);
	name[0] = 'n';
	for (i = 0U; i < digits; i++)
		name[1U + i] = reversed[digits - 1U - i];
	name[1U + digits] = '\0';
}

/* Writes a list of count names; every third one is a directory. */
static void
list_build(
	unsigned count)
{
	char name[24];
	size_t position;
	unsigned i;

	position = 0U;
	for (i = 0U; i < count; i++) {
		entry_name(name, i);
		position = list_add(position, 1000U + i,
				    (i % 3U) == 0U ? S_IFDIR : S_IFREG, name);
	}
	resize_backing(BACKING_LIST, (off_t)position);
}

/* Reads the directory to its end, or up to limit names. */
static int
run_readdir(
	struct job *job)
{
	struct dirent entry;
	int eof;
	int error;

	job->entries = 0U;
	job->eof = 0;
	while (job->entries < job->limit) {
		eof = 0;
		error = file_readdir(job->file, &entry, &eof);
		if (error != 0)
			return error;
		if (eof != 0) {
			job->eof = 1;
			return 0;
		}
		if (job->entries < ENTRY_MAX) {
			seen[job->entries].ino = entry.d_ino;
			seen[job->entries].type = entry.d_type;
			seen[job->entries].position = job->file->f_offset;
			kern_strncpy(seen[job->entries].name, entry.d_name,
				     sizeof(seen[0].name) - 1U);
		}
		job->entries++;
	}
	return 0;
}

/* One batch of getdents: notes each name it is given. */
static int
emit_name(
	void *context,
	const struct dirent *entry,
	size_t index)
{
	struct job *job;

	(void)index;
	job = (struct job *)context;
	if (job->entries < ENTRY_MAX) {
		seen[job->entries].ino = entry->d_ino;
		kern_strncpy(seen[job->entries].name, entry->d_name,
			     sizeof(seen[0].name) - 1U);
	}
	job->entries++;
	return 0;
}

/* Reads the whole directory in batches of job->limit, as getdents does. */
static int
run_batches(
	struct job *job)
{
	size_t count;
	int error;

	job->entries = 0U;
	for (;;) {
		error = file_prepare(job->file, FILE_PREPARE_READDIR, 0, 0U);
		if (error != 0)
			return error;
		count = 0U;
		error = file_readdir_many(job->file, emit_name, job, job->limit, &count);
		if (error != 0)
			return error;
		if (count == 0U)
			return 0;
	}
}

/* Reads up to limit names, answering the OPENDIR if one is sent. */
static int
read_names(
	struct job *job,
	unsigned limit,
	unsigned opendirs,
	int descriptor)
{
	struct taken request;
	struct userfs_reply reply;
	unsigned i;

	job->run = run_readdir;
	job->limit = limit;
	job_start(job);
	for (i = 0U; i < opendirs; i++) {
		expect_request(&g_daemon, USERFS_OPENDIR, &request);
		CHECK_EQ(request.request.node, 1U);
		reply_init(&reply, request.request.id);
		reply.descriptor = descriptor;
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
	}
	return job_join(&g_daemon, job);
}

static struct file *
open_root(void)
{
	struct file *root;

	root = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp",
				  O_RDONLY | O_DIRECTORY, 0, &root), 0);
	return root;
}

/* Checks the names a whole listing of count names gave. */
static void
check_listing(
	const struct file *dir,
	unsigned entries,
	unsigned count)
{
	char name[24];
	unsigned i;
	unsigned wrong;

	CHECK_EQ(entries, count + 2U);
	CHECK(kern_strcmp(seen[0].name, ".") == 0);
	CHECK(kern_strcmp(seen[1].name, "..") == 0);
	CHECK_EQ(seen[0].ino, dir->f_inode->i_ino);
	CHECK_EQ(seen[1].ino, dir->f_inode->i_ino);
	wrong = 0U;
	for (i = 0U; i < count && i + 2U < entries; i++) {
		entry_name(name, i);
		if (kern_strcmp(seen[i + 2U].name, name) != 0 || seen[i + 2U].ino != 1000U + i ||
		    seen[i + 2U].type != ((i % 3U) == 0U ? INODE_DIR : INODE_REG))
			wrong++;
	}
	CHECK_EQ(wrong, 0U);
}

static void
test_readdir(void)
{
	static struct job job;
	static const unsigned counts[] = { 0U, 1U, 1000U };
	struct file *dir;
	unsigned i;

	env_start();

	for (i = 0U; i < sizeof(counts) / sizeof(counts[0]); i++) {
		list_build(counts[i]);
		dir = open_root();
		job.file = dir;
		CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), 0);
		CHECK_EQ(job.eof, 1);
		check_listing(dir, job.entries, counts[i]);
		CHECK_EQ(seen[0].position, 1);
		CHECK_EQ(seen[1].position, 8);
		CHECK_EQ(file_close(dir), 0);
	}

	env_stop();
}

static void
test_readdir_positions(void)
{
	static struct job job;
	struct file *dir;
	off_t middle;
	off_t end;
	off_t position;
	unsigned i;
	struct dirent entry;
	int eof;
	static const off_t refused[] = { 2, 3, 4, 5, 6, 7 };

	env_start();
	list_build(10U);
	dir = open_root();
	job.file = dir;
	CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), 0);
	CHECK_EQ(job.entries, 12U);
	middle = seen[4].position;
	end = seen[11].position;
	CHECK_EQ(end, (off_t)backing_size[BACKING_LIST] + 8);

	/* seekdir to a remembered position reads from there, without a new OPENDIR. */
	CHECK_EQ(file_seek(dir, middle, SEEK_SET), middle);
	CHECK_EQ(read_names(&job, 1U, 0U, 0), 0);
	CHECK(kern_strcmp(seen[0].name, "n3") == 0);

	/* The end reads as the end. */
	CHECK_EQ(file_seek(dir, end, SEEK_SET), end);
	CHECK_EQ(read_names(&job, ENTRY_MAX, 0U, 0), 0);
	CHECK_EQ(job.entries, 0U);
	CHECK_EQ(job.eof, 1);

	/* Positions that stand for no record are refused. */
	for (i = 0U; i < sizeof(refused) / sizeof(refused[0]); i++) {
		CHECK_EQ(file_seek(dir, refused[i], SEEK_SET), refused[i]);
		eof = 0;
		CHECK_EQ(file_readdir(dir, &entry, &eof), EINVAL);
	}
	for (position = middle + 4; position <= middle + 16; position += 4) {
		CHECK_EQ(file_seek(dir, position, SEEK_SET), position);
		eof = 0;
		CHECK_EQ(file_readdir(dir, &entry, &eof), EINVAL);
	}
	CHECK_EQ(file_seek(dir, end + 8, SEEK_SET), end + 8);
	CHECK_EQ(file_readdir(dir, &entry, &eof), EINVAL);

	/* rewinddir takes a new list, which may differ. */
	list_build(4U);
	CHECK_EQ(file_seek(dir, 0, SEEK_SET), 0);
	CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), 0);
	check_listing(dir, job.entries, 4U);
	CHECK_EQ(file_close(dir), 0);

	env_stop();
}

static void
test_readdir_batches(void)
{
	static struct job job;
	static const unsigned limits[] = { 1U, 3U, 64U };
	struct taken request;
	struct userfs_reply reply;
	struct file *dir;
	unsigned i;

	env_start();
	list_build(200U);

	for (i = 0U; i < sizeof(limits) / sizeof(limits[0]); i++) {
		dir = open_root();
		job.file = dir;
		job.limit = limits[i];
		job.run = run_batches;
		job_start(&job);
		expect_request(&g_daemon, USERFS_OPENDIR, &request);
		reply_init(&reply, request.request.id);
		reply.descriptor = FD_BACKING + (int)BACKING_LIST;
		CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		CHECK_EQ(job_join(&g_daemon, &job), 0);
		CHECK_EQ(job.entries, 202U);
		CHECK(kern_strcmp(seen[2].name, "n0") == 0);
		CHECK(kern_strcmp(seen[201].name, "n199") == 0);
		CHECK_EQ(file_close(dir), 0);
	}

	env_stop();
}

/* Writes a list of two names and then breaks the second record. */
static void
list_break(
	unsigned how)
{
	struct userfs_entry *entry;
	size_t second;

	list_build(2U);
	second = (sizeof(struct userfs_entry) + 2U + 7U) & ~(size_t)7U;
	entry = (struct userfs_entry *)(void *)&backing_data[BACKING_LIST][second];

	switch (how) {
	case 0U:
		entry->position += 8U;
		break;
	case 1U:
		entry->node = 0U;
		break;
	case 2U:
		entry->size = 0U;
		break;
	case 3U:
		entry->size += 4U;
		break;
	case 4U:
		entry->size += 8U;
		break;
	case 5U:
		entry->type = S_IFLNK;
		break;
	case 6U:
		entry->name_offset += 8U;
		break;
	case 7U:
		entry->name_length = 0U;
		break;
	case 8U:
		entry->name_length = USERFS_NAME_MAX + 1U;
		break;
	case 9U:
		backing_data[BACKING_LIST][second + sizeof(*entry)] = '/';
		break;
	case 10U:
		backing_data[BACKING_LIST][second + sizeof(*entry)] = '.';
		backing_data[BACKING_LIST][second + sizeof(*entry) + 1U] = '.';
		break;
	default:
		backing_data[BACKING_LIST][second + entry->size - 1U] = 'x';
		break;
	}
}

static void
test_readdir_broken(void)
{
	static struct job job;
	struct file *dir;
	unsigned how;

	env_start();

	for (how = 0U; how < 12U; how++) {
		list_break(how);
		dir = open_root();
		job.file = dir;
		CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), EIO);
		CHECK_EQ(job.entries, 3U);
		CHECK(kern_strcmp(seen[2].name, "n0") == 0);
		CHECK_EQ(file_close(dir), 0);
	}

	/* A list that ends inside a record is broken too. */
	list_build(1U);
	resize_backing(BACKING_LIST, backing_size[BACKING_LIST] - 8);
	dir = open_root();
	job.file = dir;
	CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), EIO);
	CHECK_EQ(job.entries, 2U);
	CHECK_EQ(file_close(dir), 0);

	env_stop();
}

static void
test_readdir_refusals(void)
{
	static struct job job;
	static const int bad[] = { FD_DIRECTORY, FD_PSEUDO, FD_WRITEONLY };
	struct taken request;
	struct file *dir;
	unsigned i;
	unsigned nth;
	int error;

	env_start();
	list_build(3U);
	dir = open_root();
	job.file = dir;

	for (i = 0U; i < sizeof(bad) / sizeof(bad[0]); i++)
		CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, bad[i]), EIO);

	/* A read-only open serves a list well. */
	CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_READONLY), 0);
	CHECK_EQ(job.entries, 2U);
	CHECK_EQ(file_seek(dir, 0, SEEK_SET), 0);

	/* A list longer than the limit. */
	backing_inode[BACKING_LIST]->i_size = (off_t)USERFS_LIST_MAX + 1;
	CHECK_EQ(read_names(&job, ENTRY_MAX, 1U, FD_BACKING + (int)BACKING_LIST), EIO);
	list_build(3U);

	/* The daemon's error is the caller's. */
	job.run = run_readdir;
	job.limit = ENTRY_MAX;
	job_start(&job);
	expect_request(&g_daemon, USERFS_OPENDIR, &request);
	reply_error(&g_daemon, &request, ENETUNREACH);
	CHECK_EQ(job_join(&g_daemon, &job), ENETUNREACH);

	/* Each allocation in turn fails, and nothing leaks. */
	for (nth = 1U; nth <= 8U; nth++) {
		CHECK_EQ(file_seek(dir, 0, SEEK_SET), 0);
		userfs_stub_fail_alloc_on(nth);
		job.run = run_readdir;
		job.limit = ENTRY_MAX;
		job_start(&job);
		while (job_done(&job) == 0) {
			struct userfs_reply reply;

			if (daemon_take(&g_daemon, &request) != 0) {
				pause_briefly();
				continue;
			}
			CHECK_EQ(request.request.kind, USERFS_OPENDIR);
			reply_init(&reply, request.request.id);
			reply.descriptor = FD_BACKING + (int)BACKING_LIST;
			CHECK_EQ(send_reply(&g_daemon, &reply), 0);
		}
		userfs_stub_fail_alloc_on(0U);
		userfs_stub_thread_join(job.handle);
		error = job.error;
		CHECK(error == 0 || error == ENOMEM || error == ENFILE);
	}

	CHECK_EQ(file_close(dir), 0);
	env_stop();
}

static void
test_readdir_after_daemon_death(void)
{
	static struct job job;
	struct file *dir;

	env_start();
	list_build(20U);
	dir = open_root();
	job.file = dir;
	CHECK_EQ(read_names(&job, 5U, 1U, FD_BACKING + (int)BACKING_LIST), 0);
	CHECK_EQ(job.entries, 5U);

	/* The list already taken reads to its end; a new one cannot be had. */
	daemon_dies(&g_daemon);
	job.run = run_readdir;
	job.limit = ENTRY_MAX;
	job_start(&job);
	while (job_done(&job) == 0)
		pause_briefly();
	userfs_stub_thread_join(job.handle);
	CHECK_EQ(job.error, 0);
	CHECK_EQ(job.entries, 17U);
	CHECK_EQ(job.eof, 1);

	CHECK_EQ(file_seek(dir, 0, SEEK_SET), 0);
	job_start(&job);
	while (job_done(&job) == 0)
		pause_briefly();
	userfs_stub_thread_join(job.handle);
	CHECK(job.error != 0);
	CHECK_EQ(file_close(dir), 0);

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

	test_open_read_release();
	test_open_writing();
	test_inner_flags();
	test_shared_content();
	test_abandon_queued();
	test_abandon_delivered();
	test_abandon_copying();
	test_abandon_then_daemon_dies();
	test_bad_descriptors();
	test_limits();
	test_failed_truncating_open();
	test_failed_truncating_open_joined();
	test_failed_open_keeps();
	test_attributes_after_change();
	test_daemon_death();
	test_two_mounts();
	test_readdir();
	test_readdir_positions();
	test_readdir_batches();
	test_readdir_broken();
	test_readdir_refusals();
	test_readdir_after_daemon_death();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-file-host-test: FAIL\n");
		return 1;
	}
	userfs_stub_printf("userfs-file-host-test: PASS\n");
	return 0;
}
