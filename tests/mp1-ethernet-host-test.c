/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the Ethernet MAC's driver of the Moonphaser SoC v1 (mp1) on a
 * model of the MAC, its DMA memory, and the kernel calls the driver makes.
 *
 * The model holds the MAC's registers (CTRL, STATUS, IRQ_STAT, IRQ_EN,
 * MAC_LO, MAC_HI and the ring base, length, head and tail of each direction)
 * and moves frames through the rings as the RTL does: the heads are set only
 * when a scenario starts; a frame on the wire is written, with its frame check
 * sequence, into the buffer of the head's descriptor before the descriptor is
 * written back and the head moves; a frame is cut at the descriptor's length;
 * clearing TX_EN and RX_EN lets the frame in progress finish, keeps BUSY set
 * for a few reads and then throws later frames away; the interrupt line is
 * IRQ_STAT and IRQ_EN.  The model's own frame check sequence is computed a bit
 * at a time, not with the driver's tables.
 *
 * Every rule a driver must keep with this MAC is watched in every scenario:
 * no control value but 0xB8 and 0xBB (so no software reset), no start while
 * the MAC is busy, no write of the rings or the buffers between a stop and
 * BUSY clearing, no tail past a descriptor without the owner bit, no owner bit
 * or tail without a write barrier behind it, no length out of range, no
 * descriptor without the interrupt bit, no receive buffer off a 2048-byte
 * boundary, no access outside the registers, no sleep or call into the network
 * stack under a spinlock, the interrupt line low at every EOI, and every lock
 * and packet given back.
 *
 * Each scenario runs in its own process, since the driver is brought up once:
 *
 *   mp1-ethernet-host-test list
 *   mp1-ethernet-host-test SCENARIO
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include DRIVER_SOURCE

/* The node's registers and the size of its window. */
#define NODE_ADDRESS		0x10040000ULL
#define NODE_SIZE		0x10000U

/* The memory the fake DMA allocator hands out, and where the model places it. */
#define AREA_BYTES		(2U * 1024U * 1024U)
#define DDR_DEVICE_BASE		0x80000000ULL
#define FAR_DEVICE_BASE		0xc0000000ULL

/* The reads of STATUS a stopped MAC stays busy for. */
#define BUSY_READS		3

/* The ring's descriptors and their size. */
#define DESCRIPTORS		256U
#define RING_SIZE		4096U

/* How many frames the model can remember as sent and received. */
#define FRAMES_MAX		2048U
#define FRAME_STORE		2048U

/* The options of the tree a scenario builds. */
struct tree_options {
	int node;
	int disabled;
	int coherence;
	const uint8_t *mac;
};

/* The coherence a tree can name on /soc. */
#define COHERENCE_NONE		0
#define COHERENCE_NONCOHERENT	1
#define COHERENCE_COHERENT	2

/* What a wire frame may suffer on its way. */
struct wire_damage {
	int flip_bit;
	int drop_byte;
	int bad_status;
	int ok_status;
};

/* One frame remembered. */
struct frame_record {
	size_t length;
	uint8_t bytes[FRAME_STORE];
};

/* One allocation of the fake DMA memory. */
struct area_block {
	size_t offset;
	size_t size;
	int live;
};

/* The model's registers. */
static struct {
	uint32_t control;
	uint32_t irq_status;
	uint32_t irq_enable;
	uint32_t mac_low;
	uint32_t mac_high;
	uint32_t tx_base_low;
	uint32_t tx_base_high;
	uint32_t tx_length;
	uint32_t tx_head;
	uint32_t tx_tail;
	uint32_t rx_base_low;
	uint32_t rx_base_high;
	uint32_t rx_length;
	uint32_t rx_head;
	uint32_t rx_tail;
} mac;

/* The fake window the registers are mapped at. */
static uint8_t window[NODE_SIZE];

/* The fake DMA memory and its allocations. */
static uint8_t area[AREA_BYTES] __attribute__((aligned(4096)));
static size_t area_used;
static struct area_block blocks[16];
static unsigned block_count;
static unsigned frees;
static unsigned dma_devices;
static unsigned dma_destroys;
static int dma_coherent_wanted = -1;
static size_t dma_max_segment;
static int alias_present = 1;
static uint64_t device_base = DDR_DEVICE_BASE;

/* What the model is told to do. */
static int control_absent;
static uint32_t absent_value = 0xdeadbeefU;
static int tx_stalled;
static int busy_stuck;
static int inflight_rx;
static int tx_error_next;
static int slow_status;
static int thread_fails;
static int create_fails;

/* The model's state around a stop. */
static int busy_reads_left;
static uint8_t stop_snapshot[AREA_BYTES];
static int stop_snapshot_taken;

/* The last barrier's view of the rings. */
static uint8_t tx_at_barrier[RING_SIZE];
static uint8_t rx_at_barrier[RING_SIZE];
static uint32_t tx_before_own_address[DESCRIPTORS];
static uint32_t tx_before_own_status[DESCRIPTORS];
static uint8_t tx_before_own_valid[DESCRIPTORS];
static uint32_t rx_before_own_address[DESCRIPTORS];
static uint32_t rx_before_own_status[DESCRIPTORS];
static uint8_t rx_before_own_valid[DESCRIPTORS];

/* What was sent and passed up. */
static struct frame_record *sent;
static unsigned sent_count;
static struct frame_record *delivered;
static unsigned delivered_count;
static unsigned model_rx_dropped;
static unsigned model_rx_accepted;

/* The CRC error count the MAC's register gives, a value of its own to tell it apart. */
#define MODEL_CRC_ERRORS	7U

/* What the net stack stubs saw. */
static struct net_device *interface;
static int interface_created;
static int carrier;
static unsigned schedules;
static unsigned tx_errors_reported;
static unsigned packets_live;
static struct packet_buf *packet_set[64];
static int packet_fail;
static void (*on_receive)(void);

/* The interrupt controller. */
static kern_irq_handler_t handler;
static void *handler_argument;
static int irq_masked = 1;
static int irq_registered;
static unsigned eois;
static unsigned writes_total;
static unsigned writes_control;
static unsigned writes_irq_enable;
static uint32_t control_log[64];
static unsigned control_log_count;

/* Locks, time and threads. */
static int spin_depth;
static int mutex_held;
static uint64_t now_us = 1000000;
static unsigned sleeps;
static void (*thread_entry)(void *);
static unsigned threads_started;
static unsigned threads_aborted;

/* Runs once after a spinlock is released, when a scenario asks. */
static void (*unlock_hook)(void);

/* The mappings and the log. */
static unsigned maps;
static unsigned unmaps;
static char log_text[65536];
static unsigned log_lines;

static unsigned violations;
static int failures;

