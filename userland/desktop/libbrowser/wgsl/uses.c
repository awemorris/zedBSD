/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which declarations of a WGSL module name which (the static access of the
 * language, 13.3), what an entry point reaches through them, the two
 * resources of one entry point that share a group and a binding (13.3.2), and
 * the most bytes the variables of a function, and the private variables one
 * shader uses, may take.  The language's limits name 8192 bytes of each as what
 * every implementation supports, and let one support more; more is taken here,
 * up to a bound that keeps the stack of the GPU's invocations small.
 *
 * Each declaration of names.order gets the list of the module's declarations
 * that the NAMEs of its own nodes denote, once each.  What an entry point uses
 * is then everything reached from it along those lists: the functions it
 * calls, and the overrides, constants, types and variables these name.  The
 * search keeps its own stack, so a long chain of calls takes none of the
 * machine's.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdlib.h>

/* The texts of the refusals. */
#define USES_SHARED_BINDING	"two resources of a shader have the same group and binding"
#define USES_FUNCTION_BYTES	"the variables of a function take more than 65536 bytes"
#define USES_PRIVATE_BYTES	"the private variables of a shader take more than 65536 bytes"

/* The most bytes of the variables of one function, and of the private variables of one shader. */
#define USES_MOST_BYTES		65536U

/* A search of what a declaration reaches through the declarations it names. */
struct uses_search {
	uint32_t *seen;		/* by place in names.order: the number of the search that last reached it */
	uint32_t *reached;	/* the places the last search reached, in the order they were met */
	uint32_t count;		/* how many it reached */
	uint32_t number;	/* the number of the last search */
};

/* The resources of one group and binding that two or more variables share: the two earliest one search reached. */
struct uses_address {
	uint32_t number;	/* the search that set the two nodes */
	uint32_t first;		/* the earliest VAR node reached */
	uint32_t second;	/* the next one, or 0 */
};

static int uses_collect(struct wgsl_validator *validator);
static int uses_declaration(struct wgsl_validator *validator, uint32_t place, uint32_t *added);
static int uses_search_make(struct uses_search *search, uint32_t places);
static void uses_search_release(struct uses_search *search);
static uint32_t uses_search_run(const struct wgsl_validated *validated, struct uses_search *search, uint32_t place);
static int uses_bindings(struct wgsl_validator *validator);
static int uses_shared(const struct wgsl_validated *validated);
static int uses_bindings_run(struct wgsl_validator *validator, uint32_t *address_of, struct uses_address *addresses, struct uses_search *search);
static uint32_t uses_collision(const struct wgsl_validator *validator, const uint32_t *address_of, struct uses_address *addresses, const struct uses_search *search);
static int uses_same_place(const struct wgsl_resource *first, const struct wgsl_resource *second);
static int uses_sizes(struct wgsl_validator *validator);
static int uses_function_sizes(struct wgsl_validator *validator);
static int uses_private_sizes(struct wgsl_validator *validator);
static int uses_private_run(struct wgsl_validator *validator, struct uses_search *search);
static uint32_t uses_variable_bytes(const struct wgsl_checked *checked, uint32_t node, uint32_t space);

/*
 * Lists what each declaration names, refuses what an entry point's stage may
 * not use (shader-stage.c), two resources of one entry point that share a
 * group and a binding, and variables that take too many bytes.
 */
int
wgsl_uses_validate(
	struct wgsl_validator *validator)
{
	int status;

	/* The lists of what each declaration names. */
	status = uses_collect(validator);
	if (status != 0)
		return status;

	/* What the stages of the entry points may use. */
	status = wgsl_stage_validate(validator);
	if (status != 0)
		return status;

	/* The groups and bindings of each entry point's resources. */
	status = uses_bindings(validator);
	if (status != 0)
		return status;

	/* The bytes of the variables of each function and of each shader. */
	status = uses_sizes(validator);
	if (status != 0)
		return status;

	/* Succeeded: every entry point uses only what it may. */
	return 0;
}

/*
 * Gives the variables and overrides an entry point's shader uses, directly or
 * through anything it names.
 *
 * The nodes of their declarations are added to the vector of uint32_t in the
 * order of the source.  Gives 0 or ENOMEM.
 */
