/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The JavaScript compiler's entry, its functions and its statements: a
 * parsed program becomes a function of the shared bytecode, one code unit
 * for the program and one for each function in it.
 *
 * A function's frame holds its parameters first, then its other bindings
 * that no nested function captures, then the register of its environment
 * (the one it makes when it has captured bindings, or the one of the code
 * around it), then temporary values.  Its code starts by making the
 * environment, moving captured parameters into it, and making the
 * functions it declares; then its statements; then a return of undefined.
 *
 * The first pass covers the core of ES5: var, functions and closures,
 * arguments, this, the operators, object and array literals with
 * accessors, every ES5 statement, and labels.  What later phases
 * bring (let and const, arrow functions, classes, destructuring, spread,
 * templates, generators, async functions, regular expressions and direct
 * eval) arrived in later phases.  Modules have their own and re-exported
 * bindings, namespaces, and links that the host's graph makes.
 */

#include "js/compile.h"
#include "js/lazy.h"
#include "base/stats.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The hidden binding of export default's value, and the name it is exported as (and a function or class in it takes). */
static const uint16_t compile_default_local[] = { '*', 'd', 'e', 'f', 'a', 'u', 'l', 't', '*' };
static const uint16_t compile_default_name[] = { 'd', 'e', 'f', 'a', 'u', 'l', 't' };
#define COMPILE_COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* One exported local binding, whose slot is fixed when the compiler places bindings. */
struct js_module_export {
	uint16_t *name;
	size_t length;
	struct js_binding *binding;
	uint32_t slot;
};

/* One static named import waiting for the host to link its indirect binding. */
struct js_module_import {
	uint16_t *local;
	size_t local_length;
	uint16_t *imported;
	size_t imported_length;
	uint16_t *specifier;
	size_t specifier_length;
	/* The import attributes: the type's value when given, and whether a key other than type was. */
	uint16_t *type;
	size_t type_length;
	int has_type;
	int unknown_key;
	struct js_binding *binding;
	uint32_t slot;
	int linked;
	/* Whether the import binds the module's namespace (import * as name). */
	int namespace;
};

/*
 * One export of a binding of a module this one requests: export { x as y }
 * from, export * as y from (namespace), the re-export of an import, and
 * export * from (no name).  request is the index of the import entry that
 * requests the module.
 */
struct js_module_reexport {
	uint16_t *name;
	size_t length;
	uint16_t *imported;
	size_t imported_length;
	int namespace;
	size_t request;
};

/* What a name a module exports resolves to: a binding (the module and its slot), or a module's namespace. */
struct module_resolution {
	struct js_module *module;
	uint32_t slot;
	int namespace;
};

/* The results of resolving an exported name. */
#define MODULE_RESOLVED		0
#define MODULE_UNRESOLVED	1
#define MODULE_AMBIGUOUS	2

/* The shortest row of binary operators js_operator_chain lists. */
#define OPERATOR_CHAIN_MIN	32U

/* The (module, name) pairs a resolution has visited, which end a cycle of re-exports. */
struct module_resolve_set {
	struct module_resolve_visit {
		const struct js_module *module;
		const uint16_t *name;
		size_t length;
	} *visits;
	size_t count;
	size_t capacity;
};

/* The names a module exports, borrowed from the modules' records, and the modules visited for them. */
struct module_names {
	const uint16_t **names;
	size_t *lengths;
	size_t count;
	const struct js_module **modules;
	size_t module_count;
};

/* A namespace object's exports in order: each one's key and the environment slot that holds its value. */
struct module_namespace_table {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
#endif
	uint32_t count;
	struct module_namespace_entry {
		vm_value key;
		vm_value env;
		uint32_t slot;
	} entries[];
};

/* One compiled module instance, kept rooted by its owner until release. */
struct js_module {
	struct vm_realm *realm;
	vm_value env;
	vm_value function;
	struct js_module_export *exports;
	size_t export_count;
	struct js_module_import *imports;
	size_t import_count;
	struct js_module_reexport *reexports;
	size_t reexport_count;
	/* The module each import entry requests, which the host gives before linking. */
	struct js_module **requested;
	/* The one-slot environment whose slot holds the module's namespace object, made at its first use. */
	vm_value namespace_env;
	/* Whether the module reads import.meta, and the slot of its environment that holds the object. */
	int has_meta;
	uint32_t meta_slot;
	/* The function declarations of the module's body, made when it is linked: each one's code (a constant of the body's code) and its slot. */
	struct js_module_function {
		uint32_t constant;
		uint32_t slot;
	} *functions;
	size_t function_count;
	int instantiated;
	int rooted;
	int evaluated;
	int eval_status;
	/* Whether the module's body awaits at its top level: it then runs as an async function, whose promise is its end. */
	int awaits;
};

static void module_visit(struct vm_visitor *visitor, void *context);
static void compile_trace(struct vm_heap *heap, void *context);
static int module_resolve(struct js_module *module, const uint16_t *name, size_t length, struct module_resolution *found, int *kind);
static int module_resolve_in(struct js_module *module, const uint16_t *name, size_t length, struct module_resolve_set *set, struct module_resolution *found, int *kind);
static int module_exported_names(const struct js_module *module, struct module_names *names);
static int module_names_add(struct module_names *names, const uint16_t *name, size_t length);
static int module_name_compare(const void *left, const void *right);
static int module_namespace_env(struct js_module *module, struct vm_env **env);
static int module_run(struct vm_cover cover, struct js_module *module, vm_value *completion);
static int module_throw_unresolved(struct js_module *module, const struct js_module_import *import, const uint16_t *name, size_t length, int kind);
static void module_namespace_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int module_namespace_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int module_namespace_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int module_namespace_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int module_namespace_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int module_namespace_prevent_extensions(struct vm_object *object, int *allowed);
static const struct module_namespace_entry *module_namespace_find(struct vm_object *object, vm_value key);

#if VM_HEAP_NEW
/* A namespace object's table is an owned body that dies with its namespace object. */
static const struct vm_native_class module_namespace_class = {
	{ "module-namespace", module_namespace_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	VM_NATIVE_OWNED
};
#else
/* A namespace object's table is a cell the object's internal value holds. */
static const struct vm_cell_type module_namespace_type = { "module-namespace", module_namespace_trace, NULL, VM_CELL_SIZED | VM_CELL_FIXED };
#endif

/* A namespace object shows its exports as writable, enumerable, unconfigurable data and refuses every change. */
static const struct vm_native_operations module_namespace_native = {
	module_namespace_get_own,
	module_namespace_own_keys,
	module_namespace_define,
	module_namespace_delete,
	module_namespace_prevent_extensions, NULL, NULL
};
static void compile_release_all(struct js_compiler *compiler);
static struct js_compiler *compile_begin(struct js_program *program, struct js_syntax_error *error);
static int compile_program(struct vm_realm *realm, struct js_program *program, struct vm_function **function, struct js_module *module, const struct js_eval_site *site, struct js_syntax_error *error);
static int compile_program_code(struct vm_realm *realm, struct js_program *program, struct vm_function **function, struct js_module *module, const struct js_eval_site *site, struct js_syntax_error *error);
static int compile_stub_code(struct vm_realm *realm, struct js_program *program, struct vm_code *stub, struct js_syntax_error *error);
static void compile_eval_vars(struct js_function_compiler *fc);
static void compile_annex_b_var(struct js_function_compiler *fc, struct js_node *node);
static void compile_module_exports(struct js_compiler *compiler, struct js_function_info *info, struct js_module *module);
static void compile_module_export_name(struct js_compiler *compiler, struct js_function_info *info, struct js_module *module, struct js_node *name, struct js_node *exported);
static void compile_module_export_local(struct js_compiler *compiler, struct js_function_info *info, struct js_module *module, struct js_node *local, struct js_node *exported);
static void compile_module_export_target(struct js_compiler *compiler, struct js_function_info *info, struct js_module *module, struct js_node *target);
static void compile_module_export_unique(struct js_compiler *compiler, struct js_module *module, const uint16_t *name, size_t length, struct js_node *node);
static void compile_module_reexport(struct js_compiler *compiler, struct js_module *module, struct js_node *exported, const uint16_t *imported, size_t imported_length, int namespace, size_t request, struct js_node *node);
static void compile_module_imports(struct js_compiler *compiler, struct js_function_info *info, struct js_module *module);
static void compile_module_function(struct js_compiler *compiler, struct js_module *module, uint32_t constant, uint32_t slot);
static void compile_module_export_from(struct js_compiler *compiler, struct js_module *module, struct js_node *item);
static struct js_module_import *compile_module_import_entry(struct js_compiler *compiler, struct js_module *module, struct js_node *specifier, struct js_node *local, struct js_node *imported, struct js_node *attributes, struct js_binding *binding);
static void compile_prepare(struct js_function_compiler *fc);
static void compile_place_binding(struct js_function_compiler *fc, struct js_scope *scope, struct js_binding *binding, uint32_t *env_count);
static void compile_prologue(struct js_function_compiler *fc, uint32_t env_count);
static void compile_import_meta(struct js_function_compiler *fc, struct js_binding *binding);
static void compile_super_binding(struct js_function_compiler *fc, struct js_binding *binding);
static void compile_empty_binding(struct js_function_compiler *fc, const struct js_binding *binding);
static void compile_hoisted(struct js_function_compiler *fc);
static void compile_map_arguments(struct js_function_compiler *fc);
static uint32_t compile_flags(const struct js_compiler *compiler, const struct js_function_info *info);
static void compile_function_name(const struct js_node *node, const uint16_t **name, size_t *name_length);
static void compile_infer_names(struct js_compiler *compiler, struct js_node *node, const struct js_function_info *info, const uint16_t *name, size_t name_length);
static void compile_statement(struct js_function_compiler *fc, struct js_node *node);
static void compile_variables(struct js_function_compiler *fc, struct js_node *node);
static void compile_expression_statement(struct js_function_compiler *fc, struct js_node *node);
static void compile_if(struct js_function_compiler *fc, struct js_node *node);
static struct js_target *compile_target_push(struct js_function_compiler *fc, int loop);
static void compile_target_pop(struct js_function_compiler *fc, struct js_target *target);
static void compile_for(struct js_function_compiler *fc, struct js_node *node);
static void compile_for_in(struct js_function_compiler *fc, struct js_node *node);
static void compile_for_object(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
static void compile_for_of(struct js_function_compiler *fc, struct js_node *node);
static void compile_for_await(struct js_function_compiler *fc, struct js_node *node);
static void compile_await_value(struct js_function_compiler *fc, uint32_t value);
static void compile_async_close(struct js_function_compiler *fc, uint32_t iterator, uint32_t sync, int quiet);
static uint32_t compile_ascii_key(struct js_function_compiler *fc, const char *name);
static void compile_while(struct js_function_compiler *fc, struct js_node *node);
static void compile_do_while(struct js_function_compiler *fc, struct js_node *node);
static void compile_jump_statement(struct js_function_compiler *fc, struct js_node *node);
static void compile_jump_out(struct js_function_compiler *fc, uint32_t label, uint32_t finally_depth);
static int compile_has_label(const struct js_target *target, const uint16_t *name, size_t length);
static void compile_return(struct js_function_compiler *fc, struct js_node *node);
static void compile_throw(struct js_function_compiler *fc, struct js_node *node);
static void compile_switch(struct js_function_compiler *fc, struct js_node *node);
static void compile_labeled(struct js_function_compiler *fc, struct js_node *node);
static void compile_try(struct js_function_compiler *fc, struct js_node *node);
static void compile_catch(struct js_function_compiler *fc, struct js_node *node, uint32_t start, uint32_t after);
static void compile_finally_dispatch(struct js_function_compiler *fc, struct js_finally *handler);
static void compile_dispatch_case(struct js_function_compiler *fc, uint32_t kind_register, int code, uint32_t skip);
static void compile_lexicals_empty(struct js_function_compiler *fc, struct js_scope *scope);
static void compile_scope_renew(struct js_function_compiler *fc, struct js_scope *scope, uint32_t outer_env);
static void compile_block(struct js_function_compiler *fc, struct js_node *node);
static void compile_parameters(struct js_function_compiler *fc);
static void compile_class_declaration(struct js_function_compiler *fc, struct js_node *node);
static void compile_with(struct js_function_compiler *fc, struct js_node *node);

/*
 * Makes the part of a parsed program's compilation that needs no realm (the
 * scope pass), which js_compile then does not make again.  It touches only
 * the program, so it may run on another thread than the realm's.
 *
 * It is for a script: neither a module nor the code of an eval.  Returns 0,
 * EINVAL with *error (which the compile of the program would report), or
 * ENOMEM; after an error the program can only be released.
 */
int
js_program_prepare(
	struct js_program *program,
	struct js_syntax_error *error)
{
	struct js_compiler *compiler;
	int64_t started;
	int jumped;

	/* No error yet. */
	memset(error, 0, sizeof(*error));
	started = wb_stats_now_us();

	/* The compiler, which stays in the program's arena for the code pass. */
	compiler = compile_begin(program, error);
	if (compiler == NULL)
		return ENOMEM;

	/* The pass may use as much of this thread's stack as a whole compile. */
	compiler->stack_start = PORTABLE_FRAME_ADDRESS();

	/* A failure comes back here (the pass makes nothing outside the arena); the time it took counts as well. */
	jumped = setjmp(compiler->failure);
	if (jumped) {
		wb_stats_add(WB_STAT_JS_COMPILE_US, wb_stats_now_us() - started);
		return compiler->status;
	}

	/* The scopes, counted as the part of the compile they are. */
	program->info = js_scope_analyze(compiler, program->root);
	program->compiler = compiler;
	wb_stats_add(WB_STAT_JS_COMPILE_US, wb_stats_now_us() - started);

	/* Succeeded: the program waits for its code pass. */
	return 0;
}

/*
 * Compiles a parsed program into a function of a realm (the program's code
 * with no parameters; the caller supplies its top-level this).
 * Returns 0, EINVAL with *error saying what is not supported, or ENOMEM.
 */
int
js_compile(
	struct vm_realm *realm,
	struct js_program *program,
	struct vm_function **function,
	struct js_syntax_error *error)
{
	int64_t started;
	int status;

	/* Compiles, and counts what it took. */
	started = wb_stats_now_us();
	status = compile_program(realm, program, function, NULL, NULL, error);
	wb_stats_add(WB_STAT_JS_COMPILE_US, wb_stats_now_us() - started);

	/* Succeeded or not: the compile's own result. */
	return status;
}

/*
 * Compiles the code of an eval into a function to call with the this its
 * caller sees: an indirect eval's (site's record NULL) at the top, a
 * direct eval's inside the scopes its record describes, with the
 * environment of the call.  Returns as js_compile does.
 */
int
js_compile_eval(
	struct vm_realm *realm,
	struct js_program *program,
	const struct js_eval_site *site,
	struct vm_function **function,
	struct js_syntax_error *error)
{
	int64_t started;
	int status;

	/* Compiles, and counts what it took. */
	started = wb_stats_now_us();
	status = compile_program(realm, program, function, NULL, site, error);
	wb_stats_add(WB_STAT_JS_COMPILE_US, wb_stats_now_us() - started);

	/* Succeeded or not: the compile's own result. */
	return status;
}

/* Makes the compiler of a program with all of it that needs no realm; NULL when memory ran out. */
static struct js_compiler *
compile_begin(
	struct js_program *program,
	struct js_syntax_error *error)
{
	struct js_compiler *compiler;

	/* The compiler lives in the program's arena (it must outlive setjmp's frame). */
	compiler = wb_arena_zalloc(&program->arena, sizeof(*compiler));
	if (compiler == NULL)
		return NULL;

	/* What the program says of itself. */
	compiler->arena = &program->arena;
	compiler->error = error;
	compiler->scoped = program->scoped;
	compiler->browser = program->browser;
	compiler->builtin = program->builtin;
	compiler->source = program->source;
	compiler->source_length = program->source_length;
	wb_vector_init(&compiler->records, sizeof(struct js_scope_record *));

	/* Succeeded: the compiler. */
	return compiler;
}

/*
 * Compiles either a classic program or a module with a retained environment.
 * A failure jumps out of the functions of the compiler, past the end each
 * would give its slots back at, so all of them are given back here.
 */
static int
compile_program(
	struct vm_realm *realm,
	struct js_program *program,
	struct vm_function **function,
	struct js_module *module,
	const struct js_eval_site *site,
	struct js_syntax_error *error)
{
	size_t mark;
	int status;

	/* Compiles, and takes off the slots of the functions a failure jumped over. */
	mark = vm_pin_enter(realm->heap);
	status = compile_program_code(realm, program, function, module, site, error);
	return vm_pin_return(realm->heap, mark, status);
}

/* Compiles a program or a module for compile_program; what a failure jumps back to is here. */
static int
compile_program_code(
	struct vm_realm *realm,
	struct js_program *program,
	struct vm_function **function,
	struct js_module *module,
	const struct js_eval_site *site,
	struct js_syntax_error *error)
{
	struct js_compiler *volatile compiler;
	struct js_function_info *info;
	struct vm_cell *code_root;
	struct vm_function *made;
	struct vm_code *code;
	struct js_binding *meta;
	struct js_binding *binding;
	struct vm_env *env;
	size_t index;
	int jumped;
	int status;

	/* The compiler: the one js_program_prepare left (told where this call's error goes and that the arena may have moved with the program), or a new one (volatile, so that a jump back to setjmp finds it whatever register it was in). */
	*function = NULL;
	memset(error, 0, sizeof(*error));
	compiler = program->compiler;
	if (compiler != NULL) {
		compiler->arena = &program->arena;
		compiler->error = error;
	} else {
		compiler = compile_begin(program, error);
		if (compiler == NULL)
			return ENOMEM;
	}

	/* The stack used from here is this thread's, whichever thread found the scopes. */
	compiler->stack_start = PORTABLE_FRAME_ADDRESS();

	/* The realm the code is for, and what the program is compiled as. */
	compiler->realm = realm;
	compiler->module_instance = module != NULL;
	compiler->module = module;
	if (site != NULL) {
		compiler->eval_code = 1;
		compiler->eval_record = site->record;
	}

	/* The constants of the code being written are the collector's to see, and compilation must not collect across setjmp. */
	status = vm_heap_add_tracer(realm->heap, compile_trace, compiler);
	if (status != 0)
		return status;
	vm_no_gc_begin(realm->heap);

	/* A failure comes back here. */
	jumped = setjmp(compiler->failure);
	if (jumped) {
		compile_release_all(compiler);
		vm_no_gc_end(realm->heap);
		vm_heap_remove_tracer(realm->heap, compile_trace, compiler);
		wb_vector_release(&compiler->records);
		return compiler->status;
	}

	/* The scopes, unless they were found ahead, then the program's code (meta is first set here, after setjmp, so that no jump back reads it). */
	meta = NULL;
	info = program->info;
	if (info == NULL)
		info = js_scope_analyze(compiler, program->root);

	/* Functions that can be are compiled when first called: not in a module, an eval, the browser's own code or a script whose names a with or an eval looks up. */
	if (js_lazy_mode() != JS_LAZY_MODE_OFF && module == NULL && site == NULL && !compiler->scoped && !compiler->browser &&
	    !compiler->has_with && compiler->source != NULL && (program->root->flags & JS_FLAG_MODULE) == 0U) {
		compiler->lazy = 1;
		compiler->lazy_all = js_lazy_mode() == JS_LAZY_MODE_ALL;
	}
	if (module != NULL) {
		compile_module_imports(compiler, info, module);
		compile_module_exports(compiler, info, module);

		/* import.meta: the object lives in a slot of the module's environment, which the host reaches. */
		for (meta = info->scope->bindings; meta != NULL; meta = meta->next) {
			if (meta->kind == JS_BINDING_IMPORT_META)
				break;
		}
		if (meta != NULL) {
			meta->captured = 1;
			info->has_env = 1;
		}
	}
	code = js_compile_function(compiler, NULL, info->node, NULL, 0);
	if (module != NULL) {
		for (index = 0; index < module->export_count; index++) {
			module->exports[index].slot = module->exports[index].binding->location;
			module->exports[index].binding = NULL;
		}
		for (index = 0; index < module->import_count; index++) {
			if (module->imports[index].binding != NULL)
				module->imports[index].slot = module->imports[index].binding->location;
			module->imports[index].binding = NULL;
		}
		if (meta != NULL) {
			module->has_meta = 1;
			module->meta_slot = meta->location;
		}
	}
	vm_no_gc_end(realm->heap);
	vm_heap_remove_tracer(realm->heap, compile_trace, compiler);
	wb_vector_release(&compiler->records);

	/* A linked module owns an environment that its program and exports share. */
	env = NULL;
	if (module != NULL) {
		code_root = &code->cell;
		status = vm_heap_add_root(realm->heap, &code_root);
		if (status != 0)
			return status;
		env = vm_env_create(realm->heap, NULL, compiler->module_env_count);
		vm_heap_remove_root(realm->heap, &code_root);
		if (env == NULL)
			return ENOMEM;
		module->env = vm_value_cell(env);
		for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
			if ((binding->kind == JS_BINDING_LET || binding->kind == JS_BINDING_CONST) && binding->in_env)
				vm_env_slots(env)[binding->location] = VM_VALUE_EMPTY;
		}
	}

	/* A direct eval's code runs in the environment of its call. */
	if (site != NULL)
		env = vm_env_of(site->env);

	/* The program as a function, retaining the module environment when present. */
	made = vm_closure_create(realm, code, env);
	if (made == NULL)
		return ENOMEM;
	if (module != NULL)
		module->function = vm_value_cell(made);

	/* Succeeded: the program's function. */
	*function = made;
	return 0;
}

/* Records the exports of the module's own bindings (the re-exports from other modules were recorded with the imports). */
static void
compile_module_exports(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_module *module)
{
	struct js_node *item;
	struct js_node *declaration;
	struct js_node *part;

	/* Each export of this module's own bindings. */
	for (item = info->node->first; item != NULL; item = item->next) {
		if (item->kind != JS_NODE_EXPORT || item->second != NULL || (item->flags & JS_FLAG_ALL) != 0U)
			continue;

		/* export { local as exported }, maybe empty: names of bindings declared elsewhere in the module. */
		if (!js_export_is_declaration(item)) {
			for (part = item->first; part != NULL; part = part->next)
				compile_module_export_local(compiler, info, module, part->first, part->second);
			continue;
		}

		/* A default export of a function or class (anonymous ones have the hidden name) is exported as default. */
		declaration = item->first;
		if ((item->flags & JS_FLAG_DEFAULT) != 0U) {
			compile_module_export_name(compiler, info, module, declaration, NULL);
			continue;
		}

		/* A declaration's name, or the names of each var/let/const declarator's target. */
		if (declaration->kind == JS_NODE_VARIABLES) {
			for (part = declaration->first; part != NULL; part = part->next)
				compile_module_export_target(compiler, info, module, part->first);
		} else if (declaration->kind == JS_NODE_FUNCTION_DECLARATION ||
		    declaration->kind == JS_NODE_CLASS_DECLARATION) {
			compile_module_export_name(compiler, info, module, declaration, declaration);
		} else {
			js_compile_unsupported(compiler, declaration, "this kind of module export");
		}
	}
}

/* Exports the names of a declarator's target: a name, or each name inside a pattern. */
static void
compile_module_export_target(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_module *module,
	struct js_node *target)
{
	struct js_node *element;

	/* Nothing to export. */
	if (target == NULL)
		return;

	/* A name. */
	if (target->kind == JS_NODE_IDENTIFIER) {
		compile_module_export_name(compiler, info, module, target, target);
		return;
	}

	/* A pattern's elements, a default's or a rest's target. */
	for (element = target->first; element != NULL; element = element->next) {
		if (element->kind == JS_NODE_PROPERTY) {
			compile_module_export_target(compiler, info, module, element->second);
		} else {
			compile_module_export_target(compiler, info, module, element);
		}
	}
}

/* Exports one local name of export { }: a binding of this module, or an import, which is exported from its module. */
static void
compile_module_export_local(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_module *module,
	struct js_node *local,
	struct js_node *exported)
{
	struct js_module_import *candidate;
	struct js_module_import *import;
	struct js_binding *binding;
	size_t index;

	/* The binding of the name. */
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		if (js_text_equal(binding->name, binding->length, local->text, local->text_length))
			break;
	}

	/* A binding of this module's own. */
	if (binding == NULL || binding->kind != JS_BINDING_IMPORT) {
		compile_module_export_name(compiler, info, module, local, exported);
		return;
	}

	/* An import: the same binding of the module it is imported from (its namespace for import * as). */
	import = NULL;
	for (index = 0; index < module->import_count; index++) {
		candidate = &module->imports[index];
		if (candidate->local != NULL && js_text_equal(candidate->local, candidate->local_length, local->text, local->text_length)) {
			import = candidate;
			break;
		}
	}
	if (import == NULL)
		js_compile_fail(compiler, local, "Module import has no local binding");
	compile_module_reexport(compiler, module, exported, import->imported, import->imported_length,
	    import->namespace, index, local);
}

