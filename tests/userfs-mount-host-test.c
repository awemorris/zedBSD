/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host integration tests for userfs mounts, limits, GONE reaping, takeover,
 * unmounting, SPACE/statvfs, root access/getattr, OOM resilience and races.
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
#include <uapi/mountinfo.h>
#include <uapi/poll.h>
#include <uapi/stat.h>
#include <uapi/statvfs.h>
#include <uapi/types.h>
#include <uapi/unistd.h>
#include <uapi/userfs.h>

#include "tests/userfs-host-stubs.h"

#define ORD_NODE_MAX		256U
#define ORD_ENTRY_MAX		512U
#define USERFS_CAP		(MOUNT_MAX / 4U)
#define USERFS_USER_CAP		12U

struct ord_node {
	ino_t ino;
	ino_t parent_ino;
	enum inode_type type;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	off_t size;
	int alive;
};

struct ord_entry {
	ino_t parent_ino;
	ino_t child_ino;
	char name[NAME_MAX + 1U];
	int alive;
};

struct ord_fs {
	struct spinlock lock;
	ino_t next_ino;
	struct ord_node nodes[ORD_NODE_MAX];
	struct ord_entry entries[ORD_ENTRY_MAX];
};

struct test_env {
	struct mount *root_m;
	struct path work_dir;
	struct cwdinfo ctx;
	struct ucred owner_cred;
	struct ucred other_cred;
	struct ucred root_cred;
	struct process owner_proc;
	struct process other_proc;
	struct process root_proc;
	struct thread main_thr;
	/*
	 * What init_env() itself leaves allocated: the table of the file pool,
	 * taken once and never given back.  Everything allocated after that
	 * must be released again.
	 */
	unsigned setup_allocs;
};

struct race_mount_arg {
	struct test_env *env;
	struct file *devf;
	int dir_fd;
	struct process *proc;
	struct ucred *cred;
	void *barrier;
	const char *name;
	int error;
};

struct race_close_arg {
	struct file *devf;
	void *barrier;
};

struct call_worker_arg {
	struct userfs_connection *conn;
	struct process *proc;
	struct ucred *cred;
	struct userfs_request req;
	struct userfs_result res;
	int error;
};

static unsigned test_checks;
static unsigned test_failures;
static struct ord_fs g_ord;
static struct test_env g_env;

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
static void check_eq_int(int actual, int expected, const char *expr, int line);
static int ord_mount(struct mount *mountp);
static void ord_unmount(struct mount *mountp);
static int ord_lookup(struct inode *dir, const struct componentname *name, struct inode **result);
static int ord_getattr(struct inode *inode, struct stat *st);
static int ord_file_open(struct file *file);
static int ord_file_readdir(struct file *file, struct dirent *entry, int *eof);
static int ord_file_close(struct file *file);
static void ord_reset(void);
static struct ord_node *ord_add_node(ino_t parent_ino, const char *name, enum inode_type type, mode_t mode, uid_t uid, gid_t gid);
static int ord_materialize(struct mount *mountp, struct ord_node *node, struct inode **out);
static void init_env(struct test_env *env);
static void set_caller(struct process *proc, struct ucred *cred);
static int open_dir_fd(struct process *proc, const char *path, int fd, struct file **file_out);
static int open_path_fd(struct process *proc, const char *path, int flags, int fd, struct file **file_out);
static void close_fd(struct process *proc, int fd, struct file *file);
static void make_mount_req(struct userfs_mount *req, int dir_fd, uint32_t flags, const char *name);
static int do_mount_ioctl(struct file *devf, struct userfs_mount *req);
static struct file *open_dev_userfs(void);
static void close_dev_userfs(struct file *devf);
static struct userfs_connection *mount_conn_at(const char *path);
static void *race_mount_fn(void *arg);
static void *race_close_fn(void *arg);
static void *call_worker_fn(void *arg);
static void test_mount_validation_and_permissions(void);
static void test_space_statvfs_and_root_access(void);
static void test_limits_and_gone_reaping(void);
static void test_unmount_notices_and_force(void);
static void test_takeover_and_races(void);
static void test_oom_and_100_cycles(void);

#define CHECK(expr) check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b) check_eq_int((int)(a), (int)(b), #a " == " #b, __LINE__)

static const struct inode_ops ord_inode_ops = {
	.lookup = ord_lookup,
	.getattr = ord_getattr,
};

static const struct file_ops ord_file_ops = {
	.open = ord_file_open,
	.readdir = ord_file_readdir,
	.close = ord_file_close,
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
check_eq_int(
	int actual,
	int expected,
	const char *expr,
	int line)
{
	test_checks++;
	if (actual != expected) {
		userfs_stub_printf("FAIL %s:%d: %s (got %d, expected %d)\n",
				   __FILE__, line, expr, actual, expected);
		test_failures++;
	}
}

static void
ord_reset(void)
{
	kern_memset(&g_ord, 0, sizeof(g_ord));
	spin_init(&g_ord.lock, LOCK_RANK_INODE, "ord fs");
	g_ord.next_ino = 2U;
	g_ord.nodes[0].ino = 1U;
	g_ord.nodes[0].parent_ino = 1U;
	g_ord.nodes[0].type = INODE_DIR;
	g_ord.nodes[0].mode = S_IFDIR | 0755U;
	g_ord.nodes[0].uid = 0U;
	g_ord.nodes[0].gid = 0U;
	g_ord.nodes[0].alive = 1;
}

static struct ord_node *
ord_find_node_locked(
	ino_t ino)
{
	unsigned i;

	for (i = 0U; i < ORD_NODE_MAX; i++) {
		if (g_ord.nodes[i].alive != 0 && g_ord.nodes[i].ino == ino)
			return &g_ord.nodes[i];
	}
	return NULL;
}

static struct ord_node *
ord_add_node(
	ino_t parent_ino,
	const char *name,
	enum inode_type type,
	mode_t mode,
	uid_t uid,
	gid_t gid)
{
	struct ord_node *node;
	struct ord_entry *ent;
	unsigned long irq;
	unsigned i;

	node = NULL;
	ent = NULL;
	irq = spin_lock_irqsave(&g_ord.lock);
	for (i = 0U; i < ORD_NODE_MAX; i++) {
		if (g_ord.nodes[i].alive == 0) {
			node = &g_ord.nodes[i];
			break;
		}
	}
	for (i = 0U; i < ORD_ENTRY_MAX; i++) {
		if (g_ord.entries[i].alive == 0) {
			ent = &g_ord.entries[i];
			break;
		}
	}
	if (node != NULL && ent != NULL) {
		node->ino = g_ord.next_ino++;
		node->parent_ino = parent_ino;
		node->type = type;
		node->mode = (type == INODE_DIR ? S_IFDIR : S_IFREG) | (mode & 07777U);
		node->uid = uid;
		node->gid = gid;
		node->size = 0;
		node->alive = 1;

		ent->parent_ino = parent_ino;
		ent->child_ino = node->ino;
		kern_strncpy(ent->name, name, sizeof(ent->name) - 1U);
		ent->name[sizeof(ent->name) - 1U] = '\0';
		ent->alive = 1;
	} else {
		node = NULL;
	}
	spin_unlock_irqrestore(&g_ord.lock, irq);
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
	inode->i_size = node->size;
	inode->i_linkcount = node->type == INODE_DIR ? 2U : 1U;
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

	error = ord_materialize(mountp, &g_ord.nodes[0], &root);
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
	struct ord_node *child_node;
	unsigned long irq;
	unsigned i;
	ino_t child_ino;

	if (name->cn_namelen == 1U && name->cn_nameptr[0] == '.') {
		inode_ref(dir);
		*result = dir;
		return 0;
	}

	child_ino = 0U;
	irq = spin_lock_irqsave(&g_ord.lock);
	if (name->cn_namelen == 2U && kern_memcmp(name->cn_nameptr, "..", 2U) == 0) {
		node = ord_find_node_locked(dir->i_ino);
		if (node != NULL)
			child_ino = node->parent_ino;
	} else {
		for (i = 0U; i < ORD_ENTRY_MAX; i++) {
			if (g_ord.entries[i].alive != 0 &&
			    g_ord.entries[i].parent_ino == dir->i_ino &&
			    kern_strlen(g_ord.entries[i].name) == name->cn_namelen &&
			    kern_memcmp(g_ord.entries[i].name, name->cn_nameptr, name->cn_namelen) == 0) {
				child_ino = g_ord.entries[i].child_ino;
				break;
			}
		}
	}
	child_node = child_ino != 0U ? ord_find_node_locked(child_ino) : NULL;
	spin_unlock_irqrestore(&g_ord.lock, irq);

	if (child_node == NULL)
		return ENOENT;
	return ord_materialize(dir->i_mount, child_node, result);
}

static int
ord_getattr(
	struct inode *inode,
	struct stat *st)
{
	kern_memset(st, 0, sizeof(*st));
	st->st_dev = mount_device_number(inode->i_mount);
	st->st_ino = inode->i_ino;
	st->st_mode = inode->i_mode;
	st->st_nlink = inode->i_linkcount;
	st->st_uid = inode->i_uid;
	st->st_gid = inode->i_gid;
	st->st_size = inode->i_size;
	return 0;
}

static int
ord_file_open(
	struct file *file)
{
	(void)file;
	return 0;
}

static int
ord_file_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	struct ord_node *child;
	unsigned long irq;
	unsigned index;
	unsigned seen;
	unsigned i;

	index = (unsigned)file->f_offset;
	seen = 0U;
	*eof = 0;

	irq = spin_lock_irqsave(&g_ord.lock);
	for (i = 0U; i < ORD_ENTRY_MAX; i++) {
		if (g_ord.entries[i].alive == 0 ||
		    g_ord.entries[i].parent_ino != file->f_inode->i_ino)
			continue;
		if (seen == index) {
			child = ord_find_node_locked(g_ord.entries[i].child_ino);
			kern_memset(entry, 0, sizeof(*entry));
			entry->d_ino = g_ord.entries[i].child_ino;
			entry->d_type = child != NULL ? child->type : INODE_REG;
			kern_strcpy(entry->d_name, g_ord.entries[i].name);
			file->f_offset++;
			spin_unlock_irqrestore(&g_ord.lock, irq);
			return 0;
		}
		seen++;
	}
	spin_unlock_irqrestore(&g_ord.lock, irq);

	*eof = 1;
	return 0;
}

