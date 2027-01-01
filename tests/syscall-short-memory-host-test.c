/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs write, pwrite and writev through kernel_syscall_handler() on the host
 * with the heap refused, so that a range of more than two pages cannot be
 * pinned with records from the heap.  A regular file that moves its data
 * through the cache takes every byte, pinned in the reserved records a piece
 * of 2 MiB at a time, each piece in a transaction of its own; the shared
 * position stays held across the pieces, a file open for appending appends
 * each piece at the end it has then, and a synchronous file is synced once.
 * A page that is not there stops the call with the pieces before it, or
 * EFAULT when there are none.  A pipe, a socket, a direct file and every
 * read keep ENOMEM.  Every pin is released.  The pins of a readv or writev of
 * more than two elements come from the heap, and go back to it.
 *
 * No pin happens while the calling thread holds a file's I/O lock: a fault
 * on a mapping of a file takes that lock.  Two cases write a file from a
 * mapping of itself, and two threads write two files from each other's
 * mappings.
 *
 * Build and run from the top of the tree:
 *   sh tests/syscall-short-memory-host-test.sh
 *
 * The last line is "syscall-short-memory-host-test: PASS".
 */

#ifdef SHORT_MEMORY_TEST_SYSCALL_SOURCE
#include SHORT_MEMORY_TEST_SYSCALL_SOURCE
#else
#include "../src/kern/syscall.c"
#endif

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));
void *malloc(unsigned long);
void free(void *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

#define PAGE		4096U
#define PIECE		(2U * 1024U * 1024U)
#define USER_BYTES	(6U * 1024U * 1024U)
#define FILE_BYTES	(8U * 1024U * 1024U)
#define NO_BAD		((size_t)-1)
#define FILES		2
#define FIRST_FD	3
#define NO_MAP		(-1)

/* The calling process and its threads; which one runs on this host thread. */
static struct process caller_process;
static struct thread caller_thread;
static struct thread other_thread;
static __thread struct thread *running_thread;

/* The files, their inodes, and a dummy descriptor table. */
static struct file test_files[FILES];
static struct inode test_inodes[FILES];
static char test_fd_table;

/* Whether this CPU has interrupts enabled. */
static __thread int irq_enabled;

/* The caller's memory, and what each file holds after a call. */
static uint8_t user[USER_BYTES];
static uint8_t content[FILES][FILE_BYTES];
static size_t content_end[FILES];

/* The byte of the caller's memory that is not there, or NO_BAD. */
static size_t bad_byte;

/* The file whose mapping holds each half of the caller's memory, or NO_MAP. */
static int mapped_file[2];

/* Pins that this thread holds, and the file I/O lock it holds. */
static __thread int pins_held;
static __thread int held_inode;

/* What the transactions did. */
static unsigned transfer_calls;
static unsigned begin_calls;
static unsigned fsync_calls;
static off_t begin_offsets[16];

/* How short the second transfer comes, what fsync answers, and another writer. */
static int short_second;
static int fsync_error;
static size_t foreign_bytes;

/* Whether the heap gives memory in this case, what it gave and what it has not got back. */
static int heap_works;
static unsigned heap_given;
static int heap_held;

/* What kind of file this case has. */
static int test_direct_mode;
static int test_pipe_mode;

static void world_init(void);
static void check_content(size_t offset, size_t address_offset, size_t length);
static intptr_t call(uint32_t sysno, size_t address_offset, size_t length, off_t offset);
static intptr_t call_vector(uint32_t sysno, const size_t *offsets, const size_t *lengths, int count);
static void test_whole_writes(void);
static void test_vector_writes(void);
static void test_bad_pages(void);
static void test_kept_failures(void);
static void test_vector_pins(void);
static void test_split_writes(void);
static void test_split_append_and_sync(void);
static void test_own_mapping(void);
static void test_crossed_mappings(void);
static void *crossed_writer(void *argument);
static int file_index(const struct file *file);
static void take_mapping_locks(size_t start, size_t length);
static int pin_range_stub(uintptr_t address, size_t length, size_t capacity, struct uaccess_pin *pin);

/* Runs every case. */
int
main(void)
{
	size_t n;

	for (n = 0; n < USER_BYTES; n++)
		user[n] = (uint8_t)(n % 251U + n / PAGE);
	running_thread = &caller_thread;
	test_whole_writes();
	test_vector_writes();
	test_split_writes();
	test_split_append_and_sync();
	test_bad_pages();
	test_own_mapping();
	test_crossed_mappings();
	test_kept_failures();
	test_vector_pins();

	/* Succeeded: every check held. */
	printf("syscall-short-memory-host-test: PASS\n");
	return 0;
}

/* Reports the calling thread. */
struct thread *
thread_current(
	void)
{
	return running_thread;
}

/* A lock is its first byte; a waiter spins until the holder leaves. */
void
mutex_lock(
	struct mutex *mutex)
{
	while (__atomic_exchange_n((unsigned char *)mutex, 1, __ATOMIC_ACQUIRE) != 0)
		__builtin_ia32_pause();
}

int
mutex_trylock(
	struct mutex *mutex)
{
	return __atomic_exchange_n((unsigned char *)mutex, 1, __ATOMIC_ACQUIRE) == 0;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	CHECK(__atomic_load_n((unsigned char *)mutex, __ATOMIC_RELAXED) != 0);

	/* The reserved records are free only once their pins are gone. */
	if (mutex == &syscall_reserved_lock)
		CHECK(pins_held == 0);
	__atomic_store_n((unsigned char *)mutex, 0, __ATOMIC_RELEASE);
}

bool
hal_irq_disable(
	void)
{
	int enabled;

	enabled = irq_enabled;
	irq_enabled = 0;
	if (enabled != 0)
		return true;
	return false;
}

void
hal_irq_enable(
	void)
{
	irq_enabled = 1;
}

void
sched_accounting_kernel_enter(
	void)
{
}

void
sched_accounting_kernel_leave(
	void)
{
}

void
process_cred_sync(
	struct thread *thread)
{
	(void)thread;
}

const struct ucred *
cred_current(
	void)
{
	return NULL;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	exit(1);
}

int
process_stop_requested(
	const struct thread *thread)
{
	(void)thread;
	return 0;
}

struct file *
filedesc_get_ref(
	struct filedesc *fd,
	int descriptor)
{
	CHECK(fd == (struct filedesc *)&test_fd_table);
	CHECK(descriptor >= FIRST_FD && descriptor < FIRST_FD + FILES);
	return &test_files[descriptor - FIRST_FD];
}

int
file_close(
	struct file *file)
{
	(void)file_index(file);
	return 0;
}

int
pipe_file_is_pipe(
	const struct file *file)
{
	(void)file;
	return test_pipe_mode;
}

int
file_io_direct(
	struct file *file)
{
	(void)file;
	return test_direct_mode;
}

int
socket_file_takes_pinned(
	struct file *file)
{
	(void)file;
	return 0;
}

/* No file here is a stream socket, whose reads go straight into the caller's memory. */
int
socket_file_takes_user_reads(
	struct file *file)
{
	(void)file;
	return 0;
}

/*
 * Pins a range of the caller's memory with the heap refused: two pages at
 * most fit in the pin.
 */
int
uaccess_pin(
	uintptr_t address,
	size_t length,
	uint32_t access,
	struct uaccess_pin *pin)
{
	(void)access;
	return pin_range_stub(address, length, 0, pin);
}

/* Pins a range with the caller's records, which only the reserved lock's holder uses. */
int
uaccess_pin_records(
	uintptr_t address,
	size_t length,
	uint32_t access,
	struct vmspace_pinned_page *records,
	size_t capacity,
	struct uaccess_pin *pin)
{
	(void)access;
	CHECK(__atomic_load_n((unsigned char *)&syscall_reserved_lock, __ATOMIC_RELAXED) != 0);
	CHECK(records >= syscall_reserved_records);
	CHECK(records + capacity <= syscall_reserved_records + SYSCALL_RESERVED_RECORDS);
	return pin_range_stub(address, length, capacity, pin);
}

/*
 * A page that is not there faults; a page of a mapping of a file takes that
 * file's I/O lock while it is faulted in.
 */
static int
pin_range_stub(
	uintptr_t address,
	size_t length,
	size_t capacity,
	struct uaccess_pin *pin)
{
	size_t start;
	size_t pages;

	/* A fault on the pages would take the file's I/O lock again. */
	CHECK(held_inode == NO_MAP);
	kern_memset(pin, 0, sizeof(*pin));
	if (length == 0)
		return 0;
	start = (size_t)(address - (uintptr_t)user);
	CHECK(address >= (uintptr_t)user && start + length <= USER_BYTES);
	pages = (size_t)((start + length - 1U) / PAGE - start / PAGE) + 1U;
	if (pages > 2U && pages > capacity)
		return ENOMEM;
	if (bad_byte != NO_BAD && bad_byte / PAGE >= start / PAGE &&
	    bad_byte / PAGE <= (start + length - 1U) / PAGE)
		return EFAULT;
	take_mapping_locks(start, length);
	pin->address = address;
	pin->size = length;
	pin->page_count = pages;
	pin->active = 1;
	pins_held++;
	return 0;
}

/* Faults in the mapped halves a range reaches. */
static void
take_mapping_locks(
	size_t start,
	size_t length)
{
	unsigned half;
	int i;

	for (half = 0; half < 2U; half++) {
		i = mapped_file[half];
		if (i == NO_MAP)
			continue;
		if (start >= (half + 1U) * (USER_BYTES / 2U) ||
		    start + length <= half * (USER_BYTES / 2U))
			continue;
		mutex_lock(&test_inodes[i].i_io_lock);
		mutex_unlock(&test_inodes[i].i_io_lock);
	}
}

void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	if (!pin->active)
		return;
	pins_held--;
	pin->active = 0;
}

