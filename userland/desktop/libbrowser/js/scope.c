/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler's scope pass: for the program and each function, the
 * bindings its scopes declare and which of them a nested function refers
 * to (captured).
 *
 * A function's declarations are found first (vars and function
 * declarations anywhere in its body, hoisted, but not inside nested
 * functions), then every name its code uses is resolved outwards through
 * the scopes: the first scope that declares it wins; a name that reaches a
 * function's own scope as "arguments" without a declaration gets that
 * function's arguments object; a name nothing declares is a global.  The
 * program's vars and function declarations are globals too (properties of
 * the global object), listed for the code pass to declare.
 *
 * let and const (ws074-p078) are bindings of the scope of the block, the
 * for statement's head or the switch's cases they are written in, or of
 * the function's scope at the top level of its body; at the top level of
 * the program they are listed for the realm's shared record of them.  A
 * function declaration at the top level of a function or the program is
 * hoisted to it like a var.  A function declaration inside a block is a
 * binding of the block, made when the block is entered; in sloppy code,
 * and only when no let, const, class, catch parameter or parameter of an
 * enclosing scope has its name, the function's var takes it too when the
 * declaration is run (Annex B).  In strict code and in a module it stays
 * in the block.  class is left for the code pass to refuse.
 */

#include "js/compile.h"
#include "js/lazy.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The length of the name arguments. */
#define SCOPE_ARGUMENTS_LENGTH	9U

/* The fewest bindings a scope has before its names are found through a hash index. */
#define SCOPE_INDEX_MIN		16U

/* The fewest UTF-16 units of source of a function's body that is given back (js_outline_body): a shorter one holds little. */
#define SCOPE_OUTLINE_MIN	64U

/* The slots a set of names starts with (a power of two). */
#define SCOPE_NAMES_MIN		16U

/* The marks of a binding in a direct eval's record: a with statement's object (or an eval's vars), a late parameter. */
#define SCOPE_RECORD_WITH	0x1U
#define SCOPE_RECORD_LATE	0x2U

/* The name arguments, as the tree's texts are written (a constant for the life of the program). */
static const uint16_t scope_arguments_name[SCOPE_ARGUMENTS_LENGTH] = {
	'a', 'r', 'g', 'u', 'm', 'e', 'n', 't', 's'
};

