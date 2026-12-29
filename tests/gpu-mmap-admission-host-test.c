/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises the GPU core's mmap path on the host without taking session
 * admission, checking concurrency with ioctls, destruction races, map
 * publication, access invariants, lost or offline devices, and mapping count
 * lifetime.
 *
 * The kernel source src/drivers/gpu/gpu.c is included directly, and symbols
 * these paths never call remain unresolved.
 *
 * Build and run:
 *   sh tests/gpu-mmap-admission-host-test.sh [WORKDIR]
 */

#ifdef GPU_MMAP_ADMISSION_TEST_SOURCE
#include GPU_MMAP_ADMISSION_TEST_SOURCE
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

/* Capacity of the test's file, backend-session, object and VM-mapping pools. */
#define TEST_FILE_SLOTS		8U
#define TEST_BACKEND_SLOTS	16U
#define TEST_OBJECT_SLOTS	16U
#define TEST_VM_SLOTS		8U
#define TEST_OBJECT_PAGES	4U
#define TEST_BACKING_BYTES	((TEST_OBJECT_SLOTS * TEST_OBJECT_PAGES + 1U) * KERN_PAGE_SIZE)

/*
 * One open file description simulated by the host test harness.
 *
 * Each slot supplies independent private data and open status flags so cases
 * can exercise multiple opens and read-only or write-only modes on one device.
 */
struct test_file_slot {
	unsigned in_use;
	void *private_data;
	int status_flags;
};

/*
 * One backend resource created through the test driver callbacks.
 *
 * Holds the page-aligned address, physical address, byte size and attributes
 * that test_resource_map publishes for the resource.
 */
struct test_backend_object {
	unsigned in_use;
	uint64_t physical;
	void *address;
	uint64_t bytes;
	uint32_t attributes;
};

/*
 * Recorded arguments of the most recent vm_device_create call.
 *
 * Captures every argument even when vm_device_create is configured to return
 * an error, so cases can verify what the core passed.
 */
struct recorded_vm_call {
	struct file *file;
	uint64_t physical;
	void *address;
	size_t bytes;
	uint32_t attributes;
	uint32_t max_prot;
	void (*release)(void *);
	void *owner;
};

/*
 * State passed from the destruction-race test to the one-shot sleep hook.
 *
 * When gpu_destroy_ioctl sleeps waiting for a resource pin, the hook runs as
 * another thread, maps the resource, and drops the pin.
 */
struct destroy_race_context {
	struct file *file;
	struct gpu_session *session;
	struct gpu_resource *resource;
	uint64_t offset;
	size_t bytes;
	struct vm_device_mapping *mapping;
	int mmap_error;
};

/* Total assertions evaluated across the run, reported in the final PASS line. */
static unsigned check_count;

/* Live kernel heap allocations made through kern_malloc and kern_calloc. */
static unsigned live_allocations;

/* Simulated file descriptions handed to gpu_open, gpu_mmap and gpu_close. */
static struct test_file_slot file_slots[TEST_FILE_SLOTS];

/* Distinct non-NULL backend session tokens handed back by test_open. */
static unsigned backend_sessions[TEST_BACKEND_SLOTS];

/* Next index into backend_sessions; monotonically advances across opens. */
static unsigned next_backend_session;

/* Backend resource objects created by test_resource_create and freed on destroy. */
static struct test_backend_object backend_objects[TEST_OBJECT_SLOTS];

/* Backing buffer from which page-aligned resource views are carved. */
static uint8_t backing_storage[TEST_BACKING_BYTES];

/* Attributes assigned to the next backend object created by test_resource_create. */
static uint32_t next_object_attributes;

/* Number of times test_resource_destroy has been called. */
static unsigned resource_destroy_calls;

/* Fake GPU device and backend operation table shared across all test cases. */
static struct drv_gpu_device test_device;
static struct drv_gpu_ops test_ops;

/* Distinct thread identities used to simulate a second thread holding admission. */
static struct thread *const main_thread = (struct thread *)(uintptr_t)1;
static struct thread *const other_thread = (struct thread *)(uintptr_t)2;

/* Current thread returned by thread_current(); switched inside hooks to model another thread. */
static struct thread *active_thread;

/* Spinlock nesting depth and currently held lock; nested locks fail immediately. */
static unsigned spinlock_depth;
static struct spinlock *held_spinlock;

/* Optional unlock observer used to verify resource state before table_lock is dropped. */
static struct spinlock *watch_unlock_lock;
static struct gpu_resource *watch_unlock_resource;
static unsigned watch_unlock_seen;
static unsigned watch_unlock_mapping_count;
static uint64_t watch_unlock_mapping_offset;

/* Number of waitq_sleep calls and the optional one-shot hook invoked while unlocked. */
static unsigned waitq_sleep_calls;
static void (*sleep_hook)(void);

/* Context consumed by destroy_race_hook when waitq_sleep releases table_lock. */
static struct destroy_race_context race_context;

/* Simulated VM device mapping objects returned on successful vm_device_create calls. */
static struct vm_device_mapping vm_slots[TEST_VM_SLOTS];
static unsigned vm_slot_used[TEST_VM_SLOTS];

/* Number of vm_device_create calls, injected failure errno, and last recorded arguments. */
static unsigned vm_create_calls;
static int vm_create_answer;
static struct recorded_vm_call last_vm_call;

static int test_open(void *private_data, void **session);
static void test_close(void *private_data, void *session);
static int test_get_info(void *private_data, void *session, struct gpu_info *info);
static int test_resource_create(void *private_data, void *session, const struct gpu_resource_create *request, void **object);
static void test_resource_destroy(void *private_data, void *session, void *object);
static int test_resource_map(void *private_data, void *session, void *object, struct drv_gpu_mapping *mapping);
static void reset_test_state(void);
static struct file *open_test_file(int status_flags, struct gpu_session **session_out);
static void close_test_file(struct file *file);
static int create_resource(struct gpu_session *session, uint64_t bytes, uint32_t attributes, uint64_t *handle_out);
static int map_resource(struct gpu_session *session, uint64_t handle, uint64_t *offset_out, uint64_t *bytes_out);
static int destroy_resource(struct gpu_session *session, uint64_t handle);
static void release_vm_mapping(struct vm_device_mapping *mapping);
static void destroy_race_hook(void);
static void test_no_admission_wait(void);
static void test_destroy_race(void);
static void test_map_publication(void);
static void test_invariants(void);
static void test_lost_and_offline(void);
static void test_mapping_count_lifecycle(void);

