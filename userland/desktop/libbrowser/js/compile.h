/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the JavaScript compiler, shared by scope.c, emit.c,
 * compile.c and compile_expr.c.
 *
 * The compiler works in two passes over a parsed program.  The scope pass
 * (scope.c) finds every function's bindings (parameters, vars, function
 * declarations, catch parameters, a named function expression's own name,
 * arguments) and marks those a nested function refers to as captured.  The
 * code pass then writes one code unit a function: a captured binding lives
 * in a slot of the function's environment, any other in a register, and a
 * name no function declares is a global.  Errors (a construct not
 * supported yet, out of memory) jump back to js_compile with longjmp, like
 * the parser's, so everything the passes make lives in the program's arena
 * or is reachable from the compiler for cleanup.
 */

#ifndef KEILAND_BROWSER_JS_COMPILE_H
#define KEILAND_BROWSER_JS_COMPILE_H

#include "js/internal.h"
#include "vm/bytecode.h"
#include "userland/desktop/portable.h"

#include <setjmp.h>

/* A label not placed yet. */
#define JS_LABEL_UNPLACED	0xffffffffU

/* The completion codes of a try statement's finally block: normal, throw, return, then the jumps out. */
#define JS_COMPLETION_NORMAL	0
#define JS_COMPLETION_THROW	1
#define JS_COMPLETION_RETURN	2
#define JS_COMPLETION_JUMPS	3

/*
 * How js_bind_pattern writes the names of a pattern: as an assignment's
 * targets, as a var's (or a parameter's or a catch clause's) names, or as
 * a let's or const's names being declared.
 */
enum js_bind_mode {
	JS_BIND_ASSIGN,
	JS_BIND_VAR,
	JS_BIND_INIT
};

/*
 * Where js_store_target's write stands: at the current position, at a
 * pattern element's place, or at a for-in or for-of head's (the places
 * V8 reports a failed write at).
 */
enum js_store_place {
	JS_STORE_HERE,
	JS_STORE_ELEMENT,
	JS_STORE_HEAD
};

/* The kinds of binding. */
enum js_binding_kind {
	JS_BINDING_PARAMETER,
	JS_BINDING_VAR,
	JS_BINDING_FUNCTION,
	JS_BINDING_CATCH,
	JS_BINDING_CALLEE,
	JS_BINDING_ARGUMENTS,
	JS_BINDING_THIS,
	JS_BINDING_LET,
	JS_BINDING_CONST,
	JS_BINDING_IMPORT,
	JS_BINDING_HOME,
	JS_BINDING_WITH,
	JS_BINDING_EVAL,
	JS_BINDING_NEW_TARGET,
	JS_BINDING_IMPORT_META,
	JS_BINDING_SUPER_CALLEE,
	JS_BINDING_SUPER_FIELDS
};

/*
 * The hidden bindings that keep a function's new.target for the arrow
 * functions inside it ("#new.target") and a module's import.meta object
 * for the functions in it ("#import.meta"), and their lengths: no
 * identifier or private name can be either.
 */
#define JS_NEW_TARGET_NAME_LENGTH	11U
extern const uint16_t js_new_target_name[JS_NEW_TARGET_NAME_LENGTH];
#define JS_IMPORT_META_NAME_LENGTH	12U
extern const uint16_t js_import_meta_name[JS_IMPORT_META_NAME_LENGTH];

/*
 * The name of the hidden binding of a sloppy function that holds the
 * object its direct eval code declares vars in (undefined until the first
 * is declared, "#eval.vars"), and its length: no identifier or private
 * name can be it.
 */
#define JS_EVAL_NAME_LENGTH	10U
extern const uint16_t js_eval_name[JS_EVAL_NAME_LENGTH];

/*
 * Where the vars and function declarations of an eval's code go (the
 * eval of a js_function_info, 0 for code that is not an eval's): the
 * global object (sloppy code whose var scope is the script's), the
 * object of the calling function's eval var binding (sloppy code inside a
 * function), or bindings of its own (strict code).
 */
#define JS_EVAL_GLOBAL		1
#define JS_EVAL_FUNCTION	2
#define JS_EVAL_OWN		3