static struct js_function_info *scope_function(struct js_compiler *compiler, struct js_scope *parent, struct js_node *node, int program);
static struct js_scope *scope_new(struct js_compiler *compiler, struct js_scope *parent, struct js_function_info *function, int kind);
static struct js_binding *scope_find(const struct js_scope *scope, const uint16_t *name, size_t length);
static uint32_t scope_hash(const uint16_t *name, size_t length);
static int scope_name_listed(const struct js_name_set *set, const uint16_t *name, size_t length);
static void scope_name_list(struct js_compiler *compiler, struct js_name_set *set, const uint16_t *name, size_t length);
static struct js_binding *scope_restored_find(const struct js_scope *scope, const uint16_t *name, size_t length);
static int scope_in_record(const struct js_scope *scope);
static uint32_t scope_function_depth(const struct js_function_info *function);
static uint32_t scope_function_flags(const struct js_function_info *function);
static struct js_scope_record *scope_record_make(struct js_compiler *compiler, struct js_scope *scope, struct js_scope_record *parent);
static void scope_index(struct js_compiler *compiler, struct js_scope *scope);
static struct js_binding *scope_declare(struct js_compiler *compiler, struct js_scope *scope, const uint16_t *name, size_t length, int kind);
struct scope_enclosing {
	const struct scope_enclosing *outer;
	const struct js_node *node;
	int kind;
};
#define SCOPE_ENCLOSING_LIST	0
#define SCOPE_ENCLOSING_CASES	1
#define SCOPE_ENCLOSING_PATTERN	2
static void scope_declare_var(struct js_compiler *compiler, struct js_function_info *info, const struct js_node *target, const uint16_t *name, size_t length);
static void scope_declarations(struct js_compiler *compiler, struct js_function_info *info, struct js_node *list, const struct scope_enclosing *enclosing, int top);
static int scope_is_module(const struct js_function_info *info);
static int scope_reads_name(struct js_compiler *compiler, const struct js_scope *scope, struct js_node *list);
static int scope_outline_reads(const struct js_scope *scope, const struct js_outline *outline);
static int scope_outline_pass(struct js_parser *parser, struct js_node *function, struct js_name_set *names, struct js_scope *around);
static struct js_outline *scope_outline_make(const struct js_parser *parser, const struct js_name_set *names, int uses_this, size_t *size, int *out_of_memory);
static int scope_target_has_name(const struct js_node *target, const uint16_t *name, size_t length);
static int scope_list_declares_lexical(const struct js_node *list, const uint16_t *name, size_t length, int functions);
static void scope_annex_b(struct js_compiler *compiler, struct js_function_info *info, struct js_node *node, const struct scope_enclosing *enclosing);
static int scope_declare_block_function(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_check_lexicals(struct js_compiler *compiler, const struct js_scope *outer, struct js_node *list);
static void scope_declare_function(struct js_compiler *compiler, struct js_function_info *info, struct js_node *node);
static void scope_declare_target(struct js_compiler *compiler, struct js_function_info *info, struct js_node *target);
static void scope_visit_list(struct js_compiler *compiler, struct js_scope *scope, struct js_node *list);
static void scope_visit_outline(struct js_compiler *compiler, struct js_scope *scope, const struct js_outline *outline);
static void scope_visit(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_visit_try(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static int scope_reference(struct js_compiler *compiler, struct js_scope *scope, const uint16_t *name, size_t length);
static int scope_has_own_arguments(const struct js_function_info *info);
static void scope_arrow_this(struct js_compiler *compiler, struct js_scope *scope);
static void scope_arrow_home(struct js_compiler *compiler, struct js_scope *scope);
static void scope_arrow_super(struct js_compiler *compiler, struct js_scope *scope);
static void scope_super_call(struct js_compiler *compiler, struct js_scope *scope, struct js_function_info *owner);
static void scope_meta_property(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_visit_class(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static struct js_node *scope_default_constructor(struct js_compiler *compiler, struct js_node *node);
static struct js_node *scope_new_node(struct js_compiler *compiler, int kind, const struct js_node *place);
static const uint16_t *scope_field_key_name(struct js_compiler *compiler, struct js_node *member, uint32_t ordinal);
static const uint16_t *scope_fields_name(struct js_compiler *compiler, const struct js_node *class_node, size_t *length);
static void scope_check_private_pair(struct js_compiler *compiler, const struct js_node *class_node, const struct js_node *member);
static struct js_scope *scope_lexical_block(struct js_compiler *compiler, struct js_scope *parent, struct js_node *list, int switch_cases);
static int scope_declare_lexicals(struct js_compiler *compiler, struct js_scope *scope, struct js_node *list);
static void scope_declare_lexical(struct js_compiler *compiler, struct js_scope *scope, struct js_node *target, int kind);
static void scope_global_lexical(struct js_compiler *compiler, struct js_function_info *info, struct js_node *target, int is_const);
static void scope_visit_block(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_visit_for(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_visit_switch(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static int scope_is_lexical(const struct js_node *node);
static void scope_visit_parameters(struct js_compiler *compiler, struct js_function_info *info);
static void scope_mark_late(struct js_function_info *info);
static void scope_redeclared(struct js_compiler *compiler, const struct js_node *target);
static void scope_check_vars(struct js_compiler *compiler, const struct js_scope *block, struct js_node *list);
static void scope_check_var_target(struct js_compiler *compiler, const struct js_scope *block, struct js_node *target);
static void scope_block_function(struct js_compiler *compiler, struct js_scope *block, struct js_node *node);
static void scope_visit_with(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static void scope_direct_eval(struct js_compiler *compiler, struct js_scope *scope, struct js_node *node);
static uint16_t scope_eval_flags(const struct js_compiler *compiler);
static struct js_scope *scope_outer(struct js_compiler *compiler, const struct vm_string *record);
static int scope_eval_mode(const struct js_function_info *info, const struct js_scope *parent);
static void scope_eval_conflicts(struct js_compiler *compiler, struct js_function_info *info);
static uint32_t scope_record_units(const struct js_function_compiler *fc, const struct js_node *call, uint16_t *units);

/*
 * The hidden binding of a function's this that its arrow functions read:
 * "#this.value", which no identifier or private name can be (neither
 * holds a "." after its "#").  A constant for the life of the program.
 */
const uint16_t js_this_name[JS_THIS_NAME_LENGTH] = {
	'#', 't', 'h', 'i', 's', '.', 'v', 'a', 'l', 'u', 'e'
};

/*
 * The hidden bindings of a derived class's constructor that the super(...)
 * calls of its arrow functions read: "#super.callee" and "#super.fields".
 * Constants for the life of the program.
 */
const uint16_t js_super_callee_name[JS_SUPER_CALLEE_NAME_LENGTH] = {
	'#', 's', 'u', 'p', 'e', 'r', '.', 'c', 'a', 'l', 'l', 'e', 'e'
};
const uint16_t js_super_fields_name[JS_SUPER_FIELDS_NAME_LENGTH] = {
	'#', 's', 'u', 'p', 'e', 'r', '.', 'f', 'i', 'e', 'l', 'd', 's'
};

/*
 * The hidden binding of a method's home object that its arrow functions
 * read for super: "#home.object".  A constant for the life of the
 * program.
 */
const uint16_t js_home_name[JS_HOME_NAME_LENGTH] = {
	'#', 'h', 'o', 'm', 'e', '.', 'o', 'b', 'j', 'e', 'c', 't'
};

/*
 * The hidden bindings of a function's new.target and of a module's
 * import.meta object, which the code that reads them captures:
 * "#new.target" and "#import.meta".  Constants for the life of the
 * program.
 */
const uint16_t js_new_target_name[JS_NEW_TARGET_NAME_LENGTH] = {
	'#', 'n', 'e', 'w', '.', 't', 'a', 'r', 'g', 'e', 't'
};
const uint16_t js_import_meta_name[JS_IMPORT_META_NAME_LENGTH] = {
	'#', 'i', 'm', 'p', 'o', 'r', 't', '.', 'm', 'e', 't', 'a'
};

/*
 * The hidden binding of a with statement's object, in the with's own
 * scope: "#with.object".  A constant for the life of the program.
 */
const uint16_t js_with_name[JS_WITH_NAME_LENGTH] = {
	'#', 'w', 'i', 't', 'h', '.', 'o', 'b', 'j', 'e', 'c', 't'
};

/*
 * The hidden binding of a sloppy function's eval var object:
 * "#eval.vars".  A constant for the life of the program.
 */
const uint16_t js_eval_name[JS_EVAL_NAME_LENGTH] = {
	'#', 'e', 'v', 'a', 'l', '.', 'v', 'a', 'r', 's'
};

/* The name of a derived class's default constructor's rest parameter (a constant for the life of the program). */
static const uint16_t scope_args_name[4] = { 'a', 'r', 'g', 's' };
static void scope_arguments_var(struct js_function_info *info);
static void scope_mapped_arguments(struct js_function_info *info);

/*
 * Runs the scope pass over a program: every function node, the program
 * and every catch clause gets its scope in node->scope; reports the
 * program's information.
 */
struct js_function_info *
js_scope_analyze(
	struct js_compiler *compiler,
	struct js_node *program)
{
	struct js_function_info *info;
	struct js_scope *outer;

	/* The program is the outermost function; a direct eval's code is inside the scopes around its call. */
	outer = NULL;
	if (compiler->eval_record != NULL)
		outer = scope_outer(compiler, compiler->eval_record);
	info = scope_function(compiler, outer, program, 1);

	/* Succeeded: the program's information. */
	return info;
}

/* Tells whether a scope of this kind (a block or a catch clause) can have an environment of its own. */
int
js_scope_has_env_kind(
	const struct js_scope *scope)
{
	return scope->kind == JS_SCOPE_BLOCK || scope->kind == JS_SCOPE_CATCH;
}

/* Tells whether leaving a scope passes an environment of its own (made each time the block or clause is entered). */
int
js_scope_passes_env(
	const struct js_scope *scope)
{
	return js_scope_has_env_kind(scope) && scope->has_env;
}

/*
 * Resolves a name from the scope the code pass is in: the binding that
 * declares it (NULL for a global) and, for a captured one, how many
 * environments outwards from the running function's its slot is.
 */
struct js_binding *
js_scope_resolve(
	const struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t *hops)
{
	const struct js_scope *scope;
	const struct js_function_info *function;
	struct js_binding *binding;

	/* Outwards through the scopes, counting the environments passed. */
	*hops = 0;
	function = fc->info;
	for (scope = fc->scope; scope != NULL; scope = scope->parent) {
		/* Leaving a function for the one around it passes its environment, when it has one. */
		if (scope->function != function) {
			if (function->has_env)
				(*hops)++;
			function = scope->function;
		}

		/* The first scope that declares the name. */
		binding = scope_find(scope, name, length);
		if (binding != NULL)
			return binding;

		/* Leaving a block or catch clause with an environment of its own passes that environment. */
		if (js_scope_passes_env(scope))
			(*hops)++;
	}

	/* No scope declares it: a global. */
	return NULL;
}

/*
 * Tells whether a name's binding is a parameter of the running function
 * that has no value yet, which code in the parameters cannot read.
 */
int
js_scope_parameter_pending(
	const struct js_function_compiler *fc,
	const struct js_binding *binding,
	const uint16_t *name,
	size_t length)
{
	const struct js_node *parameter;
	const struct js_node *target;
	struct js_binding *own;
	int found;

	/* Outside the parameters each has its value. */
	if (fc->pending_parameter == NULL)
		return 0;

	/* A binding of another scope is not a parameter. */
	own = scope_find(fc->info->scope, name, length);
	if (own != binding)
		return 0;

	/* The parameters from the one being bound on. */
	for (parameter = fc->pending_parameter; parameter != NULL; parameter = parameter->next) {
		/* A rest's names are its target's. */
		target = parameter;
		if (parameter->kind == JS_NODE_REST)
			target = parameter->first;

		/* It binds the name. */
		found = scope_target_has_name(target, name, length);
		if (found)
			return 1;
	}

	/* The name's parameter came before. */
	return 0;
}

/*
 * Tells whether a name's binding is a late parameter of a function around
 * the running one, kept in an environment: code here may read it before the
 * parameter has its value, which the running function's own code cannot.
 */
int
js_scope_binding_late(
	const struct js_function_compiler *fc,
	const struct js_binding *binding,
	const uint16_t *name,
	size_t length)
{
	struct js_binding *own;

	/* Only a late parameter in an environment has no value for a while. */
	if (!binding->late || !binding->in_env)
		return 0;

	/* The running function's own code reads its parameters while they are bound, or after. */
	own = scope_find(fc->info->scope, name, length);
	if (own == binding)
		return 0;

	/* Succeeded: another function's late parameter. */
	return 1;
}

/*
 * Resolves a name like js_scope_resolve, except that the block, catch and
 * other scopes of the running function that have an environment are not
 * looked in (their hops still count): it finds the var a block's function
 * declaration makes, not the binding of the block itself.
 */
struct js_binding *
js_scope_resolve_var(
	const struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t *hops)
{
	const struct js_scope *scope;
	const struct js_function_info *function;
	struct js_binding *binding;

	*hops = 0;
	function = fc->info;
	for (scope = fc->scope; scope != NULL; scope = scope->parent) {
		if (scope->function != function) {
			if (function->has_env)
				(*hops)++;
			function = scope->function;
		}
		if (!(scope->function == fc->info && js_scope_has_env_kind(scope))) {
			binding = scope_find(scope, name, length);
			if (binding != NULL)
				return binding;
		}
		if (js_scope_passes_env(scope))
			(*hops)++;
	}
	return NULL;
}

/*
 * Finds the index-th with scope (from the innermost, counting from 0) that
 * a name passes on its way out from the scope the code pass is in to the
 * scope that declares it (or to the globals): the binding that holds the
 * with's object and how many environments outwards from the running
 * function's it is.  NULL when there are not that many; always NULL for a
 * hidden name, which no with's object can bind.
 */
struct js_binding *
js_scope_with(
	const struct js_function_compiler *fc,
	const uint16_t *name,
	size_t length,
	uint32_t index,
	uint32_t *hops)
{
	const struct js_scope *scope;
	const struct js_function_info *function;
	struct js_binding *binding;

	/* A program without a with, and a hidden name, pass none. */
	*hops = 0;
	if (!fc->compiler->has_with || length == 0U || name[0] == '#')
		return NULL;

	/* Outwards through the scopes, counting the environments passed as js_scope_resolve does. */
	function = fc->info;
	for (scope = fc->scope; scope != NULL; scope = scope->parent) {
		/* Leaving a function for the one around it passes its environment, when it has one. */
		if (scope->function != function) {
			if (function->has_env)
				(*hops)++;
			function = scope->function;
		}

		/* The scope that declares the name ends the search. */
		binding = scope_find(scope, name, length);
		if (binding != NULL)
			return NULL;

		/* A with's scope is the one wanted, or one of those before it. */
		if (scope->with != NULL) {
			if (index == 0U)
				return scope->with;
			index--;
		}

		/* Leaving a block or catch clause with an environment of its own passes that environment. */
		if (js_scope_passes_env(scope))
			(*hops)++;
	}

	/* No more with scopes. */
	return NULL;
}

/*
 * Reports the name of the hidden binding that holds a private name's key:
 * "#" and the name (the node's text is without it), made once and kept in
 * the node's raw text.
 */
const uint16_t *
js_private_name(
	struct js_compiler *compiler,
	struct js_node *node,
	size_t *length)
{
	uint16_t *text;

	/* Made already. */
	if (node->raw != NULL) {
		*length = node->raw_length;
		return node->raw;
	}

	/* "#" and the name, in the arena. */
	text = wb_arena_alloc(compiler->arena, (node->text_length + 1U) * sizeof(uint16_t));
	if (text == NULL)
		js_compile_out_of_memory(compiler);
	text[0] = '#';
	memcpy(text + 1, node->text, node->text_length * sizeof(uint16_t));
	node->raw = text;
	node->raw_length = node->text_length + 1U;

	/* Succeeded: the binding's name. */
	*length = node->raw_length;
	return text;
}

/* Makes the information of a function (or the program): its scopes, its declarations, and the resolution of its names. */
static struct js_function_info *
scope_function(
	struct js_compiler *compiler,
	struct js_scope *parent,
	struct js_node *node,
	int program)
{
	struct js_function_info *info;
	struct js_scope *outer;
	struct js_scope *callee;
	struct js_node *parameter;
	struct js_binding *binding;
	uint32_t index;
	int expression;
	int counting;

	/* The information. */
	info = wb_arena_zalloc(compiler->arena, sizeof(*info));
	if (info == NULL)
		js_compile_out_of_memory(compiler);
	info->node = node;
	info->program = program;
	compiler->functions_seen++;
	if (parent != NULL)
		info->parent = parent->function;
	if ((node->flags & JS_FLAG_STRICT) != 0U)
		info->strict = 1;
	if (program && compiler->eval_code)
		info->eval = scope_eval_mode(info, parent);

	/* A named function expression sees its own name in a scope between it and the code around it. */
	outer = parent;
	expression = 0;
	if (node->kind == JS_NODE_FUNCTION && (node->flags & JS_FLAG_METHOD) == 0U && node->text != NULL)
		expression = 1;
	if (expression) {
		callee = scope_new(compiler, parent, info, JS_SCOPE_CALLEE);
		scope_declare(compiler, callee, node->text, node->text_length, JS_BINDING_CALLEE);
		outer = callee;
	}

	/* The function's own scope, noted on its node. */
	info->scope = scope_new(compiler, outer, info, JS_SCOPE_FUNCTION);
	node->scope = info->scope;

	/* A declaration in a block that has a scope is made when the block is entered. */
	if (node->kind == JS_NODE_FUNCTION_DECLARATION && parent != NULL && parent->restored == NULL && js_scope_has_env_kind(parent)) {
		node->flags |= JS_FLAG_BLOCK_FUNCTION;
		scope_block_function(compiler, parent, node);
	}

	/*
	 * The parameters, in order (a repeated name is the last one's).  A
	 * plain name is bound to its argument; the names of a default, a
	 * pattern or a rest are vars the prologue binds (ws074-p079).  The
	 * length counts the parameters before the first default or rest.
	 */
	index = 0;
	info->simple_parameters = 1;
	info->length = 0;
	counting = 1;
	parameter = NULL;
	if (!program)
		parameter = node->first;
	for (;
	     parameter != NULL;
	     parameter = parameter->next) {
		/* A rest takes the arguments left; it is not one of the arguments' registers. */
		if (parameter->kind == JS_NODE_REST) {
			info->simple_parameters = 0;
			info->rest = parameter;
			counting = 0;
			scope_declare_target(compiler, info, parameter->first);
			continue;
		}

		/* The length stops at the first default. */
		if (parameter->kind == JS_NODE_ASSIGNMENT_PATTERN)
			counting = 0;
		if (counting)
			info->length++;

		/* A default or a pattern: its names are vars. */
		if (parameter->kind != JS_NODE_IDENTIFIER) {
			info->simple_parameters = 0;
			scope_declare_target(compiler, info, parameter);
			index++;
			continue;
		}

		/* The name, a binding of the function's scope. */
		binding = scope_declare(compiler, info->scope, parameter->text, parameter->text_length, JS_BINDING_PARAMETER);
		binding->parameter = index;
		index++;
	}

	/* The declarations of the body (the program's let and const are the realm's), then the names it uses. */
	if (program) {
		scope_declarations(compiler, info, node->first, NULL, 1);
		scope_eval_conflicts(compiler, info);
		scope_declare_lexicals(compiler, info->scope, node->first);
		scope_visit_list(compiler, info->scope, node->first);
	} else if ((node->flags & JS_FLAG_EXPRESSION_BODY) != 0U) {
		scope_arguments_var(info);
		scope_visit_parameters(compiler, info);
		scope_visit(compiler, info->scope, node->second);
		scope_mapped_arguments(info);
	} else {
		scope_declarations(compiler, info, node->second, NULL, 1);
		scope_declare_lexicals(compiler, info->scope, node->second);
		scope_arguments_var(info);
		scope_visit_parameters(compiler, info);
		scope_visit_list(compiler, info->scope, node->second);
		scope_mapped_arguments(info);
	}

	/* Succeeded: the function's information. */
	return info;
}

/* Makes a scope of a function inside a parent scope. */
static struct js_scope *
scope_new(
	struct js_compiler *compiler,
	struct js_scope *parent,
	struct js_function_info *function,
	int kind)
{
	struct js_scope *scope;

	/* The scope, in the arena. */
	scope = wb_arena_zalloc(compiler->arena, sizeof(*scope));
	if (scope == NULL)
		js_compile_out_of_memory(compiler);
	scope->parent = parent;
	scope->function = function;
	scope->kind = kind;

	/* The function's list of its scopes, for the code pass to give each binding its place. */
	scope->next_in_function = function->scopes;
	function->scopes = scope;

	/* Succeeded: the scope. */
	return scope;
}

/* Finds the binding a scope declares for a name. */
static struct js_binding *
scope_find(
	const struct js_scope *scope,
	const uint16_t *name,
	size_t length)
{
	struct js_binding *binding;
	uint32_t slot;
	int same;

	/* A scope put back around a stub's code is looked up in its record. */
	if (scope->restored != NULL)
		return scope_restored_find(scope, name, length);

	/* A scope of many bindings probes its index from the name's hash to a free slot. */
	if (scope->index != NULL) {
		slot = scope_hash(name, length) & scope->index_mask;
		for (binding = scope->index[slot]; binding != NULL; binding = scope->index[slot]) {
			same = js_text_equal(binding->name, binding->length, name, length);
			if (same)
				return binding;
			slot = (slot + 1U) & scope->index_mask;
		}
		return NULL;
	}

	/* Each binding of the scope. */
	for (binding = scope->bindings; binding != NULL; binding = binding->next) {
		same = js_text_equal(binding->name, binding->length, name, length);
		if (same)
			return binding;
	}

	/* The scope does not declare it. */
	return NULL;
}

/* Hashes a name's UTF-16 units (FNV-1a). */
static uint32_t
scope_hash(
	const uint16_t *name,
	size_t length)
{
	uint32_t hash;
	size_t index;

	/* Each unit, low byte then high byte. */
	hash = 2166136261U;
	for (index = 0; index < length; index++) {
		hash = (hash ^ (name[index] & 0xffU)) * 16777619U;
		hash = (hash ^ (uint32_t)(name[index] >> 8)) * 16777619U;
	}

	/* Succeeded: the hash. */
	return hash;
}

/* Tells whether a set of names holds a name. */
static int
scope_name_listed(
	const struct js_name_set *set,
	const uint16_t *name,
	size_t length)
{
	const struct js_name_slot *held;
	uint32_t slot;
	int same;

	/* No name yet. */
	if (set->slots == NULL)
		return 0;

	/* From the name's hash to a free slot. */
	for (slot = scope_hash(name, length) & set->mask; ; slot = (slot + 1U) & set->mask) {
		held = &set->slots[slot];
		if (held->name == NULL)
			return 0;
		same = js_text_equal(held->name, held->length, name, length);
		if (same)
			return 1;
	}
}

/* Adds a name a set does not hold; the set gets four times the slots when it would be more than half full (the old ones stay in the arena). */
static void
scope_name_list(
	struct js_compiler *compiler,
	struct js_name_set *set,
	const uint16_t *name,
	size_t length)
{
	struct js_name_slot *slots;
	const struct js_name_slot *held;
	uint32_t size;
	uint32_t index;
	uint32_t slot;

	/* Makes room. */
	if (set->slots == NULL || (set->count + 1U) * 2U > set->mask + 1U) {
		size = SCOPE_NAMES_MIN;
		if (set->slots != NULL)
			size = (set->mask + 1U) * 4U;
		slots = wb_arena_zalloc(compiler->arena, size * sizeof(*slots));
		if (slots == NULL)
			js_compile_out_of_memory(compiler);

		/* The names held move to it. */
		for (index = 0; set->slots != NULL && index <= set->mask; index++) {
			held = &set->slots[index];
			if (held->name == NULL)
				continue;
			slot = scope_hash(held->name, held->length) & (size - 1U);
			while (slots[slot].name != NULL)
				slot = (slot + 1U) & (size - 1U);
			slots[slot] = *held;
		}
		set->slots = slots;
		set->mask = size - 1U;
	}

	/* The name in the first free slot from its hash. */
	slot = scope_hash(name, length) & set->mask;
	while (set->slots[slot].name != NULL)
		slot = (slot + 1U) & set->mask;
	set->slots[slot].name = name;
	set->slots[slot].length = length;
	set->count++;
}

/*
 * Keeps the hash index of a scope's bindings at most half full: made once
 * the scope has SCOPE_INDEX_MIN of them and made again, twice as large,
 * when it would be fuller (the old index stays in the arena).  Called
 * after a binding is added at the front of the list.
 */
static void
scope_index(
	struct js_compiler *compiler,
	struct js_scope *scope)
{
	struct js_binding **index;
	struct js_binding *binding;
	uint32_t count;
	uint32_t slot;

	/* A scope of few bindings walks its list. */
	if (scope->binding_count < SCOPE_INDEX_MIN)
		return;

	/* The new binding goes in an index with room for it. */
	if (scope->index != NULL && scope->binding_count * 2U <= scope->index_mask + 1U) {
		binding = scope->bindings;
		slot = scope_hash(binding->name, binding->length) & scope->index_mask;
		while (scope->index[slot] != NULL)
			slot = (slot + 1U) & scope->index_mask;
		scope->index[slot] = binding;
		return;
	}

	/* Otherwise a new index of at least four times the bindings. */
	count = SCOPE_INDEX_MIN * 4U;
	while (count < scope->binding_count * 4U)
		count *= 2U;
	index = wb_arena_zalloc(compiler->arena, count * sizeof(*index));
	if (index == NULL)
		js_compile_out_of_memory(compiler);

	/* Every binding in it. */
	for (binding = scope->bindings; binding != NULL; binding = binding->next) {
		slot = scope_hash(binding->name, binding->length) & (count - 1U);
		while (index[slot] != NULL)
			slot = (slot + 1U) & (count - 1U);
		index[slot] = binding;
	}
	scope->index = index;
	scope->index_mask = count - 1U;
}

/* Declares a name in a scope (a name declared already keeps its binding). */
static struct js_binding *
scope_declare(
	struct js_compiler *compiler,
	struct js_scope *scope,
	const uint16_t *name,
	size_t length,
	int kind)
{
	struct js_binding *binding;

	/* A second declaration of the name is the same binding. */
	binding = scope_find(scope, name, length);
	if (binding != NULL)
		return binding;

	/* The scopes around a stub's code are as the whole script's compile left them: whatever the code declares in them was declared then. */
	if (scope->restored != NULL)
		js_compile_fail(compiler, NULL, "internal error: a name is declared in a scope around a function compiled later");

	/* A new binding at the front of the scope's list. */
	binding = wb_arena_zalloc(compiler->arena, sizeof(*binding));
	if (binding == NULL)
		js_compile_out_of_memory(compiler);
	binding->name = name;
	binding->length = length;
	binding->kind = kind;
	binding->next = scope->bindings;
	scope->bindings = binding;
	scope->binding_count++;

	/* A scope of many bindings finds them through its index. */
	scope_index(compiler, scope);

	/* Succeeded: the binding. */
	return binding;
}

/* Declares a var: a binding of a function's scope, or a global of the program. */
static void
scope_declare_var(
	struct js_compiler *compiler,
	struct js_function_info *info,
	const struct js_node *target,
	const uint16_t *name,
	size_t length)
{
	struct js_global_name *global;
	struct js_binding *declared;
	int listed;

	/* A function's, a module's or strict eval code's var is a binding, not a global property (sloppy eval code's are listed too, for its function's eval var object). */
	if (!js_vars_are_global(info) && info->eval != JS_EVAL_FUNCTION) {
		declared = scope_find(info->scope, name, length);
		if (declared != NULL && (declared->kind == JS_BINDING_IMPORT || (declared->kind == JS_BINDING_FUNCTION && scope_is_module(info))))
			scope_redeclared(compiler, target);
		scope_declare(compiler, info->scope, name, length, JS_BINDING_VAR);
		return;
	}

	/* The program lists each name once. */
	listed = scope_name_listed(&info->var_names, name, length);
	if (listed)
		return;

	/* A new global name. */
	global = wb_arena_zalloc(compiler->arena, sizeof(*global));
	if (global == NULL)
		js_compile_out_of_memory(compiler);
	global->name = name;
	global->length = length;

	/* It is found by its name from now on. */
	scope_name_list(compiler, &info->var_names, name, length);

	/* It joins the end of the list, so the globals are made in source order. */
	if (info->global_vars_last == NULL) {
		info->global_vars = global;
	} else {
		info->global_vars_last->next = global;
	}

	/* The name is the last now. */
	info->global_vars_last = global;
}

/* Finds the declarations of a list of statements, down through blocks but not into functions. */
static void
scope_declarations(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_node *list,
	const struct scope_enclosing *enclosing,
	int top)
{
	struct js_node *node;
	struct js_node *declarator;
	struct scope_enclosing frame;

	/* Each statement by its kind. */
	for (node = list; node != NULL; node = node->next) {
		switch (node->kind) {
		case JS_NODE_IMPORT:
			/* Each local import name is an immutable binding of the module. */
			for (declarator = node->first; declarator != NULL; declarator = declarator->next) {
				if (declarator->second == NULL || declarator->second->kind != JS_NODE_IDENTIFIER)
					js_compile_unsupported(compiler, declarator, "this kind of module import");
				if (scope_find(info->scope, declarator->second->text, declarator->second->text_length) != NULL)
					scope_redeclared(compiler, declarator->second);
				scope_declare(compiler, info->scope, declarator->second->text,
				    declarator->second->text_length, JS_BINDING_IMPORT);
			}
			break;
		case JS_NODE_EXPORT:
			/* A declaration with export still declares its local names. */
			if (js_export_is_declaration(node))
				scope_declarations(compiler, info, node->first, enclosing, top);
			break;
		case JS_NODE_VARIABLES:
			/* Only var hoists (let and const are refused by the code pass). */
			if (node->op != JS_P_VAR)
				break;
			for (declarator = node->first; declarator != NULL; declarator = declarator->next)
				scope_declare_target(compiler, info, declarator->first);
			break;
		case JS_NODE_FUNCTION_DECLARATION:
			/* A top-level function is hoisted; one in a block is the block's, and its var only in Annex B. */
			if (top)
				scope_declare_function(compiler, info, node);
			else
				scope_annex_b(compiler, info, node, enclosing);
			break;
		case JS_NODE_BLOCK:
			/* The block's own list is the innermost enclosing list. */
			frame.outer = enclosing;
			frame.node = node->first;
			frame.kind = SCOPE_ENCLOSING_LIST;
			scope_declarations(compiler, info, node->first, &frame, 0);
			break;
		case JS_NODE_IF:
			scope_declarations(compiler, info, node->second, enclosing, 0);
			scope_declarations(compiler, info, node->third, enclosing, 0);
			break;
		case JS_NODE_FOR:
		case JS_NODE_FOR_IN:
		case JS_NODE_FOR_OF:
			/* The head's declaration, then the body (a let or const head encloses it). */
			scope_declarations(compiler, info, node->first, enclosing, 0);
			if (node->first != NULL && scope_is_lexical(node->first)) {
				frame.outer = enclosing;
				frame.node = node->first;
				frame.kind = SCOPE_ENCLOSING_LIST;
				scope_declarations(compiler, info, node->fourth, &frame, 0);
			} else {
				scope_declarations(compiler, info, node->fourth, enclosing, 0);
			}
			break;
		case JS_NODE_WHILE:
		case JS_NODE_DO_WHILE:
		case JS_NODE_WITH:
			scope_declarations(compiler, info, node->fourth, enclosing, 0);
			break;
		case JS_NODE_LABELED:
			scope_declarations(compiler, info, node->fourth, enclosing, top);
			break;
		case JS_NODE_TRY:
			/* The block, the catch clause's block (its pattern parameter encloses it) and the finally block. */
			scope_declarations(compiler, info, node->first, enclosing, 0);
			if (node->second != NULL && node->second->kind != JS_NODE_IDENTIFIER) {
				frame.outer = enclosing;
				frame.node = node->second;
				frame.kind = SCOPE_ENCLOSING_PATTERN;
				scope_declarations(compiler, info, node->third, &frame, 0);
			} else {
				scope_declarations(compiler, info, node->third, enclosing, 0);
			}
			scope_declarations(compiler, info, node->fourth, enclosing, 0);
			break;
		case JS_NODE_SWITCH:
			/* Each case's statements, all in the switch's one block scope. */
			frame.outer = enclosing;
			frame.node = node->second;
			frame.kind = SCOPE_ENCLOSING_CASES;
			for (declarator = node->second; declarator != NULL; declarator = declarator->next)
				scope_declarations(compiler, info, declarator->second, &frame, 0);
			break;
		default:
			break;
		}
	}
}

/* Tells whether a function is the program of a module (not eval code). */
static int
scope_is_module(
	const struct js_function_info *info)
{
	return info->program && info->eval == 0 && (info->node->flags & JS_FLAG_MODULE) != 0U;
}

/* Tells whether a binding target (a name, or the names inside a pattern) binds a name. */
static int
scope_target_has_name(
	const struct js_node *target,
	const uint16_t *name,
	size_t length)
{
	const struct js_node *element;

	if (target == NULL)
		return 0;
	if (target->kind == JS_NODE_IDENTIFIER)
		return js_text_equal(target->text, target->text_length, name, length);
	for (element = target->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_PROPERTY) {
			if (scope_target_has_name(element->second, name, length))
				return 1;
		} else if (scope_target_has_name(element, name, length)) {
			return 1;
		}
	}
	if (target->kind == JS_NODE_ASSIGNMENT_PATTERN)
		return scope_target_has_name(target->first, name, length);
	return 0;
}

/*
 * Tells whether a list of statements declares a name with let, const or
 * class directly in it (and, with functions, as a function declaration
 * too, a label before it looked through).  An export's declaration counts.
 */
static int
scope_list_declares_lexical(
	const struct js_node *list,
	const uint16_t *name,
	size_t length,
	int functions)
{
	const struct js_node *node;
	const struct js_node *item;
	const struct js_node *declarator;

	for (node = list; node != NULL; node = node->next) {
		item = node;
		if (item->kind == JS_NODE_EXPORT) {
			if (!js_export_is_declaration(item))
				continue;
			item = item->first;
		}
		while (functions && item->kind == JS_NODE_LABELED)
			item = item->fourth;
		if (item->kind == JS_NODE_VARIABLES && item->op != JS_P_VAR) {
			for (declarator = item->first; declarator != NULL; declarator = declarator->next) {
				if (scope_target_has_name(declarator->first, name, length))
					return 1;
			}
		}
		if (item->kind == JS_NODE_CLASS_DECLARATION && item->text != NULL && js_text_equal(item->text, item->text_length, name, length))
			return 1;
		if (functions && item->kind == JS_NODE_FUNCTION_DECLARATION && js_text_equal(item->text, item->text_length, name, length))
			return 1;
	}
	return 0;
}

/*
 * Declares the var that a function declaration inside a block makes in
 * sloppy code (Annex B), unless that would clash with a let, const, class
 * or function of an enclosing block or the function's body, a catch
 * parameter, or a parameter; then the function stays in its block only.
 * A function that makes the var is marked, so that the code pass copies
 * the function to it when the declaration is run.
 */
static void
scope_annex_b(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_node *node,
	const struct scope_enclosing *enclosing)
{
	const struct scope_enclosing *frame;
	const struct js_node *clause;
	const struct js_node *parameter;
	const struct js_node *body;
	int is_arguments;

	/* Strict code and modules keep the function in its block. */
	if (info->strict)
		return;
	/* Only a plain function declaration has the var: not an async function or a generator. */
	if ((node->flags & (JS_FLAG_ASYNC | JS_FLAG_GENERATOR)) != 0U)
		return;

	/* The blocks around the one the function is in (not that block: a function and a let there clash on their own). */
	for (frame = enclosing != NULL ? enclosing->outer : NULL; frame != NULL; frame = frame->outer) {
		if (frame->kind == SCOPE_ENCLOSING_LIST && scope_list_declares_lexical(frame->node, node->text, node->text_length, 1))
			return;
		if (frame->kind == SCOPE_ENCLOSING_PATTERN && scope_target_has_name(frame->node, node->text, node->text_length))
			return;
		if (frame->kind == SCOPE_ENCLOSING_CASES) {
			for (clause = frame->node; clause != NULL; clause = clause->next) {
				if (scope_list_declares_lexical(clause->second, node->text, node->text_length, 1))
					return;
			}
		}
	}

	/* The function's body or the program (its own functions are vars, not lexical names). */
	body = info->program ? info->node->first : info->node->second;
	if (scope_list_declares_lexical(body, node->text, node->text_length, 0))
		return;

	/* The parameters. */
	if (!info->program) {
		for (parameter = info->node->first; parameter != NULL; parameter = parameter->next) {
			if (scope_target_has_name(parameter->kind == JS_NODE_REST ? parameter->first : parameter, node->text, node->text_length))
				return;
		}
	}

	/* No clash: the function writes to its enclosing var when evaluated. */
	node->flags |= JS_FLAG_ANNEX_B_VAR;

	/*
	 * Function code (Annex B.3.2.1) skips creating the undefined var
	 * binding for arguments while still assigning the function when the
	 * declaration runs; global and eval code keep the var.
	 */
	is_arguments = js_text_is(node->text, node->text_length, "arguments");
	if (!info->program && is_arguments)
		return;

	/* Declares the var binding initialized to undefined at entry. */
	scope_declare_var(compiler, info, node, node->text, node->text_length);
}

/* Fails the compilation when a let, const, class or function declared directly in a list has the name of a binding of a scope. */
static void
scope_check_lexicals(
	struct js_compiler *compiler,
	const struct js_scope *outer,
	struct js_node *list)
{
	struct js_node *node;
	struct js_node *item;
	struct js_node *declarator;

	for (node = list; node != NULL; node = node->next) {
		item = node;
		while (item->kind == JS_NODE_LABELED)
			item = item->fourth;
		if (item->kind == JS_NODE_VARIABLES && item->op != JS_P_VAR) {
			for (declarator = item->first; declarator != NULL; declarator = declarator->next)
				scope_check_var_target(compiler, outer, declarator->first);
		}
		if ((item->kind == JS_NODE_CLASS_DECLARATION || item->kind == JS_NODE_FUNCTION_DECLARATION) && item->text != NULL &&
		    scope_find(outer, item->text, item->text_length) != NULL)
			scope_redeclared(compiler, item);
	}
}

/* Declares a function declaration: its name as a binding (or global) and its node to hoist. */
static void
scope_declare_function(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_node *node)
{
	struct js_hoisted *hoisted;

	/* The name, like a var (a function's binding records that it is a function). */
	if (js_vars_are_global(info) || info->eval == JS_EVAL_FUNCTION) {
		scope_declare_var(compiler, info, node, node->text, node->text_length);
	} else {
		if (scope_is_module(info) && scope_find(info->scope, node->text, node->text_length) != NULL)
			scope_redeclared(compiler, node);
		scope_declare(compiler, info->scope, node->text, node->text_length, JS_BINDING_FUNCTION);
	}

	/* The node joins the list of declarations to hoist, in source order. */
	hoisted = wb_arena_zalloc(compiler->arena, sizeof(*hoisted));
	if (hoisted == NULL)
		js_compile_out_of_memory(compiler);
	hoisted->node = node;
	if (info->hoisted_last == NULL) {
		info->hoisted = hoisted;
	} else {
		info->hoisted_last->next = hoisted;
	}

	/* The node is the last now. */
	info->hoisted_last = hoisted;
}

/* Declares the names of a var's target: an identifier, or the identifiers inside a pattern. */
static void
scope_declare_target(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_node *target)
{
	struct js_node *element;

	/* Nothing to declare. */
	if (target == NULL)
		return;

	/* A name. */
	if (target->kind == JS_NODE_IDENTIFIER) {
		scope_declare_var(compiler, info, target, target->text, target->text_length);
		return;
	}

	/* A pattern's elements, a default's or a rest's target. */
	for (element = target->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_PROPERTY) {
			scope_declare_target(compiler, info, element->second);
		} else {
			scope_declare_target(compiler, info, element);
		}
	}

	/* A default's target, a rest's target. */
	if (target->kind == JS_NODE_ASSIGNMENT_PATTERN)
		scope_declare_target(compiler, info, target->first);
}

/* Resolves the names of each node of a list. */
static void
scope_visit_list(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *list)
{
	struct js_node *node;

	/* Each member in order. */
	for (node = list; node != NULL; node = node->next)
		scope_visit(compiler, scope, node);
}

/* Resolves the names a node uses, and makes the scopes of the functions and catch clauses under it. */
static void
scope_visit(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	const uint16_t *private_text;
	size_t private_length;
	struct js_node **chain;
	size_t count;
	size_t index;
	int found;

	/* A source that nests too deeply is refused rather than run out of stack. */
	js_compile_check_stack(compiler, node);

	/* The kinds whose children are not all names in use. */
	switch (node->kind) {
	case JS_NODE_IDENTIFIER:
		scope_reference(compiler, scope, node->text, node->text_length);
		return;
	case JS_NODE_FUNCTION:
	case JS_NODE_FUNCTION_DECLARATION:
		scope_function(compiler, scope, node, 0);
		return;
	case JS_NODE_OUTLINE:
		scope_visit_outline(compiler, scope, node->outline);
		return;
	case JS_NODE_TRY:
		scope_visit_try(compiler, scope, node);
		return;
	case JS_NODE_THIS:
		scope_arrow_this(compiler, scope);
		return;
	case JS_NODE_BLOCK:
		scope_visit_block(compiler, scope, node);
		return;
	case JS_NODE_CLASS:
	case JS_NODE_CLASS_DECLARATION:
		scope_visit_class(compiler, scope, node);
		return;
	case JS_NODE_SUPER:
		scope_arrow_home(compiler, scope);
		return;
	case JS_NODE_FOR:
	case JS_NODE_FOR_IN:
	case JS_NODE_FOR_OF:
		scope_visit_for(compiler, scope, node);
		return;
	case JS_NODE_SWITCH:
		scope_visit_switch(compiler, scope, node);
		return;
	case JS_NODE_WITH:
		scope_visit_with(compiler, scope, node);
		return;
	case JS_NODE_MEMBER:
		/* The object; the property only when computed or private. */
		scope_visit(compiler, scope, node->first);
		if ((node->flags & JS_FLAG_COMPUTED) != 0U || node->second->kind == JS_NODE_PRIVATE_NAME)
			scope_visit(compiler, scope, node->second);
		return;
	case JS_NODE_PROPERTY:
	case JS_NODE_METHOD:
	case JS_NODE_FIELD:
		/* The key only when computed; the value. */
		if (node->first != NULL && (node->flags & JS_FLAG_COMPUTED) != 0U)
			scope_visit(compiler, scope, node->first);
		if (node->second != NULL)
			scope_visit(compiler, scope, node->second);
		return;
	case JS_NODE_PRIVATE_NAME:
		/* #x (in #x in o, or a member's key): its class's hidden binding, which an enclosing class must declare. */
		private_text = js_private_name(compiler, node, &private_length);
		found = scope_reference(compiler, scope, private_text, private_length);
		if (!found)
			js_compile_fail(compiler, node, "no class around this place declares the private name");
		return;
	case JS_NODE_CALL:
		/* A direct eval sees every name around it; then the callee and arguments as any call's. */
		if (js_is_direct_eval(node))
			scope_direct_eval(compiler, scope, node);

		/* An arrow function's super(...) needs what the constructor around it keeps. */
		if (node->first != NULL && node->first->kind == JS_NODE_SUPER)
			scope_arrow_super(compiler, scope);
		break;
	case JS_NODE_BINARY:
	case JS_NODE_LOGICAL:
		/* A long row of operators, from the left, without recursion. */
		chain = js_operator_chain(compiler->arena, node, &count);
		if (chain == NULL)
			break;
		scope_visit(compiler, scope, chain[count - 1U]);
		for (index = count - 1U; index != 0U; index--)
			scope_visit(compiler, scope, chain[index - 1U]->second);
		return;
	case JS_NODE_META_PROPERTY:
		scope_meta_property(compiler, scope, node);
		return;
	case JS_NODE_IMPORT_SPECIFIER:
	case JS_NODE_EXPORT_SPECIFIER:
		return;
	default:
		break;
	}

	/* Every other node: its children in order. */
	scope_visit_list(compiler, scope, node->first);
	scope_visit_list(compiler, scope, node->second);
	scope_visit_list(compiler, scope, node->third);
	scope_visit_list(compiler, scope, node->fourth);
}

/* Resolves the names of a try statement, whose catch clause opens a scope with its parameter. */
static void
scope_visit_try(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *clause;

	/* The protected block. */
	scope_visit_list(compiler, scope, node->first);

	/* The catch clause's scope and its parameter (a pattern is left for the code pass to refuse). */
	if (node->third != NULL) {
		clause = scope_new(compiler, scope, scope->function, JS_SCOPE_CATCH);
		node->scope = clause;
		if (node->second != NULL && node->second->kind == JS_NODE_IDENTIFIER)
			scope_declare(compiler, clause, node->second->text, node->second->text_length, JS_BINDING_CATCH);
		if (node->second != NULL && node->second->kind != JS_NODE_IDENTIFIER) {
			scope_declare_lexical(compiler, clause, node->second, JS_BINDING_CATCH);
			scope_visit(compiler, clause, node->second);
		}

		/* The clause's block may not declare the parameter's name as a let, const, class or function, nor (with a pattern parameter) as a var. */
		if (node->second != NULL && node->third->kind == JS_NODE_BLOCK) {
			scope_check_lexicals(compiler, clause, node->third->first);
			if (node->second->kind != JS_NODE_IDENTIFIER)
				scope_check_vars(compiler, clause, node->third->first);
		}

		/* The clause's block, in the clause's scope. */
		scope_visit_list(compiler, clause, node->third);
	}

	/* The finally block. */
	scope_visit_list(compiler, scope, node->fourth);
}

/* Resolves a name used in a scope, marking a binding of an outer function captured; reports whether a scope declares it. */
static int
scope_reference(
	struct js_compiler *compiler,
	struct js_scope *scope,
	const uint16_t *name,
	size_t length)
{
	struct js_scope *search;
	struct js_binding *binding;
	int is_arguments;
	int own_arguments;
	int listed;

	/* Outwards through the scopes. */
	is_arguments = js_text_is(name, length, "arguments");
	for (search = scope; search != NULL; search = search->parent) {
		binding = scope_find(search, name, length);

		/* The scopes around a direct eval's call are as their code left them (their bindings in environments). */
		if (search->function->outer) {
			if (binding != NULL)
				return 1;
			continue;
		}

		/* A function's own scope gives arguments to a function that has an arguments object. */
		if (binding == NULL && is_arguments && search->kind == JS_SCOPE_FUNCTION) {
			own_arguments = scope_has_own_arguments(search->function);
			if (own_arguments) {
				binding = scope_declare(compiler, search, name, length, JS_BINDING_ARGUMENTS);
				search->function->arguments = binding;
			}
		}

		/* The scope that declares it; a function's binding used by another is captured (in the block's or clause's environment for theirs). */
		if (binding != NULL) {
			if (search->function != scope->function) {
				binding->captured = 1;
				if (js_scope_has_env_kind(search)) {
					search->has_env = 1;
				} else {
					search->function->has_env = 1;
				}
			}

			/* Resolved. */
			return 1;
		}

		/* A with's object is looked in on the way out (a hidden name is not); a nested function's look captures it. */
		if (search->with != NULL && search->with->kind != JS_BINDING_EVAL && name[0] != '#' && search->function != scope->function) {
			search->with->captured = 1;
			search->has_env = 1;
		}
	}

	/* No scope declares it: a global, or a name of the code around the one function the pass runs over, which its outline keeps. */
	if (compiler->free_names != NULL) {
		listed = scope_name_listed(compiler->free_names, name, length);
		if (!listed)
			scope_name_list(compiler, compiler->free_names, name, length);
	}
	return 0;
}

/*
 * Declares the let and const written directly in a list of statements in
 * a scope: the program's go to the realm's record instead.  Reports
 * whether there was any.
 */
static int
scope_declare_lexicals(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *list)
{
	struct js_node *node;
	struct js_node *declarator;
	int is_const;
	int kind;
	int found;
	int lexical;

	/* Each statement that is a let, const or class declaration. */
	found = 0;
	for (node = list; node != NULL; node = node->next) {
		/* A named export declaration makes the same lexical binding as the declaration alone. */
		if (node->kind == JS_NODE_EXPORT && js_export_is_declaration(node)) {
			if (scope_declare_lexicals(compiler, scope, node->first))
				found = 1;
			continue;
		}

		/* A function declaration in a block is a binding of the block. */
		if (scope->kind == JS_SCOPE_BLOCK && scope_declare_block_function(compiler, scope, node)) {
			found = 1;
			continue;
		}

		/* A class declaration's name is a let. */
		if (node->kind == JS_NODE_CLASS_DECLARATION && node->text != NULL) {
			found = 1;
			if (scope->kind == JS_SCOPE_FUNCTION && scope->function->program && scope->function->eval == 0 &&
			    (scope->function->node->flags & JS_FLAG_MODULE) == 0U) {
				scope_global_lexical(compiler, scope->function, node, 0);
			} else {
				scope_declare_lexical(compiler, scope, node, JS_BINDING_LET);
			}

			/* The next statement. */
			continue;
		}

		/* A let or const declaration. */
		lexical = scope_is_lexical(node);
		if (!lexical)
			continue;
		found = 1;

		/* The kind of its names. */
		is_const = 0;
		kind = JS_BINDING_LET;
		if (node->op == JS_P_CONST) {
			is_const = 1;
			kind = JS_BINDING_CONST;
		}

		/* Each declarator's names: the realm's for the program's top level, the scope's otherwise. */
		for (declarator = node->first; declarator != NULL; declarator = declarator->next) {
			if (scope->kind == JS_SCOPE_FUNCTION && scope->function->program && scope->function->eval == 0 &&
			    (scope->function->node->flags & JS_FLAG_MODULE) == 0U) {
				scope_global_lexical(compiler, scope->function, declarator->first, is_const);
			} else {
				scope_declare_lexical(compiler, scope, declarator->first, kind);
			}
		}
	}

	/* Reports whether the list declared any. */
	return found;
}

/*
 * Declares the function a statement of a block is, if it is a function
 * declaration (a label before it is looked through): its name is a
 * binding of the block.  In sloppy code two plain functions (not async or
 * generator) of the same name in one block are one binding, the last
 * made; any other repeat is a SyntaxError.  Reports whether the statement
 * was a function declaration.
 */
static int
scope_declare_block_function(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_node *function;
	struct js_binding *declared;
	int plain;

	/* Looks through the labels. */
	function = node;
	while (function->kind == JS_NODE_LABELED)
		function = function->fourth;
	if (function->kind != JS_NODE_FUNCTION_DECLARATION)
		return 0;

	/* Whether the function is an ordinary one, which a sloppy block may declare twice. */
	plain = 0;
	if ((function->flags & (JS_FLAG_ASYNC | JS_FLAG_GENERATOR)) == 0U)
		plain = 1;

	/* A second declaration. */
	declared = scope_find(scope, function->text, function->text_length);
	if (declared != NULL) {
		if (scope->function->strict || declared->kind != JS_BINDING_FUNCTION || !declared->plain_function || !plain)
			scope_redeclared(compiler, function);
		return 1;
	}

	/* The first. */
	declared = scope_declare(compiler, scope, function->text, function->text_length, JS_BINDING_FUNCTION);
	declared->plain_function = plain;
	return 1;
}

/* Declares the names of a let or const target (a name, or the names inside a pattern) in a scope. */
static void
scope_declare_lexical(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *target,
	int kind)
{
	struct js_binding *declared;
	struct js_node *element;
	int listed;

	/* Nothing to declare. */
	if (target == NULL)
		return;

	/* A name (or a class declaration's), which the scope may not declare already (a parameter, a var, a function or another let or const). */
	if (target->kind == JS_NODE_IDENTIFIER || target->kind == JS_NODE_CLASS_DECLARATION) {
		declared = scope_find(scope, target->text, target->text_length);
		if (declared != NULL)
			scope_redeclared(compiler, target);

		/* Sloppy eval code's vars are not bindings of its scope, but are declared there too. */
		if (scope->kind == JS_SCOPE_FUNCTION && scope->function->eval != 0) {
			listed = scope_name_listed(&scope->function->var_names, target->text, target->text_length);
			if (listed)
				scope_redeclared(compiler, target);
		}
		scope_declare(compiler, scope, target->text, target->text_length, kind);
		return;
	}

	/* A pattern's elements, a default's or a rest's target. */
	for (element = target->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_PROPERTY) {
			scope_declare_lexical(compiler, scope, element->second, kind);
		} else {
			scope_declare_lexical(compiler, scope, element, kind);
		}
	}
}

/* Lists the let or const names of the program's top level (a name, or the names inside a pattern) for the realm's record. */
static void
scope_global_lexical(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_node *target,
	int is_const)
{
	struct js_global_lexical *lexical;
	struct js_node *element;
	int listed;

	/* Nothing to list. */
	if (target == NULL)
		return;

	/* A pattern's elements, a default's or a rest's target (a class declaration is listed by its name). */
	if (target->kind != JS_NODE_IDENTIFIER && target->kind != JS_NODE_CLASS_DECLARATION) {
		for (element = target->first; element != NULL; element = element->next) {
			if (element->kind == JS_NODE_PROPERTY) {
				scope_global_lexical(compiler, info, element->second, is_const);
			} else {
				scope_global_lexical(compiler, info, element, is_const);
			}
		}

		/* Nothing more for a pattern. */
		return;
	}

	/* The script may not declare the name twice, nor as a var or a function too. */
	listed = scope_name_listed(&info->lexical_names, target->text, target->text_length);
	if (listed)
		scope_redeclared(compiler, target);

	/* The script's vars and functions. */
	listed = scope_name_listed(&info->var_names, target->text, target->text_length);
	if (listed)
		scope_redeclared(compiler, target);

	/* The entry, at the front of the list (the order does not matter). */
	lexical = wb_arena_zalloc(compiler->arena, sizeof(*lexical));
	if (lexical == NULL)
		js_compile_out_of_memory(compiler);
	lexical->name = target->text;
	lexical->length = target->text_length;
	lexical->is_const = is_const;
	scope_name_list(compiler, &info->lexical_names, target->text, target->text_length);
	lexical->next = info->global_lexicals;
	info->global_lexicals = lexical;
}

/*
 * Makes the scope of a block, a for statement's head or a switch's cases
 * when it declares a let or const (the parent scope otherwise); for a
 * switch the list is the cases, whose statements are searched.
 */
static struct js_scope *
scope_lexical_block(
	struct js_compiler *compiler,
	struct js_scope *parent,
	struct js_node *list,
	int switch_cases)
{
	struct js_scope *block;
	struct js_node *clause;
	int found;
	int any;

	/* A block scope, kept only when something is declared in it. */
	block = scope_new(compiler, parent, parent->function, JS_SCOPE_BLOCK);
	any = 0;
	if (switch_cases) {
		for (clause = list; clause != NULL; clause = clause->next) {
			found = scope_declare_lexicals(compiler, block, clause->second);
			if (found)
				any = 1;
		}
	} else {
		any = scope_declare_lexicals(compiler, block, list);
	}

	/* A scope that declares nothing is not needed (it stays on the function's list, empty). */
	if (!any)
		return parent;

	/* A var inside the block may not have the name of one of its let, const, class or function. */
	if (switch_cases) {
		for (clause = list; clause != NULL; clause = clause->next)
			scope_check_vars(compiler, block, clause->second);
	} else {
		scope_check_vars(compiler, block, list);
	}

	/* Succeeded: the block's scope. */
	return block;
}

/* Resolves the names of a block, in a scope of its own when it declares a let or const. */
static void
scope_visit_block(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *block;

	/* The block's scope, noted on the node when it has one. */
	block = scope_lexical_block(compiler, scope, node->first, 0);
	node->scope = NULL;
	if (block != scope)
		node->scope = block;

	/* The statements in it. */
	scope_visit_list(compiler, block, node->first);
}

/*
 * Resolves the names of a for, for-in or for-of statement: a let or const
 * in its head has a scope of its own around the head and the body (the
 * object of for-in and for-of is evaluated outside it).
 */
static void
scope_visit_for(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *head;
	int lexical;

	/* The head's scope, noted on the node when it has one. */
	node->scope = NULL;
	head = scope;
	lexical = 0;
	if (node->first != NULL)
		lexical = scope_is_lexical(node->first);
	if (lexical) {
		head = scope_lexical_block(compiler, scope, node->first, 0);
		node->scope = head;

		/* A var in the body may not have the name of one of the head's let or const. */
		if (head != scope)
			scope_check_vars(compiler, head, node->fourth);
	}

	/* A plain for statement: every part in the head's scope. */
	if (node->kind == JS_NODE_FOR) {
		if (node->first != NULL)
			scope_visit(compiler, head, node->first);
		if (node->second != NULL)
			scope_visit(compiler, head, node->second);
		if (node->third != NULL)
			scope_visit(compiler, head, node->third);
		scope_visit(compiler, head, node->fourth);
		return;
	}

	/* for-in and for-of: the object outside (or among the head's names when it reads one, which has no value there), the left side and the body inside. */
	node->flags &= ~JS_FLAG_HEAD_NAMED;
	if (head != scope && scope_reads_name(compiler, head, node->second)) {
		node->flags |= JS_FLAG_HEAD_NAMED;
		scope_visit(compiler, head, node->second);
	} else {
		scope_visit(compiler, scope, node->second);
	}
	scope_visit(compiler, head, node->first);
	scope_visit(compiler, head, node->fourth);
}

/*
 * Tells whether the nodes of a list, or the functions in them, may read a name a scope declares: one is written there,
 * or a direct eval may write any.  A name some scope between them declares anew counts too.
 */
static int
scope_reads_name(
	struct js_compiler *compiler,
	const struct js_scope *scope,
	struct js_node *list)
{
	struct js_node **chain;
	struct js_node *node;
	size_t count;
	size_t index;
	int reads;

	for (node = list; node != NULL; node = node->next) {
		js_compile_check_stack(compiler, node);
		if (node->kind == JS_NODE_IDENTIFIER) {
			if (scope_find(scope, node->text, node->text_length) != NULL)
				return 1;
			continue;
		}
		if (node->kind == JS_NODE_CALL && js_is_direct_eval(node))
			return 1;

		/* A body that was given back: the names it uses and does not declare. */
		if (node->kind == JS_NODE_OUTLINE) {
			reads = scope_outline_reads(scope, node->outline);
			if (reads)
				return 1;
			continue;
		}

		/* A long row of operators, without recursion. */
		if (node->kind == JS_NODE_BINARY || node->kind == JS_NODE_LOGICAL) {
			chain = js_operator_chain(compiler->arena, node, &count);
			if (chain == NULL || scope_reads_name(compiler, scope, chain[count - 1U]))
				return 1;
			for (index = count - 1U; index != 0U; index--) {
				if (scope_reads_name(compiler, scope, chain[index - 1U]->second))
					return 1;
			}
			continue;
		}

		/* The children; a member's or a property's plain name reads nothing. */
		if (node->first != NULL && (node->kind != JS_NODE_PROPERTY || (node->flags & (JS_FLAG_COMPUTED | JS_FLAG_SHORTHAND)) != 0U) &&
		    scope_reads_name(compiler, scope, node->first))
			return 1;
		if ((node->kind != JS_NODE_MEMBER || (node->flags & JS_FLAG_COMPUTED) != 0U) && scope_reads_name(compiler, scope, node->second))
			return 1;
		if (scope_reads_name(compiler, scope, node->third) || scope_reads_name(compiler, scope, node->fourth))
			return 1;
	}

	/* None does. */
	return 0;
}

/* Resolves the names of a switch statement, whose cases share a scope when they declare a let or const. */
static void
scope_visit_switch(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *cases;
	struct js_node *clause;

	/* The discriminant, outside. */
	scope_visit(compiler, scope, node->first);

	/* The cases' scope, noted on the node when it has one. */
	cases = scope_lexical_block(compiler, scope, node->second, 1);
	node->scope = NULL;
	if (cases != scope)
		node->scope = cases;

	/* Each case's test and statements. */
	for (clause = node->second; clause != NULL; clause = clause->next) {
		if (clause->first != NULL)
			scope_visit(compiler, cases, clause->first);
		scope_visit_list(compiler, cases, clause->second);
	}
}

/* Resolves the names of the defaults and patterns of a function's parameters (plain names need nothing). */
static void
scope_visit_parameters(
	struct js_compiler *compiler,
	struct js_function_info *info)
{
	struct js_node *parameter;
	uint32_t functions;
	uint32_t evals;

	/* A list of plain names. */
	if (info->simple_parameters)
		return;

	/* Each parameter that is not a plain name. */
	functions = compiler->functions_seen;
	evals = compiler->evals_seen;
	for (parameter = info->node->first; parameter != NULL; parameter = parameter->next) {
		if (parameter->kind != JS_NODE_IDENTIFIER)
			scope_visit(compiler, info->scope, parameter);
	}

	/* A function or a direct eval in them may read a parameter before it has its value. */
	if (compiler->functions_seen != functions || compiler->evals_seen != evals)
		scope_mark_late(info);
}

/* Marks the bindings of a function's parameters' names late. */
static void
scope_mark_late(
	struct js_function_info *info)
{
	const struct js_node *parameter;
	const struct js_node *target;
	struct js_binding *binding;
	int found;

	/* Each binding of the function's scope that one of the parameters names (a rest's names are its target's). */
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		for (parameter = info->node->first; parameter != NULL; parameter = parameter->next) {
			target = parameter;
			if (parameter->kind == JS_NODE_REST)
				target = parameter->first;
			found = scope_target_has_name(target, binding->name, binding->length);
			if (found) {
				binding->late = 1;
				break;
			}
		}
	}
}

/* Tells whether a statement is a let or const declaration. */
static int
scope_is_lexical(
	const struct js_node *node)
{
	/* Only a declaration of variables can be. */
	if (node->kind != JS_NODE_VARIABLES)
		return 0;

	/* var is not. */
	if (node->op == JS_P_VAR)
		return 0;

	/* let or const. */
	return 1;
}

/*
 * Fails the compilation when a var in a list of statements (down through
 * blocks, not into functions) has the name of a let, const or function of
 * a block scope.
 */
static void
scope_check_vars(
	struct js_compiler *compiler,
	const struct js_scope *block,
	struct js_node *list)
{
	struct js_node *node;
	struct js_node *declarator;

	/* Each statement by its kind. */
	for (node = list; node != NULL; node = node->next) {
		switch (node->kind) {
		case JS_NODE_VARIABLES:
			/* A var's names (a let or const was checked when declared). */
			if (node->op != JS_P_VAR)
				break;
			for (declarator = node->first; declarator != NULL; declarator = declarator->next)
				scope_check_var_target(compiler, block, declarator->first);
			break;
		case JS_NODE_BLOCK:
			scope_check_vars(compiler, block, node->first);
			break;
		case JS_NODE_IF:
			scope_check_vars(compiler, block, node->second);
			scope_check_vars(compiler, block, node->third);
			break;
		case JS_NODE_FOR:
		case JS_NODE_FOR_IN:
		case JS_NODE_FOR_OF:
			scope_check_vars(compiler, block, node->first);
			scope_check_vars(compiler, block, node->fourth);
			break;
		case JS_NODE_WHILE:
		case JS_NODE_DO_WHILE:
		case JS_NODE_WITH:
		case JS_NODE_LABELED:
			scope_check_vars(compiler, block, node->fourth);
			break;
		case JS_NODE_TRY:
			scope_check_vars(compiler, block, node->first);
			scope_check_vars(compiler, block, node->third);
			scope_check_vars(compiler, block, node->fourth);
			break;
		case JS_NODE_SWITCH:
			for (declarator = node->second; declarator != NULL; declarator = declarator->next)
				scope_check_vars(compiler, block, declarator->second);
			break;
		default:
			break;
		}
	}
}

/* Fails the compilation when a var's target (a name, or the names of a pattern) names a let or const of a block scope. */
static void
scope_check_var_target(
	struct js_compiler *compiler,
	const struct js_scope *block,
	struct js_node *target)
{
	struct js_binding *declared;
	struct js_node *element;

	/* Nothing to check. */
	if (target == NULL)
		return;

	/* A name. */
	if (target->kind == JS_NODE_IDENTIFIER) {
		declared = scope_find(block, target->text, target->text_length);
		if (declared != NULL)
			scope_redeclared(compiler, target);
		return;
	}

	/* A pattern's elements. */
	for (element = target->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_PROPERTY) {
			scope_check_var_target(compiler, block, element->second);
		} else {
			scope_check_var_target(compiler, block, element);
		}
	}
}

/* Fails the compilation with the SyntaxError of a name a scope declares twice. */
static void
scope_redeclared(
	struct js_compiler *compiler,
	const struct js_node *target)
{
	char message[200];
	char name[128];
	size_t index;

	/* The name in ASCII (other characters as ?), cut short when long. */
	for (index = 0; index < target->text_length && index + 1U < sizeof(name); index++) {
		name[index] = '?';
		if (target->text[index] < 0x80U)
			name[index] = (char)target->text[index];
	}

	/* Ends the copy as a C string. */
	name[index] = '\0';

	/* The early error, as Chromium words it. */
	snprintf(message, sizeof(message), "Identifier '%s' has already been declared", name);
	js_compile_fail(compiler, target, message);
}

/* Lists a function declaration a block makes when it is entered. */
static void
scope_block_function(
	struct js_compiler *compiler,
	struct js_scope *block,
	struct js_node *node)
{
	struct js_hoisted *entry;

	/* The entry, at the end of the block's list (source order). */
	entry = wb_arena_zalloc(compiler->arena, sizeof(*entry));
	if (entry == NULL)
		js_compile_out_of_memory(compiler);
	entry->node = node;
	if (block->functions_last == NULL) {
		block->functions = entry;
	} else {
		block->functions_last->next = entry;
	}

	/* The declaration is the last now. */
	block->functions_last = entry;
}

/*
 * Resolves the names of a class and makes the scopes of its functions: its
 * heritage (outside), a scope with its own name for a named class
 * expression, its methods, its constructor (the default one made when it
 * has none), a method that defines the instance fields (its initializers
 * are resolved in that method's scope), and a function for its static
 * fields and blocks.  The constructor is noted in the class node's third,
 * the static function in its fourth.
 */
static void
scope_visit_class(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *inner;
	struct js_node *member;
	struct js_node *constructor;
	struct js_node *statics;
	struct js_node *fields;
	struct js_function_info *info;
	struct js_function_info *field_info;
	struct js_binding *declared;
	struct js_binding *binding;
	const uint16_t *private_text;
	size_t private_length;
	const uint16_t *fields_name;
	size_t fields_length;
	uint32_t computed;
	int has_static;
	int has_instance;
	int has_private;
	int named;

	/* The heritage, in the scope around the class. */
	if (node->first != NULL)
		scope_visit(compiler, scope, node->first);

	/* A named class sees its own name as a const (apart from a declaration's outer let), and the class's code its private names. */
	inner = scope;
	node->scope = NULL;
	named = 0;
	if (node->text != NULL)
		named = 1;
	has_private = 0;
	has_instance = 0;
	for (member = node->second; member != NULL; member = member->next) {
		if ((member->kind == JS_NODE_METHOD || member->kind == JS_NODE_FIELD) && member->first->kind == JS_NODE_PRIVATE_NAME)
			has_private = 1;
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_COMPUTED) != 0U)
			has_private = 1;
		if ((member->flags & JS_FLAG_STATIC) != 0U)
			continue;
		if (member->kind == JS_NODE_FIELD || (member->kind == JS_NODE_METHOD && member->first->kind == JS_NODE_PRIVATE_NAME))
			has_instance = 1;
	}

	/* The class's scope, when it needs one (the instance fields' function is kept in it). */
	if (named || has_private || has_instance) {
		inner = scope_new(compiler, scope, scope->function, JS_SCOPE_BLOCK);
		node->scope = inner;
	}

	/* Its own name, and the function that defines the instance fields. */
	if (named)
		scope_declare(compiler, inner, node->text, node->text_length, JS_BINDING_CONST);
	fields_name = NULL;
	fields_length = 0;
	if (has_instance) {
		fields_name = scope_fields_name(compiler, node, &fields_length);
		scope_declare(compiler, inner, fields_name, fields_length, JS_BINDING_CONST);
	}

	/*
	 * Each private name is a const of the class's scope (a getter and a
	 * setter share one), and so is each computed field name, which the
	 * class evaluates once for its constructor to use.
	 */
	computed = 0;
	for (member = node->second; member != NULL && has_private; member = member->next) {
		if (member->kind != JS_NODE_METHOD && member->kind != JS_NODE_FIELD)
			continue;
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_COMPUTED) != 0U) {
			private_text = scope_field_key_name(compiler, member, computed);
			computed++;
			scope_declare(compiler, inner, private_text, member->raw_length, JS_BINDING_CONST);
			continue;
		}

		/* Only private names are left. */
		if (member->first->kind != JS_NODE_PRIVATE_NAME)
			continue;
		private_text = js_private_name(compiler, member->first, &private_length);
		declared = scope_find(inner, private_text, private_length);
		if (declared != NULL)
			scope_check_private_pair(compiler, node, member);
		scope_declare(compiler, inner, private_text, private_length, JS_BINDING_CONST);
	}

	/* Each method (a computed key in the class's scope), and the constructor found. */
	constructor = NULL;
	has_static = 0;
	for (member = node->second; member != NULL; member = member->next) {
		if (member->kind == JS_NODE_METHOD) {
			if ((member->flags & JS_FLAG_COMPUTED) != 0U)
				scope_visit(compiler, inner, member->first);
			if (member->op == JS_PROPERTY_CONSTRUCTOR) {
				constructor = member->second;
				continue;
			}

			/* Any other method has its own function's scope. */
			scope_function(compiler, inner, member->second, 0);
			continue;
		}

		/* A computed field key is evaluated with the class; a static field or block runs in the static function. */
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_COMPUTED) != 0U)
			scope_visit(compiler, inner, member->first);
		if ((member->flags & JS_FLAG_STATIC) != 0U || member->kind == JS_NODE_STATIC_BLOCK)
			has_static = 1;
	}

	/* The constructor, the default one when the class has none. */
	if (constructor == NULL)
		constructor = scope_default_constructor(compiler, node);
	node->third = constructor;

	/* The class's source text is its constructor's. */
	constructor->offset = node->offset;
	constructor->end = node->end;
	info = scope_function(compiler, inner, constructor, 0);
	info->class_node = node;

	/* A derived class's constructor has no this before super(...): the hidden one its arrow functions read is late. */
	if (node->first != NULL) {
		binding = scope_find(info->scope, js_this_name, JS_THIS_NAME_LENGTH);
		if (binding != NULL)
			binding->late = 1;
	}

	/*
	 * The instance fields' function (a method of the class's scope, whose
	 * this is the new object and whose home is the prototype): it copies
	 * the private methods and defines the fields, using their private
	 * names, the computed names the class evaluated, and the initializers.
	 * The constructor calls it through the class's hidden binding.
	 */
	info->field_init = NULL;
	if (has_instance) {
		fields = scope_new_node(compiler, JS_NODE_FUNCTION, node);
		fields->flags = JS_FLAG_METHOD | JS_FLAG_STRICT | JS_FLAG_FIELD_INIT;
		info->field_init = fields;
		info->field_init_name = fields_name;
		info->field_init_length = fields_length;
		scope_reference(compiler, info->scope, fields_name, fields_length);
		field_info = scope_function(compiler, inner, fields, 0);
		field_info->class_node = node;
		for (member = node->second; member != NULL; member = member->next) {
			if ((member->flags & JS_FLAG_STATIC) != 0U)
				continue;
			if (member->kind != JS_NODE_FIELD && member->kind != JS_NODE_METHOD)
				continue;
			if (member->first->kind == JS_NODE_PRIVATE_NAME)
				scope_visit(compiler, field_info->scope, member->first);
			if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_COMPUTED) != 0U)
				scope_reference(compiler, field_info->scope, member->raw, member->raw_length);
			if (member->kind == JS_NODE_FIELD && member->second != NULL)
				scope_visit(compiler, field_info->scope, member->second);
		}
	}

	/* Without static fields or blocks, that is all. */
	node->fourth = NULL;
	if (!has_static)
		return;

	/* The static function (a method, whose this is the class). */
	statics = scope_new_node(compiler, JS_NODE_FUNCTION, node);
	statics->flags = JS_FLAG_METHOD | JS_FLAG_STRICT | JS_FLAG_STATIC_INIT;
	node->fourth = statics;
	info = scope_function(compiler, inner, statics, 0);
	info->class_node = node;

	/* Its fields' private names and values, and its blocks' statements (whose vars are the function's). */
	for (member = node->second; member != NULL; member = member->next) {
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_STATIC) != 0U && member->first->kind == JS_NODE_PRIVATE_NAME)
			scope_visit(compiler, info->scope, member->first);
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_STATIC) != 0U && (member->flags & JS_FLAG_COMPUTED) != 0U)
			scope_reference(compiler, info->scope, member->raw, member->raw_length);
		if (member->kind == JS_NODE_FIELD && (member->flags & JS_FLAG_STATIC) != 0U && member->second != NULL)
			scope_visit(compiler, info->scope, member->second);
		if (member->kind != JS_NODE_STATIC_BLOCK)
			continue;
		scope_declarations(compiler, info, member->first, NULL, 1);
		scope_declare_lexicals(compiler, info->scope, member->first);
		scope_visit_list(compiler, info->scope, member->first);
	}
}