/*
 * Runs all mmap admission test cases, or a single numbered case when selected
 * on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	int selected;

	/* Selects either all cases or a single numbered case for diagnostics. */
	selected = 0;
	if (argc == 2 && argv[1][0] >= '1' && argv[1][0] <= '6' && argv[1][1] == '\0')
		selected = argv[1][0] - '0';

	/* Runs each requested test case on a clean device state. */
	if (selected == 0 || selected == 1)
		test_no_admission_wait();
	if (selected == 0 || selected == 2)
		test_destroy_race();
	if (selected == 0 || selected == 3)
		test_map_publication();
	if (selected == 0 || selected == 4)
		test_invariants();
	if (selected == 0 || selected == 5)
		test_lost_and_offline();
	if (selected == 0 || selected == 6)
		test_mapping_count_lifecycle();

	/* Verifies every allocation and lock was released across all cases. */
	CHECK(spinlock_depth == 0U);
	CHECK(live_allocations == 0U);

	/* Succeeded: every check held and no kernel allocation leaked. */
	printf("gpu-mmap-admission-host-test: PASS (%u checks)\n", check_count);
	return 0;
}

/*
 * Allocates zeroed kernel memory, verifying no spinlock is held.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	/* Sleepable allocations must never run while holding a spinlock. */
	CHECK(spinlock_depth == 0U);

	/* Allocates and zeroes storage from the host heap. */
	memory = malloc(count * size);
	if (memory == NULL)
		return NULL;
	kern_memset(memory, 0, count * size);
	live_allocations++;

	/* Succeeded: returns zeroed storage tracked in live_allocations. */
	return memory;
}

/*
 * Allocates kernel memory, verifying no spinlock is held.
 */
void *
kern_malloc(
	size_t size)
{
	void *memory;

	/* Sleepable allocations must never run while holding a spinlock. */
	CHECK(spinlock_depth == 0U);

	/* Allocates storage from the host heap. */
	memory = malloc(size);
	if (memory != NULL)
		live_allocations++;

	/* Succeeded: returns storage tracked in live_allocations. */
	return memory;
}

/*
 * Releases kernel memory and updates the live allocation balance.
 */
void
kern_free(
	void *memory)
{
	/* Frees non-NULL allocations and checks the balance does not underflow. */
	if (memory == NULL)
		return;
	CHECK(live_allocations > 0U);
	live_allocations--;
	free(memory);
}

/*
 * Copies user input into kernel storage while checking that no spinlock is held.
 */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	/* User memory access can fault and must never run under a spinlock. */
	CHECK(spinlock_depth == 0U);

	/* Copies from the test process's buffer. */
	kern_memcpy(destination, (const void *)source, size);

	/* Succeeded: the request bytes were copied into kernel storage. */
	return 0;
}

/*
 * Copies kernel output into user storage while checking that no spinlock is held.
 */
int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	/* User memory access can fault and must never run under a spinlock. */
	CHECK(spinlock_depth == 0U);

	/* Copies into the test process's buffer. */
	kern_memcpy((void *)destination, source, size);

	/* Succeeded: the response bytes were copied into user storage. */
	return 0;
}

/*
 * Records a VM device mapping creation request while checking no spinlock is held.
 */
int
vm_device_create(
	struct file *file,
	uint64_t physical,
	void *address,
	size_t bytes,
	uint32_t attributes,
	uint32_t max_prot,
	void (*release)(void *),
	void *owner,
	struct vm_device_mapping **result)
{
	unsigned index;

	/* VM mapping allocation may sleep and must never run under a spinlock. */
	CHECK(spinlock_depth == 0U);

	/* Records every argument for inspection by the active test case. */
	vm_create_calls++;
	last_vm_call.file = file;
	last_vm_call.physical = physical;
	last_vm_call.address = address;
	last_vm_call.bytes = bytes;
	last_vm_call.attributes = attributes;
	last_vm_call.max_prot = max_prot;
	last_vm_call.release = release;
	last_vm_call.owner = owner;

	/* Returns an injected failure without populating the output pointer. */
	if (vm_create_answer != 0)
		return vm_create_answer;

	/* Reserves a free mapping descriptor slot for later release simulation. */
	for (index = 0U; index < TEST_VM_SLOTS; index++) {
		if (vm_slot_used[index] == 0U)
			break;
	}
	CHECK(index < TEST_VM_SLOTS);

	/* Populates the simulated VM mapping descriptor. */
	vm_slot_used[index] = 1U;
	kern_memset(&vm_slots[index], 0, sizeof(vm_slots[index]));
	vm_slots[index].file = file;
	vm_slots[index].physical = physical;
	vm_slots[index].address = address;
	vm_slots[index].bytes = bytes;
	vm_slots[index].attributes = attributes;
	vm_slots[index].max_prot = max_prot;
	vm_slots[index].release = release;
	vm_slots[index].owner = owner;
	*result = &vm_slots[index];

	/* Succeeded: the caller receives a recorded VM mapping descriptor. */
	return 0;
}

/*
 * Returns the private pointer stored on a simulated file descriptor.
 */
void *
cdev_file_private(
	const struct file *file)
{
	const struct test_file_slot *slot;

	/* Resolves the simulated file slot. */
	slot = (const struct test_file_slot *)file;
	CHECK(slot != NULL);

	/* Succeeded: returns the slot's current private data. */
	return slot->private_data;
}

/*
 * Updates the private pointer stored on a simulated file descriptor.
 */
void
cdev_file_set_private(
	struct file *file,
	void *value)
{
	struct test_file_slot *slot;

	/* Resolves and updates the simulated file slot. */
	slot = (struct test_file_slot *)file;
	CHECK(slot != NULL);
	slot->private_data = value;
}

/*
 * Grants access for all test opens.
 */
int
cdev_caller_access(
	const struct file *file,
	uid_t *euid)
{
	(void)file;
	(void)euid;

	/* Succeeded: every test open is authorized. */
	return 0;
}

/*
 * Reports an unprivileged caller by default.
 */
int
kern_caller_is_superuser(void)
{
	/* Succeeded: ordinary user privileges are sufficient for these tests. */
	return 0;
}

/*
 * Returns the open status flags configured for a simulated file descriptor.
 */
int
cdev_file_status_flags(
	const struct file *file)
{
	const struct test_file_slot *slot;

	/* Resolves the simulated file slot. */
	slot = (const struct test_file_slot *)file;
	CHECK(slot != NULL);

	/* Succeeded: returns the open mode flags for this descriptor. */
	return slot->status_flags;
}

/*
 * Returns the simulated current thread identity.
 */
struct thread *
thread_current(void)
{
	/* Succeeded: reports whichever thread identity the test armed. */
	return active_thread;
}

