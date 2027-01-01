/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Resolving the names of a WGSL module and ordering its declarations.
 *
 * The declarations of the module are seen everywhere, so they are all noted
 * first.  A name is then looked up among the names bound in the function
 * being walked, then among the module's, then among the predeclared ones.
 * The nodes of a tree stand in the order they were read, so it is enough to
 * resolve every NAME up to a node just before a name is bound at it, and just
 * before a scope is closed at it: every name in between sees what is bound
 * at that place.  Statements recurse through blocks only, whose depth the
 * parser bounds.  Last, a depth first walk without recursion gives the order
 * in which each declaration follows all it depends on, and finds the cycles.
 */

#include "wgsl/names.h"
#include "wgsl/internal.h"
#include "base/base.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The colours of a declaration while the order is made. */
enum names_colour {
	NAMES_WHITE,		/* not met yet */
	NAMES_GREY,		/* met, and what it depends on is being walked */
	NAMES_BLACK		/* in the order */
};

/* One name bound inside a function, and what it hides until it is unbound. */
struct names_binding {
	uint32_t symbol;	/* the number of its spelling */
	uint32_t node;		/* the declaration it names */
	uint32_t hidden;	/* the binding of the same spelling it hides, plus 1, or 0 */
	uint32_t depth;		/* the scope it was bound in */
};

/* One resolution of a module's names. */
struct names_resolver {
	const struct wgsl_module *module;
	struct wgsl_names *names;
	struct wgsl_error *error;
	struct wgsl_declared *declared;	/* the declarations and CONST_ASSERTs, in the order written */
	uint32_t declared_count;
	uint32_t *global;		/* by symbol: the module's declaration of it, plus 1, or 0 */
	uint32_t *local;		/* by symbol: the binding of it, plus 1, or 0 */
	uint32_t *predeclared;		/* by symbol: the predeclared object of its spelling, or 0 */
	struct wb_vector bindings;	/* the stack of struct names_binding */
	uint32_t depth;			/* the scope being walked; 0 is the module */
	uint32_t cursor;		/* the first node not resolved yet */
};

/* The state of the walk that orders the declarations. */
struct names_walk {
	uint8_t *colour;	/* by declaration: enum names_colour */
	uint32_t *next;		/* by declaration: the next of its nodes to look at */
	uint32_t *stack;	/* the grey declarations, the last on top */
	uint32_t depth;
};

static int names_run(struct names_resolver *resolver);
static int names_suffixes(struct names_resolver *resolver);
static int names_declarations(struct names_resolver *resolver);
static int names_tables(struct names_resolver *resolver, const uint32_t *representatives);
static int names_globals(struct names_resolver *resolver);
static int names_declaration(struct names_resolver *resolver, uint32_t node);
static int names_function(struct names_resolver *resolver, uint32_t node);
static int names_statements(struct names_resolver *resolver, uint32_t first);
static int names_statement(struct names_resolver *resolver, uint32_t node);
static int names_block(struct names_resolver *resolver, uint32_t node);
static int names_loop(struct names_resolver *resolver, uint32_t node);
static int names_for(struct names_resolver *resolver, uint32_t node);
static int names_flush(struct names_resolver *resolver, uint32_t node);
static int names_resolve(struct names_resolver *resolver, uint32_t node);
static int names_bind(struct names_resolver *resolver, uint32_t node);
static int names_close(struct names_resolver *resolver, uint32_t node);
static int names_order(struct names_resolver *resolver);
static int names_order_walk(struct names_resolver *resolver, struct names_walk *walk);
static int names_order_advance(struct names_resolver *resolver, struct names_walk *walk, uint32_t current, uint32_t *found);
static uint32_t names_global_of(const struct names_resolver *resolver, uint32_t node);
static void names_refuse(struct names_resolver *resolver, uint32_t token, const char *text);

/*
 * Resolves the names of a module.
 *
 * Gives 0 and the meaning of the names, to be freed with wgsl_names_free;
 * EINVAL with the place and the text of the first thing that is wrong in
 * *error; or ENOMEM.  On a failure *names is all zero and holds nothing.
 */
int
wgsl_names_resolve(
	const struct wgsl_module *module,
	struct wgsl_names *names,
	struct wgsl_error *error)
{
	struct names_resolver resolver;
	int status;