/*
 * Makes the default constructor of a class that has none: constructor()
 * {}, or for a derived class constructor(...args) { super(...args); }.
 */
static struct js_node *
scope_default_constructor(
	struct js_compiler *compiler,
	struct js_node *node)
{
	struct js_node *function;
	struct js_node *rest;
	struct js_node *name;
	struct js_node *statement;
	struct js_node *call;
	struct js_node *spread;

	/* The function, a strict method. */
	function = scope_new_node(compiler, JS_NODE_FUNCTION, node);
	function->flags = JS_FLAG_METHOD | JS_FLAG_STRICT;
	if (node->first == NULL)
		return function;

	/* A derived class's: the rest parameter args. */
	rest = scope_new_node(compiler, JS_NODE_REST, node);
	name = scope_new_node(compiler, JS_NODE_IDENTIFIER, node);
	name->text = scope_args_name;
	name->text_length = 4;
	rest->first = name;
	function->first = rest;

	/* Its body: super(...args). */
	statement = scope_new_node(compiler, JS_NODE_EXPRESSION_STATEMENT, node);
	call = scope_new_node(compiler, JS_NODE_CALL, node);
	call->first = scope_new_node(compiler, JS_NODE_SUPER, node);
	spread = scope_new_node(compiler, JS_NODE_SPREAD, node);
	name = scope_new_node(compiler, JS_NODE_IDENTIFIER, node);
	name->text = scope_args_name;
	name->text_length = 4;
	spread->first = name;
	call->second = spread;
	statement->first = call;
	function->second = statement;

