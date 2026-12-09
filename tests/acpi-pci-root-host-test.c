/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/acpi/acpi-pci-root.c and the bus number range
 * of src/drivers/acpi/acpi-resource.c: the PCI host bridges a namespace
 * lists, each with its segment, root bus and last bus, and the _CRS of the
 * bridge of a segment and root bus.
 *
 * The namespace is a fake one: a flat list of devices, each with the
 * objects _HID, _CID, _STA, _SEG, _BBN and _CRS it may have.  The
 * interpreter's functions the two files call are answered from it.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/acpi-pci-root-host-test.c -o build/acpi-pci-root-host-test && \
 *     ./build/acpi-pci-root-host-test
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/acpi/acpi-resource.c"
#include "../src/drivers/acpi/acpi-pci-root.c"

/* The EISA identifier of PNP0A08, as firmware writes EisaId ("PNP0A08"). */
#define FAKE_PNP0A08	0x080ad041ULL

/* The most devices and objects of the fake namespace. */
#define FAKE_DEVICES_MAX	16U
#define FAKE_OBJECTS		6U

/* The objects a fake device may have, in the order of the names below. */
enum fake_object {
	FAKE_HID,
	FAKE_CID,
	FAKE_STA,
	FAKE_SEG,
	FAKE_BBN,
	FAKE_CRS
};

/* The names of the objects, in the order of enum fake_object. */
static const char *const fake_names[FAKE_OBJECTS] = {
	"_HID", "_CID", "_STA", "_SEG", "_BBN", "_CRS"
};

/*
 * One device of the fake namespace: the node the code under test holds,
 * one node per object it may look up, and what each object gives.
 *
 * parent is the index of the device it is below, or -1 at the top.  An
 * object is there when has[] says so.  _HID is an EISA integer, or a
 * string when hid_text is set; _CID is a package of one string when
 * cid_text is set; _CRS is the bytes of crs.
 */
struct fake_device {
	struct drv_acpi_node node;
	struct drv_acpi_node objects[FAKE_OBJECTS];
	int parent;
	bool has[FAKE_OBJECTS];
	uint64_t hid;
	const char *hid_text;
	const char *cid_text;
	uint64_t sta;
	uint64_t seg;
	uint64_t bbn;
	const uint8_t *crs;
	size_t crs_length;
};

/*
 * The fake namespace, the first count devices used, filled by each test
 * before it calls the code under test.
 */
static struct fake_device fake_devices[FAKE_DEVICES_MAX];
static unsigned fake_count;

/* The objects the code under test holds and has not released yet; zero after every test. */
static int fake_live_objects;

/* A WordBusNumber of buses 0x00 to 0x3f, then a DWordMemory window 0x80000000-0xdfffffff. */
static const uint8_t crs_pci0[] = {
	0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x40, 0x00,
	0x87, 0x17, 0x00, 0x00, 0x0c, 0x01,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x80,
	0xff, 0xff, 0xff, 0xdf,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x60,
	0x79, 0x00
};

/* A WordBusNumber of buses 0x40 to 0x42 whose length field says 0, then a DWordMemory window 0x81200000-0x815fffff. */
static const uint8_t crs_pc40[] = {
	0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00,
	0x00, 0x00, 0x40, 0x00, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x87, 0x17, 0x00, 0x00, 0x0c, 0x01,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x20, 0x81,
	0xff, 0xff, 0x5f, 0x81,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x40, 0x00,
	0x79, 0x00
};

/* A DWordMemory window only: no bus number range. */
static const uint8_t crs_no_range[] = {
	0x87, 0x17, 0x00, 0x00, 0x0c, 0x01,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x90,
	0xff, 0xff, 0xff, 0x90,
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x01,
	0x79, 0x00
};

/* A QWordAddress bus number range of buses 0xa0 to 0xbf. */
static const uint8_t crs_qword_bus[] = {
	0x8a, 0x2b, 0x00, 0x02, 0x0c, 0x00,
	0, 0, 0, 0, 0, 0, 0, 0,
	0xa0, 0, 0, 0, 0, 0, 0, 0,
	0xbf, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0,
	0x20, 0, 0, 0, 0, 0, 0, 0,
	0x79, 0x00
};

/* A WordBusNumber whose range runs past the last bus: 0xf0 to 0x1ff. */
static const uint8_t crs_wide_bus[] = {
	0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00,
	0x00, 0x00, 0xf0, 0x00, 0xff, 0x01, 0x00, 0x00, 0x10, 0x01,
	0x79, 0x00
};

