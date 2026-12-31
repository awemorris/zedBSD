/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compiling a function when it is first called.
 *
 * The compiler parses and analyses a whole script as it always has, but a
 * function that can be is written as a stub: a code unit that knows the
 * function's name, length, flags and where its source text is, and keeps a
 * record of the scopes around the function.  The stub's first call parses
 * the function's text again by itself (js_parse_lazy), puts back the scopes
 * around it from the record, and compiles it with the same names, slots and
 * environments the whole script's compile would have given it.
 */

#ifndef KEILAND_BROWSER_JS_LAZY_H
#define KEILAND_BROWSER_JS_LAZY_H

#include "js/compile.h"

/* The flags kept of a function in a record, after JS_EVAL_RECORD_HAS_ENV, _STRICT, _PROGRAM and _ARROW. */
#define JS_LAZY_RECORD_FIELD_INIT	0x10U
#define JS_LAZY_RECORD_STATIC_INIT	0x20U

/* Whether functions become stubs: never, where they can, or each one that can even where it is likely called at once. */
#define JS_LAZY_MODE_OFF	0
#define JS_LAZY_MODE_ON		1
#define JS_LAZY_MODE_ALL	2

/* One binding a scope record names: where the code around a stub keeps it. */
struct js_record_binding {
	/* Its name, in the record's names. */
	uint32_t name_offset;
	uint32_t name_length;
	/* The slot in the scope's environment. */
	uint32_t location;
	/* enum js_binding_kind. */
	uint16_t kind;
	/* 1 for a late parameter (struct js_binding's late). */
	uint16_t late;
};

/*
 * The record of one scope around stubs: a heap cell the stubs keep.  Its
 * bindings are those of the scope that live in an environment; parent is
 * the record of the scope around it (NULL after the program's).  depth is
 * how many functions are between the scope's function and the program (0
 * for the program's own), which tells the scopes of one function from
 * another's; function_flags are JS_EVAL_RECORD_HAS_ENV, _STRICT, _PROGRAM
 * and _ARROW and JS_LAZY_RECORD_* of that function.  The arrays are
 * malloc'd and may be NULL (a record with no bindings, or one not made
 * whole).  index is a hash table of mask + 1 entries, each the number of a
 * binding plus one (0 for empty).
 */
struct js_scope_record {
	struct vm_cell cell;
	struct js_scope_record *parent;
	uint32_t depth;
	uint32_t function_flags;
	uint32_t kind;
	uint32_t has_env;
	uint32_t count;
	uint32_t mask;
	uint32_t names_length;
	struct js_record_binding *bindings;
	uint16_t *names;
	uint32_t *index;
};

/*
 * A scope made again from a record (js_scope_restore): its names are looked
 * up in the record, and the binding a name was found as is made once, the
 * first time it is found.  chunks has one entry for each JS_LAZY_CHUNK of
 * the record's bindings, each of which holds the bindings made of them
 * (made the first time one of them is needed): a function usually names a
 * few of the thousands of bindings a script's outer function may have, and
 * its compile clears room for those few only.
 */
#define JS_LAZY_CHUNK	64U

struct js_lazy_restored {
	struct js_compiler *compiler;
	const struct js_scope_record *record;
	struct js_binding ***chunks;
};

/* Whether functions become stubs (JS_LAZY_MODE_*), from the environment unless set. */
int js_lazy_mode(void);
void js_lazy_set_mode(int mode);

/* Tells whether a function's node is written as a stub in the compile in progress. */
int js_lazy_wanted(const struct js_compiler *compiler, const struct js_node *node);

/* The flags of a stub's function that a call reads before the function is compiled. */
uint32_t js_lazy_stub_flags(const struct js_node *node);

/* Makes the stub of a function whose name is given. */
struct vm_code *js_lazy_stub(struct js_compiler *compiler, struct js_node *node, const uint16_t *name, size_t name_length);

/* Makes a record of a scope with room for count bindings and their names, kept by the compiler until the compile ends. */
struct js_scope_record *js_lazy_record_new(struct js_compiler *compiler, struct js_scope_record *parent, uint32_t count, uint32_t names_length);

/* Compiles a stub (the realm's lazy_compile). */
int js_lazy_compile(struct vm_realm *realm, struct vm_code *stub);

/* Compiles every stub inside a code unit and in the units it makes, so that its code can be compared with a whole compile's. */
int js_lazy_compile_all(struct vm_realm *realm, struct vm_code *code);

#endif
