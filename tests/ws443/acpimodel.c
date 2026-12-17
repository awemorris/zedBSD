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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acpimodel.h"
#include "acpimodel-x9.h"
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
static unsigned walks_made;
static void (*after_walk_hook)(void *argument);
static void *after_walk_argument;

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
	walks_made = 0;
	after_walk_hook = NULL;
	after_walk_argument = NULL;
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

int
acpimodel_replace_value(
	struct drv_acpi_node *node,
	const char *segment,
	struct drv_acpi_object *value)
{
	unsigned index;

	for (index = 0; index < value_count; index++) {
		if (values[index].node == node &&
		    strcmp(values[index].segment, segment) == 0) {
			drv_acpi_object_release(values[index].object);
			values[index].object = value;
			return 0;
		}
	}
	drv_acpi_object_release(value);
	return ENOENT;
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
	struct drv_acpi_node *start;
	void (*hook)(void *);
	void *hook_argument;
	unsigned index;
	int answer;

	if (in_walk)
		fake_fail(__FILE__, __LINE__, "walk inside a walk");
	in_walk = 1;
	walks_made++;

	/*
	 * Like the kernel's walk, visit the nodes below the scope, not the
	 * scope itself, with the scope's children at depth 0, and report the
	 * visitor's negative answer when it stops the walk.
	 */
	start = scope != NULL ? scope : &nodes[0];
	answer = 0;
	for (index = 0; index < start->child_count; index++) {
		answer = walk_node(start->children[index], visitor, argument,
				   0);
		if (answer < 0)
			break;
		answer = 0;
	}
	in_walk = 0;

	hook = after_walk_hook;
	hook_argument = after_walk_argument;
	after_walk_hook = NULL;
	after_walk_argument = NULL;
	if (hook != NULL)
		hook(hook_argument);
	return answer;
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

unsigned
acpimodel_walks(void)
{
	return walks_made;
}

void
acpimodel_after_walk(
	void (*hook)(void *argument),
	void *argument)
{
	after_walk_hook = hook;
	after_walk_argument = argument;
}

void
acpimodel_remove_node(
	struct drv_acpi_node *node)
{
	struct drv_acpi_node *parent;
	unsigned index;

	parent = node->parent;
	if (parent == NULL) {
		fake_fail(__FILE__, __LINE__, "cannot remove the root");
		return;
	}
	for (index = 0; index < parent->child_count; index++) {
		if (parent->children[index] == node) {
			for (; index + 1U < parent->child_count; index++)
				parent->children[index] =
				    parent->children[index + 1U];
			parent->child_count--;
			node->parent = NULL;
			return;
		}
	}
	fake_fail(__FILE__, __LINE__, "node is not below its parent");
}

struct drv_acpi_node *
acpimodel_add_path(
	const char *path,
	enum drv_acpi_type type)
{
	struct drv_acpi_node *node;
	struct drv_acpi_node *child;
	char segment[8];
	size_t length;
	unsigned index;
	int found;