/* Fails when a name is exported already, by this module's own binding or a re-export. */
static void
compile_module_export_unique(
	struct js_compiler *compiler,
	struct js_module *module,
	const uint16_t *name,
	size_t length,
	struct js_node *node)
{
	size_t index;

	for (index = 0; index < module->export_count; index++) {
		if (js_text_equal(module->exports[index].name, module->exports[index].length, name, length))
			js_compile_fail(compiler, node, "Duplicate module export");
	}
	for (index = 0; index < module->reexport_count; index++) {
		if (module->reexports[index].name != NULL &&
		    js_text_equal(module->reexports[index].name, module->reexports[index].length, name, length))
			js_compile_fail(compiler, node, "Duplicate module export");
	}
}

/* Records one re-export: exported names it (NULL for export *), imported is the name in the requested module (NULL for a namespace). */
static void
compile_module_reexport(
	struct js_compiler *compiler,
	struct js_module *module,
	struct js_node *exported,
	const uint16_t *imported,
	size_t imported_length,
	int namespace,
	size_t request,
	struct js_node *node)
{
	struct js_module_reexport *reexports;
	struct js_module_reexport *entry;

	/* One exported name may not appear twice. */
	if (exported != NULL)
		compile_module_export_unique(compiler, module, exported->text, exported->text_length, node);

	/* The entry, which owns copies of its names beyond the parser arena's lifetime. */
	reexports = realloc(module->reexports, (module->reexport_count + 1U) * sizeof(*reexports));
	if (reexports == NULL)
		js_compile_out_of_memory(compiler);
	module->reexports = reexports;
	entry = &reexports[module->reexport_count];
	memset(entry, 0, sizeof(*entry));
	module->reexport_count++;
	entry->namespace = namespace;
	entry->request = request;
	if (exported != NULL) {
		entry->name = malloc((exported->text_length + 1U) * sizeof(uint16_t));
		if (entry->name == NULL)
			js_compile_out_of_memory(compiler);
		memcpy(entry->name, exported->text, exported->text_length * sizeof(uint16_t));
		entry->name[exported->text_length] = 0;
		entry->length = exported->text_length;
	}
	if (imported != NULL && !namespace) {
		entry->imported = malloc((imported_length + 1U) * sizeof(uint16_t));
		if (entry->imported == NULL)
			js_compile_out_of_memory(compiler);
		memcpy(entry->imported, imported, imported_length * sizeof(uint16_t));
		entry->imported[imported_length] = 0;
		entry->imported_length = imported_length;
	}
}

/* Retains one exported name and its local binding for later slot lookup. */
static void
compile_module_export_name(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_module *module,
	struct js_node *name,
	struct js_node *exported)
{
	static const uint16_t default_local[] = { '*', 'd', 'e', 'f', 'a', 'u', 'l', 't', '*' };
	static const uint16_t default_name[] = { 'd', 'e', 'f', 'a', 'u', 'l', 't' };
	struct js_module_export *exports;
	struct js_module_export *entry;
	struct js_binding *binding;
	const uint16_t *exported_text;
	size_t exported_length;
	int same;

	/* The parser and scope pass must have given the export a binding. */
	if (name->text == NULL)
		js_compile_fail(compiler, name, "An exported declaration needs a name");
	binding = NULL;
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		same = binding->length == name->text_length;
		if (same)
			same = memcmp(binding->name, name->text, name->text_length * sizeof(uint16_t)) == 0;
		if (same)
			break;
	}
	if (binding == NULL)
		js_compile_fail(compiler, name, "Exported declaration has no local binding");

	/* The exported name: the local one, another one after as, or default (for a default export and the hidden constant). */
	exported_text = name->text;
	exported_length = name->text_length;
	if (exported != NULL) {
		exported_text = exported->text;
		exported_length = exported->text_length;
	} else {
		exported_text = default_name;
		exported_length = sizeof(default_name) / sizeof(default_name[0]);
	}
	if (name->text_length == sizeof(default_local) / sizeof(default_local[0]) &&
	    memcmp(name->text, default_local, sizeof(default_local)) == 0) {
		exported_text = default_name;
		exported_length = sizeof(default_name) / sizeof(default_name[0]);
	}

	/* One exported name may not appear twice. */
	compile_module_export_unique(compiler, module, exported_text, exported_length, name);

	/* The instance keeps a copy beyond the parser arena's lifetime. */
	exports = realloc(module->exports, (module->export_count + 1U) * sizeof(*exports));
	if (exports == NULL)
		js_compile_out_of_memory(compiler);
	module->exports = exports;
	entry = &exports[module->export_count];
	memset(entry, 0, sizeof(*entry));
	entry->name = malloc((exported_length + 1U) * sizeof(uint16_t));
	if (entry->name == NULL)
		js_compile_out_of_memory(compiler);
	memcpy(entry->name, exported_text, exported_length * sizeof(uint16_t));
	entry->name[exported_length] = 0;
	entry->length = exported_length;
	entry->binding = binding;
	module->export_count++;

	/* An export lives in the module's retained environment, even without a closure. */
	binding->captured = 1;
	info->has_env = 1;
}

/*
 * Adds one import entry of a module: where it comes from (the specifier and
 * its attributes) and, for a binding, the imported and local names.
 */
static struct js_module_import *
compile_module_import_entry(
	struct js_compiler *compiler,
	struct js_module *module,
	struct js_node *specifier,
	struct js_node *local,
	struct js_node *imported,
	struct js_node *attributes,
	struct js_binding *binding)
{
	static const uint16_t type_key[] = { 't', 'y', 'p', 'e' };
	struct js_module_import *imports;
	struct js_module_import *entry;
	struct js_node *attribute;
	struct js_node *key;
	struct js_node *value;

	/* The entry. */
	imports = realloc(module->imports, (module->import_count + 1U) * sizeof(*imports));
	if (imports == NULL)
		js_compile_out_of_memory(compiler);
	module->imports = imports;
	entry = &imports[module->import_count];
	memset(entry, 0, sizeof(*entry));
	module->import_count++;

	/* The names it owns. */
	entry->specifier = malloc((specifier->text_length + 1U) * sizeof(uint16_t));
	if (entry->specifier == NULL)
		js_compile_out_of_memory(compiler);
	memcpy(entry->specifier, specifier->text, specifier->text_length * sizeof(uint16_t));
	entry->specifier[specifier->text_length] = 0;
	entry->specifier_length = specifier->text_length;
	if (local != NULL) {
		entry->local = malloc((local->text_length + 1U) * sizeof(uint16_t));
		if (entry->local == NULL)
			js_compile_out_of_memory(compiler);
		memcpy(entry->local, local->text, local->text_length * sizeof(uint16_t));
		entry->local[local->text_length] = 0;
		entry->local_length = local->text_length;

		/* A namespace import has no imported name. */
		entry->namespace = imported == NULL;
		if (imported != NULL) {
			entry->imported = malloc((imported->text_length + 1U) * sizeof(uint16_t));
			if (entry->imported == NULL)
				js_compile_out_of_memory(compiler);
			memcpy(entry->imported, imported->text, imported->text_length * sizeof(uint16_t));
			entry->imported[imported->text_length] = 0;
			entry->imported_length = imported->text_length;
		}
	} else {
		/* Nothing to bind: there is nothing for the host to link. */
		entry->linked = 1;
	}
	entry->binding = binding;

	/* The attributes: type is the only key a module knows. */
	for (attribute = attributes; attribute != NULL; attribute = attribute->next) {
		key = attribute->first;
		value = attribute->second;
		if (key == NULL || value == NULL || key->text == NULL ||
		    key->text_length != sizeof(type_key) / sizeof(type_key[0]) ||
		    memcmp(key->text, type_key, sizeof(type_key)) != 0) {
			entry->unknown_key = 1;
			continue;
		}
		entry->has_type = 1;
		entry->type = malloc((value->text_length + 1U) * sizeof(uint16_t));
		if (entry->type == NULL)
			js_compile_out_of_memory(compiler);
		memcpy(entry->type, value->text, value->text_length * sizeof(uint16_t));
		entry->type[value->text_length] = 0;
		entry->type_length = value->text_length;
	}
	return entry;
}

/* Records an export from another module: the module it requests, then each name (none for export {} from) or the star. */
static void
compile_module_export_from(
	struct js_compiler *compiler,
	struct js_module *module,
	struct js_node *item)
{
	struct js_node *part;
	size_t request;

	/* The module requested, which links and runs before this one even when nothing is exported from it. */
	if (item->second->kind != JS_NODE_STRING)
		js_compile_unsupported(compiler, item, "this kind of module export");
	request = module->import_count;
	compile_module_import_entry(compiler, module, item->second, NULL, NULL, item->third, NULL);

	/* export * from (no name) and export * as name from (its namespace). */
	if ((item->flags & JS_FLAG_ALL) != 0U) {
		compile_module_reexport(compiler, module, item->first, NULL, 0, item->first != NULL, request, item);
		return;
	}

	/* export { imported as exported } from. */
	for (part = item->first; part != NULL; part = part->next)
		compile_module_reexport(compiler, module, part->second, part->first->text, part->first->text_length, 0, request, part);
}

/* Records static named imports and keeps their local slots after evaluation. */
static void
compile_module_imports(
	struct js_compiler *compiler,
	struct js_function_info *info,
	struct js_module *module)
{
	struct js_binding *binding;
	struct js_node *item;
	struct js_node *part;
	struct js_node *local;
	struct js_node *imported;
	struct js_node *specifier;
	struct js_node default_node;
	static const uint16_t default_text[] = { 'd', 'e', 'f', 'a', 'u', 'l', 't' };
	int same;

	/* Each module the module requests, in the order of the source: imports, and exports from another module. */
	for (item = info->node->first; item != NULL; item = item->next) {
		if (item->kind == JS_NODE_EXPORT && item->second != NULL) {
			compile_module_export_from(compiler, module, item);
			continue;
		}
		if (item->kind != JS_NODE_IMPORT)
			continue;
		specifier = item->second;
		if (specifier == NULL || specifier->kind != JS_NODE_STRING)
			js_compile_unsupported(compiler, item, "this kind of module import");

		/* An import with no bindings only loads the module. */
		if (item->first == NULL) {
			compile_module_import_entry(compiler, module, specifier, NULL, NULL, item->third, NULL);
			continue;
		}
		for (part = item->first; part != NULL; part = part->next) {
			imported = part->first;
			local = part->second;

			/* A default import names the default export (a namespace import has no imported name). */
			if (imported == NULL && local != NULL && local->kind == JS_NODE_IDENTIFIER && (part->flags & JS_FLAG_ALL) == 0U) {
				imported = &default_node;
				default_node.kind = JS_NODE_IDENTIFIER;
				default_node.text = default_text;
				default_node.text_length = sizeof(default_text) / sizeof(default_text[0]);
			}
			if ((imported == NULL && (part->flags & JS_FLAG_ALL) == 0U) ||
			    (imported != NULL && imported->kind != JS_NODE_IDENTIFIER && imported->kind != JS_NODE_STRING) ||
			    local == NULL || local->kind != JS_NODE_IDENTIFIER)
				js_compile_unsupported(compiler, part, "this kind of module import");

			/* The scope pass already declared the local name. */
			binding = NULL;
			for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
				same = binding->length == local->text_length;
				if (same)
					same = memcmp(binding->name, local->text,
					    local->text_length * sizeof(uint16_t)) == 0;
				if (same)
					break;
			}
			if (binding == NULL || binding->kind != JS_BINDING_IMPORT)
				js_compile_fail(compiler, local, "Module import has no local binding");

			/* A stable import entry owns its names beyond the parser arena. */
			compile_module_import_entry(compiler, module, specifier, local, imported, item->third, binding);
			binding->captured = 1;
			info->has_env = 1;
		}
	}
}

/*
 * Parses, compiles and runs a script with the global object as this;
 * stores its completion value (its last expression statement's).  Returns 0, VM_THROWN with
 * the realm's exception set, EINVAL with *error describing a syntax error
 * or what is not supported, or ENOMEM.
 */
int
js_run_script(
	struct vm_realm *realm,
	const uint16_t *source,
	size_t length,
	unsigned how,
	vm_value *result,
	struct js_syntax_error *error)
{
	int status;

	/* A script with no source metadata. */
	status = js_run_script_source(realm, source, length, how, VM_VALUE_UNDEFINED, result, error);
	return status;
}

/*
 * Runs a script as js_run_script does, with source metadata (a value the
 * caller keeps alive for the call, or undefined) attached to the script's
 * function before it runs, which the closures made in it inherit.
 */
int
js_run_script_source(
	struct vm_realm *realm,
	const uint16_t *source,
	size_t length,
	unsigned how,
	vm_value metadata,
	vm_value *result,
	struct js_syntax_error *error)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = js_run_script_source_covered(VM_COVER_NONE, realm, source, length, how, metadata, result, error);
	return status;
}

/*
 * Runs a script as js_run_script_source does, for C code that has a cover
 * (vm/gc.h).
 */
int
js_run_script_source_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	const uint16_t *source,
	size_t length,
	unsigned how,
	vm_value metadata,
	vm_value *result,
	struct js_syntax_error *error)
{
	struct js_program program;
	struct vm_function *function;
	vm_value callee;
	vm_value this_value;
	size_t mark;
	size_t height;
	int status;

