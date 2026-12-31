/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for syscall content-file replacement, 8 MiB prepare
 * chunking, keeper EAGAIN retries, mmap permission/pwrite ordering, lseek
 * FILE_PREPARE_NONE, getdents pre-pin preparation, ftruncate delegation, and
 * path-based ESTALE retries on external mounts.
 *
 * Includes src/kern/syscall.c directly against deterministic host stubs so
 * every handler's pin count, prepare count, reference count, path-buffer
 * balance, transaction balance, and error precedence are verified directly.
 */

#ifdef SYSCALL_INNER_TEST_SOURCE
#include SYSCALL_INNER_TEST_SOURCE
#else
#include "../src/kern/syscall.c"
#endif

extern int printf(const char *fmt, ...);
extern void exit(int status) __attribute__((noreturn));
extern void *malloc(size_t size);
extern void *calloc(size_t count, size_t size);
extern void free(void *ptr);
extern void *memset(void *dst, int value, size_t length);
extern void *memcpy(void *dst, const void *src, size_t length);
extern int strcmp(const char *left, const char *right);
extern size_t strlen(const char *text);

/* Total check counter reported before the final PASS line. */
static unsigned test_checks;

/* Verifies one condition, counts it, and stops the run on failure. */
#define CHECK(condition)						\
	do {								\
		test_checks++;						\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			printf("checks: %u\n", test_checks);		\
			printf("syscall-inner-host-test: FAIL\n");	\
			exit(1);					\
		}							\
	} while (0)

#define CHUNK_8M	(8U * 1024U * 1024U)
#define MAX_PREPARE_LOG	32U
#define STUB_FD_NUM	3

/* Record of one prepare invocation for exact parameter checking. */
struct prepare_rec {
	struct file *file;
	unsigned how;
	off_t offset;
	size_t length;
	unsigned pins_held;
};

/* Calling process, thread, credential, cwd, and vmspace placeholders. */
static struct process test_proc;
static struct thread test_thread;
static struct ucred test_cred;
static struct cwdinfo test_cwdi;
static struct vmspace test_vm;
static char test_fd_table;

/* Filesystem types and mounts: ordinary and external. */
static struct filesystem_type fs_plain;
static struct filesystem_type fs_external;
static struct mount mount_plain;
static struct mount test_mount_external;

/* Synthetic files, inodes, operations, and keeper for I/O and VFS tests. */
static struct inode outer_inode;
static struct inode inner_inode;
static struct inode plain_inode;
static struct inode dir_inode;
static struct inode plain_dir_inode;
static struct inode parent_inode;
static struct inode other_parent_inode;
static struct inode target_inode;

static struct file outer_file;
static struct file inner_file;
static struct file plain_file;
static struct file dir_file;
static struct file plain_dir_file;
static struct file *active_fd_file;

static struct file_ops outer_ops;
static struct file_ops inner_ops;
static struct file_ops plain_ops;
static struct file_ops dir_ops;
static struct file_ops plain_dir_ops;
static struct file_keeper inner_keeper;

/* Counters and balance trackers verified at the end of every case. */
static unsigned fd_lookup_calls;
static unsigned active_pins;
static unsigned pin_calls;
static unsigned path_bufs_held;
static unsigned tx_depth;
static unsigned write_access_held;
static unsigned open_refs_held;
static unsigned path_refs_held;
static unsigned inode_refs_held;
static unsigned io_begin_calls;
static unsigned transfer_calls;
static unsigned readdir_many_calls;
static unsigned seek_calls;
static struct file *last_seek_file;
static unsigned file_trunc_calls;
static unsigned inode_trunc_calls;
static unsigned sigxfsz_count;
static unsigned vm_map_calls;
static struct file *last_vm_map_file;
static size_t last_vm_map_data_size;
static unsigned lookup_path_calls;
static unsigned lookup_parent_calls;

/* Prepare call log and scripted fault controls. */
static struct prepare_rec prepare_log[MAX_PREPARE_LOG];
static unsigned prepare_calls;
static unsigned prepare_saw_pinned;
static unsigned prepare_fail_on_call;
static int prepare_fail_error;

static unsigned transfer_eagain_left;
static unsigned transfer_eagain_after_bytes;
static size_t transfer_short_limit;
static int transfer_fail_error;
static unsigned transfer_fail_on_call;
static size_t append_eof;
static size_t append_written_offsets[8];
static size_t append_written_lengths[8];
static unsigned append_write_count;

static unsigned readdir_eagain_left;
static int readdir_fail_error;
static size_t readdir_return_count;

static int file_trunc_error;
static int file_trunc_limit_hit;

/* E2 ESTALE scripting for path-based and fd-based VFS operations. */
static struct mount *stub_resolve_mount;
static struct inode *stub_resolve_inode;
static struct inode *stub_parent_inode;
static struct inode *stub_other_parent_inode;
static int stub_lookup_exists;
static unsigned estale_getattr_left;
static unsigned estale_setattr_left;
static unsigned estale_trunc_left;
static unsigned estale_lookup_left;
static unsigned estale_mkdir_left;
static unsigned estale_unlink_left;
static unsigned estale_rmdir_left;
static unsigned estale_rename_left;

/* Scratch storage for path buffers returned by kern_path_buffer_get(). */
static char path_buf_pool[4][KERN_PATH_BUFFER_BYTES];
static unsigned path_buf_used[4];

static int dummy_prepare(struct file *file, unsigned how, off_t offset, size_t length);
static ssize_t dummy_pwrite(struct file *file, const void *buf, size_t len, off_t off);
static int dummy_readdir(struct file *file, struct dirent *entry, int *eof);
static void reset_world(void);
static void check_balanced(void);
static void bind_fd(struct file *file);
static void test_io_ebadf_and_pin_order(void);
static void test_io_8mib_and_partial(void);
static void test_io_eagain_and_ordinary(void);
static void test_mmap_lseek_getdents_ftruncate(void);
static void test_e2_estale_retries(void);

/*
 * Runs all syscall-inner host tests and reports the check count.
 */
int
main(void)
{
	test_io_ebadf_and_pin_order();
	test_io_8mib_and_partial();
	test_io_eagain_and_ordinary();
	test_mmap_lseek_getdents_ftruncate();
	test_e2_estale_retries();

	/* A program mounts no type whose arguments are the kernel's objects. */
	CHECK(mount_type_internal("overlay") == 1);
	CHECK(mount_type_internal("userfs") == 1);
	CHECK(mount_type_internal("ufs") == 0);
	CHECK(mount_type_internal("fat") == 0);

	/* Verifies the minimum check threshold before reporting pass. */
	CHECK(test_checks >= 200U);
	printf("checks: %u\n", test_checks);
	printf("syscall-inner-host-test: PASS\n");
	return 0;
}

/* Stub prepare hook: records parameters and enforces zero active pins. */
static int
dummy_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	if (active_pins != 0U)
		prepare_saw_pinned++;
	if (prepare_calls < MAX_PREPARE_LOG) {
		prepare_log[prepare_calls].file = file;
		prepare_log[prepare_calls].how = how;
		prepare_log[prepare_calls].offset = offset;
		prepare_log[prepare_calls].length = length;
		prepare_log[prepare_calls].pins_held = active_pins;
	}

	prepare_calls++;
	if (prepare_fail_on_call != 0U && prepare_calls == prepare_fail_on_call)
		return prepare_fail_error;
	return 0;
}

/* Non-NULL pwrite sentinel for inner files in mmap tests. */
static ssize_t
dummy_pwrite(
	struct file *file,
	const void *buf,
	size_t len,
	off_t off)
{
	(void)file;
	(void)buf;
	(void)len;
	(void)off;
	return 0;
}

/* Non-NULL readdir sentinel for directory handles. */
static int
dummy_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	(void)file;
	(void)entry;
	*eof = 1;
	return 0;
}

