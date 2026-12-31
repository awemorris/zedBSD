/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM 2.0 the ACPI firmware describes (drivers/tpm/tpm-acpi.h): the TPM2
 * table says which interface the chip has and where, the device MSFT0101
 * whether it is there.
 *
 * A chip with the FIFO interface (start method 6) and one with the command
 * and response buffer interface (start method 7) are attached.  One whose
 * commands are started through a firmware method (start methods 2 and 8) is
 * named in the log and left alone.  A machine without the table says nothing.
 */

#include <drivers/tpm/tpm-acpi.h>

#include "tpm2.h"

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

/*
 * The TPM2 table: the offsets of its fields, the smallest table, the one that
 * has the log's fields, and where the FIFO's registers are when the control
 * area's address is 0.  Every field is little endian.
 *
 * Values referenced: TCG ACPI Specification, version 1.4, Table 7; PC Client
 * Platform TPM Profile for TPM 2.0, version 1.06, Table 16.
 */
#define TPM_TABLE_SIGNATURE		"TPM2"
#define TPM_TABLE_CONTROL		40U
#define TPM_TABLE_START_METHOD		48U
#define TPM_TABLE_LOG_SIZE		68U
#define TPM_TABLE_LOG_ADDRESS		72U
#define TPM_TABLE_SIZE_MIN		52U
#define TPM_TABLE_SIZE_LOG		80U
#define TPM_FIFO_ADDRESS		0xfed40000U

/* The identifier of a TPM 2.0 in the namespace, and the present bit of _STA. */
#define TPM_DEVICE_ID			"MSFT0101"
#define TPM_STATUS_PRESENT		0x01U

/*
 * What the walk of the namespace finds: the first present device named
 * MSFT0101, and whether any device had that name.
 */
struct tpm_acpi_search {
	struct drv_acpi_node *device;
	int named;
};

/* Where a chip's registers are and how they are spoken to, from the table's start method. */
struct tpm_acpi_place {
	uint32_t start_method;
	uint64_t address;
	size_t size;
};

/* The register page looked for in the device's resources. */
struct tpm_acpi_range {
	uint64_t address;
	size_t size;
	int inside;
};

static int tpm_acpi_locate(const struct tpm_table *table, struct tpm_acpi_place *place);
static int tpm_acpi_find_device(struct drv_acpi_node **device);
static int tpm_acpi_find(struct drv_acpi_node *node, unsigned depth, void *argument);
static int tpm_acpi_identifies(struct drv_acpi_node *node, const char *method);
static int tpm_acpi_names(const struct drv_acpi_object *identifier);
static int tpm_acpi_check_resources(struct drv_acpi_node *device, const struct tpm_acpi_place *place);
static int tpm_acpi_resource(const struct drv_acpi_resource *resource, void *argument);
static int tpm_acpi_publish(const struct tpm_acpi_place *place);
static void tpm_acpi_give_up(struct tpm_chip *chip, void *mapped, size_t size);
static uint32_t tpm_acpi_get_le32(const uint8_t *at);
static uint64_t tpm_acpi_get_le64(const uint8_t *at);

/*
 * Finds the machine's TPM 2.0, starts it and publishes its node.
 *
 * Procedure referenced: TCG ACPI Specification, version 1.4, Tables 7 and 8;
 * PC Client Platform TPM Profile for TPM 2.0, version 1.06, section 6.5.
 */