	/* Nothing is held yet. */
	memset(names, 0, sizeof(*names));
	memset(&resolver, 0, sizeof(resolver));
	resolver.module = module;
	resolver.names = names;
	resolver.error = error;
	wb_vector_init(&resolver.bindings, sizeof(struct names_binding));

	/* Resolves; what only the resolution needs is freed either way. */
	status = names_run(&resolver);
	free(resolver.declared);
	free(resolver.global);
	free(resolver.local);
	free(resolver.predeclared);
	wb_vector_release(&resolver.bindings);
	if (status != 0) {
		wgsl_names_free(names);
		return status;
	}

	/* Succeeded: the caller owns the meaning of the names. */
	return 0;
}

/*
 * Frees what the names of a module mean and leaves it all zero.
 */
void
wgsl_names_free(
	struct wgsl_names *names)
{
	/* The three arrays go together. */
	free(names->symbols);
	free(names->targets);
	free(names->order);
	memset(names, 0, sizeof(*names));
}

/* Does the steps of the resolution in the order in which their errors are told. */
static int
names_run(
	struct names_resolver *resolver)
{
	const struct wgsl_module *module;
	uint32_t *representatives;
	uint32_t index;
	int status;

	/* The extensions asked for come first, since they are at the head of the source. */
	module = resolver->module;
	status = wgsl_directives_check(module, resolver->error);
	if (status != 0)
		return status;

	/* A number of a type that needs an extension is refused next. */
	status = names_suffixes(resolver);
	if (status != 0)
		return status;

	/* Numbers the spellings, then notes the declarations and what each spelling means. */
	status = wgsl_symbols_read(module, &resolver->names->symbols, &representatives, &resolver->names->symbol_count);
	if (status != 0)
		return status;
	status = names_declarations(resolver);
	if (status != 0) {
		free(representatives);
		return status;
	}
	status = names_tables(resolver, representatives);
	free(representatives);
	if (status != 0)
		return status;
	status = names_globals(resolver);
	if (status != 0)
		return status;

	/* Resolves the names of each declaration in the order they are written. */
	for (index = 0; index < resolver->declared_count; index++) {
		status = names_declaration(resolver, resolver->declared[index].node);
		if (status != 0)
			return status;
	}

	/* Orders the declarations by what they depend on. */
	status = names_order(resolver);
	if (status != 0)
		return status;

	/* Succeeded: every name has a meaning and every declaration its place. */
	return 0;
}

/* Refuses the first number with the suffix of f16. */
static int
names_suffixes(
	struct names_resolver *resolver)
{
	const struct wgsl_token *token;
	uint32_t index;

	/* Looks at each number token. */
	for (index = 0; index < resolver->module->token_count; index++) {
		token = &resolver->module->tokens[index];
		if (token->kind != WGSL_TOKEN_INTEGER && token->kind != WGSL_TOKEN_FLOAT)
			continue;
		if (token->suffix != WGSL_SUFFIX_H)
			continue;
		names_refuse(resolver, index, "the suffix h needs the extension f16, which is not available");
		return EINVAL;
	}

	/* Succeeded: no number needs an extension. */
	return 0;
}

/* Lists the module's declarations with the range of nodes each is made of. */
static int
names_declarations(
	struct names_resolver *resolver)
{
	const struct wgsl_node *nodes;
	uint32_t directive;
	uint32_t node;
	uint32_t count;
	uint32_t start;
	uint32_t index;

	/* Counts the declarations. */
	nodes = resolver->module->nodes;
	count = 0;
	for (node = nodes[resolver->module->root].b; node != 0; node = nodes[node].next)
		count++;
	resolver->declared = calloc((size_t)count + 1U, sizeof(*resolver->declared));
	if (resolver->declared == NULL)
		return ENOMEM;
	resolver->declared_count = count;

	/* The nodes of the first declaration begin after those of the last directive; node 0 is none. */
	start = 1U;
	for (directive = nodes[resolver->module->root].a; directive != 0; directive = nodes[directive].next)
		start = directive + 1U;