/* Empties the fake namespace. */
static void
fake_reset(void)
{
	memset(fake_devices, 0, sizeof(fake_devices));
	fake_count = 0;
}

/* Adds a device below parent (-1 for the top) and reports its index. */
static int
fake_add(
	int parent)
{
	struct fake_device *device;
	unsigned index;

	assert(fake_count < FAKE_DEVICES_MAX);
	device = &fake_devices[fake_count];
	device->parent = parent;
	for (index = 0; index < FAKE_OBJECTS; index++)
		device->objects[index].parent = &device->node;
	fake_count++;
	return (int)(fake_count - 1U);
}

/* Gives a device an EISA _HID. */
static void
fake_hid(
	int index,
	uint64_t hid)
{
	fake_devices[index].has[FAKE_HID] = true;
	fake_devices[index].hid = hid;
}

/* Gives a device an integer object. */
static void
fake_integer(
	int index,
	enum fake_object object,
	uint64_t value)
{
	fake_devices[index].has[object] = true;
	if (object == FAKE_STA)
		fake_devices[index].sta = value;
	else if (object == FAKE_SEG)
		fake_devices[index].seg = value;
	else
		fake_devices[index].bbn = value;
}

/* Gives a device a _CRS. */
static void
fake_crs(
	int index,
	const uint8_t *bytes,
	size_t length)
{
	fake_devices[index].has[FAKE_CRS] = true;
	fake_devices[index].crs = bytes;
	fake_devices[index].crs_length = length;
}

/* Finds the device a node is, or the device and object a node is one of. */
static struct fake_device *
fake_find(
	const struct drv_acpi_node *node,
	int *object)
{
	unsigned index;
	unsigned which;

	for (index = 0; index < fake_count; index++) {
		if (node == &fake_devices[index].node) {
			*object = -1;
			return &fake_devices[index];
		}
		for (which = 0; which < FAKE_OBJECTS; which++) {
			if (node == &fake_devices[index].objects[which]) {
				*object = (int)which;
				return &fake_devices[index];
			}
		}
	}
	return NULL;
}

/* Makes an object of a type for the code under test. */
static struct drv_acpi_object *
fake_object(
	uint8_t type)
{
	struct drv_acpi_object *object;

	object = calloc(1, sizeof(*object));
	assert(object != NULL);
	object->type = type;
	fake_live_objects++;
	return object;
}

/* Evaluates one object of a fake device. */
static struct drv_acpi_object *
fake_evaluate(
	struct fake_device *device,
	int which)
{
	struct drv_acpi_object *object;
	struct drv_acpi_object *element;

	switch (which) {
	case FAKE_HID:
		if (device->hid_text != NULL) {
			object = fake_object(DRV_ACPI_TYPE_STRING);
			object->value.string.text = (char *)device->hid_text;
			object->value.string.length = strlen(device->hid_text);
			return object;
		}
		object = fake_object(DRV_ACPI_TYPE_INTEGER);
		object->value.integer = device->hid;
		return object;
	case FAKE_CID:
		element = fake_object(DRV_ACPI_TYPE_STRING);
		element->value.string.text = (char *)device->cid_text;
		element->value.string.length = strlen(device->cid_text);
		object = fake_object(DRV_ACPI_TYPE_PACKAGE);
		object->value.package.elements = calloc(1, sizeof(*object->value.package.elements));
		assert(object->value.package.elements != NULL);
		object->value.package.elements[0] = element;
		object->value.package.count = 1;
		return object;
	case FAKE_CRS:
		object = fake_object(DRV_ACPI_TYPE_BUFFER);
		object->value.buffer.bytes = (uint8_t *)device->crs;
		object->value.buffer.length = device->crs_length;
		return object;
	default:
		object = fake_object(DRV_ACPI_TYPE_INTEGER);
		if (which == FAKE_STA)
			object->value.integer = device->sta;
		else if (which == FAKE_SEG)
			object->value.integer = device->seg;
		else
			object->value.integer = device->bbn;
		return object;
	}
}

/* The interpreter's entry: the fake namespace needs no lock. */
struct drv_acpi_thread *
drv_acpi_enter(
	struct drv_acpi_thread *storage)
{
	return storage;
}

