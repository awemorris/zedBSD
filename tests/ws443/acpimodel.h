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
 * Replaces the value of an object that was set before.  The model keeps the
 * new object and releases the old one.  Returns ENOENT when the node has no
 * such object.
 */
int
acpimodel_replace_value(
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

/*
 * Builds an object from the text form the platform firmware's own listings
 * use: "Integer 0x10", "String \"text\"", "Buffer [2] 01 02", and "Package
 * [2] { element, element }" with the elements in the same form.  Returns
 * NULL, after recording a failure, when the text is malformed.
 */
struct drv_acpi_object *
acpimodel_parse_object(
	const char *text);

/*
 * Adds a node by its absolute path, creating the nodes on the way (as
 * devices) that do not exist yet.  An existing node of the path is returned
 * as it is.
 */
struct drv_acpi_node *
acpimodel_add_path(
	const char *path,
	enum drv_acpi_type type);

/*
 * Removes a node, and with it everything below it, from the namespace, as a
 * table unload would.  A lookup of its path then reports ENOENT.
 */
void
acpimodel_remove_node(
	struct drv_acpi_node *node);

/*
 * Fills the namespace with the objects of an X9 machine's audio controller
 * (see acpimodel-x9.h): the controller device with its address and
 * properties, the SoundWire manager under it with four links, the
 * peripheral on link 0 and its functions.  The namespace is reset first.
 */
void
acpimodel_load_x9(void);

/*
 * The machines the namespace can be loaded as.
 *
 * X9 is the machine of acpimodel_load_x9.  The others are built from it:
 * l0_amps_l23 adds a SoundWire amplifier of the manufacturer on each of links
 * 2 and 3 (which the platform no longer disables), the first with a function
 * that has two vendor properties; unknown_only gives link 0 a peripheral of
 * another manufacturer instead of the codec; second_unknown adds a peripheral
 * of another manufacturer, with a function of three vendor properties, after
 * the codec on link 0; pool_full gives the codec's functions more vendor
 * properties than a link's pool keeps; l23_unreadable is l0_amps_l23 with the
 * vendor properties of link 2's function not a package.
 */
enum acpimodel_fixture {
	ACPIMODEL_FIXTURE_X9,
	ACPIMODEL_FIXTURE_L0_AMPS_L23,
	ACPIMODEL_FIXTURE_UNKNOWN_ONLY,
	ACPIMODEL_FIXTURE_SECOND_UNKNOWN,
	ACPIMODEL_FIXTURE_POOL_FULL,
	ACPIMODEL_FIXTURE_L23_UNREADABLE
};

/*
 * Fills the namespace with one of the machines above.  The namespace is
 * reset first.
 */
void
acpimodel_load_fixture(
	enum acpimodel_fixture fixture);

/*
 * Runs the function once, with the argument, when the next walk has ended.
 * A test uses it to change the namespace between a walk and the lookups
 * that follow it.
 */
void
acpimodel_after_walk(
	void (*hook)(void *argument),
	void *argument);

/*
 * The number of namespace walks made since the model was reset.
 */
unsigned
acpimodel_walks(void);

#endif
