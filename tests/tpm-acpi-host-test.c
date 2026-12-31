/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the finding of the TPM 2.0 in the ACPI firmware,
 * src/drivers/tpm/tpm-acpi.c.  The firmware is a fake: a list of TPM2
 * tables, of which the lookup hands out the first, and a namespace of a few
 * devices with their identifiers, _STA, _CRS and _DSM.  The kernel's memory
 * mapping, the two interfaces' probes and the buffers' release, the chip's
 * start and the node's registration are fakes that keep what they were given.
 *
 * The expected values are the ones of the TCG ACPI Specification 1.4 (the
 * table's offsets, every field little endian; section 4.1, the _DSM of the
 * ACPI start method) and of the driver's own promises: what it refuses, and
 * that a machine without a TPM says nothing.
 *
 * Run by tests/tpm-acpi-host-test.sh.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include ACPI_SOURCE

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/pmem.h>

#include <uapi/errno.h>

/* The model's ticks in a millisecond: a tick is 10 ms. */
#define TICK_MS			10U

/* The fake's time when the attachment is made. */
#define FAKE_NOW		1000U

/* Where the FIFO's registers are when the table gives 0. */
#define FIFO_PAGE		0xfed40000ULL

/* Where the control area of a chip with a command buffer lies in its registers' page. */
#define CONTROL_IN_PAGE		0x40U

/* The most devices, resources and identifiers of the fake namespace. */
#define FAKE_DEVICES		4U
#define FAKE_RANGES		3U

/* The log's room. */
#define FAKE_LOG_SIZE		4096U

/* The _DSM of the ACPI start method: its arguments, the revision and the two functions. */
#define DSM_ARGUMENTS		4U
#define DSM_REVISION		0U
#define DSM_QUERY		0U
#define DSM_START		1U

struct drv_acpi_object {
	enum drv_acpi_type type;
	const char *text;
	uint64_t integer;
	const struct drv_acpi_object *elements;
	unsigned count;
	const uint8_t *bytes;
	size_t length;
	int dynamic;		/* made by the fake, and given back by its release */
};

/* What one function of the _DSM answers: an error, nothing, or an integer or a buffer. */
struct fake_answer {
	int error;
	int none;
	enum drv_acpi_type type;
	uint64_t integer;
	uint8_t bytes[2];
	size_t length;
};

struct drv_acpi_node {
	enum drv_acpi_type type;
	const struct drv_acpi_object *hid;
	const struct drv_acpi_object *cid;
	int has_sta;
	uint64_t sta;
	uint64_t range_base[FAKE_RANGES];
	uint64_t range_length[FAKE_RANGES];
	enum drv_acpi_resource_kind range_kind[FAKE_RANGES];
	unsigned ranges;
};

/*
 * What a test sets up and what the driver did with it.
 */
struct fake {
	/* The firmware. */
	int lookup_error;
	const uint8_t *table[2];
	size_t table_size[2];
	unsigned tables;
	struct drv_acpi_node node[FAKE_DEVICES];
	unsigned nodes;

	/* The answers of the fakes below. */
	struct fake_answer query;
	struct fake_answer start_answer;
	int no_memory;
	int map_error;
	int probe_error;
	int register_error;
	uint32_t start_state;

	/* What the driver did. */
	unsigned lookups;
	unsigned walks;
	unsigned allocations;
	unsigned frees;
	unsigned maps;
	unsigned unmaps;
	uint64_t map_address;
	size_t map_size;
	unsigned map_attributes;
	unsigned probes;
	unsigned starts;
	uint64_t start_deadline;
	struct tpm_chip *chip;
	unsigned registers;
	uint32_t register_state;
	const struct drv_security_ops *register_ops;
	const struct tpm_interface_ops *probe_interface;
	uint32_t probe_start_method;
	uint64_t probe_page;
	unsigned releases;
	unsigned unmaps_at_release;
	unsigned queries;
	unsigned start_calls;
	const struct drv_acpi_node *dsm_device;
	const struct drv_acpi_node *probe_device;
	volatile uint8_t *probe_registers;
	volatile uint8_t *probe_control;
	unsigned objects_made;
	unsigned objects_released;
	char log[FAKE_LOG_SIZE];
	unsigned log_lines;
};

static struct fake fake;
static uint8_t fake_page[4096];
static unsigned test_failures;
static unsigned test_checks;

/* The interface and the operations the driver names; the fakes never call them. */
const struct tpm_interface_ops tpm_tis_interface;
const struct tpm_interface_ops tpm_crb_interface;
const struct drv_security_ops tpm2_security_ops;

/* The node's record the registration hands out. */
static int fake_node_record;

#define CHECK(condition) check((condition), #condition, __LINE__)

/* Counts a check and says which failed. */
static void
check(
	int passed,
	const char *text,
	int line)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* The firmware's table lookup: the first of the tables. */
