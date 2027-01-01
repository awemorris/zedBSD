/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared bytecode (plan/ws074/design.md §11.5): the instructions the
 * interpreter runs for JavaScript and for Wasm, and the code unit that
 * holds them.  The JS compiler (ws074-p025) and the Wasm compiler
 * (ws074-p033) write it; the tests assemble it by hand.
 *
 * An instruction is one 32-bit word naming its opcode followed by the
 * operand words the opcode's entry in vm_opcodes says: register numbers
 * (slots of the frame), constant numbers (the code's table of boxed
 * values), immediates, jump offsets (in words, from the start of the
 * instruction) and counts.  JavaScript's instructions work on boxed values
 * (vm_value); Wasm's work on the raw 64 bits in a register (an i32 in the
 * low 32 bits), since Wasm's types are known when it is compiled.
 */

#ifndef KEILAND_BROWSER_VM_BYTECODE_H
#define KEILAND_BROWSER_VM_BYTECODE_H

#include "vm/vm.h"

/* A code unit's state of the just-in-time compilers (vm/jit/jit.h). */
struct vm_jit_code;

/* The most operands an instruction has. */
#define VM_OPERANDS_MAX		5U

/* The kinds of operand. */
enum vm_operand_kind {
	VM_OPERAND_REGISTER,
	VM_OPERAND_CONSTANT,
	VM_OPERAND_IMMEDIATE,
	VM_OPERAND_JUMP,
	VM_OPERAND_COUNT
};

/*
 * The opcodes.  The comment of each gives its operands (R a register, C a
 * constant, I an immediate, J a jump, N a count) and what it does.
 */
enum vm_opcode {
	/* Shared. */
	VM_OP_NOP,		/* -: nothing */
	VM_OP_MOV,		/* R dst, R src */
	VM_OP_LOAD_CONST,	/* R dst, C value */
	VM_OP_LOAD_INT,		/* R dst, I int32 (boxed) */
	VM_OP_JUMP,		/* J target */
	VM_OP_JUMP_IF_TRUE,	/* R value, J target (ToBoolean) */
	VM_OP_JUMP_IF_FALSE,	/* R value, J target (ToBoolean) */
	VM_OP_CALL,		/* R dst, R callee, R this, R first argument, N argument count */
	VM_OP_RETURN,		/* R value */
	VM_OP_THROW,		/* R value */
	VM_OP_LOOP_HINT,	/* -: a loop's head (counted for the JIT's tier-up later) */

