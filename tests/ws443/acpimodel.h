/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake ACPI namespace for the host tests.
 *
 * The tree holds nodes and, on a node, named values (for example _ADR or
 * _DSD).  The kernel's drv_acpi_* calls the driver uses are implemented on it.
 * Evaluating from inside a walk callback is a test failure, because the real
 * walk holds the namespace.
 */

#ifndef ACE_TEST_ACPIMODEL_H
#define ACE_TEST_ACPIMODEL_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/acpi/acpi.h>

/*
 * Empties the namespace and creates the root.
 */
void
acpimodel_reset(void);

/*
 * Adds a child node named by a four-character segment, of the given type.
 */
struct drv_acpi_node *
acpimodel_add_node(
	struct drv_acpi_node *parent,
	const char *segment,
	enum drv_acpi_type type);

/*
 * Sets the value an evaluation of the named object under the node returns.
 * The model keeps its own copy and releases the caller's object.
 */
int
acpimodel_set_value(
	struct drv_acpi_node *node,
	const char *segment,
	struct drv_acpi_object *value);

/*
 * Adds a table the table lookup returns.  The bytes are borrowed.
 */
void
acpimodel_add_table(
	const char *signature,
	const uint8_t *data,
	size_t length);

/*
 * The number of objects made and not released: a test ends with 0.
 */
unsigned
acpimodel_objects_live(void);

#endif
