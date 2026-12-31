/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the built-in objects (plan/ws074/design.md §12.3), shared
 * by js/builtin*.c: the helpers that make functions, constructors and
 * properties of a realm, and the installers of each group.
 *
 * A native function reads its arguments with js_argument (a missing one
 * is undefined) and finds which function it is with js_builtin_callee
 * (the realm's callee, set by the caller just before it runs, and read
 * before anything that could call another function).
 */

#ifndef KEILAND_BROWSER_JS_BUILTIN_H
#define KEILAND_BROWSER_JS_BUILTIN_H

#include "js/js.h"
#include "vm/bytecode.h"

/* The groups (builtin_*.c). */
int js_builtin_install_error(struct vm_realm *realm);
int js_builtin_install_wasm_errors(struct vm_realm *realm, struct vm_object *holder);
void js_builtin_source_origin(struct vm_realm *realm, struct vm_script_source *made);
int js_builtin_install_object(struct vm_realm *realm);
int js_builtin_install_function(struct vm_realm *realm);
int js_builtin_install_proxy(struct vm_realm *realm);
int js_builtin_install_reflect(struct vm_realm *realm);
int js_builtin_install_array(struct vm_realm *realm);
int js_builtin_install_string(struct vm_realm *realm);
int js_builtin_install_json(struct vm_realm *realm);
int js_builtin_install_boolean(struct vm_realm *realm);
int js_builtin_install_number(struct vm_realm *realm);
int js_builtin_install_math(struct vm_realm *realm);
int js_builtin_install_global(struct vm_realm *realm);
int js_builtin_install_regexp(struct vm_realm *realm);
int js_builtin_install_date(struct vm_realm *realm);
int js_builtin_install_promise(struct vm_realm *realm);
int js_builtin_install_generator(struct vm_realm *realm);
int js_builtin_install_symbol(struct vm_realm *realm);
int js_builtin_install_bigint(struct vm_realm *realm);
int js_builtin_install_typed(struct vm_realm *realm);
/* Installs Uint8Array's base64 and hex conversions on its constructor and prototype (builtin_base64.c). */
int js_builtin_install_base64(struct vm_realm *realm, vm_value constructor, vm_value prototype);
/* Throws a TypeError unless a value is a Uint8Array (not a Uint8ClampedArray; detached or not). */
int js_typed_uint8_check(struct vm_realm *realm, vm_value value);
/* Finds a Uint8Array's bytes and length, and returns 1; 0 when it is detached or out of bounds. */
int js_typed_uint8_bytes(vm_value value, unsigned char **bytes, size_t *length);
int js_typed_bytes(vm_value value, unsigned char **bytes, size_t *length);
/*
 * Makes a new ArrayBuffer of the realm holding a copy of length bytes
 * (bytes may be NULL only when length is 0), for the host's natives that
 * hand bytes to scripts (a response's body).  Returns 0 with *result, a
 * thrown RangeError (VM_THROWN) when length is above what an ArrayBuffer
 * may hold, or ENOMEM.
 */
int js_typed_buffer_from(struct vm_realm *realm, const unsigned char *bytes, size_t length, vm_value *result);
/*
 * Makes a new ArrayBuffer of the realm that owns bytes (from malloc, never
 * NULL; length may be 0), which are not copied.  Returns 0 with *result, or
 * an error with the bytes still the caller's.
 */
int js_typed_buffer_adopt(struct vm_realm *realm, unsigned char *bytes, size_t length, vm_value *result);
/*
 * Makes an ArrayBuffer of the realm over bytes that stay their owner's.
 * done(context) is called once, when the buffer's cell goes, and may run
 * inside a collection: it takes no heap.  A detach does not call it.  The
 * heap is not told of the bytes: the owner tells it.  At most 2^31 bytes
 * may be lent, twice what a buffer can own.  Returns 0 with
 * *result, or an error, after which done is never called.
 */
