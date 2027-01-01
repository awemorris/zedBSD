/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake kernel the host tests of the USB serial drivers run against.
 *
 * It defines the closed list of kernel functions of
 * usb-serial-host-test.h and the USB core and terminal functions the
 * drivers call: a fake USB core (one adapter, control transfers recorded
 * and answered from a queue, transfers held until the test ends them), a
 * fake scheduler (threads made and never run, a clock that only sleeping
 * moves) and a fake terminal layer (what reaches tty_port_ is recorded).
 * usb-serial-host-fake.h tells what a test may ask of it.
 *
 * The USB core's promises that drivers depend on are modelled as the core
 * keeps them: a transfer that ends with a STALL latches its endpoint
 * halted, a transfer to a latched endpoint is refused with EPIPE,
 * drv_usb_endpoint_clear_halt() is refused with EBUSY while any transfer
 * of the endpoint's interface is on the bus, does nothing when the
 * endpoint is not latched, and otherwise sends CLEAR_FEATURE(ENDPOINT_HALT)
 * and unlatches the endpoint.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usb-serial-host-fake.h"

/* The objects of the one adapter the world holds. */
#define FAKE_ENDPOINTS			3U
#define FAKE_INTERFACES			2U
#define FAKE_PENDING_MAX		64U
#define FAKE_STRING_MAX			16U
#define FAKE_STRING_LENGTH		64U
#define FAKE_ANSWER_MAX			32U

/* The bus the adapter is on. */
struct drv_usb_bus {
	/* The bus number the log names. */
	unsigned number;
};

/* One endpoint of the adapter. */
struct drv_usb_endpoint {
	/* The endpoint descriptor the device reports. */
	struct drv_usb_endpoint_descriptor descriptor;

	/* The interface the endpoint belongs to. */
	struct drv_usb_interface *interface;

	/* Nonzero while the endpoint is latched halted. */
	unsigned halted;

	/* The bulk queue depth the driver was granted. */
	unsigned depth;

	/* The submissions made to the endpoint. */
	unsigned submits;

	/* The error every submission returns, 0 for none. */
	int submit_error;
};

/* One interface of the adapter. */
struct drv_usb_interface {
	/* The device the interface is on. */
	struct drv_usb_device *device;

	/* The interface descriptor. */
	struct drv_usb_interface_descriptor descriptor;

	/* The interface's endpoints. */
	struct drv_usb_endpoint *endpoint[FAKE_ENDPOINTS];

	/* How many endpoints the interface has. */
	unsigned endpoint_count;

	/* The driver's record. */
	void *driver_data;
};

/* The active configuration of the adapter. */
struct drv_usb_configuration {
	/* The interfaces of the configuration. */
	struct drv_usb_interface *interface[FAKE_INTERFACES];
};

/* The adapter's device. */
struct drv_usb_device {
	/* The device descriptor the test fills in. */
	struct drv_usb_device_descriptor descriptor;

	/* The bus and the port. */
	struct drv_usb_bus bus;

	/* The host controller's capabilities. */
	unsigned capabilities;

	/* The deepest bulk queue the host controller grants. */
	unsigned queue_limit;

	/* The active configuration. */
	struct drv_usb_configuration configuration;

	/* The interfaces. */
	struct drv_usb_interface interface[FAKE_INTERFACES];

	/* The endpoints, in the order bulk IN, bulk OUT, interrupt IN. */
	struct drv_usb_endpoint endpoint[FAKE_ENDPOINTS];

	/* Whether the interrupt endpoint exists. */
	int has_interrupt;
};

/* One transfer. */
struct drv_usb_urb {
	/* The device and the endpoint the transfer goes to. */
	struct drv_usb_device *device;
	struct drv_usb_endpoint *endpoint;

	/* How the transfer stands. */
	enum drv_usb_urb_status status;

	/* The buffer, the length set up and the length that moved. */
	void *buffer;
	size_t length;
	size_t actual;

	/* The completion callback and its argument. */
	drv_usb_urb_callback_t callback;
	void *argument;

	/* Nonzero while the transfer is on the bus. */
	int pending;

	/* Nonzero for a transfer that never retires. */
	int keep;
};

/* One queued answer to a control transfer. */
struct fake_answer {
	/* The return value. */
	int error;

	/* The bytes an IN transfer returns. */
	uint8_t data[FAKE_CONTROL_DATA_MAX];
	size_t data_length;

	/* The actual length. */
	size_t actual;
};

/* One string descriptor. */
struct fake_string {
	/* Whether the index was set. */
	int set;

	/* The text. */
	char text[FAKE_STRING_LENGTH];
};

/* The terminal of the fake. */
struct tty_port {
	/* What the driver registered. */
	const struct tty_port_ops *ops;
	void *port;

	/* Nonzero after the withdrawal. */
	int withdrawn;
};

/*
 * The state of the world.
 *
 * Everything the fake keeps is here, so fake_reset() can empty it with
 * one assignment of zero and then give back what has to start nonzero.
 */
struct fake_world {
	/* The adapter. */
	struct drv_usb_device device;
	int built;

	/* Memory and transfers, allocations to count or fail. */
	unsigned memory_blocks;
	unsigned urbs;
	unsigned allocations;
	unsigned fail_at;

	/* The transfers on the bus, oldest first. */
	struct drv_usb_urb *pending[FAKE_PENDING_MAX];
	unsigned pending_count;

	/* Halts. */
	int clear_halt_error;
	unsigned clear_halt_calls;

	/* Control transfers. */
	struct fake_control_record control[FAKE_CONTROL_MAX];
	unsigned control_count;
	struct fake_answer answer[FAKE_ANSWER_MAX];
	unsigned answer_head;
	unsigned answer_tail;

	/* Strings. */
	struct fake_string string[FAKE_STRING_MAX];
	unsigned string_reads;
	unsigned string_language;

	/* Claims and the registered driver. */
	unsigned claims;
	unsigned releases;
	int claim_error;
	struct drv_usb_driver *driver;

	/* Threads. */
	unsigned threads_created;
	unsigned threads_started;
	unsigned threads_collected;
	unsigned thread_exit_waits;
	unsigned thread_waits;
	int thread_create_error;
	struct thread *worker;

