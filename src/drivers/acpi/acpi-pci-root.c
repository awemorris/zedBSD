/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PCI host bridges of the namespace, the address ranges a PCI BAR may
 * be placed in, and those it must stay clear of.
 *
 * A host bridge is a PNP0A03 or PNP0A08 device.  Its _SEG (zero when
 * absent) names its segment; the bus number range of its _CRS names the
 * root bus it presents and the buses behind it, and its _BBN names the
 * root bus when the _CRS gives no range, as Linux reads them
 * (drivers/acpi/pci_root.c, acpi_pci_root_add).  A machine may have many:
 * a processor with several PCIe root complexes gives each its own root
 * bus, which no bridge on bus 0 leads to.  The rest of its _CRS lists the
 * windows it forwards to its buses.  The motherboard resource devices
 * (PNP0C01, PNP0C02) list the ranges the chipset decodes itself, which no
 * BAR may take: Intel's hide devices of the PCH there, and keep their _STA
 * at "functioning, not present" (0x08), so a device is passed over only
 * when it is neither present nor functioning.  All are read with the
 * resource template walker (acpi-resource.c).
 */

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include <drivers/acpi/acpi.h>

#include "aml-internal.h"

/* The EISA identifiers of the host bridges and the motherboard resource devices. */
#define ROOT_PCI_EISA_ID	0x030ad041ULL
#define ROOT_PCIE_EISA_ID	0x080ad041ULL
#define SYSTEM_PNP0C01_EISA_ID	0x010cd041ULL
#define SYSTEM_PNP0C02_EISA_ID	0x020cd041ULL

/* The _STA bits of a present device and of a functioning one. */
#define STATUS_PRESENT		0x01U
#define STATUS_FUNCTIONING	0x08U

/* The most motherboard resource devices whose ranges are read. */
#define SYSTEM_DEVICES_MAX	32U

/* The most host bridges read; a machine with eight sockets of six root complexes each has 48. */
#define ROOT_BRIDGES_MAX	64U

/* The last segment and the last bus a host bridge can name. */
#define ROOT_SEGMENT_LAST	0xffffU
#define ROOT_BUS_LAST		0xffU

/*
 * The kinds of device the namespace walks look for.
 */
enum device_kind {
	DEVICE_PCI_ROOT,
	DEVICE_SYSTEM
};

/*
 * The host bridges the walk found, the first count used.  Like the
 * motherboard resource devices below, their _STA, _SEG, _BBN and _CRS are
 * read after the walk, so that a method that makes names of its own does
 * not change the namespace while it is walked.
 */
struct root_list {
	struct drv_acpi_node *nodes[ROOT_BRIDGES_MAX];
	unsigned count;
};

/*
 * The first bus number range a host bridge's _CRS gives: its first bus
 * and how many buses it holds, once found is set.
 */
struct bus_range {
	bool found;
	uint64_t first;
	uint64_t count;
};

/*
 * The motherboard resource devices the walk found, the first count used.
 * Their _CRS is read after the walk, so that a _CRS method that makes
 * names of its own does not change the namespace while it is walked.
 */
struct system_search {
	struct drv_acpi_node *nodes[SYSTEM_DEVICES_MAX];
	unsigned count;
};

static void root_list_collect(struct root_list *list);
static int root_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static int root_identify(struct drv_acpi_node *node, struct drv_acpi_pci_root *root);
static int bus_range_visit(const struct drv_acpi_resource *resource, void *argument);
static int system_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static bool device_is(struct drv_acpi_node *node, enum device_kind kind);
static bool identifier_is(const struct drv_acpi_object *object, enum device_kind kind);
static bool eisa_is(uint64_t value, enum device_kind kind);
static bool string_is(const char *text, enum device_kind kind);
static bool device_in_use(struct drv_acpi_node *node);
static uint64_t own_integer(struct drv_acpi_node *node, const char *name);

/*
 * Visits every PCI host bridge of the namespace that is present or functioning.
 *
 * The visitor sees the bridges in the namespace's order; a bridge whose
 * segment or root bus cannot be a PCI one is passed over.  The walk
 * reports zero after the last bridge, or the visitor's value when it
 * stops the walk.
 */