int js_typed_buffer_lend(struct vm_realm *realm, unsigned char *bytes, size_t length, void (*done)(void *context), void *context, vm_value *result);
/* A Float32Array over the whole of an ArrayBuffer whose length is a multiple of 4. */
int js_typed_floats_over(struct vm_realm *realm, vm_value buffer, vm_value *result);
/* The same bytes as a Uint8Array over a new ArrayBuffer of the realm, with the same results. */
int js_typed_uint8_from(struct vm_realm *realm, const unsigned char *bytes, size_t length, vm_value *result);
int js_typed_random_fill(vm_value value);
/* IEEE 754 binary16 (Float16Array, DataView's getFloat16, Math.f16round). */
double js_half_to_double(uint16_t half);
uint16_t js_double_to_half(double number);
/* Marks an ArrayBuffer (nothing for another value) so that only its owner detaches it: a script's transfer of it throws. */
void js_typed_buffer_hold(vm_value value);
/* Tells whether a value is an ArrayBuffer marked so. */
int js_typed_buffer_held(vm_value value);
void js_typed_detach(struct vm_heap *heap, vm_value value);
int js_typed_detached(vm_value value);
int js_typed_view_detached(vm_value value);
/* A typed array's own length, after which it returns 1 (0 for any other value). */
int js_typed_view_length(vm_value value, uint32_t *length);
/* The element types of typed arrays the host's own users ask for. */
enum js_typed_element { JS_TYPED_INT32, JS_TYPED_UINT32, JS_TYPED_FLOAT32 };

/* What a view holds, for the host's own users. */
enum js_typed_view { JS_VIEW_NONE, JS_VIEW_UINT8, JS_VIEW_UINT8_CLAMPED, JS_VIEW_UINT16, JS_VIEW_FLOAT32, JS_VIEW_OTHER };

/* The kind of a typed array or of a DataView (JS_VIEW_OTHER), detached or not; JS_VIEW_NONE for any other value, an ArrayBuffer too. */
enum js_typed_view js_typed_view_kind(vm_value value);

/* Gives the elements a typed array of the type reaches now (none once it is detached; *elements is never NULL then either), good until the next script or detach: 1; 0 for any other value. */
int js_typed_elements(vm_value value, enum js_typed_element type, const void **elements, size_t *count);

/* Makes a typed array of the type with a copy of count elements.  0, ENOMEM or VM_THROWN. */
int js_typed_from_elements(struct vm_realm *realm, enum js_typed_element type, const void *elements, size_t count, vm_value *result);
int js_builtin_install_iterator(struct vm_realm *realm);
int js_builtin_install_collection(struct vm_realm *realm);
/* Tells whether a value may be held weakly (CanBeHeldWeakly): an object, or a symbol that Symbol.for did not make (builtin_collection.c). */
int js_can_be_held_weakly(vm_value value);
/* The hash of a key in the one form the collections keep it in; an object's and a symbol's stays the same while it lives.  It never collects. */
uint32_t js_collection_hash(struct vm_heap *heap, vm_value key);
int js_builtin_install_weakref(struct vm_realm *realm);
int js_builtin_install_uri(struct vm_realm *realm);
int js_builtin_install_iterator_helpers(struct vm_realm *realm);
int js_builtin_install_resource(struct vm_realm *realm);

/*
 * The built-ins written in the language (Iterator and its helpers,
 * SuppressedError and the disposable stacks) are compiled and run at their
 * first use, when a script may have replaced the global object's names and
 * the built-ins' methods.  So they take what they use from an array made
 * with the realm (VM_INTRINSIC_PRIMORDIALS), whose elements are these, in
 * this order (their source texts index it by the numbers).
 */