/* Resets all stub state, mounts, files, and counters between test cases. */
static void
reset_world(void)
{
	memset(&test_proc, 0, sizeof(test_proc));
	memset(&test_thread, 0, sizeof(test_thread));
	memset(&test_cred, 0, sizeof(test_cred));
	memset(&test_cwdi, 0, sizeof(test_cwdi));
	memset(&test_vm, 0, sizeof(test_vm));
	memset(&fs_plain, 0, sizeof(fs_plain));
	memset(&fs_external, 0, sizeof(fs_external));
	memset(&mount_plain, 0, sizeof(mount_plain));
	memset(&test_mount_external, 0, sizeof(test_mount_external));
	memset(&outer_inode, 0, sizeof(outer_inode));
	memset(&inner_inode, 0, sizeof(inner_inode));
	memset(&plain_inode, 0, sizeof(plain_inode));
	memset(&dir_inode, 0, sizeof(dir_inode));
	memset(&plain_dir_inode, 0, sizeof(plain_dir_inode));
	memset(&parent_inode, 0, sizeof(parent_inode));
	memset(&other_parent_inode, 0, sizeof(other_parent_inode));
	memset(&target_inode, 0, sizeof(target_inode));
	memset(&outer_file, 0, sizeof(outer_file));
	memset(&inner_file, 0, sizeof(inner_file));
	memset(&plain_file, 0, sizeof(plain_file));
	memset(&dir_file, 0, sizeof(dir_file));
	memset(&plain_dir_file, 0, sizeof(plain_dir_file));
	memset(&outer_ops, 0, sizeof(outer_ops));
	memset(&inner_ops, 0, sizeof(inner_ops));
	memset(&plain_ops, 0, sizeof(plain_ops));
	memset(&dir_ops, 0, sizeof(dir_ops));
	memset(&plain_dir_ops, 0, sizeof(plain_dir_ops));
	memset(&inner_keeper, 0, sizeof(inner_keeper));
	memset(prepare_log, 0, sizeof(prepare_log));
	memset(path_buf_used, 0, sizeof(path_buf_used));
	memset(append_written_offsets, 0, sizeof(append_written_offsets));
	memset(append_written_lengths, 0, sizeof(append_written_lengths));

	test_proc.fd = (struct filedesc *)&test_fd_table;
	test_proc.cwdi = &test_cwdi;
	test_proc.vmspace = &test_vm;
	test_proc.umask = 022U;
	test_thread.proc = &test_proc;
	test_cred.euid = 1000U;
	test_cred.ruid = 1000U;
	test_cred.egid = 1000U;
	test_cred.rgid = 1000U;

	fs_plain.fs_name = "plain";
	fs_plain.fs_flags = 0U;
	fs_external.fs_name = "external";
	fs_external.fs_flags = FILESYSTEM_EXTERNAL;

	mount_plain.m_type = &fs_plain;
	test_mount_external.m_type = &fs_external;

	outer_ops.prepare = dummy_prepare;
	outer_ops.pwrite = NULL;
	inner_ops.pwrite = dummy_pwrite;
	plain_ops.pwrite = dummy_pwrite;
	dir_ops.prepare = dummy_prepare;
	dir_ops.readdir = dummy_readdir;
	plain_dir_ops.readdir = dummy_readdir;

	outer_inode.i_type = INODE_REG;
	outer_inode.i_mode = S_IFREG | 0644U;
	outer_inode.i_uid = 1000U;
	outer_inode.i_gid = 1000U;
	outer_inode.i_mount = &test_mount_external;
	outer_inode.i_ino = 10U;
	outer_inode.i_size = 0;

	inner_inode.i_type = INODE_REG;
	inner_inode.i_mode = S_IFREG | 0600U;
	inner_inode.i_uid = 1000U;
	inner_inode.i_gid = 1000U;
	inner_inode.i_mount = &mount_plain;
	inner_inode.i_ino = 11U;
	inner_inode.i_size = 20000;

	plain_inode.i_type = INODE_REG;
	plain_inode.i_mode = S_IFREG | 0644U;
	plain_inode.i_uid = 1000U;
	plain_inode.i_gid = 1000U;
	plain_inode.i_mount = &mount_plain;
	plain_inode.i_ino = 12U;
	plain_inode.i_size = 20000;

	dir_inode.i_type = INODE_DIR;
	dir_inode.i_mode = S_IFDIR | 0755U;
	dir_inode.i_uid = 1000U;
	dir_inode.i_gid = 1000U;
	dir_inode.i_mount = &test_mount_external;
	dir_inode.i_ino = 20U;

	plain_dir_inode.i_type = INODE_DIR;
	plain_dir_inode.i_mode = S_IFDIR | 0755U;
	plain_dir_inode.i_uid = 1000U;
	plain_dir_inode.i_gid = 1000U;
	plain_dir_inode.i_mount = &mount_plain;
	plain_dir_inode.i_ino = 21U;

	parent_inode.i_type = INODE_DIR;
	parent_inode.i_mode = S_IFDIR | 0755U;
	parent_inode.i_uid = 1000U;
	parent_inode.i_gid = 1000U;
	parent_inode.i_mount = &test_mount_external;
	parent_inode.i_ino = 30U;

	other_parent_inode.i_type = INODE_DIR;
	other_parent_inode.i_mode = S_IFDIR | 0755U;
	other_parent_inode.i_uid = 1000U;
	other_parent_inode.i_gid = 1000U;
	other_parent_inode.i_mount = &test_mount_external;
	other_parent_inode.i_ino = 31U;

	target_inode.i_type = INODE_REG;
	target_inode.i_mode = S_IFREG | 0644U;
	target_inode.i_uid = 1000U;
	target_inode.i_gid = 1000U;
	target_inode.i_mount = &test_mount_external;
	target_inode.i_ino = 32U;

	outer_file.f_inode = &outer_inode;
	outer_file.f_vm_inode = &outer_inode;
	outer_file.f_path.p_mount = &test_mount_external;
	outer_file.f_path.p_inode = &outer_inode;
	outer_file.f_ops = &outer_ops;
	outer_file.f_inner = &inner_file;
	atomic_store_release(&outer_file.f_flags, O_RDWR);

	inner_file.f_inode = &inner_inode;
	inner_file.f_vm_inode = &inner_inode;
	inner_file.f_path.p_mount = &mount_plain;
	inner_file.f_path.p_inode = &inner_inode;
	inner_file.f_ops = &inner_ops;
	inner_file.f_keeper = &inner_keeper;
	atomic_store_release(&inner_file.f_flags, O_RDWR);

	plain_file.f_inode = &plain_inode;
	plain_file.f_vm_inode = &plain_inode;
	plain_file.f_path.p_mount = &mount_plain;
	plain_file.f_path.p_inode = &plain_inode;
	plain_file.f_ops = &plain_ops;
	atomic_store_release(&plain_file.f_flags, O_RDWR);

	dir_file.f_inode = &dir_inode;
	dir_file.f_vm_inode = &dir_inode;
	dir_file.f_path.p_mount = &test_mount_external;
	dir_file.f_path.p_inode = &dir_inode;
	dir_file.f_ops = &dir_ops;
	atomic_store_release(&dir_file.f_flags, O_RDONLY | O_DIRECTORY);

	plain_dir_file.f_inode = &plain_dir_inode;
	plain_dir_file.f_vm_inode = &plain_dir_inode;
	plain_dir_file.f_path.p_mount = &mount_plain;
	plain_dir_file.f_path.p_inode = &plain_dir_inode;
	plain_dir_file.f_ops = &plain_dir_ops;
	atomic_store_release(&plain_dir_file.f_flags, O_RDONLY | O_DIRECTORY);

	active_fd_file = NULL;
	fd_lookup_calls = 0U;
	active_pins = 0U;
	pin_calls = 0U;
	path_bufs_held = 0U;
	tx_depth = 0U;
	write_access_held = 0U;
	open_refs_held = 0U;
	path_refs_held = 0U;
	inode_refs_held = 0U;
	io_begin_calls = 0U;
	transfer_calls = 0U;
	readdir_many_calls = 0U;
	seek_calls = 0U;
	last_seek_file = NULL;
	file_trunc_calls = 0U;
	inode_trunc_calls = 0U;
	sigxfsz_count = 0U;
	vm_map_calls = 0U;
	last_vm_map_file = NULL;
	last_vm_map_data_size = 0U;
	lookup_path_calls = 0U;
	lookup_parent_calls = 0U;

	prepare_calls = 0U;
	prepare_saw_pinned = 0U;
	prepare_fail_on_call = 0U;
	prepare_fail_error = 0;

	transfer_eagain_left = 0U;
	transfer_eagain_after_bytes = 0U;
	transfer_short_limit = 0U;
	transfer_fail_error = 0;
	transfer_fail_on_call = 0U;
	append_eof = 0U;
	append_write_count = 0U;

	readdir_eagain_left = 0U;
	readdir_fail_error = 0;
	readdir_return_count = 2U;

	file_trunc_error = 0;
	file_trunc_limit_hit = 0;

	stub_resolve_mount = &test_mount_external;
	stub_resolve_inode = &outer_inode;
	stub_parent_inode = &parent_inode;
	stub_other_parent_inode = &other_parent_inode;
	stub_lookup_exists = 1;
	estale_getattr_left = 0U;
	estale_setattr_left = 0U;
	estale_trunc_left = 0U;
	estale_lookup_left = 0U;
	estale_mkdir_left = 0U;
	estale_unlink_left = 0U;
	estale_rmdir_left = 0U;
	estale_rename_left = 0U;
}

/* Verifies every pin, file ref, path ref, path buffer, and transaction balanced. */
static void
check_balanced(void)
{
	CHECK(active_pins == 0U);
	CHECK(prepare_saw_pinned == 0U);
	CHECK(path_bufs_held == 0U);
	CHECK(tx_depth == 0U);
	CHECK(write_access_held == 0U);
	CHECK(open_refs_held == 0U);
	CHECK(path_refs_held == 0U);
	CHECK(inode_refs_held == 0U);
}

