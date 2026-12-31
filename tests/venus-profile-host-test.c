/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Venus driver's profile for a host (the capability
 * record its renderer reports) and of how a stock host's session is stopped:
 * the paired renderer's strict, quiescing and host-scanout profiles against
 * a stock one, what a job reservation and a capacity query answer for each,
 * and the fences and the private packet the stop sends.  It runs the driver's
 * transport and backend against a fake PCI device and a fake split queue.
 *
 * cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -ffunction-sections -Wl,--gc-sections \
 *    -Iinclude -idirafter libc/include tests/venus-profile-host-test.c -o <out> && <out>
 */

#include <stdint.h>
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t transport_kernel_sigset_t
#include "../src/drivers/gpu/venus/transport.c"
#include "../src/drivers/gpu/venus/venus.c"
#undef sigset_t

/* Holds one deterministic PCI configuration image during each scenario. */
static uint8_t fixture_configuration[256];

/* Holds the complete modern register BAR which capability windows borrow. */
static uint8_t fixture_registers[16384];

/* Represents host visibility as a whole separately mapped BAR. */
static uint8_t fixture_aperture[8192];

/* Selects an oversized BAR to verify rejection before platform mapping. */
static unsigned fixture_oversized_aperture;

/* Records claims so initialization failures must unwind acquired BAR owners. */
static unsigned fixture_claims[6];

/* Counts complete BAR mappings, independently of their borrowed slices. */
static unsigned fixture_maps;

/* Counts live queue allocations until acknowledged reset permits freeing. */
static unsigned fixture_dma;

/* Selects the sole transport whose descriptors are visible to the peer. */
static struct venus_transport *fixture_transport;

/* Drops completions to make the bounded deadline path observable. */
static unsigned fixture_drop;

/* Corrupts one returned descriptor identity to test completion validation. */
static unsigned fixture_bad_descriptor;

/* Refuses reset acknowledgment so cleanup must preserve all DMA allocations. */
static unsigned fixture_reset_busy;

/* Advances synthetic time in finite steps without delaying the host test. */
static uint64_t fixture_clock;

/* Counts clock samples within one configured delayed-completion scenario. */
static uint32_t fixture_clock_calls;

/* Holds time fixed to exercise the pre-tick fallback without a real timer. */
static unsigned fixture_clock_frozen;

/* Models a running clock whose next millisecond needs many short polling loads. */
static unsigned fixture_clock_slow;

/* Publishes the delayed response only after this clock-sample count is reached. */
static uint32_t fixture_delayed_completion;

/* Selects the independently advertised optional EDID feature for negotiation coverage. */
static unsigned fixture_edid;

/* A capability payload is supplied independently from its descriptor's advertised length. */
static uint32_t fixture_capset_bytes;
static uint32_t fixture_vendor_magic;
static uint32_t fixture_vendor_flags;

/* Counts allocations to prove that committing retained jobs cannot allocate new storage. */
static unsigned fixture_calloc_calls;

/* Ends one directly invoked worker after either a control fault or a healthy idle snapshot. */
static unsigned fixture_watchdog_stop;

/* Models only references owned by transport publication and fault snapshots. */
static unsigned fixture_gpu_references;

/* Withdraws publication during the unlocked fault callback to exercise its retained snapshot. */
static unsigned fixture_withdraw_report;

/* Counts real-capacity publication after backend storage retirement. */
static unsigned fixture_capacity_wakes;
static unsigned fixture_capacity_available;
static unsigned fixture_callback_idle_context;

/* One chain the guest published, as the peer sees it when the doorbell rings. */
struct fixture_chain {
	uint32_t type;
	uint32_t bytes;
	uint32_t flags;
	uint8_t ring;
	uint16_t head;
};

/* Every chain published since the last prepare, and how many of them carry the private stop framing. */
static struct fixture_chain fixture_log[64];
static unsigned fixture_logged;
static unsigned fixture_private_seen;
static uint16_t fixture_observed;

/* How many checks ran and failed. */
static unsigned fixture_checks;
static unsigned fixture_failures;

/* Records one check. */
static void
fixture_check(
	const char *name,
	int condition)
{
	fixture_checks++;
	if (!condition) {
		fixture_failures++;
		printf("FAIL: %s\n", name);
	}
}

static void fixture_prepare(struct venus_transport *transport);
static void fixture_capability(unsigned offset, unsigned next, unsigned length, unsigned type, unsigned bar, uint32_t start, uint32_t bytes);
static void fixture_complete(void);
static void fixture_complete_head(uint16_t head);
static void fixture_observe(void);

/* Deterministic scheduler/IRQ collaborators; no host worker thread is emulated. */
struct drv_gpu_completion {
	unsigned calls;
	int error;
};

/* Holds the single installed handler; the deterministic peer has no concurrent host thread. */
static drv_pci_irq_handler_t fixture_irq;
/* Retains the transport cookie until interrupt disestablishment. */
static void *fixture_irq_argument;
/* Represents a running guest caller when the fixture enables scheduler waits. */
static struct thread fixture_thread;
/* Provides an identity for worker creation and join without executing its body. */
static struct thread fixture_worker;
/* Selects scheduler-ready submission instead of the early-boot polling path. */
static unsigned fixture_runtime;
/* Counts terminal device errors reported after queue ownership is released. */
static unsigned fixture_reports;
/* Selects the one PCI delivery mechanism exercised by the current serialized scenario. */
static enum drv_pci_irq_type fixture_irq_type;
/* Counts global readiness wakes and rejects delivery while the transport lock is held. */
static unsigned fixture_poll_wakes;
/* Tracks the next available descriptor chain consumed by the independent peer. */
static uint16_t fixture_peer_available;

/* Allocates the same zeroed ownership records as the kernel collaborator. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	void *allocation;

	/* Leaves allocation failure visible to the production caller. */
	fixture_calloc_calls++;
	allocation = calloc(count, bytes);
	if (allocation == NULL)
		return NULL;

	/* Succeeded: the caller owns one zero-initialized record. */
	return allocation;
}

/* Releases one host allocation owned by the code under test. */
void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* Initializes explicit lock ownership so recursive acquisition becomes a test failure. */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

/* Excludes recursive access in this deterministic single-threaded peer. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	assert(lock->owner_valid == 0U);
	lock->owner_valid = 1U;

	/* Succeeded: synthetic interrupt state needs no restoration bits. */
	return 0U;
}

