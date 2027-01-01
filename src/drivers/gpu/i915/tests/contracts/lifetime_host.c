/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host's stand-ins of the lifetime contract test (see lifetime_host.h).
 *
 * The test runs the request worker on one thread and the session operations
 * on others, so the locks and wait queues here are real ones: every
 * spinlock is one host mutex, held by depth, and a sleep gives it up.
 *
 * The page pool never hands an address out twice and poisons what is given
 * back, so that a later access to it can be told.
 *
 * The engine takes one request at a time.  When a request starts it walks
 * the page tables of the request's address space, the real entries the
 * driver wrote, and remembers what the watched addresses lead to, as a
 * translation cache would.  It ends a request only when the test allows it,
 * and writes to the remembered pages then.
 */

#include "lifetime_host.h"

#include "../../context.h"
#include "../../device-info.h"
#include "../../engine.h"
#include "../../i915.h"
#include "../../irq.h"
#include "../../memory.h"
#include "../../park.h"
#include "../../perf.h"
#include "../../ppgtt.h"
#include "../../request.h"
#include "../../submit.h"

#include <drivers/generic/dma.h>
#include <drivers/gpu/gpu.h>
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/pmem.h>
#include <kern/waitq.h>

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The pool: its pages, and the physical address of its first one. */
#define POOL_PAGES		32768U
#define POOL_PAGE_BYTES		4096U
#define POOL_BASE		0x100000ULL

/* The state of one page of the pool. */
#define POOL_UNUSED		0U
#define POOL_LIVE		1U
#define POOL_RETURNED		2U

/* What a returned page is filled with. */
#define POOL_POISON		0xdbU

/* How long a test waits for something that should happen, in milliseconds. */
#define HOST_PATIENCE_MS	5000U

/* The time the worker takes a request for hung is passed by moving the clock this far. */
#define HOST_HANG_JUMP_MS	20000U

/* How many requests the engine records what it saw of. */
#define ENGINE_HISTORY		64U

/* How many logical contexts the engine knows the top table of. */
#define ENGINE_CONTEXTS		128U

/* The pool's backing, one state per page, and what happened to a run at its first page. */
static uint8_t *pool;
static uint8_t pool_state[POOL_PAGES];
static unsigned pool_returns[POOL_PAGES];
static unsigned pool_resets_at_return[POOL_PAGES];
static unsigned pool_next;
static uint64_t pool_large;
static unsigned pool_fail_countdown;

/* Whether memory is short, so that an allocation that may wait waits, and the error its wait ends with (0: none). */
static int pool_short;
static int pool_answer;

/* The one lock behind every spinlock, how deeply this thread holds it, and the wake-ups. */
static pthread_mutex_t world_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t world_changed;
static pthread_once_t world_once = PTHREAD_ONCE_INIT;
static __thread unsigned world_depth;

/* The one sleeping mutex (the device's). */
static pthread_mutex_t device_lock = PTHREAD_MUTEX_INITIALIZER;

/* The probe whose thread this is, or NULL. */
static __thread struct lifetime_probe *thread_probe;

/* How far the clock was moved, in milliseconds. */
static uint64_t clock_offset;

/* The process every call is made by, as a test sets it. */
static int current_process = 1;

/* The part of a log line's format that is counted, and how many lines had it; under the world's lock. */
static const char *log_part;
static unsigned log_hits;

struct thread;

struct thread *thread_current(void);
int kern_thread_pid(const struct thread *thread);

/* The engine; everything below is under the world lock. */
static struct {
	/* The request on the engine, or NULL, and the execlists it was loaded into. */
	struct i915_gt_request *running;
	struct i915_execlists *execlists;

	/* How many requests may still end, how many started. */
	unsigned allowed;
	unsigned started;

	/* How many requests had started when the worker last slept for the engine. */
	unsigned awaited;

	/* The watched addresses, what each request saw of them, and the writes that met a returned page. */
	uint64_t watch[LIFETIME_WATCHES];
	uint64_t saw[ENGINE_HISTORY][LIFETIME_WATCHES];
	uint64_t cached[LIFETIME_WATCHES];
	unsigned bad_writes;

	/* The faults a case asks for. */
	int reset_error;
	unsigned fail_submit;
	unsigned fail_status;
	unsigned resets;
} engine;

