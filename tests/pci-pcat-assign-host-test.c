/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/pci/pci-pcat-assign.c: an unassigned BAR is
 * placed in the windows of the host bridge of its function's root bus, not
 * of bus 0's; a root bus whose host bridge gives no windows keeps its BARs
 * unassigned; and a grown BAR reads the windows of its own root bus's host
 * bridge.
 *
 * The PCI core and the ACPI namespace are fakes: a few root buses, a
 * bridge and functions with configuration spaces of their own, and the
 * _CRS windows of each host bridge.  src/drivers/pci/pci-window.c is
 * compiled as it is.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/pci-pcat-assign-host-test.c -o build/pci-pcat-assign-host-test && \
 *     ./build/pci-pcat-assign-host-test
 */

#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/pci/pci-window.c"
#include "../src/drivers/pci/pci-pcat-assign.c"

/* The most buses, functions and windows of the fake machine. */
#define FAKE_BUSES		8U
#define FAKE_DEVICES		8U
#define FAKE_WINDOWS		4U

/* A fake bus: its numbers and the bus and bridge above it (NULL on a root bus). */
struct drv_pci_bus {
	uint16_t segment;
	uint8_t number;
	struct drv_pci_bus *parent;
	struct drv_pci_device *bridge;
	bool root;
};

/* A fake function: its bus, address, class, BARs, configuration space and whether it waits. */
struct drv_pci_device {
	struct drv_pci_bus *bus;
	struct drv_pci_address address;
	bool bridge;
	bool waits;
	struct drv_pci_bar bars[6];
	unsigned bar_count;
	uint8_t config[256];
};

/* The _CRS memory windows of one host bridge, or none (ENOENT). */
struct fake_host {
	uint16_t segment;
	uint8_t bus;
	bool present;
	uint64_t base[FAKE_WINDOWS];
	uint64_t length[FAKE_WINDOWS];
	unsigned count;
};

/* The fake machine, refilled by each test. */
static struct drv_pci_bus fake_buses[FAKE_BUSES];
static unsigned fake_bus_count;
static struct drv_pci_device fake_devices[FAKE_DEVICES];
static unsigned fake_device_count;
static struct fake_host fake_hosts[FAKE_BUSES];
static unsigned fake_host_count;

/* What the code under test asked for. */
static unsigned walks;
static uint16_t walk_segment[16];
static uint8_t walk_bus[16];
static unsigned probe_deferred_calls;
static unsigned assign_calls;

/* Empties the fake machine. */
static void
fake_reset(void)
{
	memset(fake_buses, 0, sizeof(fake_buses));
	memset(fake_devices, 0, sizeof(fake_devices));
	memset(fake_hosts, 0, sizeof(fake_hosts));
	fake_bus_count = 0;
	fake_device_count = 0;
	fake_host_count = 0;
	walks = 0;
	probe_deferred_calls = 0;
	assign_calls = 0;
}

/* Adds a bus; a NULL bridge makes it a root bus. */
static struct drv_pci_bus *
fake_bus(
	uint16_t segment,
	uint8_t number,
	struct drv_pci_device *bridge)
{
	struct drv_pci_bus *bus;

	assert(fake_bus_count < FAKE_BUSES);
	bus = &fake_buses[fake_bus_count++];
	bus->segment = segment;
	bus->number = number;
	bus->bridge = bridge;
	bus->root = bridge == NULL;
	if (bridge != NULL)
		bus->parent = bridge->bus;
	return bus;
}

/* Adds a function on a bus. */
static struct drv_pci_device *
fake_device(
	struct drv_pci_bus *bus,
	uint8_t slot,
	bool waits)
{
	struct drv_pci_device *device;

	assert(fake_device_count < FAKE_DEVICES);
	device = &fake_devices[fake_device_count++];
	device->bus = bus;
	device->address.segment = bus->segment;
	device->address.bus = bus->number;
	device->address.device = slot;
	device->waits = waits;
	return device;
}