int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	kern_memcpy(destination, (const void *)source, size);
	return 0;
}

int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	CHECK(pin->active && offset + size <= pin->size);
	kern_memcpy(destination, (const void *)(pin->address + offset), size);
	return 0;
}

/* The heap gives nothing, unless the case says so, and the pool nothing at all. */
void *
kern_malloc(
	size_t size)
{
	void *memory;

	if (!heap_works)
		return NULL;
	memory = malloc(size);
	CHECK(memory != NULL);
	kern_memset(memory, 0xa5, size);
	heap_given++;
	heap_held++;
	return memory;
}

void
kern_free(
	void *pointer)
{
	if (pointer == NULL)
		return;
	CHECK(heap_held > 0);
	heap_held--;
	free(pointer);
}

void *
io_pool_borrow(
	size_t length,
	size_t *capacity)
{
	(void)length;
	(void)capacity;
	return NULL;
}

void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

uint64_t
resource_limit_current(
	struct process *process,
	int resource)
{
	(void)process;
	(void)resource;
	return UINT64_MAX;
}

/* A transaction from the file's position, or from the offset. */
int
file_io_begin_cred(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io)
{
	int i;

	(void)internal_flags;
	(void)credential;
	i = file_index(file);
	CHECK(held_inode == NO_MAP);
	kern_memset(io, 0, sizeof(*io));
	io->file = file;
	io->kind = kind;
	io->offset = offset;
	if (kind == FILE_IO_WRITE || kind == FILE_IO_READ) {
		mutex_lock(&file->f_lock);
		io->held_position = 1;
		io->offset = file->f_offset;
	}
	mutex_lock(&test_inodes[i].i_io_lock);
	held_inode = i;
	if (kind == FILE_IO_WRITE && (file_status_flags_get(file) & O_APPEND) != 0)
		io->offset = (off_t)content_end[i];
	io->synchronous = (file_status_flags_get(file) & (O_SYNC | O_DSYNC)) != 0;
	if (begin_calls < 16U)
		begin_offsets[begin_calls] = io->offset;
	begin_calls++;
	return 0;
}