	/* Succeeded: the constructor. */
	return function;
}

/*
 * Names the hidden const that keeps a computed field name's key: "#" and
 * the field's ordinal among the class's computed fields (no private name
 * starts with a digit), kept in the field node's raw text.
 */
static const uint16_t *
scope_field_key_name(
	struct js_compiler *compiler,
	struct js_node *member,
	uint32_t ordinal)
{
	uint16_t *text;
	char digits[16];
	size_t length;
	size_t index;

	/* The ordinal's digits. */
	snprintf(digits, sizeof(digits), "%u", (unsigned)ordinal);
	length = strlen(digits);

	/* "#" and the digits, in the arena. */
	text = wb_arena_alloc(compiler->arena, (length + 1U) * sizeof(uint16_t));
	if (text == NULL)
		js_compile_out_of_memory(compiler);
	text[0] = '#';
	for (index = 0; index < length; index++)
		text[index + 1U] = (uint16_t)digits[index];

	/* Succeeded: the name, kept on the node. */
	member->raw = text;
	member->raw_length = length + 1U;
	return text;
}

/*
 * Names the hidden const of a class's scope that keeps the function
 * defining its instance fields: "#fields." and the offset of the class in
 * its source (the name has a "." so no identifier or private name is it;
 * a number of its own so that a class nested in a computed key of this
 * one's constructor does not hide it; the offset, not a count, so that a
 * function compiled later from its own source range names the classes in
 * it as the compile of the whole script does).
 */