int
wgsl_entry_interface(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	struct wb_vector *declarations)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	struct uses_search search;
	uint32_t node;
	uint32_t place;
	int status;

	/* A search over the declarations. */
	status = uses_search_make(&search, validated->checked->names.order_count);
	if (status != 0)
		return status;

	/* Everything the entry point reaches. */
	uses_search_run(validated, &search, validated->positions[entry->function] - 1U);

	/* The declarations of the module stand in the order of the source. */
	module = validated->checked->module;
	nodes = module->nodes;
	for (node = nodes[module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_VAR && nodes[node].kind != WGSL_NODE_OVERRIDE)
			continue;
		place = validated->positions[node] - 1U;
		if (search.seen[place] != search.number)
			continue;

		/* The shader uses this one. */
		status = wb_vector_push(declarations, &node);
		if (status != 0) {
			uses_search_release(&search);
			return status;
		}
	}

	/* The search is done with. */
	uses_search_release(&search);

	/* Succeeded: the interface is listed. */
	return 0;
}

/* Notes the place of each declaration and lists what each one names. */
static int
uses_collect(
	struct wgsl_validator *validator)
{
	const struct wgsl_declared *order;
	struct wgsl_validated *validated;
	uint32_t *added;
	uint32_t count;
	uint32_t place;
	int status;

	/* A place of each node and a list of each declaration; one more, so that a module of none still has them. */
	validated = validator->validated;
	order = validator->checked->names.order;
	count = validator->checked->names.order_count;
	validated->positions = calloc(validator->module->node_count, sizeof(*validated->positions));
	if (validated->positions == NULL)
		return ENOMEM;
	validated->use_runs = calloc((size_t)count + 1U, sizeof(*validated->use_runs));
	if (validated->use_runs == NULL)
		return ENOMEM;

	/* Every declaration has its place before any name is looked at. */
	for (place = 0; place < count; place++)
		validated->positions[order[place].node] = place + 1U;

	/* By place: one more than the last declaration that listed it, so each is listed once. */
	added = calloc((size_t)count + 1U, sizeof(*added));
	if (added == NULL)
		return ENOMEM;

	/* Each declaration's list follows that of the one before it. */
	for (place = 0; place < count; place++) {
		status = uses_declaration(validator, place, added);
		if (status != 0) {
			free(added);
			return status;
		}
	}

	/* Only the making of the lists needed the marks. */
	free(added);

	/* Succeeded: the lists are made. */
	return 0;
}

/* Lists the module's declarations that the names of one declaration's nodes denote. */
static int
uses_declaration(
	struct wgsl_validator *validator,
	uint32_t place,
	uint32_t *added)
{
	const struct wgsl_declared *declared;
	struct wgsl_validated *validated;
	struct wgsl_run *run;
	uint32_t node;
	uint32_t target;
	uint32_t found;
	int status;

	/* The list begins where the last one ended. */
	validated = validator->validated;
	declared = &validator->checked->names.order[place];
	run = &validated->use_runs[place];
	run->first = (uint32_t)validated->uses.count;

	/* Every name below the declaration, its attributes and types included. */
	for (node = declared->start; node <= declared->node; node++) {
		if (validator->module->nodes[node].kind != WGSL_NODE_NAME)
			continue;
		target = validator->checked->names.targets[node];
		if ((target & WGSL_TARGET_PREDECLARED) != 0U)
			continue;

		/* A declaration inside a function has no place; one listed already is not listed again. */
		found = validated->positions[target];
		if (found == 0U || added[found - 1U] == place + 1U)
			continue;
		added[found - 1U] = place + 1U;
		status = wb_vector_push(&validated->uses, &target);
		if (status != 0)
			return status;
	}

	/* The list ends where the array now does. */
	run->count = (uint32_t)validated->uses.count - run->first;

	/* Succeeded: the declaration's list is made. */
	return 0;
}