/* The top table of each logical context's address space. */
static struct {
	const struct i915_gt_context *ce;
	uint64_t top;
} contexts[ENGINE_CONTEXTS];
static unsigned context_count;
static unsigned context_releases;
static unsigned vectors_freed;

/* Set once the serving thread published the node. */
static int published;

/* The ring words the worker writes, which the engine does not read. */
static __thread uint32_t ring_words[64];

static void world_setup(void);
static void world_enter(void);
static void world_leave(void);
static void world_wait(void);
static uint64_t host_now_ms(void);
static void engine_walk(uint64_t top, uint64_t va, uint64_t *physical);
static void engine_write(void);
static void probe_slept(void);
static void *probe_main(void *argument);

/* Prepares the condition variable on the monotonic clock. */
static void
world_setup(void)
{
	pthread_condattr_t attributes;

	pthread_condattr_init(&attributes);
	pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	pthread_cond_init(&world_changed, &attributes);
	pthread_condattr_destroy(&attributes);
}

/* Takes the world lock, by depth. */
static void
world_enter(void)
{
	pthread_once(&world_once, world_setup);
	if (world_depth == 0U)
		pthread_mutex_lock(&world_lock);
	world_depth++;
}

/* Gives it back. */
static void
world_leave(void)
{
	world_depth--;
	if (world_depth == 0U)
		pthread_mutex_unlock(&world_lock);
}

/* Sleeps a few milliseconds, or until something changes; the lock is held once. */
static void
world_wait(void)
{
	struct timespec until;

	clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_nsec += 2000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_nsec -= 1000000000L;
		until.tv_sec++;
	}
	pthread_cond_timedwait(&world_changed, &world_lock, &until);
}

/* The host's monotonic time in milliseconds. */
static uint64_t
host_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * The clock.
 */
uint64_t
clock_ticks(void)
{
	return host_now_ms() + __atomic_load_n(&clock_offset, __ATOMIC_SEQ_CST);
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/*
 * The locks and wait queues.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	world_enter();
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	world_leave();
}

void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
	if (pthread_mutex_trylock(&device_lock) != 0) {
		probe_slept();
		pthread_mutex_lock(&device_lock);
	}
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
	pthread_mutex_unlock(&device_lock);
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	queue->head = NULL;
	queue->tail = NULL;
	queue->sequence = 0U;
	queue->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	uint64_t sequence;

	world_enter();
	sequence = queue->sequence;
	world_leave();
	return sequence;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)condition_lock;
	(void)flags;

	/* The caller holds its condition lock and nothing else. */
	if (world_depth != 1U) {
		printf("host: sleep on %s with %u locks held\n", queue->name, world_depth);
		abort();
	}

	probe_slept();
	for (;;) {
		if (queue->sequence != observed)
			return 0;
		if (deadline != 0U && clock_ticks() >= deadline)
			return ETIMEDOUT;
		world_wait();
	}
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	world_enter();
	queue->sequence++;
	pthread_cond_broadcast(&world_changed);
	world_leave();
}

/*
 * The heap and the log.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* Counts from now on the log lines whose format has a part. */
void
lifetime_log_watch(
	const char *part)
{
	world_enter();
	log_part = part;
	log_hits = 0U;
	world_leave();
}