	node = &nodes[0];
	if (path[0] == '\\')
		path++;
	while (*path != '\0') {
		length = strcspn(path, ".");
		if (length == 0 || length > 4U) {
			fake_fail(__FILE__, __LINE__, "bad path");
			return NULL;
		}
		memcpy(segment, path, length);
		segment[length] = '\0';
		found = 0;
		child = NULL;
		for (index = 0; index < node->child_count; index++) {
			if (strcmp(node->children[index]->segment, segment) ==
			    0) {
				child = node->children[index];
				found = 1;
				break;
			}
		}
		if (!found)
			child = acpimodel_add_node(node, segment,
						   DRV_ACPI_TYPE_DEVICE);
		if (child == NULL)
			return NULL;
		node = child;
		path += length;
		if (*path == '.')
			path++;
	}
	node->type = type;
	return node;
}

/*
 * The parser of the text form.  Every function takes the position in the
 * text, moves it past what it read, and returns the object or NULL.
 */
static struct drv_acpi_object *parse_element(const char **position);

static void
parse_spaces(
	const char **position)
{
	while (**position == ' ')
		(*position)++;
}

static int
parse_word(
	const char **position,
	const char *word)
{
	size_t length;

	parse_spaces(position);
	length = strlen(word);
	if (strncmp(*position, word, length) != 0)
		return 0;
	*position += length;
	return 1;
}

static int
parse_count(
	const char **position,
	unsigned *count)
{
	char *end;
	unsigned long value;

	if (!parse_word(position, "["))
		return 0;
	value = strtoul(*position, &end, 10);
	if (end == *position || *end != ']')
		return 0;
	*position = end + 1;
	*count = (unsigned)value;
	return 1;
}

static struct drv_acpi_object *
parse_element(
	const char **position)
{
	struct drv_acpi_object *object;
	struct drv_acpi_object *element;
	unsigned char *bytes;
	unsigned count;
	unsigned index;
	char *end;
	char *quote;
	char *text;
	unsigned long long value;

	if (parse_word(position, "Integer")) {
		parse_spaces(position);
		value = strtoull(*position, &end, 0);
		if (end == *position)
			return NULL;
		*position = end;
		return drv_acpi_object_integer_new(value);
	}
	if (parse_word(position, "String")) {
		if (!parse_word(position, "\""))
			return NULL;
		quote = strchr((char *)*position, '"');
		if (quote == NULL)
			return NULL;
		text = malloc((size_t)(quote - *position) + 1U);
		if (text == NULL)
			return NULL;
		memcpy(text, *position, (size_t)(quote - *position));
		text[quote - *position] = '\0';
		*position = quote + 1;
		object = drv_acpi_object_string_new(text);
		free(text);
		return object;
	}
	if (parse_word(position, "Buffer")) {
		if (!parse_count(position, &count))
			return NULL;
		bytes = malloc(count == 0 ? 1U : count);
		if (bytes == NULL)
			return NULL;
		for (index = 0; index < count; index++) {
			parse_spaces(position);
			value = strtoull(*position, &end, 16);
			if (end == *position || value > 0xffU) {
				free(bytes);
				return NULL;
			}
			bytes[index] = (unsigned char)value;
			*position = end;
		}
		object = drv_acpi_object_buffer_new(bytes, count);
		free(bytes);
		return object;
	}
	if (parse_word(position, "Package")) {
		if (!parse_count(position, &count) ||
		    !parse_word(position, "{"))
			return NULL;
		object = drv_acpi_object_package_new(count);
		if (object == NULL)
			return NULL;
		for (index = 0; index < count; index++) {
			element = parse_element(position);
			if (element == NULL ||
			    (index + 1U < count && !parse_word(position, ","))) {
				drv_acpi_object_release(element);
				drv_acpi_object_release(object);
				return NULL;
			}
			drv_acpi_object_package_set(object, index, element);
		}
		if (!parse_word(position, "}")) {
			drv_acpi_object_release(object);
			return NULL;
		}
		return object;
	}
	return NULL;
}

struct drv_acpi_object *
acpimodel_parse_object(
	const char *text)
{
	const char *position;
	struct drv_acpi_object *object;

	position = text;
	object = parse_element(&position);
	parse_spaces(&position);
	if (object == NULL || *position != '\0') {
		fake_fail(__FILE__, __LINE__, "cannot parse object text near "
			  "\"%.40s\"", position);
		drv_acpi_object_release(object);
		return NULL;
	}
	return object;
}

void
acpimodel_load_x9(void)
{
	struct drv_acpi_node *device;
	struct drv_acpi_node *method;
	struct drv_acpi_object *object;
	char *text;
	size_t length;
	size_t total;
	unsigned index;
	unsigned part;

	acpimodel_reset();
	for (index = 0; index < sizeof(x9_objects) / sizeof(x9_objects[0]);
	     index++) {
		device = acpimodel_add_path(x9_objects[index].device,
					    DRV_ACPI_TYPE_DEVICE);
		if (device == NULL)
			return;

		/* The method nodes the manager has are listed with it. */
		if (strcmp(x9_objects[index].name, "_ADR") == 0 &&
		    strcmp(x9_objects[index].device,
			   "\\_SB_.PC00.HDAS.IDA_.SNDW") == 0) {
			for (part = 0; part < sizeof(x9_manager_methods) /
			     sizeof(x9_manager_methods[0]); part++)
				acpimodel_add_node(device,
						   x9_manager_methods[part],
						   DRV_ACPI_TYPE_METHOD);
		}

		/* Joins the fragments and parses the object. */
		total = 0;
		for (part = 0; x9_objects[index].text[part] != NULL; part++)
			total += strlen(x9_objects[index].text[part]);
		text = malloc(total + 1U);
		if (text == NULL)
			return;
		length = 0;
		for (part = 0; x9_objects[index].text[part] != NULL; part++) {
			strcpy(text + length, x9_objects[index].text[part]);
			length += strlen(x9_objects[index].text[part]);
		}
		object = acpimodel_parse_object(text);
		free(text);
		if (object == NULL)
			return;
		method = acpimodel_add_node(device, x9_objects[index].name,
					    x9_objects[index].method ?
					    DRV_ACPI_TYPE_METHOD :
					    drv_acpi_object_type(object));
		(void)method;
		acpimodel_set_value(device, x9_objects[index].name, object);
	}
}

/* The path of the SoundWire manager in the machine's namespace. */
#define FIXTURE_MANAGER "\\_SB_.PC00.HDAS.IDA_.SNDW"

/* The Device Properties UUID, as the buffers of the firmware carry it. */
#define FIXTURE_UUID "Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01"

/* The address of a peripheral of a manufacturer the driver has no driver for (a Realtek codec on link 0). */
#define FIXTURE_UNKNOWN_ADR 0x30025D071301ULL

/*
 * Replaces an object of the namespace with the object of a text.
 */
static void
fixture_replace(
	const char *path,
	const char *name,
	const char *text)
{
	struct drv_acpi_node *node;
	struct drv_acpi_object *object;

	node = NULL;
	if (drv_acpi_lookup(NULL, path, &node) != 0) {
		fake_fail(__FILE__, __LINE__, "no node %s", path);
		return;
	}
	object = acpimodel_parse_object(text);
	if (object == NULL)
		return;
	if (acpimodel_replace_value(node, name, object) != 0)
		fake_fail(__FILE__, __LINE__, "no object %s", name);
}

/*
 * Adds a peripheral device under the manager with an address.
 */
static void
fixture_peripheral(
	const char *segment,
	uint64_t adr)
{
	struct drv_acpi_node *node;
	char path[64];

	sprintf(path, "%s.%s", FIXTURE_MANAGER, segment);
	node = acpimodel_add_path(path, DRV_ACPI_TYPE_DEVICE);
	if (node == NULL)
		return;
	acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(adr));
}