/* Binds one synthetic file to STUB_FD_NUM. */
static void
bind_fd(
	struct file *file)
{
	active_fd_file = file;
}

/* Stub: current thread and credential. */
struct thread *thread_current(void) { return &test_thread; }
const struct ucred *cred_current(void) { return &test_cred; }
struct ucred *cred_process_ref(struct process *p) { (void)p; return &test_cred; }
void cred_release(struct ucred *c) { (void)c; }
int cred_is_superuser(const struct ucred *c) { return c != NULL && c->euid == 0U; }
int cred_in_group(const struct ucred *c, gid_t g) { return c != NULL && c->egid == g; }

/* Stub: open access mode policy matching src/kern/vfs/file.c. */
int
file_access_readable(
	int flags)
{
	int mode;

	mode = flags & O_ACCMODE;
	return mode == O_RDONLY || mode == O_RDWR;
}

int
file_access_writable(
	int flags)
{
	int mode;

	mode = flags & O_ACCMODE;
	return mode == O_WRONLY || mode == O_RDWR;
}

/* Stub: descriptor lookups returning STUB_FD_NUM -> active_fd_file. */
struct file *
filedesc_get_ref(
	struct filedesc *fd,
	int descriptor)
{
	(void)fd;
	fd_lookup_calls++;
	if (descriptor != STUB_FD_NUM || active_fd_file == NULL)
		return NULL;
	open_refs_held++;
	return active_fd_file;
}

int
filedesc_get_file(
	struct filedesc *fd,
	int descriptor,
	struct file **result)
{
	struct file *file;

	file = filedesc_get_ref(fd, descriptor);
	if (file == NULL)
		return EBADF;
	*result = file;
	return 0;
}

void
file_ref(
	struct file *file)
{
	CHECK(file != NULL);
	open_refs_held++;
}

int
file_close(
	struct file *file)
{
	CHECK(file != NULL);
	CHECK(open_refs_held > 0U);
	open_refs_held--;
	return 0;
}

/* Stub: real file_prepare and file_content_enter semantics. */
int
file_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	if (file == NULL)
		return EINVAL;
	if (how != FILE_PREPARE_NONE &&
	    file->f_ops != NULL &&
	    file->f_ops->prepare != NULL)
		return file->f_ops->prepare(file, how, offset, length);
	return 0;
}

int
file_content_enter(
	struct file **filep,
	unsigned how,
	off_t offset,
	size_t length)
{
	struct file *outer;
	struct file *inner;
	int error;

	if (filep == NULL || *filep == NULL)
		return EINVAL;
	outer = *filep;
	if (how != FILE_PREPARE_NONE &&
	    outer->f_ops != NULL &&
	    outer->f_ops->prepare != NULL) {
		error = outer->f_ops->prepare(outer, how, offset, length);
		if (error != 0)
			return error;
	}

	inner = outer->f_inner;
	if (inner == NULL)
		return 0;
	file_ref(inner);
	*filep = inner;
	(void)file_close(outer);
	return 0;
}

/* Stub: description-level ftruncate tracking. */
int
file_truncate_limited_cred(
	struct file *file,
	off_t length,
	uint64_t limit,
	const struct ucred *cred,
	int *limit_exceeded)
{
	(void)file;
	(void)length;
	(void)limit;
	(void)cred;
	file_trunc_calls++;
	if (limit_exceeded != NULL)
		*limit_exceeded = file_trunc_limit_hit;
	return file_trunc_error;
}

/* Stub: uaccess pinning and copy helpers (no real user memory dereference needed). */
int
uaccess_pin(
	uintptr_t address,
	size_t size,
	uint32_t access,
	struct uaccess_pin *pin)
{
	(void)address;
	(void)access;
	pin_calls++;
	active_pins++;
	memset(pin, 0, sizeof(*pin));
	pin->size = size;
	return 0;
}

int
uaccess_pin_records(
	uintptr_t address,
	size_t size,
	uint32_t access,
	struct vmspace_pinned_page *records,
	size_t capacity,
	struct uaccess_pin *pin)
{
	(void)records;
	(void)capacity;
	return uaccess_pin(address, size, access, pin);
}

void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	(void)pin;
	CHECK(active_pins > 0U);
	active_pins--;
}

int
copyin(
	uintptr_t user_address,
	void *kernel_address,
	size_t length)
{
	memcpy(kernel_address, (const void *)user_address, length);
	return 0;
}

int
copyout(
	const void *kernel_address,
	uintptr_t user_address,
	size_t length)
{
	memcpy((void *)user_address, kernel_address, length);
	return 0;
}

/* No file here is a socket, so the read of one is never reached. */
int
socket_file_takes_user_reads(
	struct file *file)
{
	(void)file;
	return 0;
}

int
user_range_check(
	uintptr_t address,
	size_t size,
	uint32_t prot)
{
	(void)address;
	(void)size;
	(void)prot;
	CHECK(0);
	return 0;
}

ssize_t
socket_file_read_user(
	struct file *file,
	uintptr_t address,
	size_t length)
{
	(void)file;
	(void)address;
	(void)length;
	CHECK(0);
	return 0;
}

int
copyinstr(
	uintptr_t user_address,
	char *kernel_address,
	size_t capacity,
	size_t *length)
{
	const char *src;
	size_t len;

	src = (const char *)user_address;
	len = strlen(src);
	if (len >= capacity)
		return ENAMETOOLONG;
	memcpy(kernel_address, src, len + 1U);
	if (length != NULL)
		*length = len;
	return 0;
}

int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *dst,
	size_t length)
{
	(void)pin;
	(void)offset;
	memset(dst, 0x5a, length);
	return 0;
}

int
copyout_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	const void *src,
	size_t length)
{
	(void)pin;
	(void)offset;
	(void)src;
	(void)length;
	return 0;
}

/* Stub: file I/O transaction simulating full chunks, short transfers, O_APPEND, and EAGAIN. */
int
file_io_direct(
	struct file *file)
{
	(void)file;
	return 0;
}

int
file_io_begin_cred(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io)
{
	(void)internal_flags;
	(void)credential;
	io_begin_calls++;
	memset(io, 0, sizeof(*io));
	io->file = file;
	io->kind = kind;
	io->offset = offset;
	if (kind == FILE_IO_WRITE &&
	    (file_status_flags_get(file) & O_APPEND) != 0) {
		io->append_requested = 1U;
		io->offset = (off_t)append_eof;
	}

	return 0;
}

int
file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	return file_io_begin_cred(file, kind, offset, internal_flags, NULL, io);
}

int
file_io_begin_held(
	struct file *file,
	const struct ucred *credential,
	struct file_io *io)
{
	return file_io_begin_cred(file, FILE_IO_WRITE, 0, 0, credential, io);
}

void
file_io_set_growth_limit(
	struct file_io *io,
	uint64_t limit)
{
	(void)io;
	(void)limit;
}

int
file_io_take_growth_limit_hit(
	struct file_io *io)
{
	(void)io;
	return 0;
}

ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	size_t take;

	(void)buffer;
	transfer_calls++;
	if (transfer_fail_on_call != 0U && transfer_calls == transfer_fail_on_call)
		return -transfer_fail_error;
	if (transfer_eagain_left > 0U &&
	    transfer_eagain_after_bytes == 0U) {
		transfer_eagain_left--;
		return -EAGAIN;
	}

	take = length;
	if (transfer_short_limit != 0U && take > transfer_short_limit)
		take = transfer_short_limit;
	if (io->append_requested) {
		if (append_write_count < 8U) {
			append_written_offsets[append_write_count] = append_eof;
			append_written_lengths[append_write_count] = take;
		}

		append_write_count++;
		append_eof += take;
	}

	if (transfer_eagain_after_bytes > 0U) {
		if (take >= transfer_eagain_after_bytes)
			transfer_eagain_after_bytes = 0U;
		else
			transfer_eagain_after_bytes -= take;
	}

	io->offset += (off_t)take;
	io->transferred = 1U;
	return (ssize_t)take;
}

ssize_t
file_io_transfer_pinned(
	struct file_io *io,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length)
{
	(void)pin;
	(void)pin_offset;
	return file_io_transfer(io, NULL, length);
}

ssize_t
file_io_complete(
	struct file_io *io,
	ssize_t result)
{
	(void)io;
	return result;
}

int
file_fsync(
	struct file *file)
{
	(void)file;
	return 0;
}