/* How many lines had it. */
unsigned
lifetime_log_hits(void)
{
	unsigned hits;

	world_enter();
	hits = log_hits;
	world_leave();
	return hits;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	world_enter();
	if (log_part != NULL && strstr(format, log_part) != NULL)
		log_hits++;
	printf("kern: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	world_leave();
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list arguments;

	/* The class does not matter to the host. */
	(void)log_class;

	world_enter();
	printf("kern: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	world_leave();
}

unsigned
kern_cpu_current(void)
{
	return 0U;
}

void
kern_io_write_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void
kern_io_read_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

/*
 * The page pool.
 */
void
lifetime_pool_reset(void)
{
	world_enter();
	if (pool == NULL) {
		pool = calloc(POOL_PAGES, POOL_PAGE_BYTES);
		if (pool == NULL)
			abort();
	}

	/* Addresses are never handed out twice; only the faults are cleared. */
	pool_fail_countdown = 0U;
	pool_large = 0U;
	pool_short = 0;
	pool_answer = 0;
	world_leave();
}

int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	unsigned pages;
	unsigned index;
	uint64_t address;

	(void)alignment;
	(void)max_address;
	(void)boundary;

	world_enter();

	/* A case may refuse the nth single-page allocation from now. */
	if (size == POOL_PAGE_BYTES && pool_fail_countdown != 0U) {
		pool_fail_countdown--;
		if (pool_fail_countdown == 0U) {
			world_leave();
			return ENOMEM;
		}
	}

	pages = (unsigned)((size + POOL_PAGE_BYTES - 1U) / POOL_PAGE_BYTES);
	if (pool_next + pages > POOL_PAGES) {
		printf("host: page pool exhausted\n");
		abort();
	}

	address = POOL_BASE + (uint64_t)pool_next * POOL_PAGE_BYTES;
	for (index = 0U; index < pages; index++)
		pool_state[pool_next + index] = POOL_LIVE;
	pool_next += pages;

	run->paddr = (kern_physaddr_t)address;
	run->size = size;
	if (pages > 1U)
		pool_large = address;

	world_leave();
	return 0;
}

/*
 * The allocation that may wait: it sleeps while memory is short, until the
 * test makes memory come or has the wait end with an error.  A caller that
 * gives no time is told at once.
 */
int
kern_pmem_alloc_limited_wait(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	uint32_t wait_ms,
	struct kern_pmem *run)
{
	int answer;
	int error;

	world_enter();

	if (pool_short != 0 && wait_ms == 0U) {
		world_leave();
		return ENOMEM;
	}

	if (pool_short != 0)
		probe_slept();
	while (pool_short != 0 && pool_answer == 0)
		world_wait();
	answer = pool_answer;

	world_leave();
	if (answer != 0)
		return answer;

	error = kern_pmem_alloc_limited(size, alignment, max_address, boundary, run);
	return error;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	unsigned first;
	unsigned pages;
	unsigned index;

	world_enter();
	first = (unsigned)(((uint64_t)run->paddr - POOL_BASE) / POOL_PAGE_BYTES);
	pages = (unsigned)((run->size + POOL_PAGE_BYTES - 1U) / POOL_PAGE_BYTES);
	for (index = 0U; index < pages; index++) {
		if (pool_state[first + index] != POOL_LIVE) {
			printf("host: page 0x%llx given back twice\n", (unsigned long long)run->paddr);
			abort();
		}
		pool_state[first + index] = POOL_RETURNED;
		memset(pool + (size_t)(first + index) * POOL_PAGE_BYTES, POOL_POISON, POOL_PAGE_BYTES);
	}
	pool_returns[first]++;
	pool_resets_at_return[first] = engine.resets;
	world_leave();
	return 0;
}

void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	if ((uint64_t)address < POOL_BASE || (uint64_t)address >= POOL_BASE + (uint64_t)POOL_PAGES * POOL_PAGE_BYTES)
		return NULL;
	return pool + ((uint64_t)address - POOL_BASE);
}

/* The index of a pool page's first byte. */
static unsigned
pool_index(
	uint64_t address)
{
	return (unsigned)((address - POOL_BASE) / POOL_PAGE_BYTES);
}

int
lifetime_page_live(
	uint64_t address)
{
	int live;

	world_enter();
	live = pool_state[pool_index(address)] == POOL_LIVE;
	world_leave();
	return live;
}

unsigned
lifetime_page_returns(
	uint64_t address)
{
	unsigned returns;

	world_enter();
	returns = pool_returns[pool_index(address)];
	world_leave();
	return returns;
}

unsigned
lifetime_page_resets_before_return(
	uint64_t address)
{
	unsigned resets;

	world_enter();
	resets = pool_resets_at_return[pool_index(address)];
	world_leave();
	return resets;
}

unsigned
lifetime_pages_live(void)
{
	unsigned index;
	unsigned live;

	world_enter();
	live = 0U;
	for (index = 0U; index < pool_next; index++) {
		if (pool_state[index] == POOL_LIVE)
			live++;
	}
	world_leave();
	return live;
}

uint64_t
lifetime_last_large_run(void)
{
	uint64_t address;

	world_enter();
	address = pool_large;
	world_leave();
	return address;
}

