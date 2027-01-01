/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/acpi/acpi-intel-hid.c over a fake events
 * device and display sensor: the order in which the attach starts the answering thread and
 * turns the firmware's events on, that a Notify handler evaluates nothing,
 * that each announced event is asked for once and only the wireless key
 * presses a key, which controls go through the _DSM when a method is
 * missing, that the events stay off when nothing could answer them, and the
 * form of a 2-in-1: read only with a present display sensor, after its _STA,
 * and posted only when it changes between laptop and tablet.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The kernel's errno values are the host's here, so its header stays out. */
#define KERN_UAPI_ERRNO_H

/* The locks, the queue and the thread are fakes. */
#define KERN_KERN_LOCK_H
#define KERN_KERN_WAITQ_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_SCHED_PRIORITY_H

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/input-capability.h>
#include <drivers/kapi/input-device.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>

#define LOCK_RANK_DEVICE		1U
#define SCHED_PRIORITY_DEFAULT		0U

/* The most events, calls and bytes of one case. */
#define TEST_EVENTS	64U
#define TEST_CALLS	64U
#define TEST_CALL_TEXT	32U

/* The methods the fake device may have. */
#define HAS_BTNE	0x001U
#define HAS_HDMM	0x002U
#define HAS_HDSM	0x004U
#define HAS_HDEM	0x008U
#define HAS_DSM		0x010U
#define HAS_ALL		(HAS_BTNE | HAS_HDMM | HAS_HDSM | HAS_HDEM | HAS_DSM)

struct spinlock {
	unsigned held;
};

struct wait_queue {
	uint64_t sequence;
};

struct thread {
	void (*entry)(void *);
	bool started;
};

struct drv_acpi_node {
	const char *hid;
};

/* How the fake sensor's _CID answers. */
enum test_cid {
	TEST_CID_STRING,
	TEST_CID_NUMBER,
	TEST_CID_PACKAGE
};

struct drv_acpi_object {
	enum drv_acpi_type type;
	uint64_t integer;
	uint8_t bytes[16];
	size_t length;
	struct drv_acpi_object *element;
	struct drv_acpi_object *second;
	unsigned count;
	unsigned references;
};

struct input_device {
	bool registered;
};

/* One event the driver emitted. */
struct test_event {
	uint16_t type;
	uint16_t code;
	int32_t value;
};

/* One system event the driver posted. */
struct test_post {
	uint32_t class_bit;
	uint32_t action;
	int32_t value;
	char subject[32];
};

/* The fake firmware. */
static struct drv_acpi_node hid_node;
static unsigned methods;
static uint64_t sta_value;
static uint64_t mode_value;
static uint64_t event_value;
static uint8_t dsm_mask[2];
static drv_acpi_notify_handler_t handler;

/* The display sensor: whether the namespace has one, its _STA, its _CID's form, and the state VGBS answers. */
static struct drv_acpi_node sensor_node;
static bool sensor_present;
static uint64_t sensor_sta;
static enum test_cid sensor_cid;
static uint64_t state_value;
static bool state_fails;

/* What happened. */
static struct input_device device;
static struct thread fake_thread;
static struct test_event events[TEST_EVENTS];
static struct input_capability registered_capabilities[8];
static unsigned registered_capability_count;
static char calls[TEST_CALLS][TEST_CALL_TEXT];
static unsigned call_count;
static unsigned event_count;
static unsigned objects_alive;
static unsigned evaluations;
static unsigned sleeps;
static unsigned wakes;
static unsigned log_lines;
static struct test_post posts[TEST_EVENTS];
static unsigned post_count;
static int thread_error;
static int install_error;
static int failures;

/* Runs when the driver's thread sleeps or asks for an event: a Notify that arrives meanwhile. */
static bool notify_on_sleep;
static bool notify_during_event;

static void check(int condition, const char *what);
static void record(const char *text);

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
	log_lines++;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

void
kern_system_event_post(
	uint32_t class_bit,
	uint32_t action,
	int32_t value,
	const char *subject,
	const char *detail)
{
	(void)detail;
	if (post_count >= TEST_EVENTS) {
		printf("FAIL: too many posts\n");
		failures++;
		return;
	}

	posts[post_count].class_bit = class_bit;
	posts[post_count].action = action;
	posts[post_count].value = value;
	snprintf(posts[post_count].subject, sizeof(posts[post_count].subject), "%s", subject);
	post_count++;
}

