/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the GPU core's command submits on the host while the kernel has no
 * memory to give, and checks that the streams an open keeps storage for are
 * still carried.
 *
 * It opens a device through gpu_open(), submits through GPU_COMMAND_SUBMIT
 * (gpu_submit_ioctl) and GPU_COMMAND inside the open's admission, consumes
 * the completions and closes with gpu_close().
 *
 * It checks:
 *   - an open that cannot take the stream storage is refused and leaves
 *     nothing;
 *   - a thousand streams of up to 16 KiB, context markers and a GPU_COMMAND
 *     are carried with no memory, each with its own bytes;
 *   - a longer stream is refused with ENOMEM, and with memory is carried in
 *     storage of its own, which is freed;
 *   - a backend refusal and a full completion table give the storage back;
 *   - the close leaves nothing allocated.
 *
 * It also checks the memory the core counts for a process: what the driver
 * puts in each open's account and what the open imported, for the process
 * that opened alone, until the close; and that it is not known while a
 * driver that does not count has an open of the process.
 *
 * The kernel source src/drivers/gpu/gpu.c is included into this file, and
 * whatever else it names that these paths never call is left unresolved.
 *
 * Build and run:
 *   sh tests/gpu-command-shortage-host-test.sh [WORKDIR]
 */

#ifdef GPU_COMMAND_SHORTAGE_TEST_SOURCE
#include GPU_COMMAND_SHORTAGE_TEST_SOURCE
#else
#include "../src/drivers/gpu/gpu.c"
#endif

int printf(const char *, ...);
void abort(void);
void *malloc(size_t);
void free(void *);

#define CHECK(condition)						\
	do {								\
		check_count++;						\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The longest stream of the test, one word past what an open keeps storage for. */
#define LONG_BYTES	(16384U + 4U)

/* While set, the allocator gives nothing. */
static int shortage;

/* The allocations that are live. */
static unsigned live;

/* The answer of the backend's submit. */
static int submit_answer;

/* What the backend last took: how many streams, the bytes and the first word. */
static unsigned taken_count;
static uint32_t taken_bytes;
static uint32_t taken_word;

/* The file the open stands for, and what it holds. */
static struct file *const test_file = (struct file *)(uintptr_t)1;
static void *file_private;

/* The device, its operations and the queued commands'. */
static struct drv_gpu_device test_device;
static struct drv_gpu_ops test_ops;
static struct drv_gpu_command_ops test_commands;

/* The stream the caller's memory holds. */
static uint32_t stream[LONG_BYTES / 4U];

/* The process that opens, and the account the driver was given last. */
static pid_t opener;
static struct drv_gpu_memory_account *given_account;

static unsigned check_count;

static int test_open(void *private_data, void **session);
static void test_close(void *private_data, void *session);
static int test_command(void *private_data, void *session, const void *buffer, uint32_t bytes);
static int test_submit(void *private_data, void *session, const void *buffer, uint32_t bytes, uint32_t flags, uint32_t timeline, struct drv_gpu_completion *completion);
static void test_drain(void *private_data, void *session);
static void fill(uint32_t word, uint32_t bytes);
static int submit(struct gpu_session *session, uint32_t word, uint32_t bytes, uint32_t flags, uint64_t *sequence);
static int command(struct gpu_session *session, uint32_t word, uint32_t bytes);
static void consume(struct gpu_session *session, uint64_t sequence);
static struct gpu_session *open_session(void);
static void test_open_short(void);
static void test_carried(void);
static void test_long(void);
static void test_given_back(void);
static void test_memory(void);
static void test_memory_account(void *private_data, void *session, struct drv_gpu_memory_account *account);
static void test_resource_destroy(void *private_data, void *session, void *object);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	test_ops.capabilities = GPU_CAP_COMMAND | GPU_CAP_NOTIFICATION;
	test_ops.open = test_open;
	test_ops.close = test_close;
	test_ops.command = test_command;
	test_commands.submit = test_submit;
	test_commands.drain = test_drain;
	test_ops.commands = &test_commands;
	test_device.ops = &test_ops;
	test_device.online = 1U;

	test_open_short();
	test_carried();
	test_long();
	test_given_back();
	test_memory();

	/* Succeeded: every check held and nothing is left allocated. */
	CHECK(live == 0U);
	printf("gpu-command-shortage-host-test: PASS (%u checks)\n", check_count);
	return 0;
}

