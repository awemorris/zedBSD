/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the mounts of /tmp, /run, /dev and /dev/shm at boot on the host, and
 * checks who may write in the root of each.
 *
 * The step of kern_vfs_init() (src/kern/vfs/vfs.c), the tmpfs mount
 * (src/kern/tmpfs/tmpfs.c) and inode_setattr() (src/kern/vfs/inode.c) are cut
 * out of the kernel by tests/runtime-mount-mode-host-test.sh and compiled as
 * they are.  The mount tree, the locks, the clock and the quotas are stubs.
 *
 * It checks that
 *  - /tmp and /dev/shm are for everyone, with the sticky bit (01777);
 *  - /run is a directory of root's that only root may write (0755);
 *  - a tmpfs mounted later is 01777, whatever data the mount call carries;
 *  - no root's time of change is altered with its mode;
 *  - a mount of /run that fails ends the step with the error;
 *  - a mode of /run that cannot be set leaves it 01777, is an error in the
 *    log, and does not end the step.
 *
 * The last line is "runtime-mount-mode-host-test: PASS".
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/clock.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namei.h"
#include "kern/pmem.h"
#include "kern/tmpfs.h"
#include "kern/vfs.h"
#include "tmpfs-dir.h"
#include "tmpfs-pages.h"
#include <kern/kcrt.h>
#include <uapi/errno.h>

/* The most mounts the step makes. */
#define MOUNTS_MAX 8U

/* When a new root was last changed, which setting its mode must not alter. */
#define MADE_TIME 7

/* One mount the step asked for: where it is and what came of it. */
struct made_mount {
	char type[16];
	char name[16];
	struct mount mount;
};

/* The mounts made since the last reset, in their order. */
static struct made_mount made[MOUNTS_MAX];
static unsigned made_count;

/* The mount and the attribute change to refuse; NULL and 0 refuse nothing. */
static const char *refused_mount;
static int refused_setattr;

/* The kernel's boot directories, which the step reads and the stubs ignore. */
struct cwdinfo kern_cwdinfo;

/* What the step logged. */
static char logged[1024];

/* How many checks did not hold. */
static int failures;

#include "tmpfs-types.inc"

static const struct inode_ops tmpfs_inode_ops;
static const struct file_ops tmpfs_directory_ops;

static int tmpfs_slabs_ensure(void) { return 0; }
static size_t tmpfs_nodes_limit(void) { return 1024U; }
static uint64_t tmpfs_default_bytes(void) { return 1024U * 1024U; }
static int charge_shared_node(void) { return 0; }
static void uncharge_shared_node(void) { }

void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *memory) { free(memory); }

int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

int mutex_owned(struct mutex *mutex) { (void)mutex; return 0; }
void mutex_unlock(struct mutex *mutex) { (void)mutex; }
void inode_set_number(struct inode *inode, ino_t number) { inode->i_ino = number; }

/* Gives a tmpfs file's object, as the slab of the file system does. */
int
inode_alloc(struct mount *mount, struct inode **result)
{
	struct tmpfs_inode *object;

	object = calloc(1, sizeof(*object));
	if (object == NULL)
		return ENOMEM;
	object->inode.i_mount = mount;
	*result = &object->inode;
	return 0;
}

#include "tmpfs-mount.inc"

/* The parts of inode_setattr() a change of a directory's mode goes through. */
static int readonly(const struct inode *inode) { (void)inode; return 0; }
static int inode_content_io_lock(struct inode *inode) { (void)inode; return refused_setattr; }
int inode_truncate(struct inode *inode, off_t size) { (void)inode; (void)size; return EINVAL; }

/* Moves the times asked for on by one step, so that the first touch and a later one differ. */
void
inode_touch(struct inode *inode, unsigned mask)
{
	if ((mask & INODE_ATTR_ATIME) != 0)
		inode->i_atime.tv_sec += MADE_TIME;
	if ((mask & INODE_ATTR_MTIME) != 0)
		inode->i_mtime.tv_sec += MADE_TIME;
	if ((mask & INODE_ATTR_CTIME) != 0)
		inode->i_ctime.tv_sec += MADE_TIME;
}

void clock_realtime(time_t *seconds, long *nanoseconds) { *seconds = 1; *nanoseconds = 0; }
unsigned vfs_setid_accept_begin(struct inode *inode, mode_t mode) { (void)inode; (void)mode; return 0; }
void vfs_setid_accept_abort(struct inode *inode, unsigned pending) { (void)inode; (void)pending; }
/* It is weak in the kernel too, where a build may leave ACLs out. */
extern int posix_acl_chmod(struct inode *inode, mode_t mode) __attribute__((weak));
int posix_acl_chmod(struct inode *inode, mode_t mode) { (void)inode; (void)mode; return 0; }

static int
accept_setattr(struct inode *inode, const struct stat *status, unsigned mask)
{
	(void)inode;
	(void)status;
	(void)mask;
	return 0;
}

#include "inode-setattr.inc"

static const struct inode_ops tmpfs_inode_ops = {
	.setattr = accept_setattr,
};

/* Mounts a file system: a tmpfs runs the kernel's own mount. */
int
mount_at(
	const char *type_name,
	const struct path *directory,
	const char *name,
	int flags,
	void *data,
	struct mount **result)
{
	struct made_mount *entry;
	int error;

	(void)directory;
	if (refused_mount != NULL && strcmp(refused_mount, name) == 0)
		return EIO;
	entry = &made[made_count];
	memset(entry, 0, sizeof(*entry));
	(void)snprintf(entry->type, sizeof(entry->type), "%s", type_name);
	(void)snprintf(entry->name, sizeof(entry->name), "%s", name);
	entry->mount.m_flags = (unsigned)flags;
	entry->mount.m_data = data;
	if (strcmp(type_name, "tmpfs") == 0) {
		error = tmpfs_mount_impl(&entry->mount);
		if (error != 0)
			return error;
	}
	made_count++;
	if (result != NULL)
		*result = &entry->mount;
	return 0;
}

