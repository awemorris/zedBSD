/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The JavaScript compiler's expressions: each one is computed into a
 * register its caller gives (always a temporary, so the expression may
 * use it for its own steps), using the registers above it for its parts.
 * Names are read and written where the scope pass placed them: a register,
 * a slot of an environment some hops out, or a property of the global
 * object.
 */

#include "js/compile.h"

#include <errno.h>
#include <string.h>

/* The digits of a BigInt literal taken at a time while its decimal numeral is made (their value fits a uint32_t in any radix up to 16). */
#define NUMERAL_GROUP		7U

/* The decimal digits a part of the numeral has, and one more than its largest value. */
#define NUMERAL_PART_DIGITS	9U
#define NUMERAL_PART		1000000000U

/* The parts worked on between two looks for a request to stop. */
#define NUMERAL_POLL_PARTS	65536U

/* A property evaluated and not yet written: the registers of its object and key, and for super of its base. */
struct expr_reference {
	uint32_t object;
	uint32_t key;
	uint32_t base;
};

/*
 * The empty name an anonymous class's constructor is compiled with, so
 * that the constructor method's own name ("constructor") is not taken.
 */
static const uint16_t expr_no_name[1] = { 0 };

/*
 * The word this, which the error of reading a this that is not bound yet
 * names instead of the hidden binding.  A constant for the life of the
 * program.
 */
#define EXPR_THIS_WORD_LENGTH	4U
static const uint16_t expr_this_word[EXPR_THIS_WORD_LENGTH] = { 't', 'h', 'i', 's' };

