/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake ACPI namespace.  See acpimodel.h.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "acpimodel.h"
#include "fake-kern.h"

#define NODES_MAX	128U
#define VALUES_MAX	256U
#define TABLES_MAX	16U

struct drv_acpi_object {
	enum drv_acpi_type type;
	uint64_t integer;
	char *text;
	uint8_t *bytes;
	size_t length;
	struct drv_acpi_object **elements;
	unsigned count;
	struct drv_acpi_node *reference;
	unsigned references;
};

struct drv_acpi_node {
	char segment[8];
	enum drv_acpi_type type;
	struct drv_acpi_node *parent;
	struct drv_acpi_node *children[16];
	unsigned child_count;
};

struct model_value {
	struct drv_acpi_node *node;
	char segment[8];
	struct drv_acpi_object *object;
};

struct model_table {
	char signature[8];
	const uint8_t *data;
	size_t length;
};

static struct drv_acpi_node nodes[NODES_MAX];
static unsigned node_count;
static struct model_value values[VALUES_MAX];
static unsigned value_count;
static struct model_table tables[TABLES_MAX];
static unsigned table_count;
static unsigned objects_live;
static int in_walk;

static struct drv_acpi_object *
object_make(
	enum drv_acpi_type type)
{
	struct drv_acpi_object *object;

	object = calloc(1, sizeof(*object));
	if (object == NULL)
		return NULL;
	object->type = type;
	object->references = 1;
	objects_live++;
	return object;
}

unsigned
acpimodel_objects_live(void)
{
	return objects_live;
}

void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	unsigned index;

	if (object == NULL)
		return;
	if (object->references == 0) {
		fake_fail(__FILE__, __LINE__, "ACPI object released twice");
		return;
	}
	if (--object->references != 0)
		return;
	for (index = 0; index < object->count; index++)
		drv_acpi_object_release(object->elements[index]);
	free(object->elements);
	free(object->text);
	free(object->bytes);
	free(object);
	objects_live--;
}

struct drv_acpi_object *
drv_acpi_object_integer_new(
	uint64_t value)
{
	struct drv_acpi_object *object;

	object = object_make(DRV_ACPI_TYPE_INTEGER);
	if (object != NULL)
		object->integer = value;
	return object;
}

struct drv_acpi_object *
drv_acpi_object_string_new(
	const char *text)
{
	struct drv_acpi_object *object;

	object = object_make(DRV_ACPI_TYPE_STRING);
	if (object != NULL) {
		object->length = strlen(text);
		object->text = malloc(object->length + 1U);
		if (object->text == NULL) {
			drv_acpi_object_release(object);
			return NULL;
		}
		memcpy(object->text, text, object->length + 1U);
	}
	return object;
}

struct drv_acpi_object *
drv_acpi_object_buffer_new(
	const void *bytes,
	size_t length)
{
	struct drv_acpi_object *object;

	object = object_make(DRV_ACPI_TYPE_BUFFER);
	if (object != NULL) {
		object->length = length;
		object->bytes = malloc(length == 0 ? 1U : length);
		if (object->bytes == NULL) {
			drv_acpi_object_release(object);
			return NULL;
		}
		if (length != 0)
			memcpy(object->bytes, bytes, length);
	}
	return object;
}

struct drv_acpi_object *
drv_acpi_object_package_new(
	uint32_t count)
{
	struct drv_acpi_object *object;

	object = object_make(DRV_ACPI_TYPE_PACKAGE);
	if (object != NULL) {
		object->elements = calloc(count == 0 ? 1U : count,
					  sizeof(*object->elements));
		if (object->elements == NULL) {
			drv_acpi_object_release(object);
			return NULL;
		}
		object->count = count;
	}
	return object;
}

int
drv_acpi_object_package_set(
	struct drv_acpi_object *package,
	unsigned index,
	struct drv_acpi_object *element)
{
	if (package == NULL || package->type != DRV_ACPI_TYPE_PACKAGE ||
	    index >= package->count)
		return EINVAL;
	drv_acpi_object_release(package->elements[index]);
	package->elements[index] = element;
	return 0;
}

enum drv_acpi_type
drv_acpi_object_type(
	const struct drv_acpi_object *object)
{
	return object == NULL ? DRV_ACPI_TYPE_UNINITIALIZED : object->type;
}

uint64_t
drv_acpi_object_integer(
	const struct drv_acpi_object *object)
{
	return object != NULL ? object->integer : 0;
}