int
drv_tpm_acpi_attach(void)
{
	struct tpm_table table;
	struct tpm_acpi_place place;
	struct drv_acpi_node *device;
	const uint8_t *data;
	size_t size;
	int error;

	/* A machine without the table has no TPM 2.0: nothing is said. */
	error = drv_acpi_table_lookup(TPM_TABLE_SIGNATURE, &data, &size);
	if (error == ENOENT || error == ENODEV)
		return ENODEV;
	if (error != 0) {
		kern_logf("tpm: the TPM2 table was not read (error %d)\n", error);
		return error;
	}

	/* What the table says. */
	error = tpm_acpi_table_decode(data, size, &table);
	if (error != 0) {
		kern_logf("tpm: the TPM2 table of %zu bytes is too short\n", size);
		return error;
	}
	kern_logf("tpm: TPM2 table start=%u control=0x%llx log=0x%llx+%u\n",
		  table.start_method,
		  (unsigned long long)table.control,
		  (unsigned long long)table.log_address,
		  table.log_size);

	/* Which interface the chip has and where its registers are. */
	error = tpm_acpi_locate(&table, &place);
	if (error != 0)
		return error;

	/* A chip switched off in the firmware is left alone. */
	error = tpm_acpi_find_device(&device);
	if (error != 0) {
		kern_logf("tpm: the firmware says the chip is not present\n");
		return error;
	}

	/* The registers are where the device's resources say its memory is. */
	if (device != NULL) {
		error = tpm_acpi_check_resources(device, &place);
		if (error != 0) {
			kern_logf("tpm: the registers at 0x%llx are outside the device's memory\n",
				  (unsigned long long)place.address);
			return error;
		}
	}

	/* Maps the registers, starts the chip and publishes its node. */
	error = tpm_acpi_publish(&place);
	if (error != 0)
		return error;

	/* Succeeded: the chip has a node. */
	return 0;
}

/*
 * Reads the firmware's TPM2 table.
 */
int
tpm_acpi_table_decode(
	const uint8_t *data,
	size_t size,
	struct tpm_table *table)
{
	/* The control area and the start method are in every table. */
	if (size < TPM_TABLE_SIZE_MIN)
		return EINVAL;

	table->control = tpm_acpi_get_le64(data + TPM_TABLE_CONTROL);
	table->start_method = tpm_acpi_get_le32(data + TPM_TABLE_START_METHOD);
	table->log_address = 0U;
	table->log_size = 0U;

	/* The log's place and size are in a longer table only. */
	if (size >= TPM_TABLE_SIZE_LOG) {
		table->log_size = tpm_acpi_get_le32(data + TPM_TABLE_LOG_SIZE);
		table->log_address = tpm_acpi_get_le64(data + TPM_TABLE_LOG_ADDRESS);
	}

	/* Succeeded: the fields are read. */
	return 0;
}

/*
 * Starts the command in the CRB's buffer through the device's _DSM.
 */
int
tpm_acpi_start(
	struct tpm_chip *chip)
{
	(void)chip;

	/* Not implemented yet: no chip started through the firmware is attached. */
	return ENOSYS;
}

/*
 * Gives the start method, the address of the registers' page and its size.
 * EOPNOTSUPP, with a line in the log, for a table the driver does not attach.
 */
static int
tpm_acpi_locate(
	const struct tpm_table *table,
	struct tpm_acpi_place *place)
{
	uint64_t address;
	uint64_t in_page;

	/* The table's start method says how the chip is spoken to. */
	switch (table->start_method) {
	case TPM_START_FIFO:
		/* The FIFO's registers are at the table's address, or at the usual one. */
		address = table->control;
		if (address == 0U)
			address = TPM_FIFO_ADDRESS;
		break;
	case TPM_START_CRB:
		/* The control area lies at its place inside a locality's registers. */
		in_page = table->control & (TPM_REGISTERS_SIZE - 1U);
		if (in_page != TPM_CONTROL_OFFSET) {
			kern_logf("tpm: the control area at 0x%llx is not where a chip with a command buffer has it\n",
				  (unsigned long long)table->control);
			return EOPNOTSUPP;
		}
		address = table->control - TPM_CONTROL_OFFSET;
		break;
	case TPM_START_ACPI:
	case TPM_START_CRB_ACPI:
		kern_logf("tpm: start method %u (command buffer) is not usable yet\n", table->start_method);
		return EOPNOTSUPP;
	default:
		kern_logf("tpm: start method %u is not supported\n", table->start_method);
		return EOPNOTSUPP;
	}

	/* Hands the place to the caller. */
	place->start_method = table->start_method;
	place->address = address;
	place->size = TPM_REGISTERS_SIZE;