enum js_primordial {
	JS_PRIMORDIAL_CALL,			/* Function.prototype.call */
	JS_PRIMORDIAL_BIND,			/* Function.prototype.bind */
	JS_PRIMORDIAL_WEAK_MAP,			/* WeakMap */
	JS_PRIMORDIAL_WEAK_MAP_GET,		/* WeakMap.prototype.get */
	JS_PRIMORDIAL_WEAK_MAP_SET,		/* WeakMap.prototype.set */
	JS_PRIMORDIAL_CREATE,			/* Object.create */
	JS_PRIMORDIAL_DEFINE_PROPERTY,		/* Object.defineProperty */
	JS_PRIMORDIAL_GET_PROTOTYPE_OF,		/* Object.getPrototypeOf */
	JS_PRIMORDIAL_GET_OWN_PROPERTY_DESCRIPTOR,	/* Object.getOwnPropertyDescriptor */
	JS_PRIMORDIAL_SET_PROTOTYPE_OF,		/* Object.setPrototypeOf */
	JS_PRIMORDIAL_OBJECT_PROTOTYPE,		/* Object.prototype */
	JS_PRIMORDIAL_CONSTRUCT,		/* Reflect.construct */
	JS_PRIMORDIAL_PROMISE,			/* Promise */
	JS_PRIMORDIAL_PROMISE_REJECT,		/* Promise.reject */
	JS_PRIMORDIAL_PROMISE_RESOLVE,		/* Promise.resolve */
	JS_PRIMORDIAL_TYPE_ERROR,		/* TypeError */
	JS_PRIMORDIAL_RANGE_ERROR,		/* RangeError */
	JS_PRIMORDIAL_REFERENCE_ERROR,		/* ReferenceError */
	JS_PRIMORDIAL_ERROR,			/* Error */
	JS_PRIMORDIAL_STRING,			/* String */
	JS_PRIMORDIAL_ITERATOR_PROTOTYPE,	/* %IteratorPrototype% */
	JS_PRIMORDIAL_SYMBOL_ITERATOR,		/* Symbol.iterator */
	JS_PRIMORDIAL_SYMBOL_TO_STRING_TAG,	/* Symbol.toStringTag */
	JS_PRIMORDIAL_SYMBOL_DISPOSE,		/* Symbol.dispose */
	JS_PRIMORDIAL_SYMBOL_ASYNC_DISPOSE,	/* Symbol.asyncDispose */
	JS_PRIMORDIAL_APPLY,			/* Reflect.apply */
	JS_PRIMORDIAL_CALL_UNCURRIED,		/* Function.prototype.call bound to itself: call(f, this, ...arguments) */
	JS_PRIMORDIAL_PROMISE_REJECT_BOUND,	/* Promise.reject bound to Promise */
	JS_PRIMORDIAL_PROMISE_RESOLVE_BOUND,	/* Promise.resolve bound to Promise */
	JS_PRIMORDIAL_HELPER_NEXT,		/* %IteratorHelperPrototype%.next, a native that runs the part's */
	JS_PRIMORDIAL_HELPER_RETURN,		/* %IteratorHelperPrototype%.return, likewise */
	JS_PRIMORDIAL_PROXY,			/* Proxy */
	JS_PRIMORDIAL_REFLECT_GET,		/* Reflect.get */
	JS_PRIMORDIAL_REFLECT_SET,		/* Reflect.set */
	JS_PRIMORDIAL_REFLECT_HAS,		/* Reflect.has */
	JS_PRIMORDIAL_REFLECT_OWN_KEYS,		/* Reflect.ownKeys */
	JS_PRIMORDIAL_REFLECT_DELETE_PROPERTY,	/* Reflect.deleteProperty */
	JS_PRIMORDIAL_REFLECT_DEFINE_PROPERTY,	/* Reflect.defineProperty */
	JS_PRIMORDIAL_NUMBER_TO_PRECISION,	/* Number.prototype.toPrecision */
	JS_PRIMORDIALS
};

/* The values of the global object's names the built-ins written in the language make (JS_BUILTIN_LAZY_*). */
int js_builtin_iterator_make(struct vm_realm *realm, vm_value *value);
/* The natives %IteratorHelperPrototype%'s next and return are, made with the realm (JS_PRIMORDIAL_HELPER_*). */
int js_builtin_iterator_helper_natives(struct vm_realm *realm, vm_value *next, vm_value *return_value);
int js_builtin_resource_make(struct vm_realm *realm, uint32_t number, vm_value *value);
/* The values a part written in the language makes in a realm, at its first use, and one of them. */
int js_builtin_part(struct vm_realm *realm, int which, const char *source, size_t size, struct vm_object **part);
int js_builtin_part_value(struct vm_object *part, uint32_t index, vm_value *value);