/* Gives a function a memory BAR. */
static void
fake_bar(
	struct drv_pci_device *device,
	unsigned index,
	enum drv_pci_bar_type type,
	uint64_t address,
	uint64_t size,
	bool prefetchable)
{
	device->bars[index].index = index;
	device->bars[index].type = type;
	device->bars[index].bus_address = address;
	device->bars[index].size = size;
	device->bars[index].prefetchable = prefetchable;
	if (device->bar_count <= index)
		device->bar_count = index + 1U;
}

/* Gives a host bridge its windows. */
static struct fake_host *
fake_host(
	uint16_t segment,
	uint8_t bus,
	bool present)
{
	struct fake_host *host;

	host = &fake_hosts[fake_host_count++];
	host->segment = segment;
	host->bus = bus;
	host->present = present;
	return host;
}

/* Adds a window to a host bridge. */
static void
fake_window(
	struct fake_host *host,
	uint64_t base,
	uint64_t length)
{
	host->base[host->count] = base;
	host->length[host->count] = length;
	host->count++;
}

/* Closes a bridge's windows (a base above the limit) in its configuration space. */
static void
fake_bridge_closed(
	struct drv_pci_device *bridge)
{
	bridge->bridge = true;
	bridge->config[0x20] = 0xf0;
	bridge->config[0x21] = 0xff;
	bridge->config[0x24] = 0xf1;
	bridge->config[0x25] = 0xff;
}

/* Opens a bridge's 64-bit prefetchable window from base to limit (1 MiB units). */
static void
fake_bridge_prefetch(
	struct drv_pci_device *bridge,
	uint64_t base,
	uint64_t limit)
{
	uint16_t low_base;
	uint16_t low_limit;

	fake_bridge_closed(bridge);
	low_base = (uint16_t)(((base >> 16) & 0xfff0U) | 0x1U);
	low_limit = (uint16_t)(((limit >> 16) & 0xfff0U) | 0x1U);
	memcpy(&bridge->config[0x24], &low_base, 2);
	memcpy(&bridge->config[0x26], &low_limit, 2);
	bridge->config[0x28] = (uint8_t)(base >> 32);
	bridge->config[0x29] = (uint8_t)(base >> 40);
	bridge->config[0x2c] = (uint8_t)(limit >> 32);
	bridge->config[0x2d] = (uint8_t)(limit >> 40);
}

/* The kernel's allocator and log, over the host's. */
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

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
}

/* Visits the root buses. */
int
drv_pci_foreach_bus(
	drv_pci_bus_iterator_t fn,
	void *arg)
{
	unsigned index;
	int stop;

	for (index = 0; index < fake_bus_count; index++) {
		if (!fake_buses[index].root)
			continue;
		stop = fn(&fake_buses[index], arg);
		if (stop != 0)
			return stop;
	}
	return 0;
}

/* Visits every function. */
int
drv_pci_foreach_device(
	drv_pci_device_iterator_t fn,
	void *arg)
{
	unsigned index;
	int stop;

	for (index = 0; index < fake_device_count; index++) {
		stop = fn(&fake_devices[index], arg);
		if (stop != 0)
			return stop;
	}
	return 0;
}

uint16_t
drv_pci_bus_segment(
	const struct drv_pci_bus *b)
{
	return b != NULL ? b->segment : 0;
}

uint8_t
drv_pci_bus_number(
	const struct drv_pci_bus *b)
{
	return b != NULL ? b->number : 0;
}

struct drv_pci_bus *
drv_pci_bus_parent(
	const struct drv_pci_bus *b)
{
	return b != NULL ? b->parent : NULL;
}

struct drv_pci_device *
drv_pci_bus_bridge(
	const struct drv_pci_bus *b)
{
	return b != NULL ? b->bridge : NULL;
}

struct drv_pci_bus *
drv_pci_device_bus(
	const struct drv_pci_device *d)
{
	return d != NULL ? d->bus : NULL;
}

void
drv_pci_device_address(
	const struct drv_pci_device *d,
	struct drv_pci_address *a)
{
	*a = d->address;
}