const char *
drv_acpi_object_string(
	const struct drv_acpi_object *object,
	size_t *length)
{
	if (object == NULL || object->type != DRV_ACPI_TYPE_STRING)
		return NULL;
	if (length != NULL)
		*length = object->length;
	return object->text;
}

const uint8_t *
drv_acpi_object_buffer(
	const struct drv_acpi_object *object,
	size_t *length)
{
	if (object == NULL || object->type != DRV_ACPI_TYPE_BUFFER)
		return NULL;
	if (length != NULL)
		*length = object->length;
	return object->bytes;
}

unsigned
drv_acpi_object_package_count(
	const struct drv_acpi_object *object)
{
	return object != NULL && object->type == DRV_ACPI_TYPE_PACKAGE ?
	    object->count : 0;
}

struct drv_acpi_object *
drv_acpi_object_package_element(
	const struct drv_acpi_object *object,
	unsigned index)
{
	if (object == NULL || object->type != DRV_ACPI_TYPE_PACKAGE ||
	    index >= object->count)
		return NULL;
	return object->elements[index];
}

struct drv_acpi_node *
drv_acpi_object_reference_node(
	const struct drv_acpi_object *object)
{
	return object != NULL ? object->reference : NULL;
}

/*
 * Copies an object so the caller owns the result.
 */
static struct drv_acpi_object *
object_copy(
	const struct drv_acpi_object *source)
{
	struct drv_acpi_object *copy;
	unsigned index;

	switch (source->type) {
	case DRV_ACPI_TYPE_INTEGER:
		return drv_acpi_object_integer_new(source->integer);
	case DRV_ACPI_TYPE_STRING:
		return drv_acpi_object_string_new(source->text);
	case DRV_ACPI_TYPE_BUFFER:
		return drv_acpi_object_buffer_new(source->bytes,
						  source->length);
	case DRV_ACPI_TYPE_PACKAGE:
		copy = drv_acpi_object_package_new(source->count);
		if (copy == NULL)
			return NULL;
		for (index = 0; index < source->count; index++) {
			if (source->elements[index] == NULL)
				continue;
			copy->elements[index] =
			    object_copy(source->elements[index]);
		}
		return copy;
	default:
		copy = object_make(source->type);
		if (copy != NULL)
			copy->reference = source->reference;
		return copy;
	}
}

void
acpimodel_reset(void)
{
	unsigned index;

	for (index = 0; index < value_count; index++)
		drv_acpi_object_release(values[index].object);
	memset(nodes, 0, sizeof(nodes));
	memset(values, 0, sizeof(values));
	memset(tables, 0, sizeof(tables));
	node_count = 0;
	value_count = 0;
	table_count = 0;
	in_walk = 0;
	nodes[node_count].type = DRV_ACPI_TYPE_SCOPE;
	nodes[node_count].segment[0] = '\\';
	node_count++;
}

struct drv_acpi_node *
drv_acpi_root(void)
{
	return &nodes[0];
}

struct drv_acpi_node *
acpimodel_add_node(
	struct drv_acpi_node *parent,
	const char *segment,
	enum drv_acpi_type type)
{
	struct drv_acpi_node *node;

	if (node_count == NODES_MAX || parent == NULL ||
	    parent->child_count == 16U || strlen(segment) > 4U) {
		fake_fail(__FILE__, __LINE__, "cannot add node %s", segment);
		return NULL;
	}
	node = &nodes[node_count++];
	strcpy(node->segment, segment);
	node->type = type;
	node->parent = parent;
	parent->children[parent->child_count++] = node;
	return node;
}

int
acpimodel_set_value(
	struct drv_acpi_node *node,
	const char *segment,
	struct drv_acpi_object *value)
{
	if (value_count == VALUES_MAX || strlen(segment) > 4U)
		return ENOMEM;
	values[value_count].node = node;
	strcpy(values[value_count].segment, segment);
	values[value_count].object = value;
	value_count++;
	return 0;
}

void
acpimodel_add_table(
	const char *signature,
	const uint8_t *data,
	size_t length)
{
	if (table_count == TABLES_MAX)
		return;
	strncpy(tables[table_count].signature, signature, 4);
	tables[table_count].data = data;
	tables[table_count].length = length;
	table_count++;
}

int
drv_acpi_table_lookup(
	const char *signature,
	const uint8_t **data,
	size_t *length)
{
	unsigned index;

	for (index = 0; index < table_count; index++) {
		if (strncmp(tables[index].signature, signature, 4) == 0) {
			*data = tables[index].data;
			*length = tables[index].length;
			return 0;
		}
	}
	return ENOENT;
}