void
lifetime_fail_table_page(
	unsigned nth)
{
	world_enter();
	pool_fail_countdown = nth;
	world_leave();
}

/* Makes memory short, or makes it come. */
void
lifetime_memory_short(
	int short_of_memory)
{
	world_enter();
	pool_short = short_of_memory;
	pool_answer = 0;
	pthread_cond_broadcast(&world_changed);
	world_leave();
}

/* Ends the waits for memory with an error. */
void
lifetime_memory_answer(
	int error)
{
	world_enter();
	pool_answer = error;
	pthread_cond_broadcast(&world_changed);
	world_leave();
}

/*
 * The engine.
 */
void
lifetime_engine_reset_state(void)
{
	world_enter();
	memset(&engine, 0, sizeof(engine));
	context_count = 0U;
	context_releases = 0U;
	vectors_freed = 0U;
	published = 0;
	world_leave();
}

void
lifetime_engine_watch(
	unsigned slot,
	uint64_t va)
{
	world_enter();
	engine.watch[slot] = va;
	world_leave();
}

void
lifetime_engine_allow(
	unsigned count)
{
	world_enter();
	engine.allowed += count;
	pthread_cond_broadcast(&world_changed);
	world_leave();
}

int
lifetime_engine_wait_started(
	unsigned count)
{
	uint64_t deadline;
	int reached;

	deadline = host_now_ms() + HOST_PATIENCE_MS;
	world_enter();
	while (engine.started < count && host_now_ms() < deadline)
		world_wait();
	reached = engine.started >= count;
	world_leave();
	return reached;
}

/* Waits until the worker sleeps for the end of a request, which it has then begun to time. */
int
lifetime_engine_wait_awaited(
	unsigned count)
{
	uint64_t deadline;
	int reached;

	deadline = host_now_ms() + HOST_PATIENCE_MS;
	world_enter();
	while (engine.awaited < count && host_now_ms() < deadline)
		world_wait();
	reached = engine.awaited >= count;
	world_leave();
	return reached;
}

uint64_t
lifetime_engine_saw(
	unsigned request,
	unsigned slot)
{
	uint64_t physical;

	world_enter();
	physical = engine.saw[request][slot];
	world_leave();
	return physical;
}

unsigned
lifetime_engine_bad_writes(void)
{
	unsigned writes;

	world_enter();
	writes = engine.bad_writes;
	world_leave();
	return writes;
}

void
lifetime_engine_write_late(void)
{
	world_enter();
	engine_write();
	world_leave();
}

void
lifetime_engine_hang(void)
{
	lifetime_clock_advance(HOST_HANG_JUMP_MS);
}

/* Moves the clock forward. */
void
lifetime_clock_advance(
	uint64_t milliseconds)
{
	__atomic_add_fetch(&clock_offset, milliseconds, __ATOMIC_SEQ_CST);
}

/* Makes the calls from now on those of another process. */
void
lifetime_process_set(
	int process)
{
	__atomic_store_n(&current_process, process, __ATOMIC_SEQ_CST);
}

/* The calling thread; no test looks into it. */
struct thread *
thread_current(void)
{
	return NULL;
}

/* The process the tests set last. */
int
kern_thread_pid(
	const struct thread *thread)
{
	(void)thread;
	return __atomic_load_n(&current_process, __ATOMIC_SEQ_CST);
}

void
lifetime_engine_fail_reset(
	int error)
{
	world_enter();
	engine.reset_error = error;
	world_leave();
}

void
lifetime_engine_fail_submit(
	unsigned count)
{
	world_enter();
	engine.fail_submit = count;
	world_leave();
}

void
lifetime_engine_fail_status(
	unsigned count)
{
	world_enter();
	engine.fail_status = count;
	world_leave();
}

unsigned
lifetime_engine_resets(void)
{
	unsigned resets;

	world_enter();
	resets = engine.resets;
	world_leave();
	return resets;
}