/* Stub: directory listing for getdents tests. */
int
file_readdir_many(
	struct file *file,
	int (*emit)(void *, const struct dirent *, size_t),
	void *context,
	size_t limit,
	size_t *count)
{
	struct dirent entry;
	size_t i;
	size_t n;

	(void)file;
	readdir_many_calls++;
	*count = 0U;
	if (readdir_eagain_left > 0U) {
		readdir_eagain_left--;
		return EAGAIN;
	}

	if (readdir_fail_error != 0)
		return readdir_fail_error;
	n = readdir_return_count;
	if (n > limit)
		n = limit;
	memset(&entry, 0, sizeof(entry));
	entry.d_ino = 42U;
	entry.d_type = INODE_REG;
	entry.d_name[0] = 'a';
	entry.d_name[1] = '\0';
	for (i = 0U; i < n; i++) {
		if (emit(context, &entry, i) != 0)
			return EFAULT;
	}

	*count = n;
	return 0;
}

/* Stub: seek tracking for lseek tests. */
off_t
file_seek(
	struct file *file,
	off_t offset,
	int whence)
{
	(void)whence;
	seek_calls++;
	last_seek_file = file;
	return offset;
}

/* Stub: VM mapping hooks capturing which file and data_size mmap selected. */
int
vmspace_map_file_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	uintptr_t *mapped)
{
	(void)vm;
	(void)hint;
	(void)size;
	(void)prot;
	(void)offset;
	vm_map_calls++;
	last_vm_map_file = file;
	last_vm_map_data_size = data_size;
	*mapped = 0x20000000U;
	return 0;
}

int
vmspace_map_file_shared_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	uintptr_t *mapped)
{
	return vmspace_map_file_find(vm, hint, size, prot, file, offset,
				     data_size, mapped);
}

int
vmspace_map_file_fixed(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	int shared,
	struct vm_region **region)
{
	uintptr_t mapped;

	(void)shared;
	(void)region;
	return vmspace_map_file_find(vm, address, size, prot, file, offset,
				     data_size, &mapped);
}

int
vmspace_map_file(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	uintptr_t map_addr,
	size_t data_size,
	struct vm_region **region)
{
	uintptr_t mapped;

	(void)map_addr;
	(void)region;
	return vmspace_map_file_find(vm, address, size, prot, file, offset,
				     data_size, &mapped);
}

int
vmspace_map_file_shared(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	struct vm_region **region)
{
	uintptr_t mapped;

	(void)region;
	return vmspace_map_file_find(vm, address, size, prot, file, offset,
				     data_size, &mapped);
}

int vmspace_map_anon_fixed(struct vmspace *v, uintptr_t a, size_t s, uint32_t p, int sh, struct vm_region **r)
{ (void)v; (void)a; (void)s; (void)p; (void)sh; (void)r; return 0; }
int vmspace_map_anon_fixed_noreplace(struct vmspace *v, uintptr_t a, size_t s, uint32_t p, struct vm_region **r)
{ (void)v; (void)a; (void)s; (void)p; (void)r; return 0; }
int vmspace_map_anon_shared_find(struct vmspace *v, uintptr_t h, size_t s, uint32_t p, uintptr_t *m)
{ (void)v; (void)h; (void)s; (void)p; *m = 0x30000000U; return 0; }
int vmspace_map_find(struct vmspace *v, uintptr_t h, size_t s, uint32_t p, uintptr_t *m)
{ (void)v; (void)h; (void)s; (void)p; *m = 0x30000000U; return 0; }
int vmspace_map_jit(struct vmspace *v, uintptr_t h, size_t s, uint32_t p, int pl, uintptr_t *m)
{ (void)v; (void)h; (void)s; (void)p; (void)pl; *m = 0x30000000U; return 0; }
int vmspace_map_device(struct vmspace *v, uintptr_t h, size_t s, uint32_t p, struct vm_device_mapping *d, int pl, uintptr_t *m)
{ (void)v; (void)h; (void)s; (void)p; (void)d; (void)pl; *m = 0x30000000U; return 0; }
void vm_device_put(struct vm_device_mapping *d) { (void)d; }

/* Stub: path buffers, path lookup, transactions, and VFS operations for E2 tests. */
char *
kern_path_buffer_get(void)
{
	unsigned i;

	for (i = 0U; i < 4U; i++) {
		if (!path_buf_used[i]) {
			path_buf_used[i] = 1U;
			path_bufs_held++;
			return path_buf_pool[i];
		}
	}

	return NULL;
}

void
kern_path_buffer_put(
	char *buffer)
{
	unsigned i;

	if (buffer == NULL)
		return;
	for (i = 0U; i < 4U; i++) {
		if (buffer == path_buf_pool[i]) {
			CHECK(path_buf_used[i] == 1U);
			path_buf_used[i] = 0U;
			path_bufs_held--;
			return;
		}
	}

	CHECK(!"unknown path buffer");
}

void path_init(struct path *p) { memset(p, 0, sizeof(*p)); }
void path_ref(struct path *p) { (void)p; path_refs_held++; }

void
path_release(
	struct path *path)
{
	if (path == NULL || path->p_inode == NULL)
		return;
	CHECK(path_refs_held > 0U);
	path_refs_held--;
	memset(path, 0, sizeof(*path));
}

int
namei_path_flags_at(
	struct cwdinfo *context,
	const char *path,
	unsigned flags,
	struct path *result)
{
	(void)context;
	(void)path;
	(void)flags;
	lookup_path_calls++;
	result->p_mount = stub_resolve_mount;
	result->p_inode = stub_resolve_inode;
	path_refs_held++;
	return 0;
}

int
namei_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *result)
{
	return namei_path_flags_at(context, path, 0U, result);
}

int
namei_parent_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *parent,
	struct componentname *name,
	char storage[NAME_MAX + 1U])
{
	const char *slash;
	const char *leaf;
	size_t len;

	(void)context;
	lookup_parent_calls++;
	slash = path;
	leaf = path;
	while (*slash != '\0') {
		if (*slash == '/')
			leaf = slash + 1;
		slash++;
	}

	len = strlen(leaf);
	if (len == 0U || len > NAME_MAX)
		return EINVAL;
	memcpy(storage, leaf, len + 1U);
	memset(name, 0, sizeof(*name));
	name->cn_nameptr = storage;
	name->cn_namelen = len;
	parent->p_mount = stub_resolve_mount;
	if (strcmp(leaf, "dst") == 0)
		parent->p_inode = stub_other_parent_inode;
	else
		parent->p_inode = stub_parent_inode;
	path_refs_held++;
	return 0;
}

void mount_vfs_transaction_enter(struct mount *m) { (void)m; tx_depth++; }
void mount_vfs_transaction_leave(struct mount *m) { (void)m; CHECK(tx_depth > 0U); tx_depth--; }
int mount_namespace_check_name(struct inode *d, const struct componentname *n)
{ (void)d; (void)n; return 0; }
void namecache_remove(struct inode *d, const struct componentname *n) { (void)d; (void)n; }

int
inode_getattr(
	struct inode *inode,
	struct stat *status)
{
	if (estale_getattr_left > 0U) {
		estale_getattr_left--;
		return ESTALE;
	}

	memset(status, 0, sizeof(*status));
	status->st_mode = inode->i_mode;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;
	status->st_size = inode->i_size;
	status->st_ino = inode->i_ino;
	return 0;
}

int
inode_setattr(
	struct inode *inode,
	const struct stat *status,
	unsigned mask)
{
	(void)inode;
	(void)status;
	(void)mask;
	if (estale_setattr_left > 0U) {
		estale_setattr_left--;
		return ESTALE;
	}

	return 0;
}

int
inode_write_access_begin(
	struct inode *inode)
{
	(void)inode;
	write_access_held++;
	return 0;
}

void
inode_write_access_end(
	struct inode *inode)
{
	(void)inode;
	CHECK(write_access_held > 0U);
	write_access_held--;
}

int
inode_truncate_limited_cred(
	struct inode *inode,
	off_t length,
	uint64_t limit,
	const struct ucred *cred,
	int *limit_exceeded)
{
	(void)inode;
	(void)length;
	(void)limit;
	(void)cred;
	inode_trunc_calls++;
	if (limit_exceeded != NULL)
		*limit_exceeded = 0;
	if (estale_trunc_left > 0U) {
		estale_trunc_left--;
		return ESTALE;
	}

	return 0;
}

int
inode_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	(void)directory;
	if (estale_lookup_left > 0U) {
		estale_lookup_left--;
		return ESTALE;
	}

	if (!stub_lookup_exists || strcmp(name->cn_nameptr, "dst") == 0)
		return ENOENT;
	inode_refs_held++;
	*result = &target_inode;
	return 0;
}

void
inode_release(
	struct inode *inode)
{
	if (inode == NULL)
		return;
	CHECK(inode_refs_held > 0U);
	inode_refs_held--;
}

int
inode_creation_request_user(
	struct inode *parent,
	const struct ucred *cred,
	enum inode_type type,
	mode_t mode,
	dev_t rdev,
	void *special,
	struct inode_creation_request *request)
{
	(void)parent;
	(void)cred;
	(void)type;
	(void)mode;
	(void)rdev;
	(void)special;
	memset(request, 0, sizeof(*request));
	return 0;
}