	/* JavaScript (boxed values). */
	VM_OP_ADD,		/* R dst, R left, R right */
	VM_OP_SUB,		/* R dst, R left, R right */
	VM_OP_MUL,		/* R dst, R left, R right */
	VM_OP_LESS,		/* R dst, R left, R right */
	VM_OP_STRICT_EQ,	/* R dst, R left, R right */
	VM_OP_NEW_OBJECT,	/* R dst */
	VM_OP_NEW_ARRAY,	/* R dst */
	VM_OP_GET_PROP,		/* R dst, R object, C key */
	VM_OP_PUT_PROP,		/* R object, C key, R value */
	VM_OP_GET_ELEM,		/* R dst, R object, R key */
	VM_OP_PUT_ELEM,		/* R object, R key, R value */
	VM_OP_GET_GLOBAL,	/* R dst, C key (a missing global is a ReferenceError) */
	VM_OP_PUT_GLOBAL,	/* C key, R value (strict code may not make a global) */
	VM_OP_DIV,		/* R dst, R left, R right */
	VM_OP_MOD,		/* R dst, R left, R right */
	VM_OP_EXP,		/* R dst, R left, R right */
	VM_OP_BIT_AND,		/* R dst, R left, R right */
	VM_OP_BIT_OR,		/* R dst, R left, R right */
	VM_OP_BIT_XOR,		/* R dst, R left, R right */
	VM_OP_SHL,		/* R dst, R left, R right */
	VM_OP_SAR,		/* R dst, R left, R right */
	VM_OP_SHR,		/* R dst, R left, R right */
	VM_OP_LESS_EQ,		/* R dst, R left, R right */
	VM_OP_GREATER,		/* R dst, R left, R right */
	VM_OP_GREATER_EQ,	/* R dst, R left, R right */
	VM_OP_LOOSE_EQ,		/* R dst, R left, R right */
	VM_OP_INSTANCEOF,	/* R dst, R value, R constructor */
	VM_OP_IN,		/* R dst, R key, R object */
	VM_OP_NEG,		/* R dst, R value */
	VM_OP_TO_NUMBER,	/* R dst, R value */
	VM_OP_BIT_NOT,		/* R dst, R value */
	VM_OP_NOT,		/* R dst, R value */
	VM_OP_TYPEOF,		/* R dst, R value */
	VM_OP_INC,		/* R dst, R value: ToNumber, plus one */
	VM_OP_DEC,		/* R dst, R value: ToNumber, minus one */
	VM_OP_GET_GLOBAL_TYPEOF,	/* R dst, C key (a missing global is undefined) */
	VM_OP_DEFINE_GLOBAL_VAR,	/* C key: a var of the script, undefined unless it exists */
	VM_OP_DEFINE_GLOBAL_FUNCTION,	/* C key, R function: a function declaration of the script */
	VM_OP_DELETE_PROP,	/* R dst, R object, C key */
	VM_OP_DELETE_ELEM,	/* R dst, R object, R key */
	VM_OP_DELETE_GLOBAL,	/* R dst, C key */
	VM_OP_DEFINE_PROP,	/* R object, C key, R value (an object literal's data property) */
	VM_OP_TO_NUMERIC,	/* R dst, R value: ToNumeric (a BigInt stays a BigInt) */
	VM_OP_DEFINE_ELEM,	/* R object, R key, R value (the same with a computed key) */
	VM_OP_DEFINE_GETTER,	/* R object, R key, R function */
	VM_OP_DEFINE_SETTER,	/* R object, R key, R function */
	VM_OP_SET_PROTO,	/* R object, R value (__proto__ in an object literal) */
	VM_OP_ARRAY_PUSH,	/* R array, R value: the next element */
	VM_OP_ARRAY_HOLE,	/* R array: a hole as the next element */
	VM_OP_NEW_ENV,		/* R dst, R parent environment (or undefined), I slot count */
	VM_OP_GET_ENV,		/* R dst, R environment, I hops outwards, I slot */
	VM_OP_GET_IMPORT,	/* R dst, R indirect binding: read its live target slot */
	VM_OP_PUT_ENV,		/* R environment, I hops outwards, I slot, R value */
	VM_OP_LOAD_CLOSURE_ENV,	/* R dst: the running function's environment (or undefined) */
	VM_OP_LOAD_THIS,	/* R dst: the this value (sloppy code's undefined or null is the global object) */
	VM_OP_LOAD_CALLEE,	/* R dst: the running function */
	VM_OP_NEW_CLOSURE,	/* R dst, C code, R environment (or undefined) */
	VM_OP_CONSTRUCT,	/* R dst, R constructor, R new.target, R first argument, N argument count */
	VM_OP_FOR_IN_START,	/* R dst, R object: an iterator over its enumerable keys */
	VM_OP_FOR_IN_NEXT,	/* R dst, R iterator, J target when there is no next key */
	VM_OP_TO_PROPERTY_KEY,	/* R dst, R value: a computed key, converted where it is written */
	VM_OP_NEW_REGEXP,	/* R dst, C pattern, C flags: a regular expression literal's new object (ws074-p027) */
	VM_OP_TO_STRING,	/* R dst, R value: ToString (a template's substitution, ws074-p078) */
	VM_OP_LOAD_EMPTY,	/* R dst: the empty value, a let or const binding before its declaration runs */
	VM_OP_CHECK_INIT,	/* R value, C name: a ReferenceError when the value is still the empty value */
	VM_OP_THROW_ERROR,	/* I kind (enum vm_error_kind), C message: throws a new error of the kind */
	VM_OP_DEFINE_GLOBAL_LEXICAL,	/* C key, I mode (vm_global_declaration): a script's top-level let or const, before its declaration runs, or a check of a name */
	VM_OP_INIT_GLOBAL_LEXICAL,	/* C key, R value: the declaration of a script's top-level let or const runs */
	VM_OP_ITER_START,	/* R dst, R value: an iteration of the value (ws074-p079) */
	VM_OP_ITER_NEXT,	/* R dst, R iteration: its next value, undefined once it has ended */
	VM_OP_ITER_REST,	/* R dst, R iteration: an array of the values it has left */
	VM_OP_ARRAY_SPREAD,	/* R array, R value: every value of the iterable appended */
	VM_OP_COPY_DATA,	/* R object, R value: the value's own enumerable properties copied */
	VM_OP_OBJECT_REST,	/* R dst, R value, R excluded keys (an array): an object pattern's rest */
	VM_OP_CALL_ARRAY,	/* R dst, R function, R this, R arguments (an array) */
	VM_OP_CONSTRUCT_ARRAY,	/* R dst, R constructor, R arguments (an array) */
	VM_OP_CHECK_COERCIBLE,	/* R value: a TypeError for undefined and null (an object pattern's value) */
	VM_OP_ARGS_REST,	/* R dst, R arguments object, I first: an array of the arguments from the first (a rest parameter) */
	VM_OP_MAP_ARGUMENTS,	/* R arguments object, R environment, C slots (a string: unit i is parameter i's slot plus 1, 0 for none): the object follows the parameters */
	VM_OP_LOAD_NEW_TARGET,	/* R dst: new.target (undefined in a call, ws074-p080) */
	VM_OP_CLASS_SETUP,	/* R dst prototype, R constructor, R parent (the empty value without extends) */
	VM_OP_DEFINE_METHOD,	/* R home object, R key, R function, I kind (0 method, 1 getter, 2 setter) */
	VM_OP_LOAD_HOME,	/* R dst: the running method's home object */
	VM_OP_GET_SUPER,	/* R dst, R base, R key, R this: super[key] read from the base with this as the receiver; the key register is left holding the converted key */
	VM_OP_LOAD_SUPER_BASE,	/* R dst, R home object: the home object's prototype (null when it has none), where super looks */
	VM_OP_PUT_SUPER,	/* R base, R key, R value, R this: super[key] = value, set on the base with this as the receiver */
	VM_OP_SET_HOME,		/* R function, R home object: a method made outside a class body remembers its home object */
	VM_OP_SUPER_CONSTRUCT,	/* R dst, R first argument, N argument count: super(...), which binds this */
	VM_OP_SUPER_CONSTRUCT_ARRAY,	/* R dst, R arguments (an array): super(...) with a spread */
	VM_OP_SUPER_CALL,	/* R dst, R constructor, R new.target, R arguments (an array): the construction of super(...) for the constructor around an arrow function; this is not bound */
	VM_OP_CHECK_UNBOUND,	/* R value: a ReferenceError unless the value is the empty value (a this that super() is about to bind) */
	VM_OP_BIND_THIS,	/* R value: the frame's this (the empty value: none yet) */
	VM_OP_NEW_PRIVATE_NAME,	/* R dst, C description: a class's new private name */
	VM_OP_PRIVATE_GET,	/* R dst, R object, R private name */
	VM_OP_PRIVATE_SET,	/* R object, R private name, R value */
	VM_OP_PRIVATE_DEFINE,	/* R object, R private name, R value: a private field */
	VM_OP_PRIVATE_COPY,	/* R object, R source, R private name: a private method the prototype keeps, onto an instance */
	VM_OP_PRIVATE_IN,	/* R dst, R private name, R object: #x in object */
	VM_OP_FOR_OF_NEXT,	/* R dst, R iteration, J target when it has ended: a for-of loop's next value (ws074-p087) */
	VM_OP_ITER_CLOSE,	/* R iteration, I quiet: an iteration left early is closed (quiet when leaving by an exception) */
	VM_OP_SUSPEND,		/* R value, R sent, R how: a generator yields (an async function awaits) the value; resumed, sent and how (VM_RESUME_*) hold what came (ws074-p086) */

