/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs an open that creates, over symbolic links, on the host.
 *
 * The kernel sources src/kern/vfs/file.c and src/kern/vfs/namei.c are
 * included, so the open and the pathname lookup it uses run as they are
 * built.  What they call outside the two files is replaced by a small file
 * system in memory: directories, regular files and symbolic links on two
 * mounts, the second of which can be read-only and folds letter case.
 *
 * It checks where O_CREAT makes the file when the last name is a symbolic
 * link whose target is missing (relative, absolute, chained, across a mount,
 * inside a changed root), which errors leave nothing behind, that O_EXCL and
 * O_NOFOLLOW do not follow the link, and what happens when another process
 * changes the names between the lookup and the creation.  After every open
 * the references, the path buffers and the transactions must balance.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -fsanitize=address,undefined \
 *      -ffunction-sections -fdata-sections \
 *      tests/file-open-create-host-test.c -Wl,--gc-sections \
 *      -o build/tmp/file-open-create-host-test
 *   build/tmp/file-open-create-host-test
 *
 * The last line is "file-open-create-host-test: PASS".
 */

#include "../src/kern/vfs/file.c"
#include "../src/kern/vfs/namei.c"

int printf(const char *, ...);
void abort(void);
void *calloc(unsigned long, unsigned long);
void *malloc(unsigned long);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (%s)\n", __FILE__,	\
			    __LINE__, #condition, current_case);	\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The most objects one test makes. */
#define NODE_MAX 96U

/* What a directory of the test refuses. */
#define REFUSE_WRITE 1U
#define REFUSE_SEARCH 2U

/* The permission bits every open asks for. */
#define OPEN_MODE 0604U

/* The name whose lookup fails with EIO, as on a failing disk. */
#define BAD_NAME "bad"

/*
 * One object of the file system in memory; it stays until the next reset.
 * created is set on a file an open made, and made_mode holds the mode that
 * creation asked for.
 */
struct node {
	struct inode inode;
	struct node *directory;
	char name[NAME_MAX + 1U];
	const char *target;
	unsigned refuse;
	int linked;
	int created;
	mode_t made_mode;
};

/* The case a failed check names. */
static const char *current_case = "setup";

/* Every object, in the order they were made. */
static struct node nodes[NODE_MAX];
static unsigned node_count;

/* The root mount and the one on /mnt. */
static struct mount root_mount_object;
static struct mount other_mount_object;
static struct node *root_node;
static struct node *work_node;
static struct node *mount_point_node;
static struct node *other_root_node;
static int other_read_only;

/* What an open took and has to give back. */
static int inode_refs;
static int mount_refs;
static int buffer_count;

/* The mount whose transaction is held, and how many have begun. */
static struct mount *transaction_mount;
static unsigned transaction_count;

/* What another process does just before the open's transaction begins. */
static void (*other_process)(void);

/* What another process does just after the open's transaction ends. */
static void (*other_process_after)(void);

/* The credential of the caller. */
static struct ucred user;

/* Truncations the opens asked for. */
static unsigned truncate_calls;

/* Tests a name of the given length against a node's. */
static int
name_is(const struct node *node, const char *name, size_t length, int fold)
{
	size_t i;
	char left;
	char right;

	if (kern_strlen(node->name) != length)
		return 0;
	for (i = 0; i < length; i++) {
		left = node->name[i];
		right = name[i];
		if (fold && left >= 'A' && left <= 'Z')
			left = (char)(left - 'A' + 'a');
		if (fold && right >= 'A' && right <= 'Z')
			right = (char)(right - 'A' + 'a');
		if (left != right)
			return 0;
	}
	return 1;
}

/* Finds a name in a directory. */
static struct node *
node_find(const struct node *directory, const char *name, size_t length, int fold)
{
	unsigned i;

	for (i = 0; i < node_count; i++) {
		if (nodes[i].linked &&
		    nodes[i].directory == directory &&
		    name_is(&nodes[i], name, length, fold))
			return &nodes[i];
	}
	return NULL;
}

/* Makes an object in a directory. */
static struct node *
node_make(struct node *directory, struct mount *mountp, enum inode_type type,
    const char *name, size_t length, const char *target)
{
	struct node *node;

	CHECK(node_count < NODE_MAX);
	CHECK(length <= NAME_MAX);
	node = &nodes[node_count++];
	kern_memset(node, 0, sizeof(*node));
	kern_memcpy(node->name, name, length);
	node->inode.i_type = type;
	node->inode.i_mount = mountp;
	node->inode.i_ino = node_count;
	node->directory = directory;
	node->target = target;
	node->linked = 1;
	return node;
}