int
drv_acpi_table_lookup(
	const char *signature,
	const uint8_t **data,
	size_t *length)
{
	fake.lookups++;
	CHECK(strcmp(signature, "TPM2") == 0);
	if (fake.lookup_error != 0)
		return fake.lookup_error;
	if (fake.tables == 0U)
		return ENOENT;

	*data = fake.table[0];
	*length = fake.table_size[0];
	return 0;
}

int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	unsigned index;
	int outcome;

	(void)scope;
	fake.walks++;
	for (index = 0U; index < fake.nodes; index++) {
		outcome = visitor(&fake.node[index], 1U, argument);
		if (outcome < 0)
			break;
	}
	return 0;
}

enum drv_acpi_type
drv_acpi_node_type(
	const struct drv_acpi_node *node)
{
	return node->type;
}

/* A new object of the fake's, counted. */
static struct drv_acpi_object *
fake_object(
	enum drv_acpi_type type)
{
	struct drv_acpi_object *object;

	if (fake.no_memory)
		return NULL;
	object = calloc(1U, sizeof(*object));
	object->type = type;
	object->dynamic = 1;
	fake.objects_made++;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_integer_new(
	uint64_t value)
{
	struct drv_acpi_object *object;

	object = fake_object(DRV_ACPI_TYPE_INTEGER);
	if (object != NULL)
		object->integer = value;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_buffer_new(
	const void *bytes,
	size_t length)
{
	struct drv_acpi_object *object;
	uint8_t *copy;

	object = fake_object(DRV_ACPI_TYPE_BUFFER);
	if (object != NULL) {
		copy = malloc(length == 0U ? 1U : length);
		memcpy(copy, bytes, length);
		object->bytes = copy;
		object->length = length;
	}
	return object;
}

struct drv_acpi_object *
drv_acpi_object_package_new(
	uint32_t count)
{
	struct drv_acpi_object *object;

	object = fake_object(DRV_ACPI_TYPE_PACKAGE);
	if (object != NULL)
		object->count = count;
	return object;
}

const uint8_t *
drv_acpi_object_buffer(
	const struct drv_acpi_object *object,
	size_t *length)
{
	if (object->type != DRV_ACPI_TYPE_BUFFER)
		return NULL;
	*length = object->length;
	return object->bytes;
}

/* The _DSM of the ACPI start method: checks what it is asked and answers as the test says. */
static int
fake_dsm(
	struct drv_acpi_node *scope,
	struct drv_acpi_object **arguments,
	unsigned argument_count,
	struct drv_acpi_object **result)
{
	/* 6bbf6cab-5463-4714-b7cd-f0203c0368d4 in the order of an ACPI buffer. */
	static const uint8_t uuid[16] = {
		0xab, 0x6c, 0xbf, 0x6b, 0x63, 0x54, 0x14, 0x47,
		0xb7, 0xcd, 0xf0, 0x20, 0x3c, 0x03, 0x68, 0xd4
	};
	const struct fake_answer *answer;
	struct drv_acpi_object *object;
	uint64_t function;

	CHECK(argument_count == DSM_ARGUMENTS);
	CHECK(arguments[0]->type == DRV_ACPI_TYPE_BUFFER);
	CHECK(arguments[0]->length == sizeof(uuid));
	CHECK(memcmp(arguments[0]->bytes, uuid, sizeof(uuid)) == 0);
	CHECK(arguments[1]->type == DRV_ACPI_TYPE_INTEGER);
	CHECK(arguments[1]->integer == DSM_REVISION);
	CHECK(arguments[2]->type == DRV_ACPI_TYPE_INTEGER);
	CHECK(arguments[3]->type == DRV_ACPI_TYPE_PACKAGE);
	CHECK(arguments[3]->count == 0U);
	fake.dsm_device = scope;

	function = arguments[2]->integer;
	if (function == DSM_QUERY) {
		fake.queries++;
		answer = &fake.query;
	} else {
		CHECK(function == DSM_START);
		fake.start_calls++;
		answer = &fake.start_answer;
	}

	if (answer->error != 0)
		return answer->error;
	if (answer->none) {
		*result = NULL;
		return 0;
	}
	object = fake_object(answer->type);
	object->integer = answer->integer;
	if (answer->type == DRV_ACPI_TYPE_BUFFER) {
		uint8_t *copy;

		copy = malloc(sizeof(answer->bytes));
		memcpy(copy, answer->bytes, sizeof(answer->bytes));
		object->bytes = copy;
		object->length = answer->length;
	}
	*result = object;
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
	const struct drv_acpi_object *found;

	if (strcmp(path, "_DSM") == 0)
		return fake_dsm(scope, arguments, argument_count, result);

	found = NULL;
	if (strcmp(path, "_HID") == 0)
		found = scope->hid;
	if (strcmp(path, "_CID") == 0)
		found = scope->cid;
	if (found == NULL)
		return ENOENT;

	*result = (struct drv_acpi_object *)found;
	return 0;
}

int
drv_acpi_evaluate_integer(
	struct drv_acpi_node *scope,
	const char *path,
	uint64_t *value)
{
	if (strcmp(path, "_STA") != 0 || !scope->has_sta)
		return ENOENT;

	*value = scope->sta;
	return 0;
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
	if (object->type != DRV_ACPI_TYPE_STRING)
		return NULL;
	if (length != NULL)
		*length = strlen(object->text);
	return object->text;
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
	if (index >= object->count)
		return NULL;
	return (struct drv_acpi_object *)&object->elements[index];
}

void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	if (object == NULL || !object->dynamic)
		return;
	fake.objects_released++;
	free((void *)object->bytes);
	free(object);
}

int
drv_acpi_resources_walk(
	struct drv_acpi_node *node,
	const char *method,
	drv_acpi_resource_visitor_t visitor,
	void *argument)
{
	struct drv_acpi_resource resource;
	unsigned index;
	int outcome;

	CHECK(strcmp(method, "_CRS") == 0);
	if (node->ranges == 0U)
		return ENOENT;
	for (index = 0U; index < node->ranges; index++) {
		memset(&resource, 0, sizeof(resource));
		resource.kind = node->range_kind[index];
		resource.base = node->range_base[index];
		resource.length = node->range_length[index];
		outcome = visitor(&resource, argument);
		if (outcome != 0)
			return outcome;
	}
	return 0;
}

int
drv_acpi_node_path(
	const struct drv_acpi_node *node,
	char *buffer,
	size_t size)
{
	(void)node;
	(void)snprintf(buffer, size, "\\_SB.TPM");
	return 0;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	fake.allocations++;
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	fake.frees++;
	free(pointer);
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	fake.maps++;
	fake.map_address = address;
	fake.map_size = size;
	fake.map_attributes = attributes;
	if (fake.map_error != 0)
		return fake.map_error;

	*mapped = fake_page;
	return 0;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	fake.unmaps++;
	CHECK(mapped == fake_page);
	CHECK(size == fake.map_size);
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	used = strlen(fake.log);
	va_start(arguments, format);
	(void)vsnprintf(fake.log + used, sizeof(fake.log) - used, format, arguments);
	va_end(arguments);
	fake.log_lines++;
}

uint64_t
clock_ticks(void)
{
	return FAKE_NOW;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return (milliseconds + TICK_MS - 1U) / TICK_MS;
}

int
tpm_tis_probe(
	struct tpm_chip *chip)
{
	fake.probes++;
	fake.probe_interface = chip->interface;
	fake.probe_start_method = chip->start_method;
	CHECK(chip->registers == fake_page);
	return fake.probe_error;
}

int
tpm_crb_probe(
	struct tpm_chip *chip,
	uint64_t page)
{
	fake.probes++;
	fake.probe_interface = chip->interface;
	fake.probe_start_method = chip->start_method;
	fake.probe_page = page;
	fake.probe_device = chip->device;
	fake.probe_registers = chip->registers;
	fake.probe_control = chip->control;
	return fake.probe_error;
}

void
tpm_crb_release(
	struct tpm_chip *chip)
{
	/* The buffers go before the registers' page does. */
	fake.releases++;
	fake.unmaps_at_release = fake.unmaps;
}

int
tpm2_start(
	struct tpm_chip *chip,
	struct security_info *info,
	uint64_t deadline)
{
	fake.starts++;
	fake.start_deadline = deadline;
	fake.chip = chip;
	CHECK(chip->node == NULL);
	memset(info, 0, sizeof(*info));
	info->state = fake.start_state;
	info->start_method = chip->start_method;
	return 0;
}

int
drv_security_register(
	const struct drv_security_ops *ops,
	void *context,
	const struct security_info *info,
	struct drv_security **security)
{
	fake.registers++;
	fake.register_ops = ops;
	fake.register_state = info->state;
	CHECK(context == fake.chip);
	if (fake.register_error != 0) {
		*security = NULL;
		return fake.register_error;
	}