/* The next piece of a write that holds the position. */
int
file_io_begin_held(
	struct file *file,
	const struct ucred *credential,
	struct file_io *io)
{
	int error;

	CHECK(__atomic_load_n((unsigned char *)&file->f_lock, __ATOMIC_RELAXED) != 0);
	mutex_unlock(&file->f_lock);
	error = file_io_begin_cred(file, FILE_IO_WRITE, 0, 0, credential, io);
	io->position_borrowed = 1;
	return error;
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

/* Puts the bytes where the offset is, half of them on a short second transfer. */
ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	int i;

	i = file_index(io->file);
	CHECK(held_inode == i);
	transfer_calls++;
	if (short_second && transfer_calls == 2U)
		length /= 2U;
	CHECK((size_t)io->offset + length <= FILE_BYTES);
	kern_memcpy(content[i] + io->offset, buffer, length);
	io->offset += (off_t)length;
	if ((size_t)io->offset > content_end[i])
		content_end[i] = (size_t)io->offset;
	io->transferred = 1;
	return (ssize_t)length;
}

ssize_t
file_io_transfer_pinned(
	struct file_io *io,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length)
{
	(void)io;
	(void)pin;
	(void)pin_offset;
	(void)length;
	CHECK(!"a direct transfer with the pin refused");
	return -EIO;
}