bool
drv_pci_device_is_bridge(
	const struct drv_pci_device *d)
{
	return d->bridge;
}

bool
drv_pci_device_probe_deferred(
	const struct drv_pci_device *device)
{
	return device->waits;
}

int
drv_pci_probe_deferred(void)
{
	probe_deferred_calls++;
	return 0;
}

unsigned
drv_pci_device_bar_count(
	const struct drv_pci_device *d)
{
	return d->bar_count;
}

int
drv_pci_device_bar(
	const struct drv_pci_device *d,
	unsigned i,
	struct drv_pci_bar *b)
{
	if (i >= d->bar_count || d->bars[i].type == DRV_PCI_BAR_NONE)
		return ENOENT;
	*b = d->bars[i];
	return 0;
}

int
drv_pci_device_assign_bar(
	struct drv_pci_device *d,
	unsigned i,
	uint64_t a)
{
	assign_calls++;
	d->bars[i].bus_address = a;
	return 0;
}

int
drv_pci_device_resize_bar(
	struct drv_pci_device *d,
	unsigned i,
	uint64_t size)
{
	d->bars[i].size = size;
	return 0;
}

int
drv_pci_device_config_read16(
	struct drv_pci_device *d,
	unsigned o,
	uint16_t *v)
{
	memcpy(v, &d->config[o], 2);
	return 0;
}

int
drv_pci_device_config_read32(
	struct drv_pci_device *d,
	unsigned o,
	uint32_t *v)
{
	memcpy(v, &d->config[o], 4);
	return 0;
}

int
drv_pci_device_config_write16(
	struct drv_pci_device *d,
	unsigned o,
	uint16_t v)
{
	memcpy(&d->config[o], &v, 2);
	return 0;
}

int
drv_pci_device_config_write32(
	struct drv_pci_device *d,
	unsigned o,
	uint32_t v)
{
	memcpy(&d->config[o], &v, 4);
	return 0;
}

/* Walks the windows of the host bridge of a segment and root bus. */
int
drv_acpi_pci_root_resources_walk(
	uint16_t segment,
	uint8_t bus,
	drv_acpi_resource_visitor_t visitor,
	void *argument)
{
	struct drv_acpi_resource resource;
	unsigned index;
	unsigned window;
	int stop;

	assert(walks < 16);
	walk_segment[walks] = segment;
	walk_bus[walks] = bus;
	walks++;
	for (index = 0; index < fake_host_count; index++) {
		if (fake_hosts[index].segment != segment || fake_hosts[index].bus != bus)
			continue;
		if (!fake_hosts[index].present)
			continue;

		/* The bus range first, as firmware writes it, then the windows. */
		memset(&resource, 0, sizeof(resource));
		resource.kind = DRV_ACPI_RESOURCE_BUS;
		resource.base = bus;
		resource.length = 1;
		resource.producer = 1;
		stop = visitor(&resource, argument);
		if (stop != 0)
			return stop;
		for (window = 0; window < fake_hosts[index].count; window++) {
			memset(&resource, 0, sizeof(resource));
			resource.kind = DRV_ACPI_RESOURCE_MEMORY;
			resource.base = fake_hosts[index].base[window];
			resource.length = fake_hosts[index].length[window];
			resource.producer = 1;
			stop = visitor(&resource, argument);
			if (stop != 0)
				return stop;
		}
		return 0;
	}
	return ENOENT;
}

/* The fake machine has no motherboard resource devices. */
int
drv_acpi_system_resources_walk(
	drv_acpi_resource_visitor_t visitor,
	void *argument)
{
	(void)visitor;
	(void)argument;
	return 0;
}

/* Tells whether an address lies in a range. */
static bool
inside(
	uint64_t address,
	uint64_t size,
	uint64_t base,
	uint64_t length)
{
	if (address < base)
		return false;
	if (address + size > base + length)
		return false;
	return true;
}

/*
 * Three root buses like a processor with several root complexes, and a
 * segment of a VMD: each waiting function is placed in its own root's
 * windows.
 */
