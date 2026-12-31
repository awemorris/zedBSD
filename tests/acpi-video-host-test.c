/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/acpi/acpi-video.c over a namespace of fake
 * devices: which devices are taken as display outputs, that they share one
 * input device, which notifications press which key, and what happens when
 * the input device or a handler cannot be set up.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The kernel's errno values are the host's here, so its header stays out. */
#define KERN_UAPI_ERRNO_H

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/input-capability.h>
#include <drivers/kapi/input-device.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>

/* The most nodes, handlers and events one case uses. */
#define TEST_NODES 48U
#define TEST_EVENTS	64U

/* A fake namespace node: what it is and which names it holds. */
struct drv_acpi_node {
	struct drv_acpi_node *parent;
	enum drv_acpi_type type;
	bool has_adr;
	bool has_dod;
	bool has_dos;
	drv_acpi_notify_handler_t handler;
};

/* A fake input device. */
struct input_device {
	bool registered;
};

/* One event the driver emitted. */
struct test_event {
	uint16_t type;
	uint16_t code;
	int32_t value;
};

static struct drv_acpi_node nodes[TEST_NODES];
static unsigned node_count;
static struct input_device device;
static struct test_event events[TEST_EVENTS];
static unsigned event_count;
static unsigned register_calls;
static unsigned unregister_calls;
static unsigned install_calls;
static unsigned log_lines;
static int register_error;
static int install_error;
static struct input_device_info registered_info;
static struct input_capability registered_capabilities[8];
static int failures;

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

int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	unsigned index;
	int decision;

	/* The nodes in creation order, parents first; a negative report stops the walk as the real one does. */
	(void)scope;
	for (index = 0U; index < node_count; index++) {
		decision = visitor(&nodes[index], 0U, argument);
		if (decision < 0)
			return decision;
	}

	return 0;
}

enum drv_acpi_type
drv_acpi_node_type(
	const struct drv_acpi_node *node)
{
	return node->type;
}

int
drv_acpi_lookup(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_node **result)
{
	/* A relative name is the scope's own; "^" is the parent's; nothing is searched for upward. */
	*result = scope;
	if (strcmp(path, "_ADR") == 0 && scope->has_adr)
		return 0;
	if (strcmp(path, "_DOD") == 0 && scope->has_dod)
		return 0;
	if (strcmp(path, "_DOS") == 0 && scope->has_dos)
		return 0;
	if (strcmp(path, "^_DOD") == 0 && scope->parent != NULL && scope->parent->has_dod)
		return 0;
	if (strcmp(path, "^_DOS") == 0 && scope->parent != NULL && scope->parent->has_dos)
		return 0;

	return ENOENT;
}

int
drv_acpi_notify_install(
	struct drv_acpi_node *node,
	drv_acpi_notify_handler_t handler,
	void *argument)
{
	(void)argument;
	install_calls++;
	if (install_error != 0)
		return install_error;

	/* The input device must be there before a handler can press its keys. */
	if (!device.registered) {
		printf("FAIL: a handler was installed before the input device was registered\n");
		failures++;
	}

	node->handler = handler;
	return 0;
}

int
drv_input_device_register(
	const struct input_device_info *info,
	struct input_device **result)
{
	register_calls++;
	if (register_error != 0)
		return register_error;

	registered_info = *info;
	memcpy(registered_capabilities, info->capabilities, info->capability_count * sizeof(info->capabilities[0]));
	device.registered = true;
	*result = &device;
	return 0;
}