static int
ord_file_close(
	struct file *file)
{
	(void)file;
	return 0;
}

static void
init_cred_val(
	struct ucred *c,
	uid_t uid,
	gid_t gid)
{
	kern_memset(c, 0, sizeof(*c));
	refcount_init(&c->refs, 100U);
	c->ruid = uid;
	c->euid = uid;
	c->suid = uid;
	c->rgid = gid;
	c->egid = gid;
	c->sgid = gid;
}

static void
init_env(
	struct test_env *env)
{
	struct ord_node *work_node;
	struct inode *work_inode;
	struct path root_p;
	int error;

	userfs_stub_reset_all();
	ord_reset();
	mount_reset();
	error = file_pool_init();
	CHECK(error == 0);
	error = filesystem_register(&ord_fs_type);
	CHECK(error == 0);
	error = userfs_init();
	CHECK(error == 0);

	init_cred_val(&env->root_cred, 0U, 0U);
	init_cred_val(&env->owner_cred, 1000U, 1000U);
	init_cred_val(&env->other_cred, 2000U, 2000U);

	userfs_stub_init_process(&env->root_proc, 1, 1ULL);
	userfs_stub_init_process(&env->owner_proc, 100, 1ULL);
	userfs_stub_init_process(&env->other_proc, 200, 1ULL);
	env->root_proc.cred = &env->root_cred;
	env->owner_proc.cred = &env->owner_cred;
	env->other_proc.cred = &env->other_cred;
	userfs_stub_init_thread(&env->main_thr, &env->owner_proc);
	userfs_stub_bind_thread(&env->main_thr, &env->owner_proc);
	userfs_stub_set_cred(&env->main_thr, &env->owner_cred);

	env->root_m = NULL;
	error = mount_root_create("ordinary", 0, &g_ord, &env->root_m);
	CHECK(error == 0);
	CHECK(env->root_m != NULL);

	work_node = ord_add_node(1U, "work", INODE_DIR, 0777U, 0U, 0U);
	CHECK(work_node != NULL);
	work_inode = NULL;
	error = ord_materialize(env->root_m, work_node, &work_inode);
	CHECK(error == 0);
	path_init(&env->work_dir);
	path_set(&env->work_dir, env->root_m, work_inode);
	inode_release(work_inode);

	path_init(&root_p);
	path_set(&root_p, env->root_m, env->root_m->m_root);
	error = cwdinfo_init(&env->ctx, &root_p);
	CHECK(error == 0);
	path_release(&root_p);

	env->setup_allocs = userfs_stub_live_allocs();
	CHECK(env->setup_allocs <= 1U);
}

static void
set_caller(
	struct process *proc,
	struct ucred *cred)
{
	userfs_stub_bind_thread(&g_env.main_thr, proc);
	userfs_stub_set_cred(&g_env.main_thr, cred);
}

static int
open_path_fd(
	struct process *proc,
	const char *path,
	int flags,
	int fd,
	struct file **file_out)
{
	struct file *file;
	int error;

	file = NULL;
	error = file_openat_cred(&g_env.ctx, cred_current(), path, flags, 0, &file);
	if (error != 0)
		return error;
	CHECK(userfs_stub_bind_fd(proc, fd, file) == 0);
	*file_out = file;
	return 0;
}

static int
open_dir_fd(
	struct process *proc,
	const char *path,
	int fd,
	struct file **file_out)
{
	return open_path_fd(proc, path, O_RDONLY | O_DIRECTORY, fd, file_out);
}

static void
close_fd(
	struct process *proc,
	int fd,
	struct file *file)
{
	userfs_stub_unbind_fd(proc, fd);
	if (file != NULL)
		(void)file_close(file);
}

static void
make_mount_req(
	struct userfs_mount *req,
	int dir_fd,
	uint32_t flags,
	const char *name)
{
	kern_memset(req, 0, sizeof(*req));
	req->version = USERFS_VERSION;
	req->flags = flags;
	req->directory = dir_fd;
	if (name != NULL) {
		kern_strncpy(req->name, name, sizeof(req->name) - 1U);
		req->name[sizeof(req->name) - 1U] = '\0';
	}
}

static int
do_mount_ioctl(
	struct file *devf,
	struct userfs_mount *req)
{
	return userfs_channel_ioctl_test(devf, USERFS_IOC_MOUNT, (uintptr_t)req);
}

