/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One run of the WGSL parser over any bytes, for libFuzzer and for the host
 * test.  A source that is read is checked for every property a tree must
 * have; a source that is refused is checked for a usable error.  A broken
 * property aborts.
 */

#include "wgsl/tree.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many runs were accepted and how many were refused, so that the host test can see that both happen. */
long wgsl_fuzz_accepted;
long wgsl_fuzz_refused;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fuzz_require(int condition, const char *what);
static uint32_t fuzz_list_height(const struct wgsl_module *module, uint32_t list, uint32_t height);
static void fuzz_count(uint8_t *references, const struct wgsl_module *module, uint32_t child, uint32_t parent);
static void fuzz_check_tree(const struct wgsl_module *module);

/* Reads the bytes as a shader and checks what comes of it. */
int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	struct wgsl_place place;
	int status;

	/* Reads the source; only a lack of memory may end it otherwise than accepted or refused. */
	module = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status == 0) {
		fuzz_check_tree(module);
		wgsl_module_free(module);
		wgsl_fuzz_accepted++;
		return 0;
	}
	fuzz_require(status == EINVAL, "a read ends only by success or EINVAL");

	/* A refusal tells what is wrong and about which bytes of the source. */
	fuzz_require(error.text[0] != '\0', "a refusal has a text");
	fuzz_require((size_t)error.offset <= size, "the error begins inside the source");
	fuzz_require((size_t)error.length <= size - error.offset, "the error ends inside the source");
	wgsl_place_of((const char *)data, size, error.offset, error.length, &place);
	fuzz_require(place.line >= 1U, "a place has a line");
	wgsl_fuzz_refused++;

	/* Succeeded: the refusal holds. */
	return 0;
}

/* Aborts with the name of a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "wgsl fuzz: %s\n", what);
	abort();
}

/* The greatest height of the nodes of a list, not less than the one given. */
static uint32_t
fuzz_list_height(
	const struct wgsl_module *module,
	uint32_t list,
	uint32_t height)
{
	uint32_t node;

	/* Each node of the list is taken in turn. */
	for (node = list; node != 0; node = module->nodes[node].next) {
		if (module->nodes[node].height > height)
			height = module->nodes[node].height;
	}

	/* Succeeded: the greatest one. */
	return height;
}

/* Counts one mention of a child, which must be an earlier node than the one that mentions it. */
static void
fuzz_count(
	uint8_t *references,
	const struct wgsl_module *module,
	uint32_t child,
	uint32_t parent)
{
	if (child == 0)
		return;
	fuzz_require(child < parent, "a child is earlier than its parent");
	fuzz_require(child < module->node_count, "a child is a node");
	if (references[child] < 2U)
		references[child]++;
}

/* Checks every property of a tree that was read. */
static void
fuzz_check_tree(
	const struct wgsl_module *module)
{
	const struct wgsl_node *node;
	const struct wgsl_node *zero;
	uint8_t *references;
	uint32_t height;
	uint32_t index;

	/* Node 0 names nothing and is all zeros. */
	zero = &module->nodes[0];
	fuzz_require(zero->kind == WGSL_NODE_NONE && zero->next == 0 && zero->a == 0 && zero->height == 0, "node 0 is NONE");
	fuzz_require(module->root == module->node_count - 1U, "the module is the last node");

	/* The mentions of each node are counted while each node is checked. */
	references = calloc(module->node_count, 1U);
	fuzz_require(references != NULL, "memory for the check");
	for (index = 1U; index < module->node_count; index++) {
		node = &module->nodes[index];
		fuzz_require(node->kind > WGSL_NODE_NONE && node->kind < WGSL_NODE_COUNT, "the kind is in range");

		/* What is below it is earlier, and the next of its list is later. */
		fuzz_count(references, module, node->attributes, index);
		fuzz_count(references, module, node->a, index);
		fuzz_count(references, module, node->b, index);
		fuzz_count(references, module, node->c, index);
		fuzz_count(references, module, node->d, index);
		if (node->next != 0) {
			fuzz_require(node->next > index && node->next < module->node_count, "next is a later node");
			if (references[node->next] < 2U)
				references[node->next]++;
		}

		/* The height is 1 above the highest node below. */
		height = fuzz_list_height(module, node->attributes, 0U);
		height = fuzz_list_height(module, node->a, height);
		height = fuzz_list_height(module, node->b, height);
		height = fuzz_list_height(module, node->c, height);
		height = fuzz_list_height(module, node->d, height);
		fuzz_require(node->height == height + 1U, "the height is right");
		if (node->kind >= WGSL_NODE_LITERAL)
			fuzz_require(node->height <= WGSL_MAX_HEIGHT, "an expression is not too high");

		/* The tokens it covers are in order. */
		if (node->kind == WGSL_NODE_MODULE) {
			fuzz_require(node->token == 0 && node->first == 0, "the module begins at token 0");
			fuzz_require(node->last == module->token_count - 1U, "the module ends at END");
		} else {
			fuzz_require(node->first <= node->token, "first is not after token");
			fuzz_require(node->token <= node->last, "token is not after last");
			fuzz_require(node->last < module->token_count, "last is a token");
		}
	}

	/* Every node but NONE and the module has one mention, the module none. */
	for (index = 1U; index + 1U < module->node_count; index++)
		fuzz_require(references[index] == 1U, "a node is mentioned once");
	fuzz_require(references[module->root] == 0, "the module is mentioned by nothing");
	free(references);
}