static uint8_t blob[4096];
static uint8_t structure[2048];
static uint32_t structure_length;
static char strings[512];
static uint32_t strings_length;
static struct drv_fdt tree;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("PASS: %s\n", what);
	} else {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Records a broken rule; only the first few are written. */
static void
violation(
	const char *what)
{
	violations++;
	if (violations <= 8U)
		printf("FAIL: rule broken: %s\n", what);
	failures++;
}

/* ------------------------------------------------------------- the model */

/* The model's own bit-at-a-time frame check sequence. */
static uint32_t
model_crc(
	const uint8_t *data,
	size_t length)
{
	uint32_t crc;
	size_t index;
	int bit;

	crc = 0xffffffffU;
	for (index = 0; index < length; index++) {
		crc ^= data[index];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return ~crc;
}

/* The CPU pointer of a device address, or NULL when it is in no allocation. */
static uint8_t *
model_memory(
	uint64_t address,
	size_t length)
{
	uint64_t offset;
	unsigned index;

	if (address < device_base)
		return NULL;
	offset = address - device_base;
	for (index = 0; index < block_count; index++) {
		if (!blocks[index].live)
			continue;
		if (offset >= blocks[index].offset && offset + length <= blocks[index].offset + blocks[index].size)
			return area + offset;
	}
	return NULL;
}

/* A descriptor of the ring at a base address. */
static struct mp1_ethernet_descriptor *
model_descriptor(
	uint32_t low,
	uint32_t index)
{
	uint8_t *memory;

	memory = model_memory(low, RING_SIZE);
	if (memory == NULL) {
		violation("a ring base outside the allocations");
		exit(1);
	}
	return (struct mp1_ethernet_descriptor *)memory + index;
}

/* Sends every frame the transmit ring holds. */
static void
model_run_transmit(
	void)
{
	struct mp1_ethernet_descriptor *descriptor;
	uint32_t control;
	uint32_t length;
	uint8_t *buffer;

	while ((mac.control & 1U) != 0 && !tx_stalled && mac.tx_head != mac.tx_tail) {
		descriptor = model_descriptor(mac.tx_base_low, mac.tx_head);
		control = descriptor->control;
		if ((control & 0x80000000U) == 0)
			return;
		length = control & 0xffffU;
		buffer = model_memory(descriptor->address_low, length);
		if (length == 0 || length > 1536U || buffer == NULL) {
			violation("a transmit length or address out of range");
			return;
		}
		if (sent_count < FRAMES_MAX) {
			sent[sent_count].length = length;
			memcpy(sent[sent_count].bytes, buffer, length);
		}
		sent_count++;
		descriptor->status = tx_error_next ? 3U : 1U;
		tx_error_next = 0;
		descriptor->control = (control & 0x40000000U) | length;
		mac.tx_head = (mac.tx_head + 1U) & 255U;
		if ((control & 0x40000000U) != 0)
			mac.irq_status |= 1U;
	}
}

/*
 * One frame arriving from the wire, without its check sequence: the model
 * appends it.  Returns 1 when it was written to memory.
 */
static int
wire_receive(
	const uint8_t *frame,
	size_t length,
	const struct wire_damage *damage)
{
	struct mp1_ethernet_descriptor *descriptor;
	static uint8_t image[4096];
	uint32_t control;
	uint32_t capacity;
	uint32_t crc;
	uint32_t status;
	uint8_t *buffer;
	size_t total;
	size_t stored;

	if ((mac.control & 2U) == 0 || busy_reads_left > 0 || mac.rx_head == mac.rx_tail) {
		model_rx_dropped++;
		return 0;
	}
	descriptor = model_descriptor(mac.rx_base_low, mac.rx_head);
	control = descriptor->control;
	if ((control & 0x80000000U) == 0) {
		violation("a receive descriptor in the ring without the owner bit");
		return 0;
	}
	memcpy(image, frame, length);
	crc = model_crc(frame, length);
	image[length] = (uint8_t)crc;
	image[length + 1] = (uint8_t)(crc >> 8);
	image[length + 2] = (uint8_t)(crc >> 16);
	image[length + 3] = (uint8_t)(crc >> 24);
	total = length + 4;
	status = 1U;
	if (damage != NULL && damage->flip_bit >= 0)
		image[total - 4] ^= 1U;
	if (damage != NULL && damage->drop_byte >= 0) {
		memmove(image + damage->drop_byte, image + damage->drop_byte + 1, total - (size_t)damage->drop_byte - 1);
		total--;
	}
	capacity = control & 0xffffU;
	if (capacity == 0 || capacity > 2048U)
		capacity = 2048U;
	stored = total;
	if (stored > capacity) {
		stored = capacity;
		status = 8U;
	}
	if (damage != NULL && damage->bad_status)
		status = 2U;
	if (damage != NULL && damage->ok_status)
		status = 1U;
	buffer = model_memory(descriptor->address_low, stored);
	if (buffer == NULL) {
		violation("a receive buffer outside the allocations");
		return 0;
	}
	memcpy(buffer, image, stored);
	descriptor->status = status;
	descriptor->control = (control & 0x40000000U) | (uint32_t)stored;
	mac.rx_head = (mac.rx_head + 1U) & 255U;
	model_rx_accepted++;
	if ((control & 0x40000000U) != 0)
		mac.irq_status |= 2U;
	return 1;
}

/* Watches the tail the driver writes: everything from the head to it is handed over. */
static void
model_check_tail(
	int receive,
	uint32_t tail)
{
	struct mp1_ethernet_descriptor *descriptor;
	const uint8_t *barrier;
	uint32_t *before_address;
	uint32_t *before_status;
	uint8_t *before_valid;
	uint32_t base;
	uint32_t head;
	uint32_t length;
	uint32_t index;
	uint32_t ring_length;
	uint32_t count;

	base = receive ? mac.rx_base_low : mac.tx_base_low;
	head = receive ? mac.rx_head : mac.tx_head;
	ring_length = receive ? mac.rx_length : mac.tx_length;
	barrier = receive ? rx_at_barrier : tx_at_barrier;
	before_address = receive ? rx_before_own_address : tx_before_own_address;
	before_status = receive ? rx_before_own_status : tx_before_own_status;
	before_valid = receive ? rx_before_own_valid : tx_before_own_valid;
	if (ring_length != 256U)
		violation("a ring length that is not 256");
	if (tail > 255U)
		violation("a tail past the ring");
	count = (tail - head) & 255U;
	for (index = 0; index < DESCRIPTORS; index++) {
		descriptor = model_descriptor(base, index);
		if (((index - head) & 255U) >= count) {
			if ((descriptor->control & 0x80000000U) != 0)
				violation("an owned descriptor past the tail");
			continue;
		}
		if ((descriptor->control & 0x80000000U) == 0)
			violation("a tail past a descriptor without the owner bit");
		if ((descriptor->control & 0x40000000U) == 0)
			violation("a descriptor without the interrupt bit");
		length = descriptor->control & 0xffffU;
		if (receive) {
			if (length != 2048U)
				violation("a receive descriptor whose length is not 2048");
			if ((descriptor->address_low & 2047U) != 0 || descriptor->address_high != 0)
				violation("a receive buffer off a 2048-byte boundary");
		} else if (length < 60U || length > 1518U) {
			violation("a transmit length out of range");
		}
		if (memcmp(barrier + index * 16U, (const void *)descriptor, 16U) != 0)
			violation("no write barrier before the tail");
		if (!before_valid[index] ||
		    before_address[index] != descriptor->address_low ||
		    before_status[index] != 0)
			violation("no write barrier before the owner bit");
	}
}

/* The model's view of the rings, kept at each barrier. */
static void
model_barrier_ring(
	uint32_t base,
	uint8_t *copy,
	uint32_t *before_address,
	uint32_t *before_status,
	uint8_t *before_valid)
{
	const uint8_t *memory;
	const struct mp1_ethernet_descriptor *descriptor;
	unsigned index;

	memory = model_memory(base, RING_SIZE);
	if (memory == NULL)
		return;
	memcpy(copy, memory, RING_SIZE);
	for (index = 0; index < DESCRIPTORS; index++) {
		descriptor = (const struct mp1_ethernet_descriptor *)memory + index;
		if ((descriptor->control & 0x80000000U) != 0)
			continue;
		before_address[index] = descriptor->address_low;
		before_status[index] = descriptor->status;
		before_valid[index] = 1;
	}
}

/* The control register is written: stops and starts. */
static void
model_control(
	uint32_t value)
{
	static const uint8_t junk[14] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 1, 8, 0 };
	uint32_t old;

	if (value != 0xb8U && value != 0xbbU) {
		violation("a control value that is neither 0xB8 nor 0xBB");
		return;
	}
	if (control_log_count < 64U)
		control_log[control_log_count++] = value;
	old = mac.control;
	if (value == 0xbbU && (busy_reads_left > 0 || busy_stuck))
		violation("a start while the MAC is busy");
	if (value == 0xb8U && (old & 2U) != 0 && inflight_rx) {
		inflight_rx = 0;
		(void)wire_receive(junk, sizeof(junk), NULL);
	}
	mac.control = value;
	if (value == 0xb8U && (old & 3U) != 0) {
		busy_reads_left = BUSY_READS;
		memcpy(stop_snapshot, area, area_used);
		stop_snapshot_taken = 1;
	}
	model_run_transmit();
}

/* The STATUS read: the busy bits, and the check of what the CPU wrote meanwhile. */
static uint32_t
model_status(
	void)
{
	uint32_t status;

	status = 0;
	if (mac.tx_head == mac.tx_tail)
		status |= 8U;
	if (mac.rx_head == mac.rx_tail)
		status |= 16U;
	if (busy_stuck)
		return status | 3U;
	if (busy_reads_left > 0) {
		/* The look is the last busy one, and the thread is kept off the CPU after it. */
		if (slow_status) {
			slow_status = 0;
			busy_reads_left = 1;
			now_us += 30000U;
			return status | 3U;
		}
		busy_reads_left--;
		if (busy_reads_left > 0)
			return status | 3U;
		if (stop_snapshot_taken && memcmp(stop_snapshot, area, area_used) != 0)
			violation("the rings or buffers written while the MAC was busy");
		stop_snapshot_taken = 0;
	}
	return status;
}

/* ----------------------------------------------------------- kernel calls */

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	uint32_t offset;

	offset = (uint32_t)((const uint8_t *)address - window);
	switch (offset) {
	case 0x00:
		return control_absent ? absent_value : mac.control;
	case 0x04:
		return model_status();
	case 0x08:
		return mac.irq_status;
	case 0x0c:
		return mac.irq_enable;
	case 0x24:
		return mac.tx_head;
	case 0x38:
		return mac.rx_head;
	case 0x50:
		return sent_count;
	case 0x54:
		return model_rx_accepted;
	case 0x58:
		return MODEL_CRC_ERRORS;
	case 0x5c:
		return model_rx_dropped;
	default:
		violation("a read of a register the driver has no use for");
		return 0;
	}
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	uint32_t offset;

	offset = (uint32_t)((volatile uint8_t *)address - window);
	writes_total++;
	switch (offset) {
	case 0x00:
		writes_control++;
		model_control(value);
		break;
	case 0x08:
		mac.irq_status &= ~value;
		break;
	case 0x0c:
		writes_irq_enable++;
		mac.irq_enable = value;
		break;
	case 0x10:
		mac.mac_low = value;
		break;
	case 0x14:
		mac.mac_high = value;
		break;
	case 0x18:
		mac.tx_base_low = value;
		break;
	case 0x1c:
		mac.tx_base_high = value;
		break;
	case 0x20:
		mac.tx_length = value;
		break;
	case 0x28:
		model_check_tail(0, value);
		mac.tx_tail = value;
		model_run_transmit();
		break;
	case 0x2c:
		mac.rx_base_low = value;
		break;
	case 0x30:
		mac.rx_base_high = value;
		break;
	case 0x34:
		mac.rx_length = value;
		break;
	case 0x3c:
		model_check_tail(1, value);
		mac.rx_tail = value;
		break;
	default:
		violation("a write outside the registers the driver may write");
		break;
	}
}