	*security = (struct drv_security *)&fake_node_record;
	return 0;
}

/* Writes a little-endian field of a table. */
static void
put_le(
	uint8_t *at,
	uint64_t value,
	unsigned bytes)
{
	unsigned index;

	for (index = 0U; index < bytes; index++)
		at[index] = (uint8_t)(value >> (8U * index));
}

/* A TPM2 table: the header's signature and length, the control address, the start method and, when it is long enough, the log. */
static void
make_table(
	uint8_t *table,
	size_t size,
	uint64_t control,
	uint32_t start_method)
{
	memset(table, 0, size);
	if (size >= 8U) {
		memcpy(table, "TPM2", 4U);
		put_le(table + 4, size, 4U);
	}
	if (size >= 52U) {
		put_le(table + 40, control, 8U);
		put_le(table + 48, start_method, 4U);
	}
	if (size >= 76U) {
		put_le(table + 64, 0x10000U, 4U);
		put_le(table + 68, 0x12345678abcdULL, 8U);
	}
}

static const struct drv_acpi_object msft_string = {
	.type = DRV_ACPI_TYPE_STRING, .text = "MSFT0101"
};
static const struct drv_acpi_object st_string = {
	.type = DRV_ACPI_TYPE_STRING, .text = "STM0125"
};
static const struct drv_acpi_object other_string = {
	.type = DRV_ACPI_TYPE_STRING, .text = "PNP0C50"
};
static const struct drv_acpi_object package_elements[2] = {
	{ .type = DRV_ACPI_TYPE_STRING, .text = "PNP0C31" },
	{ .type = DRV_ACPI_TYPE_STRING, .text = "MSFT0101" }
};
static const struct drv_acpi_object msft_package = {
	.type = DRV_ACPI_TYPE_PACKAGE, .elements = package_elements, .count = 2U
};
static const struct drv_acpi_object eisa_integer = {
	.type = DRV_ACPI_TYPE_INTEGER, .integer = 0x310cd041U
};

static uint8_t table_first[128];
static uint8_t table_second[128];

/* Adds a device with the usual 5 pages at the FIFO's address, present and named MSFT0101 by _HID. */
static struct drv_acpi_node *
add_device(void)
{
	struct drv_acpi_node *node;

	node = &fake.node[fake.nodes++];
	memset(node, 0, sizeof(*node));
	node->type = DRV_ACPI_TYPE_DEVICE;
	node->hid = &msft_string;
	node->range_kind[0] = DRV_ACPI_RESOURCE_MEMORY;
	node->range_base[0] = FIFO_PAGE;
	node->range_length[0] = 0x5000U;
	node->ranges = 1U;
	return node;
}

/* A fresh machine: the TPM2 table of a FIFO chip at the usual address, and no device. */
static void
reset(
	uint32_t start_method,
	uint64_t control,
	size_t size)
{
	memset(&fake, 0, sizeof(fake));
	fake.start_state = SECURITY_STATE_READY;
	fake.query.type = DRV_ACPI_TYPE_BUFFER;
	fake.query.bytes[0] = 0x03U;
	fake.query.length = 1U;
	fake.start_answer.type = DRV_ACPI_TYPE_INTEGER;
	make_table(table_first, size, control, start_method);
	fake.table[0] = table_first;
	fake.table_size[0] = size;
	fake.tables = 1U;
}

/* Checks that nothing was mapped, started or published and that every allocation was given back. */
static void
check_nothing_kept(void)
{
	CHECK(fake.registers == 0U);
	CHECK(fake.maps == fake.unmaps + (fake.map_error != 0 ? 1U : 0U));
	CHECK(fake.allocations == fake.frees);
}

/* The table's decoding. */
static void
test_decode(void)
{
	struct tpm_table table;
	uint8_t bytes[128];
	int error;

	make_table(bytes, 51U, 0U, 6U);
	error = tpm_acpi_table_decode(bytes, 51U, &table);
	CHECK(error == EINVAL);
	error = tpm_acpi_table_decode(bytes, 0U, &table);
	CHECK(error == EINVAL);

	make_table(bytes, 52U, 0x0102030405060708ULL, 6U);
	memset(&table, 0xff, sizeof(table));
	error = tpm_acpi_table_decode(bytes, 52U, &table);
	CHECK(error == 0);
	CHECK(table.control == 0x0102030405060708ULL);
	CHECK(table.start_method == 6U);
	CHECK(table.log_address == 0U);
	CHECK(table.log_size == 0U);

	make_table(bytes, 76U, FIFO_PAGE, 7U);
	error = tpm_acpi_table_decode(bytes, 76U, &table);
	CHECK(error == 0);
	CHECK(table.control == FIFO_PAGE);
	CHECK(table.start_method == 7U);
	CHECK(table.log_size == 0x10000U);
	CHECK(table.log_address == 0x12345678abcdULL);

	/* The log's two fields do not fit a table of 75 bytes. */
	error = tpm_acpi_table_decode(bytes, 75U, &table);
	CHECK(error == 0);
	CHECK(table.log_size == 0U);
	CHECK(table.log_address == 0U);

	/* The firmware layer logs a wrong checksum and uses the table anyway, so the fields are read. */
	make_table(bytes, 52U, 0U, 6U);
	bytes[9] = 0x5aU;
	error = tpm_acpi_table_decode(bytes, 52U, &table);
	CHECK(error == 0);
	CHECK(table.start_method == 6U);

	/* An unknown start method is decoded as it is; the attachment refuses it. */
	make_table(bytes, 52U, 0U, 99U);
	error = tpm_acpi_table_decode(bytes, 52U, &table);
	CHECK(error == 0);
	CHECK(table.start_method == 99U);
}

/* A machine without a TPM says nothing and does nothing. */
static void
test_without_table(void)
{
	int error;

	reset(6U, 0U, 52U);
	fake.tables = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	CHECK(fake.log_lines == 0U);
	CHECK(fake.walks == 0U);
	CHECK(fake.maps == 0U);
	check_nothing_kept();

	reset(6U, 0U, 52U);
	fake.lookup_error = ENODEV;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	CHECK(fake.log_lines == 0U);
	check_nothing_kept();
}

/* Tables the driver does not attach. */
static void
test_refused_tables(void)
{
	int error;

	reset(6U, 0U, 51U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.log_lines == 1U);
	CHECK(fake.maps == 0U);
	check_nothing_kept();

	reset(99U, 0U, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EOPNOTSUPP);
	CHECK(strstr(fake.log, "start method 99 is not supported") != NULL);
	CHECK(fake.log_lines == 2U);
	CHECK(fake.maps == 0U);
	check_nothing_kept();
}

/* The usual chip of a FIFO table. */
static void
test_attach(void)
{
	int error;

	reset(6U, 0U, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(strstr(fake.log, "tpm: TPM2 table start=6 control=0x0 log=0x0+0\n") != NULL);
	CHECK(fake.log_lines == 1U);
	CHECK(fake.lookups == 1U);
	CHECK(fake.maps == 1U);
	CHECK(fake.map_address == FIFO_PAGE);
	CHECK(fake.map_size == 4096U);
	CHECK(fake.map_attributes == KERN_DEVICE_UNCACHED);
	CHECK(fake.probes == 1U);
	CHECK(fake.probe_interface == &tpm_tis_interface);
	CHECK(fake.probe_start_method == 6U);
	CHECK(fake.starts == 1U);
	CHECK(fake.start_deadline == FAKE_NOW + 200U);
	CHECK(fake.registers == 1U);
	CHECK(fake.register_ops == &tpm2_security_ops);
	CHECK(fake.register_state == SECURITY_STATE_READY);
	CHECK(fake.chip != NULL);
	CHECK(fake.chip->node == (struct drv_security *)&fake_node_record);
	CHECK(fake.chip->device == NULL);
	CHECK(fake.unmaps == 0U);
	CHECK(fake.frees == 0U);
	free(fake.chip);

	/* The log's address and size appear in the line. */
	reset(6U, 0U, 76U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(strstr(fake.log, "log=0x12345678abcd+65536\n") != NULL);
	free(fake.chip);

	/* Without a device the table is believed. */
	reset(6U, 0U, 52U);
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.map_address == FIFO_PAGE);
	free(fake.chip);

	/* A chip that did not answer is published as it is, with a line about it. */
	reset(6U, 0U, 52U);
	add_device();
	fake.start_state = SECURITY_STATE_STUCK;
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.register_state == SECURITY_STATE_STUCK);
	CHECK(fake.log_lines == 2U);
	free(fake.chip);
}

/* A chip with a command buffer: the page holds its control area, and it is probed as such. */
static void
test_attach_command_buffer(void)
{
	static const uint64_t misplaced[5] = { 0ULL, 0xfed40000ULL, 0xfed40041ULL, 0xfed400c0ULL, 0xfed40140ULL };
	struct drv_acpi_node *node;
	char expected[128];
	unsigned index;
	int error;

	reset(7U, 0xfed40040ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(strstr(fake.log, "tpm: TPM2 table start=7 control=0xfed40040 log=0x0+0\n") != NULL);
	CHECK(fake.log_lines == 1U);
	CHECK(fake.maps == 1U);
	CHECK(fake.map_address == FIFO_PAGE);
	CHECK(fake.map_size == 4096U);
	CHECK(fake.map_attributes == KERN_DEVICE_UNCACHED);
	CHECK(fake.probes == 1U);
	CHECK(fake.probe_interface == &tpm_crb_interface);
	CHECK(fake.probe_start_method == 7U);
	CHECK(fake.probe_page == FIFO_PAGE);
	CHECK(fake.probe_registers == fake_page);
	CHECK(fake.probe_control == fake_page + CONTROL_IN_PAGE);
	CHECK(fake.probe_device == NULL);
	CHECK(fake.queries == 0U);
	CHECK(fake.starts == 1U);
	CHECK(fake.registers == 1U);
	CHECK(fake.releases == 0U);
	CHECK(fake.unmaps == 0U);
	CHECK(fake.chip != NULL);
	if (fake.chip != NULL) {
		CHECK(fake.chip->start_method == 7U);
		CHECK(fake.chip->device == NULL);
	}
	free(fake.chip);

	/* A control area further on in the range has its own page. */
	reset(7U, 0xfed42040ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.map_address == 0xfed42000ULL);
	CHECK(fake.probe_page == 0xfed42000ULL);
	free(fake.chip);

	/* A control area that is not where a locality has it is not mapped. */
	for (index = 0U; index < 5U; index++) {
		reset(7U, misplaced[index], 52U);
		add_device();
		error = drv_tpm_acpi_attach();
		CHECK(error == EOPNOTSUPP);
		CHECK(strstr(fake.log, "is not where a chip with a command buffer has it") != NULL);
		CHECK(fake.log_lines == 2U);
		CHECK(fake.maps == 0U);
		check_nothing_kept();
	}

	/* The page lies outside the device's memory. */
	reset(7U, 0xfed45040ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(strstr(fake.log, "tpm: the registers at 0xfed45000 are outside the device's memory\n") != NULL);
	CHECK(fake.maps == 0U);
	check_nothing_kept();

	/* A _CRS that ends inside the page does not hold it. */
	reset(7U, 0xfed40040ULL, 52U);
	node = add_device();
	node->range_length[0] = 0x800U;
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);

	/* No chip answers: the page goes back. */
	reset(7U, 0xfed40040ULL, 52U);
	add_device();
	fake.probe_error = ENODEV;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	(void)snprintf(expected, sizeof(expected), "tpm: no chip with the command buffer interface at 0xfed40000 (error %d)\n", ENODEV);
	CHECK(strstr(fake.log, expected) != NULL);
	CHECK(fake.log_lines == 2U);
	CHECK(fake.starts == 0U);
	CHECK(fake.unmaps == 1U);
	check_nothing_kept();

	reset(7U, 0xfed40040ULL, 52U);
	add_device();
	fake.probe_error = EIO;
	error = drv_tpm_acpi_attach();
	CHECK(error == EIO);
	check_nothing_kept();

	/* A node that cannot be registered: the buffers go, then the page. */
	reset(7U, 0xfed40040ULL, 52U);
	add_device();
	fake.register_error = EEXIST;
	error = drv_tpm_acpi_attach();
	CHECK(error == EEXIST);
	CHECK(fake.releases == 1U);
	CHECK(fake.unmaps_at_release == 0U);
	CHECK(fake.unmaps == 1U);
	CHECK(fake.allocations == fake.frees);
}

/* Checks that every object the driver made or was given went back. */
static void
check_objects(void)
{
	CHECK(fake.objects_made == fake.objects_released);
}

/* A chip started through the firmware method: 8 keeps the registers' page, 2 the control area alone. */
static void
test_attach_firmware(void)
{
	struct drv_acpi_node *node;
	int error;

	reset(8U, 0xfed40040ULL, 52U);
	node = add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.queries == 1U);
	CHECK(fake.start_calls == 0U);
	CHECK(fake.dsm_device == node);
	CHECK(strstr(fake.log, "tpm: start method 8 has not been tried on a machine\n") != NULL);
	CHECK(fake.log_lines == 2U);
	CHECK(fake.maps == 1U);
	CHECK(fake.map_address == FIFO_PAGE);
	CHECK(fake.map_size == 4096U);
	CHECK(fake.map_attributes == KERN_DEVICE_UNCACHED);
	CHECK(fake.probe_interface == &tpm_crb_interface);
	CHECK(fake.probe_start_method == 8U);
	CHECK(fake.probe_page == FIFO_PAGE);
	CHECK(fake.probe_registers == fake_page);
	CHECK(fake.probe_control == fake_page + CONTROL_IN_PAGE);
	CHECK(fake.probe_device == node);
	CHECK(fake.chip != NULL && fake.chip->device == node);
	check_objects();
	free(fake.chip);

	reset(2U, 0xfed40040ULL, 52U);
	node = add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.queries == 1U);
	CHECK(strstr(fake.log, "tpm: start method 2 has not been tried on a machine\n") != NULL);
	CHECK(fake.log_lines == 2U);
	CHECK(fake.map_address == 0xfed40040ULL);
	CHECK(fake.map_size == 0x30U);
	CHECK(fake.map_attributes == KERN_DEVICE_UNCACHED);
	CHECK(fake.probe_interface == &tpm_crb_interface);
	CHECK(fake.probe_start_method == 2U);
	CHECK(fake.probe_page == 0U);
	CHECK(fake.probe_registers == NULL);
	CHECK(fake.probe_control == fake_page);
	CHECK(fake.probe_device == node);
	CHECK(fake.unmaps == 0U);
	check_objects();
	free(fake.chip);