static void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)rank;
	(void)name;
	lock->held = 0U;
}

static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	lock->held++;
	return 0UL;
}

static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;
	lock->held--;
}

static void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)name;
	queue->sequence = 0U;
}

static uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

static void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
	wakes++;
}

static int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)observed;
	(void)deadline;
	(void)flags;
	sleeps++;

	/* A sleep with nothing to come would never end. */
	if (!notify_on_sleep) {
		printf("FAIL: the thread slept with nothing to wake it\n");
		exit(1);
	}

	/* The Notify comes while the thread sleeps, the lock released. */
	notify_on_sleep = false;
	lock->held--;
	handler(&hid_node, 0xc0U, NULL);
	lock->held++;
	return 0;
}

static int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	(void)argument;
	(void)priority;
	if (thread_error != 0)
		return thread_error;

	record("thread");
	fake_thread.entry = entry;
	*result = &fake_thread;
	return 0;
}

static void
thread_start(
	struct thread *thread)
{
	thread->started = true;
}

static struct drv_acpi_object *
new_object(
	enum drv_acpi_type type)
{
	struct drv_acpi_object *object;

	object = calloc(1U, sizeof(*object));
	object->type = type;
	object->references = 1U;
	objects_alive++;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_integer_new(
	uint64_t value)
{
	struct drv_acpi_object *object;

	object = new_object(DRV_ACPI_TYPE_INTEGER);
	object->integer = value;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_buffer_new(
	const void *bytes,
	size_t length)
{
	struct drv_acpi_object *object;

	object = new_object(DRV_ACPI_TYPE_BUFFER);
	memcpy(object->bytes, bytes, length);
	object->length = length;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_package_new(
	uint32_t count)
{
	struct drv_acpi_object *object;

	object = new_object(DRV_ACPI_TYPE_PACKAGE);
	object->count = count;
	return object;
}

int
drv_acpi_object_package_set(
	struct drv_acpi_object *package,
	unsigned index,
	struct drv_acpi_object *element)
{
	if (index >= package->count)
		return EINVAL;

	element->references++;
	package->element = element;
	return 0;
}

void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	if (object == NULL)
		return;

	object->references--;
	if (object->references != 0U)
		return;

	drv_acpi_object_release(object->element);
	drv_acpi_object_release(object->second);
	objects_alive--;
	free(object);
}

enum drv_acpi_type
drv_acpi_object_type(
	const struct drv_acpi_object *object)
{
	return object->type;
}

uint64_t
drv_acpi_object_integer(
	const struct drv_acpi_object *object)
{
	return object->integer;
}

const char *
drv_acpi_object_string(
	const struct drv_acpi_object *object,
	size_t *length)
{
	*length = object->length;
	return (const char *)object->bytes;
}

const uint8_t *
drv_acpi_object_buffer(
	const struct drv_acpi_object *object,
	size_t *length)
{
	*length = object->length;
	return object->bytes;
}

unsigned
drv_acpi_object_package_count(
	const struct drv_acpi_object *object)
{
	return object->count;
}

struct drv_acpi_object *
drv_acpi_object_package_element(
	const struct drv_acpi_object *object,
	unsigned index)
{
	if (index == 0U)
		return object->element;

	return object->second;
}

int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	int decision;

	(void)scope;
	decision = visitor(&hid_node, 0U, argument);
	if (decision < 0)
		return decision;
	if (!sensor_present)
		return 0;

	decision = visitor(&sensor_node, 0U, argument);
	if (decision < 0)
		return decision;

	return 0;
}

int
drv_acpi_node_path(
	const struct drv_acpi_node *node,
	char *buffer,
	size_t size)
{
	(void)node;
	snprintf(buffer, size, "\\_SB.HIDD");
	return 0;
}

/* Which method bit a name is, 0 for one the fake device never has. */
static unsigned
method_bit(
	const char *path)
{
	if (strcmp(path, "BTNE") == 0)
		return HAS_BTNE;
	if (strcmp(path, "HDMM") == 0)
		return HAS_HDMM;
	if (strcmp(path, "HDSM") == 0)
		return HAS_HDSM;
	if (strcmp(path, "HDEM") == 0)
		return HAS_HDEM;
	if (strcmp(path, "_DSM") == 0)
		return HAS_DSM;

	return 0U;
}

int
drv_acpi_lookup(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_node **result)
{
	*result = scope;
	if ((methods & method_bit(path)) != 0U)
		return 0;

	return ENOENT;
}

/* The announced event, which firmware also takes as the answer. */
static uint64_t
ask_event(void)
{
	if (notify_during_event) {
		notify_during_event = false;
		handler(&hid_node, 0xc0U, NULL);
	}

	return event_value;
}

/* The fake _DSM: function 0 answers the mask, the others their method's job. */
static int
evaluate_dsm(
	struct drv_acpi_object **arguments,
	struct drv_acpi_object **result)
{
	static const uint8_t guid[16] = {
		0xb3, 0x56, 0xec, 0xee, 0x42, 0x44, 0x8f, 0x40,
		0xa7, 0x92, 0x4e, 0xdd, 0x4d, 0x75, 0x80, 0x54
	};
	struct drv_acpi_object *package;
	char text[TEST_CALL_TEXT];
	uint64_t function;