/*
 * Finds a node by a path of four-character segments, absolute with a leading
 * backslash or relative to the scope, with dots between segments.
 */
static struct drv_acpi_node *
node_find(
	struct drv_acpi_node *scope,
	const char *path)
{
	struct drv_acpi_node *node;
	char segment[8];
	size_t length;
	unsigned index;
	int found;

	node = scope != NULL ? scope : &nodes[0];
	if (path[0] == '\\') {
		node = &nodes[0];
		path++;
	}
	while (*path != '\0') {
		length = strcspn(path, ".");
		if (length == 0 || length > 4U)
			return NULL;
		memcpy(segment, path, length);
		segment[length] = '\0';
		found = 0;
		for (index = 0; index < node->child_count; index++) {
			if (strcmp(node->children[index]->segment, segment) ==
			    0) {
				node = node->children[index];
				found = 1;
				break;
			}
		}
		if (!found)
			return NULL;
		path += length;
		if (*path == '.')
			path++;
	}
	return node;
}

int
drv_acpi_lookup(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_node **result)
{
	struct drv_acpi_node *node;

	node = node_find(scope, path);
	if (node == NULL)
		return ENOENT;
	*result = node;
	return 0;
}

enum drv_acpi_type
drv_acpi_node_type(
	const struct drv_acpi_node *node)
{
	return node->type;
}

int
drv_acpi_node_path(
	const struct drv_acpi_node *node,
	char *buffer,
	size_t size)
{
	char text[128];
	const struct drv_acpi_node *at;
	size_t position;
	size_t length;

	position = sizeof(text) - 1U;
	text[position] = '\0';
	for (at = node; at != NULL && at != &nodes[0]; at = at->parent) {
		length = strlen(at->segment);
		if (position < length + 1U)
			return ENOSPC;
		position -= length;
		memcpy(text + position, at->segment, length);
		if (at->parent != &nodes[0]) {
			position--;
			text[position] = '.';
		}
	}
	position--;
	text[position] = '\\';
	if (strlen(text + position) + 1U > size)
		return ENOSPC;
	strcpy(buffer, text + position);
	return 0;
}

static int
walk_node(
	struct drv_acpi_node *node,
	drv_acpi_walk_visitor_t visitor,
	void *argument,
	unsigned depth)
{
	unsigned index;
	int answer;

	answer = visitor(node, depth, argument);
	if (answer < 0)
		return answer;
	if (answer > 0)
		return 0;
	for (index = 0; index < node->child_count; index++) {
		answer = walk_node(node->children[index], visitor, argument,
				   depth + 1U);
		if (answer < 0)
			return answer;
	}
	return 0;
}

int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	int answer;

	if (in_walk)
		fake_fail(__FILE__, __LINE__, "walk inside a walk");
	in_walk = 1;
	answer = walk_node(scope != NULL ? scope : &nodes[0], visitor,
			   argument, 0);
	in_walk = 0;
	return answer < 0 ? 0 : answer;
}

int
drv_acpi_evaluate(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_object **arguments,
	unsigned argument_count,
	struct drv_acpi_object **result)
{
	struct drv_acpi_node *node;
	const char *dot;
	char parent_path[64];
	size_t length;
	unsigned index;

	(void)arguments;
	(void)argument_count;
	if (in_walk)
		fake_fail(__FILE__, __LINE__, "evaluate inside a walk "
			  "callback");
	dot = strrchr(path, '.');
	if (dot == NULL) {
		node = scope != NULL ? scope : &nodes[0];
		dot = path[0] == '\\' ? path + 1 : path;
		parent_path[0] = '\0';
	} else {
		length = (size_t)(dot - path);
		if (length >= sizeof(parent_path))
			return EINVAL;
		memcpy(parent_path, path, length);
		parent_path[length] = '\0';
		node = node_find(scope, parent_path);
		dot++;
	}
	if (node == NULL)
		return ENOENT;
	for (index = 0; index < value_count; index++) {
		if (values[index].node == node &&
		    strcmp(values[index].segment, dot) == 0) {
			if (result != NULL)
				*result = object_copy(values[index].object);
			return result != NULL && *result == NULL ? ENOMEM : 0;
		}
	}
	return ENOENT;
}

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
	if (object->type != DRV_ACPI_TYPE_INTEGER) {
		drv_acpi_object_release(object);
		return EINVAL;
	}
	*value = object->integer;
	drv_acpi_object_release(object);
	return 0;
}