	/* The tree. */
	*result = VM_VALUE_UNDEFINED;
	status = js_parse(source, length, how, &program, error);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &metadata);

	/* The code (the tree is no longer needed after it). */
	status = js_compile(realm, &program, &function, error);
	js_program_release(&program);
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* The source metadata, before any closure can be made. */
	function->source = metadata;
	vm_heap_barrier_value(realm->heap, &function->object.cell, metadata);

	/* A module's top-level this is undefined; a classic script receives the global object. */
	callee = vm_value_cell(function);
	this_value = VM_VALUE_UNDEFINED;
	if ((how & JS_PARSE_MODULE) == 0U)
		this_value = vm_value_cell(realm->shown);

	/* The run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &callee);
	vm_pin_argument(realm->heap, &this_value);
	status = vm_function_call_covered(cover, realm, &callee, &this_value, NULL, 0, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: the script ran to its end. */
	return vm_pin_return(realm->heap, height, 0);
}

/* Parses and compiles one module with an environment its owner can retain. */
int
js_module_create(
	struct vm_realm *realm,
	const uint16_t *source,
	size_t length,
	struct js_module **module,
	struct js_syntax_error *error)
{
	struct js_module *created;
	struct js_program program;
	struct vm_function *function;
	struct vm_object *meta;
	struct vm_env *env;
	int64_t started;
	int status;

	/* The owner and its collector-visited root slots. */
	*module = NULL;
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->realm = realm;
	created->env = VM_VALUE_EMPTY;
	created->function = VM_VALUE_EMPTY;
	created->namespace_env = VM_VALUE_EMPTY;
	status = vm_root_add(realm->heap, module_visit, created, 0U);
	if (status != 0) {
		free(created);
		return status;
	}
	created->rooted = 1;

	/* The module program, then its retained closure and export slots. */
	status = js_parse(source, length, JS_PARSE_MODULE, &program, error);
	if (status == 0) {
		started = wb_stats_now_us();
		status = compile_program(realm, &program, &function, created, NULL, error);
		wb_stats_add(WB_STAT_JS_COMPILE_US, wb_stats_now_us() - started);

		/* The parser marks a program that awaits at its top level. */
		if ((program.root->flags & JS_FLAG_ASYNC) != 0U)
			created->awaits = 1;
		js_program_release(&program);
	}

	/* The object import.meta is: the host adds its properties before the module runs. */
	if (status == 0 && created->has_meta) {
		meta = vm_object_create(realm->heap, NULL);
		if (meta == NULL) {
			status = ENOMEM;
		} else {
			env = vm_env_of(created->env);
			vm_env_slots(env)[created->meta_slot] = vm_value_cell(meta);
			vm_heap_barrier(realm->heap, &env->cell, &meta->cell);
		}
	}
	/* A place for the module each import entry requests. */
	if (status == 0 && created->import_count != 0) {
		created->requested = calloc(created->import_count, sizeof(*created->requested));
		if (created->requested == NULL)
			status = ENOMEM;
	}
	if (status != 0) {
		js_module_release(created);
		return status;
	}

	/* The instance is ready for one evaluation. */
	*module = created;
	return 0;
}

/* Runs a module's body once; *completion, a slot the caller pinned, takes what the call gave (a promise for a module that awaits). */
static int
module_run(
	struct vm_cover cover,
	struct js_module *module,
	vm_value *completion)
{
	struct vm_heap *heap;
	vm_value callee;
	size_t mark;
	size_t index;
	int status;

	/* A second call cannot repeat a module's side effects. */
	if (module->evaluated)
		return module->eval_status;
	for (index = 0; index < module->import_count; index++) {
		if (!module->imports[index].linked)
			return EAGAIN;
	}

	/* The declarations of a module linked outside the graph are made now. */
	status = js_module_instantiate(module);
	if (status != 0)
		return status;
	module->evaluated = 1;

	/* The run of its body. */
	heap = module->realm->heap;
	mark = vm_pin_enter(heap);
	callee = module->function;
	vm_pin_argument(heap, &callee);
	status = vm_function_call_covered(cover, module->realm, &callee, &vm_undefined_slot, NULL, 0, completion);
	vm_pin_leave(heap, mark);
	module->eval_status = status;

	/* Reports how the call ended; an async body ends it well and settles its promise later. */
	if (status != 0)
		return status;

	/* Succeeded: the body ran, or started. */
	return 0;
}

/* Records a function declaration of the module's body, made when the module is linked. */
static void
compile_module_function(
	struct js_compiler *compiler,
	struct js_module *module,
	uint32_t constant,
	uint32_t slot)
{
	struct js_module_function *functions;

	functions = realloc(module->functions, (module->function_count + 1U) * sizeof(*functions));
	if (functions == NULL)
		js_compile_out_of_memory(compiler);
	module->functions = functions;
	functions[module->function_count].constant = constant;
	functions[module->function_count].slot = slot;
	module->function_count++;
}

/*
 * Makes the function declarations of a module's body in its environment, once. Called after
 * js_module_set_source (the closures inherit its source) and before the module is evaluated, so a
 * module of a cycle may call them before it runs. On ENOMEM the closures already made stay in the
 * environment and a later call makes them again; the graph does not link a failed module again.
 */
int
js_module_instantiate(
	struct js_module *module)
{
	struct vm_function *function;
	struct vm_function *closure;
	struct vm_env *env;
	struct vm_code *code;
	size_t index;

	/* The link and the evaluation both call this; the declarations are made only once. */
	if (module->instantiated)
		return 0;

	/* Each declaration gets one closure, so the object seen before and after the evaluation is the same. */
	for (index = 0; index < module->function_count; index++) {
		function = vm_function_of(module->function);
		code = (struct vm_code *)vm_value_as_cell(function->code->constants[module->functions[index].constant]);
		closure = vm_closure_create(module->realm, code, vm_env_of(module->env));
		/* Out of memory: the module fails to link. */
		if (closure == NULL)
			return ENOMEM;
		function = vm_function_of(module->function);
		closure->source = function->source;
		closure->scope = function->scope;
		vm_heap_barrier_value(module->realm->heap, &closure->object.cell, closure->source);
		vm_heap_barrier_value(module->realm->heap, &closure->object.cell, closure->scope);
		env = vm_env_of(module->env);
		vm_env_slots(env)[module->functions[index].slot] = vm_value_cell(closure);
		vm_heap_barrier(module->realm->heap, &env->cell, &closure->object.cell);
	}
	module->instantiated = 1;
	return 0;
}

/* Attaches source metadata to a module's code, before it is evaluated: the closures made in it inherit it. */
void
js_module_set_source(
	struct js_module *module,
	vm_value source)
{
	struct vm_function *function;

	/* The module body's function makes every function of the module; the hoisted ones are made when the module is linked. */
	function = vm_function_of(module->function);
	function->source = source;
	vm_heap_barrier_value(module->realm->heap, &function->object.cell, source);
}

/* Evaluates a module once, preserving its live bindings for subsequent reads. */
int
js_module_evaluate(
	struct js_module *module)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = js_module_evaluate_covered(VM_COVER_NONE, module);
	return status;
}

/*
 * Evaluates a module as js_module_evaluate does, for C code that has a cover
 * (vm/gc.h).  A module that awaits at its top level only starts here:
 * js_module_start_covered gives the promise of its end.
 */
int
js_module_evaluate_covered(
	struct vm_cover cover,
	struct js_module *module)
{
	struct vm_heap *heap;
	vm_value completion;
	size_t mark;
	int status;

	/* The run of its body, whose completion nobody reads. */
	heap = module->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &completion);
	status = module_run(cover, module, &completion);
	return vm_pin_return(heap, mark, status);
}

/* Whether a module's own body awaits at its top level (its body then runs as an async function). */
int
js_module_awaits(
	const struct js_module *module)
{
	/* Recorded when the module was parsed. */
	return module->awaits;
}

/*
 * Runs the body of a module that awaits: *promise is the promise of its end,
 * which the caller has pinned and must add a reaction to.  A throw of the
 * body settles that promise; only a failure to start it is returned.  The
 * module must not have run yet.
 */
int
js_module_start_covered(
	struct vm_cover cover,
	struct js_module *module,
	vm_value *promise)
{
	int status;

	*promise = VM_VALUE_UNDEFINED;

	/* Only a module whose body awaits, and only once, has a promise to give. */
	if (!module->awaits || module->evaluated)
		return EINVAL;

	/* The body returns its promise as soon as it first awaits, or ends. */
	status = module_run(cover, module, promise);
	if (status != 0)
		return status;

	/* Succeeded: the module has started. */
	return 0;
}

/* Gives the namespace object of a linked module, the same object each time, whose properties read its exports live. */
int
js_module_namespace(
	struct js_module *module,
	vm_value *object)
{
	struct vm_env *env;
	int status;

	*object = VM_VALUE_UNDEFINED;

	/* A module that awaits has a namespace before its body has ended; its importer gives the failure of one that failed. */
	if (!module->instantiated)
		return EAGAIN;
	status = module_namespace_env(module, &env);
	if (status != 0)
		return status;
	*object = vm_env_slots(env)[0];
	return 0;
}

/* Gives the module each import entry requests, before the module is linked. */
int
js_module_set_requested(
	struct js_module *module,
	size_t index,
	struct js_module *target)
{
	if (index >= module->import_count || module->realm != target->realm || module->evaluated)
		return EINVAL;
	module->requested[index] = target;
	return 0;
}

/* Checks that each name the module exports from another module is there and not ambiguous; throws a SyntaxError if not. */
int
js_module_check_exports(
	struct js_module *module)
{
	struct js_module_reexport *entry;
	struct module_resolution found;
	struct js_module *target;
	size_t index;
	int kind;
	int status;

	for (index = 0; index < module->reexport_count; index++) {
		entry = &module->reexports[index];
		if (entry->name == NULL || entry->namespace)
			continue;
		target = module->requested[entry->request];
		if (target == NULL)
			return EINVAL;
		status = module_resolve(target, entry->imported, entry->imported_length, &found, &kind);
		if (status != 0)
			return status;
		if (kind != MODULE_RESOLVED)
			return module_throw_unresolved(module, &module->imports[entry->request], entry->imported, entry->imported_length, kind);
	}
	return 0;
}

/* Returns the stable import names that a graph loader must resolve. */
size_t
js_module_import_count(
	const struct js_module *module)
{
	return module->import_count;
}

/* Borrows one import's specifier and both names until the module is released. */
int
js_module_import_at(
	const struct js_module *module,
	size_t index,
	struct js_module_import_info *info)
{
	const struct js_module_import *entry;

	if (info == NULL)
		return EINVAL;
	if (index >= module->import_count)
		return ENOENT;
	entry = &module->imports[index];
	info->specifier = entry->specifier;
	info->specifier_length = entry->specifier_length;
	info->imported = entry->imported;
	info->imported_length = entry->imported_length;
	info->local = entry->local;
	info->local_length = entry->local_length;
	info->type = entry->type;
	info->type_length = entry->type_length;
	info->has_type = entry->has_type;
	info->unknown_key = entry->unknown_key;
	info->namespace = entry->namespace;
	return 0;
}

/* Links one local named import to the target module's retained export slot. */
int
js_module_link_import(
	struct js_module *module,
	const uint16_t *specifier,
	size_t specifier_length,
	const uint16_t *local,
	size_t local_length,
	struct js_module *target,
	const uint16_t *exported,
	size_t exported_length)
{
	struct js_module_import *import;
	struct module_resolution found;
	struct vm_import_binding *binding;
	struct vm_env *env;
	struct vm_env *module_env;
	size_t import_index;
	uint32_t slot;
	int same;
	int kind;
	int status;

	/* Both instances belong to one realm, and linking precedes evaluation. */
	if (module->realm != target->realm || module->evaluated)
		return EINVAL;
	import = NULL;
	for (import_index = 0; import_index < module->import_count; import_index++) {
		import = &module->imports[import_index];
		same = import->local_length == local_length;
		if (same)
			same = memcmp(import->local, local, local_length * sizeof(uint16_t)) == 0;
		if (same)
			break;
	}
	if (import_index == module->import_count)
		return ENOENT;
	if (import->linked)
		return EALREADY;
	if (import->specifier_length != specifier_length ||
	    memcmp(import->specifier, specifier, specifier_length * sizeof(uint16_t)) != 0)
		return EINVAL;

	/* A namespace import binds the target's namespace object. */
	if (import->namespace) {
		status = module_namespace_env(target, &env);
		if (status != 0)
			return status;
		slot = 0;
	} else {
		if (import->imported_length != exported_length ||
		    memcmp(import->imported, exported, exported_length * sizeof(uint16_t)) != 0)
			return EINVAL;

		/* The binding the name resolves to, through re-exports; a missing or ambiguous one is a SyntaxError. */
		status = module_resolve(target, exported, exported_length, &found, &kind);
		if (status != 0)
			return status;
		if (kind != MODULE_RESOLVED)
			return module_throw_unresolved(module, import, exported, exported_length, kind);
		env = vm_env_of(found.module->env);
		slot = found.slot;
		if (found.namespace) {
			status = module_namespace_env(found.module, &env);
			if (status != 0)
				return status;
			slot = 0;
		}
	}

	/* The import binding itself keeps the target environment live. */
	binding = vm_import_binding_create(module->realm->heap, env, slot);
	if (binding == NULL)
		return ENOMEM;
	module_env = vm_env_of(module->env);
	vm_env_slots(module_env)[import->slot] = vm_value_cell(binding);
	vm_heap_barrier(module->realm->heap, &module_env->cell, &binding->cell);
	import->linked = 1;
	return 0;
}

/* Resolves a name a module exports (ResolveExport): to a binding, a namespace, nothing, or an ambiguity of export *. */
static int
module_resolve(
	struct js_module *module,
	const uint16_t *name,
	size_t length,
	struct module_resolution *found,
	int *kind)
{
	struct module_resolve_set set;
	int status;

	memset(&set, 0, sizeof(set));
	status = module_resolve_in(module, name, length, &set, found, kind);
	free(set.visits);
	return status;
}

/* Resolves a name with the pairs visited so far, which a cycle of re-exports comes back to as unresolved. */
static int
module_resolve_in(
	struct js_module *module,
	const uint16_t *name,
	size_t length,
	struct module_resolve_set *set,
	struct module_resolution *found,
	int *kind)
{
	struct module_resolve_visit *visits;
	struct module_resolution star;
	struct module_resolution one;
	struct js_module_reexport *entry;
	struct js_module *target;
	size_t index;
	int one_kind;
	int status;
	int same;

	/* A pair visited before is a cycle. */
	*kind = MODULE_UNRESOLVED;
	for (index = 0; index < set->count; index++) {
		if (set->visits[index].module == module &&
		    js_text_equal(set->visits[index].name, set->visits[index].length, name, length))
			return 0;
	}
	if (set->count == set->capacity) {
		visits = realloc(set->visits, (set->capacity * 2U + 8U) * sizeof(*visits));
		if (visits == NULL)
			return ENOMEM;
		set->visits = visits;
		set->capacity = set->capacity * 2U + 8U;
	}
	set->visits[set->count].module = module;
	set->visits[set->count].name = name;
	set->visits[set->count].length = length;
	set->count++;

	/* A binding of the module's own. */
	for (index = 0; index < module->export_count; index++) {
		if (js_text_equal(module->exports[index].name, module->exports[index].length, name, length)) {
			found->module = module;
			found->slot = module->exports[index].slot;
			found->namespace = 0;
			*kind = MODULE_RESOLVED;
			return 0;
		}
	}

	/* A name exported from another module: its binding there, or its namespace. */
	for (index = 0; index < module->reexport_count; index++) {
		entry = &module->reexports[index];
		if (entry->name == NULL || !js_text_equal(entry->name, entry->length, name, length))
			continue;
		target = module->requested[entry->request];
		if (target == NULL)
			return 0;
		if (entry->namespace) {
			found->module = target;
			found->slot = 0;
			found->namespace = 1;
			*kind = MODULE_RESOLVED;
			return 0;
		}
		return module_resolve_in(target, entry->imported, entry->imported_length, set, found, kind);
	}

	/* export * never gives default. */
	if (js_text_equal(name, length, compile_default_name, COMPILE_COUNT(compile_default_name)))
		return 0;

	/* The one binding the stars give, if they agree. */
	memset(&star, 0, sizeof(star));
	for (index = 0; index < module->reexport_count; index++) {
		entry = &module->reexports[index];
		if (entry->name != NULL)
			continue;
		target = module->requested[entry->request];
		if (target == NULL)
			continue;
		status = module_resolve_in(target, name, length, set, &one, &one_kind);
		if (status != 0)
			return status;
		if (one_kind == MODULE_AMBIGUOUS) {
			*kind = MODULE_AMBIGUOUS;
			return 0;
		}
		if (one_kind != MODULE_RESOLVED)
			continue;
		if (*kind == MODULE_UNRESOLVED) {
			star = one;
			*kind = MODULE_RESOLVED;
			continue;
		}
		same = star.module == one.module && star.namespace == one.namespace && (star.namespace || star.slot == one.slot);
		if (!same) {
			*kind = MODULE_AMBIGUOUS;
			return 0;
		}
	}
	if (*kind == MODULE_RESOLVED)
		*found = star;
	return 0;
}

/* Lists the names a module exports (GetExportedNames): its own, its re-exports', and its stars' but default. */
static int
module_exported_names(
	const struct js_module *module,
	struct module_names *names)
{
	const struct js_module **modules;
	struct module_names from;
	const struct js_module_reexport *entry;
	size_t index;
	size_t inner;
	int status;

	/* A module visited before gives nothing more. */
	for (index = 0; index < names->module_count; index++) {
		if (names->modules[index] == module)
			return 0;
	}
	modules = realloc(names->modules, (names->module_count + 1U) * sizeof(*modules));
	if (modules == NULL)
		return ENOMEM;
	names->modules = modules;
	names->modules[names->module_count++] = module;

	/* The module's own names, and the names it exports from others. */
	for (index = 0; index < module->export_count; index++) {
		status = module_names_add(names, module->exports[index].name, module->exports[index].length);
		if (status != 0)
			return status;
	}
	for (index = 0; index < module->reexport_count; index++) {
		entry = &module->reexports[index];
		if (entry->name == NULL)
			continue;
		status = module_names_add(names, entry->name, entry->length);
		if (status != 0)
			return status;
	}