	/* Each declaration's nodes follow those of the one before it. */
	index = 0;
	for (node = nodes[resolver->module->root].b; node != 0; node = nodes[node].next) {
		resolver->declared[index].node = node;
		resolver->declared[index].start = start;
		start = node + 1U;
		index++;
	}
	resolver->cursor = 1U;
	if (count > 0)
		resolver->cursor = resolver->declared[0].start;

	/* Succeeded: the declarations are listed. */
	return 0;
}

/* Makes the arrays that look a spelling up by its number, and the ones the caller is given. */
static int
names_tables(
	struct names_resolver *resolver,
	const uint32_t *representatives)
{
	const struct wgsl_predeclared_name *row;
	uint32_t symbol;
	uint32_t number;
	size_t symbols;

	/* One entry for each spelling in each array, and for each node its target. */
	symbols = resolver->names->symbol_count;
	resolver->global = calloc(symbols, sizeof(*resolver->global));
	if (resolver->global == NULL)
		return ENOMEM;
	resolver->local = calloc(symbols, sizeof(*resolver->local));
	if (resolver->local == NULL)
		return ENOMEM;
	resolver->predeclared = calloc(symbols, sizeof(*resolver->predeclared));
	if (resolver->predeclared == NULL)
		return ENOMEM;
	resolver->names->targets = calloc(resolver->module->node_count, sizeof(*resolver->names->targets));
	if (resolver->names->targets == NULL)
		return ENOMEM;

	/* Finds once which of the module's spellings a predeclared object has. */
	for (number = 1U; number < WGSL_PREDECLARED_COUNT; number++) {
		row = wgsl_predeclared_at(number);
		symbol = wgsl_symbol_find(resolver->module, representatives, resolver->names->symbol_count, row->name);
		if (symbol != 0)
			resolver->predeclared[symbol] = number;
	}

	/* Succeeded: a name is now found by one read of an array. */
	return 0;
}

/* Notes what each declaration of the module names, refusing a second of one name. */
static int
names_globals(
	struct names_resolver *resolver)
{
	const struct wgsl_node *node;
	uint32_t index;
	uint32_t symbol;

	/* A constant assertion names nothing. */
	for (index = 0; index < resolver->declared_count; index++) {
		node = &resolver->module->nodes[resolver->declared[index].node];
		if (node->kind == WGSL_NODE_CONST_ASSERT)
			continue;

		/* The later of two declarations of a name is the one refused. */
		symbol = resolver->names->symbols[node->token];
		if (resolver->global[symbol] != 0) {
			names_refuse(resolver, node->token, "the name is already declared in this scope");
			return EINVAL;
		}
		resolver->global[symbol] = index + 1U;
	}

	/* Succeeded: every declaration can be found by its name. */
	return 0;
}

/* Resolves the names of one declaration of the module. */
static int
names_declaration(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *declaration;
	int status;

	/* A function has scopes of its own; anything else sees the module's names only. */
	declaration = &resolver->module->nodes[node];
	if (declaration->kind == WGSL_NODE_FUNCTION)
		status = names_function(resolver, node);
	else
		status = names_flush(resolver, node);

	/* Its first wrong name ends the resolution. */
	if (status != 0)
		return status;

	/* Succeeded: its names are resolved. */
	return 0;
}

/*
 * Resolves the names of a function.
 *
 * The attributes, the types of the parameters and the result see the module's
 * names only; the parameters are bound for the body, whose own declarations
 * end where the parameters do.
 */
static int
names_function(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t parameter;
	uint32_t last;
	int status;

	/* The last node before the body is the result, or the last parameter. */
	nodes = resolver->module->nodes;
	last = nodes[node].b;
	if (last == 0) {
		for (parameter = nodes[node].a; parameter != 0; parameter = nodes[parameter].next)
			last = parameter;
	}
	if (last != 0) {
		status = names_flush(resolver, last);
		if (status != 0)
			return status;
	}

	/* Binds the parameters in the scope the body shares. */
	resolver->depth++;
	for (parameter = nodes[node].a; parameter != 0; parameter = nodes[parameter].next) {
		status = names_bind(resolver, parameter);
		if (status != 0)
			return status;
	}

	/* The body's statements are walked in that scope, without one of their own. */
	status = names_statements(resolver, nodes[nodes[node].c].a);
	if (status != 0)
		return status;
	status = names_close(resolver, node);
	if (status != 0)
		return status;

	/* Succeeded: the function's names are resolved. */
	return 0;
}