/*
 * Ends a transaction.  A piece of a longer write leaves its sync to the call,
 * and another writer may append between the pieces.
 */
ssize_t
file_io_complete(
	struct file_io *io,
	ssize_t result)
{
	size_t n;
	int i;

	i = file_index(io->file);
	CHECK(held_inode == i);
	if (io->kind == FILE_IO_WRITE && io->transferred)
		io->file->f_offset = io->offset;
	if (io->position_borrowed)
		CHECK(!io->synchronous);
	held_inode = NO_MAP;
	mutex_unlock(&test_inodes[i].i_io_lock);
	if (io->held_position && !io->position_borrowed)
		mutex_unlock(&io->file->f_lock);
	for (n = 0; n < foreign_bytes; n++)
		content[i][content_end[i]++] = 0xf0U;
	return result;
}

/* The one sync of a synchronous write, after its position is let go. */
int
file_fsync(
	struct file *file)
{
	CHECK(__atomic_load_n((unsigned char *)&file->f_lock, __ATOMIC_RELAXED) == 0);
	CHECK(held_inode == NO_MAP);
	fsync_calls++;
	return fsync_error;
}

static int
file_index(
	const struct file *file)
{
	CHECK(file == &test_files[0] || file == &test_files[1]);
	return (int)(file - test_files);
}

/* Two regular files, the calling process, and empty content. */
static void
world_init(
	void)
{
	int i;

	kern_memset(&caller_process, 0, sizeof(caller_process));
	kern_memset(&caller_thread, 0, sizeof(caller_thread));
	kern_memset(&other_thread, 0, sizeof(other_thread));
	kern_memset(test_files, 0, sizeof(test_files));
	kern_memset(test_inodes, 0, sizeof(test_inodes));
	kern_memset(content, 0, sizeof(content));
	caller_process.state = PROCESS_RUNNING;
	caller_process.pid = 42;
	caller_process.fd = (struct filedesc *)&test_fd_table;
	caller_process.threads = &caller_thread;
	caller_thread.proc = &caller_process;
	caller_thread.state = THREAD_RUNNING;
	other_thread.proc = &caller_process;
	other_thread.state = THREAD_RUNNING;
	running_thread = &caller_thread;
	for (i = 0; i < FILES; i++) {
		test_inodes[i].i_type = INODE_REG;
		test_files[i].f_inode = &test_inodes[i];
		content_end[i] = 0;
	}
	bad_byte = NO_BAD;
	mapped_file[0] = NO_MAP;
	mapped_file[1] = NO_MAP;
	pins_held = 0;
	held_inode = NO_MAP;
	transfer_calls = 0;
	begin_calls = 0;
	fsync_calls = 0;
	short_second = 0;
	fsync_error = 0;
	foreign_bytes = 0;
	test_direct_mode = 0;
	test_pipe_mode = 0;
	heap_works = 0;
	heap_given = 0;
	heap_held = 0;
}

/* The content from offset is the caller's bytes from address_offset. */
static void
check_content(
	size_t offset,
	size_t address_offset,
	size_t length)
{
	CHECK(kern_memcmp(content[0] + offset, user + address_offset, length) == 0);
}

/* One write or pwrite from the caller's memory at address_offset. */
static intptr_t
call(
	uint32_t sysno,
	size_t address_offset,
	size_t length,
	off_t offset)
{
	uintptr_t args[6];
	intptr_t result;

	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;
	args[1] = (uintptr_t)(user + address_offset);
	args[2] = length;
	args[3] = (uintptr_t)offset;
	result = kernel_syscall_handler(sysno, args);
	CHECK(pins_held == 0);
	return result;
}

