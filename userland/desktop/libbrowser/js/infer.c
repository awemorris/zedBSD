/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names a call stack shows for anonymous functions (V8's inferred
 * names): a walk over one function's body, in source order, before its
 * code is written, that gives each anonymous function expression and class
 * expression in it the name of what it is assigned to, as V8's parser does
 * (its FuncNameInferrer):
 *
 * - A stack of names: an identifier pushes its name (a variable name), a
 *   property access its key (a literal name; "prototype" is left out, a
 *   computed key that is no string is "<computed>"), an object literal's
 *   property its key, and a declarator its name.  Each assignment
 *   expression (an argument, an element, a branch, what parentheses hold)
 *   takes back what it pushed when it ends.
 * - A list of the functions waiting for a name: an anonymous function or
 *   class expression joins it where it ends, unless it starts right after
 *   a parenthesis (likely called at once).  A call takes off the last one.
 * - An assignment with =, &&=, ||= or ??=, a declarator of a name and an
 *   object literal's property give every waiting function the names on
 *   the stack joined with dots (a variable name followed by another is
 *   left out), unless the value is a call or a new, which takes off the
 *   last one instead.
 *
 * A function's body starts with an empty stack, or one with the function's
 * own name when it starts with a capital letter (a constructor's methods).
 * The names are kept in the function nodes (js_function_inferred_name).
 */

#include "js/compile.h"

#include <stdlib.h>
#include <string.h>

/* The longest name kept, in units. */
#define INFER_NAME_MAX		1024U

/* The kinds of name on the stack. */
#define INFER_VARIABLE		0
#define INFER_LITERAL		1
#define INFER_ENCLOSING		2

/* One name on the stack. */
struct infer_name {
	const uint16_t *text;
	size_t length;
	int kind;
};

/* The walk's state: the stack of names, the functions waiting, and whether memory ran out (then nothing more is named). */
struct infer {
	struct wb_arena *arena;
	struct wb_vector names;
	struct wb_vector waiting;
	int failed;
};

static const uint16_t infer_prototype[] = { 'p', 'r', 'o', 't', 'o', 't', 'y', 'p', 'e' };
static const uint16_t infer_computed[] = { '<', 'c', 'o', 'm', 'p', 'u', 't', 'e', 'd', '>' };

static void infer_statements(struct infer *infer, struct js_node *list);
static void infer_statement(struct infer *infer, struct js_node *node);
static void infer_expression(struct infer *infer, struct js_node *node);
static void infer_walk(struct infer *infer, struct js_node *node);

/* Pushes a name. */
static void
infer_push(
	struct infer *infer,
	const uint16_t *text,
	size_t length,
	int kind)
{
	struct infer_name name;

	/* A prototype key says nothing. */
	if (kind == INFER_LITERAL && length == sizeof(infer_prototype) / sizeof(infer_prototype[0]) &&
	    memcmp(text, infer_prototype, sizeof(infer_prototype)) == 0)
		return;
	name.text = text;
	name.length = length;
	name.kind = kind;
	if (wb_vector_push(&infer->names, &name) != 0)
		infer->failed = 1;
}

/* Puts a function on the list of those waiting for a name. */
static void
infer_wait(
	struct infer *infer,
	struct js_node *function)
{
	if (wb_vector_push(&infer->waiting, &function) != 0)
		infer->failed = 1;
}

/* Takes the last waiting function off the list (a call's or a new's value is not the function). */
static void
infer_drop_last(
	struct infer *infer)
{
	if (infer->waiting.count != 0U)
		wb_vector_pop(&infer->waiting);
}

/* Gives every waiting function the names on the stack, joined with dots. */
static void
infer_name_waiting(
	struct infer *infer)
{
	struct infer_name *name;
	struct infer_name *next;
	struct js_node **function;
	uint16_t *block;
	size_t length;
	size_t index;
	size_t at;

	/* Nothing waits. */
	if (infer->waiting.count == 0U)
		return;

	/* The length: each name but a variable name followed by another, with a dot between. */
	length = 0;
	for (index = 0; index < infer->names.count; index++) {
		name = wb_vector_at(&infer->names, index);
		if (index + 1U < infer->names.count) {
			next = wb_vector_at(&infer->names, index + 1U);
			if (name->kind == INFER_VARIABLE && next->kind == INFER_VARIABLE)
				continue;
		}
		if (length != 0U)
			length++;
		length += name->length;
	}
	if (length > INFER_NAME_MAX)
		length = INFER_NAME_MAX;

	/* The name, after its length in two units, in the arena. */
	block = NULL;
	if (length != 0U && !infer->failed) {
		block = wb_arena_alloc(infer->arena, (length + 2U) * sizeof(uint16_t));
		if (block == NULL)
			infer->failed = 1;
	}
	if (block != NULL) {
		block[0] = (uint16_t)(length & 0xffffU);
		block[1] = (uint16_t)(length >> 16);
		at = 0;
		for (index = 0; index < infer->names.count && at < length; index++) {
			name = wb_vector_at(&infer->names, index);
			if (index + 1U < infer->names.count) {
				next = wb_vector_at(&infer->names, index + 1U);
				if (name->kind == INFER_VARIABLE && next->kind == INFER_VARIABLE)
					continue;
			}
			if (at != 0U)
				block[2U + at++] = '.';
			if (name->length > length - at) {
				memcpy(block + 2U + at, name->text, (length - at) * sizeof(uint16_t));
				at = length;
				break;
			}
			memcpy(block + 2U + at, name->text, name->length * sizeof(uint16_t));
			at += name->length;
		}
	}

	/* Each waiting function takes it (an empty stack names nothing). */
	for (index = 0; index < infer->waiting.count; index++) {
		function = wb_vector_at(&infer->waiting, index);
		if (block != NULL)
			js_function_set_inferred_name(*function, block);
	}
	wb_vector_clear(&infer->waiting);
}

/* Tells whether a string is an array index (a canonical numeral below 2^32 - 1). */
static int
infer_is_index(
	const uint16_t *text,
	size_t length)
{
	uint64_t value;
	size_t index;

	/* Digits, no leading zero but for "0" itself. */
	if (length == 0U || length > 10U || (text[0] == '0' && length != 1U))
		return 0;
	value = 0;
	for (index = 0; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return 0;
		value = value * 10U + (uint64_t)(text[index] - '0');
	}
	return value < 0xffffffffULL;
}

/* Pushes the name of an object literal's key: a word's, a string's, or a number's numeral (a computed key pushes nothing). */
static void
infer_push_key(
	struct infer *infer,
	const struct js_node *key)
{
	struct wb_buffer text;
	uint16_t *units;
	size_t length;
	size_t index;

	/* A word or a string. */
	if (key->kind == JS_NODE_IDENTIFIER || key->kind == JS_NODE_STRING) {
		infer_push(infer, key->text, key->text_length, INFER_LITERAL);
		return;
	}
	if (key->kind != JS_NODE_NUMBER)
		return;

	/* A number's numeral, in the arena. */
	wb_buffer_init(&text);
	if (vm_number_to_text(key->number, 10, &text) != 0) {
		wb_buffer_release(&text);
		infer->failed = 1;
		return;
	}
	length = text.length;
	units = wb_arena_alloc(infer->arena, (length + 1U) * sizeof(uint16_t));
	if (units == NULL) {
		wb_buffer_release(&text);
		infer->failed = 1;
		return;
	}
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)wb_buffer_string(&text)[index];
	wb_buffer_release(&text);
	infer_push(infer, units, length, INFER_LITERAL);
}

