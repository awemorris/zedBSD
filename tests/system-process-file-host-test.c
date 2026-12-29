/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for KERN_SYSTEM_GET_PROCESS_FILE and
 * KERN_SYSTEM_GET_PROCESS_LOCK (src/kern/dev/system-process-file.c and
 * src/kern/dev/system-process-file-logic.c).
 *
 * Stubs the surrounding kernel subsystems (uaccess, process, cred, filedesc,
 * VFS, record locks, sockets, vmspace) so the actual kernel code runs on the
 * host under strict compiler warnings.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/netinet.h>
#include <uapi/socket.h>
#include <uapi/system.h>
#include <uapi/un.h>

/* Suppress kernel internal headers in favor of the minimal host stubs below. */
#define KERN_KERN_CRED_H
#define KERN_KERN_FD_OBJECT_H
#define KERN_KERN_FILE_H
#define KERN_KERN_FILEDESC_H
#define KERN_KERN_INODE_H
#define KERN_KERN_LOCK_H
#define KERN_KERN_MOUNT_H
#define KERN_KERN_NAMEI_H
#define KERN_KERN_NET_INET_SOCKET_H
#define KERN_KERN_NET_SOCKET_H
#define KERN_KERN_NET_TCP_SOCKET_H
#define KERN_KERN_PATH_BUFFER_H
#define KERN_KERN_PIPE_H
#define KERN_KERN_PROCESS_H
#define KERN_KERN_RECORD_LOCK_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_UACCESS_H
#define KERN_KERN_VMSPACE_H
#define KERN_KERN_ATOMIC_H
#define KERN_KERN_KCRT_H

#define KERN_OPEN_MAX			1024
#define KERN_PATH_MAX			4096U
#define KERN_PATH_BUFFER_BYTES		KERN_PATH_MAX
#define FILEDESC_CLOEXEC		0x00000001U
#define FILESYSTEM_EXTERNAL		0x00000008U
#define INODE_DEAD			0x00000004U
#define INET_SOCKET_CONNECTED		0x0002U

#define RECORD_LOCK_KIND_POSIX		1U
#define RECORD_LOCK_KIND_OFD		2U
#define RECORD_LOCK_KIND_FLOCK		3U
#define RECORD_LOCK_TYPE_READ		1U
#define RECORD_LOCK_TYPE_WRITE		2U
#define RECORD_LOCK_FLAG_WAITERS	0x1U
#define RECORD_LOCK_SUMMARY_READ	0x01U
#define RECORD_LOCK_SUMMARY_WRITE	0x02U
#define RECORD_LOCK_SUMMARY_WHOLE	0x04U

#ifndef S_IFMT
#define S_IFMT		0170000U
#define S_IFREG		0100000U
#define S_IFDIR		0040000U
#endif

enum fd_object_type {
	FD_OBJECT_NONE = 0,
	FD_OBJECT_FILE,
	FD_OBJECT_HANDLE,
};

enum inode_type {
	INODE_NONE = 0,
	INODE_REG,
	INODE_DIR,
	INODE_BLOCK,
	INODE_CHAR,
	INODE_SYMLINK,
	INODE_SOCKET,
	INODE_FIFO,
};

enum vm_region_backing {
	VM_BACKING_ANON = 0,
	VM_BACKING_FILE,
	VM_BACKING_DEVICE,
};

struct spinlock {
	int held;
};

struct mutex {
	int held;
};

struct rwlock {
	int readers;
};

struct ucred {
	uid_t euid;
	int refs;
};

struct filesystem_type {
	unsigned fs_flags;
};

struct mount {
	const struct filesystem_type *m_type;
	dev_t m_dev;
};

struct inode {
	enum inode_type i_type;
	struct mount *i_mount;
	ino_t i_ino;
	dev_t i_rdev;
	off_t i_size;
	nlink_t i_linkcount;
	unsigned i_flags;
	const char *test_path;
};

struct path {
	struct mount *p_mount;
	struct inode *p_inode;
};

struct cwdinfo {
	struct spinlock lock;
	struct path root;
	struct path cwd;
	int refs;
};

struct file {
	uint64_t f_serial;
	struct path f_path;
	struct inode *f_inode;
	off_t f_offset;
	unsigned f_flags;
	struct mutex f_lock;
	int is_pipe;
	struct socket *socket;
	int refs;
};

struct fd_object {
	enum fd_object_type type;
	union {
		struct file *file;
		void *handle;
	} data;
};

enum filedesc_slot_state {
	FILEDESC_SLOT_FREE = 0,
	FILEDESC_SLOT_RESERVED,
	FILEDESC_SLOT_LIVE,
};

struct filedesc_entry {
	struct fd_object object;
	unsigned flags;
	enum filedesc_slot_state state;
};

struct filedesc {
	struct spinlock lock;
	struct filedesc_entry *entries;
	unsigned capacity;
	int refs;
};

struct vm_region {
	uintptr_t start;
	size_t size;
	uint32_t prot;
	enum vm_region_backing backing;
	struct file *file;
	struct vm_region *next;
};