/* One writev or readv of the given pieces of the caller's memory. */
static intptr_t
call_vector(
	uint32_t sysno,
	const size_t *offsets,
	const size_t *lengths,
	int count)
{
	struct syscall_iovec iov[16];
	uintptr_t args[6];
	intptr_t result;
	int i;

	for (i = 0; i < count; i++) {
		iov[i].base = (uintptr_t)(user + offsets[i]);
		iov[i].length = lengths[i];
	}
	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;
	args[1] = (uintptr_t)iov;
	args[2] = (uintptr_t)count;
	result = kernel_syscall_handler(sysno, args);
	CHECK(pins_held == 0);
	return result;
}

/* write and pwrite of 3000 bytes, 300 KB and 2 MiB take every byte. */
static void
test_whole_writes(
	void)
{
	static const size_t lengths[] = { 3000U, 300U * 1024U, 2U * 1024U * 1024U };
	unsigned n;

	for (n = 0; n < 3U; n++) {
		world_init();
		CHECK(call(KERN_SYS_write, 100U, lengths[n], 0) == (intptr_t)lengths[n]);
		CHECK(content_end[0] == lengths[n]);
		check_content(0, 100U, lengths[n]);

		world_init();
		CHECK(call(KERN_SYS_pwrite, 4095U, lengths[n], 777) == (intptr_t)lengths[n]);
		CHECK(content_end[0] == 777U + lengths[n]);
		check_content(777U, 4095U, lengths[n]);
	}

	/* A short transfer ends the call with what it moved: 512 bytes and half of 512. */
	world_init();
	short_second = 1;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == 768);
	CHECK(transfer_calls == 2U);
	check_content(0, 0, 768U);
}

/* writev of 16 elements, a small one first, takes every byte in order. */
static void
test_vector_writes(
	void)
{
	size_t offsets[16];
	size_t lengths[16];
	size_t total;
	size_t done;
	int i;

	world_init();
	total = 0;
	for (i = 0; i < 16; i++) {
		lengths[i] = i == 0 ? 100U : (i == 1 ? 300U * 1024U : 5000U + (size_t)i);
		offsets[i] = i == 0 ? 0 : offsets[i - 1] + lengths[i - 1] + 3U;
		total += lengths[i];
	}
	lengths[9] = 0;
	total -= 5000U + 9U;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 16) == (intptr_t)total);
	done = 0;
	for (i = 0; i < 16; i++) {
		check_content(done, offsets[i], lengths[i]);
		done += lengths[i];
	}
	CHECK(content_end[0] == total);
}

/*
 * A page that is not there stops the call: the bytes of the pieces before
 * its piece are written, 512 bytes each with no buffer from the heap, and
 * with none before it the call answers EFAULT.
 */
static void
test_bad_pages(
	void)
{
	size_t offsets[3];
	size_t lengths[3];

	/* A page that is not there in the only piece is EFAULT, as with memory. */
	world_init();
	bad_byte = 100000U;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -EFAULT);
	CHECK(content_end[0] == 0);

	/* In the second piece of 5 MiB it leaves the first. */
	world_init();
	bad_byte = 3U * 1024U * 1024U;
	CHECK(call(KERN_SYS_write, 0, 5U * 1024U * 1024U, 0) == (intptr_t)PIECE);
	check_content(0, 0, PIECE);
	CHECK(content_end[0] == PIECE);
	CHECK(test_files[0].f_offset == (off_t)PIECE);

	world_init();
	bad_byte = 3U * 1024U * 1024U;
	CHECK(call(KERN_SYS_pwrite, 0, 5U * 1024U * 1024U, 10) == (intptr_t)PIECE);

	/* The second element is bad from its first byte: the first one is written. */
	world_init();
	offsets[0] = 0;
	lengths[0] = 20000U;
	offsets[1] = 8U * PAGE;
	lengths[1] = 100000U;
	offsets[2] = 400000U;
	lengths[2] = 100U;
	bad_byte = 8U * PAGE;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 3) == 20000);
	CHECK(content_end[0] == 20000U);
	check_content(0, 0, 20000U);
}