/* Pushes the name of a computed member's key: a string's (or a template's without substitutions) that is no array index, else "<computed>". */
static void
infer_push_member_key(
	struct infer *infer,
	const struct js_node *key)
{
	const struct js_node *part;

	/* A string. */
	if (key->kind == JS_NODE_STRING && !infer_is_index(key->text, key->text_length)) {
		infer_push(infer, key->text, key->text_length, INFER_LITERAL);
		return;
	}

	/* A template of one string. */
	part = key->first;
	if (key->kind == JS_NODE_TEMPLATE && part != NULL && part->next == NULL && part->kind == JS_NODE_TEMPLATE_STRING &&
	    (part->flags & JS_FLAG_INVALID_COOKED) == 0U && !infer_is_index(part->text, part->text_length)) {
		infer_push(infer, part->text, part->text_length, INFER_LITERAL);
		return;
	}

	/* Any other key. */
	infer_push(infer, infer_computed, sizeof(infer_computed) / sizeof(infer_computed[0]), INFER_LITERAL);
}

/* Tells whether an expression is a call or a new (in parentheses or not). */
static int
infer_is_call(
	const struct js_node *node)
{
	while (node != NULL && node->kind == JS_NODE_PARENTHESIZED)
		node = node->first;
	return node != NULL && (node->kind == JS_NODE_CALL || node->kind == JS_NODE_NEW);
}