	VM_OP_DELEGATE_START,	/* R state, R iterable: native synchronous iterator record */
	VM_OP_DELEGATE_STEP,	/* R result, R state, R sent, R how, R outcome: -1 yields the result, NEXT completes the expression, RETURN returns */
	VM_OP_SUSPEND_RESULT,	/* R result, R sent, R how: yield the original iterator result without reading its value */
	VM_OP_ASYNC_ITER_START,	/* R iterator, R sync, R value: the iterator of a for await (sync is true when it is the value's synchronous one) */
	VM_OP_CHECK_OBJECT,	/* R value: a TypeError unless the value is an object (an iterator's result) */
	VM_OP_SET_FUNCTION_NAME,	/* R function, R key, I prefix (0 none, 1 get, 2 set): an anonymous function named after its key */
	VM_OP_AWAIT,		/* R value, R sent, R how: an async function or generator awaits the value; resumed like VM_OP_SUSPEND */
	VM_OP_ASYNC_DELEGATE_START,	/* R state, R iterable: native record of an async generator's yield* iterator (GetIterator, async) */
	VM_OP_ASYNC_DELEGATE_CALL,	/* R result, R state, R sent, R how, R outcome: the call that forwards a resumption (0 awaited next, 1 close then TypeError, 2 return the value) */
	VM_OP_ITER_RESULT,	/* R value, R done, R result: done then value of an iterator result */
	VM_OP_FIND_SCOPE,	/* R dst, C key: the running function's scope object that has the name, or false */
	VM_OP_TO_OBJECT,	/* R dst, R value: ToObject (a TypeError for undefined and null), a with statement's object */
	VM_OP_HAS_BINDING,	/* R dst, R object, C key: whether a with statement's object binds the name (has it, and its Symbol.unscopables does not hide it) */
	VM_OP_EVAL_VARS,	/* R dst, R environment, I hops outwards, I slot: the object a function's eval code declares its vars in, made when the slot holds none yet */
	VM_OP_IS_EVAL,		/* R dst, R value: whether the value is the realm's own eval function */
	VM_OP_DIRECT_EVAL,	/* R dst, R source, R this (an arrow function's), R environment, C record of the call's scopes: a direct eval */
	VM_OP_LOAD_SCRIPT_BASE,	/* R dst: the base URL (a string) of the script or module the running function was made in, undefined when it has none */
	VM_OP_LOAD_IMPORT_LOADER,	/* R dst: the function the realm's host set to load the modules of import() calls (undefined when none was set) */
	VM_OP_ITER_SKIP,	/* R iteration: moves one on without reading the value (an array pattern's hole) */