/*
 * Acquires a spinlock while enforcing a maximum nesting depth of one.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	/* Fails immediately if a second spinlock is nested inside an active one. */
	CHECK(lock != NULL);
	CHECK(spinlock_depth == 0U);
	held_spinlock = lock;
	spinlock_depth = 1U;

	/* Succeeded: returns a synthetic saved IRQ state. */
	return 1UL;
}

/*
 * Releases a spinlock and notifies any armed unlock observer before unlocking.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	/* Verifies the released lock matches the currently held lock. */
	CHECK(enabled == 1UL);
	CHECK(spinlock_depth == 1U);
	CHECK(held_spinlock == lock);

	/* Observes resource state at the moment the watched lock is dropped. */
	if (watch_unlock_lock != NULL && lock == watch_unlock_lock) {
		watch_unlock_seen++;
		if (watch_unlock_resource != NULL) {
			watch_unlock_mapping_count = atomic_raw_load_acquire(&watch_unlock_resource->mapping_count);
			watch_unlock_mapping_offset = watch_unlock_resource->mapping_offset;
		}
	}

	/* Drops the lock. */
	held_spinlock = NULL;
	spinlock_depth = 0U;
}

/*
 * Initializes a spinlock descriptor in the host harness.
 */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	/* Stores metadata so the lock structure starts cleanly initialized. */
	lock->rank = rank;
	lock->name = name;
	lock->owner_cpu = 0U;
	lock->owner_valid = 0U;
}

/*
 * Initializes a wait queue descriptor in the host harness.
 */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	/* Zeroes queue links and stores the name. */
	queue->head = NULL;
	queue->tail = NULL;
	queue->sequence = 0U;
	queue->name = name;
}

/*
 * Returns the current wake sequence of a wait queue.
 */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	/* Succeeded: returns the monotonic sequence counter. */
	return queue->sequence;
}

/*
 * Simulates releasing condition_lock, running a one-shot hook, and reacquiring it.
 */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	void (*hook)(void);

	(void)queue;
	(void)observed;
	(void)deadline;
	(void)flags;

	/* Verifies the caller holds the exact condition lock being released. */
	CHECK(spinlock_depth == 1U);
	CHECK(held_spinlock == condition_lock);
	waitq_sleep_calls++;

	/* Clears the hook before invoking it so a nested sleep cannot recurse infinitely. */
	hook = sleep_hook;
	sleep_hook = NULL;
	held_spinlock = NULL;
	spinlock_depth = 0U;

	/* Runs the one-shot concurrent action while the condition lock is released. */
	if (hook != NULL)
		hook();

	/* Reacquires the condition lock before returning to the sleeping loop. */
	CHECK(spinlock_depth == 0U);
	held_spinlock = condition_lock;
	spinlock_depth = 1U;

	/* Reports a wakeup retry when a hook ran, or interruption otherwise. */
	if (hook != NULL)
		return EAGAIN;

	/* Reports interruption when no wake hook was installed. */
	return EINTR;
}

/*
 * Advances a wait queue sequence on wake-one.
 */
void
waitq_wake_one(
	struct wait_queue *queue)
{
	/* Advances the sequence number to record the wake event. */
	queue->sequence++;
}

/*
 * Advances a wait queue sequence on wake-all.
 */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	/* Advances the sequence number to record the broadcast wake. */
	queue->sequence++;
}

/*
 * Accepts poll wake notifications from failure reporting paths.
 */
void
poll_notify(void)
{
}

/*
 * Rejects unexpected scanout handle releases, which no test case creates.
 */
void
handle_put(
	struct kernel_handle *handle)
{
	/* No case in this suite attaches a scanout handle to a resource. */
	CHECK(handle == NULL);
}

/* Opens one unique backend session token while checking no spinlock is held. */
static int
test_open(
	void *private_data,
	void **session)
{
	unsigned index;

	(void)private_data;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);

	/* Assigns a distinct backend pointer so per-session errors target one open. */
	index = next_backend_session % TEST_BACKEND_SLOTS;
	next_backend_session++;
	backend_sessions[index] = next_backend_session;
	*session = &backend_sessions[index];

	/* Succeeded: hands the new backend session handle to the core. */
	return 0;
}

/* Closes a backend session while checking no spinlock is held. */
static void
test_close(
	void *private_data,
	void *session)
{
	(void)private_data;
	(void)session;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);
}

/* Reports fixed device resource limits while checking no spinlock is held. */
static int
test_get_info(
	void *private_data,
	void *session,
	struct gpu_info *info)
{
	(void)private_data;
	(void)session;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);

	/* Provides ample capacity for all resource creation cases. */
	info->max_resources = TEST_OBJECT_SLOTS;
	info->max_resource_bytes = TEST_OBJECT_PAGES * KERN_PAGE_SIZE;

	/* Succeeded: reports device capacity to gpu_resource_reserve. */
	return 0;
}

/* Allocates a backend resource slot with page-aligned storage while unlocked. */
static int
test_resource_create(
	void *private_data,
	void *session,
	const struct gpu_resource_create *request,
	void **object)
{
	uintptr_t aligned_base;
	unsigned index;

	(void)private_data;
	(void)session;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);

	/* Finds an unused backend object slot. */
	for (index = 0U; index < TEST_OBJECT_SLOTS; index++) {
		if (backend_objects[index].in_use == 0U)
			break;
	}
	CHECK(index < TEST_OBJECT_SLOTS);
	CHECK(request->bytes <= TEST_OBJECT_PAGES * KERN_PAGE_SIZE);

	/* Computes a page-aligned view inside backing_storage for this slot. */
	aligned_base = ((uintptr_t)backing_storage + (uintptr_t)(KERN_PAGE_SIZE - 1U)) &
	    ~(uintptr_t)(KERN_PAGE_SIZE - 1U);
	backend_objects[index].in_use = 1U;
	backend_objects[index].physical = 0x10000000ULL + (uint64_t)index * 0x100000ULL;
	backend_objects[index].address = (void *)(aligned_base + (uintptr_t)index * TEST_OBJECT_PAGES * KERN_PAGE_SIZE);
	backend_objects[index].bytes = request->bytes;
	backend_objects[index].attributes = next_object_attributes;
	*object = &backend_objects[index];

	/* Succeeded: hands the backend object to gpu_create_ioctl. */
	return 0;
}

/* Releases a backend resource slot and counts destruction callbacks while unlocked. */
static void
test_resource_destroy(
	void *private_data,
	void *session,
	void *object)
{
	struct test_backend_object *backend_object;

	(void)private_data;
	(void)session;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);

	/* Marks the slot free and records the destruction callback. */
	backend_object = object;
	CHECK(backend_object != NULL);
	CHECK(backend_object->in_use == 1U);
	backend_object->in_use = 0U;
	resource_destroy_calls++;
}

