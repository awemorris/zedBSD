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
 *   computed key that is no string is "<computed>", a private name is "#"
 *   and its name), an object literal's property its key, and a declarator
 *   its name.  Each assignment expression (an argument, an element, a
 *   branch, what parentheses hold) takes back what it pushed when it ends.
 * - A list of the functions waiting for a name: an anonymous function or
 *   class expression joins it where it ends.  One that starts right after a
 *   parenthesis (likely called at once) takes a place on the list without
 *   ever taking a name.  A call takes off the last one.
 * - An assignment with =, &&=, ||= or ??=, a declarator of a name and an
 *   object literal's property give every waiting function the names on
 *   the stack joined with dots (a variable name followed by another is
 *   left out), unless the value is a call or a new, which takes off the
 *   last one instead (an object literal's property names it all the same).
 *
 * A function's body starts with an empty stack, or one with the function's
 * own name when it starts with a capital letter (a constructor's methods).
 * A class's static blocks are walked where the class is, with the names on
 * the stack there (V8 reads a class's body with them: x.A = class {
 * static { x.B = function () {} } } names the function x.A.x.B), and as
 * the body of its static function only when that walk did not reach them;
 * its fields are not walked.  The names are kept in the function nodes:
 * raw, which a function's node does not use otherwise (its raw_length holds
 * the lazy state, js_function_context), points at the name's length in two
 * units and then its units.
 */

#include "js/compile.h"
#include "js/regexp.h"
#include "js/unicode-props.h"

#include <string.h>

/* The longest name kept, in units. */
#define INFER_NAME_MAX		1024U

/* The kinds of name on the stack. */
#define INFER_VARIABLE		0
#define INFER_LITERAL		1
#define INFER_ENCLOSING		2

/*
 * One name on the stack: its units, or a number key whose numeral is
 * written only when a name is made of it (text NULL until then).
 */
struct infer_name {
	const uint16_t *text;
	size_t length;
	const struct js_node *number;
	int kind;
};

/*
 * The walk's state: the stack of names, the functions waiting (a NULL
 * entry holds the place of one that takes no name), and whether memory
 * ran out (then nothing more is named).
 */
struct infer {
	/* Asked for a request to stop while a long key is written. */
	struct vm_heap *heap;
	struct wb_arena *arena;
	/* Where the C stack was when the compile started: too deep a source names nothing more (the code pass refuses it). */
	const void *stack_start;
	struct wb_vector names;
	struct wb_vector waiting;
	int failed;
};

/* The key left out of the names, and the name of a computed key that is no string. */
static const uint16_t infer_prototype[] = { 'p', 'r', 'o', 't', 'o', 't', 'y', 'p', 'e' };
static const uint16_t infer_computed[] = { '<', 'c', 'o', 'm', 'p', 'u', 't', 'e', 'd', '>' };

/* The name of the property of the uppercase letters in the Unicode table (General_Category Lu). */
static const char infer_uppercase[] = "Lu";

static void infer_statements(struct infer *infer, struct js_node *list);
static void infer_statement(struct infer *infer, struct js_node *node);
static void infer_expression(struct infer *infer, struct js_node *node);
static void infer_walk(struct infer *infer, struct js_node *node);
static void infer_push(struct infer *infer, const uint16_t *text, size_t length, int kind);
static void infer_wait(struct infer *infer, struct js_node *function);
static void infer_drop_last(struct infer *infer);
static int infer_name_text(struct infer *infer, struct infer_name *name);
static int infer_name_skipped(const struct infer *infer, size_t index);
static void infer_name_waiting(struct infer *infer);
static int infer_is_index(const uint16_t *text, size_t length);
static void infer_push_key(struct infer *infer, const struct js_node *key);
static void infer_push_member_key(struct infer *infer, const struct js_node *key);
static void infer_push_private(struct infer *infer, const struct js_node *key);
static int infer_is_call(const struct js_node *node);
static void infer_pattern(struct infer *infer, struct js_node *node);
static void infer_object(struct infer *infer, struct js_node *node);
static void infer_class(struct infer *infer, struct js_node *node, int expression);
static void infer_variables(struct infer *infer, struct js_node *node);
static void infer_static_blocks(struct infer *infer, const struct js_node *class_node);
static void infer_class_blocks(struct infer *infer, struct js_node *node);
static int infer_is_capital(uint16_t unit);