/* The marks of a direct eval's record of the scopes around its call (after the first unit, the VM_EVAL_RECORD flags). */
#define JS_EVAL_RECORD_FUNCTION	'F'
#define JS_EVAL_RECORD_SCOPE	'S'

/* The flags after a function's mark in the record. */
#define JS_EVAL_RECORD_HAS_ENV	0x1U
#define JS_EVAL_RECORD_STRICT	0x2U
#define JS_EVAL_RECORD_PROGRAM	0x4U
#define JS_EVAL_RECORD_ARROW	0x8U

/*
 * The name of the hidden binding that keeps a with statement's object, in
 * the with's own scope ("#with.object"), and its length: no identifier or
 * private name can be it.
 */
#define JS_WITH_NAME_LENGTH	12U
extern const uint16_t js_with_name[JS_WITH_NAME_LENGTH];

/*
 * The name of the hidden binding that keeps a method's home object for
 * the arrow functions inside it ("#home.object"), and its length: no
 * identifier or private name can be it.
 */
#define JS_HOME_NAME_LENGTH	12U
extern const uint16_t js_home_name[JS_HOME_NAME_LENGTH];

/*
 * The name of the hidden binding that keeps a function's this for the
 * arrow functions inside it ("#this.value"), and its length: no
 * identifier or private name can be it.
 */
#define JS_THIS_NAME_LENGTH	11U
extern const uint16_t js_this_name[JS_THIS_NAME_LENGTH];

/*
 * The names of the hidden bindings that a derived class's constructor keeps
 * for the super(...) calls of the arrow functions inside it: its own
 * function, whose prototype is the parent ("#super.callee"), and its
 * instance fields' function, undefined without one ("#super.fields").  No
 * identifier or private name can be either.
 */
#define JS_SUPER_CALLEE_NAME_LENGTH	13U
extern const uint16_t js_super_callee_name[JS_SUPER_CALLEE_NAME_LENGTH];
#define JS_SUPER_FIELDS_NAME_LENGTH	13U
extern const uint16_t js_super_fields_name[JS_SUPER_FIELDS_NAME_LENGTH];

/* The kinds of scope. */
enum js_scope_kind {
	JS_SCOPE_FUNCTION,
	JS_SCOPE_CATCH,
	JS_SCOPE_CALLEE,
	JS_SCOPE_BLOCK
};

/*
 * One name a scope declares, and where the code pass keeps its value: a
 * register of the frame, or a slot of the function's environment when a
 * nested function refers to it (captured).
 */
struct js_binding {
	struct js_binding *next;
	const uint16_t *name;
	size_t length;
	int kind;
	int captured;
	uint32_t parameter;
	int in_env;
	uint32_t location;
	int plain_function;
	/*
	 * A binding that has no value when its function begins, and that other
	 * code may read before it has one: a parameter that a function or a
	 * direct eval in the parameters may read first, or the hidden this of
	 * a derived class's constructor before super(...).
	 */
	int late;
};

/* The record of the scopes around a stub, and a scope restored from one (lazy.h). */
struct js_scope_record;
struct js_lazy_restored;

/*
 * One scope: a function's own (its parameters, vars and the let and const
 * of its body), a catch clause's (its parameter), a named function
 * expression's (its name), or a block's (the let and const of a block, a
 * for statement's head or a switch's cases).  A scope belongs to the
 * function whose code runs in it; the chain of parents reaches the
 * program's scope.  Scopes live in the program's arena.
 *
 * A block or catch clause scope whose bindings a nested function captures has an
 * environment of its own (has_env), made each time the block is entered
 * (so each run of a loop's body has its own), with env_count slots, kept
 * in the register env_register; functions lists the function
 * declarations made when the block is entered.
 *
 * A with statement's body has a block scope of its own whose one binding
 * (with) holds the statement's object: a name that passes the scope on its
 * way out to its binding is looked for in the object first.
 */