void
drv_input_device_unregister(
	struct input_device *input)
{
	unregister_calls++;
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

#include "../src/drivers/acpi/acpi-video.c"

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

/* Empties the namespace, the fakes and the driver's own state. */
static void
reset(void)
{
	memset(nodes, 0, sizeof(nodes));
	memset(&device, 0, sizeof(device));
	memset(events, 0, sizeof(events));
	memset(&registered_info, 0, sizeof(registered_info));
	memset(registered_capabilities, 0, sizeof(registered_capabilities));
	node_count = 0U;
	event_count = 0U;
	register_calls = 0U;
	unregister_calls = 0U;
	install_calls = 0U;
	log_lines = 0U;
	register_error = 0;
	install_error = 0;
	video_input = NULL;
	video_output_count = 0U;
	video_overflow_told = false;
}

/* Adds a device node under a parent. */
static struct drv_acpi_node *
add_node(
	struct drv_acpi_node *parent,
	bool adr)
{
	struct drv_acpi_node *node;

	node = &nodes[node_count];
	node_count++;
	node->parent = parent;
	node->type = DRV_ACPI_TYPE_DEVICE;
	node->has_adr = adr;
	return node;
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

/* An output under an adapter with _DOD or with _DOS is taken; one input device serves both. */
static void
test_outputs(void)
{
	struct drv_acpi_node *dod;
	struct drv_acpi_node *dos;
	struct drv_acpi_node *first;
	struct drv_acpi_node *second;
	int error;

	reset();
	dod = add_node(NULL, true);
	dod->has_dod = true;
	first = add_node(dod, true);
	dos = add_node(NULL, true);
	dos->has_dos = true;
	second = add_node(dos, true);

	error = drv_acpi_video_attach();
	check(error == 0, "outputs: attach succeeds");
	check(first->handler != NULL, "outputs: the output under _DOD has a handler");
	check(second->handler != NULL, "outputs: the output under _DOS has a handler");
	check(dod->handler == NULL && dos->handler == NULL, "outputs: the adapters have no handler");
	check(register_calls == 1U, "outputs: one input device for two outputs");
	check(strcmp(registered_info.name, "ACPI Video Keys") == 0, "outputs: the device's name");
	check(strcmp(registered_info.physical_path, "acpi/video") == 0, "outputs: the device's path");
	check(registered_info.flags == INPUT_DEVICE_KEY_MOMENTARY, "outputs: momentary keys");
	check(registered_info.capability_count == 3U, "outputs: three capabilities");
	check(registered_capabilities[0].type == EV_SYN && registered_capabilities[0].code == SYN_REPORT, "outputs: SYN_REPORT");
	check(registered_capabilities[1].type == EV_KEY && registered_capabilities[1].code == 224U, "outputs: KEY_BRIGHTNESSDOWN");
	check(registered_capabilities[2].type == EV_KEY && registered_capabilities[2].code == 225U, "outputs: KEY_BRIGHTNESSUP");
}

/* A device with an _ADR elsewhere, one without its own _ADR and a node that is no device are left alone. */
static void
test_not_outputs(void)
{
	struct drv_acpi_node *bridge;
	struct drv_acpi_node *adapter;
	struct drv_acpi_node *function;
	struct drv_acpi_node *nameless;
	struct drv_acpi_node *method;
	int error;

	reset();
	bridge = add_node(NULL, true);
	function = add_node(bridge, true);
	adapter = add_node(NULL, true);
	adapter->has_dod = true;
	nameless = add_node(adapter, false);
	method = add_node(adapter, true);
	method->type = DRV_ACPI_TYPE_METHOD;

	error = drv_acpi_video_attach();
	check(error == ENODEV, "not outputs: ENODEV");
	check(function->handler == NULL, "not outputs: an _ADR device under no adapter");
	check(nameless->handler == NULL, "not outputs: a device without _ADR");
	check(method->handler == NULL, "not outputs: a node that is no device");
	check(adapter->handler == NULL, "not outputs: the adapter itself");
	check(register_calls == 0U, "not outputs: no input device");
	check(log_lines == 0U, "not outputs: silent");
}

/* 0x86 presses KEY_BRIGHTNESSUP, 0x87 KEY_BRIGHTNESSDOWN, and no other notification presses anything. */
static void
test_notifications(void)
{
	static const uint32_t quiet[] = { 0x80U, 0x81U, 0x82U, 0x83U, 0x84U, 0x85U, 0x88U, 0x89U };
	struct drv_acpi_node *adapter;
	struct drv_acpi_node *output;
	unsigned index;
	int error;

	reset();
	adapter = add_node(NULL, true);
	adapter->has_dod = true;
	adapter->has_dos = true;
	output = add_node(adapter, true);
	error = drv_acpi_video_attach();
	check(error == 0 && output->handler != NULL, "notifications: attached");
	if (output->handler == NULL)
		return;

	output->handler(output, 0x86U, NULL);
	check(event_count == 4U && is_tap(0U, 225U), "notifications: 0x86 is one press of KEY_BRIGHTNESSUP");

	event_count = 0U;
	output->handler(output, 0x87U, NULL);
	check(event_count == 4U && is_tap(0U, 224U), "notifications: 0x87 is one press of KEY_BRIGHTNESSDOWN");

	event_count = 0U;
	for (index = 0U; index < sizeof(quiet) / sizeof(quiet[0]); index++)
		output->handler(output, quiet[index], NULL);
	check(event_count == 0U, "notifications: the other values press nothing");
}

/* Thirty-two outputs are taken; the rest are left with one log line. */
static void
test_overflow(void)
{
	struct drv_acpi_node *adapter;
	struct drv_acpi_node *outputs[34];
	unsigned index;
	unsigned taken;
	int error;

	reset();
	adapter = add_node(NULL, true);
	adapter->has_dod = true;
	for (index = 0U; index < 34U; index++)
		outputs[index] = add_node(adapter, true);

	error = drv_acpi_video_attach();
	taken = 0U;
	for (index = 0U; index < 34U; index++) {
		if (outputs[index]->handler != NULL)
			taken++;
	}

	check(error == 0, "overflow: attach succeeds");
	check(taken == 32U, "overflow: thirty-two outputs are taken");
	check(log_lines == 1U, "overflow: one line for the rest");
}

/* A failed input device installs no handler; a first handler that fails takes the device away. */
static void
test_failures(void)
{
	struct drv_acpi_node *adapter;
	struct drv_acpi_node *output;
	int error;

	reset();
	adapter = add_node(NULL, true);
	adapter->has_dod = true;
	output = add_node(adapter, true);
	register_error = ENOMEM;
	error = drv_acpi_video_attach();
	check(error == ENOMEM, "failures: the input device's error is reported");
	check(install_calls == 0U && output->handler == NULL, "failures: no handler without the input device");
	check(video_input == NULL, "failures: no input device is kept");

	reset();
	adapter = add_node(NULL, true);
	adapter->has_dod = true;
	output = add_node(adapter, true);
	install_error = ENOMEM;
	error = drv_acpi_video_attach();
	check(error == ENOMEM, "failures: the handler's error is reported");
	check(unregister_calls == 1U && video_input == NULL, "failures: the input device goes without a handler");
}

int
main(void)
{
	test_outputs();
	test_not_outputs();
	test_notifications();
	test_overflow();
	test_failures();

	if (failures != 0) {
		printf("acpi-video-host-test: %d FAILED\n", failures);
		return 1;
	}

	printf("acpi-video-host-test: PASS\n");
	return 0;
}
