/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * JavaScript (plan/ws074/design.md §12): the lexer and the parser that
 * turn a script's source into a syntax tree, which the compiler
 * (ws074-p025) turns into the shared bytecode.
 *
 * The parser is hand-written recursive descent over ES2024's grammar for
 * scripts and modules.  The tree lives in an arena that is thrown away
 * after compiling; its strings are the source's characters (cooked for
 * string literals and identifiers with escapes), copied into the arena.
 */

#ifndef KEILAND_BROWSER_JS_H
#define KEILAND_BROWSER_JS_H

#include "base/base.h"
#include "vm/vm.h"

/* How a source is parsed. */
#define JS_PARSE_STRICT		0x1U
#define JS_PARSE_MODULE		0x2U
#define JS_PARSE_SCOPED		0x4U
#define JS_PARSE_NEW_TARGET	0x8U	/* eval code whose top level may use new.target */
#define JS_PARSE_NO_SOURCE	0x10U	/* the browser's own code: its functions keep no source text (toString says native code) */
#define JS_PARSE_NO_ARGUMENTS	0x20U	/* eval code whose top level may not use arguments (its call is in a class's field initializer or static block) */
#define JS_PARSE_BUILTIN	0x40U	/* with JS_PARSE_NO_SOURCE, the language's built-ins written in it: the built-in natives it calls show their frames */
#define JS_PARSE_SUPER		0x80U	/* eval code whose top level may use super's properties (its call is in a method) */
#define JS_PARSE_SUPER_CALL	0x100U	/* eval code whose top level may call super() (its call is where a derived class's constructor may) */
#define JS_PARSE_OUTLINE	0x200U	/* a script for js_compile: the body of a function that becomes a stub is given back once it is parsed (JS_NODE_OUTLINE) */

/*
 * The kinds of syntax-tree node.  The comment of each names what its
 * fields hold (first, second, third, fourth are children; a list is a
 * first child and its next siblings).
 */
enum js_node_kind {
	/* The program: first is the list of statements (flags: strict, module). */
	JS_NODE_PROGRAM,

	/* Statements. */
	JS_NODE_VARIABLES,		/* op: var, let or const; first: the declarators */
	JS_NODE_DECLARATOR,		/* first: the target; second: the initializer or NULL */
	JS_NODE_FUNCTION_DECLARATION,	/* as JS_NODE_FUNCTION */
	JS_NODE_CLASS_DECLARATION,	/* as JS_NODE_CLASS */
	JS_NODE_BLOCK,			/* first: the statements */
	JS_NODE_EMPTY,			/* nothing */
	JS_NODE_EXPRESSION_STATEMENT,	/* first: the expression */
	JS_NODE_IF,			/* first: the test; second: the consequent; third: the alternate or NULL */
	JS_NODE_FOR,			/* first: init or NULL; second: test or NULL; third: update or NULL; fourth: body */
	JS_NODE_FOR_IN,			/* first: left; second: right; fourth: body */
	JS_NODE_FOR_OF,			/* first: left; second: right; fourth: body (flags: await) */
	JS_NODE_WHILE,			/* first: test; fourth: body */
	JS_NODE_DO_WHILE,		/* first: test; fourth: body */
	JS_NODE_CONTINUE,		/* text: the label or none */
	JS_NODE_BREAK,			/* text: the label or none */
	JS_NODE_RETURN,			/* first: the value or NULL */
	JS_NODE_WITH,			/* first: the object; fourth: body */
	JS_NODE_SWITCH,			/* first: the discriminant; second: the cases */
	JS_NODE_CASE,			/* first: the test (NULL for default); second: the statements */
	JS_NODE_LABELED,		/* text: the label; fourth: body */
	JS_NODE_THROW,			/* first: the value */
	JS_NODE_TRY,			/* first: block; second: catch parameter or NULL; third: catch block or NULL; fourth: finally or NULL */
	JS_NODE_DEBUGGER,		/* nothing */
	JS_NODE_IMPORT,			/* first: the specifiers; second: the module (a string) */
	JS_NODE_IMPORT_SPECIFIER,	/* first: the imported name (NULL: default, "*": namespace); second: the local name */
	JS_NODE_EXPORT,			/* first: a declaration, or the specifiers; second: the module or NULL (flags: default, all) */
	JS_NODE_EXPORT_SPECIFIER,	/* first: the local name; second: the exported name */

