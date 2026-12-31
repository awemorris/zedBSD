/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the calls that make, remove, rename and look up names over every form
 * of a last name, on the host.
 *
 * A slash after the last name of a path says that the name is a directory.
 * The kernel sources run as they are built: src/kern/syscall.c (included, so
 * the test calls its handlers), src/kern/vfs/namei.c, inode.c and file.c,
 * src/kern/proc/cred.c and src/kern/net/unix-socket.c.  A small file system
 * in memory, with hard links and symbolic links, and stand-ins for the rest
 * of the kernel replace what they call.
 *
 * It checks the error of unlink, rmdir, mkdir, rename (either name),
 * renameat2, link (either name), symlink, mkfifo, bind, stat and open with
 * O_CREAT, for a file, a directory, a symbolic link to a directory and a
 * missing name, each with and without a slash; that a refused call leaves
 * the names as they were; that a removal followed by an exclusive creation,
 * as install does, keeps the file; that the permission and read-only
 * refusals come before the slash; that a rename of a file onto its own name
 * needs no permission to write the directory but is refused on a read-only
 * mount; that in a directory which takes a name in any case a new spelling of a
 * name is written, as a rename to a free name is allowed or refused, while two
 * hard links whose names differ in case alone stay as they are elsewhere; that
 * a mounted name with a slash is busy;
 * that names changed just before the namespace transaction are judged as they
 * are then; that a path ending in . or .. is a name that is there when it
 * resolves and has the lookup's error when it does not; that a call that makes
 * a name says that the name is taken even where it may not make one, but says
 * nothing about a directory the caller may not search; that below a mount it is
 * the root of the mount that must be searchable, not the directory it covers;
 * that a socket whose bind was refused can still be bound, once; and that
 * references, path buffers, transactions, storage guards and open files balance
 * after every call.
 *
 * Build and run from the top of the tree:
 *   sh tests/name-slash-host-test.sh
 *
 * The last line is "name-slash-host-test: PASS" or ": FAIL".
 */

#include "../src/kern/syscall.c"

#include "kern/posix-acl.h"

#include <uapi/un.h>

int printf(const char *, ...);
int snprintf(char *, unsigned long, const char *, ...);
void abort(void);
void *calloc(unsigned long, unsigned long);
void *malloc(unsigned long);
void free(void *);

/* The most objects and names one case makes. */
#define NODE_MAX 64U
#define ENTRY_MAX 64U

/* The room of a name or a symbolic-link target of the test. */
#define TEXT_MAX 32U

/* The references an inode or a credential holds before a call, and after it. */
#define BASE_REFS 100U

/* The room of one picture of every name. */
#define PICTURE_MAX 4096U

/* The room of the socket bind is given; the endpoint is larger than a socket. */
#define SOCKET_ROOM 65536U

/* The forms of the last name a table row has one answer for. */
#define COLUMN_COUNT 12U

/* The column of the plain file, the one name an O_CREAT open leaves alone. */
#define COLUMN_FILE 0U

/* The calls the tables run. */
enum operation {
	OP_UNLINK,
	OP_RMDIR,
	OP_MKDIR,
	OP_RENAME_FROM,
	OP_RENAME_FROM_SLASHED,
	OP_RENAME_ONTO,
	OP_RENAME_DIRECTORY_ONTO,
	OP_RENAME_NOREPLACE,
	OP_LINK_FROM,
	OP_LINK_ONTO,
	OP_SYMLINK,
	OP_MKFIFO,
	OP_BIND,
	OP_STAT,
	OP_OPEN_CREATE,
	OP_OPEN_EXCLUSIVE
};

/*
 * One object of the file system in memory.  The inode comes first, so an
 * inode pointer is its object's.  up is the directory a directory's ".."
 * names; target is a symbolic link's text.
 */
struct node {
	struct inode inode;
	struct node *up;
	char target[TEXT_MAX];
};

/*
 * One name in a directory.  Two entries naming one object are hard links; an
 * entry that was removed keeps its place with linked zero.
 */
struct entry {
	struct node *directory;
	struct node *node;
	char name[TEXT_MAX];
	int linked;
};

/*
 * One row of the tables: a call, the answer for each form of the name, and
 * the one answer for "/", "//", ".", "..", "./" and "../".
 */
struct row {
	const char *label;
	enum operation operation;
	int special;
	int expected[COLUMN_COUNT];
};

/* The forms of the last name, in the order of a row's answers. */
static const char *const columns[COLUMN_COUNT] = {
	"file", "file/", "dir", "dir/", "ldir", "ldir/",
	"none", "none/", "dir//", "file//", "lfile/", "dangle/"
};

/* The names that have no last name to remove or make. */
static const char *const specials[] = { "/", "//", ".", "..", "./", "../" };