	/* Succeeded: the registers' page is known. */
	return 0;
}

/*
 * Looks for the device that says whether the TPM is there.  Gives the first
 * present one in *device, NULL when the namespace names none, which leaves
 * the table to be believed.  ENODEV when every one it names is switched off.
 */
static int
tpm_acpi_find_device(
	struct drv_acpi_node **device)
{
	struct tpm_acpi_search search;

	/* Walks the whole namespace; a visitor's stop is no error. */
	search.device = NULL;
	search.named = 0;
	(void)drv_acpi_walk(NULL, tpm_acpi_find, &search);

	if (search.device == NULL && search.named)
		return ENODEV;

	/* Succeeded: the device, or none at all. */
	*device = search.device;
	return 0;
}

/* Takes the first present device named MSFT0101 and stops the walk there. */
static int
tpm_acpi_find(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct tpm_acpi_search *search;
	enum drv_acpi_type type;
	uint64_t status;
	int identified;
	int error;

	(void)depth;
	search = argument;

	/* Only a device. */
	type = drv_acpi_node_type(node);
	if (type != DRV_ACPI_TYPE_DEVICE)
		return 0;

	/* By its hardware identifier, else by a compatible one. */
	identified = tpm_acpi_identifies(node, "_HID");
	if (!identified)
		identified = tpm_acpi_identifies(node, "_CID");
	if (!identified)
		return 0;
	search->named = 1;

	/* A device without _STA is present. */
	error = drv_acpi_evaluate_integer(node, "_STA", &status);
	if (error == 0 && (status & TPM_STATUS_PRESENT) == 0U)
		return 0;

	/* Succeeded: the chip's device; a negative value stops the walk. */
	search->device = node;
	return -1;
}

/* Tells whether a device's _HID or _CID names the TPM, a _CID also as one of a package. */
static int
tpm_acpi_identifies(
	struct drv_acpi_node *node,
	const char *method)
{
	struct drv_acpi_object *identifier;
	struct drv_acpi_object *element;
	enum drv_acpi_type type;
	unsigned count;
	unsigned index;
	int named;
	int error;

	/* A device without the object is not named by it. */
	identifier = NULL;
	error = drv_acpi_evaluate(node, method, NULL, 0U, &identifier);
	if (error != 0 || identifier == NULL)
		return 0;

	/* One identifier, or a package of them. */
	named = 0;
	type = drv_acpi_object_type(identifier);
	if (type == DRV_ACPI_TYPE_PACKAGE) {
		count = drv_acpi_object_package_count(identifier);
		for (index = 0U; index < count && !named; index++) {
			element = drv_acpi_object_package_element(identifier, index);
			if (element != NULL)
				named = tpm_acpi_names(element);
		}
	} else {
		named = tpm_acpi_names(identifier);
	}

	drv_acpi_object_release(identifier);

	/* Reports whether the TPM's name is there. */
	return named;
}

/* Tells whether one identifier is MSFT0101, which only a string can spell. */
static int
tpm_acpi_names(
	const struct drv_acpi_object *identifier)
{
	const char *text;
	enum drv_acpi_type type;
	size_t length;
	int compared;

	type = drv_acpi_object_type(identifier);
	if (type != DRV_ACPI_TYPE_STRING)
		return 0;

	text = drv_acpi_object_string(identifier, &length);
	if (text == NULL)
		return 0;

	compared = kern_strcmp(text, TPM_DEVICE_ID);
	if (compared != 0)
		return 0;

	return 1;
}

/* Checks that the register page is inside one of the device's memory ranges. */
static int
tpm_acpi_check_resources(
	struct drv_acpi_node *device,
	const struct tpm_acpi_place *place)
{
	struct tpm_acpi_range range;

	/* A device without memory in its _CRS holds no register page. */
	range.address = place->address;
	range.size = place->size;
	range.inside = 0;
	(void)drv_acpi_resources_walk(device, "_CRS", tpm_acpi_resource, &range);
	if (!range.inside)
		return EINVAL;

	/* Succeeded: the page is the device's. */
	return 0;
}