/* Follows the four levels of an address space's tables to the page an address leads to. */
static void
engine_walk(
	uint64_t top,
	uint64_t va,
	uint64_t *physical)
{
	const uint64_t *table;
	uint64_t entry;
	unsigned level;

	entry = top;
	for (level = I915_PPGTT_LEVELS; level > 0U; level--) {
		table = kern_pmem_to_kernel((kern_physaddr_t)(entry & I915_PPGTT_ADDRESS_MASK));
		if (table == NULL) {
			*physical = 0U;
			return;
		}
		entry = table[(va >> (12U + 9U * (level - 1U))) & 511U];
	}
	*physical = entry & I915_PPGTT_ADDRESS_MASK;
}

/* Writes to every page the running request remembers; a returned one counts. */
static void
engine_write(void)
{
	unsigned slot;
	uint64_t physical;
	uint32_t *word;

	for (slot = 0U; slot < LIFETIME_WATCHES; slot++) {
		physical = engine.cached[slot];
		if (physical == 0U)
			continue;
		if (pool_state[pool_index(physical)] != POOL_LIVE) {
			engine.bad_writes++;
			continue;
		}
		word = kern_pmem_to_kernel((kern_physaddr_t)physical);
		word[0] = 0x600dU;
	}
}

int
drv_i915_execlists_submit(
	struct i915_gt_engine *ge,
	struct i915_execlists *el,
	struct i915_mmio *mmio,
	struct i915_gt_request *rq)
{
	uint64_t top;
	unsigned index;
	unsigned slot;

	(void)ge;
	(void)mmio;

	world_enter();
	if (engine.fail_submit != 0U) {
		engine.fail_submit--;
		world_leave();
		return EBUSY;
	}

	top = 0U;
	for (index = 0U; index < context_count; index++) {
		if (contexts[index].ce == rq->ce)
			top = contexts[index].top;
	}

	/* What the request's addresses lead to as it starts. */
	for (slot = 0U; slot < LIFETIME_WATCHES; slot++) {
		engine.cached[slot] = 0U;
		if (engine.watch[slot] != 0U)
			engine_walk(top, engine.watch[slot], &engine.cached[slot]);
		if (engine.started < ENGINE_HISTORY)
			engine.saw[engine.started][slot] = engine.cached[slot];
	}

	engine.running = rq;
	engine.execlists = el;
	el->pending[0] = rq;
	el->have_active = 1;
	engine.started++;
	pthread_cond_broadcast(&world_changed);
	world_leave();
	return 0;
}

struct i915_gt_request *
drv_i915_execlists_drain_csb(
	struct i915_gt_engine *ge,
	struct i915_execlists *el,
	struct i915_mmio *mmio)
{
	(void)ge;
	(void)mmio;

	world_enter();
	if (engine.running != NULL && engine.fail_status != 0U) {
		engine.fail_status--;
		el->csb_errors = 1U;
	} else if (engine.running != NULL && engine.allowed != 0U) {
		engine.allowed--;
		engine_write();
		*engine.running->hwsp_cpu = engine.running->seqno;
		engine.running = NULL;
		el->pending[0] = NULL;
		el->have_active = 0;
	}
	world_leave();
	return NULL;
}

int
drv_i915_engine_reset(
	struct i915_gt_engines *engines,
	struct i915_gt_init *init,
	const struct i915_gt_info *info,
	unsigned index,
	struct i915_mmio *mmio,
	struct spinlock *uncore_lock)
{
	int error;

	(void)init;
	(void)info;
	(void)mmio;
	(void)uncore_lock;

	world_enter();
	engine.resets++;
	error = engine.reset_error;
	if (error == 0) {
		/* The engine drops what it held. */
		engine.running = NULL;
		engines->el[index].pending[0] = NULL;
		engines->el[index].have_active = 0;
		engines->el[index].csb_errors = 0U;
	}
	world_leave();
	return error;
}

void
drv_i915_engine_dump(
	struct i915_gt_engine *ge,
	struct i915_execlists *el,
	struct i915_mmio *mmio,
	const char *label)
{
	(void)ge;
	(void)el;
	(void)mmio;
	(void)label;
}

uint64_t
drv_i915_irq_engine_sequence(
	struct i915_irq_dev *irq)
{
	(void)irq;
	return 0U;
}

int
drv_i915_irq_engine_wait(
	struct i915_irq_dev *irq,
	uint64_t observed,
	unsigned ticks)
{
	struct timespec pause;

	(void)irq;
	(void)observed;
	(void)ticks;

	/* The request that runs is the newest one. */
	world_enter();
	engine.awaited = engine.started;
	pthread_cond_broadcast(&world_changed);
	world_leave();

	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	nanosleep(&pause, NULL);
	return ETIMEDOUT;
}