void
kern_io_write_barrier(
	void)
{
	model_barrier_ring(mac.tx_base_low ? mac.tx_base_low : (uint32_t)device_base, tx_at_barrier,
			   tx_before_own_address, tx_before_own_status, tx_before_own_valid);
	if (block_count >= 2U)
		model_barrier_ring((uint32_t)(device_base + blocks[1].offset), rx_at_barrier,
				   rx_before_own_address, rx_before_own_status, rx_before_own_valid);
}

void
kern_io_read_barrier(
	void)
{
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	if (address != NODE_ADDRESS || size != NODE_SIZE || attributes != KERN_DEVICE_UNCACHED)
		violation("a mapping the node does not describe");
	maps++;
	*mapped = window;
	return 0;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	if (mapped != (void *)window || size != NODE_SIZE)
		violation("an unmapping of what was not mapped");
	unmaps++;
	return 0;
}

int
drv_dma_device_create(
	const struct drv_dma_constraints *constraints,
	struct drv_dma_device **result)
{
	if (constraints->address_bits != 32U)
		violation("a DMA device that is not 32 bits wide");
	dma_coherent_wanted = constraints->coherent;
	dma_max_segment = constraints->max_segment_size;
	dma_devices++;
	*result = (struct drv_dma_device *)&dma_devices;
	return 0;
}

int
drv_dma_device_destroy(
	struct drv_dma_device *device)
{
	unsigned index;

	(void)device;
	for (index = 0; index < block_count; index++) {
		if (blocks[index].live)
			return EBUSY;
	}
	dma_destroys++;
	return 0;
}

int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t size,
	size_t alignment,
	struct drv_dma_buffer *buffer)
{
	size_t offset;

	(void)device;
	if (busy_reads_left > 0 || busy_stuck)
		violation("memory taken for a MAC that is still busy");
	if (size > dma_max_segment)
		return EINVAL;
	if (!dma_coherent_wanted && !alias_present)
		return ENOTSUP;
	if (alignment < 4096U)
		alignment = 4096U;
	offset = (area_used + alignment - 1U) & ~(alignment - 1U);
	if (offset + size > AREA_BYTES) {
		printf("FAIL: the test's DMA area is too small\n");
		exit(1);
	}
	area_used = offset + size;
	blocks[block_count].offset = offset;
	blocks[block_count].size = size;
	blocks[block_count].live = 1;
	block_count++;
	memset(area + offset, 0xa5, size);
	buffer->address = area + offset;
	buffer->device_address = device_base + offset;
	buffer->size = size;
	buffer->private_data[0] = block_count - 1U;
	return 0;
}

void
drv_dma_free_coherent(
	struct drv_dma_device *device,
	struct drv_dma_buffer *buffer)
{
	unsigned index;

	(void)device;
	index = (unsigned)buffer->private_data[0];
	if (index >= block_count || !blocks[index].live)
		violation("a DMA buffer freed twice or never allocated");
	blocks[index].live = 0;
	frees++;
	memset(buffer, 0, sizeof(*buffer));
}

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

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	if (spin_depth != 0)
		violation("the spinlock taken twice");
	spin_depth++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	if (spin_depth != 1)
		violation("a free spinlock released");
	spin_depth--;
	if (unlock_hook != NULL)
		unlock_hook();
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	if (spin_depth != 0)
		violation("a mutex taken under a spinlock");
	if (mutex->locked != 0)
		violation("the mutex taken twice");
	mutex->locked = 1;
	mutex_held++;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	if (mutex->locked == 0)
		violation("a free mutex released");
	mutex->locked = 0;
	mutex_held--;
}

uint64_t
clock_ticks(
	void)
{
	return now_us;
}

uint64_t
clock_ticks_ceil(
	void)
{
	return now_us;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds * 1000U;
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)max_us;
	if (spin_depth != 0)
		violation("a sleep under a spinlock");
	sleeps++;
	now_us += min_us;
}

void
kern_thread_sleep_until(
	uint64_t deadline)
{
	now_us = deadline;
}

int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result)
{
	(void)arg;
	(void)priority;
	if (thread_fails)
		return ENOMEM;
	thread_entry = entry;
	*result = (struct thread *)&thread_entry;
	return 0;
}

int
thread_abort_new(
	struct thread *thread)
{
	if (thread != (struct thread *)&thread_entry || threads_started != 0)
		violation("a thread destroyed that was not a new one");
	threads_aborted++;
	return 0;
}

void
thread_start(
	struct thread *thread)
{
	(void)thread;
	if (!interface_created)
		violation("the service thread started without an interface");
	threads_started++;
}

int
kern_random_read(
	void *buffer,
	size_t length,
	unsigned flags)
{
	(void)flags;
	memset(buffer, 0x55, length);
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	char line[512];
	va_list arguments;

	log_lines++;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	printf("  log: %s", line);
	if (strlen(log_text) + strlen(line) < sizeof(log_text))
		strcat(log_text, line);
}

void
kern_irq_mask(
	int irq)
{
	if (irq != 3)
		violation("a mask of another interrupt");
	irq_masked = 1;
}

void
kern_irq_unmask(
	int irq)
{
	if (irq != 3)
		violation("an unmask of another interrupt");
	irq_masked = 0;
}

int
kern_irq_set_mode(
	int irq,
	unsigned trigger,
	unsigned polarity)
{
	if (irq != 3 || trigger != KERN_IRQ_TRIGGER_LEVEL || polarity != KERN_IRQ_POLARITY_HIGH)
		violation("an interrupt mode that is not level and high");
	return 0;
}

int
kern_irq_register(
	int irq,
	kern_irq_handler_t function,
	void *argument)
{
	if (irq != 3 || !irq_masked)
		violation("a handler bound to an unmasked or another interrupt");
	handler = function;
	handler_argument = argument;
	irq_registered++;
	return 0;
}

int
kern_irq_unregister(
	int irq,
	kern_irq_handler_t function,
	void *argument)
{
	(void)irq;
	(void)function;
	(void)argument;
	irq_registered--;
	return 0;
}

void
kern_irq_send_eoi(
	kern_irq_ack_t acknowledge)
{
	(void)acknowledge;
	if ((mac.irq_status & mac.irq_enable) != 0)
		violation("an EOI with the line still high");
	eois++;
}