int
inode_mkdir(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	(void)directory;
	(void)name;
	(void)request;
	if (estale_mkdir_left > 0U) {
		estale_mkdir_left--;
		return ESTALE;
	}

	inode_refs_held++;
	*result = &target_inode;
	return 0;
}

int
inode_unlink(
	struct inode *directory,
	const struct componentname *name)
{
	(void)directory;
	(void)name;
	if (estale_unlink_left > 0U) {
		estale_unlink_left--;
		return ESTALE;
	}

	return 0;
}

int
inode_rmdir(
	struct inode *directory,
	const struct componentname *name)
{
	(void)directory;
	(void)name;
	if (estale_rmdir_left > 0U) {
		estale_rmdir_left--;
		return ESTALE;
	}

	return 0;
}

int
inode_rename(
	struct inode *from_dir,
	const struct componentname *from_name,
	struct inode *to_dir,
	const struct componentname *to_name,
	unsigned flags)
{
	(void)from_dir;
	(void)from_name;
	(void)to_dir;
	(void)to_name;
	(void)flags;
	if (estale_rename_left > 0U) {
		estale_rename_left--;
		return ESTALE;
	}

	return 0;
}

int inode_rename_respells(const struct inode *fd, const struct componentname *fn, const struct inode *td, const struct componentname *tn, const struct inode *s, const struct inode *t)
{ (void)fd; (void)fn; (void)td; (void)tn; (void)s; (void)t; return 0; }
int vfs_access(const struct inode *i, const struct ucred *c, int m) { (void)i; (void)c; (void)m; return 0; }
int vfs_may_remove(const struct inode *d, const struct inode *v, const struct ucred *c) { (void)d; (void)v; (void)c; return 0; }
int vfs_may_rename(const struct inode *fd, const struct inode *s, const struct inode *td, const struct inode *t, const struct ucred *c)
{ (void)fd; (void)s; (void)td; (void)t; (void)c; return 0; }
int vfs_may_chown(const struct inode *i, const struct ucred *c, uid_t u, gid_t g) { (void)i; (void)c; (void)u; (void)g; return 0; }

/* Miscellaneous kernel helpers reached by the tested syscall paths. */
void *kern_malloc(size_t size) { return malloc(size == 0U ? 1U : size); }
void kern_free(void *ptr) { free(ptr); }
void *io_pool_borrow(size_t w, size_t *c) { (void)w; (void)c; return NULL; }
void io_pool_release(void *ptr) { (void)ptr; }
void io_stats_record(enum io_stat_event event, uint64_t bytes) { (void)event; (void)bytes; }
uint64_t resource_limit_current(struct process *p, int r) { (void)p; (void)r; return UINT64_MAX; }
int signal_send_thread(struct thread *t, int s) { (void)t; if (s == SIGXFSZ) sigxfsz_count++; return 0; }
int signal_pending_unblocked(const struct thread *t) { (void)t; return 0; }
int signal_terminating_pending(const struct thread *t) { (void)t; return 0; }
int pipe_file_is_pipe(const struct file *f) { (void)f; return 0; }
int socket_file_takes_pinned(struct file *f) { (void)f; return 0; }
ssize_t socket_file_write_pinned(struct file *f, const struct uaccess_pin *p, size_t n) { (void)f; (void)p; (void)n; return -EOPNOTSUPP; }
struct socket *socket_from_file(struct file *f) { (void)f; return NULL; }
int cdev_file_read_never_waits(struct file *f) { (void)f; return 0; }
int cdev_file_can_seek(struct file *f) { (void)f; return 0; }
int cdev_file_can_map(struct file *f) { (void)f; return 0; }
const struct file_ops cdev_file_ops;
int fs_path_of(const struct cwdinfo *c, const struct path *p, char *b, size_t n) { (void)c; (void)p; (void)b; (void)n; return ENOENT; }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }
unsigned long spin_lock_irqsave(struct spinlock *l) { (void)l; return 0UL; }
void spin_unlock_irqrestore(struct spinlock *l, unsigned long i) { (void)l; (void)i; }
void hal_fatal(const char *f, int l, const char *m) { printf("HAL_FATAL %s:%d: %s\n", f, l, m); exit(1); }

/* Link stubs for unrelated .hightext handlers not invoked by this test. */
void spin_init(struct spinlock *l, enum lock_rank r, const char *n) { (void)l; (void)r; (void)n; }
void path_set(struct path *p, struct mount *m, struct inode *i) { p->p_mount = m; p->p_inode = i; path_refs_held++; }
void kern_ticks_to_timespec(uint64_t t, struct timespec *r) { (void)t; memset(r, 0, sizeof(*r)); }
int kern_ptrace(int q, pid_t p, uintptr_t a, int d, intptr_t *r) { (void)q; (void)p; (void)a; (void)d; (void)r; return EOPNOTSUPP; }
pid_t process_wait_select(struct process *p, pid_t s, int o, struct process_wait_event *e) { (void)p; (void)s; (void)o; (void)e; return -ECHILD; }
pid_t process_wait_select_mask(struct process *p, pid_t s, int o, unsigned m, struct process_wait_event *e) { (void)p; (void)s; (void)o; (void)m; (void)e; return -ECHILD; }
int process_wait_commit(struct process_wait_event *e) { (void)e; return 0; }
int process_wait_commit_usage(struct process_wait_event *e, uint64_t *u, uint64_t *s) { (void)e; (void)u; (void)s; return 0; }
void process_wait_abort(struct process_wait_event *e) { (void)e; }
int resource_limit_get(struct process *p, int r, struct rlimit_record *res) { (void)p; (void)r; (void)res; return EOPNOTSUPP; }
int resource_limit_set(struct process *p, int r, const struct rlimit_record *req) { (void)p; (void)r; (void)req; return EOPNOTSUPP; }
ssize_t vfs_getxattr(struct inode *i, const struct ucred *c, const char *n, void *v, size_t s) { (void)i; (void)c; (void)n; (void)v; (void)s; return -EOPNOTSUPP; }
int vfs_setxattr(struct inode *i, const struct ucred *c, const char *n, const void *v, size_t s, unsigned f) { (void)i; (void)c; (void)n; (void)v; (void)s; (void)f; return EOPNOTSUPP; }
ssize_t vfs_listxattr(struct inode *i, const struct ucred *c, char *l, size_t s) { (void)i; (void)c; (void)l; (void)s; return -EOPNOTSUPP; }
int vfs_removexattr(struct inode *i, const struct ucred *c, const char *n) { (void)i; (void)c; (void)n; return EOPNOTSUPP; }
ssize_t inode_readlink(struct inode *i, char *b, size_t c) { (void)i; (void)b; (void)c; return -EOPNOTSUPP; }
int vfs_may_create(const struct inode *p, const struct ucred *c) { (void)p; (void)c; return EOPNOTSUPP; }
int vfs_may_link(const struct inode *s, const struct ucred *c) { (void)s; (void)c; return EOPNOTSUPP; }
int inode_link(struct inode *d, const struct componentname *n, struct inode *t) { (void)d; (void)n; (void)t; return EOPNOTSUPP; }
int inode_mknod(struct inode *i, const struct componentname *n, const struct inode_creation_request *r, struct inode **res) { (void)i; (void)n; (void)r; (void)res; return EOPNOTSUPP; }
int inode_symlink(struct inode *d, const struct componentname *n, const char *t, const struct inode_creation_request *r, struct inode **res) { (void)d; (void)n; (void)t; (void)r; (void)res; return EOPNOTSUPP; }

/*
 * Verifies EBADF precedence before prepare/pin, single descriptor lookup,
 * pin count 0 at prepare, and offset (-1 vs positional) on all 6 I/O entries.
 */