/* Takes a memory range that holds the whole register page; a negative value stops the walk. */
static int
tpm_acpi_resource(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct tpm_acpi_range *range;

	range = argument;
	if (resource->kind != DRV_ACPI_RESOURCE_MEMORY)
		return 0;

	/* The differences cannot wrap once the address is at or past the base and the range holds the page. */
	if (range->address < resource->base ||
	    resource->length < range->size ||
	    range->address - resource->base > resource->length - range->size)
		return 0;

	range->inside = 1;
	return -1;
}

/*
 * Maps the register page, checks that a chip is behind it, starts the chip
 * and publishes its node.  A failure is logged and gives everything back.
 */
static int
tpm_acpi_publish(
	const struct tpm_acpi_place *place)
{
	struct security_info info;
	struct tpm_chip *chip;
	uint64_t deadline;
	void *mapped;
	int error;

	/* The chip's record. */
	chip = kern_calloc(1U, sizeof(*chip));
	if (chip == NULL) {
		kern_logf("tpm: out of memory\n");
		return ENOMEM;
	}

	/* The registers of locality 0, uncached. */
	error = kern_device_map(place->address, place->size, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("tpm: the registers were not mapped (error %d)\n", error);
		kern_free(chip);
		return error;
	}
	chip->registers = mapped;
	chip->start_method = place->start_method;

	/* The chip of the interface the table names answers there. */
	if (place->start_method == TPM_START_FIFO) {
		chip->interface = &tpm_tis_interface;
		error = tpm_tis_probe(chip);
		if (error != 0) {
			kern_logf("tpm: no chip with the FIFO interface at 0x%llx (error %d)\n",
				  (unsigned long long)place->address,
				  error);
		}
	} else {
		chip->interface = &tpm_crb_interface;
		chip->control = chip->registers + TPM_CONTROL_OFFSET;
		error = tpm_crb_probe(chip, place->address);
		if (error != 0) {
			kern_logf("tpm: no chip with the command buffer interface at 0x%llx (error %d)\n",
				  (unsigned long long)place->address,
				  error);
		}
	}
	if (error != 0) {
		tpm_acpi_give_up(chip, mapped, place->size);
		return error;
	}

	/* Talks to the chip for at most TPM_ATTACH_MS; one that does not answer begins STUCK. */
	deadline = clock_ticks() + kern_ms_to_ticks(TPM_ATTACH_MS);
	error = tpm2_start(chip, &info, deadline);
	if (error == 0)
		error = drv_security_register(&tpm2_security_ops, chip, &info, &chip->node);
	if (error != 0) {
		kern_logf("tpm: the node was not published (error %d)\n", error);
		tpm_crb_release(chip);
		tpm_acpi_give_up(chip, mapped, place->size);
		return error;
	}

	/* A chip that begins stuck or failed is worth a line. */
	if (info.state != SECURITY_STATE_READY)
		kern_logf("tpm: the chip did not answer as it should (state %u)\n", info.state);

	/* Succeeded: the node is published and the chip lives as long as the system. */
	return 0;
}

/* Gives back the register page and the record of a chip that was not published. */
static void
tpm_acpi_give_up(
	struct tpm_chip *chip,
	void *mapped,
	size_t size)
{
	/* The mapping first, then the record. */
	(void)kern_device_unmap(mapped, size);
	kern_free(chip);
}

/* Reads a little-endian 32-bit word. */
static uint32_t
tpm_acpi_get_le32(
	const uint8_t *at)
{
	uint32_t value;

	/* The first byte is the lowest one. */
	value = (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);

	return value;
}

/* Reads a little-endian 64-bit word. */
static uint64_t
tpm_acpi_get_le64(
	const uint8_t *at)
{
	uint64_t low;
	uint64_t high;
	uint64_t value;

	/* The low half is first. */
	low = tpm_acpi_get_le32(at);
	high = tpm_acpi_get_le32(at + 4U);
	value = low | (high << 32);

	return value;
}