/* ------------------------------------------------------------- the stack */

struct net_device *
net_device_alloc(
	void)
{
	interface = calloc(1, sizeof(struct net_device));
	return interface;
}

int
net_device_create(
	struct net_device *device)
{
	if (device->ops == NULL || device->ops->open == NULL || device->ops->transmit == NULL)
		violation("an interface without its callbacks");
	if (thread_entry == NULL)
		violation("the interface published before the service thread was made");
	if (create_fails)
		return EEXIST;
	interface_created = 1;
	return 0;
}

void
net_device_destroy(
	struct net_device *device)
{
	free(device);
	interface = NULL;
}

void
net_device_ref(
	struct net_device *device)
{
	(void)device;
}

int
net_device_set_carrier(
	struct net_device *device,
	int up)
{
	(void)device;
	if (spin_depth != 0)
		violation("the carrier set under a spinlock");
	carrier = up;
	return 0;
}

void
net_device_schedule_poll(
	struct net_device *device)
{
	(void)device;
	if (spin_depth != 0)
		violation("a poll scheduled under a spinlock");
	schedules++;
}

void
net_device_tx_error(
	struct net_device *device)
{
	(void)device;
	if (spin_depth != 0)
		violation("a transmit error counted under a spinlock");
	tx_errors_reported++;
}

static void
forget_packet(
	struct packet_buf *packet)
{
	unsigned index;

	for (index = 0; index < 64U; index++) {
		if (packet_set[index] == packet) {
			packet_set[index] = NULL;
			packets_live--;
			free(packet->storage);
			free(packet);
			return;
		}
	}
	violation("a packet freed twice or never allocated");
}

static struct packet_buf *
make_packet(
	size_t headroom)
{
	struct packet_buf *packet;
	unsigned index;

	packet = calloc(1, sizeof(*packet));
	packet->storage = calloc(1, 4096);
	packet->data = packet->storage + headroom;
	packet->capacity = 4096;
	for (index = 0; index < 64U; index++) {
		if (packet_set[index] == NULL) {
			packet_set[index] = packet;
			packets_live++;
			return packet;
		}
	}
	printf("FAIL: the test holds too many packets\n");
	exit(1);
}

struct packet_buf *
packet_buf_alloc_for(
	size_t headroom,
	size_t length,
	unsigned flags,
	int *error)
{
	if (flags != PACKET_BUF_ALLOC_RECEIVE || length > 1518U)
		violation("a receive packet of the wrong class or length");
	if (packet_fail) {
		*error = ENOMEM;
		return NULL;
	}
	return make_packet(headroom);
}

void *
packet_buf_append(
	struct packet_buf *packet,
	size_t length)
{
	void *end;

	end = packet->data + packet->length;
	packet->length += length;
	return end;
}

void
packet_buf_free(
	struct packet_buf *packet)
{
	if (spin_depth != 0)
		violation("a packet freed under a spinlock");
	forget_packet(packet);
}

void
net_device_receive(
	struct net_device *device,
	struct packet_buf *packet)
{
	(void)device;
	if (spin_depth != 0)
		violation("a frame passed up under a spinlock");
	if (delivered_count < FRAMES_MAX) {
		delivered[delivered_count].length = packet->length;
		memcpy(delivered[delivered_count].bytes, packet->data, packet->length);
	}
	delivered_count++;
	forget_packet(packet);
	if (on_receive != NULL)
		on_receive();
}

/* ----------------------------------------------------------- device tree */

static void
put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
token(
	uint32_t value)
{
	put_be32(structure + structure_length, value);
	structure_length += 4U;
}

static void
bytes_padded(
	const void *data,
	uint32_t length)
{
	memcpy(structure + structure_length, data, length);
	structure_length += length;
	while ((structure_length & 3U) != 0)
		structure[structure_length++] = 0;
}

static void
begin_node(
	const char *name)
{
	token(1U);
	bytes_padded(name, (uint32_t)strlen(name) + 1U);
}

static void
end_node(
	void)
{
	token(2U);
}

static void
property(
	const char *name,
	const void *data,
	uint32_t length)
{
	uint32_t offset;

	offset = strings_length;
	strcpy(strings + strings_length, name);
	strings_length += (uint32_t)strlen(name) + 1U;
	token(3U);
	token(length);
	token(offset);
	bytes_padded(data, length);
}

static void
cells(
	const char *name,
	const uint32_t *values,
	unsigned count)
{
	uint8_t data[32];
	unsigned index;

	for (index = 0; index < count; index++)
		put_be32(data + index * 4U, values[index]);
	property(name, data, count * 4U);
}

static void
cell(
	const char *name,
	uint32_t value)
{
	cells(name, &value, 1U);
}

static void
build_tree(
	const struct tree_options *options)
{
	uint32_t reg[4];
	uint32_t total;
	uint32_t structure_offset;
	uint32_t strings_offset;
	int error;

	structure_length = 0;
	strings_length = 0;
	begin_node("");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	begin_node("soc");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	property("ranges", "", 0);
	if (options->coherence == COHERENCE_NONCOHERENT)
		property("dma-noncoherent", "", 0);
	if (options->coherence == COHERENCE_COHERENT)
		property("dma-coherent", "", 0);
	if (options->node) {
		begin_node("ethernet@10040000");
		property("compatible", "lumiere,mp1-gmac", 17U);
		reg[0] = 0;
		reg[1] = (uint32_t)NODE_ADDRESS;
		reg[2] = 0;
		reg[3] = NODE_SIZE;
		cells("reg", reg, 4U);
		cell("interrupts", 3U);
		if (options->mac != NULL)
			property("local-mac-address", options->mac, 6U);
		if (options->disabled)
			property("status", "disabled", 9U);
		else
			property("status", "okay", 5U);
		end_node();
	}
	end_node();
	end_node();
	token(9U);

	structure_offset = 40U + 16U;
	strings_offset = structure_offset + structure_length;
	total = strings_offset + strings_length;
	memset(blob, 0, sizeof(blob));
	put_be32(blob + 0, 0xd00dfeedU);
	put_be32(blob + 4, total);
	put_be32(blob + 8, structure_offset);
	put_be32(blob + 12, strings_offset);
	put_be32(blob + 16, 40U);
	put_be32(blob + 20, 17U);
	put_be32(blob + 24, 16U);
	put_be32(blob + 32, strings_length);
	put_be32(blob + 36, structure_length);
	memcpy(blob + structure_offset, structure, structure_length);
	memcpy(blob + strings_offset, strings, strings_length);
	error = drv_fdt_open(&tree, blob, total);
	if (error != 0) {
		printf("FAIL: the test's tree is bad (%d)\n", error);
		exit(1);
	}
}

/* The board's tree: enabled, not coherent. */
static struct tree_options
board_tree(
	void)
{
	struct tree_options options;

	memset(&options, 0, sizeof(options));
	options.node = 1;
	options.coherence = COHERENCE_NONCOHERENT;
	return options;
}

static int
attach_tree(
	const struct tree_options *options)
{
	build_tree(options);
	return drv_mp1_ethernet_attach(&tree, 0);
}

/* ------------------------------------------------------------- helpers */

static uint32_t random_state = 12345U;

static uint32_t
next_random(
	void)
{
	random_state = random_state * 1103515245U + 12345U;
	return random_state >> 8;
}

static void
make_frame(
	uint8_t *frame,
	size_t length,
	unsigned serial)
{
	size_t index;

	for (index = 0; index < length; index++)
		frame[index] = (uint8_t)next_random();
	if (length >= 16) {
		frame[14] = (uint8_t)serial;
		frame[15] = (uint8_t)(serial >> 8);
	}
}

/* Takes the interrupts the line holds up. */
static void
deliver(
	void)
{
	unsigned rounds;

	for (rounds = 0; rounds < 10U; rounds++) {
		if (irq_masked || (mac.irq_status & mac.irq_enable) == 0)
			return;
		handler(3, 1, handler_argument);
	}
	violation("an interrupt that never stops");
}

/* The interrupt and the worker's poll, as long as the worker is woken. */
static unsigned
poll_all(
	unsigned budget)
{
	unsigned count;
	unsigned total;
	unsigned rounds;

	total = 0;
	for (rounds = 0; rounds < 100U; rounds++) {
		deliver();
		count = interface->ops->poll_receive(interface, budget);
		total += count;
		if (count < budget)
			break;
	}
	return total;
}