static void
test_io_ebadf_and_pin_order(void)
{
	uintptr_t args[6];
	struct syscall_iovec iov[1];
	intptr_t res;

	/* read on O_WRONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_WRONLY);
	bind_fd(&outer_file);
	memset(args, 0, sizeof(args));
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000U;
	args[2] = 4096U;
	res = sys_read_call(args);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* write on O_RDONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	res = sys_write_call(args);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* pread on O_WRONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_WRONLY);
	bind_fd(&outer_file);
	args[3] = 512U;
	res = sys_positional_call(args, 0);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* pwrite on O_RDONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	res = sys_positional_call(args, 1);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* readv on O_WRONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_WRONLY);
	bind_fd(&outer_file);
	iov[0].base = 0x10000U;
	iov[0].length = 4096U;
	args[0] = STUB_FD_NUM;
	args[1] = (uintptr_t)iov;
	args[2] = 1U;
	res = sys_vector_call(args, 0);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* writev on O_RDONLY outer handle fails EBADF before prepare and pin. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	res = sys_vector_call(args, 1);
	CHECK(res == -EBADF);
	CHECK(prepare_calls == 0U);
	CHECK(pin_calls == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* readv on invalid fd fails EBADF without pinning vector buffers. */
	reset_world();
	bind_fd(NULL);
	res = sys_vector_call(args, 0);
	CHECK(res == -EBADF);
	CHECK(pin_calls == 0U);
	check_balanced();

	/* Verifies prepare runs with 0 pins, right offset, and single fd lookup for all 6. */
	reset_world();
	bind_fd(&outer_file);
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000U;
	args[2] = 1024U;
	args[3] = 4096U;
	CHECK(sys_read_call(args) == 1024);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_READ);
	CHECK(prepare_log[0].offset == (off_t)-1);
	CHECK(prepare_log[0].length == 1024U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	CHECK(sys_write_call(args) == 1024);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_WRITE);
	CHECK(prepare_log[0].offset == (off_t)-1);
	CHECK(prepare_log[0].length == 1024U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	CHECK(sys_positional_call(args, 0) == 1024);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_READ);
	CHECK(prepare_log[0].offset == 4096);
	CHECK(prepare_log[0].length == 1024U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	CHECK(sys_positional_call(args, 1) == 1024);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_WRITE);
	CHECK(prepare_log[0].offset == 4096);
	CHECK(prepare_log[0].length == 1024U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	args[1] = (uintptr_t)iov;
	args[2] = 1U;
	CHECK(sys_vector_call(args, 0) == 4096);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_READ);
	CHECK(prepare_log[0].offset == (off_t)-1);
	CHECK(prepare_log[0].length == 4096U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	CHECK(sys_vector_call(args, 1) == 4096);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_WRITE);
	CHECK(prepare_log[0].offset == (off_t)-1);
	CHECK(prepare_log[0].length == 4096U);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();
}

/*
 * Verifies 8 MiB chunking boundaries (-1, 0, +1), mid-call failures, short
 * transfers, vector slicing, and O_APPEND continuation across chunks.
 */