/* Makes the arrays of a search over so many declarations. */
static int
uses_search_make(
	struct uses_search *search,
	uint32_t places)
{
	/* One more than the places, so that a module of none still has them. */
	search->count = 0;
	search->number = 0;
	search->seen = calloc((size_t)places + 1U, sizeof(*search->seen));
	if (search->seen == NULL)
		return ENOMEM;
	search->reached = calloc((size_t)places + 1U, sizeof(*search->reached));
	if (search->reached == NULL) {
		free(search->seen);
		return ENOMEM;
	}

	/* Succeeded: the search may be run. */
	return 0;
}

/* Frees the arrays of a search. */
static void
uses_search_release(
	struct uses_search *search)
{
	free(search->seen);
	free(search->reached);
}

/*
 * Finds every declaration reached from the one at a place, itself included.
 * Gives the number of the list entries it looked at.
 */
static uint32_t
uses_search_run(
	const struct wgsl_validated *validated,
	struct uses_search *search,
	uint32_t place)
{
	const struct wgsl_run *run;
	const uint32_t *named;
	uint32_t head;
	uint32_t index;
	uint32_t next;
	uint32_t edges;

	/* The search begins at the declaration. */
	search->number++;
	search->seen[place] = search->number;
	search->reached[0] = place;
	search->count = 1U;

	/* The places reached and not looked at yet wait after the head. */
	edges = 0;
	for (head = 0; head < search->count; head++) {
		run = &validated->use_runs[search->reached[head]];
		if (run->count == 0U)
			continue;
		edges += run->count;

		/* The list is one run of the array. */
		named = wb_vector_at(&validated->uses, run->first);
		for (index = 0; index < run->count; index++) {
			next = validated->positions[named[index]] - 1U;
			if (search->seen[next] == search->number)
				continue;
			search->seen[next] = search->number;
			search->reached[search->count] = next;
			search->count++;
		}
	}

	/* Succeeded: the reached places are listed. */
	return edges;
}

/* Refuses two resources of one entry point that share a group and a binding. */
static int
uses_bindings(
	struct wgsl_validator *validator)
{
	struct uses_search search;
	struct uses_address *addresses;
	uint32_t *address_of;
	uint32_t count;
	int shared;
	int status;

	/* Almost always no two resources share a place, and there is nothing to search. */
	shared = uses_shared(validator->validated);
	if (shared == 0)
		return 0;

	/* By place: one more than the number of the shared address of a resource, or 0. */
	count = validator->checked->names.order_count;
	address_of = calloc((size_t)count + 1U, sizeof(*address_of));
	if (address_of == NULL)
		return ENOMEM;

	/* There are fewer shared addresses than resources. */
	addresses = calloc(validator->validated->resources.count, sizeof(*addresses));
	if (addresses == NULL) {
		free(address_of);
		return ENOMEM;
	}

	/* The search of each entry point. */
	status = uses_search_make(&search, count);
	if (status != 0) {
		free(address_of);
		free(addresses);
		return status;
	}

	/* Looks for a collision, then frees what the looking needed. */
	status = uses_bindings_run(validator, address_of, addresses, &search);
	uses_search_release(&search);
	free(address_of);
	free(addresses);
	if (status != 0)
		return status;

	/* Succeeded: no entry point has two resources at one place. */
	return 0;
}

/* Whether any two resources have the same group and binding. */
static int
uses_shared(
	const struct wgsl_validated *validated)
{
	const struct wgsl_resource *before;
	const struct wgsl_resource *resource;
	size_t index;
	int same;

	/* The resources are sorted by group and binding, so equal ones are neighbors. */
	for (index = 1U; index < validated->resources.count; index++) {
		before = wb_vector_at(&validated->resources, index - 1U);
		resource = wb_vector_at(&validated->resources, index);
		same = uses_same_place(before, resource);
		if (same != 0)
			return 1;
	}

	/* Succeeded: every place has one resource. */
	return 0;
}

/* Numbers the shared addresses and searches what each entry point reaches of them. */
static int
uses_bindings_run(
	struct wgsl_validator *validator,
	uint32_t *address_of,
	struct uses_address *addresses,
	struct uses_search *search)
{
	const struct wgsl_validated *validated;
	const struct wgsl_resource *resource;
	const struct wgsl_resource *other;
	const struct wgsl_entry *entry;
	uint32_t number;
	uint32_t collided;
	uint32_t edges;
	uint32_t token;
	size_t index;
	int after_same;
	int before_same;
	int status;

