/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One run of the WGSL name resolution over any bytes, for libFuzzer and for
 * the host test.  A source that parses and whose names resolve is checked for
 * every property the meaning of the names must have; a source that is refused
 * is checked for a usable error.  A broken property aborts.
 */

#include "wgsl/names.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many runs did not parse, were refused for their names, and resolved, so that the host test can see each happens. */
long wgsl_names_fuzz_unparsed;
long wgsl_names_fuzz_refused;
long wgsl_names_fuzz_accepted;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fuzz_require(int condition, const char *what);
static void fuzz_check_error(const struct wgsl_error *error, const char *data, size_t size);
static void fuzz_check_symbols(const struct wgsl_module *module, const struct wgsl_names *names);
static void fuzz_check_names(const struct wgsl_module *module, const struct wgsl_names *names);
static void fuzz_check_target(const struct wgsl_module *module, const struct wgsl_names *names, const uint32_t *owner, const uint32_t *decls, uint32_t node);
static void fuzz_check_order(const struct wgsl_module *module, const struct wgsl_names *names, const uint32_t *owner, const uint32_t *decls, uint32_t count);

/* Reads the bytes as a shader, resolves its names and checks what comes of it. */
int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	int status;

	/* A source that does not parse is the parser's test, not this one. */
	module = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status != 0) {
		fuzz_require(status == EINVAL, "a read ends only by success or EINVAL");
		wgsl_names_fuzz_unparsed++;
		return 0;
	}

	/* Resolves; only a lack of memory may end it otherwise than accepted or refused. */
	memset(&error, 0, sizeof(error));
	memset(&names, 0x5a, sizeof(names));
	status = wgsl_names_resolve(module, &names, &error);
	if (status == 0) {
		fuzz_check_symbols(module, &names);
		fuzz_check_names(module, &names);
		wgsl_names_free(&names);
		wgsl_names_fuzz_accepted++;
	} else {
		fuzz_require(status == EINVAL, "a resolution ends only by success or EINVAL");
		fuzz_check_error(&error, (const char *)data, size);
		fuzz_require(names.symbols == NULL && names.targets == NULL && names.order == NULL, "a refusal holds nothing");
		fuzz_require(names.symbol_count == 0 && names.order_count == 0, "a refusal counts nothing");
		wgsl_names_fuzz_refused++;
	}
	wgsl_module_free(module);

	/* Succeeded: what came of the source holds. */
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

	fprintf(stderr, "wgsl names fuzz: %s\n", what);
	abort();
}

/* A refusal tells what is wrong and about which bytes of the source. */
static void
fuzz_check_error(
	const struct wgsl_error *error,
	const char *data,
	size_t size)
{
	struct wgsl_place place;

	fuzz_require(error->text[0] != '\0', "a refusal has a text");
	fuzz_require((size_t)error->offset <= size, "the error begins inside the source");
	fuzz_require((size_t)error->length <= size - error->offset, "the error ends inside the source");
	wgsl_place_of(data, size, error->offset, error->length, &place);
	fuzz_require(place.line >= 1U, "a place has a line");
}

/* The same number is the same bytes, and the numbers rise in the order of length and bytes. */
static void
fuzz_check_symbols(
	const struct wgsl_module *module,
	const struct wgsl_names *names)
{
	const struct wgsl_token *token;
	const struct wgsl_token *first;
	uint32_t *heads;
	uint32_t index;
	uint32_t number;
	int order;

	/* The first token of each number stands for it. */
	heads = calloc((size_t)names->symbol_count + 1U, sizeof(*heads));
	fuzz_require(heads != NULL, "memory for the check");
	for (index = 0; index < module->token_count; index++) {
		token = &module->tokens[index];
		number = names->symbols[index];
		if (token->kind != WGSL_TOKEN_IDENTIFIER) {
			fuzz_require(number == 0, "only an identifier has a number");
			continue;
		}
		fuzz_require(number > 0 && number < names->symbol_count, "an identifier has a number in range");
		if (heads[number] == 0) {
			heads[number] = index + 1U;
			continue;
		}
		first = &module->tokens[heads[number] - 1U];
		fuzz_require(first->length == token->length, "one number has one length");
		order = memcmp(module->source + first->offset, module->source + token->offset, token->length);
		fuzz_require(order == 0, "one number has one spelling");
	}

	/* Each number is used and follows the one before it. */
	for (number = 2U; number < names->symbol_count; number++) {
		first = &module->tokens[heads[number - 1U] - 1U];
		token = &module->tokens[heads[number] - 1U];
		order = 0;
		if (first->length == token->length)
			order = memcmp(module->source + first->offset, module->source + token->offset, token->length);
		fuzz_require(first->length < token->length || order < 0, "the numbers rise with the spellings");
	}
	free(heads);
}