static void
test_io_8mib_and_partial(void)
{
	uintptr_t args[6];
	struct syscall_iovec iov[3];
	static const size_t boundary_sizes[3] = {
		CHUNK_8M - 1U, CHUNK_8M, CHUNK_8M + 1U
	};
	unsigned b;
	intptr_t res;

	/* Tests 8 MiB - 1, 8 MiB, and 8 MiB + 1 across read, write, pread, pwrite. */
	for (b = 0U; b < 3U; b++) {
		size_t sz = boundary_sizes[b];
		unsigned expect_prep = (sz > CHUNK_8M) ? 2U : 1U;

		/* read */
		reset_world();
		bind_fd(&outer_file);
		memset(args, 0, sizeof(args));
		args[0] = STUB_FD_NUM;
		args[1] = 0x10000U;
		args[2] = sz;
		args[3] = 1000U;
		CHECK(sys_read_call(args) == (intptr_t)sz);
		CHECK(prepare_calls == expect_prep);
		CHECK(prepare_log[0].length == (sz > CHUNK_8M ? CHUNK_8M : sz));
		if (expect_prep == 2U) {
			CHECK(prepare_log[1].offset == (off_t)-1);
			CHECK(prepare_log[1].length == 1U);
		}
		CHECK(fd_lookup_calls == 1U);
		check_balanced();

		/* write */
		reset_world();
		bind_fd(&outer_file);
		CHECK(sys_write_call(args) == (intptr_t)sz);
		CHECK(prepare_calls == expect_prep);
		CHECK(fd_lookup_calls == 1U);
		check_balanced();

		/* pread */
		reset_world();
		bind_fd(&outer_file);
		CHECK(sys_positional_call(args, 0) == (intptr_t)sz);
		CHECK(prepare_calls == expect_prep);
		CHECK(prepare_log[0].offset == 1000);
		if (expect_prep == 2U) {
			CHECK(prepare_log[1].offset == (off_t)(1000U + CHUNK_8M));
			CHECK(prepare_log[1].length == 1U);
		}
		CHECK(fd_lookup_calls == 1U);
		check_balanced();

		/* pwrite */
		reset_world();
		bind_fd(&outer_file);
		CHECK(sys_positional_call(args, 1) == (intptr_t)sz);
		CHECK(prepare_calls == expect_prep);
		CHECK(prepare_log[0].offset == 1000);
		if (expect_prep == 2U) {
			CHECK(prepare_log[1].offset == (off_t)(1000U + CHUNK_8M));
			CHECK(prepare_log[1].length == 1U);
		}
		CHECK(fd_lookup_calls == 1U);
		check_balanced();
	}

	/* readv and writev slicing [5 MiB, 5 MiB, 2 MiB] into 8 MiB + 4 MiB. */
	reset_world();
	bind_fd(&outer_file);
	iov[0].base = 0x10000U;
	iov[0].length = 5U * 1024U * 1024U;
	iov[1].base = 0x600000U;
	iov[1].length = 5U * 1024U * 1024U;
	iov[2].base = 0xc00000U;
	iov[2].length = 2U * 1024U * 1024U;
	args[0] = STUB_FD_NUM;
	args[1] = (uintptr_t)iov;
	args[2] = 3U;
	CHECK(sys_vector_call(args, 0) == (intptr_t)(12U * 1024U * 1024U));
	CHECK(prepare_calls == 2U);
	CHECK(prepare_log[0].length == CHUNK_8M);
	CHECK(prepare_log[1].length == 4U * 1024U * 1024U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	CHECK(sys_vector_call(args, 1) == (intptr_t)(12U * 1024U * 1024U));
	CHECK(prepare_calls == 2U);
	CHECK(prepare_log[0].length == CHUNK_8M);
	CHECK(prepare_log[1].length == 4U * 1024U * 1024U);
	CHECK(fd_lookup_calls == 1U);
	check_balanced();

	/* Failure on second prepare returns bytes already moved; on first returns -errno. */
	reset_world();
	bind_fd(&outer_file);
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000U;
	args[2] = CHUNK_8M + 4096U;
	prepare_fail_on_call = 2U;
	prepare_fail_error = ETIMEDOUT;
	CHECK(sys_read_call(args) == (intptr_t)CHUNK_8M);
	CHECK(prepare_calls == 2U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	prepare_fail_on_call = 1U;
	prepare_fail_error = ETIMEDOUT;
	CHECK(sys_read_call(args) == -ETIMEDOUT);
	CHECK(prepare_calls == 1U);
	check_balanced();

	/* Short transfer in first 8 MiB chunk stops without preparing chunk 2. */
	reset_world();
	bind_fd(&outer_file);
	transfer_short_limit = 512U;
	res = sys_read_call(args);
	CHECK(res == 512);
	CHECK(prepare_calls == 1U);
	check_balanced();

	/* O_APPEND write across 8 MiB boundary continues sequentially at EOF. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDWR | O_APPEND);
	atomic_store_release(&inner_file.f_flags, O_RDWR | O_APPEND);
	append_eof = 4096U;
	bind_fd(&outer_file);
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000U;
	args[2] = CHUNK_8M + 2048U;
	CHECK(sys_write_call(args) == (intptr_t)(CHUNK_8M + 2048U));
	CHECK(prepare_calls == 2U);
	CHECK(append_eof == 4096U + CHUNK_8M + 2048U);
	CHECK(append_written_offsets[0] == 4096U);
	check_balanced();
}

/*
 * Verifies keeper -EAGAIN retry counts (7 succeeds, 8 reports EIO) and that
 * ordinary or non-keeper files never prepare, split, or retry -EAGAIN.
 */
static void
test_io_eagain_and_ordinary(void)
{
	uintptr_t args[6];
	struct syscall_iovec iov[1];
	unsigned op;

	/* Tests 7 EAGAINs (pass) and 8 EAGAINs (EIO) across all 6 I/O entries. */
	for (op = 0U; op < 6U; op++) {
		/* 7 EAGAINs then success on 8th attempt. */
		reset_world();
		bind_fd(&outer_file);
		transfer_eagain_left = 7U;
		memset(args, 0, sizeof(args));
		iov[0].base = 0x10000U;
		iov[0].length = 4096U;
		args[0] = STUB_FD_NUM;
		if (op < 4U) {
			args[1] = 0x10000U;
			args[2] = 4096U;
			args[3] = 256U;
		} else {
			args[1] = (uintptr_t)iov;
			args[2] = 1U;
		}

		if (op == 0U)
			CHECK(sys_read_call(args) == 4096);
		else if (op == 1U)
			CHECK(sys_write_call(args) == 4096);
		else if (op == 2U)
			CHECK(sys_positional_call(args, 0) == 4096);
		else if (op == 3U)
			CHECK(sys_positional_call(args, 1) == 4096);
		else if (op == 4U)
			CHECK(sys_vector_call(args, 0) == 4096);
		else
			CHECK(sys_vector_call(args, 1) == 4096);
		CHECK(prepare_calls == 8U);
		CHECK(fd_lookup_calls == 1U);
		check_balanced();

		/* 8 EAGAINs -> EIO. */
		reset_world();
		bind_fd(&outer_file);
		transfer_eagain_left = 8U;
		if (op == 0U)
			CHECK(sys_read_call(args) == -EIO);
		else if (op == 1U)
			CHECK(sys_write_call(args) == -EIO);
		else if (op == 2U)
			CHECK(sys_positional_call(args, 0) == -EIO);
		else if (op == 3U)
			CHECK(sys_positional_call(args, 1) == -EIO);
		else if (op == 4U)
			CHECK(sys_vector_call(args, 0) == -EIO);
		else
			CHECK(sys_vector_call(args, 1) == -EIO);
		CHECK(prepare_calls == 8U);
		CHECK(fd_lookup_calls == 1U);
		check_balanced();
	}

	/* Ordinary file (> 8 MiB): 0 prepares, 0 splits. */
	reset_world();
	bind_fd(&plain_file);
	memset(args, 0, sizeof(args));
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000U;
	args[2] = CHUNK_8M + 4096U;
	args[3] = 0U;
	CHECK(sys_read_call(args) == (intptr_t)(CHUNK_8M + 4096U));
	CHECK(prepare_calls == 0U);
	CHECK(io_begin_calls == 1U);
	CHECK(pin_calls == 1U);
	check_balanced();

	/* Ordinary file returning -EAGAIN (O_NONBLOCK) is NOT retried. */
	reset_world();
	bind_fd(&plain_file);
	transfer_eagain_left = 3U;
	args[2] = 4096U;
	CHECK(sys_read_call(args) == -EAGAIN);
	CHECK(prepare_calls == 0U);
	CHECK(transfer_calls == 1U);
	check_balanced();

	/* Prepared file WITHOUT f_keeper returning -EAGAIN is NOT retried. */
	reset_world();
	inner_file.f_keeper = NULL;
	bind_fd(&outer_file);
	transfer_eagain_left = 3U;
	CHECK(sys_read_call(args) == -EAGAIN);
	CHECK(prepare_calls == 1U);
	CHECK(transfer_calls == 1U);
	check_balanced();
}

/*
 * Verifies mmap how selection (all 4 cases) and post-enter pwrite check,
 * lseek FILE_PREPARE_NONE, getdents pre-pin prepare/retry, and ftruncate.
 */
static void
test_mmap_lseek_getdents_ftruncate(void)
{
	uintptr_t args[6];
	struct dirent_record dirents[4];

	/* mmap case 1: MAP_PRIVATE + O_RDONLY -> FILE_PREPARE_MAP, unrounded length. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	atomic_store_release(&inner_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	memset(args, 0, sizeof(args));
	args[0] = 0U;
	args[1] = 5000U;
	args[2] = PROT_READ;
	args[3] = MAP_PRIVATE;
	args[4] = STUB_FD_NUM;
	args[5] = 4096U;
	CHECK(sys_mmap_call(args) == 0x20000000);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_MAP);
	CHECK(prepare_log[0].offset == 4096);
	CHECK(prepare_log[0].length == 5000U);
	CHECK(last_vm_map_file == &inner_file);
	CHECK(last_vm_map_data_size == 5000U);
	check_balanced();

	/* mmap case 2: MAP_PRIVATE + O_RDWR + PROT_WRITE -> FILE_PREPARE_MAP. */
	reset_world();
	bind_fd(&outer_file);
	args[2] = PROT_READ | PROT_WRITE;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == 0x20000000);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_MAP);
	CHECK(last_vm_map_file == &inner_file);
	check_balanced();

	/* mmap case 3: MAP_SHARED + O_RDONLY + PROT_READ -> FILE_PREPARE_MAP. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	atomic_store_release(&inner_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	args[2] = PROT_READ;
	args[3] = MAP_SHARED;
	CHECK(sys_mmap_call(args) == 0x20000000);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_MAP);
	CHECK(last_vm_map_file == &inner_file);
	check_balanced();

	/* mmap case 4a: MAP_SHARED + O_RDWR + PROT_READ -> FILE_PREPARE_MAP_WRITE. */
	reset_world();
	bind_fd(&outer_file);
	args[2] = PROT_READ;
	args[3] = MAP_SHARED;
	CHECK(sys_mmap_call(args) == 0x20000000);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_MAP_WRITE);
	CHECK(last_vm_map_file == &inner_file);
	check_balanced();

	/*
	 * mmap case 4b: MAP_SHARED | PROT_WRITE with outer->f_ops->pwrite == NULL
	 * and inner->f_ops->pwrite != NULL succeeds (pwrite checked post-enter).
	 */
	reset_world();
	CHECK(outer_file.f_ops->pwrite == NULL);
	CHECK(inner_file.f_ops->pwrite != NULL);
	bind_fd(&outer_file);
	args[2] = PROT_READ | PROT_WRITE;
	args[3] = MAP_SHARED;
	CHECK(sys_mmap_call(args) == 0x20000000);
	CHECK(prepare_calls == 1U);
	CHECK(prepare_log[0].how == FILE_PREPARE_MAP_WRITE);
	CHECK(last_vm_map_file == &inner_file);
	check_balanced();

	/* mmap MAP_SHARED | PROT_WRITE with inner->f_ops->pwrite == NULL fails EACCES. */
	reset_world();
	inner_ops.pwrite = NULL;
	bind_fd(&outer_file);
	args[2] = PROT_READ | PROT_WRITE;
	args[3] = MAP_SHARED;
	CHECK(sys_mmap_call(args) == -EACCES);
	CHECK(prepare_calls == 1U);
	CHECK(vm_map_calls == 0U);
	check_balanced();

	/* mmap permission failures on outer flags happen before prepare. */
	reset_world();
	atomic_store_release(&outer_file.f_flags, O_RDONLY);
	bind_fd(&outer_file);
	args[2] = PROT_READ | PROT_WRITE;
	args[3] = MAP_SHARED;
	CHECK(sys_mmap_call(args) == -EACCES);
	CHECK(prepare_calls == 0U);
	check_balanced();

	reset_world();
	atomic_store_release(&outer_file.f_flags, O_WRONLY);
	bind_fd(&outer_file);
	args[2] = PROT_READ;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == -EACCES);
	CHECK(prepare_calls == 0U);
	check_balanced();

	/* mmap invalid prot or W|X on prepared/delegated file fails before prepare. */
	reset_world();
	bind_fd(&outer_file);
	args[2] = PROT_WRITE | PROT_EXEC;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == -EACCES);
	CHECK(prepare_calls == 0U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	args[2] = PROT_READ | 0x40U;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == -EINVAL);
	CHECK(prepare_calls == 0U);
	check_balanced();

	/* mmap prepare failure drops outer file reference and maps EAGAIN to EIO. */
	reset_world();
	bind_fd(&outer_file);
	prepare_fail_on_call = 1U;
	prepare_fail_error = ETIMEDOUT;
	args[2] = PROT_READ;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == -ETIMEDOUT);
	CHECK(prepare_calls == 1U);
	CHECK(vm_map_calls == 0U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	prepare_fail_on_call = 1U;
	prepare_fail_error = EAGAIN;
	args[2] = PROT_READ;
	args[3] = MAP_PRIVATE;
	CHECK(sys_mmap_call(args) == -EIO);
	CHECK(prepare_calls == 1U);
	CHECK(vm_map_calls == 0U);
	check_balanced();

	/* read prepare returning EAGAIN is normalized to EIO. */
	reset_world();
	bind_fd(&outer_file);
	prepare_fail_on_call = 1U;
	prepare_fail_error = EAGAIN;
	args[0] = STUB_FD_NUM;
	args[1] = 0x10000000U;
	args[2] = 64U;
	CHECK(sys_read_call(args) == -EIO);
	CHECK(prepare_calls == 1U);
	check_balanced();

	/* lseek enters inner with FILE_PREPARE_NONE (0 prepare calls). */
	reset_world();
	bind_fd(&outer_file);
	args[0] = STUB_FD_NUM;
	args[1] = 1234U;
	args[2] = SEEK_SET;
	CHECK(sys_lseek_call(args) == 1234);
	CHECK(prepare_calls == 0U);
	CHECK(seek_calls == 1U);
	CHECK(last_seek_file == &inner_file);
	check_balanced();

	/* getdents prepares before pin and retries EAGAIN 7 times -> pass, 8 -> EIO. */
	reset_world();
	bind_fd(&dir_file);
	readdir_eagain_left = 7U;
	args[0] = STUB_FD_NUM;
	args[1] = (uintptr_t)dirents;
	args[2] = sizeof(dirents);
	CHECK(sys_getdents_call(args) ==
	      (intptr_t)(2U * sizeof(struct dirent_record)));
	CHECK(prepare_calls == 8U);
	CHECK(prepare_log[0].how == FILE_PREPARE_READDIR);
	CHECK(prepare_log[0].pins_held == 0U);
	CHECK(readdir_many_calls == 8U);
	check_balanced();

	reset_world();
	bind_fd(&dir_file);
	readdir_eagain_left = 8U;
	CHECK(sys_getdents_call(args) == -EIO);
	CHECK(prepare_calls == 8U);
	CHECK(readdir_many_calls == 8U);
	check_balanced();

	/* Ordinary directory in getdents never calls prepare and never retries EAGAIN. */
	reset_world();
	bind_fd(&plain_dir_file);
	readdir_eagain_left = 2U;
	CHECK(sys_getdents_call(args) == -EAGAIN);
	CHECK(prepare_calls == 0U);
	CHECK(readdir_many_calls == 1U);
	check_balanced();

	/* ftruncate routes through file_truncate_limited_cred and propagates SIGXFSZ. */
	reset_world();
	bind_fd(&outer_file);
	file_trunc_error = EFBIG;
	file_trunc_limit_hit = 1;
	args[0] = STUB_FD_NUM;
	args[1] = 8192U;
	CHECK(sys_truncate_call(args, 1) == -EFBIG);
	CHECK(file_trunc_calls == 1U);
	CHECK(inode_trunc_calls == 0U);
	CHECK(sigxfsz_count == 1U);
	check_balanced();
}