/* An open that cannot take the stream storage is refused. */
static void
test_open_short(void)
{
	int error;

	shortage = 2;
	file_private = &test_device;
	error = gpu_open((struct file *)test_file);
	CHECK(error == ENOMEM);
	CHECK(live == 0U);
	CHECK(test_device.sessions == 0U);
	shortage = 0;
}

/* Short streams and markers are carried with no memory. */
static void
test_carried(void)
{
	struct gpu_session *session;
	uint64_t sequence;
	uint32_t bytes;
	unsigned index;
	unsigned first;
	int error;

	session = open_session();
	shortage = 1;
	first = taken_count;
	for (index = 0U; index < 1000U; index++) {
		bytes = 4U + 4U * (index * 37U % 4096U);
		if (index == 999U)
			bytes = 16384U;
		error = submit(session, index << 16, bytes, 0U, &sequence);
		CHECK(error == 0);
		CHECK(taken_count == first + index + 1U);
		CHECK(taken_bytes == bytes);
		CHECK(taken_word == index << 16);
		consume(session, sequence);
	}

	/* A context marker carries no stream. */
	error = submit(session, 0U, 0U, GPU_COMMAND_CONTEXT_FENCE, &sequence);
	CHECK(error == 0);
	CHECK(taken_bytes == 0U);
	consume(session, sequence);

	/* GPU_COMMAND uses the same storage. */
	error = command(session, 7U, 1024U);
	CHECK(error == 0);
	CHECK(taken_bytes == 1024U && taken_word == 7U);
	shortage = 0;
	CHECK(gpu_close((struct file *)test_file) == 0);
	CHECK(live == 0U);
}

/* A stream past what an open keeps storage for needs memory of its own. */
static void
test_long(void)
{
	struct gpu_session *session;
	uint64_t sequence;
	unsigned before;
	int error;

	session = open_session();
	before = live;
	shortage = 1;
	error = submit(session, 1U, LONG_BYTES, 0U, &sequence);
	CHECK(error == ENOMEM);
	shortage = 0;
	error = submit(session, 2U, LONG_BYTES, 0U, &sequence);
	CHECK(error == 0);
	CHECK(taken_bytes == LONG_BYTES && taken_word == 2U);
	CHECK(live == before);
	consume(session, sequence);
	CHECK(gpu_close((struct file *)test_file) == 0);
}