struct js_scope {
	struct js_scope *parent;
	struct js_scope *next_in_function;
	struct js_function_info *function;
	struct js_binding *bindings;
	/* How many bindings there are, and the hash index of them a scope of many has (NULL until then; mask + 1 slots). */
	uint32_t binding_count;
	uint32_t index_mask;
	struct js_binding **index;
	struct js_hoisted *functions;
	struct js_hoisted *functions_last;
	int kind;
	int has_env;
	uint32_t env_count;
	uint32_t env_register;
	/* A with's body: its object's binding; a sloppy function that runs direct eval code: its eval var object's binding (JS_BINDING_EVAL). */
	struct js_binding *with;
	/* A scope restored around a stub's code (lazy.c): it declares nothing itself, and its names are looked up in the record. NULL for any other scope. */
	struct js_lazy_restored *restored;
	/* The record made of this scope for the stubs made inside it, made once when the first stub needs it. */
	struct js_scope_record *record_cache;
};

/*
 * A function declaration hoisted to the top of its function (or of the
 * program), in source order.
 */
struct js_hoisted {
	struct js_hoisted *next;
	struct js_node *node;
};

/*
 * A var of the program, which is a property of the global object rather
 * than a binding of a scope.
 */
struct js_global_name {
	struct js_global_name *next;
	const uint16_t *name;
	size_t length;
};

/*
 * A let or const at the top level of the program: a binding of the
 * realm's record the scripts share rather than of a scope.
 */
struct js_global_lexical {
	struct js_global_lexical *next;
	const uint16_t *name;
	size_t length;
	int is_const;
};

/*
 * The names of a list of global names, so that one is found without walking
 * the list: a hash table that is probed from the name's hash to a free slot
 * (one whose name is NULL), at most half full (slots NULL while it has no
 * name; mask + 1 slots).  It lives in the arena with the list.
 */
struct js_name_slot {
	const uint16_t *name;
	size_t length;
};

/* The table and how many names it holds. */
struct js_name_set {
	struct js_name_slot *slots;
	uint32_t count;
	uint32_t mask;
};

/*
 * What the scope pass learned of one function (or of the program): its
 * scopes, the declarations to hoist, and whether it needs an environment.
 */
struct js_function_info {
	/* eval: the code of an eval; outer: a function around a direct eval, made from its record (its bindings are in environments already). */
	int eval;
	int outer;
	struct js_node *node;
	struct js_function_info *parent;
	struct js_scope *scope;
	struct js_scope *scopes;
	struct js_binding *arguments;
	struct js_hoisted *hoisted;
	struct js_hoisted *hoisted_last;
	struct js_global_name *global_vars;
	struct js_global_name *global_vars_last;
	struct js_global_lexical *global_lexicals;
	/* The names of the two lists. */
	struct js_name_set var_names;
	struct js_name_set lexical_names;
	struct js_node *rest;
	struct js_node *class_node;
	/* A class's constructor: the function that defines the instance fields (NULL without any). */
	struct js_node *field_init;
	/* The hidden binding of the class's scope that keeps that function ("#fields." and a number of its own: no identifier or private name can be it). */
	const uint16_t *field_init_name;
	size_t field_init_length;
	int simple_parameters;
	uint32_t length;
	int program;
	int strict;
	int has_env;
	/* The function, or a function inside it, calls eval directly: no function of the chain around it can be a stub. */
	int contains_eval;
	/* Its arguments object follows its parameters (sloppy code with plain parameters that uses it): they live in its environment. */
	int mapped_arguments;
};

/*
 * A statement that break (and for a loop, continue) can leave, with the
 * labels written before it.  Targets live in the arena and chain
 * outwards.
 */
struct js_target {
	struct js_target *outer;
	struct js_label_name *labels;
	uint32_t break_label;
	uint32_t continue_label;
	uint32_t finally_depth;
	int unlabeled;
};

/*
 * One label written before a statement.
 */
struct js_label_name {
	struct js_label_name *next;
	const uint16_t *name;
	size_t length;
};

/*
 * A jump out of a try statement's blocks that must run its finally block
 * first: the completion code that stands for it and where it goes after.
 */
struct js_exit {
	struct js_exit *next;
	int code;
	uint32_t label;
	uint32_t finally_depth;
};

/*
 * A try statement with a finally block whose blocks are being compiled:
 * the finally block's label, the registers of the completion code and its
 * value (the exception or the return value), and the jumps out that pass
 * through it.
 */
struct js_finally {
	struct js_finally *outer;
	uint32_t entry_label;
	uint32_t kind_register;
	uint32_t value_register;
	struct js_exit *exits;
	int next_code;
};