static const uint16_t *
scope_fields_name(
	struct js_compiler *compiler,
	const struct js_node *class_node,
	size_t *length)
{
	static const char prefix[] = "#fields.";
	uint16_t *text;
	char digits[24];
	size_t digit_count;
	size_t prefix_count;
	size_t index;

	/* The number's digits. */
	snprintf(digits, sizeof(digits), "%lu", (unsigned long)class_node->offset);
	digit_count = strlen(digits);
	prefix_count = sizeof(prefix) - 1U;

	/* The text, in the arena. */
	text = wb_arena_alloc(compiler->arena, (prefix_count + digit_count) * sizeof(uint16_t));
	if (text == NULL)
		js_compile_out_of_memory(compiler);
	for (index = 0; index < prefix_count; index++)
		text[index] = (uint16_t)prefix[index];
	for (index = 0; index < digit_count; index++)
		text[prefix_count + index] = (uint16_t)digits[index];

	/* Succeeded: the name. */
	*length = prefix_count + digit_count;
	return text;
}

/*
 * Fails the compilation when a private name a class declares again is not
 * the other half of a getter and setter pair (both static or neither).
 */
static void
scope_check_private_pair(
	struct js_compiler *compiler,
	const struct js_node *class_node,
	const struct js_node *member)
{
	const struct js_node *earlier;
	int same;
	int pairs;

	/* Each earlier member with the same private name. */
	pairs = 0;
	for (earlier = class_node->second; earlier != member; earlier = earlier->next) {
		if (earlier->kind != JS_NODE_METHOD && earlier->kind != JS_NODE_FIELD)
			continue;
		if (earlier->first->kind != JS_NODE_PRIVATE_NAME)
			continue;
		same = js_text_equal(earlier->first->text, earlier->first->text_length, member->first->text, member->first->text_length);
		if (!same)
			continue;

		/* Only a getter and a setter of the same kind make a pair. */
		if (earlier->kind != JS_NODE_METHOD || member->kind != JS_NODE_METHOD)
			js_compile_fail(compiler, member, "Identifier has already been declared");
		if ((earlier->flags & JS_FLAG_STATIC) != (member->flags & JS_FLAG_STATIC))
			js_compile_fail(compiler, member, "Identifier has already been declared");
		if (!((earlier->op == JS_PROPERTY_GET && member->op == JS_PROPERTY_SET) ||
		    (earlier->op == JS_PROPERTY_SET && member->op == JS_PROPERTY_GET)))
			js_compile_fail(compiler, member, "Identifier has already been declared");
		pairs++;
	}

	/* A third member of the name. */
	if (pairs > 1)
		js_compile_fail(compiler, member, "Identifier has already been declared");
}