int
drv_acpi_pci_root_foreach(
	drv_acpi_pci_root_visitor_t visitor,
	void *argument)
{
	struct root_list list;
	struct drv_acpi_pci_root root;
	unsigned index;
	bool in_use;
	int error;
	int stop;

	/* Refuses a missing visitor. */
	if (visitor == NULL)
		return EINVAL;

	/* Lists the host bridges of the namespace. */
	root_list_collect(&list);

	/* Reports each bridge in use, with its segment and buses. */
	for (index = 0; index < list.count; index++) {
		/* A bridge neither present nor functioning presents no bus. */
		in_use = device_in_use(list.nodes[index]);
		if (!in_use)
			continue;

		/* A bridge whose numbers are out of range is passed over. */
		error = root_identify(list.nodes[index], &root);
		if (error != 0)
			continue;

		/* Hands the bridge to the visitor, which may stop the walk. */
		stop = visitor(&root, argument);
		if (stop != 0)
			return stop;
	}

	/* Succeeded: the visitor saw every host bridge in use. */
	return 0;
}

/*
 * Walks the resources of the host bridge of a PCI segment and root bus.
 *
 * The bridge is the one drv_acpi_pci_root_foreach() reports with that
 * segment and root bus.  Reports ENOENT when the namespace has no such
 * bridge, and otherwise what drv_acpi_resources_walk() reports for its
 * _CRS.
 */
int
drv_acpi_pci_root_resources_walk(
	uint16_t segment,
	uint8_t bus,
	drv_acpi_resource_visitor_t visitor,
	void *argument)
{
	struct root_list list;
	struct drv_acpi_pci_root root;
	struct drv_acpi_node *found;
	unsigned index;
	bool in_use;
	int error;

	/* Refuses a missing visitor. */
	if (visitor == NULL)
		return EINVAL;

	/* Lists the host bridges of the namespace. */
	root_list_collect(&list);

	/* Finds the bridge in use whose segment and root bus are the ones asked for. */
	found = NULL;
	for (index = 0; index < list.count; index++) {
		/* A bridge neither present nor functioning presents no bus. */
		in_use = device_in_use(list.nodes[index]);
		if (!in_use)
			continue;

		/* A bridge whose numbers are out of range is no bridge of a PCI bus. */
		error = root_identify(list.nodes[index], &root);
		if (error != 0)
			continue;

		/* The first bridge of the segment and bus is the one. */
		if (root.segment == segment && root.bus == bus) {
			found = list.nodes[index];
			break;
		}
	}

	/* A namespace without the bridge has no windows to give. */
	if (found == NULL)
		return ENOENT;

	/* Walks the bridge's _CRS. */
	error = drv_acpi_resources_walk(found, NULL, visitor, argument);
	if (error != 0)
		return error;

	/* Succeeded: the visitor saw every resource of the bridge. */
	return 0;
}

/*
 * Walks the resources of every motherboard resource device in use.
 *
 * A device whose _CRS cannot be read is passed over; the walk reports
 * the visitor's value when the visitor stops it.
 */
int
drv_acpi_system_resources_walk(
	drv_acpi_resource_visitor_t visitor,
	void *argument)
{
	struct drv_acpi_thread storage;
	struct drv_acpi_thread *thread;
	struct system_search search;
	unsigned index;
	int error;

	/* Refuses a missing visitor. */
	if (visitor == NULL)
		return EINVAL;

	/* Lists the devices with the interpreter held, so the namespace stays as it is. */
	kern_memset(&search, 0, sizeof(search));
	thread = drv_acpi_enter(&storage);
	(void)drv_acpi_walk(NULL, system_visitor, &search);
	drv_acpi_leave(thread);

	/* Walks each device's _CRS. */
	error = 0;
	for (index = 0; index < search.count; index++) {
		/* A template that cannot be read is passed over; a visitor's stop ends the walk. */
		error = drv_acpi_resources_walk(search.nodes[index], NULL, visitor, argument);
		if (error < 0)
			break;
		error = 0;
	}

	/* Reports the visitor's stop. */
	if (error != 0)
		return error;

	/* Succeeded: the visitor saw the ranges of every device in use. */
	return 0;
}

/* Lists the host bridges of the namespace, with the interpreter held so the namespace stays as it is. */
static void
root_list_collect(
	struct root_list *list)
{
	struct drv_acpi_thread storage;
	struct drv_acpi_thread *thread;

	/* Starts with no bridge. */
	kern_memset(list, 0, sizeof(*list));

	/* Walks the namespace for the bridges. */
	thread = drv_acpi_enter(&storage);
	(void)drv_acpi_walk(NULL, root_visitor, list);
	drv_acpi_leave(thread);
}

