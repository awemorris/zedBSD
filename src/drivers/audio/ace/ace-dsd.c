/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The _DSD property reader of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include "ace-dsd.h"

/* The number of bytes of a UUID buffer. */
#define DSD_UUID_BYTES 16U

/* What a UUID buffer of a _DSD package announces about the table after it. */
enum dsd_table_kind {
	DSD_TABLE_UNKNOWN = 0,
	DSD_TABLE_PROPERTIES = 1,
	DSD_TABLE_CHILDREN = 2
};

/*
 * The UUID of the Device Properties table, in the byte order of the buffer a
 * _DSD package holds.
 *
 * Its table is a package of {name, value} packages.  The bytes are the ones
 * the platform firmware's own _DSD objects carry.
 */
static const uint8_t dsd_properties_uuid[DSD_UUID_BYTES] = {
	0x14, 0xD8, 0xFF, 0xDA, 0xBA, 0x6E, 0x8C, 0x4D,
	0x8A, 0x91, 0xBC, 0x9B, 0xBF, 0x4A, 0xA3, 0x01
};

/*
 * The UUID of the Hierarchical Data Extension table, in the byte order of the
 * buffer a _DSD package holds.
 *
 * Its table is a package of {name, child object name} packages.
 */
static const uint8_t dsd_children_uuid[DSD_UUID_BYTES] = {
	0xE6, 0xE3, 0xB8, 0xDB, 0x86, 0x58, 0xA6, 0x4B,
	0x87, 0x95, 0x13, 0x19, 0xF5, 0x2A, 0x96, 0x6B
};

static enum dsd_table_kind dsd_kind_of(const uint8_t *uuid);
static int dsd_table_check(const struct drv_acpi_object *table);
static const struct drv_acpi_object *dsd_lookup(const struct drv_acpi_object *table, const char *name);

/*
 * Parses a _DSD package into the two property tables.
 *
 * The package is a list of pairs: a UUID buffer followed by the table that
 * UUID names.  The Device Properties table and the Hierarchical Data
 * Extension table are kept (the first of each); a table of any other UUID,
 * and a repeated table, is skipped and counted.
 */
int
ace_dsd_parse(
	const struct drv_acpi_object *dsd,
	struct ace_dsd *out)
{
	const struct drv_acpi_object *uuid;
	const struct drv_acpi_object *table;
	const uint8_t *bytes;
	enum dsd_table_kind kind;
	size_t length;
	unsigned count;
	unsigned index;
	int error;

	/* Refuses a missing destination. */
	if (out == NULL)
		return EINVAL;

	/* Starts from an empty result, so that a failure leaves nothing behind. */
	kern_memset(out, 0, sizeof(*out));

	/* Refuses an object that is not a package. */
	if (dsd == NULL)
		return EINVAL;
	if (drv_acpi_object_type(dsd) != DRV_ACPI_TYPE_PACKAGE)
		return EINVAL;

	/* The package is a list of UUID and table pairs, so it has an even length. */
	count = drv_acpi_object_package_count(dsd);
	if ((count % 2U) != 0)
		return EINVAL;