	/* Each star's names but default. */
	for (index = 0; index < module->reexport_count; index++) {
		entry = &module->reexports[index];
		if (entry->name != NULL || module->requested[entry->request] == NULL)
			continue;
		memset(&from, 0, sizeof(from));
		from.modules = names->modules;
		from.module_count = names->module_count;
		status = module_exported_names(module->requested[entry->request], &from);
		names->modules = from.modules;
		names->module_count = from.module_count;
		for (inner = 0; inner < from.count && status == 0; inner++) {
			if (!js_text_equal(from.names[inner], from.lengths[inner], compile_default_name, COMPILE_COUNT(compile_default_name)))
				status = module_names_add(names, from.names[inner], from.lengths[inner]);
		}
		free(from.names);
		free(from.lengths);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Adds a name to a list unless it is there already. */
static int
module_names_add(
	struct module_names *names,
	const uint16_t *name,
	size_t length)
{
	const uint16_t **list;
	size_t *lengths;
	size_t index;

	for (index = 0; index < names->count; index++) {
		if (js_text_equal(names->names[index], names->lengths[index], name, length))
			return 0;
	}
	list = realloc(names->names, (names->count + 1U) * sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	names->names = list;
	lengths = realloc(names->lengths, (names->count + 1U) * sizeof(*lengths));
	if (lengths == NULL)
		return ENOMEM;
	names->lengths = lengths;
	names->names[names->count] = name;
	names->lengths[names->count] = length;
	names->count++;
	return 0;
}

/* Orders two names of a namespace's entries by their code units. */
static int
module_name_compare(
	const void *left,
	const void *right)
{
	const struct module_resolve_visit *a;
	const struct module_resolve_visit *b;
	size_t index;

	a = left;
	b = right;
	for (index = 0; index < a->length && index < b->length; index++) {
		if (a->name[index] != b->name[index])
			return a->name[index] < b->name[index] ? -1 : 1;
	}
	if (a->length == b->length)
		return 0;
	return a->length < b->length ? -1 : 1;
}

/*
 * Gives the one-slot environment that holds a module's namespace object,
 * making both at the first use: an object with no prototype whose
 * properties are the exported names that resolve, in code unit order, and
 * whose @@toStringTag is "Module".  The environment exists before the
 * table is filled, so a namespace that exports a namespace that exports
 * this one again finds it.
 */
static int
module_namespace_env(
	struct js_module *module,
	struct vm_env **env)
{
	struct module_namespace_table *table;
	struct module_resolve_visit *sorted;
	struct module_resolution found;
	struct module_names names;
	vm_value object;
	vm_value target;
	vm_value key;
	struct vm_string *text;
	struct vm_heap *heap;
	struct vm_env *namespace_env;
	struct vm_env *target_env;
	size_t index;
	size_t count;
	int kind;
	size_t mark;
	int status;
#if VM_HEAP_NEW
	int room_reserved;
#endif

	/* Made already. */
	if (module->namespace_env != VM_VALUE_EMPTY) {
		*env = vm_env_of(module->namespace_env);
		return 0;
	}

	/* Collects the names that resolve to one binding, in code unit order. */
	memset(&names, 0, sizeof(names));
	sorted = NULL;
	count = 0;
	status = module_exported_names(module, &names);
	if (status == 0 && names.count != 0) {
		sorted = calloc(names.count, sizeof(*sorted));
		if (sorted == NULL)
			status = ENOMEM;
	}

	/* Keeps only exported names that resolve unambiguously. */
	for (index = 0; index < names.count && status == 0; index++) {
		status = module_resolve(module, names.names[index], names.lengths[index], &found, &kind);
		if (status == 0 && kind == MODULE_RESOLVED) {
			sorted[count].module = found.module;
			sorted[count].name = names.names[index];
			sorted[count].length = names.lengths[index];
			count++;
		}
	}

	/* Orders resolved export names by UTF-16 code units. */
	if (status == 0 && count > 1)
		qsort(sorted, count, sizeof(*sorted), module_name_compare);

	/* Keeps in slots what is read after a call that may collect. */
	heap = module->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &object);
	vm_pin_local(heap, &target);
#if VM_HEAP_NEW
	room_reserved = 0;
#endif
	/* Aborts before heap allocation if export collection or resolution failed. */
	if (status != 0)
		goto cleanup;

	/* Creates the environment rooted by the module so cyclic namespaces find it. */
	namespace_env = vm_env_create(heap, NULL, 1);
	if (namespace_env == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publishes the environment on the module before any recursive lookup. */
	module->namespace_env = vm_value_cell(namespace_env);

#if VM_HEAP_NEW
	/* Reserves an owned-body slot before allocating the namespace object. */
	status = vm_native_room(heap);
	if (status != 0)
		goto cleanup;

	/* Tracks the reservation so cleanup releases it on failure before the tie. */
	room_reserved = 1;
#endif

	/* Allocates the prototype-less namespace object. */
	object = vm_value_cell(vm_object_create(heap, NULL));
	if (object == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publishes the namespace object in the module's one-slot environment. */
	namespace_env = vm_env_of(module->namespace_env);
	vm_write(heap, namespace_env, &vm_env_slots(namespace_env)[0], object);

#if VM_HEAP_NEW
	/* Allocates the owned export table before tying it to the namespace object. */
	table = (struct module_namespace_table *)vm_native_new(heap, &module_namespace_class, sizeof(*table) + count * sizeof(table->entries[0]));
	if (table == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Ties the empty table to the object before any entry allocation may collect. */
	table->count = 0;
	vm_native_tie(heap, &table->native, &vm_object_of(object)->cell);
	room_reserved = 0;
#else
	/* Allocates the fixed export table cell for the namespace object. */
	table = vm_heap_alloc(heap, &module_namespace_type, sizeof(*table) + count * sizeof(table->entries[0]));
	if (table == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Attaches the empty table to the object before any entry allocation may collect. */
	table->count = 0;
	vm_write(heap, vm_object_now(vm_object_of(object)), &vm_object_now(vm_object_of(object))->internal, vm_value_cell(table));
#endif

	/* Populates each export entry with its atom key and target binding environment. */
	for (index = 0; index < count; index++) {
		status = module_resolve(module, sorted[index].name, sorted[index].length, &found, &kind);
		if (status != 0)
			goto cleanup;

		/* Resolves either the exporting module's environment or a re-exported namespace environment. */
		target_env = vm_env_of(found.module->env);
		if (found.namespace) {
			status = module_namespace_env(found.module, &target_env);
			if (status != 0)
				goto cleanup;
		}

		/* Converts the export name to its interned property key. */
		target = vm_value_cell(target_env);
		text = vm_string_from_units(heap, sorted[index].name, sorted[index].length);
		if (text == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		status = vm_key_from_string(heap, text, &key);
		if (status != 0)
			goto cleanup;

		/* Stores the entry fields and publishes the new count to the tracer. */
#if VM_HEAP_NEW
		vm_native_write(heap, &table->native, &table->entries[index].key, key);
		vm_native_write(heap, &table->native, &table->entries[index].env, target);
#else
		vm_write(heap, table, &table->entries[index].key, key);
		vm_write(heap, table, &table->entries[index].env, target);
#endif
		table->entries[index].slot = found.namespace ? 0 : found.slot;
		table->count = (uint32_t)index + 1U;
	}

	/* Creates the "Module" string for @@toStringTag. */
	text = vm_string_from_utf8(heap, "Module", 6);
	if (text == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Defines @@toStringTag before sealing the namespace object. */
	status = vm_object_define(heap, vm_object_of(object), vm_symbol_key(module->realm, VM_SYMBOL_TO_STRING_TAG), vm_value_cell(text), 0);
	if (status != 0)
		goto cleanup;

	/* Installs the namespace native operations and seals extensibility. */
	vm_object_now(vm_object_of(object))->native_operations = &module_namespace_native;
	vm_object_now(vm_object_of(object))->flags |= VM_OBJECT_NOT_EXTENSIBLE;

cleanup:
#if VM_HEAP_NEW
	if (room_reserved)
		vm_native_room_end(heap);
#endif
	free(sorted);
	free(names.names);
	free(names.lengths);
	free(names.modules);

	/* Rolls back the partial namespace environment on failure. */
	if (status != 0) {
		module->namespace_env = VM_VALUE_EMPTY;
		return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the module's namespace environment and object are ready. */
	*env = vm_env_of(module->namespace_env);
	return vm_pin_return(heap, mark, 0);
}

/* Throws the SyntaxError of an import or re-export whose name the requested module does not give (or gives ambiguously). */
static int
module_throw_unresolved(
	struct js_module *module,
	const struct js_module_import *import,
	const uint16_t *name,
	size_t length,
	int kind)
{
	struct wb_buffer specifier;
	struct wb_buffer text;
	struct wb_buffer message;
	int status;

	wb_buffer_init(&specifier);
	wb_buffer_init(&text);
	wb_buffer_init(&message);
	status = wb_units_to_utf8(import->specifier, import->specifier_length, &specifier);
	if (status == 0)
		status = wb_units_to_utf8(name, length, &text);
	if (status == 0 && kind == MODULE_AMBIGUOUS)
		status = wb_buffer_printf(&message, "The requested module '%s' contains conflicting star exports for name '%s'",
		    wb_buffer_string(&specifier), wb_buffer_string(&text));
	else if (status == 0)
		status = wb_buffer_printf(&message, "The requested module '%s' does not provide an export named '%s'",
		    wb_buffer_string(&specifier), wb_buffer_string(&text));
	if (status == 0)
		status = vm_throw_error(module->realm, VM_ERROR_SYNTAX, wb_buffer_string(&message));
	wb_buffer_release(&specifier);
	wb_buffer_release(&text);
	wb_buffer_release(&message);
	return status;
}

/* Marks a namespace table's keys and the environments its values live in. */
static void
module_namespace_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct module_namespace_table *table;
	uint32_t index;

	/* Visits each export key and binding environment slot in place. */
	table = (struct module_namespace_table *)cell;
	for (index = 0; index < table->count; index++) {
		vm_visit_value(visitor, &table->entries[index].key);
		vm_visit_value(visitor, &table->entries[index].env);
	}
}

/* Finds an export's entry of a namespace object by its key. */
static const struct module_namespace_entry *
module_namespace_find(
	struct vm_object *object,
	vm_value key)
{
	const struct module_namespace_table *table;
	uint32_t index;

#if VM_HEAP_NEW
	table = (const struct module_namespace_table *)vm_native_of(vm_value_cell(object), &module_namespace_class);
	if (table == NULL)
		return NULL;
#else
	table = (const struct module_namespace_table *)vm_value_as_cell(vm_object_now(object)->internal);
#endif

	/* Searches the namespace export table for a matching key. */
	for (index = 0; index < table->count; index++) {
		if (table->entries[index].key == key)
			return &table->entries[index];
	}

	/* Not found among the namespace exports. */
	return NULL;
}

/*
 * Shows an export's value as it is now.  A binding not initialized yet (read
 * from inside a cycle before its module has run) reads as undefined, not as a
 * ReferenceError, because a native operation cannot throw.
 */
static int
module_namespace_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	const struct module_namespace_entry *entry;
	vm_value value;

	entry = module_namespace_find(object, key);
	if (entry == NULL)
		return 0;
	value = vm_env_slots(vm_env_of(entry->env))[entry->slot];
	if (value == VM_VALUE_EMPTY)
		value = VM_VALUE_UNDEFINED;
	property->holder = object;
	property->temporary = value;
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE;
	return 1;
}

/* The exports' keys, in code unit order, come before the symbol. */
static int
module_namespace_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	const struct module_namespace_table *table;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(heap);

#if VM_HEAP_NEW
	table = (const struct module_namespace_table *)vm_native_of(vm_value_cell(object), &module_namespace_class);
	if (table == NULL)
		return 0;
#else
	table = (const struct module_namespace_table *)vm_value_as_cell(vm_object_now(object)->internal);
#endif

	/* Appends each export key in sorted code-unit order. */
	for (index = 0; index < table->count; index++) {
		status = wb_vector_push(keys, &table->entries[index].key);
		if (status != 0)
			return status;
	}

	/* Succeeded: all namespace export keys were appended. */
	return 0;
}

/* An export is redefined only to what it is: a writable, enumerable, unconfigurable data property of its current value. */
static int
module_namespace_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	const struct module_namespace_entry *entry;
	vm_value value;
	int same;

	(void)realm;
	entry = module_namespace_find(object, key);
	*handled = entry != NULL;
	*done = 0;
	if (entry == NULL)
		return 0;

	/* The fields given must agree with the property as it is now. */
	value = vm_env_slots(vm_env_of(entry->env))[entry->slot];
	if (value == VM_VALUE_EMPTY)
		value = VM_VALUE_UNDEFINED;
	same = (descriptor->has & (VM_HAS_GET | VM_HAS_SET)) == 0U;
	if (same && (descriptor->has & VM_HAS_WRITABLE) != 0U)
		same = (descriptor->attributes & VM_PROPERTY_WRITABLE) != 0U;
	if (same && (descriptor->has & VM_HAS_ENUMERABLE) != 0U)
		same = (descriptor->attributes & VM_PROPERTY_ENUMERABLE) != 0U;
	if (same && (descriptor->has & VM_HAS_CONFIGURABLE) != 0U)
		same = (descriptor->attributes & VM_PROPERTY_CONFIGURABLE) == 0U;
	if (same && (descriptor->has & VM_HAS_VALUE) != 0U)
		same = vm_same_value(descriptor->value, value);
	*done = same;
	return 0;
}

/* An export cannot be deleted. */
static int
module_namespace_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	(void)heap;
	*handled = module_namespace_find(object, key) != NULL;
	*deleted = 0;
	return 0;
}

/* A namespace is not extensible already. */
static int
module_namespace_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	(void)object;
	*allowed = 1;
	return 0;
}

/* Releases the module's GC roots and owned export names before its realm goes away. */
void
js_module_release(
	struct js_module *module)
{
	size_t index;

	if (module == NULL)
		return;
	if (module->rooted)
		vm_root_remove(module->realm->heap, module_visit, module);
	for (index = 0; index < module->reexport_count; index++) {
		free(module->reexports[index].name);
		free(module->reexports[index].imported);
	}
	free(module->reexports);
	free(module->requested);
	for (index = 0; index < module->export_count; index++)
		free(module->exports[index].name);
	free(module->exports);
	for (index = 0; index < module->import_count; index++) {
		free(module->imports[index].local);
		free(module->imports[index].imported);
		free(module->imports[index].specifier);
		free(module->imports[index].type);
	}
	free(module->imports);
	free(module->functions);
	free(module);
}

/*
 * Fails the compilation at a node with a message.
 */
void
js_compile_fail(
	struct js_compiler *compiler,
	const struct js_node *node,
	const char *message)
{
	/* The place and the message, then back to js_compile. */
	if (node != NULL) {
		compiler->error->line = node->line;
		compiler->error->column = node->column;
	}

	/* The message and the status, then back to js_compile. */
	snprintf(compiler->error->message, sizeof(compiler->error->message), "%s", message);
	compiler->status = EINVAL;
	longjmp(compiler->failure, 1);
}

/*
 * Fails the compilation at a node that uses what the compiler does not
 * support yet.
 */
void
js_compile_unsupported(
	struct js_compiler *compiler,
	const struct js_node *node,
	const char *what)
{
	char message[160];

	/* The message names the construct; the error says the script is sound. */
	snprintf(message, sizeof(message), "not supported yet: %s", what);
	compiler->error->unsupported = 1;
	js_compile_fail(compiler, node, message);
}

/*
 * Fails the compilation for want of memory.
 */
void
js_compile_out_of_memory(
	struct js_compiler *compiler)
{
	/* The status, then back to js_compile. */
	snprintf(compiler->error->message, sizeof(compiler->error->message), "out of memory");
	compiler->status = ENOMEM;
	longjmp(compiler->failure, 1);
}

/*
 * Fails the compilation at a node when it has used the C stack it may use:
 * the source nests too deeply.
 */
void
js_compile_check_stack(
	struct js_compiler *compiler,
	const struct js_node *node)
{
	int deep;

	/* Measures from where the compile started. */
	deep = js_stack_is_deep(compiler->stack_start);
	if (!deep)
		return;

	/* The mark makes it a RangeError for the script rather than a SyntaxError. */
	compiler->error->too_deep = 1;
	js_compile_fail(compiler, node, JS_TOO_DEEP_MESSAGE);
}

/*
 * Lists a row of binary and logical operators, which the parser builds
 * leaning to the left (a + b + c is (a + b) + c): the operator nodes from
 * node down its left operands, the deepest last, in the arena, with *count
 * of them.  A walk visits the last one, then the right operand of each
 * other from the end back to the first.
 *
 * Returns NULL with *count 0 for a row shorter than OPERATOR_CHAIN_MIN (or
 * when memory runs out), which the walk follows by recursion.
 */
struct js_node **
js_operator_chain(
	struct wb_arena *arena,
	struct js_node *node,
	size_t *count)
{
	struct js_node **chain;
	struct js_node *at;
	size_t length;
	size_t index;

	/* A short row needs no list (most are of one or two). */
	*count = 0;
	length = 0;
	for (at = node;
	     length < OPERATOR_CHAIN_MIN &&
	     (at->kind == JS_NODE_BINARY || at->kind == JS_NODE_LOGICAL);
	     at = at->first) {
		length++;
	}
	if (length < OPERATOR_CHAIN_MIN)
		return NULL;

	/* Counts the rest of the row. */
	for (; at->kind == JS_NODE_BINARY || at->kind == JS_NODE_LOGICAL; at = at->first)
		length++;

	/* Makes the list; without memory the walk follows the row by recursion. */
	chain = wb_arena_alloc(arena, length * sizeof(*chain));
	if (chain == NULL)
		return NULL;

	/* Lists the row, the deepest operator last. */
	at = node;
	for (index = 0; index < length; index++) {
		chain[index] = at;
		at = at->first;
	}

	/* Succeeded: the list. */
	*count = length;
	return chain;
}

/*
 * Compiles a function (or, with no parent, the program) into its code
 * unit; name is its name (NULL for the node's own).
 */
struct vm_code *
js_compile_function(
	struct js_compiler *compiler,
	struct js_function_compiler *parent,
	struct js_node *node,
	const uint16_t *name,
	size_t name_length)
{
	struct js_function_compiler *fc;
	struct js_function_info *info;
	struct vm_code *code;
	uint32_t result;
	uint32_t how;
	uint32_t flags;

	/* The function's scope information. */
	info = node->scope->function;

	/* The names of the anonymous functions in its body, before they are compiled. */
	compile_infer_names(compiler, node, info, name, name_length);

	/* The function's state, in the arena, the innermost being compiled. */
	fc = wb_arena_zalloc(compiler->arena, sizeof(*fc));
	if (fc == NULL)
		js_compile_out_of_memory(compiler);
	fc->compiler = compiler;
	fc->parent = parent;
	fc->info = info;
	fc->strict = info->strict;
	fc->scope = info->scope;
	js_emit_begin(fc);
	compiler->current = fc;

	/* The registers and the environment, the prologue, then the body. */
	compile_prepare(fc);

	/* A generator's call ends here, after its parameters; the first next goes on from here. */
	if ((node->flags & JS_FLAG_GENERATOR) != 0U) {
		result = js_temp(fc);
		how = js_temp(fc);
		js_load_value(fc, result, VM_VALUE_UNDEFINED);
		js_emit3(fc, VM_OP_SUSPEND, result, result, how);
	}

	/* The body. */
	if ((node->flags & JS_FLAG_STATIC_INIT) != 0U) {
		/* A class's static function: its static fields and blocks. */
		js_compile_fields(fc, info->class_node, 1);
	} else if ((node->flags & JS_FLAG_FIELD_INIT) != 0U) {
		/* A class's instance fields' function. */
		js_compile_fields(fc, info->class_node, 0);
	} else if (info->program) {
		js_compile_statements(fc, node->first);
	} else if ((node->flags & JS_FLAG_EXPRESSION_BODY) != 0U) {
		/* An arrow function's expression body is its return value. */
		result = js_temp(fc);
		js_compile_expression(fc, node->second, result);
		js_emit1(fc, VM_OP_RETURN, result);
	} else {
		js_compile_statements(fc, node->second);
	}

	/* Falling off the end returns undefined (the program its completion value). */
	if (info->program) {
		js_emit1(fc, VM_OP_RETURN, fc->completion_register);
	} else {
		result = js_temp(fc);
		js_load_value(fc, result, VM_VALUE_UNDEFINED);
		js_sync_this(fc);
		js_emit1(fc, VM_OP_RETURN, result);
	}

	/* The name: the one given, or the node's own; the hidden binding of a default export names it default. */
	compile_function_name(node, &name, &name_length);

	/* The finished unit; the parent is the innermost again. */
	flags = compile_flags(compiler, info);
	code = js_emit_finish(fc, name, name_length, flags);
	compiler->current = parent;

	/* Succeeded: the code unit. */
	return code;
}

/*
 * Names the anonymous functions in a function's body (js_infer_names), with
 * the function's own name: the one given, the node's own, or the stub's
 * being compiled; a class's static function walks its class's static
 * blocks.
 */
static void
compile_infer_names(
	struct js_compiler *compiler,
	struct js_node *node,
	const struct js_function_info *info,
	const uint16_t *name,
	size_t name_length)
{
	const struct vm_string *own;
	uint16_t *units;
	size_t index;

	/* The browser's own code shows no frames of its own: nothing to name. */
	if (compiler->browser)
		return;

	/* The stub being compiled keeps its function's name (an accessor's has "get " or "set " before the key its node keeps). */
	if (name == NULL && compiler->lazy_root != NULL && node == compiler->lazy_root_node && compiler->lazy_root->name != NULL &&
	    compiler->lazy_root->name->length != 0U) {
		own = compiler->lazy_root->name;
		units = wb_arena_alloc(compiler->arena, ((size_t)own->length + 1U) * sizeof(uint16_t));
		if (units == NULL)
			js_compile_out_of_memory(compiler);
		for (index = 0; index < own->length; index++)
			units[index] = vm_string_at(own, index);
		name = units;
		name_length = own->length;
	}
	compile_function_name(node, &name, &name_length);
	js_infer_names(compiler->realm->heap, compiler->arena, compiler->stack_start, node, info->class_node, name, name_length);
}

/* Gives a function's name: the one given, or the node's own; the hidden binding of a default export names it default. */
static void
compile_function_name(
	const struct js_node *node,
	const uint16_t **name,
	size_t *name_length)
{
	/* The node's own when none was given. */
	if (*name == NULL && node->text != NULL) {
		*name = node->text;
		*name_length = node->text_length;
	}

	/* The default export's hidden binding names it default. */
	if (*name != NULL && js_text_equal(*name, *name_length, compile_default_local, COMPILE_COUNT(compile_default_local))) {
		*name = compile_default_name;
		*name_length = COMPILE_COUNT(compile_default_name);
	}
}

/*
 * Compiles a function into its code unit, or, when the compile makes stubs
 * and the function can be one, into the stub that compiles it at its first
 * call.  The classes' constructors and the functions that run their fields
 * are compiled whole, as js_compile_function.
 */
struct vm_code *
js_compile_function_or_stub(
	struct js_compiler *compiler,
	struct js_function_compiler *parent,
	struct js_node *node,
	const uint16_t *name,
	size_t name_length)
{
	struct vm_code *code;
	int wanted;

	/* A function that is compiled now. */
	wanted = js_lazy_wanted(compiler, node);
	if (!wanted) {
		code = js_compile_function(compiler, parent, node, name, name_length);
		return code;
	}

	/* The stub, named as the code unit would be. */
	compile_function_name(node, &name, &name_length);
	code = js_lazy_stub(compiler, node, name, name_length);
	return code;
}

/*
 * Compiles a stub's function (its tree parsed again by itself) into the
 * stub, with the scopes around it put back from the record the stub keeps.
 * Returns 0, EINVAL with *error saying what failed, or ENOMEM; a failure
 * leaves the stub as it was.
 */
int
js_compile_stub(
	struct vm_realm *realm,
	struct js_program *program,
	struct vm_code *stub,
	struct js_syntax_error *error)
{
	size_t mark;
	int status;

	/* Compiles, and takes off the slots of the functions a failure jumped over (as compile_program does). */
	mark = vm_pin_enter(realm->heap);
	status = compile_stub_code(realm, program, stub, error);
	return vm_pin_return(realm->heap, mark, status);
}

/* Compiles a stub's function for js_compile_stub; what a failure jumps back to is here. */
static int
compile_stub_code(
	struct vm_realm *realm,
	struct js_program *program,
	struct vm_code *stub,
	struct js_syntax_error *error)
{
	struct js_compiler *compiler;
	struct js_function_info *info;
	struct js_scope *outer;
	struct js_scope_record *record;
	int jumped;
	int status;

	/* The compiler lives in the tree's arena, which holds the function's text and the scopes put back around it. */
	memset(error, 0, sizeof(*error));
	compiler = wb_arena_zalloc(&program->arena, sizeof(*compiler));
	if (compiler == NULL)
		return ENOMEM;
	compiler->realm = realm;
	compiler->arena = &program->arena;
	compiler->error = error;
	compiler->stack_start = PORTABLE_FRAME_ADDRESS();
	compiler->lazy_root = stub;
	compiler->lazy_root_node = program->root;
	wb_vector_init(&compiler->records, sizeof(struct js_scope_record *));

	/* The functions inside it are stubs as the script's were; the source is the stub's, whole. */
	if (js_lazy_mode() != JS_LAZY_MODE_OFF) {
		compiler->lazy = 1;
		compiler->lazy_all = js_lazy_mode() == JS_LAZY_MODE_ALL;
	}
	compiler->source_string = stub->source;
	compiler->source_length = stub->source->length;

	/* The constants of the code being written are the collector's to see, and compilation must not collect across setjmp. */
	status = vm_heap_add_tracer(realm->heap, compile_trace, compiler);
	if (status != 0) {
		wb_vector_release(&compiler->records);
		return status;
	}
	vm_no_gc_begin(realm->heap);

	/* A failure comes back here. */
	jumped = setjmp(compiler->failure);
	if (jumped) {
		compile_release_all(compiler);
		vm_no_gc_end(realm->heap);
		vm_heap_remove_tracer(realm->heap, compile_trace, compiler);
		wb_vector_release(&compiler->records);
		return compiler->status;
	}

	/* The scopes around the function, put back; then the scope pass over it, and its code, which the stub takes. */
	record = NULL;
	if (stub->constant_count != 0U && stub->constants[0] != VM_VALUE_EMPTY)
		record = (struct js_scope_record *)vm_value_as_cell(stub->constants[0]);
	outer = js_scope_restore(compiler, record);
	info = js_scope_analyze_stub(compiler, outer, program->root);
	js_compile_function(compiler, NULL, info->node, NULL, 0);
	vm_no_gc_end(realm->heap);
	vm_heap_remove_tracer(realm->heap, compile_trace, compiler);
	wb_vector_release(&compiler->records);

	/* Succeeded: the stub is a code unit. */
	return 0;
}

/*
 * Compiles a list of statements.
 */
void
js_compile_statements(
	struct js_function_compiler *fc,
	struct js_node *list)
{
	struct js_node *node;

	/* Each statement in order. */
	for (node = list; node != NULL; node = node->next)
		compile_statement(fc, node);
}

/*
 * Returns a register's value from the function, through the finally
 * blocks of the try statements it leaves.
 */
void
js_emit_return(
	struct js_function_compiler *fc,
	uint32_t value_register)
{
	struct js_finally *handler;

	/* Without a finally block to pass, the return itself. */
	handler = fc->finally;
	if (handler == NULL) {
		js_sync_this(fc);
		js_emit1(fc, VM_OP_RETURN, value_register);
		return;
	}

	/* The value and the completion code go to the finally block, which returns after it. */
	js_emit2(fc, VM_OP_MOV, handler->value_register, value_register);
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, JS_COMPLETION_RETURN);
	js_emit_jump(fc, VM_OP_JUMP, 0, handler->entry_label);
}

/*
 * Enters the scope of a block, a for statement's head or a switch's
 * cases: its environment when it has one (on top of the running one), its
 * let and const not usable yet, and the function declarations it makes.
 * The scope and the environment register before are kept for
 * js_scope_leave.
 */
void
js_scope_enter(
	struct js_function_compiler *fc,
	struct js_scope *scope,
	struct js_scope **saved_scope,
	uint32_t *saved_env)
{
	struct js_hoisted *entry;
	struct vm_code *code;
	uint32_t mark;
	uint32_t closure;
	uint32_t constant;

	/* What the code around it uses. */
	*saved_scope = fc->scope;
	*saved_env = fc->env_register;

	/* The block's environment, made at each entry, holds its captured bindings. */
	if (scope->has_env) {
		js_emit3(fc, VM_OP_NEW_ENV, scope->env_register, fc->env_register, scope->env_count);
		fc->env_register = scope->env_register;
	}

	/* The names resolve from the block now, and its let and const wait for their declarations. */
	fc->scope = scope;
	compile_lexicals_empty(fc, scope);

	/* Each function declared in the block: its closure sees the block, and is the block's binding (the declaration's statement copies it to the var, Annex B). */
	mark = fc->temp_top;
	for (entry = scope->functions; entry != NULL; entry = entry->next) {
		code = js_compile_function_or_stub(fc->compiler, fc, entry->node, NULL, 0);
		constant = js_constant(fc, vm_value_cell(code));
		closure = js_temp(fc);
		js_emit3(fc, VM_OP_NEW_CLOSURE, closure, constant, fc->env_register);
		js_store_binding_static(fc, entry->node, entry->node->text, entry->node->text_length, closure);
		fc->temp_top = mark;
	}
}

/* Leaves a scope js_scope_enter entered: the scope and the environment around it again. */
void
js_scope_leave(
	struct js_function_compiler *fc,
	struct js_scope *saved_scope,
	uint32_t saved_env)
{
	/* The code after the block resolves and captures as before it. */
	fc->scope = saved_scope;
	fc->env_register = saved_env;
}

/* Visits a compiled module's environment, closure and namespace environment slots. */
static void
module_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct js_module *module;

	/* Visits every moving cell slot retained by the module. */
	module = context;
	vm_visit_value(visitor, &module->env);
	vm_visit_value(visitor, &module->function);
	vm_visit_value(visitor, &module->namespace_env);
}

/* Marks the constants of every code unit being written. */
static void
compile_trace(
	struct vm_heap *heap,
	void *context)
{
	struct js_compiler *compiler;
	struct js_function_compiler *fc;
	vm_value *constant;
	size_t index;

	/* The source string the finished code units share, the inferred name shared last, the stub being compiled, the records of the scopes around the code, and the records the stubs made so far hold. */
	compiler = context;
	if (compiler->source_string != NULL)
		VM_HEAP_VISIT_FIELD(heap, compiler->source_string);
	if (compiler->inferred_string != NULL)
		VM_HEAP_VISIT_FIELD(heap, compiler->inferred_string);
	if (compiler->lazy_root != NULL) {
		vm_heap_mark(heap, &compiler->lazy_root->cell);
		/* The record the scopes were put back from: they point at it (its outer records are held by value already). */
		if (compiler->lazy_root->constant_count != 0U)
			vm_heap_mark_value(heap, compiler->lazy_root->constants[0]);
	}
	if (compiler->eval_record != NULL)
		vm_heap_mark_value(heap, vm_value_cell(compiler->eval_record));
	for (index = 0; index < compiler->records.count; index++)
		vm_heap_mark(heap, &(*(struct js_scope_record **)wb_vector_at(&compiler->records, index))->cell);

	/* Each function being compiled, from the innermost outwards. */
	for (fc = compiler->current; fc != NULL; fc = fc->parent) {
		if (fc->released)
			continue;

		/* Each of its constants. */
		for (index = 0; index < fc->constants.count; index++) {
			constant = wb_vector_at(&fc->constants, index);
			vm_heap_visit_value(heap, constant);
		}
	}
}

/* Frees what the functions being compiled hold, after a failure. */
static void
compile_release_all(
	struct js_compiler *compiler)
{
	struct js_function_compiler *fc;