/* The interpreter's leave. */
void
drv_acpi_leave(
	struct drv_acpi_thread *thread)
{
	(void)thread;
}

/* Visits the fake devices in order, skipping below a device whose visit said so. */
int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	bool skipped[FAKE_DEVICES_MAX];
	unsigned index;
	int parent;
	int decision;

	assert(scope == NULL);
	memset(skipped, 0, sizeof(skipped));
	for (index = 0; index < fake_count; index++) {
		parent = fake_devices[index].parent;
		if (parent >= 0 && skipped[parent]) {
			skipped[index] = true;
			continue;
		}
		decision = visitor(&fake_devices[index].node, parent >= 0 ? 1U : 0U, argument);
		if (decision < 0)
			return decision;
		if (decision > 0)
			skipped[index] = true;
	}
	return 0;
}

/* Every fake node is a device. */
enum drv_acpi_type
drv_acpi_node_type(
	const struct drv_acpi_node *node)
{
	(void)node;
	return DRV_ACPI_TYPE_DEVICE;
}

/* Finds a device's own object. */
int
drv_acpi_lookup(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_node **result)
{
	struct fake_device *device;
	unsigned which;
	int object;

	device = fake_find(scope, &object);
	assert(device != NULL);
	assert(object == -1);
	for (which = 0; which < FAKE_OBJECTS; which++) {
		if (strcmp(path, fake_names[which]) != 0)
			continue;
		if (!device->has[which])
			return ENOENT;
		*result = &device->objects[which];
		return 0;
	}
	return ENOENT;
}

/* Evaluates an object node, or a device's object by name. */
int
drv_acpi_evaluate(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_object **arguments,
	unsigned argument_count,
	struct drv_acpi_object **result)
{
	struct drv_acpi_node *node;
	struct fake_device *device;
	int object;
	int error;

	(void)arguments;
	(void)argument_count;
	*result = NULL;
	node = scope;
	if (path != NULL) {
		error = drv_acpi_lookup(scope, path, &node);
		if (error != 0)
			return error;
	}
	device = fake_find(node, &object);
	assert(device != NULL);
	assert(object >= 0);
	*result = fake_evaluate(device, object);
	return 0;
}

/* Evaluates an integer object. */
int
drv_acpi_evaluate_integer(
	struct drv_acpi_node *scope,
	const char *path,
	uint64_t *value)
{
	struct drv_acpi_object *object;
	int error;

	error = drv_acpi_evaluate(scope, path, NULL, 0, &object);
	if (error != 0)
		return error;
	assert(object->type == DRV_ACPI_TYPE_INTEGER);
	*value = object->value.integer;
	drv_acpi_object_release(object);
	return 0;
}

/* Releases an object and a package's elements. */
void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	uint32_t index;

	if (object == NULL)
		return;
	if (object->type == DRV_ACPI_TYPE_PACKAGE) {
		for (index = 0; index < object->value.package.count; index++)
			drv_acpi_object_release(object->value.package.elements[index]);
		free(object->value.package.elements);
	}
	free(object);
	fake_live_objects--;
}

/* Reports an object's type. */
enum drv_acpi_type
drv_acpi_object_type(
	const struct drv_acpi_object *object)
{
	return (enum drv_acpi_type)object->type;
}

/* Reports an integer object's value. */
uint64_t
drv_acpi_object_integer(
	const struct drv_acpi_object *object)
{
	return object->value.integer;
}

/* Reports a string object's text. */
const char *
drv_acpi_object_string(
	const struct drv_acpi_object *object,
	size_t *length)
{
	*length = object->value.string.length;
	return object->value.string.text;
}

/* Reports a package's element count. */
unsigned
drv_acpi_object_package_count(
	const struct drv_acpi_object *object)
{
	return object->value.package.count;
}

/* Reports a package's element. */
struct drv_acpi_object *
drv_acpi_object_package_element(
	const struct drv_acpi_object *object,
	unsigned index)
{
	return object->value.package.elements[index];
}

/* The bridges drv_acpi_pci_root_foreach() reported, the first count used. */
struct seen_roots {
	struct drv_acpi_pci_root roots[FAKE_DEVICES_MAX];
	unsigned count;
	unsigned stop_after;
};