/* Attaches and opens with the model's heads where the scenario wants them. */
static void
open_at(
	unsigned tx_head,
	unsigned rx_head)
{
	struct tree_options options;
	int error;

	mac.tx_head = tx_head;
	mac.rx_head = rx_head;
	mac.tx_tail = tx_head;
	mac.rx_tail = rx_head;
	options = board_tree();
	error = attach_tree(&options);
	check(error == 0, "attach succeeds");
	error = interface->ops->open(interface);
	check(error == 0, "open succeeds");
	check(carrier == 1, "carrier on after open");
	check(irq_masked == 0, "the interrupt is delivered after open");
}

static int
send_frame(
	const uint8_t *frame,
	size_t length)
{
	struct packet_buf *packet;

	packet = make_packet(64);
	memcpy(packet->data, frame, length);
	packet->length = length;
	return interface->ops->transmit(interface, packet);
}

/* What a sent frame must be: the bytes, padded to 60 with zeros. */
static int
sent_matches(
	const struct frame_record *record,
	const uint8_t *frame,
	size_t length)
{
	size_t index;
	size_t expected;

	expected = length < 60U ? 60U : length;
	if (record->length != expected)
		return 0;
	if (memcmp(record->bytes, frame, length) != 0)
		return 0;
	for (index = length; index < expected; index++) {
		if (record->bytes[index] != 0)
			return 0;
	}
	return 1;
}

/* Sends and receives count frames, checking contents and order. */
static void
traffic(
	unsigned count)
{
	static uint8_t frames[4][2048];
	uint8_t frame[2048];
	struct wire_damage *none;
	unsigned start_sent;
	unsigned start_delivered;
	unsigned index;
	size_t length;
	int good_send;
	int good_receive;
	int error;

	none = NULL;
	start_sent = sent_count;
	start_delivered = delivered_count;
	good_send = 1;
	good_receive = 1;
	for (index = 0; index < count; index++) {
		length = 14U + next_random() % 1505U;
		make_frame(frames[index % 4], length, index);
		error = send_frame(frames[index % 4], length);
		if (error != 0)
			good_send = 0;
		(void)poll_all(64);
		if (sent_count != start_sent + index + 1U ||
		    !sent_matches(&sent[start_sent + index], frames[index % 4], length))
			good_send = 0;

		length = 60U + next_random() % 1455U;
		make_frame(frame, length, index);
		if (!wire_receive(frame, length, none))
			good_receive = 0;
		(void)poll_all(64);
		if (delivered_count != start_delivered + index + 1U ||
		    delivered[start_delivered + index].length != length ||
		    memcmp(delivered[start_delivered + index].bytes, frame, length) != 0)
			good_receive = 0;
	}
	check(good_send, "every frame is sent, in order, as it was");
	check(good_receive, "every frame is received, in order, as it was");
	check(violations == 0, "no rule is broken by the traffic");
}

/* ------------------------------------------------------------- scenarios */

static void
scenario_crc(
	void)
{
	static uint8_t data[1600];
	size_t length;
	size_t index;
	int good;

	build_crc_table();
	check(frame_crc((const uint8_t *)"123456789", 9) == 0xcbf43926U, "the check value of 123456789");
	good = 1;
	for (length = 0; length <= 1522U; length++) {
		for (index = 0; index < length; index++)
			data[index] = (uint8_t)next_random();
		if (frame_crc(data, length) != model_crc(data, length))
			good = 0;
	}
	check(good, "every length from 0 to 1522 agrees with the bitwise sequence");
}

static void
scenario_no_node(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	options.node = 0;
	error = attach_tree(&options);
	check(error == ENOENT, "no node is ENOENT");
	check(log_lines == 0 && maps == 0 && writes_total == 0, "nothing is logged, mapped or written");
}

static void
scenario_disabled(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	options.disabled = 1;
	error = attach_tree(&options);
	check(error == ENOENT, "a disabled node is ENOENT");
	check(log_lines == 0 && maps == 0 && writes_total == 0, "nothing is logged, mapped or written");
}

static void
absent_case(
	uint32_t value)
{
	struct tree_options options;
	int error;

	control_absent = 1;
	absent_value = value;
	options = board_tree();
	error = attach_tree(&options);
	check(error == ENODEV, "an absent MAC is ENODEV");
	check(writes_total == 0 && dma_devices == 0, "nothing is written or allocated");
	check(unmaps == maps && irq_registered == 0, "the mapping is dropped and no handler stays");
	check(log_lines == 1, "one line is logged");
}

static void
scenario_absent(
	void)
{
	absent_case(0xdeadbeefU);
}

static void
scenario_absent_ones(
	void)
{
	absent_case(0xffffffffU);
}

static void
refused_case(
	int coherence)
{
	struct tree_options options;
	int error;

	alias_present = 0;
	options = board_tree();
	options.coherence = coherence;
	error = attach_tree(&options);
	check(error == ENOTSUP, "without an uncached alias the attach is ENOTSUP");
	check(dma_coherent_wanted == 0, "the DMA device was not coherent");
	check(log_lines == 1 && strcmp(log_text, "mp1-ethernet: no uncached memory for the rings; the interface is off\n") == 0,
	      "exactly the one line is logged");
	check(writes_total == 2 && writes_control == 1 && control_log[0] == 0xb8U && writes_irq_enable == 1 && mac.irq_enable == 0,
	      "the only register writes are CTRL=0xB8 and IRQ_EN=0");
	check(dma_devices == 1 && dma_destroys == 1 && frees == block_count, "everything allocated is given back");
	check(unmaps == maps && irq_registered == 0 && interface_created == 0, "nothing stays behind");
}

static void
scenario_noncoherent_no_alias(
	void)
{
	refused_case(COHERENCE_NONCOHERENT);
}

static void
scenario_no_property(
	void)
{
	refused_case(COHERENCE_NONE);
}

static void
scenario_coherent_parent(
	void)
{
	struct tree_options options;
	int error;

	alias_present = 0;
	options = board_tree();
	options.coherence = COHERENCE_COHERENT;
	error = attach_tree(&options);
	check(error == 0, "a coherent /soc attaches without an alias");
	check(dma_coherent_wanted == 1, "the DMA device is coherent");
}

static void
scenario_out_of_reach(
	void)
{
	struct tree_options options;
	int error;

	device_base = FAR_DEVICE_BASE;
	options = board_tree();
	error = attach_tree(&options);
	check(error != 0, "a buffer above DDR refuses the attach");
	check(dma_destroys == 1 && frees == block_count && block_count == 4, "nothing is leaked");
	check(irq_registered == 0 && interface_created == 0 && unmaps == maps, "nothing stays behind");
}

static void
scenario_interface(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	error = attach_tree(&options);
	check(error == 0, "attach succeeds");
	check(strcmp(interface->name, "en0") == 0, "the name is en0");
	check(interface->mtu == 1500 && interface->mtu_max == 1500, "the MTU is 1500 and fixed");
	check(interface->flags == (NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST), "the flags");
	check(interface->link_mbps == 1000, "the link is 1000 Mbps");
	check(dma_coherent_wanted == 0 && block_count == 4, "uncached rings and buffers");
	check(threads_started == 1 && irq_masked == 1, "a service thread, and no interrupt yet");
	check(mac.control == 0xb8U && mac.irq_enable == 0, "the MAC is left stopped");
	error = drv_mp1_ethernet_attach(&tree, 0);
	check(error == EALREADY, "a second attach is EALREADY");
}