	/* Sorts every pair into the property table, the child table or the ignored tables. */
	for (index = 0;
	     index < count;
	     index += 2U) {
		/* Takes the UUID and the table it announces. */
		uuid = drv_acpi_object_package_element(dsd, index);
		table = drv_acpi_object_package_element(dsd, index + 1U);
		if (uuid == NULL || table == NULL) {
			kern_memset(out, 0, sizeof(*out));
			return EINVAL;
		}

		/* A UUID is a buffer of exactly sixteen bytes. */
		length = 0;
		bytes = NULL;
		if (drv_acpi_object_type(uuid) == DRV_ACPI_TYPE_BUFFER)
			bytes = drv_acpi_object_buffer(uuid, &length);
		if (bytes == NULL || length != DSD_UUID_BYTES) {
			kern_memset(out, 0, sizeof(*out));
			return EINVAL;
		}

		/* A table of a UUID this driver does not read is skipped without looking inside. */
		kind = dsd_kind_of(bytes);
		if (kind == DSD_TABLE_UNKNOWN) {
			out->ignored++;
			continue;
		}

		/* A table of a known UUID must be a package of well-formed entries. */
		if (drv_acpi_object_type(table) != DRV_ACPI_TYPE_PACKAGE) {
			kern_memset(out, 0, sizeof(*out));
			return EINVAL;
		}
		error = dsd_table_check(table);
		if (error != 0) {
			kern_memset(out, 0, sizeof(*out));
			return EINVAL;
		}

		/* Keeps the first table of each kind; a repeated one is counted and skipped. */
		if (kind == DSD_TABLE_PROPERTIES && out->properties == NULL)
			out->properties = table;
		else if (kind == DSD_TABLE_CHILDREN && out->children == NULL)
			out->children = table;
		else
			out->ignored++;
	}

	/* Succeeded: out refers to the tables inside the package. */
	return 0;
}

/*
 * Looks up an integer property by name.
 *
 * When several properties carry the name, the first one is the answer.
 */
int
ace_dsd_integer(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *value)
{
	const struct drv_acpi_object *property;

	/* Refuses missing arguments. */
	if (dsd == NULL || name == NULL || value == NULL)
		return EINVAL;

	/* Finds the property by its name. */
	property = dsd_lookup(dsd->properties, name);
	if (property == NULL)
		return ENOENT;

	/* Refuses a property that is not a single integer. */
	if (drv_acpi_object_type(property) != DRV_ACPI_TYPE_INTEGER)
		return EINVAL;

	/* Hands over the integer. */
	*value = drv_acpi_object_integer(property);

	/* Succeeded: the property is an integer. */
	return 0;
}

/*
 * Looks up a property that is an array of integers.
 *
 * Every element is checked before anything is stored, so a failure leaves the
 * destination untouched.
 */
int
ace_dsd_integer_array(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *values,
	unsigned max,
	unsigned *count)
{
	const struct drv_acpi_object *property;
	const struct drv_acpi_object *element;
	unsigned length;
	unsigned index;

	/* Refuses missing arguments. */
	if (dsd == NULL || name == NULL || count == NULL)
		return EINVAL;
	if (values == NULL && max != 0)
		return EINVAL;

	/* Finds the property by its name. */
	property = dsd_lookup(dsd->properties, name);
	if (property == NULL)
		return ENOENT;

	/* Refuses a property that is not a package. */
	if (drv_acpi_object_type(property) != DRV_ACPI_TYPE_PACKAGE)
		return EINVAL;

	/* Checks that every element is an integer before any is stored. */
	length = drv_acpi_object_package_count(property);
	for (index = 0;
	     index < length;
	     index++) {
		element = drv_acpi_object_package_element(property, index);
		if (element == NULL)
			return EINVAL;
		if (drv_acpi_object_type(element) != DRV_ACPI_TYPE_INTEGER)
			return EINVAL;
	}

	/* Stores the elements that fit. */
	for (index = 0;
	     index < length && index < max;
	     index++) {
		element = drv_acpi_object_package_element(property, index);
		values[index] = drv_acpi_object_integer(element);
	}

	/* Reports the length of the property, which may exceed what was stored. */
	*count = length;

	/* Succeeded: the array is stored. */
	return 0;
}

/*
 * Looks up the name of a child property package.
 *
 * Only the Hierarchical Data Extension table is searched.
 */