/* Releases queue ownership before callbacks are allowed to run. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)flags;
	assert(lock->owner_valid == 1U);
	lock->owner_valid = 0U;
}

/* Initializes the ordinary mutex ownership checked by the peer. */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	memset(mutex, 0, sizeof(*mutex));
	(void)rank;
	(void)name;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Detects a blocking submission that retains the controller mutex recursively. */
void
mutex_lock(
	struct mutex *mutex)
{
	assert(mutex->locked == 0U);
	mutex->locked = 1U;
}

/* Ends the controller operation before another simulated request can enter. */
void
mutex_unlock(
	struct mutex *mutex)
{
	assert(mutex->locked == 1U);
	mutex->locked = 0U;
}

/* Starts a wake-generation counter for the production waiter protocol. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	memset(queue, 0, sizeof(*queue));
	queue->name = name;
}

/* Samples the wake generation used to avoid a lost completion. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

/* Publishes a wake generation to every simulated observer. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
}

/* Delivers the registered real interrupt handler while the waiter has released its lock. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	int handled;

	/* Healthy managed jobs have no backend deadline; only ordinary transport failure is local. */
	if (fixture_watchdog_stop != 0U) {
		if (fixture_watchdog_stop == 1U)
			assert(fixture_transport->failed != 0U);
		else
			assert(fixture_transport->failed == 0U && deadline == 0U);
		fixture_transport->stopping = 1U;
		return 0;
	}

	/* Delivery occurs only after the caller releases queue ownership. */
	(void)queue;
	(void)observed;
	(void)deadline;
	(void)flags;
	spin_unlock_irqrestore(lock, 0U);
	assert(fixture_irq != NULL);

	/* The real handler retires the peer-completed descriptor chain. */
	handled = fixture_irq(fixture_irq_argument);
	assert(handled == 1);

	/* Return with the same lock ownership required by the wait queue API. */
	(void)spin_lock_irqsave(lock);

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Selects the production runtime or early-boot waiting branch. */
struct thread *
thread_current(
	void)
{
	if (fixture_runtime != 0U)
		return &fixture_thread;

	/* No running thread means that early-boot completion must poll. */
	return NULL;
}

/* Checks watchdog creation arguments without executing an emulated worker. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	assert(entry == venus_worker);
	assert(argument == fixture_transport);
	(void)priority;
	*result = &fixture_worker;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Checks that only the worker created for this transport is started. */
void
thread_start(
	struct thread *thread)
{
	assert(thread == &fixture_worker);
}