/*
 * A jump or a handler to fix up when the code is finished: the word to
 * write, the instruction it belongs to and the label it goes to.
 */
struct js_patch {
	uint32_t word;
	uint32_t instruction;
	uint32_t label;
};

/*
 * The code pass's state for one function: the code unit being written
 * (words, constants, handlers, labels), the registers, where names are
 * looked up, and the statements break, continue and return must leave.
 * line and column are the source position of the expression or statement
 * being compiled, which the next instruction is recorded at (positions);
 * chain_label is where an optional chain being compiled goes when a
 * value before ?. is undefined or null (JS_LABEL_UNPLACED outside one).
 *
 * It lives in the arena; its vectors are malloc'd and freed when the
 * function is finished, or by js_compile after a failure (the chain of
 * functions being compiled is kept by parent).
 */
struct js_function_compiler {
	struct js_compiler *compiler;
	struct js_function_compiler *parent;
	struct js_function_info *info;
	struct wb_vector words;
	struct wb_vector constants;
	struct wb_vector handlers;
	struct wb_vector labels;
	struct wb_vector patches;
	struct wb_vector positions;
	uint32_t line;
	uint32_t column;
	uint32_t chain_label;
	uint32_t *constant_index;
	uint32_t constant_capacity;
	struct js_scope *scope;
	uint32_t register_count;
	uint32_t local_count;
	uint32_t temp_top;
	uint32_t env_register;
	uint32_t completion_register;
	uint32_t parameter_count;
	uint32_t arguments_register;
	struct js_target *targets;
	struct js_label_name *pending_labels;
	struct js_finally *finally;
	uint32_t finally_depth;
	/* Whether the code being written is strict: the function's own strictness, or a class's inside a sloppy function. */
	int strict;
	int released;
	/* The first parameter whose names have no value yet while the prologue binds the parameters, or NULL. */
	const struct js_node *pending_parameter;
};

/*
 * One compilation: the realm the code is for, the arena of the parse, the
 * error to fill, the jump back on failure, and the functions being
 * compiled (for the collector's tracer and for cleanup).
 */
struct js_compiler {
	struct vm_realm *realm;
	struct wb_arena *arena;
	struct js_syntax_error *error;
	jmp_buf failure;
	int status;
	/* Where the C stack was when the compile started (js_stack_is_deep). */
	const void *stack_start;
	struct js_function_compiler *current;
	int module_instance;
	/* The module being compiled, or NULL. */
	struct js_module *module;
	uint32_t module_env_count;
	int scoped;
	/* Compiling the browser's own code, and of it the language's built-ins written in the language. */
	int browser;
	int builtin;
	int has_with;
	/* The names met that no scope declares, kept while the scope pass runs over one function for its outline (js_outline_body); NULL otherwise. */
	struct js_name_set *free_names;
	/* How many functions and direct evals the scope pass has met. */
	uint32_t functions_seen;
	uint32_t evals_seen;
	/* Compiling so that a function that can be becomes a stub (a code unit its first call compiles): lazy, and with lazy_all each one that can, even where it is likely called at once. */
	int lazy;
	int lazy_all;
	/* The stub being compiled in, and its function's node (NULL when compiling a whole program). */
	struct vm_code *lazy_root;
	const struct js_node *lazy_root_node;
	/* How many instance field initializers are being compiled around the code: no function inside one is a stub. */
	uint32_t field_depth;
	/* The records made of the scopes around the stubs (struct js_scope_record pointers), which the collector's tracer keeps. */
	struct wb_vector records;
	/* Compiling the code of an eval (direct when record is the record of its call's scopes). */
	int eval_code;
	const struct vm_string *eval_record;
	/* The parsed source, and the string of it that the functions' code units share (made for the first one). */
	const uint16_t *source;
	size_t source_length;
	struct vm_string *source_string;
	/* The last inferred name made a string (its node's block, and the string, which the collector's tracer keeps): the functions given that name share it. */
	const uint16_t *inferred_block;
	struct vm_string *inferred_string;
};

