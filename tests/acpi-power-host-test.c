/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/acpi/acpi-power.c: verifies that an AC
 * notify re-reads batteries, an AC state change schedules delayed battery
 * re-reads at 2 s and 10 s without delaying the 60 s periodic deadline,
 * and a battery notify re-reads the AC adapter.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/acpi-power-host-test.c -o build/acpi-power-host-test && \
 *     ./build/acpi-power-host-test
 */

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <drivers/acpi/acpi.h>

/* Suppress kernel-only headers so acpi-power.c builds on the host. */
#define KERN_KERN_CLOCK_H
#define KERN_KERN_KCRT_H
#define KERN_KERN_KLOG_H
#define KERN_KERN_LOCK_H
#define KERN_KERN_SCHED_H
#define KERN_KERN_SCHED_PRIORITY_H
#define KERN_KERN_SLEEP_H
#define KERN_SYSTEM_EVENT_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_WAITQ_H
#define KERN_UAPI_ERRNO_H

#define KERN_SYSTEM_EVENT_LID		0x01U
#define KERN_SYSTEM_EVENT_AC		0x02U
#define KERN_SYSTEM_EVENT_BATTERY	0x04U
#define KERN_SYSTEM_EVENT_POWER		0x08U
#define KERN_SYSTEM_EVENT_CHANGE	1U
#define KERN_SYSTEM_EVENT_PRESS		2U

#define KERN_SYSTEM_POWER_HAS_LID	0x01U
#define KERN_SYSTEM_POWER_HAS_AC	0x02U
#define KERN_SYSTEM_POWER_HAS_BATTERY	0x04U

#define KERN_SLEEP_WAKE_LID		1U
#define KERN_SLEEP_WAKE_AC		2U
#define KERN_SLEEP_NOTE_BATTERY		3U
#define KERN_SLEEP_WAKE_POWER_BUTTON	4U

#define KERN_LOG_CLASS_ACPI		0

#define LOCK_RANK_DEVICE		1U
#define SCHED_PRIORITY_DEFAULT		0U

struct spinlock {
	int dummy;
};

struct wait_queue {
	uint64_t seq;
};

struct thread {
	int dummy;
};

struct system_power_info {
	uint32_t known;
	uint32_t lid_open;
	uint32_t ac_online;
	uint32_t battery_percent;
	uint32_t battery_charging;
};

struct drv_acpi_node {
	const char *name;
};

struct drv_acpi_object {
	enum drv_acpi_type type;
	uint64_t integer;
	struct drv_acpi_object *elements[4];
	unsigned count;
};

static uint64_t stub_ticks;
static uint64_t stub_last_sleep_deadline;
static unsigned stub_sleep_calls;
static uint64_t stub_psr_value;
static uint64_t stub_bst_state;
static uint64_t stub_bst_remaining = 80;
static uint64_t stub_bix_full = 100;

static unsigned stub_psr_reads;
static unsigned stub_bst_reads;
static unsigned stub_events_posted;
static uint32_t stub_last_event_class;
static int32_t stub_last_event_value;
static char stub_last_event_detail[32];

static struct drv_acpi_object obj_bix;
static struct drv_acpi_object obj_bix_el[4];
static struct drv_acpi_object obj_bst;
static struct drv_acpi_object obj_bst_el[4];

static void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

static void
waitq_init(
	struct wait_queue *wq,
	const char *name)
{
	(void)name;
	wq->seq = 0U;
}

static uint64_t
waitq_sequence(
	struct wait_queue *wq)
{
	return wq->seq;
}

static void
waitq_wake_all(
	struct wait_queue *wq)
{
	wq->seq++;
}

static int
waitq_sleep(
	struct wait_queue *wq,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)wq;
	(void)lock;
	(void)observed;
	(void)flags;
	stub_last_sleep_deadline = deadline;
	stub_sleep_calls++;
	if (stub_ticks < deadline)
		stub_ticks = deadline;
	return 0;
}

static uint64_t
clock_ticks(
	void)
{
	return stub_ticks;
}

static uint64_t
kern_ms_to_ticks(
	uint32_t ms)
{
	return (uint64_t)ms;
}

static uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

static void
kern_logf(
	const char *fmt,
	...)
{
	(void)fmt;
}

static void
kern_logf_debug(
	int log_class,
	const char *fmt,
	...)
{
	(void)log_class;
	(void)fmt;
}