/* Makes a node of the compiler's own, placed where another is in the source. */
static struct js_node *
scope_new_node(
	struct js_compiler *compiler,
	int kind,
	const struct js_node *place)
{
	struct js_node *node;

	/* A zeroed node in the program's arena. */
	node = wb_arena_zalloc(compiler->arena, sizeof(*node));
	if (node == NULL)
		js_compile_out_of_memory(compiler);
	node->kind = kind;
	node->line = place->line;
	node->column = place->column;
	node->offset = place->offset;

	/* Succeeded: the node. */
	return node;
}

/*
 * Gives an arrow function the home object of the method around it for
 * super: that method keeps it in a hidden binding the arrow captures.
 */
static void
scope_arrow_home(
	struct js_compiler *compiler,
	struct js_scope *scope)
{
	struct js_function_info *owner;

	/* The nearest function around the use that is not an arrow function. */
	owner = scope->function;
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;

	/* In a direct eval's code outside its functions, the binding of the method around the eval's call, and its this. */
	if (owner->program && compiler->eval_record != NULL) {
		scope_reference(compiler, scope, js_home_name, JS_HOME_NAME_LENGTH);
		scope_arrow_this(compiler, scope);
		return;
	}

	/* An ordinary function reads its own home object. */
	owner = scope->function;
	if (owner->program || (owner->node->flags & JS_FLAG_ARROW) == 0U)
		return;

	/* The nearest function around it that is not an arrow function. */
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;

	/* Its hidden binding, which the arrow's use captures, and this, the receiver of super's properties. */
	scope_declare(compiler, owner->scope, js_home_name, JS_HOME_NAME_LENGTH, JS_BINDING_HOME);
	scope_reference(compiler, scope, js_home_name, JS_HOME_NAME_LENGTH);
	scope_arrow_this(compiler, scope);
}

/*
 * Gives an arrow function what super(...) needs of the constructor around it:
 * that constructor keeps its function, its instance fields' function, its
 * new.target and its this in hidden bindings, which the arrow's call
 * captures.
 */
static void
scope_arrow_super(
	struct js_compiler *compiler,
	struct js_scope *scope)
{
	struct js_function_info *owner;

	/* A constructor's own super(...) needs nothing. */
	owner = scope->function;
	if (!owner->program && (owner->node->flags & JS_FLAG_ARROW) == 0U)
		return;

	/* The constructor: the nearest function around it that is not an arrow function (the program, in a direct eval's code). */
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;

	/* What the call reads of it. */
	scope_super_call(compiler, scope, owner);
}

/*
 * Makes the constructor around a super(...) keep what that needs of it in
 * hidden bindings, which the code at scope captures.  In a direct eval's
 * code outside its functions (owner is its program), those are the ones of
 * the constructor around the eval's call.
 */
static void
scope_super_call(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_function_info *owner)
{
	/* The constructor's hidden bindings (a direct eval's call declared those around it). */
	if (!owner->program) {
		scope_declare(compiler, owner->scope, js_super_callee_name, JS_SUPER_CALLEE_NAME_LENGTH, JS_BINDING_SUPER_CALLEE);
		scope_declare(compiler, owner->scope, js_super_fields_name, JS_SUPER_FIELDS_NAME_LENGTH, JS_BINDING_SUPER_FIELDS);
		scope_declare(compiler, owner->scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, JS_BINDING_NEW_TARGET);
		scope_declare(compiler, owner->scope, js_this_name, JS_THIS_NAME_LENGTH, JS_BINDING_THIS);
	}

	/* The code's use of each captures it. */
	scope_reference(compiler, scope, js_super_callee_name, JS_SUPER_CALLEE_NAME_LENGTH);
	scope_reference(compiler, scope, js_super_fields_name, JS_SUPER_FIELDS_NAME_LENGTH);
	scope_reference(compiler, scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH);
	scope_reference(compiler, scope, js_this_name, JS_THIS_NAME_LENGTH);
}

/*
 * Gives an arrow function the this of the function around it: that
 * function keeps its this in a hidden binding, which the arrow captures
 * (an ordinary function's own this needs nothing).
 */
static void
scope_arrow_this(
	struct js_compiler *compiler,
	struct js_scope *scope)
{
	struct js_function_info *owner;
	uint16_t flags;

	/* An ordinary function (or the program) reads its own this. */
	owner = scope->function;
	if (owner->program || (owner->node->flags & JS_FLAG_ARROW) == 0U)
		return;

	/* The nearest function around it that is not an arrow function (the program at the latest). */
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;

	/* A direct eval's code that may call super() keeps no this of its own: it is the constructor's around the eval's call, which super() binds. */
	flags = scope_eval_flags(compiler);
	if (owner->program && (flags & VM_EVAL_RECORD_SUPER_CALL) != 0U) {
		scope_reference(compiler, scope, js_this_name, JS_THIS_NAME_LENGTH);
		return;
	}

	/* Its hidden binding, which the arrow's use captures. */
	scope_declare(compiler, owner->scope, js_this_name, JS_THIS_NAME_LENGTH, JS_BINDING_THIS);
	scope_reference(compiler, scope, js_this_name, JS_THIS_NAME_LENGTH);
}

/*
 * Makes a var named arguments the function's arguments object: the var
 * does not replace it (a parameter or a function declaration of that name
 * does, and keeps its binding).
 */
static void
scope_arguments_var(
	struct js_function_info *info)
{
	struct js_binding *binding;
	int own_arguments;

	/* A var of that name, in a function that has an arguments object. */
	binding = scope_find(info->scope, scope_arguments_name, SCOPE_ARGUMENTS_LENGTH);
	if (binding == NULL || binding->kind != JS_BINDING_VAR)
		return;
	own_arguments = scope_has_own_arguments(info);
	if (!own_arguments)
		return;

	/* The var is the arguments object's binding. */
	binding->kind = JS_BINDING_ARGUMENTS;
	info->arguments = binding;
}

/*
 * Notes that a function's arguments object follows its parameters (sloppy
 * code with only plain parameters that uses arguments): its parameters
 * live in its environment, where the object finds them.
 */
static void
scope_mapped_arguments(
	struct js_function_info *info)
{
	struct js_binding *binding;

	/* Strict code, other parameters, no arguments object or no parameter: nothing follows. */
	if (info->strict || !info->simple_parameters || info->arguments == NULL || info->node->first == NULL)
		return;

	/* Each parameter in the environment. */
	info->mapped_arguments = 1;
	info->has_env = 1;
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		if (binding->kind == JS_BINDING_PARAMETER)
			binding->captured = 1;
	}
}

/* Tells whether a function has an arguments object of its own (the program and arrow functions do not). */
static int
scope_has_own_arguments(
	const struct js_function_info *info)
{
	/* The program. */
	if (info->program)
		return 0;

	/* An arrow function sees the one around it. */
	if ((info->node->flags & JS_FLAG_ARROW) != 0U)
		return 0;

	/* A function of its own. */
	return 1;
}

/*
 * Resolves the names of a with statement: its object in the scope around
 * it, its body in a block scope of its own whose one binding holds the
 * object (noted on the node).
 */
static void
scope_visit_with(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_scope *body;

	/* The object, outside. */
	scope_visit(compiler, scope, node->first);

	/* The body's scope and the binding of the object. */
	body = scope_new(compiler, scope, scope->function, JS_SCOPE_BLOCK);
	body->with = scope_declare(compiler, body, js_with_name, JS_WITH_NAME_LENGTH, JS_BINDING_WITH);
	node->scope = body;
	compiler->has_with = 1;

	/* The body, in it. */
	scope_visit(compiler, body, node->fourth);
}

/* Finds the binding a scope itself declares for a name (NULL when it does not). */
struct js_binding *
js_scope_find(
	const struct js_scope *scope,
	const uint16_t *name,
	size_t length)
{
	/* The scope's own bindings. */
	return scope_find(scope, name, length);
}

/* Tells whether a function's vars and function declarations are properties of the global object (a script's, sloppy eval code's at the top). */
int
js_vars_are_global(
	const struct js_function_info *info)
{
	/* Only a script (not a module), and eval code only when its var scope is the script's. */
	if (!info->program || (info->node->flags & JS_FLAG_MODULE) != 0U)
		return 0;
	if (info->eval != 0 && info->eval != JS_EVAL_GLOBAL)
		return 0;

	/* The global object's. */
	return 1;
}

/*
 * Tells whether a call is a direct eval: eval(...) (in parentheses too)
 * that is not an optional call; whether its callee is the realm's eval is
 * known only when it runs.
 */
int
js_is_direct_eval(
	const struct js_node *node)
{
	const struct js_node *callee;

	/* A call, not ?.(). */
	if (node->kind != JS_NODE_CALL || (node->flags & JS_FLAG_OPTIONAL) != 0U)
		return 0;

	/* The callee, out of its parentheses, is the name eval. */
	callee = node->first;
	while (callee->kind == JS_NODE_PARENTHESIZED)
		callee = callee->first;
	if (callee->kind != JS_NODE_IDENTIFIER)
		return 0;
	return js_text_is(callee->text, callee->text_length, "eval");
}

/*
 * Prepares the scopes around a direct eval's call for its code: the
 * function's this (an arrow function's hidden one) and arguments, the eval
 * var object of a sloppy function, and every binding in an environment
 * (the code is compiled later, from the record of these scopes).
 */
static void
scope_direct_eval(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_function_info *function;
	struct js_function_info *owner;
	struct js_scope *search;
	struct js_binding *binding;
	uint16_t flags;

	/* The function and the functions around it have an eval in them (none of them is compiled later). */
	compiler->evals_seen++;
	for (function = scope->function; function != NULL; function = function->parent)
		function->contains_eval = 1;

	/* The this and the arguments the code sees. */
	scope_arrow_this(compiler, scope);
	scope_reference(compiler, scope, scope_arguments_name, SCOPE_ARGUMENTS_LENGTH);

	/* The new.target the code sees: that of the nearest function around it that is not an arrow function (undefined in a class's field initializer or static block, where the code cannot use arguments either). */
	owner = scope->function;
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;
	if (!owner->program && (owner->node->flags & (JS_FLAG_FIELD_INIT | JS_FLAG_STATIC_INIT)) != 0U) {
		node->flags |= JS_FLAG_EVAL_NEW_TARGET | JS_FLAG_FIELD_NEW_TARGET;
	} else if (!owner->program) {
		node->flags |= JS_FLAG_EVAL_NEW_TARGET;
		scope_declare(compiler, owner->scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, JS_BINDING_NEW_TARGET);
		scope_reference(compiler, scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH);
	} else {
		flags = scope_eval_flags(compiler);
		if ((flags & VM_EVAL_RECORD_NEW_TARGET) != 0U)
			node->flags |= JS_FLAG_EVAL_NEW_TARGET;
		if ((flags & VM_EVAL_RECORD_FIELD) != 0U)
			node->flags |= JS_FLAG_FIELD_NEW_TARGET;
		else if ((flags & VM_EVAL_RECORD_NEW_TARGET) != 0U)
			scope_reference(compiler, scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH);
	}

	/* The home object the code's super reads: that function's (the method of the code around an eval's when it is the program). */
	if ((node->flags & JS_FLAG_EVAL_SUPER) != 0U) {
		if (!owner->program)
			scope_declare(compiler, owner->scope, js_home_name, JS_HOME_NAME_LENGTH, JS_BINDING_HOME);
		scope_reference(compiler, scope, js_home_name, JS_HOME_NAME_LENGTH);
	}

	/* A super(...) of the code constructs for the constructor around the call, and binds its this. */
	if ((node->flags & JS_FLAG_EVAL_SUPER_CALL) != 0U)
		scope_super_call(compiler, scope, owner);

	/* A sloppy function's eval code declares its vars in an object its hidden binding holds (a script's, and eval code's own, are elsewhere). */
	function = scope->function;
	if (!function->program && !function->strict && function->scope->with == NULL) {
		binding = scope_declare(compiler, function->scope, js_eval_name, JS_EVAL_NAME_LENGTH, JS_BINDING_EVAL);
		binding->captured = 1;
		function->has_env = 1;
		function->scope->with = binding;
		compiler->has_with = 1;
	}

	/* Every binding of every scope around the call lives in an environment (the scopes of the code around an eval's already do). */
	for (search = scope; search != NULL; search = search->parent) {
		if (search->function->outer)
			break;
		if (search->bindings == NULL)
			continue;
		for (binding = search->bindings; binding != NULL; binding = binding->next)
			binding->captured = 1;
		if (js_scope_has_env_kind(search)) {
			search->has_env = 1;
		} else {
			search->function->has_env = 1;
		}
	}
}