/* Walks a pattern's defaults and computed keys (what it pushes is taken back). */
static void
infer_pattern(
	struct infer *infer,
	struct js_node *node)
{
	struct js_node *item;

	if (node == NULL)
		return;
	switch (node->kind) {
	case JS_NODE_ARRAY_PATTERN:
	case JS_NODE_OBJECT_PATTERN:
		for (item = node->first; item != NULL; item = item->next)
			infer_pattern(infer, item);
		break;
	case JS_NODE_PROPERTY:
		if ((node->flags & JS_FLAG_COMPUTED) != 0U)
			infer_expression(infer, node->first);
		infer_pattern(infer, node->second);
		break;
	case JS_NODE_ASSIGNMENT_PATTERN:
		infer_pattern(infer, node->first);
		infer_expression(infer, node->second);
		break;
	case JS_NODE_REST:
		infer_pattern(infer, node->first);
		break;
	default:
		infer_expression(infer, node);
		break;
	}
}

/* Walks an assignment expression: what it pushes is taken back where it ends. */
static void
infer_expression(
	struct infer *infer,
	struct js_node *node)
{
	size_t top;

	if (node == NULL)
		return;
	top = infer->names.count;
	infer_walk(infer, node);
	infer->names.count = top;
}

/* Walks an object literal: each property pushes its key and names what waits after its value. */
static void
infer_object(
	struct infer *infer,
	struct js_node *node)
{
	struct js_node *property;
	size_t top;

	for (property = node->first; property != NULL; property = property->next) {
		top = infer->names.count;
		if (property->kind != JS_NODE_PROPERTY) {
			infer_expression(infer, property);
		} else if (property->op == JS_PROPERTY_SPREAD) {
			infer_expression(infer, property->first);
		} else {
			/* The key, then the value (a method is a function of its own, named already). */
			if ((property->flags & JS_FLAG_COMPUTED) != 0U)
				infer_expression(infer, property->first);
			else
				infer_push_key(infer, property->first);
			if (property->op == JS_PROPERTY_INIT)
				infer_expression(infer, property->second);
			infer_name_waiting(infer);
		}
		infer->names.count = top;
	}
}

/* Walks a class: its heritage and computed keys; an anonymous one waits for a name (its constructor takes it). */
static void
infer_class(
	struct infer *infer,
	struct js_node *node,
	int expression)
{
	struct js_node *member;

	infer_expression(infer, node->first);
	for (member = node->second; member != NULL; member = member->next) {
		if ((member->kind == JS_NODE_METHOD || member->kind == JS_NODE_FIELD) && (member->flags & JS_FLAG_COMPUTED) != 0U)
			infer_expression(infer, member->first);
	}
	if (expression && node->text == NULL && node->third != NULL &&
	    (node->third->kind == JS_NODE_FUNCTION || node->third->kind == JS_NODE_FUNCTION_DECLARATION))
		infer_wait(infer, node->third);
}

/* Walks an expression without taking back what it pushes (an operand, a callee, a member's object). */
static void
infer_walk(
	struct infer *infer,
	struct js_node *node)
{
	struct js_node *item;
	size_t top;