	/* Expressions. */
	JS_NODE_IDENTIFIER,		/* text: the name */
	JS_NODE_PRIVATE_NAME,		/* text: the name without # */
	JS_NODE_NUMBER,			/* number */
	JS_NODE_BIGINT,			/* text: the digits (with their prefix) */
	JS_NODE_STRING,			/* text: the cooked characters */
	JS_NODE_TEMPLATE,		/* first: the parts, strings and expressions in turn */
	JS_NODE_TEMPLATE_STRING,	/* text: cooked (flags: invalid cooked); raw text in raw */
	JS_NODE_TAGGED_TEMPLATE,	/* first: the tag; second: the template */
	JS_NODE_REGEXP,			/* text: the pattern; raw: the flags */
	JS_NODE_NULL,
	JS_NODE_TRUE,
	JS_NODE_FALSE,
	JS_NODE_THIS,
	JS_NODE_SUPER,
	JS_NODE_ARRAY,			/* first: the elements (JS_NODE_HOLE for an elision) */
	JS_NODE_HOLE,
	JS_NODE_OBJECT,			/* first: the properties */
	JS_NODE_PROPERTY,		/* op: kind; first: key; second: value (flags: computed, shorthand) */
	JS_NODE_FUNCTION,		/* text: name; first: parameters; second: body (flags: arrow, async, generator, expression body) */
	JS_NODE_CLASS,			/* text: name; first: heritage or NULL; second: members */
	JS_NODE_METHOD,			/* op: kind; first: key; second: the function (flags: static, computed) */
	JS_NODE_FIELD,			/* first: key; second: initializer or NULL (flags: static, computed) */
	JS_NODE_STATIC_BLOCK,		/* first: the statements */
	JS_NODE_UNARY,			/* op; first: operand */
	JS_NODE_UPDATE,			/* op; first: operand (flags: prefix) */
	JS_NODE_BINARY,			/* op; first, second */
	JS_NODE_LOGICAL,		/* op; first, second */
	JS_NODE_ASSIGN,			/* op; first: target; second: value */
	JS_NODE_CONDITIONAL,		/* first: test; second: consequent; third: alternate */
	JS_NODE_CALL,			/* first: callee; second: arguments (flags: optional) */
	JS_NODE_NEW,			/* first: callee; second: arguments */
	JS_NODE_MEMBER,			/* first: object; second: property (flags: computed, optional) */
	JS_NODE_OPTIONAL_CHAIN,		/* first: the chain, whose short-circuit ends here */
	JS_NODE_SEQUENCE,		/* first: the expressions */
	JS_NODE_SPREAD,			/* first: the argument */
	JS_NODE_YIELD,			/* first: argument or NULL (flags: delegate) */
	JS_NODE_AWAIT,			/* first: argument */
	JS_NODE_META_PROPERTY,		/* text: "new.target" or "import.meta" */
	JS_NODE_IMPORT_CALL,		/* first: the specifier; second: options or NULL */
	JS_NODE_PARENTHESIZED,		/* first: the expression (kept to tell (a) = 1 from a = 1 where it matters) */

	/* Patterns (binding and assignment targets). */
	JS_NODE_ARRAY_PATTERN,		/* first: the elements (JS_NODE_HOLE for an elision) */
	JS_NODE_OBJECT_PATTERN,		/* first: the properties (JS_NODE_PROPERTY, value is the target) */
	JS_NODE_ASSIGNMENT_PATTERN,	/* first: target; second: default */
	JS_NODE_REST,			/* first: the target */