/*
 * The logical ring contexts and the requests written into their rings.
 */
int
drv_i915_lrc_alloc(
	struct i915_gt_context *ce,
	struct i915_gt_engine *ge,
	struct i915_gt_ppgtt *vm,
	struct i915_gt_mem *gm,
	uint32_t ring_bytes,
	uint32_t sw_id)
{
	(void)ge;
	(void)gm;

	world_enter();
	if (context_count == ENGINE_CONTEXTS)
		abort();
	contexts[context_count].ce = ce;
	contexts[context_count].top = vm->top_pd_dma;
	context_count++;
	ce->ring.size = ring_bytes;
	ce->sw_id = sw_id;
	world_leave();
	return 0;
}

void
drv_i915_lrc_release(
	struct i915_gt_context *ce,
	struct i915_gt_mem *gm)
{
	unsigned index;

	(void)gm;

	world_enter();
	context_releases++;
	for (index = 0U; index < context_count; index++) {
		if (contexts[index].ce == ce)
			contexts[index].ce = NULL;
	}
	world_leave();
}

void
drv_i915_lrc_build_image(
	struct i915_gt_context *ce)
{
	(void)ce;
}

uint32_t
drv_i915_lrc_set_ring(
	struct i915_gt_context *ce,
	uint32_t head)
{
	(void)ce;
	(void)head;
	return 0U;
}

int
drv_i915_request_open(
	struct i915_gt_request *rq,
	struct i915_gt_context *ce,
	uint32_t seqno,
	uint32_t hwsp_ggtt,
	volatile uint32_t *hwsp_cpu)
{
	rq->ce = ce;
	rq->seqno = seqno;
	rq->hwsp_ggtt = hwsp_ggtt;
	rq->hwsp_cpu = hwsp_cpu;
	return 0;
}

uint32_t *
drv_i915_ring_reserve(
	struct i915_gt_request *rq,
	unsigned dwords)
{
	(void)rq;
	(void)dwords;
	return ring_words;
}

void
drv_i915_ring_commit(
	struct i915_gt_request *rq,
	uint32_t *cs)
{
	(void)rq;
	(void)cs;
}

int
drv_i915_request_close(
	struct i915_gt_request *rq)
{
	rq->added = 1;
	return 0;
}

int
drv_i915_request_completed(
	const struct i915_gt_request *rq)
{
	int completed;

	world_enter();
	completed = *rq->hwsp_cpu == rq->seqno;
	world_leave();
	return completed;
}

unsigned
lifetime_context_releases(void)
{
	unsigned releases;

	world_enter();
	releases = context_releases;
	world_leave();
	return releases;
}

unsigned
lifetime_vectors_freed(void)
{
	unsigned freed;

	world_enter();
	freed = vectors_freed;
	world_leave();
	return freed;
}

/*
 * The backing of the GT objects (the contexts' timeline pages).
 */
struct drv_dma_vector {
	void *address;
};

int
drv_dma_vector_create(
	struct drv_dma_device *device,
	size_t bytes,
	struct drv_dma_vector **result)
{
	struct drv_dma_vector *vector;

	(void)device;

	vector = calloc(1U, sizeof(*vector));
	if (vector == NULL)
		return ENOMEM;
	vector->address = calloc(1U, bytes);
	if (vector->address == NULL) {
		free(vector);
		return ENOMEM;
	}
	*result = vector;
	return 0;
}

void *
drv_dma_vector_address(
	const struct drv_dma_vector *vector)
{
	return vector->address;
}

int
drv_dma_vector_free(
	struct drv_dma_vector *vector)
{
	world_enter();
	vectors_freed++;
	world_leave();
	free(vector->address);
	free(vector);
	return 0;
}

int
drv_i915_gt_ggtt_bind(
	struct i915_gt_mem *gm,
	struct i915_gt_object *object)
{
	(void)gm;
	(void)object;
	return 0;
}

/*
 * The parts of the driver the worker passes by.
 */
int
drv_i915_publish(
	struct i915_device *device)
{
	(void)device;