	/* Time and locks. */
	void (*sleep_hook)(void *);
	void *sleep_hook_argument;
	uint64_t clock;
	unsigned yields;
	unsigned locks_held;

	/* The log. */
	char log[FAKE_LOG_MAX][FAKE_LOG_LINE_MAX];
	unsigned log_count;

	/* The events. */
	struct fake_event event[FAKE_EVENT_MAX];
	unsigned event_count;
	unsigned event_totals[FAKE_EVENT_CHIP + 1];

	/* The terminal. */
	struct tty_port *tp;
	const struct tty_port_ops *tty_ops;
	void *tty_port_pointer;
	struct tty_port_description description;
	char description_driver[32];
	char description_detail[64];
	unsigned registers;
	int register_error;
	unsigned withdraws;
	unsigned releases_tty;
	uint8_t *output;
	size_t output_size;
	size_t output_head;
	size_t output_tail;
	unsigned output_takes;
	size_t room;
	int wants_room;
	int early_script;
	size_t early_room_after;
	uint8_t *received;
	uint8_t *received_error;
	size_t received_count;
	size_t received_capacity;
	struct fake_input_call input_call[FAKE_INPUT_CALL_MAX];
	unsigned input_calls;
	unsigned input_room_calls;
	unsigned modem_last;
	unsigned modem_calls;
};

/* The one world; large, so it is static. */
static struct fake_world fake;

/* The transfers allocated and not yet freed, for the kept ones to be found and for the reset to free. */
static struct drv_usb_urb *fake_all_urbs[FAKE_PENDING_MAX];
static unsigned fake_all_urb_count;

/* The running thread the drivers see; always the test's own thread, so NULL. */
struct thread *curthread;

/* The memory the world's output and received arrays use is the fake's own, outside the count of kern_malloc(). */
static void fake_reset_arrays(void);

/* Stops the test with a message. */
static void
fake_fatal(
	const char *what,
	const char *where)
{
	fprintf(stderr, "usb-serial-host-fake: %s (%s)\n", what, where);
	abort();
}

/* Stops the test when a spin lock is held. */
void
fake_check_unlocked(
	const char *where)
{
	if (fake.locks_held != 0U)
		fake_fatal("called with a spin lock held", where);
}

/* Notes an event. */
static void
fake_note(
	enum fake_event_type type,
	unsigned value)
{
	if (fake.event_count < FAKE_EVENT_MAX) {
		fake.event[fake.event_count].type = type;
		fake.event[fake.event_count].value = value;
		fake.event_count++;
	}
	fake.event_totals[type]++;
}

/* Counts an allocation and tells whether it is the one to fail. */
static int
fake_allocation_fails(void)
{
	fake.allocations++;
	if (fake.fail_at == 0U)
		return 0;

	fake.fail_at--;
	if (fake.fail_at == 0U)
		return 1;
	return 0;
}

/* The endpoint's address. */
static unsigned
fake_endpoint_address(
	const struct drv_usb_endpoint *endpoint)
{
	return endpoint->descriptor.address;
}

/* Gives the default adapter. */
void
fake_adapter_default(
	struct fake_adapter *adapter)
{
	memset(adapter, 0, sizeof(*adapter));
	adapter->in_packet = 64U;
	adapter->out_packet = 64U;
	adapter->interrupt_packet = 10U;
	adapter->has_interrupt = 1;
	adapter->hcd_capabilities = DRV_USB_HCD_CAP_CONCURRENT_URBS | DRV_USB_HCD_CAP_QUEUED_BULK;
	adapter->queue_limit = 2U;
}

/* Empties the world. */
void
fake_reset(void)
{
	/* Transfers, the thread and the terminal a test left behind are freed. */
	while (fake_all_urb_count != 0U) {
		fake_all_urb_count--;
		free(fake_all_urbs[fake_all_urb_count]);
	}
	free(fake.worker);
	free(fake.tp);
	fake_reset_arrays();
	memset(&fake, 0, sizeof(fake));
	fake.room = (size_t)1 << 30;
	curthread = NULL;
}

/* Frees the arrays the world grew. */
static void
fake_reset_arrays(void)
{
	free(fake.output);
	free(fake.received);
	free(fake.received_error);
	fake.output = NULL;
	fake.received = NULL;
	fake.received_error = NULL;
}

/* Sets up one endpoint. */
static void
fake_endpoint_setup(
	struct drv_usb_endpoint *endpoint,
	struct drv_usb_interface *interface,
	uint8_t address,
	uint8_t attributes,
	unsigned packet)
{
	endpoint->interface = interface;
	endpoint->descriptor.length = 7U;
	endpoint->descriptor.descriptor_type = DRV_USB_DESCRIPTOR_ENDPOINT;
	endpoint->descriptor.address = address;
	endpoint->descriptor.attributes = attributes;
	endpoint->descriptor.maximum_packet_size = (uint16_t)packet;
	endpoint->descriptor.interval = 1U;
	endpoint->depth = 1U;
	interface->endpoint[interface->endpoint_count] = endpoint;
	interface->endpoint_count++;
}

/* Puts the adapter in the world. */
void
fake_build(
	const struct fake_adapter *adapter)
{
	struct drv_usb_device *device;
	struct drv_usb_interface *second;
	unsigned index;

	device = &fake.device;
	device->bus.number = 1U;
	device->capabilities = adapter->hcd_capabilities;
	device->queue_limit = adapter->queue_limit;
	device->has_interrupt = adapter->has_interrupt;
	device->descriptor.length = 18U;
	device->descriptor.descriptor_type = DRV_USB_DESCRIPTOR_DEVICE;
	device->descriptor.vendor = 0x067bU;
	device->descriptor.product = 0x2303U;
	device->descriptor.configuration_count = 1U;

	for (index = 0U; index < FAKE_INTERFACES; index++) {
		device->interface[index].device = device;
		device->interface[index].descriptor.length = 9U;
		device->interface[index].descriptor.descriptor_type = DRV_USB_DESCRIPTOR_INTERFACE;
		device->interface[index].descriptor.interface_number = (uint8_t)index;
		device->configuration.interface[index] = &device->interface[index];
	}

	/* Interface 0 has the bulk pair, and the interrupt endpoint unless it is on interface 1. */
	fake_endpoint_setup(&device->endpoint[0], &device->interface[0], 0x81U, 0x02U, adapter->in_packet);
	fake_endpoint_setup(&device->endpoint[1], &device->interface[0], 0x02U, 0x02U, adapter->out_packet);
	if (adapter->has_interrupt) {
		second = &device->interface[0];
		if (adapter->interrupt_on_second_interface)
			second = &device->interface[1];
		fake_endpoint_setup(&device->endpoint[2], second, 0x83U, 0x03U, adapter->interrupt_packet);
	}
	device->interface[0].descriptor.endpoint_count = (uint8_t)device->interface[0].endpoint_count;
	device->interface[1].descriptor.endpoint_count = (uint8_t)device->interface[1].endpoint_count;
	fake.built = 1;
}