	JS_NODE_OUTLINE,		/* outline: what is left of the body of a function whose first call parses its text again (JS_PARSE_OUTLINE) */

	JS_NODE_KINDS
};

/* A name that a function's code uses and does not declare; the text is in the parsed source. */
struct js_free_name {
	const uint16_t *text;
	size_t length;
};

/*
 * What the code around a function needs of a body that was given back: the
 * names the body uses and does not declare (each once, in no order), and
 * whether, in an arrow function, it uses the this of the code around it.
 */
struct js_outline {
	size_t count;
	int uses_this;
	struct js_free_name names[];
};

/* The flags of a node. */
#define JS_FLAG_STRICT		0x0001U
#define JS_FLAG_MODULE		0x0002U
#define JS_FLAG_AWAIT		0x0004U
#define JS_FLAG_ASYNC		0x0008U
#define JS_FLAG_GENERATOR	0x0010U
#define JS_FLAG_ARROW		0x0020U
#define JS_FLAG_EXPRESSION_BODY	0x0040U
#define JS_FLAG_COMPUTED	0x0080U
#define JS_FLAG_SHORTHAND	0x0100U
#define JS_FLAG_STATIC		0x0200U
#define JS_FLAG_OPTIONAL	0x0400U
#define JS_FLAG_PREFIX		0x0800U
#define JS_FLAG_DELEGATE	0x1000U
#define JS_FLAG_DEFAULT		0x2000U
#define JS_FLAG_ALL		0x4000U
#define JS_FLAG_INVALID_COOKED	0x8000U
#define JS_FLAG_METHOD		0x10000U
#define JS_FLAG_BLOCK_FUNCTION	0x20000U	/* set by the compiler: a function declaration made when its block is entered */
#define JS_FLAG_STATIC_INIT	0x40000U	/* made by the compiler: the function that runs a class's static fields and blocks */
#define JS_FLAG_IMPORT_CALL	0x80000U	/* made by the parser: the call that stands for import(); the compiler calls the realm's loader of import() with the specifier, the options and the base URL of the script or module */
#define JS_FLAG_EAGER		0x1000000U	/* made by the parser: a function expression or arrow where it starts right after a parenthesis or a !, likely called at once */
#define JS_FLAG_ANNEX_B_VAR	0x400000U	/* set by the compiler: a block's function declaration in sloppy code whose var takes the function when the declaration runs */
#define JS_FLAG_EVAL_NEW_TARGET	0x200000U	/* made by the compiler: a direct eval's call whose code may write new.target */
#define JS_FLAG_FIELD_INIT	0x800000U	/* made by the compiler: the function that defines a class's instance fields (and its private methods) on this */
#define JS_FLAG_FIELD_NEW_TARGET	0x100000U	/* made by the compiler: a new.target in an instance field's initializer, or a direct eval's call in a class's field initializer or static block (the code's new.target is undefined, and it cannot use arguments) */
#define JS_FLAG_HEAD_NAMED	0x4000000U	/* set by the compiler: a for-in or for-of whose object may read a name its head declares, and so runs in a scope of its own where that name has no value yet */
#define JS_FLAG_STATICS_NAMED	0x2000000U	/* set by the compiler: a class whose static blocks the walk of the code around it named (js_infer_names), which its static function does not walk again */
#define JS_FLAG_EVAL_SUPER	0x8000000U	/* made by the parser: a call where super's properties are allowed, for the code of a direct eval */
#define JS_FLAG_EVAL_SUPER_CALL	0x10000000U	/* made by the parser: a call where super() is allowed, for the code of a direct eval */

/* The kinds of property and method (op of JS_NODE_PROPERTY and JS_NODE_METHOD). */
enum js_property_kind {
	JS_PROPERTY_INIT,
	JS_PROPERTY_GET,
	JS_PROPERTY_SET,
	JS_PROPERTY_METHOD,
	JS_PROPERTY_SPREAD,
	JS_PROPERTY_CONSTRUCTOR
};