/* Walks a list of statements. */
static int
names_statements(
	struct names_resolver *resolver,
	uint32_t first)
{
	uint32_t node;
	int status;

	/* Takes each statement in turn. */
	for (node = first; node != 0; node = resolver->module->nodes[node].next) {
		status = names_statement(resolver, node);
		if (status != 0)
			return status;
	}

	/* Succeeded: the statements are walked. */
	return 0;
}

/*
 * Walks one statement.  A statement that binds no name and has no block needs
 * nothing here: its names are resolved by the next flush.
 */
static int
names_statement(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t branch;
	uint32_t clause;
	int status;

	/* The kind says what names it binds and what blocks it has. */
	nodes = resolver->module->nodes;
	status = 0;
	switch (nodes[node].kind) {
	case WGSL_NODE_BLOCK:
		status = names_block(resolver, node);
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_LET:
	case WGSL_NODE_VAR:
		status = names_bind(resolver, node);
		break;
	case WGSL_NODE_IF:
		for (branch = nodes[node].a; branch != 0 && status == 0; branch = nodes[branch].next) {
			status = names_block(resolver, nodes[branch].b);
		}
		break;
	case WGSL_NODE_SWITCH:
		for (clause = nodes[nodes[node].b].a; clause != 0 && status == 0; clause = nodes[clause].next) {
			status = names_block(resolver, nodes[clause].b);
		}
		break;
	case WGSL_NODE_LOOP:
		status = names_loop(resolver, node);
		break;
	case WGSL_NODE_FOR:
		status = names_for(resolver, node);
		break;
	case WGSL_NODE_WHILE:
		status = names_block(resolver, nodes[node].b);
		break;
	default:
		break;
	}

	/* A wrong name below the statement ends the walk. */
	if (status != 0)
		return status;

	/* Succeeded: the statement is walked. */
	return 0;
}

/* Walks a block in a scope of its own. */
static int
names_block(
	struct names_resolver *resolver,
	uint32_t node)
{
	int status;

	/* What the block declares ends with it. */
	resolver->depth++;
	status = names_statements(resolver, resolver->module->nodes[node].a);
	if (status != 0)
		return status;
	status = names_close(resolver, node);
	if (status != 0)
		return status;

	/* Succeeded: the block is walked. */
	return 0;
}

/* Walks a loop, whose continuing block sees the declarations of its body. */
static int
names_loop(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t body;
	uint32_t continuing;
	int status;

	/* The body and then the continuing block, a scope inside the body's. */
	nodes = resolver->module->nodes;
	body = nodes[node].a;
	continuing = nodes[node].b;
	resolver->depth++;
	status = names_statements(resolver, nodes[body].a);
	if (status != 0)
		return status;
	if (continuing != 0) {
		status = names_block(resolver, continuing);
		if (status != 0)
			return status;
	}
	status = names_close(resolver, body);
	if (status != 0)
		return status;

	/* Succeeded: the loop is walked. */
	return 0;
}

/* Walks a for, whose body is a scope inside the one of its initializer's name. */
static int
names_for(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t initializer;
	uint16_t kind;
	int status;

	/* A declaration before the first ';' is bound for the rest of the statement. */
	nodes = resolver->module->nodes;
	initializer = nodes[node].a;
	resolver->depth++;
	if (initializer != 0) {
		kind = nodes[initializer].kind;
		if (kind == WGSL_NODE_CONST || kind == WGSL_NODE_LET || kind == WGSL_NODE_VAR) {
			status = names_bind(resolver, initializer);
			if (status != 0)
				return status;
		}
	}

	/*
	 * The body is a block of its own, so it may hide the initializer's name;
	 * the condition and the update stand before it and are resolved first.
	 */
	status = names_block(resolver, nodes[node].d);
	if (status != 0)
		return status;
	status = names_close(resolver, node);
	if (status != 0)
		return status;

	/* Succeeded: the for is walked. */
	return 0;
}