	/*
	 * The writes and deletions of strict code inside a sloppy function (a
	 * class's heading), with the operands of those without STRICT.  Kept
	 * together, from PUT_PROP_STRICT to PUT_SUPER_STRICT.
	 */
	VM_OP_PUT_PROP_STRICT,	/* R object, C key, R value */
	VM_OP_PUT_ELEM_STRICT,	/* R object, R key, R value */
	VM_OP_PUT_GLOBAL_STRICT,	/* C key, R value */
	VM_OP_DELETE_PROP_STRICT,	/* R dst, R object, C key */
	VM_OP_DELETE_ELEM_STRICT,	/* R dst, R object, R key */
	VM_OP_PUT_SUPER_STRICT,	/* R base, R key, R value, R this */

	/* Wasm (raw values). */
	VM_OP_I32_CONST,	/* R dst, I value */
	VM_OP_I32_ADD,		/* R dst, R left, R right */
	VM_OP_I32_SUB,		/* R dst, R left, R right */
	VM_OP_I32_MUL,		/* R dst, R left, R right */
	VM_OP_I32_LT_S,		/* R dst, R left, R right */
	VM_OP_I32_EQZ,		/* R dst, R value */
	VM_OP_BR_IF,		/* R i32, J target (taken when not zero) */
	VM_OP_I64_CONST,	/* R dst, I low, I high */
	VM_OP_I64_ADD,		/* R dst, R left, R right */
	VM_OP_F64_CONST,	/* R dst, I low bits, I high bits */
	VM_OP_F64_ADD,		/* R dst, R left, R right */
	VM_OP_F64_MUL,		/* R dst, R left, R right */
	VM_OP_BOX_I32,		/* R dst, R i32: the JS number of a raw i32 */
	VM_OP_BOX_F64,		/* R dst, R f64: the JS number of a raw f64 */
	VM_OP_IS_NULLISH,	/* R dst, R value: true when the value is undefined or null (strictly, unlike == null) */