/* The adapter's device. */
struct drv_usb_device *
fake_device(void)
{
	return &fake.device;
}

/* An interface of the adapter. */
struct drv_usb_interface *
fake_interface(
	unsigned number)
{
	if (number >= FAKE_INTERFACES)
		return NULL;
	return &fake.device.interface[number];
}

/* The bulk IN endpoint. */
struct drv_usb_endpoint *
fake_bulk_in(void)
{
	return &fake.device.endpoint[0];
}

/* The bulk OUT endpoint. */
struct drv_usb_endpoint *
fake_bulk_out(void)
{
	return &fake.device.endpoint[1];
}

/* The interrupt IN endpoint, or NULL. */
struct drv_usb_endpoint *
fake_interrupt_in(void)
{
	if (!fake.device.has_interrupt)
		return NULL;
	return &fake.device.endpoint[2];
}

/* Moves an endpoint to another interface of the adapter. */
void
fake_endpoint_move(
	struct drv_usb_endpoint *endpoint,
	unsigned number)
{
	struct drv_usb_interface *old;
	struct drv_usb_interface *target;
	unsigned index;
	unsigned found;

	if (number >= FAKE_INTERFACES)
		fake_fatal("interface out of the fake's range", "fake_endpoint_move");

	/* Takes the endpoint out of the interface it is on. */
	old = endpoint->interface;
	found = old->endpoint_count;
	for (index = 0U; index < old->endpoint_count; index++) {
		if (old->endpoint[index] == endpoint)
			found = index;
	}
	if (found == old->endpoint_count)
		fake_fatal("the endpoint is not on its interface", "fake_endpoint_move");
	for (index = found; index + 1U < old->endpoint_count; index++)
		old->endpoint[index] = old->endpoint[index + 1U];
	old->endpoint_count--;
	old->descriptor.endpoint_count = (uint8_t)old->endpoint_count;

	/* Puts it on the other. */
	target = &fake.device.interface[number];
	endpoint->interface = target;
	target->endpoint[target->endpoint_count] = endpoint;
	target->endpoint_count++;
	target->descriptor.endpoint_count = (uint8_t)target->endpoint_count;
}

/* The device descriptor, for the test to fill in. */
struct drv_usb_device_descriptor *
fake_device_descriptor(void)
{
	return &fake.device.descriptor;
}

/* Sets a string. */
void
fake_string_set(
	unsigned index,
	const char *text)
{
	if (index >= FAKE_STRING_MAX)
		fake_fatal("string index out of the fake's range", "fake_string_set");
	snprintf(fake.string[index].text, sizeof(fake.string[index].text), "%s", text);
	fake.string[index].set = 1;
}

/* How often a string was read, and the language of the last read. */
unsigned
fake_string_reads(void)
{
	return fake.string_reads;
}

unsigned
fake_string_last_language(void)
{
	return fake.string_language;
}

/* Changes an endpoint's address, attributes and packet size, so a test can make an interface that lacks an endpoint. */
void
fake_endpoint_describe(
	struct drv_usb_endpoint *endpoint,
	uint8_t address,
	uint8_t attributes,
	unsigned packet)
{
	endpoint->descriptor.address = address;
	endpoint->descriptor.attributes = attributes;
	endpoint->descriptor.maximum_packet_size = (uint16_t)packet;
}

/* Memory. */
void *
kern_malloc(
	size_t size)
{
	void *block;

	if (fake_allocation_fails())
		return NULL;
	block = malloc(size == 0U ? 1U : size);
	if (block != NULL)
		fake.memory_blocks++;
	return block;
}

/* Frees memory. */
void
kern_free(
	void *pointer)
{
	if (pointer == NULL)
		return;
	if (fake.memory_blocks == 0U)
		fake_fatal("freed a block that was not allocated", "kern_free");
	fake.memory_blocks--;
	free(pointer);
}

/* The C runtime. */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	return memcpy(destination, source, count);
}

int
kern_memcmp(
	const void *left,
	const void *right,
	size_t count)
{
	return memcmp(left, right, count);
}

int
kern_strcmp(
	const char *left,
	const char *right)
{
	return strcmp(left, right);
}

int
kern_snprintf(
	char *buffer,
	size_t capacity,
	const char *format,
	...)
{
	va_list arguments;
	int written;

	va_start(arguments, format);
	written = vsnprintf(buffer, capacity, format, arguments);
	va_end(arguments);
	return written;
}

/* Keeps one formatted line of the kernel log. */
static void
log_keep(
	const char *format,
	va_list arguments)
{
	char line[FAKE_LOG_LINE_MAX];
	size_t length;

	vsnprintf(line, sizeof(line), format, arguments);

	/* Drops the line's newline. */
	length = strlen(line);
	if (length != 0U && line[length - 1U] == '\n')
		line[length - 1U] = '\0';
	if (fake.log_count < FAKE_LOG_MAX) {
		memcpy(fake.log[fake.log_count], line, sizeof(line));
		fake.log_count++;
	}
}