/*
 * Adds a function under a peripheral, with its address and its expansion
 * package.  The function has no _DSD, so the package is found by its
 * conventional name.
 */
static void
fixture_function(
	const char *segment,
	const char *function,
	uint64_t adr,
	const char *text)
{
	struct drv_acpi_node *node;
	char path[80];

	sprintf(path, "%s.%s.%s", FIXTURE_MANAGER, segment, function);
	node = acpimodel_add_path(path, DRV_ACPI_TYPE_DEVICE);
	if (node == NULL)
		return;
	acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(adr));
	acpimodel_set_value(node, "EXT0", acpimodel_parse_object(text));
}

/*
 * Makes the link packages of links 2 and 3 the one of link 0 (the platform
 * no longer disables them: their quirk mask is 0).
 */
static void
fixture_links_enabled(void)
{
	const char *const *part;
	char text[2048];

	text[0] = '\0';
	for (part = x9_text_9; *part != NULL; part++)
		strcat(text, *part);
	fixture_replace(FIXTURE_MANAGER, "LNK2", text);
	fixture_replace(FIXTURE_MANAGER, "LNK3", text);
}

/*
 * Gives link 0's codec a function with a hundred vendor properties more.
 */
static void
fixture_pool_full(void)
{
	char text[8192];
	char entry[80];
	unsigned index;

	sprintf(text, "Package [2] { %s, Package [100] { ", FIXTURE_UUID);
	for (index = 0; index < 100U; index++) {
		sprintf(entry, "%sPackage [2] { String \"fill-%u\", Integer 0x%x }",
			index == 0U ? "" : ", ", index, index + 1U);
		strcat(text, entry);
	}
	strcat(text, " } }");
	fixture_replace(FIXTURE_MANAGER ".SWD6.AF03", "EXT0", text);
}

void
acpimodel_load_fixture(
	enum acpimodel_fixture fixture)
{
	acpimodel_load_x9();

	switch (fixture) {
	case ACPIMODEL_FIXTURE_X9:
		break;
	case ACPIMODEL_FIXTURE_L0_AMPS_L23:
	case ACPIMODEL_FIXTURE_L23_UNREADABLE:
		fixture_links_enabled();
		fixture_peripheral("SWD2", 0x00023201FA355601ULL);
		fixture_peripheral("SWD3", 0x00033301FA355601ULL);
		if (fixture == ACPIMODEL_FIXTURE_L0_AMPS_L23) {
			fixture_function("SWD2", "AF01", 1,
					 "Package [2] { " FIXTURE_UUID ", Package [2] { "
					 "Package [2] { String \"01fa-first\", Integer 0x1 }, "
					 "Package [2] { String \"01fa-second\", Integer 0x2 } } }");
		} else {
			fixture_function("SWD2", "AF01", 1, "Integer 0x1");
		}
		break;
	case ACPIMODEL_FIXTURE_UNKNOWN_ONLY:
		fixture_replace(FIXTURE_MANAGER ".SWD6", "_ADR", "Integer 0x30025D071301");
		break;
	case ACPIMODEL_FIXTURE_SECOND_UNKNOWN:
		fixture_peripheral("SWD7", FIXTURE_UNKNOWN_ADR);
		fixture_function("SWD7", "AF01", 1,
				 "Package [2] { " FIXTURE_UUID ", Package [3] { "
				 "Package [2] { String \"rtk-a\", Integer 0x1 }, "
				 "Package [2] { String \"rtk-b\", Integer 0x2 }, "
				 "Package [2] { String \"rtk-c\", Integer 0x3 } } }");
		break;
	case ACPIMODEL_FIXTURE_POOL_FULL:
		fixture_pool_full();
		break;
	}
}