/*
 * Verifies E2 ESTALE retries (8 -> pass, 9 -> ENOENT) on external path calls
 * and direct ESTALE return (no retry) on fd calls and non-external mounts.
 */
static void
test_e2_estale_retries(void)
{
	uintptr_t args[6];
	struct stat st;
	struct timespec ts[2];
	const char *p1 = "/ext/src";
	const char *p2 = "/ext/dst";

	ts[0].tv_sec = 100;
	ts[0].tv_nsec = 0;
	ts[1].tv_sec = 200;
	ts[1].tv_nsec = 0;

	/* 1. stat: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE, fstat -> ESTALE. */
	reset_world();
	estale_getattr_left = 8U;
	memset(args, 0, sizeof(args));
	args[0] = (uintptr_t)p1;
	args[1] = (uintptr_t)&st;
	CHECK(sys_stat_path_call(args, 0, 0) == 0);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	estale_getattr_left = 9U;
	CHECK(sys_stat_path_call(args, 0, 0) == -ENOENT);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_getattr_left = 1U;
	CHECK(sys_stat_path_call(args, 0, 0) == -ESTALE);
	CHECK(lookup_path_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	estale_getattr_left = 1U;
	args[0] = STUB_FD_NUM;
	args[1] = (uintptr_t)&st;
	CHECK(sys_fstat_call(args) == -ESTALE);
	check_balanced();

	/* 2. truncate: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE, ftruncate -> ESTALE. */
	reset_world();
	estale_trunc_left = 8U;
	args[0] = (uintptr_t)p1;
	args[1] = 128U;
	CHECK(sys_truncate_call(args, 0) == 0);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	estale_trunc_left = 9U;
	CHECK(sys_truncate_call(args, 0) == -ENOENT);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_trunc_left = 1U;
	CHECK(sys_truncate_call(args, 0) == -ESTALE);
	CHECK(lookup_path_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	file_trunc_error = ESTALE;
	args[0] = STUB_FD_NUM;
	args[1] = 128U;
	CHECK(sys_truncate_call(args, 1) == -ESTALE);
	CHECK(file_trunc_calls == 1U);
	check_balanced();

	/* 3. mkdir: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE. */
	reset_world();
	stub_lookup_exists = 0;
	estale_mkdir_left = 8U;
	CHECK(sys_mutation_common(KERN_SYS_mkdir, AT_FDCWD, (uintptr_t)p1,
				  0755U, AT_FDCWD, 0U) == 0);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	stub_lookup_exists = 0;
	estale_mkdir_left = 9U;
	CHECK(sys_mutation_common(KERN_SYS_mkdir, AT_FDCWD, (uintptr_t)p1,
				  0755U, AT_FDCWD, 0U) == -ENOENT);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	stub_lookup_exists = 0;
	estale_mkdir_left = 1U;
	CHECK(sys_mutation_common(KERN_SYS_mkdir, AT_FDCWD, (uintptr_t)p1,
				  0755U, AT_FDCWD, 0U) == -ESTALE);
	CHECK(lookup_parent_calls == 1U);
	check_balanced();

	/* 4. unlink: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE. */
	reset_world();
	estale_unlink_left = 8U;
	CHECK(sys_mutation_common(KERN_SYS_unlink, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == 0);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	estale_unlink_left = 9U;
	CHECK(sys_mutation_common(KERN_SYS_unlink, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == -ENOENT);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_unlink_left = 1U;
	CHECK(sys_mutation_common(KERN_SYS_unlink, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == -ESTALE);
	CHECK(lookup_parent_calls == 1U);
	check_balanced();

	/* 5. rmdir: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE. */
	reset_world();
	estale_rmdir_left = 8U;
	CHECK(sys_mutation_common(KERN_SYS_rmdir, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == 0);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	estale_rmdir_left = 9U;
	CHECK(sys_mutation_common(KERN_SYS_rmdir, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == -ENOENT);
	CHECK(lookup_parent_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_rmdir_left = 1U;
	CHECK(sys_mutation_common(KERN_SYS_rmdir, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, 0U) == -ESTALE);
	CHECK(lookup_parent_calls == 1U);
	check_balanced();

	/* 6. rename: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE. */
	reset_world();
	estale_rename_left = 8U;
	CHECK(sys_mutation_common(KERN_SYS_rename, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, (uintptr_t)p2) == 0);
	CHECK(lookup_parent_calls == 18U);
	check_balanced();

	reset_world();
	estale_rename_left = 9U;
	CHECK(sys_mutation_common(KERN_SYS_rename, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, (uintptr_t)p2) == -ENOENT);
	CHECK(lookup_parent_calls == 18U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_rename_left = 1U;
	CHECK(sys_mutation_common(KERN_SYS_rename, AT_FDCWD, (uintptr_t)p1,
				  0U, AT_FDCWD, (uintptr_t)p2) == -ESTALE);
	CHECK(lookup_parent_calls == 2U);
	check_balanced();

	/* 7. chmod: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE, fchmod -> ESTALE. */
	reset_world();
	estale_setattr_left = 8U;
	CHECK(sys_chmod_common(AT_FDCWD, (uintptr_t)p1, -1, 0600U, 0) == 0);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	estale_setattr_left = 9U;
	CHECK(sys_chmod_common(AT_FDCWD, (uintptr_t)p1, -1, 0600U, 0) == -ENOENT);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_setattr_left = 1U;
	CHECK(sys_chmod_common(AT_FDCWD, (uintptr_t)p1, -1, 0600U, 0) == -ESTALE);
	CHECK(lookup_path_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	estale_setattr_left = 1U;
	CHECK(sys_chmod_common(AT_FDCWD, 0U, STUB_FD_NUM, 0600U, 0) == -ESTALE);
	check_balanced();

	/* 8. chown: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE, fchown -> ESTALE. */
	reset_world();
	estale_setattr_left = 8U;
	CHECK(sys_chown_common(AT_FDCWD, (uintptr_t)p1, -1, 1000U, 1000U, 0) == 0);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	estale_setattr_left = 9U;
	CHECK(sys_chown_common(AT_FDCWD, (uintptr_t)p1, -1, 1000U, 1000U, 0) == -ENOENT);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_setattr_left = 1U;
	CHECK(sys_chown_common(AT_FDCWD, (uintptr_t)p1, -1, 1000U, 1000U, 0) == -ESTALE);
	CHECK(lookup_path_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	estale_setattr_left = 1U;
	CHECK(sys_chown_common(AT_FDCWD, 0U, STUB_FD_NUM, 1000U, 1000U, 0) == -ESTALE);
	check_balanced();

	/* 9. utimens: 8 ESTALE -> pass, 9 -> ENOENT, plain -> ESTALE, futimens -> ESTALE. */
	reset_world();
	estale_setattr_left = 8U;
	CHECK(sys_utimens_common(AT_FDCWD, (uintptr_t)p1, -1, (uintptr_t)ts, 0) == 0);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	estale_setattr_left = 9U;
	CHECK(sys_utimens_common(AT_FDCWD, (uintptr_t)p1, -1, (uintptr_t)ts, 0) == -ENOENT);
	CHECK(lookup_path_calls == 9U);
	check_balanced();

	reset_world();
	stub_resolve_mount = &mount_plain;
	estale_setattr_left = 1U;
	CHECK(sys_utimens_common(AT_FDCWD, (uintptr_t)p1, -1, (uintptr_t)ts, 0) == -ESTALE);
	CHECK(lookup_path_calls == 1U);
	check_balanced();

	reset_world();
	bind_fd(&outer_file);
	estale_setattr_left = 1U;
	CHECK(sys_utimens_common(AT_FDCWD, 0U, STUB_FD_NUM, (uintptr_t)ts, 0) == -ESTALE);
	check_balanced();
}