struct js_scope;

/*
 * One node of the syntax tree, in the parse's arena.
 *
 * What the fields hold depends on the kind (enum js_node_kind); next links
 * the members of a list.  offset and line say where the node starts.  word
 * is the parser's number for the word text spells (0 for most texts).
 * A function's or a class's offset and end bound its source text (from its
 * first keyword or modifier to its last token); end is 0 for other nodes.
 * scope is the compiler's note: the scope a function, the program or a
 * catch clause opens (NULL until the compiler's scope pass).
 */
struct js_node {
	int kind;
	int op;
	int word;
	uint32_t flags;
	uint32_t offset;
	uint32_t line;
	uint32_t column;
	uint32_t end;
	struct js_node *first;
	struct js_node *second;
	struct js_node *third;
	struct js_node *fourth;
	struct js_node *next;
	const uint16_t *text;
	size_t text_length;
	const uint16_t *raw;
	size_t raw_length;
	double number;
	struct js_scope *scope;
	const struct js_outline *outline;
};

/* The compiler's state, and what its scope pass learned of a function (js/compile.h). */
struct js_compiler;
struct js_function_info;

/*
 * A parsed program: its tree and the arena every node and string of it
 * lives in.
 */
struct js_program {
	struct wb_arena arena;
	/* The bytes of the arena that mem.script.bytes counts now (js_program_count). */
	size_t counted;
	struct js_node *root;
	int scoped;
	/* The program is the browser's own code (JS_PARSE_NO_SOURCE): its code units are marked VM_CODE_BROWSER. */
	int browser;
	/* It is the language's built-ins written in the language (JS_PARSE_BUILTIN): its code units are marked VM_CODE_BUILTIN too. */
	int builtin;
	/* The parsed source, borrowed from the caller until the program is compiled. */
	const uint16_t *source;
	size_t source_length;
	/* The compiler and what its scope pass learned of the program, when js_program_prepare made that pass (in the arena; NULL otherwise). */
	struct js_compiler *compiler;
	struct js_function_info *info;
};

/*
 * Why a source is not a script: the place (1-based line and column) and a
 * message.  unsupported says the source is a script but uses what the
 * compiler does not support yet.  out_of_memory says the message is no
 * syntax error: the parser's memory ran out, and the parser returns ENOMEM.
 * too_deep says the source nests deeper than the parser or the compiler
 * follows, which is a RangeError for the script.
 */
struct js_syntax_error {
	uint32_t line;
	uint32_t column;
	int unsupported;
	int out_of_memory;
	int too_deep;
	char message[160];
};

/* Parsing (parser.c). */
int js_parse(const uint16_t *source, size_t length, unsigned how, struct js_program *program, struct js_syntax_error *error);
int js_parse_at(const uint16_t *source, size_t length, unsigned how, uint32_t line, uint32_t column, struct js_program *program, struct js_syntax_error *error);
int js_parse_until(const uint16_t *source, size_t length, unsigned how, int (*stop)(void *context), void *stop_context, struct js_program *program, struct js_syntax_error *error);
int js_parse_lazy(const uint16_t *units, size_t length, uint32_t origin, uint32_t line, uint32_t column, uint32_t state, struct js_program *program, struct js_syntax_error *error);
int js_parse_function_expression(const uint16_t *source, size_t length, struct js_program *program, struct js_syntax_error *error);
void js_program_count(struct js_program *program);
void js_program_release(struct js_program *program);
int js_syntax_error_kind(const struct js_syntax_error *error);