/*
 * Tells where the vars of an eval's code go, from its strictness and the
 * scopes around its call: its own bindings when strict, the object of the
 * first eval var binding out from it, or the global object.
 */
static int
scope_eval_mode(
	const struct js_function_info *info,
	const struct js_scope *parent)
{
	const struct js_scope *scope;

	/* Strict eval code has a var scope of its own. */
	if (info->strict)
		return JS_EVAL_OWN;

	/* The nearest function around it whose eval var object it fills. */
	for (scope = parent; scope != NULL; scope = scope->parent) {
		if (scope_find(scope, js_eval_name, JS_EVAL_NAME_LENGTH) != NULL)
			return JS_EVAL_FUNCTION;
	}

	/* The script's: the global object. */
	return JS_EVAL_GLOBAL;
}

/*
 * Refuses a var (or function declaration) of sloppy eval code whose name
 * a let, const or class around the call declares on the way out to its
 * var scope (a SyntaxError, as the language has it; a catch clause's
 * parameter does not count).
 */
static void
scope_eval_conflicts(
	struct js_compiler *compiler,
	struct js_function_info *info)
{
	struct js_global_name *name;
	struct js_scope *scope;
	struct js_binding *binding;

	/* Only sloppy eval code puts its vars outside itself. */
	if (info->eval != JS_EVAL_FUNCTION && info->eval != JS_EVAL_GLOBAL)
		return;

	/* Each var name, out to the scope that holds the eval var object (or to the script). */
	for (name = info->global_vars; name != NULL; name = name->next) {
		for (scope = info->scope->parent; scope != NULL; scope = scope->parent) {
			binding = scope_find(scope, name->name, name->length);
			if (binding != NULL && (binding->kind == JS_BINDING_LET || binding->kind == JS_BINDING_CONST)) {
				js_compile_fail(compiler, info->node, "Identifier has already been declared");
			}
			if (scope->with != NULL && scope->with->kind == JS_BINDING_EVAL)
				break;
		}
	}
}

/*
 * Writes the record of the scopes around a direct eval's call (or, with
 * units NULL, only counts its units): the VM_EVAL_RECORD flags, then from
 * the innermost scope out, each function's mark and flags before its
 * scopes, and each scope's mark, kind, environment flag and bindings in
 * environments (kind, the SCOPE_RECORD_ marks, slot in two units, name
 * length and name).
 */
static uint32_t
scope_record_units(
	const struct js_function_compiler *fc,
	const struct js_node *call,
	uint16_t *units)
{
	const struct js_scope *scope;
	const struct js_function_info *function;
	const struct js_binding *binding;
	uint32_t count;
	uint32_t at;
	uint16_t flags;
	uint16_t marks;

#define SCOPE_RECORD_PUT(unit) do { if (units != NULL) units[at] = (uint16_t)(unit); at++; } while (0)

	/* The call's own flags. */
	at = 0;
	flags = 0;
	if (fc->strict)
		flags |= VM_EVAL_RECORD_STRICT;
	if (fc->compiler->scoped)
		flags |= VM_EVAL_RECORD_SCOPED;
	if (!fc->info->program && (fc->info->node->flags & JS_FLAG_ARROW) != 0U)
		flags |= VM_EVAL_RECORD_ARROW;
	if ((call->flags & JS_FLAG_EVAL_NEW_TARGET) != 0U)
		flags |= VM_EVAL_RECORD_NEW_TARGET;
	if ((call->flags & JS_FLAG_FIELD_NEW_TARGET) != 0U)
		flags |= VM_EVAL_RECORD_FIELD;
	if ((call->flags & JS_FLAG_EVAL_SUPER) != 0U)
		flags |= VM_EVAL_RECORD_SUPER;
	if ((call->flags & JS_FLAG_EVAL_SUPER_CALL) != 0U)
		flags |= VM_EVAL_RECORD_SUPER_CALL;
	SCOPE_RECORD_PUT(flags);

	/* Each scope out from the call's. */
	function = NULL;
	for (scope = fc->scope; scope != NULL; scope = scope->parent) {
		/* A function's mark before its first scope. */
		if (scope->function != function) {
			function = scope->function;
			flags = 0;
			if (function->has_env)
				flags |= JS_EVAL_RECORD_HAS_ENV;
			if (function->strict)
				flags |= JS_EVAL_RECORD_STRICT;
			if (function->program)
				flags |= JS_EVAL_RECORD_PROGRAM;
			if (!function->program && (function->node->flags & JS_FLAG_ARROW) != 0U)
				flags |= JS_EVAL_RECORD_ARROW;
			SCOPE_RECORD_PUT(JS_EVAL_RECORD_FUNCTION);
			SCOPE_RECORD_PUT(flags);
		}

		/* The scope, and how many of its bindings are in environments. */
		count = 0;
		for (binding = scope->bindings; binding != NULL; binding = binding->next) {
			if (binding->in_env)
				count++;
		}
		if (count > 0xffffU)
			js_compile_fail(fc->compiler, fc->info->node, "Too many bindings for a direct eval");
		SCOPE_RECORD_PUT(JS_EVAL_RECORD_SCOPE);
		SCOPE_RECORD_PUT(scope->kind);
		SCOPE_RECORD_PUT(scope->has_env);
		SCOPE_RECORD_PUT(count);

		/* Each of them. */
		for (binding = scope->bindings; binding != NULL; binding = binding->next) {
			if (!binding->in_env)
				continue;
			if (binding->length > 0xffffU)
				js_compile_fail(fc->compiler, fc->info->node, "Identifier too long for a direct eval");
			SCOPE_RECORD_PUT(binding->kind);
			marks = 0;
			if (binding == scope->with)
				marks |= SCOPE_RECORD_WITH;
			if (binding->late)
				marks |= SCOPE_RECORD_LATE;
			SCOPE_RECORD_PUT(marks);
			SCOPE_RECORD_PUT(binding->location & 0xffffU);
			SCOPE_RECORD_PUT(binding->location >> 16);
			SCOPE_RECORD_PUT(binding->length);
			if (units != NULL)
				memcpy(units + at, binding->name, binding->length * sizeof(uint16_t));
			at += (uint32_t)binding->length;
		}
	}

#undef SCOPE_RECORD_PUT

	/* The units written (or needed). */
	return at;
}

/* Adds the record of the scopes around a direct eval's call as a constant of the code; reports its constant. */
uint32_t
js_eval_record(
	struct js_function_compiler *fc,
	const struct js_node *call)
{
	uint16_t *units;
	uint32_t length;

	/* Counted, then written in the arena. */
	length = scope_record_units(fc, call, NULL);
	units = wb_arena_alloc(fc->compiler->arena, length * sizeof(uint16_t));
	if (units == NULL)
		js_compile_out_of_memory(fc->compiler);
	scope_record_units(fc, call, units);

	/* The string constant. */
	return js_constant_string(fc, units, length);
}

/* Reads the next unit of a direct eval's record; fails the compilation when the record ends. */
static uint16_t
scope_record_unit(
	struct js_compiler *compiler,
	const struct vm_string *record,
	uint32_t *at)
{
	if (*at >= record->length)
		js_compile_fail(compiler, NULL, "Corrupt record of a direct eval");
	return vm_string_at(record, (*at)++);
}

/*
 * Makes the scopes around a direct eval's call again from its record, as
 * scopes of functions marked outer: the innermost is the parent of the
 * eval code's own scope.
 */
static struct js_scope *
scope_outer(
	struct js_compiler *compiler,
	const struct vm_string *record)
{
	struct js_function_info *function;
	struct js_function_info *previous;
	struct js_scope *innermost;
	struct js_scope *last;
	struct js_scope *scope;
	struct js_binding *binding;
	uint16_t *name;
	uint32_t at;
	uint32_t count;
	uint32_t index;
	uint32_t length;
	uint32_t location;
	uint32_t unit;
	uint16_t mark;
	uint16_t flags;
	uint16_t marks;
	int kind;

	/* Each mark in turn (the first unit is the call's flags). */
	innermost = NULL;
	last = NULL;
	function = NULL;
	previous = NULL;
	at = 1;
	while (at < record->length) {
		mark = scope_record_unit(compiler, record, &at);

		/* A function: its flags. */
		if (mark == JS_EVAL_RECORD_FUNCTION) {
			flags = scope_record_unit(compiler, record, &at);
			function = wb_arena_zalloc(compiler->arena, sizeof(*function));
			if (function == NULL)
				js_compile_out_of_memory(compiler);
			function->node = wb_arena_zalloc(compiler->arena, sizeof(*function->node));
			if (function->node == NULL)
				js_compile_out_of_memory(compiler);
			function->outer = 1;
			function->has_env = (flags & JS_EVAL_RECORD_HAS_ENV) != 0U;
			function->strict = (flags & JS_EVAL_RECORD_STRICT) != 0U;
			function->program = (flags & JS_EVAL_RECORD_PROGRAM) != 0U;
			function->node->kind = function->program ? JS_NODE_PROGRAM : JS_NODE_FUNCTION;
			if ((flags & JS_EVAL_RECORD_ARROW) != 0U)
				function->node->flags |= JS_FLAG_ARROW;
			if (previous != NULL)
				previous->parent = function;
			previous = function;
			continue;
		}

		/* A scope of the function. */
		kind = scope_record_unit(compiler, record, &at);
		scope = scope_new(compiler, NULL, function, kind);
		scope->has_env = scope_record_unit(compiler, record, &at) != 0U;
		if (kind == JS_SCOPE_FUNCTION)
			function->scope = scope;
		if (last != NULL) {
			last->parent = scope;
		} else {
			innermost = scope;
		}
		last = scope;

		/* Its bindings, each in an environment. */
		count = scope_record_unit(compiler, record, &at);
		for (index = 0; index < count; index++) {
			kind = scope_record_unit(compiler, record, &at);
			marks = scope_record_unit(compiler, record, &at);
			location = scope_record_unit(compiler, record, &at);
			location |= (uint32_t)scope_record_unit(compiler, record, &at) << 16;
			length = scope_record_unit(compiler, record, &at);
			if (length > record->length - at)
				js_compile_fail(compiler, NULL, "Corrupt record of a direct eval");
			name = wb_arena_alloc(compiler->arena, (length + 1U) * sizeof(uint16_t));
			if (name == NULL)
				js_compile_out_of_memory(compiler);
			for (unit = 0; unit < length; unit++)
				name[unit] = vm_string_at(record, at++);
			binding = scope_declare(compiler, scope, name, length, kind);
			binding->captured = 1;
			binding->in_env = 1;
			binding->location = location;
			binding->late = (marks & SCOPE_RECORD_LATE) != 0U;
			if ((marks & SCOPE_RECORD_WITH) != 0U) {
				scope->with = binding;
				compiler->has_with = 1;
			}
		}
	}

	/* Succeeded: the innermost scope. */
	return innermost;
}

/*
 * Notes a new.target or import.meta.  An arrow function reads the
 * new.target of the function around it through a hidden binding that
 * function keeps (as it reads this); in an instance field's initializer
 * the new.target is undefined, which the node is marked for.  Every
 * import.meta of a module is one object, which the program keeps in a
 * hidden binding and the code that reads it captures.
 */
static void
scope_meta_property(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_node *node)
{
	struct js_function_info *owner;

	/* import.meta: the program's binding. */
	owner = scope->function;
	if (!js_text_is(node->text, node->text_length, "target")) {
		while (!owner->program)
			owner = owner->parent;
		scope_declare(compiler, owner->scope, js_import_meta_name, JS_IMPORT_META_NAME_LENGTH, JS_BINDING_IMPORT_META);
		scope_reference(compiler, scope, js_import_meta_name, JS_IMPORT_META_NAME_LENGTH);
		return;
	}

	/* The nearest function around it that is not an arrow function (the program at the latest). */
	while (!owner->program && (owner->node->flags & JS_FLAG_ARROW) != 0U)
		owner = owner->parent;

	/* The instance fields' function, which runs the initializers: undefined. */
	if (!owner->program && (owner->node->flags & JS_FLAG_FIELD_INIT) != 0U) {
		node->flags |= JS_FLAG_FIELD_NEW_TARGET;
		return;
	}

	/* Direct eval code reads the new.target of the function around its call (undefined in an instance field's initializer). */
	if (owner->program && compiler->eval_record != NULL) {
		if ((scope_eval_flags(compiler) & VM_EVAL_RECORD_FIELD) != 0U) {
			node->flags |= JS_FLAG_FIELD_NEW_TARGET;
			return;
		}
		scope_reference(compiler, scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH);
		return;
	}

	/* A function reads its own new.target. */
	if (owner == scope->function || owner->program)
		return;

	/* Its hidden binding, which the arrow's use captures. */
	scope_declare(compiler, owner->scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH, JS_BINDING_NEW_TARGET);
	scope_reference(compiler, scope, js_new_target_name, JS_NEW_TARGET_NAME_LENGTH);
}

/* The flags of the record of a direct eval's call whose code is being compiled (0 for other code). */
static uint16_t
scope_eval_flags(
	const struct js_compiler *compiler)
{
	if (compiler->eval_record == NULL)
		return 0;
	return vm_string_at(compiler->eval_record, 0);
}

/*
 * Finds the binding a scope put back around a stub's code declares for a
 * name, from the record it was made from.  The binding is made the first
 * time its name is found and is the same one every time after.
 */
static struct js_binding *
scope_restored_find(
	const struct js_scope *scope,
	const uint16_t *name,
	size_t length)
{
	struct js_lazy_restored *restored;
	const struct js_scope_record *record;
	const struct js_record_binding *entry;
	struct js_binding **chunk;
	struct js_binding *binding;
	uint32_t slot;
	uint32_t number;

	/* A record with no bindings declares nothing. */
	restored = scope->restored;
	record = restored->record;
	if (record->count == 0U)
		return NULL;

	/* The index probes from the name's hash to an empty entry. */
	slot = scope_hash(name, length) & record->mask;
	for (number = record->index[slot]; number != 0U; number = record->index[slot]) {
		entry = &record->bindings[number - 1U];
		if (js_text_equal(record->names + entry->name_offset, entry->name_length, name, length)) {
			/* The chunk of the bindings made that holds its, made the first time one of its bindings is found. */
			if (restored->chunks == NULL) {
				restored->chunks = wb_arena_zalloc(restored->compiler->arena, ((record->count + JS_LAZY_CHUNK - 1U) / JS_LAZY_CHUNK) * sizeof(*restored->chunks));
				if (restored->chunks == NULL)
					js_compile_out_of_memory(restored->compiler);
			}
			chunk = restored->chunks[(number - 1U) / JS_LAZY_CHUNK];
			if (chunk == NULL) {
				chunk = wb_arena_zalloc(restored->compiler->arena, JS_LAZY_CHUNK * sizeof(*chunk));
				if (chunk == NULL)
					js_compile_out_of_memory(restored->compiler);
				restored->chunks[(number - 1U) / JS_LAZY_CHUNK] = chunk;
			}

			/* The binding made for it before. */
			binding = chunk[(number - 1U) % JS_LAZY_CHUNK];
			if (binding != NULL)
				return binding;

			/* The first time: a binding of a scope the code around lives in an environment of. */
			binding = wb_arena_zalloc(restored->compiler->arena, sizeof(*binding));
			if (binding == NULL)
				js_compile_out_of_memory(restored->compiler);
			binding->name = record->names + entry->name_offset;
			binding->length = entry->name_length;
			binding->kind = entry->kind;
			binding->late = entry->late;
			binding->captured = 1;
			binding->in_env = 1;
			binding->location = entry->location;
			chunk[(number - 1U) % JS_LAZY_CHUNK] = binding;
			return binding;
		}
		slot = (slot + 1U) & record->mask;
	}

	/* The scope does not declare it. */
	return NULL;
}

