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
 * and response buffer interface (start method 7) are attached, and so is one
 * whose commands are started through a firmware method, the device's _DSM
 * (start methods 2 and 8), when the firmware has it.  A machine without the
 * table says nothing.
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
#define TPM_TABLE_LOG_SIZE		64U
#define TPM_TABLE_LOG_ADDRESS		68U
#define TPM_TABLE_SIZE_MIN		52U
#define TPM_TABLE_SIZE_LOG		76U
#define TPM_FIFO_ADDRESS		0xfed40000U

/* The identifier of a TPM 2.0 in the namespace, and the present bit of _STA. */
#define TPM_DEVICE_ID			"MSFT0101"
#define TPM_STATUS_PRESENT		0x01U

/*
 * The _DSM of the ACPI start method: its revision, its functions (0 says which
 * there are, 1 starts or cancels a command), the bit of function 1 in what
 * function 0 gives, its arguments, and the UUID as the bytes of its ACPI
 * buffer (the first three fields little endian, the rest as written).
 *
 * Values referenced: TCG ACPI Specification, version 1.4, section 4.1.
 */
#define TPM_DSM_REVISION		0U
#define TPM_DSM_QUERY			0U
#define TPM_DSM_START			1U
#define TPM_DSM_HAS_START		0x02U
#define TPM_DSM_ARGUMENTS		4U
#define TPM_DSM_UUID_LENGTH		16U

static const uint8_t tpm_acpi_uuid[TPM_DSM_UUID_LENGTH] = {
	0xab, 0x6c, 0xbf, 0x6b, 0x63, 0x54, 0x14, 0x47,
	0xb7, 0xcd, 0xf0, 0x20, 0x3c, 0x03, 0x68, 0xd4
};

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
static int tpm_acpi_uses_firmware(const struct tpm_acpi_place *place);
static int tpm_acpi_can_start(struct drv_acpi_node *device);
static int tpm_acpi_dsm(struct drv_acpi_node *device, unsigned function, struct drv_acpi_object **result);
static int tpm_acpi_publish(const struct tpm_acpi_place *place, struct drv_acpi_node *device);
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

	/* A chip started through the firmware needs the method, before anything is mapped. */
	if (tpm_acpi_uses_firmware(&place)) {
		if (device == NULL || !tpm_acpi_can_start(device)) {
			kern_logf("tpm: start method %u needs a firmware method that is not there\n", place.start_method);
			return EOPNOTSUPP;
		}
	}

	/* Maps the registers, starts the chip and publishes its node. */
	error = tpm_acpi_publish(&place, device);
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
	struct drv_acpi_object *result;
	enum drv_acpi_type type;
	uint64_t answer;
	int error;

	/* Function 1 of the device's _DSM. */
	result = NULL;
	error = tpm_acpi_dsm(chip->device, TPM_DSM_START, &result);
	if (error != 0 || result == NULL) {
		drv_acpi_object_release(result);
		return EIO;
	}

	/* The firmware answers with an integer, 0 when it looked at the control area. */
	type = drv_acpi_object_type(result);
	if (type != DRV_ACPI_TYPE_INTEGER) {
		drv_acpi_object_release(result);
		return EIO;
	}
	answer = drv_acpi_object_integer(result);
	drv_acpi_object_release(result);
	if (answer != 0U)
		return EIO;

	/* Succeeded: the firmware took the request. */
	return 0;
}

/*
 * Gives the start method, the address of the registers' page, or of a control
 * area alone, and its size.
 * EOPNOTSUPP, with a line in the log, for a table the driver does not attach.
 */
static int
tpm_acpi_locate(
	const struct tpm_table *table,
	struct tpm_acpi_place *place)
{
	uint64_t address;
	uint64_t in_page;
	size_t size;

	/* A locality's registers, except where a control area stands alone. */
	size = TPM_REGISTERS_SIZE;

	/* The table's start method says how the chip is spoken to. */
	switch (table->start_method) {
	case TPM_START_FIFO:
		/* The FIFO's registers are at the table's address, or at the usual one. */
		address = table->control;
		if (address == 0U)
			address = TPM_FIFO_ADDRESS;
		break;
	case TPM_START_CRB:
	case TPM_START_CRB_ACPI:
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
		/* The control area stands alone, on a 4-byte boundary. */
		if (table->control == 0U || (table->control & 3U) != 0U) {
			kern_logf("tpm: the control area at 0x%llx is not where a chip with a command buffer has it\n",
				  (unsigned long long)table->control);
			return EOPNOTSUPP;
		}
		address = table->control;
		size = TPM_CONTROL_SIZE;
		break;
	default:
		kern_logf("tpm: start method %u is not supported\n", table->start_method);
		return EOPNOTSUPP;
	}

	/* Hands the place to the caller. */
	place->start_method = table->start_method;
	place->address = address;
	place->size = size;