/* Compiling and running (compile.c). */
struct js_module;
/* Names are borrowed from the module and remain stable until its release. */
struct js_module_import_info {
	const uint16_t *specifier;
	size_t specifier_length;
	const uint16_t *imported;
	size_t imported_length;
	const uint16_t *local;
	size_t local_length;
	/* The import attributes: the value of type when there is one, and whether another key came. */
	const uint16_t *type;
	size_t type_length;
	int has_type;
	int unknown_key;
	/* Whether the import binds the module's namespace (import * as): imported is then NULL. */
	int namespace;
};
int js_program_prepare(struct js_program *program, struct js_syntax_error *error);
int js_compile(struct vm_realm *realm, struct js_program *program, struct vm_function **function, struct js_syntax_error *error);

/*
 * Where an eval's code is compiled: the record of the scopes around a
 * direct eval's call (NULL for an indirect eval) and the environment of
 * the call (VM_VALUE_EMPTY for none).  The environment is read after the
 * code is compiled, so it is in a slot the caller pinned.
 */
struct js_eval_site {
	const struct vm_string *record;
	vm_value env;
};

int js_compile_eval(struct vm_realm *realm, struct js_program *program, const struct js_eval_site *site, struct vm_function **function, struct js_syntax_error *error);
int js_run_script(struct vm_realm *realm, const uint16_t *source, size_t length, unsigned how, vm_value *result, struct js_syntax_error *error);
int js_run_script_source(struct vm_realm *realm, const uint16_t *source, size_t length, unsigned how, vm_value metadata, vm_value *result, struct js_syntax_error *error);
int js_module_create(struct vm_realm *realm, const uint16_t *source, size_t length, struct js_module **module, struct js_syntax_error *error);
int js_module_instantiate(struct js_module *module);
int js_module_evaluate(struct js_module *module);
/* The run of a script and of a module, for C code with a cover (vm/gc.h). */
int js_run_script_source_covered(struct vm_cover cover, struct vm_realm *realm, const uint16_t *source, size_t length, unsigned how, vm_value metadata, vm_value *result, struct js_syntax_error *error);
int js_module_evaluate_covered(struct vm_cover cover, struct js_module *module);
/* Whether a module's own body awaits at its top level (its body then runs as an async function). */
int js_module_awaits(const struct js_module *module);
/* Runs the body of a module that awaits: *promise is the promise of its end, which the caller has pinned and must add a reaction to. */
int js_module_start_covered(struct vm_cover cover, struct js_module *module, vm_value *promise);
void js_module_set_source(struct js_module *module, vm_value source);
int js_module_namespace(struct js_module *module, vm_value *object);
int js_module_meta_object(struct js_module *module, struct vm_object **meta);
size_t js_module_import_count(const struct js_module *module);
int js_module_import_at(const struct js_module *module, size_t index, struct js_module_import_info *info);
int js_module_set_requested(struct js_module *module, size_t index, struct js_module *target);
int js_module_check_exports(struct js_module *module);
int js_module_link_import(struct js_module *module, const uint16_t *specifier, size_t specifier_length, const uint16_t *local, size_t local_length, struct js_module *target, const uint16_t *exported, size_t exported_length);
void js_module_release(struct js_module *module);

/* The host resolves each import relative to its owning module, then fetches one canonical URL. */
struct js_module_graph;
typedef int (*js_module_resolve)(void *context, const char *base, const uint16_t *specifier,
	size_t length, struct wb_buffer *url);