/* Keeps each host bridge, and does not look below one. */
static int
root_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct root_list *list;
	enum drv_acpi_type type;
	bool root;

	UNUSED_PARAMETER(depth);

	/* Only a device can be a host bridge. */
	type = drv_acpi_node_type(node);
	if (type != DRV_ACPI_TYPE_DEVICE)
		return 0;

	/* Goes on below a device that is no host bridge. */
	root = device_is(node, DEVICE_PCI_ROOT);
	if (!root)
		return 0;

	/* Keeps the bridge; a full list ends the walk. */
	list = argument;
	list->nodes[list->count] = node;
	list->count++;
	if (list->count >= ROOT_BRIDGES_MAX)
		return -1;

	/* Skips below the bridge: host bridges are not nested. */
	return 1;
}

/*
 * Reads a host bridge's segment, root bus and last bus.
 *
 * Reports EINVAL for a segment or a bus that no PCI address can hold.
 */
static int
root_identify(
	struct drv_acpi_node *node,
	struct drv_acpi_pci_root *root)
{
	struct bus_range range;
	uint64_t segment;
	uint64_t first;
	uint64_t last;

	/* Reads the segment, zero when the bridge gives none. */
	segment = own_integer(node, "_SEG");

	/* Reads the bus number range of the _CRS; a _CRS that cannot be read gives none. */
	kern_memset(&range, 0, sizeof(range));
	(void)drv_acpi_resources_walk(node, NULL, bus_range_visit, &range);

	/*
	 * The range names the root bus and the last bus.  Without one, _BBN
	 * (zero when absent) names the root bus, and every bus after it may
	 * be behind the bridge.
	 */
	if (range.found) {
		first = range.first;
		last = range.first + (range.count - 1U);
	} else {
		first = own_integer(node, "_BBN");
		last = ROOT_BUS_LAST;
	}

	/* Refuses numbers no PCI address holds; a range past the last bus ends at it. */
	if (segment > ROOT_SEGMENT_LAST)
		return EINVAL;
	if (first > ROOT_BUS_LAST)
		return EINVAL;
	if (last > ROOT_BUS_LAST || last < first)
		last = ROOT_BUS_LAST;

	/* Describes the bridge. */
	root->segment = (uint16_t)segment;
	root->bus = (uint8_t)first;
	root->last_bus = (uint8_t)last;

	/* Succeeded: the bridge's numbers are read. */
	return 0;
}

/* Keeps the first bus number range of a host bridge's _CRS. */
static int
bus_range_visit(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct bus_range *range;

	/* Only a bus number range with buses in it names the bridge's buses. */
	if (resource->kind != DRV_ACPI_RESOURCE_BUS)
		return 0;
	if (resource->length == 0U)
		return 0;

	/* A range after the first is left as it is. */
	range = argument;
	if (range->found)
		return 0;

	/* Keeps the range. */
	range->found = true;
	range->first = resource->base;
	range->count = resource->length;

	/* Goes on with the next resource. */
	return 0;
}

/* Keeps each motherboard resource device in use. */
static int
system_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct system_search *search;
	enum drv_acpi_type type;
	bool system;
	bool in_use;

	UNUSED_PARAMETER(depth);

	/* Only a device can be one. */
	type = drv_acpi_node_type(node);
	if (type != DRV_ACPI_TYPE_DEVICE)
		return 0;

	/* Passes over a device of another kind, or one neither present nor functioning. */
	system = device_is(node, DEVICE_SYSTEM);
	if (!system)
		return 0;
	in_use = device_in_use(node);
	if (!in_use)
		return 0;

	/* Keeps the device; a full list ends the walk. */
	search = argument;
	search->nodes[search->count] = node;
	search->count++;
	if (search->count >= SYSTEM_DEVICES_MAX)
		return -1;

	/* Goes on with the next device. */
	return 0;
}

/* Tells whether a device's own _HID or _CID names a device of the kind. */
static bool
device_is(
	struct drv_acpi_node *node,
	enum device_kind kind)
{
	struct drv_acpi_node *found;
	struct drv_acpi_object *object;
	struct drv_acpi_object *element;
	enum drv_acpi_type type;
	unsigned count;
	unsigned index;
	bool matched;
	int error;

	/* The hardware identifier first, when the device has its own. */
	error = drv_acpi_lookup(node, "_HID", &found);
	if (error == 0 && found != NULL) {
		/* A _HID of the kind is enough. */
		object = NULL;
		error = drv_acpi_evaluate(found, NULL, NULL, 0, &object);
		if (error == 0) {
			matched = identifier_is(object, kind);
			drv_acpi_object_release(object);
			if (matched)
				return true;
		}
	}

	/* Then the compatible identifiers, when the device has its own. */
	error = drv_acpi_lookup(node, "_CID", &found);
	if (error != 0 || found == NULL)
		return false;
	object = NULL;
	error = drv_acpi_evaluate(found, NULL, NULL, 0, &object);
	if (error != 0 || object == NULL)
		return false;