	/* Any four-byte address will do for 2, and the area's end may be the range's. */
	reset(2U, 0xfed44fd0ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.map_address == 0xfed44fd0ULL);
	free(fake.chip);

	/* Past the device's memory by four bytes. */
	reset(2U, 0xfed44fd4ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(strstr(fake.log, "outside the device's memory") != NULL);
	CHECK(fake.maps == 0U);
	CHECK(fake.queries == 0U);
	check_nothing_kept();
}

/* A table of 2 whose address cannot be a control area. */
static void
test_misplaced_alone(void)
{
	static const uint64_t misplaced[3] = { 0ULL, 0xfed40042ULL, 0xfed40041ULL };
	unsigned index;
	int error;

	for (index = 0U; index < 3U; index++) {
		reset(2U, misplaced[index], 52U);
		add_device();
		error = drv_tpm_acpi_attach();
		CHECK(error == EOPNOTSUPP);
		CHECK(strstr(fake.log, "is not where a chip with a command buffer has it") != NULL);
		CHECK(fake.log_lines == 2U);
		CHECK(fake.maps == 0U);
		check_nothing_kept();
	}
}

/* Without the firmware method there is nothing to start the chip with. */
static void
test_method_missing(void)
{
	static const uint32_t methods[2] = { 2U, 8U };
	struct fake_answer answers[6];
	char expected[96];
	unsigned method;
	unsigned index;
	int error;

	/* No buffer with the bit of function 1. */
	memset(answers, 0, sizeof(answers));
	answers[0].type = DRV_ACPI_TYPE_BUFFER;
	answers[0].bytes[0] = 0x01U;
	answers[0].length = 1U;
	answers[1].type = DRV_ACPI_TYPE_BUFFER;
	answers[1].bytes[0] = 0x03U;
	answers[1].length = 0U;
	answers[2].type = DRV_ACPI_TYPE_INTEGER;
	answers[2].integer = 3U;
	answers[3].error = ENOENT;
	answers[4].none = 1;
	answers[5].type = DRV_ACPI_TYPE_PACKAGE;

	for (method = 0U; method < 2U; method++) {
		(void)snprintf(expected, sizeof(expected), "tpm: start method %u needs a firmware method that is not there\n", methods[method]);

		/* No device that could have the method. */
		reset(methods[method], 0xfed40040ULL, 52U);
		error = drv_tpm_acpi_attach();
		CHECK(error == EOPNOTSUPP);
		CHECK(strstr(fake.log, expected) != NULL);
		CHECK(fake.log_lines == 2U);
		CHECK(fake.queries == 0U);
		CHECK(fake.maps == 0U);
		check_nothing_kept();

		for (index = 0U; index < 6U; index++) {
			reset(methods[method], 0xfed40040ULL, 52U);
			add_device();
			fake.query = answers[index];
			error = drv_tpm_acpi_attach();
			CHECK(error == EOPNOTSUPP);
			CHECK(strstr(fake.log, expected) != NULL);
			CHECK(fake.log_lines == 2U);
			CHECK(fake.maps == 0U);
			check_objects();
			check_nothing_kept();
		}

		/* The bit of function 1 alone is enough, and so is it with the query's. */
		reset(methods[method], 0xfed40040ULL, 52U);
		add_device();
		fake.query.bytes[0] = 0x02U;
		error = drv_tpm_acpi_attach();
		CHECK(error == 0);
		check_objects();
		free(fake.chip);

		/* The arguments cannot be made. */
		reset(methods[method], 0xfed40040ULL, 52U);
		add_device();
		fake.no_memory = 1;
		error = drv_tpm_acpi_attach();
		CHECK(error == EOPNOTSUPP);
		CHECK(fake.maps == 0U);
		check_nothing_kept();
	}
}

/* A chip with the firmware method that does not answer, or whose node cannot be registered. */
static void
test_firmware_failures(void)
{
	int error;

	reset(8U, 0xfed40040ULL, 52U);
	add_device();
	fake.probe_error = EIO;
	error = drv_tpm_acpi_attach();
	CHECK(error == EIO);
	CHECK(strstr(fake.log, "has not been tried") == NULL);
	CHECK(fake.unmaps == 1U);
	check_objects();
	check_nothing_kept();

	reset(2U, 0xfed40040ULL, 52U);
	add_device();
	fake.register_error = EEXIST;
	error = drv_tpm_acpi_attach();
	CHECK(error == EEXIST);
	CHECK(fake.releases == 1U);
	CHECK(fake.unmaps_at_release == 0U);
	CHECK(fake.unmaps == 1U);
	CHECK(fake.allocations == fake.frees);
	CHECK(strstr(fake.log, "has not been tried") == NULL);
	check_objects();
}

/* tpm_acpi_start(): function 1, and only an integer 0 is a success. */
static void
test_start(void)
{
	static const uint64_t refused[3] = { 1ULL, 2ULL, 0x100000000ULL };
	struct drv_acpi_node device;
	struct tpm_chip chip;
	unsigned index;
	int error;

	memset(&device, 0, sizeof(device));
	memset(&chip, 0, sizeof(chip));
	chip.device = &device;
	chip.start_method = TPM_START_ACPI;

	reset(2U, 0U, 52U);
	error = tpm_acpi_start(&chip);
	CHECK(error == 0);
	CHECK(fake.start_calls == 1U);
	CHECK(fake.queries == 0U);
	CHECK(fake.dsm_device == &device);
	check_objects();

	for (index = 0U; index < 3U; index++) {
		reset(2U, 0U, 52U);
		fake.start_answer.integer = refused[index];
		error = tpm_acpi_start(&chip);
		CHECK(error == EIO);
		check_objects();
	}

	reset(2U, 0U, 52U);
	fake.start_answer.type = DRV_ACPI_TYPE_BUFFER;
	fake.start_answer.length = 1U;
	error = tpm_acpi_start(&chip);
	CHECK(error == EIO);
	check_objects();

	reset(2U, 0U, 52U);
	fake.start_answer.error = ENOENT;
	error = tpm_acpi_start(&chip);
	CHECK(error == EIO);
	check_objects();

	reset(2U, 0U, 52U);
	fake.start_answer.none = 1;
	error = tpm_acpi_start(&chip);
	CHECK(error == EIO);
	check_objects();

	reset(2U, 0U, 52U);
	fake.no_memory = 1;
	error = tpm_acpi_start(&chip);
	CHECK(error == EIO);
	CHECK(fake.start_calls == 0U);
}

/* Which device says whether the chip is there. */
static void
test_devices(void)
{
	struct drv_acpi_node *node;
	int error;

	/* Switched off in the firmware. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->has_sta = 1;
	node->sta = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	CHECK(fake.maps == 0U);
	check_nothing_kept();

	/* A _STA with the present bit. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->has_sta = 1;
	node->sta = 0x0fU;
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	free(fake.chip);

	/* Named by _CID while _HID is the maker's own. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->hid = &st_string;
	node->cid = &msft_string;
	node->has_sta = 1;
	node->sta = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	CHECK(fake.maps == 0U);

	/* A _CID package. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->hid = &st_string;
	node->cid = &msft_package;
	node->has_sta = 1;
	node->sta = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);

	/* An integer identifier, and a device of another kind, are not the TPM. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->hid = &eisa_integer;
	node->cid = &other_string;
	node->has_sta = 1;
	node->sta = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	free(fake.chip);

	/* An absent one first and a present one after it. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->has_sta = 1;
	node->sta = 0U;
	node->range_base[0] = 0x80000000ULL;
	node = add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.map_address == FIFO_PAGE);
	free(fake.chip);
}

/* The register page lies within the device's memory. */
static void
test_resources(void)
{
	struct drv_acpi_node *node;
	int error;

	/* Another address within the range: the registers are there. */
	reset(6U, 0xfed41000ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.map_address == 0xfed41000ULL);
	free(fake.chip);

	/* The last page of the range. */
	reset(6U, 0xfed44000ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	free(fake.chip);

	/* Past the range. */
	reset(6U, 0xfed45000ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);
	CHECK(strstr(fake.log, "outside") != NULL);
	check_nothing_kept();

	/* Below the range. */
	reset(6U, 0xfed3f000ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);

	/* Near the end of the address space: the sum does not wrap into the range. */
	reset(6U, 0xfffffffffffff000ULL, 52U);
	add_device();
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);

	/* A range shorter than a page. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->range_length[0] = 0x800U;
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);

	/* The memory range is the second resource; an I/O range does not count. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->range_kind[0] = DRV_ACPI_RESOURCE_IO;
	node->range_base[0] = FIFO_PAGE;
	node->range_kind[1] = DRV_ACPI_RESOURCE_MEMORY;
	node->range_base[1] = FIFO_PAGE;
	node->range_length[1] = 0x1000U;
	node->ranges = 2U;
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	free(fake.chip);

	/* A device without _CRS. */
	reset(6U, 0U, 52U);
	node = add_device();
	node->ranges = 0U;
	error = drv_tpm_acpi_attach();
	CHECK(error == EINVAL);
	CHECK(fake.maps == 0U);
}

/* The steps that fail give everything back. */
static void
test_failures_after_the_table(void)
{
	int error;

	reset(6U, 0U, 52U);
	add_device();
	fake.map_error = ENOMEM;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENOMEM);
	CHECK(fake.starts == 0U);
	check_nothing_kept();

	reset(6U, 0U, 52U);
	add_device();
	fake.probe_error = ENODEV;
	error = drv_tpm_acpi_attach();
	CHECK(error == ENODEV);
	CHECK(fake.starts == 0U);
	CHECK(fake.log_lines == 2U);
	check_nothing_kept();

	reset(6U, 0U, 52U);
	add_device();
	fake.probe_error = EOPNOTSUPP;
	error = drv_tpm_acpi_attach();
	CHECK(error == EOPNOTSUPP);
	CHECK(fake.starts == 0U);
	check_nothing_kept();

	reset(6U, 0U, 52U);
	add_device();
	fake.register_error = EEXIST;
	error = drv_tpm_acpi_attach();
	CHECK(error == EEXIST);
	CHECK(fake.registers == 1U);
	CHECK(fake.unmaps == 1U);
	CHECK(fake.allocations == fake.frees);
}

/* The firmware lists two TPM2 tables: the lookup gives the first, and only that one counts. */
static void
test_second_table(void)
{
	int error;

	reset(6U, 0U, 52U);
	add_device();
	make_table(table_second, 52U, 0U, 7U);
	fake.table[1] = table_second;
	fake.table_size[1] = 52U;
	fake.tables = 2U;
	error = drv_tpm_acpi_attach();
	CHECK(error == 0);
	CHECK(fake.lookups == 1U);
	CHECK(strstr(fake.log, "start=6") != NULL);
	CHECK(strstr(fake.log, "start=7") == NULL);
	free(fake.chip);
}

int
main(void)
{
	test_decode();
	test_without_table();
	test_refused_tables();
	test_attach();
	test_attach_command_buffer();
	test_attach_firmware();
	test_misplaced_alone();
	test_method_missing();
	test_firmware_failures();
	test_start();
	test_devices();
	test_resources();
	test_failures_after_the_table();
	test_second_table();

	if (test_failures != 0U) {
		printf("%u of %u checks failed\nFAIL\n", test_failures, test_checks);
		return 1;
	}

	printf("%u checks\nPASS\n", test_checks);
	return 0;
}
