/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the device tree binding of the GHCI driver
 * (src/drivers/gpu/ghci/fdt-attach.c) with the device tree reader and the
 * driver's own ghci_device_quiet(), on fake registers.
 *
 * ghci_device_start() is a stand-in that records what the binding filled in
 * and takes the interrupt through the bus operations, as the start does.
 * Every call into the kernel is recorded in a list of events, which a
 * scenario compares with the sequence worked out by hand.
 *
 * Each scenario runs in its own process, since the binding keeps its one
 * record for good:
 *
 *   ghci-fdt-host-test list
 *   ghci-fdt-host-test SCENARIO TREEDIR
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/fdt.h>
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/irq.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/pmem.h>
#include <kern/thread.h>
#include <uapi/errno.h>

#include "drivers/gpu/ghci/fdt-attach.h"
#include "drivers/gpu/ghci/ghci.h"

/* The node's registers and the size of its range, as the trees give them. */
#define NODE_ADDRESS		0x20000000ULL
#define NODE_BYTES		0x100000ULL

/* The events one scenario records. */
#define EVENTS_MAX		64
#define EVENT_BYTES		96

/* How many checks failed. */
static int failures;

/* The kernel calls recorded in order; event_count of them. */
static char events[EVENTS_MAX][EVENT_BYTES];
static int event_count;

/* The fake register window, and what the last mapping of it asked for. */
static uint8_t window[0x1000];
static uint64_t mapped_address;
static size_t mapped_bytes;
static unsigned mapped_attributes;

/* How often each call ran. */
static int maps;
static int unmaps;
static int allocations;
static int frees;
static int logs;
static int sleeps;
static int unregisters;

/* The time in ticks, one a millisecond. */
static uint64_t now;

/* The registered handler. */
static kern_irq_handler_t handler;
static void *handler_argument;
static int handler_irq;

/* How the next unregisters answer: that many EBUSY first (-1 for ever), then 0. */
static int busy_left;

/* How many reads of CTRL still show the reset bit. */
static int resetting_reads;

/* What the stand-in start does, and the device it was given. */
static int start_error;
static int start_keeps_interrupt;
static struct ghci_device *started;
static int starts;

static void expect(const char *name, uint64_t got, uint64_t want);
static void record(const char *format, ...);
static void expect_events(const char *name, const char *const *want, int count);
static int attach_tree(const char *directory, const char *name);
static void expect_refused(const char *directory, const char *name, int want);
static void run_refusals(const char *directory);
static void run_filled(const char *directory);
static void run_coherence(const char *directory, const char *tree, int uncached);
static void run_handler(const char *directory);
static void run_start_fails(const char *directory, int keeps);
static void run_release(const char *directory, int busy, int want, int calls, int waits);
static void run_shutdown_none(const char *directory);
static void run_shutdown(const char *directory, int reading_reset);

/*
 * The kernel's side.
 */

/* Counts the allocation and passes it on. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	allocations++;
	return calloc(count, size);
}

/* Counts the free and passes it on. */
void
kern_free(
	void *pointer)
{
	frees++;
	free(pointer);
}

/* Counts a log record and prints it. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	logs++;
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
}

/* Records what was asked and gives the fake window. */
int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	maps++;
	mapped_address = address;
	mapped_bytes = size;
	mapped_attributes = attributes;
	*mapped = window;
	return 0;
}

/* Counts an unmap and checks that it is the mapping's. */
int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	unmaps++;
	expect("unmapped address", (uint64_t)(uintptr_t)mapped, (uint64_t)(uintptr_t)window);
	expect("unmapped bytes", size, 0x1000U);
	return 0;
}

/* Records a register read; CTRL shows the reset bit while resetting_reads is positive. */
uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	uint32_t offset;

	offset = (uint32_t)((const volatile uint8_t *)address - window);
	record("read %03x", offset);
	if (offset == 0x014U && resetting_reads > 0) {
		resetting_reads--;
		return 1U;
	}
	return 0U;
}

/* Records a register write. */
void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	uint32_t offset;

	offset = (uint32_t)((volatile uint8_t *)address - window);
	record("write %03x %x", offset, value);
}

/* Records the line's mode. */
int
kern_irq_set_mode(
	int irq,
	unsigned trigger,
	unsigned polarity)
{
	record("set-mode %d trigger %u polarity %u", irq, trigger, polarity);
	return 0;
}

/* A line's name is only for listing, so there is nothing to record. */
void
kern_irq_name(
	int irq,
	kern_irq_handler_t function,
	void *argument,
	const char *name)
{
	(void)irq;
	(void)function;
	(void)argument;
	(void)name;
}