/* A refusal gives the storage back, and the next stream is carried in it. */
static void
test_given_back(void)
{
	struct gpu_session *session;
	uint64_t sequences[GPU_SUBMIT_MAX];
	uint64_t sequence;
	unsigned index;
	int error;

	session = open_session();
	shortage = 1;

	/* The backend refuses the stream. */
	submit_answer = EIO;
	error = submit(session, 3U, 16U, 0U, &sequence);
	CHECK(error == EIO);
	submit_answer = 0;

	/* The completion table is full. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		error = submit(session, index, 16U, 0U, &sequences[index]);
		CHECK(error == 0);
	}
	error = submit(session, 4U, 16U, 0U, &sequence);
	CHECK(error == EAGAIN);
	for (index = 0U; index < GPU_SUBMIT_MAX; index++)
		consume(session, sequences[index]);
	error = submit(session, 5U, 16U, 0U, &sequence);
	CHECK(error == 0);
	CHECK(taken_word == 5U);
	consume(session, sequence);
	shortage = 0;
	CHECK(gpu_close((struct file *)test_file) == 0);
}

/* The memory of a process is what its opens hold, when every driver counts. */
static void
test_memory(void)
{
	struct kern_gpu_memory memory;
	struct gpu_resource *resource;
	struct gpu_session *first;
	struct gpu_session *second;

	gpu_devices = &test_device;
	test_ops.resource_destroy = test_resource_destroy;

	/* A process without an open has nothing, and that is known. */
	kern_memset(&memory, 0, sizeof(memory));
	CHECK(gpu_memory_read(7, &memory) == 1);
	CHECK(memory.system_bytes == 0U);

	/* A driver that does not count leaves only its own process not known. */
	opener = 7;
	first = open_session();
	CHECK(gpu_memory_read(7, &memory) == 0);
	CHECK(gpu_memory_read(8, &memory) == 1);
	file_private = first;
	CHECK(gpu_close((struct file *)test_file) == 0);
	CHECK(gpu_memory_read(7, &memory) == 1);

	/* Two opens of one process, and one import. */
	test_ops.memory_account = test_memory_account;
	first = open_session();
	given_account->local_bytes = 500U;
	second = open_session();
	resource = kern_calloc(1U, sizeof(*resource));
	CHECK(resource != NULL);
	resource->bytes = 0x100000000ULL;
	gpu_account_import(second, resource);
	gpu_resource_publish(second, resource);
	second->resource_count++;
	kern_memset(&memory, 0, sizeof(memory));
	CHECK(gpu_memory_read(7, &memory) == 1);
	CHECK(memory.system_bytes == 8192U);
	CHECK(memory.local_bytes == 500U);
	CHECK(memory.imported_bytes == 0x100000000ULL);

	/* Another process has none of it. */
	kern_memset(&memory, 0, sizeof(memory));
	CHECK(gpu_memory_read(8, &memory) == 1);
	CHECK(memory.system_bytes == 0U && memory.imported_bytes == 0U);

	/* A close takes its own share away. */
	file_private = second;
	CHECK(gpu_close((struct file *)test_file) == 0);
	kern_memset(&memory, 0, sizeof(memory));
	CHECK(gpu_memory_read(7, &memory) == 1);
	CHECK(memory.system_bytes == 4096U && memory.local_bytes == 500U);
	CHECK(memory.imported_bytes == 0U);
	file_private = first;
	CHECK(gpu_close((struct file *)test_file) == 0);
	gpu_devices = NULL;
}

/* A driver that counts: each open took one page. */
static void
test_memory_account(
	void *private_data,
	void *session,
	struct drv_gpu_memory_account *account)
{
	(void)private_data;
	(void)session;
	given_account = account;
	account->system_bytes += 4096U;
}

/* The resource has nothing behind it. */
static void
test_resource_destroy(
	void *private_data,
	void *session,
	void *object)
{
	(void)private_data;
	(void)session;
	(void)object;
}

/* Opens the device through the core's own open. */
static struct gpu_session *
open_session(void)
{
	int error;

	file_private = &test_device;
	error = gpu_open((struct file *)test_file);
	CHECK(error == 0);
	return file_private;
}

/* Writes words that name their stream. */
static void
fill(
	uint32_t word,
	uint32_t bytes)
{
	uint32_t index;

	for (index = 0U; index < bytes / 4U; index++)
		stream[index] = word + index;
}

/* Submits one queued stream as the ioctl does. */
static int
submit(
	struct gpu_session *session,
	uint32_t word,
	uint32_t bytes,
	uint32_t flags,
	uint64_t *sequence)
{
	struct gpu_command_submit request;
	int error;

	fill(word, bytes);
	__builtin_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.flags = flags;
	request.bytes = bytes;
	if (bytes != 0U)
		request.address = (uintptr_t)stream;
	error = gpu_session_enter(session);
	CHECK(error == 0);
	error = gpu_submit_ioctl(session, (uintptr_t)&request, (void *)0);
	gpu_session_leave(session);
	*sequence = request.sequence;
	return error;
}

/* Submits one stream through GPU_COMMAND. */
static int
command(
	struct gpu_session *session,
	uint32_t word,
	uint32_t bytes)
{
	struct gpu_command request;
	int error;

	fill(word, bytes);
	__builtin_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.bytes = bytes;
	request.address = (uintptr_t)stream;
	error = gpu_session_enter(session);
	CHECK(error == 0);
	error = gpu_command_ioctl(session, (uintptr_t)&request);
	gpu_session_leave(session);
	return error;
}

/* Consumes one finished completion, so that its slot is free again. */
static void
consume(
	struct gpu_session *session,
	uint64_t sequence)
{
	struct gpu_command_wait request;
	int error;

	__builtin_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.sequence = sequence;
	request.flags = GPU_WAIT_CONSUME;
	error = gpu_wait_ioctl(session, (uintptr_t)&request);
	CHECK(error == 0);
	CHECK(request.status == 0U);
}

/* The backend: a session of its own, and the streams recorded. */
static int
test_open(
	void *private_data,
	void **session)
{
	(void)private_data;
	*session = &test_commands;
	return 0;
}

static void
test_close(
	void *private_data,
	void *session)
{
	(void)private_data;
	(void)session;
}

static void
take(
	const void *buffer,
	uint32_t bytes)
{
	const uint32_t *words;
	uint32_t index;

	words = buffer;
	for (index = 0U; index < bytes / 4U; index++)
		CHECK(words[index] == words[0] + index);
	taken_bytes = bytes;
	taken_word = 0U;
	if (bytes != 0U)
		taken_word = words[0];
	taken_count++;
}

static int
test_command(
	void *private_data,
	void *session,
	const void *buffer,
	uint32_t bytes)
{
	(void)private_data;
	(void)session;
	take(buffer, bytes);
	return 0;
}

static int
test_submit(
	void *private_data,
	void *session,
	const void *buffer,
	uint32_t bytes,
	uint32_t flags,
	uint32_t timeline,
	struct drv_gpu_completion *completion)
{
	(void)private_data;
	(void)session;
	(void)flags;
	(void)timeline;
	if (submit_answer != 0)
		return submit_answer;
	take(buffer, bytes);

	/* The test leaves the completion for the caller to consume. */
	drv_gpu_complete(completion, 0);
	return 0;
}

static void
test_drain(
	void *private_data,
	void *session)
{
	(void)private_data;
	(void)session;
}

/* The kernel around the core: the allocator, one thread and no sleeping. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	if (shortage == 1)
		return (void *)0;
	memory = malloc(count * size);
	if (memory == (void *)0)
		return (void *)0;
	__builtin_memset(memory, 0, count * size);
	live++;
	return memory;
}

void *
kern_malloc(
	size_t size)
{
	void *memory;

	if (shortage != 0)
		return (void *)0;
	memory = malloc(size);
	if (memory != (void *)0)
		live++;
	return memory;
}

void
kern_free(
	void *memory)
{
	if (memory == (void *)0)
		return;
	live--;
	free(memory);
}

int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	__builtin_memcpy(destination, (const void *)source, size);
	return 0;
}

int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	__builtin_memcpy((void *)destination, source, size);
	return 0;
}

void *
cdev_file_private(
	const struct file *file)
{
	(void)file;
	return file_private;
}

void
cdev_file_set_private(
	struct file *file,
	void *value)
{
	(void)file;
	file_private = value;
}

int
cdev_caller_access(
	const struct file *file,
	uid_t *euid)
{
	(void)file;
	(void)euid;
	return 0;
}

pid_t
kern_thread_pid(
	const struct thread *thread)
{
	(void)thread;
	return opener;
}

int
kern_caller_is_superuser(void)
{
	return 0;
}

int
cdev_file_status_flags(
	const struct file *file)
{
	(void)file;
	return O_RDWR;
}

struct thread *
thread_current(void)
{
	static struct thread *const self = (struct thread *)(uintptr_t)1;

	return self;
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
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return 0;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)condition_lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(0);
	return EINVAL;
}

void
waitq_wake_one(
	struct wait_queue *queue)
{
	(void)queue;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

void
poll_notify(void)
{
}

/* No open of the test holds a descriptor payload. */
void
handle_put(
	struct kernel_handle *handle)
{
	CHECK(handle == NULL);
}