	/* Each function being compiled. */
	for (fc = compiler->current; fc != NULL; fc = fc->parent)
		js_emit_release(fc);
	compiler->current = NULL;
}

/* Places every binding of a function, counts its registers, and writes its prologue. */
static void
compile_prepare(
	struct js_function_compiler *fc)
{
	struct js_function_info *info;
	struct js_scope *scope;
	struct js_binding *binding;
	struct js_node *parameter;
	uint32_t env_count;

	/* The parameters take the first registers (the program has none). */
	info = fc->info;
	fc->parameter_count = 0;
	parameter = NULL;
	if (!info->program)
		parameter = info->node->first;
	for (;
	     parameter != NULL;
	     parameter = parameter->next) {
		if (parameter->kind != JS_NODE_REST)
			fc->parameter_count++;
	}

	/* The locals start after the arguments' registers. */
	fc->local_count = fc->parameter_count;

	/* Every binding of every scope of the function gets its place, and a block with an environment a register to hold it. */
	env_count = 0;
	for (scope = info->scopes; scope != NULL; scope = scope->next_in_function) {
		for (binding = scope->bindings; binding != NULL; binding = binding->next)
			compile_place_binding(fc, scope, binding, &env_count);
		if (js_scope_passes_env(scope)) {
			scope->env_register = fc->local_count;
			fc->local_count++;
		}
	}
	if (fc->compiler->module_instance && info->program)
		fc->compiler->module_env_count = env_count;

	/* A rest parameter reads the arguments object, which needs a register when the code does not name arguments. */
	if (info->rest != NULL && info->arguments == NULL) {
		fc->arguments_register = fc->local_count;
		fc->local_count++;
	}

	/* The program's completion value (the last expression statement's), the environment's register, then the temporaries. */
	fc->completion_register = fc->local_count;
	if (info->program)
		fc->local_count++;
	fc->env_register = fc->local_count;
	fc->local_count++;
	fc->register_count = fc->local_count;
	fc->temp_top = fc->local_count;

	/* The code that sets them up. */
	compile_prologue(fc, env_count);
}

/* Gives one binding its place: a slot of the environment when captured, a register otherwise. */
static void
compile_place_binding(
	struct js_function_compiler *fc,
	struct js_scope *scope,
	struct js_binding *binding,
	uint32_t *env_count)
{
	/* The arguments object always arrives in a register of its own. */
	if (binding->kind == JS_BINDING_ARGUMENTS) {
		fc->arguments_register = fc->local_count;
		fc->local_count++;
	}

	/* A captured binding of a block or catch clause lives in its environment. */
	if (binding->captured && js_scope_has_env_kind(scope)) {
		binding->in_env = 1;
		binding->location = scope->env_count;
		scope->env_count++;
		return;
	}

	/* Any other captured binding lives in the function's environment. */
	if (binding->captured) {
		binding->in_env = 1;
		binding->location = *env_count;
		(*env_count)++;
		return;
	}

	/* A parameter keeps its argument's register; arguments its own. */
	binding->in_env = 0;
	if (binding->kind == JS_BINDING_PARAMETER) {
		binding->location = binding->parameter;
		return;
	}

	/* The arguments object keeps its own register. */
	if (binding->kind == JS_BINDING_ARGUMENTS) {
		binding->location = fc->arguments_register;
		return;
	}

	/* Any other binding gets a register. */
	binding->location = fc->local_count;
	fc->local_count++;
}

/*
 * Writes a function's prologue: its environment, the captured parameters
 * and arguments moved into it, its own name for a named function
 * expression, and its function declarations.
 */
static void
compile_prologue(
	struct js_function_compiler *fc,
	uint32_t env_count)
{
	struct js_function_info *info;
	struct js_scope *scope;
	struct js_binding *binding;
	uint32_t this_value;
	uint32_t saved_line;
	uint32_t saved_column;
	uint32_t callee;
	uint32_t opcode;

	/* The environment of the code around it, then its own on top when it has captured bindings. */
	info = fc->info;
	js_emit1(fc, VM_OP_LOAD_CLOSURE_ENV, fc->env_register);
	if (info->has_env && !(fc->compiler->module_instance && info->program))
		js_emit3(fc, VM_OP_NEW_ENV, fc->env_register, fc->env_register, env_count);

	/*
	 * The hidden bindings of this, of the home object and of new.target, which the arrow functions inside and the code of a
	 * direct eval read, of the function and the instance fields' function their super(...) calls need, and of import.meta.
	 */
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		if (binding->kind == JS_BINDING_IMPORT_META) {
			compile_import_meta(fc, binding);
			continue;
		}
		if (binding->kind == JS_BINDING_SUPER_CALLEE || binding->kind == JS_BINDING_SUPER_FIELDS) {
			compile_super_binding(fc, binding);
			continue;
		}
		if (binding->kind != JS_BINDING_THIS && binding->kind != JS_BINDING_HOME && binding->kind != JS_BINDING_NEW_TARGET)
			continue;
		opcode = VM_OP_LOAD_THIS;
		if (binding->kind == JS_BINDING_HOME)
			opcode = VM_OP_LOAD_HOME;
		if (binding->kind == JS_BINDING_NEW_TARGET)
			opcode = VM_OP_LOAD_NEW_TARGET;

		/* A derived class's constructor has no this yet: its super call stores it (compile_super_this). */
		if (opcode == VM_OP_LOAD_THIS && info->class_node != NULL && info->class_node->first != NULL &&
		    (info->node->flags & (JS_FLAG_STATIC_INIT | JS_FLAG_FIELD_INIT)) == 0U)
			continue;
		if (binding->in_env) {
			this_value = js_temp(fc);
			js_emit1(fc, opcode, this_value);
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, this_value);
			fc->temp_top--;
		} else {
			js_emit1(fc, opcode, binding->location);
		}
	}

	/* The captured parameters and arguments object move into the environment; a late parameter's slot is empty until its turn. */
	for (binding = info->scope->bindings; binding != NULL; binding = binding->next) {
		if (!binding->in_env)
			continue;
		if (binding->late) {
			compile_empty_binding(fc, binding);
			continue;
		}
		if (binding->kind == JS_BINDING_PARAMETER)
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, binding->parameter);
		if (binding->kind == JS_BINDING_ARGUMENTS)
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, fc->arguments_register);
	}

	/* Sloppy code's arguments object follows the parameters in the environment. */
	if (info->mapped_arguments)
		compile_map_arguments(fc);

	/* A named function expression's own name is the function. */
	for (scope = info->scopes; scope != NULL; scope = scope->next_in_function) {
		if (scope->kind != JS_SCOPE_CALLEE)
			continue;

		/* Its one binding, in the environment or in a register. */
		binding = scope->bindings;
		if (binding->in_env) {
			callee = js_temp(fc);
			js_emit1(fc, VM_OP_LOAD_CALLEE, callee);
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, callee);
			fc->temp_top--;
		} else {
			js_emit1(fc, VM_OP_LOAD_CALLEE, binding->location);
		}
	}

	/* The let and const of the body cannot be used before their declarations run. */
	compile_lexicals_empty(fc, info->scope);

	/* A base class's constructor defines the instance fields before its parameters take their values (a derived one after its super call). */
	if (info->field_init != NULL && info->class_node->first == NULL) {
		js_emit_at(fc, info->class_node, &saved_line, &saved_column);
		this_value = js_temp(fc);
		js_emit1(fc, VM_OP_LOAD_THIS, this_value);
		js_compile_field_init_call(fc, this_value);
		fc->temp_top--;
		fc->line = saved_line;
		fc->column = saved_column;
	}

	/* The parameters that are defaults, patterns or a rest take their arguments. */
	compile_parameters(fc);

	/* The function declarations, made before anything runs. */
	compile_hoisted(fc);
}

/*
 * Makes the arguments object follow the parameters: for each argument's
 * index, the environment slot of its parameter (the last of a repeated
 * name), as a string constant whose unit is the slot plus 1 (0 for none).
 */
static void
compile_map_arguments(
	struct js_function_compiler *fc)
{
	struct js_binding *binding;
	uint16_t *units;
	uint32_t constant;