/* Records the line's handler. */
int
kern_irq_register(
	int irq,
	kern_irq_handler_t registered,
	void *argument)
{
	record("register %d", irq);
	handler_irq = irq;
	handler = registered;
	handler_argument = argument;
	return 0;
}

/* Answers EBUSY as often as the scenario asks and checks what is removed. */
int
kern_irq_unregister(
	int irq,
	kern_irq_handler_t registered,
	void *argument)
{
	unregisters++;
	expect("unregistered line", (uint64_t)irq, (uint64_t)handler_irq);
	expect("unregistered handler", registered == handler, 1U);
	expect("unregistered argument", argument == handler_argument, 1U);
	if (busy_left != 0) {
		if (busy_left > 0)
			busy_left--;
		return EBUSY;
	}
	return 0;
}

/* Records the unmasking of a line. */
void
kern_irq_unmask(
	int irq)
{
	record("unmask %d", irq);
}

/* Records the end of an interrupt. */
void
kern_irq_send_eoi(
	kern_irq_ack_t acknowledge)
{
	record("eoi %lu", (unsigned long)acknowledge);
}

/* Gives the fake time. */
uint64_t
clock_ticks(
	void)
{
	return now;
}

/* A tick is a millisecond here. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Counts a sleep and moves the time to its end. */
void
kern_thread_sleep_until(
	uint64_t deadline)
{
	sleeps++;
	now = deadline;
}

/* Records the taking of the interrupt lock. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	record("lock");
	return 0UL;
}

/* Records the release, with the mask as it was left under the lock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	record("unlock irq_mask %x", started->irq_mask);
}

/*
 * The driver's side.
 */

/* Records the device's interrupt work. */
int
ghci_cp_interrupt(
	void *argument)
{
	expect("interrupt's device", argument == (void *)started, 1U);
	record("cp-interrupt");
	return 1;
}

/* Records the stopping of the display. */
void
ghci_display_quiet(
	struct ghci_device *device)
{
	expect("quieted device", device == started, 1U);
	record("display-quiet");
}

/* The stand-in start: records the device, takes the interrupt and fails when asked to. */
int
ghci_device_start(
	struct ghci_device *device)
{
	int error;

	starts++;
	started = device;

	/* The start takes the interrupt once the GPU is reset. */
	error = device->bus_ops->interrupt_take(device);
	expect("interrupt taken", (uint64_t)error, 0U);

	/* A start that fails lets the interrupt go unless it cannot. */
	if (start_error != 0) {
		if (start_keeps_interrupt)
			device->interrupt_taken = 1;
		else
			(void)device->bus_ops->interrupt_release(device);
	}
	return start_error;
}

/*
 * The checks.
 */

/* Counts a failed comparison. */
static void
expect(
	const char *name,
	uint64_t got,
	uint64_t want)
{
	if (got == want)
		return;
	failures++;
	printf("FAIL %s: got %llu, want %llu\n", name, (unsigned long long)got, (unsigned long long)want);
}

/* Adds one event to the list. */
static void
record(
	const char *format,
	...)
{
	va_list arguments;

	if (event_count >= EVENTS_MAX) {
		printf("FAIL too many events\n");
		failures++;
		return;
	}
	va_start(arguments, format);
	vsnprintf(events[event_count], EVENT_BYTES, format, arguments);
	va_end(arguments);
	event_count++;
}

/* Compares the list of events with the one wanted. */
static void
expect_events(
	const char *name,
	const char *const *want,
	int count)
{
	int index;

	if (event_count != count) {
		printf("FAIL %s: %d events, want %d\n", name, event_count, count);
		failures++;
	}
	for (index = 0; index < count && index < event_count; index++) {
		if (strcmp(events[index], want[index]) != 0) {
			printf("FAIL %s: event %d is \"%s\", want \"%s\"\n", name, index, events[index], want[index]);
			failures++;
		}
	}
	if (event_count > count) {
		for (index = count; index < event_count; index++)
			printf("FAIL %s: extra event \"%s\"\n", name, events[index]);
	}
}

/* Opens the tree NAME of the directory and attaches it. */
static int
attach_tree(
	const char *directory,
	const char *name)
{
	static uint8_t blob[65536];
	static struct drv_fdt fdt;
	char path[1024];
	FILE *file;
	size_t length;
	int error;

	snprintf(path, sizeof(path), "%s/%s.dtb", directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL cannot open %s\n", path);
		exit(1);
	}
	length = fread(blob, 1U, sizeof(blob), file);
	fclose(file);
	error = drv_fdt_open(&fdt, blob, length);
	if (error != 0) {
		printf("FAIL %s: unreadable tree (%d)\n", name, error);
		exit(1);
	}
	return drv_ghci_fdt_attach(&fdt);
}