/* A write longer than a piece is a transaction a piece, at the offsets in turn. */
static void
test_split_writes(
	void)
{
	size_t offsets[2];
	size_t lengths[2];
	size_t length;

	length = 5U * 1024U * 1024U;
	world_init();
	CHECK(call(KERN_SYS_write, 100U, length, 0) == (intptr_t)length);
	CHECK(content_end[0] == length);
	check_content(0, 100U, length);
	CHECK(begin_calls == 3U);
	CHECK(begin_offsets[0] == 0 && begin_offsets[1] == (off_t)PIECE &&
	    begin_offsets[2] == (off_t)(2U * PIECE));
	CHECK(test_files[0].f_offset == (off_t)length);

	world_init();
	CHECK(call(KERN_SYS_pwrite, 4095U, length, 777) == (intptr_t)length);
	check_content(777U, 4095U, length);
	CHECK(begin_calls == 3U);
	CHECK(begin_offsets[1] == (off_t)(777U + PIECE));

	/* The pieces of a writev run across its elements. */
	world_init();
	offsets[0] = 5U;
	lengths[0] = 3U * 1024U * 1024U + 100U;
	offsets[1] = lengths[0] + 9U;
	lengths[1] = 2U * 1024U * 1024U;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 2) ==
	    (intptr_t)(lengths[0] + lengths[1]));
	check_content(0, offsets[0], lengths[0]);
	check_content(lengths[0], offsets[1], lengths[1]);
	CHECK(begin_calls == 3U);
}

/*
 * A file open for appending appends each piece at the end it has then, with
 * another writer's bytes between; a synchronous file is synced once, and a
 * failed sync is the call's answer.
 */
static void
test_split_append_and_sync(
	void)
{
	size_t length;

	length = 5U * 1024U * 1024U;
	world_init();
	atomic_store_release(&test_files[0].f_flags, O_APPEND);
	foreign_bytes = 8U;
	CHECK(call(KERN_SYS_write, 0, length, 0) == (intptr_t)length);
	check_content(0, 0, PIECE);
	check_content(PIECE + 8U, PIECE, PIECE);
	check_content(2U * PIECE + 16U, 2U * PIECE, length - 2U * PIECE);
	CHECK(content[0][PIECE] == 0xf0U && content[0][2U * PIECE + 15U] == 0xf0U);

	world_init();
	atomic_store_release(&test_files[0].f_flags, O_SYNC);
	CHECK(call(KERN_SYS_write, 0, length, 0) == (intptr_t)length);
	CHECK(fsync_calls == 1U);

	world_init();
	atomic_store_release(&test_files[0].f_flags, O_DSYNC);
	fsync_error = EIO;
	CHECK(call(KERN_SYS_pwrite, 0, length, 0) == -EIO);
	CHECK(fsync_calls == 1U);
}

/* A file written from a mapping of itself takes its own lock to fault the pages. */
static void
test_own_mapping(
	void)
{
	size_t offsets[1];
	size_t lengths[1];

	offsets[0] = 0;
	lengths[0] = 1024U * 1024U;

	world_init();
	mapped_file[0] = 0;
	CHECK(call(KERN_SYS_write, 0, 1024U * 1024U, 0) == 1024 * 1024);
	check_content(0, 0, 1024U * 1024U);
	CHECK(call(KERN_SYS_pwrite, 0, 1024U * 1024U, 0) == 1024 * 1024);
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 1) == 1024 * 1024);

	/* A short range that the heap pins takes the same path as ever. */
	CHECK(call(KERN_SYS_write, 0, 3000U, 0) == 3000);
}

/* Two threads write two files, each from a mapping of the other's. */
static void
test_crossed_mappings(
	void)
{
	unsigned long thread;

	world_init();
	mapped_file[0] = 1;
	mapped_file[1] = 0;
	CHECK(pthread_create(&thread, NULL, crossed_writer, &other_thread) == 0);
	(void)crossed_writer(&caller_thread);
	CHECK(pthread_join(thread, NULL) == 0);
}

/* Writes one file from the other's mapping, over and over. */
static void *
crossed_writer(
	void *argument)
{
	uintptr_t args[6];
	size_t half;
	int i;
	int round;

	running_thread = argument;
	held_inode = NO_MAP;
	i = argument == &other_thread;
	half = i == 0 ? 0 : USER_BYTES / 2U;
	for (round = 0; round < 200; round++) {
		kern_memset(args, 0, sizeof(args));
		args[0] = (uintptr_t)(FIRST_FD + i);
		args[1] = (uintptr_t)(user + half);
		args[2] = 64U * 1024U;
		args[3] = 0;
		test_files[i].f_offset = 0;
		CHECK(kernel_syscall_handler(round % 2 == 0 ? KERN_SYS_write :
		    KERN_SYS_pwrite, args) == 64 * 1024);
		CHECK(pins_held == 0);
	}
	return NULL;
}