struct vmspace {
	struct rwlock lock;
	struct vm_region *regions;
	int refs;
};

struct process {
	pid_t pid;
	struct spinlock lock;
	struct ucred *cred;
	struct cwdinfo *cwdi;
	struct filedesc *fd;
	struct vmspace *vmspace;
	int refs;
};

struct thread {
	struct process *proc;
};

struct socket;

struct socket_ops {
	int (*getsockname)(struct socket *, struct sockaddr *, socklen_t *);
};

struct socket {
	int family;
	int type;
	int protocol;
	struct spinlock lock;
	const struct socket_ops *ops;
	char unix_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
};

struct inet_socket {
	struct socket socket;
	uint32_t local_address;
	uint32_t remote_address;
	uint16_t local_port;
	uint16_t remote_port;
	unsigned inet_flags;
	int family;
	struct in6_addr local6;
	struct in6_addr remote6;
	unsigned mapped;
};

struct tcp_socket {
	struct inet_socket inet;
	unsigned state;
};

struct record_lock_view {
	unsigned kind;
	unsigned type;
	unsigned flags;
	int64_t start;
	int64_t end;
};

struct stub_lock_item {
	struct inode *inode;
	struct process *process;
	struct file *file;
	struct record_lock_view view;
};

/* Global stub state controlled by test cases. */
static struct thread stub_curthread;
static struct thread *curthread = &stub_curthread;
static struct process *stub_processes[16];
static unsigned stub_process_count;
static struct stub_lock_item stub_locks[32];
static unsigned stub_lock_count;
static int stub_copyout_called;
static int stub_getattr_called;
static int stub_external_getattr_forbidden;
static void (*stub_on_path_lookup)(void);

static unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->held++;
	return 0UL;
}

static void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->held--;
}

#if UINTPTR_MAX <= 0xffffffffU
static int
mutex_trylock(struct mutex *mutex)
{
	if (mutex->held != 0)
		return 0;
	mutex->held = 1;
	return 1;
}

static void
mutex_unlock(struct mutex *mutex)
{
	mutex->held = 0;
}
#endif

static void
rwlock_rlock(struct rwlock *lock)
{
	lock->readers++;
}

static void
rwlock_runlock(struct rwlock *lock)
{
	lock->readers--;
}

static void
kern_memset(void *dst, int value, size_t size)
{
	memset(dst, value, size);
}

static void
kern_memcpy(void *dst, const void *src, size_t size)
{
	memcpy(dst, src, size);
}

static uint64_t
atomic_u64_load_acquire(const volatile uint64_t *pointer)
{
	return *pointer;
}

static int
copyin(uintptr_t source, void *destination, size_t size)
{
	memcpy(destination, (const void *)source, size);
	return 0;
}

static int
copyout(const void *source, uintptr_t destination, size_t size)
{
	stub_copyout_called++;
	memcpy((void *)destination, source, size);
	return 0;
}

static struct process *
process_find_ref(pid_t pid)
{
	unsigned i;

	for (i = 0U; i < stub_process_count; i++) {
		if (stub_processes[i] != NULL &&
		    stub_processes[i]->pid == pid) {
			stub_processes[i]->refs++;
			return stub_processes[i];
		}
	}
	return NULL;
}

static void
process_release(struct process *process)
{
	if (process != NULL)
		process->refs--;
}

static struct ucred *
cred_process_ref(struct process *process)
{
	if (process == NULL || process->cred == NULL)
		return NULL;
	process->cred->refs++;
	return process->cred;
}

static void
cred_release(struct ucred *cred)
{
	if (cred != NULL)
		cred->refs--;
}

static void
cwdinfo_retain(struct cwdinfo *cwdi)
{
	if (cwdi != NULL)
		cwdi->refs++;
}

static void
cwdinfo_release(struct cwdinfo *cwdi)
{
	if (cwdi != NULL)
		cwdi->refs--;
}