/* Attaches a tree that is to be refused with want. */
static void
expect_refused(
	const char *directory,
	const char *name,
	int want)
{
	int error;

	error = attach_tree(directory, name);
	expect(name, (uint64_t)error, (uint64_t)want);
}

/* A tree without a usable node is refused before anything is mapped or started. */
static void
run_refusals(
	const char *directory)
{
	expect_refused(directory, "none", ENOENT);
	expect_refused(directory, "disabled", ENOENT);
	expect_refused(directory, "smallreg", ENXIO);
	expect_refused(directory, "unaligned", ENXIO);
	expect_refused(directory, "nointerrupts", ENXIO);
	expect_refused(directory, "zerointerrupt", ENXIO);
	expect("maps", (uint64_t)maps, 0U);
	expect("allocations", (uint64_t)allocations, 0U);
	expect("starts", (uint64_t)starts, 0U);
	expect("events", (uint64_t)event_count, 0U);
}

/* The values the binding hands to the start, for an enabled node. */
static void
run_filled(
	const char *directory)
{
	static const char *const take[] = {
		"set-mode 1 trigger 1 polarity 0",
		"register 1",
		"unmask 1"
	};

	expect("attach", (uint64_t)attach_tree(directory, "okay"), 0U);
	expect("maps", (uint64_t)maps, 1U);
	expect("mapped address", mapped_address, NODE_ADDRESS);
	expect("mapped bytes", mapped_bytes, 0x1000U);
	expect("mapped attributes", mapped_attributes, KERN_DEVICE_UNCACHED);
	expect("starts", (uint64_t)starts, 1U);
	expect("vendor", started->pci_vendor, 0x5441U);
	expect("device", started->pci_device, 0x4748U);
	expect("registers", started->registers == window, 1U);
	expect("register bytes", started->register_bytes, 0x1000U);
	expect("bar count", started->bar_count, 1U);
	expect("bar address", started->bars[0].physical, NODE_ADDRESS);
	expect("bar bytes", started->bars[0].bytes, NODE_BYTES);
	expect("bus master found", (uint64_t)started->bus_master_found, 0U);
	expect("ring bytes", started->ring_bytes, 0U);
	expect("polled", (uint64_t)started->polled, 0U);
	expect("bus record", started->bus == (void *)started, 1U);
	expect("bus master on", (uint64_t)started->bus_ops->bus_master(started, 1), 0U);
	expect("bus master off", (uint64_t)started->bus_ops->bus_master(started, 0), (uint64_t)ENOTSUP);
	expect_events("interrupt take", take, 3);

	/* A tree with no status is enabled, but a GPU already started is not started again. */
	expect("second attach", (uint64_t)attach_tree(directory, "nostatus"), EALREADY);
	expect("starts after the second", (uint64_t)starts, 1U);
}

/* How the tree's dma-coherent and dma-noncoherent choose the processor's view. */
static void
run_coherence(
	const char *directory,
	const char *tree,
	int uncached)
{
	expect("attach", (uint64_t)attach_tree(directory, tree), 0U);
	expect("host uncached", (uint64_t)started->host_uncached, (uint64_t)uncached);
}

/* The handler does the device's work and then ends the interrupt, once each. */
static void
run_handler(
	const char *directory)
{
	static const char *const served[] = {
		"cp-interrupt",
		"eoi 7"
	};

	expect("attach", (uint64_t)attach_tree(directory, "okay"), 0U);
	event_count = 0;
	handler(1, (kern_irq_ack_t)7, handler_argument);
	expect_events("handler", served, 2);
}

/* A failed start gives back the mapping and the record, or keeps both while the handler may run. */
static void
run_start_fails(
	const char *directory,
	int keeps)
{
	start_error = EIO;
	start_keeps_interrupt = keeps;
	expect("attach", (uint64_t)attach_tree(directory, "okay"), EIO);
	if (keeps) {
		expect("unmaps", (uint64_t)unmaps, 0U);
		expect("frees", (uint64_t)frees, 0U);
		expect("log lines", (uint64_t)logs, 1U);
	} else {
		expect("unmaps", (uint64_t)unmaps, 1U);
		expect("frees", (uint64_t)frees, 1U);
		expect("log lines", (uint64_t)logs, 0U);
	}

	/* Nothing was kept as the started GPU. */
	event_count = 0;
	drv_ghci_fdt_shutdown();
	expect("events at shutdown", (uint64_t)event_count, 0U);
}