/* Symbols (builtin_symbol.c). */
int js_builtin_symbol_value(struct vm_realm *realm, struct vm_object *object, int which, vm_value value, uint32_t attributes);
int js_builtin_tag(struct vm_realm *realm, struct vm_object *object, const char *tag);
int js_symbol_descriptive_string(struct vm_realm *realm, struct vm_symbol *symbol, vm_value *result);
int js_builtin_species(struct vm_realm *realm, struct vm_object *constructor);
int js_builtin_install_tags(struct vm_realm *realm);

/* Iterators (builtin_iterator.c) and the collections they walk (builtin_collection.c). */
#define JS_ITERATE_KEYS		0U
#define JS_ITERATE_VALUES	1U
#define JS_ITERATE_ENTRIES	2U
#define JS_ITERATOR_ARRAY	0U
#define JS_ITERATOR_STRING	1U
#define JS_ITERATOR_MAP		2U
#define JS_ITERATOR_SET		3U
#define JS_ITERATOR_REGEXP_STRING	4U
#define JS_MATCH_ALL_GLOBAL	1U
#define JS_MATCH_ALL_UNICODE	2U
int js_iterator_create(struct vm_realm *realm, uint32_t family, vm_value source, uint32_t kind, vm_value *result);
int js_iterator_result(struct vm_realm *realm, vm_value value, int done, vm_value *result);
int js_iterator_create_regexp_string(struct vm_realm *realm, vm_value regexp, struct vm_string *string, uint32_t kind, vm_value *result);
int js_collection_step(vm_value collection, uint32_t *index, vm_value *key, vm_value *value);

/* RegExp's algorithms (builtin_regexp.c): String.prototype's methods call RegExp.prototype's by their symbols, not through these. */
int js_regexp_is(vm_value value);
int js_regexp_is_regexp(struct vm_realm *realm, vm_value value, int *is_regexp);
int js_regexp_match_all_step(struct vm_realm *realm, vm_value regexp, struct vm_string *string, uint32_t kind, vm_value *result);
int js_regexp_create(struct vm_realm *realm, vm_value pattern, vm_value flags, vm_value *result);
/* RegExpBuiltinExec: the exec of a regular expression on a string, without looking at any property a script could have replaced but lastIndex. */
int js_regexp_exec(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
int js_regexp_symbol_match(struct vm_realm *realm, vm_value regexp, struct vm_string *string, vm_value *result);
int js_regexp_symbol_replace(struct vm_realm *realm, vm_value regexp, struct vm_string *string, vm_value replace_value, vm_value *result);
int js_regexp_symbol_search(struct vm_realm *realm, vm_value regexp, struct vm_string *string, vm_value *result);
int js_regexp_symbol_split(struct vm_realm *realm, vm_value regexp, struct vm_string *string, vm_value limit, vm_value *result);
int js_regexp_substitution(struct vm_realm *realm, struct vm_string *matched, struct vm_string *string, size_t position, const vm_value *captures, uint32_t capture_count, vm_value named, struct vm_string *replacement, vm_value *result);

/* Evaluating source text for eval and the Function constructor (builtin_global.c). */
int js_builtin_evaluate(struct vm_realm *realm, const struct vm_string *source, int strict, vm_value *result);
int js_builtin_evaluate_dynamic(struct vm_realm *realm, const struct vm_string *source, int strict, vm_value *result);
int js_builtin_evaluate_keep(struct vm_realm *realm, const void *key, const struct vm_string *source, int strict, vm_value *result);
int js_builtin_run_kept(struct vm_realm *realm, const void *key, vm_value *result);
int js_builtin_evaluate_static(struct vm_realm *realm, const void *key, const char *text, size_t size, int strict, vm_value *result);
int js_builtin_evaluate_part(struct vm_realm *realm, const void *key, const char *text, size_t size, vm_value *result);

#endif