/* Resolves every NAME from the cursor up to a node, in the scope being walked. */
static int
names_flush(
	struct names_resolver *resolver,
	uint32_t node)
{
	uint32_t index;
	int status;

	/* The nodes before the cursor are resolved already. */
	while (resolver->cursor <= node) {
		index = resolver->cursor;
		resolver->cursor++;
		if (resolver->module->nodes[index].kind != WGSL_NODE_NAME)
			continue;
		status = names_resolve(resolver, index);
		if (status != 0)
			return status;
	}

	/* Succeeded: the names up to the node are resolved. */
	return 0;
}

/* Finds what one NAME denotes: the nearest binding, the module, or what is predeclared. */
static int
names_resolve(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_predeclared_name *row;
	const struct names_binding *binding;
	const char *text;
	uint32_t token;
	uint32_t symbol;
	uint32_t number;

	/* A binding inside the function hides the module's and the predeclared names. */
	token = resolver->module->nodes[node].token;
	symbol = resolver->names->symbols[token];
	if (resolver->local[symbol] != 0) {
		binding = wb_vector_at(&resolver->bindings, resolver->local[symbol] - 1U);
		resolver->names->targets[node] = binding->node;
		return 0;
	}

	/* A declaration of the module hides a predeclared name. */
	if (resolver->global[symbol] != 0) {
		resolver->names->targets[node] = resolver->declared[resolver->global[symbol] - 1U].node;
		return 0;
	}

	/* A predeclared name may need an extension the shader cannot have. */
	number = resolver->predeclared[symbol];
	if (number != 0) {
		row = wgsl_predeclared_at(number);
		if (row->need != WGSL_NEED_NONE) {
			text = wgsl_need_text(row->need);
			names_refuse(resolver, token, text);
			return EINVAL;
		}
		resolver->names->targets[node] = WGSL_TARGET_PREDECLARED | number;
		return 0;
	}

	/* Nothing has this name here. */
	names_refuse(resolver, token, "this name is not declared");
	return EINVAL;
}

/* Binds the name of a declaration inside a function, from the end of the declaration on. */
static int
names_bind(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct names_binding *older;
	struct names_binding binding;
	uint32_t token;
	uint32_t symbol;
	int status;

	/* The names of the declaration itself do not see it. */
	status = names_flush(resolver, node);
	if (status != 0)
		return status;

	/* Two declarations of one name may not end at the same place. */
	token = resolver->module->nodes[node].token;
	symbol = resolver->names->symbols[token];
	if (resolver->local[symbol] != 0) {
		older = wb_vector_at(&resolver->bindings, resolver->local[symbol] - 1U);
		if (older->depth == resolver->depth) {
			names_refuse(resolver, token, "the name is already declared in this scope");
			return EINVAL;
		}
	}

	/* Puts the binding on the stack and keeps what it hides. */
	binding.symbol = symbol;
	binding.node = node;
	binding.hidden = resolver->local[symbol];
	binding.depth = resolver->depth;
	status = wb_vector_push(&resolver->bindings, &binding);
	if (status != 0)
		return status;
	resolver->local[symbol] = (uint32_t)resolver->bindings.count;

	/* Succeeded: later names see it. */
	return 0;
}

/* Resolves the names up to the node that ends a scope and unbinds what the scope declared. */
static int
names_close(
	struct names_resolver *resolver,
	uint32_t node)
{
	const struct names_binding *top;
	int status;

	/* The names in the scope still see what it declared. */
	status = names_flush(resolver, node);
	if (status != 0)
		return status;

	/* Unbinds them, the last first, giving back what each one hid. */
	while (resolver->bindings.count > 0) {
		top = wb_vector_at(&resolver->bindings, resolver->bindings.count - 1U);
		if (top->depth != resolver->depth)
			break;
		resolver->local[top->symbol] = top->hidden;
		wb_vector_pop(&resolver->bindings);
	}
	resolver->depth--;

	/* Succeeded: the scope is closed. */
	return 0;
}

/* Puts the declarations in order, each after all it depends on. */
static int
names_order(
	struct names_resolver *resolver)
{
	struct names_walk walk;
	size_t count;
	int status;