/* Checks the identity retired by transport shutdown. */
int
thread_wait(
	struct thread *thread,
	int *status)
{
	assert(thread == &fixture_worker);
	(void)status;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Refuses execution of the watchdog body in this collaborator-only fixture. */
void
thread_exit(
	int status)
{
	(void)status;
	abort();
}

/* Supplies the selected synthetic interrupt through the existing PCI contract. */
int
drv_pci_device_allocate_irqs(
	struct drv_pci_device *device,
	unsigned flags,
	unsigned minimum,
	unsigned maximum,
	struct drv_pci_irq *irq,
	unsigned *count)
{
	(void)device;
	assert(flags == (DRV_PCI_IRQ_ALLOW_MSIX | DRV_PCI_IRQ_ALLOW_INTX));
	assert(minimum == 1U && maximum == 1U);
	memset(irq, 0, sizeof(*irq));
	irq->type = fixture_irq_type;
	irq->vector = 41U;
	*count = 1U;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Retains the real transport interrupt callback for deterministic delivery. */
int
drv_pci_device_establish_irq(
	struct drv_pci_device *device,
	const struct drv_pci_irq *irq,
	drv_pci_irq_handler_t handler,
	void *argument,
	const char *name,
	void **cookie)
{
	(void)device;
	(void)name;
	assert(irq->vector == 41U);
	assert(fixture_irq == NULL);
	fixture_irq = handler;
	fixture_irq_argument = argument;
	*cookie = argument;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Removes the callback before interrupt storage can be freed. */
int
drv_pci_device_disestablish_irq_checked(
	struct drv_pci_device *device,
	void *cookie)
{
	(void)device;
	assert(cookie == fixture_irq_argument);
	fixture_irq = NULL;
	fixture_irq_argument = NULL;

	/* Succeeded: the collaborator accepted the production operation. */
	return 0;
}

/* Checks that teardown cannot free a still-established interrupt. */
void
drv_pci_device_free_irqs(
	struct drv_pci_device *device,
	struct drv_pci_irq *irq,
	unsigned count)
{
	(void)device;
	(void)irq;
	assert(count == 1U);
	assert(fixture_irq == NULL);
}

/* Checks exactly-once completion and verifies that callbacks run outside the queue lock. */
void
drv_gpu_complete(
	struct drv_gpu_completion *completion,
	int error)
{
	assert(fixture_transport->queue_lock.owner_valid == 0U);
	assert(completion->calls == 0U);
	completion->calls++;
	completion->error = error;

	/* Native completion alone does not end the callback storage lifetime. */
	if (fixture_callback_idle_context != 0U)
		assert(drv_venus_transport_idle(fixture_transport, fixture_callback_idle_context) == EAGAIN);
}

/* Observes actual storage retirement without inheriting backend locks. */
void
drv_gpu_capacity_changed(
	struct drv_gpu_device *device)
{
	int error;

	assert(device == (struct drv_gpu_device *)&fixture_gpu_references);
	assert(fixture_gpu_references != 0U);
	assert(fixture_transport->queue_lock.owner_valid == 0U);
	fixture_capacity_wakes++;
	error = drv_venus_transport_capacity(fixture_transport, 3U, &fixture_capacity_available);
	assert(error == 0 || error == ENODEV || error == ENOTSUP);
}

/* Counts terminal failures exposed to the common GPU subsystem. */
void
drv_gpu_report_error(
	struct drv_gpu_device *device,
	int error)
{
	assert(device == (struct drv_gpu_device *)&fixture_gpu_references);
	assert(fixture_gpu_references != 0U);
	assert(fixture_transport->queue_lock.owner_valid == 0U);
	assert(error != 0);
	fixture_reports++;

	/* The callback may withdraw publication only because failure retained its own live snapshot. */
	if (fixture_withdraw_report != 0U) {
		fixture_withdraw_report = 0U;
		drv_venus_transport_set_gpu(fixture_transport, NULL);
		assert(fixture_gpu_references == 1U);
	}
}

/*
 * Observes readiness publication after the transport releases interrupt ownership.
 */
void
poll_notify(
	void)
{
	/* A real poll observer may re-enter the driver and must not inherit its lock. */
	assert(fixture_transport->queue_lock.owner_valid == 0U);
	fixture_poll_wakes++;

	/* Succeeded: the current notification is visible to the fixture observer. */
	return;
}

/* Retains one explicit publication or independent fault-snapshot reference. */
void
drv_gpu_retain(
	struct drv_gpu_device *device)
{
	assert(device == (struct drv_gpu_device *)&fixture_gpu_references);
	fixture_gpu_references++;
}

/* Releases only a reference previously acquired by the production transport. */
void
drv_gpu_release(
	struct drv_gpu_device *device)
{
	assert(device == (struct drv_gpu_device *)&fixture_gpu_references);
	assert(fixture_gpu_references != 0U);
	fixture_gpu_references--;
}

/*
 * Reads a bounded byte from the synthetic conventional PCI configuration.
 */
int
drv_pci_device_config_read8(
	struct drv_pci_device *device,
	unsigned offset,
	uint8_t *byte)
{
	/* Every parser read must remain within the advertised configuration space. */
	(void)device;
	assert(offset < sizeof(fixture_configuration));
	*byte = fixture_configuration[offset];

	/* Succeeded: the transport receives one device-controlled configuration byte. */
	return 0;
}

/*
 * Reads a bounded word from the synthetic conventional PCI configuration.
 */
int
drv_pci_device_config_read32(
	struct drv_pci_device *device,
	unsigned offset,
	uint32_t *word)
{
	/* This peer exposes only conventional configuration with aligned word reads. */
	(void)device;
	assert(offset <= sizeof(fixture_configuration) - 4U);
	assert((offset & 3U) == 0U);
	*word = drv_venus_load32(fixture_configuration + offset);

	/* Succeeded: the parser receives the complete little-endian field. */
	return 0;
}

/*
 * Supplies the synthetic PCI parent's coherent DMA provider identity.
 */
struct drv_dma_device *
drv_pci_device_dma(
	struct drv_pci_device *device)
{
	/* No physical address translation is needed by this synchronous host peer. */
	(void)device;

	/* Succeeded: the nonnull provider identity permits queue allocation. */
	return (struct drv_dma_device *)&fixture_dma;
}

/*
 * Saves the PCI command ownership token before transport acquisition.
 */
int
drv_pci_device_save_enable_state(
	struct drv_pci_device *device,
	struct drv_pci_enable_state *state)
{
	/* The fixture token is consumed once by successful final cleanup. */
	(void)device;
	assert(state->private_data[0] == 0U);
	state->private_data[0] = 1U;

	/* Succeeded: the transport owns a restorable command state. */
	return 0;
}

/*
 * Restores the synthetic command state after device ownership has ended.
 */
int
drv_pci_device_restore_enable_state(
	struct drv_pci_device *device,
	struct drv_pci_enable_state *state)
{
	/* Each saved lease must be consumed exactly once. */
	(void)device;
	assert(state->private_data[0] == 1U);
	state->private_data[0] = 0U;

	/* Succeeded: no command-register lease remains owned. */
	return 0;
}

/*
 * Permits decoding of the fixture's mapped modern registers.
 */
int
drv_pci_device_enable_memory(
	struct drv_pci_device *device)
{
	/* Memory decoding has no asynchronous side effect in this peer. */
	(void)device;

	/* Succeeded: capability register mappings may be acquired. */
	return 0;
}

/*
 * Accepts ordered bus-master changes around coherent queue ownership.
 */
int
drv_pci_device_set_bus_master(
	struct drv_pci_device *device,
	bool enabled)
{
	/* Queue allocation and lifetime counters assert the meaningful ownership. */
	(void)device;
	(void)enabled;

	/* Succeeded: the synthetic PCI permission transition was accepted. */
	return 0;
}

/*
 * Supplies a register BAR and a distinct host-visible aperture descriptor.
 */
int
drv_pci_device_bar(
	const struct drv_pci_device *device,
	unsigned index,
	struct drv_pci_bar *bar)
{
	/* Only capability-declared BARs exist in this fixture. */
	(void)device;
	if (index != 2U && index != 4U)
		return EINVAL;

	/* Initializes complete BAR identity before selecting its bounded size. */
	memset(bar, 0, sizeof(*bar));
	bar->index = index;
	bar->type = DRV_PCI_BAR_MEMORY32;
	bar->bus_address = 0xf0800000U;
	bar->size = sizeof(fixture_registers);

	/* Host visibility remains separate from the small register mapping. */
	if (index == 4U) {
		bar->bus_address = 0xf0900000U;
		bar->size = sizeof(fixture_aperture);

		/* A 512MiB BAR exceeds the current 256MiB driver limit before any platform mapping. */
		if (fixture_oversized_aperture != 0U)
			bar->size = 512U * 1024U * 1024U;
	}

	/* Succeeded: the parser can validate the entire capability extent. */
	return 0;
}

/*
 * Claims one synthetic BAR without allowing duplicate ownership.
 */
int
drv_pci_device_claim_bar(
	struct drv_pci_device *device,
	unsigned index)
{
	/* Multiple capabilities must share one claim for their containing BAR. */
	(void)device;
	assert(index < 6U);
	assert(fixture_claims[index] == 0U);
	fixture_claims[index] = 1U;

	/* Succeeded: the transport retains the selected BAR. */
	return 0;
}

/*
 * Returns one synthetic BAR claim during final transport cleanup.
 */
void
drv_pci_device_release_bar(
	struct drv_pci_device *device,
	unsigned index)
{
	/* Every release must correspond to an earlier successful claim. */
	(void)device;
	assert(index < 6U);
	assert(fixture_claims[index] == 1U);
	fixture_claims[index] = 0U;

	/* Succeeded: another driver could now claim the synthetic BAR. */
	return;
}

/*
 * Maps the complete modern register BAR exactly once.
 */
int
drv_pci_device_map_bar(
	struct drv_pci_device *device,
	unsigned index,
	unsigned flags,
	struct drv_pci_mapping *mapping)
{
	/* Subpage capability lengths must never become independent MMIO mappings. */
	(void)device;
	assert(index == 2U || index == 4U);
	assert((flags & DRV_PCI_MAP_WRITE) != 0U);
	mapping->type = DRV_PCI_BAR_MEMORY32;

	/* Register and host-memory BARs each receive one complete mapping owner. */
	if (index == 2U) {
		assert(fixture_maps == 0U);
		mapping->address = fixture_registers;
		mapping->size = sizeof(fixture_registers);
	} else {
		assert(fixture_maps == 1U);
		assert(fixture_oversized_aperture == 0U);
		mapping->address = fixture_aperture;
		mapping->size = sizeof(fixture_aperture);
	}

	/* Counts complete BAR owners independently of their borrowed views. */
	fixture_maps++;

	/* Succeeded: capability and blob views may borrow checked slices. */
	return 0;
}

/*
 * Releases the sole complete BAR mapping after reset and DMA retirement.
 */
void
drv_pci_device_unmap_bar(
	struct drv_pci_device *device,
	struct drv_pci_mapping *mapping)
{
	/* A borrowed slice must never be submitted as an independent mapping owner. */
	(void)device;
	assert(fixture_dma == 0U);

	/* The host aperture retires before the register mapping during normal teardown. */
	if (mapping->address == fixture_aperture) {
		assert(mapping->size == sizeof(fixture_aperture));
		assert(fixture_maps == 2U);
	} else {
		assert(mapping->address == fixture_registers);
		assert(mapping->size == sizeof(fixture_registers));
		assert(fixture_maps == 1U);
	}

	/* Invalidates the complete owner after checking its exact mapping extent. */
	memset(mapping, 0, sizeof(*mapping));
	fixture_maps--;

	/* Succeeded: no capability or blob view can outlive this complete BAR mapping. */
	return;
}

/*
 * Allocates coherent descriptor storage using directly addressable host memory.
 */
int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t bytes,
	size_t alignment,
	struct drv_dma_buffer *buffer)
{
	/* Heap alignment suffices for the naturally aligned queue index fixture. */
	(void)device;
	(void)alignment;
	buffer->address = calloc(1U, bytes);
	if (buffer->address == NULL)
		return ENOMEM;

	/* Counts each descriptor, command and response allocation separately. */
	buffer->device_address = (uintptr_t)buffer->address;
	buffer->size = bytes;
	fixture_dma++;

	/* Succeeded: the transport owns one device-visible allocation. */
	return 0;
}

/*
 * Releases coherent queue storage after the checked reset barrier.
 */
void
drv_dma_free_coherent(
	struct drv_dma_device *device,
	struct drv_dma_buffer *buffer)
{
	/* No storage may be freed while reset acknowledgment is withheld. */
	(void)device;
	assert(fixture_reset_busy == 0U);
	assert(fixture_dma != 0U);
	free(buffer->address);
	memset(buffer, 0, sizeof(*buffer));
	fixture_dma--;

	/* Succeeded: this coherent allocation has fully retired. */
	return;
}

/*
 * Reads one modern byte register from the synthetic BAR.
 */
uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	uint8_t byte;

	/* Reading the Virtio ISR acknowledges this function without clearing device events. */
	byte = *(const volatile uint8_t *)address;
	if (address == fixture_registers + 4096U)
		fixture_registers[4096U] = 0U;

	/* Succeeded: ordinary byte registers retain their existing device state. */
	return byte;
}

/*
 * Reads one modern halfword register from the synthetic BAR.
 */
uint16_t
kern_mmio_read16(
	const volatile void *address)
{
	uint16_t word;

	/* Uses the production little-endian helper for fixture register storage. */
	word = drv_venus_load16(address);

	/* Succeeded: returns the selected queue register. */
	return word;
}

/*
 * Reads feature words according to the modern feature-selector register.
 */
uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	uint32_t selector;
	uint32_t word;

	/* Feature word one advertises VERSION_1; word zero advertises Venus support. */
	if (address == fixture_registers + 4U) {
		selector = drv_venus_load32(fixture_registers);
		if (selector == 0U) {
			/* The optional EDID bit is separate from the mandatory Venus baseline. */
			if (fixture_edid != 0U)
				return 0x1bU;
			return 0x19U;
		}

		/* The higher feature word contains the modern protocol requirement. */
		return 1U;
	}

	/* Other fields read their currently initialized fixture bytes. */
	word = drv_venus_load32(address);

	/* Succeeded: the transport sees the selected modern configuration word. */
	return word;
}