/* Failing (compile.c). */
PORTABLE_NORETURN void js_compile_fail(struct js_compiler *compiler, const struct js_node *node, const char *message);
PORTABLE_NORETURN void js_compile_unsupported(struct js_compiler *compiler, const struct js_node *node, const char *what);
PORTABLE_NORETURN void js_compile_out_of_memory(struct js_compiler *compiler);
void js_compile_check_stack(struct js_compiler *compiler, const struct js_node *node);

/* A long row of binary operators as a list (compile.c), so that a walk needs no recursion for it. */
struct js_node **js_operator_chain(struct wb_arena *arena, struct js_node *node, size_t *count);

/* Naming anonymous functions (infer.c): the names a call stack shows for them, kept in their nodes. */
void js_infer_names(struct vm_heap *heap, struct wb_arena *arena, const void *stack_start, struct js_node *node, const struct js_node *class_node, const uint16_t *name, size_t name_length);
const uint16_t *js_function_inferred_name(const struct js_node *node, size_t *length);

/* A BigInt literal's decimal numeral, its property key (compile_expr.c); NULL with ENOMEM or VM_TERMINATED. */
const uint16_t *js_bigint_numeral(struct vm_heap *heap, struct wb_arena *arena, const struct js_node *node, size_t *length, int *error);

/* The scope pass (scope.c). */
struct js_function_info *js_scope_analyze(struct js_compiler *compiler, struct js_node *program);
int js_scope_has_env_kind(const struct js_scope *scope);
int js_scope_passes_env(const struct js_scope *scope);
struct js_binding *js_scope_resolve(const struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t *hops);
int js_scope_parameter_pending(const struct js_function_compiler *fc, const struct js_binding *binding, const uint16_t *name, size_t length);
struct js_binding *js_scope_resolve_var(const struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t *hops);
struct js_binding *js_scope_with(const struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t index, uint32_t *hops);
int js_is_direct_eval(const struct js_node *node);
/* Tells whether a binding is a late parameter of a function around the running one, whose value may not be there yet. */
int js_scope_binding_late(const struct js_function_compiler *fc, const struct js_binding *binding, const uint16_t *name, size_t length);
uint32_t js_eval_record(struct js_function_compiler *fc, const struct js_node *call);
int js_vars_are_global(const struct js_function_info *info);
struct js_binding *js_scope_find(const struct js_scope *scope, const uint16_t *name, size_t length);
struct js_scope *js_scope_restore(struct js_compiler *compiler, const struct js_scope_record *record);
struct js_function_info *js_scope_analyze_stub(struct js_compiler *compiler, struct js_scope *outer, struct js_node *root);
struct js_scope_record *js_scope_record_of(struct js_compiler *compiler, struct js_scope *scope);