/* The kernel log. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	log_keep(format, arguments);
	va_end(arguments);
}

/* A diagnostic line is kept as every line is. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list arguments;

	(void)log_class;
	va_start(arguments, format);
	log_keep(format, arguments);
	va_end(arguments);
}

/* Spin locks. */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	lock->held = 0;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	if (lock->held)
		fake_fatal("a spin lock taken twice", "spin_lock_irqsave");
	lock->held = 1;
	fake.locks_held++;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)enabled;
	if (!lock->held)
		fake_fatal("a spin lock that was not held was released", "spin_unlock_irqrestore");
	lock->held = 0;
	fake.locks_held--;
}

/* Threads. */
int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result)
{
	struct thread *thread;

	fake_check_unlocked("kthread_create");
	if (fake.thread_create_error != 0)
		return fake.thread_create_error;
	thread = calloc(1U, sizeof(*thread));
	if (thread == NULL)
		return ENOMEM;
	thread->state = THREAD_ZOMBIE;
	thread->entry = entry;
	thread->argument = arg;
	thread->priority = priority;
	fake.threads_created++;
	fake.worker = thread;
	fake_note(FAKE_EVENT_THREAD_CREATE, 0U);
	*result = thread;
	return 0;
}

void
thread_start(
	struct thread *thread)
{
	(void)thread;
	fake_check_unlocked("thread_start");
	fake.threads_started++;
	fake_note(FAKE_EVENT_THREAD_START, 0U);
}

int
thread_wait(
	struct thread *thread,
	int *status)
{
	fake_check_unlocked("thread_wait");
	fake.thread_waits++;
	fake_note(FAKE_EVENT_THREAD_WAIT, 0U);
	if (status != NULL)
		*status = 0;
	if (fake.worker == thread)
		fake.worker = NULL;
	free(thread);
	fake.threads_collected++;
	return 0;
}

void
kern_thread_block(void)
{
	fake_check_unlocked("kern_thread_block");
}

void
kern_thread_wakeup(
	struct thread *thread)
{
	thread->wakeups++;
}

void
kern_thread_wait_exit(
	struct thread *thread)
{
	(void)thread;
	fake_check_unlocked("kern_thread_wait_exit");
	fake.thread_exit_waits++;
	fake_note(FAKE_EVENT_THREAD_WAIT_EXIT, 0U);
}

/* Time. */
void
kern_thread_yield(void)
{
	fake_check_unlocked("kern_thread_yield");
	fake.yields++;
}

void
kern_thread_sleep_until(
	uint64_t timeout_tick)
{
	fake_check_unlocked("kern_thread_sleep_until");
	if (timeout_tick > fake.clock)
		fake.clock = timeout_tick;
	if (fake.sleep_hook != NULL)
		fake.sleep_hook(fake.sleep_hook_argument);
}