/*
 * Tells whether a scope is one of the record of the scopes around a stub:
 * a function's own scope and a named function expression's are (the
 * functions' marks go with them), a block's or catch clause's only with an
 * environment (its bindings are all in registers otherwise, and a function
 * that used one would have captured it).
 */
static int
scope_in_record(
	const struct js_scope *scope)
{
	/* One put back around a stub already. */
	if (scope->restored != NULL)
		return 1;

	/* A block or a catch clause without an environment passes none and declares none in one. */
	if (js_scope_has_env_kind(scope))
		return scope->has_env;
	return 1;
}

/* Counts the functions between a function and the program. */
static uint32_t
scope_function_depth(
	const struct js_function_info *function)
{
	uint32_t depth;

	depth = 0;
	for (function = function->parent; function != NULL; function = function->parent)
		depth++;
	return depth;
}

/* The flags a record keeps of a function. */
static uint32_t
scope_function_flags(
	const struct js_function_info *function)
{
	uint32_t flags;

	flags = 0;
	if (function->has_env)
		flags |= JS_EVAL_RECORD_HAS_ENV;
	if (function->strict)
		flags |= JS_EVAL_RECORD_STRICT;
	if (function->program) {
		flags |= JS_EVAL_RECORD_PROGRAM;
	} else {
		if ((function->node->flags & JS_FLAG_ARROW) != 0U)
			flags |= JS_EVAL_RECORD_ARROW;
		if ((function->node->flags & JS_FLAG_FIELD_INIT) != 0U)
			flags |= JS_LAZY_RECORD_FIELD_INIT;
		if ((function->node->flags & JS_FLAG_STATIC_INIT) != 0U)
			flags |= JS_LAZY_RECORD_STATIC_INIT;
	}
	return flags;
}

/* Makes the record of one scope: its bindings that live in an environment, and the marks of its function. */
static struct js_scope_record *
scope_record_make(
	struct js_compiler *compiler,
	struct js_scope *scope,
	struct js_scope_record *parent)
{
	struct js_scope_record *record;
	const struct js_binding *binding;
	struct js_record_binding *entry;
	uint32_t count;
	uint32_t names_length;
	uint32_t offset;
	uint32_t number;
	uint32_t slot;

	/* How many bindings the environment holds, and the length of their names. */
	count = 0;
	names_length = 0;
	for (binding = scope->bindings; binding != NULL; binding = binding->next) {
		if (!binding->in_env)
			continue;
		count++;
		names_length += (uint32_t)binding->length;
	}

	/* The record, with room for them. */
	record = js_lazy_record_new(compiler, parent, count, names_length);
	record->depth = scope_function_depth(scope->function);
	record->function_flags = scope_function_flags(scope->function);
	record->kind = (uint32_t)scope->kind;
	record->has_env = (uint32_t)scope->has_env;

	/* Each of them, and its entry in the index. */
	offset = 0;
	number = 0;
	for (binding = scope->bindings; binding != NULL; binding = binding->next) {
		if (!binding->in_env)
			continue;
		entry = &record->bindings[number];
		entry->name_offset = offset;
		entry->name_length = (uint32_t)binding->length;
		entry->location = binding->location;
		entry->kind = (uint16_t)binding->kind;
		entry->late = (uint16_t)binding->late;
		if (binding->length != 0U)
			memcpy(record->names + offset, binding->name, binding->length * sizeof(uint16_t));
		offset += (uint32_t)binding->length;
		slot = scope_hash(binding->name, binding->length) & record->mask;
		while (record->index[slot] != 0U)
			slot = (slot + 1U) & record->mask;
		record->index[slot] = number + 1U;
		number++;
	}

	/* Succeeded: the record. */
	return record;
}

/*
 * Reports the record of the scopes around a function whose own scope is
 * given (NULL when nothing is around it): the scopes of the functions
 * around it, out to the program's, that a record keeps.  Each scope's
 * record is made once and shared by every stub inside it, and a scope put
 * back around code compiled later has its own.
 */
struct js_scope_record *
js_scope_record_of(
	struct js_compiler *compiler,
	struct js_scope *scope)
{
	struct js_scope *chain;
	struct js_scope **pending;
	struct js_scope_record *record;
	size_t count;
	size_t index;

	/* The scopes around the function, from the first that is another function's. */
	chain = scope->parent;
	while (chain != NULL && chain->function == scope->function)
		chain = chain->parent;

	/* Outwards to a scope that has its record already, counting the scopes that need one. */
	count = 0;
	record = NULL;
	for (; chain != NULL; chain = chain->parent) {
		if (!scope_in_record(chain))
			continue;
		if (chain->restored != NULL) {
			record = (struct js_scope_record *)chain->restored->record;
			break;
		}
		if (chain->record_cache != NULL) {
			record = chain->record_cache;
			break;
		}
		count++;
	}
	if (count == 0U)
		return record;

	/* The scopes that need one, from the inside out, in an array. */
	pending = wb_arena_alloc(compiler->arena, count * sizeof(*pending));
	if (pending == NULL)
		js_compile_out_of_memory(compiler);
	index = 0;
	chain = scope->parent;
	while (chain != NULL && chain->function == scope->function)
		chain = chain->parent;
	for (; chain != NULL && index < count; chain = chain->parent) {
		if (!scope_in_record(chain))
			continue;
		pending[index++] = chain;
	}

	/* Made from the outside in, each with the record around it. */
	while (index > 0U) {
		index--;
		record = scope_record_make(compiler, pending[index], record);
		pending[index]->record_cache = record;
	}

	/* Succeeded: the innermost's record. */
	return record;
}

/*
 * Puts back the scopes a record names, each as a scope of a function marked
 * outer, as the scopes around a direct eval's call are: the innermost is
 * the parent of the stub's function's scope.  Their bindings are looked up
 * in the records when a name is used.
 */
struct js_scope *
js_scope_restore(
	struct js_compiler *compiler,
	const struct js_scope_record *record)
{
	struct js_function_info *function;
	struct js_function_info *previous;
	struct js_lazy_restored *restored;
	struct js_scope *innermost;
	struct js_scope *last;
	struct js_scope *scope;
	uint32_t depth;

	/* Each record out from the innermost. */
	innermost = NULL;
	last = NULL;
	function = NULL;
	previous = NULL;
	depth = 0;
	for (; record != NULL; record = record->parent) {
		/* A new depth is another function. */
		if (function == NULL || record->depth != depth) {
			depth = record->depth;
			function = wb_arena_zalloc(compiler->arena, sizeof(*function));
			if (function == NULL)
				js_compile_out_of_memory(compiler);
			function->node = wb_arena_zalloc(compiler->arena, sizeof(*function->node));
			if (function->node == NULL)
				js_compile_out_of_memory(compiler);
			function->outer = 1;
			function->has_env = (record->function_flags & JS_EVAL_RECORD_HAS_ENV) != 0U;
			function->strict = (record->function_flags & JS_EVAL_RECORD_STRICT) != 0U;
			function->program = (record->function_flags & JS_EVAL_RECORD_PROGRAM) != 0U;
			function->node->kind = function->program ? JS_NODE_PROGRAM : JS_NODE_FUNCTION;
			if ((record->function_flags & JS_EVAL_RECORD_ARROW) != 0U)
				function->node->flags |= JS_FLAG_ARROW;
			if ((record->function_flags & JS_LAZY_RECORD_FIELD_INIT) != 0U)
				function->node->flags |= JS_FLAG_FIELD_INIT;
			if ((record->function_flags & JS_LAZY_RECORD_STATIC_INIT) != 0U)
				function->node->flags |= JS_FLAG_STATIC_INIT;
			if (previous != NULL)
				previous->parent = function;
			previous = function;
		}

		/* Its scope, which names what the record names. */
		scope = scope_new(compiler, NULL, function, (int)record->kind);
		scope->has_env = record->has_env != 0U;
		if (scope->kind == JS_SCOPE_FUNCTION)
			function->scope = scope;
		restored = wb_arena_zalloc(compiler->arena, sizeof(*restored));
		if (restored == NULL)
			js_compile_out_of_memory(compiler);
		restored->compiler = compiler;
		restored->record = record;
		scope->restored = restored;
		if (last != NULL) {
			last->parent = scope;
		} else {
			innermost = scope;
		}
		last = scope;
	}

	/* Succeeded: the innermost scope. */
	return innermost;
}

/* Runs the scope pass over the function of a stub, inside the scopes put back around it. */
struct js_function_info *
js_scope_analyze_stub(
	struct js_compiler *compiler,
	struct js_scope *outer,
	struct js_node *root)
{
	/* The function is not the program: its scope's parent is the innermost put-back scope. */
	return scope_function(compiler, outer, root, 0);
}

/*
 * Gives back the tree of a function's body, just parsed, when the function
 * becomes a stub: its first call parses its text again, so the script's
 * compile needs of the body only the names it uses and does not declare.
 *
 * body is the list of its statements, mark the arena before the first of
 * them, and start where their text starts.  The scope pass runs over this
 * one function, and a node of the names left (JS_NODE_OUTLINE) takes the
 * place of the tree.  Bodies inside it have been given back before, so each
 * name is carried outwards and no tree is walked twice.  Reports the list
 * that is the function's body from now on: that node, or body itself when
 * the tree stays.
 */
struct js_node *
js_outline_body(
	struct js_parser *parser,
	struct js_node *function,
	struct js_node *body,
	struct wb_arena_mark mark,
	uint32_t start)
{
	struct js_name_set names;
	struct js_scope around;
	struct js_binding *binding;
	struct js_outline *made;
	struct js_outline *outline;
	struct js_node *node;
	size_t size;
	int out_of_memory;
	int error;
	int uses_this;
	int is_this;

	/* A function that is likely called at once, or that runs a class's field, is compiled with the script; a short body holds little. */
	if (body == NULL || (function->flags & JS_FLAG_EAGER) != 0U || parser->field_depth != 0U)
		return body;
	if (parser->lexer.token.start - start < SCOPE_OUTLINE_MIN)
		return body;

	/* A function in it kept its tree for a reason that holds for this one too. */
	if (parser->outline_kept == JS_OUTLINE_KEPT_CLASS)
		return body;
	if (parser->outline_kept == JS_OUTLINE_KEPT_ARROW && (function->flags & JS_FLAG_ARROW) != 0U)
		return body;

	/* The pass over the function, as the whole of a program. */
	function->second = body;
	if (parser->context.strict)
		function->flags |= JS_FLAG_STRICT;
	error = scope_outline_pass(parser, function, &names, &around);
	function->second = NULL;
	function->scope = NULL;
	if (error == ENOMEM)
		js_fail_out_of_memory(parser);

	/* A private name of the class around it, or an error, which the script's own pass reports in its turn. */
	if (error != 0) {
		parser->outline_kept = JS_OUTLINE_KEPT_CLASS;
		return body;
	}

	/* Of the function around an arrow function, an outline tells only the use of its this. */
	uses_this = 0;
	for (binding = around.bindings; binding != NULL; binding = binding->next) {
		is_this = js_text_equal(binding->name, binding->length, js_this_name, JS_THIS_NAME_LENGTH);
		if (!is_this) {
			parser->outline_kept = JS_OUTLINE_KEPT_ARROW;
			return body;
		}
		uses_this = 1;
	}

	/* The names, outside the arena while the tree goes. */
	made = scope_outline_make(parser, &names, uses_this, &size, &out_of_memory);
	if (out_of_memory)
		js_fail_out_of_memory(parser);
	if (made == NULL) {
		parser->outline_kept = JS_OUTLINE_KEPT_CLASS;
		return body;
	}

	/* The tree goes, and the names take its place. */
	wb_arena_rewind(parser->arena, mark);
	outline = wb_arena_alloc(parser->arena, size);
	if (outline != NULL)
		memcpy(outline, made, size);
	free(made);
	if (outline == NULL)
		js_fail_out_of_memory(parser);

	/* Their node. */
	node = js_node_new(parser, JS_NODE_OUTLINE);
	node->outline = outline;
	parser->outlined = 1;
	parser->outline_kept = JS_OUTLINE_KEPT_NONE;

	/* Succeeded: the node is the body. */
	return node;
}

/* Runs the scope pass over one function: names gets the names it does not declare, and around what it takes of the function around it.  Reports 0, or why the pass stopped. */
static int
scope_outline_pass(
	struct js_parser *parser,
	struct js_node *function,
	struct js_name_set *names,
	struct js_scope *around)
{
	struct js_syntax_error error;
	struct js_compiler *compiler;
	struct js_function_info info;
	int jumped;

	/* The compiler lives in the arena (its jump buffer must outlive setjmp's frame). */
	compiler = wb_arena_zalloc(parser->arena, sizeof(*compiler));
	if (compiler == NULL)
		return ENOMEM;

	/* A program of nothing but the function. */
	memset(&error, 0, sizeof(error));
	memset(&info, 0, sizeof(info));
	memset(names, 0, sizeof(*names));
	memset(around, 0, sizeof(*around));
	compiler->arena = parser->arena;
	compiler->error = &error;
	compiler->stack_start = parser->stack_start;
	compiler->free_names = names;
	info.program = 1;
	info.scope = around;
	around->function = &info;
	around->kind = JS_SCOPE_FUNCTION;

	/* A failure comes back here. */
	jumped = setjmp(compiler->failure);
	if (jumped)
		return compiler->status;

	/* The pass. */
	scope_function(compiler, around, function, 0);

	/* Succeeded: the names and the bindings are in the arena. */
	return 0;
}

/*
 * Makes an outline of the names a pass left, outside the arena, with its
 * size.  Reports NULL when memory ran out (*out_of_memory is then 1), or
 * when a name is not in the source (it was written with an escape, and its
 * text would go with the tree).
 */
static struct js_outline *
scope_outline_make(
	const struct js_parser *parser,
	const struct js_name_set *names,
	int uses_this,
	size_t *size,
	int *out_of_memory)
{
	struct js_outline *outline;
	const struct js_name_slot *held;
	const uint16_t *source;
	uint32_t index;

	/* Room for each name. */
	*out_of_memory = 0;
	*size = sizeof(*outline) + names->count * sizeof(outline->names[0]);
	outline = malloc(*size);
	if (outline == NULL) {
		*out_of_memory = 1;
		return NULL;
	}

	/* The names, from the slots of the set that hold one. */
	source = parser->lexer.source;
	outline->count = 0;
	outline->uses_this = uses_this;
	for (index = 0; names->slots != NULL && index <= names->mask; index++) {
		held = &names->slots[index];
		if (held->name == NULL)
			continue;
		if (held->name < source || held->name >= source + parser->lexer.length) {
			free(outline);
			return NULL;
		}
		outline->names[outline->count].text = held->name;
		outline->names[outline->count].length = held->length;
		outline->count++;
	}

	/* Succeeded: the outline. */
	return outline;
}

/* Uses the names of a body that was given back, as the pass over its tree would. */
static void
scope_visit_outline(
	struct js_compiler *compiler,
	struct js_scope *scope,
	const struct js_outline *outline)
{
	size_t index;

	/* Each name the body uses and does not declare. */
	for (index = 0; index < outline->count; index++)
		scope_reference(compiler, scope, outline->names[index].text, outline->names[index].length);

	/* An arrow function's use of the this around it. */
	if (outline->uses_this)
		scope_arrow_this(compiler, scope);
}

/* Tells whether a body that was given back uses a name a scope declares. */
static int
scope_outline_reads(
	const struct js_scope *scope,
	const struct js_outline *outline)
{
	const struct js_binding *binding;
	size_t index;

	/* Each name the body uses and does not declare. */
	for (index = 0; index < outline->count; index++) {
		binding = scope_find(scope, outline->names[index].text, outline->names[index].length);
		if (binding != NULL)
			return 1;
	}

	/* The scope declares none of them. */
	return 0;
}