static struct file *
open_dev_userfs(void)
{
	struct file *devf;

	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(devf != NULL);
	CHECK(userfs_channel_open_test(devf) == 0);
	return devf;
}

static void
close_dev_userfs(
	struct file *devf)
{
	if (devf != NULL) {
		(void)userfs_channel_close_test(devf);
		userfs_stub_free_file(devf);
	}
}

static struct userfs_connection *
mount_conn_at(
	const char *path)
{
	struct mount *m;
	struct userfs_connection *conn;

	m = mount_find_ref(path);
	if (m == NULL)
		return NULL;
	conn = (struct userfs_connection *)m->m_data;
	mount_release(m);
	return conn;
}

static void *
race_mount_fn(
	void *arg)
{
	struct race_mount_arg *a;
	struct thread thr;
	struct userfs_mount req;

	a = (struct race_mount_arg *)arg;
	userfs_stub_init_thread(&thr, a->proc);
	userfs_stub_bind_thread(&thr, a->proc);
	userfs_stub_set_cred(&thr, a->cred);
	make_mount_req(&req, a->dir_fd, 0U, a->name);
	userfs_stub_barrier_wait(a->barrier);
	a->error = do_mount_ioctl(a->devf, &req);
	return NULL;
}

static void *
race_close_fn(
	void *arg)
{
	struct race_close_arg *a;
	struct thread thr;

	a = (struct race_close_arg *)arg;
	userfs_stub_init_thread(&thr, &g_env.owner_proc);
	userfs_stub_bind_thread(&thr, &g_env.owner_proc);
	userfs_stub_set_cred(&thr, &g_env.owner_cred);
	userfs_stub_barrier_wait(a->barrier);
	(void)userfs_channel_close_test(a->devf);
	return NULL;
}

static void *
call_worker_fn(
	void *arg)
{
	struct call_worker_arg *a;
	struct thread thr;

	a = (struct call_worker_arg *)arg;
	userfs_stub_init_thread(&thr, a->proc);
	userfs_stub_bind_thread(&thr, a->proc);
	userfs_stub_set_cred(&thr, a->cred);
	a->error = userfs_call(a->conn, &a->req, NULL, NULL, &a->res);
	return NULL;
}

static void
test_mount_validation_and_permissions(void)
{
	static const mode_t ok_modes[3] = { 0500U, 0400U, 0000U };
	static const char *const mode_names[3] = { "m0500", "m0400", "m0000" };
	struct ord_node *n_other;
	struct ord_node *n_reg;
	struct ord_node *n_sub;
	struct ord_node *n_long;
	struct ord_node *n_copy;
	struct file *devf;
	struct file *devf2;
	struct file *dirf;
	struct file *regf;
	struct file *subf;
	struct file *longf;
	struct userfs_mount req;
	struct mount *sub_m;
	struct inode *ext_child;
	struct file *ext_child_f;
	unsigned base_mounts;
	unsigned i;
	char seg[64];
	char long_path[320];
	ino_t parent_ino;

	init_env(&g_env);
	base_mounts = mount_count();
	set_caller(&g_env.owner_proc, &g_env.owner_cred);

	n_other = ord_add_node(g_env.work_dir.p_inode->i_ino, "other_owned", INODE_DIR, 0777U, 2000U, 2000U);
	n_reg = ord_add_node(g_env.work_dir.p_inode->i_ino, "regfile", INODE_REG, 0644U, 1000U, 1000U);
	n_sub = ord_add_node(g_env.work_dir.p_inode->i_ino, "ord_sub", INODE_DIR, 0755U, 1000U, 1000U);
	n_copy = ord_add_node(g_env.work_dir.p_inode->i_ino, "copy_mp", INODE_DIR, 0500U, 1000U, 1000U);
	CHECK(n_other != NULL && n_reg != NULL && n_sub != NULL && n_copy != NULL);

	devf = open_dev_userfs();

	/* copyin fault -> EFAULT and no mount created. */
	userfs_stub_fail_copyin(1U, EFAULT);
	make_mount_req(&req, 3, 0U, "cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), EFAULT);
	userfs_stub_clear_copy_controls();
	CHECK_EQ(mount_count(), base_mounts);

	/* version mismatch -> EPROTONOSUPPORT and req.version rewritten to USERFS_VERSION. */
	make_mount_req(&req, 3, 0U, "cloud");
	req.version = 2U;
	CHECK_EQ(do_mount_ioctl(devf, &req), EPROTONOSUPPORT);
	CHECK_EQ(req.version, USERFS_VERSION);

	/* Invalid flags, reserved, reserved2, and mount.name -> EINVAL. */
	make_mount_req(&req, 3, 0x80U, "cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "cloud");
	req.reserved = 1U;
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "cloud");
	req.reserved2[2] = 1U;
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "/dev/cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "bad name");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "bad\x07name");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "bad\x7fname");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);
	make_mount_req(&req, 3, 0U, "");
	CHECK_EQ(do_mount_ioctl(devf, &req), EINVAL);

	/* Bad fd -> EBADF; regular file fd -> ENOTDIR. */
	make_mount_req(&req, 99, 0U, "cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), EBADF);
	CHECK_EQ(open_path_fd(&g_env.owner_proc, "/work/regfile", O_RDONLY, 4, &regf), 0);
	make_mount_req(&req, 4, 0U, "cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), ENOTDIR);
	close_fd(&g_env.owner_proc, 4, regf);

	/* Directory not owned by caller -> EPERM even if mode 0777. */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/other_owned", 3, &dirf), 0);
	make_mount_req(&req, 3, 0U, "cloud");
	CHECK_EQ(do_mount_ioctl(devf, &req), EPERM);
	close_fd(&g_env.owner_proc, 3, dirf);

	/* Modes 0500, 0400 and 0000 owned by caller all mount cleanly; second MOUNT on same channel -> EBUSY. */
	for (i = 0U; i < 3U; i++) {
		struct ord_node *mn;
		char mp[64];

		mn = ord_add_node(g_env.work_dir.p_inode->i_ino, mode_names[i], INODE_DIR, ok_modes[i], 1000U, 1000U);
		CHECK(mn != NULL);
		kern_strcpy(mp, "/work/");
		kern_strcat(mp, mode_names[i]);
		if (ok_modes[i] == 0000U) {
			struct path p;
			struct cwdinfo root_ctx;
			struct file *mf;

			/* Open as root before testing owner mount on 0000 directory. */
			set_caller(&g_env.root_proc, &g_env.root_cred);
			CHECK_EQ(open_dir_fd(&g_env.root_proc, mp, 3, &mf), 0);
			set_caller(&g_env.owner_proc, &g_env.owner_cred);
			CHECK(userfs_stub_bind_fd(&g_env.owner_proc, 3, mf) == 0);
			dirf = mf;
			(void)p;
			(void)root_ctx;
		} else {
			CHECK_EQ(open_dir_fd(&g_env.owner_proc, mp, 3, &dirf), 0);
		}

		devf2 = open_dev_userfs();
		make_mount_req(&req, 3, 0U, mode_names[i]);
		req.features = 0xdeadbeefULL;
		CHECK_EQ(do_mount_ioctl(devf2, &req), 0);
		CHECK(req.features == 0ULL);

		/* Second MOUNT on an already mounted channel -> EBUSY. */
		make_mount_req(&req, 3, 0U, "again");
		CHECK_EQ(do_mount_ioctl(devf2, &req), EBUSY);

		close_fd(&g_env.owner_proc, 3, dirf);
		close_dev_userfs(devf2);
		CHECK_EQ(mount_count(), base_mounts);
	}

	/* Mounting on another mount's root -> EOPNOTSUPP. */
	sub_m = NULL;
	CHECK_EQ(mount_at("ordinary", &g_env.work_dir, "ord_sub", 0, &g_ord, &sub_m), 0);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/ord_sub", 3, &subf), 0);
	make_mount_req(&req, 3, 0U, "on_root");
	CHECK_EQ(do_mount_ioctl(devf, &req), EOPNOTSUPP);
	close_fd(&g_env.owner_proc, 3, subf);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/ord_sub", 0, &g_env.root_cred), 0);
	set_caller(&g_env.owner_proc, &g_env.owner_cred);

	/* Mounting inside a userfs mount (non-root child dir) -> EOPNOTSUPP. */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/copy_mp", 3, &dirf), 0);
	make_mount_req(&req, 3, 0U, "parent_u");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);
	{
		struct mount *um;

		um = mount_find_ref("/work/copy_mp");
		CHECK(um != NULL);
		ext_child = NULL;
		CHECK_EQ(inode_alloc(um, &ext_child), 0);
		ext_child->i_type = INODE_DIR;
		inode_set_number(ext_child, 2U);
		ext_child->i_mode = S_IFDIR | 0700U;
		ext_child->i_uid = 1000U;
		ext_child->i_gid = 1000U;
		ext_child_f = userfs_stub_alloc_file(O_RDONLY);
		CHECK(ext_child_f != NULL);
		path_set(&ext_child_f->f_path, um, ext_child);
		ext_child_f->f_inode = ext_child;
		inode_release(ext_child);
		mount_release(um);
		CHECK(userfs_stub_bind_fd(&g_env.owner_proc, 5, ext_child_f) == 0);

		devf2 = open_dev_userfs();
		make_mount_req(&req, 5, 0U, "nested");
		CHECK_EQ(do_mount_ioctl(devf2, &req), EOPNOTSUPP);
		close_fd(&g_env.owner_proc, 5, ext_child_f);
		close_dev_userfs(devf2);
	}
	close_dev_userfs(devf);
	CHECK_EQ(mount_count(), base_mounts);

	/* Path >= 256 bytes -> ENAMETOOLONG. */
	parent_ino = g_env.work_dir.p_inode->i_ino;
	kern_strcpy(long_path, "/work");
	for (i = 0U; i < 6U; i++) {
		unsigned j;

		for (j = 0U; j < 44U; j++)
			seg[j] = (char)('a' + (int)i);
		seg[44] = '\0';
		n_long = ord_add_node(parent_ino, seg, INODE_DIR, 0755U, 1000U, 1000U);
		CHECK(n_long != NULL);
		parent_ino = n_long->ino;
		kern_strcat(long_path, "/");
		kern_strcat(long_path, seg);
	}
	CHECK(kern_strlen(long_path) >= KERN_MOUNT_PATH_MAX);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, long_path, 3, &longf), 0);
	devf = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "too_long");
	CHECK_EQ(do_mount_ioctl(devf, &req), ENAMETOOLONG);
	close_fd(&g_env.owner_proc, 3, longf);
	close_dev_userfs(devf);

	/* copyout failure on new mount -> EFAULT, mount removed, channel reset and reusable. */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/copy_mp", 3, &dirf), 0);
	devf = open_dev_userfs();
	userfs_stub_fail_copyout(1U, EFAULT);
	make_mount_req(&req, 3, 0U, "copy_fail");
	CHECK_EQ(do_mount_ioctl(devf, &req), EFAULT);
	userfs_stub_clear_copy_controls();
	CHECK_EQ(mount_count(), base_mounts);

	/* Channel was rolled back cleanly so a valid MOUNT on the same channel succeeds. */
	make_mount_req(&req, 3, 0U, "copy_ok");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	CHECK_EQ(mount_count(), base_mounts + 1U);
	close_fd(&g_env.owner_proc, 3, dirf);
	close_dev_userfs(devf);
	CHECK_EQ(mount_count(), base_mounts);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