	/* The addresses are numbered in the order of group and binding, from 1. */
	validated = validator->validated;
	number = 0;
	for (index = 0; index < validated->resources.count; index++) {
		resource = wb_vector_at(&validated->resources, index);
		before_same = 0;
		if (index != 0U) {
			other = wb_vector_at(&validated->resources, index - 1U);
			before_same = uses_same_place(other, resource);
		}
		after_same = 0;
		if (index + 1U < validated->resources.count) {
			other = wb_vector_at(&validated->resources, index + 1U);
			after_same = uses_same_place(resource, other);
		}

		/* A resource alone at its place cannot collide. */
		if (before_same == 0 && after_same == 0)
			continue;
		if (before_same == 0)
			number++;
		address_of[validated->positions[resource->variable] - 1U] = number;
	}

	/* Each entry point, in the order of the source. */
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		edges = uses_search_run(validated, search, validated->positions[entry->function] - 1U);
		status = wgsl_validate_steps(validator, edges);
		if (status != 0)
			return status;

		/* Refuses the later of the two variables of the lowest address that collides. */
		collided = uses_collision(validator, address_of, addresses, search);
		if (collided != 0U) {
			token = validator->module->nodes[addresses[collided - 1U].second].token;
			status = wgsl_validate_refuse_token(validator, token, USES_SHARED_BINDING);
			return status;
		}
	}

	/* Succeeded: no entry point has two resources at one place. */
	return 0;
}

/*
 * The number of the lowest shared address that two of the reached variables
 * have, or 0; the two earliest of them are left in its addresses entry.
 */
static uint32_t
uses_collision(
	const struct wgsl_validator *validator,
	const uint32_t *address_of,
	struct uses_address *addresses,
	const struct uses_search *search)
{
	const struct wgsl_declared *order;
	struct uses_address *address;
	uint32_t number;
	uint32_t lowest;
	uint32_t node;
	uint32_t index;

	/* Keeps the two earliest variables of each address this search reaches. */
	order = validator->checked->names.order;
	lowest = 0;
	for (index = 0; index < search->count; index++) {
		number = address_of[search->reached[index]];
		if (number == 0U)
			continue;
		address = &addresses[number - 1U];
		node = order[search->reached[index]].node;
		if (address->number != search->number) {
			address->number = search->number;
			address->first = node;
			address->second = 0;
			continue;
		}

		/* A second variable at the address: the two collide. */
		if (node < address->first) {
			address->second = address->first;
			address->first = node;
		} else if (address->second == 0U || node < address->second) {
			address->second = node;
		}
		if (lowest == 0U || number < lowest)
			lowest = number;
	}

	/* Succeeded: the lowest colliding address is known. */
	return lowest;
}

/* Whether two resources have the same group and binding. */
static int
uses_same_place(
	const struct wgsl_resource *first,
	const struct wgsl_resource *second)
{
	/* Another group is another place. */
	if (first->group != second->group)
		return 0;

	/* So is another binding. */
	if (first->binding != second->binding)
		return 0;

	/* Succeeded: the two are at one place. */
	return 1;
}

/* Refuses variables of a function, or private variables of a shader, of more than the most bytes. */
static int
uses_sizes(
	struct wgsl_validator *validator)
{
	int status;

	/* The variables each function declares. */
	status = uses_function_sizes(validator);
	if (status != 0)
		return status;

	/* The private variables each shader uses. */
	status = uses_private_sizes(validator);
	if (status != 0)
		return status;

	/* Succeeded: no variables take too many bytes. */
	return 0;
}

/* Adds up the variables of each function, whether an entry point reaches it or not. */
static int
uses_function_sizes(
	struct wgsl_validator *validator)
{
	const struct wgsl_declared *declared;
	const struct wgsl_node *nodes;
	uint64_t bytes;
	uint32_t place;
	uint32_t node;
	int status;