static void
scenario_mac_node(
	void)
{
	static const uint8_t address[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	struct tree_options options;
	int error;

	options = board_tree();
	options.mac = address;
	error = attach_tree(&options);
	check(error == 0, "attach succeeds");
	check(memcmp(interface->hwaddr, address, 6) == 0 && interface->hwaddr_len == 6, "the node's address");
	check(strstr(log_text, "random one") == NULL, "no word of a random address");
	error = interface->ops->open(interface);
	check(error == 0, "open succeeds");
	check(mac.mac_low == 0x22334455U && mac.mac_high == 0x80000211U, "MAC_LO and MAC_HI");
}

static void
scenario_mac_random(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	error = attach_tree(&options);
	check(error == 0, "attach succeeds");
	check((interface->hwaddr[0] & 1U) == 0 && (interface->hwaddr[0] & 2U) != 0, "unicast and locally administered");
	check(interface->hwaddr[1] == 0x55, "the random bytes are used");
	check(strstr(log_text, "which another board may have too") != NULL, "the log says the address may clash");
	error = interface->ops->open(interface);
	check(error == 0, "open succeeds");
	check(mac.mac_high == (0x80000000U | ((uint32_t)interface->hwaddr[0] << 8) | interface->hwaddr[1]), "MAC_HI matches");
}

static void
heads_case(
	unsigned head,
	unsigned rx_head)
{
	open_at(head, rx_head);
	traffic(600);
	check(mac.tx_head == ((head + 600U) & 255U), "the transmit head went round from where it was");
}

static void
scenario_head_0(
	void)
{
	heads_case(0, 0);
}

static void
scenario_head_1(
	void)
{
	heads_case(1, 1);
}

static void
scenario_head_200(
	void)
{
	heads_case(200, 200);
}

static void
scenario_head_255(
	void)
{
	heads_case(255, 255);
}

static void
scenario_head_apart(
	void)
{
	heads_case(77, 154);
}

static void
scenario_tx_sizes(
	void)
{
	static const size_t accepted[] = { 14, 59, 60, 1514, 1518 };
	static const size_t refused[] = { 13, 1519 };
	uint8_t frame[2048];
	unsigned index;
	unsigned before;
	int error;

	open_at(5, 9);
	for (index = 0; index < 5; index++) {
		make_frame(frame, accepted[index], index);
		before = sent_count;
		error = send_frame(frame, accepted[index]);
		check(error == 0 && sent_count == before + 1U, "a frame of an accepted size is sent");
		check(sent_matches(&sent[before], frame, accepted[index]), "as it was, padded to 60 with zeros");
		check(packets_live == 0, "the packet is given back once");
		(void)poll_all(64);
	}
	for (index = 0; index < 2; index++) {
		make_frame(frame, refused[index], index);
		before = sent_count;
		error = send_frame(frame, refused[index]);
		check(error == EMSGSIZE && sent_count == before, "a frame of a wrong size is EMSGSIZE");
		check(packets_live == 0, "the packet is given back once");
	}
	check(interface->ops->transmit(interface, NULL) == EINVAL, "no packet is EINVAL");
	interface->ops->close(interface);
	make_frame(frame, 100, 1);
	error = send_frame(frame, 100);
	check(error == ENETDOWN && packets_live == 0, "a closed interface is ENETDOWN and takes the packet");
}

static void
scenario_tx_full(
	void)
{
	static uint8_t frames[65][200];
	unsigned index;
	int error;
	int good;

	open_at(250, 3);
	tx_stalled = 1;
	good = 1;
	for (index = 0; index < 65U; index++) {
		make_frame(frames[index], 200, index);
		error = send_frame(frames[index], 200);
		if (index < 64U && error != 0)
			good = 0;
		if (index == 64U && error != ENOBUFS)
			good = 0;
	}
	check(good, "64 frames are taken and the 65th is ENOBUFS");
	check(packets_live == 0, "every packet is given back");
	tx_stalled = 0;
	model_run_transmit();
	check(sent_count == 64U, "the 64 frames go out");
	good = 1;
	for (index = 0; index < 64U; index++) {
		if (!sent_matches(&sent[index], frames[index], 200))
			good = 0;
	}
	check(good, "none was overwritten");
	error = send_frame(frames[64], 200);
	check(error == 0 && sent_count == 65U, "the ring takes frames again");
}

static void
scenario_tx_error(
	void)
{
	uint8_t frame[100];

	open_at(0, 0);
	make_frame(frame, 100, 1);
	tx_error_next = 1;
	check(send_frame(frame, 100) == 0, "the frame is taken");
	(void)poll_all(64);
	check(tx_errors_reported == 1, "a failed frame is counted once");
	(void)poll_all(64);
	check(tx_errors_reported == 1, "and not again");
}

static void
receive_one_good(
	unsigned serial)
{
	uint8_t frame[300];
	unsigned before;

	make_frame(frame, 300, serial);
	before = delivered_count;
	check(wire_receive(frame, 300, NULL) == 1, "the next frame is accepted by the MAC");
	(void)poll_all(64);
	check(delivered_count == before + 1U && delivered[before].length == 300 &&
	      memcmp(delivered[before].bytes, frame, 300) == 0, "the next frame arrives");
}

static void
scenario_rx_bad_fcs(
	void)
{
	uint8_t frame[500];
	struct wire_damage damage;

	open_at(10, 20);
	make_frame(frame, 500, 1);
	memset(&damage, 0, sizeof(damage));
	damage.flip_bit = 0;
	damage.drop_byte = -1;
	check(wire_receive(frame, 500, &damage) == 1, "the MAC writes a frame with a bad bit");
	(void)poll_all(64);
	damage.flip_bit = -1;
	damage.drop_byte = 250;
	check(wire_receive(frame, 500, &damage) == 1, "the MAC writes a frame with a byte missing");
	(void)poll_all(64);
	check(delivered_count == 0, "neither is passed up");
	check(mp1_ethernet_state.bad_fcs == 2 && interface->rx_errors == 2 && interface->rx_dropped == 2,
	      "both are counted as bad, errored and dropped");
	check(packets_live == 0, "their packets are given back");
	check(log_lines >= 2 && strstr(log_text, "received frames were damaged") != NULL, "the damage is reported");
	receive_one_good(3);
}

static void
scenario_rx_bad_length(
	void)
{
	static uint8_t frame[3000];
	struct wire_damage damage;
	unsigned lines;

	open_at(0, 100);
	memset(&damage, 0, sizeof(damage));
	damage.flip_bit = -1;
	damage.drop_byte = -1;
	make_frame(frame, 59, 1);
	check(wire_receive(frame, 59, &damage) == 1, "a 63-byte frame");
	make_frame(frame, 1519, 2);
	check(wire_receive(frame, 1519, &damage) == 1, "a 1523-byte frame");
	make_frame(frame, 3000, 3);
	check(wire_receive(frame, 3000, &damage) == 1, "a frame cut at 2048");
	damage.ok_status = 1;
	check(wire_receive(frame, 3000, &damage) == 1, "a 2048-byte frame with an OK status");
	damage.ok_status = 0;
	damage.bad_status = 1;
	make_frame(frame, 100, 4);
	check(wire_receive(frame, 100, &damage) == 1, "a frame with a CRC error status");
	lines = log_lines;
	(void)poll_all(64);
	check(delivered_count == 0, "none is passed up");
	check(mp1_ethernet_state.bad_length == 3, "three of a bad length");
	check(mp1_ethernet_state.bad_status == 2, "two of a bad status");
	check(interface->rx_errors == 5 && interface->rx_dropped == 5, "all errored and dropped");
	check(packets_live == 0 && log_lines == lines, "no packet kept and nothing logged");
	receive_one_good(5);
	interface->ops->close(interface);
	check(strstr(log_text, "en0: MAC sent 0, received 6, CRC errors 7, dropped 0; bad length 3, bad status 2, empty interrupts 0\n") != NULL,
	      "close writes the counts");
}

static void
scenario_rx_no_packet(
	void)
{
	uint8_t frame[100];

	open_at(0, 0);
	make_frame(frame, 100, 1);
	packet_fail = 1;
	check(wire_receive(frame, 100, NULL) == 1, "the MAC writes the frame");
	(void)poll_all(64);
	check(delivered_count == 0 && interface->rx_dropped == 1 && interface->rx_errors == 0, "dropped, not errored");
	packet_fail = 0;
	receive_one_good(2);
}

static void
scenario_rx_full(
	void)
{
	static uint8_t frames[256][128];
	unsigned index;
	unsigned accepted;
	int good;

	open_at(30, 140);
	accepted = 0;
	for (index = 0; index < 256U; index++) {
		make_frame(frames[index], 128, index);
		accepted += (unsigned)wire_receive(frames[index], 128, NULL);
	}
	check(accepted == 255U && model_rx_dropped == 1, "255 frames fit and the next is dropped");
	(void)poll_all(64);
	check(delivered_count == 255U, "all 255 are passed up");
	good = 1;
	for (index = 0; index < 255U; index++) {
		if (delivered[index].length != 128 || memcmp(delivered[index].bytes, frames[index], 128) != 0)
			good = 0;
	}
	check(good, "in order and unchanged");
	receive_one_good(7);
}

static void
scenario_reserve(
	void)
{
	uint8_t frame[100];
	struct mp1_ethernet_descriptor *descriptor;
	uint32_t consumer;
	unsigned index;
	int good;

	open_at(0, 200);
	good = 1;
	for (index = 0; index < 600U; index++) {
		consumer = mp1_ethernet_state.rx_consumer;
		make_frame(frame, 100, index);
		(void)wire_receive(frame, 100, NULL);
		deliver();
		(void)interface->ops->poll_receive(interface, 1);
		descriptor = model_descriptor(mac.rx_base_low, (consumer + 255U) & 255U);
		if ((descriptor->control & 0x80000000U) == 0 || mac.rx_tail != (consumer & 255U))
			good = 0;
		(void)poll_all(64);
	}
	check(good, "the descriptor kept back is armed, and the tail moves to the one just taken");
}

static void
scenario_irq(
	void)
{
	uint8_t frame[100];
	unsigned writes;
	unsigned scheduled;
	unsigned index;

	open_at(0, 0);
	writes = writes_total;
	scheduled = schedules;
	handler(3, 1, handler_argument);
	check(eois == 1 && writes_total == writes && schedules == scheduled, "an empty interrupt is only an EOI");
	make_frame(frame, 100, 1);
	(void)wire_receive(frame, 100, NULL);
	handler(3, 1, handler_argument);
	check(mac.irq_enable == 0x10U && schedules == scheduled + 1U, "a frame holds the frame interrupts off");
	for (index = 0; index < 5U; index++)
		(void)wire_receive(frame, 100, NULL);
	(void)interface->ops->poll_receive(interface, 3);
	check(mac.irq_enable == 0x10U, "a poll that used its budget leaves them off");
	(void)interface->ops->poll_receive(interface, 16);
	check(mac.irq_enable == 0x13U, "a drained ring turns them on again");
	mac.irq_status |= 0x10U;
	handler(3, 1, handler_argument);
	check(mac.irq_enable == 0 && mp1_ethernet_state.needs_restart, "a DMA error leaves no interrupt on");
	(void)interface->ops->poll_receive(interface, 16);
	check(mac.irq_enable == 0, "and the poll does not turn them on again");
	interface->ops->close(interface);
	check(strstr(log_text, "empty interrupts 1\n") != NULL, "the empty interrupt is counted in the close's line");
}

static void
close_now(
	void)
{
	on_receive = NULL;
	interface->ops->close(interface);
}

static void
scenario_close_in_poll(
	void)
{
	uint8_t frame[100];
	unsigned index;

	open_at(0, 0);
	make_frame(frame, 100, 1);
	for (index = 0; index < 8U; index++)
		(void)wire_receive(frame, 100, NULL);
	deliver();
	on_receive = close_now;
	(void)interface->ops->poll_receive(interface, 64);
	check(delivered_count == 1, "the poll stops at the close");
	check(mac.irq_enable == 0, "IRQ_EN stays 0 after the close");
	check(carrier == 0 && irq_masked == 1, "carrier off and masked");
}

static void
scenario_reopen(
	void)
{
	uint8_t frame[200];
	unsigned index;
	unsigned before;
	int error;

	open_at(120, 250);
	traffic(10);
	make_frame(frame, 200, 1);
	for (index = 0; index < 6U; index++)
		(void)wire_receive(frame, 200, NULL);
	inflight_rx = 1;
	control_log_count = 0;
	interface->ops->close(interface);
	check(carrier == 0 && mac.control == 0xb8U && mac.irq_enable == 0, "close stops the MAC");
	before = delivered_count;
	error = interface->ops->open(interface);
	check(error == 0, "a reopen succeeds");
	check(control_log_count >= 2 && control_log[control_log_count - 1U] == 0xbbU, "started without a reset");
	(void)poll_all(64);
	check(delivered_count == before, "no frame from before the close is passed up");
	traffic(300);
}

static void
scenario_dma_error(
	void)
{
	uint8_t frame[100];

	open_at(40, 50);
	traffic(5);
	tx_stalled = 1;
	make_frame(frame, 100, 1);
	check(send_frame(frame, 100) == 0, "a frame waits on the ring");
	mac.irq_status |= 0x10U;
	handler(3, 1, handler_argument);
	tx_stalled = 0;
	service_once(&mp1_ethernet_state);
	check(strstr(log_text, "a DMA error, restarting") != NULL, "the restart is logged");
	check(strstr(log_text, "en0: MAC sent 5, received 5, CRC errors 7, dropped 0;") != NULL, "and the counts with it");
	check(tx_errors_reported == 1, "the frame left on the ring is counted as a send error");
	check(mac.control == 0xbbU && mac.irq_enable == 0x13U, "the MAC runs again");
	traffic(300);
}

static void
scenario_head_jump(
	void)
{
	uint8_t frame[100];

	open_at(0, 0);
	tx_stalled = 1;
	make_frame(frame, 100, 1);
	(void)send_frame(frame, 100);
	mac.tx_head = (mac.tx_head + 5U) & 255U;
	service_once(&mp1_ethernet_state);
	check(strstr(log_text, "the transmit head is out of range, restarting") != NULL, "a head past the frames restarts");
	tx_stalled = 0;
	traffic(100);
}

static void
scenario_stall(
	void)
{
	uint8_t frame[100];
	uint64_t start;
	unsigned rounds;

	open_at(0, 0);
	tx_stalled = 1;
	make_frame(frame, 100, 1);
	(void)send_frame(frame, 100);
	start = now_us;
	for (rounds = 0; rounds < 200U && strstr(log_text, "stalled") == NULL; rounds++) {
		now_us += 20000U;
		service_once(&mp1_ethernet_state);
	}
	check(strstr(log_text, "the transmitter stalled, restarting") != NULL, "a stall restarts the MAC");
	check(now_us - start >= 2000000U && now_us - start <= 2100000U, "after two seconds");
	tx_stalled = 0;
	traffic(100);
}

static void
dma_error_once(
	void)
{
	mac.irq_status |= 0x10U;
	handler(3, 1, handler_argument);
	service_once(&mp1_ethernet_state);
}

static void
scenario_restart_limit(
	void)
{
	uint8_t frame[100];
	unsigned index;

	open_at(0, 0);
	for (index = 0; index < 3U; index++)
		dma_error_once();
	check(!mp1_ethernet_state.dead && carrier == 1, "three restarts in a minute are taken");
	now_us += 61000000U;
	for (index = 0; index < 3U; index++)
		dma_error_once();
	check(!mp1_ethernet_state.dead, "a later window counts anew");
	dma_error_once();
	check(mp1_ethernet_state.dead && carrier == 0, "the fourth in a minute gives the interface up");
	check(mac.control == 0xb8U && mac.irq_enable == 0, "the MAC is stopped");
	make_frame(frame, 100, 1);
	check(send_frame(frame, 100) == ENETDOWN, "transmit is ENETDOWN");
	interface->ops->close(interface);
	check(interface->ops->open(interface) == EIO, "the next open is EIO");
	check(frees == 0, "the memory is kept");
}

static void
scenario_busy_stuck(
	void)
{
	static uint8_t snapshot[AREA_BYTES];
	uint8_t frame[100];
	uint64_t start;
	unsigned control_writes;

	open_at(0, 0);
	busy_stuck = 1;
	start = now_us;
	memcpy(snapshot, area, area_used);
	interface->ops->close(interface);
	check(now_us - start >= 20000U && now_us - start <= 21000U, "given up after 20 ms");
	check(mp1_ethernet_state.dead && carrier == 0, "dead with the carrier off");
	check(strstr(log_text, "the DMA did not stop") != NULL, "it is logged");
	check(frees == 0 && dma_destroys == 0, "no memory is given back");
	control_writes = writes_control;
	check(interface->ops->open(interface) == EIO, "the next open is EIO");
	make_frame(frame, 100, 1);
	check(send_frame(frame, 100) == ENETDOWN, "transmit is ENETDOWN");
	(void)interface->ops->poll_receive(interface, 16);
	service_once(&mp1_ethernet_state);
	interface->ops->close(interface);
	check(writes_control == control_writes, "the MAC is not written again");
	check(memcmp(snapshot, area, area_used) == 0, "the memory is not touched again");
}

static void
scenario_open_stuck(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	error = attach_tree(&options);
	check(error == 0, "attach succeeds");
	busy_stuck = 1;
	error = interface->ops->open(interface);
	check(error == EIO && mp1_ethernet_state.dead, "an open of a busy MAC is EIO");
	check(carrier == 0 && frees == 0, "no carrier, no memory given back");
}

static void
scenario_lost_interrupt(
	void)
{
	uint8_t frame[100];
	unsigned scheduled;

	open_at(0, 0);
	irq_masked = 1;
	make_frame(frame, 100, 1);
	(void)wire_receive(frame, 100, NULL);
	scheduled = schedules;
	service_once(&mp1_ethernet_state);
	check(schedules == scheduled + 1U, "the service wakes the worker");
	(void)interface->ops->poll_receive(interface, 16);
	check(delivered_count == 1, "the frame arrives without an interrupt");
}

static int hook_fired;
static int hook_transmit_error;

/* At the restart's closing of the gate: a DMA error arrives, and a frame is sent. */
static void
error_in_restart(
	void)
{
	uint8_t frame[100];

	if (mp1_ethernet_state.opened || mp1_ethernet_state.needs_restart)
		return;
	unlock_hook = NULL;
	hook_fired = 1;
	mac.irq_status |= 0x10U;
	handler(3, 1, handler_argument);
	make_frame(frame, 100, 9);
	hook_transmit_error = send_frame(frame, 100);
}

static unsigned
occurrences(
	const char *what)
{
	const char *at;
	unsigned count;

	count = 0;
	for (at = strstr(log_text, what); at != NULL; at = strstr(at + 1, what))
		count++;
	return count;
}

/*
 * The restart is for a head out of range, so the DMA error's interrupt is still
 * on while it gets under way.
 */
static void
scenario_restart_gap(
	void)
{
	uint8_t frame[100];

	open_at(0, 0);
	tx_stalled = 1;
	make_frame(frame, 100, 1);
	(void)send_frame(frame, 100);
	mac.tx_head = (mac.tx_head + 5U) & 255U;
	unlock_hook = error_in_restart;
	service_once(&mp1_ethernet_state);
	unlock_hook = NULL;
	check(hook_fired, "a DMA error arrived while the restart was under way");
	check(hook_transmit_error == ENOBUFS, "a frame sent during the restart is ENOBUFS");
	service_once(&mp1_ethernet_state);
	service_once(&mp1_ethernet_state);
	check(occurrences(", restarting") == 1 && mp1_ethernet_state.restart_count == 1, "the MAC is restarted once");
	check(mac.control == 0xbbU && mac.irq_enable == 0x13U, "and runs");
	tx_stalled = 0;
	traffic(20);
}

static void
scenario_slow_look(
	void)
{
	open_at(0, 0);
	slow_status = 1;
	interface->ops->close(interface);
	check(slow_status == 0, "a look was followed by a long wait");
	check(!mp1_ethernet_state.dead && strstr(log_text, "did not stop") == NULL, "a DMA that stopped is not given up on");
	check(interface->ops->open(interface) == 0, "and the interface opens again");
}

static void
scenario_attach_busy(
	void)
{
	struct tree_options options;
	uint64_t start;
	int error;

	busy_stuck = 1;
	options = board_tree();
	start = now_us;
	error = attach_tree(&options);
	check(error == EBUSY, "a MAC that stays busy at the attach is EBUSY");
	check(now_us - start >= 20000U && now_us - start <= 21000U, "after 20 ms");
	check(dma_devices == 0 && block_count == 0, "no memory is taken");
	check(log_lines == 1 && strstr(log_text, "the DMA did not stop") != NULL, "one line is logged");
	check(writes_total == 2 && control_log[0] == 0xb8U && mac.irq_enable == 0, "the only writes are CTRL=0xB8 and IRQ_EN=0");
	check(unmaps == maps && irq_registered == 0 && interface_created == 0, "nothing stays behind");
}

static void
scenario_attach_waits(
	void)
{
	struct tree_options options;
	int error;

	mac.control = 0xbbU;
	options = board_tree();
	error = attach_tree(&options);
	check(error == 0, "a MAC left running is stopped, waited for and attached");
	check(busy_reads_left == 0, "after it was idle");
}

static void
failed_attach_left_nothing(
	void)
{
	check(threads_started == 0, "no thread runs");
	check(irq_registered == 0 && unmaps == maps && interface == NULL, "no handler, mapping or interface stays");
	check(frees == block_count && dma_destroys == dma_devices, "all the memory is given back");
}

static void
scenario_thread_fails(
	void)
{
	struct tree_options options;
	int error;

	thread_fails = 1;
	options = board_tree();
	error = attach_tree(&options);
	check(error == ENOMEM && interface_created == 0, "without the service thread nothing is published");
	check(strstr(log_text, "failed at service thread") != NULL, "it is logged");
	failed_attach_left_nothing();
}

static void
scenario_publish_fails(
	void)
{
	struct tree_options options;
	int error;

	create_fails = 1;
	options = board_tree();
	error = attach_tree(&options);
	check(error == EEXIST, "a failed publication fails the attach");
	check(threads_aborted == 1, "the thread is destroyed unstarted");
	failed_attach_left_nothing();
}

/* The scenarios by name. */
static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "crc", scenario_crc },
	{ "no-node", scenario_no_node },
	{ "disabled", scenario_disabled },
	{ "absent", scenario_absent },
	{ "absent-ones", scenario_absent_ones },
	{ "noncoherent-no-alias", scenario_noncoherent_no_alias },
	{ "no-property", scenario_no_property },
	{ "coherent-parent", scenario_coherent_parent },
	{ "out-of-reach", scenario_out_of_reach },
	{ "interface", scenario_interface },
	{ "mac-node", scenario_mac_node },
	{ "mac-random", scenario_mac_random },
	{ "head-0", scenario_head_0 },
	{ "head-1", scenario_head_1 },
	{ "head-200", scenario_head_200 },
	{ "head-255", scenario_head_255 },
	{ "head-apart", scenario_head_apart },
	{ "tx-sizes", scenario_tx_sizes },
	{ "tx-full", scenario_tx_full },
	{ "tx-error", scenario_tx_error },
	{ "rx-bad-fcs", scenario_rx_bad_fcs },
	{ "rx-bad-length", scenario_rx_bad_length },
	{ "rx-no-packet", scenario_rx_no_packet },
	{ "rx-full", scenario_rx_full },
	{ "reserve", scenario_reserve },
	{ "irq", scenario_irq },
	{ "close-in-poll", scenario_close_in_poll },
	{ "reopen", scenario_reopen },
	{ "dma-error", scenario_dma_error },
	{ "head-jump", scenario_head_jump },
	{ "stall", scenario_stall },
	{ "restart-limit", scenario_restart_limit },
	{ "busy-stuck", scenario_busy_stuck },
	{ "open-stuck", scenario_open_stuck },
	{ "lost-interrupt", scenario_lost_interrupt },
	{ "restart-gap", scenario_restart_gap },
	{ "slow-look", scenario_slow_look },
	{ "attach-busy", scenario_attach_busy },
	{ "attach-waits", scenario_attach_waits },
	{ "thread-fails", scenario_thread_fails },
	{ "publish-fails", scenario_publish_fails },
};

int
main(
	int argc,
	char **argv)
{
	unsigned index;
	unsigned count;

	count = sizeof(scenarios) / sizeof(scenarios[0]);
	if (argc == 2 && strcmp(argv[1], "list") == 0) {
		for (index = 0; index < count; index++)
			printf("%s\n", scenarios[index].name);
		return 0;
	}
	for (index = 0; index < count; index++) {
		if (argc != 2 || strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		sent = calloc(FRAMES_MAX, sizeof(*sent));
		delivered = calloc(FRAMES_MAX, sizeof(*delivered));
		scenarios[index].run();

		check(spin_depth == 0 && mutex_held == 0, "no lock is left held");
		check(packets_live == 0, "no packet is leaked");
		check(violations == 0, "no rule of the MAC is broken");
		free(sent);
		free(delivered);
		free(interface);
		if (failures != 0) {
			printf("%s: FAIL (%d)\n", scenarios[index].name, failures);
			return 1;
		}
		printf("%s: PASS\n", scenarios[index].name);
		return 0;
	}
	fprintf(stderr, "usage: %s list | SCENARIO\n", argv[0]);
	return 2;
}