	/* A package names several; any of them may be of the kind. */
	matched = false;
	type = drv_acpi_object_type(object);
	if (type == DRV_ACPI_TYPE_PACKAGE) {
		count = drv_acpi_object_package_count(object);
		for (index = 0; index < count; index++) {
			/* The first identifier of the kind is enough. */
			element = drv_acpi_object_package_element(object, index);
			matched = identifier_is(element, kind);
			if (matched)
				break;
		}
	} else {
		matched = identifier_is(object, kind);
	}

	/* The object is no longer needed. */
	drv_acpi_object_release(object);

	/* Succeeded: whether the device is of the kind. */
	return matched;
}

/* Tells whether an identifier object, as an EISA identifier or a string, is of the kind. */
static bool
identifier_is(
	const struct drv_acpi_object *object,
	enum device_kind kind)
{
	enum drv_acpi_type type;
	const char *text;
	uint64_t value;
	size_t length;
	bool matched;

	/* No object names nothing. */
	if (object == NULL)
		return false;

	/* The EISA form. */
	type = drv_acpi_object_type(object);
	if (type == DRV_ACPI_TYPE_INTEGER) {
		value = drv_acpi_object_integer(object);
		matched = eisa_is(value, kind);
		return matched;
	}

	/* The string form. */
	if (type != DRV_ACPI_TYPE_STRING)
		return false;
	text = drv_acpi_object_string(object, &length);
	if (text == NULL)
		return false;
	matched = string_is(text, kind);

	/* Succeeded: whether the string is of the kind. */
	return matched;
}

/* Tells whether an EISA identifier is of the kind. */
static bool
eisa_is(
	uint64_t value,
	enum device_kind kind)
{
	/* A host bridge is PNP0A03 or PNP0A08. */
	if (kind == DEVICE_PCI_ROOT) {
		if (value == ROOT_PCI_EISA_ID)
			return true;
		if (value == ROOT_PCIE_EISA_ID)
			return true;
		return false;
	}

	/* A motherboard resource device is PNP0C01 or PNP0C02. */
	if (value == SYSTEM_PNP0C01_EISA_ID)
		return true;
	if (value == SYSTEM_PNP0C02_EISA_ID)
		return true;

	/* Succeeded: the identifier is of another kind. */
	return false;
}

/* Tells whether a string identifier is of the kind. */
static bool
string_is(
	const char *text,
	enum device_kind kind)
{
	int compared;

	/* A host bridge is PNP0A03 or PNP0A08. */
	if (kind == DEVICE_PCI_ROOT) {
		compared = kern_strcmp(text, "PNP0A03");
		if (compared == 0)
			return true;
		compared = kern_strcmp(text, "PNP0A08");
		if (compared == 0)
			return true;
		return false;
	}

	/* A motherboard resource device is PNP0C01 or PNP0C02. */
	compared = kern_strcmp(text, "PNP0C01");
	if (compared == 0)
		return true;
	compared = kern_strcmp(text, "PNP0C02");
	if (compared == 0)
		return true;

	/* Succeeded: the identifier is of another kind. */
	return false;
}

/* Tells whether a device is present or functioning: its _STA says so, or it has none. */
static bool
device_in_use(
	struct drv_acpi_node *node)
{
	struct drv_acpi_node *found;
	uint64_t status;
	int error;

	/* A device without its own _STA is in use. */
	error = drv_acpi_lookup(node, "_STA", &found);
	if (error != 0 || found == NULL)
		return true;

	/* A _STA that cannot be read leaves the device in use, so its ranges stay reserved. */
	error = drv_acpi_evaluate_integer(found, NULL, &status);
	if (error != 0)
		return true;

	/* A device neither present nor functioning decodes nothing. */
	if ((status & (STATUS_PRESENT | STATUS_FUNCTIONING)) == 0U)
		return false;

	/* Succeeded: the device is in use. */
	return true;
}

/* Reads an integer object of the device's own, zero when it has none or it cannot be read. */
static uint64_t
own_integer(
	struct drv_acpi_node *node,
	const char *name)
{
	struct drv_acpi_node *found;
	uint64_t value;
	int error;

	/* A device without the object gives zero. */
	error = drv_acpi_lookup(node, name, &found);
	if (error != 0 || found == NULL)
		return 0;

	/* An object that cannot be read gives zero too. */
	value = 0;
	error = drv_acpi_evaluate_integer(found, NULL, &value);
	if (error != 0)
		return 0;

	/* Succeeded: the object's value. */
	return value;
}