/* Checks what every name denotes and the order of the declarations. */
static void
fuzz_check_names(
	const struct wgsl_module *module,
	const struct wgsl_names *names)
{
	const struct wgsl_node *nodes;
	uint32_t *owner;
	uint32_t *decls;
	uint32_t node;
	uint32_t start;
	uint32_t index;
	uint32_t count;
	uint32_t inside;

	/* Which declaration of the module each node is part of (0 for none, else its place plus 1). */
	nodes = module->nodes;
	owner = calloc(module->node_count, sizeof(*owner));
	decls = calloc(module->node_count, sizeof(*decls));
	fuzz_require(owner != NULL && decls != NULL, "memory for the check");
	start = 1U;
	for (node = nodes[module->root].a; node != 0; node = nodes[node].next)
		start = node + 1U;
	count = 0;
	for (node = nodes[module->root].b; node != 0; node = nodes[node].next) {
		decls[node] = count + 1U;
		for (inside = start; inside <= node; inside++)
			owner[inside] = count + 1U;
		start = node + 1U;
		count++;
	}

	/* Only a NAME has a target, and every NAME has one. */
	for (index = 0; index < module->node_count; index++) {
		if (nodes[index].kind != WGSL_NODE_NAME) {
			fuzz_require(names->targets[index] == 0, "only a NAME has a target");
			continue;
		}
		fuzz_check_target(module, names, owner, decls, index);
	}
	fuzz_check_order(module, names, owner, decls, count);
	free(owner);
	free(decls);
}

/* Checks what one NAME denotes. */
static void
fuzz_check_target(
	const struct wgsl_module *module,
	const struct wgsl_names *names,
	const uint32_t *owner,
	const uint32_t *decls,
	uint32_t node)
{
	const struct wgsl_predeclared_name *row;
	const struct wgsl_node *nodes;
	const char *text;
	size_t length;
	uint32_t target;
	uint16_t kind;
	int order;

	/* A predeclared target has the spelling of the name. */
	nodes = module->nodes;
	target = names->targets[node];
	fuzz_require(target != 0, "a NAME has a target");
	text = wgsl_module_text(module, nodes[node].token, &length);
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		row = wgsl_predeclared_at(target & ~WGSL_TARGET_PREDECLARED);
		fuzz_require(row != NULL, "a predeclared target has a row");
		fuzz_require(strlen(row->name) == length && memcmp(row->name, text, length) == 0, "a predeclared target has the name");
		fuzz_require(row->need == WGSL_NEED_NONE, "a predeclared target needs nothing");
		return;
	}

	/* Any other is a declaration of the same spelling. */
	fuzz_require(target < module->node_count, "a target is a node");
	kind = nodes[target].kind;
	fuzz_require(kind == WGSL_NODE_ALIAS || kind == WGSL_NODE_CONST || kind == WGSL_NODE_OVERRIDE || kind == WGSL_NODE_LET ||
		     kind == WGSL_NODE_VAR || kind == WGSL_NODE_STRUCT || kind == WGSL_NODE_FUNCTION || kind == WGSL_NODE_PARAMETER,
		     "a target is a declaration");
	fuzz_require(names->symbols[nodes[target].token] == names->symbols[nodes[node].token], "a target has the name's number");
	order = memcmp(wgsl_module_text(module, nodes[target].token, &length), text, length);
	fuzz_require(order == 0, "a target has the name's bytes");

	/* A declaration of a function is in the same declaration and written before the name. */
	if (decls[target] != 0)
		return;
	fuzz_require(owner[target] == owner[node], "a local target is in the same declaration");
	fuzz_require(nodes[target].token < nodes[node].token, "a local target is before the name");
}

/* The order has each declaration once, after all the declarations it names. */
static void
fuzz_check_order(
	const struct wgsl_module *module,
	const struct wgsl_names *names,
	const uint32_t *owner,
	const uint32_t *decls,
	uint32_t count)
{
	uint32_t *position;
	uint32_t index;
	uint32_t node;
	uint32_t user;
	uint32_t used;

	/* Where each declaration stands in the order. */
	fuzz_require(names->order_count == count, "the order has every declaration");
	position = calloc((size_t)count + 1U, sizeof(*position));
	fuzz_require(position != NULL, "memory for the check");
	for (index = 0; index < count; index++) {
		node = names->order[index].node;
		fuzz_require(node < module->node_count && decls[node] != 0, "the order holds declarations");
		fuzz_require(position[decls[node]] == 0, "a declaration is in the order once");
		position[decls[node]] = index + 1U;
		fuzz_require(names->order[index].start >= 1U && names->order[index].start <= node, "a declaration starts before it ends");
		fuzz_require(owner[names->order[index].start] == decls[node], "a declaration starts with its own nodes");
	}

	/* What a declaration names comes before it. */
	for (index = 1U; index < module->node_count; index++) {
		if (module->nodes[index].kind != WGSL_NODE_NAME || owner[index] == 0)
			continue;
		node = names->targets[index];
		if ((node & WGSL_TARGET_PREDECLARED) != 0U || decls[node] == 0)
			continue;
		user = owner[index];
		used = decls[node];
		fuzz_require(position[used] < position[user], "a declaration is after what it names");
	}
	free(position);
}