static void
test_space_statvfs_and_root_access(void)
{
	struct ord_node *n_mp;
	struct file *devf;
	struct file *dirf;
	struct file *openf;
	struct userfs_mount req;
	struct userfs_space sp;
	struct mount *um;
	struct statvfs sv;
	struct stat st;
	struct path found;
	int error;

	init_env(&g_env);
	set_caller(&g_env.owner_proc, &g_env.owner_cred);

	n_mp = ord_add_node(g_env.work_dir.p_inode->i_ino, "mp", INODE_DIR, 0500U, 1000U, 1000U);
	CHECK(n_mp != NULL);

	devf = open_dev_userfs();

	/* SPACE before mount -> ENXIO. */
	kern_memset(&sp, 0, sizeof(sp));
	sp.block_size = 4096ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), ENXIO);

	/* Mount and verify default statvfs before SPACE: f_bsize == f_frsize == USERFS_UNIT, zero counts. */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/mp", 3, &dirf), 0);
	make_mount_req(&req, 3, USERFS_MOUNT_NOEXEC, "cloud-a");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);

	um = mount_find_ref("/work/mp");
	CHECK(um != NULL);
	kern_memset(&sv, 0, sizeof(sv));
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	CHECK(sv.f_bsize == USERFS_UNIT);
	CHECK(sv.f_frsize == USERFS_UNIT);
	CHECK(sv.f_blocks == 0U);
	CHECK(sv.f_bfree == 0U);
	CHECK(sv.f_bavail == 0U);
	CHECK(sv.f_files == 0U);
	CHECK(sv.f_ffree == 0U);
	CHECK(sv.f_favail == 0U);
	CHECK((sv.f_flag & ST_LOCAL) == 0U);
	CHECK((sv.f_flag & ST_NOSUID) != 0U);
	CHECK((sv.f_flag & ST_NOEXEC) != 0U);

	/* SPACE validation errors: copyin fault -> EFAULT; out-of-range -> EINVAL. */
	userfs_stub_fail_copyin(1U, EFAULT);
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EFAULT);
	userfs_stub_clear_copy_controls();

	sp.block_size = 0ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.block_size = 256ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.block_size = 3000ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.block_size = 2097152ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.block_size = 4096ULL;
	sp.blocks = ((uint64_t)INT64_MAX / 4096ULL) + 1ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.blocks = 100ULL;
	sp.blocks_free = 101ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);
	sp.blocks_free = 40ULL;
	sp.nodes = 50ULL;
	sp.nodes_free = 51ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), EINVAL);

	/* Valid SPACE updates statvfs. */
	sp.nodes_free = 25ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	CHECK(sv.f_bsize == 4096U);
	CHECK(sv.f_frsize == 4096U);
	CHECK(sv.f_blocks == 100U);
	CHECK(sv.f_bfree == 40U);
	CHECK(sv.f_bavail == 40U);
	CHECK(sv.f_files == 50U);
	CHECK(sv.f_ffree == 25U);
	CHECK(sv.f_favail == 25U);

	/* Root stat and statvfs succeed for owner, other user, and superuser while LIVE. */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(st.st_ino, USERFS_ROOT_NODE);
	CHECK_EQ(st.st_uid, 1000U);
	CHECK((st.st_mode & 07777U) == 0700U);
	CHECK_EQ(mount_statvfs(um, &sv), 0);

	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	CHECK_EQ(vfs_access(um->m_root, &g_env.other_cred, R_OK), EACCES);
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.other_cred, "/work/mp", O_RDONLY | O_DIRECTORY, 0, &openf), EACCES);
	path_init(&found);
	CHECK_EQ(namei_path_at(&g_env.ctx, "/work/mp/sub", &found), EACCES);

	/* Superuser cannot enter or open the user's mount either (EACCES), yet root stat & statvfs succeed. */
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	CHECK_EQ(vfs_access(um->m_root, &g_env.root_cred, X_OK), EACCES);
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.root_cred, "/work/mp", O_RDONLY | O_DIRECTORY, 0, &openf), EACCES);
	CHECK_EQ(namei_path_at(&g_env.ctx, "/work/mp/sub", &found), EACCES);

	/* Owner can open(O_DIRECTORY) on root even after daemon is GONE; name ops return EOPNOTSUPP. */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	openf = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp", O_RDONLY | O_DIRECTORY, 0, &openf), 0);
	close_dev_userfs(devf);

	/* Now daemon is GONE (mount kept alive by openf): stat, statvfs and owner O_DIRECTORY still succeed. */
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(inode_getattr(um->m_root, &st), 0);
	CHECK_EQ(mount_statvfs(um, &sv), 0);

	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	{
		struct file *openf2;
		struct dirent de;
		int eof;

		openf2 = NULL;
		CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/mp", O_RDONLY | O_DIRECTORY, 0, &openf2), 0);
		/* The list is asked of the daemon, which may not wait for itself. */
		CHECK_EQ(file_readdir(openf2, &de, &eof), EDEADLK);
		(void)file_close(openf2);
	}
	/* A name is asked of the daemon, which this process is: it may not wait for itself. */
	error = namei_path_at(&g_env.ctx, "/work/mp/child", &found);
	CHECK_EQ(error, EDEADLK);

	mount_release(um);
	(void)file_close(openf);
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/mp", 0, &g_env.root_cred), 0);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