static void
path_init(struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

static void
path_set(struct path *path, struct mount *mountp, struct inode *inode)
{
	path->p_mount = mountp;
	path->p_inode = inode;
}

static void
path_release(struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

static void
filedesc_ref(struct filedesc *fd)
{
	if (fd != NULL)
		fd->refs++;
}

static void
filedesc_destroy(struct filedesc *fd)
{
	if (fd != NULL)
		fd->refs--;
}

static void
fd_object_clear(struct fd_object *object)
{
	object->type = FD_OBJECT_NONE;
	object->data.file = NULL;
}

static int
fd_object_put(struct fd_object *object)
{
	if (object->type == FD_OBJECT_FILE && object->data.file != NULL)
		object->data.file->refs--;
	fd_object_clear(object);
	return 0;
}

static void
file_ref(struct file *file)
{
	if (file != NULL)
		file->refs++;
}

static int
file_close(struct file *file)
{
	if (file != NULL)
		file->refs--;
	return 0;
}

static int
file_status_flags_get(const struct file *file)
{
	return file != NULL ? (int)file->f_flags : 0;
}

static int
filedesc_get_object_ref(struct filedesc *fd, int descriptor, struct fd_object *result)
{
	if (fd == NULL || descriptor < 0 || (unsigned)descriptor >= fd->capacity)
		return EBADF;
	if (fd->entries[descriptor].state != FILEDESC_SLOT_LIVE)
		return EBADF;
	*result = fd->entries[descriptor].object;
	if (result->type == FD_OBJECT_FILE && result->data.file != NULL)
		result->data.file->refs++;
	return 0;
}

static int
filedesc_get_flags(struct filedesc *fd, int descriptor, unsigned *flags)
{
	if (fd == NULL || descriptor < 0 || (unsigned)descriptor >= fd->capacity)
		return EBADF;
	if (fd->entries[descriptor].state != FILEDESC_SLOT_LIVE)
		return EBADF;
	*flags = fd->entries[descriptor].flags;
	return 0;
}

static void
vmspace_ref(struct vmspace *vm)
{
	if (vm != NULL)
		vm->refs++;
}

static void
vmspace_put(struct vmspace *vm)
{
	if (vm != NULL)
		vm->refs--;
}

static dev_t
mount_device_number(const struct mount *mountp)
{
	return mountp != NULL ? mountp->m_dev : 0;
}

static int
inode_getattr(struct inode *inode, struct stat *status)
{
	stub_getattr_called++;
	if (stub_external_getattr_forbidden &&
	    inode != NULL &&
	    inode->i_mount != NULL &&
	    inode->i_mount->m_type != NULL &&
	    (inode->i_mount->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U) {
		fprintf(stderr, "FAIL: inode_getattr called on external mount\n");
		exit(1);
	}

	memset(status, 0, sizeof(*status));
	status->st_dev = mount_device_number(inode->i_mount);
	status->st_ino = inode->i_ino;
	status->st_rdev = inode->i_rdev;
	status->st_size = inode->i_size;
	status->st_nlink = inode->i_linkcount;
	return 0;
}

static char *
kern_path_buffer_get(void)
{
	return malloc(KERN_PATH_BUFFER_BYTES);
}

static void
kern_path_buffer_put(char *buffer)
{
	free(buffer);
}

static int
fs_path_of(const struct cwdinfo *context, const struct path *target, char *buffer, size_t capacity)
{
	(void)context;
	if (stub_on_path_lookup != NULL)
		stub_on_path_lookup();
	if (target == NULL || target->p_inode == NULL || target->p_inode->test_path == NULL)
		return ENOENT;
	if (strlen(target->p_inode->test_path) >= capacity)
		return ERANGE;
	strcpy(buffer, target->p_inode->test_path);
	return 0;
}

static int
pipe_file_is_pipe(const struct file *file)
{
	return file != NULL && file->is_pipe;
}

static struct socket *
socket_from_file(struct file *file)
{
	return file != NULL ? file->socket : NULL;
}

static int
record_lock_report(struct inode *inode, struct process *process, struct file *file,
    unsigned ordinal, struct record_lock_view *view)
{
	unsigned i;
	unsigned seen;

	seen = 0U;
	for (i = 0U; i < stub_lock_count; i++) {
		const struct stub_lock_item *item = &stub_locks[i];
		int match = 0;

		if (item->inode != inode)
			continue;
		if (item->view.kind == RECORD_LOCK_KIND_POSIX) {
			if (process != NULL && item->process == process)
				match = 1;
		} else {
			if (file != NULL && item->file == file)
				match = 1;
		}
		if (!match)
			continue;
		if (seen == ordinal) {
			*view = item->view;
			return 0;
		}
		seen++;
	}
	return ENOENT;
}

static unsigned
record_lock_summary(struct inode *inode, struct process *process, struct file *file)
{
	unsigned i;
	unsigned summary;

	summary = 0U;
	for (i = 0U; i < stub_lock_count; i++) {
		const struct stub_lock_item *item = &stub_locks[i];
		int match = 0;

		if (item->inode != inode)
			continue;
		if (item->view.kind == RECORD_LOCK_KIND_POSIX) {
			if (process != NULL && item->process == process)
				match = 1;
		} else {
			if (file != NULL && item->file == file)
				match = 1;
		}
		if (!match)
			continue;
		if (item->view.type == RECORD_LOCK_TYPE_READ)
			summary |= RECORD_LOCK_SUMMARY_READ;
		if (item->view.type == RECORD_LOCK_TYPE_WRITE)
			summary |= RECORD_LOCK_SUMMARY_WRITE;
		if (item->view.start == 0 && item->view.end == INT64_MAX)
			summary |= RECORD_LOCK_SUMMARY_WHOLE;
	}
	return summary;
}

static int
stub_unix_getsockname(struct socket *socket, struct sockaddr *address, socklen_t *length)
{
	struct sockaddr_un un;
	size_t len;

	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	strncpy(un.sun_path, socket->unix_path, sizeof(un.sun_path) - 1U);
	len = sizeof(un);
	if (*length < len)
		len = *length;
	memcpy(address, &un, len);
	*length = sizeof(un);
	return 0;
}

#ifndef SYSTEM_PROCESS_FILE_C
#define SYSTEM_PROCESS_FILE_C "../src/kern/dev/system-process-file.c"
#endif
#include SYSTEM_PROCESS_FILE_C

static int failures;

static void
check(int condition, const char *name)
{
	if (!condition) {
		printf("FAIL %s\n", name);
		failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

static int
bytes_are_zero(const void *ptr, size_t size)
{
	const unsigned char *p = ptr;
	size_t i;

	for (i = 0U; i < size; i++) {
		if (p[i] != 0U)
			return 0;
	}
	return 1;
}

struct logic_probe_state {
	int has_cwd;
	int has_root;
	int fd_present[16];
	unsigned fd_limit;
	int mapped_count;
};

static int
logic_probe(void *ctx, uint32_t slot, int32_t index)
{
	struct logic_probe_state *s = ctx;

	if (slot == KERN_SYSTEM_PROCESS_FILE_CWD)
		return s->has_cwd ? 1 : 0;
	if (slot == KERN_SYSTEM_PROCESS_FILE_ROOT)
		return s->has_root ? 1 : 0;
	if (slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
		if (index < 0 || (unsigned)index >= s->fd_limit)
			return -1;
		return s->fd_present[index] ? 1 : 0;
	}
	if (slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		if (index < 0 || index >= s->mapped_count)
			return -1;
		return 1;
	}
	return -1;
}

static void
test_logic_unit(void)
{
	struct logic_probe_state state;
	uint32_t slot;
	int32_t index;
	char buf[256];
	char long_path[400];
	uint32_t flags;
	int error;

	memset(&state, 0, sizeof(state));
	state.has_cwd = 1;
	state.has_root = 1;
	state.fd_limit = 8U;
	state.fd_present[0] = 1;
	state.fd_present[3] = 1;
	state.fd_present[7] = 1;
	state.mapped_count = 2;

	/* START -> CWD -> ROOT -> fd 0 -> fd 3 -> fd 7 -> MAPPED 0 -> MAPPED 1 -> ENOENT. */
	error = system_process_file_next_cursor(KERN_SYSTEM_PROCESS_FILE_START, 0,
	    8U, 16U, logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_CWD && index == 0,
	    "logic START->CWD");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_ROOT && index == 0,
	    "logic CWD->ROOT");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR && index == 0,
	    "logic ROOT->fd0");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR && index == 3,
	    "logic fd0->fd3 (skips hole)");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR && index == 7,
	    "logic fd3->fd7 (last fd)");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_MAPPED && index == 0,
	    "logic fd7->MAPPED0");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == 0 && slot == KERN_SYSTEM_PROCESS_FILE_MAPPED && index == 1,
	    "logic MAPPED0->MAPPED1");

	error = system_process_file_next_cursor(slot, index, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == ENOENT, "logic MAPPED1->ENOENT");

	/* Out-of-range cursor checks after START. */
	error = system_process_file_next_cursor(99U, 0, 8U, 16U,
	    logic_probe, &state, &slot, &index);
	check(error == EINVAL, "logic invalid slot");

	error = system_process_file_next_cursor(KERN_SYSTEM_PROCESS_FILE_CWD, 1,
	    8U, 16U, logic_probe, &state, &slot, &index);
	check(error == EINVAL, "logic CWD nonzero index");

	error = system_process_file_next_cursor(KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR, -1,
	    8U, 16U, logic_probe, &state, &slot, &index);
	check(error == EINVAL, "logic DESCRIPTOR negative index");

	error = system_process_file_next_cursor(KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR, 8,
	    8U, 16U, logic_probe, &state, &slot, &index);
	check(error == EINVAL, "logic DESCRIPTOR at limit");

	error = system_process_file_next_cursor(KERN_SYSTEM_PROCESS_FILE_MAPPED, 16,
	    8U, 16U, logic_probe, &state, &slot, &index);
	check(error == EINVAL, "logic MAPPED at limit");

	/* Path tail-truncation check. */
	memset(long_path, 'a', sizeof(long_path) - 1U);
	memcpy(long_path + 300, "/tail_component_here", 21U);
	long_path[321] = '\0';
	flags = system_process_file_copy_path(buf, sizeof(buf), long_path);
	check(flags == KERN_SYSTEM_PROCESS_FILE_PATH_CUT &&
	    strlen(buf) == 255U &&
	    strcmp(buf + 255U - 20U, "/tail_component_here") == 0,
	    "path tail truncation sets PATH_CUT and keeps tail");

	flags = system_process_file_copy_path(buf, sizeof(buf), "/short/path");
	check(flags == 0U && strcmp(buf, "/short/path") == 0,
	    "short path copies without PATH_CUT");
}

