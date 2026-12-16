/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A reader of the two property tables an ACPI _DSD object carries.
 *
 * The module is private to the driver and uses only the public ACPI object
 * accessors; it never evaluates anything.
 */

#ifndef ACE_DSD_H
#define ACE_DSD_H

#include <stddef.h>
#include <stdint.h>

struct drv_acpi_object;

/*
 * The decoded _DSD package: the device properties and the names of the
 * children that carry further property packages.
 *
 * One instance stands for one parsed package.  It borrows the package it was
 * parsed from, so it is valid only while that object is, and the caller owns
 * both.
 */
struct ace_dsd {
	/* fields: begin */
	unsigned reserved;
	const struct drv_acpi_object *properties;
	const struct drv_acpi_object *children;
	unsigned ignored;
	/* fields: end */
};

/*
 * Parses a _DSD package into the two property tables.
 *
 * Input: dsd is the object returned by evaluating _DSD and is not NULL; out
 * is not NULL.
 * Output: on success out refers to the properties; it is valid until dsd is
 * released.  Packages of unknown UUIDs are ignored and counted.
 * Precondition: dsd is a package.
 * Errors: EINVAL when the object is not a package, an entry has the wrong
 * shape (an odd number of elements, a name that is not a string) or a UUID
 * buffer has the wrong length.
 * Spec: UEFI Forum Device Properties UUID for _DSD and Hierarchical Data
 * Extension UUID for _DSD.
 * Untrusted input: all content is firmware controlled; element counts and
 * types are checked before any element is read.
 * Locks: none required.
 */
int
ace_dsd_parse(
	const struct drv_acpi_object *dsd,
	struct ace_dsd *out);

/*
 * Looks up an integer property by name.
 *
 * Input: dsd is parsed by ace_dsd_parse; name is a NUL-terminated string;
 * value is not NULL.
 * Output: on success *value holds the property; on error it is untouched.
 * Precondition: none.
 * Errors: ENOENT when no property has the name, EINVAL when the property is
 * not an integer.
 * Spec: as for ace_dsd_parse.
 * Untrusted input: the name is compared with a bounded length.
 * Locks: none required.
 */
int
ace_dsd_integer(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *value);

/*
 * Looks up a property that is an array of integers.
 *
 * Input: dsd and name as in ace_dsd_integer; values is an array of max
 * entries; count is not NULL.
 * Output: on success the first min(max, length) elements are stored and
 * *count is the length of the property, which may exceed max.
 * Precondition: none.
 * Errors: ENOENT when no property has the name, EINVAL when the property is
 * not an array of integers.
 * Spec: as for ace_dsd_parse.
 * Untrusted input: at most max values are written.
 * Locks: none required.
 */
int
ace_dsd_integer_array(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *values,
	unsigned max,
	unsigned *count);

/*
 * Looks up the name of a child property package.
 *
 * Input: dsd and name as in ace_dsd_integer, where name is the name of a
 * property whose value is the child's name; child is not NULL.
 * Output: on success *child points to the child's name inside the package.
 * The pointer is valid as long as the package.
 * Precondition: none.
 * Errors: ENOENT when no such property exists, EINVAL when its value is not
 * a string.
 * Spec: as for ace_dsd_parse.
 * Untrusted input: the string is not copied; it is only returned.
 * Locks: none required.
 */
int
ace_dsd_child_name(
	const struct ace_dsd *dsd,
	const char *name,
	const char **child);

#endif