uint64_t
clock_ticks(void)
{
	return fake.clock;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

unsigned
atomic_raw_load_acquire(
	const volatile unsigned *value)
{
	return *value;
}

/* The USB core: the registry, descriptors and interfaces. */
int
drv_usb_driver_register(
	struct drv_usb_driver *driver)
{
	fake_check_unlocked("drv_usb_driver_register");
	fake.driver = driver;
	return 0;
}

struct drv_usb_device *
drv_usb_interface_device(
	const struct drv_usb_interface *interface)
{
	return interface->device;
}

const struct drv_usb_interface_descriptor *
drv_usb_interface_descriptor(
	const struct drv_usb_interface *interface)
{
	return &interface->descriptor;
}

unsigned
drv_usb_interface_number(
	const struct drv_usb_interface *interface)
{
	return interface->descriptor.interface_number;
}

unsigned
drv_usb_interface_endpoint_count(
	const struct drv_usb_interface *interface)
{
	return interface->endpoint_count;
}

struct drv_usb_endpoint *
drv_usb_interface_endpoint(
	struct drv_usb_interface *interface,
	unsigned n)
{
	if (n >= interface->endpoint_count)
		return NULL;
	return interface->endpoint[n];
}

int
drv_usb_interface_claim(
	struct drv_usb_interface *owner,
	struct drv_usb_interface *target)
{
	(void)owner;
	(void)target;
	fake_check_unlocked("drv_usb_interface_claim");
	fake.claims++;
	return fake.claim_error;
}

int
drv_usb_interface_release(
	struct drv_usb_interface *owner,
	struct drv_usb_interface *target)
{
	(void)owner;
	(void)target;
	fake_check_unlocked("drv_usb_interface_release");
	fake.releases++;
	return 0;
}

int
drv_usb_interface_set_driver_data(
	struct drv_usb_interface *interface,
	void *data)
{
	interface->driver_data = data;
	return 0;
}

void *
drv_usb_interface_driver_data(
	const struct drv_usb_interface *interface)
{
	return interface->driver_data;
}

const struct drv_usb_device_descriptor *
drv_usb_device_descriptor(
	const struct drv_usb_device *device)
{
	return &device->descriptor;
}

int
drv_usb_device_get_string(
	struct drv_usb_device *device,
	unsigned string_index,
	unsigned language_id,
	char *buffer,
	size_t capacity)
{
	(void)device;
	fake_check_unlocked("drv_usb_device_get_string");
	fake.string_reads++;
	fake.string_language = language_id;
	if (string_index >= FAKE_STRING_MAX || !fake.string[string_index].set)
		return EINVAL;
	snprintf(buffer, capacity, "%s", fake.string[string_index].text);
	return 0;
}

unsigned
drv_usb_device_hcd_capabilities(
	const struct drv_usb_device *device)
{
	return device->capabilities;
}

struct drv_usb_bus *
drv_usb_device_bus(
	const struct drv_usb_device *device)
{
	return (struct drv_usb_bus *)&device->bus;
}

unsigned
drv_usb_device_port(
	const struct drv_usb_device *device)
{
	(void)device;
	return 2U;
}

struct drv_usb_configuration *
drv_usb_device_active_configuration(
	struct drv_usb_device *device)
{
	return &device->configuration;
}

unsigned
drv_usb_bus_number(
	const struct drv_usb_bus *bus)
{
	return bus->number;
}

struct drv_usb_interface *
drv_usb_configuration_find_interface(
	struct drv_usb_configuration *configuration,
	unsigned interface_number)
{
	if (interface_number >= FAKE_INTERFACES)
		return NULL;
	return configuration->interface[interface_number];
}

enum drv_usb_transfer_type
drv_usb_endpoint_type(
	const struct drv_usb_endpoint *endpoint)
{
	return (enum drv_usb_transfer_type)(endpoint->descriptor.attributes & 0x3U);
}

bool
drv_usb_endpoint_is_input(
	const struct drv_usb_endpoint *endpoint)
{
	return (endpoint->descriptor.address & DRV_USB_DIR_IN) != 0U;
}

uint16_t
drv_usb_endpoint_max_packet_size(
	const struct drv_usb_endpoint *endpoint)
{
	return endpoint->descriptor.maximum_packet_size;
}

int
drv_usb_endpoint_set_queue_depth(
	struct drv_usb_endpoint *endpoint,
	unsigned depth,
	unsigned *granted)
{
	struct drv_usb_device *device;
	unsigned limit;

	fake_check_unlocked("drv_usb_endpoint_set_queue_depth");
	device = endpoint->interface->device;
	limit = 1U;
	if ((device->capabilities & DRV_USB_HCD_CAP_QUEUED_BULK) != 0U)
		limit = device->queue_limit;
	if (depth < limit)
		limit = depth;
	endpoint->depth = limit;
	*granted = limit;
	return 0;
}

/* Whether any transfer of the endpoint's interface is on the bus or will not retire. */
static int
fake_interface_busy(
	const struct drv_usb_interface *interface)
{
	unsigned index;

	for (index = 0U; index < fake.pending_count; index++) {
		if (fake.pending[index]->endpoint->interface == interface)
			return 1;
	}
	return 0;
}

/* Whether a transfer of the interface that was cancelled but never retires exists. */
static int
fake_interface_kept(
	const struct drv_usb_interface *interface);

static int
fake_interface_kept(
	const struct drv_usb_interface *interface)
{
	unsigned index;

	for (index = 0U; index < fake_all_urb_count; index++) {
		if (fake_all_urbs[index]->keep && fake_all_urbs[index]->endpoint->interface == interface)
			return 1;
	}
	return 0;
}

int
drv_usb_endpoint_clear_halt(
	struct drv_usb_endpoint *endpoint)
{
	struct fake_control_record *record;

	fake_check_unlocked("drv_usb_endpoint_clear_halt");
	fake.clear_halt_calls++;
	fake_note(FAKE_EVENT_CLEAR_HALT, fake_endpoint_address(endpoint));
	if (fake.clear_halt_error != 0)
		return fake.clear_halt_error;

	/* Refused while a transfer of the interface is on the bus. */
	if (fake_interface_busy(endpoint->interface))
		return EBUSY;
	if (fake_interface_kept(endpoint->interface))
		return EBUSY;

	/* Nothing to do for an endpoint the core did not latch. */
	if (!endpoint->halted)
		return 0;

	/* CLEAR_FEATURE(ENDPOINT_HALT) goes to the device. */
	if (fake.control_count < FAKE_CONTROL_MAX) {
		record = &fake.control[fake.control_count];
		memset(record, 0, sizeof(*record));
		record->request_type = DRV_USB_RECIP_ENDPOINT;
		record->request = 1U;
		record->value = 0U;
		record->index = endpoint->descriptor.address;
		fake.control_count++;
	}
	endpoint->halted = 0U;
	return 0;
}

/* The control transfer. */
int
drv_usb_control(
	struct drv_usb_device *device,
	uint8_t request_type,
	uint8_t request,
	uint16_t value,
	uint16_t index,
	void *buffer,
	size_t length,
	unsigned timeout,
	size_t *actual)
{
	struct fake_control_record *record;
	struct fake_answer *answer;
	size_t copy;

	(void)device;
	(void)timeout;
	fake_check_unlocked("drv_usb_control");
	fake_note(FAKE_EVENT_CONTROL, request);
	if (fake.control_count < FAKE_CONTROL_MAX) {
		record = &fake.control[fake.control_count];
		memset(record, 0, sizeof(*record));
		record->request_type = request_type;
		record->request = request;
		record->value = value;
		record->index = index;
		record->length = length;
		if ((request_type & DRV_USB_DIR_IN) == 0U && buffer != NULL) {
			copy = length;
			if (copy > FAKE_CONTROL_DATA_MAX)
				copy = FAKE_CONTROL_DATA_MAX;
			memcpy(record->data, buffer, copy);
			record->data_length = copy;
		}
		fake.control_count++;
	}

	/* The queued answer, or zeros and the full length. */
	if ((request_type & DRV_USB_DIR_IN) != 0U && buffer != NULL)
		memset(buffer, 0, length);
	if (actual != NULL)
		*actual = length;
	if (fake.answer_head == fake.answer_tail)
		return 0;
	answer = &fake.answer[fake.answer_head % FAKE_ANSWER_MAX];
	fake.answer_head++;
	if ((request_type & DRV_USB_DIR_IN) != 0U && buffer != NULL) {
		copy = answer->data_length;
		if (copy > length)
			copy = length;
		memcpy(buffer, answer->data, copy);
	}
	if (actual != NULL)
		*actual = answer->actual;
	return answer->error;
}

/* Queues an answer. */
void
fake_control_answer(
	int error,
	const void *data,
	size_t data_length,
	size_t actual)
{
	struct fake_answer *answer;

	if (fake.answer_tail - fake.answer_head >= FAKE_ANSWER_MAX)
		fake_fatal("too many queued control answers", "fake_control_answer");
	answer = &fake.answer[fake.answer_tail % FAKE_ANSWER_MAX];
	memset(answer, 0, sizeof(*answer));
	answer->error = error;
	if (data_length > FAKE_CONTROL_DATA_MAX)
		data_length = FAKE_CONTROL_DATA_MAX;
	if (data != NULL)
		memcpy(answer->data, data, data_length);
	answer->data_length = data_length;
	answer->actual = actual;
	fake.answer_tail++;
}

unsigned
fake_control_count(void)
{
	return fake.control_count;
}

const struct fake_control_record *
fake_control_at(
	unsigned index)
{
	if (index >= fake.control_count)
		return NULL;
	return &fake.control[index];
}

/* Transfers. */
struct drv_usb_urb *
drv_usb_urb_alloc(
	struct drv_usb_device *device,
	struct drv_usb_endpoint *endpoint,
	unsigned iso_count)
{
	struct drv_usb_urb *urb;

	(void)iso_count;
	fake_check_unlocked("drv_usb_urb_alloc");
	if (fake_allocation_fails())
		return NULL;
	urb = calloc(1U, sizeof(*urb));
	if (urb == NULL)
		return NULL;
	urb->device = device;
	urb->endpoint = endpoint;
	urb->status = DRV_USB_URB_IDLE;
	fake.urbs++;
	if (fake_all_urb_count < FAKE_PENDING_MAX) {
		fake_all_urbs[fake_all_urb_count] = urb;
		fake_all_urb_count++;
	}
	return urb;
}

int
drv_usb_urb_setup(
	struct drv_usb_urb *urb,
	void *buffer,
	size_t length,
	unsigned flags,
	unsigned timeout,
	drv_usb_urb_callback_t callback,
	void *argument)
{
	(void)flags;
	(void)timeout;
	fake_check_unlocked("drv_usb_urb_setup");
	if (urb->pending)
		return EBUSY;
	urb->buffer = buffer;
	urb->length = length;
	urb->actual = 0U;
	urb->callback = callback;
	urb->argument = argument;
	urb->status = DRV_USB_URB_IDLE;
	return 0;
}

int
drv_usb_urb_submit(
	struct drv_usb_urb *urb)
{
	fake_check_unlocked("drv_usb_urb_submit");
	if (urb->pending)
		return EINVAL;
	urb->endpoint->submits++;
	if (urb->endpoint->submit_error != 0)
		return urb->endpoint->submit_error;
	if (urb->endpoint->halted)
		return EPIPE;
	if (fake.pending_count >= FAKE_PENDING_MAX)
		fake_fatal("too many transfers on the bus", "drv_usb_urb_submit");
	urb->pending = 1;
	urb->status = DRV_USB_URB_PENDING;
	urb->actual = 0U;
	fake.pending[fake.pending_count] = urb;
	fake.pending_count++;
	fake_note(FAKE_EVENT_URB_SUBMIT, fake_endpoint_address(urb->endpoint));
	return 0;
}

/* Ends a transfer and runs its callback. */
size_t
fake_urb_complete(
	struct drv_usb_urb *urb,
	enum drv_usb_urb_status status,
	const void *data,
	size_t length)
{
	unsigned index;
	size_t copy;

	if (!urb->pending)
		fake_fatal("ended a transfer that is not on the bus", "fake_urb_complete");

	/* Takes it off the bus, keeping the order of the others. */
	for (index = 0U; index < fake.pending_count; index++) {
		if (fake.pending[index] == urb)
			break;
	}
	for (; index + 1U < fake.pending_count; index++)
		fake.pending[index] = fake.pending[index + 1U];
	fake.pending_count--;
	urb->pending = 0;

	/* The data the transfer moved. */
	copy = 0U;
	if (data != NULL && urb->buffer != NULL) {
		copy = length;
		if (copy > urb->length)
			copy = urb->length;
		memcpy(urb->buffer, data, copy);
	}
	urb->actual = length;
	urb->status = status;

	/* A stall latches the endpoint halted before the end is published. */
	if (status == DRV_USB_URB_STALL)
		urb->endpoint->halted = 1U;

	if (urb->callback != NULL)
		urb->callback(urb, urb->argument);
	return copy;
}

int
drv_usb_urb_cancel(
	struct drv_usb_urb *urb)
{
	fake_check_unlocked("drv_usb_urb_cancel");
	fake_note(FAKE_EVENT_URB_CANCEL, fake_endpoint_address(urb->endpoint));
	if (!urb->pending)
		return EALREADY;
	fake_urb_complete(urb, DRV_USB_URB_CANCELLED, NULL, 0U);
	return 0;
}

int
drv_usb_urb_drain(
	struct drv_usb_urb *urb,
	unsigned timeout_ms)
{
	fake_check_unlocked("drv_usb_urb_drain");
	fake_note(FAKE_EVENT_URB_DRAIN, fake_endpoint_address(urb->endpoint));
	if (urb->pending || urb->keep) {
		fake.clock += timeout_ms;
		return ETIMEDOUT;
	}
	return 0;
}

enum drv_usb_urb_status
drv_usb_urb_status(
	const struct drv_usb_urb *urb)
{
	fake_check_unlocked("drv_usb_urb_status");
	return urb->status;
}

size_t
drv_usb_urb_actual_length(
	const struct drv_usb_urb *urb)
{
	fake_check_unlocked("drv_usb_urb_actual_length");
	return urb->actual;
}

void
drv_usb_urb_free(
	struct drv_usb_urb *urb)
{
	unsigned index;

	fake_check_unlocked("drv_usb_urb_free");
	if (urb->pending)
		fake_fatal("freed a transfer that is on the bus", "drv_usb_urb_free");
	fake_note(FAKE_EVENT_URB_FREE, fake_endpoint_address(urb->endpoint));
	for (index = 0U; index < fake_all_urb_count; index++) {
		if (fake_all_urbs[index] == urb) {
			fake_all_urbs[index] = fake_all_urbs[fake_all_urb_count - 1U];
			fake_all_urb_count--;
			break;
		}
	}
	fake.urbs--;
	free(urb);
}

struct drv_usb_urb *
fake_urb_pending(
	struct drv_usb_endpoint *endpoint,
	unsigned nth)
{
	unsigned index;

	for (index = 0U; index < fake.pending_count; index++) {
		if (endpoint != NULL && fake.pending[index]->endpoint != endpoint)
			continue;
		if (nth == 0U)
			return fake.pending[index];
		nth--;
	}
	return NULL;
}

unsigned
fake_urb_pending_count(
	struct drv_usb_endpoint *endpoint)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < fake.pending_count; index++) {
		if (endpoint == NULL || fake.pending[index]->endpoint == endpoint)
			count++;
	}
	return count;
}