/*
 * Writes device status while supporting a deliberately withheld reset.
 */
void
kern_mmio_write8(
	volatile void *address,
	uint8_t byte)
{
	/* A busy reset leaves DRIVER_OK visible and blocks safe queue retirement. */
	if (address == fixture_registers + 20U &&
	    byte == 0U &&
	    fixture_reset_busy != 0U)
		return;

	/* Updates the synthetic status visible to the next transport poll. */
	*(volatile uint8_t *)address = byte;

	/* Succeeded: the requested status is visible to subsequent register reads. */
	return;
}

/*
 * Writes a queue field or consumes a notification through the split-queue peer.
 */
void
kern_mmio_write16(
	volatile void *address,
	uint16_t word)
{
	/* A queue-zero notification permits the peer to read the published chain. */
	if (address == fixture_registers + 12288U) {
		assert(word == 0U);
		fixture_observe();
		fixture_complete();
		return;
	}

	/* Ordinary queue configuration is retained in its little-endian BAR field. */
	drv_venus_store16((void *)address, word);

	/* Succeeded: the queue register contains the new configuration. */
	return;
}

/*
 * Writes one little-endian modern configuration field.
 */
void
kern_mmio_write32(
	volatile void *address,
	uint32_t word)
{
	/* Retains queue addresses and feature selections in fixture register memory. */
	drv_venus_store32((void *)address, word);

	/* Succeeded: the peer observes the updated register field. */
	return;
}

/*
 * Reports whether the caller is an idle thread: only before the scheduler runs.
 */
int
kern_thread_in_idle(void)
{
	return fixture_runtime == 0U;
}

/*
 * Moves the fake clock to the deadline.
 */
void
kern_thread_sleep_until(
	uint64_t deadline)
{
	if (deadline > fixture_clock)
		fixture_clock = deadline;
}

/*
 * Accepts the DMA width the transport asks for.
 */
int
drv_pci_device_set_dma_bits(
	struct drv_pci_device *device,
	unsigned bits)
{
	(void)device;
	assert(bits == 64U);
	return 0;
}

/* The other parts of the driver and of the GPU core that the transport and the backend reach, which these cases do not run. */
void
drv_gpu_display_changed(
	struct drv_gpu_device *device,
	uint64_t sequence)
{
	(void)device;
	(void)sequence;
}

int
drv_gpu_register(
	const struct drv_gpu_ops *ops,
	void *private_data,
	struct drv_gpu_device **result)
{
	(void)ops;
	(void)private_data;
	(void)result;
	abort();
}

int
drv_gpu_unregister(
	struct drv_gpu_device *device)
{
	(void)device;
	abort();
}