/* Returns the resource's immutable page-aligned view while unlocked. */
static int
test_resource_map(
	void *private_data,
	void *session,
	void *object,
	struct drv_gpu_mapping *mapping)
{
	struct test_backend_object *backend_object;

	(void)private_data;
	(void)session;

	/* Backend callbacks must never be entered with a core spinlock held. */
	CHECK(spinlock_depth == 0U);

	/* Populates the CPU mapping view for gpu_map_ioctl. */
	backend_object = object;
	CHECK(backend_object != NULL);
	CHECK(backend_object->in_use == 1U);
	mapping->physical = backend_object->physical;
	mapping->address = backend_object->address;
	mapping->bytes = backend_object->bytes;
	mapping->attributes = backend_object->attributes;

	/* Succeeded: returns the resource's complete mapping view. */
	return 0;
}

/* Resets device, backend pools, hooks and counters between test cases. */
static void
reset_test_state(void)
{
	/* Verifies the previous case left no active locks or kernel allocations. */
	CHECK(spinlock_depth == 0U);
	CHECK(live_allocations == 0U);

	/* Reinitializes the fake device and backend callback table. */
	kern_memset(&test_device, 0, sizeof(test_device));
	kern_memset(&test_ops, 0, sizeof(test_ops));
	kern_memset(file_slots, 0, sizeof(file_slots));
	kern_memset(backend_objects, 0, sizeof(backend_objects));
	kern_memset(vm_slots, 0, sizeof(vm_slots));
	kern_memset(vm_slot_used, 0, sizeof(vm_slot_used));
	kern_memset(&last_vm_call, 0, sizeof(last_vm_call));
	kern_memset(&race_context, 0, sizeof(race_context));

	test_ops.capabilities = GPU_CAP_RESOURCE | GPU_CAP_MAPPING;
	test_ops.open = test_open;
	test_ops.close = test_close;
	test_ops.get_info = test_get_info;
	test_ops.resource_create = test_resource_create;
	test_ops.resource_destroy = test_resource_destroy;
	test_ops.resource_map = test_resource_map;
	test_device.ops = &test_ops;
	test_device.online = 1U;

	/* Resets thread identity, observers and injected results. */
	active_thread = main_thread;
	next_object_attributes = 0U;
	resource_destroy_calls = 0U;
	watch_unlock_lock = NULL;
	watch_unlock_resource = NULL;
	watch_unlock_seen = 0U;
	watch_unlock_mapping_count = 0U;
	watch_unlock_mapping_offset = 0U;
	waitq_sleep_calls = 0U;
	sleep_hook = NULL;
	vm_create_calls = 0U;
	vm_create_answer = 0;
}

/* Opens a simulated file slot on test_device with the given O_* mode flags. */
static struct file *
open_test_file(
	int status_flags,
	struct gpu_session **session_out)
{
	unsigned index;
	struct file *file;
	int error;

	/* Reserves a free file descriptor slot. */
	for (index = 0U; index < TEST_FILE_SLOTS; index++) {
		if (file_slots[index].in_use == 0U)
			break;
	}
	CHECK(index < TEST_FILE_SLOTS);

	/* Seeds the file with test_device and invokes gpu_open. */
	file_slots[index].in_use = 1U;
	file_slots[index].private_data = &test_device;
	file_slots[index].status_flags = status_flags;
	file = (struct file *)&file_slots[index];
	error = gpu_open(file);
	CHECK(error == 0);
	CHECK(file_slots[index].private_data != NULL);
	*session_out = file_slots[index].private_data;

	/* Succeeded: returns the open file and its session pointer. */
	return file;
}

/* Closes a simulated file slot through gpu_close and releases its slot. */
static void
close_test_file(
	struct file *file)
{
	struct test_file_slot *slot;
	int error;

	/* Runs gpu_close and marks the test slot available again. */
	slot = (struct test_file_slot *)file;
	CHECK(slot != NULL);
	CHECK(slot->in_use == 1U);
	error = gpu_close(file);
	CHECK(error == 0);
	slot->in_use = 0U;
	slot->private_data = NULL;
	slot->status_flags = 0;
}

/* Creates one storage resource inside session admission. */
static int
create_resource(
	struct gpu_session *session,
	uint64_t bytes,
	uint32_t attributes,
	uint64_t *handle_out)
{
	struct gpu_resource_create request;
	int error;

	/* Prepares the fixed-size storage creation request. */
	kern_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.usage = GPU_RESOURCE_USAGE_STORAGE;
	request.bytes = bytes;
	next_object_attributes = attributes;

	/* Runs GPU_RESOURCE_CREATE under session admission. */
	error = gpu_session_enter(session);
	CHECK(error == 0);
	error = gpu_create_ioctl(session, (uintptr_t)&request);
	gpu_session_leave(session);
	if (error != 0)
		return error;

	/* Succeeded: returns the newly published handle. */
	*handle_out = request.handle;
	return 0;
}

/* Discovers and caches one resource's mmap token inside session admission. */
static int
map_resource(
	struct gpu_session *session,
	uint64_t handle,
	uint64_t *offset_out,
	uint64_t *bytes_out)
{
	struct gpu_resource_map request;
	int error;

	/* Prepares the mapping token discovery request. */
	kern_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.handle = handle;

	/* Runs GPU_RESOURCE_MAP under session admission. */
	error = gpu_session_enter(session);
	CHECK(error == 0);
	error = gpu_map_ioctl(session, (uintptr_t)&request);
	gpu_session_leave(session);
	if (error != 0)
		return error;

	/* Succeeded: returns the immutable token offset and extent. */
	*offset_out = request.offset;
	*bytes_out = request.bytes;
	return 0;
}

/* Runs GPU_RESOURCE_DESTROY inside session admission and returns its errno. */
static int
destroy_resource(
	struct gpu_session *session,
	uint64_t handle)
{
	struct gpu_resource_destroy request;
	int error;

	/* Prepares the resource destruction request. */
	kern_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.handle = handle;

	/* Runs destruction under session admission, matching gpu_ioctl dispatch. */
	error = gpu_session_enter(session);
	CHECK(error == 0);
	error = gpu_destroy_ioctl(session, (uintptr_t)&request);
	gpu_session_leave(session);
	if (error != 0)
		return error;

	/* Succeeded: the resource was unlinked and destroyed. */
	return 0;
}

/* Simulates unmapping a recorded VM mapping by invoking its release callback. */
static void
release_vm_mapping(
	struct vm_device_mapping *mapping)
{
	unsigned index;

	/* Locates the slot holding the simulated mapping descriptor. */
	CHECK(mapping != NULL);
	for (index = 0U; index < TEST_VM_SLOTS; index++) {
		if (&vm_slots[index] == mapping)
			break;
	}
	CHECK(index < TEST_VM_SLOTS);
	CHECK(vm_slot_used[index] == 1U);