	/* One unit for each parameter, 0 until a binding claims it. */
	units = wb_arena_zalloc(fc->compiler->arena, fc->parameter_count * sizeof(uint16_t));
	if (units == NULL)
		js_compile_out_of_memory(fc->compiler);
	for (binding = fc->info->scope->bindings; binding != NULL; binding = binding->next) {
		if (binding->kind != JS_BINDING_PARAMETER || !binding->in_env)
			continue;
		if (binding->location >= 0xffffU)
			js_compile_fail(fc->compiler, fc->info->node, "too many bindings for an arguments object");
		units[binding->parameter] = (uint16_t)(binding->location + 1U);
	}

	/* The instruction. */
	constant = js_constant_string(fc, units, fc->parameter_count);
	js_emit3(fc, VM_OP_MAP_ARGUMENTS, fc->arguments_register, fc->env_register, constant);
}

/* Checks every name a program declares, so that one that is refused leaves none of them declared. */
static void
compile_check_globals(
	struct js_function_compiler *fc)
{
	struct js_function_info *info;
	struct js_global_lexical *lexical;
	struct js_global_name *global;
	struct js_hoisted *hoisted;
	uint32_t key;
	uint32_t mode;

	/* The let and const, then the vars and functions against the realm's let and const. */
	info = fc->info;
	for (lexical = info->global_lexicals; lexical != NULL; lexical = lexical->next) {
		key = js_constant_key(fc, lexical->name, lexical->length);
		js_emit2(fc, VM_OP_DEFINE_GLOBAL_LEXICAL, key, VM_GLOBAL_CHECK_LEXICAL);
	}
	for (global = info->global_vars; global != NULL; global = global->next) {
		key = js_constant_key(fc, global->name, global->length);
		js_emit2(fc, VM_OP_DEFINE_GLOBAL_LEXICAL, key, VM_GLOBAL_CHECK_VAR);
	}

	/* The functions against the global object's properties. */
	mode = VM_GLOBAL_CHECK_FUNCTION;
	if (info->eval != 0)
		mode = VM_GLOBAL_CHECK_EVAL_FUNCTION;
	for (hoisted = info->hoisted; hoisted != NULL; hoisted = hoisted->next) {
		if ((hoisted->node->flags & JS_FLAG_BLOCK_FUNCTION) != 0U)
			continue;
		key = js_constant_key(fc, hoisted->node->text, hoisted->node->text_length);
		js_emit2(fc, VM_OP_DEFINE_GLOBAL_LEXICAL, key, mode);
	}
}

/* Makes the function declarations of a function (the program's become globals, its vars too). */
static void
compile_hoisted(
	struct js_function_compiler *fc)
{
	struct js_function_info *info;
	struct js_hoisted *hoisted;
	struct js_global_name *global;
	struct js_global_lexical *lexical;
	struct js_binding *binding;
	struct vm_code *code;
	uint32_t mark;
	uint32_t closure;
	uint32_t constant;
	uint32_t key;

	/* Sloppy eval code inside a function: its functions and vars in that function's var scope. */
	info = fc->info;
	if (info->eval == JS_EVAL_FUNCTION) {
		compile_eval_vars(fc);
		return;
	}

	/* A global that cannot be declared (a let of a name already taken) is thrown from the program's start, before any is made. */
	if (js_vars_are_global(info)) {
		fc->line = info->node->line;
		fc->column = info->node->column;
		compile_check_globals(fc);
	}

	/* Each declaration (not one its block makes): its closure, bound to its name. */
	mark = fc->temp_top;
	for (hoisted = info->hoisted; hoisted != NULL; hoisted = hoisted->next) {
		if ((hoisted->node->flags & JS_FLAG_BLOCK_FUNCTION) != 0U)
			continue;
		code = js_compile_function_or_stub(fc->compiler, fc, hoisted->node, NULL, 0);
		constant = js_constant(fc, vm_value_cell(code));
		if (fc->compiler->module != NULL && info->program) {
			binding = js_scope_find(info->scope, hoisted->node->text, hoisted->node->text_length);
			if (binding != NULL && binding->in_env
			    && (binding->kind == JS_BINDING_FUNCTION || binding->kind == JS_BINDING_VAR)) {
				compile_module_function(fc->compiler, fc->compiler->module, constant, binding->location);
				fc->temp_top = mark;
				continue;
			}
		}
		closure = js_temp(fc);
		js_emit3(fc, VM_OP_NEW_CLOSURE, closure, constant, fc->env_register);

		/* The program's function is a global; a function's is its binding. */
		if (js_vars_are_global(info)) {
			key = js_constant_key(fc, hoisted->node->text, hoisted->node->text_length);
			js_emit2(fc, VM_OP_DEFINE_GLOBAL_FUNCTION, key, closure);
		} else {
			js_store_binding(fc, hoisted->node, hoisted->node->text, hoisted->node->text_length, closure);
		}

		/* The temporaries are free again. */
		fc->temp_top = mark;
	}

	/* The program's vars (a name a function took already keeps it). */
	for (global = info->global_vars; global != NULL; global = global->next) {
		key = js_constant_key(fc, global->name, global->length);
		js_emit1(fc, VM_OP_DEFINE_GLOBAL_VAR, key);
	}

	/* The program's let and const, in the realm's record, not usable before their declarations run. */
	for (lexical = info->global_lexicals; lexical != NULL; lexical = lexical->next) {
		key = js_constant_key(fc, lexical->name, lexical->length);
		js_emit2(fc, VM_OP_DEFINE_GLOBAL_LEXICAL, key, lexical->is_const ? VM_GLOBAL_DECLARE_CONST : VM_GLOBAL_DECLARE_LET);
	}
}

/* Reports the flags of a function's code unit. */
static uint32_t
compile_flags(
	const struct js_compiler *compiler,
	const struct js_function_info *info)
{
	uint32_t flags;

	/* Strict mode code. */
	flags = 0;
	if (info->strict)
		flags |= VM_CODE_STRICT;

	/* A function that uses its arguments object (a rest parameter reads it too). */
	if (info->arguments != NULL || info->rest != NULL)
		flags |= VM_CODE_ARGUMENTS;

	/* A default or a rest makes the length shorter than the parameters. */
	if (!info->simple_parameters)
		flags |= VM_CODE_LENGTH;

	/* A class's constructor (not its static function) is one only new may run, derived when the class extends. */
	if (info->class_node != NULL && (info->node->flags & (JS_FLAG_STATIC_INIT | JS_FLAG_FIELD_INIT)) == 0U) {
		flags |= VM_CODE_CLASS | VM_CODE_CONSTRUCTOR;
		if (info->class_node->first != NULL)
			flags |= VM_CODE_DERIVED;
	}

	/* An ordinary function (not the program, not a method, an accessor, an arrow, a generator or an async function) can be called with new. */
	if (!info->program && (info->node->flags & (JS_FLAG_METHOD | JS_FLAG_ARROW | JS_FLAG_GENERATOR | JS_FLAG_ASYNC)) == 0U)
		flags |= VM_CODE_CONSTRUCTOR;

	/* A generator function, or an async function. */
	if (!info->program && (info->node->flags & JS_FLAG_GENERATOR) != 0U)
		flags |= VM_CODE_GENERATOR;
	if ((info->node->flags & JS_FLAG_ASYNC) != 0U)
		flags |= VM_CODE_ASYNC;

	/* The browser's own code, and the language's built-ins written in the language. */
	if (compiler->browser)
		flags |= VM_CODE_BROWSER;
	if (compiler->builtin)
		flags |= VM_CODE_BUILTIN;

	/* Reports the flags. */
	return flags;
}

/* Compiles one statement. */
static void
compile_statement(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t saved_line;
	uint32_t saved_column;

	/* A source that nests too deeply is refused rather than run out of stack. */
	js_compile_check_stack(fc->compiler, node);

	/* The statement's instructions carry its source position. */
	js_emit_at(fc, node, &saved_line, &saved_column);

	/* Each kind of statement. */
	switch (node->kind) {
	case JS_NODE_IMPORT:
		/* A linked module prepared its immutable import slots before evaluation. */
		if (!fc->compiler->module_instance)
			js_compile_unsupported(fc->compiler, node, "modules");
		break;
	case JS_NODE_EXPORT:
		/* An export declaration runs its declaration; the others (lists, re-exports) were made by linking. */
		if (js_export_is_declaration(node))
			compile_statement(fc, node->first);
		break;
	case JS_NODE_VARIABLES:
		compile_variables(fc, node);
		break;
	case JS_NODE_FUNCTION_DECLARATION:
		/* The binding of its block was made when the block was entered; a function that also makes a var copies itself to it here. */
		if ((node->flags & JS_FLAG_ANNEX_B_VAR) != 0U)
			compile_annex_b_var(fc, node);
		break;
	case JS_NODE_EMPTY:
	case JS_NODE_DEBUGGER:
		/* A declaration was made by the prologue; the others do nothing. */
		break;
	case JS_NODE_BLOCK:
		compile_block(fc, node);
		break;
	case JS_NODE_EXPRESSION_STATEMENT:
		compile_expression_statement(fc, node);
		break;
	case JS_NODE_IF:
		compile_if(fc, node);
		break;
	case JS_NODE_FOR:
		compile_for(fc, node);
		break;
	case JS_NODE_FOR_IN:
		compile_for_in(fc, node);
		break;
	case JS_NODE_WHILE:
		compile_while(fc, node);
		break;
	case JS_NODE_DO_WHILE:
		compile_do_while(fc, node);
		break;
	case JS_NODE_CONTINUE:
	case JS_NODE_BREAK:
		compile_jump_statement(fc, node);
		break;
	case JS_NODE_RETURN:
		compile_return(fc, node);
		break;
	case JS_NODE_THROW:
		compile_throw(fc, node);
		break;
	case JS_NODE_SWITCH:
		compile_switch(fc, node);
		break;
	case JS_NODE_LABELED:
		compile_labeled(fc, node);
		break;
	case JS_NODE_TRY:
		compile_try(fc, node);
		break;
	case JS_NODE_CLASS_DECLARATION:
		compile_class_declaration(fc, node);
		break;
	case JS_NODE_FOR_OF:
		compile_for_of(fc, node);
		break;
	case JS_NODE_WITH:
		compile_with(fc, node);
		break;
	default:
		js_compile_unsupported(fc->compiler, node, "modules");
	}

	/* The enclosing statement's later instructions carry its own position again. */
	fc->line = saved_line;
	fc->column = saved_column;
}

/*
 * Compiles sloppy-mode with: the value as an object is the binding of the
 * body's scope, which the names that pass the scope look in first (the
 * code of nested functions too, from the scope's environment).
 */
static void
compile_with(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_scope *saved_scope;
	struct js_binding *binding;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t object;

	/* The object (ToObject: undefined and null throw). */
	mark = fc->temp_top;
	object = js_temp(fc);
	js_compile_expression(fc, node->first, object);
	js_emit2(fc, VM_OP_TO_OBJECT, object, object);

	/* The body's scope, whose binding takes the object. */
	js_scope_enter(fc, node->scope, &saved_scope, &saved_env);
	binding = node->scope->with;
	if (binding->in_env) {
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, object);
	} else {
		js_emit2(fc, VM_OP_MOV, binding->location, object);
	}
	fc->temp_top = mark;

	/* The body, in it. */
	compile_statement(fc, node->fourth);
	js_scope_leave(fc, saved_scope, saved_env);
}

/* Compiles a var statement: each declarator with an initializer assigns it. */
static void
compile_variables(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_node *declarator;
	struct js_node *target;
	uint32_t mark;
	uint32_t value;
	int mode;

	/* Each declarator: a name, which a let or const binds (undefined without an initializer), and a var assigns when it has an initializer. */
	mark = fc->temp_top;
	for (declarator = node->first; declarator != NULL; declarator = declarator->next) {
		target = declarator->first;

		/* A pattern takes the parts of its initializer (a var's, a let's or a const's). */
		if (target->kind != JS_NODE_IDENTIFIER) {
			if (declarator->second == NULL)
				continue;
			value = js_temp(fc);
			js_compile_expression(fc, declarator->second, value);
			mode = JS_BIND_VAR;
			if (node->op != JS_P_VAR)
				mode = JS_BIND_INIT;
			js_bind_pattern(fc, target, value, mode);
			fc->temp_top = mark;
			continue;
		}

		/* A let or const: its declaration gives the binding its first value. */
		if (node->op != JS_P_VAR) {
			value = js_temp(fc);
			if (declarator->second != NULL) {
				js_compile_expression_named(fc, declarator->second, value, target->text, target->text_length);
			} else {
				js_load_value(fc, value, VM_VALUE_UNDEFINED);
			}

			/* The binding takes it; the temporary is free again. */
			js_init_binding(fc, target->text, target->text_length, value);
			fc->temp_top = mark;
			continue;
		}

		/* A var without an initializer does nothing here. */
		if (declarator->second == NULL)
			continue;

		/* The initializer (an anonymous function takes the name), then the assignment. */
		value = js_temp(fc);
		js_compile_expression_named(fc, declarator->second, value, target->text, target->text_length);
		js_store_binding(fc, target, target->text, target->text_length, value);
		fc->temp_top = mark;
	}
}

/* Compiles an expression statement: the value is computed and dropped. */
static void
compile_expression_statement(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t mark;
	uint32_t value;

	/* The expression into a temporary register given back after (the program keeps it as its completion value). */
	mark = fc->temp_top;
	value = js_temp(fc);
	js_compile_expression(fc, node->first, value);
	if (fc->info->program)
		js_emit2(fc, VM_OP_MOV, fc->completion_register, value);
	fc->temp_top = mark;
}

/* Compiles an if statement. */
static void
compile_if(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t mark;
	uint32_t test;
	uint32_t otherwise;
	uint32_t end;

	/* The test, which skips the consequent when false. */
	mark = fc->temp_top;
	test = js_temp(fc);
	js_compile_expression(fc, node->first, test);
	fc->temp_top = mark;
	otherwise = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, otherwise);

	/* The consequent, and without an alternate, the end. */
	compile_statement(fc, node->second);
	if (node->third == NULL) {
		js_label_place(fc, otherwise);
		return;
	}

	/* Around the alternate. */
	end = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP, 0, end);

	/* The alternate. */
	js_label_place(fc, otherwise);
	compile_statement(fc, node->third);
	js_label_place(fc, end);
}

/*
 * Pushes the target of a statement break can leave (with continue's label
 * for a loop), taking the labels written before it.
 */
static struct js_target *
compile_target_push(
	struct js_function_compiler *fc,
	int loop)
{
	struct js_target *target;

	/* The target in the arena. */
	target = wb_arena_zalloc(fc->compiler->arena, sizeof(*target));
	if (target == NULL)
		js_compile_out_of_memory(fc->compiler);
	target->outer = fc->targets;
	target->labels = fc->pending_labels;
	target->break_label = js_label_new(fc);
	target->continue_label = JS_LABEL_UNPLACED;
	if (loop)
		target->continue_label = js_label_new(fc);
	target->finally_depth = fc->finally_depth;
	target->unlabeled = 1;

	/* The labels are taken, and the target is the innermost now. */
	fc->pending_labels = NULL;
	fc->targets = target;

	/* Succeeded: the target. */
	return target;
}

/* Pops a target, placing its break label after the statement. */
static void
compile_target_pop(
	struct js_function_compiler *fc,
	struct js_target *target)
{
	/* A break lands after the statement. */
	js_label_place(fc, target->break_label);
	fc->targets = target->outer;
}

/* Compiles a for statement. */
static void
compile_for(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	struct js_scope *saved_scope;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t value;
	uint32_t head;
	int declares;

	/* A let or const in the head has its scope around the whole statement. */
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);

	/* The initialization: a declaration or an expression. */
	mark = fc->temp_top;
	target = compile_target_push(fc, 1);
	declares = 0;
	if (node->first != NULL && node->first->kind == JS_NODE_VARIABLES)
		declares = 1;
	if (declares) {
		compile_variables(fc, node->first);
	} else if (node->first != NULL) {
		value = js_temp(fc);
		js_compile_expression(fc, node->first, value);
		fc->temp_top = mark;
	}

	/* The head: the test leaves the loop when false. */
	head = js_label_new(fc);
	js_label_place(fc, head);
	js_emit0(fc, VM_OP_LOOP_HINT);
	if (node->second != NULL) {
		value = js_temp(fc);
		js_compile_expression(fc, node->second, value);
		js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, value, target->break_label);
		fc->temp_top = mark;
	}

	/* The body; continue goes to the update, which goes back to the head. */
	compile_statement(fc, node->fourth);
	js_label_place(fc, target->continue_label);

	/* Each run of the body has its own let bindings: the next run gets a copy of the environment. */
	if (node->scope != NULL && node->scope->has_env)
		compile_scope_renew(fc, node->scope, saved_env);

	/* The update. */
	if (node->third != NULL) {
		value = js_temp(fc);
		js_compile_expression(fc, node->third, value);
		fc->temp_top = mark;
	}

	/* Back to the head; break lands after, outside the head's scope. */
	js_emit_jump(fc, VM_OP_JUMP, 0, head);
	compile_target_pop(fc, target);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
}

/* Compiles the object of a for-in or for-of: where it may read a name of the head, in a scope of its own that never gives the name a value. */
static void
compile_for_object(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t target)
{
	struct js_scope *saved_scope;
	uint32_t saved_env;

	/* Any other's names are the ones around the statement. */
	if ((node->flags & JS_FLAG_HEAD_NAMED) == 0U) {
		js_compile_expression(fc, node->second, target);
		return;
	}

	/* The head's names, without a value. */
	js_scope_enter(fc, node->scope, &saved_scope, &saved_env);
	js_compile_expression(fc, node->second, target);
	js_scope_leave(fc, saved_scope, saved_env);
}

/* Compiles a for-in statement: the body runs once for each enumerable key, assigned to the left side. */
static void
compile_for_in(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	struct js_node *left;
	struct js_node *declarator;
	struct js_scope *saved_scope;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t object;
	uint32_t iterator;
	uint32_t key;
	uint32_t value;
	int lexical;

	/* The left side: a let's or const's name, a var's name (with Annex B's initializer run first), or a target. */
	mark = fc->temp_top;
	left = node->first;
	lexical = 0;
	if (left->kind == JS_NODE_VARIABLES) {
		if (left->op != JS_P_VAR)
			lexical = 1;
		declarator = left->first;
		left = declarator->first;
		if (declarator->second != NULL && !lexical && left->kind == JS_NODE_IDENTIFIER) {
			value = js_temp(fc);
			js_compile_expression(fc, declarator->second, value);
			js_store_binding(fc, left, left->text, left->text_length, value);
			fc->temp_top = mark;
		}
	}

	/* The object, and the iterator over its keys (held for the whole loop). */
	iterator = js_temp(fc);
	key = js_temp(fc);
	object = js_temp(fc);
	compile_for_object(fc, node, object);
	js_emit2(fc, VM_OP_FOR_IN_START, iterator, object);

	/* A let or const on the left has its scope around the body. */
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);

	/* The head: the next key, or out of the loop. */
	target = compile_target_push(fc, 1);
	js_label_place(fc, target->continue_label);
	js_emit0(fc, VM_OP_LOOP_HINT);
	js_emit_for_in_next(fc, key, iterator, target->break_label);

	/* Each run of the body has its own let or const binding: a new environment for it. */
	if (node->scope != NULL && node->scope->has_env)
		js_emit3(fc, VM_OP_NEW_ENV, node->scope->env_register, saved_env, node->scope->env_count);

	/* The key to the left side (the declaration of a let or const, the parts of a pattern), then the body, then the next key. */
	if (lexical) {
		js_bind_pattern(fc, left, key, JS_BIND_INIT);
	} else {
		js_store_target(fc, left, key, JS_STORE_HEAD);
	}

	/* The body, then back for the next key; break lands after, outside the left side's scope. */
	compile_statement(fc, node->fourth);
	js_emit_jump(fc, VM_OP_JUMP, 0, target->continue_label);
	compile_target_pop(fc, target);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
	fc->temp_top = mark;
}