/* Makes an object by its plain name on its directory's mount. */
static struct node *
make(struct node *directory, enum inode_type type, const char *name,
    const char *target)
{
	return node_make(directory, directory->inode.i_mount, type, name,
	    kern_strlen(name), target);
}

/* The node an inode belongs to: the inode is its first member. */
static struct node *
node_of(const struct inode *inode)
{
	return (struct node *)(uintptr_t)inode;
}

/*
 * What the two files call.  Locks, preemption and the page allocator have
 * nothing to do in one thread.
 */
unsigned long
spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }
int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{ (void)mutex; (void)rank; (void)name; return 0; }
void *
kern_calloc(unsigned long count, unsigned long size)
{ return calloc(count, size); }
void
kern_free(void *pointer)
{ free(pointer); }
void
kern_preempt_disable(void)
{ }
void
kern_preempt_enable(void)
{ }
int
hal_pmem_alloc(size_t size, size_t align, hal_physaddr_t *block)
{ (void)size; (void)align; (void)block; return HAL_ERR_NOMEM; }
void *
hal_pmem_to_kernel(hal_physaddr_t paddr)
{ return (void *)paddr; }
int
hal_pmem_free(hal_physaddr_t *block, size_t size)
{ (void)block; (void)size; return HAL_OK; }
const struct ucred *
cred_current(void)
{ return &user; }
int
cred_is_superuser(const struct ucred *cred)
{ return cred != NULL && cred->euid == 0; }
void
backing_claim_release(struct backing_claim *claim)
{ (void)claim; }
int
filedesc_get_file(struct filedesc *fd, int descriptor, struct file **result)
{ (void)fd; (void)descriptor; (void)result; return EBADF; }
int
inode_write_access_begin(struct inode *inode)
{ (void)inode; return 0; }
void
inode_write_access_end(struct inode *inode)
{ (void)inode; }
void
record_lock_release_file(struct file *file)
{ (void)file; }
struct thread *
thread_current(void)
{ return NULL; }

int
inode_truncate_limited_cred(struct inode *i, off_t size,
    uint64_t growth_limit, const struct ucred *cred, int *limit_exceeded)
{
	(void)i;
	(void)size;
	(void)growth_limit;
	(void)cred;
	(void)limit_exceeded;
	truncate_calls++;
	return 0;
}

char *
kern_path_buffer_get(void)
{
	buffer_count++;
	return malloc(KERN_PATH_BUFFER_BYTES);
}

void
kern_path_buffer_put(char *buffer)
{
	if (buffer == NULL)
		return;
	buffer_count--;
	free(buffer);
}

void
inode_release(struct inode *inode)
{
	CHECK(inode != NULL);
	inode_refs--;
}