const uint8_t *
fake_urb_bytes(
	const struct drv_usb_urb *urb)
{
	return urb->buffer;
}

size_t
fake_urb_length(
	const struct drv_usb_urb *urb)
{
	return urb->length;
}

void
fake_urb_keep(
	struct drv_usb_urb *urb,
	int keep)
{
	urb->keep = keep;
}

unsigned
fake_submit_count(
	const struct drv_usb_endpoint *endpoint)
{
	return endpoint->submits;
}

void
fake_submit_error(
	struct drv_usb_endpoint *endpoint,
	int error)
{
	endpoint->submit_error = error;
}

int
fake_endpoint_halted(
	const struct drv_usb_endpoint *endpoint)
{
	return endpoint->halted != 0U;
}

void
fake_endpoint_halt(
	struct drv_usb_endpoint *endpoint)
{
	endpoint->halted = 1U;
}

void
fake_clear_halt_error(
	int error)
{
	fake.clear_halt_error = error;
}

unsigned
fake_clear_halt_calls(void)
{
	return fake.clear_halt_calls;
}

/* Counters. */
unsigned
fake_memory_outstanding(void)
{
	return fake.memory_blocks;
}

unsigned
fake_urbs_outstanding(void)
{
	return fake.urbs;
}

unsigned
fake_threads_outstanding(void)
{
	return fake.threads_created - fake.threads_collected;
}