/* A pipe, a socket, a direct file, the file of a loop device or of a swap area, and every read keep ENOMEM. */
static void
test_kept_failures(
	void)
{
	size_t offsets[1];
	size_t lengths[1];

	offsets[0] = 0;
	lengths[0] = 300U * 1024U;

	world_init();
	test_inodes[0].i_type = INODE_SOCKET;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 1) == -ENOMEM);

	world_init();
	test_files[0].f_inode = NULL;
	test_pipe_mode = 1;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -ENOMEM);

	world_init();
	test_direct_mode = 1;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call(KERN_SYS_pwrite, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 1) == -ENOMEM);

	world_init();
	test_inodes[0].i_flags = INODE_LOOPFILE;
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call(KERN_SYS_pwrite, 0, 300U * 1024U, 0) == -ENOMEM);

	world_init();
	test_inodes[0].i_flags = INODE_SWAPFILE;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 1) == -ENOMEM);

	world_init();
	test_files[0].f_backing_claim = (struct backing_claim *)&test_inodes[0];
	CHECK(call(KERN_SYS_write, 0, 300U * 1024U, 0) == -ENOMEM);

	world_init();
	CHECK(call(KERN_SYS_read, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call(KERN_SYS_pread, 0, 300U * 1024U, 0) == -ENOMEM);
	CHECK(call_vector(KERN_SYS_readv, offsets, lengths, 1) == -ENOMEM);
	CHECK(transfer_calls == 0U);
}

/*
 * The pins of a call's elements: two need no heap; more are taken from it
 * and given back whatever becomes of the call.  Without it a regular file's
 * write takes the reserved pins, in one transaction, and anything else
 * answers ENOMEM before a byte moves.
 */
static void
test_vector_pins(
	void)
{
	size_t offsets[16];
	size_t lengths[16];
	int i;

	for (i = 0; i < 16; i++) {
		offsets[i] = (size_t)i * 3U * PAGE;
		lengths[i] = 10U;
	}

	/* A pipe takes two elements without the heap, and no more. */
	world_init();
	test_files[0].f_inode = NULL;
	test_pipe_mode = 1;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 2) == 20);
	check_content(0, offsets[0], 10U);
	check_content(10U, offsets[1], 10U);
	CHECK(transfer_calls == 1U);
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 3) == -ENOMEM);
	CHECK(call_vector(KERN_SYS_readv, offsets, lengths, 3) == -ENOMEM);
	CHECK(transfer_calls == 1U);

	/* A regular file's write takes every element in one transaction; its read fails. */
	world_init();
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 16) == 160);
	for (i = 0; i < 16; i++)
		check_content((size_t)i * 10U, offsets[i], 10U);
	CHECK(begin_calls == 1U);
	CHECK(call_vector(KERN_SYS_readv, offsets, lengths, 3) == -ENOMEM);
	CHECK(begin_calls == 1U);

	/* With the heap, the pins are its one block, for a pipe and a file. */
	world_init();
	heap_works = 1;
	test_files[0].f_inode = NULL;
	test_pipe_mode = 1;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 2) == 20);
	CHECK(heap_given == 0U);
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 16) == 160);
	CHECK(heap_given == 1U && heap_held == 0);
	check_content(20U + 150U, offsets[15], 10U);
	world_init();
	heap_works = 1;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 16) == 160);
	CHECK(heap_given == 1U && heap_held == 0);
	check_content(150U, offsets[15], 10U);

	/* A page that is not there gives back the pins before it, and their memory. */
	world_init();
	heap_works = 1;
	bad_byte = offsets[9];
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 16) == -EFAULT);
	CHECK(heap_given == 1U && heap_held == 0);
	CHECK(transfer_calls == 0U);

	/* So does an element that the heap has no records for, which the reserved ones then take. */
	world_init();
	heap_works = 1;
	lengths[3] = 3U * PAGE;
	CHECK(call_vector(KERN_SYS_writev, offsets, lengths, 4) == (intptr_t)(30U + 3U * PAGE));
	CHECK(heap_held == 0);
	check_content(30U, offsets[3], 3U * PAGE);
}