	/* Invokes the driver's release callback and frees the test slot. */
	CHECK(mapping->release != NULL);
	mapping->release(mapping->owner);
	vm_slot_used[index] = 0U;
}

/* Maps the pinned resource from a second thread and then drops the pin. */
static void
destroy_race_hook(void)
{
	/* Runs gpu_mmap as another thread while main_thread holds admission in destroy. */
	active_thread = other_thread;
	race_context.mmap_error = gpu_mmap(
		race_context.file,
		(off_t)race_context.offset,
		race_context.bytes,
		KERN_PROT_READ,
		&race_context.mapping);
	active_thread = main_thread;

	/* Drops the pin so gpu_destroy_ioctl wakes and must recheck mapping_count. */
	gpu_resource_unpin(race_context.session, race_context.resource);
}

/* Item 1: gpu_mmap succeeds without sleeping while another thread holds admission. */
static void
test_no_admission_wait(void)
{
	struct file *file;
	struct gpu_session *session;
	struct gpu_resource *resource;
	struct vm_device_mapping *mapping;
	uint64_t handle;
	uint64_t token_offset;
	uint64_t token_bytes;
	unsigned count;
	int error;

	/* Opens a session and publishes one mapped resource. */
	reset_test_state();
	file = open_test_file(O_RDWR, &session);
	error = create_resource(session, 2U * KERN_PAGE_SIZE, 0U, &handle);
	CHECK(error == 0);
	error = map_resource(session, handle, &token_offset, &token_bytes);
	CHECK(error == 0);
	CHECK(token_bytes == 2U * KERN_PAGE_SIZE);
	error = gpu_resource_lookup(session, handle, &resource);
	CHECK(error == 0);

	/* Simulates another thread holding session admission during a long ioctl. */
	session->busy = 1U;
	session->busy_owner = other_thread;
	waitq_sleep_calls = 0U;
	vm_create_calls = 0U;
	mapping = NULL;

	/* Watches table_lock release to confirm mapping_count increments under the lock. */
	watch_unlock_lock = &session->table_lock;
	watch_unlock_resource = resource;
	watch_unlock_seen = 0U;
	watch_unlock_mapping_count = 0U;

	/* Invokes gpu_mmap from main_thread while other_thread holds admission. */
	error = gpu_mmap(
		file,
		(off_t)token_offset,
		(size_t)token_bytes,
		KERN_PROT_READ | KERN_PROT_WRITE,
		&mapping);
	watch_unlock_lock = NULL;
	watch_unlock_resource = NULL;

	/* Prints diagnostic details when the admission check fails. */
	if (error != 0)
		printf("item 1 observed: error=%d waitq_sleep_calls=%u\n", error, waitq_sleep_calls);

	/* Verifies gpu_mmap succeeded without sleeping and counted the mapping under table_lock. */
	CHECK(error == 0);
	CHECK(mapping != NULL);
	CHECK(waitq_sleep_calls == 0U);
	CHECK(vm_create_calls == 1U);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 1U);
	CHECK(watch_unlock_seen == 1U);
	CHECK(watch_unlock_mapping_count == 1U);

	/* Clears the simulated admission, releases the mapping and closes the open. */
	session->busy = 0U;
	session->busy_owner = NULL;
	release_vm_mapping(mapping);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 0U);
	close_test_file(file);
	CHECK(live_allocations == 0U);
}

/* Item 2: a mapping arriving during a pin wait forces destroy to return EBUSY. */
static void
test_destroy_race(void)
{
	struct file *file;
	struct gpu_session *session;
	struct gpu_resource *resource;
	struct gpu_resource *found;
	uint64_t handle;
	uint64_t token_offset;
	uint64_t token_bytes;
	unsigned count;
	int error;

	/* Opens a session and publishes one mapped resource. */
	reset_test_state();
	file = open_test_file(O_RDWR, &session);
	error = create_resource(session, 2U * KERN_PAGE_SIZE, 0U, &handle);
	CHECK(error == 0);
	error = map_resource(session, handle, &token_offset, &token_bytes);
	CHECK(error == 0);

	/* Pins the resource so gpu_destroy_ioctl must sleep on pin_waitq. */
	error = gpu_resource_pin(session, handle, &resource);
	CHECK(error == 0);
	CHECK(resource->pins == 1U);

	/* Arms the one-shot hook that maps the resource and drops the pin during sleep. */
	race_context.file = file;
	race_context.session = session;
	race_context.resource = resource;
	race_context.offset = token_offset;
	race_context.bytes = (size_t)token_bytes;
	race_context.mapping = NULL;
	race_context.mmap_error = -1;
	sleep_hook = destroy_race_hook;
	waitq_sleep_calls = 0U;
	resource_destroy_calls = 0U;

	/* Runs destruction while the hook races a concurrent mmap and unpins. */
	error = destroy_resource(session, handle);
	if (race_context.mmap_error != 0 || error != EBUSY) {
		printf("item 2 observed: race_mmap_error=%d destroy_error=%d destroy_calls=%u\n",
		       race_context.mmap_error,
		       error,
		       resource_destroy_calls);
	}

	/* Verifies the concurrent mmap won and destruction left the resource intact. */
	CHECK(race_context.mmap_error == 0);
	CHECK(race_context.mapping != NULL);
	CHECK(waitq_sleep_calls == 1U);
	CHECK(error == EBUSY);
	CHECK(resource_destroy_calls == 0U);
	found = NULL;
	error = gpu_resource_lookup(session, handle, &found);
	CHECK(error == 0);
	CHECK(found == resource);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 1U);

	/* Releases the mapping and confirms destruction now succeeds cleanly. */
	release_vm_mapping(race_context.mapping);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 0U);
	error = destroy_resource(session, handle);
	CHECK(error == 0);
	CHECK(resource_destroy_calls == 1U);
	error = gpu_resource_lookup(session, handle, &found);
	CHECK(error == EINVAL);

	/* Closes the open and checks no allocations leaked. */
	close_test_file(file);
	CHECK(live_allocations == 0U);
}