static void
test_assign_per_root(void)
{
	struct drv_pci_bus *bus0;
	struct drv_pci_bus *bus40;
	struct drv_pci_bus *bus41;
	struct drv_pci_bus *bus80;
	struct drv_pci_bus *vmd;
	struct drv_pci_device *on_bus0;
	struct drv_pci_device *busy_bus0;
	struct drv_pci_device *port40;
	struct drv_pci_device *on_bus40;
	struct drv_pci_device *behind40;
	struct drv_pci_device *on_bus80;
	struct fake_host *host;
	unsigned index;
	bool asked0;
	bool asked40;
	bool asked80;

	fake_reset();

	/* Bus 0: a function waiting for a 64-bit BAR, and one whose BAR is in the way. */
	bus0 = fake_bus(0, 0x00, NULL);
	on_bus0 = fake_device(bus0, 0x15, true);
	fake_bar(on_bus0, 0, DRV_PCI_BAR_MEMORY64, 0, 0x1000, false);
	busy_bus0 = fake_device(bus0, 0x02, false);
	fake_bar(busy_bus0, 0, DRV_PCI_BAR_MEMORY32, 0x80000000ULL, 0x100000, false);
	host = fake_host(0, 0x00, true);
	fake_window(host, 0x80000000ULL, 0x60000000ULL);

	/* Bus 0x40: a waiting 32-bit BAR on the root bus, and a 64-bit one behind its root port. */
	bus40 = fake_bus(0, 0x40, NULL);
	port40 = fake_device(bus40, 0x00, false);
	fake_bridge_closed(port40);
	bus41 = fake_bus(0, 0x41, port40);
	on_bus40 = fake_device(bus40, 0x03, true);
	fake_bar(on_bus40, 0, DRV_PCI_BAR_MEMORY32, 0, 0x4000, false);
	behind40 = fake_device(bus41, 0x00, true);
	fake_bar(behind40, 2, DRV_PCI_BAR_MEMORY64, 0, 0x2000, true);
	host = fake_host(0, 0x40, true);
	fake_window(host, 0x81200000ULL, 0x400000ULL);
	fake_window(host, 0x380800000000ULL, 0x1000000000ULL);

	/* Bus 0x80: a waiting function, but no host bridge gives the bus windows. */
	bus80 = fake_bus(0, 0x80, NULL);
	on_bus80 = fake_device(bus80, 0x00, true);
	fake_bar(on_bus80, 0, DRV_PCI_BAR_MEMORY32, 0, 0x1000, false);

	/* A VMD's root bus: nothing waits there, so its windows are never read. */
	vmd = fake_bus(0xffff, 0xe0, NULL);
	(void)fake_device(vmd, 0x00, false);

	/* Runs the pass. */
	drv_pci_pcat_assign_deferred();

	/* Each root bus with a waiting function read its own bridge's windows, and only those. */
	asked0 = false;
	asked40 = false;
	asked80 = false;
	for (index = 0; index < walks; index++) {
		assert(walk_segment[index] == 0);
		if (walk_bus[index] == 0x00)
			asked0 = true;
		else if (walk_bus[index] == 0x40)
			asked40 = true;
		else if (walk_bus[index] == 0x80)
			asked80 = true;
		else
			abort();
	}
	assert(asked0 && asked40 && asked80);
	assert(walks == 3);

	/* Bus 0's BAR is in PC00's window, clear of the BAR in the way. */
	assert(inside(on_bus0->bars[0].bus_address, 0x1000, 0x80000000ULL, 0x60000000ULL));
	assert(on_bus0->bars[0].bus_address >= 0x80100000ULL);

	/* Bus 0x40's BARs are in PC40's windows: the 32-bit one below 4 GiB, the 64-bit one above. */
	assert(inside(on_bus40->bars[0].bus_address, 0x4000, 0x81200000ULL, 0x400000ULL));
	assert(inside(behind40->bars[2].bus_address, 0x2000, 0x380800000000ULL, 0x1000000000ULL));

	/* Bus 0x80's BAR stays unassigned: PC00's window is not its bridge's. */
	assert(on_bus80->bars[0].bus_address == 0);
	assert(assign_calls == 3);

	/* The functions that waited are attached once. */
	assert(probe_deferred_calls == 1);
}