/* What every call answers for every form. */
static const struct row rows[] = {
	{ "unlink(P)", OP_UNLINK, EPERM,
	    { 0, ENOTDIR, EPERM, EPERM, 0, ENOTDIR,
	      ENOENT, ENOENT, EPERM, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "rmdir(P)", OP_RMDIR, EINVAL,
	    { ENOTDIR, ENOTDIR, 0, 0, ENOTDIR, ENOTDIR,
	      ENOENT, ENOENT, 0, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "mkdir(P)", OP_MKDIR, EEXIST,
	    { EEXIST, EEXIST, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, 0, EEXIST, EEXIST, EEXIST, EEXIST } },
	{ "rename(P,new)", OP_RENAME_FROM, EINVAL,
	    { 0, ENOTDIR, 0, 0, 0, ENOTDIR,
	      ENOENT, ENOENT, 0, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "rename(P,new/)", OP_RENAME_FROM_SLASHED, EINVAL,
	    { ENOTDIR, ENOTDIR, 0, 0, ENOTDIR, ENOTDIR,
	      ENOENT, ENOENT, 0, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "rename(src,P)", OP_RENAME_ONTO, EINVAL,
	    { 0, ENOTDIR, EISDIR, EISDIR, 0, ENOTDIR,
	      0, ENOTDIR, EISDIR, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "rename(srcdir,P)", OP_RENAME_DIRECTORY_ONTO, EINVAL,
	    { ENOTDIR, ENOTDIR, 0, 0, ENOTDIR, ENOTDIR,
	      0, 0, 0, ENOTDIR, ENOTDIR, ENOTDIR } },
	{ "renameat2(src,P,NOREPLACE)", OP_RENAME_NOREPLACE, EEXIST,
	    { EEXIST, EEXIST, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, ENOTDIR, EEXIST, EEXIST, EEXIST, EEXIST } },
	{ "link(P,new)", OP_LINK_FROM, EPERM,
	    { 0, ENOTDIR, EPERM, EPERM, 0, EPERM,
	      ENOENT, ENOENT, EPERM, ENOTDIR, ENOTDIR, ENOENT } },
	{ "link(src,P)", OP_LINK_ONTO, EEXIST,
	    { EEXIST, EEXIST, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, ENOENT, EEXIST, EEXIST, EEXIST, EEXIST } },
	{ "symlink(t,P)", OP_SYMLINK, EEXIST,
	    { EEXIST, EEXIST, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, ENOENT, EEXIST, EEXIST, EEXIST, EEXIST } },
	{ "mkfifo(P)", OP_MKFIFO, EEXIST,
	    { EEXIST, EEXIST, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, ENOENT, EEXIST, EEXIST, EEXIST, EEXIST } },
	{ "bind(P)", OP_BIND, EADDRINUSE,
	    { EADDRINUSE, EADDRINUSE, EADDRINUSE, EADDRINUSE, EADDRINUSE, EADDRINUSE,
	      0, ENOENT, EADDRINUSE, EADDRINUSE, EADDRINUSE, EADDRINUSE } },
	{ "stat(P)", OP_STAT, 0,
	    { 0, ENOTDIR, 0, 0, 0, 0,
	      ENOENT, ENOENT, 0, ENOTDIR, ENOTDIR, ENOENT } },
	{ "open(P,O_CREAT)", OP_OPEN_CREATE, EISDIR,
	    { 0, ENOTDIR, EISDIR, EISDIR, EISDIR, EISDIR,
	      0, ENOENT, EISDIR, ENOTDIR, ENOTDIR, ENOENT } },
	{ "open(P,O_CREAT|O_EXCL)", OP_OPEN_EXCLUSIVE, EEXIST,
	    { EEXIST, ENOTDIR, EEXIST, EEXIST, EEXIST, EEXIST,
	      0, ENOENT, EEXIST, ENOTDIR, ENOTDIR, ENOENT } }
};

/*
 * Every object and every name of one case.  fresh() empties both; an object
 * or a name is never taken back before that.
 */
static struct node nodes[NODE_MAX];
static unsigned node_count;
static struct entry entries[ENTRY_MAX];
static unsigned entry_count;

/* The one mount, its transaction lock, and the caller, set up by fresh(). */
static struct mount test_mount;
static struct mutex gate;
static struct process test_process;
static struct thread test_thread;
static struct ucred user;
static struct cwdinfo cwd;

/* Stands for the descriptor table, which only the stand-ins below look at. */
static char descriptor_table[1];

/* The root directory and the directory the calls are made in. */
static struct node *root;
static struct node *work;

/* The open directory descriptor 7 stands for, over the work directory. */
static struct file directory_file;

/* The description the last open committed, or NULL. */
static struct file *committed;

/* What a call took and has to give back before it returns. */
static int held;
static int buffer_count;
static int path_count;
static int guard_count;

/*
 * The name in the work directory that another file system is mounted on, or
 * NULL when nothing is mounted.  fresh() clears it.
 */
static const char *mounted_name;

/*
 * The root of the file system that a lookup finds in place of "mp" in the work
 * directory, or NULL when there is none.  fresh() clears it.
 */
static struct node *crossed_root;

/*
 * What another process does just before the next transaction begins: it
 * removes race_remove, then makes race_make of race_type.  Armed while
 * race_armed is set; raced holds the picture of the names it leaves.
 */
static int race_armed;
static const char *race_remove;
static const char *race_make;
static enum inode_type race_type;
static char raced[PICTURE_MAX];

/* The number of checks that did not hold. */
static unsigned failures;

static struct entry *entry_find(const struct node *directory, const char *name, size_t length);
static void entry_add(struct node *directory, struct node *node, const char *name, size_t length);
static struct node *node_make(enum inode_type type, struct node *up, const char *target);
static struct node *object_make(struct node *directory, enum inode_type type, const char *name, const char *target);
static int op_lookup(struct inode *directory, const struct componentname *name, struct inode **result);
static int op_add(struct inode *directory, const struct componentname *name, enum inode_type type, const char *target, struct inode **result);
static int op_make(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int op_symlink(struct inode *directory, const struct componentname *name, const char *target, const struct inode_creation_request *request, struct inode **result);
static int op_unlink(struct inode *directory, const struct componentname *name);
static int op_rmdir(struct inode *directory, const struct componentname *name);
static int op_rename(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, unsigned flags);
static int op_link(struct inode *directory, const struct componentname *name, struct inode *target);
static ssize_t op_readlink(struct inode *inode, char *buffer, size_t capacity);
static void race_run(void);
static void picture(char *buffer);
static void fresh(void);
static void fail(const char *label, const char *detail);
static void check_balance(const char *label);
static int run_call(enum operation operation, const char *path);
static void check_call(const char *label, enum operation operation, const char *path, int expected, int changes);
static void check_answer(const char *label, int error, int expected);
static int run_mutation(uint32_t number, const char *old_path, const char *new_path);
static int run_at(uint32_t number, uintptr_t first, uintptr_t second, uintptr_t third, uintptr_t fourth, uintptr_t fifth);
static void test_tables(void);
static void test_specials(void);
static void test_hard_links(void);
static void test_same_file_permission(void);
static struct entry *name_find(const struct node *directory, const char *name, size_t length);
static int op_fold_lookup(struct inode *directory, const struct componentname *name, struct inode **result);
static void test_respelling(void);
static void test_repeated_slashes(void);
static void test_install(void);
static void test_descriptor(void);
static void test_refusals(void);
static void test_races(void);
static void test_dot_paths(void);
static void test_taken_names(void);
static void test_unsearchable(void);
static void test_mount_boundary(void);
static struct node *mount_make(void);
static void test_bind_again(void);
static int run_bind(struct socket *socket, const char *path);
static void check_race(const char *label, const char *remove, const char *make, enum inode_type type, enum operation operation, const char *path, int expected);

/* The operations of the file system in memory. */
static const struct inode_ops test_operations = {
	.lookup = op_lookup,
	.create = op_make,
	.mkdir = op_make,
	.mknod = op_make,
	.unlink = op_unlink,
	.rmdir = op_rmdir,
	.rename = op_rename,
	.link = op_link,
	.symlink = op_symlink,
	.readlink = op_readlink
};

/* The operations of a directory that takes a name in any case. */
static const struct inode_ops fold_operations = {
	.lookup = op_fold_lookup,
	.lookup_casefold = op_fold_lookup,
	.rename = op_rename
};

/*
 * Runs every group of checks and reports whether all of them held.
 */
int
main(void)
{
	int error;

	/* Sets up the pool the opened files come from. */
	error = file_pool_init();
	if (error != 0) {
		printf("name-slash-host-test: FAIL (file pool %d)\n", error);
		return 1;
	}

	/* Runs each group of checks on fresh trees. */
	test_tables();
	test_specials();
	test_hard_links();
	test_same_file_permission();
	test_respelling();
	test_repeated_slashes();
	test_install();
	test_descriptor();
	test_refusals();
	test_races();
	test_dot_paths();
	test_taken_names();
	test_unsearchable();
	test_mount_boundary();
	test_bind_again();

	/* Reports a failed run. */
	if (failures != 0) {
		printf("name-slash-host-test: FAIL (%u checks)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("name-slash-host-test: PASS\n");
	return 0;
}

/*
 * Reports the one thread of the test.
 */
struct thread *
thread_current(
	void)
{
	return &test_thread;
}

/*
 * Copies a string of the test as if it came from a process.
 */
int
copyinstr(
	uintptr_t address,
	char *destination,
	size_t capacity,
	size_t *length)
{
	size_t used;

	(void)length;

	/* Refuses a missing address, as the kernel would. */
	if (address == 0)
		return EFAULT;

	/* Refuses a string that does not fit. */
	used = kern_strlen((const char *)address);
	if (used >= capacity)
		return ENAMETOOLONG;

	/* Succeeded: the caller has the string. */
	kern_strcpy(destination, (const char *)address);
	return 0;
}

/*
 * Copies a result to the test, which shares the address space.
 */
int
copyout(
	const void *source,
	uintptr_t address,
	size_t length)
{
	kern_memcpy((void *)address, source, length);
	return 0;
}

/*
 * Takes a path buffer and counts it.
 */
char *
kern_path_buffer_get(
	void)
{
	buffer_count++;
	return malloc(KERN_PATH_BUFFER_BYTES);
}

/*
 * Gives a path buffer back and counts it.
 */
void
kern_path_buffer_put(
	char *buffer)
{
	/* Giving back nothing counts nothing. */
	if (buffer == NULL)
		return;

	buffer_count--;
	free(buffer);
}

/*
 * Takes zeroed kernel memory from the host heap.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/*
 * Gives kernel memory back to the host heap.
 */
void
kern_free(
	void *pointer)
{
	free(pointer);
}

/*
 * Sets up a spin lock, which one thread does not need.
 */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/*
 * Takes a spin lock, which nothing contends.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/*
 * Lets a spin lock go.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

/*
 * Sets up a mutex, which one thread does not need.
 */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

/*
 * Takes a mutex, which nothing contends.
 */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

/*
 * Lets a mutex go.
 */
void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

/*
 * Reports that the one thread holds the mutex.
 */
int
mutex_owned(
	struct mutex *mutex)
{
	(void)mutex;
	return 1;
}

/*
 * Holds off preemption, which the test has none of.
 */
void
kern_preempt_disable(
	void)
{
}

/*
 * Allows preemption again.
 */
void
kern_preempt_enable(
	void)
{
}

/*
 * Empties a path record.
 */
void
path_init(
	struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

/*
 * Takes a path record and counts its reference.
 */
void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode)
{
	path->p_mount = mountp;
	path->p_inode = inode;

	/* A record with an object holds a reference to it. */
	if (inode != NULL) {
		inode_ref(inode);
		path_count++;
	}
}

/*
 * Gives a path record back and counts its reference.
 */
void
path_release(
	struct path *path)
{
	/* Gives the object's reference back. */
	if (path->p_inode != NULL) {
		inode_release(path->p_inode);
		path_count--;
	}

	path_init(path);
}

/*
 * Tells whether two paths name one object of one mount.
 */
int
path_equal(
	const struct path *left,
	const struct path *right)
{
	/* Paths of two mounts or two objects differ. */
	if (left->p_mount != right->p_mount)
		return 0;
	if (left->p_inode != right->p_inode)
		return 0;

	/* Succeeded: they are one. */
	return 1;
}

/*
 * Finds the root of the file system mounted on a name.
 */
int
mount_lookup_child(
	const struct path *directory,
	const struct componentname *name,
	struct path *result)
{
	int difference;

	/* Only one name of the work directory can be mounted on. */
	if (crossed_root == NULL || directory->p_inode != &work->inode || name->cn_namelen != 2)
		return ENOENT;
	difference = kern_memcmp("mp", name->cn_nameptr, 2);
	if (difference != 0)
		return ENOENT;

	/* Succeeded: the root of the mount covers the directory. */
	path_set(result, directory->p_mount, &crossed_root->inode);
	return 0;
}

/*
 * Steps from the root of a mount to the directory that holds the covered name.
 */
int
mount_cross_path_parent(
	const struct path *current,
	struct path *result)
{
	/* Any other directory has its own "..". */
	if (crossed_root == NULL || current->p_inode != &crossed_root->inode)
		return ENOENT;

	/* Succeeded: the mount is in the work directory. */
	path_set(result, current->p_mount, &work->inode);
	return 0;
}

/*
 * Refuses to change the name a case mounted on, and allows every other.
 */
int
mount_namespace_check_name(
	struct inode *directory,
	const struct componentname *name)
{
	size_t length;
	int difference;

	/* Without a mount every name may change; a mount is in the work directory. */
	if (mounted_name == NULL || directory != &work->inode)
		return 0;

	/* Allows a name of another length. */
	length = kern_strlen(mounted_name);
	if (length != name->cn_namelen)
		return 0;

	/* Refuses the mounted name. */
	difference = kern_memcmp(mounted_name, name->cn_nameptr, length);
	if (difference == 0)
		return EBUSY;

	/* Succeeded: another name may change. */
	return 0;
}

/*
 * Allows every object to change.
 */
int
mount_namespace_check_inode(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

/*
 * Reports the device number stat gives.
 */
dev_t
mount_device_number(
	const struct mount *mountp)
{
	(void)mountp;
	return 1;
}

/*
 * Begins a transaction, after the other process of an armed race has run.
 */
void
mount_vfs_transaction_enter(
	struct mount *mountp)
{
	(void)mountp;

	/* The other process runs before the outermost transaction only. */
	if (race_armed && held == 0) {
		race_armed = 0;
		race_run();
	}

	held++;
}

/*
 * Ends a transaction.
 */
void
mount_vfs_transaction_leave(
	struct mount *mountp)
{
	(void)mountp;
	held--;
}

/*
 * Checks that a change inside inode.c is already in a transaction.
 */
int
mount_vfs_transaction_join(
	struct mount *mountp)
{
	(void)mountp;

	/* Every call here takes the transaction before it changes a name. */
	if (held == 0)
		fail("transaction", "a name changed outside a transaction");
	return 0;
}

/*
 * Allows every change to the storage of a file, and counts its guard.
 */
int
backing_mutation_begin_inode(
	struct inode *inode,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	(void)guard;

	/* The caller holds one more guard, which it has to end. */
	guard_count++;
	return 0;
}

/*
 * Ends a change to the storage of a file, and the count of its guard.
 */
void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;

	/* The caller holds one guard fewer. */
	guard_count--;
}

/*
 * Gives back a claim, which no file of the test has.
 */
void
backing_claim_release(
	struct backing_claim *claim)
{
	(void)claim;
}

/*
 * Misses every name, so the file system answers.
 */
int
namecache_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	(void)directory;
	(void)name;
	(void)result;
	return ENOENT;
}

/*
 * Keeps no name.
 */
int
namecache_enter(
	struct inode *directory,
	const struct componentname *name,
	struct inode *child,
	uint64_t sequence)
{
	(void)directory;
	(void)name;
	(void)child;
	(void)sequence;
	return 0;
}

/*
 * Forgets a name that was never kept.
 */
void
namecache_remove(
	struct inode *directory,
	const struct componentname *name)
{
	(void)directory;
	(void)name;
}

/*
 * Forgets the names of an object that were never kept.
 */
void
namecache_purge_inode(
	struct inode *inode)
{
	(void)inode;
}

/*
 * Reports a fixed time.
 */
void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	*seconds = 0;
	*nanoseconds = 0;
}

/*
 * Reports that no object has an access list.
 */
int
posix_acl_load(
	struct inode *inode,
	const char *name,
	struct posix_acl *acl)
{
	(void)inode;
	(void)name;
	(void)acl;
	return ENODATA;
}

/*
 * Releases record locks, which no file of the test has.
 */
void
record_lock_release_file(
	struct file *file)
{
	(void)file;
}

/*
 * Reserves a descriptor for an open.
 */
int
filedesc_reserve_many(
	struct filedesc *table,
	unsigned count,
	unsigned flags,
	struct filedesc_reservation *reservation)
{
	(void)table;
	(void)count;
	(void)flags;
	(void)reservation;
	return 0;
}

/*
 * Keeps the description an open made, for the test to close.
 */
int
filedesc_commit_reserved(
	struct filedesc_reservation *reservation,
	struct file **files,
	int *descriptors)
{
	(void)reservation;
	committed = files[0];
	descriptors[0] = 3;
	return 0;
}

/*
 * Gives back the descriptor of an open that failed.
 */
void
filedesc_abort_reserved(
	struct filedesc_reservation *reservation)
{
	(void)reservation;
}

/*
 * Reports the open directory descriptor 7 stands for.
 */
struct file *
filedesc_get_ref(
	struct filedesc *table,
	int descriptor)
{
	(void)table;

	/* No other descriptor is open. */
	if (descriptor != 7)
		return NULL;

	file_ref(&directory_file);
	return &directory_file;
}

/*
 * Reports a machine of no memory, which gives the smallest file pool.
 */
void
kern_memstat(
	struct kern_memstat *statistics)
{
	kern_memset(statistics, 0, sizeof(*statistics));
}

/*
 * Reports that there are no boot parameters.
 */
const struct kern_boot_parameters *
kern_boot_parameters_current(
	void)
{
	return NULL;
}

/*
 * Drops a kernel log line.
 */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/*
 * Allows a page to be counted for the kernel.
 */
int
vm_phys_kernel_take(
	uint64_t pages)
{
	(void)pages;
	return 0;
}

/*
 * Settles a counted page.
 */
void
vm_phys_kernel_settle(
	uint64_t pages)
{
	(void)pages;
}

/*
 * Takes back a counted page.
 */
void
vm_phys_kernel_cancel(
	uint64_t pages)
{
	(void)pages;
}

/*
 * Counts a freed page.
 */
void
vm_phys_kernel_freed(
	uint64_t pages)
{
	(void)pages;
}

/*
 * Takes a page of the file pool from the host heap.
 */
int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *block)
{
	void *memory;

	(void)align;
	/* Takes a zeroed page. */
	memory = calloc(1, size);
	if (memory == NULL)
		return HAL_ERR_NOMEM;

	*block = (hal_physaddr_t)(uintptr_t)memory;
	return HAL_OK;
}

/*
 * Reports the address of a page, which is the page itself.
 */
void *
hal_pmem_to_kernel(
	hal_physaddr_t address)
{
	return (void *)(uintptr_t)address;
}

/*
 * Gives a page back to the host heap.
 */
int
hal_pmem_free(
	hal_physaddr_t *block,
	size_t size)
{
	(void)size;
	free((void *)(uintptr_t)*block);
	return HAL_OK;
}

/* Finds a name that is in a directory. */
static struct entry *
entry_find(
	const struct node *directory,
	const char *name,
	size_t length)
{
	unsigned index;
	int difference;

	/* Looks at every name that was not removed. */
	for (index = 0; index < entry_count; index++) {
		if (!entries[index].linked)
			continue;
		if (entries[index].directory != directory)
			continue;
		if (kern_strlen(entries[index].name) != length)
			continue;

		difference = kern_memcmp(entries[index].name, name, length);
		if (difference == 0)
			return &entries[index];
	}

	/* The name is not there. */
	return NULL;
}

/* Puts a name for an object into a directory. */
static void
entry_add(
	struct node *directory,
	struct node *node,
	const char *name,
	size_t length)
{
	struct entry *entry;

	/* Stops a case that outgrows the table. */
	if (entry_count >= ENTRY_MAX || length >= TEXT_MAX)
		abort();

	/* Records the name. */
	entry = &entries[entry_count];
	entry_count++;
	kern_memset(entry, 0, sizeof(*entry));
	entry->directory = directory;
	entry->node = node;
	kern_memcpy(entry->name, name, length);
	entry->linked = 1;
}

/* Makes an object that no directory names yet. */
static struct node *
node_make(
	enum inode_type type,
	struct node *up,
	const char *target)
{
	struct node *node;

	/* Stops a case that outgrows the table. */
	if (node_count >= NODE_MAX)
		abort();

	/* Fills in the inode; the name cache is off, so every lookup reaches the file system. */
	node = &nodes[node_count];
	node_count++;
	kern_memset(node, 0, sizeof(*node));
	node->inode.i_type = type;
	node->inode.i_mount = &test_mount;
	node->inode.i_op = &test_operations;
	node->inode.i_ino = node_count;
	node->inode.i_mode = 0755;
	node->inode.i_uid = user.euid;
	node->inode.i_linkcount = 1;
	node->inode.i_flags = INODE_NOCACHE_CHILDREN;
	refcount_init(&node->inode.i_refs, BASE_REFS);
	node->up = up;
	if (target != NULL)
		kern_strcpy(node->target, target);

	/* Succeeded: reports the new object. */
	return node;
}

/* Makes an object under a name in a directory. */
static struct node *
object_make(
	struct node *directory,
	enum inode_type type,
	const char *name,
	const char *target)
{
	struct node *node;
	size_t length;

	/* Makes the object and names it. */
	node = node_make(type, directory, target);
	length = kern_strlen(name);
	entry_add(directory, node, name, length);

	/* Succeeded: reports the new object. */
	return node;
}

/* Looks a name up in a directory of the test. */
static int
op_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	struct node *node;
	struct entry *entry;

	node = (struct node *)(uintptr_t)directory;

	/* Takes ".." from the directory itself, any other name from the table. */
	if (name->cn_namelen == 2 &&
	    name->cn_nameptr[0] == '.' &&
	    name->cn_nameptr[1] == '.') {
		node = node->up;
	} else {
		entry = entry_find(node, name->cn_nameptr, name->cn_namelen);
		if (entry == NULL)
			return ENOENT;
		node = entry->node;
	}

	/* Succeeded: the caller holds a reference. */
	inode_ref(&node->inode);
	*result = &node->inode;
	return 0;
}

/* Makes an object under a free name. */
static int
op_add(
	struct inode *directory,
	const struct componentname *name,
	enum inode_type type,
	const char *target,
	struct inode **result)
{
	struct node *parent;
	struct node *node;
	struct entry *entry;

	parent = (struct node *)(uintptr_t)directory;

	/* Refuses a name that is there. */
	entry = entry_find(parent, name->cn_nameptr, name->cn_namelen);
	if (entry != NULL)
		return EEXIST;

	/* Makes the object and names it. */
	node = node_make(type, parent, target);
	entry_add(parent, node, name->cn_nameptr, name->cn_namelen);

	/* Succeeded: the caller holds a reference. */
	inode_ref(&node->inode);
	*result = &node->inode;
	return 0;
}

/* Makes a file, a directory or a special node. */
static int
op_make(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	/* Makes it of the type the request asks for. */
	error = op_add(directory, name, request->type, NULL, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Makes a symbolic link. */
static int
op_symlink(
	struct inode *directory,
	const struct componentname *name,
	const char *target,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	/* Makes the link with its text. */
	error = op_add(directory, name, request->type, target, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Removes a name. */
static int
op_unlink(
	struct inode *directory,
	const struct componentname *name)
{
	struct entry *entry;

	/* Finds the name. */
	entry = entry_find((struct node *)(uintptr_t)directory,
			   name->cn_nameptr,
			   name->cn_namelen);
	if (entry == NULL)
		return ENOENT;

	/* Takes the name away from its object. */
	entry->linked = 0;
	entry->node->inode.i_linkcount--;

	/* Succeeded. */
	return 0;
}

/* Removes an empty directory. */
static int
op_rmdir(
	struct inode *directory,
	const struct componentname *name)
{
	struct entry *entry;
	unsigned index;

	/* Finds the name. */
	entry = entry_find((struct node *)(uintptr_t)directory,
			   name->cn_nameptr,
			   name->cn_namelen);
	if (entry == NULL)
		return ENOENT;

	/* Refuses a directory that still has names. */
	for (index = 0; index < entry_count; index++) {
		if (entries[index].linked && entries[index].directory == entry->node)
			return ENOTEMPTY;
	}

	/* Removes the name. */
	entry->linked = 0;

	/* Succeeded. */
	return 0;
}

/* Moves a name, replacing what the new one named. */
static int
op_rename(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	unsigned flags)
{
	struct entry *source;
	struct entry *target;
	struct node *destination;

	(void)flags;
	destination = (struct node *)(uintptr_t)new_directory;

	/* Finds both names. */
	source = name_find((struct node *)(uintptr_t)old_directory,
			   old_name->cn_nameptr,
			   old_name->cn_namelen);
	if (source == NULL)
		return ENOENT;
	target = name_find(destination, new_name->cn_nameptr, new_name->cn_namelen);

	/* A replaced name goes. */
	if (target != NULL && target != source) {
		target->linked = 0;
		target->node->inode.i_linkcount--;
	}

	/* Moves the source under its new name. */
	source->directory = destination;
	source->node->up = destination;
	kern_memset(source->name, 0, sizeof(source->name));
	kern_memcpy(source->name, new_name->cn_nameptr, new_name->cn_namelen);

	/* Succeeded. */
	return 0;
}

/* Gives an object another name. */
static int
op_link(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target)
{
	struct node *parent;
	struct entry *entry;

	parent = (struct node *)(uintptr_t)directory;

	/* Refuses a name that is there. */
	entry = entry_find(parent, name->cn_nameptr, name->cn_namelen);
	if (entry != NULL)
		return EEXIST;

	/* Names the object a second time. */
	entry_add(parent, (struct node *)(uintptr_t)target, name->cn_nameptr, name->cn_namelen);
	target->i_linkcount++;

	/* Succeeded. */
	return 0;
}

/* Reads the text of a symbolic link. */
static ssize_t
op_readlink(
	struct inode *inode,
	char *buffer,
	size_t capacity)
{
	struct node *node;
	size_t length;

	node = (struct node *)(uintptr_t)inode;

	/* Stops a test whose link does not fit. */
	length = kern_strlen(node->target);
	if (length > capacity)
		abort();

	/* Succeeded: reports the length of the text. */
	kern_memcpy(buffer, node->target, length);
	return (ssize_t)length;
}

/* Does what the other process of a race does. */
static void
race_run(void)
{
	struct entry *entry;
	size_t length;

	/* Removes the name it takes away. */
	if (race_remove != NULL) {
		length = kern_strlen(race_remove);
		entry = entry_find(work, race_remove, length);
		if (entry == NULL)
			abort();
		entry->linked = 0;
	}

	/* Makes the name it adds. */
	if (race_make != NULL)
		(void)object_make(work, race_type, race_make, NULL);

	/* Keeps what the names are now. */
	picture(raced);
}

/* Writes every name, its object and its type into a buffer of PICTURE_MAX. */
static void
picture(
	char *buffer)
{
	unsigned index;
	size_t used;
	int written;

	used = 0;
	buffer[0] = '\0';

	/* Adds one line for each name that was not removed. */
	for (index = 0; index < entry_count; index++) {
		if (!entries[index].linked)
			continue;

		written = snprintf(buffer + used,
				   PICTURE_MAX - used,
				   "%lu/%s=%lu:%d ",
				   (unsigned long)entries[index].directory->inode.i_ino,
				   entries[index].name,
				   (unsigned long)entries[index].node->inode.i_ino,
				   (int)entries[index].node->inode.i_type);
		if (written < 0 || (size_t)written >= PICTURE_MAX - used)
			abort();
		used += (size_t)written;
	}
}

/*
 * Builds the tree every case starts from: /work holds dir, file, hard (a
 * second name of file), src, srcdir, and the symbolic links ldir, lfile and
 * dangle.
 */
static void
fresh(void)
{
	struct node *file;

	/* Empties the file system and the counters. */
	node_count = 0;
	entry_count = 0;
	held = 0;
	buffer_count = 0;
	path_count = 0;
	guard_count = 0;
	mounted_name = NULL;
	crossed_root = NULL;
	race_armed = 0;
	race_remove = NULL;
	race_make = NULL;
	committed = NULL;

	/* Sets up the caller, who owns every object. */
	kern_memset(&user, 0, sizeof(user));
	user.euid = 1000;
	user.ruid = 1000;
	refcount_init(&user.refs, BASE_REFS);

	/* Sets up the mount. */
	kern_memset(&test_mount, 0, sizeof(test_mount));
	test_mount.m_vfs_transaction_lock = &gate;

	/* Builds the tree. */
	root = node_make(INODE_DIR, NULL, NULL);
	root->up = root;
	root->inode.i_flags |= INODE_ROOT;
	work = object_make(root, INODE_DIR, "work", NULL);
	(void)object_make(work, INODE_DIR, "dir", NULL);
	file = object_make(work, INODE_REG, "file", NULL);
	entry_add(work, file, "hard", 4);
	file->inode.i_linkcount = 2;
	(void)object_make(work, INODE_REG, "src", NULL);
	(void)object_make(work, INODE_DIR, "srcdir", NULL);
	(void)object_make(work, INODE_SYMLINK, "ldir", "dir");
	(void)object_make(work, INODE_SYMLINK, "lfile", "file");
	(void)object_make(work, INODE_SYMLINK, "dangle", "gone");

	/* Starts the caller in /work. */
	kern_memset(&cwd, 0, sizeof(cwd));
	cwd.root.p_mount = &test_mount;
	cwd.root.p_inode = &root->inode;
	cwd.cwd.p_mount = &test_mount;
	cwd.cwd.p_inode = &work->inode;

	/* Sets up the process and thread the calls read. */
	kern_memset(&test_process, 0, sizeof(test_process));
	test_process.cwdi = &cwd;
	test_process.cred = &user;
	test_process.fd = (struct filedesc *)(void *)descriptor_table;
	test_process.umask = 022;
	test_thread.proc = &test_process;

	/* Sets up the directory descriptor. */
	kern_memset(&directory_file, 0, sizeof(directory_file));
	directory_file.f_inode = &work->inode;
	directory_file.f_path = cwd.cwd;
	refcount_init(&directory_file.f_refs, BASE_REFS);
}

/* Counts a check that did not hold. */
static void
fail(
	const char *label,
	const char *detail)
{
	/* Says which check it was. */
	printf("FAIL %s: %s\n", label, detail);
	failures++;
}

/* Checks that a call gave back everything it took. */
static void
check_balance(
	const char *label)
{
	unsigned index;
	unsigned references;
	size_t open_files;

	/* Checks the transaction, the buffers, the path references and the storage guards. */
	if (held != 0)
		fail(label, "transaction not left");
	if (buffer_count != 0)
		fail(label, "path buffer kept");
	if (path_count != 0)
		fail(label, "path reference kept");
	if (guard_count != 0)
		fail(label, "storage guards differ");

	/* Checks that no file stays open. */
	open_files = file_count();
	if (open_files != 0)
		fail(label, "file left open");

	/* Checks every inode's references. */
	for (index = 0; index < node_count; index++) {
		references = refcount_load(&nodes[index].inode.i_refs);
		if (references != BASE_REFS)
			fail(label, "inode references differ");
	}

	/* Checks the credential and the directory descriptor. */
	references = refcount_load(&user.refs);
	if (references != BASE_REFS)
		fail(label, "credential references differ");
	references = refcount_load(&directory_file.f_refs);
	if (references != BASE_REFS)
		fail(label, "descriptor references differ");
}

/* Runs one call of the tables on a path, and reports its error. */
static int
run_call(
	enum operation operation,
	const char *path)
{
	uintptr_t args[6];
	struct socket *socket;
	struct stat status;
	intptr_t result;
	unsigned index;
	unsigned references;
	int flags;
	int error;

	kern_memset(args, 0, sizeof(args));

	/* Runs the handler the call reaches in the kernel. */
	switch (operation) {
	case OP_UNLINK:
		error = run_mutation(KERN_SYS_unlink, path, NULL);
		return error;
	case OP_RMDIR:
		error = run_mutation(KERN_SYS_rmdir, path, NULL);
		return error;
	case OP_MKDIR:
		args[0] = (uintptr_t)path;
		args[1] = 0755;
		result = sys_mutation_call(KERN_SYS_mkdir, args);
		break;
	case OP_RENAME_FROM:
		error = run_mutation(KERN_SYS_rename, path, "new");
		return error;
	case OP_RENAME_FROM_SLASHED:
		error = run_mutation(KERN_SYS_rename, path, "new/");
		return error;
	case OP_RENAME_ONTO:
		error = run_mutation(KERN_SYS_rename, "src", path);
		return error;
	case OP_RENAME_DIRECTORY_ONTO:
		error = run_mutation(KERN_SYS_rename, "srcdir", path);
		return error;
	case OP_RENAME_NOREPLACE:
		error = run_at(KERN_SYS_renameat2,
			       (uintptr_t)AT_FDCWD,
			       (uintptr_t)"src",
			       (uintptr_t)AT_FDCWD,
			       (uintptr_t)path,
			       RENAME_NOREPLACE);
		return error;
	case OP_LINK_FROM:
		args[0] = (uintptr_t)AT_FDCWD;
		args[1] = (uintptr_t)path;
		args[2] = (uintptr_t)AT_FDCWD;
		args[3] = (uintptr_t)"new";
		result = sys_linkat_call(args);
		break;
	case OP_LINK_ONTO:
		args[0] = (uintptr_t)AT_FDCWD;
		args[1] = (uintptr_t)"src";
		args[2] = (uintptr_t)AT_FDCWD;
		args[3] = (uintptr_t)path;
		result = sys_linkat_call(args);
		break;
	case OP_SYMLINK:
		args[0] = (uintptr_t)"t";
		args[1] = (uintptr_t)AT_FDCWD;
		args[2] = (uintptr_t)path;
		result = sys_symlinkat_call(args);
		break;
	case OP_MKFIFO:
		args[0] = (uintptr_t)AT_FDCWD;
		args[1] = (uintptr_t)path;
		args[2] = S_IFIFO | 0644;
		result = sys_mknodat_call(args);
		break;
	case OP_BIND:
		socket = calloc(1, SOCKET_ROOM);
		if (socket == NULL)
			abort();
		socket->family = AF_UNIX;
		error = run_bind(socket, path);
		free(socket);

		/* A bound socket holds its path; the test lets it go here. */
		if (error == 0) {
			for (index = 0; index < node_count; index++) {
				references = refcount_load(&nodes[index].inode.i_refs);
				if (nodes[index].inode.i_type == INODE_SOCKET && references == BASE_REFS + 1U) {
					inode_release(&nodes[index].inode);
					path_count--;
				}
			}
		}

		return error;
	case OP_STAT:
		args[0] = (uintptr_t)path;
		args[1] = (uintptr_t)&status;
		result = sys_stat_path_call(args, 0, 0);
		break;
	case OP_OPEN_CREATE:
	case OP_OPEN_EXCLUSIVE:
		flags = O_CREAT | O_WRONLY;
		if (operation == OP_OPEN_EXCLUSIVE)
			flags |= O_EXCL;
		args[0] = (uintptr_t)path;
		args[1] = (uintptr_t)flags;
		args[2] = 0644;
		result = sys_open_call(args, 0);

		/* A descriptor that was made is closed again. */
		if (result >= 0) {
			error = file_close(committed);
			committed = NULL;
			return error;
		}

		break;
	default:
		abort();
	}

	/* A handler reports an error as a negative number. */
	if (result < 0)
		return (int)-result;

	/* Succeeded. */
	return 0;
}

/* Checks a call's answer, the names it leaves and its balance. */
static void
check_call(
	const char *label,
	enum operation operation,
	const char *path,
	int expected,
	int changes)
{
	char before[PICTURE_MAX];
	char after[PICTURE_MAX];
	int difference;
	int error;

	/* Runs the call between two pictures of the names. */
	picture(before);
	error = run_call(operation, path);
	picture(after);
	difference = kern_strcmp(before, after);

	/* Checks the answer. */
	check_answer(label, error, expected);

	/* A refused call, a lookup and a rename onto itself leave every name. */
	if (error != 0 && difference != 0)
		fail(label, "a refused call changed the names");
	if (error == 0 && !changes && difference != 0)
		fail(label, "a call that changes nothing changed the names");
	if (error == 0 && changes && difference == 0)
		fail(label, "a successful call changed nothing");

	/* Checks that the call gave back what it took. */
	check_balance(label);
}

/* Checks the error a call reported. */
static void
check_answer(
	const char *label,
	int error,
	int expected)
{
	char detail[64];

	/* Reports both numbers when they differ. */
	if (error != expected) {
		(void)snprintf(detail, sizeof(detail), "error %d, expected %d", error, expected);
		fail(label, detail);
	}
}

/* Runs unlink, rmdir or rename, and reports its error. */
static int
run_mutation(
	uint32_t number,
	const char *old_path,
	const char *new_path)
{
	uintptr_t args[6];
	intptr_t result;

	/* Passes the paths as the call takes them. */
	kern_memset(args, 0, sizeof(args));
	args[0] = (uintptr_t)old_path;
	args[1] = (uintptr_t)new_path;
	result = sys_mutation_call(number, args);
	if (result < 0)
		return (int)-result;

	/* Succeeded. */
	return 0;
}

/* Runs one of the calls that take directory descriptors, and reports its error. */
static int
run_at(
	uint32_t number,
	uintptr_t first,
	uintptr_t second,
	uintptr_t third,
	uintptr_t fourth,
	uintptr_t fifth)
{
	uintptr_t args[6];
	struct stat status;
	intptr_t result;
	int error;

	/* Fills the arguments in the order the call takes them. */
	kern_memset(args, 0, sizeof(args));
	args[0] = first;
	args[1] = second;
	args[2] = third;
	args[3] = fourth;
	args[4] = fifth;

	/* Runs the handler of the call. */
	switch (number) {
	case KERN_SYS_linkat:
		result = sys_linkat_call(args);
		break;
	case KERN_SYS_symlinkat:
		result = sys_symlinkat_call(args);
		break;
	case KERN_SYS_mknodat:
		result = sys_mknodat_call(args);
		break;
	case KERN_SYS_fstatat:
		args[2] = (uintptr_t)&status;
		result = sys_stat_path_call(args, 1, 0);
		break;
	case KERN_SYS_openat:
		result = sys_open_call(args, 1);

		/* A descriptor that was made is closed again. */
		if (result >= 0) {
			error = file_close(committed);
			committed = NULL;
			return error;
		}

		break;
	default:
		result = sys_mutation_at_call(number, args);
		break;
	}

	/* A handler reports an error as a negative number. */
	if (result < 0)
		return (int)-result;

	/* Succeeded. */
	return 0;
}

/* Runs every row over every form of the last name. */
static void
test_tables(void)
{
	char label[96];
	unsigned row;
	unsigned column;
	int changes;

	/* Runs each call on each form from a fresh tree. */
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (column = 0; column < COLUMN_COUNT; column++) {
			fresh();
			(void)snprintf(label, sizeof(label), "%s P=%s", rows[row].label, columns[column]);

			/* A lookup changes nothing, nor does an O_CREAT open of the file. */
			changes = 1;
			if (rows[row].operation == OP_STAT)
				changes = 0;
			else if (rows[row].operation == OP_OPEN_CREATE && column == COLUMN_FILE)
				changes = 0;

			check_call(label, rows[row].operation, columns[column], rows[row].expected[column], changes);
		}
	}
}

/* Runs every row over the names that have no last name. */
static void
test_specials(void)
{
	char label[96];
	unsigned row;
	unsigned index;

	/* Runs each call on each of them from a fresh tree. */
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (index = 0; index < sizeof(specials) / sizeof(specials[0]); index++) {
			fresh();
			(void)snprintf(label, sizeof(label), "%s P=%s", rows[row].label, specials[index]);
			check_call(label, rows[row].operation, specials[index], rows[row].special, 0);
		}
	}
}

/* Renames a file onto its own names, with and without a slash. */
static void
test_hard_links(void)
{
	static const struct {
		const char *old_path;
		const char *new_path;
		int expected;
	} cases[] = {
		{ "file", "file/", ENOTDIR },
		{ "file/", "file", ENOTDIR },
		{ "file", "file", 0 },
		{ "file", "hard/", ENOTDIR },
		{ "hard", "file/", ENOTDIR },
		{ "file", "hard", 0 },
		{ "dir", "dir/", 0 }
	};
	char label[96];
	char before[PICTURE_MAX];
	char after[PICTURE_MAX];
	unsigned index;
	int difference;
	int error;

	/* A slash is refused before "the same file" answers success. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		(void)snprintf(label, sizeof(label), "rename(%s,%s)", cases[index].old_path, cases[index].new_path);
		picture(before);
		error = run_mutation(KERN_SYS_rename, cases[index].old_path, cases[index].new_path);
		picture(after);
		difference = kern_strcmp(before, after);
		check_answer(label, error, cases[index].expected);
		if (difference != 0)
			fail(label, "the names changed");
		check_balance(label);
	}
}

/* Renames a file onto its own names where the caller may not change the directory, or the mount may not be. */
static void
test_same_file_permission(void)
{
	static const struct {
		const char *old_path;
		const char *new_path;
		unsigned flags;
		int unwritable;
		int sticky;
		int read_only;
	} cases[] = {
		{ "file", "file", 0, 0, 0, EROFS },
		{ "file", "hard", 0, 0, 0, EROFS },
		{ "hard", "file", 0, 0, 0, EROFS },
		{ "dir", "dir", 0, 0, 0, EROFS },
		{ "dir/", "dir/", 0, 0, 0, EROFS },
		{ "ldir", "ldir", 0, 0, 0, EROFS },
		{ "file/", "file", 0, ENOTDIR, ENOTDIR, EROFS },
		{ "file", "file/", 0, ENOTDIR, ENOTDIR, EROFS },
		{ "file", "file", RENAME_NOREPLACE, EEXIST, EEXIST, EROFS },
		{ "file", "hard", RENAME_NOREPLACE, EEXIST, EEXIST, EROFS },
		{ "file", "src", 0, EACCES, EPERM, EROFS },
		{ "file", "none", 0, EACCES, EPERM, EROFS },
		{ "dir", "srcdir", 0, EACCES, EPERM, EROFS }
	};
	char label[96];
	char before[PICTURE_MAX];
	char after[PICTURE_MAX];
	unsigned index;
	unsigned place;
	unsigned node;
	int difference;
	int expected;
	int error;

	/* Runs each rename in each place from a fresh tree. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (place = 0; place < 3; place++) {
			fresh();
			if (place == 0) {
				/* The caller may only search and read the directory. */
				expected = cases[index].unwritable;
				work->inode.i_mode = 0555;
			} else if (place == 1) {
				/* The directory is sticky, and it and all in it are another user's. */
				expected = cases[index].sticky;
				work->inode.i_mode = 01777;
				for (node = 0; node < node_count; node++)
					nodes[node].inode.i_uid = user.euid + 1;
			} else {
				/* The mount is read-only. */
				expected = cases[index].read_only;
				test_mount.m_flags |= MOUNT_READ_ONLY;
			}

			/* Runs the rename between two pictures of the names. */
			(void)snprintf(label, sizeof(label), "place %u rename(%s,%s,%u)", place, cases[index].old_path, cases[index].new_path, cases[index].flags);
			picture(before);
			error = run_at(KERN_SYS_renameat2,
				       (uintptr_t)AT_FDCWD,
				       (uintptr_t)cases[index].old_path,
				       (uintptr_t)AT_FDCWD,
				       (uintptr_t)cases[index].new_path,
				       cases[index].flags);
			picture(after);
			difference = kern_strcmp(before, after);

			/* No case changes a name, the ones that succeed included. */
			check_answer(label, error, expected);
			if (difference != 0)
				fail(label, "the names changed");
			check_balance(label);
		}
	}
}

/* Finds a name as its directory takes it: in any case where it folds them. */
static struct entry *
name_find(
	const struct node *directory,
	const char *name,
	size_t length)
{
	struct entry *entry;
	unsigned index;
	size_t at;
	int left;
	int right;

	/* The name spelled the same is the one asked for. */
	entry = entry_find(directory, name, length);
	if (entry != NULL || directory->inode.i_op != &fold_operations)
		return entry;

	/* Else one that differs in the case of its letters alone. */
	for (index = 0; index < entry_count; index++) {
		if (!entries[index].linked || entries[index].directory != directory)
			continue;
		if (kern_strlen(entries[index].name) != length)
			continue;

		for (at = 0; at < length; at++) {
			left = entries[index].name[at];
			if (left >= 'A' && left <= 'Z')
				left += 'a' - 'A';
			right = name[at];
			if (right >= 'A' && right <= 'Z')
				right += 'a' - 'A';
			if (left != right)
				break;
		}

		if (at == length)
			return &entries[index];
	}

	/* The name is not there. */
	return NULL;
}

/* Looks a name up in any case. */
static int
op_fold_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	struct entry *entry;

	/* Finds the name, and gives the caller a reference to its object. */
	entry = name_find((struct node *)(uintptr_t)directory, name->cn_nameptr, name->cn_namelen);
	if (entry == NULL)
		return ENOENT;
	inode_ref(&entry->node->inode);
	*result = &entry->node->inode;

	/* Succeeded. */
	return 0;
}

/* A rename that only changes the case of a name, with and without a folding directory. */
static void
test_respelling(void)
{
	static const struct {
		const char *old_path;
		const char *new_path;
		unsigned flags;
		int folds;
		int place;
		int expected;
		const char *spelled;
	} cases[] = {
		{ "src", "SRC", 0, 1, 0, 0, "SRC" },
		{ "src", "SRC", RENAME_NOREPLACE, 1, 0, 0, "SRC" },
		{ "SRC", "Src", 0, 1, 0, 0, "Src" },
		{ "srcdir", "SrcDir", 0, 1, 0, 0, "SrcDir" },
		{ "srcdir", "SRCDIR/", 0, 1, 0, 0, "SRCDIR" },
		{ "src", "SRC/", 0, 1, 0, ENOTDIR, "src" },
		{ "src", "SRC", 0, 1, 1, EACCES, "src" },
		{ "src", "SRC", RENAME_NOREPLACE, 1, 1, EACCES, "src" },
		{ "src", "src", 0, 1, 1, 0, "src" },
		{ "src", "SRC", 0, 1, 2, EPERM, "src" },
		{ "src", "SRC", 0, 1, 3, EROFS, "src" },
		{ "file", "File", 0, 0, 0, 0, "File" },
		{ "file", "File", 0, 0, 1, 0, "File" },
		{ "file", "File", RENAME_NOREPLACE, 0, 0, EEXIST, "File" },
		{ "file", "File", 0, 0, 3, EROFS, "File" }
	};
	const char *leaf;
	struct entry *entry;
	struct entry *other;
	struct node *node;
	char label[96];
	char before[PICTURE_MAX];
	char after[PICTURE_MAX];
	unsigned index;
	unsigned at;
	int difference;
	int changed;
	int error;

	/* Runs each rename from a fresh tree. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		if (cases[index].folds) {
			work->inode.i_op = &fold_operations;
		} else {
			/* Two hard links whose names differ in case alone. */
			node = entry_find(work, "file", 4)->node;
			entry_add(work, node, "File", 4);
			node->inode.i_linkcount = 3;
		}

		if (cases[index].place == 1) {
			/* The caller may only search and read the directory. */
			work->inode.i_mode = 0555;
		} else if (cases[index].place == 2) {
			/* The directory is sticky, and it and all in it are another user's. */
			work->inode.i_mode = 01777;
			for (at = 0; at < node_count; at++)
				nodes[at].inode.i_uid = user.euid + 1;
		} else if (cases[index].place == 3) {
			/* The mount is read-only. */
			test_mount.m_flags |= MOUNT_READ_ONLY;
		}

		/* Runs the rename between two pictures of the names. */
		(void)snprintf(label, sizeof(label), "respell %u rename(%s,%s,%u)", index, cases[index].old_path, cases[index].new_path, cases[index].flags);
		picture(before);
		error = run_at(KERN_SYS_renameat2,
			       (uintptr_t)AT_FDCWD,
			       (uintptr_t)cases[index].old_path,
			       (uintptr_t)AT_FDCWD,
			       (uintptr_t)cases[index].new_path,
			       cases[index].flags);
		picture(after);
		difference = kern_strcmp(before, after);
		check_answer(label, error, cases[index].expected);

		/* The names change only where a new spelling is written. */
		changed = error == 0 && cases[index].folds && kern_strcmp(cases[index].old_path, cases[index].new_path) != 0;
		if ((difference != 0) != changed)
			fail(label, "the names differ from what was asked");

		/* The name is there once, spelled as it has to be. */
		leaf = cases[index].spelled;
		entry = entry_find(work, leaf, kern_strlen(leaf));
		if (entry == NULL)
			fail(label, "the name is not spelled so");

		/* The other hard link stays. */
		other = entry_find(work, "file", 4);
		if (!cases[index].folds && other == NULL)
			fail(label, "the other link went");

		check_balance(label);
	}
}

/* Runs longer paths and repeated slashes. */
static void
test_repeated_slashes(void)
{
	static const struct {
		enum operation operation;
		const char *path;
		int expected;
	} cases[] = {
		{ OP_MKFIFO, "none//", ENOENT },
		{ OP_SYMLINK, "none//", ENOENT },
		{ OP_BIND, "none//", ENOENT },
		{ OP_UNLINK, "./file/", ENOTDIR },
		{ OP_UNLINK, "/work/file/", ENOTDIR },
		{ OP_UNLINK, "/work//file//", ENOTDIR },
		{ OP_UNLINK, "dir/../file/", ENOTDIR },
		{ OP_UNLINK, "//work/ldir//", ENOTDIR }
	};
	char label[96];
	unsigned index;

	/* Runs each from a fresh tree. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		(void)snprintf(label, sizeof(label), "path %s", cases[index].path);
		check_call(label, cases[index].operation, cases[index].path, cases[index].expected, 0);
	}
}

/* Runs what install does when its destination is a file named with a slash. */
static void
test_install(void)
{
	struct entry *entry;
	struct node *node;
	char before[PICTURE_MAX];
	char after[PICTURE_MAX];
	int difference;
	int error;

	/* Keeps the object the name stands for. */
	fresh();
	entry = entry_find(work, "file", 4);
	node = entry->node;
	picture(before);

	/* The removal is refused, and so is the exclusive creation that follows it. */
	error = run_call(OP_UNLINK, "file/");
	check_answer("install unlink(file/)", error, ENOTDIR);
	error = run_call(OP_OPEN_EXCLUSIVE, "file/");
	check_answer("install open(file/,O_CREAT|O_EXCL)", error, ENOTDIR);

	/* The file is the one that was there. */
	picture(after);
	difference = kern_strcmp(before, after);
	if (difference != 0)
		fail("install", "the names changed");
	entry = entry_find(work, "file", 4);
	if (entry == NULL || entry->node != node)
		fail("install", "the file is gone");
	check_balance("install");
}

/* Runs the calls relative to a directory descriptor, from another directory. */
static void
test_descriptor(void)
{
	static const struct {
		const char *label;
		uint32_t number;
		const char *first_path;
		const char *second_path;
		unsigned option;
		int expected;
	} cases[] = {
		{ "unlinkat(file/)", KERN_SYS_unlinkat, "file/", NULL, 0, ENOTDIR },
		{ "unlinkat(ldir/)", KERN_SYS_unlinkat, "ldir/", NULL, 0, ENOTDIR },
		{ "unlinkat(dir/,AT_REMOVEDIR)", KERN_SYS_unlinkat, "dir/", NULL, AT_REMOVEDIR, 0 },
		{ "mkdirat(none/)", KERN_SYS_mkdirat, "none/", NULL, 0, 0 },
		{ "renameat(file/,new)", KERN_SYS_renameat, "file/", "new", 0, ENOTDIR },
		{ "renameat(src,none/)", KERN_SYS_renameat, "src", "none/", 0, ENOTDIR },
		{ "renameat2(src,none/)", KERN_SYS_renameat2, "src", "none/", RENAME_NOREPLACE, ENOTDIR },
		{ "linkat(src,none/)", KERN_SYS_linkat, "src", "none/", 0, ENOENT },
		{ "symlinkat(t,none/)", KERN_SYS_symlinkat, "t", "none/", 0, ENOENT },
		{ "mknodat(none/)", KERN_SYS_mknodat, "none/", NULL, 0, ENOENT },
		{ "unlinkat(.)", KERN_SYS_unlinkat, ".", NULL, 0, EPERM },
		{ "renameat2(src,.)", KERN_SYS_renameat2, "src", ".", RENAME_NOREPLACE, EEXIST },
		{ "linkat(src,.)", KERN_SYS_linkat, "src", ".", 0, EEXIST },
		{ "linkat(src,none/.)", KERN_SYS_linkat, "src", "none/.", 0, ENOENT },
		{ "symlinkat(t,dir/..)", KERN_SYS_symlinkat, "t", "dir/..", 0, EEXIST },
		{ "mknodat(..)", KERN_SYS_mknodat, "..", NULL, 0, EEXIST },
		{ "fstatat(file/)", KERN_SYS_fstatat, "file/", NULL, 0, ENOTDIR },
		{ "openat(none/,O_CREAT)", KERN_SYS_openat, "none/", NULL, O_CREAT | O_WRONLY, ENOENT }
	};
	uintptr_t first;
	uintptr_t second;
	uintptr_t descriptor;
	unsigned index;
	int error;

	descriptor = 7;

	/* Runs each from a fresh tree with the caller in the root directory. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		cwd.cwd.p_inode = &root->inode;
		first = (uintptr_t)cases[index].first_path;
		second = (uintptr_t)cases[index].second_path;

		/* Lays the arguments out the way the call takes them. */
		switch (cases[index].number) {
		case KERN_SYS_unlinkat:
			error = run_at(cases[index].number, descriptor, first, cases[index].option, 0, 0);
			break;
		case KERN_SYS_mkdirat:
			error = run_at(cases[index].number, descriptor, first, 0755, 0, 0);
			break;
		case KERN_SYS_renameat:
		case KERN_SYS_renameat2:
			error = run_at(cases[index].number, descriptor, first, descriptor, second, cases[index].option);
			break;
		case KERN_SYS_linkat:
			error = run_at(cases[index].number, descriptor, first, descriptor, second, 0);
			break;
		case KERN_SYS_symlinkat:
			error = run_at(cases[index].number, first, descriptor, second, 0, 0);
			break;
		case KERN_SYS_mknodat:
			error = run_at(cases[index].number, descriptor, first, S_IFIFO | 0644, 0, 0);
			break;
		case KERN_SYS_fstatat:
			error = run_at(cases[index].number, descriptor, first, 0, 0, 0);
			break;
		default:
			error = run_at(cases[index].number, descriptor, first, cases[index].option, 0644, 0);
			break;
		}

		check_answer(cases[index].label, error, cases[index].expected);
		check_balance(cases[index].label);
	}
}

/* Checks that a directory that may not be written answers before the slash. */
static void
test_refusals(void)
{
	static const struct {
		const char *label;
		enum operation operation;
		const char *path;
	} cases[] = {
		{ "unlink(file/)", OP_UNLINK, "file/" },
		{ "unlink(ldir/)", OP_UNLINK, "ldir/" },
		{ "rename(file/,new)", OP_RENAME_FROM, "file/" },
		{ "rename(src,none/)", OP_RENAME_ONTO, "none/" },
		{ "link(src,none/)", OP_LINK_ONTO, "none/" },
		{ "symlink(t,none/)", OP_SYMLINK, "none/" },
		{ "mkfifo(none/)", OP_MKFIFO, "none/" },
		{ "bind(none/)", OP_BIND, "none/" }
	};
	char label[96];
	unsigned index;

	/* A directory the caller may not write is EACCES. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		work->inode.i_mode = 0555;
		(void)snprintf(label, sizeof(label), "unwritable %s", cases[index].label);
		check_call(label, cases[index].operation, cases[index].path, EACCES, 0);
	}

	/* A read-only mount is EROFS. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fresh();
		test_mount.m_flags |= MOUNT_READ_ONLY;
		(void)snprintf(label, sizeof(label), "read-only %s", cases[index].label);
		check_call(label, cases[index].operation, cases[index].path, EROFS, 0);
	}

	/* A name another file system is mounted on is EBUSY. */
	fresh();
	(void)object_make(work, INODE_DIR, "mnt", NULL);
	mounted_name = "mnt";
	check_call("mounted unlink(mnt/)", OP_UNLINK, "mnt/", EBUSY, 0);
}

/* Changes names just before the transaction of a call. */
static void
test_races(void)
{
	check_race("dir becomes a file under unlink(dir/)", "dir", "dir", INODE_REG, OP_UNLINK, "dir/", ENOTDIR);
	check_race("file becomes a directory under unlink(file/)", "file", "file", INODE_DIR, OP_UNLINK, "file/", EPERM);
	check_race("file goes under unlink(file/)", "file", NULL, INODE_REG, OP_UNLINK, "file/", ENOENT);
	check_race("dir becomes a file under rename(dir/,new)", "dir", "dir", INODE_REG, OP_RENAME_FROM, "dir/", ENOTDIR);
	check_race("new becomes a directory under rename(src,new/)", NULL, "new", INODE_DIR, OP_RENAME_ONTO, "new/", EISDIR);
	check_race("new becomes a file under rename(src,new/)", NULL, "new", INODE_REG, OP_RENAME_ONTO, "new/", ENOTDIR);
	check_race("none is made under link(src,none/)", NULL, "none", INODE_REG, OP_LINK_ONTO, "none/", EEXIST);
	check_race("none is made under symlink(t,none/)", NULL, "none", INODE_REG, OP_SYMLINK, "none/", EEXIST);
	check_race("none is made under bind(none/)", NULL, "none", INODE_REG, OP_BIND, "none/", EADDRINUSE);
	check_race("dir goes under mkfifo(dir/)", "dir", NULL, INODE_REG, OP_MKFIFO, "dir/", ENOENT);
}

/* Runs a call with another process changing a name before its transaction. */
static void
check_race(
	const char *label,
	const char *remove,
	const char *make,
	enum inode_type type,
	enum operation operation,
	const char *path,
	int expected)
{
	char after[PICTURE_MAX];
	int difference;
	int error;

	/* Arms the other process and runs the call. */
	fresh();
	race_armed = 1;
	race_remove = remove;
	race_make = make;
	race_type = type;
	error = run_call(operation, path);

	/* The refusal leaves what the other process left. */
	check_answer(label, error, expected);
	if (race_armed) {
		fail(label, "no transaction began");
	} else {
		picture(after);
		difference = kern_strcmp(raced, after);
		if (difference != 0)
			fail(label, "a refused call changed the names");
	}

	check_balance(label);
}

/* Runs the calls that ask for a free name, and unlink, over longer paths that end in . or .. */
static void
test_dot_paths(void)
{
	static const struct {
		const char *path;
		int missing;
	} paths[] = {
		{ "dir/.", 0 },
		{ "dir/..", 0 },
		{ "dir/./", 0 },
		{ "ldir/.", 0 },
		{ "/work/.", 0 },
		{ "none/.", ENOENT },
		{ "none/..", ENOENT },
		{ "dangle/.", ENOENT },
		{ "file/.", ENOTDIR },
		{ "file/../", ENOTDIR }
	};
	static const struct {
		const char *label;
		enum operation operation;
		int taken;
	} calls[] = {
		{ "mkdir", OP_MKDIR, EEXIST },
		{ "link", OP_LINK_ONTO, EEXIST },
		{ "symlink", OP_SYMLINK, EEXIST },
		{ "mkfifo", OP_MKFIFO, EEXIST },
		{ "bind", OP_BIND, EADDRINUSE },
		{ "renameat2", OP_RENAME_NOREPLACE, EEXIST },
		{ "unlink", OP_UNLINK, EPERM }
	};
	char label[96];
	unsigned call;
	unsigned index;
	int expected;

	/* Runs each call on each path from a fresh tree. */
	for (call = 0; call < sizeof(calls) / sizeof(calls[0]); call++) {
		for (index = 0; index < sizeof(paths) / sizeof(paths[0]); index++) {
			fresh();
			(void)snprintf(label, sizeof(label), "%s P=%s", calls[call].label, paths[index].path);

			/* A path that resolves is taken; any other has the lookup's error. */
			expected = paths[index].missing;
			if (expected == 0)
				expected = calls[call].taken;
			check_call(label, calls[call].operation, paths[index].path, expected, 0);
		}

		/* The name is taken whether or not the directory may be written. */
		fresh();
		work->inode.i_mode = 0555;
		(void)snprintf(label, sizeof(label), "unwritable %s P=.", calls[call].label);
		check_call(label, calls[call].operation, ".", calls[call].taken, 0);
	}
}

/* Runs the calls that make a name where the directory or the mount may not be changed. */
static void
test_taken_names(void)
{
	static const struct {
		const char *path;
		int taken;
	} paths[] = {
		{ "file", 1 },
		{ "file/", 1 },
		{ "dir", 1 },
		{ "dir/", 1 },
		{ "ldir", 1 },
		{ "dangle", 1 },
		{ "none", 0 }
	};
	static const struct {
		const char *label;
		enum operation operation;
		int taken;
		int taken_read_only;
	} calls[] = {
		{ "mkdir", OP_MKDIR, EEXIST, EEXIST },
		{ "link", OP_LINK_ONTO, EEXIST, EEXIST },
		{ "symlink", OP_SYMLINK, EEXIST, EEXIST },
		{ "mkfifo", OP_MKFIFO, EEXIST, EEXIST },
		{ "bind", OP_BIND, EADDRINUSE, EADDRINUSE },
		{ "renameat2", OP_RENAME_NOREPLACE, EEXIST, EROFS },
		{ "rename", OP_RENAME_ONTO, EACCES, EROFS }
	};
	char label[96];
	unsigned call;
	unsigned index;
	int expected;
	int error;

	/* Runs each call on each path from a fresh tree. */
	for (call = 0; call < sizeof(calls) / sizeof(calls[0]); call++) {
		for (index = 0; index < sizeof(paths) / sizeof(paths[0]); index++) {
			/* In a directory the caller may only search and read, a free name is EACCES. */
			fresh();
			work->inode.i_mode = 0555;
			(void)snprintf(label, sizeof(label), "unwritable %s P=%s", calls[call].label, paths[index].path);
			expected = EACCES;
			if (paths[index].taken)
				expected = calls[call].taken;
			check_call(label, calls[call].operation, paths[index].path, expected, 0);

			/* On a read-only mount, a free name is EROFS. */
			fresh();
			test_mount.m_flags |= MOUNT_READ_ONLY;
			(void)snprintf(label, sizeof(label), "read-only %s P=%s", calls[call].label, paths[index].path);
			expected = EROFS;
			if (paths[index].taken)
				expected = calls[call].taken_read_only;
			check_call(label, calls[call].operation, paths[index].path, expected, 0);
		}
	}

	/* A directory is never linked, but a taken new name is said first. */
	fresh();
	error = run_at(KERN_SYS_linkat, (uintptr_t)AT_FDCWD, (uintptr_t)"srcdir", (uintptr_t)AT_FDCWD, (uintptr_t)"file", 0);
	check_answer("link(srcdir,file)", error, EEXIST);
	check_balance("link(srcdir,file)");

	/* A free new name leaves only the directory to refuse. */
	fresh();
	error = run_at(KERN_SYS_linkat, (uintptr_t)AT_FDCWD, (uintptr_t)"srcdir", (uintptr_t)AT_FDCWD, (uintptr_t)"none", 0);
	check_answer("link(srcdir,none)", error, EPERM);
	check_balance("link(srcdir,none)");
}

/* Runs every call in a directory the caller may write but not search: a taken and a free name are the same EACCES. */
static void
test_unsearchable(void)
{
	static const struct {
		const char *label;
		enum operation operation;
	} calls[] = {
		{ "unlink", OP_UNLINK },
		{ "rmdir", OP_RMDIR },
		{ "mkdir", OP_MKDIR },
		{ "rename from", OP_RENAME_FROM },
		{ "rename onto", OP_RENAME_ONTO },
		{ "renameat2", OP_RENAME_NOREPLACE },
		{ "link from", OP_LINK_FROM },
		{ "link", OP_LINK_ONTO },
		{ "symlink", OP_SYMLINK },
		{ "mkfifo", OP_MKFIFO },
		{ "bind", OP_BIND },
		{ "stat", OP_STAT },
		{ "open(O_CREAT)", OP_OPEN_CREATE },
		{ "open(O_CREAT|O_EXCL)", OP_OPEN_EXCLUSIVE }
	};
	static const char *const paths[] = { "dir/in", "dir/none", "ldir/in", "ldir/none", "dir//in" };
	char label[96];
	struct entry *entry;
	unsigned call;
	unsigned index;

	/* Runs each call on each path from a fresh tree. */
	for (call = 0; call < sizeof(calls) / sizeof(calls[0]); call++) {
		for (index = 0; index < sizeof(paths) / sizeof(paths[0]); index++) {
			fresh();

			/* Puts one file into the directory, then takes the search permission away. */
			entry = entry_find(work, "dir", 3);
			if (entry == NULL)
				abort();
			(void)object_make(entry->node, INODE_REG, "in", NULL);
			entry->node->inode.i_mode = 0666;

			/* The answer does not depend on the name. */
			(void)snprintf(label, sizeof(label), "unsearchable %s P=%s", calls[call].label, paths[index]);
			check_call(label, calls[call].operation, paths[index], EACCES, 0);
		}
	}
}

/* Runs calls on names below a mount, with the root of the mount or the directory it covers not searchable. */
static void
test_mount_boundary(void)
{
	static const struct {
		const char *label;
		enum operation operation;
		int taken;
		int missing;
	} calls[] = {
		{ "unlink", OP_UNLINK, 0, ENOENT },
		{ "mkdir", OP_MKDIR, EEXIST, 0 },
		{ "rename from", OP_RENAME_FROM, 0, ENOENT },
		{ "link", OP_LINK_ONTO, EEXIST, 0 },
		{ "bind", OP_BIND, EADDRINUSE, 0 }
	};
	static const struct {
		const char *path;
		int taken;
	} paths[] = {
		{ "mp/in", 1 },
		{ "mp//in", 1 },
		{ "mp/./in", 1 },
		{ "mp/../file", 1 },
		{ "lmp/in", 1 },
		{ "slmp/in", 1 },
		{ "/work/mp/in", 1 },
		{ "mp/none", 0 }
	};
	char label[96];
	struct node *covered;
	unsigned call;
	unsigned index;
	int expected;

	/* Runs each call on each path twice, each time from a fresh tree. */
	for (call = 0; call < sizeof(calls) / sizeof(calls[0]); call++) {
		for (index = 0; index < sizeof(paths) / sizeof(paths[0]); index++) {
			expected = calls[call].missing;
			if (paths[index].taken)
				expected = calls[call].taken;

			/* The covered directory is not looked into, so its permission says nothing. */
			fresh();
			covered = mount_make();
			covered->inode.i_mode = 0666;
			(void)snprintf(label, sizeof(label), "covered unsearchable %s P=%s", calls[call].label, paths[index].path);
			check_call(label, calls[call].operation, paths[index].path, expected, 1);

			/* The root of the mount is, also on the way out of it. */
			fresh();
			(void)mount_make();
			crossed_root->inode.i_mode = 0666;
			(void)snprintf(label, sizeof(label), "mount unsearchable %s P=%s", calls[call].label, paths[index].path);
			check_call(label, calls[call].operation, paths[index].path, EACCES, 0);
		}
	}
}

/* Mounts a file system that holds one file on "mp", with symbolic links to it, and reports the covered directory. */
static struct node *
mount_make(void)
{
	struct node *covered;

	/* The name, and two links that lead through it. */
	covered = object_make(work, INODE_DIR, "mp", NULL);
	(void)object_make(work, INODE_SYMLINK, "lmp", "mp");
	(void)object_make(work, INODE_SYMLINK, "slmp", "/work/mp/");

	/* The root has a name of its own only for the pictures to show what is in it. */
	crossed_root = object_make(root, INODE_DIR, "mproot", NULL);
	(void)object_make(crossed_root, INODE_REG, "in", NULL);

	/* Reports the directory that is covered. */
	return covered;
}

/* Binds a socket to a path as the caller, and reports the error. */
static int
run_bind(
	struct socket *socket,
	const char *path)
{
	struct sockaddr_un address;
	int error;

	/* Passes the path in the address the call takes. */
	kern_memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	kern_strcpy(address.sun_path, path);
	error = unix_socket_bind_path(socket,
				      &cwd,
				      &user,
				      022,
				      (struct sockaddr *)&address,
				      sizeof(address));

	/* Reports what the bind answered. */
	return error;
}

/* Binds one socket to one path after another; a refusal leaves it unbound. */
static void
test_bind_again(void)
{
	static const struct {
		const char *path;
		int expected;
	} cases[] = {
		{ "file", EADDRINUSE },
		{ ".", EADDRINUSE },
		{ "/", EADDRINUSE },
		{ "dir/..", EADDRINUSE },
		{ "none/.", ENOENT },
		{ "file/.", ENOTDIR },
		{ "", EINVAL },
		{ "none", 0 },
		{ "other", EINVAL },
		{ "file", EINVAL }
	};
	char label[96];
	struct socket *socket;
	struct entry *entry;
	unsigned index;
	int error;

	/* Makes the one socket. */
	fresh();
	socket = calloc(1, SOCKET_ROOM);
	if (socket == NULL)
		abort();
	socket->family = AF_UNIX;

	/* Binds it to each path in turn. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)snprintf(label, sizeof(label), "bind again P=%s", cases[index].path);
		error = run_bind(socket, cases[index].path);
		check_answer(label, error, cases[index].expected);
	}

	/* The bound socket holds its path; the test lets it go here. */
	entry = entry_find(work, "none", 4);
	if (entry == NULL) {
		fail("bind again", "no socket file");
	} else {
		inode_release(&entry->node->inode);
		path_count--;
	}

	/* Checks that nothing else is kept. */
	free(socket);
	check_balance("bind again");
}