/* Item 3: tokens are invisible before GPU_RESOURCE_MAP and visible afterwards. */
static void
test_map_publication(void)
{
	struct file *file;
	struct gpu_session *session;
	struct gpu_resource *resource;
	struct test_backend_object *backend_object;
	struct vm_device_mapping *mapping;
	uint64_t handle;
	uint64_t token_offset;
	uint64_t token_bytes;
	int error;

	/* Opens a session and creates a resource without mapping it yet. */
	reset_test_state();
	file = open_test_file(O_RDWR, &session);
	error = create_resource(session, 2U * KERN_PAGE_SIZE, 0U, &handle);
	CHECK(error == 0);
	error = gpu_resource_lookup(session, handle, &resource);
	CHECK(error == 0);

	/* Rejects offset zero and unknown offsets before GPU_RESOURCE_MAP runs. */
	mapping = NULL;
	error = gpu_mmap(file, 0, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	CHECK(mapping == NULL);
	error = gpu_mmap(file, (off_t)KERN_PAGE_SIZE, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	CHECK(mapping == NULL);
	error = gpu_mmap(file, (off_t)(8U * KERN_PAGE_SIZE), KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);

	/* Runs GPU_RESOURCE_MAP while watching table_lock to confirm atomic publication. */
	watch_unlock_lock = &session->table_lock;
	watch_unlock_resource = resource;
	watch_unlock_seen = 0U;
	watch_unlock_mapping_offset = 0U;
	error = map_resource(session, handle, &token_offset, &token_bytes);
	watch_unlock_lock = NULL;
	watch_unlock_resource = NULL;
	CHECK(error == 0);
	CHECK(token_offset == KERN_PAGE_SIZE);
	CHECK(token_bytes == 2U * KERN_PAGE_SIZE);
	CHECK(watch_unlock_seen == 2U);
	CHECK(watch_unlock_mapping_offset == token_offset);

	/* Maps the published token and verifies the returned physical and kernel views. */
	backend_object = resource->object;
	error = gpu_mmap(
		file,
		(off_t)token_offset,
		(size_t)token_bytes,
		KERN_PROT_READ | KERN_PROT_WRITE,
		&mapping);
	CHECK(error == 0);
	CHECK(mapping != NULL);
	CHECK(mapping->physical == backend_object->physical);
	CHECK(mapping->address == backend_object->address);
	CHECK(mapping->bytes == 2U * KERN_PAGE_SIZE);

	/* Releases the mapping, destroys the resource and closes the session. */
	release_vm_mapping(mapping);
	error = destroy_resource(session, handle);
	CHECK(error == 0);
	close_test_file(file);
	CHECK(live_allocations == 0U);
}

/* Item 4: alignment, permissions, subranges, overflow, errors, attributes and max_prot. */
static void
test_invariants(void)
{
	static const uint32_t backend_attributes[4] = {
		0U,
		DRV_GPU_MAPPING_DEVICE,
		DRV_GPU_MAPPING_DEVICE | DRV_GPU_MAPPING_WRITE_COMBINE,
		DRV_GPU_MAPPING_UNCACHED_RAM
	};
	static const uint32_t expected_vm_attributes[4] = {
		VM_DEVICE_NO_FORK,
		VM_DEVICE_MMIO | VM_DEVICE_NO_FORK,
		VM_DEVICE_MMIO | VM_DEVICE_WRITE_COMBINE | VM_DEVICE_NO_FORK,
		VM_DEVICE_UNCACHED_RAM | VM_DEVICE_NO_FORK
	};
	struct file *rw_file;
	struct file *wo_file;
	struct file *ro_file;
	struct test_file_slot null_slot;
	struct gpu_session *rw_session;
	struct gpu_session *wo_session;
	struct gpu_session *ro_session;
	struct gpu_resource *resource;
	struct test_backend_object *backend_object;
	struct vm_device_mapping *mapping;
	struct vm_device_mapping *held_mapping;
	uint64_t handle;
	uint64_t token_offset;
	uint64_t token_bytes;
	unsigned count;
	unsigned index;
	int error;

	/* Opens read-write, write-only and read-only descriptors on the device. */
	reset_test_state();
	rw_file = open_test_file(O_RDWR, &rw_session);
	wo_file = open_test_file(O_WRONLY, &wo_session);
	ro_file = open_test_file(O_RDONLY, &ro_session);
	error = create_resource(rw_session, 4U * KERN_PAGE_SIZE, 0U, &handle);
	CHECK(error == 0);
	error = map_resource(rw_session, handle, &token_offset, &token_bytes);
	CHECK(error == 0);
	CHECK(token_bytes == 4U * KERN_PAGE_SIZE);
	error = gpu_resource_lookup(rw_session, handle, &resource);
	CHECK(error == 0);
	backend_object = resource->object;

	/* Rejects a NULL output pointer. */
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, NULL);
	CHECK(error == EINVAL);

	/* Rejects unaligned offsets, unaligned sizes, negative offsets and zero size. */
	mapping = (struct vm_device_mapping *)(uintptr_t)1;
	error = gpu_mmap(rw_file, (off_t)(token_offset + 1U), KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	CHECK(mapping == NULL);
	error = gpu_mmap(rw_file, (off_t)(token_offset + 512U), KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE + 1U, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)token_offset, 128U, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)-((off_t)KERN_PAGE_SIZE), KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)-1, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)token_offset, 0U, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);

	/* Rejects a descriptor without an active session. */
	kern_memset(&null_slot, 0, sizeof(null_slot));
	error = gpu_mmap((struct file *)&null_slot, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == ENODEV);

	/* Rejects mappings on a non-readable open and write requests on a read-only open. */
	error = gpu_mmap(wo_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(wo_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_WRITE, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(ro_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_WRITE, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(ro_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ | KERN_PROT_WRITE, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(ro_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_EXEC, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_EXEC, &mapping);
	CHECK(error == EACCES);
	CHECK(vm_create_calls == 0U);

	/* Maps a subrange starting past the token base and verifies displacement addition. */
	error = gpu_mmap(
		rw_file,
		(off_t)(token_offset + KERN_PAGE_SIZE),
		2U * KERN_PAGE_SIZE,
		KERN_PROT_READ | KERN_PROT_WRITE,
		&mapping);
	CHECK(error == 0);
	CHECK(mapping != NULL);
	CHECK(mapping->file == rw_file);
	CHECK(mapping->physical == backend_object->physical + KERN_PAGE_SIZE);
	CHECK(mapping->address == (uint8_t *)backend_object->address + KERN_PAGE_SIZE);
	CHECK(mapping->bytes == 2U * KERN_PAGE_SIZE);
	CHECK(mapping->max_prot == (KERN_PROT_READ | KERN_PROT_WRITE));
	CHECK(mapping->attributes == VM_DEVICE_NO_FORK);
	release_vm_mapping(mapping);

	/* Verifies a read-only session passes KERN_PROT_READ as max_prot and denies PROT_WRITE. */
	rw_session->writable = 0U;
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_WRITE, &mapping);
	CHECK(error == EACCES);
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == 0);
	CHECK(mapping != NULL);
	CHECK(mapping->max_prot == KERN_PROT_READ);
	release_vm_mapping(mapping);
	rw_session->writable = 1U;

	/* Rejects subranges that extend past the end of the resource view. */
	error = gpu_mmap(
		rw_file,
		(off_t)(token_offset + 3U * KERN_PAGE_SIZE),
		2U * KERN_PAGE_SIZE,
		KERN_PROT_READ,
		&mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(rw_file, (off_t)token_offset, 5U * KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EINVAL);
	error = gpu_mmap(
		rw_file,
		(off_t)(token_offset + 4U * KERN_PAGE_SIZE),
		KERN_PAGE_SIZE,
		KERN_PROT_READ,
		&mapping);
	CHECK(error == EINVAL);

	/* Rejects mapping_count overflow without modifying the count or calling vm_device_create. */
	vm_create_calls = 0U;
	atomic_raw_store_release(&resource->mapping_count, UINT_MAX);
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EOVERFLOW);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == UINT_MAX);
	atomic_raw_store_release(&resource->mapping_count, 0U);

	/* Propagates vm_device_create failures and restores mapping_count via gpu_mapping_release. */
	vm_create_answer = ENOMEM;
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == ENOMEM);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 1U);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 0U);

	/* Confirms rollback also restores a nonzero mapping_count on a later failure. */
	vm_create_answer = 0;
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &held_mapping);
	CHECK(error == 0);
	vm_create_answer = EFAULT;
	error = gpu_mmap(rw_file, (off_t)token_offset, KERN_PAGE_SIZE, KERN_PROT_READ, &mapping);
	CHECK(error == EFAULT);
	CHECK(mapping == NULL);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 1U);
	vm_create_answer = 0;
	release_vm_mapping(held_mapping);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 0U);

	/* Verifies all four backend attribute combinations and VM_DEVICE_NO_FORK. */
	for (index = 0U; index < 4U; index++) {
		error = create_resource(rw_session, KERN_PAGE_SIZE, backend_attributes[index], &handle);
		CHECK(error == 0);
		error = map_resource(rw_session, handle, &token_offset, &token_bytes);
		CHECK(error == 0);
		error = gpu_mmap(
			rw_file,
			(off_t)token_offset,
			(size_t)token_bytes,
			KERN_PROT_READ | KERN_PROT_WRITE,
			&mapping);
		CHECK(error == 0);
		CHECK(mapping != NULL);
		CHECK(mapping->attributes == expected_vm_attributes[index]);
		CHECK(mapping->max_prot == (KERN_PROT_READ | KERN_PROT_WRITE));
		release_vm_mapping(mapping);
		error = destroy_resource(rw_session, handle);
		CHECK(error == 0);
	}

	/* Closes all three opens and checks for leaks. */
	close_test_file(ro_file);
	close_test_file(wo_file);
	close_test_file(rw_file);
	CHECK(live_allocations == 0U);
}