	/*
	 * R dst, C first, I count: a tagged template's strings, one object for the
	 * place in the source.  Constants first to first + 2 * count - 1 are the
	 * parts' cooked (undefined for one whose escapes are not valid) and raw
	 * texts, in pairs; the object is kept at literals[first] and first is this
	 * instruction's own constant.  The arrays are those of the realm that ran
	 * it first.
	 */
	VM_OP_TEMPLATE_OBJECT,

	VM_OPCODE_COUNT
};

/*
 * What the interpreter and the checker know of an opcode: its name and
 * the kinds of its operands.
 */
struct vm_opcode_info {
	const char *name;
	unsigned operand_count;
	unsigned char kinds[VM_OPERANDS_MAX];
};

/*
 * One exception handler: an exception thrown by an instruction in
 * [start, end) (word offsets) lands at handler with the exception in the
 * register.
 */
struct vm_handler {
	uint32_t start;
	uint32_t end;
	uint32_t handler;
	uint32_t exception_register;
};

/*
 * Where in the source an instruction came from: the instructions from
 * offset (a word offset) up to the next position's were compiled from the
 * expression or statement at line and column (1-based, in the script's
 * text).  It is only for reporting an uncaught exception's place.
 */
struct vm_position {
	uint32_t offset;
	uint32_t line;
	uint32_t column;
};

/* The positions of a unit, packed (position.c). */
struct vm_positions;

/*
 * The inline cache of one property instruction (get_prop, put_prop).
 *
 * tag is the instruction's word offset plus one (zero for an unused
 * entry).  A shape names every property of the objects that have it, so
 * an object of the cached shape has the property's value at the place at.  For a read,
 * depth is how far up the prototype chain the property is found: shapes[0]
 * is the receiver's shape and objects[level - 1] and shapes[level] are the
 * prototype and its shape at each level, whose last one holds the value; the
 * objects between name no such property because their shapes are cached.
 * A read of an own property of a global object, which a native view or
 * values made later keep off those chains, has depth three
 * (VM_INLINE_CACHE_DEPTH_MAX plus one, past objects[]): shapes[0] is the
 * object's shape and reserved is zero for a data property, read unless its
 * value is still to be made, or one for an accessor, whose getter of a
 * fixed value gives its data to its realm's global object without a call
 * (any other getter is called by the general read).
 * A write caches only an existing writable data property of the receiver
 * itself (depth zero).  The cache keeps nothing alive: a collection that is
 * to free a shape has the entries forget it first (vm_code_forget_shapes),
 * and a prototype is only compared with the receiver's current one.
 *
 * A global variable instruction (get_global, get_global_typeof, put_global)
 * caches by the shape of the realm's lexicals (shapes[0]) and, when the
 * name is a property of the global object, its shape (shapes[1]).  depth is
 * one when the name is a lexical binding, whose slot is read unless it is
 * still empty (not yet declared), zero when it is an own data property of
 * the global object, and three (reads only) when it is an own accessor of
 * the global object, whose getter is called with the global object as this
 * (a getter of a fixed value gives its data without a call).  reserved
 * counts the times the name could not be cached (a name the prototypes have
 * or none, and when writing an accessor or a read-only one), after which the instruction stops trying for a while; such an
 * entry has a depth (two) that no read or write hits, and only the
 * instruction whose tag it has counts in it.
 *
 * A define instruction (define_prop) caches the definition of a new own
 * data property with every attribute: shapes[0] is the object's shape
 * before, shapes[1] its shape after, and at the new property's place.
 */