	/* The walk keeps a colour, a place and a stack entry for each declaration. */
	count = (size_t)resolver->declared_count + 1U;
	memset(&walk, 0, sizeof(walk));
	status = ENOMEM;
	walk.colour = calloc(count, sizeof(*walk.colour));
	if (walk.colour == NULL)
		goto out;
	walk.next = calloc(count, sizeof(*walk.next));
	if (walk.next == NULL)
		goto out;
	walk.stack = calloc(count, sizeof(*walk.stack));
	if (walk.stack == NULL)
		goto out;

	/* The order is the caller's to free. */
	resolver->names->order = calloc(count, sizeof(*resolver->names->order));
	if (resolver->names->order == NULL)
		goto out;
	status = names_order_walk(resolver, &walk);

out:
	/* The walk's arrays are its own. */
	free(walk.colour);
	free(walk.next);
	free(walk.stack);
	if (status != 0)
		return status;

	/* Succeeded: the order is made. */
	return 0;
}

/* Walks what each declaration depends on, depth first and without recursion. */
static int
names_order_walk(
	struct names_resolver *resolver,
	struct names_walk *walk)
{
	uint32_t first;
	uint32_t current;
	uint32_t found;
	int status;

	/* Starts from each declaration in the order written. */
	for (first = 0; first < resolver->declared_count; first++) {
		if (walk->colour[first] != NAMES_WHITE)
			continue;
		walk->colour[first] = NAMES_GREY;
		walk->next[first] = resolver->declared[first].start;
		walk->stack[0] = first;
		walk->depth = 1U;

		/* The declaration on top goes to the order once all it names is there. */
		while (walk->depth > 0) {
			current = walk->stack[walk->depth - 1U];
			status = names_order_advance(resolver, walk, current, &found);
			if (status != 0)
				return status;
			if (found != 0) {
				walk->colour[found - 1U] = NAMES_GREY;
				walk->next[found - 1U] = resolver->declared[found - 1U].start;
				walk->stack[walk->depth] = found - 1U;
				walk->depth++;
				continue;
			}
			walk->colour[current] = NAMES_BLACK;
			resolver->names->order[resolver->names->order_count] = resolver->declared[current];
			resolver->names->order_count++;
			walk->depth--;
		}
	}

	/* Succeeded: every declaration is in the order. */
	return 0;
}

/*
 * Looks through the nodes of a declaration from where it stopped for a name of
 * a declaration not in the order yet.  *found is that declaration plus 1, or 0
 * when the nodes are used up.  A name of a declaration already met and not yet
 * in the order closes a cycle.
 */
static int
names_order_advance(
	struct names_resolver *resolver,
	struct names_walk *walk,
	uint32_t current,
	uint32_t *found)
{
	uint32_t node;
	uint32_t global;

	/* Each node is looked at once in the whole walk. */
	*found = 0;
	while (walk->next[current] <= resolver->declared[current].node) {
		node = walk->next[current];
		walk->next[current]++;
		global = names_global_of(resolver, node);
		if (global == 0)
			continue;
		if (walk->colour[global - 1U] == NAMES_GREY) {
			names_refuse(resolver, resolver->module->nodes[node].token, "the declaration depends on itself");
			return EINVAL;
		}
		if (walk->colour[global - 1U] == NAMES_WHITE) {
			*found = global;
			return 0;
		}
	}

	/* Succeeded: nothing is left to wait for. */
	return 0;
}

/* The declaration of the module a node names, plus 1, or 0 for any other node. */
static uint32_t
names_global_of(
	const struct names_resolver *resolver,
	uint32_t node)
{
	const struct wgsl_node *name;
	uint32_t global;

	/* Only a NAME can depend on a declaration. */
	name = &resolver->module->nodes[node];
	if (name->kind != WGSL_NODE_NAME)
		return 0;
	global = resolver->global[resolver->names->symbols[name->token]];
	if (global == 0)
		return 0;

	/* A name bound inside a function may hide the declaration of its spelling. */
	if (resolver->declared[global - 1U].node != resolver->names->targets[node])
		return 0;

	/* Succeeded: it names the module's declaration. */
	return global;
}

/* Records an error about one token. */
static void
names_refuse(
	struct names_resolver *resolver,
	uint32_t token,
	const char *text)
{
	const struct wgsl_token *found;

	/* The error covers the token. */
	found = &resolver->module->tokens[token];
	wgsl_error_set(resolver->error, found->offset, found->length, text);
}