/* Item 5: lost and offline devices fail with identical errnos idle or busy. */
static void
test_lost_and_offline(void)
{
	struct file *file_a;
	struct file *file_b;
	struct gpu_session *session_a;
	struct gpu_session *session_b;
	struct gpu_resource *resource_a;
	struct gpu_resource *resource_b;
	struct vm_device_mapping *mapping;
	uint64_t handle_a;
	uint64_t handle_b;
	uint64_t offset_a;
	uint64_t offset_b;
	uint64_t bytes_a;
	uint64_t bytes_b;
	unsigned count;
	int err_report_idle;
	int err_report_busy;
	int err_recovery;
	int err_dev_idle;
	int err_dev_busy;
	int err_sess_idle;
	int err_sess_busy;
	int err_other_open;
	int err_offline_idle;
	int err_offline_busy;
	int err_offline_err_idle;
	int err_offline_err_busy;
	int error;

	/* Part A: device-wide error via drv_gpu_report_error and subsequent recovery. */
	reset_test_state();
	file_a = open_test_file(O_RDWR, &session_a);
	error = create_resource(session_a, KERN_PAGE_SIZE, 0U, &handle_a);
	CHECK(error == 0);
	error = map_resource(session_a, handle_a, &offset_a, &bytes_a);
	CHECK(error == 0);
	error = gpu_resource_lookup(session_a, handle_a, &resource_a);
	CHECK(error == 0);

	/* Reports device loss through the real core entry point. */
	drv_gpu_report_error(&test_device, EIO);
	vm_create_calls = 0U;
	waitq_sleep_calls = 0U;
	mapping = NULL;

	/* Checks EIO while idle and while another thread holds admission. */
	err_report_idle = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	CHECK(err_report_idle == EIO);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	session_a->busy = 1U;
	session_a->busy_owner = other_thread;
	err_report_busy = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	session_a->busy = 0U;
	session_a->busy_owner = NULL;
	CHECK(err_report_busy == EIO);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	/* Reports recovery (error 0) and confirms a fresh open can map again. */
	close_test_file(file_a);
	drv_gpu_report_error(&test_device, 0);
	file_b = open_test_file(O_RDWR, &session_b);
	error = create_resource(session_b, KERN_PAGE_SIZE, 0U, &handle_b);
	CHECK(error == 0);
	error = map_resource(session_b, handle_b, &offset_b, &bytes_b);
	CHECK(error == 0);
	error = gpu_resource_lookup(session_b, handle_b, &resource_b);
	CHECK(error == 0);

	err_recovery = gpu_mmap(file_b, (off_t)offset_b, (size_t)bytes_b, KERN_PROT_READ, &mapping);
	CHECK(err_recovery == 0);
	CHECK(mapping != NULL);
	CHECK(vm_create_calls == 1U);
	release_vm_mapping(mapping);

	/* Verifies device->error alone (with session->error == 0) refuses idle and busy. */
	test_device.error = EIO;
	vm_create_calls = 0U;
	waitq_sleep_calls = 0U;
	err_dev_idle = gpu_mmap(file_b, (off_t)offset_b, (size_t)bytes_b, KERN_PROT_READ, &mapping);
	CHECK(err_dev_idle == EIO);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_b->mapping_count);
	CHECK(count == 0U);

	session_b->busy = 1U;
	session_b->busy_owner = other_thread;
	err_dev_busy = gpu_mmap(file_b, (off_t)offset_b, (size_t)bytes_b, KERN_PROT_READ, &mapping);
	session_b->busy = 0U;
	session_b->busy_owner = NULL;
	CHECK(err_dev_busy == EIO);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_b->mapping_count);
	CHECK(count == 0U);
	test_device.error = 0;
	close_test_file(file_b);

	/* Part B: per-session error isolates one open while another open succeeds. */
	reset_test_state();
	file_a = open_test_file(O_RDWR, &session_a);
	file_b = open_test_file(O_RDWR, &session_b);
	CHECK(session_a->backend != session_b->backend);
	error = create_resource(session_a, KERN_PAGE_SIZE, 0U, &handle_a);
	CHECK(error == 0);
	error = map_resource(session_a, handle_a, &offset_a, &bytes_a);
	CHECK(error == 0);
	error = gpu_resource_lookup(session_a, handle_a, &resource_a);
	CHECK(error == 0);
	error = create_resource(session_b, KERN_PAGE_SIZE, 0U, &handle_b);
	CHECK(error == 0);
	error = map_resource(session_b, handle_b, &offset_b, &bytes_b);
	CHECK(error == 0);
	error = gpu_resource_lookup(session_b, handle_b, &resource_b);
	CHECK(error == 0);

	/* Fails only session_a through drv_gpu_report_session_error. */
	drv_gpu_report_session_error(&test_device, session_a->backend, ECANCELED);
	vm_create_calls = 0U;
	waitq_sleep_calls = 0U;
	err_sess_idle = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	CHECK(err_sess_idle == ECANCELED);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	session_a->busy = 1U;
	session_a->busy_owner = other_thread;
	err_sess_busy = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	session_a->busy = 0U;
	session_a->busy_owner = NULL;
	CHECK(err_sess_busy == ECANCELED);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	/* Confirms the healthy second open on the same device still maps. */
	err_other_open = gpu_mmap(file_b, (off_t)offset_b, (size_t)bytes_b, KERN_PROT_READ, &mapping);
	CHECK(err_other_open == 0);
	CHECK(mapping != NULL);
	CHECK(vm_create_calls == 1U);
	count = atomic_raw_load_acquire(&resource_b->mapping_count);
	CHECK(count == 1U);
	release_vm_mapping(mapping);
	close_test_file(file_a);
	close_test_file(file_b);

	/* Part C: offline device returns ENODEV, taking precedence over device and session errors. */
	reset_test_state();
	file_a = open_test_file(O_RDWR, &session_a);
	error = create_resource(session_a, KERN_PAGE_SIZE, 0U, &handle_a);
	CHECK(error == 0);
	error = map_resource(session_a, handle_a, &offset_a, &bytes_a);
	CHECK(error == 0);
	error = gpu_resource_lookup(session_a, handle_a, &resource_a);
	CHECK(error == 0);

	/* Checks offline alone, both idle and busy. */
	test_device.online = 0U;
	vm_create_calls = 0U;
	waitq_sleep_calls = 0U;
	err_offline_idle = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	CHECK(err_offline_idle == ENODEV);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	session_a->busy = 1U;
	session_a->busy_owner = other_thread;
	err_offline_busy = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	session_a->busy = 0U;
	session_a->busy_owner = NULL;
	CHECK(err_offline_busy == ENODEV);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	/* Checks offline combined with device and session errors; ENODEV must take precedence. */
	test_device.error = EIO;
	session_a->error = ECANCELED;
	err_offline_err_idle = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	CHECK(err_offline_err_idle == ENODEV);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	session_a->busy = 1U;
	session_a->busy_owner = other_thread;
	err_offline_err_busy = gpu_mmap(file_a, (off_t)offset_a, (size_t)bytes_a, KERN_PROT_READ, &mapping);
	session_a->busy = 0U;
	session_a->busy_owner = NULL;
	CHECK(err_offline_err_busy == ENODEV);
	CHECK(mapping == NULL);
	CHECK(vm_create_calls == 0U);
	CHECK(waitq_sleep_calls == 0U);
	count = atomic_raw_load_acquire(&resource_a->mapping_count);
	CHECK(count == 0U);

	/* Restores device state, closes the open and prints observed errnos. */
	test_device.online = 1U;
	test_device.error = 0;
	close_test_file(file_a);
	CHECK(live_allocations == 0U);
	printf("lost-device errnos: report=%d(%d) recovery=%d device=%d(%d) session=%d(%d) other_open=%d offline=%d(%d) offline+err=%d(%d)\n",
	       err_report_idle,
	       err_report_busy,
	       err_recovery,
	       err_dev_idle,
	       err_dev_busy,
	       err_sess_idle,
	       err_sess_busy,
	       err_other_open,
	       err_offline_idle,
	       err_offline_busy,
	       err_offline_err_idle,
	       err_offline_err_busy);
}