int
mount_bind_at(const struct path *source, const struct path *directory, const char *name, struct mount **result)
{
	(void)source;
	(void)directory;
	(void)name;
	(void)result;
	return 0;
}

int
namei_path_at(struct cwdinfo *context, const char *name, struct path *result)
{
	(void)context;
	(void)name;
	(void)result;
	return 0;
}

void path_init(struct path *path) { memset(path, 0, sizeof(*path)); }
void path_release(struct path *path) { (void)path; }

void
path_set(struct path *path, struct mount *mount, struct inode *inode)
{
	path->p_mount = mount;
	path->p_inode = inode;
}

static int
vfs_ensure_root_directory(const struct path *root, const char *name, mode_t mode)
{
	(void)root;
	(void)name;
	(void)mode;
	return 0;
}

static void log_line(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Keeps a line of the kernel log. */
static void
log_line(const char *format, ...)
{
	va_list arguments;
	size_t used;

	used = strlen(logged);
	va_start(arguments, format);
	(void)vsnprintf(logged + used, sizeof(logged) - used, format, arguments);
	va_end(arguments);
}

#define VFS_LOG(...) log_line(__VA_ARGS__)
#define VFS_LOG_DEBUG(...) log_line(__VA_ARGS__)

#include "mount-run.inc"

/* Runs the boot step, and reports its error and the stage it failed in. */
static int
run_step(const char **stage)
{
	struct path root_path;
	struct path dev_path;
	struct path shm_path;
	struct mount *shm_mount;
	const char *failure_stage;
	int error;

	made_count = 0;
	logged[0] = '\0';
	failure_stage = "none";
	path_init(&root_path);

#include "mount-step.inc"

	*stage = "none";
	return 0;

out_root:
	*stage = failure_stage;
	return error;
}

static void
check(int condition, const char *what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Finds a mount the step made. */
static struct mount *
find(const char *name)
{
	unsigned index;

	for (index = 0; index < made_count; index++) {
		if (strcmp(made[index].name, name) == 0)
			return &made[index].mount;
	}
	return NULL;
}

/* Checks a root: a directory of root's with exactly this mode. */
static void
check_root(const char *name, mode_t mode)
{
	struct mount *mount;
	struct inode *root;
	char what[96];

	mount = find(name);
	(void)snprintf(what, sizeof(what), "%s is a tmpfs", name);
	check(mount != NULL && mount->m_root != NULL, what);
	if (mount == NULL || mount->m_root == NULL)
		return;
	root = mount->m_root;
	printf("%s: mode %06o uid %u gid %u\n", name, (unsigned)root->i_mode, (unsigned)root->i_uid, (unsigned)root->i_gid);
	(void)snprintf(what, sizeof(what), "%s has mode %04o", name, (unsigned)mode);
	check(root->i_mode == (S_IFDIR | mode), what);
	(void)snprintf(what, sizeof(what), "%s is root's", name);
	check(root->i_uid == 0 && root->i_gid == 0, what);
	(void)snprintf(what, sizeof(what), "%s has the time it was made", name);
	check(root->i_mtime.tv_sec == MADE_TIME, what);
}

/* Frees what the last step allocated. */
static void
drop(void)
{
	unsigned index;

	for (index = 0; index < made_count; index++) {
		free(made[index].mount.m_root);
		if (strcmp(made[index].type, "tmpfs") == 0)
			free(made[index].mount.m_data);
	}
	made_count = 0;
}

int
main(void)
{
	struct fat_mount_args arguments;
	struct mount *later;
	const char *stage;
	char expected[96];
	int error;

	/* The boot as it goes. */
	error = run_step(&stage);
	check(error == 0, "the step succeeds");
	check(made_count == 4U, "four file systems are mounted");
	check(strstr(logged, "failed") == NULL, "no failure is logged");
	check_root("tmp", 01777);
	check_root("run", 0755);
	check_root("shm", 01777);
	drop();

	/* A tmpfs mounted by hand, without data and with what mount(2) passes for a source. */
	error = mount_at("tmpfs", NULL, "plain", 0, NULL, &later);
	check(error == 0, "a later tmpfs mounts");
	check_root("plain", 01777);
	memset(&arguments, 0, sizeof(arguments));
	arguments.fspec = "none";
	error = mount_at("tmpfs", NULL, "named", 0, &arguments, &later);
	check(error == 0, "a later tmpfs with a source mounts");
	check_root("named", 01777);
	drop();

	/* A /run that cannot be mounted. */
	refused_mount = "run";
	error = run_step(&stage);
	check(error == EIO, "a refused mount of /run is reported");
	check(strcmp(stage, "mount /run") == 0, "the stage names /run");
	drop();
	refused_mount = NULL;

	/* A /run whose mode cannot be set: the boot goes on, and the log says so. */
	refused_setattr = EINTR;
	error = run_step(&stage);
	check(error == 0, "a mode that cannot be set does not end the step");
	check(made_count == 4U, "the mounts after /run are made");
	check_root("run", 01777);
	(void)snprintf(expected, sizeof(expected), "ERROR: set the mode of /run failed (error %d)", EINTR);
	check(strstr(logged, expected) != NULL, "the log has the error of the mode");
	drop();
	refused_setattr = 0;

	if (failures != 0) {
		printf("runtime-mount-mode-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("runtime-mount-mode-host-test: PASS\n");
	return 0;
}