void
path_init(struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

void
path_set(struct path *path, struct mount *mountp, struct inode *inode)
{
	path->p_mount = mountp;
	path->p_inode = inode;
	if (mountp != NULL)
		mount_refs++;
	if (inode != NULL)
		inode_refs++;
}

void
path_release(struct path *path)
{
	if (path->p_inode != NULL)
		inode_refs--;
	if (path->p_mount != NULL)
		mount_refs--;
	path_init(path);
}

int
path_equal(const struct path *left, const struct path *right)
{
	return left->p_mount == right->p_mount && left->p_inode == right->p_inode;
}

int
mount_lookup_child(const struct path *directory,
    const struct componentname *name, struct path *result)
{
	(void)name;
	if (directory->p_inode != &root_node->inode ||
	    !name_is(mount_point_node, name->cn_nameptr, name->cn_namelen, 0))
		return ENOENT;
	path_set(result, &other_mount_object, &other_root_node->inode);
	return 0;
}

int
mount_cross_path_parent(const struct path *current, struct path *result)
{
	if (current->p_inode != &other_root_node->inode)
		return ENOENT;
	path_set(result, &root_mount_object, &root_node->inode);
	return 0;
}

int
vfs_access(const struct inode *inode, const struct ucred *cred, int requested)
{
	unsigned refuse;

	(void)cred;
	refuse = node_of(inode)->refuse;
	if ((requested & X_OK) != 0 && (refuse & REFUSE_SEARCH) != 0)
		return EACCES;
	if ((requested & W_OK) != 0 && (refuse & REFUSE_WRITE) != 0)
		return EACCES;
	return 0;
}

int
inode_lookup(struct inode *directory, const struct componentname *name,
    struct inode **result)
{
	struct node *node;

	if (directory->i_type != INODE_DIR)
		return ENOTDIR;
	if (name->cn_namelen == sizeof(BAD_NAME) - 1U &&
	    kern_memcmp(name->cn_nameptr, BAD_NAME, sizeof(BAD_NAME) - 1U) == 0)
		return EIO;
	if (name->cn_namelen == 2 && name->cn_nameptr[0] == '.' &&
	    name->cn_nameptr[1] == '.')
		node = node_of(directory)->directory;
	else
		node = node_find(node_of(directory), name->cn_nameptr,
		    name->cn_namelen, 0);
	if (node == NULL)
		return ENOENT;
	inode_refs++;
	*result = &node->inode;
	return 0;
}

ssize_t
inode_readlink(struct inode *inode, char *buffer, size_t size)
{
	size_t length;

	length = kern_strlen(node_of(inode)->target);
	CHECK(length <= size);
	kern_memcpy(buffer, node_of(inode)->target, length);
	return (ssize_t)length;
}

/* Only the second mount folds case; the transaction must be its own. */
int
inode_lookup_casefold(struct inode *directory,
    const struct componentname *name, struct inode **result)
{
	struct node *node;

	CHECK(transaction_mount == directory->i_mount);
	if (directory->i_mount != &other_mount_object)
		return EOPNOTSUPP;
	node = node_find(node_of(directory), name->cn_nameptr, name->cn_namelen, 1);
	if (node == NULL)
		return ENOENT;
	inode_refs++;
	*result = &node->inode;
	return 0;
}

int
inode_creation_request_system(enum inode_type type, mode_t mode, uid_t uid,
    gid_t gid, dev_t rdev, struct inode_creation_request *request)
{
	(void)uid;
	(void)gid;
	(void)rdev;
	request->type = type;
	request->mode = mode;
	return 0;
}

int
inode_creation_request_user(struct inode *parent, const struct ucred *cred,
    enum inode_type type, mode_t mode, dev_t rdev, void *special,
    struct inode_creation_request *request)
{
	(void)rdev;
	(void)special;
	CHECK(transaction_mount == parent->i_mount);
	request->type = type;
	request->mode = mode;
	return vfs_access(parent, cred, W_OK | X_OK);
}

int
inode_create(struct inode *i, const struct componentname *n,
    const struct inode_creation_request *request, struct inode **r)
{
	struct node *node;

	/* The creation is inside the transaction of the directory's own mount. */
	CHECK(transaction_mount == i->i_mount);
	CHECK(request->type == INODE_REG);
	if (i->i_mount == &other_mount_object && other_read_only)
		return EROFS;
	if (!node_of(i)->linked)
		return ENOENT;
	if (node_find(node_of(i), n->cn_nameptr, n->cn_namelen, 0) != NULL)
		return EEXIST;
	node = node_make(node_of(i), i->i_mount, INODE_REG, n->cn_nameptr,
	    n->cn_namelen, NULL);
	node->created = 1;
	node->made_mode = request->mode;
	inode_refs++;
	*r = &node->inode;
	return 0;
}

/* Another process runs between the lookup and the transaction. */
void
mount_vfs_transaction_enter(struct mount *mountp)
{
	CHECK(transaction_mount == NULL);
	if (other_process != NULL)
		other_process();
	transaction_mount = mountp;
	transaction_count++;
}

void
mount_vfs_transaction_leave(struct mount *mountp)
{
	CHECK(transaction_mount == mountp);
	transaction_mount = NULL;
	if (other_process_after != NULL)
		other_process_after();
}

/* The table and the chunks the pool of open files is given. */
static void *
test_alloc(size_t size)
{ return calloc(1, size); }

static void *
test_chunk_alloc(hal_physaddr_t *paddr)
{
	void *chunk;

	chunk = calloc(1, FILE_POOL_CHUNK * sizeof(struct file_pool_slot));
	*paddr = (hal_physaddr_t)chunk;
	return chunk;
}

static void
test_chunk_release(void *chunk, hal_physaddr_t paddr)
{ (void)paddr; free(chunk); }

/* Builds the tree every case starts from. */
static void
reset(void)
{
	struct node *directory;
	struct node *jail;

	node_count = 0;
	other_read_only = 0;
	other_process = NULL;
	other_process_after = NULL;
	transaction_mount = NULL;
	transaction_count = 0;
	truncate_calls = 0;
	inode_refs = 0;
	mount_refs = 0;
	buffer_count = 0;

	/* The two roots; a root is its own parent. */
	root_node = node_make(NULL, &root_mount_object, INODE_DIR, "", 0, NULL);
	root_node->directory = root_node;
	other_root_node = node_make(NULL, &other_mount_object, INODE_DIR, "", 0, NULL);
	other_root_node->directory = other_root_node;
	mount_point_node = make(root_node, INODE_DIR, "mnt", NULL);
	(void)make(other_root_node, INODE_REG, "readme", NULL);

	/* The working directory and what the links lead to. */
	work_node = make(root_node, INODE_DIR, "work", NULL);
	directory = make(work_node, INODE_DIR, "dir", NULL);
	(void)make(work_node, INODE_REG, "file", NULL);
	make(work_node, INODE_DIR, "locked", NULL)->refuse = REFUSE_WRITE;
	make(work_node, INODE_DIR, "sealed", NULL)->refuse = REFUSE_SEARCH;

	/* The links, each named after where it leads. */
	(void)make(work_node, INODE_SYMLINK, "to-new", "dir/new");
	(void)make(work_node, INODE_SYMLINK, "to-abs", "/work/dir/abs");
	(void)make(work_node, INODE_SYMLINK, "to-chain", "to-chain2");
	(void)make(work_node, INODE_SYMLINK, "to-chain2", "dir/near");
	(void)make(directory, INODE_SYMLINK, "near", "deep");
	(void)make(directory, INODE_SYMLINK, "back", "../over");
	(void)make(work_node, INODE_SYMLINK, "to-bare", "bare");
	(void)make(work_node, INODE_SYMLINK, "to-loop", "to-loop");
	(void)make(work_node, INODE_SYMLINK, "to-nodir", "nodir/x");
	(void)make(work_node, INODE_SYMLINK, "to-slash", "dir/new/");
	(void)make(work_node, INODE_SYMLINK, "to-dir", "dir");
	(void)make(work_node, INODE_SYMLINK, "to-file", "file");
	(void)make(work_node, INODE_SYMLINK, "to-under-file", "file/x");
	(void)make(work_node, INODE_SYMLINK, "to-empty", "");
	(void)make(work_node, INODE_SYMLINK, "to-locked", "locked/x");
	(void)make(work_node, INODE_SYMLINK, "to-sealed", "sealed/x");
	(void)make(work_node, INODE_SYMLINK, "to-mnt", "/mnt/x");
	(void)make(work_node, INODE_SYMLINK, "to-case", "/mnt/README");
	(void)make(work_node, INODE_SYMLINK, "to-above", "../../../../above");
	(void)make(work_node, INODE_SYMLINK, "to-dot", "nodir/.");
	(void)make(work_node, INODE_SYMLINK, "to-bad", "dir/" BAD_NAME);
	(void)make(other_root_node, INODE_SYMLINK, "out", "../work/dir/out");

	/* A directory a process has made its root. */
	jail = make(root_node, INODE_DIR, "jail", NULL);
	(void)make(jail, INODE_SYMLINK, "to-abs", "/inside");
	(void)make(jail, INODE_SYMLINK, "to-above", "../../above");
}

/* Fills a context with a root and a working directory. */
static void
context_set(struct cwdinfo *context, struct node *root, struct node *cwd)
{
	kern_memset(context, 0, sizeof(*context));
	context->root.p_mount = root->inode.i_mount;
	context->root.p_inode = &root->inode;
	context->cwd.p_mount = cwd->inode.i_mount;
	context->cwd.p_inode = &cwd->inode;
}

/* Everything an open took is given back when no file is open. */
static void
check_balance(void)
{
	CHECK(inode_refs == 0);
	CHECK(mount_refs == 0);
	CHECK(buffer_count == 0);
	CHECK(transaction_mount == NULL);
	CHECK(file_count() == 0U);
}

/*
 * Opens a path and checks the error, and the directory and the name of the
 * file that was opened.  A NULL directory leaves the object unchecked.
 */
static void
open_expect(struct cwdinfo *context, const char *path, int flags, int expect,
    const struct node *directory, const char *name)
{
	struct file *file;
	struct node *opened;
	int error;

	current_case = path;
	file = NULL;
	error = file_openat_cred(context, &user, path, flags, OPEN_MODE, &file);
	if (error != expect)
		printf("%s flags 0x%x: error %d, expected %d\n", path,
		    (unsigned)flags, error, expect);
	CHECK(error == expect);
	if (error == 0) {
		opened = node_of(file->f_inode);
		CHECK(file->f_path.p_inode == file->f_inode);
		CHECK(file->f_path.p_mount == file->f_inode->i_mount);
		CHECK(inode_refs == 1);
		CHECK(mount_refs == 1);
		if (opened->created)
			CHECK(opened->made_mode == OPEN_MODE);
		if (directory != NULL) {
			CHECK(opened->directory == directory);
			CHECK(kern_strcmp(opened->name, name) == 0);
		}

		path_release(&file->f_path);
		file_free(file);
	} else {
		CHECK(file == NULL);
	}

	check_balance();
}

/* Runs one open from /work on a fresh tree; made counts the files it adds. */
static void
one_open(const char *path, int flags, int expect, const char *directory,
    const char *name, unsigned made)
{
	struct cwdinfo context;
	const struct node *expected;
	unsigned before;

	reset();
	context_set(&context, root_node, work_node);
	expected = NULL;
	if (directory != NULL && kern_strcmp(directory, "/work") == 0)
		expected = work_node;
	else if (directory != NULL && kern_strcmp(directory, "/") == 0)
		expected = root_node;
	else if (directory != NULL && kern_strcmp(directory, "/mnt") == 0)
		expected = other_root_node;
	else if (directory != NULL)
		expected = node_find(work_node, directory,
		    kern_strlen(directory), 0);
	before = node_count;
	open_expect(&context, path, flags, expect, expected, name);
	CHECK(node_count - before == made);
}

/* O_CREAT alone makes the file at the end of the links. */
static void
test_create_through_links(void)
{
	const int create = O_WRONLY | O_CREAT;

	one_open("plain", create, 0, "/work", "plain", 1);
	one_open("dir/plain", create, 0, "dir", "plain", 1);
	one_open("to-new", create, 0, "dir", "new", 1);
	one_open("to-new", O_RDONLY | O_CREAT, 0, "dir", "new", 1);
	one_open("to-new", create | O_TRUNC, 0, "dir", "new", 1);
	CHECK(truncate_calls == 0U);
	one_open("./to-new", create, 0, "dir", "new", 1);
	one_open("/work/to-new", create, 0, "dir", "new", 1);
	one_open("to-abs", create, 0, "dir", "abs", 1);
	one_open("to-bare", create, 0, "/work", "bare", 1);

	/* A relative target starts in the directory of the link. */
	one_open("dir/near", create, 0, "dir", "deep", 1);
	one_open("dir/back", create, 0, "/work", "over", 1);
	one_open("to-chain", create, 0, "dir", "deep", 1);
	one_open("to-dir/near", create, 0, "dir", "deep", 1);

	/* The parent of the root is the root. */
	one_open("to-above", create, 0, "/", "above", 1);

	/* A link that leads somewhere opens what is there. */
	one_open("to-file", create, 0, "/work", "file", 0);
	one_open("to-file", create | O_TRUNC, 0, "/work", "file", 0);
	CHECK(truncate_calls == 1U);

	/* O_CREAT makes only regular files, so a directory there is refused. */
	one_open("dir", O_RDONLY | O_CREAT, EISDIR, NULL, NULL, 0);
	one_open("dir/", O_RDONLY | O_CREAT, EISDIR, NULL, NULL, 0);
	one_open(".", O_RDONLY | O_CREAT, EISDIR, NULL, NULL, 0);
	one_open("to-dir", O_RDONLY | O_CREAT, EISDIR, NULL, NULL, 0);
	one_open("to-dir", create, EISDIR, NULL, NULL, 0);

	/* Without it a directory opens for reading, as before. */
	one_open("dir", O_RDONLY, 0, "/work", "dir", 0);
	one_open("to-dir", O_RDONLY | O_DIRECTORY, 0, "/work", "dir", 0);
}

/* The checks and the creation are those of the mount the link leads to. */
static void
test_other_mount(void)
{
	struct cwdinfo context;
	unsigned before;

	one_open("to-mnt", O_WRONLY | O_CREAT, 0, "/mnt", "x", 1);
	one_open("/mnt/out", O_WRONLY | O_CREAT, 0, "dir", "out", 1);

	/* A name that differs in case is taken there. */
	one_open("to-case", O_WRONLY | O_CREAT, EEXIST, NULL, NULL, 0);

	/* The read-only mount refuses, though the link is on a writable one. */
	reset();
	other_read_only = 1;
	before = node_count;
	context_set(&context, root_node, work_node);
	open_expect(&context, "to-mnt", O_WRONLY | O_CREAT, EROFS, NULL, NULL);
	CHECK(node_count == before);

	/* And a link on the read-only mount leads out of it. */
	open_expect(&context, "/mnt/out", O_WRONLY | O_CREAT, 0,
	    node_find(work_node, "dir", 3, 0), "out");
	CHECK(node_count == before + 1U);
}

/* What cannot be made is refused, and nothing is left behind. */
static void
test_refusals(void)
{
	const int create = O_WRONLY | O_CREAT;

	one_open("to-nodir", create, ENOENT, NULL, NULL, 0);
	one_open("to-dot", create, ENOENT, NULL, NULL, 0);
	one_open("to-empty", create, ENOENT, NULL, NULL, 0);
	one_open("", create, ENOENT, NULL, NULL, 0);
	one_open("to-loop", create, ELOOP, NULL, NULL, 0);
	one_open("to-under-file", create, ENOTDIR, NULL, NULL, 0);
	one_open("to-locked", create, EACCES, NULL, NULL, 0);
	one_open("to-sealed", create, EACCES, NULL, NULL, 0);
	one_open("to-new", create | O_DIRECT, EINVAL, NULL, NULL, 0);
	one_open("to-new", create | O_DIRECTORY, EINVAL, NULL, NULL, 0);

	/* A lookup that fails has not found the name missing. */
	one_open(BAD_NAME, create, EIO, NULL, NULL, 0);
	one_open("dir/" BAD_NAME, create, EIO, NULL, NULL, 0);
	one_open("to-bad", create, EIO, NULL, NULL, 0);
	CHECK(transaction_count == 0U);

	/* A slash after a missing name asks for a directory. */
	one_open("fresh/", create, ENOENT, NULL, NULL, 0);
	one_open("to-new/", create, ENOENT, NULL, NULL, 0);
	one_open("to-slash", create, ENOENT, NULL, NULL, 0);
	one_open("file/", create, ENOTDIR, NULL, NULL, 0);
	one_open("to-file/", create, ENOTDIR, NULL, NULL, 0);
	one_open("dir/", create, EISDIR, NULL, NULL, 0);

	/* Without O_CREAT the missing end of a link stays missing. */
	one_open("to-new", O_RDONLY, ENOENT, NULL, NULL, 0);
	one_open("to-new", O_WRONLY, ENOENT, NULL, NULL, 0);
	one_open("to-new", O_RDWR | O_TRUNC, ENOENT, NULL, NULL, 0);
	one_open("plain", O_WRONLY, ENOENT, NULL, NULL, 0);

	/* A missing name is missing whatever its directory would let be made. */
	one_open("to-locked", O_WRONLY, ENOENT, NULL, NULL, 0);
	one_open("to-locked", O_RDWR | O_TRUNC, ENOENT, NULL, NULL, 0);
	one_open("to-case", O_WRONLY, ENOENT, NULL, NULL, 0);
}

/* O_EXCL and O_NOFOLLOW stop at the link. */
static void
test_not_followed(void)
{
	static const char *const links[] = {
		"to-new", "to-file", "to-dir", "to-loop", "to-nodir",
		"to-empty", "to-sealed", "to-mnt"
	};
	const int create = O_WRONLY | O_CREAT;
	unsigned i;

	for (i = 0; i < sizeof(links) / sizeof(links[0]); i++) {
		one_open(links[i], create | O_EXCL, EEXIST, NULL, NULL, 0);
		one_open(links[i], create | O_EXCL | O_NOFOLLOW, EEXIST, NULL,
		    NULL, 0);
		one_open(links[i], create | O_NOFOLLOW, ELOOP, NULL, NULL, 0);
	}

	/* A link before the last component is followed all the same. */
	one_open("to-dir/plain", create | O_EXCL, 0, "dir", "plain", 1);
	one_open("to-dir/plain", create | O_NOFOLLOW, 0, "dir", "plain", 1);
	one_open("plain", create | O_EXCL, 0, "/work", "plain", 1);
	one_open("file", create | O_EXCL, EEXIST, NULL, NULL, 0);
}

/* An absolute target and .. stay below the root of the process. */
static void
test_changed_root(void)
{
	struct cwdinfo context;
	struct node *jail;

	reset();
	jail = node_find(root_node, "jail", 4, 0);
	context_set(&context, jail, jail);
	open_expect(&context, "to-abs", O_WRONLY | O_CREAT, 0, jail, "inside");
	open_expect(&context, "/to-above", O_WRONLY | O_CREAT, 0, jail, "above");

	/* The context of an openat starts in its own directory. */
	reset();
	context_set(&context, root_node, node_find(work_node, "dir", 3, 0));
	open_expect(&context, "near", O_WRONLY | O_CREAT, 0,
	    node_find(work_node, "dir", 3, 0), "deep");

	/* A directory opened to search is not asked for the permission again. */
	reset();
	context_set(&context, root_node, node_find(work_node, "sealed", 6, 0));
	open_expect(&context, "x", O_WRONLY | O_CREAT, EACCES, NULL, NULL);
	context.flags = CWDINFO_SEARCH_GRANTED;
	(void)make(node_of(context.cwd.p_inode), INODE_SYMLINK, "out", "../dir/out");
	open_expect(&context, "out", O_WRONLY | O_CREAT, 0,
	    node_find(work_node, "dir", 3, 0), "out");
}

/* Forty links in a row are followed, and one more is too many. */
static void
test_link_limit(void)
{
	static char names[KERN_SYMLOOP_MAX + 2U][8];
	struct cwdinfo context;
	unsigned i;

	reset();
	context_set(&context, root_node, work_node);
	for (i = 0; i < KERN_SYMLOOP_MAX + 2U; i++) {
		names[i][0] = 's';
		names[i][1] = (char)('0' + i / 10U);
		names[i][2] = (char)('0' + i % 10U);
	}

	for (i = 0; i < KERN_SYMLOOP_MAX + 1U; i++)
		(void)make(work_node, INODE_SYMLINK, names[i], names[i + 1U]);
	open_expect(&context, names[0], O_WRONLY | O_CREAT, ELOOP, NULL, NULL);
	open_expect(&context, names[1], O_WRONLY | O_CREAT, 0, work_node,
	    names[KERN_SYMLOOP_MAX + 1U]);
}

/* A target whose last name is too long is refused before anything is made. */
static void
test_long_name(void)
{
	static char target[NAME_MAX + 2U];
	struct cwdinfo context;
	unsigned before;

	reset();
	context_set(&context, root_node, work_node);
	kern_memset(target, 'n', NAME_MAX + 1U);
	(void)make(work_node, INODE_SYMLINK, "to-long", target);
	before = node_count;
	open_expect(&context, "to-long", O_WRONLY | O_CREAT, ENAMETOOLONG, NULL,
	    NULL);
	CHECK(node_count == before);
	target[NAME_MAX] = '\0';
	open_expect(&context, "to-long", O_WRONLY | O_CREAT, 0, work_node, target);
}

/* Another process makes the end of the link first, once. */
static void
other_makes_target(void)
{
	other_process = NULL;
	(void)make(node_find(work_node, "dir", 3, 0), INODE_REG, "new", NULL);
}

/* Another process puts a link in the place of the missing name. */
static void
other_makes_link(void)
{
	other_process = NULL;
	(void)make(node_find(work_node, "dir", 3, 0), INODE_SYMLINK, "new",
	    "../elsewhere");
}

/* Another process makes the link lead to an existing file. */
static void
other_turns_link(void)
{
	other_process = NULL;
	node_find(work_node, "to-new", 6, 0)->target = "file";
}

/* Another process does both: the name is taken and the link turned. */
static void
other_makes_and_turns(void)
{
	other_makes_target();
	other_turns_link();
}

/* Another process removes the directory the link leads into. */
static void
other_removes_directory(void)
{
	other_process = NULL;
	node_find(work_node, "dir", 3, 0)->linked = 0;
}

/* Another process makes the name before each creation. */
static void
other_churn_make(void)
{
	(void)make(node_find(work_node, "dir", 3, 0), INODE_REG, "new", NULL);
}

/* And removes it again after each. */
static void
other_churn_remove(void)
{
	node_find(node_find(work_node, "dir", 3, 0), "new", 3, 0)->linked = 0;
}

/* Runs one open against another process. */
static void
raced_open(void (*other)(void), int flags, int expect, int in_work,
    const char *name, unsigned transactions)
{
	struct cwdinfo context;
	struct node *directory;

	reset();
	context_set(&context, root_node, work_node);
	other_process = other;
	directory = NULL;
	if (name != NULL && in_work)
		directory = work_node;
	else if (name != NULL)
		directory = node_find(work_node, "dir", 3, 0);
	open_expect(&context, "to-new", flags, expect, directory, name);
	CHECK(transaction_count == transactions);
}

/* What changes between the lookup and the creation. */
static void
test_races(void)
{
	const int create = O_WRONLY | O_CREAT;
	struct cwdinfo context;

	/* The file another process made is opened, and truncated if asked. */
	raced_open(other_makes_target, create, 0, 0, "new", 1);
	raced_open(other_makes_target, create | O_TRUNC, 0, 0, "new", 1);
	CHECK(truncate_calls == 1U);

	/* A link that took the name is followed by the next lookup. */
	raced_open(other_makes_link, create, 0, 1, "elsewhere", 2);

	/* A link turned after the lookup does not matter to this open. */
	raced_open(other_turns_link, create, 0, 0, "new", 1);

	/* But a second lookup starts from the link as it stands then. */
	raced_open(other_makes_and_turns, create, 0, 1, "file", 1);

	/* A directory removed meanwhile takes no new name. */
	raced_open(other_removes_directory, create, ENOENT, 0, NULL, 1);

	/* A name made and removed every time ends with EEXIST. */
	reset();
	context_set(&context, root_node, work_node);
	other_process = other_churn_make;
	other_process_after = other_churn_remove;
	open_expect(&context, "to-new", create, EEXIST, NULL, NULL);
	CHECK(transaction_count == FILE_OPEN_CREATE_ATTEMPTS);

	/* O_EXCL does not look again. */
	reset();
	context_set(&context, root_node, work_node);
	other_process = other_makes_target;
	open_expect(&context, "dir/new", create | O_EXCL, EEXIST, NULL, NULL);
	CHECK(transaction_count == 1U);
}

/* The parent lookup of mkdir and its like still stops at the link. */
static void
test_parent_lookup_unchanged(void)
{
	struct cwdinfo context;
	struct componentname last;
	struct path parent;
	struct path found;
	char storage[NAME_MAX + 1U];

	current_case = "parent lookup";
	reset();
	context_set(&context, root_node, work_node);
	CHECK(namei_parent_path_at(&context, "to-new", &parent, &last,
	    storage) == 0);
	CHECK(parent.p_inode == &work_node->inode);
	CHECK(kern_strcmp(storage, "to-new") == 0);
	path_release(&parent);

	/* The plain lookup reports the missing end of the link. */
	CHECK(namei_path_flags_at(&context, "to-new", 0, &found) == ENOENT);
	CHECK(namei_path_flags_at(&context, "to-new", NAMEI_NOFOLLOW_FINAL,
	    &found) == 0);
	CHECK(found.p_inode->i_type == INODE_SYMLINK);
	path_release(&found);

	/* A caller that takes the directory must take the name. */
	CHECK(namei_path_create_at(&context, "to-new", 0, &found, &parent, NULL,
	    storage) == EINVAL);
	CHECK(namei_path_create_at(&context, "to-new", 0, &found, &parent, &last,
	    NULL) == EINVAL);
	check_balance();
}

int
main(void)
{
	user.euid = 1000U;
	CHECK(file_pool_setup(256U, test_alloc, kern_free, test_chunk_alloc,
	    test_chunk_release) == 0);
	test_create_through_links();
	test_other_mount();
	test_refusals();
	test_not_followed();
	test_changed_root();
	test_link_limit();
	test_long_name();
	test_races();
	test_parent_lookup_unchanged();
	file_pool_release_all(&file_pool);
	printf("file-open-create-host-test: PASS\n");
	return 0;
}