/*
 * Compiles a for-of statement: the body runs once for each
 * value of the iteration, assigned to the left side.  A way out of the
 * loop before the iteration ends (break, a return, a jump further out, an
 * exception) closes the iteration first: the body is protected like a try
 * statement's block whose finally block closes it.
 */
static void
compile_for_of(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_finally *handler;
	struct js_target *target;
	struct js_node *left;
	struct js_scope *saved_scope;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t iterable;
	uint32_t iterator;
	uint32_t value;
	uint32_t start;
	uint32_t protected_end;
	uint32_t landing;
	uint32_t ended;
	uint32_t loud;
	int lexical;

	/* for await is an async iteration, with its own protocol. */
	if ((node->flags & JS_FLAG_AWAIT) != 0U) {
		compile_for_await(fc, node);
		return;
	}

	/* The left side: a let's or const's name, a var's name, or a target. */
	mark = fc->temp_top;
	left = node->first;
	lexical = 0;
	if (left->kind == JS_NODE_VARIABLES) {
		if (left->op != JS_P_VAR)
			lexical = 1;
		left = left->first->first;
	}

	/* The iteration of the value (held for the whole loop). */
	iterator = js_temp(fc);
	value = js_temp(fc);
	iterable = js_temp(fc);
	compile_for_object(fc, node, iterable);
	js_emit2(fc, VM_OP_ITER_START, iterator, iterable);

	/* A let or const on the left has its scope around the body. */
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);

	/* The body is protected: its ways out go through the close, with a completion code as a finally block's. */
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

	/* The head: the next value, or out of the loop when the iteration has ended. */
	ended = js_label_new(fc);
	target = compile_target_push(fc, 1);
	start = js_here(fc);
	js_label_place(fc, target->continue_label);
	js_emit0(fc, VM_OP_LOOP_HINT);
	js_emit_for_of_next(fc, value, iterator, ended);

	/* Each run of the body has its own let or const binding: a new environment for it. */
	if (node->scope != NULL && node->scope->has_env)
		js_emit3(fc, VM_OP_NEW_ENV, node->scope->env_register, saved_env, node->scope->env_count);

	/* The value to the left side, then the body, then the next value. */
	if (lexical) {
		js_bind_pattern(fc, left, value, JS_BIND_INIT);
	} else {
		js_store_target(fc, left, value, JS_STORE_HEAD);
	}

	/* The body, then back for the next value. */
	compile_statement(fc, node->fourth);
	js_emit_jump(fc, VM_OP_JUMP, 0, target->continue_label);
	protected_end = js_here(fc);

	/* The close is outside what it protects. */
	fc->finally = handler->outer;
	fc->finally_depth--;

	/* break of this loop closes the iteration and leaves. */
	compile_target_pop(fc, target);
	js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 0);
	js_emit_jump(fc, VM_OP_JUMP, 0, ended);

	/* An exception from the body arrives with its value, completing by a throw. */
	landing = js_label_new(fc);
	js_label_place(fc, landing);
	js_emit_handler(fc, start, protected_end, landing, handler->value_register);
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, JS_COMPLETION_THROW);

	/* The close: quiet for an exception (it keeps its own), then where the completion goes. */
	js_label_place(fc, handler->entry_label);
	loud = js_label_new(fc);
	compile_dispatch_case(fc, handler->kind_register, JS_COMPLETION_THROW, loud);
	js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 1);
	js_emit1(fc, VM_OP_THROW, handler->value_register);
	js_label_place(fc, loud);
	js_emit2(fc, VM_OP_ITER_CLOSE, iterator, 0);
	compile_finally_dispatch(fc, handler);

	/* The loop's end, outside the left side's scope. */
	js_label_place(fc, ended);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
	fc->temp_top = mark;
}

/*
 * Compiles for await (in an async function): the iterator's next result
 * is awaited each round (a synchronous iterator's value is awaited
 * instead), done ends the loop, and a way out of the body other than the
 * end closes the iterator, awaiting its return (quietly for an exception,
 * which keeps its own).  An exception from next or its await leaves the
 * iterator as it is.
 */
static void
compile_for_await(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_finally *handler;
	struct js_target *target;
	struct js_node *left;
	struct js_scope *saved_scope;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t iterable;
	uint32_t iterator;
	uint32_t sync;
	uint32_t stepping;
	uint32_t method;
	uint32_t result;
	uint32_t value;
	uint32_t start;
	uint32_t protected_end;
	uint32_t landing;
	uint32_t ended;
	uint32_t loud;
	uint32_t skip;
	int lexical;

	/* The left side: a let's or const's name, a var's name, or a target. */
	mark = fc->temp_top;
	left = node->first;
	lexical = 0;
	if (left->kind == JS_NODE_VARIABLES) {
		if (left->op != JS_P_VAR)
			lexical = 1;
		left = left->first->first;
	}

	/* The iterator of the value (held for the whole loop), and whether a step is under way. */
	iterator = js_temp(fc);
	sync = js_temp(fc);
	stepping = js_temp(fc);
	method = js_temp(fc);
	result = js_temp(fc);
	value = js_temp(fc);
	iterable = js_temp(fc);
	compile_for_object(fc, node, iterable);
	js_emit3(fc, VM_OP_ASYNC_ITER_START, iterator, sync, iterable);

	/* A let or const on the left has its scope around the body. */
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);

	/* The body is protected: its ways out go through the close, with a completion code as a finally block's. */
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

	/* The head: the next result, awaited, or out of the loop when it is done. */
	ended = js_label_new(fc);
	target = compile_target_push(fc, 1);
	start = js_here(fc);
	js_label_place(fc, target->continue_label);
	js_emit0(fc, VM_OP_LOOP_HINT);
	js_load_value(fc, stepping, VM_VALUE_TRUE);
	js_emit3(fc, VM_OP_GET_PROP, method, iterator, compile_ascii_key(fc, "next"));
	js_emit5(fc, VM_OP_CALL, result, method, iterator, fc->temp_top, 0);
	skip = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, sync, skip);
	compile_await_value(fc, result);
	js_label_place(fc, skip);
	js_emit1(fc, VM_OP_CHECK_OBJECT, result);
	js_emit3(fc, VM_OP_GET_PROP, method, result, compile_ascii_key(fc, "done"));
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, method, ended);
	js_emit3(fc, VM_OP_GET_PROP, value, result, compile_ascii_key(fc, "value"));

	/*
	 * The step is over once the value is read: a synchronous iterator is closed when the value it gave is awaited
	 * and rejects (AsyncFromSyncIteratorContinuation), as for an exception from the body.
	 */
	js_load_value(fc, stepping, VM_VALUE_FALSE);
	skip = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, sync, skip);
	compile_await_value(fc, value);
	js_label_place(fc, skip);

	/* Each run of the body has its own let or const binding: a new environment for it. */
	if (node->scope != NULL && node->scope->has_env)
		js_emit3(fc, VM_OP_NEW_ENV, node->scope->env_register, saved_env, node->scope->env_count);

	/* The value to the left side, then the body, then the next value. */
	if (lexical) {
		js_bind_pattern(fc, left, value, JS_BIND_INIT);
	} else {
		js_store_target(fc, left, value, JS_STORE_HEAD);
	}
	compile_statement(fc, node->fourth);
	js_emit_jump(fc, VM_OP_JUMP, 0, target->continue_label);
	protected_end = js_here(fc);

	/* The close is outside what it protects. */
	fc->finally = handler->outer;
	fc->finally_depth--;

	/* break of this loop closes the iterator and leaves. */
	compile_target_pop(fc, target);
	compile_async_close(fc, iterator, sync, 0);
	js_emit_jump(fc, VM_OP_JUMP, 0, ended);

	/* An exception from the body (or from a step) arrives with its value, completing by a throw. */
	landing = js_label_new(fc);
	js_label_place(fc, landing);
	js_emit_handler(fc, start, protected_end, landing, handler->value_register);
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, JS_COMPLETION_THROW);

	/* The close: none when a step failed, quiet for an exception, then where the completion goes. */
	js_label_place(fc, handler->entry_label);
	loud = js_label_new(fc);
	compile_dispatch_case(fc, handler->kind_register, JS_COMPLETION_THROW, loud);
	skip = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, stepping, skip);
	compile_async_close(fc, iterator, sync, 1);
	js_label_place(fc, skip);
	js_emit1(fc, VM_OP_THROW, handler->value_register);
	js_label_place(fc, loud);
	compile_async_close(fc, iterator, sync, 0);
	compile_finally_dispatch(fc, handler);

	/* The loop's end, outside the left side's scope. */
	js_label_place(fc, ended);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
	fc->temp_top = mark;
}

/* Awaits the value in a register, leaving what it settled to there (a rejection is thrown). */
static void
compile_await_value(
	struct js_function_compiler *fc,
	uint32_t value)
{
	uint32_t mark;
	uint32_t how;
	uint32_t goes_on;

	/* The suspension, then a throw for a rejection. */
	mark = fc->temp_top;
	how = js_temp(fc);
	js_emit3(fc, VM_OP_AWAIT, value, value, how);
	goes_on = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, how, goes_on);
	js_emit1(fc, VM_OP_THROW, value);
	js_label_place(fc, goes_on);
	fc->temp_top = mark;
}

/*
 * Closes a for await's iterator (AsyncIteratorClose): its return method,
 * when it has one, is called and its result awaited (a synchronous
 * iterator's is not), and must be an object.  Quietly, anything that
 * fails is dropped, since the exception leaving the loop wins.
 */
static void
compile_async_close(
	struct js_function_compiler *fc,
	uint32_t iterator,
	uint32_t sync,
	int quiet)
{
	uint32_t mark;
	uint32_t method;
	uint32_t result;
	uint32_t test;
	uint32_t caught;
	uint32_t start;
	uint32_t end;
	uint32_t skip;
	uint32_t no_await;

	/* The return method; without one there is nothing to close. */
	mark = fc->temp_top;
	method = js_temp(fc);
	result = js_temp(fc);
	test = js_temp(fc);
	caught = js_temp(fc);
	skip = js_label_new(fc);
	start = js_here(fc);
	js_emit3(fc, VM_OP_GET_PROP, method, iterator, compile_ascii_key(fc, "return"));
	js_emit2(fc, VM_OP_IS_NULLISH, test, method);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, skip);

	/* Its call, then its result awaited. */
	js_emit5(fc, VM_OP_CALL, result, method, iterator, fc->temp_top, 0);
	no_await = js_label_new(fc);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, sync, no_await);
	compile_await_value(fc, result);
	js_label_place(fc, no_await);
	if (!quiet)
		js_emit1(fc, VM_OP_CHECK_OBJECT, result);
	end = js_here(fc);

	/* Quietly, an exception on the way lands where the close ends. */
	if (quiet)
		js_emit_handler(fc, start, end, skip, caught);
	js_label_place(fc, skip);
	fc->temp_top = mark;
}

/* Adds the property key of an ASCII name as a constant; reports its number. */
static uint32_t
compile_ascii_key(
	struct js_function_compiler *fc,
	const char *name)
{
	uint16_t units[16];
	size_t length;

	/* The name in UTF-16 (the names used are short). */
	for (length = 0; name[length] != '\0' && length < sizeof(units) / sizeof(units[0]); length++)
		units[length] = (uint16_t)(unsigned char)name[length];
	return js_constant_key(fc, units, length);
}

/* Compiles a while statement. */
static void
compile_while(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	uint32_t mark;
	uint32_t test;

	/* The head: the test leaves the loop when false; continue comes back here. */
	mark = fc->temp_top;
	target = compile_target_push(fc, 1);
	js_label_place(fc, target->continue_label);
	js_emit0(fc, VM_OP_LOOP_HINT);
	test = js_temp(fc);
	js_compile_expression(fc, node->first, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, target->break_label);
	fc->temp_top = mark;

	/* The body, then back to the head. */
	compile_statement(fc, node->fourth);
	js_emit_jump(fc, VM_OP_JUMP, 0, target->continue_label);
	compile_target_pop(fc, target);
}

/* Compiles a do-while statement. */
static void
compile_do_while(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	uint32_t mark;
	uint32_t test;
	uint32_t head;

	/* The body first. */
	mark = fc->temp_top;
	target = compile_target_push(fc, 1);
	head = js_label_new(fc);
	js_label_place(fc, head);
	js_emit0(fc, VM_OP_LOOP_HINT);
	compile_statement(fc, node->fourth);

	/* The test (continue comes here) goes back to the body when true. */
	js_label_place(fc, target->continue_label);
	test = js_temp(fc);
	js_compile_expression(fc, node->first, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, head);
	fc->temp_top = mark;
	compile_target_pop(fc, target);
}

/* Compiles break and continue: a jump to the target the label (or the innermost loop or switch) names. */
static void
compile_jump_statement(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	int is_continue;
	int labeled;

	/* The target, from the innermost outwards. */
	is_continue = 0;
	if (node->kind == JS_NODE_CONTINUE)
		is_continue = 1;
	for (target = fc->targets; target != NULL; target = target->outer) {
		/* continue needs a loop. */
		if (is_continue && target->continue_label == JS_LABEL_UNPLACED)
			continue;

		/* A label names its statement; without one, the innermost loop or switch. */
		if (node->text != NULL) {
			labeled = compile_has_label(target, node->text, node->text_length);
			if (labeled)
				break;
		} else if (target->unlabeled) {
			break;
		}
	}

	/* The parser saw that the target exists. */
	if (target == NULL)
		js_compile_fail(fc->compiler, node, "internal error: no target for break or continue");

	/* The jump, through the finally blocks it leaves. */
	if (is_continue) {
		compile_jump_out(fc, target->continue_label, target->finally_depth);
	} else {
		compile_jump_out(fc, target->break_label, target->finally_depth);
	}
}

/* Jumps to a label outside the try statements whose finally blocks must run first. */
static void
compile_jump_out(
	struct js_function_compiler *fc,
	uint32_t label,
	uint32_t finally_depth)
{
	struct js_finally *handler;
	struct js_exit *exit;

	/* No finally block in between: the jump itself. */
	if (fc->finally_depth <= finally_depth) {
		js_emit_jump(fc, VM_OP_JUMP, 0, label);
		return;
	}

	/* The innermost finally block runs first, with the jump's completion code (one code for each place). */
	handler = fc->finally;
	for (exit = handler->exits; exit != NULL; exit = exit->next) {
		if (exit->label == label)
			break;
	}

	/* A place not seen before gets the next code. */
	if (exit == NULL) {
		exit = wb_arena_zalloc(fc->compiler->arena, sizeof(*exit));
		if (exit == NULL)
			js_compile_out_of_memory(fc->compiler);
		exit->code = handler->next_code;
		handler->next_code++;
		exit->label = label;
		exit->finally_depth = finally_depth;
		exit->next = handler->exits;
		handler->exits = exit;
	}

	/* The code, then the finally block. */
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, (uint32_t)exit->code);
	js_emit_jump(fc, VM_OP_JUMP, 0, handler->entry_label);
}

/* Tells whether a target has a label. */
static int
compile_has_label(
	const struct js_target *target,
	const uint16_t *name,
	size_t length)
{
	const struct js_label_name *label;
	int same;

	/* Each label written before the statement. */
	for (label = target->labels; label != NULL; label = label->next) {
		same = js_text_equal(label->name, label->length, name, length);
		if (same)
			return 1;
	}

	/* Not one of its labels. */
	return 0;
}

/* Compiles a return statement. */
static void
compile_return(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t mark;
	uint32_t value;

	/* The value (undefined without one), then the return. */
	mark = fc->temp_top;
	value = js_temp(fc);
	if (node->first != NULL) {
		js_compile_expression(fc, node->first, value);

		/* An async generator awaits the value it returns. */
		if (!fc->info->program && (fc->info->node->flags & (JS_FLAG_GENERATOR | JS_FLAG_ASYNC)) == (JS_FLAG_GENERATOR | JS_FLAG_ASYNC))
			compile_await_value(fc, value);
	} else {
		js_load_value(fc, value, VM_VALUE_UNDEFINED);
	}

	/* The return, through the finally blocks it leaves. */
	js_emit_return(fc, value);
	fc->temp_top = mark;
}

/* Compiles a throw statement. */
static void
compile_throw(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t mark;
	uint32_t value;

	/* The value, thrown. */
	mark = fc->temp_top;
	value = js_temp(fc);
	js_compile_expression(fc, node->first, value);
	js_emit1(fc, VM_OP_THROW, value);
	fc->temp_top = mark;
}

/* Compiles a switch statement: the cases' tests in order, then the bodies, which fall through. */
static void
compile_switch(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_target *target;
	struct js_node *clause;
	struct js_scope *saved_scope;
	uint32_t saved_env;
	uint32_t mark;
	uint32_t discriminant;
	uint32_t test;
	uint32_t first_label;
	uint32_t label;
	uint32_t default_label;

	/* The discriminant, then the cases' scope when they declare a let or const. */
	mark = fc->temp_top;
	discriminant = js_temp(fc);
	js_compile_expression(fc, node->first, discriminant);
	saved_scope = fc->scope;
	saved_env = fc->env_register;
	if (node->scope != NULL)
		js_scope_enter(fc, node->scope, &saved_scope, &saved_env);
	target = compile_target_push(fc, 0);

	/* A label for each clause's body, made in order (their numbers follow each other). */
	first_label = JS_LABEL_UNPLACED;
	for (clause = node->second; clause != NULL; clause = clause->next) {
		label = js_label_new(fc);
		if (first_label == JS_LABEL_UNPLACED)
			first_label = label;
	}

	/* Each test compares strictly with the discriminant and jumps to its body. */
	test = js_temp(fc);
	default_label = target->break_label;
	label = first_label;
	for (clause = node->second; clause != NULL; clause = clause->next) {
		if (clause->first == NULL) {
			default_label = label;
		} else {
			js_compile_expression(fc, clause->first, test);
			js_emit3(fc, VM_OP_STRICT_EQ, test, discriminant, test);
			js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, test, label);
		}

		/* The next clause's label. */
		label++;
	}

	/* No case matched: the default's body, or out. */
	js_emit_jump(fc, VM_OP_JUMP, 0, default_label);

	/* The bodies in order. */
	label = first_label;
	for (clause = node->second; clause != NULL; clause = clause->next) {
		js_label_place(fc, label);
		js_compile_statements(fc, clause->second);
		label++;
	}

	/* The end, where break lands, outside the cases' scope. */
	compile_target_pop(fc, target);
	if (node->scope != NULL)
		js_scope_leave(fc, saved_scope, saved_env);
	fc->temp_top = mark;
}