unsigned
fake_allocations(void)
{
	return fake.allocations;
}

void
fake_fail_allocation(
	unsigned nth)
{
	fake.fail_at = nth;
}

void
fake_thread_create_error(
	int error)
{
	fake.thread_create_error = error;
}

unsigned
fake_threads_created(void)
{
	return fake.threads_created;
}

unsigned
fake_threads_started(void)
{
	return fake.threads_started;
}

unsigned
fake_thread_exit_waits(void)
{
	return fake.thread_exit_waits;
}

unsigned
fake_thread_waits(void)
{
	return fake.thread_waits;
}

struct thread *
fake_worker(void)
{
	return fake.worker;
}

unsigned
fake_claim_count(void)
{
	return fake.claims;
}

unsigned
fake_release_count(void)
{
	return fake.releases;
}

void
fake_claim_error(
	int error)
{
	fake.claim_error = error;
}

struct drv_usb_driver *
fake_registered_driver(void)
{
	return fake.driver;
}

uint64_t
fake_clock(void)
{
	return fake.clock;
}

unsigned
fake_yields(void)
{
	return fake.yields;
}

unsigned
fake_locks_held(void)
{
	return fake.locks_held;
}

unsigned
fake_log_count(void)
{
	return fake.log_count;
}

const char *
fake_log_line(
	unsigned index)
{
	if (index >= fake.log_count)
		return "";
	return fake.log[index];
}

unsigned
fake_log_find(
	const char *text)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < fake.log_count; index++) {
		if (strstr(fake.log[index], text) != NULL)
			count++;
	}
	return count;
}

unsigned
fake_event_count(void)
{
	return fake.event_count;
}

struct fake_event
fake_event_at(
	unsigned index)
{
	struct fake_event none;

	if (index >= fake.event_count) {
		none.type = FAKE_EVENT_CHIP;
		none.value = 0xffffffffU;
		return none;
	}
	return fake.event[index];
}

void
fake_event_clear(void)
{
	fake.event_count = 0U;
	memset(fake.event_totals, 0, sizeof(fake.event_totals));
}

unsigned
fake_event_total(
	enum fake_event_type type)
{
	return fake.event_totals[type];
}

unsigned
fake_event_find(
	enum fake_event_type type,
	unsigned from)
{
	unsigned index;

	for (index = from; index < fake.event_count; index++) {
		if (fake.event[index].type == type)
			return index;
	}
	return FAKE_EVENT_MAX;
}

void
fake_note_chip(
	unsigned value)
{
	fake_note(FAKE_EVENT_CHIP, value);
}

/* The terminal. */
int
tty_port_register(
	const struct tty_port_ops *ops,
	void *port,
	const struct tty_port_description *description,
	struct tty_port **result)
{
	struct tty_port *tp;

	fake_check_unlocked("tty_port_register");
	fake.registers++;
	fake_note(FAKE_EVENT_TTY_REGISTER, 0U);
	if (fake.register_error != 0)
		return fake.register_error;
	tp = calloc(1U, sizeof(*tp));
	if (tp == NULL)
		return ENOMEM;
	tp->ops = ops;
	tp->port = port;
	fake.tp = tp;
	fake.tty_ops = ops;
	fake.tty_port_pointer = port;
	fake.description = *description;

	/* The strings are copied too, as the terminal's contract says: the driver may build them on its stack. */
	if (description->driver != NULL) {
		snprintf(fake.description_driver, sizeof(fake.description_driver), "%s", description->driver);
		fake.description.driver = fake.description_driver;
	}
	if (description->detail != NULL) {
		snprintf(fake.description_detail, sizeof(fake.description_detail), "%s", description->detail);
		fake.description.detail = fake.description_detail;
	}
	*result = tp;
	return 0;
}

unsigned
tty_port_number(
	const struct tty_port *tp)
{
	(void)tp;
	return 0U;
}

size_t
tty_port_output_take(
	struct tty_port *tp,
	uint8_t *buffer,
	size_t capacity)
{
	size_t available;
	size_t count;

	fake_check_unlocked("tty_port_output_take");
	fake.output_takes++;
	if (tp->withdrawn) {
		fake_note(FAKE_EVENT_TTY_OUTPUT_TAKE, 0U);
		return 0U;
	}
	available = fake.output_tail - fake.output_head;
	count = available;
	if (count > capacity)
		count = capacity;
	if (count != 0U)
		memcpy(buffer, fake.output + fake.output_head, count);
	fake.output_head += count;
	fake_note(FAKE_EVENT_TTY_OUTPUT_TAKE, (unsigned)count);
	return count;
}

size_t
tty_port_input(
	struct tty_port *tp,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error)
{
	size_t entry_room;
	size_t taken;
	uint8_t *grown;
	size_t capacity;
	size_t index;
	int early;

	fake_check_unlocked("tty_port_input");
	entry_room = fake.room;
	fake_note(FAKE_EVENT_TTY_INPUT, (unsigned)count);