/*
 * Names the anonymous functions and classes in a function's body (or the
 * program's) by what they are assigned to.  name is the function's own
 * name (NULL for none), which starts the stack when it starts with a
 * capital letter; class_node is the class whose static blocks a class's
 * static function runs (NULL for any other function).  Memory running out,
 * or a request to stop, names fewer functions; nothing fails.
 */
void
js_infer_names(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const void *stack_start,
	struct js_node *node,
	const struct js_node *class_node,
	const uint16_t *name,
	size_t name_length)
{
	struct infer infer;
	struct js_node *parameter;
	int capital;

	/* The function that runs a class's instance fields has nothing of its own to name. */
	if ((node->flags & JS_FLAG_FIELD_INIT) != 0U)
		return;

	/* The stack starts with a constructor's name. */
	memset(&infer, 0, sizeof(infer));
	infer.heap = heap;
	infer.arena = arena;
	infer.stack_start = stack_start;
	wb_vector_init(&infer.names, sizeof(struct infer_name));
	wb_vector_init(&infer.waiting, sizeof(struct js_node *));
	if (name != NULL && name_length != 0U) {
		capital = infer_is_capital(name[0]);
		if (capital)
			infer_push(&infer, name, name_length, INFER_ENCLOSING);
	}

	if ((node->flags & JS_FLAG_STATIC_INIT) != 0U) {
		/* A class's static function: its static blocks, unless the walk around the class named them (its fields are not walked). */
		if (class_node != NULL && (class_node->flags & JS_FLAG_STATICS_NAMED) == 0U)
			infer_static_blocks(&infer, class_node);
	} else if (node->kind == JS_NODE_PROGRAM) {
		/* The program's statements. */
		infer_statements(&infer, node->first);
	} else {
		/* The function's parameters, then its body. */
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

/*
 * Reports the name js_infer_names gave a function's node (*length 0 and
 * NULL for none).
 */
const uint16_t *
js_function_inferred_name(
	const struct js_node *node,
	size_t *length)
{
	/* Only a function's node keeps one. */
	*length = 0;
	if (node->kind != JS_NODE_FUNCTION && node->kind != JS_NODE_FUNCTION_DECLARATION)
		return NULL;
	if (node->raw == NULL)
		return NULL;

	/* The length, then the units. */
	*length = (size_t)node->raw[0] | ((size_t)node->raw[1] << 16);
	return node->raw + 2;
}

/* Pushes a name. */
static void
infer_push(
	struct infer *infer,
	const uint16_t *text,
	size_t length,
	int kind)
{
	struct infer_name name;
	int error;

	/* A prototype key says nothing. */
	if (kind == INFER_LITERAL && length == sizeof(infer_prototype) / sizeof(infer_prototype[0]) &&
	    memcmp(text, infer_prototype, sizeof(infer_prototype)) == 0)
		return;
	name.text = text;
	name.length = length;
	name.number = NULL;
	name.kind = kind;
	error = wb_vector_push(&infer->names, &name);
	if (error != 0)
		infer->failed = 1;
}

/* Puts a function on the list of those waiting for a name (NULL holds the place of one that takes none). */
static void
infer_wait(
	struct infer *infer,
	struct js_node *function)
{
	int error;

	error = wb_vector_push(&infer->waiting, &function);
	if (error != 0)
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

/* Writes the numeral of a number key on the stack in the arena, the first time a name is made of it; 0, or -1 when memory ran out. */
static int
infer_name_text(
	struct infer *infer,
	struct infer_name *name)
{
	struct wb_buffer text;
	const char *bytes;
	uint16_t *units;
	size_t length;
	size_t index;
	int error;

	/* Written already, or no number. */
	if (name->text != NULL || name->number == NULL)
		return 0;

	/* The numeral, as the key's string. */
	wb_buffer_init(&text);
	error = vm_number_to_text(name->number->number, 10, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return -1;
	}

	/* Its units, in the arena. */
	length = text.length;
	units = wb_arena_alloc(infer->arena, (length + 1U) * sizeof(uint16_t));
	if (units == NULL) {
		wb_buffer_release(&text);
		return -1;
	}
	bytes = wb_buffer_string(&text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)bytes[index];
	wb_buffer_release(&text);

	/* Succeeded: the name has its text. */
	name->text = units;
	name->length = length;
	return 0;
}

/* Tells whether a name of the stack is left out of the name made of it (a variable name followed by another). */
static int
infer_name_skipped(
	const struct infer *infer,
	size_t index)
{
	const struct infer_name *name;
	const struct infer_name *next;

	/* The last name is never left out. */
	if (index + 1U >= infer->names.count)
		return 0;
	name = wb_vector_at(&infer->names, index);
	next = wb_vector_at(&infer->names, index + 1U);
	if (name->kind == INFER_VARIABLE && next->kind == INFER_VARIABLE)
		return 1;
	return 0;
}

/* Gives every waiting function the names on the stack, joined with dots. */
static void
infer_name_waiting(
	struct infer *infer)
{
	struct infer_name *name;
	struct js_node **function;
	uint16_t *block;
	size_t length;
	size_t index;
	size_t at;
	int waits;
	int skipped;
	int error;

	/* Nothing waits that takes a name. */
	waits = 0;
	for (index = 0; index < infer->waiting.count; index++) {
		function = wb_vector_at(&infer->waiting, index);
		if (*function != NULL)
			waits = 1;
	}
	if (!waits || infer->failed) {
		wb_vector_clear(&infer->waiting);
		return;
	}

	/* The length: each name but a variable name followed by another, with a dot between (a number's numeral is written now). */
	length = 0;
	for (index = 0; index < infer->names.count; index++) {
		skipped = infer_name_skipped(infer, index);
		if (skipped)
			continue;
		name = wb_vector_at(&infer->names, index);
		error = infer_name_text(infer, name);
		if (error != 0) {
			infer->failed = 1;
			wb_vector_clear(&infer->waiting);
			return;
		}
		if (length != 0U)
			length++;
		length += name->length;
	}
	if (length > INFER_NAME_MAX)
		length = INFER_NAME_MAX;

	/* An empty stack names nothing. */
	if (length == 0U) {
		wb_vector_clear(&infer->waiting);
		return;
	}

	/* The name, after its length in two units, in the arena. */
	block = wb_arena_alloc(infer->arena, (length + 2U) * sizeof(uint16_t));
	if (block == NULL) {
		infer->failed = 1;
		wb_vector_clear(&infer->waiting);
		return;
	}
	at = 0;
	for (index = 0; index < infer->names.count && at < length; index++) {
		skipped = infer_name_skipped(infer, index);
		if (skipped)
			continue;
		name = wb_vector_at(&infer->names, index);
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

	/* A name cut short does not end in half a surrogate pair. */
	if (at > 1U && block[2U + at - 1U] >= 0xd800U && block[2U + at - 1U] <= 0xdbffU)
		at--;
	block[0] = (uint16_t)(at & 0xffffU);
	block[1] = (uint16_t)(at >> 16);

	/* Each waiting function takes it (a place held for one that takes none is passed). */
	for (index = 0; index < infer->waiting.count; index++) {
		function = wb_vector_at(&infer->waiting, index);
		if (*function == NULL)
			continue;
		if ((*function)->kind == JS_NODE_FUNCTION || (*function)->kind == JS_NODE_FUNCTION_DECLARATION)
			(*function)->raw = block;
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
	if (value >= 0xffffffffULL)
		return 0;
	return 1;
}

/* Pushes the name of an object literal's key: a word's, a string's, a BigInt's decimal numeral, or a number's numeral (written when a name is made of it); a computed key pushes nothing. */
static void
infer_push_key(
	struct infer *infer,
	const struct js_node *key)
{
	struct infer_name name;
	const uint16_t *numeral;
	size_t length;
	int error;

	/* A word or a string. */
	if (key->kind == JS_NODE_IDENTIFIER || key->kind == JS_NODE_STRING) {
		infer_push(infer, key->text, key->text_length, INFER_LITERAL);
		return;
	}

	/* A BigInt. */
	if (key->kind == JS_NODE_BIGINT) {
		numeral = js_bigint_numeral(infer->heap, infer->arena, key, &length, &error);
		if (numeral == NULL) {
			infer->failed = 1;
			return;
		}
		infer_push(infer, numeral, length, INFER_LITERAL);
		return;
	}
	if (key->kind != JS_NODE_NUMBER)
		return;

	/* A number: its node until its numeral is needed. */
	name.text = NULL;
	name.length = 0;
	name.number = key;
	name.kind = INFER_LITERAL;
	error = wb_vector_push(&infer->names, &name);
	if (error != 0)
		infer->failed = 1;
}

/* Pushes the name of a computed member's key: a string's (or a template's without substitutions) that is no array index, else "<computed>". */
static void
infer_push_member_key(
	struct infer *infer,
	const struct js_node *key)
{
	const struct js_node *part;
	int index;

	/* A string. */
	if (key->kind == JS_NODE_STRING) {
		index = infer_is_index(key->text, key->text_length);
		if (!index) {
			infer_push(infer, key->text, key->text_length, INFER_LITERAL);
			return;
		}
	}

	/* A template of one string. */
	part = key->first;
	if (key->kind == JS_NODE_TEMPLATE && part != NULL && part->next == NULL && part->kind == JS_NODE_TEMPLATE_STRING &&
	    (part->flags & JS_FLAG_INVALID_COOKED) == 0U) {
		index = infer_is_index(part->text, part->text_length);
		if (!index) {
			infer_push(infer, part->text, part->text_length, INFER_LITERAL);
			return;
		}
	}

	/* Any other key. */
	infer_push(infer, infer_computed, sizeof(infer_computed) / sizeof(infer_computed[0]), INFER_LITERAL);
}

/* Pushes the name of a private member's key: "#" and its name (made once by the scope pass, js_private_name). */
static void
infer_push_private(
	struct infer *infer,
	const struct js_node *key)
{
	/* The name with its "#". */
	if (key->raw != NULL) {
		infer_push(infer, key->raw, key->raw_length, INFER_LITERAL);
		return;
	}

	/* Without it (the scope pass always makes it), the name alone. */
	infer_push(infer, key->text, key->text_length, INFER_LITERAL);
}

/* Tells whether an expression is a call or a new (in parentheses or not). */
static int
infer_is_call(
	const struct js_node *node)
{
	while (node != NULL && node->kind == JS_NODE_PARENTHESIZED)
		node = node->first;
	if (node == NULL)
		return 0;
	if (node->kind == JS_NODE_CALL || node->kind == JS_NODE_NEW)
		return 1;
	return 0;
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
			/* The key, then the value (a method is a function of its own, named already); a call's value names what waits too, as V8 names it. */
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
	infer_class_blocks(infer, node);
	if (expression && node->text == NULL && node->third != NULL &&
	    (node->third->kind == JS_NODE_FUNCTION || node->third->kind == JS_NODE_FUNCTION_DECLARATION))
		infer_wait(infer, node->third);
}

/*
 * Walks a class's static blocks with the names on the stack where the class
 * is, and marks the class so that its static function does not walk them
 * again.  What waits for a name outside the class waits on; the blocks'
 * statements neither name it nor take it off.
 */
static void
infer_class_blocks(
	struct infer *infer,
	struct js_node *node)
{
	const struct js_node *member;
	struct wb_vector waiting;
	size_t top;
	int blocks;

	/* Only a class with a static block, whose static function the scopes made. */
	blocks = 0;
	for (member = node->second; member != NULL; member = member->next) {
		if (member->kind == JS_NODE_STATIC_BLOCK)
			blocks = 1;
	}
	if (!blocks || node->fourth == NULL || infer->failed)
		return;

	/* The blocks, with a list of their own of the functions waiting. */
	waiting = infer->waiting;
	wb_vector_init(&infer->waiting, sizeof(struct js_node *));
	top = infer->names.count;
	infer_static_blocks(infer, node);
	infer->names.count = top;
	wb_vector_release(&infer->waiting);
	infer->waiting = waiting;

	/* Named: the static function leaves them as they are. */
	if (!infer->failed)
		node->flags |= JS_FLAG_STATICS_NAMED;
}

/* Walks an expression without taking back what it pushes (an operand, a callee, a member's object). */
static void
infer_walk(
	struct infer *infer,
	struct js_node *node)
{
	struct js_node **chain;
	struct js_node *item;
	size_t count;
	size_t index;
	size_t top;
	int call;

	if (node == NULL || infer->failed)
		return;

	/* Too deep a source stops the naming. */
	infer->failed = js_stack_is_deep(infer->stack_start);
	if (infer->failed)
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
		} else if (node->second != NULL && node->second->kind == JS_NODE_PRIVATE_NAME) {
			infer_push_private(infer, node->second);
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
			call = infer_is_call(node->second);
			if (call)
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
		/* A long row of operators, from the left, without recursion. */
		chain = js_operator_chain(infer->arena, node, &count);
		if (chain != NULL) {
			infer_walk(infer, chain[count - 1U]);
			for (index = count - 1U; index != 0U; index--)
				infer_walk(infer, chain[index - 1U]->second);
			break;
		}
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
		/* Its body is walked when it is compiled; an anonymous one waits here, and one likely called at once holds a place that takes no name. */
		if (node->text == NULL && (node->flags & JS_FLAG_EAGER) == 0U)
			infer_wait(infer, node);
		else if (node->text == NULL)
			infer_wait(infer, NULL);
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
	int call;

	for (declarator = node->first; declarator != NULL; declarator = declarator->next) {
		top = infer->names.count;
		if (declarator->first != NULL && declarator->first->kind == JS_NODE_IDENTIFIER) {
			infer_push(infer, declarator->first->text, declarator->first->text_length, INFER_VARIABLE);
			infer_expression(infer, declarator->second);
			if (declarator->second != NULL) {
				call = infer_is_call(declarator->second);
				if (call)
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

/* Walks a class's static blocks, in order (each statement from the stack as it is). */
static void
infer_static_blocks(
	struct infer *infer,
	const struct js_node *class_node)
{
	const struct js_node *member;

	for (member = class_node->second; member != NULL && !infer->failed; member = member->next) {
		if (member->kind != JS_NODE_STATIC_BLOCK)
			continue;
		infer_statements(infer, member->first);
	}
}

/* Tells whether a unit is an uppercase letter (General_Category Lu, as V8 tests a constructor's first unit). */
static int
infer_is_capital(
	uint16_t unit)
{
	const struct js_property *property;
	int capital;

	/* ASCII, without the table. */
	if (unit < 0x80U) {
		if (unit >= 'A' && unit <= 'Z')
			return 1;
		return 0;
	}

	/* The property of the uppercase letters. */
	property = js_unicode_property(JS_PROPERTY_GENERAL_CATEGORY, infer_uppercase);
	if (property == NULL)
		return 0;
	capital = js_unicode_property_has(property, unit);
	return capital;
}