/* Bus 0 without a readable _CRS still gets the default window. */
static void
test_assign_default_window(void)
{
	struct drv_pci_bus *bus0;
	struct drv_pci_device *on_bus0;

	fake_reset();
	bus0 = fake_bus(0, 0x00, NULL);
	on_bus0 = fake_device(bus0, 0x15, true);
	fake_bar(on_bus0, 0, DRV_PCI_BAR_MEMORY32, 0, 0x1000, false);

	drv_pci_pcat_assign_deferred();

	assert(walks == 1);
	assert(inside(on_bus0->bars[0].bus_address, 0x1000, 0x80000000ULL, 0x70000000ULL));
	assert(probe_deferred_calls == 1);
}

/* Nothing waits: no window is read and nothing is written. */
static void
test_assign_nothing(void)
{
	struct drv_pci_bus *bus0;
	struct drv_pci_device *device;

	fake_reset();
	bus0 = fake_bus(0, 0x00, NULL);
	device = fake_device(bus0, 0x02, false);
	fake_bar(device, 0, DRV_PCI_BAR_MEMORY32, 0, 0x1000, false);

	drv_pci_pcat_assign_deferred();

	assert(walks == 0);
	assert(assign_calls == 0);
	assert(probe_deferred_calls == 1);
}

/* A BAR grows inside the windows of its own root bus's host bridge. */
static void
test_grow_per_root(void)
{
	struct drv_pci_bus *bus0;
	struct drv_pci_bus *bus40;
	struct drv_pci_bus *bus41;
	struct drv_pci_device *port40;
	struct drv_pci_device *gpu;
	struct fake_host *host;
	int error;

	fake_reset();

	/* Bus 0's bridge has only a window below 4 GiB, where the grown BAR could not go. */
	bus0 = fake_bus(0, 0x00, NULL);
	(void)fake_device(bus0, 0x00, false);
	host = fake_host(0, 0x00, true);
	fake_window(host, 0x80000000ULL, 0x60000000ULL);

	/* The GPU behind PC40's root port, its 2 MiB BAR at the start of a 4 MiB prefetchable window. */
	bus40 = fake_bus(0, 0x40, NULL);
	port40 = fake_device(bus40, 0x00, false);
	fake_bridge_prefetch(port40, 0x380800000000ULL, 0x3808003fffffULL);
	bus41 = fake_bus(0, 0x41, port40);
	gpu = fake_device(bus41, 0x00, false);
	fake_bar(gpu, 0, DRV_PCI_BAR_MEMORY64, 0x380800000000ULL, 0x200000, true);
	host = fake_host(0, 0x40, true);
	fake_window(host, 0x380800000000ULL, 0x1000000000ULL);

	/* Grows to 4 MiB in place. */
	error = drv_pci_pcat_grow_bar(gpu, 0, 0x400000);
	assert(error == 0);
	assert(walks == 1);
	assert(walk_segment[0] == 0 && walk_bus[0] == 0x40);
	assert(gpu->bars[0].bus_address == 0x380800000000ULL);
	assert(gpu->bars[0].size == 0x400000);

	/* A root bus without a host bridge has no windows to grow in. */
	fake_hosts[1].present = false;
	walks = 0;
	error = drv_pci_pcat_grow_bar(gpu, 0, 0x800000);
	assert(error == ENOENT);
	assert(walks == 1);
	assert(walk_bus[0] == 0x40);
	assert(gpu->bars[0].size == 0x400000);
}

int
main(void)
{
	test_assign_per_root();
	test_assign_default_window();
	test_assign_nothing();
	test_grow_per_root();
	printf("pci-pcat-assign-host-test: PASS\n");
	return 0;
}