	/* Succeeded: the place is known. */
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

/* Checks that the registers, or the control area alone, are inside one of the device's memory ranges. */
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

/* Takes a memory range that holds all of them; a negative value stops the walk. */
static int
tpm_acpi_resource(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct tpm_acpi_range *range;

	range = argument;
	if (resource->kind != DRV_ACPI_RESOURCE_MEMORY)
		return 0;

	/* The differences cannot wrap once the address is at or past the base and the range holds them. */
	if (range->address < resource->base ||
	    resource->length < range->size ||
	    range->address - resource->base > resource->length - range->size)
		return 0;

	range->inside = 1;
	return -1;
}

/* Tells whether the chip's commands are started through a firmware method. */
static int
tpm_acpi_uses_firmware(
	const struct tpm_acpi_place *place)
{
	if (place->start_method == TPM_START_ACPI)
		return 1;
	if (place->start_method == TPM_START_CRB_ACPI)
		return 1;

	return 0;
}

/* Tells whether the device's _DSM says that it has function 1. */
static int
tpm_acpi_can_start(
	struct drv_acpi_node *device)
{
	struct drv_acpi_object *result;
	const uint8_t *bytes;
	enum drv_acpi_type type;
	size_t length;
	int can;
	int error;

	/* Function 0 gives a buffer of bits, one for each function. */
	result = NULL;
	error = tpm_acpi_dsm(device, TPM_DSM_QUERY, &result);
	if (error != 0 || result == NULL) {
		drv_acpi_object_release(result);
		return 0;
	}

	can = 0;
	type = drv_acpi_object_type(result);
	if (type == DRV_ACPI_TYPE_BUFFER) {
		length = 0U;
		bytes = drv_acpi_object_buffer(result, &length);
		if (bytes != NULL && length >= 1U) {
			if ((bytes[0] & TPM_DSM_HAS_START) != 0U)
				can = 1;
		}
	}
	drv_acpi_object_release(result);

	/* Reports whether function 1 is there. */
	return can;
}

/* Calls one function of the device's start method _DSM. */
static int
tpm_acpi_dsm(
	struct drv_acpi_node *device,
	unsigned function,
	struct drv_acpi_object **result)
{
	struct drv_acpi_object *arguments[TPM_DSM_ARGUMENTS];
	unsigned index;
	int error;

	/* The UUID, the revision, the function, and an empty package. */
	arguments[0] = drv_acpi_object_buffer_new(tpm_acpi_uuid, TPM_DSM_UUID_LENGTH);
	arguments[1] = drv_acpi_object_integer_new(TPM_DSM_REVISION);
	arguments[2] = drv_acpi_object_integer_new(function);
	arguments[3] = drv_acpi_object_package_new(0U);

	/* Refuses to call without every argument. */
	error = 0;
	for (index = 0U; index < TPM_DSM_ARGUMENTS; index++) {
		if (arguments[index] == NULL)
			error = ENOMEM;
	}

	/* The call, when every argument was made. */
	*result = NULL;
	if (error == 0)
		error = drv_acpi_evaluate(device, "_DSM", arguments, TPM_DSM_ARGUMENTS, result);

	/* The arguments are no longer needed. */
	for (index = 0U; index < TPM_DSM_ARGUMENTS; index++)
		drv_acpi_object_release(arguments[index]);

	/* Reports why the function could not be called. */
	if (error != 0)
		return error;

	/* Succeeded: result holds the function's answer, or NULL. */
	return 0;
}

/*
 * Maps the registers, or the control area alone, checks that a chip is behind
 * them, starts the chip and publishes its node.  A failure is logged and gives
 * everything back.
 */
static int
tpm_acpi_publish(
	const struct tpm_acpi_place *place,
	struct drv_acpi_node *device)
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

	/* The registers of locality 0, or the control area alone, uncached. */
	error = kern_device_map(place->address, place->size, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("tpm: the registers were not mapped (error %d)\n", error);
		kern_free(chip);
		return error;
	}
	chip->start_method = place->start_method;

	/* A control area alone shows no locality. */
	if (place->start_method != TPM_START_ACPI)
		chip->registers = mapped;

	/* The firmware method is the device's. */
	if (tpm_acpi_uses_firmware(place))
		chip->device = device;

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
		if (place->start_method == TPM_START_ACPI) {
			chip->control = mapped;
			error = tpm_crb_probe(chip, 0U);
		} else {
			chip->control = chip->registers + TPM_CONTROL_OFFSET;
			error = tpm_crb_probe(chip, place->address);
		}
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

	/* The firmware method was never tried on a machine. */
	if (tpm_acpi_uses_firmware(place))
		kern_logf("tpm: start method %u has not been tried on a machine\n", place->start_method);

	/* A chip that begins stuck or failed is worth a line. */
	if (info.state != SECURITY_STATE_READY)
		kern_logf("tpm: the chip did not answer as it should (state %u)\n", info.state);

	/* Succeeded: the node is published and the chip lives as long as the system. */
	return 0;
}

/* Gives back the mapping and the record of a chip that was not published. */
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