	/* Every declaration that is a function. */
	nodes = validator->module->nodes;
	for (place = 0; place < validator->checked->names.order_count; place++) {
		declared = &validator->checked->names.order[place];
		if (nodes[declared->node].kind != WGSL_NODE_FUNCTION)
			continue;

		/* The variables of its body, in the order of the source. */
		bytes = 0;
		for (node = declared->start; node <= declared->node; node++) {
			if (nodes[node].kind != WGSL_NODE_VAR)
				continue;
			bytes += uses_variable_bytes(validator->checked, node, WGSL_SPACE_FUNCTION);
			if (bytes > USES_MOST_BYTES) {
				status = wgsl_validate_refuse_token(validator, nodes[node].token, USES_FUNCTION_BYTES);
				return status;
			}
		}
	}

	/* Succeeded: every function's variables are within the limit. */
	return 0;
}

/* Adds up the private variables each shader uses, when all of the module's together are over the limit. */
static int
uses_private_sizes(
	struct wgsl_validator *validator)
{
	const struct wgsl_node *nodes;
	struct uses_search search;
	uint64_t bytes;
	uint32_t node;
	int status;

	/* Almost always all of the module's private variables fit, and there is nothing to search. */
	nodes = validator->module->nodes;
	bytes = 0;
	for (node = nodes[validator->module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_VAR)
			continue;
		bytes += uses_variable_bytes(validator->checked, node, WGSL_SPACE_PRIVATE);
	}
	if (bytes <= USES_MOST_BYTES)
		return 0;

	/* The search of each entry point. */
	status = uses_search_make(&search, validator->checked->names.order_count);
	if (status != 0)
		return status;

	/* Looks for a shader that uses too much, then frees what the looking needed. */
	status = uses_private_run(validator, &search);
	uses_search_release(&search);
	if (status != 0)
		return status;

	/* Succeeded: each shader's private variables are within the limit. */
	return 0;
}

/* Adds up the private variables each entry point reaches. */
static int
uses_private_run(
	struct wgsl_validator *validator,
	struct uses_search *search)
{
	const struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct wgsl_node *nodes;
	uint64_t bytes;
	uint32_t edges;
	uint32_t count;
	uint32_t place;
	uint32_t node;
	size_t index;
	int status;

	/* Each entry point, in the order of the source. */
	validated = validator->validated;
	nodes = validator->module->nodes;
	count = validator->checked->names.order_count;
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		edges = uses_search_run(validated, search, validated->positions[entry->function] - 1U);

		/* The search and the walk over the declarations below are counted work. */
		status = wgsl_validate_steps(validator, edges);
		if (status != 0)
			return status;
		status = wgsl_validate_steps(validator, count);
		if (status != 0)
			return status;

		/* The declarations of the module stand in the order of the source. */
		bytes = 0;
		for (node = nodes[validator->module->root].b; node != 0U; node = nodes[node].next) {
			if (nodes[node].kind != WGSL_NODE_VAR)
				continue;
			place = validated->positions[node] - 1U;
			if (search->seen[place] != search->number)
				continue;

			/* Refuses the variable that takes the shader over the limit. */
			bytes += uses_variable_bytes(validator->checked, node, WGSL_SPACE_PRIVATE);
			if (bytes > USES_MOST_BYTES) {
				status = wgsl_validate_refuse_token(validator, nodes[node].token, USES_PRIVATE_BYTES);
				return status;
			}
		}
	}

	/* Succeeded: no shader's private variables are over the limit. */
	return 0;
}

/* The bytes of what a variable holds, or 0 when it is not in the address space. */
static uint32_t
uses_variable_bytes(
	const struct wgsl_checked *checked,
	uint32_t node,
	uint32_t space)
{
	const struct wgsl_type *view;
	const struct wgsl_type *store;

	/* A variable's type is a reference to what it holds, in an address space. */
	view = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (view->kind != WGSL_TYPE_REFERENCE || view->count != space)
		return 0;

	/* What it holds. */
	store = wgsl_type_at(&checked->types, view->element);

	/* Succeeded: the bytes are the size of what it holds. */
	return store->size;
}