	check(memcmp(arguments[0]->bytes, guid, sizeof(guid)) == 0, "_DSM: the GUID");
	check(arguments[1]->integer == 1U, "_DSM: revision 1");
	function = arguments[2]->integer;
	package = arguments[3];

	if (package->element != NULL)
		snprintf(text, sizeof(text), "_DSM:%llu:%llu", (unsigned long long)function, (unsigned long long)package->element->integer);
	else
		snprintf(text, sizeof(text), "_DSM:%llu", (unsigned long long)function);
	record(text);

	switch (function) {
	case 0U:
		*result = drv_acpi_object_buffer_new(dsm_mask, sizeof(dsm_mask));
		break;
	case 2U:
		*result = drv_acpi_object_integer_new(mode_value);
		break;
	case 4U:
		*result = drv_acpi_object_integer_new(ask_event());
		break;
	case 8U:
		if (state_fails)
			*result = drv_acpi_object_buffer_new("", 1U);
		else
			*result = drv_acpi_object_integer_new(state_value);
		break;
	default:
		break;
	}

	return 0;
}

/* The sensor's _CID in the form the case asks for. */
static struct drv_acpi_object *
sensor_identifier(void)
{
	struct drv_acpi_object *object;
	struct drv_acpi_object *package;

	if (sensor_cid == TEST_CID_NUMBER)
		return drv_acpi_object_integer_new(0x600cd041U);

	object = new_object(DRV_ACPI_TYPE_STRING);
	snprintf((char *)object->bytes, sizeof(object->bytes), "PNP0C60");
	object->length = 7U;
	if (sensor_cid == TEST_CID_STRING)
		return object;

	/* A package of another identifier and the sensor's. */
	package = new_object(DRV_ACPI_TYPE_PACKAGE);
	package->count = 2U;
	package->element = drv_acpi_object_integer_new(0x400cd041U);
	package->second = object;
	return package;
}

int
drv_acpi_evaluate(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_object **arguments,
	unsigned argument_count,
	struct drv_acpi_object **result)
{
	struct drv_acpi_object *object;
	char text[TEST_CALL_TEXT];

	*result = NULL;
	if (strcmp(path, "_CID") == 0) {
		if (scope != &sensor_node)
			return ENOENT;
		*result = sensor_identifier();
		return 0;
	}
	if (strcmp(path, "_HID") == 0) {
		object = new_object(DRV_ACPI_TYPE_STRING);
		snprintf((char *)object->bytes, sizeof(object->bytes), "%s", scope->hid);
		object->length = strlen(scope->hid);
		*result = object;
		return 0;
	}

	evaluations++;
	if ((methods & method_bit(path)) == 0U)
		return ENOENT;
	if (strcmp(path, "_DSM") == 0)
		return evaluate_dsm(arguments, result);