#define VM_INLINE_CACHE_DEPTH_MAX	2U

struct vm_inline_cache {
	uint32_t tag;
	struct vm_slot_at at;
	uint32_t depth;
	uint32_t reserved;
	struct vm_shape *shapes[VM_INLINE_CACHE_DEPTH_MAX + 1U];
	struct vm_object *objects[VM_INLINE_CACHE_DEPTH_MAX];
};

/*
 * A code unit: one function's instructions and what they refer to.
 *
 * The words, the constants and the handlers are malloc'd copies freed with
 * the cell, except that a code unit marked VM_CODE_SHARED does not free its
 * words, handlers and positions, which belong to a template of the process;
 * the constants are boxed values the cell keeps alive.  The first
 * parameter_count registers receive the arguments.  A code unit is checked
 * when it is made (one made from a template was checked when its template's
 * source was, and is not checked again) and never changes, except that a stub
 * (VM_CODE_LAZY: a function parsed but not compiled) is filled in once, by
 * its first call, with a unit that was checked (vm_code_fill).  What runs it
 * adds to it without changing its instructions: its inline caches, its
 * literals, and its budget and state of the just-in-time compilers
 * (jit_budget, jit).
 */
struct vm_code {
	struct vm_cell cell;
	uint32_t *words;
	uint32_t word_count;
	uint32_t register_count;
	uint32_t parameter_count;
	uint32_t constant_count;
	vm_value *constants;
	struct vm_handler *handlers;
	uint32_t handler_count;
	/*
	 * What is left of the code's budget before the compilers look at it
	 * (vm_jit_hot): a function's entry takes the heap's loop weight, a loop's
	 * head one; below zero it has run out.  Set when the unit is made.
	 */
	int32_t jit_budget;
	/* Where the instructions came from, packed (position.c); NULL for a unit that does not say. */
	struct vm_positions *positions;
	uint32_t flags;
	uint32_t arguments_register;
	uint32_t length;
	struct vm_string *name;
	/* The name a call stack shows when the function has none (what it was assigned to, as V8 infers it; NULL for none). */
	struct vm_string *inferred_name;
	/* A script function's source text: units [source_start, source_end) of source (NULL for none). */
	struct vm_string *source;
	uint32_t source_start;
	uint32_t source_end;
	/*
	 * The inline caches of the property, define and global variable
	 * instructions, made when the code first runs one: cache_count entries,
	 * and after them, in the same allocation, a hash table of cache_mask + 1
	 * places among them, where vm_code_cache alone says which entry is an
	 * instruction's.  They are never remade or moved while the unit lives,
	 * since compiled code may keep an entry's address.
	 */
	struct vm_inline_cache *caches;
	uint32_t cache_count;
	uint32_t cache_mask;
	uint32_t cache_state;
	/*
	 * The compiled pattern of each regular expression literal, at its pattern
	 * constant's index, and a tagged template's strings at its first constant's
	 * index (NULL until one runs; VM_VALUE_EMPTY for none).
	 */
	vm_value *literals;
	/* A stub's way back to its source: the line and column of its text's start, and the parser's state there (the compiler defines its bits). */
	uint32_t source_line;
	uint32_t source_column;
	uint32_t lazy_state;
	/* The multiplier that places an instruction's offset in the caches, settled with their size when they are made. */
	uint32_t cache_multiplier;
	/* The code's state of the just-in-time compilers (malloc'd, freed with the cell; NULL for none). */
	struct vm_jit_code *jit;
	/*
	 * Of WebAssembly's code (VM_CODE_WASM).  The first raw_numbers registers
	 * hold raw numbers, which no collection looks at; every register after
	 * them always holds a value.  raw_shape is what a call of it takes and
	 * gives (VM_RAW_SHAPE of vm/raw.h; VM_RAW_SHAPE_NONE for a stub, which
	 * no call matches), raw_type the number of its function type.
	 */
	uint32_t raw_numbers;
	uint32_t raw_type;
	uint64_t raw_shape;
	/* The bytes of the unit's own arrays the heap was told of (vm_code_tell). */
	size_t told;
};