void *
drv_pci_device_driver_data(
	const struct drv_pci_device *device)
{
	(void)device;
	abort();
}

int
drv_pci_device_set_driver_data(
	struct drv_pci_device *device,
	void *data)
{
	(void)device;
	(void)data;
	abort();
}

int
drv_pci_device_set_service(
	struct drv_pci_device *device,
	const struct drv_pci_service_interface *interface,
	void *argument)
{
	(void)device;
	(void)interface;
	(void)argument;
	abort();
}

pid_t
kern_thread_pid(
	const struct thread *thread)
{
	(void)thread;
	return 1;
}

void *
kern_malloc(
	size_t bytes)
{
	return malloc(bytes);
}

const struct drv_gpu_display_ops drv_venus_display_operations;
const struct drv_gpu_scanout_ops drv_venus_scanout_operations;
const struct drv_gpu_share_ops drv_venus_share_operations;

void
drv_venus_share_resource_destroy_locked(
	struct venus_controller *controller,
	struct venus_session *session,
	struct venus_resource *resource)
{
	(void)controller;
	(void)session;
	(void)resource;
	abort();
}

void
drv_venus_display_close_locked(
	struct venus_controller *controller,
	struct venus_session *session)
{
	(void)controller;
	(void)session;
	abort();
}

void
drv_venus_display_finish(
	struct venus_controller *controller)
{
	(void)controller;
	abort();
}

int
drv_venus_display_stop(
	struct venus_controller *controller)
{
	(void)controller;
	abort();
}

void
drv_venus_display_console_changed_locked(
	struct venus_controller *controller)
{
	(void)controller;
	abort();
}

int
drv_venus_display_legacy_available_locked(
	struct venus_controller *controller)
{
	(void)controller;
	abort();
}

void
drv_venus_display_forget_locked(
	struct venus_controller *controller,
	struct venus_session *session)
{
	(void)controller;
	(void)session;
	abort();
}

/*
 * A millisecond is one tick of the fake clock.
 */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/*
 * Reports the fake clock's tick.
 */
uint64_t
clock_ticks(void)
{
	return fixture_clock;
}

/*
 * Supplies monotonic time without making timeout tests wait in real time.
 */
uint64_t
clock_milliseconds(
	void *context)
{
	/* The callback argument carries no peer identity in this serialized fixture. */
	(void)context;

	/* Count samples independently of whether the modeled timer is advancing. */
	fixture_clock_calls++;

	/* Complete delayed host teardown only after the original total-poll cap. */
	if (fixture_delayed_completion != 0U) {
		/* Deliver the response once, after the transport has waited long enough. */
		if (fixture_clock_calls == fixture_delayed_completion) {
			fixture_delayed_completion = 0U;
			fixture_drop = 0U;
			fixture_complete();
		}
	}

	/* Frozen-clock scenarios rely exclusively on the finite fallback bound. */
	if (fixture_clock_frozen == 0U) {
		/* Ordinary failures advance in seconds; asynchronous waits use slow ticks. */
		if (fixture_clock_slow == 0U) {
			fixture_clock += 1000U;
		} else {
			/* Many fast polling iterations fit inside one real clock interval. */
			if (fixture_clock_calls % 1000000U == 0U)
				fixture_clock++;
		}
	}

	/* Succeeded: the transport receives this scenario's monotonic timestamp. */
	return fixture_clock;
}

/*
 * Preserves full I/O ordering boundaries in the sequential test peer.
 */
void
kern_io_barrier(void)
{
	/* Succeeded: every prior peer operation is already visible synchronously. */
	return;
}

/*
 * Preserves I/O read acquisition in the sequential test peer.
 */
void
kern_io_read_barrier(void)
{
	/* Succeeded: response bytes precede the synthetic completion publication. */
	return;
}

/*
 * Preserves I/O write publication in the sequential test peer.
 */
void
kern_io_write_barrier(void)
{
	/* Succeeded: the peer reads only after the explicit queue notification. */
	return;
}

/*
 * Keeps the bounded poll path callable without a real asynchronous device.
 */
void
kern_compiler_barrier(void)
{
	/* Succeeded: synthetic time, rather than compiler folding, ends the poll. */
	return;
}

/*
 * Accepts transport diagnostics without matching test outcomes to log wording.
 */
void
kern_logf(
	const char *format,
	...)
{
	/* State and allocation assertions carry this fixture's observable evidence. */
	(void)format;

	/* Succeeded: logging requires no fixture-side resource ownership. */
	return;
}

/*
 * Accepts the diagnostic lines the same way.
 */
void
kern_logf_debug(
	enum kern_log_class message_class,
	const char *format,
	...)
{
	/* The class and the wording carry no fixture evidence. */
	(void)message_class;
	(void)format;

	/* Succeeded: logging requires no fixture-side resource ownership. */
	return;
}


/* Initializes capabilities with subpage slices sharing one complete register BAR. */
static void
fixture_prepare(
	struct venus_transport *transport)
{
	/* Resets each independent device image and its retained ownership counters. */
	memset(transport, 0, sizeof(*transport));
	memset(fixture_configuration, 0, sizeof(fixture_configuration));
	memset(fixture_registers, 0, sizeof(fixture_registers));
	memset(fixture_claims, 0, sizeof(fixture_claims));
	fixture_transport = transport;
	fixture_drop = 0U;
	fixture_bad_descriptor = 0U;
	fixture_reset_busy = 0U;
	fixture_oversized_aperture = 0U;
	fixture_clock = 0U;
	fixture_clock_calls = 0U;
	fixture_clock_frozen = 0U;
	fixture_clock_slow = 0U;
	fixture_delayed_completion = 0U;
	fixture_edid = 0U;
	fixture_capset_bytes = 32U;
	fixture_vendor_magic = 0U;
	fixture_vendor_flags = 0U;
	fixture_calloc_calls = 0U;
	fixture_watchdog_stop = 0U;
	fixture_withdraw_report = 0U;
	fixture_capacity_wakes = 0U;
	fixture_capacity_available = 0U;
	fixture_callback_idle_context = 0U;
	assert(fixture_gpu_references == 0U);
	fixture_runtime = 0U;
	fixture_peer_available = 0U;
	fixture_reports = 0U;
	fixture_irq_type = DRV_PCI_IRQ_MSIX;
	fixture_poll_wakes = 0U;
	fixture_logged = 0U;
	fixture_private_seen = 0U;
	fixture_observed = 0U;