typedef int (*js_module_fetch)(void *context, const char *url, struct wb_units *source);
int js_module_graph_set_json_fetch(struct js_module_graph *graph, js_module_fetch fetch);
/* The host gives a module's source metadata (undefined for none), which the functions made in the module inherit. */
typedef int (*js_module_source)(void *context, const char *url, vm_value *source);
int js_module_graph_set_source(struct js_module_graph *graph, js_module_source source);
/* The host defines the properties of the import.meta of a module (meta is the object, url the module's canonical URL). */
typedef int (*js_module_meta)(void *context, const char *url, struct vm_object *meta);
int js_module_graph_set_meta(struct js_module_graph *graph, js_module_meta meta);
/* The host hands over a module it has already fetched and parsed (module stays NULL when it has none, and the graph fetches the URL). */
typedef int (*js_module_take)(void *context, const char *url, struct js_module **module);
int js_module_graph_set_take(struct js_module_graph *graph, js_module_take take);
/* Whether the graph already owns the module at a canonical URL. */
int js_module_graph_has(const struct js_module_graph *graph, const char *url, int json);
/* Whether the module at a canonical URL is in the graph, loaded and linked with all it imports: a run that failed after that failed in a script. */
int js_module_graph_linked(struct js_module_graph *graph, const char *url);
/* The URL the last run could not load a module from, the root's or an import's (NULL: every one came); valid until the graph's next run. */
const char *js_module_graph_missing(const struct js_module_graph *graph);
int js_module_graph_create(struct vm_realm *realm, js_module_resolve resolve,
	js_module_fetch fetch, void *context, struct js_module_graph **graph);
/* The host keeps the graph (begin 1) and lets it go (begin 0) around the modules the graph runs on its own when an awaited one ends. */
typedef void (*js_module_hold)(void *context, int begin);
int js_module_graph_set_hold(struct js_module_graph *graph, js_module_hold hold);
/* Whether a module of the graph is being evaluated now, on this thread's stack. */
int js_module_graph_evaluating(const struct js_module_graph *graph);
/* Loads and links one canonical root and its dependencies, and runs nothing (js_module_graph_run_covered then runs them). */
int js_module_graph_load(struct js_module_graph *graph, const char *url, struct js_syntax_error *error);
/*
 * Loads, links and evaluates.  Returns 0 with *evaluation undefined when the evaluation has ended well, 0 with *evaluation
 * a pending promise when a module still awaits, and as before when it failed at once.  evaluation is a slot the caller pinned.
 */
int js_module_graph_run_covered(struct vm_cover cover, struct js_module_graph *graph, const char *url, struct js_syntax_error *error, vm_value *evaluation);
/* Evaluates one module as js_module_graph_run_covered does and gives its namespace too; both are slots the caller pinned. */
int js_module_graph_import(struct js_module_graph *graph, const char *url, int json, struct js_syntax_error *error, vm_value *namespace_object, vm_value *evaluation);
void js_module_graph_release(struct js_module_graph *graph);

/* The built-in objects (builtin.c). */
int js_install_builtins(struct vm_realm *realm);
/* JSON.parse(text) with no reviver (builtin_json.c), whatever a script made of JSON.parse: 0, VM_THROWN or an errno value. */
int js_json_parse_units(struct vm_realm *realm, const uint16_t *units, size_t length, vm_value *result);

/*
 * The language's built-in names whose values are made at their first read
 * (a value made later, VM_OBJECT_LAZY_SLOTS): js_install_builtins puts them
 * on the global object with the numbers below and makes
 * js_builtin_lazy_make the realm's maker.  A host that gives the realm a
 * maker of its own numbers its names from JS_BUILTIN_LAZY_COUNT up and
 * passes a number below it to js_builtin_lazy_make.
 */
#define JS_BUILTIN_LAZY_ITERATOR		0U
#define JS_BUILTIN_LAZY_SUPPRESSED_ERROR	1U
#define JS_BUILTIN_LAZY_DISPOSABLE_STACK	2U
#define JS_BUILTIN_LAZY_ASYNC_DISPOSABLE_STACK	3U
#define JS_BUILTIN_LAZY_WEBASSEMBLY		4U
#define JS_BUILTIN_LAZY_COUNT			5U
int js_builtin_lazy_make(struct vm_realm *realm, uint32_t number, vm_value *value);

/* The attributes of a built-in method: writable and configurable, not enumerable. */
#define JS_BUILTIN_METHOD	(VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE)

/* Reports an argument of a native call, undefined when the call has fewer. */
static __inline vm_value
js_argument(
	const vm_value *args,
	unsigned count,
	unsigned index)
{
	/* A missing argument. */
	if (index >= count)
		return VM_VALUE_UNDEFINED;

	/* The argument. */
	return args[index];
}

