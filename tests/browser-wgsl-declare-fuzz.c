/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Feeds one source to the checking of declarations (libbrowser/wgsl/) and
 * checks what comes out: an accepted module's types hold together, and a
 * refusal has a text and a place inside the source.  It serves libFuzzer and
 * the mutation runs of the host test.
 */

#include "wgsl/check.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How the runs ended: not read, refused by the names, refused by the declarations, accepted. */
long wgsl_declare_fuzz_unparsed;
long wgsl_declare_fuzz_names_refused;
long wgsl_declare_fuzz_refused;
long wgsl_declare_fuzz_accepted;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
static void fuzz_require(int condition, const char *what);
static void fuzz_error(const char *source, size_t length, const struct wgsl_error *error);
static void fuzz_checked(const struct wgsl_checked *checked);
static int fuzz_type_exists(const struct wgsl_checked *checked, uint32_t type);
static void fuzz_named(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_variable(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_structure(const struct wgsl_checked *checked, uint32_t node);

int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;
	int named;

	/* A source that is not a module at all ends here. */
	module = NULL;
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status != 0) {
		wgsl_declare_fuzz_unparsed++;
		return 0;
	}

	/* Tells apart what the names refuse from what the declarations refuse. */
	named = wgsl_names_resolve(module, &names, &error);
	if (named == 0)
		wgsl_names_free(&names);

	checked = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_check(module, &checked, &error);
	if (status == EINVAL) {
		fuzz_require(checked == NULL, "a refusal gives nothing");
		fuzz_error(module->source, module->length, &error);
		if (named == 0)
			wgsl_declare_fuzz_refused++;
		else
			wgsl_declare_fuzz_names_refused++;
	} else if (status == 0) {
		fuzz_require(named == 0, "an accepted module has its names");
		fuzz_checked(checked);
		wgsl_declare_fuzz_accepted++;
		wgsl_checked_free(checked);
	}

	wgsl_module_free(module);
	return 0;
}

/* Stops the run at a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "a property does not hold: %s\n", what);
	abort();
}

/* A refusal has a text, lies inside the source and has a place. */
static void
fuzz_error(
	const char *source,
	size_t length,
	const struct wgsl_error *error)
{
	struct wgsl_place place;

	fuzz_require(error->text[0] != '\0', "a refusal has a text");
	fuzz_require((size_t)error->offset + error->length <= length, "a refusal lies in the source");
	wgsl_place_of(source, length, error->offset, error->length, &place);
	fuzz_require(place.line >= 1U && place.column >= 1U, "a refusal has a place");
}

/* The types of an accepted module hold together. */
static void
fuzz_checked(
	const struct wgsl_checked *checked)
{
	const struct wgsl_node *nodes;
	uint32_t node;
	uint32_t type;

	/* Every type a node has is one the table has. */
	nodes = checked->module->nodes;
	for (node = 1U; node < checked->module->node_count; node++) {
		type = checked->node_types[node];
		if (type != 0U)
			fuzz_require(fuzz_type_exists(checked, type), "a node's type is in the table");

		/* What a declaration writes as a type is a NAME with a type. */
		switch (nodes[node].kind) {
		case WGSL_NODE_ALIAS:
		case WGSL_NODE_MEMBER:
		case WGSL_NODE_PARAMETER:
		case WGSL_NODE_RESULT:
			fuzz_named(checked, nodes[node].a);
			break;
		case WGSL_NODE_CONST:
		case WGSL_NODE_OVERRIDE:
		case WGSL_NODE_LET:
			if (nodes[node].b != 0U)
				fuzz_named(checked, nodes[node].b);
			break;
		case WGSL_NODE_VAR:
			if (nodes[node].b != 0U)
				fuzz_named(checked, nodes[node].b);
			fuzz_variable(checked, node);
			break;
		case WGSL_NODE_STRUCT:
			fuzz_structure(checked, node);
			break;
		default:
			break;
		}
	}
}

/* Whether a number is a type of the table. */
static int
fuzz_type_exists(
	const struct wgsl_checked *checked,
	uint32_t type)
{
	const struct wgsl_type *found;

	if (type >= WGSL_FIRST_MADE_TYPE + (uint32_t)checked->types.types.count)
		return 0;
	found = wgsl_type_at(&checked->types, type);

	/* The numbers below the first made one are no type when their row is empty. */
	return found->kind != WGSL_TYPE_NONE;
}

/* A NAME written as a type names a type. */
static void
fuzz_named(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	fuzz_require(checked->module->nodes[node].kind == WGSL_NODE_NAME, "a written type is a NAME");
	fuzz_require(checked->node_types[node] != 0U, "a written type names a type");
}

/* A variable's type is a reference its space may hold. */
static void
fuzz_variable(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_type *type;
	const char *why;
	enum wgsl_access access;
	uint32_t number;
	uint32_t value;
	int status;

	/* Only a value this stage does not type leaves a variable without one. */
	number = checked->node_types[node];
	if (number == 0U) {
		fuzz_require(checked->module->nodes[node].b == 0U, "a written type gives its type");
		value = checked->module->nodes[node].c;
		fuzz_require(value != 0U, "a variable has a type or a value");
		fuzz_require(checked->node_stages[value] == WGSL_STAGE_UNKNOWN, "a value that is known gives its type");
		return;
	}

	type = wgsl_type_at(&checked->types, number);
	fuzz_require(type->kind == WGSL_TYPE_REFERENCE, "a variable is a reference");

	/* Only the storage space may be written with an access mode. */
	access = WGSL_ACCESS_NONE;
	if (type->count == WGSL_SPACE_STORAGE)
		access = (enum wgsl_access)type->detail;
	status = wgsl_type_store_check(&checked->types, (enum wgsl_space)type->count, type->element, access, &why);
	fuzz_require(status == 0, "a variable's space holds its type");
}

/* A structure's members follow one another and fit in it, with the types their MEMBER nodes have. */
static void
fuzz_structure(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *type;
	const struct wgsl_type *item;
	const struct wgsl_member *member;
	uint64_t end;
	uint32_t number;
	uint32_t child;
	uint32_t index;
	uint32_t size;

	nodes = checked->module->nodes;
	number = checked->node_types[node];
	type = wgsl_type_at(&checked->types, number);
	fuzz_require(type->kind == WGSL_TYPE_STRUCT, "a structure has a structure type");

	end = 0;
	index = 0;
	for (child = nodes[node].a; child != 0U; child = nodes[child].next) {
		member = wgsl_member_at(&checked->types, number, index);
		item = wgsl_type_at(&checked->types, member->type);
		size = member->size;
		if (size == 0U)
			size = item->size;
		fuzz_require(member->offset >= end, "a member follows the one before");
		end = (uint64_t)member->offset + size;
		fuzz_require(end <= type->size, "a member fits in the structure");
		fuzz_require(member->type == checked->node_types[child], "a MEMBER has the table's type");
		index++;
	}
	fuzz_require(index == type->member_count, "a structure has all its members");
}