	/* Describes common, notify and device slices plus separate host visibility. */
	fixture_configuration[0x34U] = 0x40U;
	fixture_capability(0x40U, 0x50U, 16U, 1U, 2U, 0U, 2048U);
	fixture_capability(0x50U, 0x64U, 20U, 2U, 2U, 12288U, 2048U);
	drv_venus_store32(fixture_configuration + 0x60U, 4U);
	fixture_capability(0x64U, 0x74U, 16U, 4U, 2U, 8192U, 16U);
	fixture_capability(0x74U, 0x8cU, 24U, 8U, 4U, 0U, 8192U);
	fixture_configuration[0x79U] = 1U;
	fixture_capability(0x8cU, 0U, 16U, 3U, 2U, 4096U, 1U);

	/* Advertises one usable queue, one scanout and one Venus capability set. */
	drv_venus_store16(fixture_registers + 24U, 8U);
	drv_venus_store32(fixture_registers + 8192U + 8U, 1U);
	drv_venus_store32(fixture_registers + 8192U + 12U, 1U);

	/* Succeeded: the transport may parse and initialize this synthetic device. */
	return;
}

/* Encodes one synthetic vendor capability using its standardized wire prefix. */
static void
fixture_capability(
	unsigned offset,
	unsigned next,
	unsigned length,
	unsigned type,
	unsigned bar,
	uint32_t start,
	uint32_t bytes)
{
	/* Writes identity, next-link and the bounded window descriptor. */
	fixture_configuration[offset] = 9U;
	fixture_configuration[offset + 1U] = (uint8_t)next;
	fixture_configuration[offset + 2U] = (uint8_t)length;
	fixture_configuration[offset + 3U] = (uint8_t)type;
	fixture_configuration[offset + 4U] = (uint8_t)bar;
	drv_venus_store32(fixture_configuration + offset + 8U, start);
	drv_venus_store32(fixture_configuration + offset + 12U, bytes);

	/* Succeeded: the production parser can consume this capability. */
	return;
}

/* Consumes the actual published descriptor chain and writes a used-ring entry. */
static void
fixture_complete(void)
{
	struct venus_transport *transport;
	uint8_t *ring;
	uint16_t available;
	uint16_t head;

	/* A dropped chain remains device-owned until completion or checked reset. */
	if (fixture_drop != 0U)
		return;
	transport = fixture_transport;
	ring = transport->ring.address;
	available = drv_venus_load16(ring + VENUS_RING_AVAILABLE + 2U);
	assert(available == transport->available);
	assert(fixture_peer_available != available);
	head = drv_venus_load16(ring + VENUS_RING_AVAILABLE + 4U + (fixture_peer_available % transport->queue_size) * 2U);
	fixture_peer_available++;
	fixture_complete_head(head);
}

/* Completes a device-owned head independently from its availability order. */
static void
fixture_complete_head(
	uint16_t head)
{
	struct venus_transport *transport;
	struct venus_request *request;
	uint8_t *ring;
	uint8_t *response;
	uint32_t type;
	uint32_t bytes;
	uint16_t used;

	/* Only a published descriptor names device-owned request and response storage. */
	transport = fixture_transport;
	ring = transport->ring.address;
	assert(head % 2U == 0U && head < transport->queue_size);
	request = &transport->requests[head / 2U];
	assert(drv_venus_load64(ring + head * 16U) == request->request.device_address);
	assert(drv_venus_load64(ring + (head + 1U) * 16U) == request->response.device_address);
	assert(drv_venus_load16(ring + head * 16U + 12U) == 1U);
	assert(drv_venus_load16(ring + head * 16U + 14U) == head + 1U);
	assert(drv_venus_load16(ring + (head + 1U) * 16U + 12U) == 2U);

	/* Fence/context/ring echoes describe the exact submitted chain, never a canned slot zero. */
	type = drv_venus_load32(request->request.address);
	response = request->response.address;
	memset(response, 0, VENUS_RESPONSE_BYTES);
	memcpy(response + 4U, (uint8_t *)request->request.address + 4U, 20U);
	bytes = 24U;
	drv_venus_store32(response, 0x1100U);
	if (type == 0x108U) {
		bytes = 40U;
		drv_venus_store32(response, 0x1102U);
		drv_venus_store32(response + 24U, 4U);
		drv_venus_store32(response + 32U, fixture_capset_bytes);
	} else if (type == 0x109U) {
		bytes = 24U + fixture_capset_bytes;
		drv_venus_store32(response, 0x1103U);
		drv_venus_store32(response + 24U + 160U, fixture_vendor_magic);
		drv_venus_store32(response + 24U + 164U, fixture_vendor_flags);
	}

	/* Device used order is independent of the driver's last observed used index. */
	used = drv_venus_load16(ring + VENUS_RING_USED + 2U);
	if (fixture_bad_descriptor != 0U)
		head = 1U;
	drv_venus_store32(ring + VENUS_RING_USED + 4U + (used % transport->queue_size) * 8U, head);
	drv_venus_store32(ring + VENUS_RING_USED + 8U + (used % transport->queue_size) * 8U, bytes);
	drv_venus_store16(ring + VENUS_RING_USED + 2U, (uint16_t)(used + 1U));
}



/* The paired renderer's vendor magic, as the capability record carries it at offset 160. */
#define FIXTURE_MAGIC 0x5a424453U

/* The private stop framing's word, which a stock host would take for an unknown command. */
#define FIXTURE_PRIVATE_WORD 0x5a425351U

/* Records each chain the guest has published, as the peer sees it at the doorbell. */
static void
fixture_observe(void)
{
	struct venus_transport *transport;
	struct fixture_chain *chain;
	uint8_t *packet;
	uint8_t *ring;
	uint16_t available;
	uint16_t head;

	/* The available index names every chain the doorbell announces. */
	transport = fixture_transport;
	ring = transport->ring.address;
	available = drv_venus_load16(ring + VENUS_RING_AVAILABLE + 2U);
	while (fixture_observed != available) {
		head = drv_venus_load16(ring + VENUS_RING_AVAILABLE + 4U + (fixture_observed % transport->queue_size) * 2U);
		fixture_observed++;
		packet = transport->requests[head / 2U].request.address;
		assert(fixture_logged < 64U);
		chain = &fixture_log[fixture_logged++];
		chain->head = head;
		chain->type = drv_venus_load32(packet);
		chain->flags = drv_venus_load32(packet + 4U);
		chain->bytes = drv_venus_load32(ring + head * 16U + 8U);
		chain->ring = packet[20U];
		if (chain->bytes >= 40U && drv_venus_load32(packet + 32U) == FIXTURE_PRIVATE_WORD)
			fixture_private_seen++;
	}
}