static int
kern_snprintf(
	char *dst,
	size_t size,
	const char *fmt,
	...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(dst, size, fmt, ap);
	va_end(ap);
	return n;
}

static int
kern_strcmp(
	const char *a,
	const char *b)
{
	return strcmp(a, b);
}

static void
kern_system_event_post(
	uint32_t class_bit,
	uint32_t event_type,
	int32_t value,
	const char *subject,
	const char *detail)
{
	(void)event_type;
	(void)subject;
	stub_events_posted++;
	stub_last_event_class = class_bit;
	stub_last_event_value = value;
	snprintf(stub_last_event_detail, sizeof(stub_last_event_detail), "%s", detail ? detail : "");
}

static int
kthread_create(
	void (*fn)(void *),
	void *arg,
	unsigned priority,
	struct thread **out)
{
	static struct thread dummy_thread;

	(void)fn;
	(void)arg;
	(void)priority;
	*out = &dummy_thread;
	return 0;
}

static void
thread_start(
	struct thread *thread)
{
	(void)thread;
}

int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	(void)scope;
	(void)visitor;
	(void)argument;
	return 0;
}

int
drv_acpi_notify_install(
	struct drv_acpi_node *node,
	drv_acpi_notify_handler_t handler,
	void *argument)
{
	(void)node;
	(void)handler;
	(void)argument;
	return 0;
}

int
drv_acpi_gpe_runtime_enable(
	unsigned gpe)
{
	(void)gpe;
	return 0;
}

int
drv_acpi_device_wake_enable(
	struct drv_acpi_node *device,
	enum drv_acpi_device_state state)
{
	(void)device;
	(void)state;
	return 0;
}

int
drv_acpi_evaluate(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_object **arguments,
	unsigned argument_count,
	struct drv_acpi_object **result)
{
	(void)scope;
	(void)arguments;
	(void)argument_count;
	if (strcmp(path, "_BIX") == 0) {
		obj_bix.type = DRV_ACPI_TYPE_PACKAGE;
		obj_bix.count = 4U;
		obj_bix_el[3].type = DRV_ACPI_TYPE_INTEGER;
		obj_bix_el[3].integer = stub_bix_full;
		obj_bix.elements[3] = &obj_bix_el[3];
		*result = &obj_bix;
		return 0;
	}
	if (strcmp(path, "_BST") == 0) {
		stub_bst_reads++;
		obj_bst.type = DRV_ACPI_TYPE_PACKAGE;
		obj_bst.count = 4U;
		obj_bst_el[0].type = DRV_ACPI_TYPE_INTEGER;
		obj_bst_el[0].integer = stub_bst_state;
		obj_bst_el[2].type = DRV_ACPI_TYPE_INTEGER;
		obj_bst_el[2].integer = stub_bst_remaining;
		obj_bst.elements[0] = &obj_bst_el[0];
		obj_bst.elements[2] = &obj_bst_el[2];
		*result = &obj_bst;
		return 0;
	}
	return ENOENT;
}

int
drv_acpi_evaluate_integer(
	struct drv_acpi_node *scope,
	const char *path,
	uint64_t *value)
{
	(void)scope;
	if (strcmp(path, "_PSR") == 0) {
		stub_psr_reads++;
		*value = stub_psr_value;
		return 0;
	}
	if (strcmp(path, "_STA") == 0) {
		*value = 0x1fU;
		return 0;
	}
	return ENOENT;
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
	(void)object;
	if (length != NULL)
		*length = 0U;
	return "";
}

struct drv_acpi_object *
drv_acpi_object_package_element(
	const struct drv_acpi_object *object,
	unsigned index)
{
	if (index >= object->count)
		return NULL;
	return object->elements[index];
}

void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	(void)object;
}

/* The sleep coordinator's note of what woke the system; the host has none. */
void
kern_sleep_note_wake(
	unsigned reason)
{
	(void)reason;
}

/* The 2-in-1's form, which the Intel HID driver keeps; this machine has none. */
void
drv_acpi_intel_hid_form(
	struct system_power_info *info)
{
	(void)info;
}

#include "../src/drivers/acpi/acpi-power.c"

static struct drv_acpi_node ac_node = { "AC" };
static struct drv_acpi_node bat_node = { "BAT0" };