	world_enter();
	published = 1;
	pthread_cond_broadcast(&world_changed);
	world_leave();
	return 0;
}

int
drv_i915_unpublish(
	struct i915_device *device)
{
	(void)device;
	return 0;
}

int
lifetime_wait_published(void)
{
	uint64_t deadline;
	int seen;

	deadline = host_now_ms() + HOST_PATIENCE_MS;
	world_enter();
	while (published == 0 && host_now_ms() < deadline)
		world_wait();
	seen = published;
	world_leave();
	return seen;
}

int
drv_i915_display_backlight_register(
	struct i915_device *device)
{
	(void)device;
	return 0;
}

void
drv_i915_display_backlight_unregister(
	struct i915_device *device)
{
	(void)device;
}

void
drv_i915_display_session_close(
	struct i915_device *device,
	void *session)
{
	(void)device;
	(void)session;
}

unsigned
drv_i915_present_count(
	struct i915_device *device)
{
	(void)device;
	return 0U;
}

int
drv_i915_device_worker_awake(
	struct i915_device *device)
{
	(void)device;
	return 0;
}

void
drv_i915_device_worker_wake(
	struct i915_device *device)
{
	(void)device;
}

void
drv_i915_device_worker_rest(
	struct i915_device *device)
{
	(void)device;
}

void
drv_i915_park_init(
	struct i915_park *park)
{
	memset(park, 0, sizeof(*park));
}

enum i915_park_action
drv_i915_park_action(
	const struct i915_park *park,
	int in_display,
	int stop)
{
	(void)park;
	(void)in_display;
	(void)stop;
	return I915_PARK_SERVE;
}

uint64_t
drv_i915_perf_now(void)
{
	return clock_ticks() * 1000000U;
}

void
drv_i915_perf_add(
	struct i915_perf *perf,
	enum i915_perf_stage stage,
	uint64_t start)
{
	(void)perf;
	(void)stage;
	(void)start;
}

void
drv_i915_rps_busy_begin(
	struct i915_rps *rps)
{
	(void)rps;
}

void
drv_i915_rps_busy_end(
	struct i915_rps *rps)
{
	(void)rps;
}

void
drv_i915_rps_boost_begin(
	struct i915_rps *rps)
{
	(void)rps;
}

void
drv_i915_rps_boost_end(
	struct i915_rps *rps)
{
	(void)rps;
}

/*
 * The probes.
 */
static void
probe_slept(void)
{
	if (thread_probe == NULL)
		return;
	world_enter();
	thread_probe->sleeps++;
	pthread_cond_broadcast(&world_changed);
	world_leave();
}

static void *
probe_main(
	void *argument)
{
	struct lifetime_probe *probe;

	probe = argument;
	thread_probe = probe;
	probe->run(probe->argument);
	world_enter();
	probe->returned = 1;
	pthread_cond_broadcast(&world_changed);
	world_leave();
	return NULL;
}

void
lifetime_probe_start(
	struct lifetime_probe *probe,
	void (*run)(void *),
	void *argument)
{
	memset(probe, 0, sizeof(*probe));
	probe->run = run;
	probe->argument = argument;
	if (pthread_create(&probe->thread, NULL, probe_main, probe) != 0)
		abort();
}

/* Waits until the call went to sleep or returned. */
int
lifetime_probe_settle(
	struct lifetime_probe *probe)
{
	uint64_t deadline;
	int settled;

	deadline = host_now_ms() + HOST_PATIENCE_MS;
	world_enter();
	while (probe->returned == 0 && probe->sleeps == 0U && host_now_ms() < deadline)
		world_wait();
	settled = probe->returned != 0 || probe->sleeps != 0U;
	world_leave();
	return settled;
}

int
lifetime_probe_returned(
	struct lifetime_probe *probe)
{
	int returned;

	world_enter();
	returned = probe->returned;
	world_leave();
	return returned;
}

unsigned
lifetime_probe_sleeps(
	struct lifetime_probe *probe)
{
	unsigned sleeps;

	world_enter();
	sleeps = probe->sleeps;
	world_leave();
	return sleeps;
}

void
lifetime_probe_join(
	struct lifetime_probe *probe)
{
	pthread_join(probe->thread, NULL);
}