	if (node == NULL || infer->failed)
		return;
	switch (node->kind) {
	case JS_NODE_IDENTIFIER:
		infer_push(infer, node->text, node->text_length, INFER_VARIABLE);
		break;
	case JS_NODE_MEMBER:
		infer_walk(infer, node->first);
		if ((node->flags & JS_FLAG_COMPUTED) != 0U) {
			infer_expression(infer, node->second);
			infer_push_member_key(infer, node->second);
		} else if (node->second != NULL && node->second->kind == JS_NODE_IDENTIFIER) {
			infer_push(infer, node->second->text, node->second->text_length, INFER_LITERAL);
		}
		break;
	case JS_NODE_CALL:
		infer_walk(infer, node->first);
		for (item = node->second; item != NULL; item = item->next)
			infer_expression(infer, item->kind == JS_NODE_SPREAD ? item->first : item);
		infer_drop_last(infer);
		break;
	case JS_NODE_NEW:
		infer_walk(infer, node->first);
		for (item = node->second; item != NULL; item = item->next)
			infer_expression(infer, item->kind == JS_NODE_SPREAD ? item->first : item);
		break;
	case JS_NODE_IMPORT_CALL:
		infer_expression(infer, node->first);
		infer_expression(infer, node->second);
		break;
	case JS_NODE_ASSIGN:
		top = infer->names.count;
		if (node->first != NULL && (node->first->kind == JS_NODE_ARRAY_PATTERN || node->first->kind == JS_NODE_OBJECT_PATTERN))
			infer_pattern(infer, node->first);
		else
			infer_walk(infer, node->first);
		infer_expression(infer, node->second);
		if (node->op == JS_P_ASSIGN || node->op == JS_P_AND_ASSIGN || node->op == JS_P_OR_ASSIGN || node->op == JS_P_NULLISH_ASSIGN) {
			if (infer_is_call(node->second))
				infer_drop_last(infer);
			else
				infer_name_waiting(infer);
		} else {
			infer_drop_last(infer);
		}
		infer->names.count = top;
		break;
	case JS_NODE_PARENTHESIZED:
		infer_expression(infer, node->first);
		break;
	case JS_NODE_SEQUENCE:
	case JS_NODE_ARRAY:
		for (item = node->first; item != NULL; item = item->next)
			infer_expression(infer, item->kind == JS_NODE_SPREAD ? item->first : item);
		break;
	case JS_NODE_CONDITIONAL:
		infer_walk(infer, node->first);
		infer_expression(infer, node->second);
		infer_expression(infer, node->third);
		break;
	case JS_NODE_BINARY:
	case JS_NODE_LOGICAL:
		infer_walk(infer, node->first);
		infer_walk(infer, node->second);
		break;
	case JS_NODE_UNARY:
	case JS_NODE_UPDATE:
	case JS_NODE_AWAIT:
	case JS_NODE_OPTIONAL_CHAIN:
		infer_walk(infer, node->first);
		break;
	case JS_NODE_SPREAD:
	case JS_NODE_YIELD:
		infer_expression(infer, node->first);
		break;
	case JS_NODE_TEMPLATE:
		for (item = node->first; item != NULL; item = item->next) {
			if (item->kind != JS_NODE_TEMPLATE_STRING)
				infer_expression(infer, item);
		}
		break;
	case JS_NODE_TAGGED_TEMPLATE:
		infer_walk(infer, node->first);
		infer_walk(infer, node->second);
		break;
	case JS_NODE_OBJECT:
		infer_object(infer, node);
		break;
	case JS_NODE_FUNCTION:
		/* Its body is walked when it is compiled; an anonymous one waits here, unless it is likely called at once. */
		if (node->text == NULL && (node->flags & JS_FLAG_EAGER) == 0U)
			infer_wait(infer, node);
		break;
	case JS_NODE_CLASS:
		infer_class(infer, node, 1);
		break;
	case JS_NODE_ARRAY_PATTERN:
	case JS_NODE_OBJECT_PATTERN:
	case JS_NODE_ASSIGNMENT_PATTERN:
	case JS_NODE_REST:
		infer_pattern(infer, node);
		break;
	default:
		break;
	}
}

/* Walks a declaration's declarators: a name's initializer names what waits for it. */
static void
infer_variables(
	struct infer *infer,
	struct js_node *node)
{
	struct js_node *declarator;
	size_t top;

	for (declarator = node->first; declarator != NULL; declarator = declarator->next) {
		top = infer->names.count;
		if (declarator->first != NULL && declarator->first->kind == JS_NODE_IDENTIFIER) {
			infer_push(infer, declarator->first->text, declarator->first->text_length, INFER_VARIABLE);
			infer_expression(infer, declarator->second);
			if (declarator->second != NULL) {
				if (infer_is_call(declarator->second))
					infer_drop_last(infer);
				else
					infer_name_waiting(infer);
			}
		} else {
			infer_pattern(infer, declarator->first);
			infer_expression(infer, declarator->second);
		}
		infer->names.count = top;
	}
}