/* Writing code (emit.c). */
void js_emit_begin(struct js_function_compiler *fc);
void js_emit_at(struct js_function_compiler *fc, const struct js_node *node, uint32_t *saved_line, uint32_t *saved_column);
void js_emit_release(struct js_function_compiler *fc);
uint32_t js_emit(struct js_function_compiler *fc, uint32_t opcode, uint32_t operand_count, const uint32_t *operands);
uint32_t js_emit0(struct js_function_compiler *fc, uint32_t opcode);
uint32_t js_emit1(struct js_function_compiler *fc, uint32_t opcode, uint32_t first);
uint32_t js_emit2(struct js_function_compiler *fc, uint32_t opcode, uint32_t first, uint32_t second);
uint32_t js_emit3(struct js_function_compiler *fc, uint32_t opcode, uint32_t first, uint32_t second, uint32_t third);
uint32_t js_emit4(struct js_function_compiler *fc, uint32_t opcode, uint32_t first, uint32_t second, uint32_t third, uint32_t fourth);
uint32_t js_emit5(struct js_function_compiler *fc, uint32_t opcode, uint32_t first, uint32_t second, uint32_t third, uint32_t fourth, uint32_t fifth);
uint32_t js_label_new(struct js_function_compiler *fc);
void js_label_place(struct js_function_compiler *fc, uint32_t label);
uint32_t js_here(const struct js_function_compiler *fc);
void js_emit_jump(struct js_function_compiler *fc, uint32_t opcode, uint32_t test_register, uint32_t label);
void js_emit_for_in_next(struct js_function_compiler *fc, uint32_t key_register, uint32_t iterator_register, uint32_t label);
void js_emit_for_of_next(struct js_function_compiler *fc, uint32_t value_register, uint32_t iterator_register, uint32_t label);
void js_emit_handler(struct js_function_compiler *fc, uint32_t start, uint32_t end, uint32_t label, uint32_t exception_register);
uint32_t js_constant(struct js_function_compiler *fc, vm_value value);
uint32_t js_constant_append(struct js_function_compiler *fc, vm_value value);
uint32_t js_constant_string(struct js_function_compiler *fc, const uint16_t *text, size_t length);
uint32_t js_constant_append_string(struct js_function_compiler *fc, const uint16_t *text, size_t length);
uint32_t js_constant_key(struct js_function_compiler *fc, const uint16_t *text, size_t length);
uint32_t js_constant_number(struct js_function_compiler *fc, double number);
void js_load_number(struct js_function_compiler *fc, uint32_t target, double number);
void js_load_value(struct js_function_compiler *fc, uint32_t target, vm_value value);
uint32_t js_temp(struct js_function_compiler *fc);
struct vm_code *js_emit_finish(struct js_function_compiler *fc, const uint16_t *name, size_t name_length, uint32_t flags);
struct vm_string *js_emit_source(struct js_compiler *compiler);
struct vm_string *js_emit_name(struct js_compiler *compiler, const uint16_t *name, size_t name_length);
struct vm_string *js_emit_inferred_name(struct js_compiler *compiler, const struct js_node *node, size_t name_length);

/* Functions and statements (compile.c). */
struct vm_code *js_compile_function(struct js_compiler *compiler, struct js_function_compiler *parent, struct js_node *node, const uint16_t *name, size_t name_length);
struct vm_code *js_compile_function_or_stub(struct js_compiler *compiler, struct js_function_compiler *parent, struct js_node *node, const uint16_t *name, size_t name_length);
int js_compile_stub(struct vm_realm *realm, struct js_program *program, struct vm_code *stub, struct js_syntax_error *error);
void js_compile_statements(struct js_function_compiler *fc, struct js_node *list);
void js_emit_return(struct js_function_compiler *fc, uint32_t value_register);

/* Expressions (compile_expr.c). */
void js_compile_expression(struct js_function_compiler *fc, struct js_node *node, uint32_t target);
void js_compile_expression_named(struct js_function_compiler *fc, struct js_node *node, uint32_t target, const uint16_t *name, size_t length);
void js_load_binding(struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t target);
void js_store_binding(struct js_function_compiler *fc, const struct js_node *node, const uint16_t *name, size_t length, uint32_t source);
void js_store_binding_static(struct js_function_compiler *fc, const struct js_node *node, const uint16_t *name, size_t length, uint32_t source);
void js_store_binding_var(struct js_function_compiler *fc, const struct js_node *node, const uint16_t *name, size_t length, uint32_t source);
void js_init_binding(struct js_function_compiler *fc, const uint16_t *name, size_t length, uint32_t source);
void js_bind_pattern(struct js_function_compiler *fc, struct js_node *target, uint32_t value, int mode);
void js_compile_class(struct js_function_compiler *fc, struct js_node *node, uint32_t target, const uint16_t *name, size_t length);
void js_compile_fields(struct js_function_compiler *fc, struct js_node *class_node, int statics);
void js_compile_field_init_call(struct js_function_compiler *fc, uint32_t object);
/* Puts the this of a constructor whose arrow functions call super(...) in its frame, before an instruction that reads it there. */
void js_sync_this(struct js_function_compiler *fc);
void js_scope_enter(struct js_function_compiler *fc, struct js_scope *scope, struct js_scope **saved_scope, uint32_t *saved_env);
void js_scope_leave(struct js_function_compiler *fc, struct js_scope *saved_scope, uint32_t saved_env);
const uint16_t *js_private_name(struct js_compiler *compiler, struct js_node *node, size_t *length);
void js_emit_throw_error(struct js_function_compiler *fc, int kind, const char *text);
void js_store_target(struct js_function_compiler *fc, struct js_node *target, uint32_t source, enum js_store_place where);

#endif