/* The release retries a handler still running, a millisecond apart, at most 1000 times. */
static void
run_release(
	const char *directory,
	int busy,
	int want,
	int calls,
	int waits)
{
	int error;

	expect("attach", (uint64_t)attach_tree(directory, "okay"), 0U);
	busy_left = busy;
	error = started->bus_ops->interrupt_release(started);
	expect("release", (uint64_t)error, (uint64_t)want);
	expect("unregisters", (uint64_t)unregisters, (uint64_t)calls);
	expect("sleeps", (uint64_t)sleeps, (uint64_t)waits);

	/* A handler let go is not removed again; a kept one still is. */
	busy_left = 0;
	error = started->bus_ops->interrupt_release(started);
	expect("release again", (uint64_t)error, 0U);
	if (want == 0)
		expect("unregisters after again", (uint64_t)unregisters, (uint64_t)calls);
	else
		expect("unregisters after again", (uint64_t)unregisters, (uint64_t)calls + 1U);
}

/* A shutdown before any attach touches nothing. */
static void
run_shutdown_none(
	const char *directory)
{
	(void)directory;
	drv_ghci_fdt_shutdown();
	expect("events", (uint64_t)event_count, 0U);
}

/*
 * The shutdown stops the display, takes the interrupt enables away under the
 * interrupt lock, and resets the processor, waiting for the reset to end.
 * CTRL is 014h and IRQ_ENABLE 03Ch (ghci-regs.h).
 */
static void
run_shutdown(
	const char *directory,
	int reading_reset)
{
	static const char *const at_once[] = {
		"display-quiet",
		"lock",
		"unlock irq_mask 0",
		"write 03c 0",
		"write 014 1",
		"read 014"
	};
	static const char *const slow[] = {
		"display-quiet",
		"lock",
		"unlock irq_mask 0",
		"write 03c 0",
		"write 014 1",
		"read 014",
		"read 014",
		"read 014"
	};

	expect("attach", (uint64_t)attach_tree(directory, "okay"), 0U);
	started->irq_mask = 0x5U;
	started->reset_wait_ms = 100U;
	resetting_reads = reading_reset;
	event_count = 0;
	drv_ghci_fdt_shutdown();
	if (reading_reset == 0) {
		expect_events("shutdown", at_once, 6);
		expect("sleeps", (uint64_t)sleeps, 0U);
	} else {
		expect_events("shutdown", slow, 8);
		expect("sleeps", (uint64_t)sleeps, 2U);
	}
}

/* Runs the one scenario the command line names, or lists them. */
int
main(
	int argc,
	char **argv)
{
	static const char *const scenarios[] = {
		"refusals",
		"filled",
		"coherent",
		"noncoherent-parent",
		"coherent-parent",
		"coherent-child",
		"silent",
		"handler",
		"start-fails-keeps",
		"start-fails-frees",
		"release-busy-thrice",
		"release-busy-ever",
		"shutdown-none",
		"shutdown",
		"shutdown-slow-reset"
	};
	const char *name;
	const char *directory;
	size_t index;

	if (argc == 2 && strcmp(argv[1], "list") == 0) {
		for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++)
			printf("%s\n", scenarios[index]);
		return 0;
	}
	if (argc != 3) {
		printf("usage: %s list | SCENARIO TREEDIR\n", argv[0]);
		return 2;
	}
	name = argv[1];
	directory = argv[2];

	if (strcmp(name, "refusals") == 0)
		run_refusals(directory);
	else if (strcmp(name, "filled") == 0)
		run_filled(directory);
	else if (strcmp(name, "coherent") == 0)
		run_coherence(directory, "coherent", 0);
	else if (strcmp(name, "noncoherent-parent") == 0)
		run_coherence(directory, "noncoherentparent", 1);
	else if (strcmp(name, "coherent-parent") == 0)
		run_coherence(directory, "coherentparent", 0);
	else if (strcmp(name, "coherent-child") == 0)
		run_coherence(directory, "coherentchild", 0);
	else if (strcmp(name, "silent") == 0)
		run_coherence(directory, "okay", 1);
	else if (strcmp(name, "handler") == 0)
		run_handler(directory);
	else if (strcmp(name, "start-fails-keeps") == 0)
		run_start_fails(directory, 1);
	else if (strcmp(name, "start-fails-frees") == 0)
		run_start_fails(directory, 0);
	else if (strcmp(name, "release-busy-thrice") == 0)
		run_release(directory, 3, 0, 4, 3);
	else if (strcmp(name, "release-busy-ever") == 0)
		run_release(directory, -1, EBUSY, 1000, 1000);
	else if (strcmp(name, "shutdown-none") == 0)
		run_shutdown_none(directory);
	else if (strcmp(name, "shutdown") == 0)
		run_shutdown(directory, 0);
	else if (strcmp(name, "shutdown-slow-reset") == 0)
		run_shutdown(directory, 2);
	else {
		printf("unknown scenario %s\n", name);
		return 2;
	}

	if (failures != 0)
		return 1;
	printf("PASS %s\n", name);
	return 0;
}