	if (argument_count == 1U)
		snprintf(text, sizeof(text), "%s:%llu", path, (unsigned long long)arguments[0]->integer);
	else
		snprintf(text, sizeof(text), "%s", path);
	record(text);
	return 0;
}

int
drv_acpi_evaluate_integer(
	struct drv_acpi_node *scope,
	const char *path,
	uint64_t *value)
{
	if (strcmp(path, "_STA") == 0) {
		if (scope == &sensor_node) {
			record("sensor._STA");
			*value = sensor_sta;
		} else {
			*value = sta_value;
		}
		return 0;
	}

	evaluations++;
	if (strcmp(path, "HEBC") == 0) {
		*value = 0U;
		return 0;
	}
	if ((methods & method_bit(path)) == 0U)
		return ENOENT;

	record(path);
	if (strcmp(path, "HDMM") == 0) {
		*value = mode_value;
		return 0;
	}
	if (strcmp(path, "HDEM") == 0) {
		*value = ask_event();
		return 0;
	}

	return ENOENT;
}

int
drv_acpi_notify_install(
	struct drv_acpi_node *node,
	drv_acpi_notify_handler_t new_handler,
	void *argument)
{
	(void)node;
	(void)argument;
	if (install_error != 0)
		return install_error;

	check(device.registered, "the input device is registered before the handler");
	record("notify");
	handler = new_handler;
	return 0;
}

int
drv_input_device_register(
	const struct input_device_info *info,
	struct input_device **result)
{
	check(info->capability_count <= 8U, "register: the capabilities fit");
	registered_capability_count = info->capability_count;
	memcpy(registered_capabilities, info->capabilities, info->capability_count * sizeof(info->capabilities[0]));
	record("input");
	device.registered = true;
	*result = &device;
	return 0;
}

void
drv_input_device_unregister(
	struct input_device *input)
{
	input->registered = false;
}

void
drv_input_device_emit(
	struct input_device *input,
	uint16_t type,
	uint16_t code,
	int32_t value)
{
	if (input != &device || !device.registered || event_count >= TEST_EVENTS) {
		printf("FAIL: an event was emitted on no input device\n");
		failures++;
		return;
	}

	events[event_count].type = type;
	events[event_count].code = code;
	events[event_count].value = value;
	event_count++;
}

#include "../src/drivers/acpi/acpi-intel-hid.c"

/* Reports a failed expectation. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;

	printf("FAIL: %s\n", what);
	failures++;
}

/* Adds one call to the record. */
static void
record(
	const char *text)
{
	if (call_count >= TEST_CALLS) {
		printf("FAIL: too many calls\n");
		failures++;
		return;
	}

	snprintf(calls[call_count], TEST_CALL_TEXT, "%s", text);
	call_count++;
}

/* How many times a call was made. */
static unsigned
count_of(
	const char *text)
{
	unsigned index;
	unsigned found;

	found = 0U;
	for (index = 0U; index < call_count; index++) {
		if (strcmp(calls[index], text) == 0)
			found++;
	}

	return found;
}

/* The place of the first such call, or TEST_CALLS. */
static unsigned
place_of(
	const char *text)
{
	unsigned index;

	for (index = 0U; index < call_count; index++) {
		if (strcmp(calls[index], text) == 0)
			return index;
	}

	return TEST_CALLS;
}

/* Tells whether any call turned the events on, by the method or by the _DSM. */
static bool
events_turned_on(void)
{
	if (count_of("HDSM:1") != 0U)
		return true;
	if (count_of("_DSM:3:1") != 0U)
		return true;

	return false;
}

/* A fresh device with every control, no recorded calls and the driver's state empty. */
static void
reset(void)
{
	hid_node.hid = "INTC1077";
	methods = HAS_ALL;
	sta_value = 0x0fU;
	mode_value = 0U;
	event_value = 8U;
	dsm_mask[0] = 0xffU;
	dsm_mask[1] = 0x03U;
	handler = NULL;
	memset(&device, 0, sizeof(device));
	memset(&fake_thread, 0, sizeof(fake_thread));
	memset(events, 0, sizeof(events));
	memset(calls, 0, sizeof(calls));
	registered_capability_count = 0U;
	call_count = 0U;
	event_count = 0U;
	evaluations = 0U;
	sleeps = 0U;
	wakes = 0U;
	log_lines = 0U;
	thread_error = 0;
	install_error = 0;
	notify_on_sleep = false;
	notify_during_event = false;
	intel_hid_input = NULL;
	intel_hid_node = NULL;
	intel_hid_dsm_mask = 0U;
	intel_hid_event_waiting = false;
	intel_hid_sensor = false;
	intel_hid_form_stale = false;
	intel_hid_form = INTEL_HID_FORM_UNKNOWN;
	sensor_node.hid = "INT33D3";
	sensor_present = true;
	sensor_sta = 0x0fU;
	sensor_cid = TEST_CID_STRING;
	state_value = 0x40U;
	state_fails = false;
	memset(posts, 0, sizeof(posts));
	post_count = 0U;
}

/* Tells whether the events from an index are one press and release of a key, each with its SYN. */
static int
is_tap(
	unsigned first,
	uint16_t code)
{
	if (events[first].type != EV_KEY || events[first].code != code || events[first].value != 1)
		return 0;
	if (events[first + 1U].type != EV_SYN || events[first + 1U].code != SYN_REPORT)
		return 0;
	if (events[first + 2U].type != EV_KEY || events[first + 2U].code != code || events[first + 2U].value != 0)
		return 0;
	if (events[first + 3U].type != EV_SYN || events[first + 3U].code != SYN_REPORT)
		return 0;

	return 1;
}

/* Whether the input device was given a key. */
static bool
has_key(
	uint16_t code)
{
	unsigned index;

	for (index = 0U; index < registered_capability_count; index++) {
		if (registered_capabilities[index].type == EV_KEY && registered_capabilities[index].code == code)
			return true;
	}

	return false;
}

/* The order: input, thread, handler, then the buttons and the events. */
static void
test_attach_order(void)
{
	int error;

	reset();
	sensor_present = false;
	error = drv_acpi_intel_hid_attach();
	check(error == 0, "order: attach succeeds");
	check(place_of("input") < place_of("thread"), "order: the input device first");
	check(place_of("thread") < place_of("notify"), "order: the thread before the handler");
	check(place_of("notify") < place_of("HDSM:1"), "order: the events after the handler");
	check(count_of("HDSM:1") == 1U, "order: the events turned on once");
	check(count_of("BTNE:1") == 1U, "order: the buttons turned on");
	check(count_of("BTNL") == 0U, "order: BTNL is never called");
	check(fake_thread.started, "order: the thread started");
	check(has_key(247U), "order: the wireless key is a capability");
	check(has_key(KEY_VOLUMEUP) && has_key(KEY_VOLUMEDOWN) && has_key(KEY_LEFTMETA), "order: the buttons are capabilities");
	check(objects_alive == 0U, "order: every object released");
}

/* The handler asks nothing; the thread asks once and presses the wireless key. */
static void
test_wireless_key(void)
{
	unsigned before;

	reset();
	sensor_present = false;
	(void)drv_acpi_intel_hid_attach();
	before = evaluations;
	handler(&hid_node, 0xc0U, NULL);
	check(evaluations == before, "wireless: the handler evaluates nothing");
	check(wakes == 1U && event_count == 0U, "wireless: the handler only wakes the thread");

	intel_hid_step();
	check(count_of("HDEM") == 1U, "wireless: HDEM asked once");
	check(event_count == 4U && is_tap(0U, 247U), "wireless: one press and release of key 247");
	check(sleeps == 0U, "wireless: a waiting event is not slept on");
	check(objects_alive == 0U, "wireless: every object released");
}

/* Another event number presses nothing, but is still asked for. */
static void
test_other_event(void)
{
	reset();
	sensor_present = false;
	(void)drv_acpi_intel_hid_attach();
	event_value = 1U;
	handler(&hid_node, 0xc0U, NULL);
	intel_hid_step();
	check(count_of("HDEM") == 1U, "other: asked");
	check(event_count == 0U, "other: no key");
}

/* The thread sleeps until a Notify comes; one that comes during the answer is answered next. */
static void
test_waiting(void)
{
	reset();
	sensor_present = false;
	(void)drv_acpi_intel_hid_attach();
	notify_on_sleep = true;
	intel_hid_step();
	check(sleeps == 1U && count_of("HDEM") == 1U, "waiting: woken and asked once");

	reset();
	sensor_present = false;
	(void)drv_acpi_intel_hid_attach();
	handler(&hid_node, 0xc0U, NULL);
	notify_during_event = true;
	intel_hid_step();
	check(intel_hid_event_waiting, "waiting: the second Notify is marked");
	intel_hid_step();
	check(count_of("HDEM") == 2U && sleeps == 0U, "waiting: both answered without a sleep");
	check(event_count == 8U, "waiting: two taps");
}

/* Without the thread the events are left off and the buttons still work. */
static void
test_no_thread(void)
{
	int error;

	reset();
	thread_error = ENOMEM;
	error = drv_acpi_intel_hid_attach();
	check(error == 0, "no thread: attach succeeds");
	check(!events_turned_on(), "no thread: the events stay off");
	check(count_of("BTNE:1") == 1U, "no thread: the buttons turned on");
	handler(&hid_node, 0xc4U, NULL);
	check(event_count == 2U && events[0].code == KEY_VOLUMEUP, "no thread: the volume button");
	check(objects_alive == 0U, "no thread: every object released");
}

/* A mode other than zero, or controls that cannot be reached, leave the events off. */
static void
test_left_off(void)
{
	reset();
	mode_value = 1U;
	(void)drv_acpi_intel_hid_attach();
	check(!events_turned_on(), "mode: a mode other than zero leaves the events off");

	reset();
	methods = HAS_BTNE | HAS_HDSM | HAS_HDEM;
	(void)drv_acpi_intel_hid_attach();
	check(!events_turned_on(), "no HDMM: the events stay off");

	reset();
	methods = HAS_BTNE | HAS_HDMM | HAS_HDSM;
	(void)drv_acpi_intel_hid_attach();
	check(!events_turned_on(), "no HDEM and no _DSM: the events stay off");

	reset();
	methods = HAS_BTNE | HAS_HDMM | HAS_HDSM | HAS_DSM;
	dsm_mask[0] = 0x0fU;
	dsm_mask[1] = 0x00U;
	(void)drv_acpi_intel_hid_attach();
	check(!events_turned_on(), "_DSM without function 4: the events stay off");
	check(objects_alive == 0U, "left off: every object released");
}

/* Firmware that has only the _DSM is driven through it. */
static void
test_dsm_only(void)
{
	reset();
	sensor_present = false;
	methods = HAS_DSM;
	(void)drv_acpi_intel_hid_attach();
	check(count_of("_DSM:6:1") == 1U, "dsm: BTNE is function 6");
	check(count_of("_DSM:2") == 1U, "dsm: the mode is function 2");
	check(count_of("_DSM:3:1") == 1U, "dsm: HDSM is function 3");
	check(count_of("_DSM:1") == 0U, "dsm: BTNL is never called");

	handler(&hid_node, 0xc0U, NULL);
	intel_hid_step();
	check(count_of("_DSM:4") == 1U, "dsm: HDEM is function 4");
	check(event_count == 4U && is_tap(0U, 247U), "dsm: the wireless key");
	check(objects_alive == 0U, "dsm: every object released");
}

/* A machine without a _DSM works through its methods alone. */
static void
test_methods_only(void)
{
	reset();
	sensor_present = false;
	methods = HAS_BTNE | HAS_HDMM | HAS_HDSM | HAS_HDEM;
	(void)drv_acpi_intel_hid_attach();
	check(count_of("HDSM:1") == 1U, "methods: the events turned on");
	handler(&hid_node, 0xc0U, NULL);
	intel_hid_step();
	check(event_count == 4U && is_tap(0U, 247U), "methods: the wireless key");
	check(objects_alive == 0U, "methods: every object released");
}

/* The button notifications: Home at 0xC2, nothing at 0xC8. */
static void
test_buttons(void)
{
	reset();
	(void)drv_acpi_intel_hid_attach();
	handler(&hid_node, 0xc2U, NULL);
	handler(&hid_node, 0xc3U, NULL);
	check(event_count == 4U && is_tap(0U, KEY_LEFTMETA), "buttons: Home at 0xC2 and 0xC3");
	handler(&hid_node, 0xc8U, NULL);
	handler(&hid_node, 0xc9U, NULL);
	check(event_count == 4U, "buttons: 0xC8 and 0xC9 press nothing");
	handler(&hid_node, 0xc6U, NULL);
	handler(&hid_node, 0xc7U, NULL);
	check(event_count == 8U && is_tap(4U, KEY_VOLUMEDOWN), "buttons: volume down");
}

/* A handler that cannot be installed leaves nothing on; an absent device is not attached. */
static void
test_failures(void)
{
	int error;

	reset();
	install_error = ENOMEM;
	error = drv_acpi_intel_hid_attach();
	check(error == ENOMEM, "install: the error is reported");
	check(!device.registered, "install: the input device is gone");
	check(!events_turned_on() && count_of("BTNE:1") == 0U, "install: nothing turned on");
	check(objects_alive == 0U, "install: every object released");

	reset();
	sta_value = 0U;
	error = drv_acpi_intel_hid_attach();
	check(error == ENODEV, "absent: ENODEV");
	check(count_of("input") == 0U && count_of("thread") == 0U, "absent: nothing is made");

	reset();
	hid_node.hid = "PNP0C40";
	error = drv_acpi_intel_hid_attach();
	check(error == ENODEV, "other device: ENODEV");
	check(objects_alive == 0U, "other device: every object released");
}

/* The power's state as KERN_SYSTEM_GET_POWER would fill it with the form. */
static struct system_power_info
form_info(void)
{
	struct system_power_info info;

	memset(&info, 0, sizeof(info));
	drv_acpi_intel_hid_form(&info);
	return info;
}

/* Whether the state says a known form, and which. */
static bool
form_is(
	bool known,
	bool tablet)
{
	struct system_power_info info;
	bool said_known;
	bool said_tablet;

	info = form_info();
	said_known = (info.known & KERN_SYSTEM_POWER_HAS_FORM) != 0U;
	said_tablet = (info.flags & KERN_SYSTEM_POWER_FLAG_TABLET) != 0U;
	return said_known == known && said_tablet == tablet;
}

/* Whether a post is the form's change to a value. */
static bool
posted_form(
	unsigned index,
	int32_t value)
{
	return posts[index].class_bit == KERN_SYSTEM_EVENT_FORM && posts[index].action == KERN_SYSTEM_EVENT_CHANGE &&
	    posts[index].value == value && strcmp(posts[index].subject, "tablet-form") == 0;
}

/* The values read from a Latitude 5350, which is not a 2-in-1: the sensor's _STA 0 and VGBS 0. */
static void
test_not_a_two_in_one(void)
{
	reset();
	sensor_sta = 0U;
	state_value = 0U;
	(void)drv_acpi_intel_hid_attach();
	check(count_of("sensor._STA") == 1U, "5350: the sensor's _STA is read");
	handler(&hid_node, 0xccU, NULL);
	handler(&hid_node, 0xcdU, NULL);
	check(wakes == 0U && !intel_hid_form_stale, "5350: the form's notifications read nothing");
	drv_acpi_intel_hid_resumed();
	check(!intel_hid_form_stale, "5350: a resume reads nothing");
	check(count_of("_DSM:8") == 0U, "5350: VGBS is never asked");
	check(form_is(false, false), "5350: the form is unknown");
	check(post_count == 0U, "5350: no switch is posted");
	check(objects_alive == 0U, "5350: every object released");

	reset();
	sensor_present = false;
	state_value = 0U;
	(void)drv_acpi_intel_hid_attach();
	check(count_of("_DSM:8") == 0U && form_is(false, false) && post_count == 0U, "no sensor: the form is unknown");
}

/* The sensor's _STA comes before any VGBS, and a laptop at boot posts nothing. */
static void
test_laptop_form(void)
{
	unsigned before;

	reset();
	(void)drv_acpi_intel_hid_attach();
	check(count_of("_DSM:8") == 0U, "laptop: the attach leaves the read to the thread");
	intel_hid_step();
	check(place_of("sensor._STA") < place_of("_DSM:8"), "laptop: _STA before VGBS");
	check(count_of("_DSM:8") == 1U, "laptop: VGBS asked once");
	check(form_is(true, false), "laptop: a known laptop");
	check(post_count == 0U, "laptop: nothing posted at boot");

	before = evaluations;
	handler(&hid_node, 0xcdU, NULL);
	check(evaluations == before, "laptop: the handler evaluates nothing");
	intel_hid_step();
	handler(&hid_node, 0xcdU, NULL);
	intel_hid_step();
	handler(&hid_node, 0xcdU, NULL);
	intel_hid_step();
	check(post_count == 0U, "laptop: the same form three times posts nothing");
	check(objects_alive == 0U, "laptop: every object released");
}

/* Folding and opening post one change each. */
static void
test_fold(void)
{
	reset();
	(void)drv_acpi_intel_hid_attach();
	intel_hid_step();

	state_value = 0U;
	handler(&hid_node, 0xccU, NULL);
	intel_hid_step();
	check(post_count == 1U && posted_form(0U, 1), "fold: one change to a tablet");
	check(form_is(true, true), "fold: the state says a tablet");

	handler(&hid_node, 0xccU, NULL);
	intel_hid_step();
	check(post_count == 1U, "fold: a repeated notification posts nothing");

	state_value = 0x40U;
	handler(&hid_node, 0xcdU, NULL);
	intel_hid_step();
	check(post_count == 2U && posted_form(1U, 0), "fold: one change back to a laptop");
	check(form_is(true, false), "fold: the state says a laptop");
}

/* VGBS, not the notification, decides; a notification that contradicts it changes nothing. */
static void
test_contradiction(void)
{
	reset();
	(void)drv_acpi_intel_hid_attach();
	intel_hid_step();
	handler(&hid_node, 0xccU, NULL);
	intel_hid_step();
	check(post_count == 0U && form_is(true, false), "contradiction: 0xCC with a laptop's state stays a laptop");
}

/* A boot folded, and a state that stops being readable, which counts as a laptop's. */
static void
test_unreadable(void)
{
	reset();
	state_value = 0U;
	(void)drv_acpi_intel_hid_attach();
	intel_hid_step();
	check(post_count == 1U && posted_form(0U, 1), "boot folded: the tablet is posted");

	state_fails = true;
	handler(&hid_node, 0xcdU, NULL);
	intel_hid_step();
	check(post_count == 2U && posted_form(1U, 0), "unreadable: the tablet is taken back");
	check(form_is(false, false), "unreadable: the form is unknown");
	check(objects_alive == 0U, "unreadable: every object released");
}

/* A resume reads the form again and posts only what changed. */
static void
test_resume(void)
{
	reset();
	(void)drv_acpi_intel_hid_attach();
	intel_hid_step();

	drv_acpi_intel_hid_resumed();
	intel_hid_step();
	check(post_count == 0U, "resume: an unchanged form posts nothing");

	state_value = 0U;
	drv_acpi_intel_hid_resumed();
	intel_hid_step();
	check(post_count == 1U && posted_form(0U, 1), "resume: a fold while asleep is posted once");
}

/* One cycle answers an announcement and reads the form, and the other forms of _CID name a sensor. */
static void
test_both_and_identifiers(void)
{
	reset();
	sensor_cid = TEST_CID_NUMBER;
	(void)drv_acpi_intel_hid_attach();
	state_value = 0U;
	handler(&hid_node, 0xc0U, NULL);
	intel_hid_step();
	check(count_of("HDEM") == 1U && event_count == 4U, "both: the key answered");
	check(form_is(true, true), "both: the form read, with a _CID as a number");
	check(sleeps == 0U, "both: no sleep");
	check(objects_alive == 0U, "both: every object released");

	reset();
	sensor_cid = TEST_CID_PACKAGE;
	(void)drv_acpi_intel_hid_attach();
	intel_hid_step();
	check(form_is(true, false), "a _CID package names the sensor");
	check(objects_alive == 0U, "package: every object released");
}

/* Without the thread nothing reads the form. */
static void
test_form_without_thread(void)
{
	reset();
	thread_error = ENOMEM;
	(void)drv_acpi_intel_hid_attach();
	handler(&hid_node, 0xccU, NULL);
	check(form_is(false, false) && post_count == 0U, "no thread: the form stays unknown");
}

int
main(void)
{
	test_attach_order();
	test_wireless_key();
	test_other_event();
	test_waiting();
	test_no_thread();
	test_left_off();
	test_dsm_only();
	test_methods_only();
	test_buttons();
	test_failures();
	test_not_a_two_in_one();
	test_laptop_form();
	test_fold();
	test_contradiction();
	test_unreadable();
	test_resume();
	test_both_and_identifiers();
	test_form_without_thread();

	if (failures != 0) {
		printf("acpi-intel-hid host test: %d FAILED\n", failures);
		return 1;
	}

	printf("acpi-intel-hid host test: PASS\n");
	return 0;
}