static void expr_bigint(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static const uint16_t *expr_bigint_key(struct js_function_compiler *fc, const struct js_node *key, size_t *length);
static vm_value expr_bigint_value(struct vm_heap *heap, const char *digits, size_t count, int radix, int *error);
static void expr_function(struct js_function_compiler *fc, struct js_node *node, uint32_t target, const uint16_t *name, size_t length);
static void expr_array(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_object(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static uint32_t expr_property_key(struct js_function_compiler *fc, const struct js_node *key);
static const uint16_t *expr_key_function_name(struct js_function_compiler *fc, struct js_node *key, uint32_t prefix, size_t *length);
static int expr_is_proto(const struct js_node *property);
static int expr_is_anonymous_function(const struct js_node *node);
static void expr_unary(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_typeof(struct js_function_compiler *fc, struct js_node *operand, uint32_t target);
static void expr_delete(struct js_function_compiler *fc, struct js_node *operand, uint32_t target);
static void expr_update(struct js_function_compiler *fc, struct js_node *node, uint32_t target, uint32_t before_line, uint32_t before_column);
static uint32_t expr_binary_opcode(int op, int *negate);
static void expr_operators(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_operator(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_binary(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_private_in(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_logical(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_nullish_jump(struct js_function_compiler *fc, uint32_t value, uint32_t label);
static void expr_conditional(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_assign(struct js_function_compiler *fc, struct js_node *node, uint32_t target, uint32_t before_line, uint32_t before_column);
static void expr_assign_logical(struct js_function_compiler *fc, struct js_node *node, struct js_node *left, uint32_t target, uint32_t write_line, uint32_t write_column, uint32_t before_line, uint32_t before_column);
static uint32_t expr_member_base(struct js_function_compiler *fc, const struct js_node *member);
static void expr_member_parts(struct js_function_compiler *fc, struct js_node *member, uint32_t object, uint32_t key, uint32_t base);
static void expr_member_get(struct js_function_compiler *fc, struct js_node *member, uint32_t object, uint32_t key, uint32_t base, uint32_t target);
static void expr_member_at(struct js_function_compiler *fc, const struct js_node *member);
static void expr_member_read(struct js_function_compiler *fc, struct js_node *member, uint32_t object, uint32_t key, uint32_t base, uint32_t target);
static int expr_target_has_place(const struct js_node *member);
static void expr_inherit(struct js_function_compiler *fc);
static void expr_read_at(struct js_function_compiler *fc, const struct js_node *place, uint32_t before_line, uint32_t before_column);
static uint16_t expr_source_unit(const struct js_function_compiler *fc, uint32_t offset);
static void expr_member_put(struct js_function_compiler *fc, struct js_node *member, uint32_t object, uint32_t key, uint32_t base, uint32_t source);
static void expr_member(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_call(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_import_call(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_new(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static uint32_t expr_arguments(struct js_function_compiler *fc, struct js_node *list, uint32_t *count);
static struct js_node *expr_unwrap(struct js_node *node);
static void expr_template(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_this(struct js_function_compiler *fc, uint32_t target);
static void expr_raw_this(struct js_function_compiler *fc, uint32_t target);
static void expr_put_raw_this(struct js_function_compiler *fc, uint32_t source);
static int expr_binds_super(const struct js_function_compiler *fc);
static void expr_home(struct js_function_compiler *fc, const struct js_node *node, uint32_t target);
static void expr_super_call(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_super_call_shared(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_new_target(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_class_method(struct js_function_compiler *fc, struct js_node *member, uint32_t constructor, uint32_t prototype);
static void expr_private_names(struct js_function_compiler *fc, struct js_node *class_node);
static void expr_private_key(struct js_function_compiler *fc, struct js_node *name, uint32_t target);
static int expr_private_seen(const struct js_node *class_node, const struct js_node *member);
static void expr_bind_leaf(struct js_function_compiler *fc, struct js_node *target, uint32_t value, int mode);
static void expr_bind_default(struct js_function_compiler *fc, struct js_node *pattern, uint32_t value, int mode);
static void expr_bind_object(struct js_function_compiler *fc, struct js_node *pattern, uint32_t value, int mode);
static void expr_bind_array(struct js_function_compiler *fc, struct js_node *pattern, uint32_t value, int mode);
static uint32_t expr_strict_opcode(const struct js_function_compiler *fc, uint32_t opcode);
static int expr_list_yields(struct js_compiler *compiler, const struct js_node *node);
static struct js_node *expr_pattern_member(struct js_node *target, int mode);
static void expr_member_reference(struct js_function_compiler *fc, struct js_node *member, struct expr_reference *reference);
static void expr_store_member(struct js_function_compiler *fc, struct js_node *member, const struct expr_reference *reference, uint32_t source, enum js_store_place where);
static void expr_bind_reference(struct js_function_compiler *fc, struct js_node *target, struct js_node *member, const struct expr_reference *reference, uint32_t value);
static int expr_has_spread(const struct js_node *list);
static void expr_spread_list(struct js_function_compiler *fc, struct js_node *list, uint32_t array);
static void expr_optional_chain(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_optional_check(struct js_function_compiler *fc, const struct js_node *node, uint32_t value);
static void expr_tagged_template(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_delegate(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_delegate_async(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_yield(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_await(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void expr_await_register(struct js_function_compiler *fc, uint32_t value, uint32_t target);
static void expr_template_strings(struct js_function_compiler *fc, struct js_node *template, uint32_t target);
static void expr_unsupported(struct js_function_compiler *fc, struct js_node *node);

/*
 * Compiles an expression into a register.
 */
void
js_compile_expression(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	/* No name for an anonymous function to take. */
	js_compile_expression_named(fc, node, target, NULL, 0);
}

/*
 * Compiles an expression into a register; an anonymous function in it
 * takes the name (what a var, a property or an assignment names it).
 */
void
js_compile_expression_named(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	const uint16_t *name,
	size_t length)
{
	uint32_t saved_line;
	uint32_t saved_column;
	uint32_t constant;

	/* A source that nests too deeply is refused rather than run out of stack. */
	js_compile_check_stack(fc->compiler, node);

	/* The expression's instructions carry its source position. */
	js_emit_at(fc, node, &saved_line, &saved_column);

	/* Each kind of expression. */
	switch (node->kind) {
	case JS_NODE_NUMBER:
		js_load_number(fc, target, node->number);
		break;
	case JS_NODE_STRING:
		constant = js_constant_string(fc, node->text, node->text_length);
		js_emit2(fc, VM_OP_LOAD_CONST, target, constant);
		break;
	case JS_NODE_BIGINT:
		expr_bigint(fc, node, target);
		break;
	case JS_NODE_REGEXP:
		/* A new object at each evaluation, from the pattern (the body) and the flags (the raw text after it). */
		constant = js_constant_string(fc, node->text, node->text_length);
		js_emit3(fc, VM_OP_NEW_REGEXP, target, constant, js_constant_string(fc, node->raw, node->raw_length));
		break;
	case JS_NODE_TRUE:
		js_load_value(fc, target, VM_VALUE_TRUE);
		break;
	case JS_NODE_FALSE:
		js_load_value(fc, target, VM_VALUE_FALSE);
		break;
	case JS_NODE_NULL:
		js_load_value(fc, target, VM_VALUE_NULL);
		break;
	case JS_NODE_THIS:
		expr_this(fc, target);
		break;
	case JS_NODE_CLASS:
		js_compile_class(fc, node, target, name, length);
		break;
	case JS_NODE_META_PROPERTY:
		expr_new_target(fc, node, target);
		break;
	case JS_NODE_IDENTIFIER:
		js_load_binding(fc, node->text, node->text_length, target);
		break;
	case JS_NODE_PARENTHESIZED:
		/* Parentheses have no place of their own: what is in them sees the one before. */
		fc->line = saved_line;
		fc->column = saved_column;
		js_compile_expression_named(fc, node->first, target, name, length);
		break;
	case JS_NODE_FUNCTION:
		expr_function(fc, node, target, name, length);
		break;
	case JS_NODE_ARRAY:
		expr_array(fc, node, target);
		break;
	case JS_NODE_OBJECT:
		expr_object(fc, node, target);
		break;
	case JS_NODE_UNARY:
		expr_unary(fc, node, target);
		break;
	case JS_NODE_UPDATE:
		expr_update(fc, node, target, saved_line, saved_column);
		break;
	case JS_NODE_BINARY:
	case JS_NODE_LOGICAL:
		expr_operators(fc, node, target);
		break;
	case JS_NODE_CONDITIONAL:
		expr_conditional(fc, node, target);
		break;
	case JS_NODE_ASSIGN:
		expr_assign(fc, node, target, saved_line, saved_column);
		break;
	case JS_NODE_CALL:
		expr_call(fc, node, target);
		break;
	case JS_NODE_NEW:
		expr_new(fc, node, target);
		break;
	case JS_NODE_MEMBER:
		expr_member(fc, node, target);
		break;
	case JS_NODE_TEMPLATE:
		expr_template(fc, node, target);
		break;
	case JS_NODE_OPTIONAL_CHAIN:
		expr_optional_chain(fc, node, target);
		break;
	case JS_NODE_TAGGED_TEMPLATE:
		expr_tagged_template(fc, node, target);
		break;
	case JS_NODE_YIELD:
		expr_yield(fc, node, target);
		break;
	case JS_NODE_AWAIT:
		expr_await(fc, node, target);
		break;
	case JS_NODE_SEQUENCE:
		/* Each expression in order; the last one's value stays. */
		for (node = node->first; node != NULL; node = node->next)
			js_compile_expression(fc, node, target);
		break;
	default:
		expr_unsupported(fc, node);
	}

	/* The enclosing expression's later instructions carry its own position again. */
	fc->line = saved_line;
	fc->column = saved_column;
}

static void expr_load_binding_plain(struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t target, int typeof_mode);
static void expr_load_binding_with(struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t target, int typeof_mode);
static void expr_store_binding_plain(struct js_function_compiler *fc, const struct js_node *node, const uint16_t *name, size_t length, uint32_t source);
static void expr_with_search(struct js_function_compiler *fc, const uint16_t *name, size_t length, int action, uint32_t target, uint32_t this_value, uint32_t end);
static int expr_passes_with(const struct js_function_compiler *fc, const uint16_t *name, size_t length);
static void expr_callee_name(struct js_function_compiler *fc, struct js_node *callee, uint32_t function, uint32_t this_value);
static void expr_delete_name(struct js_function_compiler *fc, struct js_node *place, uint32_t target);
static void expr_direct_eval(struct js_function_compiler *fc, struct js_node *node, uint32_t target, uint32_t function, uint32_t this_value);

/* Reads a name, searching active with objects before its static binding. */
void
js_load_binding(
	struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t target)
{
	expr_load_binding_with(fc, name, length, target, 0);
}

/* Reads a name from its static binding, optionally allowing a missing global for typeof. */
static void
expr_load_binding_plain(
	struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t target,
	int typeof_mode)
{
	struct js_binding *binding;
	uint32_t hops;
	uint32_t key;
	uint32_t opcode;
	uint32_t mark;
	uint32_t object;
	uint32_t global;
	uint32_t end;
	int pending;
	int late;

	/* A global (or a script's top-level let or const, which the global lookup checks). */
	binding = js_scope_resolve(fc, name, length, &hops);
	if (binding == NULL) {
		key = js_constant_key(fc, name, length);
		opcode = VM_OP_GET_GLOBAL;
		if (typeof_mode)
			opcode = VM_OP_GET_GLOBAL_TYPEOF;
		if (!fc->compiler->scoped) {
			js_emit2(fc, opcode, target, key);
			return;
		}

		/* Scoped code first looks in its function's scope objects. */
		mark = fc->temp_top;
		object = js_temp(fc);
		global = js_label_new(fc);
		end = js_label_new(fc);
		js_emit2(fc, VM_OP_FIND_SCOPE, object, key);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, object, global);
		js_emit3(fc, VM_OP_GET_PROP, target, object, key);
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, global);
		js_emit2(fc, opcode, target, key);
		js_label_place(fc, end);
		fc->temp_top = mark;
		return;
	}
	if (binding->kind == JS_BINDING_IMPORT) {
		/* The module's slot holds a link, which reads the export's current value. */
		js_emit4(fc, VM_OP_GET_ENV, target, fc->env_register, hops, binding->location);
		js_emit2(fc, VM_OP_GET_IMPORT, target, target);
		return;
	}

	/* A parameter that is not bound yet reads as a let before its declaration. */
	pending = js_scope_parameter_pending(fc, binding, name, length);
	if (pending) {
		key = js_constant_key(fc, name, length);
		js_emit1(fc, VM_OP_LOAD_EMPTY, target);
		js_emit2(fc, VM_OP_CHECK_INIT, target, key);
		return;
	}

	/* A captured binding in an environment, or a binding of this function's frame. */
	if (binding->in_env) {
		js_emit4(fc, VM_OP_GET_ENV, target, fc->env_register, hops, binding->location);
	} else {
		js_emit2(fc, VM_OP_MOV, target, binding->location);
	}

	/* A let or const cannot be read before its declaration runs, nor another function's late parameter or this before its turn. */
	late = js_scope_binding_late(fc, binding, name, length);
	if (binding->kind == JS_BINDING_LET || binding->kind == JS_BINDING_CONST || late) {
		/* The error names what the script wrote, not the hidden binding. */
		if (binding->kind == JS_BINDING_THIS) {
			key = js_constant_key(fc, expr_this_word, EXPR_THIS_WORD_LENGTH);
		} else {
			key = js_constant_key(fc, name, length);
		}
		js_emit2(fc, VM_OP_CHECK_INIT, target, key);
	}
}

/* What expr_with_search does with the with object that binds a name. */
enum expr_with_action {
	EXPR_WITH_GET,
	EXPR_WITH_PUT,
	EXPR_WITH_DELETE,
	EXPR_WITH_CALL
};

/*
 * Searches the objects of the with statements a name passes on its way
 * out to its binding, from the innermost: the first that binds the name
 * is read into target, written from target, has the name deleted (the
 * result in target), or gives the function to call (in target, with the
 * object as this in this_value), and the code goes on at end.  Code that
 * passes no with emits nothing.
 */
static void
expr_with_search(
	struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	int action,
	uint32_t target,
	uint32_t this_value,
	uint32_t end)
{
	struct js_binding *binding;
	uint32_t index;
	uint32_t hops;
	uint32_t mark;
	uint32_t object;
	uint32_t found;
	uint32_t next;
	uint32_t key;

	/* Each with the name passes, from the inside out. */
	mark = fc->temp_top;
	object = js_temp(fc);
	found = js_temp(fc);
	key = 0;
	for (index = 0;; index++) {
		binding = js_scope_with(fc, name, length, index, &hops);
		if (binding == NULL)
			break;
		if (index == 0U)
			key = js_constant_key(fc, name, length);

		/* Its object, from the frame or from the environment of the with's scope. */
		if (binding->in_env) {
			js_emit4(fc, VM_OP_GET_ENV, object, fc->env_register, hops, binding->location);
		} else {
			js_emit2(fc, VM_OP_MOV, object, binding->location);
		}

		/* An object that does not bind the name passes it on. */
		next = js_label_new(fc);

		/* An eval's var object is undefined until eval code declares a var, and then binds nothing. */
		if (binding->kind == JS_BINDING_EVAL)
			js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, object, next);
		js_emit3(fc, VM_OP_HAS_BINDING, found, object, key);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, found, next);
		switch (action) {
		case EXPR_WITH_GET:
			js_emit3(fc, VM_OP_GET_PROP, target, object, key);
			break;
		case EXPR_WITH_PUT:
			js_emit3(fc, expr_strict_opcode(fc, VM_OP_PUT_PROP), object, key, target);
			break;
		case EXPR_WITH_DELETE:
			js_emit3(fc, expr_strict_opcode(fc, VM_OP_DELETE_PROP), target, object, key);
			break;
		default:
			/* A with's object is this; a name an eval declared is called with undefined. */
			js_emit3(fc, VM_OP_GET_PROP, target, object, key);
			if (binding->kind == JS_BINDING_EVAL) {
				js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
			} else {
				js_emit2(fc, VM_OP_MOV, this_value, object);
			}
			break;
		}
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, next);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Tells whether a name passes a with statement on its way out to its binding. */
static int
expr_passes_with(
	const struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length)
{
	uint32_t hops;

	/* The innermost with it passes, if any. */
	return js_scope_with(fc, name, length, 0, &hops) != NULL;
}

/* Reads a name: from the first with object on its way out that binds it, then from its static binding. */
static void
expr_load_binding_with(
	struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t target,
	int typeof_mode)
{
	uint32_t end;

	/* Without a with statement on the way, the ordinary static path is enough. */
	if (!expr_passes_with(fc, name, length)) {
		expr_load_binding_plain(fc, name, length, target, typeof_mode);
		return;
	}

	/* The with objects, then the static binding. */
	end = js_label_new(fc);
	expr_with_search(fc, name, length, EXPR_WITH_GET, target, 0, end);
	expr_load_binding_plain(fc, name, length, target, typeof_mode);
	js_label_place(fc, end);
}

/*
 * Writes a register's value to a name: the first with object on its way
 * out that binds it, or its register, its environment's slot, or the
 * global object.  A named function expression's own name cannot be
 * written (silently in sloppy code, a TypeError in strict code); a let or
 * const cannot be written before its declaration runs, and a const not at
 * all.
 */
void
js_store_binding(
	struct js_function_compiler *fc,
	const struct js_node *node,
	const uint16_t *name,
	size_t length,
	uint32_t source)
{
	uint32_t end;

	/* Without a with statement on the way, the ordinary static path is enough. */
	if (!expr_passes_with(fc, name, length)) {
		expr_store_binding_plain(fc, node, name, length, source);
		return;
	}

	/* The with objects, then the static binding. */
	end = js_label_new(fc);
	expr_with_search(fc, name, length, EXPR_WITH_PUT, source, 0, end);
	expr_store_binding_plain(fc, node, name, length, source);
	js_label_place(fc, end);
}

/* Writes a register to a name's binding past any with object (a block's function declaration to its var, Annex B). */
void
js_store_binding_static(
	struct js_function_compiler *fc,
	const struct js_node *node,
	const uint16_t *name,
	size_t length,
	uint32_t source)
{
	/* The static binding (in scoped code, a global may still be a scope object's). */
	expr_store_binding_plain(fc, node, name, length, source);
}

static void expr_store_resolved(struct js_function_compiler *fc, const struct js_node *node, const uint16_t *name, size_t length, struct js_binding *binding, uint32_t hops, uint32_t source);

/*
 * Writes a register to the var of a name that a block's function
 * declaration makes: the name looked up from outside the blocks of the
 * running function.  Nothing is written when what that finds is not a var
 * or function binding (a let, a catch parameter or the like), so the
 * function stays in its block.
 */
void
js_store_binding_var(
	struct js_function_compiler *fc,
	const struct js_node *node,
	const uint16_t *name,
	size_t length,
	uint32_t source)
{
	struct js_binding *binding;
	uint32_t hops;

	/* The var, past the blocks. */
	binding = js_scope_resolve_var(fc, name, length, &hops);
	if (binding != NULL && binding->kind != JS_BINDING_VAR && binding->kind != JS_BINDING_FUNCTION &&
	    binding->kind != JS_BINDING_ARGUMENTS)
		return;
	expr_store_resolved(fc, node, name, length, binding, hops, source);
}

/* Writes a register to the name's static binding. */
static void
expr_store_binding_plain(
	struct js_function_compiler *fc,
	const struct js_node *node,
	const uint16_t *name,
	size_t length,
	uint32_t source)
{
	struct js_binding *binding;
	uint32_t hops;

	binding = js_scope_resolve(fc, name, length, &hops);
	expr_store_resolved(fc, node, name, length, binding, hops, source);
}

/* Writes a register to a name already resolved: the global when binding is NULL, else the binding hops environments out. */
static void
expr_store_resolved(
	struct js_function_compiler *fc,
	const struct js_node *node,
	const uint16_t *name,
	size_t length,
	struct js_binding *binding,
	uint32_t hops,
	uint32_t source)
{
	uint32_t global;
	uint32_t end;
	uint32_t key;
	uint32_t mark;
	uint32_t current;
	int late;

	UNUSED_PARAMETER(node);

	/* A global (or a script's top-level let or const, which the global assignment checks). */
	if (binding == NULL) {
		key = js_constant_key(fc, name, length);
		if (!fc->compiler->scoped) {
			js_emit2(fc, expr_strict_opcode(fc, VM_OP_PUT_GLOBAL), key, source);
			return;
		}

		/* Scoped code writes the scope object that has the name, if one has. */
		mark = fc->temp_top;
		current = js_temp(fc);
		global = js_label_new(fc);
		end = js_label_new(fc);
		js_emit2(fc, VM_OP_FIND_SCOPE, current, key);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, current, global);
		js_emit3(fc, expr_strict_opcode(fc, VM_OP_PUT_PROP), current, key, source);
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, global);
		js_emit2(fc, expr_strict_opcode(fc, VM_OP_PUT_GLOBAL), key, source);
		js_label_place(fc, end);
		fc->temp_top = mark;
		return;
	}
	if (binding->kind == JS_BINDING_IMPORT) {
		js_emit_throw_error(fc, VM_ERROR_TYPE, "Assignment to import binding.");
		return;
	}

	/* A function expression's own name stays the function. */
	if (binding->kind == JS_BINDING_CALLEE) {
		if (fc->strict)
			js_emit_throw_error(fc, VM_ERROR_TYPE, "Assignment to constant variable.");
		return;
	}

	/* A let or const: its declaration must have run, and a const is never assigned; another function's late parameter must have its value. */
	late = js_scope_binding_late(fc, binding, name, length);
	if (binding->kind == JS_BINDING_LET || binding->kind == JS_BINDING_CONST || late) {
		mark = fc->temp_top;
		current = js_temp(fc);
		expr_load_binding_plain(fc, name, length, current, 0);
		fc->temp_top = mark;
		if (binding->kind == JS_BINDING_CONST) {
			js_emit_throw_error(fc, VM_ERROR_TYPE, "Assignment to constant variable.");
			return;
		}
	}

	/* A captured binding in an environment. */
	if (binding->in_env) {
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, hops, binding->location, source);
		return;
	}

	/* A binding of this function's frame. */
	js_emit2(fc, VM_OP_MOV, binding->location, source);
}

/*
 * Runs the declaration of a let or const: the name takes its first value
 * (a const too), in its register, its environment's slot, or the realm's
 * record of the scripts' top-level ones.
 */
void
js_init_binding(
	struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t source)
{
	struct js_binding *binding;
	uint32_t hops;
	uint32_t key;

	/* The program's top level: the realm's record. */
	binding = js_scope_resolve(fc, name, length, &hops);
	if (binding == NULL) {
		key = js_constant_key(fc, name, length);
		js_emit2(fc, VM_OP_INIT_GLOBAL_LEXICAL, key, source);
		return;
	}

	/* A captured binding in an environment. */
	if (binding->in_env) {
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, hops, binding->location, source);
		return;
	}

	/* A binding of this function's frame. */
	js_emit2(fc, VM_OP_MOV, binding->location, source);
}

/*
 * Binds the names of a pattern (an array or object pattern, a name, or
 * for an assignment any target) to the parts of a register's value.
 */
void
js_bind_pattern(
	struct js_function_compiler *fc,
	struct js_node *target,
	uint32_t value,
	int mode)
{
	struct js_node *place;

	/* The kind of target. */
	place = expr_unwrap(target);
	switch (place->kind) {
	case JS_NODE_ARRAY_PATTERN:
		expr_bind_array(fc, place, value, mode);
		break;
	case JS_NODE_OBJECT_PATTERN:
		expr_bind_object(fc, place, value, mode);
		break;
	case JS_NODE_ASSIGNMENT_PATTERN:
		expr_bind_default(fc, place, value, mode);
		break;
	default:
		expr_bind_leaf(fc, place, value, mode);
		break;
	}
}

/*
 * Compiles a class (a declaration's or an expression's) into a register:
 * its constructor with its prototype, its methods and accessors, its own
 * name for a named expression, then its static fields and blocks; name
 * is the name an anonymous class takes.
 */
void
js_compile_class(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	const uint16_t *name,
	size_t length)
{
	struct js_scope *saved_scope;
	struct vm_code *code;
	struct js_node *member;
	struct js_node *field_init;
	struct js_function_info *info;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t parent;
	uint32_t constructor;
	uint32_t prototype;
	uint32_t statics;
	uint32_t constant;
	int strict;

	/* All of a class is strict, its heading and computed keys in a sloppy function too. */
	strict = fc->strict;
	fc->strict = 1;

	/* The heritage, or the empty value without one. */
	mark = fc->temp_top;
	parent = js_temp(fc);
	constructor = js_temp(fc);
	prototype = js_temp(fc);
	statics = js_temp(fc);
	if (node->first != NULL) {
		js_compile_expression(fc, node->first, parent);
	} else {
		js_emit1(fc, VM_OP_LOAD_EMPTY, parent);
	}

	/* A named class expression's scope, with its own name. */
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);

	/* The private names, each a new one at each evaluation of the class. */
	expr_private_names(fc, node);

	/* The constructor, named after the class (an anonymous one's is "", not its constructor method's name). */
	if (node->text != NULL) {
		name = node->text;
		length = node->text_length;
	} else if (name == NULL) {
		name = expr_no_name;
		length = 0;
	}

	/* The constructor's code. */
	code = js_compile_function(fc->compiler, fc, node->third, name, length);
	constant = js_constant(fc, vm_value_cell(code));
	js_emit3(fc, VM_OP_NEW_CLOSURE, constructor, constant, fc->env_register);

	/* The prototype from the heritage, and the constructor's own prototype. */
	js_emit3(fc, VM_OP_CLASS_SETUP, prototype, constructor, parent);

	/* The instance fields' function, a method of the prototype that the constructor calls. */
	info = node->third->scope->function;
	field_init = info->field_init;
	if (field_init != NULL) {
		code = js_compile_function(fc->compiler, fc, field_init, NULL, 0);
		constant = js_constant(fc, vm_value_cell(code));
		js_emit3(fc, VM_OP_NEW_CLOSURE, statics, constant, fc->env_register);
		js_emit2(fc, VM_OP_SET_HOME, statics, prototype);
		js_init_binding(fc, info->field_init_name, info->field_init_length, statics);
	}

	/* In order: the methods and accessors (on the prototype or, static, on the constructor) and the computed field names. */
	for (member = node->second; member != NULL; member = member->next) {
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_COMPUTED) != 0U) {
			js_compile_expression(fc, member->first, statics);
			js_emit2(fc, VM_OP_TO_PROPERTY_KEY, statics, statics);
			js_init_binding(fc, member->raw, member->raw_length, statics);
			continue;
		}

		/* Only methods are left (the constructor was made above). */
		if (member->kind != JS_NODE_METHOD || member->op == JS_PROPERTY_CONSTRUCTOR)
			continue;
		expr_class_method(fc, member, constructor, prototype);
	}

	/* A named class's own inner name takes the class. */
	if (node->text != NULL)
		js_init_binding(fc, node->text, node->text_length, constructor);

	/* The static fields and blocks run with the class as this. */
	if (node->fourth != NULL) {
		code = js_compile_function(fc->compiler, fc, node->fourth, NULL, 0);
		constant = js_constant(fc, vm_value_cell(code));
		js_emit3(fc, VM_OP_NEW_CLOSURE, statics, constant, fc->env_register);
		js_emit2(fc, VM_OP_SET_HOME, statics, constructor);
		js_emit5(fc, VM_OP_CALL, statics, statics, constructor, fc->temp_top, 0);
	}

	/* The class is the value; the scope around it again. */
	js_emit2(fc, VM_OP_MOV, target, constructor);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
	fc->temp_top = mark;
	fc->strict = strict;
}

/*
 * Defines a class's fields on this: the instance fields (and the private
 * methods) in the function the constructor calls, or (statics) the static
 * fields in the static function, where the static blocks run in order
 * among them.
 */
void
js_compile_fields(
	struct js_function_compiler *fc,
	struct js_node *class_node,
	int statics)
{
	struct js_node *member;
	uint32_t mark;
	uint32_t object;
	uint32_t value;
	uint32_t key;
	const uint16_t *name;
	size_t length;
	uint32_t constant;
	int is_static;
	int anonymous;
	int named;
	int seen;

	/* this, the object the fields go on. */
	mark = fc->temp_top;
	object = js_temp(fc);
	value = js_temp(fc);
	key = js_temp(fc);
	expr_this(fc, object);

	/* An instance first gets the private methods and accessors the prototype (this function's home object) keeps. */
	for (member = class_node->second; member != NULL && !statics; member = member->next) {
		if (member->kind != JS_NODE_METHOD || (member->flags & JS_FLAG_STATIC) != 0U)
			continue;
		if (member->first->kind != JS_NODE_PRIVATE_NAME)
			continue;
		seen = expr_private_seen(class_node, member);
		if (seen)
			continue;
		expr_private_key(fc, member->first, key);
		js_emit1(fc, VM_OP_LOAD_HOME, value);
		js_emit3(fc, VM_OP_PRIVATE_COPY, object, value, key);
	}

	/* Each field (and static block) of the kind asked for, in order (no function inside an instance field's initializer is compiled later: its new.target is undefined, which only the whole compile knows). */
	if (!statics)
		fc->compiler->field_depth++;
	for (member = class_node->second; member != NULL; member = member->next) {
		is_static = 0;
		if ((member->flags & JS_FLAG_STATIC) != 0U || member->kind == JS_NODE_STATIC_BLOCK)
			is_static = 1;
		if (is_static != statics)
			continue;

		/* A static block's statements. */
		if (member->kind == JS_NODE_STATIC_BLOCK) {
			js_compile_statements(fc, member->first);
			continue;
		}

		/* Only fields are left. */
		if (member->kind != JS_NODE_FIELD)
			continue;

		/* The value (an anonymous function takes a plain or private name now, a computed, numeric or BigInt one when it runs), or undefined. */
		named = 0;
		if ((member->flags & JS_FLAG_COMPUTED) == 0U &&
		    (member->first->kind == JS_NODE_IDENTIFIER || member->first->kind == JS_NODE_STRING || member->first->kind == JS_NODE_PRIVATE_NAME))
			named = 1;
		anonymous = 0;
		if (member->second != NULL) {
			anonymous = expr_is_anonymous_function(member->second);
			if (named && member->first->kind == JS_NODE_PRIVATE_NAME) {
				name = js_private_name(fc->compiler, member->first, &length);
				js_compile_expression_named(fc, member->second, value, name, length);
			} else if (named) {
				js_compile_expression_named(fc, member->second, value, member->first->text, member->first->text_length);
			} else if ((member->flags & JS_FLAG_COMPUTED) == 0U &&
			    (member->first->kind == JS_NODE_NUMBER || member->first->kind == JS_NODE_BIGINT)) {
				name = expr_key_function_name(fc, member->first, 0, &length);
				js_compile_expression_named(fc, member->second, value, name, length);
			} else {
				js_compile_expression(fc, member->second, value);
			}
		} else {
			js_load_value(fc, value, VM_VALUE_UNDEFINED);
		}

		/* A computed name's field: the key the class evaluated. */
		if ((member->flags & JS_FLAG_COMPUTED) != 0U) {
			js_load_binding(fc, member->raw, member->raw_length, key);
			if (anonymous)
				js_emit3(fc, VM_OP_SET_FUNCTION_NAME, value, key, 0);
			js_emit3(fc, VM_OP_DEFINE_ELEM, object, key, value);
			continue;
		}

		/* A private field on this. */
		if (member->first->kind == JS_NODE_PRIVATE_NAME) {
			expr_private_key(fc, member->first, key);
			js_emit3(fc, VM_OP_PRIVATE_DEFINE, object, key, value);
			continue;
		}

		/* A data property on this; a numeric key names an anonymous function when it runs. */
		constant = expr_property_key(fc, member->first);
		if (!named && anonymous) {
			js_emit2(fc, VM_OP_LOAD_CONST, key, constant);
			js_emit3(fc, VM_OP_SET_FUNCTION_NAME, value, key, 0);
		}
		js_emit3(fc, VM_OP_DEFINE_PROP, object, constant, value);
	}
	if (!statics)
		fc->compiler->field_depth--;

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/*
 * Calls a class's instance fields' function, which its constructor's
 * scope sees in the class's hidden binding, with a register's object as
 * this.
 */
void
js_compile_field_init_call(
	struct js_function_compiler *fc,
	uint32_t object)
{
	uint32_t mark;
	uint32_t function;
	uint32_t first;

	/* The function, called with no arguments (from a register of the frame); its result is not used. */
	mark = fc->temp_top;
	function = js_temp(fc);
	first = js_temp(fc);
	js_load_binding(fc, fc->info->field_init_name, fc->info->field_init_length, function);
	js_emit5(fc, VM_OP_CALL, function, function, object, first, 0);
	fc->temp_top = mark;
}

/*
 * Throws a new error of a kind (enum vm_error_kind) with a message when
 * the code runs.
 */
void
js_emit_throw_error(
	struct js_function_compiler *fc,
	int kind,
	const char *text)
{
	struct vm_string *string;
	uint32_t constant;

	/* The message as a constant. */
	string = vm_string_from_utf8(fc->compiler->realm->heap, text, strlen(text));
	if (string == NULL)
		js_compile_out_of_memory(fc->compiler);
	constant = js_constant(fc, vm_value_cell(string));

	/* The throw. */
	js_emit2(fc, VM_OP_THROW_ERROR, (uint32_t)kind, constant);
}

/*
 * Writes a register's value to an assignment target: a name or a
 * property.  Any other target (such as a call) is a ReferenceError
 * when the assignment runs.
 */
void
js_store_target(
	struct js_function_compiler *fc,
	struct js_node *target,
	uint32_t source,
	enum js_store_place where)
{
	struct js_node *place;
	struct expr_reference reference;
	uint32_t mark;
	uint32_t object;
	uint32_t saved_line;
	uint32_t saved_column;

	/* A name: an element's or a head's write stands at it. */
	place = expr_unwrap(target);
	saved_line = fc->line;
	saved_column = fc->column;
	if (place->kind == JS_NODE_IDENTIFIER) {
		if (where != JS_STORE_HERE && place->line != 0) {
			fc->line = place->line;
			fc->column = place->column;
		}
		js_store_binding(fc, place, place->text, place->text_length, source);
		fc->line = saved_line;
		fc->column = saved_column;
		return;
	}

	/* A property: its object and key, then the write. */
	if (place->kind == JS_NODE_MEMBER) {
		mark = fc->temp_top;
		expr_member_reference(fc, place, &reference);
		expr_store_member(fc, place, &reference, source, where);
		fc->line = saved_line;
		fc->column = saved_column;
		fc->temp_top = mark;
		return;
	}

	/* A pattern takes the parts of the value. */
	if (place->kind == JS_NODE_ARRAY_PATTERN || place->kind == JS_NODE_OBJECT_PATTERN) {
		js_bind_pattern(fc, place, source, JS_BIND_ASSIGN);
		return;
	}

	/* Anything else is evaluated, then cannot be assigned. */
	mark = fc->temp_top;
	object = js_temp(fc);
	js_compile_expression(fc, place, object);
	js_emit_throw_error(fc, VM_ERROR_REFERENCE, "Invalid left-hand side in assignment");
	fc->temp_top = mark;
}

/*
 * Puts the this of a constructor whose arrow functions call super(...) in
 * its frame: those calls bind the hidden binding, which the frame does not
 * see until this copies it there, before an instruction that reads this
 * from the frame.
 */
void
js_sync_this(
	struct js_function_compiler *fc)
{
	uint32_t mark;
	uint32_t value;
	int binds;

	/* Only such a constructor. */
	binds = expr_binds_super(fc);
	if (!binds)
		return;

	/* The hidden this, the empty value while none is bound. */
	mark = fc->temp_top;
	value = js_temp(fc);
	expr_raw_this(fc, value);
	js_emit1(fc, VM_OP_BIND_THIS, value);
	fc->temp_top = mark;
}

/* Reads this: an arrow function's is the one of the function around it (its hidden binding). */
static void
expr_this(
	struct js_function_compiler *fc,
	uint32_t target)
{
	uint16_t flags;

	/* An arrow function reads the this of the function around it. */
	if ((fc->info->node->flags & JS_FLAG_ARROW) != 0U && !fc->info->program) {
		js_load_binding(fc, js_this_name, JS_THIS_NAME_LENGTH, target);
		return;
	}

	/* So does a direct eval's code that may call super(), which binds it. */
	if (fc->info->program && fc->compiler->eval_record != NULL) {
		flags = vm_string_at(fc->compiler->eval_record, 0);
		if ((flags & VM_EVAL_RECORD_SUPER_CALL) != 0U) {
			js_load_binding(fc, js_this_name, JS_THIS_NAME_LENGTH, target);
			return;
		}
	}

	/* Any other function its own (which its arrow functions' super(...) may have bound). */
	js_sync_this(fc);
	js_emit1(fc, VM_OP_LOAD_THIS, target);
}

/* Reads the hidden this, the empty value included (this not bound yet), with no check. */
static void
expr_raw_this(
	struct js_function_compiler *fc,
	uint32_t target)
{
	struct js_binding *binding;
	uint32_t hops;

	/* The binding, which the scope pass declared where super(...) is called. */
	binding = js_scope_resolve(fc, js_this_name, JS_THIS_NAME_LENGTH, &hops);
	if (binding->in_env)
		js_emit4(fc, VM_OP_GET_ENV, target, fc->env_register, hops, binding->location);
	else
		js_emit2(fc, VM_OP_MOV, target, binding->location);
}

/* Writes the hidden this, whatever it holds (the caller saw to it that it may be bound now). */
static void
expr_put_raw_this(
	struct js_function_compiler *fc,
	uint32_t source)
{
	struct js_binding *binding;
	uint32_t hops;

	/* The binding, which the scope pass declared where super(...) is called. */
	binding = js_scope_resolve(fc, js_this_name, JS_THIS_NAME_LENGTH, &hops);
	if (binding->in_env) {
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, hops, binding->location, source);
	} else {
		js_emit2(fc, VM_OP_MOV, binding->location, source);
	}
}

/* Tells whether a function is a constructor whose arrow functions call super(...), which bind its this for it. */
static int
expr_binds_super(
	const struct js_function_compiler *fc)
{
	const struct js_binding *binding;

	/* An arrow function and a program have no constructor's this of their own. */
	if (fc->info->program || (fc->info->node->flags & JS_FLAG_ARROW) != 0U)
		return 0;

	/* The function's own hidden binding of itself, which the scope pass declares for such a super(...). */
	for (binding = fc->info->scope->bindings; binding != NULL; binding = binding->next) {
		if (binding->kind == JS_BINDING_SUPER_CALLEE)
			return 1;
	}
	return 0;
}

/* Reads the home object for super: a method's own, or for an arrow function the method's around it. */
static void
expr_home(
	struct js_function_compiler *fc,
	const struct js_node *node,
	uint32_t target)
{
	UNUSED_PARAMETER(node);

	/* An arrow function reads the hidden binding of the method around it. */
	if ((fc->info->node->flags & JS_FLAG_ARROW) != 0U && !fc->info->program) {
		js_load_binding(fc, js_home_name, JS_HOME_NAME_LENGTH, target);
		return;
	}

	/* A direct eval's code reads that of the method around its call. */
	if (fc->info->program && fc->compiler->eval_record != NULL) {
		js_load_binding(fc, js_home_name, JS_HOME_NAME_LENGTH, target);
		return;
	}

	/* A method its own. */
	js_emit1(fc, VM_OP_LOAD_HOME, target);
}

/*
 * Compiles super(...) in a derived class's constructor: the parent
 * constructs, the object becomes this (and the hidden this of the arrow
 * functions inside), then the instance fields are defined on it.
 */
static void
expr_super_call(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_binding *binding;
	uint32_t mark;
	uint32_t arguments;
	uint32_t first;
	uint32_t count;
	uint32_t hops;
	int spread;

	/* An arrow function's call, and that of a constructor whose arrow functions call too, goes through the hidden bindings. */
	if (!fc->info->program && ((fc->info->node->flags & JS_FLAG_ARROW) != 0U || expr_binds_super(fc))) {
		expr_super_call_shared(fc, node, target);
		return;
	}

	/* So does a direct eval's code, for the constructor around its call. */
	if (fc->info->program && fc->compiler->eval_record != NULL) {
		expr_super_call_shared(fc, node, target);
		return;
	}

	/* Else only a derived class's constructor itself. */
	if (fc->info->class_node == NULL || fc->info->class_node->first == NULL)
		js_compile_unsupported(fc->compiler, node, "super outside a derived class's constructor");

	/* The construction, with the arguments in registers or, with a spread, an array. */
	mark = fc->temp_top;
	spread = expr_has_spread(node->second);
	if (spread) {
		arguments = js_temp(fc);
		expr_spread_list(fc, node->second, arguments);
		js_emit2(fc, VM_OP_SUPER_CONSTRUCT_ARRAY, target, arguments);
	} else {
		first = expr_arguments(fc, node->second, &count);
		js_emit3(fc, VM_OP_SUPER_CONSTRUCT, target, first, count);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;

	/* The arrow functions inside read this through the hidden binding, set now. */
	binding = js_scope_resolve(fc, js_this_name, JS_THIS_NAME_LENGTH, &hops);
	if (binding != NULL && binding->kind == JS_BINDING_THIS)
		js_store_binding(fc, node, js_this_name, JS_THIS_NAME_LENGTH, target);

	/* The instance fields, on the object just made. */
	if (fc->info->field_init != NULL)
		js_compile_field_init_call(fc, target);
}

/*
 * Compiles super(...) where the constructor's this is kept in the hidden
 * binding: in an arrow function inside a derived class's constructor, in a
 * direct eval's code there, and in that constructor itself.  The parent
 * constructs with the constructor's function and new.target; then, unless
 * this is bound already, the object becomes this and the instance fields
 * are defined on it.
 */
static void
expr_super_call_shared(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t mark;
	uint32_t arguments;
	uint32_t callee;
	uint32_t new_target;
	uint32_t so_far;
	uint32_t fields;
	uint32_t test;
	uint32_t first;
	uint32_t done;

	/* The arguments in an array, then what the constructor keeps of itself. */
	mark = fc->temp_top;
	arguments = js_temp(fc);
	expr_spread_list(fc, node->second, arguments);
	callee = js_temp(fc);
	new_target = js_temp(fc);
	js_load_binding(fc, js_super_callee_name, JS_SUPER_CALLEE_NAME_LENGTH, callee);
	js_load_binding(fc, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, new_target);
	js_emit4(fc, VM_OP_SUPER_CALL, target, callee, new_target, arguments);

	/* this is bound once: what it holds is read after the construction, which may have bound it. */
	so_far = js_temp(fc);
	expr_raw_this(fc, so_far);
	js_emit1(fc, VM_OP_CHECK_UNBOUND, so_far);
	expr_put_raw_this(fc, target);

	/* The instance fields, when the class has some, on the object just made. */
	fields = js_temp(fc);
	test = js_temp(fc);
	first = js_temp(fc);
	done = js_label_new(fc);
	js_load_binding(fc, js_super_fields_name, JS_SUPER_FIELDS_NAME_LENGTH, fields);
	js_emit2(fc, VM_OP_IS_NULLISH, test, fields);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, done);
	js_emit5(fc, VM_OP_CALL, fields, fields, target, first, 0);
	js_label_place(fc, done);

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Reads new.target, or import.meta. */
static void
expr_new_target(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	int is_target;

	/* import.meta: the object of the module, from the program's hidden binding. */
	is_target = js_text_is(node->text, node->text_length, "target");
	if (!is_target) {
		expr_load_binding_plain(fc, js_import_meta_name, JS_IMPORT_META_NAME_LENGTH, target, 0);
		return;
	}

	/* In an instance field's initializer it is undefined. */
	if ((node->flags & JS_FLAG_FIELD_NEW_TARGET) != 0U) {
		js_load_value(fc, target, VM_VALUE_UNDEFINED);
		return;
	}
	if (fc->info->program && fc->compiler->eval_record != NULL) {
		expr_load_binding_plain(fc, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, target, 0);
		return;
	}
	if (fc->info->program)
		js_compile_unsupported(fc->compiler, node, "new.target outside a function");

	/* An arrow function reads the new.target of the function around it from that function's hidden binding. */
	if ((fc->info->node->flags & JS_FLAG_ARROW) != 0U) {
		expr_load_binding_plain(fc, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, target, 0);
		return;
	}

	/* The frame's new.target. */
	js_emit1(fc, VM_OP_LOAD_NEW_TARGET, target);
}

/* Makes a class's private names (one per name, shared by a getter and a setter) and binds them. */
static void
expr_private_names(
	struct js_function_compiler *fc,
	struct js_node *class_node)
{
	struct js_node *member;
	const uint16_t *text;
	size_t length;
	uint32_t mark;
	uint32_t made;
	uint32_t constant;
	int seen;

	/* Each member with a private name not seen before it. */
	mark = fc->temp_top;
	made = js_temp(fc);
	for (member = class_node->second; member != NULL; member = member->next) {
		if (member->kind != JS_NODE_METHOD && member->kind != JS_NODE_FIELD)
			continue;
		if (member->first->kind != JS_NODE_PRIVATE_NAME)
			continue;
		seen = expr_private_seen(class_node, member);
		if (seen)
			continue;

		/* A new private name described as #x, bound to the hidden const. */
		text = js_private_name(fc->compiler, member->first, &length);
		constant = js_constant_string(fc, text, length);
		js_emit2(fc, VM_OP_NEW_PRIVATE_NAME, made, constant);
		js_init_binding(fc, text, length, made);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Loads a private name's key (the value of its class's hidden const) into a register. */
static void
expr_private_key(
	struct js_function_compiler *fc,
	struct js_node *name,
	uint32_t target)
{
	const uint16_t *text;
	size_t length;

	/* The hidden binding "#x". */
	text = js_private_name(fc->compiler, name, &length);
	js_load_binding(fc, text, length, target);
}

/* Tells whether a class member's private name was declared by an earlier member (a getter and its setter). */
static int
expr_private_seen(
	const struct js_node *class_node,
	const struct js_node *member)
{
	const struct js_node *earlier;
	int same;

	/* Each member before it with a private name. */
	for (earlier = class_node->second; earlier != member; earlier = earlier->next) {
		if (earlier->kind != JS_NODE_METHOD && earlier->kind != JS_NODE_FIELD)
			continue;
		if (earlier->first->kind != JS_NODE_PRIVATE_NAME)
			continue;
		same = js_text_equal(earlier->first->text, earlier->first->text_length, member->first->text, member->first->text_length);
		if (same)
			return 1;
	}

	/* None has it. */
	return 0;
}

/* Compiles one method, getter or setter of a class onto its prototype or (static) its constructor. */
static void
expr_class_method(
	struct js_function_compiler *fc,
	struct js_node *member,
	uint32_t constructor,
	uint32_t prototype)
{
	struct vm_code *code;
	const uint16_t *name;
	const uint16_t *code_name;
	size_t length;
	size_t code_length;
	uint32_t mark;
	uint32_t key;
	uint32_t function;
	uint32_t home;
	uint32_t kind;
	uint32_t constant;

	/* What it is: a method, or a getter's or setter's half. */
	kind = 0;
	if (member->op == JS_PROPERTY_GET)
		kind = 1;
	else if (member->op == JS_PROPERTY_SET)
		kind = 2;

	/* The key: computed into a register, or a constant loaded into it. */
	mark = fc->temp_top;
	key = js_temp(fc);
	function = js_temp(fc);
	name = NULL;
	length = 0;
	code_name = NULL;
	code_length = 0;
	if ((member->flags & JS_FLAG_COMPUTED) != 0U) {
		js_compile_expression(fc, member->first, key);
		js_emit2(fc, VM_OP_TO_PROPERTY_KEY, key, key);
	} else if (member->first->kind == JS_NODE_PRIVATE_NAME) {
		expr_private_key(fc, member->first, key);
		name = js_private_name(fc->compiler, member->first, &length);
		code_name = expr_key_function_name(fc, member->first, kind, &code_length);
	} else {
		constant = expr_property_key(fc, member->first);
		js_emit2(fc, VM_OP_LOAD_CONST, key, constant);
		if (member->first->kind == JS_NODE_IDENTIFIER || member->first->kind == JS_NODE_STRING) {
			name = member->first->text;
			length = member->first->text_length;
		}
		code_name = expr_key_function_name(fc, member->first, kind, &code_length);
	}

	/* The function, named after a plain or private key (its code's name has an accessor's "get " or "set " and a number's or a BigInt's numeral). */
	code = js_compile_function_or_stub(fc->compiler, fc, member->second, code_name, code_length);
	constant = js_constant(fc, vm_value_cell(code));
	js_emit3(fc, VM_OP_NEW_CLOSURE, function, constant, fc->env_register);

	/* A computed or numeric key's method, and an accessor's half ("get " or "set " before it), take the key's name when they run. */
	if (name == NULL || kind != 0U)
		js_emit3(fc, VM_OP_SET_FUNCTION_NAME, function, key, kind);

	/* Where it goes. */
	home = prototype;
	if ((member->flags & JS_FLAG_STATIC) != 0U)
		home = constructor;
	js_emit4(fc, VM_OP_DEFINE_METHOD, home, key, function, kind);
	fc->temp_top = mark;
}

/*
 * Compiles an optional chain: its value, or undefined when a value before
 * one of its ?. is undefined or null (the rest of the chain is skipped).
 */
static void
expr_optional_chain(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t saved;
	uint32_t end;

	/* The chain's own place to leave to (a chain inside it has its own). */
	saved = fc->chain_label;
	fc->chain_label = js_label_new(fc);
	end = js_label_new(fc);

	/* The chain's value. */
	js_compile_expression(fc, node->first, target);
	js_emit_jump(fc, VM_OP_JUMP, 0, end);

	/* Leaving it early gives undefined. */
	js_label_place(fc, fc->chain_label);
	js_load_value(fc, target, VM_VALUE_UNDEFINED);
	js_label_place(fc, end);
	fc->chain_label = saved;
}

/* Leaves the optional chain when a node has ?. and the value before it is undefined or null. */
static void
expr_optional_check(
	struct js_function_compiler *fc,
	const struct js_node *node,
	uint32_t value)
{
	uint32_t mark;
	uint32_t test;

	/* Only a node written with ?. inside a chain. */
	if ((node->flags & JS_FLAG_OPTIONAL) == 0U)
		return;
	if (fc->chain_label == JS_LABEL_UNPLACED)
		return;

	/* Nullish holds exactly for undefined and null. */
	mark = fc->temp_top;
	test = js_temp(fc);
	js_emit2(fc, VM_OP_IS_NULLISH, test, value);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, fc->chain_label);
	fc->temp_top = mark;
}

/*
 * Compiles a template literal: its strings and its substitutions (each
 * converted with ToString) joined in order.
 */
static void
expr_template(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *part;
	uint32_t mark;
	uint32_t joined;
	uint32_t piece;
	uint32_t constant;
	int first;

	/* The text so far and the next piece, in temporaries of their own. */
	mark = fc->temp_top;
	joined = js_temp(fc);
	piece = js_temp(fc);

	/* Each part in turn: a string as it is, a substitution converted to a string. */
	first = 1;
	for (part = node->first; part != NULL; part = part->next) {
		if (part->kind == JS_NODE_TEMPLATE_STRING) {
			constant = js_constant_string(fc, part->text, part->text_length);
			js_emit2(fc, VM_OP_LOAD_CONST, piece, constant);
		} else {
			js_compile_expression(fc, part, piece);
			js_emit2(fc, VM_OP_TO_STRING, piece, piece);
		}

		/* The first piece starts the text; each later one is joined to it. */
		if (first) {
			js_emit2(fc, VM_OP_MOV, joined, piece);
			first = 0;
		} else {
			js_emit3(fc, VM_OP_ADD, joined, joined, piece);
		}
	}

	/* A template without parts is the empty string. */
	if (first) {
		constant = js_constant_string(fc, node->text, 0);
		js_emit2(fc, VM_OP_LOAD_CONST, joined, constant);
	}

	/* The text is the value. */
	js_emit2(fc, VM_OP_MOV, target, joined);
	fc->temp_top = mark;
}

/*
 * Compiles a tagged template: the tag is called (with a property's object
 * as this) with the array of the strings, whose raw property is the array
 * of their raw texts, and then each substitution's value.
 */
static void
expr_tagged_template(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *tag;
	struct js_node *part;
	uint32_t mark;
	uint32_t function;
	uint32_t this_value;
	uint32_t key;
	uint32_t base;
	uint32_t first;
	uint32_t count;

	/* The function and this: a property's object, or undefined. */
	mark = fc->temp_top;
	function = js_temp(fc);
	this_value = js_temp(fc);
	tag = expr_unwrap(node->first);
	if (tag->kind == JS_NODE_MEMBER) {
		key = js_temp(fc);
		base = expr_member_base(fc, tag);
		expr_member_parts(fc, tag, this_value, key, base);
		expr_member_get(fc, tag, this_value, key, base, function);
	} else if (tag->kind == JS_NODE_IDENTIFIER) {
		expr_callee_name(fc, node->first, function, this_value);
	} else {
		js_compile_expression(fc, node->first, function);
		js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
	}

	/* The arguments' registers, which follow each other: the strings, then one per substitution. */
	first = fc->temp_top;
	count = 1;
	js_temp(fc);
	for (part = node->second->first; part != NULL; part = part->next) {
		if (part->kind == JS_NODE_TEMPLATE_STRING)
			continue;
		js_temp(fc);
		count++;
	}

	/* The strings, then each substitution's value. */
	expr_template_strings(fc, node->second, first);
	count = 1;
	for (part = node->second->first; part != NULL; part = part->next) {
		if (part->kind == JS_NODE_TEMPLATE_STRING)
			continue;
		js_compile_expression(fc, part, first + count);
		count++;
	}

	/* The call. */
	js_emit5(fc, VM_OP_CALL, target, function, this_value, first, count);
	fc->temp_top = mark;
}

/*
 * Compiles the loading of a tagged template's array of strings: the cooked strings (undefined
 * for one whose escapes are not valid), with the array of the raw texts as
 * its raw property.  The standard keeps one frozen array per place in the
 * source (GetTemplateObject), which the instruction makes when it first runs
 * from constants of the place's own: each part's cooked and raw text, in
 * pairs that follow one another.
 */
static void
expr_template_strings(
	struct js_function_compiler *fc,
	struct js_node *template,
	uint32_t target)
{
	struct js_node *part;
	uint32_t first;
	uint32_t count;
	uint32_t constant;

	/* Each string's cooked and raw text (a template has at least one, empty when it has no text). */
	first = 0;
	count = 0;
	for (part = template->first; part != NULL; part = part->next) {
		if (part->kind != JS_NODE_TEMPLATE_STRING)
			continue;

		/* The cooked text, or undefined. */
		if ((part->flags & JS_FLAG_INVALID_COOKED) != 0U) {
			constant = js_constant_append(fc, VM_VALUE_UNDEFINED);
		} else {
			constant = js_constant_append_string(fc, part->text, part->text_length);
		}

		/* The first part's constant begins the run. */
		if (count == 0)
			first = constant;

		/* The raw text follows it. */
		(void)js_constant_append_string(fc, part->raw, part->raw_length);
		count++;
	}

	/* The strings of this place. */
	js_emit3(fc, VM_OP_TEMPLATE_OBJECT, target, first, count);
}

/* Writes a value to one name (or, for an assignment, one target) of a pattern. */
static void
expr_bind_leaf(
	struct js_function_compiler *fc,
	struct js_node *target,
	uint32_t value,
	int mode)
{
	/* A let's or const's name is declared. */
	if (mode == JS_BIND_INIT && target->kind == JS_NODE_IDENTIFIER) {
		js_init_binding(fc, target->text, target->text_length, value);
		return;
	}

	/* A var's name, or any target of an assignment. */
	js_store_target(fc, target, value, JS_STORE_ELEMENT);
}

/* Binds a pattern with a default: the default replaces a value that is undefined. */
static void
expr_bind_default(
	struct js_function_compiler *fc,
	struct js_node *pattern,
	uint32_t value,
	int mode)
{
	struct js_node *inner;
	uint32_t mark;
	uint32_t chosen;
	uint32_t test;
	uint32_t given;

	/* The value, kept apart from the register it came in. */
	mark = fc->temp_top;
	chosen = js_temp(fc);
	test = js_temp(fc);
	js_emit2(fc, VM_OP_MOV, chosen, value);

	/* Only undefined takes the default (an anonymous function takes a name's name). */
	given = js_label_new(fc);
	js_load_value(fc, test, VM_VALUE_UNDEFINED);
	js_emit3(fc, VM_OP_STRICT_EQ, test, chosen, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, given);
	inner = expr_unwrap(pattern->first);
	if (inner->kind == JS_NODE_IDENTIFIER) {
		js_compile_expression_named(fc, pattern->second, chosen, inner->text, inner->text_length);
	} else {
		js_compile_expression(fc, pattern->second, chosen);
	}

	/* The default was taken, or the value was not undefined. */
	js_label_place(fc, given);

	/* The target takes the value chosen. */
	js_bind_pattern(fc, pattern->first, chosen, mode);
	fc->temp_top = mark;
}

/*
 * Binds an object pattern: each property's target takes the value's
 * property, and a rest takes a new object of the other own enumerable
 * properties.  undefined and null cannot be destructured.
 */
static void
expr_bind_object(
	struct js_function_compiler *fc,
	struct js_node *pattern,
	uint32_t value,
	int mode)
{
	struct js_node *property;
	struct js_node *member;
	struct expr_reference reference;
	uint32_t mark;
	uint32_t excluded;
	uint32_t key;
	uint32_t part;
	uint32_t constant;
	uint32_t held;
	int computed;
	int has_rest;

	/* undefined and null have no properties to take. */
	js_emit1(fc, VM_OP_CHECK_COERCIBLE, value);

	/* With a rest, the keys taken are listed to leave them out of it. */
	mark = fc->temp_top;
	excluded = js_temp(fc);
	key = js_temp(fc);
	part = js_temp(fc);
	has_rest = 0;
	for (property = pattern->first; property != NULL; property = property->next) {
		if (property->kind == JS_NODE_REST)
			has_rest = 1;
	}

	/* A rest needs the list of the keys taken. */
	if (has_rest)
		js_emit1(fc, VM_OP_NEW_ARRAY, excluded);

	/* Each property in order. */
	for (property = pattern->first; property != NULL; property = property->next) {
		/* The rest: the properties not taken (a property it is assigned to is evaluated first). */
		if (property->kind == JS_NODE_REST) {
			held = fc->temp_top;
			member = expr_pattern_member(property->first, mode);
			if (member != NULL)
				expr_member_reference(fc, member, &reference);
			js_emit3(fc, VM_OP_OBJECT_REST, part, value, excluded);
			if (member != NULL) {
				expr_bind_reference(fc, property->first, member, &reference, part);
				fc->temp_top = held;
				continue;
			}
			js_bind_pattern(fc, property->first, part, mode);
			continue;
		}

		/* The key: computed into a register, or a constant. */
		computed = (property->flags & JS_FLAG_COMPUTED) != 0U;
		if (computed) {
			js_compile_expression(fc, property->first, key);
			js_emit2(fc, VM_OP_TO_PROPERTY_KEY, key, key);
		} else {
			constant = expr_property_key(fc, property->first);
		}

		/* A property assigned to is evaluated before the value is read. */
		held = fc->temp_top;
		member = expr_pattern_member(property->second, mode);
		if (member != NULL)
			expr_member_reference(fc, member, &reference);

		/* The property's value. */
		if (computed) {
			js_emit3(fc, VM_OP_GET_ELEM, part, value, key);
		} else {
			js_emit2(fc, VM_OP_LOAD_CONST, key, constant);
			js_emit3(fc, VM_OP_GET_PROP, part, value, constant);
		}

		/* A key taken is left out of the rest. */
		if (has_rest)
			js_emit2(fc, VM_OP_ARRAY_PUSH, excluded, key);

		/* The property's target takes its value. */
		if (member != NULL) {
			expr_bind_reference(fc, property->second, member, &reference, part);
			fc->temp_top = held;
		} else {
			js_bind_pattern(fc, property->second, part, mode);
		}
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/*
 * Binds an array pattern: the value is iterated, each element's target
 * takes the next value (undefined past the end), a hole skips one, and a
 * rest takes an array of the values left.  A property assigned to is
 * evaluated before the iteration moves on for it.
 */
static void
expr_bind_array(
	struct js_function_compiler *fc,
	struct js_node *pattern,
	uint32_t value,
	int mode)
{
	struct js_node *element;
	struct js_node *member;
	struct expr_reference reference;
	struct js_finally *handler;
	uint32_t held;
	uint32_t mark;
	uint32_t iterator;
	uint32_t part;
	uint32_t caught;
	uint32_t start;
	uint32_t end;
	uint32_t after;
	uint32_t landing;
	int generator;
	int yields;

	/* The iteration of the value. */
	mark = fc->temp_top;
	iterator = js_temp(fc);
	part = js_temp(fc);
	caught = js_temp(fc);
	js_emit2(fc, VM_OP_ITER_START, iterator, value);

	/* Only a generator has a yield, at which a return may leave the pattern. */
	yields = 0;
	generator = !fc->info->program && (fc->info->node->flags & JS_FLAG_GENERATOR) != 0U;
	if (generator)
		yields = expr_list_yields(fc->compiler, pattern->first);

	/* Such a return closes the iteration, so it goes through here as through a finally block. */
	handler = NULL;
	if (yields) {
		handler = wb_arena_zalloc(fc->compiler->arena, sizeof(*handler));
		if (handler == NULL)
			js_compile_out_of_memory(fc->compiler);
		handler->outer = fc->finally;
		handler->entry_label = js_label_new(fc);
		handler->kind_register = js_temp(fc);
		handler->value_register = js_temp(fc);
		handler->next_code = JS_COMPLETION_JUMPS;
		fc->finally = handler;
		fc->finally_depth++;
	}
	start = js_here(fc);

	/* Each element in order. */
	for (element = pattern->first; element != NULL; element = element->next) {
		/* The rest: an array of the values left. */
		if (element->kind == JS_NODE_REST) {
			held = fc->temp_top;
			member = expr_pattern_member(element->first, mode);
			if (member != NULL)
				expr_member_reference(fc, member, &reference);
			js_emit2(fc, VM_OP_ITER_REST, part, iterator);
			if (member != NULL) {
				expr_bind_reference(fc, element->first, member, &reference, part);
				fc->temp_top = held;
				continue;
			}
			js_bind_pattern(fc, element->first, part, mode);
			continue;
		}

		/* A hole moves on without reading the value. */
		if (element->kind == JS_NODE_HOLE) {
			js_emit1(fc, VM_OP_ITER_SKIP, iterator);
			continue;
		}

		/* A property assigned to is evaluated before the value is taken. */
		held = fc->temp_top;
		member = expr_pattern_member(element, mode);
		if (member != NULL)
			expr_member_reference(fc, member, &reference);

		/* The element's target takes the next value. */
		js_emit2(fc, VM_OP_ITER_NEXT, part, iterator);
		if (member != NULL) {
			expr_bind_reference(fc, element, member, &reference, part);
			fc->temp_top = held;
			continue;
		}
		js_bind_pattern(fc, element, part, mode);
	}

	/* The end of what the targets did. */
	end = js_here(fc);
	if (handler != NULL) {
		fc->finally = handler->outer;
		fc->finally_depth--;
	}

	/* An iteration the pattern did not finish is closed (ws074-p087). */
	js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 0);
	after = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP, 0, after);

	/* An exception while the targets took their values closes it too, quietly, and goes on. */
	landing = js_label_new(fc);
	js_label_place(fc, landing);
	js_emit_handler(fc, start, end, landing, caught);
	js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 1);
	js_emit1(fc, VM_OP_THROW, caught);

	/* A return at a yield closes it, then returns (through the finally blocks further out). */
	if (handler != NULL) {
		js_label_place(fc, handler->entry_label);
		js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 0);
		js_emit_return(fc, handler->value_register);
	}
	js_label_place(fc, after);

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/*
 * Tells whether a yield is among the nodes of a list or under them. A list
 * too deep to walk is taken to have one.
 */
static int
expr_list_yields(
	struct js_compiler *compiler,
	const struct js_node *node)
{
	int deep;
	int yields;

	/* The walk goes no deeper than a compile may. */
	deep = js_stack_is_deep(compiler->stack_start);
	if (deep)
		return 1;

	/* Each node of the list, with what is under it. */
	yields = 0;
	for (; node != NULL && !yields; node = node->next) {
		if (node->kind == JS_NODE_YIELD)
			yields = 1;
		if (!yields)
			yields = expr_list_yields(compiler, node->first);
		if (!yields)
			yields = expr_list_yields(compiler, node->second);
		if (!yields)
			yields = expr_list_yields(compiler, node->third);
		if (!yields)
			yields = expr_list_yields(compiler, node->fourth);
	}
	return yields;
}

/* Tells whether a list of arguments has a spread. */
static int
expr_has_spread(
	const struct js_node *list)
{
	/* Each argument. */
	for (; list != NULL; list = list->next) {
		if (list->kind == JS_NODE_SPREAD)
			return 1;
	}

	/* None is a spread. */
	return 0;
}

/* Gathers a list of arguments with spreads into a new array. */
static void
expr_spread_list(
	struct js_function_compiler *fc,
	struct js_node *list,
	uint32_t array)
{
	struct js_node *argument;
	uint32_t mark;
	uint32_t value;

	/* The array. */
	js_emit1(fc, VM_OP_NEW_ARRAY, array);

	/* Each argument: a spread's values, or the value. */
	mark = fc->temp_top;
	value = js_temp(fc);
	for (argument = list; argument != NULL; argument = argument->next) {
		if (argument->kind == JS_NODE_SPREAD) {
			js_compile_expression(fc, argument->first, value);
			js_emit2(fc, VM_OP_ARRAY_SPREAD, array, value);
		} else {
			js_compile_expression(fc, argument, value);
			js_emit2(fc, VM_OP_ARRAY_PUSH, array, value);
		}
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Compiles a function expression: its code unit, and a closure over the running environment. */
static void
expr_function(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	const uint16_t *name,
	size_t length)
{
	struct vm_code *code;
	uint32_t constant;

	/* A function with its own name keeps it; an anonymous one takes the given name. */
	if (node->text != NULL) {
		name = NULL;
		length = 0;
	}

	/* The code unit, a constant of this one. */
	code = js_compile_function_or_stub(fc->compiler, fc, node, name, length);
	constant = js_constant(fc, vm_value_cell(code));

	/* The closure. */
	js_emit3(fc, VM_OP_NEW_CLOSURE, target, constant, fc->env_register);
}

/* Compiles an array literal: each element pushed in order, a hole leaving a gap. */
static void
expr_array(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *element;
	uint32_t mark;
	uint32_t value;

	/* The array. */
	js_emit1(fc, VM_OP_NEW_ARRAY, target);

	/* Each element. */
	mark = fc->temp_top;
	value = js_temp(fc);
	for (element = node->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_HOLE) {
			js_emit1(fc, VM_OP_ARRAY_HOLE, target);
			continue;
		}

		/* A spread appends every value of its iterable. */
		if (element->kind == JS_NODE_SPREAD) {
			js_compile_expression(fc, element->first, value);
			js_emit2(fc, VM_OP_ARRAY_SPREAD, target, value);
			continue;
		}

		/* The value at the end. */
		js_compile_expression(fc, element, value);
		js_emit2(fc, VM_OP_ARRAY_PUSH, target, value);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Compiles an object literal: each property defined in order (accessors in halves, __proto__ as the prototype). */
static void
expr_object(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *property;
	struct js_node *key_node;
	struct vm_code *code;
	const uint16_t *code_name;
	size_t code_length;
	uint32_t mark;
	uint32_t key;
	uint32_t value;
	uint32_t constant;
	uint32_t prefix;
	int computed;
	int anonymous;
	int proto;
	int named;

	/* The object. */
	js_emit1(fc, VM_OP_NEW_OBJECT, target);

	/* Each property. */
	mark = fc->temp_top;
	key = js_temp(fc);
	value = js_temp(fc);
	for (property = node->first; property != NULL; property = property->next) {
		/* A spread copies the own enumerable properties of its value. */
		if (property->op == JS_PROPERTY_SPREAD) {
			js_compile_expression(fc, property->second, value);
			js_emit2(fc, VM_OP_COPY_DATA, target, value);
			continue;
		}

		/* The key: computed into a register, or a constant (loaded when an instruction needs it in one). */
		key_node = property->first;
		computed = 0;
		if ((property->flags & JS_FLAG_COMPUTED) != 0U)
			computed = 1;
		constant = 0;
		if (computed) {
			js_compile_expression(fc, key_node, key);
			js_emit2(fc, VM_OP_TO_PROPERTY_KEY, key, key);
		} else {
			constant = expr_property_key(fc, key_node);
			js_emit2(fc, VM_OP_LOAD_CONST, key, constant);
		}

		/* The value; an anonymous function takes a plain key's name (an accessor's with "get " or "set " before it over the key its node keeps, a number's numeral). */
		prefix = 0;
		if (property->op == JS_PROPERTY_GET)
			prefix = 1;
		else if (property->op == JS_PROPERTY_SET)
			prefix = 2;
		named = 0;
		if (!computed && (key_node->kind == JS_NODE_IDENTIFIER || key_node->kind == JS_NODE_STRING))
			named = 1;
		code_name = NULL;
		code_length = 0;
		if (!computed)
			code_name = expr_key_function_name(fc, key_node, prefix, &code_length);
		if (code_name != NULL && prefix != 0U && property->second->kind == JS_NODE_FUNCTION) {
			code = js_compile_function_or_stub(fc->compiler, fc, property->second, code_name, code_length);
			js_emit3(fc, VM_OP_NEW_CLOSURE, value, js_constant(fc, vm_value_cell(code)), fc->env_register);
		} else if (code_name != NULL) {
			js_compile_expression_named(fc, property->second, value, code_name, code_length);
		} else {
			js_compile_expression(fc, property->second, value);
		}

		/* An anonymous function under any other key, and an accessor's half ("get " or "set " before it), take the key's name when they run. */
		anonymous = expr_is_anonymous_function(property->second);
		if (prefix != 0U || (!named && anonymous))
			js_emit3(fc, VM_OP_SET_FUNCTION_NAME, value, key, prefix);

		/* A method or an accessor's half has the object as its home object, for super. */
		if (property->op == JS_PROPERTY_GET || property->op == JS_PROPERTY_SET || property->op == JS_PROPERTY_METHOD)
			js_emit2(fc, VM_OP_SET_HOME, value, target);

		/* An accessor's half. */
		if (property->op == JS_PROPERTY_GET) {
			js_emit3(fc, VM_OP_DEFINE_GETTER, target, key, value);
			continue;
		}

		/* A setter's half. */
		if (property->op == JS_PROPERTY_SET) {
			js_emit3(fc, VM_OP_DEFINE_SETTER, target, key, value);
			continue;
		}

		/* __proto__: value sets the prototype instead of defining a property. */
		proto = expr_is_proto(property);
		if (proto) {
			js_emit2(fc, VM_OP_SET_PROTO, target, value);
			continue;
		}

		/* A data property. */
		if (computed) {
			js_emit3(fc, VM_OP_DEFINE_ELEM, target, key, value);
		} else {
			js_emit3(fc, VM_OP_DEFINE_PROP, target, constant, value);
		}
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Makes the constant key of a property's plain key: a name, a string, a number or a BigInt (its decimal numeral). */
static uint32_t
expr_property_key(
	struct js_function_compiler *fc,
	const struct js_node *key)
{
	vm_key property_key;
	const uint16_t *numeral;
	uint32_t constant;
	size_t length;
	int status;

	/* A name or a string is its text. */
	if (key->kind == JS_NODE_IDENTIFIER || key->kind == JS_NODE_STRING) {
		constant = js_constant_key(fc, key->text, key->text_length);
		return constant;
	}

	/* A BigInt is its decimal numeral's key. */
	if (key->kind == JS_NODE_BIGINT) {
		numeral = expr_bigint_key(fc, key, &length);
		constant = js_constant_key(fc, numeral, length);
		return constant;
	}

	/* A number is its string's key, which never moves and needs no pin. */
	if (key->kind != JS_NODE_NUMBER)
		js_compile_unsupported(fc->compiler, key, "this kind of property key");
	status = vm_to_key(fc->compiler->realm, vm_value_number(key->number), &property_key);
	if (status != 0)
		js_compile_out_of_memory(fc->compiler);

	/* Reports its constant. */
	constant = js_constant(fc, property_key);
	return constant;
}

/*
 * Gives the name the code of a function defined under a plain or private
 * key has (as V8's parser names it, before anything runs): a name's or a
 * string's text, a private name with its "#", a number's or a BigInt's
 * decimal numeral, with "get " or "set " before an accessor's (prefix 1 or
 * 2); NULL for another key.  What runs later names the function the same
 * (SetFunctionName).
 */
static const uint16_t *
expr_key_function_name(
	struct js_function_compiler *fc,
	struct js_node *key,
	uint32_t prefix,
	size_t *length)
{
	static const char *const prefixes[] = { "", "get ", "set " };
	struct wb_buffer numeral;
	const uint16_t *text;
	const char *bytes;
	uint16_t *units;
	size_t text_length;
	size_t head;
	size_t index;
	int error;

	/* A name or a string is its text, a private name its "#" and text, a BigInt its numeral's units; a number its numeral. */
	*length = 0;
	text = NULL;
	bytes = NULL;
	wb_buffer_init(&numeral);
	if (key->kind == JS_NODE_IDENTIFIER || key->kind == JS_NODE_STRING || key->kind == JS_NODE_PRIVATE_NAME ||
	    key->kind == JS_NODE_BIGINT) {
		if (key->kind == JS_NODE_PRIVATE_NAME) {
			text = js_private_name(fc->compiler, key, &text_length);
		} else if (key->kind == JS_NODE_BIGINT) {
			text = expr_bigint_key(fc, key, &text_length);
		} else {
			text = key->text;
			text_length = key->text_length;
		}
		if (prefix == 0U) {
			*length = text_length;
			return text;
		}
	} else if (key->kind == JS_NODE_NUMBER) {
		error = vm_number_to_text(key->number, 10, &numeral);
		if (error != 0) {
			wb_buffer_release(&numeral);
			js_compile_out_of_memory(fc->compiler);
		}
		bytes = wb_buffer_string(&numeral);
		text_length = numeral.length;
	} else {
		return NULL;
	}

	/* The prefix and the text, in the arena. */
	head = strlen(prefixes[prefix]);
	units = wb_arena_alloc(fc->compiler->arena, (head + text_length + 1U) * sizeof(uint16_t));
	if (units == NULL) {
		wb_buffer_release(&numeral);
		js_compile_out_of_memory(fc->compiler);
	}
	for (index = 0; index < head; index++)
		units[index] = (uint16_t)(unsigned char)prefixes[prefix][index];
	for (index = 0; index < text_length; index++)
		units[head + index] = text != NULL ? text[index] : (uint16_t)(unsigned char)bytes[index];
	wb_buffer_release(&numeral);

	/* Succeeded: the name. */
	*length = head + text_length;
	return units;
}

/*
 * Tells whether an expression is an anonymous function definition (a
 * function, an arrow or a class without its own name, in any parentheses),
 * which takes the name of what it is defined as.
 */
static int
expr_is_anonymous_function(
	const struct js_node *node)
{
	/* Parentheses keep the definition anonymous. */
	while (node->kind == JS_NODE_PARENTHESIZED)
		node = node->first;

	/* Only a function or a class, and only without a name. */
	if (node->kind != JS_NODE_FUNCTION && node->kind != JS_NODE_CLASS)
		return 0;
	if (node->text != NULL)
		return 0;

	/* It is. */
	return 1;
}

/* Tells whether a property of an object literal is __proto__: value (which sets the prototype). */
static int
expr_is_proto(
	const struct js_node *property)
{
	const struct js_node *key;
	int spelled;

	/* Only a plain key: value property. */
	if (property->op != JS_PROPERTY_INIT)
		return 0;
	if ((property->flags & (JS_FLAG_COMPUTED | JS_FLAG_SHORTHAND)) != 0U)
		return 0;

	/* The key spells __proto__ as a name or a string. */
	key = property->first;
	if (key->kind != JS_NODE_IDENTIFIER && key->kind != JS_NODE_STRING)
		return 0;
	spelled = js_text_is(key->text, key->text_length, "__proto__");
	if (!spelled)
		return 0;

	/* It is. */
	return 1;
}

/* Compiles a unary operator. */
static void
expr_unary(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t opcode;

	/* typeof and delete look at their operand's form. */
	if (node->op == JS_P_TYPEOF) {
		expr_typeof(fc, node->first, target);
		return;
	}

	/* delete looks at what it deletes. */
	if (node->op == JS_P_DELETE) {
		expr_delete(fc, node->first, target);
		return;
	}

	/* The operand. */
	js_compile_expression(fc, node->first, target);

	/* void is undefined after it. */
	if (node->op == JS_P_VOID) {
		js_load_value(fc, target, VM_VALUE_UNDEFINED);
		return;
	}

	/* The operator on the value. */
	switch (node->op) {
	case JS_P_NOT:
		opcode = VM_OP_NOT;
		break;
	case JS_P_MINUS:
		opcode = VM_OP_NEG;
		break;
	case JS_P_PLUS:
		opcode = VM_OP_TO_NUMBER;
		break;
	case JS_P_TILDE:
		opcode = VM_OP_BIT_NOT;
		break;
	default:
		js_compile_unsupported(fc->compiler, node, "this unary operator");
	}

	/* The operator on the value, in place. */
	js_emit2(fc, opcode, target, target);
}

/* Compiles typeof: a name no scope declares is undefined rather than a ReferenceError. */
static void
expr_typeof(
	struct js_function_compiler *fc,
	struct js_node *operand,
	uint32_t target)
{
	struct js_binding *binding;
	struct js_node *place;
	uint32_t hops;

	/* A global name is read without the error. */
	place = expr_unwrap(operand);
	binding = NULL;
	if (place->kind == JS_NODE_IDENTIFIER)
		binding = js_scope_resolve(fc, place->text, place->text_length, &hops);
	if (place->kind == JS_NODE_IDENTIFIER && (binding == NULL || expr_passes_with(fc, place->text, place->text_length))) {
		expr_load_binding_with(fc, place->text, place->text_length, target, 1);
	} else {
		js_compile_expression(fc, operand, target);
	}

	/* The type's name. */
	js_emit2(fc, VM_OP_TYPEOF, target, target);
}

/* Compiles delete: of a property, of a global name, or of anything else (true). */
static void
expr_delete(
	struct js_function_compiler *fc,
	struct js_node *operand,
	uint32_t target)
{
	struct js_node *place;
	uint32_t mark;
	uint32_t object;
	uint32_t key;
	uint32_t base;
	uint32_t constant;
	uint32_t end;

	/* A property. */
	place = expr_unwrap(operand);
	if (place->kind == JS_NODE_OPTIONAL_CHAIN && place->first->kind == JS_NODE_MEMBER && place->first->second->kind == JS_NODE_PRIVATE_NAME)
		js_compile_fail(fc->compiler, place->first, "delete cannot remove a private field");
	if (place->kind == JS_NODE_MEMBER) {
		if (place->second->kind == JS_NODE_PRIVATE_NAME)
			js_compile_fail(fc->compiler, place, "delete cannot remove a private field");
		if ((place->flags & JS_FLAG_OPTIONAL) != 0U)
			expr_unsupported(fc, place);
		if (place->first->kind == JS_NODE_SUPER) {
			mark = fc->temp_top;
			object = js_temp(fc);
			key = js_temp(fc);
			base = js_temp(fc);
			expr_member_parts(fc, place, object, key, base);
			js_emit_throw_error(fc, VM_ERROR_REFERENCE, "delete cannot remove a property reached through 'super'");
			fc->temp_top = mark;
			return;
		}
		mark = fc->temp_top;
		object = js_temp(fc);
		js_compile_expression(fc, place->first, object);
		if ((place->flags & JS_FLAG_COMPUTED) != 0U) {
			key = js_temp(fc);
			js_compile_expression(fc, place->second, key);
			js_emit3(fc, expr_strict_opcode(fc, VM_OP_DELETE_ELEM), target, object, key);
		} else {
			constant = js_constant_key(fc, place->second->text, place->second->text_length);
			js_emit3(fc, expr_strict_opcode(fc, VM_OP_DELETE_PROP), target, object, constant);
		}

		/* The temporaries are free again. */
		fc->temp_top = mark;
		return;
	}

	/* A name: a with object that binds it loses it; a global is deleted from the global object; a declared one stays (false). */
	if (place->kind == JS_NODE_IDENTIFIER) {
		if (expr_passes_with(fc, place->text, place->text_length)) {
			end = js_label_new(fc);
			expr_with_search(fc, place->text, place->text_length, EXPR_WITH_DELETE, target, 0, end);
			expr_delete_name(fc, place, target);
			js_label_place(fc, end);
			return;
		}
		expr_delete_name(fc, place, target);
		return;
	}

	/* Anything else is evaluated and deleted trivially. */
	js_compile_expression(fc, operand, target);
	js_load_value(fc, target, VM_VALUE_TRUE);
}

/* Compiles delete of a name past any with object: a global is deleted from the global object; a declared one stays (false). */
static void
expr_delete_name(
	struct js_function_compiler *fc,
	struct js_node *place,
	uint32_t target)
{
	struct js_binding *binding;
	uint32_t mark;
	uint32_t object;
	uint32_t hops;
	uint32_t constant;
	uint32_t global;
	uint32_t end;

	/* A declared name stays (false). */
	binding = js_scope_resolve(fc, place->text, place->text_length, &hops);
	if (binding != NULL) {
		js_load_value(fc, target, VM_VALUE_FALSE);
		return;
	}

	/* A global is deleted from the global object (in scoped code, from the scope object that has it). */
	constant = js_constant_key(fc, place->text, place->text_length);
	if (fc->compiler->scoped) {
		mark = fc->temp_top;
		object = js_temp(fc);
		global = js_label_new(fc);
		end = js_label_new(fc);
		js_emit2(fc, VM_OP_FIND_SCOPE, object, constant);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, object, global);
		js_emit3(fc, expr_strict_opcode(fc, VM_OP_DELETE_PROP), target, object, constant);
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, global);
		js_emit2(fc, VM_OP_DELETE_GLOBAL, target, constant);
		js_label_place(fc, end);
		fc->temp_top = mark;
		return;
	}
	js_emit2(fc, VM_OP_DELETE_GLOBAL, target, constant);
}

/* Compiles ++ and --: the new number is written back; the value is the new one (prefix) or the old number (postfix). */
static void
expr_update(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	uint32_t before_line,
	uint32_t before_column)
{
	struct js_node *place;
	uint32_t mark;
	uint32_t object;
	uint32_t key;
	uint32_t base;
	uint32_t updated;
	uint32_t opcode;
	uint32_t write_line;
	uint32_t write_column;
	int is_member;

	/* The operand's current value (a property's object and key are kept for the write, which stands at the node). */
	write_line = fc->line;
	write_column = fc->column;
	place = expr_unwrap(node->first);
	mark = fc->temp_top;
	object = js_temp(fc);
	key = js_temp(fc);
	base = expr_member_base(fc, place);
	updated = js_temp(fc);
	is_member = 0;
	if (place->kind == JS_NODE_MEMBER) {
		is_member = 1;
		expr_member_parts(fc, place, object, key, base);
		expr_read_at(fc, place, before_line, before_column);
		expr_member_read(fc, place, object, key, base, target);
	} else if (place->kind == JS_NODE_IDENTIFIER) {
		expr_read_at(fc, place, before_line, before_column);
		js_load_binding(fc, place->text, place->text_length, target);
	} else {
		js_compile_expression(fc, place, target);
		js_emit_throw_error(fc, VM_ERROR_REFERENCE, "Invalid left-hand side expression in update operation");
		fc->temp_top = mark;
		return;
	}

	/* The old value as a number, and the new one. */
	opcode = VM_OP_INC;
	if (node->op == JS_P_DECREMENT)
		opcode = VM_OP_DEC;
	js_emit2(fc, VM_OP_TO_NUMERIC, target, target);
	js_emit2(fc, opcode, updated, target);

	/* The new value written back; the prefix form's value is the new one. */
	fc->line = write_line;
	fc->column = write_column;
	if (is_member) {
		expr_member_put(fc, place, object, key, base, updated);
	} else {
		js_store_binding(fc, place, place->text, place->text_length, updated);
	}

	/* The prefix form's value is the new one. */
	if ((node->flags & JS_FLAG_PREFIX) != 0U)
		js_emit2(fc, VM_OP_MOV, target, updated);
	fc->temp_top = mark;
}

/* Reports the opcode of a binary operator (and whether its result is negated: != and !==). */
static uint32_t
expr_binary_opcode(
	int op,
	int *negate)
{
	/* The operators by their punctuator (the compound assignments' too). */
	*negate = 0;
	switch (op) {
	case JS_P_PLUS:
	case JS_P_PLUS_ASSIGN:
		return VM_OP_ADD;
	case JS_P_MINUS:
	case JS_P_MINUS_ASSIGN:
		return VM_OP_SUB;
	case JS_P_STAR:
	case JS_P_STAR_ASSIGN:
		return VM_OP_MUL;
	case JS_P_SLASH:
	case JS_P_SLASH_ASSIGN:
		return VM_OP_DIV;
	case JS_P_PERCENT:
	case JS_P_PERCENT_ASSIGN:
		return VM_OP_MOD;
	case JS_P_POWER:
	case JS_P_POWER_ASSIGN:
		return VM_OP_EXP;
	case JS_P_SHL:
	case JS_P_SHL_ASSIGN:
		return VM_OP_SHL;
	case JS_P_SAR:
	case JS_P_SAR_ASSIGN:
		return VM_OP_SAR;
	case JS_P_SHR:
	case JS_P_SHR_ASSIGN:
		return VM_OP_SHR;
	case JS_P_AMP:
	case JS_P_AMP_ASSIGN:
		return VM_OP_BIT_AND;
	case JS_P_BAR:
	case JS_P_BAR_ASSIGN:
		return VM_OP_BIT_OR;
	case JS_P_CARET:
	case JS_P_CARET_ASSIGN:
		return VM_OP_BIT_XOR;
	case JS_P_LT:
		return VM_OP_LESS;
	case JS_P_GT:
		return VM_OP_GREATER;
	case JS_P_LE:
		return VM_OP_LESS_EQ;
	case JS_P_GE:
		return VM_OP_GREATER_EQ;
	case JS_P_EQ:
		return VM_OP_LOOSE_EQ;
	case JS_P_NE:
		*negate = 1;
		return VM_OP_LOOSE_EQ;
	case JS_P_STRICT_EQ:
		return VM_OP_STRICT_EQ;
	case JS_P_STRICT_NE:
		*negate = 1;
		return VM_OP_STRICT_EQ;
	case JS_P_INSTANCEOF:
		return VM_OP_INSTANCEOF;
	case JS_P_IN:
		return VM_OP_IN;
	default:
		break;
	}

	/* No such operator. */
	return VM_OPCODE_COUNT;
}

/*
 * Compiles a binary or logical operator.  A long row of them is compiled
 * from the left in a loop: the value so far is always in the target, and
 * the parser gives every operator of the row the place of its first operand.
 */
static void
expr_operators(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node **chain;
	size_t count;
	size_t index;

	/* A long row: the deepest operator with its two operands, then each other one with its right operand. */
	chain = js_operator_chain(fc->compiler->arena, node, &count);
	if (chain != NULL) {
		js_compile_expression(fc, chain[count - 1U], target);

		/* The others, from the deepest back to the node. */
		for (index = count - 1U; index != 0U; index--)
			expr_operator(fc, chain[index - 1U], target);
		return;
	}

	/* #x in o has no left value. */
	if (node->first->kind == JS_NODE_PRIVATE_NAME) {
		expr_private_in(fc, node, target);
		return;
	}

	/* A short row: the left operand, then the operator. */
	js_compile_expression(fc, node->first, target);
	expr_operator(fc, node, target);
}

/* Compiles an operator whose left operand's value is in the target: its right operand, then the operator. */
static void
expr_operator(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	/* &&, || and ?? skip the right operand when the left decides; the others do not. */
	if (node->kind == JS_NODE_LOGICAL)
		expr_logical(fc, node, target);
	else
		expr_binary(fc, node, target);
}

/* Compiles #x in o: whether the object has the private member. */
static void
expr_private_in(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t mark;
	uint32_t right;

	/* The private name's key in the target, the object in a temporary. */
	mark = fc->temp_top;
	right = js_temp(fc);
	expr_private_key(fc, node->first, target);
	js_compile_expression(fc, node->second, right);

	/* The test, then the temporary is given back. */
	js_emit3(fc, VM_OP_PRIVATE_IN, target, target, right);
	fc->temp_top = mark;
}

/* Compiles a binary operator whose left operand is in the target: the right, then the operator. */
static void
expr_binary(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t mark;
	uint32_t right;
	uint32_t opcode;
	int negate;

	/* The operator. */
	opcode = expr_binary_opcode(node->op, &negate);
	if (opcode == VM_OPCODE_COUNT)
		expr_unsupported(fc, node);

	/* The right operand. */
	mark = fc->temp_top;
	right = js_temp(fc);
	js_compile_expression(fc, node->second, right);

	/* The operator, negated for != and !==. */
	js_emit3(fc, opcode, target, target, right);
	if (negate)
		js_emit2(fc, VM_OP_NOT, target, target);
	fc->temp_top = mark;
}

/* Compiles &&, || or ?? whose left side is in the target: the right side runs only when the left does not decide. */
static void
expr_logical(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t end;

	/* The left side, in the target, decides first. */
	end = js_label_new(fc);
	if (node->op == JS_P_AND) {
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, target, end);
	} else if (node->op == JS_P_OR) {
		js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, target, end);
	} else {
		expr_nullish_jump(fc, target, end);
	}

	/* Otherwise the right side's value. */
	js_compile_expression(fc, node->second, target);
	js_label_place(fc, end);
}

/* Jumps to a label unless a value is undefined or null (what ?? keeps). */
static void
expr_nullish_jump(
	struct js_function_compiler *fc,
	uint32_t value,
	uint32_t label)
{
	uint32_t mark;
	uint32_t test;

	/* Nullish holds exactly for undefined and null. */
	mark = fc->temp_top;
	test = js_temp(fc);
	js_emit2(fc, VM_OP_IS_NULLISH, test, value);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, label);
	fc->temp_top = mark;
}

/* Compiles the conditional operator. */
static void
expr_conditional(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t otherwise;
	uint32_t end;

	/* The test. */
	js_compile_expression(fc, node->first, target);
	otherwise = js_label_new(fc);
	end = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, target, otherwise);

	/* The consequent, then around the alternate. */
	js_compile_expression(fc, node->second, target);
	js_emit_jump(fc, VM_OP_JUMP, 0, end);

	/* The alternate. */
	js_label_place(fc, otherwise);
	js_compile_expression(fc, node->third, target);
	js_label_place(fc, end);
}

/*
 * Compiles an assignment: plain (=), compound (+= and the others: read,
 * operate, write) or logical (&&=, ||=, ??=).  Its value is the value
 * written.  The write stands at the operator, the assignment's own place,
 * as V8 reports a failing write (a setter's caller, a read-only
 * property, a constant); the rest stands at the target.
 */
static void
expr_assign(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	uint32_t before_line,
	uint32_t before_column)
{
	struct js_node *left;
	uint32_t mark;
	uint32_t object;
	uint32_t key;
	uint32_t base;
	uint32_t right;
	uint32_t opcode;
	uint32_t write_line;
	uint32_t write_column;
	int negate;
	int is_member;

	/* The operator's place is kept for the write; until then the target's is the current one. */
	write_line = fc->line;
	write_column = fc->column;
	if (node->first->line != 0) {
		fc->line = node->first->line;
		fc->column = node->first->column;
	}

	/* The logical assignments short-circuit. */
	left = expr_unwrap(node->first);
	if (node->op == JS_P_AND_ASSIGN || node->op == JS_P_OR_ASSIGN || node->op == JS_P_NULLISH_ASSIGN) {
		expr_assign_logical(fc, node, left, target, write_line, write_column, before_line, before_column);
		return;
	}

	/* A pattern takes the parts of the value, which is the assignment's value. */
	if (left->kind == JS_NODE_ARRAY_PATTERN || left->kind == JS_NODE_OBJECT_PATTERN) {
		mark = fc->temp_top;
		right = js_temp(fc);
		js_compile_expression(fc, node->second, right);
		js_bind_pattern(fc, left, right, JS_BIND_ASSIGN);
		js_emit2(fc, VM_OP_MOV, target, right);
		fc->temp_top = mark;
		return;
	}

	/* A call cannot be assigned: evaluate the target and throw ReferenceError without evaluating the right side. */
	if (left->kind != JS_NODE_IDENTIFIER && left->kind != JS_NODE_MEMBER) {
		js_store_target(fc, left, target, JS_STORE_HERE);
		return;
	}

	/* A property's object and key first. */
	mark = fc->temp_top;
	object = js_temp(fc);
	key = js_temp(fc);
	base = expr_member_base(fc, left);
	right = js_temp(fc);
	is_member = 0;
	if (left->kind == JS_NODE_MEMBER) {
		is_member = 1;
		expr_member_parts(fc, left, object, key, base);
	}

	/* A plain assignment: the value (an anonymous function takes a name's name). */
	if (node->op == JS_P_ASSIGN) {
		if (is_member) {
			js_compile_expression(fc, node->second, target);
		} else {
			js_compile_expression_named(fc, node->second, target, left->text, left->text_length);
		}
	} else {
		/* A compound one: the current value, the right side, the operator. */
		opcode = expr_binary_opcode(node->op, &negate);
		if (opcode == VM_OPCODE_COUNT)
			expr_unsupported(fc, node);
		expr_read_at(fc, left, before_line, before_column);
		if (is_member) {
			expr_member_read(fc, left, object, key, base, target);
		} else {
			js_load_binding(fc, left->text, left->text_length, target);
		}

		/* The right side, then the operator. */
		js_compile_expression(fc, node->second, right);
		js_emit3(fc, opcode, target, target, right);
	}

	/* The write, at the operator. */
	fc->line = write_line;
	fc->column = write_column;
	if (is_member) {
		expr_member_put(fc, left, object, key, base, target);
	} else {
		js_store_binding(fc, left, left->text, left->text_length, target);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/* Compiles &&=, ||= and ??=: the write (at the operator's place given) happens only when the current value does not decide. */
static void
expr_assign_logical(
	struct js_function_compiler *fc,
	struct js_node *node,
	struct js_node *left,
	uint32_t target,
	uint32_t write_line,
	uint32_t write_column,
	uint32_t before_line,
	uint32_t before_column)
{
	uint32_t mark;
	uint32_t object;
	uint32_t key;
	uint32_t base;
	uint32_t end;
	int is_member;

	/* Only a name or a property. */
	if (left->kind != JS_NODE_IDENTIFIER && left->kind != JS_NODE_MEMBER)
		expr_unsupported(fc, left);

	/* The current value. */
	mark = fc->temp_top;
	object = js_temp(fc);
	key = js_temp(fc);
	base = expr_member_base(fc, left);
	is_member = 0;
	if (left->kind == JS_NODE_MEMBER) {
		is_member = 1;
		expr_member_parts(fc, left, object, key, base);
		expr_read_at(fc, left, before_line, before_column);
		expr_member_read(fc, left, object, key, base, target);
	} else {
		expr_read_at(fc, left, before_line, before_column);
		js_load_binding(fc, left->text, left->text_length, target);
	}

	/* The current value decides first. */
	end = js_label_new(fc);
	if (node->op == JS_P_AND_ASSIGN) {
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, target, end);
	} else if (node->op == JS_P_OR_ASSIGN) {
		js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, target, end);
	} else {
		expr_nullish_jump(fc, target, end);
	}

	/* Otherwise the right side, written at the operator. */
	if (is_member) {
		js_compile_expression(fc, node->second, target);
		fc->line = write_line;
		fc->column = write_column;
		expr_member_put(fc, left, object, key, base, target);
	} else {
		js_compile_expression_named(fc, node->second, target, left->text, left->text_length);
		fc->line = write_line;
		fc->column = write_column;
		js_store_binding(fc, left, left->text, left->text_length, target);
	}

	/* The end, where the current value decided. */
	js_label_place(fc, end);
	fc->temp_top = mark;
}

/* A register for a super property's base (the home object's prototype); any other target needs none (0, never read). */
static uint32_t
expr_member_base(
	struct js_function_compiler *fc,
	const struct js_node *member)
{
	if (member->kind != JS_NODE_MEMBER || member->first->kind != JS_NODE_SUPER)
		return 0;
	return js_temp(fc);
}

/* Computes a property access's object, its key (when computed), and for super the base, into registers. */
static void
expr_member_parts(
	struct js_function_compiler *fc,
	struct js_node *member,
	uint32_t object,
	uint32_t key,
	uint32_t base)
{
	/* super: this, the key (converted when it is used), then the home object's prototype. */
	if (member->first->kind == JS_NODE_SUPER) {
		expr_this(fc, object);
		if ((member->flags & JS_FLAG_COMPUTED) != 0U) {
			js_compile_expression(fc, member->second, key);
		} else {
			js_emit2(fc, VM_OP_LOAD_CONST, key, js_constant_key(fc, member->second->text, member->second->text_length));
		}
		expr_home(fc, member, base);
		js_emit2(fc, VM_OP_LOAD_SUPER_BASE, base, base);
		return;
	}

	/* The object (?. leaves the chain when it is undefined or null), then a computed key or a private name's. */
	js_compile_expression(fc, member->first, object);
	expr_optional_check(fc, member, object);
	if ((member->flags & JS_FLAG_COMPUTED) != 0U)
		js_compile_expression(fc, member->second, key);
	if (member->second->kind == JS_NODE_PRIVATE_NAME)
		expr_private_key(fc, member->second, key);
}

/* Reports the unit of the source being compiled at an offset, 0 when it is not known. */
static uint16_t
expr_source_unit(
	const struct js_function_compiler *fc,
	uint32_t offset)
{
	const struct js_compiler *compiler;

	/* The parsed source, else the string the code units share. */
	compiler = fc->compiler;
	if (offset >= compiler->source_length)
		return 0;
	if (compiler->source != NULL)
		return compiler->source[offset];
	if (compiler->source_string != NULL)
		return vm_string_at(compiler->source_string, offset);
	return 0;
}

/*
 * Makes the place of a property access's key the current position, where
 * V8 reports a read that fails: the name after the dot, or the [ before a
 * computed key (the key itself when the [ is not on its line).
 */
static void
expr_member_at(
	struct js_function_compiler *fc,
	const struct js_node *member)
{
	const struct js_node *key;
	uint32_t offset;
	uint32_t back;
	uint16_t unit;

	/* A key the parser gave no position keeps the current one. */
	key = member->second;
	if (key == NULL || key->line == 0)
		return;
	fc->line = key->line;
	fc->column = key->column;
	if ((member->flags & JS_FLAG_COMPUTED) == 0U)
		return;

	/* The [ before the key, past blanks on the same line. */
	offset = key->offset;
	for (back = 1; back < key->column && back <= offset; back++) {
		unit = expr_source_unit(fc, offset - back);
		if (unit == '[') {
			fc->column = key->column - back;
			return;
		}
		if (unit != ' ' && unit != '\t')
			return;
	}
}

/* Reads a property whose object and key are in registers (the read stands at the key, where V8 reports a failure). */
static void
expr_member_get(
	struct js_function_compiler *fc,
	struct js_node *member,
	uint32_t object,
	uint32_t key,
	uint32_t base,
	uint32_t target)
{
	uint32_t saved_line;
	uint32_t saved_column;

	/* The read's place is its key's (super's stays at the current one). */
	saved_line = fc->line;
	saved_column = fc->column;
	if (member->first->kind != JS_NODE_SUPER)
		expr_member_at(fc, member);
	expr_member_read(fc, member, object, key, base, target);
	fc->line = saved_line;
	fc->column = saved_column;
}

/* Reads a property whose object and key are in registers, at the current position. */
static void
expr_member_read(
	struct js_function_compiler *fc,
	struct js_node *member,
	uint32_t object,
	uint32_t key,
	uint32_t base,
	uint32_t target)
{
	uint32_t constant;

	/* super: the property of the super base, with this (the object) as the receiver. */
	if (member->first->kind == JS_NODE_SUPER) {
		js_emit4(fc, VM_OP_GET_SUPER, target, base, key, object);
		return;
	}

	/* A private member: only the object's own; a computed key is in its register; a name is a constant. */
	if (member->second->kind == JS_NODE_PRIVATE_NAME) {
		js_emit3(fc, VM_OP_PRIVATE_GET, target, object, key);
	} else if ((member->flags & JS_FLAG_COMPUTED) != 0U) {
		js_emit3(fc, VM_OP_GET_ELEM, target, object, key);
	} else {
		constant = js_constant_key(fc, member->second->text, member->second->text_length);
		js_emit3(fc, VM_OP_GET_PROP, target, object, constant);
	}
}

/*
 * Tells whether evaluating a property target's parts gave a place that
 * an operation of the target with none of its own takes (V8 keeps the
 * last one): a computed key that is not a literal, or an object that is
 * not a name or this (a property read, a call).
 */
static int
expr_target_has_place(
	const struct js_node *member)
{
	const struct js_node *object;
	const struct js_node *key;

	/* A computed key evaluated. */
	key = member->second;
	if ((member->flags & JS_FLAG_COMPUTED) != 0U && key->kind != JS_NODE_NUMBER && key->kind != JS_NODE_STRING)
		return 1;

	/* An object that is more than a name or this. */
	object = member->first;
	while (object->kind == JS_NODE_PARENTHESIZED)
		object = object->first;
	return object->kind != JS_NODE_IDENTIFIER && object->kind != JS_NODE_THIS && object->kind != JS_NODE_SUPER;
}

/* Makes the place of the last instruction written the current one. */
static void
expr_inherit(
	struct js_function_compiler *fc)
{
	const struct vm_position *last;

	/* Nothing written yet keeps the current one. */
	if (fc->positions.count == 0)
		return;
	last = wb_vector_at(&fc->positions, fc->positions.count - 1U);
	fc->line = last->line;
	fc->column = last->column;
}

/*
 * Makes current the place of a compound assignment's or an update's read
 * of its target, which V8 gives none of its own: what the target's parts
 * gave, else the place before the expression (a statement's).
 */
static void
expr_read_at(
	struct js_function_compiler *fc,
	const struct js_node *place,
	uint32_t before_line,
	uint32_t before_column)
{
	/* What the parts gave. */
	if (place->kind == JS_NODE_MEMBER && expr_target_has_place(place)) {
		expr_inherit(fc);
		return;
	}

	/* The place before. */
	if (before_line != 0) {
		fc->line = before_line;
		fc->column = before_column;
	}
}

/* Writes a property whose object and key are in registers. */
static void
expr_member_put(
	struct js_function_compiler *fc,
	struct js_node *member,
	uint32_t object,
	uint32_t key,
	uint32_t base,
	uint32_t source)
{
	uint32_t constant;

	/* super: [[Set]] on the super base, with this (the object) as the receiver. */
	if (member->first->kind == JS_NODE_SUPER) {
		js_emit4(fc, expr_strict_opcode(fc, VM_OP_PUT_SUPER), base, key, source, object);
		return;
	}

	/* A private member: only the object's own. */
	if (member->second->kind == JS_NODE_PRIVATE_NAME) {
		js_emit3(fc, VM_OP_PRIVATE_SET, object, key, source);
		return;
	}

	/* A computed key is in its register; a name is a constant. */
	if ((member->flags & JS_FLAG_COMPUTED) != 0U) {
		js_emit3(fc, expr_strict_opcode(fc, VM_OP_PUT_ELEM), object, key, source);
		return;
	}

	/* A name is a constant. */
	constant = js_constant_key(fc, member->second->text, member->second->text_length);
	js_emit3(fc, expr_strict_opcode(fc, VM_OP_PUT_PROP), object, constant, source);
}

/*
 * The opcode of a write or a deletion: the STRICT one where the code is
 * strict but its function is not (a class's heading or computed key).
 */
static uint32_t
expr_strict_opcode(
	const struct js_function_compiler *fc,
	uint32_t opcode)
{
	uint32_t strict;

	/* A function's own instructions already follow its strictness. */
	if (!fc->strict || fc->info->strict)
		return opcode;

	/* The STRICT one of each. */
	switch (opcode) {
	case VM_OP_PUT_PROP:
		strict = VM_OP_PUT_PROP_STRICT;
		break;
	case VM_OP_PUT_ELEM:
		strict = VM_OP_PUT_ELEM_STRICT;
		break;
	case VM_OP_PUT_GLOBAL:
		strict = VM_OP_PUT_GLOBAL_STRICT;
		break;
	case VM_OP_DELETE_PROP:
		strict = VM_OP_DELETE_PROP_STRICT;
		break;
	case VM_OP_DELETE_ELEM:
		strict = VM_OP_DELETE_ELEM_STRICT;
		break;
	case VM_OP_PUT_SUPER:
		strict = VM_OP_PUT_SUPER_STRICT;
		break;
	default:
		strict = opcode;
		break;
	}
	return strict;
}

/*
 * The property an assignment pattern's target writes, through parentheses
 * and a default; NULL for any other target, and for a declaration.
 */
static struct js_node *
expr_pattern_member(
	struct js_node *target,
	int mode)
{
	struct js_node *place;

	/* Only an assignment writes properties. */
	if (mode != JS_BIND_ASSIGN)
		return NULL;

	/* The target itself, or the one a default is given for. */
	place = expr_unwrap(target);
	if (place->kind == JS_NODE_ASSIGNMENT_PATTERN)
		place = expr_unwrap(place->first);
	if (place->kind != JS_NODE_MEMBER)
		return NULL;

	/* Succeeded: the property. */
	return place;
}

/* Evaluates a property's object, key and super base into temporaries, keeping the source position. */
static void
expr_member_reference(
	struct js_function_compiler *fc,
	struct js_node *member,
	struct expr_reference *reference)
{
	uint32_t saved_line;
	uint32_t saved_column;

	/* The registers the parts stay in until the write. */
	reference->object = js_temp(fc);
	reference->key = js_temp(fc);
	reference->base = expr_member_base(fc, member);

	/* The parts, leaving the position as it was for what follows. */
	saved_line = fc->line;
	saved_column = fc->column;
	expr_member_parts(fc, member, reference->object, reference->key, reference->base);
	fc->line = saved_line;
	fc->column = saved_column;
}

/*
 * Writes a value to a property already evaluated.  An element's or a head's
 * write takes what its parts gave, else an element's its object's name, else
 * the key's place.
 */
static void
expr_store_member(
	struct js_function_compiler *fc,
	struct js_node *member,
	const struct expr_reference *reference,
	uint32_t source,
	enum js_store_place where)
{
	struct js_node *object_node;

	/* The position the write stands at. */
	object_node = expr_unwrap(member->first);
	if (where == JS_STORE_HERE) {
		/* At the current position. */
	} else if (expr_target_has_place(member)) {
		expr_inherit(fc);
	} else if (where == JS_STORE_ELEMENT && object_node->kind == JS_NODE_IDENTIFIER && object_node->line != 0) {
		fc->line = object_node->line;
		fc->column = object_node->column;
	} else {
		expr_member_at(fc, member);
	}

	/* The write. */
	expr_member_put(fc, member, reference->object, reference->key, reference->base, source);
}

/* Gives a pattern's property target, evaluated before, the value taken for it (its default's when that is undefined). */
static void
expr_bind_reference(
	struct js_function_compiler *fc,
	struct js_node *target,
	struct js_node *member,
	const struct expr_reference *reference,
	uint32_t value)
{
	struct js_node *place;
	uint32_t mark;
	uint32_t test;
	uint32_t given;
	uint32_t saved_line;
	uint32_t saved_column;

	/* Only undefined takes the default. */
	place = expr_unwrap(target);
	if (place->kind == JS_NODE_ASSIGNMENT_PATTERN) {
		mark = fc->temp_top;
		test = js_temp(fc);
		given = js_label_new(fc);
		js_load_value(fc, test, VM_VALUE_UNDEFINED);
		js_emit3(fc, VM_OP_STRICT_EQ, test, value, test);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, given);
		js_compile_expression(fc, place->second, value);
		js_label_place(fc, given);
		fc->temp_top = mark;
	}

	/* The write, at a pattern element's place. */
	saved_line = fc->line;
	saved_column = fc->column;
	expr_store_member(fc, member, reference, value, JS_STORE_ELEMENT);
	fc->line = saved_line;
	fc->column = saved_column;
}

/* Compiles a property access. */
static void
expr_member(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t mark;
	uint32_t key;
	uint32_t base;

	/* The object into the target itself, a computed key above it, then the read. */
	mark = fc->temp_top;
	key = js_temp(fc);
	base = expr_member_base(fc, node);
	expr_member_parts(fc, node, target, key, base);
	expr_member_get(fc, node, target, key, base, target);
	fc->temp_top = mark;
}

/* Compiles a call: a property's call has the object as this; any other callee has undefined. */
static void
expr_call(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *callee;
	struct js_node *chained;
	uint32_t mark;
	uint32_t function;
	uint32_t this_value;
	uint32_t key;
	uint32_t base;
	uint32_t first;
	uint32_t count;
	uint32_t arguments;
	uint32_t saved_chain;
	uint32_t end;
	int spread;

	/* import() also passes the base URL of the script it is in. */
	if ((node->flags & JS_FLAG_IMPORT_CALL) != 0U) {
		expr_import_call(fc, node, target);
		return;
	}

	/* super(...) constructs with the parent. */
	callee = expr_unwrap(node->first);
	if (callee->kind == JS_NODE_SUPER) {
		expr_super_call(fc, node, target);
		return;
	}

	/* The function and this: a property's object, or undefined. */
	mark = fc->temp_top;
	function = js_temp(fc);
	this_value = js_temp(fc);
	chained = NULL;
	if (callee->kind == JS_NODE_OPTIONAL_CHAIN)
		chained = expr_unwrap(callee->first);
	if (callee->kind == JS_NODE_MEMBER) {
		key = js_temp(fc);
		base = expr_member_base(fc, callee);
		expr_member_parts(fc, callee, this_value, key, base);
		expr_member_get(fc, callee, this_value, key, base, function);
	} else if (chained != NULL && chained->kind == JS_NODE_MEMBER) {
		/* (a?.b)(): the chain's property keeps its object as this; a chain that stopped calls undefined. */
		key = js_temp(fc);
		base = expr_member_base(fc, chained);
		saved_chain = fc->chain_label;
		fc->chain_label = js_label_new(fc);
		end = js_label_new(fc);
		expr_member_parts(fc, chained, this_value, key, base);
		expr_member_get(fc, chained, this_value, key, base, function);
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, fc->chain_label);
		js_load_value(fc, function, VM_VALUE_UNDEFINED);
		js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
		js_label_place(fc, end);
		fc->chain_label = saved_chain;
	} else if (callee->kind == JS_NODE_IDENTIFIER) {
		expr_callee_name(fc, node->first, function, this_value);
	} else {
		js_compile_expression(fc, node->first, function);
		js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
	}

	/* ?.() leaves the chain when the function is undefined or null. */
	expr_optional_check(fc, node, function);

	/* eval(...) is a direct eval when the function is the realm's eval. */
	if (js_is_direct_eval(node)) {
		expr_direct_eval(fc, node, target, function, this_value);
		fc->temp_top = mark;
		return;
	}

	/* With a spread, the arguments are gathered in an array. */
	spread = expr_has_spread(node->second);
	if (spread) {
		arguments = js_temp(fc);
		expr_spread_list(fc, node->second, arguments);
		js_emit4(fc, VM_OP_CALL_ARRAY, target, function, this_value, arguments);
		fc->temp_top = mark;
		return;
	}

	/* The arguments, then the call. */
	first = expr_arguments(fc, node->second, &count);
	js_emit5(fc, VM_OP_CALL, target, function, this_value, first, count);
	fc->temp_top = mark;
}

/*
 * Compiles import(specifier, options): a call of the realm's loader (the
 * function its host set, which no script can name or replace) with the
 * specifier, the options (undefined when none) and, as a third argument, the
 * base URL of the script or module the call is in (undefined when it has
 * none), which the specifier is resolved against.
 */
static void
expr_import_call(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_node *options;
	uint32_t mark;
	uint32_t function;
	uint32_t this_value;
	uint32_t first;

	/* The loader function, taken from the realm and not looked up by a name, called with this undefined. */
	mark = fc->temp_top;
	function = js_temp(fc);
	this_value = js_temp(fc);
	js_emit1(fc, VM_OP_LOAD_IMPORT_LOADER, function);
	js_load_value(fc, this_value, VM_VALUE_UNDEFINED);

	/* Three argument registers, taken together so they follow each other. */
	first = js_temp(fc);
	js_temp(fc);
	js_temp(fc);

	/* The specifier, and the options when there are some. */
	js_compile_expression(fc, node->second, first);
	options = node->second->next;
	if (options != NULL) {
		js_compile_expression(fc, options, first + 1U);
	} else {
		js_load_value(fc, first + 1U, VM_VALUE_UNDEFINED);
	}

	/* The base URL of the running code's script. */
	js_emit1(fc, VM_OP_LOAD_SCRIPT_BASE, first + 2U);

	/* The call. */
	js_emit5(fc, VM_OP_CALL, target, function, this_value, first, 3U);
	fc->temp_top = mark;
}

/*
 * Computes a called name's function and this (a call's callee, a tagged
 * template's tag, either in parentheses): the first with object on the
 * name's way out that binds it gives the function and is this; in scoped
 * code, a global name a scope object binds is called with that object as
 * this; otherwise this is undefined.
 */
static void
expr_callee_name(
	struct js_function_compiler *fc,
	struct js_node *callee,
	uint32_t function,
	uint32_t this_value)
{
	struct js_node *name;
	uint32_t hops;
	uint32_t key;
	uint32_t global;
	uint32_t end;
	int with;
	int scoped;

	/* Code that passes no with and is not scoped reads the name as any expression. */
	name = expr_unwrap(callee);
	with = expr_passes_with(fc, name->text, name->text_length);
	scoped = fc->compiler->scoped && js_scope_resolve(fc, name->text, name->text_length, &hops) == NULL;
	if (!with && !scoped) {
		js_compile_expression(fc, callee, function);
		js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
		return;
	}

	/* The with objects first. */
	end = js_label_new(fc);
	expr_with_search(fc, name->text, name->text_length, EXPR_WITH_CALL, function, this_value, end);

	/* A global of scoped code: the scope object that binds it, or the global object. */
	if (scoped) {
		key = js_constant_key(fc, name->text, name->text_length);
		global = js_label_new(fc);
		js_emit2(fc, VM_OP_FIND_SCOPE, this_value, key);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, this_value, global);
		js_emit3(fc, VM_OP_GET_PROP, function, this_value, key);
		js_emit_jump(fc, VM_OP_JUMP, 0, end);
		js_label_place(fc, global);
		js_emit2(fc, VM_OP_GET_GLOBAL, function, key);
		js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
		js_label_place(fc, end);
		return;
	}

	/* Otherwise the static binding, with this undefined. */
	expr_load_binding_plain(fc, name->text, name->text_length, function, 0);
	js_load_value(fc, this_value, VM_VALUE_UNDEFINED);
	js_label_place(fc, end);
}

/*
 * Compiles the rest of eval(...) once its function and this are known:
 * the arguments, then, when the function is the realm's eval, a direct
 * eval of the first argument in the scopes around the call, and otherwise
 * an ordinary call.
 */
static void
expr_direct_eval(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target,
	uint32_t function,
	uint32_t this_value)
{
	uint32_t arguments;
	uint32_t first;
	uint32_t count;
	uint32_t source;
	uint32_t eval_this;
	uint32_t record;
	uint32_t call;
	uint32_t end;
	int spread;

	/* The arguments, in registers or, with a spread, an array. */
	spread = expr_has_spread(node->second);
	arguments = 0;
	first = 0;
	count = 0;
	if (spread) {
		arguments = js_temp(fc);
		expr_spread_list(fc, node->second, arguments);
	} else {
		first = expr_arguments(fc, node->second, &count);
	}

	/* Another function is an ordinary call. */
	call = js_label_new(fc);
	end = js_label_new(fc);
	source = js_temp(fc);
	js_emit2(fc, VM_OP_IS_EVAL, source, function);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, source, call);

	/* The first argument is the source. */
	if (spread) {
		js_load_number(fc, source, 0);
		js_emit3(fc, VM_OP_GET_ELEM, source, arguments, source);
	} else if (count == 0U) {
		js_load_value(fc, source, VM_VALUE_UNDEFINED);
	} else {
		js_emit2(fc, VM_OP_MOV, source, first);
	}

	/* An arrow function passes the this of the function around it, bound or not (the code checks it); any other's is the frame's. */
	eval_this = target;
	if (!fc->info->program && (fc->info->node->flags & JS_FLAG_ARROW) != 0U) {
		eval_this = js_temp(fc);
		expr_raw_this(fc, eval_this);
	}

	/* The direct eval, which reads the frame's this: a constructor's arrow functions may have bound it. */
	js_sync_this(fc);
	record = js_eval_record(fc, node);
	js_emit5(fc, VM_OP_DIRECT_EVAL, target, source, eval_this, fc->env_register, record);
	js_emit_jump(fc, VM_OP_JUMP, 0, end);

	/* The ordinary call. */
	js_label_place(fc, call);
	if (spread) {
		js_emit4(fc, VM_OP_CALL_ARRAY, target, function, this_value, arguments);
	} else {
		js_emit5(fc, VM_OP_CALL, target, function, this_value, first, count);
	}
	js_label_place(fc, end);
}

/* Compiles new: the constructor, the arguments, then the construction. */
static void
expr_new(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t mark;
	uint32_t constructor;
	uint32_t arguments;
	uint32_t first;
	uint32_t count;
	int spread;

	/* The constructor (it is also new.target). */
	mark = fc->temp_top;
	constructor = js_temp(fc);
	js_compile_expression(fc, node->first, constructor);

	/* With a spread, the arguments are gathered in an array. */
	spread = expr_has_spread(node->second);
	if (spread) {
		arguments = js_temp(fc);
		expr_spread_list(fc, node->second, arguments);
		js_emit3(fc, VM_OP_CONSTRUCT_ARRAY, target, constructor, arguments);
		fc->temp_top = mark;
		return;
	}

	/* The arguments, then the construction. */
	first = expr_arguments(fc, node->second, &count);
	js_emit5(fc, VM_OP_CONSTRUCT, target, constructor, constructor, first, count);
	fc->temp_top = mark;
}

/* Computes a call's arguments into consecutive registers; reports the first and the count. */
static uint32_t
expr_arguments(
	struct js_function_compiler *fc,
	struct js_node *list,
	uint32_t *count)
{
	struct js_node *argument;
	uint32_t first;
	uint32_t index;

	/* One register each, taken together so they follow each other. */
	*count = 0;
	first = fc->temp_top;
	for (argument = list; argument != NULL; argument = argument->next) {
		js_temp(fc);
		(*count)++;
	}

	/* Each argument into its register, in order. */
	index = 0;
	for (argument = list; argument != NULL; argument = argument->next) {
		js_compile_expression(fc, argument, first + index);
		index++;
	}

	/* The first register (with no arguments, where they would start, which must still be one of the frame's). */
	if (fc->register_count <= first)
		fc->register_count = first + 1U;
	return first;
}

/* Finds the expression inside parentheses. */
static struct js_node *
expr_unwrap(
	struct js_node *node)
{
	/* Through each pair of parentheses. */
	while (node->kind == JS_NODE_PARENTHESIZED)
		node = node->first;

	/* The expression inside. */
	return node;
}

/* Lowers synchronous yield* using native iterator records and ordinary suspension/finally paths. */
static void
expr_delegate(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t value;
	uint32_t state;
	uint32_t sent;
	uint32_t how;
	uint32_t outcome;
	uint32_t test;
	uint32_t loop;
	uint32_t complete;
	uint32_t finished;

	/* Evaluate the operand once and cache the actual iterator and its next method. */
	value = js_temp(fc);
	state = js_temp(fc);
	sent = js_temp(fc);
	how = js_temp(fc);
	outcome = js_temp(fc);
	test = js_temp(fc);
	js_compile_expression(fc, node->first, value);
	js_emit2(fc, VM_OP_DELEGATE_START, state, value);
	js_load_value(fc, sent, VM_VALUE_UNDEFINED);
	js_emit2(fc, VM_OP_LOAD_INT, how, VM_RESUME_NEXT);

	/* Each resumption forwards its completion to the iterator before choosing a suspension or exit. */
	loop = js_label_new(fc);
	complete = js_label_new(fc);
	finished = js_label_new(fc);
	js_label_place(fc, loop);
	js_emit5(fc, VM_OP_DELEGATE_STEP, target, state, sent, how, outcome);
	js_emit2(fc, VM_OP_LOAD_INT, test, -1);
	js_emit3(fc, VM_OP_STRICT_EQ, test, outcome, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, complete);
	js_emit3(fc, VM_OP_SUSPEND_RESULT, target, sent, how);
	js_emit_jump(fc, VM_OP_JUMP, 0, loop);

	/* A completed return crosses surrounding finally blocks; other completions become the expression value. */
	js_label_place(fc, complete);
	js_emit2(fc, VM_OP_LOAD_INT, test, VM_RESUME_RETURN);
	js_emit3(fc, VM_OP_STRICT_EQ, test, outcome, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, finished);
	js_emit_return(fc, target);
	js_label_place(fc, finished);
}

/*
 * Lowers yield* in an async generator: each round forwards what the
 * generator was resumed with to the iterator (an async-from-sync iterator
 * when the operand has only a synchronous one), awaits what that gave,
 * and yields the result's value without awaiting it.  A return that
 * resumes the generator is awaited first, and a rejection there turns it
 * into a throw.
 */
static void
expr_delegate_async(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t value;
	uint32_t state;
	uint32_t sent;
	uint32_t how;
	uint32_t outcome;
	uint32_t test;
	uint32_t result;
	uint32_t done;
	uint32_t rejected;
	uint32_t loop;
	uint32_t not_close;
	uint32_t not_plain;
	uint32_t finished;
	uint32_t resumed;
	uint32_t not_return;

	/* Evaluate the operand once and get its async iterator record. */
	value = js_temp(fc);
	state = js_temp(fc);
	sent = js_temp(fc);
	how = js_temp(fc);
	outcome = js_temp(fc);
	test = js_temp(fc);
	result = js_temp(fc);
	done = js_temp(fc);
	rejected = js_temp(fc);
	js_compile_expression(fc, node->first, value);
	js_emit2(fc, VM_OP_ASYNC_DELEGATE_START, state, value);
	js_load_value(fc, sent, VM_VALUE_UNDEFINED);
	js_emit2(fc, VM_OP_LOAD_INT, how, VM_RESUME_NEXT);

	/* Each round forwards the resumption to the iterator. */
	loop = js_label_new(fc);
	not_close = js_label_new(fc);
	not_plain = js_label_new(fc);
	finished = js_label_new(fc);
	resumed = js_label_new(fc);
	not_return = js_label_new(fc);
	js_label_place(fc, loop);
	js_emit5(fc, VM_OP_ASYNC_DELEGATE_CALL, result, state, sent, how, outcome);

	/* A throw the iterator cannot take closes it: its return is awaited and checked, and then a TypeError is thrown. */
	js_emit2(fc, VM_OP_LOAD_INT, test, 1);
	js_emit3(fc, VM_OP_STRICT_EQ, test, outcome, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, not_close);
	expr_await_register(fc, result, result);
	js_emit1(fc, VM_OP_CHECK_OBJECT, result);
	js_emit_throw_error(fc, VM_ERROR_TYPE, "yield* iterator has no throw method");
	js_label_place(fc, not_close);

	/* A return the iterator has no method for returns the value, awaited. */
	js_emit2(fc, VM_OP_LOAD_INT, test, 2);
	js_emit3(fc, VM_OP_STRICT_EQ, test, outcome, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, not_plain);
	expr_await_register(fc, result, result);
	js_emit_return(fc, result);
	js_label_place(fc, not_plain);

	/* What the iterator gave is awaited and must be an object; done ends the delegation. */
	expr_await_register(fc, result, result);
	js_emit1(fc, VM_OP_CHECK_OBJECT, result);
	js_emit3(fc, VM_OP_ITER_RESULT, target, done, result);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, done, finished);

	/* The value is yielded as it is; resumed, what came and how are in sent and how. */
	js_emit3(fc, VM_OP_SUSPEND, target, sent, how);

	/* A return is awaited first: a rejection there is a throw at the yield*. */
	js_emit2(fc, VM_OP_LOAD_INT, test, VM_RESUME_RETURN);
	js_emit3(fc, VM_OP_STRICT_EQ, test, how, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, resumed);
	js_emit3(fc, VM_OP_AWAIT, sent, sent, rejected);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, rejected, resumed);
	js_emit2(fc, VM_OP_LOAD_INT, how, VM_RESUME_THROW);
	js_label_place(fc, resumed);
	js_emit_jump(fc, VM_OP_JUMP, 0, loop);

	/* The iterator is done: a return it was asked for returns the value (awaited), the others give the expression its value. */
	js_label_place(fc, finished);
	js_emit2(fc, VM_OP_LOAD_INT, test, VM_RESUME_RETURN);
	js_emit3(fc, VM_OP_STRICT_EQ, test, how, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, not_return);
	expr_await_register(fc, target, target);
	js_emit_return(fc, target);
	js_label_place(fc, not_return);
}

/*
 * Compiles yield in a generator (ws074-p086): the generator suspends with
 * the value; resumed, the expression's value is what next sent, a throw
 * throws what came, and a return returns it through the finally blocks
 * around.  Delegating yield uses the iterator protocols above.
 */
static void
expr_yield(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t value;
	uint32_t how;
	uint32_t test;
	uint32_t goes_on;
	uint32_t returns;
	int async;

	/* An async generator awaits what it yields, and what a return resumes it with. */
	async = !fc->info->program && (fc->info->node->flags & JS_FLAG_ASYNC) != 0U;

	/* Delegation has its own completion loop and preserves iterator result identity. */
	if ((node->flags & JS_FLAG_DELEGATE) != 0U) {
		if (async) {
			expr_delegate_async(fc, node, target);
			return;
		}
		expr_delegate(fc, node, target);
		return;
	}

	/* The value yielded (undefined without one). */
	value = js_temp(fc);
	how = js_temp(fc);
	if (node->first != NULL) {
		js_compile_expression(fc, node->first, value);
	} else {
		js_load_value(fc, value, VM_VALUE_UNDEFINED);
	}
	if (async)
		expr_await_register(fc, value, value);

	/* The suspension; resumed, target has what came and how says how it came. */
	js_emit3(fc, VM_OP_SUSPEND, value, target, how);

	/* next goes on with the value (how is 0, which is false). */
	goes_on = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, how, goes_on);

	/* return returns the value; throw throws it. */
	test = js_temp(fc);
	returns = js_label_new(fc);
	js_emit2(fc, VM_OP_LOAD_INT, test, VM_RESUME_RETURN);
	js_emit3(fc, VM_OP_STRICT_EQ, test, how, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, returns);
	js_emit1(fc, VM_OP_THROW, target);
	js_label_place(fc, returns);
	if (async)
		expr_await_register(fc, target, target);
	js_emit_return(fc, target);

	/* The generator goes on here with the value in target. */
	js_label_place(fc, goes_on);
}

/*
 * Compiles await in an async function (ws074-p086): the function suspends
 * waiting for the value; resumed, the expression's value is what the
 * promise was fulfilled with, or its reason is thrown here.
 */
static void
expr_await(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	uint32_t value;

	/* The value awaited. */
	value = js_temp(fc);
	js_compile_expression(fc, node->first, value);
	expr_await_register(fc, value, target);
}

/* Awaits the value in a register: target has what it was fulfilled with, or its reason is thrown. */
static void
expr_await_register(
	struct js_function_compiler *fc,
	uint32_t value,
	uint32_t target)
{
	uint32_t how;
	uint32_t goes_on;

	/* The suspension; resumed, target has the value or the reason. */
	how = js_temp(fc);
	js_emit3(fc, VM_OP_AWAIT, value, target, how);

	/* A fulfilled promise goes on with its value; a rejected one throws its reason. */
	goes_on = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, how, goes_on);
	js_emit1(fc, VM_OP_THROW, target);

	/* The function goes on here with the value in target. */
	js_label_place(fc, goes_on);
}

/* Refuses an expression the compiler does not support yet, naming what it is. */
static void
expr_unsupported(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	const char *what;

	/* The construct's name. */
	switch (node->kind) {
	case JS_NODE_TEMPLATE:
	case JS_NODE_TAGGED_TEMPLATE:
		what = "template literals";
		break;
	case JS_NODE_REGEXP:
		what = "regular expressions";
		break;
	case JS_NODE_BIGINT:
		what = "BigInt";
		break;
	case JS_NODE_CLASS:
		what = "classes";
		break;
	case JS_NODE_SUPER:
		what = "super";
		break;
	case JS_NODE_YIELD:
		what = "generators";
		break;
	case JS_NODE_AWAIT:
		what = "async functions";
		break;
	case JS_NODE_META_PROPERTY:
		what = "new.target and import.meta";
		break;
	case JS_NODE_IMPORT_CALL:
		what = "import()";
		break;
	case JS_NODE_SPREAD:
		what = "spread";
		break;
	case JS_NODE_OPTIONAL_CHAIN:
		what = "optional chaining";
		break;
	case JS_NODE_PRIVATE_NAME:
		what = "private names";
		break;
	case JS_NODE_ARRAY_PATTERN:
	case JS_NODE_OBJECT_PATTERN:
	case JS_NODE_ASSIGNMENT_PATTERN:
		what = "destructuring";
		break;
	default:
		what = js_node_kind_name(node->kind);
		break;
	}

	/* The failure. */
	js_compile_unsupported(fc->compiler, node, what);
}

/* Gives the numeral of a BigInt literal that is a key; the compile ends when it cannot. */
static const uint16_t *
expr_bigint_key(
	struct js_function_compiler *fc,
	const struct js_node *key,
	size_t *length)
{
	const uint16_t *numeral;
	int error;

	/* The numeral. */
	numeral = js_bigint_numeral(fc->compiler->realm->heap, fc->compiler->arena, key, length, &error);
	if (numeral == NULL && error == VM_TERMINATED) {
		/* The task was asked to end: the compile stops with that, not as out of memory. */
		fc->compiler->status = VM_TERMINATED;
		longjmp(fc->compiler->failure, 1);
	}
	if (numeral == NULL)
		js_compile_out_of_memory(fc->compiler);

	/* Succeeded: the numeral. */
	return numeral;
}

/* Allocates a BigInt constant's value while keeping its pin outside compiler longjmp paths. */
static vm_value
expr_bigint_value(
	struct vm_heap *heap,
	const char *digits,
	size_t count,
	int radix,
	int *error)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps the result slot registered while BigInt allocation may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &value);
	status = vm_bigint_from_digits(heap, digits, count, radix, 0, &value);
	*error = status;
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return VM_VALUE_EMPTY;
	}

	/* Succeeded: returns the new BigInt before any further collection can run. */
	vm_pin_leave(heap, mark);
	return value;
}

/* Loads a BigInt literal: its digits (a 0x, 0o or 0b prefix, separators, the final n) become a BigInt constant. */
static void
expr_bigint(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	char *digits;
	vm_value value;
	size_t index;
	size_t count;
	size_t length;
	int radix;
	int error;

	/* The text without the final n. */
	length = node->text_length;
	if (length > 0 && node->text[length - 1] == 'n')
		length--;
	index = 0;
	radix = 10;
	if (length > 2 && node->text[0] == '0') {
		if ((node->text[1] | 0x20U) == 'x')
			radix = 16;
		if ((node->text[1] | 0x20U) == 'o')
			radix = 8;
		if ((node->text[1] | 0x20U) == 'b')
			radix = 2;
		if (radix != 10)
			index = 2;
	}

	/* The digits without separators, in the arena (as many as the literal has). */
	digits = wb_arena_alloc(fc->compiler->arena, length - index + 1U);
	if (digits == NULL)
		js_compile_out_of_memory(fc->compiler);
	count = 0;
	for (; index < length; index++) {
		if (node->text[index] == '_')
			continue;
		digits[count++] = (char)node->text[index];
	}

	/* Allocates the BigInt value without pinning inside this longjmp-capable function. */
	value = expr_bigint_value(fc->compiler->realm->heap, digits, count, radix, &error);
	if (error == VM_TERMINATED) {
		/* The task was asked to end: the compile stops with that, not as out of memory. */
		fc->compiler->status = VM_TERMINATED;
		longjmp(fc->compiler->failure, 1);
	}
	if (error != 0)
		js_compile_out_of_memory(fc->compiler);
	js_load_value(fc, target, value);
}

/*
 * Gives a BigInt literal's value as a decimal numeral (what it is as a
 * property key), in an arena.  Reports NULL when there is none, with
 * *error ENOMEM, or VM_TERMINATED when the task was asked to end meanwhile
 * (the work grows with the square of the digits).
 */
const uint16_t *
js_bigint_numeral(
	struct vm_heap *heap,
	struct wb_arena *arena,
	const struct js_node *node,
	size_t *length,
	int *error)
{
	uint16_t *units;
	uint32_t *parts;
	uint32_t radix;
	uint32_t scale;
	uint32_t group;
	uint32_t part;
	uint64_t carry;
	size_t end;
	size_t index;
	size_t count;
	size_t place;
	size_t work;
	size_t written;
	unsigned digit;
	uint16_t c;

	/* The digits: without the final n, after a 0x, 0o or 0b prefix. */
	*error = 0;
	end = node->text_length;
	if (end > 0 && node->text[end - 1] == 'n')
		end--;
	index = 0;
	radix = 10;
	if (end > 2 && node->text[0] == '0') {
		if ((node->text[1] | 0x20U) == 'x')
			radix = 16;
		if ((node->text[1] | 0x20U) == 'o')
			radix = 8;
		if ((node->text[1] | 0x20U) == 'b')
			radix = 2;
		if (radix != 10)
			index = 2;
	}

	/* Room for the value in parts of nine decimal digits, lowest first (a digit in any radix up to 16 is fewer than two of them). */
	parts = wb_arena_alloc(arena, ((end - index) / 4U + 2U) * sizeof(*parts));
	if (parts == NULL) {
		*error = ENOMEM;
		return NULL;
	}

	/* Each group of up to NUMERAL_GROUP digits (separators left out) multiplies the parts so far and adds itself. */
	count = 0;
	work = 0;
	while (index < end) {
		/* The group's value, and what one so long multiplies by. */
		scale = 1U;
		group = 0U;
		for (digit = 0; digit < NUMERAL_GROUP && index < end; index++) {
			c = node->text[index];
			if (c == '_')
				continue;
			if (c <= '9')
				group = group * radix + (uint32_t)(c - '0');
			else
				group = group * radix + (uint32_t)((c | 0x20U) - 'a' + 10U);
			scale *= radix;
			digit++;
		}

		/* The parts by it. */
		carry = group;
		for (place = 0; place < count; place++) {
			carry += (uint64_t)parts[place] * scale;
			parts[place] = (uint32_t)(carry % NUMERAL_PART);
			carry /= NUMERAL_PART;
		}
		if (carry != 0U)
			parts[count++] = (uint32_t)carry;

		/* Now and then, a look for a request to stop. */
		work += count + 1U;
		if (work < NUMERAL_POLL_PARTS)
			continue;
		work = 0;
		*error = vm_heap_check_termination(heap);
		if (*error != 0)
			return NULL;
	}
	if (count == 0)
		parts[count++] = 0U;

	/* The digits as characters, lowest first from the end of their room. */
	units = wb_arena_alloc(arena, count * NUMERAL_PART_DIGITS * sizeof(*units));
	if (units == NULL) {
		*error = ENOMEM;
		return NULL;
	}
	written = count * NUMERAL_PART_DIGITS;
	for (place = 0; place < count; place++) {
		part = parts[place];
		for (digit = 0; digit < NUMERAL_PART_DIGITS; digit++) {
			units[--written] = (uint16_t)('0' + part % 10U);
			part /= 10U;
		}
	}

	/* The highest part's leading zeros are no digits of the numeral (one is left of a zero). */
	end = count * NUMERAL_PART_DIGITS;
	while (written + 1U < end && units[written] == '0')
		written++;

	/* Succeeded: the numeral. */
	*length = end - written;
	return units + written;
}