/* Item 6: three mappings hold destruction off until all three are released. */
static void
test_mapping_count_lifecycle(void)
{
	struct file *file;
	struct gpu_session *session;
	struct gpu_resource *resource;
	struct vm_device_mapping *mappings[3];
	uint64_t handle;
	uint64_t token_offset;
	uint64_t token_bytes;
	unsigned index;
	unsigned count;
	int error;

	/* Opens a session and publishes one mapped resource. */
	reset_test_state();
	file = open_test_file(O_RDWR, &session);
	error = create_resource(session, 2U * KERN_PAGE_SIZE, 0U, &handle);
	CHECK(error == 0);
	error = map_resource(session, handle, &token_offset, &token_bytes);
	CHECK(error == 0);
	error = gpu_resource_lookup(session, handle, &resource);
	CHECK(error == 0);

	/* Acquires three independent mappings of the same resource. */
	for (index = 0U; index < 3U; index++) {
		mappings[index] = NULL;
		error = gpu_mmap(
			file,
			(off_t)token_offset,
			(size_t)token_bytes,
			KERN_PROT_READ | KERN_PROT_WRITE,
			&mappings[index]);
		CHECK(error == 0);
		CHECK(mappings[index] != NULL);
		count = atomic_raw_load_acquire(&resource->mapping_count);
		CHECK(count == index + 1U);
	}

	/* Destruction stays refused while any of the three mappings remains live. */
	resource_destroy_calls = 0U;
	error = destroy_resource(session, handle);
	CHECK(error == EBUSY);
	CHECK(resource_destroy_calls == 0U);

	/* Releases two mappings; destruction remains refused while one is still held. */
	release_vm_mapping(mappings[0]);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 2U);
	error = destroy_resource(session, handle);
	CHECK(error == EBUSY);
	CHECK(resource_destroy_calls == 0U);

	release_vm_mapping(mappings[1]);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 1U);
	error = destroy_resource(session, handle);
	CHECK(error == EBUSY);
	CHECK(resource_destroy_calls == 0U);

	/* Releases the last mapping; destruction now succeeds once. */
	release_vm_mapping(mappings[2]);
	count = atomic_raw_load_acquire(&resource->mapping_count);
	CHECK(count == 0U);
	error = destroy_resource(session, handle);
	CHECK(error == 0);
	CHECK(resource_destroy_calls == 1U);

	/* Closes the open and checks that no allocations remain. */
	close_test_file(file);
	CHECK(live_allocations == 0U);
}