/* Starts a transport on a fake host whose capability record has the given length, vendor magic and flags. */
static void
start_profile(
	struct venus_controller *controller,
	uint32_t bytes,
	uint32_t magic,
	uint32_t flags)
{
	int error;

	/* Sixty-four descriptors give the transport thirty-two request slots. */
	memset(controller, 0, sizeof(*controller));
	fixture_prepare(&controller->transport);
	drv_venus_store16(fixture_registers + 24U, 64U);
	fixture_capset_bytes = bytes;
	fixture_vendor_magic = magic;
	fixture_vendor_flags = flags;
	error = drv_venus_transport_start(&controller->transport, NULL);
	assert(error == 0);
	assert(controller->transport.slot_count == 32U);

	/* The chains of the start-up commands are not the test's business. */
	fixture_logged = 0U;
	fixture_private_seen = 0U;
}

/* Ends a transport and checks that nothing is left held. */
static void
stop_profile(
	struct venus_controller *controller)
{
	int error;

	error = drv_venus_transport_stop(&controller->transport);
	assert(error == 0);
	assert(fixture_dma == 0U && fixture_maps == 0U);
}

/* Which profile each record gives: strict completion, quiescence, host scanout, and the fence-retire completion. */
static void
fixture_profiles(void)
{
	static const struct {
		const char *name;
		uint32_t bytes;
		uint32_t magic;
		uint32_t flags;
		unsigned strict;
		unsigned quiesce;
		unsigned scanout;
		unsigned jobs;
	} profiles[] = {
		{"a 32-byte record", 32U, 0U, 0U, 0U, 0U, 0U, 1U},
		{"a 156-byte record", 156U, 0U, 0U, 0U, 0U, 0U, 1U},
		{"a 160-byte record", 160U, 0U, 0U, 0U, 0U, 0U, 1U},
		{"a 168-byte record, no magic", 168U, 0U, 15U, 0U, 0U, 0U, 1U},
		{"a 168-byte record, another magic", 168U, 0x12345678U, 15U, 0U, 0U, 0U, 1U},
		{"a 176-byte record, another magic", 176U, 0x12345678U, 7U, 0U, 0U, 0U, 1U},
		{"flags 0", 168U, FIXTURE_MAGIC, 0U, 0U, 0U, 0U, 1U},
		{"flags 1", 168U, FIXTURE_MAGIC, 1U, 0U, 0U, 0U, 1U},
		{"flags 2", 168U, FIXTURE_MAGIC, 2U, 0U, 0U, 0U, 1U},
		{"flags 3", 168U, FIXTURE_MAGIC, 3U, 1U, 0U, 0U, 0U},
		{"flags 5", 168U, FIXTURE_MAGIC, 5U, 0U, 0U, 0U, 1U},
		{"flags 7", 168U, FIXTURE_MAGIC, 7U, 1U, 1U, 0U, 0U},
		{"flags 15", 168U, FIXTURE_MAGIC, 15U, 1U, 1U, 1U, 0U},
		{"flags 31", 168U, FIXTURE_MAGIC, 31U, 0U, 0U, 0U, 1U},
		{"native, flags 7", 176U, FIXTURE_MAGIC, 7U, 1U, 1U, 0U, 0U},
	};
	struct venus_controller controller;
	struct drv_gpu_completion completion;
	unsigned available;
	unsigned index;
	void *reservation;
	int error;

	for (index = 0U; index < sizeof(profiles) / sizeof(profiles[0]); index++) {
		start_profile(&controller, profiles[index].bytes, profiles[index].magic, profiles[index].flags);
		fixture_check(profiles[index].name, controller.transport.strict_queue == profiles[index].strict);
		fixture_check(profiles[index].name, controller.transport.quiesce == profiles[index].quiesce);
		fixture_check(profiles[index].name, controller.transport.host_scanout == profiles[index].scanout);
		fixture_check(profiles[index].name, controller.transport.host_jobs == profiles[index].jobs);

		/* Every profile reserves a job and reports capacity: a stock host completes it by the retire of its fence. */
		memset(&completion, 0, sizeof(completion));
		reservation = NULL;
		error = drv_venus_transport_job_reserve(&controller.transport, 17U, 3U, &completion, &reservation);
		fixture_check(profiles[index].name, error == 0 && reservation != NULL);
		available = 0U;
		error = drv_venus_transport_capacity(&controller.transport, 3U, &available);
		fixture_check(profiles[index].name, error == 0 && available != 0U);
		error = drv_venus_transport_job_cancel(&controller.transport, reservation, &completion, 0U);
		fixture_check(profiles[index].name, error == 0);
		stop_profile(&controller);
	}
}

/* Each chain the stop published after the first n, as a standard fence on one timeline. */
static void
check_fence(
	const char *name,
	unsigned index,
	unsigned timeline)
{
	const struct fixture_chain *chain;

	chain = &fixture_log[index];
	fixture_check(name, index < fixture_logged);
	fixture_check(name, chain->type == 0x0207U && chain->bytes == 32U);
	fixture_check(name, chain->flags == 3U && chain->ring == timeline);
}

/* Returns the head the peer has to answer to retire chain n, and delivers the answer. */
static void
answer(
	unsigned index,
	unsigned type)
{
	struct venus_request *request;

	/* The peer completes exactly the chain it was handed; the type may refuse it. */
	fixture_complete_head(fixture_log[index].head);
	request = &fixture_transport->requests[fixture_log[index].head / 2U];
	if (type != 0U)
		drv_venus_store32(request->response.address, type);
	fixture_check("the interrupt retires the chain", fixture_irq(fixture_irq_argument) == 1U);
}