/* Keeps each bridge; stops after stop_after when it is set. */
static int
seen_visit(
	const struct drv_acpi_pci_root *root,
	void *argument)
{
	struct seen_roots *seen;

	seen = argument;
	seen->roots[seen->count] = *root;
	seen->count++;
	if (seen->stop_after != 0 && seen->count == seen->stop_after)
		return 7;
	return 0;
}

/* The memory windows and bus ranges a bridge's _CRS gave. */
struct seen_resources {
	uint64_t memory_base[4];
	uint64_t memory_length[4];
	unsigned memory_count;
	uint64_t bus_base;
	uint64_t bus_length;
	unsigned bus_count;
};

/* Keeps each memory window and bus range. */
static int
resource_visit(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct seen_resources *seen;

	seen = argument;
	if (resource->kind == DRV_ACPI_RESOURCE_MEMORY) {
		seen->memory_base[seen->memory_count] = resource->base;
		seen->memory_length[seen->memory_count] = resource->length;
		seen->memory_count++;
	} else if (resource->kind == DRV_ACPI_RESOURCE_BUS) {
		assert(resource->producer == 1);
		seen->bus_base = resource->base;
		seen->bus_length = resource->length;
		seen->bus_count++;
	}
	return 0;
}

/*
 * Builds a namespace like QEMU q35's with two pxb-pcie bridges and a
 * Skylake-SP like one, plus bridges that must not be reported.
 */
static void
build_machine(void)
{
	int index;

	fake_reset();

	/* PCI0: EISA PNP0A08, no _STA, _CRS buses 00-3f. */
	index = fake_add(-1);
	fake_hid(index, FAKE_PNP0A08);
	fake_crs(index, crs_pci0, sizeof(crs_pci0));

	/* A PNP0A03 below PCI0: host bridges are not nested, so it is not looked at. */
	index = fake_add(index);
	fake_devices[index].has[FAKE_HID] = true;
	fake_devices[index].hid_text = "PNP0A03";
	fake_integer(index, FAKE_BBN, 0x10);

	/* PC40: string PNP0A08, _BBN 0x40, _STA 0x0f, _CRS buses 40-42 with a zero length field. */
	index = fake_add(-1);
	fake_devices[index].has[FAKE_HID] = true;
	fake_devices[index].hid_text = "PNP0A08";
	fake_integer(index, FAKE_STA, 0x0f);
	fake_integer(index, FAKE_BBN, 0x40);
	fake_crs(index, crs_pc40, sizeof(crs_pc40));

	/* PC70: not present and not functioning. */
	index = fake_add(-1);
	fake_hid(index, FAKE_PNP0A08);
	fake_integer(index, FAKE_STA, 0x00);
	fake_integer(index, FAKE_BBN, 0x70);

	/* PC80: another _HID, _CID PNP0A03, segment 1, _BBN 0x80, no bus range. */
	index = fake_add(-1);
	fake_devices[index].has[FAKE_HID] = true;
	fake_devices[index].hid_text = "ACPI0016";
	fake_devices[index].has[FAKE_CID] = true;
	fake_devices[index].cid_text = "PNP0A03";
	fake_integer(index, FAKE_SEG, 1);
	fake_integer(index, FAKE_BBN, 0x80);
	fake_crs(index, crs_no_range, sizeof(crs_no_range));

	/* PCA0: _BBN 0x99 disagrees with its QWord bus range a0-bf; the range wins. */
	index = fake_add(-1);
	fake_hid(index, FAKE_PNP0A08);
	fake_integer(index, FAKE_STA, 0x08);
	fake_integer(index, FAKE_BBN, 0x99);
	fake_crs(index, crs_qword_bus, sizeof(crs_qword_bus));

	/* PCF0: a range past bus 0xff ends at 0xff. */
	index = fake_add(-1);
	fake_hid(index, FAKE_PNP0A08);
	fake_crs(index, crs_wide_bus, sizeof(crs_wide_bus));

	/* An unrelated device. */
	index = fake_add(-1);
	fake_devices[index].has[FAKE_HID] = true;
	fake_devices[index].hid_text = "PNP0C02";

	/* PCBAD: a segment no PCI address holds. */
	index = fake_add(-1);
	fake_hid(index, FAKE_PNP0A08);
	fake_integer(index, FAKE_SEG, 0x10000);
}