/* Compiles a labeled statement: a loop takes the labels; anything else is a target break can leave. */
static void
compile_labeled(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_label_name *label;
	struct js_target *target;
	struct js_node *body;

	/* The label joins those waiting for the statement. */
	label = wb_arena_zalloc(fc->compiler->arena, sizeof(*label));
	if (label == NULL)
		js_compile_out_of_memory(fc->compiler);
	label->name = node->text;
	label->length = node->text_length;
	label->next = fc->pending_labels;
	fc->pending_labels = label;

	/* A loop (or another label) takes them. */
	body = node->fourth;
	if (body->kind == JS_NODE_LABELED ||
	    body->kind == JS_NODE_FOR ||
	    body->kind == JS_NODE_FOR_IN ||
	    body->kind == JS_NODE_FOR_OF ||
	    body->kind == JS_NODE_WHILE ||
	    body->kind == JS_NODE_DO_WHILE) {
		compile_statement(fc, body);
		return;
	}

	/* Any other statement is a target only a labeled break leaves. */
	target = compile_target_push(fc, 0);
	target->unlabeled = 0;
	compile_statement(fc, body);
	compile_target_pop(fc, target);
}

/*
 * Compiles a try statement.  A catch clause is a handler of the protected
 * block; a finally block is a handler of both, and every way out of them
 * (falling through, an exception, a return, a jump) goes through it with a
 * completion code saying where to go after.
 */
static void
compile_try(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_finally *handler;
	uint32_t mark;
	uint32_t start;
	uint32_t protected_end;
	uint32_t after_catch;
	uint32_t finally_handler;

	/* With a finally block, the registers of its completion and the state of the jumps through it. */
	mark = fc->temp_top;
	handler = NULL;
	if (node->fourth != NULL) {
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

	/* The protected block. */
	start = js_here(fc);
	compile_statement(fc, node->first);

	/* The catch clause, around which the protected block's normal end jumps. */
	after_catch = js_label_new(fc);
	if (node->third != NULL)
		compile_catch(fc, node, start, after_catch);
	js_label_place(fc, after_catch);
	protected_end = js_here(fc);

	/* Without a finally block, that is all. */
	if (handler == NULL) {
		fc->temp_top = mark;
		return;
	}

	/* The finally block is outside what it protects. */
	fc->finally = handler->outer;
	fc->finally_depth--;

	/* The normal completion goes to the finally block. */
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, JS_COMPLETION_NORMAL);
	js_emit_jump(fc, VM_OP_JUMP, 0, handler->entry_label);

	/* An exception from the blocks it protects arrives with its value, completing by a throw. */
	finally_handler = js_label_new(fc);
	js_label_place(fc, finally_handler);
	js_emit_handler(fc, start, protected_end, finally_handler, handler->value_register);
	js_emit2(fc, VM_OP_LOAD_INT, handler->kind_register, JS_COMPLETION_THROW);

	/* The finally block, then where the completion goes. */
	js_label_place(fc, handler->entry_label);
	compile_statement(fc, node->fourth);
	compile_finally_dispatch(fc, handler);
	fc->temp_top = mark;
}

/* Compiles a catch clause: the handler of the protected block, which binds the exception and runs the clause. */
static void
compile_catch(
	struct js_function_compiler *fc,
	struct js_node *node,
	uint32_t start,
	uint32_t after)
{
	struct js_scope *outer;
	struct js_node *parameter;
	uint32_t saved_env;
	uint32_t end;
	uint32_t caught;
	uint32_t landing;
	uint32_t mark;

	/* The protected block's normal end skips the clause. */
	end = js_here(fc);
	js_emit_jump(fc, VM_OP_JUMP, 0, after);

	/* The handler of the protected block lands here with the exception in a register. */
	mark = fc->temp_top;
	caught = js_temp(fc);
	landing = js_label_new(fc);
	js_label_place(fc, landing);
	js_emit_handler(fc, start, end, landing, caught);

	/* The clause's scope, with its parameter bound to the exception. */
	js_scope_enter(fc, node->scope, &outer, &saved_env);
	parameter = node->second;
	if (parameter != NULL && parameter->kind != JS_NODE_IDENTIFIER)
		js_bind_pattern(fc, parameter, caught, JS_BIND_VAR);
	if (parameter != NULL && parameter->kind == JS_NODE_IDENTIFIER)
		js_store_binding(fc, parameter, parameter->text, parameter->text_length, caught);
	fc->temp_top = mark;

	/* The clause's block, then the scope around it again. */
	compile_statement(fc, node->third);
	js_scope_leave(fc, outer, saved_env);
}

/* Writes what follows a finally block: a throw, a return, or a jump by the completion code; the normal completion falls through. */
static void
compile_finally_dispatch(
	struct js_function_compiler *fc,
	struct js_finally *handler)
{
	struct js_exit *exit;
	uint32_t skip;

	/* A throw goes on with the exception. */
	skip = js_label_new(fc);
	compile_dispatch_case(fc, handler->kind_register, JS_COMPLETION_THROW, skip);
	js_emit1(fc, VM_OP_THROW, handler->value_register);
	js_label_place(fc, skip);

	/* A return goes on with the value (through the finally blocks further out). */
	skip = js_label_new(fc);
	compile_dispatch_case(fc, handler->kind_register, JS_COMPLETION_RETURN, skip);
	js_emit_return(fc, handler->value_register);
	js_label_place(fc, skip);

	/* Each jump goes on to its place. */
	for (exit = handler->exits; exit != NULL; exit = exit->next) {
		skip = js_label_new(fc);
		compile_dispatch_case(fc, handler->kind_register, exit->code, skip);
		compile_jump_out(fc, exit->label, exit->finally_depth);
		js_label_place(fc, skip);
	}
}

/* Writes the test of one completion code: the code that follows runs only for it. */
static void
compile_dispatch_case(
	struct js_function_compiler *fc,
	uint32_t kind_register,
	int code,
	uint32_t skip)
{
	uint32_t mark;
	uint32_t test;

	/* The completion code compared with the one wanted. */
	mark = fc->temp_top;
	test = js_temp(fc);
	js_emit2(fc, VM_OP_LOAD_INT, test, (uint32_t)code);
	js_emit3(fc, VM_OP_STRICT_EQ, test, kind_register, test);
	js_emit_jump(fc, VM_OP_JUMP_IF_FALSE, test, skip);
	fc->temp_top = mark;
}



/* Marks each let and const of a scope as not usable before its declaration runs (the empty value). */
static void
compile_lexicals_empty(
	struct js_function_compiler *fc,
	struct js_scope *scope)
{
	struct js_binding *binding;
	uint32_t mark;
	uint32_t empty;

	/* Each binding of the scope that is a let or const. */
	mark = fc->temp_top;
	for (binding = scope->bindings; binding != NULL; binding = binding->next) {
		if (binding->kind != JS_BINDING_LET && binding->kind != JS_BINDING_CONST)
			continue;

		/* The empty value in its slot of the scope's environment (the running one), or in its register. */
		if (binding->in_env) {
			empty = js_temp(fc);
			js_emit1(fc, VM_OP_LOAD_EMPTY, empty);
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, empty);
			fc->temp_top = mark;
		} else {
			js_emit1(fc, VM_OP_LOAD_EMPTY, binding->location);
		}
	}
}

/*
 * Gives the next run of a loop's body its own copy of the head's
 * environment (a for statement's let bindings, each run's own for the
 * closures made in it).
 */
static void
compile_scope_renew(
	struct js_function_compiler *fc,
	struct js_scope *scope,
	uint32_t outer_env)
{
	uint32_t mark;
	uint32_t copy;
	uint32_t value;
	uint32_t slot;

	/* A new environment on the one around the loop. */
	mark = fc->temp_top;
	copy = js_temp(fc);
	value = js_temp(fc);
	js_emit3(fc, VM_OP_NEW_ENV, copy, outer_env, scope->env_count);

	/* Each slot's value copied into it. */
	for (slot = 0; slot < scope->env_count; slot++) {
		js_emit4(fc, VM_OP_GET_ENV, value, scope->env_register, 0, slot);
		js_emit4(fc, VM_OP_PUT_ENV, copy, 0, slot, value);
	}

	/* The copy is the head's environment from now on. */
	js_emit2(fc, VM_OP_MOV, scope->env_register, copy);
	fc->temp_top = mark;
}

/* Compiles a block: its statements, in a scope of its own when it declares a let or const. */
static void
compile_block(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_scope *saved_scope;
	uint32_t saved_env;

	/* A block without a scope is its statements. */
	if (node->scope == NULL) {
		js_compile_statements(fc, node->first);
		return;
	}

	/* The scope around the statements. */
	js_scope_enter(fc, node->scope, &saved_scope, &saved_env);
	js_compile_statements(fc, node->first);
	js_scope_leave(fc, saved_scope, saved_env);
}

/*
 * Binds the parameters that are not plain names: a default or a pattern
 * from its argument's register, a rest from the arguments object.
 */
static void
compile_parameters(
	struct js_function_compiler *fc)
{
	struct js_function_info *info;
	struct js_binding *binding;
	struct js_node *parameter;
	uint32_t mark;
	uint32_t rest;
	uint32_t index;
	uint32_t hops;

	/* A list of plain names needs nothing. */
	info = fc->info;
	if (info->program || info->simple_parameters)
		return;

	/* Each parameter in order, the n-th argument in register n. */
	index = 0;
	mark = fc->temp_top;
	for (parameter = info->node->first; parameter != NULL; parameter = parameter->next) {
		/* A rest: the arguments from its place on. */
		if (parameter->kind == JS_NODE_REST) {
			rest = js_temp(fc);
			js_emit3(fc, VM_OP_ARGS_REST, rest, fc->arguments_register, index);
			js_bind_pattern(fc, parameter->first, rest, JS_BIND_VAR);
			fc->temp_top = mark;
			continue;
		}

		/* A default cannot read its own name or a later one; a pattern's names are bound one by one. */
		fc->pending_parameter = parameter->next;
		if (parameter->kind == JS_NODE_ASSIGNMENT_PATTERN && parameter->first->kind == JS_NODE_IDENTIFIER)
			fc->pending_parameter = parameter;

		/* A default or a pattern takes its argument; a late plain name takes its own now. */
		if (parameter->kind != JS_NODE_IDENTIFIER) {
			js_bind_pattern(fc, parameter, index, JS_BIND_VAR);
		} else {
			binding = js_scope_resolve(fc, parameter->text, parameter->text_length, &hops);
			if (binding->late && binding->in_env)
				js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, index);
		}
		index++;
	}

	/* The body reads every parameter. */
	fc->pending_parameter = NULL;
}

/* Compiles a class declaration: the class, then its name's binding takes it. */
static void
compile_class_declaration(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	uint32_t mark;
	uint32_t value;

	/* The class, named after the declaration. */
	mark = fc->temp_top;
	value = js_temp(fc);
	js_compile_class(fc, node, value, node->text, node->text_length);

	/* The declaration of its name runs. */
	js_init_binding(fc, node->text, node->text_length, value);
	fc->temp_top = mark;
}

/*
 * Declares the functions and vars of sloppy eval code inside a function
 * in that function's var scope: a name it binds already is its binding
 * (a function is stored in it), any other a property of the function's
 * eval var object (made now), undefined for a var it does not have yet.
 */
static void
compile_eval_vars(
	struct js_function_compiler *fc)
{
	struct js_function_info *info;
	struct js_hoisted *hoisted;
	struct js_global_name *global;
	struct js_binding *vars;
	struct js_binding *binding;
	struct js_scope *scope;
	struct vm_code *code;
	uint32_t mark;
	uint32_t object;
	uint32_t closure;
	uint32_t constant;
	uint32_t found;
	uint32_t skip;
	uint32_t hops;
	uint32_t key;

	/* Nothing to declare. */
	info = fc->info;
	if (info->global_vars == NULL)
		return;

	/* The var scope: the function scope out from the code whose binding holds the eval var object. */
	vars = js_scope_resolve(fc, js_eval_name, JS_EVAL_NAME_LENGTH, &hops);
	for (scope = fc->scope; scope != NULL && scope->with != vars; scope = scope->parent)
		;
	if (vars == NULL || scope == NULL)
		js_compile_fail(fc->compiler, info->node, "eval code without its function's var scope");

	/* The object. */
	mark = fc->temp_top;
	object = js_temp(fc);
	js_emit4(fc, VM_OP_EVAL_VARS, object, fc->env_register, hops, vars->location);

	/* Each function declaration (not one its block makes): its closure in the binding or on the object. */
	for (hoisted = info->hoisted; hoisted != NULL; hoisted = hoisted->next) {
		if ((hoisted->node->flags & JS_FLAG_BLOCK_FUNCTION) != 0U)
			continue;
		code = js_compile_function_or_stub(fc->compiler, fc, hoisted->node, NULL, 0);
		constant = js_constant(fc, vm_value_cell(code));
		closure = js_temp(fc);
		js_emit3(fc, VM_OP_NEW_CLOSURE, closure, constant, fc->env_register);
		binding = js_scope_find(scope, hoisted->node->text, hoisted->node->text_length);
		if (binding != NULL) {
			js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, hops, binding->location, closure);
		} else {
			key = js_constant_key(fc, hoisted->node->text, hoisted->node->text_length);
			js_emit3(fc, VM_OP_PUT_PROP, object, key, closure);
		}
		fc->temp_top = mark + 1U;
	}

	/* Each var the scope does not bind and the object does not have yet: undefined. */
	for (global = info->global_vars; global != NULL; global = global->next) {
		binding = js_scope_find(scope, global->name, global->length);
		if (binding != NULL)
			continue;
		key = js_constant_key(fc, global->name, global->length);
		found = js_temp(fc);
		skip = js_label_new(fc);
		js_emit3(fc, VM_OP_HAS_BINDING, found, object, key);
		js_emit_jump(fc, VM_OP_JUMP_IF_TRUE, found, skip);
		js_load_value(fc, found, VM_VALUE_UNDEFINED);
		js_emit3(fc, VM_OP_PUT_PROP, object, key, found);
		js_label_place(fc, skip);
		fc->temp_top = mark + 1U;
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}

/*
 * Keeps in a hidden binding of a derived class's constructor what the
 * super(...) calls of its arrow functions need of it: the constructor
 * itself, whose prototype is the parent, or its instance fields' function
 * (undefined without fields).
 */
static void
compile_super_binding(
	struct js_function_compiler *fc,
	struct js_binding *binding)
{
	struct js_function_info *info;
	uint32_t mark;
	uint32_t value;

	/* The value. */
	info = fc->info;
	mark = fc->temp_top;
	value = js_temp(fc);
	if (binding->kind == JS_BINDING_SUPER_CALLEE)
		js_emit1(fc, VM_OP_LOAD_CALLEE, value);
	else if (info->field_init != NULL)
		js_load_binding(fc, info->field_init_name, info->field_init_length, value);
	else
		js_load_value(fc, value, VM_VALUE_UNDEFINED);

	/* Where the binding is: the environment, or a register of the frame. */
	if (binding->in_env)
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, value);
	else
		js_emit2(fc, VM_OP_MOV, binding->location, value);

	/* With the constructor itself, its hidden this starts as the empty value: not bound yet. */
	if (binding->kind == JS_BINDING_SUPER_CALLEE) {
		js_emit1(fc, VM_OP_LOAD_EMPTY, value);
		js_store_binding_static(fc, info->node, js_this_name, JS_THIS_NAME_LENGTH, value);
	}
	fc->temp_top = mark;
}

/* Puts the empty value in a binding's slot of the environment: its value is not there yet. */
static void
compile_empty_binding(
	struct js_function_compiler *fc,
	const struct js_binding *binding)
{
	uint32_t mark;
	uint32_t empty;

	mark = fc->temp_top;
	empty = js_temp(fc);
	js_emit1(fc, VM_OP_LOAD_EMPTY, empty);
	js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, empty);
	fc->temp_top = mark;
}

/*
 * Makes the object import.meta is, in the program's hidden binding: an
 * object with no prototype.  A module made by js_module_create has it made
 * with the module, where the host adds its properties.
 */
static void
compile_import_meta(
	struct js_function_compiler *fc,
	struct js_binding *binding)
{
	uint32_t object;
	uint32_t prototype;

	if (fc->compiler->module_instance)
		return;
	object = js_temp(fc);
	prototype = js_temp(fc);
	js_emit1(fc, VM_OP_NEW_OBJECT, object);
	js_load_value(fc, prototype, VM_VALUE_NULL);
	js_emit2(fc, VM_OP_SET_PROTO, object, prototype);
	if (binding->in_env)
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, 0, binding->location, object);
	else
		js_emit2(fc, VM_OP_MOV, binding->location, object);
	fc->temp_top -= 2;
}

/* Borrows the object import.meta is in a module, NULL when the module never reads it. */
int
js_module_meta_object(
	struct js_module *module,
	struct vm_object **meta)
{
	vm_value value;

	*meta = NULL;
	if (!module->has_meta)
		return 0;
	value = vm_env_slots(vm_env_of(module->env))[module->meta_slot];
	*meta = vm_object_of(value);
	return 0;
}

/*
 * Copies the function of a block's function declaration, now that the
 * declaration is run, from its block's binding to the var of the same
 * name (Annex B).  In sloppy eval code in a function the var is the
 * function's: a binding of its var scope or a property of the eval var
 * object.
 */
static void
compile_annex_b_var(
	struct js_function_compiler *fc,
	struct js_node *node)
{
	struct js_binding *vars;
	struct js_binding *binding;
	struct js_scope *scope;
	uint32_t mark;
	uint32_t value;
	uint32_t object;
	uint32_t hops;
	uint32_t key;
	int is_arguments;

	/* The function the block's binding holds. */
	mark = fc->temp_top;
	value = js_temp(fc);
	js_load_binding(fc, node->text, node->text_length, value);

	/* Outside eval code the var is found by name, past the block's own binding. */
	if (fc->info->eval != JS_EVAL_FUNCTION) {
		/*
		 * Function code skips declaring a var for arguments, so only write
		 * when the function itself has an arguments binding; otherwise do
		 * not leak the store to an enclosing function or the global object.
		 */
		is_arguments = js_text_is(node->text, node->text_length, "arguments");
		if (!fc->info->program && is_arguments) {
			binding = js_scope_find(fc->info->scope, node->text, node->text_length);
			if (binding == NULL) {
				fc->temp_top = mark;
				return;
			}
		}
		js_store_binding_var(fc, node, node->text, node->text_length, value);
		fc->temp_top = mark;
		return;
	}

	/* The var scope: the function scope out from the code whose binding holds the eval var object. */
	vars = js_scope_resolve(fc, js_eval_name, JS_EVAL_NAME_LENGTH, &hops);
	for (scope = fc->scope; scope != NULL && scope->with != vars; scope = scope->parent)
		;
	if (vars == NULL || scope == NULL)
		js_compile_fail(fc->compiler, node, "eval code without its function's var scope");

	/* The binding of the var scope, or else a property of the eval var object. */
	binding = js_scope_find(scope, node->text, node->text_length);
	if (binding != NULL) {
		js_emit4(fc, VM_OP_PUT_ENV, fc->env_register, hops, binding->location, value);
	} else {
		object = js_temp(fc);
		js_emit4(fc, VM_OP_EVAL_VARS, object, fc->env_register, hops, vars->location);
		key = js_constant_key(fc, node->text, node->text_length);
		js_emit3(fc, VM_OP_PUT_PROP, object, key, value);
	}

	/* The temporaries are free again. */
	fc->temp_top = mark;
}