/* Walks a statement; what waits unnamed at its end is not named later. */
static void
infer_statement(
	struct infer *infer,
	struct js_node *node)
{
	if (node == NULL || infer->failed)
		return;
	switch (node->kind) {
	case JS_NODE_VARIABLES:
		infer_variables(infer, node);
		break;
	case JS_NODE_CLASS_DECLARATION:
		infer_class(infer, node, 0);
		break;
	case JS_NODE_BLOCK:
	case JS_NODE_STATIC_BLOCK:
		infer_statements(infer, node->first);
		break;
	case JS_NODE_EXPRESSION_STATEMENT:
	case JS_NODE_RETURN:
	case JS_NODE_THROW:
		infer_expression(infer, node->first);
		break;
	case JS_NODE_IF:
		infer_expression(infer, node->first);
		infer_statement(infer, node->second);
		infer_statement(infer, node->third);
		break;
	case JS_NODE_FOR:
		if (node->first != NULL && node->first->kind == JS_NODE_VARIABLES)
			infer_variables(infer, node->first);
		else
			infer_expression(infer, node->first);
		infer_expression(infer, node->second);
		infer_expression(infer, node->third);
		infer_statement(infer, node->fourth);
		break;
	case JS_NODE_FOR_IN:
	case JS_NODE_FOR_OF:
		if (node->first != NULL && node->first->kind == JS_NODE_VARIABLES)
			infer_variables(infer, node->first);
		else
			infer_pattern(infer, node->first);
		infer_expression(infer, node->second);
		infer_statement(infer, node->fourth);
		break;
	case JS_NODE_WHILE:
	case JS_NODE_DO_WHILE:
	case JS_NODE_WITH:
		infer_expression(infer, node->first);
		infer_statement(infer, node->fourth);
		break;
	case JS_NODE_LABELED:
		infer_statement(infer, node->fourth);
		break;
	case JS_NODE_SWITCH:
		infer_expression(infer, node->first);
		for (node = node->second; node != NULL; node = node->next) {
			infer_expression(infer, node->first);
			infer_statements(infer, node->second);
		}
		break;
	case JS_NODE_TRY:
		infer_statement(infer, node->first);
		infer_pattern(infer, node->second);
		infer_statement(infer, node->third);
		infer_statement(infer, node->fourth);
		break;
	case JS_NODE_EXPORT:
		if (node->first == NULL || node->first->kind == JS_NODE_EXPORT_SPECIFIER)
			break;
		if (node->first->kind == JS_NODE_VARIABLES || node->first->kind == JS_NODE_CLASS_DECLARATION ||
		    node->first->kind == JS_NODE_FUNCTION_DECLARATION)
			infer_statement(infer, node->first);
		else
			infer_expression(infer, node->first);
		break;
	default:
		break;
	}
	wb_vector_clear(&infer->waiting);
}

/* Walks a list of statements. */
static void
infer_statements(
	struct infer *infer,
	struct js_node *list)
{
	for (; list != NULL && !infer->failed; list = list->next)
		infer_statement(infer, list);
}

/* Tells whether a unit is a capital letter (Latin letters; V8 looks at Unicode's uppercase letters). */
static int
infer_is_capital(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return 1;
	return unit >= 0xc0U && unit <= 0xdeU && unit != 0xd7U;
}

/*
 * Names the anonymous functions and classes in a function's body (or the
 * program's) by what they are assigned to.  name is the function's own
 * name (NULL for none), which starts the stack when it starts with a
 * capital letter.  Memory running out names fewer functions; nothing fails.
 */
void
js_infer_names(
	struct wb_arena *arena,
	struct js_node *node,
	const uint16_t *name,
	size_t name_length)
{
	struct infer infer;
	struct js_node *parameter;

	/* The functions that run a class's fields have nothing of their own to name. */
	if ((node->flags & (JS_FLAG_FIELD_INIT | JS_FLAG_STATIC_INIT)) != 0U)
		return;

	/* The stack starts with a constructor's name. */
	memset(&infer, 0, sizeof(infer));
	infer.arena = arena;
	wb_vector_init(&infer.names, sizeof(struct infer_name));
	wb_vector_init(&infer.waiting, sizeof(struct js_node *));
	if (name != NULL && name_length != 0U && infer_is_capital(name[0]))
		infer_push(&infer, name, name_length, INFER_ENCLOSING);

	/* The program's statements, or the function's parameters and body. */
	if (node->kind == JS_NODE_PROGRAM) {
		infer_statements(&infer, node->first);
	} else {
		for (parameter = node->first; parameter != NULL; parameter = parameter->next)
			infer_pattern(&infer, parameter);
		wb_vector_clear(&infer.waiting);
		if ((node->flags & JS_FLAG_EXPRESSION_BODY) != 0U)
			infer_expression(&infer, node->second);
		else
			infer_statements(&infer, node->second);
	}
	wb_vector_release(&infer.names);
	wb_vector_release(&infer.waiting);
}