/* Checks one reported bridge. */
static void
expect_root(
	const struct drv_acpi_pci_root *root,
	uint16_t segment,
	uint8_t bus,
	uint8_t last_bus)
{
	if (root->segment != segment || root->bus != bus || root->last_bus != last_bus) {
		fprintf(stderr, "root %04x:%02x-%02x, expected %04x:%02x-%02x\n",
			root->segment, root->bus, root->last_bus, segment, bus, last_bus);
		abort();
	}
}

/* The bridges in use are reported with their segment, root bus and last bus. */
static void
test_foreach(void)
{
	struct seen_roots seen;
	int error;

	build_machine();
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_foreach(seen_visit, &seen);
	assert(error == 0);
	assert(seen.count == 5);
	expect_root(&seen.roots[0], 0, 0x00, 0x3f);
	expect_root(&seen.roots[1], 0, 0x40, 0x42);
	expect_root(&seen.roots[2], 1, 0x80, 0xff);
	expect_root(&seen.roots[3], 0, 0xa0, 0xbf);
	expect_root(&seen.roots[4], 0, 0xf0, 0xff);
	assert(fake_live_objects == 0);

	/* A visitor's stop ends the walk with its value. */
	memset(&seen, 0, sizeof(seen));
	seen.stop_after = 2;
	error = drv_acpi_pci_root_foreach(seen_visit, &seen);
	assert(error == 7);
	assert(seen.count == 2);
	assert(fake_live_objects == 0);

	/* No visitor is refused. */
	error = drv_acpi_pci_root_foreach(NULL, NULL);
	assert(error == EINVAL);
}

/* The _CRS of the bridge of a segment and root bus is the one walked. */
static void
test_resources(void)
{
	struct seen_resources seen;
	int error;

	build_machine();

	/* Bus 0: PCI0's window, and its bus range. */
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_resources_walk(0, 0x00, resource_visit, &seen);
	assert(error == 0);
	assert(seen.memory_count == 1);
	assert(seen.memory_base[0] == 0x80000000ULL);
	assert(seen.memory_length[0] == 0x60000000ULL);
	assert(seen.bus_count == 1);
	assert(seen.bus_base == 0x00 && seen.bus_length == 0x40);

	/* Bus 0x40: PC40's window, not PCI0's; the range counts from minimum to maximum. */
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_resources_walk(0, 0x40, resource_visit, &seen);
	assert(error == 0);
	assert(seen.memory_count == 1);
	assert(seen.memory_base[0] == 0x81200000ULL);
	assert(seen.memory_length[0] == 0x00400000ULL);
	assert(seen.bus_base == 0x40 && seen.bus_length == 3);

	/* Segment 1, bus 0x80: PC80, found by its _BBN. */
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_resources_walk(1, 0x80, resource_visit, &seen);
	assert(error == 0);
	assert(seen.memory_count == 1);
	assert(seen.memory_base[0] == 0x90000000ULL);
	assert(seen.bus_count == 0);

	/* Bus 0xa0 is PCA0's (its _BBN 0x99 names nothing), bus 0x80 of segment 0 is no bridge's. */
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_resources_walk(0, 0xa0, resource_visit, &seen);
	assert(error == 0);
	assert(seen.bus_base == 0xa0 && seen.bus_length == 0x20);
	error = drv_acpi_pci_root_resources_walk(0, 0x99, resource_visit, &seen);
	assert(error == ENOENT);
	error = drv_acpi_pci_root_resources_walk(0, 0x80, resource_visit, &seen);
	assert(error == ENOENT);

	/* A bridge neither present nor functioning, and a nested one, are no bridges. */
	error = drv_acpi_pci_root_resources_walk(0, 0x70, resource_visit, &seen);
	assert(error == ENOENT);
	error = drv_acpi_pci_root_resources_walk(0, 0x10, resource_visit, &seen);
	assert(error == ENOENT);
	assert(fake_live_objects == 0);
}

/* A namespace without any host bridge reports none. */
static void
test_empty(void)
{
	struct seen_roots seen;
	struct seen_resources resources;
	int error;

	fake_reset();
	memset(&seen, 0, sizeof(seen));
	error = drv_acpi_pci_root_foreach(seen_visit, &seen);
	assert(error == 0);
	assert(seen.count == 0);
	error = drv_acpi_pci_root_resources_walk(0, 0, resource_visit, &resources);
	assert(error == ENOENT);
}

int
main(void)
{
	test_foreach();
	test_resources();
	test_empty();
	printf("acpi-pci-root-host-test: PASS\n");
	return 0;
}