/* The code is strict mode code (this is not replaced; a failed assignment throws). */
#define VM_CODE_STRICT		0x1U

/* A call makes an arguments object in arguments_register. */
#define VM_CODE_ARGUMENTS	0x2U

/* The function can be called with new: its closures get a prototype object. */
#define VM_CODE_CONSTRUCTOR	0x4U

/* The function's length is length, not its parameter count (a default or a rest parameter comes before the end). */
#define VM_CODE_LENGTH		0x8U

/* A class's constructor: a call without new is a TypeError, and its closure's prototype is made by class_setup. */
#define VM_CODE_CLASS		0x10U

/* A derived class's constructor: new gives it no this; its super call makes it. */
#define VM_CODE_DERIVED		0x20U

/* A generator function: a call makes a generator, which runs the code up to each yield (ws074-p086). */
#define VM_CODE_GENERATOR	0x40U

/* An async function: a call runs the code up to its first await and returns a promise (ws074-p086). */
#define VM_CODE_ASYNC		0x80U

/* The browser's own code (the prelude and the like, compiled with no source text): not a page's script, whatever its function's source says. */
#define VM_CODE_BROWSER		0x100U

/* The words, the handlers and the positions belong to a template of the process (template.c), not to the cell, which does not free them. */
#define VM_CODE_SHARED		0x200U

/*
 * Of the browser's own code (with VM_CODE_BROWSER), the language's built-ins
 * written in the language (Iterator's helpers, the disposable stacks): like
 * the rest its frames show nothing, but a built-in native it calls shows its
 * frame in a call stack, as one V8's built-ins call does.
 */
#define VM_CODE_BUILTIN		0x4000U

/*
 * The code is a stub: its function was parsed but not compiled, and its
 * first call compiles it (realm->lazy_compile).  Until then it has no
 * words, no handlers and no positions, and one constant: the record of the
 * scopes around the function (VM_VALUE_EMPTY for none).
 */
#define VM_CODE_LAZY		0x400U

/*
 * A stub whose compile failed for what the source says (not for want of
 * memory): the stub keeps the message as a second constant (a string), and
 * a later call throws the same kind of error at once without parsing again.
 * VM_CODE_LAZY_SYNTAX says the kind is a SyntaxError, else an Error.
 */
#define VM_CODE_LAZY_FAILED	0x800U
#define VM_CODE_LAZY_SYNTAX	0x1000U

/*
 * VM_CODE_RAW says the code has instructions of raw numbers (Wasm's): its
 * registers may hold any 64 bits, not only values, so the collector takes
 * each word of its frames as one that may point into a cell and pins that
 * cell.  The check of the code sets it; a frame of any other code holds
 * only values in its registers.
 */
#define VM_CODE_RAW		0x2000U

/*
 * The code is WebAssembly's: its words are instructions of raw numbers
 * (vm/raw.h).  Always with VM_CODE_RAW.
 */
#define VM_CODE_WASM		0x8000U

/*
 * An environment: the variables of one function (or script) that the
 * functions made inside it can see, since those outlive the frame.
 *
 * The count slots follow the header (vm_env_slots finds them); parent is
 * the environment of the code around it (NULL for the outermost).  The
 * compiler knows which slot and how many hops outwards each captured
 * variable is.
 */
struct vm_env {
	struct vm_cell cell;
	struct vm_env *parent;
	uint32_t count;
	uint32_t reserved;
};

/* One immutable import's indirect reference to a module environment slot. */
struct vm_import_binding {
	struct vm_cell cell;
	struct vm_env *env;
	uint32_t slot;
};

/* The opcodes' table (code.c). */
extern const struct vm_opcode_info vm_opcodes[VM_OPCODE_COUNT];