	/* A withdrawn terminal takes every byte and drops it. */
	if (tp->withdrawn) {
		if (fake.input_calls < FAKE_INPUT_CALL_MAX) {
			fake.input_call[fake.input_calls].offered = count;
			fake.input_call[fake.input_calls].taken = count;
			fake.input_call[fake.input_calls].error = error;
		}
		fake.input_calls++;
		return count;
	}

	/* The script: room comes while the terminal is deciding, and the terminal tells the driver before it returns. */
	early = fake.early_script;
	if (early) {
		fake.early_script = 0;
		fake.input_room_calls++;
		tp->ops->input_room(tp->port);
	}

	/* The terminal takes what the room it had at the call holds. */
	taken = count;
	if (taken > entry_room)
		taken = entry_room;
	if (early) {
		fake.room = fake.early_room_after;
		fake.wants_room = 0;
	} else {
		fake.room = entry_room - taken;
		if (taken < count)
			fake.wants_room = 1;
	}

	/* Keeps what was taken. */
	if (fake.received_count + taken > fake.received_capacity) {
		capacity = fake.received_capacity == 0U ? 4096U : fake.received_capacity;
		while (capacity < fake.received_count + taken)
			capacity *= 2U;
		grown = realloc(fake.received, capacity);
		if (grown == NULL)
			fake_fatal("out of memory", "tty_port_input");
		fake.received = grown;
		grown = realloc(fake.received_error, capacity);
		if (grown == NULL)
			fake_fatal("out of memory", "tty_port_input");
		fake.received_error = grown;
		fake.received_capacity = capacity;
	}
	for (index = 0U; index < taken; index++) {
		fake.received[fake.received_count + index] = bytes[index];
		fake.received_error[fake.received_count + index] = (uint8_t)error;
	}
	fake.received_count += taken;

	if (fake.input_calls < FAKE_INPUT_CALL_MAX) {
		fake.input_call[fake.input_calls].offered = count;
		fake.input_call[fake.input_calls].taken = taken;
		fake.input_call[fake.input_calls].error = error;
	}
	fake.input_calls++;
	return taken;
}

void
tty_port_modem_status(
	struct tty_port *tp,
	unsigned lines)
{
	(void)tp;
	fake_check_unlocked("tty_port_modem_status");
	fake.modem_last = lines;
	fake.modem_calls++;
	fake_note(FAKE_EVENT_TTY_MODEM_STATUS, lines);
}

void
tty_port_withdraw(
	struct tty_port *tp)
{
	fake_check_unlocked("tty_port_withdraw");
	tp->withdrawn = 1;
	fake.withdraws++;
	fake_note(FAKE_EVENT_TTY_WITHDRAW, 0U);
}

void
tty_port_release(
	struct tty_port *tp)
{
	fake_check_unlocked("tty_port_release");
	fake.releases_tty++;
	fake_note(FAKE_EVENT_TTY_RELEASE, 0U);
	if (fake.tp == tp)
		fake.tp = NULL;
	free(tp);
}

/* The test's side of the terminal. */
const struct tty_port_ops *
fake_tty_ops(void)
{
	return fake.tty_ops;
}

void *
fake_tty_port(void)
{
	return fake.tty_port_pointer;
}

unsigned
fake_tty_registers(void)
{
	return fake.registers;
}

const struct tty_port_description *
fake_tty_description(void)
{
	return &fake.description;
}

void
fake_tty_register_error(
	int error)
{
	fake.register_error = error;
}

unsigned
fake_tty_withdraws(void)
{
	return fake.withdraws;
}

unsigned
fake_tty_releases(void)
{
	return fake.releases_tty;
}

void
fake_tty_output_put(
	const void *bytes,
	size_t count)
{
	uint8_t *grown;

	grown = realloc(fake.output, fake.output_tail + count + 1U);
	if (grown == NULL)
		fake_fatal("out of memory", "fake_tty_output_put");
	fake.output = grown;
	memcpy(fake.output + fake.output_tail, bytes, count);
	fake.output_tail += count;
}

size_t
fake_tty_output_left(void)
{
	return fake.output_tail - fake.output_head;
}

unsigned
fake_tty_output_takes(void)
{
	return fake.output_takes;
}

void
fake_tty_room(
	size_t count)
{
	fake.room = count;
	if (fake.wants_room && count != 0U && fake.tp != NULL) {
		fake.wants_room = 0;
		fake.input_room_calls++;
		fake.tp->ops->input_room(fake.tp->port);
	}
}

void
fake_tty_room_silent(
	size_t count)
{
	fake.room = count;
	fake.wants_room = 0;
}

void
fake_sleep_hook(
	void (*hook)(void *),
	void *argument)
{
	fake.sleep_hook = hook;
	fake.sleep_hook_argument = argument;
}

size_t
fake_tty_room_now(void)
{
	return fake.room;
}

void
fake_tty_script_early_room(
	size_t room_after)
{
	fake.early_script = 1;
	fake.early_room_after = room_after;
}

size_t
fake_tty_received_count(void)
{
	return fake.received_count;
}

const uint8_t *
fake_tty_received(void)
{
	static const uint8_t none[65536];

	/* Nothing received yet: a valid pointer, so a comparison against it fails as a check and does not trap. */
	if (fake.received == NULL)
		return none;

	/* Succeeded: the bytes the terminal took. */
	return fake.received;
}

const uint8_t *
fake_tty_received_errors(void)
{
	static const uint8_t none[65536];

	/* Nothing received yet: a valid pointer, as for the bytes. */
	if (fake.received_error == NULL)
		return none;

	/* Succeeded: the error class of each byte the terminal took. */
	return fake.received_error;
}

unsigned
fake_tty_input_calls(void)
{
	return fake.input_calls;
}

struct fake_input_call
fake_tty_input_call(
	unsigned index)
{
	struct fake_input_call none;

	if (index >= fake.input_calls || index >= FAKE_INPUT_CALL_MAX) {
		memset(&none, 0, sizeof(none));
		return none;
	}
	return fake.input_call[index];
}

unsigned
fake_tty_input_room_calls(void)
{
	return fake.input_room_calls;
}

unsigned
fake_tty_modem_last(void)
{
	return fake.modem_last;
}

unsigned
fake_tty_modem_calls(void)
{
	return fake.modem_calls;
}