static void
test_limits_and_gone_reaping(void)
{
	struct file *devfs[USERFS_CAP + 1U];
	struct file *hold_f;
	struct file *dirf;
	struct userfs_mount req;
	unsigned base_mounts;
	unsigned i;
	char name[32];
	char path[64];

	init_env(&g_env);
	base_mounts = mount_count();
	set_caller(&g_env.owner_proc, &g_env.owner_cred);

	/* Creates USERFS_CAP + 2 mount point directories owned by owner (1000). */
	for (i = 0U; i < USERFS_CAP + 2U; i++) {
		name[0] = 'l';
		name[1] = (char)('a' + (int)i);
		name[2] = '\0';
		CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, name, INODE_DIR, 0500U, 1000U, 1000U) != NULL);
	}

	/* Non-root user mounts 12 userfs filesystems; 13th hits EDQUOT. */
	for (i = 0U; i < USERFS_USER_CAP; i++) {
		kern_strcpy(path, "/work/l");
		path[7] = (char)('a' + (int)i);
		path[8] = '\0';
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, path, 3, &dirf), 0);
		devfs[i] = open_dev_userfs();
		make_mount_req(&req, 3, 0U, "lim");
		CHECK_EQ(do_mount_ioctl(devfs[i], &req), 0);
		close_fd(&g_env.owner_proc, 3, dirf);
	}
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/lm", 3, &dirf), 0);
	devfs[USERFS_USER_CAP] = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "thirteenth");
	CHECK_EQ(do_mount_ioctl(devfs[USERFS_USER_CAP], &req), EDQUOT);
	close_fd(&g_env.owner_proc, 3, dirf);
	close_dev_userfs(devfs[USERFS_USER_CAP]);

	/* Close devfs[0] while open(O_DIRECTORY) holds it -> stays GONE; then drop hold_f and let next MOUNT reap it cleanly without lock trap. */
	hold_f = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/la", O_RDONLY | O_DIRECTORY, 0, &hold_f), 0);
	close_dev_userfs(devfs[0]);
	devfs[0] = NULL;
	CHECK_EQ(mount_count(), base_mounts + USERFS_USER_CAP);
	(void)file_close(hold_f);

	/* Now /work/la is idle and GONE: mounting /work/lm reaps /work/la first and succeeds (0). */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/lm", 3, &dirf), 0);
	devfs[USERFS_USER_CAP] = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "reaped_ok");
	CHECK_EQ(do_mount_ioctl(devfs[USERFS_USER_CAP], &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);
	CHECK_EQ(mount_count(), base_mounts + USERFS_USER_CAP);

	/* Root is not counted for per-user EDQUOT and fills up to USERFS_CAP, then hits ENOSPC. */
	set_caller(&g_env.root_proc, &g_env.root_cred);
	for (i = USERFS_USER_CAP; i < USERFS_CAP; i++) {
		kern_strcpy(path, "/work/l");
		path[7] = (char)('a' + (int)(i + 1U));
		path[8] = '\0';
		CHECK_EQ(open_dir_fd(&g_env.root_proc, path, 3, &dirf), 0);
		devfs[i + 1U] = open_dev_userfs();
		make_mount_req(&req, 3, 0U, "root_cap");
		CHECK_EQ(do_mount_ioctl(devfs[i + 1U], &req), 0);
		close_fd(&g_env.root_proc, 3, dirf);
	}
	CHECK_EQ(mount_count(), base_mounts + USERFS_CAP);

	CHECK_EQ(open_dir_fd(&g_env.root_proc, "/work/la", 3, &dirf), 0);
	{
		struct file *extra_devf;

		extra_devf = open_dev_userfs();
		make_mount_req(&req, 3, 0U, "over_cap");
		CHECK_EQ(do_mount_ioctl(extra_devf, &req), ENOSPC);
		close_fd(&g_env.root_proc, 3, dirf);
		close_dev_userfs(extra_devf);
	}

	/* Clean up all channels. */
	for (i = 1U; i <= USERFS_CAP; i++)
		close_dev_userfs(devfs[i]);
	CHECK_EQ(mount_count(), base_mounts);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

static void
test_unmount_notices_and_force(void)
{
	struct file *devf;
	struct file *dirf;
	struct file *hold_f;
	struct userfs_mount req;
	struct userfs_connection *conn;
	struct userfs_notice notice;
	struct userfs_buffer ubuf;
	unsigned char msg[USERFS_MESSAGE_MAX];
	const struct userfs_request *wire;
	struct call_worker_arg carg;
	void *thr;
	short rev;
	unsigned base_mounts;

	init_env(&g_env);
	base_mounts = mount_count();
	CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, "um_mp", INODE_DIR, 0500U, 1000U, 1000U) != NULL);
	CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, "um_plain", INODE_DIR, 0755U, 1000U, 1000U) != NULL);
	CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, "um_reg", INODE_REG, 0644U, 0U, 0U) != NULL);

	/* Mount as owner (1000). */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/um_mp", 3, &dirf), 0);
	devf = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "um_src");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);
	conn = mount_conn_at("/work/um_mp");
	CHECK(conn != NULL);

	/* Non-owner (2000) cannot unmount user's mount, ordinary mount, non-mount dir, or missing path -> all EPERM. */
	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_mp", 0, &g_env.other_cred), EPERM);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/", 0, &g_env.other_cred), EPERM);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_plain", 0, &g_env.other_cred), EPERM);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/does_not_exist", 0, &g_env.other_cred), EPERM);

	/* Owner cannot unmount ordinary mount, non-mount dir, or missing path -> EPERM. */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/", 0, &g_env.owner_cred), EPERM);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_plain", 0, &g_env.owner_cred), EPERM);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/missing", 0, &g_env.owner_cred), EPERM);

	/* Queue a RELEASE notice before normal unmount, then unmount as owner and drain via RECEIVE. */
	kern_memset(&notice, 0, sizeof(notice));
	notice.message.size = (uint32_t)sizeof(struct userfs_request);
	notice.message.kind = USERFS_RELEASE;
	notice.message.node = 77ULL;
	notice.message.content = 88ULL;
	userfs_connection_ref(conn);
	userfs_post(conn, &notice.event);

	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_mp", 0, &g_env.owner_cred), 0);
	CHECK_EQ(mount_count(), base_mounts);

	rev = 0;
	CHECK_EQ(userfs_channel_poll_test(devf, POLLIN, &rev), 0);
	CHECK_EQ(rev, POLLIN | POLLHUP);

	ubuf.address = (uint64_t)(uintptr_t)msg;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf), 0);
	wire = (const struct userfs_request *)msg;
	CHECK_EQ(wire->kind, USERFS_RELEASE);
	CHECK_EQ(wire->node, 77ULL);

	rev = 0;
	CHECK_EQ(userfs_channel_poll_test(devf, POLLIN, &rev), 0);
	CHECK_EQ(rev, POLLHUP);
	ubuf.address = (uint64_t)(uintptr_t)msg;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf), ENODEV);
	userfs_connection_release(conn);
	close_dev_userfs(devf);

	/* Superuser unmounts owner's userfs mount with trailing '/' (must not be blocked by userfs_access). */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/um_mp", 3, &dirf), 0);
	devf = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "um_slash");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);

	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_reg/", 0, &g_env.root_cred), ENOTDIR);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_mp///", 0, &g_env.root_cred), 0);
	CHECK_EQ(mount_count(), base_mounts);
	close_dev_userfs(devf);

	/* MNT_FORCE on busy mount calls stop (userfs_connection_gone) -> requests fail with EIO. */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/um_mp", 3, &dirf), 0);
	devf = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "um_force");
	CHECK_EQ(do_mount_ioctl(devf, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);
	conn = mount_conn_at("/work/um_mp");
	CHECK(conn != NULL);
	userfs_connection_ref(conn);

	hold_f = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/um_mp", O_RDONLY | O_DIRECTORY, 0, &hold_f), 0);
	kern_memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &g_env.other_proc;
	carg.cred = &g_env.other_cred;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 42ULL;
	thr = NULL;
	CHECK_EQ(userfs_stub_thread_create(&thr, call_worker_fn, &carg), 0);

	/* Waits until the request is queued before forcing unmount. */
	{
		unsigned tries;

		for (tries = 0U; tries < 500U; tries++) {
			unsigned long irq = spin_lock_irqsave(&conn->lock);
			unsigned out = conn->queue.outstanding;
			spin_unlock_irqrestore(&conn->lock, irq);
			if (out > 0U)
				break;
			sched_sleep(1ULL);
		}
	}

	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_mp/", MNT_FORCE, &g_env.root_cred), EBUSY);
	userfs_stub_thread_join(thr);
	CHECK_EQ(carg.error, EIO);

	/* Subsequent userfs_call after force also returns EIO immediately. */
	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK_EQ(userfs_call(conn, &carg.req, NULL, NULL, &carg.res), EIO);

	(void)file_close(hold_f);
	userfs_connection_release(conn);
	close_dev_userfs(devf);

	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/um_mp", MNT_FORCE, &g_env.root_cred), 0);
	CHECK_EQ(mount_count(), base_mounts);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

static void
test_takeover_and_races(void)
{
	struct file *devf1;
	struct file *devf2;
	struct file *dirf;
	struct file *hold_f;
	struct userfs_mount req;
	struct userfs_space sp;
	struct userfs_buffer ubuf;
	struct userfs_fill ufill;
	struct userfs_reply rep;
	struct userfs_connection *conn;
	struct kern_mount_info infos[MOUNT_MAX];
	struct statvfs sv;
	struct mount *um;
	struct call_worker_arg carg;
	unsigned char msg[USERFS_MESSAGE_MAX];
	const struct userfs_request *wire;
	uint64_t seq_before;
	unsigned count;
	unsigned i;
	unsigned found;
	unsigned base_mounts;
	void *thr;
	short rev;

	init_env(&g_env);
	base_mounts = mount_count();
	CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, "tk_mp", INODE_DIR, 0500U, 1000U, 1000U) != NULL);

	/* Initial mount by owner (1000). */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/tk_mp", 3, &dirf), 0);
	devf1 = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "v1-label");
	CHECK_EQ(do_mount_ioctl(devf1, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);

	conn = mount_conn_at("/work/tk_mp");
	CHECK(conn != NULL);
	userfs_connection_ref(conn);

	/* Set SPACE on v1. */
	kern_memset(&sp, 0, sizeof(sp));
	sp.block_size = 8192ULL;
	sp.blocks = 200ULL;
	sp.blocks_free = 100ULL;
	CHECK_EQ(userfs_channel_ioctl_test(devf1, USERFS_IOC_SPACE, (uintptr_t)&sp), 0);

	/* Open a root dir handle so we can keep the mount alive for takeover. */
	hold_f = NULL;
	CHECK_EQ(file_openat_cred(&g_env.ctx, &g_env.owner_cred, "/work/tk_mp", O_RDONLY | O_DIRECTORY, 0, &hold_f), 0);

	/* Takeover while LIVE -> EBUSY. */
	CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/tk_mp", 3, &dirf), 0);
	devf2 = open_dev_userfs();
	make_mount_req(&req, 3, 0U, "v2-label");
	CHECK_EQ(do_mount_ioctl(devf2, &req), EBUSY);

	/* Force unmount leaves mount in GONE while devf1 stays open! */
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/tk_mp", MNT_FORCE, &g_env.root_cred), EBUSY);

	/* Different euid (including root!) attempting takeover -> EPERM. */
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK(userfs_stub_bind_fd(&g_env.root_proc, 3, dirf) == 0);
	make_mount_req(&req, 3, 0U, "root-tk");
	CHECK_EQ(do_mount_ioctl(devf2, &req), EPERM);
	userfs_stub_unbind_fd(&g_env.root_proc, 3);

	set_caller(&g_env.other_proc, &g_env.other_cred);
	CHECK(userfs_stub_bind_fd(&g_env.other_proc, 3, dirf) == 0);
	make_mount_req(&req, 3, 0U, "other-tk");
	CHECK_EQ(do_mount_ioctl(devf2, &req), EPERM);
	userfs_stub_unbind_fd(&g_env.other_proc, 3);

	/* Nonzero conn->contents -> EBUSY. */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	{
		unsigned long irq = spin_lock_irqsave(&conn->lock);
		conn->contents = 1U;
		seq_before = conn->change_sequence;
		spin_unlock_irqrestore(&conn->lock, irq);
	}
	make_mount_req(&req, 3, 0U, "v2-label");
	CHECK_EQ(do_mount_ioctl(devf2, &req), EBUSY);
	{
		unsigned long irq = spin_lock_irqsave(&conn->lock);
		conn->contents = 0U;
		spin_unlock_irqrestore(&conn->lock, irq);
	}

	/* copyout fault during takeover -> EFAULT, reverted to GONE, channel reset, retry succeeds. */
	userfs_stub_fail_copyout(1U, EFAULT);
	make_mount_req(&req, 3, USERFS_MOUNT_READONLY | USERFS_MOUNT_NOEXEC, "v2-fail");
	CHECK_EQ(do_mount_ioctl(devf2, &req), EFAULT);
	userfs_stub_clear_copy_controls();
	{
		unsigned long irq = spin_lock_irqsave(&conn->lock);
		CHECK_EQ(conn->state, USERFS_CONNECTION_GONE);
		spin_unlock_irqrestore(&conn->lock, irq);
	}

	/* Successful takeover with updated flags and label. */
	make_mount_req(&req, 3, USERFS_MOUNT_READONLY | USERFS_MOUNT_NOEXEC, "v2-label");
	CHECK_EQ(do_mount_ioctl(devf2, &req), 0);
	close_fd(&g_env.owner_proc, 3, dirf);

	/* Verify change_sequence advanced, space reset, m_flags and m_label updated. */
	{
		unsigned long irq = spin_lock_irqsave(&conn->lock);
		CHECK(conn->change_sequence > seq_before);
		spin_unlock_irqrestore(&conn->lock, irq);
	}

	um = mount_find_ref("/work/tk_mp");
	CHECK(um != NULL);
	CHECK_EQ(mount_statvfs(um, &sv), 0);
	CHECK(sv.f_bsize == USERFS_UNIT);
	CHECK(sv.f_frsize == USERFS_UNIT);
	CHECK(sv.f_blocks == 0U);
	mount_release(um);

	count = 0U;
	CHECK_EQ(mount_info_snapshot(infos, MOUNT_MAX, &count), 0);
	found = 0U;
	for (i = 0U; i < count; i++) {
		if (kern_strcmp(infos[i].target, "/work/tk_mp") == 0) {
			found++;
			CHECK(kern_strcmp(infos[i].source, "v2-label") == 0);
			CHECK((infos[i].flags & MOUNT_READ_ONLY) != 0U);
			CHECK((infos[i].flags & MOUNT_NOEXEC) != 0U);
			CHECK((infos[i].flags & MOUNT_NOSUID) != 0U);
		}
	}
	CHECK_EQ(found, 1U);

	/* Old channel devf1 sees ENODEV on RECEIVE/REPLY/FILL/SPACE and POLLHUP on poll. */
	rev = 0;
	CHECK_EQ(userfs_channel_poll_test(devf1, POLLIN, &rev), 0);
	CHECK_EQ(rev, POLLHUP);
	ubuf.address = (uint64_t)(uintptr_t)msg;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	CHECK_EQ(userfs_channel_ioctl_test(devf1, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf), ENODEV);
	kern_memset(&rep, 0, sizeof(rep));
	rep.size = (uint32_t)sizeof(rep);
	rep.id = 1ULL;
	rep.descriptor = -1;
	ubuf.address = (uint64_t)(uintptr_t)&rep;
	ubuf.length = (uint32_t)sizeof(rep);
	CHECK_EQ(userfs_channel_ioctl_test(devf1, USERFS_IOC_REPLY, (uintptr_t)&ubuf), ENODEV);
	kern_memset(&ufill, 0, sizeof(ufill));
	CHECK_EQ(userfs_channel_ioctl_test(devf1, USERFS_IOC_FILL, (uintptr_t)&ufill), ENODEV);
	CHECK_EQ(userfs_channel_ioctl_test(devf1, USERFS_IOC_SPACE, (uintptr_t)&sp), ENODEV);

	/* Closing superseded devf1 does NOT unmount or break new daemon devf2! */
	close_dev_userfs(devf1);
	devf1 = NULL;
	CHECK_EQ(mount_count(), base_mounts + 1U);

	/* New daemon self-wait returns EDEADLK; other caller reaches new daemon devf2! */
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	kern_memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 55ULL;
	CHECK_EQ(userfs_call(conn, &carg.req, NULL, NULL, &carg.res), EDEADLK);

	carg.proc = &g_env.other_proc;
	carg.cred = &g_env.other_cred;
	thr = NULL;
	CHECK_EQ(userfs_stub_thread_create(&thr, call_worker_fn, &carg), 0);

	ubuf.address = (uint64_t)(uintptr_t)msg;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	CHECK_EQ(userfs_channel_ioctl_test(devf2, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf), 0);
	wire = (const struct userfs_request *)msg;
	CHECK_EQ(wire->node, 55ULL);
	kern_memset(&rep, 0, sizeof(rep));
	rep.size = (uint32_t)sizeof(rep);
	rep.id = wire->id;
	rep.descriptor = -1;
	rep.attr.node = 55ULL;
	rep.attr.mode = S_IFREG | 0644U;
	rep.attr.nlink = 1U;
	ubuf.address = (uint64_t)(uintptr_t)&rep;
	ubuf.length = (uint32_t)sizeof(rep);
	CHECK_EQ(userfs_channel_ioctl_test(devf2, USERFS_IOC_REPLY, (uintptr_t)&ubuf), 0);
	userfs_stub_thread_join(thr);
	CHECK_EQ(carg.error, 0);
	CHECK_EQ(carg.res.attr.node, 55ULL);

	/* Race 1: 2 daemons simultaneously attempting takeover on the same GONE mount -> 1 succeeds, 1 EBUSY. */
	set_caller(&g_env.root_proc, &g_env.root_cred);
	CHECK_EQ(unmount_context_flags(&g_env.ctx, "/work/tk_mp", MNT_FORCE, &g_env.root_cred), EBUSY);
	close_dev_userfs(devf2);

	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	for (i = 0U; i < 10U; i++) {
		struct race_mount_arg rargs[2];
		void *rth[2];
		void *bar;
		struct file *df1;
		struct file *df2;
		struct process p2;
		unsigned ok;

		userfs_stub_init_process(&p2, (pid_t)(300U + i), 1ULL);
		p2.cred = &g_env.owner_cred;
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/tk_mp", 3, &dirf), 0);
		CHECK(userfs_stub_bind_fd(&p2, 3, dirf) == 0);
		df1 = open_dev_userfs();
		df2 = open_dev_userfs();
		userfs_stub_barrier_init(&bar, 2U);

		kern_memset(rargs, 0, sizeof(rargs));
		rargs[0].env = &g_env;
		rargs[0].devf = df1;
		rargs[0].dir_fd = 3;
		rargs[0].proc = &g_env.owner_proc;
		rargs[0].cred = &g_env.owner_cred;
		rargs[0].barrier = bar;
		rargs[0].name = "race-a";
		rargs[1].env = &g_env;
		rargs[1].devf = df2;
		rargs[1].dir_fd = 3;
		rargs[1].proc = &p2;
		rargs[1].cred = &g_env.owner_cred;
		rargs[1].barrier = bar;
		rargs[1].name = "race-b";

		CHECK_EQ(userfs_stub_thread_create(&rth[0], race_mount_fn, &rargs[0]), 0);
		CHECK_EQ(userfs_stub_thread_create(&rth[1], race_mount_fn, &rargs[1]), 0);
		userfs_stub_thread_join(rth[0]);
		userfs_stub_thread_join(rth[1]);
		userfs_stub_barrier_destroy(bar);
		userfs_stub_unbind_fd(&p2, 3);
		close_fd(&g_env.owner_proc, 3, dirf);

		ok = 0U;
		if (rargs[0].error == 0)
			ok++;
		else
			CHECK_EQ(rargs[0].error, EBUSY);
		if (rargs[1].error == 0)
			ok++;
		else
			CHECK_EQ(rargs[1].error, EBUSY);
		CHECK_EQ(ok, 1U);

		close_dev_userfs(df1);
		close_dev_userfs(df2);
	}

	/* Race 2: old channel close racing takeover with dir_fd dropped right away (kills close-before-lock bug). */
	for (i = 0U; i < 40U; i++) {
		struct race_mount_arg rm;
		struct race_close_arg rc;
		void *th_m;
		void *th_c;
		void *bar;
		struct file *df_old;
		struct file *df_new;
		struct process p2;

		/* Mount onto df_old and make a dirf to take over. */
		set_caller(&g_env.owner_proc, &g_env.owner_cred);
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/tk_mp", 3, &dirf), 0);
		df_old = open_dev_userfs();
		make_mount_req(&req, 3, 0U, "old");
		if (i == 0U) {
			/* First round: /work/tk_mp is already mounted in GONE from Race 1; take over. */
			CHECK_EQ(do_mount_ioctl(df_old, &req), 0);
			/* Release the persistent hold_f so unmount_owned CAN unmount if close wins or races! */
			if (hold_f != NULL) {
				(void)file_close(hold_f);
				hold_f = NULL;
			}
		} else {
			/* Re-mount or take over depending on whether previous round unmounted. */
			int r = do_mount_ioctl(df_old, &req);
			CHECK(r == 0);
		}
		close_fd(&g_env.owner_proc, 3, dirf);

		/* Prepare df_new + dir_fd for takeover race against closing df_old. */
		userfs_stub_init_process(&p2, (pid_t)(400U + i), 1ULL);
		p2.cred = &g_env.owner_cred;
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/tk_mp", 4, &dirf), 0);
		CHECK(userfs_stub_bind_fd(&p2, 4, dirf) == 0);
		df_new = open_dev_userfs();

		/* Close dirf from owner_proc table AFTER mount succeeds? Wait: p2 holds fd 4; drop dirf's extra ref? */
		/* Actually userfs_mount_request calls filedesc_get_ref then closes its ref; once we close dirf, m_refs drops to idle! */
		userfs_stub_barrier_init(&bar, 2U);
		kern_memset(&rm, 0, sizeof(rm));
		rm.env = &g_env;
		rm.devf = df_new;
		rm.dir_fd = 4;
		rm.proc = &p2;
		rm.cred = &g_env.owner_cred;
		rm.barrier = bar;
		rm.name = "new";

		kern_memset(&rc, 0, sizeof(rc));
		rc.devf = df_old;
		rc.barrier = bar;

		CHECK_EQ(userfs_stub_thread_create(&th_m, race_mount_fn, &rm), 0);
		CHECK_EQ(userfs_stub_thread_create(&th_c, race_close_fn, &rc), 0);
		userfs_stub_thread_join(th_m);
		userfs_stub_thread_join(th_c);
		userfs_stub_barrier_destroy(bar);

		userfs_stub_unbind_fd(&p2, 4);
		close_fd(&g_env.owner_proc, 4, dirf);
		userfs_stub_free_file(df_old);

		/* If df_new takeover succeeded (0), the mount MUST still be mounted and LIVE! */
		if (rm.error == 0) {
			CHECK_EQ(mount_count(), base_mounts + 1U);
			CHECK_EQ(userfs_channel_ioctl_test(df_new, USERFS_IOC_SPACE, (uintptr_t)&sp), 0);
		} else {
			CHECK(rm.error == EBUSY);
		}
		close_dev_userfs(df_new);
		if (mount_count() != base_mounts) {
			set_caller(&g_env.root_proc, &g_env.root_cred);
			(void)unmount_context_flags(&g_env.ctx, "/work/tk_mp", MNT_FORCE, &g_env.root_cred);
		}
	}

	userfs_connection_release(conn);
	CHECK_EQ(mount_count(), base_mounts);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

static void
test_oom_and_100_cycles(void)
{
	struct file *devf;
	struct file *dirf;
	struct userfs_mount req;
	struct userfs_space sp;
	struct mount *um;
	struct statvfs sv;
	unsigned base_mounts;
	unsigned fail_at;
	unsigned i;
	int err;

	init_env(&g_env);
	base_mounts = mount_count();
	set_caller(&g_env.owner_proc, &g_env.owner_cred);
	CHECK(ord_add_node(g_env.work_dir.p_inode->i_ino, "cyc_mp", INODE_DIR, 0500U, 1000U, 1000U) != NULL);

	/* Sequential OOM sweep across every kern_malloc/kern_calloc during mount. */
	for (fail_at = 1U; fail_at <= 16U; fail_at++) {
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/cyc_mp", 3, &dirf), 0);
		devf = open_dev_userfs();
		userfs_stub_fail_alloc_on(fail_at);
		make_mount_req(&req, 3, 0U, "oom");
		err = do_mount_ioctl(devf, &req);
		userfs_stub_fail_alloc_on(0U);
		close_fd(&g_env.owner_proc, 3, dirf);
		close_dev_userfs(devf);
		CHECK_EQ(mount_count(), base_mounts);
		CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
		if (err == 0)
			break;
		CHECK_EQ(err, ENOMEM);
	}
	CHECK(fail_at > 1U && fail_at <= 16U);

	/* 100 mount + SPACE + statvfs + daemon close cycles leave zero leaked mounts, refs, or allocs. */
	for (i = 0U; i < 100U; i++) {
		CHECK_EQ(open_dir_fd(&g_env.owner_proc, "/work/cyc_mp", 3, &dirf), 0);
		devf = open_dev_userfs();
		make_mount_req(&req, 3, 0U, "cyc");
		CHECK_EQ(do_mount_ioctl(devf, &req), 0);
		close_fd(&g_env.owner_proc, 3, dirf);

		kern_memset(&sp, 0, sizeof(sp));
		sp.block_size = 4096ULL;
		sp.blocks = 10ULL;
		sp.blocks_free = 5ULL;
		CHECK_EQ(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&sp), 0);

		um = mount_find_ref("/work/cyc_mp");
		CHECK(um != NULL);
		CHECK_EQ(mount_statvfs(um, &sv), 0);
		CHECK(sv.f_blocks == 10U);
		mount_release(um);

		close_dev_userfs(devf);
	}

	CHECK_EQ(mount_count(), base_mounts);
	CHECK_EQ(userfs_stub_live_allocs(), g_env.setup_allocs);
}

int
main(void)
{
	char *pb[8];
	unsigned i;

	/* Pre-warms path_buffer_cache so its static pool does not skew live-alloc checks. */
	for (i = 0U; i < 8U; i++)
		pb[i] = kern_path_buffer_get();
	for (i = 0U; i < 8U; i++)
		kern_path_buffer_put(pb[i]);

	test_checks = 0U;
	test_failures = 0U;

	test_mount_validation_and_permissions();
	test_space_statvfs_and_root_access();
	test_limits_and_gone_reaping();
	test_unmount_notices_and_force();
	test_takeover_and_races();
	test_oom_and_100_cycles();

	userfs_stub_printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		userfs_stub_printf("userfs-mount-host-test: FAIL\n");
		return 1;
	}
	userfs_stub_printf("userfs-mount-host-test: PASS\n");
	return 0;
}