/*
 * Calls the cleanup function of the first FinalizationRegistry that waits for
 * the realm (vm_finalization_first), for each of its records whose target
 * died, until budget_us microseconds passed; the rest waits again.  It is a
 * task of the host's, with no script running.  Returns 0, VM_THROWN with the
 * realm's exception set (the rest waits again), or another error of a call
 * (builtin_weakref.c).
 */
int js_finalization_run_covered(struct vm_cover cover, struct vm_realm *realm, int64_t budget_us);

/* The calendar of Date for the host's own users (builtin_date.c). */
void js_date_local_fields(double time, int fields[6]);
double js_date_current(struct vm_realm *realm);
int js_date_create(struct vm_realm *realm, double time, vm_value *result);
int js_date_value(vm_value value, double *time);

/* Making built-ins, and the host's objects made like them (builtin.c). */
int js_builtin_function(struct vm_realm *realm, const char *name, unsigned length, vm_native native, vm_native construct, struct vm_function **function);
int js_builtin_method(struct vm_realm *realm, struct vm_object *object, const char *name, unsigned length, vm_native native);
int js_builtin_value(struct vm_realm *realm, struct vm_object *object, const char *name, vm_value value, uint32_t attributes);
int js_builtin_accessor(struct vm_realm *realm, struct vm_object *object, const char *name, vm_native getter, vm_native setter);
int js_builtin_accessor_flags(struct vm_realm *realm, struct vm_object *object, const char *name, vm_native getter, vm_native setter, uint32_t attributes);
int js_builtin_constructor(struct vm_realm *realm, const char *name, unsigned length, vm_native native, vm_native construct, struct vm_object *prototype, struct vm_function **function);
int js_builtin_constructor_on(struct vm_realm *realm, struct vm_object *holder, const char *name, unsigned length, vm_native native, vm_native construct, struct vm_object *prototype, struct vm_function **function);
struct vm_function *js_builtin_callee(const struct vm_realm *realm);
int js_builtin_string(struct vm_realm *realm, const char *text, vm_value *value);
int js_builtin_array(struct vm_realm *realm, const vm_value *values, uint32_t count, vm_value *array);
int js_builtin_freeze(struct vm_realm *realm, vm_value object);
int js_builtin_integer(struct vm_realm *realm, vm_value value, double *integer);
int js_builtin_length(struct vm_realm *realm, vm_value object, uint32_t *length);
int js_builtin_to_length(struct vm_realm *realm, vm_value object, uint64_t *length);

/* The elements of Float32Array and Float64Array for the host's own users (builtin_typed.c). */
/* Makes a Float32Array (bits 32) or Float64Array (bits 64) of some numbers over a new ArrayBuffer (0, EINVAL, ENOMEM or VM_THROWN). */
int js_typed_floats_from(struct vm_realm *realm, int bits, const double *values, size_t length, vm_value *result);
/* 0 when value is no typed array of the bits; else 1, with its length and up to limit of its elements. */
int js_typed_float_values(vm_value value, int bits, double *values, size_t limit, size_t *length);

/* The script shell's own functions (script.c). */
int js_define_print(struct vm_realm *realm);
int js_exception_text(struct vm_realm *realm, vm_value exception, struct wb_buffer *out);

/* The tree as text (dump.c). */
int js_dump(const struct js_node *node, struct wb_buffer *out);
int js_dump_positions(const struct js_node *node, struct wb_buffer *out);
int js_dump_functions(const uint16_t *source, size_t length, unsigned how, struct wb_buffer *out, struct js_syntax_error *error, size_t *mismatches);
int js_dump_tokens(const uint16_t *source, size_t length, unsigned how, struct wb_buffer *out, struct js_syntax_error *error);
const char *js_node_kind_name(int kind);

#endif