/* Code units (code.c). */
extern const struct vm_cell_type vm_code_type;
int vm_code_create(struct vm_heap *heap, const struct vm_code *model, struct vm_code **code, uint32_t *bad_offset);
int vm_code_create_taking(struct vm_heap *heap, struct vm_code *model, struct vm_code **code, uint32_t *bad_offset);
int vm_code_create_stub(struct vm_heap *heap, const struct vm_code *model, struct vm_code **code);
int vm_code_fill(struct vm_heap *heap, struct vm_code *stub, const struct vm_code *model, uint32_t *bad_offset);
int vm_code_dump(const struct vm_code *code, struct wb_buffer *out);
int vm_code_dump_full(const struct vm_code *code, struct wb_buffer *out);
int vm_positions_pack(const struct vm_position *list, uint32_t count, struct vm_positions **packed);
size_t vm_positions_bytes(const struct vm_positions *packed);
int vm_positions_at(const struct vm_positions *packed, uint32_t number, struct vm_position *position);
int vm_positions_find(const struct vm_positions *packed, uint32_t offset, struct vm_position *position);
int vm_code_position(const struct vm_code *code, uint32_t offset, uint32_t *line, uint32_t *column);
struct vm_inline_cache *vm_code_cache(struct vm_code *code, uint32_t offset);
void vm_code_tell(struct vm_heap *heap, struct vm_code *code);

/* Templates of the browser's own compiled code, which a new heap builds its code from (template.c). */
struct vm_template;
const struct vm_template *vm_template_find(const void *key);
int vm_template_publish(const void *key, struct vm_code *code);
int vm_template_instantiate(struct vm_heap *heap, const struct vm_template *template, struct vm_code **code);

/* Property reads and writes through an instruction's inline cache (access.c). */
int vm_get_cached(struct vm_realm *realm, struct vm_code *code, uint32_t offset, const vm_value *base, vm_value key, vm_value *result);
int vm_set_cached(struct vm_realm *realm, struct vm_code *code, uint32_t offset, const vm_value *base, vm_value key, vm_value value, int strict);

/* Global variable reads and writes through an instruction's inline cache (access.c). */
int vm_get_global_cached(struct vm_realm *realm, struct vm_code *code, uint32_t offset, vm_value key, int for_typeof, vm_value *result);
int vm_put_global_cached(struct vm_realm *realm, struct vm_code *code, uint32_t offset, vm_value key, vm_value value, int strict);

/* A data property's definition through an instruction's inline cache (access.c). */
int vm_define_data_cached(struct vm_realm *realm, struct vm_code *code, uint32_t offset, vm_value object, vm_value key, vm_value value);

/* Bytecode functions and environments (function.c). */
extern const struct vm_cell_type vm_env_type;
extern const struct vm_cell_type vm_import_binding_type;
struct vm_function *vm_closure_create(struct vm_realm *realm, struct vm_code *code, struct vm_env *env);
vm_value *vm_env_slots(struct vm_env *env);
struct vm_import_binding *vm_import_binding_create(struct vm_heap *heap, struct vm_env *env, uint32_t slot);

/* The two makers of these on slots; what vm/core.h says of the makers holds for them. */
int vm_function_new(struct vm_realm *realm, struct vm_code *code, vm_value *result);
int vm_env_new(struct vm_heap *heap, struct vm_env *parent, uint32_t count, vm_value *result);

#ifndef VM_SLOT_API
/* The same outside slots, which a file that holds its values in slots does not have (vm/core.h). */

/* Makes the function of a checked code unit, with no environment; NULL when out of memory. */
static __inline struct vm_function *
vm_function_create(
	struct vm_realm *realm,
	struct vm_code *code)
{
	vm_value made;
	size_t mark;
	int error;

	/* The function, whose name and length come from the code, is pinned while it is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	error = vm_function_new(realm, code, &made);
	vm_pin_leave(realm->heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the function. */
	return vm_function_of(made);
}

/* Makes an environment of count slots inside another (NULL for none); NULL when out of memory. */
static __inline struct vm_env *
vm_env_create(
	struct vm_heap *heap,
	struct vm_env *parent,
	uint32_t count)
{
	vm_value made;
	size_t mark;
	int error;

	/* The environment, each slot undefined, is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_env_new(heap, parent, count, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the environment. */
	return vm_env_of(made);
}
#endif

#endif
