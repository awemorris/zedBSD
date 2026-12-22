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
struct vm_string *js_function_name(struct vm_realm *realm, struct vm_function *function);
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
int js_typed_bytes(vm_value value, unsigned char **bytes, size_t *length);
/*
 * Makes a new ArrayBuffer of the realm holding a copy of length bytes
 * (bytes may be NULL only when length is 0), for the host's natives that
 * hand bytes to scripts (a response's body).  Returns 0 with *result, a
 * thrown RangeError (VM_THROWN) when length is above what an ArrayBuffer
 * may hold, or ENOMEM.
 */
int js_typed_buffer_from(struct vm_realm *realm, const unsigned char *bytes, size_t length, vm_value *result);
int js_typed_random_fill(vm_value value);
void js_typed_detach(vm_value value);
int js_typed_detached(vm_value value);
int js_typed_view_detached(vm_value value);
int js_builtin_install_iterator(struct vm_realm *realm);
int js_builtin_install_collection(struct vm_realm *realm);
int js_builtin_install_uri(struct vm_realm *realm);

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

#endif