int
ace_dsd_child_name(
	const struct ace_dsd *dsd,
	const char *name,
	const char **child)
{
	const struct drv_acpi_object *property;
	const char *text;
	size_t length;
	size_t measured;

	/* Refuses missing arguments. */
	if (dsd == NULL || name == NULL || child == NULL)
		return EINVAL;

	/* Finds the entry by its name. */
	property = dsd_lookup(dsd->children, name);
	if (property == NULL)
		return ENOENT;

	/* The child's name must be a string. */
	length = 0;
	text = drv_acpi_object_string(property, &length);
	if (text == NULL)
		return EINVAL;

	/* A string with a NUL inside is not a name an object can have. */
	measured = kern_strnlen(text, length);
	if (measured != length)
		return EINVAL;

	/* Hands over the name, which stays inside the package. */
	*child = text;

	/* Succeeded: the child's name is known. */
	return 0;
}

/*
 * Tells which table a UUID of sixteen bytes announces.
 */
static enum dsd_table_kind
dsd_kind_of(
	const uint8_t *uuid)
{
	int different;

	/* Compares with the UUID of the Device Properties table. */
	different = kern_memcmp(uuid, dsd_properties_uuid, DSD_UUID_BYTES);
	if (different == 0)
		return DSD_TABLE_PROPERTIES;

	/* Compares with the UUID of the Hierarchical Data Extension table. */
	different = kern_memcmp(uuid, dsd_children_uuid, DSD_UUID_BYTES);
	if (different == 0)
		return DSD_TABLE_CHILDREN;

	/* Reports a UUID this driver does not read. */
	return DSD_TABLE_UNKNOWN;
}

/*
 * Checks that every entry of a table is a package of a string and a value.
 */
static int
dsd_table_check(
	const struct drv_acpi_object *table)
{
	const struct drv_acpi_object *entry;
	const struct drv_acpi_object *key;
	const struct drv_acpi_object *value;
	unsigned count;
	unsigned index;

	/* Checks the entries one by one; none is trusted before its type and length are known. */
	count = drv_acpi_object_package_count(table);
	for (index = 0;
	     index < count;
	     index++) {
		entry = drv_acpi_object_package_element(table, index);
		if (entry == NULL)
			return EINVAL;
		if (drv_acpi_object_type(entry) != DRV_ACPI_TYPE_PACKAGE)
			return EINVAL;
		if (drv_acpi_object_package_count(entry) != 2U)
			return EINVAL;

		/* The first element is the name and must be a string. */
		key = drv_acpi_object_package_element(entry, 0);
		if (key == NULL)
			return EINVAL;
		if (drv_acpi_object_type(key) != DRV_ACPI_TYPE_STRING)
			return EINVAL;

		/* The second element is the value and must exist. */
		value = drv_acpi_object_package_element(entry, 1);
		if (value == NULL)
			return EINVAL;
	}

	/* Succeeded: every entry has the shape of a property. */
	return 0;
}

/*
 * Finds the value of the first entry of a table that has the name.
 *
 * Returns NULL when the table is missing or no entry has the name.
 */
static const struct drv_acpi_object *
dsd_lookup(
	const struct drv_acpi_object *table,
	const char *name)
{
	const struct drv_acpi_object *entry;
	const struct drv_acpi_object *key;
	const char *text;
	size_t name_length;
	size_t length;
	unsigned count;
	unsigned index;
	int different;

	/* A package without this table has no properties. */
	if (table == NULL)
		return NULL;

	/* Measures the name that is looked for. */
	name_length = kern_strlen(name);

	/* Compares the name of every entry, by its own length, with the one looked for. */
	count = drv_acpi_object_package_count(table);
	for (index = 0;
	     index < count;
	     index++) {
		entry = drv_acpi_object_package_element(table, index);
		if (entry == NULL)
			continue;
		key = drv_acpi_object_package_element(entry, 0);
		length = 0;
		text = drv_acpi_object_string(key, &length);
		if (text == NULL)
			continue;
		if (length != name_length)
			continue;
		different = kern_memcmp(text, name, length);
		if (different != 0)
			continue;

		/* The first entry of the name wins. */
		return drv_acpi_object_package_element(entry, 1);
	}

	/* No entry carries the name. */
	return NULL;
}