static struct process *flip_target_process;
static struct ucred flip_new_cred = { 0, 1 };

static void
flip_euid_hook(void)
{
	if (flip_target_process != NULL)
		flip_target_process->cred = &flip_new_cred;
}

static void
test_kernel_get_process_file_and_lock(void)
{
	static const struct filesystem_type local_fs = { 0U };
	static const struct filesystem_type ext_fs = { FILESYSTEM_EXTERNAL };
	struct mount local_mount = { &local_fs, 0x1234U };
	struct mount ext_mount = { &ext_fs, 0x5678U };
	struct inode cwd_inode = { INODE_DIR, &local_mount, 10U, 0U, 0, 2U, 0U, "/work" };
	struct inode root_inode = { INODE_DIR, &local_mount, 2U, 0U, 0, 2U, 0U, "/" };
	struct inode reg_inode = { INODE_REG, &local_mount, 100U, 0U, 4096, 1U, 0U, "/work/data.bin" };
	struct inode unlinked_inode = { INODE_REG, &local_mount, 101U, 0U, 512, 0U, 0U, NULL };
	struct inode ext_inode = { INODE_REG, &ext_mount, 200U, 0U, 8192, 1U, 0U, "/mnt/ext" };
	struct inode mapped_inode = { INODE_REG, &local_mount, 300U, 0U, 8192, 1U, 0U, "/bin/app" };
	struct inode secret_inode = { INODE_REG, &local_mount, 400U, 0U, 128, 1U, 0U, NULL };
	struct tcp_socket tcp_sock;
	struct socket unix_sock;
	struct file reg_file = { 1001ULL, { &local_mount, &reg_inode }, &reg_inode, 123, O_RDWR, { 0 }, 0, NULL, 1 };
	struct file dup_file = { 1002ULL, { &local_mount, &unlinked_inode }, &unlinked_inode, 0, O_RDONLY, { 0 }, 0, NULL, 1 };
	struct file ext_file = { 1003ULL, { &ext_mount, &ext_inode }, &ext_inode, 77, O_RDONLY, { 0 }, 0, NULL, 1 };
	struct file pipe_file = { 1004ULL, { NULL, NULL }, NULL, 0, O_RDONLY | O_NONBLOCK, { 0 }, 1, NULL, 1 };
	struct file tcp_file = { 1005ULL, { NULL, NULL }, NULL, 0, O_RDWR, { 0 }, 0, NULL, 1 };
	struct file unix_file = { 1006ULL, { NULL, NULL }, NULL, 0, O_RDWR, { 0 }, 0, NULL, 1 };
	struct file mapped_file = { 1007ULL, { &local_mount, &mapped_inode }, &mapped_inode, 0, O_RDONLY, { 0 }, 0, NULL, 1 };
	struct file secret_file = { 1008ULL, { &local_mount, &secret_inode }, &secret_inode, 0, O_RDONLY, { 0 }, 0, NULL, 1 };
	struct filedesc_entry entries[12];
	struct filedesc fd_table = { { 0 }, entries, 12U, 1 };
	struct vm_region region2 = { 0x402000UL, 4096U, 0x5U, VM_BACKING_FILE, &mapped_file, NULL };
	struct vm_region region_anon = { 0x401000UL, 4096U, 0x3U, VM_BACKING_ANON, NULL, &region2 };
	struct vm_region region1 = { 0x400000UL, 4096U, 0x5U, VM_BACKING_FILE, &reg_file, &region_anon };
	struct vmspace vm = { { 0 }, &region1, 1 };
	struct cwdinfo caller_cwdi = { { 0 }, { &local_mount, &root_inode }, { &local_mount, &cwd_inode }, 1 };
	struct cwdinfo target_cwdi = { { 0 }, { &local_mount, &root_inode }, { &local_mount, &cwd_inode }, 1 };
	struct ucred caller_cred = { 1000U, 1 };
	struct ucred target_cred = { 1000U, 1 };
	struct ucred other_cred = { 2000U, 1 };
	struct process caller_proc = { 10, { 0 }, &caller_cred, &caller_cwdi, NULL, NULL, 1 };
	struct process target_proc = { 42, { 0 }, &target_cred, &target_cwdi, &fd_table, &vm, 1 };
	struct process other_proc = { 43, { 0 }, &other_cred, &target_cwdi, &fd_table, &vm, 1 };
	struct socket_ops unix_ops = { stub_unix_getsockname };
	struct system_process_file pf;
	struct system_process_lock pl;
	uint32_t slot;
	int32_t index;
	int32_t lock_fd;
	uint32_t lock_ord;
	int wait_marker;
	int error;

	memset(&tcp_sock, 0, sizeof(tcp_sock));
	tcp_sock.inet.socket.family = AF_INET;
	tcp_sock.inet.socket.type = SOCK_STREAM;
	tcp_sock.inet.socket.protocol = IPPROTO_TCP;
	tcp_sock.inet.family = AF_INET;
	tcp_sock.inet.local_address = 0x7f000001U;
	tcp_sock.inet.remote_address = 0x0a000002U;
	tcp_sock.inet.local_port = 8080U;
	tcp_sock.inet.remote_port = 443U;
	tcp_sock.inet.inet_flags = INET_SOCKET_CONNECTED;
	tcp_sock.state = 4U;
	tcp_file.socket = &tcp_sock.inet.socket;

	memset(&unix_sock, 0, sizeof(unix_sock));
	unix_sock.family = AF_UNIX;
	unix_sock.type = SOCK_STREAM;
	unix_sock.ops = &unix_ops;
	strcpy(unix_sock.unix_path, "/run/service.sock");
	unix_file.socket = &unix_sock;

	memset(entries, 0, sizeof(entries));
	entries[0].state = FILEDESC_SLOT_LIVE;
	entries[0].object.type = FD_OBJECT_FILE;
	entries[0].object.data.file = &reg_file;
	entries[0].flags = FILEDESC_CLOEXEC;
	/* fd 1 is a hole */
	entries[2].state = FILEDESC_SLOT_LIVE;
	entries[2].object.type = FD_OBJECT_FILE;
	entries[2].object.data.file = &dup_file;
	entries[3].state = FILEDESC_SLOT_LIVE;
	entries[3].object.type = FD_OBJECT_FILE;
	entries[3].object.data.file = &ext_file;
	entries[4].state = FILEDESC_SLOT_LIVE;
	entries[4].object.type = FD_OBJECT_FILE;
	entries[4].object.data.file = &pipe_file;
	entries[5].state = FILEDESC_SLOT_LIVE;
	entries[5].object.type = FD_OBJECT_FILE;
	entries[5].object.data.file = &tcp_file;
	entries[6].state = FILEDESC_SLOT_LIVE;
	entries[6].object.type = FD_OBJECT_FILE;
	entries[6].object.data.file = &unix_file;
	entries[7].state = FILEDESC_SLOT_LIVE;
	entries[7].object.type = FD_OBJECT_HANDLE;
	entries[7].object.data.handle = (void *)0x1;
	entries[7].flags = FILEDESC_CLOEXEC;
	entries[8].state = FILEDESC_SLOT_LIVE;
	entries[8].object.type = FD_OBJECT_FILE;
	entries[8].object.data.file = &mapped_file;
	/* fd 9 holds same reg_file (dup) for lock deduplication test. */
	entries[9].state = FILEDESC_SLOT_LIVE;
	entries[9].object.type = FD_OBJECT_FILE;
	entries[9].object.data.file = &reg_file;
	/* fd 10 holds different file pointing to same reg_inode for POSIX dedup test. */
	entries[10].state = FILEDESC_SLOT_LIVE;
	entries[10].object.type = FD_OBJECT_FILE;
	entries[10].object.data.file = &secret_file;
	secret_file.f_inode = &reg_inode;

	stub_locks[0].inode = &reg_inode;
	stub_locks[0].process = &target_proc;
	stub_locks[0].file = &reg_file;
	stub_locks[0].view.kind = RECORD_LOCK_KIND_POSIX;
	stub_locks[0].view.type = RECORD_LOCK_TYPE_WRITE;
	stub_locks[0].view.flags = RECORD_LOCK_FLAG_WAITERS;
	stub_locks[0].view.start = 0;
	stub_locks[0].view.end = 100;

	stub_locks[1].inode = &reg_inode;
	stub_locks[1].process = &target_proc;
	stub_locks[1].file = &reg_file;
	stub_locks[1].view.kind = RECORD_LOCK_KIND_OFD;
	stub_locks[1].view.type = RECORD_LOCK_TYPE_READ;
	stub_locks[1].view.flags = 0U;
	stub_locks[1].view.start = 200;
	stub_locks[1].view.end = INT64_MAX;

	stub_locks[2].inode = &reg_inode;
	stub_locks[2].process = &target_proc;
	stub_locks[2].file = &secret_file;
	stub_locks[2].view.kind = RECORD_LOCK_KIND_FLOCK;
	stub_locks[2].view.type = RECORD_LOCK_TYPE_WRITE;
	stub_locks[2].view.flags = 0U;
	stub_locks[2].view.start = 0;
	stub_locks[2].view.end = INT64_MAX;
	stub_lock_count = 3U;

	stub_curthread.proc = &caller_proc;
	stub_processes[0] = &caller_proc;
	stub_processes[1] = &target_proc;
	stub_processes[2] = &other_proc;
	stub_process_count = 3U;
	stub_external_getattr_forbidden = 1;
	stub_on_path_lookup = NULL;

	/* Missing process -> ESRCH. */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 999;
	pf.slot = KERN_SYSTEM_PROCESS_FILE_START;
	pf.index = 0;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == ESRCH, "GET_PROCESS_FILE missing pid -> ESRCH");

	/* Different euid -> EACCES. */
	pf.pid = 43;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == EACCES, "GET_PROCESS_FILE different euid -> EACCES");

	/* Invalid cursor -> EINVAL. */
	pf.pid = 42;
	pf.slot = 99U;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == EINVAL, "GET_PROCESS_FILE invalid slot -> EINVAL");

	/* Walks full sequence with 0xa5 prefill check on every response. */
	slot = KERN_SYSTEM_PROCESS_FILE_START;
	index = 0;

	/* 1: CWD */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_CWD &&
	    pf.kind == KERN_SYSTEM_FILE_KIND_DIRECTORY &&
	    pf.offset == -1 && strcmp(pf.path, "/work") == 0 &&
	    bytes_are_zero(pf.reserved, sizeof(pf.reserved)) &&
	    bytes_are_zero(pf.path + strlen(pf.path) + 1U,
			   sizeof(pf.path) - strlen(pf.path) - 1U),
	    "CWD entry and zero-fill check");
	slot = pf.slot;
	index = pf.index;

	/* 2: ROOT */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_ROOT &&
	    strcmp(pf.path, "/") == 0 &&
	    bytes_are_zero(pf.reserved, sizeof(pf.reserved)),
	    "ROOT entry");
	slot = pf.slot;
	index = pf.index;

	/* 3: fd 0 (regular with offset, cloexec, lock summary) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 0 && pf.kind == KERN_SYSTEM_FILE_KIND_REGULAR &&
	    pf.offset == 123 && pf.description == 1001ULL &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_CLOEXEC) != 0U &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_LOCK_READ) != 0U &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_LOCK_WRITE) != 0U &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_DELETED) == 0U &&
	    strcmp(pf.path, "/work/data.bin") == 0,
	    "fd 0 regular + cloexec + locks");
	slot = pf.slot;
	index = pf.index;

	/* 4: fd 2 (unlinked -> DELETED, skips fd 1 hole) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 2 &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U &&
	    pf.path[0] == '\0',
	    "fd 2 unlinked sets DELETED and skips hole");
	slot = pf.slot;
	index = pf.index;

	/* 5: fd 3 (external fs does not call inode_getattr) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 3 && pf.device == 0x5678ULL && pf.inode == 200ULL &&
	    pf.size == 8192ULL && pf.offset == 77,
	    "fd 3 external mount uses cached inode attributes");
	slot = pf.slot;
	index = pf.index;

	/* 6: fd 4 (anonymous pipe -> kind 8, inode = f_serial, offset = -1) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 4 && pf.kind == KERN_SYSTEM_FILE_KIND_PIPE &&
	    pf.inode == 1004ULL && pf.offset == -1 &&
	    bytes_are_zero(pf.local_address, sizeof(pf.local_address)),
	    "fd 4 anonymous pipe");
	slot = pf.slot;
	index = pf.index;

	/* 7: fd 5 (TCP IPv4 socket) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 5 && pf.kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    pf.socket_family == AF_INET && pf.socket_type == SOCK_STREAM &&
	    pf.socket_protocol == IPPROTO_TCP && pf.socket_state == 4U &&
	    pf.local_port == 8080U && pf.remote_port == 443U &&
	    pf.local_address[0] == 127U && pf.local_address[3] == 1U &&
	    pf.remote_address[0] == 10U && pf.remote_address[3] == 2U &&
	    bytes_are_zero(pf.local_address + 4, 12U),
	    "fd 5 TCP IPv4 socket");
	slot = pf.slot;
	index = pf.index;

	/* 8: fd 6 (AF_UNIX bound path) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 6 && pf.kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    pf.socket_family == AF_UNIX &&
	    strcmp(pf.path, "/run/service.sock") == 0,
	    "fd 6 AF_UNIX bound path");
	slot = pf.slot;
	index = pf.index;

	/* 9: fd 7 (kernel handle -> kind 9) */
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR &&
	    pf.index == 7 && pf.kind == KERN_SYSTEM_FILE_KIND_HANDLE &&
	    pf.offset == -1 &&
	    (pf.flags & KERN_SYSTEM_PROCESS_FILE_CLOEXEC) != 0U,
	    "fd 7 kernel handle kind 9");
	slot = pf.slot;
	index = pf.index;

	/* Advance past fd 8, 9, 10 to MAPPED 0 and MAPPED 1. */
	for (;;) {
		memset(&pf, 0xa5, sizeof(pf));
		pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
		pf.struct_size = sizeof(pf);
		pf.pid = 42;
		pf.slot = slot;
		pf.index = index;
		error = system_get_process_file((uintptr_t)&pf);
		if (error != 0 || pf.slot == KERN_SYSTEM_PROCESS_FILE_MAPPED)
			break;
		slot = pf.slot;
		index = pf.index;
	}
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_MAPPED &&
	    pf.index == 0 && pf.map_start == 0x400000ULL &&
	    pf.map_end == 0x401000ULL && pf.description == 0ULL &&
	    pf.offset == -1,
	    "MAPPED 0 skips anon region");
	slot = pf.slot;
	index = pf.index;

	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == 0 && pf.slot == KERN_SYSTEM_PROCESS_FILE_MAPPED &&
	    pf.index == 1 && pf.map_start == 0x402000ULL &&
	    strcmp(pf.path, "/bin/app") == 0,
	    "MAPPED 1 in map_start order");
	slot = pf.slot;
	index = pf.index;

	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = slot;
	pf.index = index;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == ENOENT, "MAPPED end -> ENOENT");

	/* Gone vmspace -> ENOENT after descriptors. */
	target_proc.vmspace = NULL;
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	pf.index = 10;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == ENOENT, "NULL vmspace -> ENOENT");
	target_proc.vmspace = &vm;

	/* GET_PROCESS_LOCK: walk, deduplication, 0xa5 check, WAITERS. */
	lock_fd = -1;
	lock_ord = 0U;

	memset(&pl, 0xa5, sizeof(pl));
	pl.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	pl.struct_size = sizeof(pl);
	pl.pid = 42;
	pl.descriptor = lock_fd;
	pl.ordinal = lock_ord;
	error = system_get_process_lock((uintptr_t)&pl);
	check(error == 0 && pl.descriptor == 0 && pl.ordinal == 0U &&
	    pl.kind == KERN_SYSTEM_LOCK_POSIX &&
	    pl.type == KERN_SYSTEM_LOCK_WRITE &&
	    (pl.flags & KERN_SYSTEM_LOCK_WAITERS) != 0U &&
	    pl.description == 0ULL &&
	    bytes_are_zero(pl.reserved, sizeof(pl.reserved)),
	    "GET_PROCESS_LOCK fd 0 ord 0 POSIX + WAITERS + zero-fill");
	lock_fd = pl.descriptor;
	lock_ord = pl.ordinal;

	memset(&pl, 0xa5, sizeof(pl));
	pl.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	pl.struct_size = sizeof(pl);
	pl.pid = 42;
	pl.descriptor = lock_fd;
	pl.ordinal = lock_ord;
	error = system_get_process_lock((uintptr_t)&pl);
	check(error == 0 && pl.descriptor == 0 && pl.ordinal == 1U &&
	    pl.kind == KERN_SYSTEM_LOCK_OFD &&
	    pl.description == 1001ULL,
	    "GET_PROCESS_LOCK fd 0 ord 1 OFD + description");
	lock_fd = pl.descriptor;
	lock_ord = pl.ordinal;

	/* fd 9 (dup of reg_file) is skipped; fd 10 (different file, same inode) reports ONLY FLOCK, NOT POSIX. */
	memset(&pl, 0xa5, sizeof(pl));
	pl.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	pl.struct_size = sizeof(pl);
	pl.pid = 42;
	pl.descriptor = lock_fd;
	pl.ordinal = lock_ord;
	error = system_get_process_lock((uintptr_t)&pl);
	check(error == 0 && pl.descriptor == 10 && pl.ordinal == 0U &&
	    pl.kind == KERN_SYSTEM_LOCK_FLOCK &&
	    pl.description == 1008ULL,
	    "GET_PROCESS_LOCK deduplicates dup fd 9 and POSIX on fd 10");
	lock_fd = pl.descriptor;
	lock_ord = pl.ordinal;

	memset(&pl, 0xa5, sizeof(pl));
	pl.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	pl.struct_size = sizeof(pl);
	pl.pid = 42;
	pl.descriptor = lock_fd;
	pl.ordinal = lock_ord;
	error = system_get_process_lock((uintptr_t)&pl);
	check(error == ENOENT, "GET_PROCESS_LOCK end -> ENOENT");

	/* Second credential check: target euid flips during walk -> EACCES. */
	wait_marker = stub_copyout_called;
	flip_target_process = &target_proc;
	stub_on_path_lookup = flip_euid_hook;
	memset(&pf, 0xa5, sizeof(pf));
	pf.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	pf.struct_size = sizeof(pf);
	pf.pid = 42;
	pf.slot = KERN_SYSTEM_PROCESS_FILE_START;
	pf.index = 0;
	error = system_get_process_file((uintptr_t)&pf);
	check(error == EACCES && stub_copyout_called == wait_marker,
	    "GET_PROCESS_FILE second euid check rejects concurrent setuid exec");

	/* Reset target euid and test second credential check on GET_PROCESS_LOCK. */
	target_proc.cred = &target_cred;
	wait_marker = stub_copyout_called;
	memset(&pl, 0xa5, sizeof(pl));
	pl.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	pl.struct_size = sizeof(pl);
	pl.pid = 42;
	pl.descriptor = -1;
	pl.ordinal = 0U;
	error = system_get_process_lock((uintptr_t)&pl);
	check(error == EACCES && stub_copyout_called == wait_marker,
	    "GET_PROCESS_LOCK second euid check rejects concurrent setuid exec");

	stub_on_path_lookup = NULL;
	flip_target_process = NULL;
}

int
main(void)
{
	test_logic_unit();
	test_kernel_get_process_file_and_lock();
	if (failures != 0) {
		printf("system-process-file-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("system-process-file-host-test: PASS\n");
	return 0;
}