/* A stock host's stop fences each timeline the session used, one at a time, and sends no private packet. */
static void
fixture_stock_stop(void)
{
	struct venus_controller controller;
	struct venus_session session;
	struct drv_gpu_completion completions[2];
	void *first;
	void *second;
	unsigned index;
	int error;

	/* A session that never reserved a job has nothing to fence: the stop ends on the descriptors alone. */
	start_profile(&controller, 160U, 0U, 0U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	session.context = 17U;
	error = venus_stop_begin(&controller, &session, 0);
	fixture_check("an idle stock session begins", error == 0);
	fixture_check("an idle stock session is quiesced", session.quiesced == 1U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("an idle stock session ends", error == 0);
	fixture_check("an idle stock session sends nothing", fixture_logged == 0U && fixture_private_seen == 0U);
	stop_profile(&controller);

	/* A session with a committed job on timeline 3 and a reservation on timeline 5. */
	start_profile(&controller, 160U, 0U, 0U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	memset(completions, 0, sizeof(completions));
	session.context = 17U;
	first = NULL;
	second = NULL;
	fixture_check("reserve on timeline 3", venus_job_reserve(&controller, &session, 3U, &completions[0], &first) == 0);
	fixture_check("reserve on timeline 5", venus_job_reserve(&controller, &session, 5U, &completions[1], &second) == 0);
	fixture_check("commit on timeline 3", venus_job_commit(&controller, &session, first, &completions[0]) == 0);
	fixture_check("the commit published its marker", fixture_logged == 1U);
	check_fence("the job's marker", 0U, 3U);

	/* Stopping posts one fence, on the lowest timeline, and does not end. */
	error = venus_stop_begin(&controller, &session, 0);
	fixture_check("the stock stop begins", error == 0);
	fixture_check("the stop is not yet quiesced", session.quiesced == 0U);
	fixture_check("the stop posted one fence", fixture_logged == 2U);
	check_fence("the first fence", 1U, 3U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("the stop waits for the first fence", error == EAGAIN && fixture_logged == 2U);

	/* The host retires it: the next timeline's fence follows. */
	answer(1U, 0U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("the stop goes on to the next timeline", error == EAGAIN && fixture_logged == 3U);
	check_fence("the second fence", 2U, 5U);
	fixture_check("the stop is not yet quiesced after one fence", session.quiesced == 0U);

	/* Both retired: the stop still waits for the committed marker's own descriptor. */
	answer(2U, 0U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("the stop waits for the committed job", error == EAGAIN && session.quiesced == 1U);
	fixture_check("the committed job has not finished", completions[0].calls == 0U);
	answer(0U, 0U);
	fixture_check("the committed job finished", completions[0].calls == 1U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("the stock stop ends", error == 0);

	/* No private packet ever went out, and no timeline but the two used was fenced. */
	fixture_check("no private packet", fixture_private_seen == 0U);
	fixture_check("three chains in all", fixture_logged == 3U);
	for (index = 0U; index < fixture_logged; index++)
		fixture_check("only used timelines", fixture_log[index].ring == 3U || fixture_log[index].ring == 5U);
	fixture_check("the unpublished reservation is withdrawn", venus_job_cancel(&controller, &session, second, &completions[1], 0U) == 0);
	stop_profile(&controller);

	/* A fence the host refuses proves nothing about the work before it: the stop fails. */
	start_profile(&controller, 160U, 0U, 0U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	memset(completions, 0, sizeof(completions));
	session.context = 17U;
	first = NULL;
	fixture_check("reserve for a refused fence", venus_job_reserve(&controller, &session, 7U, &completions[0], &first) == 0);
	fixture_check("begin before a refused fence", venus_stop_begin(&controller, &session, 0) == 0);
	check_fence("the fence to be refused", 0U, 7U);
	answer(0U, 0x1203U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("a refused fence fails the stop", error == EIO && session.quiesced == 0U);
	fixture_check("the refused fence released its slot", venus_job_cancel(&controller, &session, first, &completions[0], 0U) == 0);
	stop_profile(&controller);

	/* A host with a vendor word whose flags no profile names is stopped the same way, with no private packet. */
	start_profile(&controller, 168U, FIXTURE_MAGIC, 5U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	memset(completions, 0, sizeof(completions));
	session.context = 17U;
	first = NULL;
	fixture_check("reserve on flags 5", venus_job_reserve(&controller, &session, 2U, &completions[0], &first) == 0);
	fixture_check("begin on flags 5", venus_stop_begin(&controller, &session, 0) == 0);
	check_fence("the fence on flags 5", 0U, 2U);
	fixture_check("no private packet on flags 5", fixture_private_seen == 0U);
	answer(0U, 0U);
	fixture_check("the stop ends on flags 5", venus_stop_poll(&controller, &session) == 0);
	fixture_check("withdraw on flags 5", venus_job_cancel(&controller, &session, first, &completions[0], 0U) == 0);
	stop_profile(&controller);
}

/* The paired host is stopped by its private packet as before, and flags 3, which cannot prove quiescence, refuses. */
static void
fixture_paired_stop(void)
{
	struct venus_controller controller;
	struct venus_session session;
	struct drv_gpu_completion completion;
	void *reservation;
	int error;

	/* Flags 7: one private chain of 48 bytes, no standard fence. */
	start_profile(&controller, 168U, FIXTURE_MAGIC, 7U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	memset(&completion, 0, sizeof(completion));
	session.context = 17U;
	reservation = NULL;
	fixture_check("reserve on flags 7", venus_job_reserve(&controller, &session, 3U, &completion, &reservation) == 0);
	error = venus_stop_begin(&controller, &session, 0);
	fixture_check("the paired stop begins", error == 0);
	fixture_check("the paired stop sent the private packet", fixture_logged == 1U && fixture_private_seen == 1U);
	fixture_check("the private packet is 48 bytes", fixture_log[0].type == 0x0207U && fixture_log[0].bytes == 48U);
	fixture_check("the paired stop waits", venus_stop_poll(&controller, &session) == EAGAIN && session.quiesced == 0U);
	answer(0U, 0U);
	error = venus_stop_poll(&controller, &session);
	fixture_check("the paired stop ends on the host's proof", error == 0 && session.quiesced == 1U);
	fixture_check("no further chain on flags 7", fixture_logged == 1U);
	fixture_check("withdraw on flags 7", venus_job_cancel(&controller, &session, reservation, &completion, 0U) == 0);
	stop_profile(&controller);

	/* Flags 3: no quiescence, no stock path, so the stop refuses and sends nothing. */
	start_profile(&controller, 168U, FIXTURE_MAGIC, 3U);
	fixture_drop = 1U;
	memset(&session, 0, sizeof(session));
	session.context = 17U;
	error = venus_stop_begin(&controller, &session, 0);
	fixture_check("flags 3 refuses the stop", error == ENOTSUP);
	fixture_check("flags 3 is not quiesced", session.quiesced == 0U);
	fixture_check("flags 3 sends nothing", fixture_logged == 0U && fixture_private_seen == 0U);
	stop_profile(&controller);
}

/* Runs the cases. */
int
main(void)
{
	fixture_profiles();
	fixture_stock_stop();
	fixture_paired_stop();
	printf("venus-profile-host-test: %u checks, %u failures\n", fixture_checks, fixture_failures);
	return fixture_failures == 0U ? 0 : 1;
}