static void
setup_devices(
	void)
{
	memset(power_devices, 0, sizeof(power_devices));
	power_count = 2U;
	power_devices[0].node = &ac_node;
	power_devices[0].kind = POWER_AC;
	snprintf(power_devices[0].subject, sizeof(power_devices[0].subject), "ac");
	power_devices[0].value = 0;

	power_devices[1].node = &bat_node;
	power_devices[1].kind = POWER_BATTERY;
	snprintf(power_devices[1].subject, sizeof(power_devices[1].subject), "battery0");
	power_devices[1].value = 80;
	power_devices[1].charging = false;

	battery_recheck_stage = 0U;
	battery_recheck_deadline = 0U;
	stub_ticks = 1000U;
	stub_sleep_calls = 0U;
	stub_last_sleep_deadline = 0U;
	stub_psr_reads = 0U;
	stub_bst_reads = 0U;
	stub_events_posted = 0U;
	stub_psr_value = 0U;
	stub_bst_state = 0U;
}

/* (a) & (b): AC notify re-reads battery immediately and at +2s and +10s. */
static void
test_ac_notify_and_delayed_rechecks(
	void)
{
	uint64_t periodic_deadline;
	uint64_t t0;

	setup_devices();
	t0 = stub_ticks;
	periodic_deadline = t0 + BATTERY_PERIOD_MS;

	/* AC plugged in; firmware has not updated _BST charging bit yet. */
	stub_psr_value = 1U;
	stub_bst_state = 0U;
	notify_handler(&ac_node, NOTIFY_STATUS, &power_devices[0]);
	assert(power_devices[0].pending);
	assert(power_devices[1].pending);

	power_step(&periodic_deadline);
	assert(stub_psr_reads == 1U);
	assert(stub_bst_reads == 1U);
	assert(power_devices[0].value == 1);
	assert(battery_recheck_stage == 1U);
	assert(battery_recheck_deadline == t0 + BATTERY_RECHECK_FIRST_MS);
	assert(periodic_deadline == t0 + BATTERY_PERIOD_MS);

	/* Next step sleeps until the +2 s recheck, then sees charging=1. */
	stub_bst_state = BATTERY_CHARGING;
	power_step(&periodic_deadline);
	assert(stub_last_sleep_deadline == t0 + BATTERY_RECHECK_FIRST_MS);
	assert(stub_ticks == t0 + BATTERY_RECHECK_FIRST_MS);
	assert(stub_bst_reads == 2U);
	assert(power_devices[1].charging);
	assert(battery_recheck_stage == 2U);
	assert(battery_recheck_deadline == t0 + BATTERY_RECHECK_SECOND_MS);
	assert(periodic_deadline == t0 + BATTERY_PERIOD_MS);

	/* Next step sleeps until the +10 s recheck, leaving 60 s deadline intact. */
	power_step(&periodic_deadline);
	assert(stub_last_sleep_deadline == t0 + BATTERY_RECHECK_SECOND_MS);
	assert(stub_ticks == t0 + BATTERY_RECHECK_SECOND_MS);
	assert(stub_bst_reads == 3U);
	assert(battery_recheck_stage == 0U);
	assert(periodic_deadline == t0 + BATTERY_PERIOD_MS);

	/* Final step sleeps until the original 60 s periodic deadline. */
	power_step(&periodic_deadline);
	assert(stub_last_sleep_deadline == t0 + BATTERY_PERIOD_MS);
	assert(stub_bst_reads == 4U);
	assert(periodic_deadline == t0 + 2U * BATTERY_PERIOD_MS);
}

/* (c): Battery notify also marks AC pending so AC-less-notify firmware updates. */
static void
test_battery_notify_rereads_ac(
	void)
{
	uint64_t periodic_deadline;

	setup_devices();
	periodic_deadline = stub_ticks + BATTERY_PERIOD_MS;
	stub_psr_value = 1U;
	stub_bst_state = BATTERY_CHARGING;

	notify_handler(&bat_node, NOTIFY_STATUS, &power_devices[1]);
	assert(power_devices[0].pending);
	assert(power_devices[1].pending);

	power_step(&periodic_deadline);
	assert(stub_psr_reads == 1U);
	assert(stub_bst_reads == 1U);
	assert(power_devices[0].value == 1);
	assert(power_devices[1].charging);
}

int
main(
	void)
{
	test_ac_notify_and_delayed_rechecks();
	test_battery_notify_rereads_ac();
	printf("acpi-power-host-test: PASS\n");
	return 0;
}
