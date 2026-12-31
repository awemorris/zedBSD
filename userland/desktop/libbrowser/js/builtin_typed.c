/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ArrayBuffer, the typed arrays and DataView (ws074-p230).
 *
 * An ArrayBuffer object holds a byte buffer cell (a fixed size, freed with
 * the cell).  A typed array is an ordinary object with native property
 * operations for its indices and a view cell (the buffer, an offset, a
 * length and the element type) as its internal value.  The methods that
 * are the same for every element type live on %TypedArray%.prototype; the
 * ones that only walk elements are written in the page's own language
 * (typed_prelude), over the array's own length.
 */

#include "js/builtin.h"
#include "base/os-system.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The element types, in the order of the per-type intrinsics. */
enum typed_type {
	TYPED_INT8,
	TYPED_UINT8,
	TYPED_UINT8_CLAMPED,
	TYPED_INT16,
	TYPED_UINT16,
	TYPED_INT32,
	TYPED_UINT32,
	TYPED_FLOAT32,
	TYPED_FLOAT64,
	TYPED_BIGINT64,
	TYPED_BIGUINT64,
	TYPED_FLOAT16,
	TYPED_TYPES
};

/* The names of the element types. */
static const char *const typed_names[TYPED_TYPES] = {
	"Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array",
	"Uint32Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array", "Float16Array"};

/* The bytes of an element of each type. */
static const unsigned typed_sizes[TYPED_TYPES] = {1, 1, 1, 2, 2, 4, 4, 4, 8, 8, 8, 2};

/* The element type of each of the host's element types (enum js_typed_element), constant for the life of the program. */
static const uint32_t typed_host_types[] = {TYPED_INT32, TYPED_UINT32, TYPED_FLOAT32};

/* What a typed array that reaches nothing is read from: never NULL, and nothing is read. */
static const uint32_t typed_no_elements = 0U;

/* The most bytes a buffer that owns its bytes holds. */
#define TYPED_BYTES_MAX	(1UL << 30)

/* The most bytes a buffer over lent bytes holds, and the largest offset or length a view takes over one. */
#define TYPED_LENT_MAX	(1UL << 31)

/* The least bytes a detached buffer gives up at once (js_typed_detach); fewer go with its cell. */
#define TYPED_LATER_MIN	(64U * 1024U)

/* A byte buffer: the bytes follow in their own allocation, or are lent by their owner. */
struct typed_buffer {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
#endif
	size_t length;
	/* The most bytes a resizable buffer may grow to (its length for a fixed-length one); data holds this many. */
	size_t max_length;
#if VM_HEAP_NEW
	/* The external bytes currently accounted for in the heap for this buffer. */
	size_t tracked_bytes;
#endif
	/* The bytes, freed with the cell unless lent; or typed_no_bytes, once a detached buffer gave them up. */
	unsigned char *data;
	/* A buffer over lent bytes (js_typed_buffer_lend): called once when the cell goes; NULL for one that owns its bytes. */
	void (*done)(void *context);
	void *done_context;
	/* Transferred to another agent: it has no bytes; its views reach none either (their length reads as 0). */
	int detached;
	/* Made with a maxByteLength: resize changes its length (data never moves). */
	int resizable;
	/* Only its owner may detach it: scripts cannot transfer it (js_typed_buffer_hold). */
	int held;
};

/* A typed array's view of a buffer. */
struct typed_view {
	struct vm_cell cell;
	vm_value buffer_object;
	struct typed_buffer *buffer;
	uint32_t offset;
	uint32_t length;
	uint32_t type;
	uint32_t flags;
	struct vm_realm *realm;
};

/* Reads a value as the typed_view it is, until the next call that may collect. */
static __inline struct typed_view *
typed_view_cast(
	vm_value value)
{
	/* The caller knows the kind; the address is not kept. */
	return (struct typed_view *)(void *)vm_value_as_cell(value);
}

/* A view made over a resizable buffer without a length: its length follows the buffer's. */
#define TYPED_VIEW_TRACKING	1U

/*
 * Where the data of a detached buffer that gave its bytes up points.
 *
 * It stands for no bytes: the views still add their offsets to it, but their
 * length is 0, so nothing is read or written there.  All threads share it.
 */
static unsigned char typed_no_bytes[1];

static void typed_view_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void typed_buffer_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t typed_buffer_external(const struct vm_native *native);

/* A buffer body dies with its ArrayBuffer object and accounts for its external bytes. */
static const struct vm_native_class typed_buffer_class = {
	{ "buffer", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	typed_buffer_finalize_native,
	typed_buffer_external,
	VM_NATIVE_OWNED
};
#else
static void typed_buffer_finalize(struct vm_heap *heap, struct vm_cell *cell);

/* A buffer is made old and never moved: a view keeps its address (view->buffer) besides the object that holds it. */
static const struct vm_cell_type typed_buffer_type = {"buffer", NULL, typed_buffer_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF};
#endif
static const struct vm_cell_type typed_view_type = {"typed-view", typed_view_trace, NULL, 0};

static int typed_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int typed_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int typed_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int typed_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int typed_get_index(struct vm_object *object, uint32_t index, vm_value *value);
static int typed_put_index(struct vm_object *object, uint32_t index, vm_value value);
static int typed_make_buffer(struct vm_realm *realm, size_t length, struct vm_object *prototype, vm_value *result);
static int typed_alloc_buffer(struct vm_realm *realm, size_t length, size_t max_length, int resizable, struct vm_object *prototype, vm_value *result);
static int typed_own_buffer(struct vm_realm *realm, unsigned char *data, size_t length, size_t max_length, int resizable, struct vm_object *prototype, vm_value *result);
static int typed_hold_bytes(struct vm_realm *realm, unsigned char *data, size_t length, size_t max_length, int resizable, void (*done)(void *context), void *done_context, struct vm_object *prototype, vm_value *result);

static const struct vm_native_operations typed_operations = {
	typed_get_own, typed_own_keys, typed_define, typed_delete, NULL, typed_get_index, typed_put_index};

/*
 * The page-language half of %TypedArray%.prototype (the walks over elements and the static makers).
 * Each function is an object literal's method, so that, like a native built-in, it is no constructor
 * and has no prototype property.
 */
static const char typed_prelude[] =
	"(function (P, T, A, S, C, N) {\n"
	"  var AP = Array.prototype;\n"
	"  function def(o, name, f) { Object.defineProperty(o, name, { value: f, writable: true, configurable: true, enumerable: false }); }\n"
	"  function named(f, name) { Object.defineProperty(f, 'name', { value: name, configurable: true }); return f; }\n"
	"  var lengthOf = Object.getOwnPropertyDescriptor(P, 'length').get;\n"
	"  var apply = Function.prototype.call.bind(Function.prototype.apply);\n"
	"  var sortA = AP.sort, string = String;\n"
	"  function callable(f) { if (typeof f !== 'function') throw new TypeError('callbackfn is not a function'); }\n"
	/* The array's own length (never its length property), after validating it. */
	"  function len(o) { A(o); return apply(lengthOf, o, []); }\n"
	"  function toInt(v) { v = +v; return v === 1 / 0 || v === -1 / 0 ? v : v - v % 1 || 0; }\n"
	"  function str(v) { if (typeof v === 'symbol') throw new TypeError('Cannot convert a Symbol value to a string'); return string(v); }\n"
	"  var reverse = { reverse() {\n"
	"    var n = len(this), lo = 0, hi = n - 1, t;\n"
	"    for (; lo < hi; lo++, hi--) { t = this[lo]; this[lo] = this[hi]; this[hi] = t; }\n"
	"    return this;\n"
	"  } }.reverse;\n"
	"  def(P, 'reverse', reverse);\n"
	"  function finder(name, back, index) {\n"
	"    def(P, name, named({ m(f) {\n"
	"      var n = len(this), t = arguments[1], k = back ? n - 1 : 0, v;\n"
	"      callable(f);\n"
	"      for (; back ? k >= 0 : k < n; k += back ? -1 : 1) { v = this[k]; if (apply(f, t, [v, k, this])) return index ? k : v; }\n"
	"      return index ? -1 : undefined;\n"
	"    } }.m, name));\n"
	"  }\n"
	"  finder('find', 0, 0); finder('findIndex', 0, 1); finder('findLast', 1, 0); finder('findLastIndex', 1, 1);\n"
	"  def(P, 'at', { at(i) { var n = len(this), k = toInt(i); k = k < 0 ? n + k : k; return k >= 0 && k < n ? this[k] : undefined; } }.at);\n"
	"  def(P, 'toLocaleString', { toLocaleString() {\n"
	"    var n = len(this), r = '', k, v;\n"
	"    for (k = 0; k < n; k++) { v = this[k]; r += (k > 0 ? ',' : '') + (v == null ? '' : str(v.toLocaleString())); }\n"
	"    return r;\n"
	"  } }.toLocaleString);\n"
	"  def(P, 'forEach', { forEach(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), t = arguments[1], i;\n"
	"    callable(f);\n"
	"    if (t === undefined) for (i = 0; i < n; i++) f(this[i], i, this);\n"
	"    else for (i = 0; i < n; i++) apply(f, t, [this[i], i, this]);\n"
	"  } }.forEach);\n"
	"  def(P, 'every', { every(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), t = arguments[1], i;\n"
	"    callable(f);\n"
	"    if (t === undefined) { for (i = 0; i < n; i++) if (!f(this[i], i, this)) return false; }\n"
	"    else for (i = 0; i < n; i++) if (!apply(f, t, [this[i], i, this])) return false;\n"
	"    return true;\n"
	"  } }.every);\n"
	"  def(P, 'some', { some(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), t = arguments[1], i;\n"
	"    callable(f);\n"
	"    if (t === undefined) { for (i = 0; i < n; i++) if (f(this[i], i, this)) return true; }\n"
	"    else for (i = 0; i < n; i++) if (apply(f, t, [this[i], i, this])) return true;\n"
	"    return false;\n"
	"  } }.some);\n"
	"  def(P, 'reduce', { reduce(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), i = 0, acc;\n"
	"    callable(f);\n"
	"    if (arguments.length > 1) acc = arguments[1];\n"
	"    else if (n === 0) throw new TypeError('Reduce of empty array with no initial value');\n"
	"    else { acc = this[0]; i = 1; }\n"
	"    for (; i < n; i++) acc = f(acc, this[i], i, this);\n"
	"    return acc;\n"
	"  } }.reduce);\n"
	"  def(P, 'reduceRight', { reduceRight(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), i = n - 1, acc;\n"
	"    callable(f);\n"
	"    if (arguments.length > 1) acc = arguments[1];\n"
	"    else if (n === 0) throw new TypeError('Reduce of empty array with no initial value');\n"
	"    else { acc = this[i]; i--; }\n"
	"    for (; i >= 0; i--) acc = f(acc, this[i], i, this);\n"
	"    return acc;\n"
	"  } }.reduceRight);\n"
	"  def(P, 'map', { map(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), thisArg = arguments[1], r, i;\n"
	"    callable(f);\n"
	"    r = S(this, n);\n"
	"    if (thisArg === undefined) for (i = 0; i < n; i++) r[i] = f(this[i], i, this);\n"
	"    else for (i = 0; i < n; i++) r[i] = apply(f, thisArg, [this[i], i, this]);\n"
	"    return r;\n"
	"  } }.map);\n"
	"  def(P, 'filter', { filter(f) {\n"
	"    A(this);\n"
	"    var n = apply(lengthOf, this, []), thisArg = arguments[1], kept = [], i, v, r;\n"
	"    callable(f);\n"
	"    for (i = 0; i < n; i++) {\n"
	"      v = this[i];\n"
	"      if (thisArg === undefined ? f(v, i, this) : apply(f, thisArg, [v, i, this])) kept[kept.length] = v;\n"
	"    }\n"
	"    r = S(this, kept.length);\n"
	"    for (i = 0; i < kept.length; i++) r[i] = kept[i];\n"
	"    return r;\n"
	"  } }.filter);\n"
	"  function comparer(f) { if (f !== undefined && typeof f !== 'function') throw new TypeError('The comparison function must be either a function or undefined'); }\n"
	"  var sort = { sort(cmp) {\n"
	"    comparer(cmp);\n"
	/* No comparator: the default order, natively (no page code runs, so in place). */
	"    if (cmp === undefined) return N(this);\n"
	"    var n = len(this), a = [], i;\n"
	"    for (i = 0; i < n; i++) a[i] = this[i];\n"
	"    apply(sortA, a, [cmp]);\n"
	"    for (i = 0; i < n; i++) this[i] = a[i];\n"
	"    return this;\n"
	"  } }.sort;\n"
	"  def(P, 'sort', sort);\n"
	"  def(P, 'toSorted', { toSorted(cmp) { comparer(cmp); A(this); return apply(sort, C(this), [cmp]); } }.toSorted);\n"
	"  def(P, 'toReversed', { toReversed() { A(this); return apply(reverse, C(this), []); } }.toReversed);\n"
	"  def(P, 'toString', AP.toString);\n"
	/* TypedArrayCreateFromConstructor: the constructor must make a usable typed array of at least n elements. */
	"  function create(C, n) { var r = new C(n); if (len(r) < n) throw new TypeError('The constructor made a typed array that is too short'); return r; }\n"
	"  def(T, 'of', { of() { var n = arguments.length, r = create(this, n), i; for (i = 0; i < n; i++) r[i] = arguments[i]; return r; } }.of);\n"
	/* An iterable is listed by Array.from through a holder whose iterator method is the one read from the source (read once). */
	"  var arrayFrom = Array.from, iteratorKey = Symbol.iterator, object = Object;\n"
	"  def(T, 'from', { from(source) {\n"
	"    var C = this, f = arguments[1], t = arguments[2], using, holder, list, n, r, i, v;\n"
	"    if (f !== undefined) callable(f);\n"
	"    using = source[iteratorKey];\n"
	"    if (using !== undefined && using !== null) {\n"
	"      callable(using);\n"
	"      holder = {}; holder[iteratorKey] = function () { return apply(using, source, []); };\n"
	"      list = apply(arrayFrom, undefined, [holder]);\n"
	"      n = list.length; r = create(C, n);\n"
	"      for (i = 0; i < n; i++) r[i] = f === undefined ? list[i] : apply(f, t, [list[i], i]);\n"
	"      return r;\n"
	"    }\n"
	"    list = object(source); n = toInt(list.length); n = n < 0 ? 0 : n > 9007199254740991 ? 9007199254740991 : n; r = create(C, n);\n"
	"    for (i = 0; i < n; i++) { v = list[i]; r[i] = f === undefined ? v : apply(f, t, [v, i]); }\n"
	"    return r;\n"
	"  } }.from);\n"
	"})";

/*
 * WeakRef and FinalizationRegistry: the target is held strongly (nothing is collected early, so a deref never fails).
 * Their prototype's functions are methods, no constructors.
 */
static const char typed_weak_prelude[] =
	"(function (g, brand) {\n"
	"  function def(o, name, f) { Object.defineProperty(o, name, { value: f, writable: true, configurable: true, enumerable: false }); }\n"
	"  // A WeakRef keeps its target in a private field that Slot adds to the object, so no script sees it as a property.\n"
	"  class Given { constructor(object) { return object; } }\n"
	"  class Slot extends Given {\n"
	"    #target;\n"
	"    constructor(object, target) { super(object); this.#target = target; }\n"
	"    static read(object) { return object.#target; }\n"
	"  }\n"
	"  function WeakRef(target) {\n"
	"    if (!new.target) throw new TypeError(\"Constructor WeakRef requires 'new'\");\n"
	"    if ((typeof target !== 'object' && typeof target !== 'function') || target === null) throw new TypeError('WeakRef: invalid target');\n"
	"    new Slot(this, target);\n"
	"    brand(this, 'WeakRef');\n"
	"  }\n"
	"  def(WeakRef.prototype, 'deref', { deref() { return Slot.read(this); } }.deref);\n"
	"  Object.defineProperty(WeakRef.prototype, Symbol.toStringTag, { value: 'WeakRef', configurable: true });\n"
	"  function FinalizationRegistry(cleanup) {\n"
	"    if (!new.target) throw new TypeError(\"Constructor FinalizationRegistry requires 'new'\");\n"
	"    if (typeof cleanup !== 'function') throw new TypeError('FinalizationRegistry: cleanup must be callable');\n"
	"    brand(this, 'FinalizationRegistry');\n"
	"  }\n"
	"  def(FinalizationRegistry.prototype, 'register', { register(target, heldValue) {} }.register);\n"
	"  def(FinalizationRegistry.prototype, 'unregister', { unregister(token) { return false; } }.unregister);\n"
	"  Object.defineProperty(FinalizationRegistry.prototype, Symbol.toStringTag, { value: 'FinalizationRegistry', configurable: true });\n"
	"  Object.defineProperty(WeakRef, 'prototype', { writable: false });\n"
	"  Object.defineProperty(FinalizationRegistry, 'prototype', { writable: false });\n"
	"  def(g, 'WeakRef', WeakRef);\n"
	"  def(g, 'FinalizationRegistry', FinalizationRegistry);\n"
	"})";

static int typed_weak_brand(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

static int typed_numeric_index(const struct typed_view *view, vm_value key, int *canonical, int *valid, uint32_t *index);
static struct vm_object *typed_type_prototype(struct vm_realm *realm, int type);
static int typed_convert(struct vm_realm *realm, int type, vm_value value, double *number, uint64_t *big);
static int typed_set_from_typed(struct vm_realm *realm, const struct typed_view *view, uint32_t offset, const struct typed_view *source, uint32_t total);
static int typed_make_view(struct vm_realm *realm, int type, struct vm_object *prototype, vm_value buffer_object, uint32_t offset, uint32_t length, int data_view, uint32_t flags, vm_value *result);
static double typed_load_float(const unsigned char *bytes, int type);

/* Marks a view's buffer object and managed realm. */
static void
typed_view_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct typed_view *view;

	/* Visits the view's buffer object and, when heap-managed, its realm. */
	view = (struct typed_view *)cell;
	vm_visit_value(visitor, &view->buffer_object);
	if (view->realm != NULL && view->realm->managed)
		vm_visit_fixed(visitor, &view->realm->cell);
}

#if VM_HEAP_NEW
/* Frees a dead buffer body's bytes, or tells their owner, and releases any external bytes still charged to the heap. */
static void
typed_buffer_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct typed_buffer *buffer;

	/* Lent bytes stay their owner's, who is told once; owned ones go unless detach handed them off. */
	buffer = (struct typed_buffer *)native;
	if (buffer->done != NULL) {
		buffer->done(buffer->done_context);
		buffer->done = NULL;
		buffer->data = NULL;
	} else if (buffer->data != NULL && buffer->data != typed_no_bytes) {
		free(buffer->data);
		buffer->data = NULL;
	}

	/* Subtracts the exact external bytes still charged to this buffer. */
	if (buffer->tracked_bytes != 0U) {
		vm_heap_external(heap, -(ptrdiff_t)buffer->tracked_bytes);
		buffer->tracked_bytes = 0U;
	}
}

/* Reports the external bytes this buffer body currently owns outside the heap. */
static size_t
typed_buffer_external(
	const struct vm_native *native)
{
	const struct typed_buffer *buffer;

	/* Reads the tracked external byte count without modifying heap state. */
	buffer = (const struct typed_buffer *)native;
	return buffer->tracked_bytes;
}
#else
/* Frees a buffer's bytes, unless it gave them up when it was detached; lent ones are their owner's, who is told. */
static void
typed_buffer_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct typed_buffer *buffer;

	/* The owner of lent bytes is told once; the heap was never told of them. */
	buffer = (struct typed_buffer *)cell;
	if (buffer->done != NULL) {
		buffer->done(buffer->done_context);
		buffer->done = NULL;
		return;
	}

	/* A buffer that gave its bytes up, or got none when it was made, has none. */
	if (buffer->data == NULL || buffer->data == typed_no_bytes)
		return;

	/* The bytes, which the heap was told of when they were made. */
	free(buffer->data);
	vm_heap_external(heap, -(ptrdiff_t)buffer->max_length);
}
#endif

/* The number a binary16 value (IEEE 754 half precision) stands for. */
double
js_half_to_double(
	uint16_t half)
{
	double magnitude;
	unsigned exponent;
	unsigned fraction;

	exponent = (half >> 10) & 0x1FU;
	fraction = half & 0x3FFU;
	if (exponent == 0U)
		magnitude = ldexp((double)fraction, -24);
	else if (exponent == 31U)
		magnitude = fraction != 0U ? NAN : INFINITY;
	else
		magnitude = ldexp((double)(fraction | 0x400U), (int)exponent - 25);
	return (half & 0x8000U) != 0U ? -magnitude : magnitude;
}

/* The binary16 value nearest a number (ties to the even mantissa), rounded from the number itself and not through a float. */
uint16_t
js_double_to_half(
	double number)
{
	double fraction;
	double mantissa;
	uint16_t sign;
	int exponent;

	if (number != number)
		return 0x7E00U;
	sign = signbit(number) ? 0x8000U : 0U;
	number = fabs(number);

	/* 65520 is half way from the largest finite value to the next step: it rounds to the even one, infinity. */
	if (number >= 65520.0)
		return (uint16_t)(sign | 0x7C00U);

	/* Below the smallest normal value the steps are all 2^-24 apart (a result of 1024 is the smallest normal value itself). */
	if (number < 6.103515625e-05)
		return (uint16_t)(sign | (uint16_t)nearbyint(ldexp(number, 24)));

	/* Normal: eleven bits of mantissa, which may round up into the next binade. */
	fraction = frexp(number, &exponent);
	mantissa = nearbyint(ldexp(fraction, 11));
	exponent--;
	if (mantissa >= 2048.0) {
		mantissa = 1024.0;
		exponent++;
	}
	if (exponent > 15)
		return (uint16_t)(sign | 0x7C00U);
	return (uint16_t)(sign | (uint16_t)((exponent + 15) << 10) | (uint16_t)((unsigned)mantissa - 1024U));
}

/* Reads an element of a type from bytes. */
static int
typed_load(
	struct vm_heap *heap,
	const unsigned char *bytes,
	int type,
	vm_value *value)
{
	int8_t i8;
	int16_t i16;
	uint16_t u16;
	int32_t i32;
	uint32_t u32;
	uint64_t u64;
	float f32;
	double f64;

	switch (type) {
	case TYPED_INT8:
		i8 = (int8_t)bytes[0];
		*value = vm_value_int32(i8);
		return 0;
	case TYPED_UINT8:
	case TYPED_UINT8_CLAMPED:
		*value = vm_value_int32(bytes[0]);
		return 0;
	case TYPED_INT16:
		memcpy(&i16, bytes, 2);
		*value = vm_value_int32(i16);
		return 0;
	case TYPED_UINT16:
		memcpy(&u16, bytes, 2);
		*value = vm_value_int32(u16);
		return 0;
	case TYPED_INT32:
		memcpy(&i32, bytes, 4);
		*value = vm_value_int32(i32);
		return 0;
	case TYPED_UINT32:
		memcpy(&u32, bytes, 4);
		*value = vm_value_number((double)u32);
		return 0;
	case TYPED_FLOAT32:
		memcpy(&f32, bytes, 4);
		*value = vm_value_number((double)f32);
		return 0;
	case TYPED_FLOAT64:
		memcpy(&f64, bytes, 8);
		*value = vm_value_number(f64);
		return 0;
	case TYPED_FLOAT16:
		memcpy(&u16, bytes, 2);
		*value = vm_value_number(js_half_to_double(u16));
		return 0;
	case TYPED_BIGINT64:
		memcpy(&u64, bytes, 8);
		return vm_bigint_from_int64(heap, (int64_t)u64, value);
	default:
		memcpy(&u64, bytes, 8);
		return vm_bigint_from_uint64(heap, u64, value);
	}
}

/* Wraps a number to the low bits of an integer type (ToInt32's wrap). */
static uint32_t
typed_wrap(
	double number)
{
	double wrapped;

	if (number != number || isinf(number))
		return 0U;
	wrapped = fmod(trunc(number), 4294967296.0);
	if (wrapped < 0.0)
		wrapped += 4294967296.0;
	return (uint32_t)wrapped;
}

/* Converts a value to what an element of a type stores (numbers, or BigInts for the 64-bit types). */
static int
typed_convert(
	struct vm_realm *realm,
	int type,
	vm_value value,
	double *number,
	uint64_t *big)
{
	struct vm_bigint *bigint;
	vm_value converted;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &converted);

	/* Content type selects the language conversion, independently of element width or signedness. */
	*number = 0.0;
	*big = 0;
	if (type == TYPED_BIGINT64 || type == TYPED_BIGUINT64) {
		status = vm_to_bigint(realm, value, &converted);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		bigint = vm_value_as_bigint(converted);
		*big = vm_bigint_to_uint64(bigint);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Number content rejects BigInt and Symbol while honoring object conversion in the owning realm. */
	status = vm_to_number(realm, value, number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: native storage receives scalar Number or modulo-64-bit BigInt content. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes a converted element into bytes. */
static void
typed_store(
	int type,
	unsigned char *bytes,
	double number,
	uint64_t big)
{
	uint32_t wrapped;
	uint16_t u16;
	float f32;

	switch (type) {
	case TYPED_INT8:
	case TYPED_UINT8:
		bytes[0] = (unsigned char)typed_wrap(number);
		break;
	case TYPED_UINT8_CLAMPED:
		if (number != number || number <= 0.0)
			bytes[0] = 0;
		else if (number >= 255.0)
			bytes[0] = 255;
		else
			bytes[0] = (unsigned char)nearbyint(number);
		break;
	case TYPED_INT16:
	case TYPED_UINT16:
		u16 = (uint16_t)typed_wrap(number);
		memcpy(bytes, &u16, 2);
		break;
	case TYPED_INT32:
	case TYPED_UINT32:
		wrapped = typed_wrap(number);
		memcpy(bytes, &wrapped, 4);
		break;
	case TYPED_FLOAT32:
		f32 = (float)number;
		memcpy(bytes, &f32, 4);
		break;
	case TYPED_FLOAT64:
		memcpy(bytes, &number, 8);
		break;
	case TYPED_FLOAT16:
		u16 = js_double_to_half(number);
		memcpy(bytes, &u16, 2);
		break;
	default:
		memcpy(bytes, &big, 8);
		break;
	}
}

/* Tells whether a view reaches past its buffer: the buffer was detached or shrank below the view (IsTypedArrayOutOfBounds, IsViewOutOfBounds). */
static int
typed_view_out_of_bounds(
	const struct typed_view *view)
{
	const struct typed_buffer *buffer;

	buffer = view->buffer;
	if (buffer->detached)
		return 1;
	if ((size_t)view->offset > buffer->length)
		return 1;
	if (view->flags & TYPED_VIEW_TRACKING)
		return 0;
	return (size_t)view->offset + (size_t)view->length * typed_sizes[view->type] > buffer->length;
}

/* The elements (a DataView: the bytes) a view reaches now: none once it is out of bounds, what the buffer holds past the offset when it tracks it. */
static uint32_t
typed_view_length(
	const struct typed_view *view)
{
	if (typed_view_out_of_bounds(view))
		return 0U;
	if (view->flags & TYPED_VIEW_TRACKING)
		return (uint32_t)((view->buffer->length - view->offset) / typed_sizes[view->type]);
	return view->length;
}

/* The address of the first byte a view reaches; for one that reaches none its buffer's, which may be too short for the offset. */
static unsigned char *
typed_view_bytes(
	const struct typed_view *view)
{
	uint32_t length;

	/* The offset is inside the bytes only when the view reaches some. */
	length = typed_view_length(view);
	if (length == 0U)
		return view->buffer->data;
	return view->buffer->data + view->offset;
}

/* Reports the view an object holds when it is a typed array. */
static struct typed_view *
typed_view_of(
	vm_value value)
{
	struct vm_object *object;

	if (!vm_value_is_object(value))
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_TYPED_ARRAY)
		return NULL;
	return (struct typed_view *)vm_value_as_cell(object->internal);
}

/* Reports the buffer an object holds when it is an ArrayBuffer. */
static struct typed_buffer *
typed_buffer_of(
	vm_value value)
{
#if VM_HEAP_NEW
	return (struct typed_buffer *)vm_native_of(value, &typed_buffer_class);
#else
	struct vm_object *object;

	if (!vm_value_is_object(value))
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_ARRAY_BUFFER)
		return NULL;
	return (struct typed_buffer *)vm_value_as_cell(object->internal);
#endif
}

/*
 * Detaches an ArrayBuffer transferred with a message (nothing for another
 * value, or for one that is detached): its byteLength is 0 from now on.
 *
 * The views read their reach through typed_view_length, so they reach
 * nothing from now on.  The bytes are freed at the end of the round and not
 * here, for a native function that took their address before it ran the
 * script that detaches may still use it.  Few bytes, and what the heap
 * cannot take, stay until the buffer's cell goes: a script that detaches
 * many small buffers in one round has them freed by its collections.
 */
void
js_typed_detach(
	struct vm_heap *heap,
	vm_value value)
{
	struct typed_buffer *buffer;
	int error;

	/* Only a buffer that has its bytes loses them. */
	buffer = typed_buffer_of(value);
	if (buffer == NULL || buffer->detached)
		return;

	/* No view reaches a byte from now on. */
	buffer->length = 0;
	buffer->detached = 1;

	/* Lent bytes are let be: their owner is told when the cell goes. */
	if (buffer->done != NULL) {
		buffer->data = typed_no_bytes;
		return;
	}

	/* Few bytes go with the cell. */
	if (buffer->max_length < TYPED_LATER_MIN)
		return;

	/* Gives the bytes up to be freed at the end of the round; those that cannot wait there go with the cell. */
	error = vm_heap_free_later(heap, buffer->data, buffer->max_length);
	if (error != 0)
		return;
	buffer->data = typed_no_bytes;
#if VM_HEAP_NEW
	if (buffer->tracked_bytes != 0U) {
		vm_heap_external(heap, -(ptrdiff_t)buffer->tracked_bytes);
		buffer->tracked_bytes = 0U;
	}
#else
	vm_heap_external(heap, -(ptrdiff_t)buffer->max_length);
#endif
}

/* Tells whether a typed array has a detached buffer. */
int
js_typed_view_detached(
	vm_value value)
{
	struct typed_view *view;

	/* A DataView is not asked: an iterator over a detached one ends at once. */
	view = typed_view_of(value);
	return view != NULL && typed_view_out_of_bounds(view);
}

/* Reports a typed array's own length (0 for a detached or out-of-bounds one), after which it returns 1; 0 for any other value. */
int
js_typed_view_length(
	vm_value value,
	uint32_t *length)
{
	struct typed_view *view;

	view = typed_view_of(value);
	if (view == NULL)
		return 0;
	*length = typed_view_length(view);
	return 1;
}

/* The engine's own iteration of a typed array: its length, unless it is out of bounds or detached. */
static int
typed_iteration_length(
	vm_value value,
	uint32_t *length)
{
	struct typed_view *view;

	*length = 0;
	view = typed_view_of(value);
	if (view == NULL || typed_view_out_of_bounds(view))
		return 0;
	*length = typed_view_length(view);
	return 1;
}

/* Tells whether an ArrayBuffer was detached. */
int
js_typed_detached(
	vm_value value)
{
	struct typed_buffer *buffer;

	/* Only a buffer can be. */
	buffer = typed_buffer_of(value);
	return buffer != NULL && buffer->detached;
}

/* Makes an ArrayBuffer holding a copy of some bytes (for the host's own users). */
int
js_typed_buffer_from(
	struct vm_realm *realm,
	const unsigned char *bytes,
	size_t length,
	vm_value *result)
{
	struct typed_buffer *buffer;
	vm_value made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* A new zero-filled buffer of the length; a length too large throws a RangeError (VM_THROWN). */
	status = typed_make_buffer(realm, length, NULL, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The bytes, copied in (a buffer of no bytes has nothing to copy, and bytes may be NULL then). */
	buffer = typed_buffer_of(made);
	if (length != 0U)
		memcpy(buffer->data, bytes, length);

	/* Succeeded: the buffer, a new object of the realm. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a new ArrayBuffer of the realm that owns bytes (from malloc, never
 * NULL), which are not copied.  A failure leaves them the caller's.
 */
int
js_typed_buffer_adopt(
	struct vm_realm *realm,
	unsigned char *bytes,
	size_t length,
	vm_value *result)
{
	/* A length too large throws a RangeError (VM_THROWN), as a new buffer's does. */
	*result = VM_VALUE_UNDEFINED;
	if (length > TYPED_BYTES_MAX)
		return vm_throw_range_error(realm, "Array buffer allocation failed");

	/* The buffer of the bytes. */
	return typed_own_buffer(realm, bytes, length, length, 0, NULL, result);
}

/*
 * Makes an ArrayBuffer of the realm over bytes that stay their owner's.
 *
 * done(context) is called once, when the buffer's cell goes, and may run
 * inside a collection: it takes no heap.  A detach does not call it.  The
 * heap is not told of the bytes: the owner tells it.  A failure never calls
 * done, and leaves the bytes the caller's.
 */
int
js_typed_buffer_lend(
	struct vm_realm *realm,
	unsigned char *bytes,
	size_t length,
	void (*done)(void *context),
	void *context,
	vm_value *result)
{
	unsigned char *data;
	int status;

	/* The owner must be told, and bytes given must be there. */
	*result = VM_VALUE_UNDEFINED;
	if (done == NULL)
		return EINVAL;
	if (bytes == NULL && length != 0U)
		return EINVAL;

	/* A length too large throws a RangeError (VM_THROWN), as a new buffer's does; lent bytes may be more than owned ones. */
	if (length > TYPED_LENT_MAX) {
		status = vm_throw_range_error(realm, "Array buffer allocation failed");
		return status;
	}

	/* A buffer of no bytes still points somewhere. */
	data = bytes;
	if (data == NULL)
		data = typed_no_bytes;

	/* The buffer over the owner's bytes. */
	status = typed_hold_bytes(realm, data, length, length, 0, done, context, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the buffer, a new object of the realm. */
	return 0;
}

/*
 * Keeps an ArrayBuffer for its owner to detach: a script cannot transfer it,
 * and the host's clone and message writers refuse to transfer it.  Nothing
 * for another value.  js_typed_detach still detaches it.
 */
void
js_typed_buffer_hold(
	vm_value value)
{
	struct typed_buffer *buffer;

	/* Only a buffer can be held. */
	buffer = typed_buffer_of(value);
	if (buffer == NULL)
		return;

	/* Its owner alone detaches it from now on. */
	buffer->held = 1;
}

/* Tells whether a value is an ArrayBuffer only its owner may detach (js_typed_buffer_hold). */
int
js_typed_buffer_held(
	vm_value value)
{
	struct typed_buffer *buffer;

	/* Only a buffer can be held. */
	buffer = typed_buffer_of(value);
	if (buffer == NULL)
		return 0;

	/* Reports the mark. */
	return buffer->held;
}

/*
 * Makes a Float32Array over the whole of an ArrayBuffer (for the host's own
 * users): EINVAL for another value, for a detached buffer and for a length
 * that is not a multiple of 4.
 */
int
js_typed_floats_over(
	struct vm_realm *realm,
	vm_value buffer,
	vm_value *result)
{
	const struct typed_buffer *bytes;
	size_t size;
	size_t length;
	int status;

	/* Only a buffer that has its bytes, whole floats of them. */
	*result = VM_VALUE_UNDEFINED;
	bytes = typed_buffer_of(buffer);
	if (bytes == NULL || bytes->detached)
		return EINVAL;
	size = typed_sizes[TYPED_FLOAT32];
	if (bytes->length % size != 0U)
		return EINVAL;

	/* The view of the whole buffer, which the making keeps over its collections. */
	length = bytes->length / size;
	status = typed_make_view(realm, TYPED_FLOAT32, typed_type_prototype(realm, TYPED_FLOAT32), buffer, 0, (uint32_t)length, 0, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the typed array. */
	return 0;
}

/* Makes a Uint8Array over a new ArrayBuffer holding a copy of some bytes (for the host's own users). */
int
js_typed_uint8_from(
	struct vm_realm *realm,
	const unsigned char *bytes,
	size_t length,
	vm_value *result)
{
	vm_value buffer;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &buffer);

	/* The buffer with the bytes (a length above a buffer's limit, which fits a view's length, throws a RangeError). */
	status = js_typed_buffer_from(realm, bytes, length, &buffer);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the whole buffer as a Uint8Array of this realm. */
	status = typed_make_view(realm, TYPED_UINT8, typed_type_prototype(realm, TYPED_UINT8), buffer, 0, (uint32_t)length, 0, 0, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes a Float32Array (bits 32) or a Float64Array (bits 64) over a new
 * ArrayBuffer holding some numbers (for the host's own users).
 */
int
js_typed_floats_from(
	struct vm_realm *realm,
	int bits,
	const double *values,
	size_t length,
	vm_value *result)
{
	struct typed_buffer *buffer;
	vm_value made;
	size_t index;
	int type;
	size_t mark;
	int status;

	/* The element type by the number of bits. */
	type = TYPED_FLOAT32;
	if (bits == 64)
		type = TYPED_FLOAT64;
	else if (bits != 32)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* A buffer of the elements' size. */
	*result = VM_VALUE_UNDEFINED;
	if (length > TYPED_BYTES_MAX / typed_sizes[type]) {
		status = vm_throw_range_error(realm, "Invalid typed array length");
		return vm_pin_return(realm->heap, mark, status);
	}
	made = VM_VALUE_UNDEFINED;
	status = typed_make_buffer(realm, length * typed_sizes[type], NULL, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The numbers, stored as the element type stores them. */
	buffer = typed_buffer_of(made);
	for (index = 0; index < length; index++)
		typed_store(type, buffer->data + index * typed_sizes[type], values[index], 0);

	/* The view of the whole buffer. */
	status = typed_make_view(realm, type, typed_type_prototype(realm, type), made, 0, (uint32_t)length, 0, 0, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the typed array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the elements of a Float32Array (bits 32) or a Float64Array (bits 64)
 * (for the host's own users): 0 when value is no typed array of that type;
 * else 1, with *length the number of its elements and up to limit of them in
 * values.
 */
int
js_typed_float_values(
	vm_value value,
	int bits,
	double *values,
	size_t limit,
	size_t *length)
{
	const struct typed_view *view;
	const unsigned char *bytes;
	size_t count;
	size_t index;
	uint32_t type;

	/* The element type by the number of bits. */
	type = TYPED_FLOAT32;
	if (bits == 64)
		type = TYPED_FLOAT64;
	else if (bits != 32)
		return 0;

	/* Only a typed array of that type has them. */
	view = typed_view_of(value);
	if (view == NULL || view->type != type)
		return 0;

	/* The elements the view reaches now, none once it is detached. */
	count = typed_view_length(view);
	*length = count;
	bytes = typed_view_bytes(view);
	for (index = 0; index < count && index < limit; index++)
		values[index] = typed_load_float(bytes + index * typed_sizes[type], (int)type);

	/* The value is such an array. */
	return 1;
}

/* Reports the bytes of an ArrayBuffer, a typed array or a DataView (for the host's own users). */
int
js_typed_bytes(
	vm_value value,
	unsigned char **bytes,
	size_t *length)
{
	struct typed_view *view;
	struct typed_buffer *buffer;
	struct vm_object *object;

	view = typed_view_of(value);
	if (view != NULL) {
		*bytes = typed_view_bytes(view);
		*length = (size_t)typed_view_length(view) * typed_sizes[view->type];
		return 1;
	}
	buffer = typed_buffer_of(value);
	if (buffer != NULL) {
		*bytes = buffer->data;
		*length = buffer->length;
		return 1;
	}
	if (vm_value_is_object(value)) {
		object = vm_object_of(value);
		if (object->kind == VM_KIND_DATA_VIEW) {
			view = (struct typed_view *)vm_value_as_cell(object->internal);
			*bytes = typed_view_bytes(view);
			*length = typed_view_length(view);
			return 1;
		}
	}
	return 0;
}

/*
 * Gives the elements a typed array of the type reaches now, none once it is
 * detached (for the host's own users): 0 when value is no typed array of
 * that type.  *elements is never NULL, and stays good until the next script
 * or detach.
 */
int
js_typed_elements(
	vm_value value,
	enum js_typed_element type,
	const void **elements,
	size_t *count)
{
	const struct typed_view *view;
	uint32_t length;

	/* Only a typed array of that type has them. */
	view = typed_view_of(value);
	if (view == NULL || view->type != typed_host_types[type])
		return 0;

	/* The elements the view reaches now, or the place that stands for none. */
	length = typed_view_length(view);
	*count = length;
	*elements = &typed_no_elements;
	if (length != 0U)
		*elements = typed_view_bytes(view);

	/* The value is such an array. */
	return 1;
}

/*
 * Tells what a typed array or a DataView holds, detached or not; JS_VIEW_NONE
 * for any other value.
 */
enum js_typed_view
js_typed_view_kind(
	vm_value value)
{
	const struct typed_view *view;
	struct vm_object *object;
	int is_object;

	/* A typed array answers by its element type. */
	view = typed_view_of(value);
	if (view != NULL) {
		if (view->type == TYPED_UINT8)
			return JS_VIEW_UINT8;
		if (view->type == TYPED_UINT8_CLAMPED)
			return JS_VIEW_UINT8_CLAMPED;
		if (view->type == TYPED_UINT16)
			return JS_VIEW_UINT16;
		if (view->type == TYPED_FLOAT32)
			return JS_VIEW_FLOAT32;
		return JS_VIEW_OTHER;
	}

	/* A DataView holds no elements of one type. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return JS_VIEW_NONE;
	object = vm_object_of(value);
	if (object->kind == VM_KIND_DATA_VIEW)
		return JS_VIEW_OTHER;

	/* Succeeded: no view at all. */
	return JS_VIEW_NONE;
}

/*
 * Makes a typed array of one of the host's element types over a new
 * ArrayBuffer holding a copy of count elements (for the host's own users).
 */
int
js_typed_from_elements(
	struct vm_realm *realm,
	enum js_typed_element type,
	const void *elements,
	size_t count,
	vm_value *result)
{
	struct typed_buffer *buffer;
	vm_value made;
	uint32_t stored;
	size_t size;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* A buffer of the elements' size. */
	*result = VM_VALUE_UNDEFINED;
	stored = typed_host_types[type];
	size = typed_sizes[stored];
	if (count > TYPED_BYTES_MAX / size) {
		status = vm_throw_range_error(realm, "Invalid typed array length");
		return vm_pin_return(realm->heap, mark, status);
	}
	made = VM_VALUE_UNDEFINED;
	status = typed_make_buffer(realm, count * size, NULL, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The elements as they are stored; none for an empty array. */
	buffer = typed_buffer_of(made);
	if (count != 0U)
		memcpy(buffer->data, elements, count * size);

	/* The view of the whole buffer. */
	status = typed_make_view(realm, (int)stored, typed_type_prototype(realm, (int)stored), made, 0, (uint32_t)count, 0, 0, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* The native property operations. */

static int
typed_index(
	const struct typed_view *view,
	vm_value key,
	uint32_t *index)
{
	if (!vm_value_is_int32(key))
		return 0;
	if (vm_value_as_int32(key) < 0)
		return 0;
	*index = (uint32_t)vm_value_as_int32(key);
	return *index < typed_view_length(view);
}

static int
typed_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct typed_view *view;
	struct vm_realm *realm;
	unsigned char raw[8];
	size_t size;
	uint32_t index;
	uint32_t type;
	vm_value object_value;
	size_t mark;
	int error;

	/* Only an index of the view's is an element. */
	view = (struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	if (!typed_index(view, key, &index))
		return 0;

	/* Copies the element bytes before any allocation that could collect or move cells. */
	type = view->type;
	size = typed_sizes[type];
	memcpy(raw, view->buffer->data + view->offset + (size_t)index * size, size);

	/* Keeps the object in a slot while loading a BigInt element may collect. */
	realm = view->realm;
	mark = vm_pin_enter(realm->heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* The element's value, decoded from the local byte copy. */
	error = typed_load(realm->heap, raw, (int)type, &property->temporary);
	if (error != 0) {
		error = -error;
		return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: exposes the element on the possibly moved receiver object. */
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_DEFAULT;
	return vm_pin_return(realm->heap, mark, 1);
}

static int
typed_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct typed_view *view;
	vm_value key;
	uint32_t index;
	int error;

	UNUSED_PARAMETER(heap);
	view = (struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	for (index = 0; index < typed_view_length(view); index++) {
		key = vm_value_int32((int32_t)index);
		error = wb_vector_push(keys, &key);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Applies immutable integer-index policy to normalized primitive descriptors without running script. */
static int
typed_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct typed_view *view;
	struct vm_bigint *bigint;
	uint32_t index;
	uint64_t big;
	double number;
	int canonical;
	int valid;
	int is_number;
	int status;

	UNUSED_PARAMETER(realm);

	/* Realm-owned callers perform conversion before entering this immutable heap policy. */
	*handled = 0;
	*done = 0;
	view = (struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	status = typed_numeric_index(view, key, &canonical, &valid, &index);
	if (status != 0)
		return status;
	if (!canonical)
		return 0;
	*handled = 1;
	if (!valid)
		return 0;

	/* Integer-index descriptors keep their required configurable, enumerable and writable attributes. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U && (descriptor->attributes & VM_PROPERTY_CONFIGURABLE) == 0U)
		return 0;
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U && (descriptor->attributes & VM_PROPERTY_ENUMERABLE) == 0U)
		return 0;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		return 0;
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U)
		return 0;
	if ((descriptor->has & VM_HAS_VALUE) == 0U) {
		*done = 1;
		return 0;
	}

	/* Native storage accepts a normalized primitive of the view's content type and never invokes ToPrimitive. */
	number = 0.0;
	big = 0;
	if (view->type == TYPED_BIGINT64 || view->type == TYPED_BIGUINT64) {
		bigint = vm_value_as_bigint(descriptor->value);
		if (bigint == NULL)
			return EINVAL;
		big = vm_bigint_to_uint64(bigint);
	} else {
		is_number = vm_value_is_number(descriptor->value);
		if (!is_number)
			return EINVAL;
		number = vm_value_as_number(descriptor->value);
	}

	/* Existing fixed-view bounds and byte representation belong to the native storage implementation. */
	typed_store((int)view->type, view->buffer->data + view->offset + (size_t)index * typed_sizes[view->type], number, big);
	*done = 1;

	/* Succeeded: one already converted value was stored without executing script. */
	return 0;
}

/* Reads an element for a[i] without a property, unless its type needs an allocation for it. */
static int
typed_get_index(
	struct vm_object *object,
	uint32_t index,
	vm_value *value)
{
	const struct typed_view *view;
	const unsigned char *bytes;
	uint32_t length;
	int error;

	/* A BigInt element is made anew, which only the ordinary way does. */
	view = (const struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	if (view->type == TYPED_BIGINT64 || view->type == TYPED_BIGUINT64)
		return 0;

	/* Past the elements there is nothing to read; a detached or shrunk buffer leaves none. */
	length = typed_view_length(view);
	if (index >= length) {
		*value = VM_VALUE_UNDEFINED;
		return 1;
	}

	/* The element itself; a number is made without an allocation. */
	bytes = view->buffer->data + view->offset + (size_t)index * typed_sizes[view->type];
	error = typed_load(view->realm->heap, bytes, (int)view->type, value);
	if (error != 0)
		return 0;

	/* Succeeded: the element is read. */
	return 1;
}

/* Writes a number to an element for a[i] = v without a property; any other value is the ordinary way's to convert. */
static int
typed_put_index(
	struct vm_object *object,
	uint32_t index,
	vm_value value)
{
	const struct typed_view *view;
	unsigned char *bytes;
	double number;
	uint32_t length;
	int is_number;

	/* A BigInt type takes no number, and converting one to it throws. */
	view = (const struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	if (view->type == TYPED_BIGINT64 || view->type == TYPED_BIGUINT64)
		return 0;

	/* Only a number is stored as it is: converting anything else may run script. */
	is_number = vm_value_is_number(value);
	if (!is_number)
		return 0;
	number = vm_value_as_number(value);

	/* Past the elements nothing is written. */
	length = typed_view_length(view);
	if (index >= length)
		return 1;

	/* The element takes the number, rounded or wrapped to its type. */
	bytes = view->buffer->data + view->offset + (size_t)index * typed_sizes[view->type];
	typed_store((int)view->type, bytes, number, 0);

	/* Succeeded: the element is written. */
	return 1;
}

static int
typed_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct typed_view *view;
	uint32_t index;

	UNUSED_PARAMETER(heap);
	view = (struct typed_view *)vm_value_as_cell(vm_object_now(object)->internal);
	*handled = 0;
	if (!typed_index(view, key, &index))
		return 0;
	*handled = 1;
	*deleted = 0;
	return 0;
}

/* Making buffers and views. */

/* Makes a buffer of a length that may grow to max_length when resizable (the bytes for max_length are taken now, so data never moves). */
static int
typed_alloc_buffer(
	struct vm_realm *realm,
	size_t length,
	size_t max_length,
	int resizable,
	struct vm_object *prototype,
	vm_value *result)
{
	unsigned char *data;
	vm_value prototype_value;
	size_t mark;
	int status;

	/* The result is defined on every path (undefined when the buffer is not made). */
	*result = VM_VALUE_UNDEFINED;
	if (length > TYPED_BYTES_MAX || max_length > TYPED_BYTES_MAX)
		return vm_throw_range_error(realm, "Array buffer allocation failed");

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* Allocates the backing bytes first; on failure, collects dead buffers and retries once. */
	data = calloc(max_length == 0 ? 1U : max_length, 1U);
	if (data == NULL) {
		vm_heap_collect(realm->heap);
		data = calloc(max_length == 0 ? 1U : max_length, 1U);
	}
	if (data == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The buffer takes the bytes; a failed one leaves them for this function to free. */
	if (prototype_value != VM_VALUE_EMPTY)
		prototype = vm_object_of(prototype_value);
	status = typed_own_buffer(realm, data, length, max_length, resizable, prototype, result);
	if (status != 0)
		free(data);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes a buffer object that owns data, bytes of max_length from malloc (a
 * buffer of no bytes still has one).  A failure leaves data the caller's.
 */
static int
typed_own_buffer(
	struct vm_realm *realm,
	unsigned char *data,
	size_t length,
	size_t max_length,
	int resizable,
	struct vm_object *prototype,
	vm_value *result)
{
	int status;

	/* Owned bytes have no owner to tell, and are counted outside the heap. */
	status = typed_hold_bytes(realm, data, length, max_length, resizable, NULL, NULL, prototype, result);

	/* Gives the answer back. */
	return status;
}

/*
 * Makes a buffer object over data, bytes of max_length: with done NULL the
 * buffer owns them (from malloc) and the heap is told of them; with done they
 * stay their owner's, the heap is not told, and done(done_context) is called
 * when the cell goes.  A failure leaves data the caller's and never calls done.
 */
static int
typed_hold_bytes(
	struct vm_realm *realm,
	unsigned char *data,
	size_t length,
	size_t max_length,
	int resizable,
	void (*done)(void *context),
	void *done_context,
	struct vm_object *prototype,
	vm_value *result)
{
	struct typed_buffer *buffer;
	vm_value prototype_value;
	size_t mark;
	struct vm_object *object;
#if VM_HEAP_NEW
	vm_value object_value;
	int error;
#endif

	/* Keeps in slots what is read after a call that may collect. */
	*result = VM_VALUE_UNDEFINED;
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
#if VM_HEAP_NEW
	vm_pin_local(realm->heap, &object_value);

	/* Reserves an owned-body slot before allocating the wrapper object. */
	error = vm_native_room(realm->heap);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
#endif

	/* Creates the wrapper object before allocating the fixed body so no collection sees an unowned body. */
	if (prototype_value == VM_VALUE_EMPTY)
		prototype_value = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ARRAY_BUFFER_PROTOTYPE]);
	object = vm_object_create(realm->heap, vm_object_of(prototype_value));
	if (object == NULL) {
#if VM_HEAP_NEW
		vm_native_room_end(realm->heap);
#endif
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

#if VM_HEAP_NEW
	/* Allocates the owned buffer body before tying it to the wrapper object. */
	object_value = vm_value_cell(object);
	buffer = (struct typed_buffer *)vm_native_new(realm->heap, &typed_buffer_class, sizeof(*buffer));
	if (buffer == NULL) {
		vm_native_room_end(realm->heap);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* Initializes the buffer body, ties it to the wrapper, and charges its external bytes. */
	buffer->length = length;
	buffer->max_length = max_length;
	buffer->tracked_bytes = 0U;
	buffer->detached = 0;
	buffer->resizable = resizable;
	buffer->held = 0;
	buffer->data = data;
	buffer->done = done;
	buffer->done_context = done_context;
	object = vm_object_of(object_value);
	object->kind = VM_KIND_ARRAY_BUFFER;
	vm_native_tie(realm->heap, &buffer->native, &object->cell);

	/* Only bytes the buffer owns are the heap's to count. */
	if (done == NULL && max_length != 0U) {
		buffer->tracked_bytes = max_length;
		vm_heap_external(realm->heap, (ptrdiff_t)max_length);
	}
	*result = object_value;
#else
	/* Allocates the fixed buffer body and accounts for its external byte storage. */
	buffer = vm_heap_alloc(realm->heap, &typed_buffer_type, sizeof(*buffer));
	if (buffer == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	buffer->length = length;
	buffer->max_length = max_length;
	buffer->detached = 0;
	buffer->resizable = resizable;
	buffer->held = 0;
	buffer->data = data;
	buffer->done = done;
	buffer->done_context = done_context;
	if (done == NULL)
		vm_heap_external(realm->heap, (ptrdiff_t)max_length);
	object->kind = VM_KIND_ARRAY_BUFFER;
	object->internal = vm_value_cell(buffer);
	*result = vm_value_cell(object);
#endif

	/* Succeeded: the new ArrayBuffer object owns its body and bytes. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a fixed-length buffer. */
static int
typed_make_buffer(
	struct vm_realm *realm,
	size_t length,
	struct vm_object *prototype,
	vm_value *result)
{
	return typed_alloc_buffer(realm, length, length, 0, prototype, result);
}

/* Makes a typed array (or, with data_view, a DataView) over a buffer object. */
static int
typed_make_view(
	struct vm_realm *realm,
	int type,
	struct vm_object *prototype,
	vm_value buffer_object,
	uint32_t offset,
	uint32_t length,
	int data_view,
	uint32_t flags,
	vm_value *result)
{
	struct typed_view *view;
	struct vm_object *object;
	struct vm_cell *roots[3];
	unsigned index;
	unsigned registered;
	vm_value prototype_value;
	vm_value view_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	assert(prototype != NULL);
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &view_value);
	vm_pin_argument(realm->heap, &buffer_object);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* A direct native caller need not retain the managed owner, prototype or fresh backing buffer. */
	*result = VM_VALUE_UNDEFINED;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &vm_object_now(vm_object_of(prototype_value))->cell;
	roots[2] = vm_value_as_cell(buffer_object);
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The new view remains unpublished until an actual object takes ownership of it. */
	view = vm_heap_alloc(realm->heap, &typed_view_type, sizeof(*view));
	if (view == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Keep the view and its backing object live while allocating the final wrapper. */
	view_value = vm_value_cell(view);
	view->buffer_object = buffer_object;
	view->buffer = typed_buffer_of(buffer_object);
	view->offset = offset;
	view->length = length;
	view->type = (uint32_t)type;
	view->flags = flags;
	view->realm = realm;
	object = vm_object_create(realm->heap, vm_object_of(prototype_value));
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Native storage metadata is immutable and independent of user-modifiable prototype properties. */
	object->internal = view_value;
	if (data_view) {
		object->kind = VM_KIND_DATA_VIEW;
	} else {
		object->kind = VM_KIND_TYPED_ARRAY;
		object->native_operations = &typed_operations;
		if (type == TYPED_BIGINT64 || type == TYPED_BIGUINT64)
			object->flags |= VM_OBJECT_TYPED_BIGINT;
	}

	/* The wrapper now owns its view and buffer graph, with no remaining fallible operation before publication. */
	*result = vm_value_cell(object);
	status = 0;

cleanup:
	/* No factory root may escape its actual native frame. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Preserve failed construction without publishing a partial view. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the completed typed object owns every collectible storage component. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a fresh typed array of a length with its own buffer. */
static int
typed_make_array(
	struct vm_realm *realm,
	int type,
	struct vm_object *prototype,
	size_t length,
	vm_value *result)
{
	vm_value buffer;
	vm_value prototype_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &buffer);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	if (length > TYPED_BYTES_MAX / typed_sizes[type]) {
		status = vm_throw_range_error(realm, "Invalid typed array length");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = typed_make_buffer(realm, length * typed_sizes[type], NULL, &buffer);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = typed_make_view(realm, type, vm_object_of(prototype_value), buffer, 0, (uint32_t)length, 0, 0, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads an index argument (ToIndex): an integer from 0 up. */
static int
typed_to_index(
	struct vm_realm *realm,
	vm_value value,
	double *index,
	int *thrown)
{
	int status;

	*thrown = 0;
	status = js_builtin_integer(realm, value, index);
	if (status != 0)
		return status;
	if (*index < 0.0 || *index > (double)TYPED_LENT_MAX) {
		*thrown = 1;
		return vm_throw_range_error(realm, "Invalid length");
	}
	return 0;
}

/* Throws unless a value is a Uint8Array (for its base64 and hex methods; a detached one passes here). */
int
js_typed_uint8_check(
	struct vm_realm *realm,
	vm_value value)
{
	struct typed_view *view;

	/* A view of the one type. */
	view = typed_view_of(value);
	if (view == NULL || view->type != TYPED_UINT8)
		return vm_throw_type_error(realm, "Uint8Array method called on an incompatible receiver");

	/* Succeeded: it is one. */
	return 0;
}

/* Finds the bytes a Uint8Array reaches, and returns 1; 0 when it is detached or out of bounds. */
int
js_typed_uint8_bytes(
	vm_value value,
	unsigned char **bytes,
	size_t *length)
{
	struct typed_view *view;

	/* A view that reaches its elements. */
	view = typed_view_of(value);
	if (view == NULL || typed_view_out_of_bounds(view))
		return 0;
	*bytes = typed_view_bytes(view);
	*length = typed_view_length(view);
	return 1;
}

/* Finds the typed array a method's this value is, or throws. */
static int
typed_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct typed_view **view)
{
	*view = typed_view_of(this_value);
	if (*view != NULL)
		return 0;
	return vm_throw_type_error(realm, "this is not a typed array.");
}

/* Throws unless a value is a typed array whose buffer is not detached (ValidateTypedArray). */
static int
typed_check(
	struct vm_realm *realm,
	vm_value value)
{
	struct typed_view *view;

	/* A typed array. */
	view = typed_view_of(value);
	if (view == NULL)
		return vm_throw_type_error(realm, "this is not a typed array.");

	/* Its elements are there. */
	if (typed_view_out_of_bounds(view))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype method on a detached ArrayBuffer");

	/* Succeeded: the value is one. */
	return 0;
}

/* The prelude's ValidateTypedArray(value). */
static int
typed_validate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* Throws, or gives nothing. */
	*result = VM_VALUE_UNDEFINED;
	return typed_check(realm, js_argument(args, count, 0));
}

/* keys, values and entries: an array iterator over a validated typed array (its next reads the array's own length). */
static int
typed_iterate(struct vm_realm *realm, vm_value this_value, uint32_t kind, vm_value *result)
{
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	status = typed_check(realm, this_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_iterator_create(realm, JS_ITERATOR_ARRAY, this_value, kind, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

static int
typed_keys(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return typed_iterate(realm, this_value, JS_ITERATE_KEYS, result);
}

static int
typed_values(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return typed_iterate(realm, this_value, JS_ITERATE_VALUES, result);
}

static int
typed_entries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return typed_iterate(realm, this_value, JS_ITERATE_ENTRIES, result);
}

/* get %TypedArray%.prototype[Symbol.toStringTag]: the type's name for a typed array (detached or not), undefined for any other value. */
static int
typed_tag_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_view *view;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	view = typed_view_of(this_value);
	if (view == NULL)
		return 0;
	return js_builtin_string(realm, typed_names[view->type], result);
}

/* A relative index argument clamped into [0, length]. */
static int
typed_relative(
	struct vm_realm *realm,
	vm_value value,
	double length,
	double fallback,
	double *result)
{
	double number;
	int status;

	if (value == VM_VALUE_UNDEFINED) {
		*result = fallback;
		return 0;
	}
	status = js_builtin_integer(realm, value, &number);
	if (status != 0)
		return status;
	if (number < 0.0)
		number += length;
	if (number < 0.0)
		number = 0.0;
	if (number > length)
		number = length;
	*result = number;
	return 0;
}

/* The common constructor of the typed arrays: new Type(length | typed array | buffer, offset, length | array-like | iterable). */
static int
typed_construct(
	struct vm_realm *realm,
	int type,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value prototype;
	vm_value source;
	struct typed_buffer *buffer;
	vm_value first;
	vm_value element;
	vm_value method;
	vm_value list;
	vm_value constructor_array;
	vm_value from;
	vm_value created;
	vm_value arguments[1];
	double number;
	double offset;
	double length;
	uint32_t index;
	uint32_t size;
	uint32_t total;
	int thrown;
	struct vm_object *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 1U);
	vm_pin_local(realm->heap, &constructor_array);
	vm_pin_local(realm->heap, &created);
	vm_pin_local(realm->heap, &element);
	vm_pin_local(realm->heap, &first);
	vm_pin_local(realm->heap, &from);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &source);
	source = VM_VALUE_EMPTY;

	/* The prototype from new.target (or the type's own). */
	status = vm_construct_prototype(realm, realm->new_target, typed_type_prototype(realm, type), &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype = vm_value_cell(made);
	size = typed_sizes[type];
	first = js_argument(args, count, 0);

	/* No argument or a number: a zeroed array. */
	if (!vm_value_is_object(first)) {
		status = typed_to_index(realm, first == VM_VALUE_UNDEFINED ? vm_value_int32(0) : first, &number, &thrown);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = typed_make_array(realm, type, vm_object_of(prototype), (size_t)number, result);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A buffer: a view of it. */
	buffer = typed_buffer_of(first);
	if (buffer != NULL) {
		status = typed_to_index(realm, js_argument(args, count, 1), &offset, &thrown);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (fmod(offset, (double)size) != 0.0) {
			status = vm_throw_range_error(realm, "start offset of the typed array should be a multiple of the element size");
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The length is converted before the detached check, which sees what the conversions did. */
		length = 0.0;
		if (js_argument(args, count, 2) != VM_VALUE_UNDEFINED) {
			status = typed_to_index(realm, js_argument(args, count, 2), &length, &thrown);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}
		if (buffer->detached) {
			status = vm_throw_type_error(realm, "Cannot perform Construct on a detached ArrayBuffer");
			return vm_pin_return(realm->heap, mark, status);
		}
		if (offset > (double)buffer->length) {
			status = vm_throw_range_error(realm, "Start offset is outside the bounds of the buffer");
			return vm_pin_return(realm->heap, mark, status);
		}
		/* No length over a resizable buffer: the view tracks the buffer's length. */
		if (js_argument(args, count, 2) == VM_VALUE_UNDEFINED && buffer->resizable) {
			status = typed_make_view(realm, type, vm_object_of(prototype), first, (uint32_t)offset, 0, 0, TYPED_VIEW_TRACKING, result);
			return vm_pin_return(realm->heap, mark, status);
		}
		if (js_argument(args, count, 2) == VM_VALUE_UNDEFINED) {
			if (fmod((double)buffer->length - offset, (double)size) != 0.0) {
				status = vm_throw_range_error(realm, "byte length of the typed array should be a multiple of the element size");
				return vm_pin_return(realm->heap, mark, status);
			}
			length = ((double)buffer->length - offset) / (double)size;
		} else {
			if (offset + length * (double)size > (double)buffer->length) {
				status = vm_throw_range_error(realm, "Invalid typed array length");
				return vm_pin_return(realm->heap, mark, status);
			}
		}
		status = typed_make_view(realm, type, vm_object_of(prototype), first, (uint32_t)offset, (uint32_t)length, 0, 0, result);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Another typed array: a converted copy. */
	source = vm_value_cell(typed_view_of(first));
	if (source != VM_VALUE_EMPTY) {
		if (typed_view_out_of_bounds(typed_view_cast(source))) {
			status = vm_throw_type_error(realm, "Cannot perform Construct on a detached ArrayBuffer");
			return vm_pin_return(realm->heap, mark, status);
		}
		total = typed_view_length(typed_view_cast(source));
		status = typed_make_array(realm, type, vm_object_of(prototype), total, &created);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = typed_set_from_typed(realm, typed_view_of(created), 0, typed_view_cast(source), total);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		*result = created;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* An iterable that is not an array: Array.from first. */
	list = first;
	status = vm_get_method(realm, first, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (method != VM_VALUE_UNDEFINED && !((vm_object_of(first))->flags & VM_OBJECT_ARRAY)) {
		status = vm_get(realm, vm_value_cell(realm->global), vm_key_from_ascii(realm->heap, "Array"), &constructor_array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_get(realm, constructor_array, vm_key_from_ascii(realm->heap, "from"), &from);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		arguments[0] = first;
		status = vm_call(realm, from, constructor_array, arguments, 1, &list);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* An array-like: its elements converted. */
	status = js_builtin_length(realm, list, &total);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = typed_make_array(realm, type, vm_object_of(prototype), total, &created);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	for (index = 0; index < total; index++) {
		status = vm_get(realm, list, vm_value_int32((int32_t)index), &element);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_set(realm, created, vm_value_int32((int32_t)index), element, 1);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	*result = created;
	return vm_pin_return(realm->heap, mark, 0);
}

/* One constructor function per element type. */
#define TYPED_CONSTRUCTOR(n) \
	static int typed_call_##n(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(this_value); \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		UNUSED_PARAMETER(result); \
		return vm_throw_type_error(realm, "Constructor " #n " requires 'new'"); \
	} \
	static int typed_new_##n(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(this_value); \
		return typed_construct(realm, n, args, count, result); \
	}

TYPED_CONSTRUCTOR(0)
TYPED_CONSTRUCTOR(1)
TYPED_CONSTRUCTOR(2)
TYPED_CONSTRUCTOR(3)
TYPED_CONSTRUCTOR(4)
TYPED_CONSTRUCTOR(5)
TYPED_CONSTRUCTOR(6)
TYPED_CONSTRUCTOR(7)
TYPED_CONSTRUCTOR(8)
TYPED_CONSTRUCTOR(9)
TYPED_CONSTRUCTOR(10)
TYPED_CONSTRUCTOR(11)

static const vm_native typed_calls[TYPED_TYPES] = {
	typed_call_0, typed_call_1, typed_call_2, typed_call_3, typed_call_4, typed_call_5,
	typed_call_6, typed_call_7, typed_call_8, typed_call_9, typed_call_10, typed_call_11};
static const vm_native typed_news[TYPED_TYPES] = {
	typed_new_0, typed_new_1, typed_new_2, typed_new_3, typed_new_4, typed_new_5,
	typed_new_6, typed_new_7, typed_new_8, typed_new_9, typed_new_10, typed_new_11};

/* The abstract %TypedArray%: neither callable nor constructible. */
static int
typed_abstract(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);
	return vm_throw_type_error(realm, "Abstract class TypedArray not directly constructable");
}

/* The typed array's accessors. */
static int
typed_buffer_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_view *view;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = typed_this(realm, this_value, &view);
	if (status != 0)
		return status;
	*result = view->buffer_object;
	return 0;
}

static int
typed_length_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_view *view;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = typed_this(realm, this_value, &view);
	if (status != 0)
		return status;
	*result = vm_value_number((double)typed_view_length(view));
	return 0;
}

static int
typed_byte_length_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_view *view;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = typed_this(realm, this_value, &view);
	if (status != 0)
		return status;
	*result = vm_value_number((double)typed_view_length(view) * typed_sizes[view->type]);
	return 0;
}

static int
typed_byte_offset_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_view *view;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = typed_this(realm, this_value, &view);
	if (status != 0)
		return status;
	*result = vm_value_number(typed_view_out_of_bounds(view) ? 0.0 : (double)view->offset);
	return 0;
}

/* The prototype of an element type (Float16Array's is kept apart from the contiguous per-type intrinsics). */
static struct vm_object *
typed_type_prototype(
	struct vm_realm *realm,
	int type)
{
	if (type == TYPED_FLOAT16)
		return realm->intrinsics[VM_INTRINSIC_FLOAT16_PROTOTYPE];
	return realm->intrinsics[VM_INTRINSIC_TYPED_PROTOTYPE_0 + type];
}

/* The prototype of a view's type. */
static struct vm_object *
typed_prototype_of(
	struct vm_realm *realm,
	const struct typed_view *view)
{
	return typed_type_prototype(realm, (int)view->type);
}

/* Tells whether an element type holds BigInts (its content type). */
static int
typed_type_is_bigint(
	uint32_t type)
{
	return type == TYPED_BIGINT64 || type == TYPED_BIGUINT64;
}

/*
 * SpeciesConstructor(exemplar, the exemplar type's constructor): *constructor is the species to construct with,
 * or undefined when it is the default one (no constructor property, no species, or the type's own constructor of this realm).
 */
static int
typed_species_constructor(
	struct vm_realm *realm,
	vm_value exemplar,
	const struct typed_view *view,
	vm_value *constructor)
{
	struct vm_object *object;
	struct vm_function *function;
	vm_value key;
	vm_value species;
	vm_value view_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &species);
	view_value = vm_value_cell(view);
	vm_pin_argument(realm->heap, &view_value);

	*constructor = VM_VALUE_UNDEFINED;
	key = vm_key_from_ascii(realm->heap, "constructor");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, exemplar, key, &species);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (species == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);
	if (!vm_value_is_object(species)) {
		status = vm_throw_type_error(realm, "object.constructor is not an object");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = vm_get(realm, species, vm_symbol_key(realm, VM_SYMBOL_SPECIES), &species);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (species == VM_VALUE_UNDEFINED || species == VM_VALUE_NULL)
		return vm_pin_return(realm->heap, mark, 0);
	if (!vm_value_is_constructor(species)) {
		status = vm_throw_type_error(realm, "object.constructor[Symbol.species] is not a constructor");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The type's own constructor of this realm makes what the default path makes, without the call. */
	object = vm_object_of(species);
	if (object->kind == VM_KIND_FUNCTION) {
		function = (struct vm_function *)object;
		if (vm_function_now(function)->construct == typed_news[typed_view_cast(view_value)->type] && function->realm == realm)
			return vm_pin_return(realm->heap, mark, 0);
	}
	*constructor = species;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * TypedArraySpeciesCreate(exemplar, arguments): a typed array of the exemplar's species, made with (length),
 * or with (the exemplar's buffer, offset, length) for a subarray (with (the buffer, offset) when it tracks the buffer's length).
 */
static int
typed_species_create(
	struct vm_realm *realm,
	vm_value exemplar,
	const struct typed_view *view,
	int subarray,
	uint32_t offset,
	uint32_t length,
	uint32_t flags,
	vm_value *result)
{
	struct typed_view *made;
	vm_value constructor;
	vm_value arguments[3];
	vm_value view_value;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	vm_pin_local(realm->heap, &constructor);
	view_value = vm_value_cell(view);
	vm_pin_argument(realm->heap, &view_value);

	status = typed_species_constructor(realm, exemplar, typed_view_cast(view_value), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The default constructor: the type's own array (the constructor's own checks, done here). */
	if (constructor == VM_VALUE_UNDEFINED) {
		if (!subarray) {
			status = typed_make_array(realm, (int)typed_view_cast(view_value)->type, typed_prototype_of(realm, typed_view_cast(view_value)), length, result);
			return vm_pin_return(realm->heap, mark, status);
		}
		/* The constructor's own checks: the species lookup may have detached or resized the buffer. */
		if (typed_view_cast(view_value)->buffer->detached) {
			status = vm_throw_type_error(realm, "Cannot perform Construct on a detached ArrayBuffer");
			return vm_pin_return(realm->heap, mark, status);
		}
		if ((size_t)offset > typed_view_cast(view_value)->buffer->length) {
			status = vm_throw_range_error(realm, "Start offset is outside the bounds of the buffer");
			return vm_pin_return(realm->heap, mark, status);
		}
		if (!(flags & TYPED_VIEW_TRACKING) && (size_t)offset + (size_t)length * typed_sizes[typed_view_cast(view_value)->type] > typed_view_cast(view_value)->buffer->length) {
			status = vm_throw_range_error(realm, "Invalid typed array length");
			return vm_pin_return(realm->heap, mark, status);
		}
		status = typed_make_view(realm, (int)typed_view_cast(view_value)->type, typed_prototype_of(realm, typed_view_cast(view_value)), typed_view_cast(view_value)->buffer_object, offset, length, 0, flags, result);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Another constructor (TypedArrayCreateFromConstructor): its result must be a usable typed array of the same content type. */
	if (subarray) {
		arguments[0] = typed_view_cast(view_value)->buffer_object;
		arguments[1] = vm_value_number((double)offset);
		arguments[2] = vm_value_number((double)length);
		status = vm_construct(realm, constructor, arguments, (flags & TYPED_VIEW_TRACKING) ? 2U : 3U, constructor, result);
	} else {
		arguments[0] = vm_value_number((double)length);
		status = vm_construct(realm, constructor, arguments, 1, constructor, result);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = typed_view_of(*result);
	if (made == NULL) {
		status = vm_throw_type_error(realm, "species constructor did not return a typed array");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (typed_view_out_of_bounds(made)) {
		status = vm_throw_type_error(realm, "species constructor returned a typed array on a detached ArrayBuffer");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (!subarray && typed_view_length(made) < length) {
		status = vm_throw_type_error(realm, "species constructor returned a typed array that is too short");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (typed_type_is_bigint(made->type) != typed_type_is_bigint(typed_view_cast(view_value)->type)) {
		status = vm_throw_type_error(realm, "species constructor returned a typed array of another content type");
		return vm_pin_return(realm->heap, mark, status);
	}
	return vm_pin_return(realm->heap, mark, 0);
}

/* The prelude's TypedArraySpeciesCreate(exemplar, length), for map and filter (which validated the exemplar). */
static int
typed_prelude_species(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value view;
	double length;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	view = vm_value_cell(typed_view_of(js_argument(args, count, 0)));
	if (view == VM_VALUE_EMPTY)
		return vm_throw_type_error(realm, "this is not a typed array.");
	status = js_builtin_integer(realm, js_argument(args, count, 1), &length);
	if (status != 0)
		return status;
	if (length < 0.0 || length > (double)UINT32_MAX)
		return vm_throw_range_error(realm, "Invalid typed array length");
	return typed_species_create(realm, js_argument(args, count, 0), typed_view_cast(view), 0, 0, (uint32_t)length, 0, result);
}

/* The prelude's copy of a typed array as the same type (TypedArrayCreateSameType and its elements), for toSorted and toReversed. */
static int
typed_prelude_copy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value view;
	struct typed_view *copy;
	uint32_t length;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	view = vm_value_cell(typed_view_of(js_argument(args, count, 0)));
	if (view == VM_VALUE_EMPTY)
		return vm_throw_type_error(realm, "this is not a typed array.");
	length = typed_view_length(typed_view_cast(view));
	status = typed_make_array(realm, (int)typed_view_cast(view)->type, typed_prototype_of(realm, typed_view_cast(view)), length, result);
	if (status != 0)
		return status;
	copy = typed_view_of(*result);
	if (length != 0U)
		memcpy(copy->buffer->data, typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset, (size_t)length * typed_sizes[typed_view_cast(view)->type]);
	return 0;
}

/* %TypedArray%.prototype.subarray(begin, end): a view of the same bytes, made by the species. */
static int
typed_subarray(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	double begin;
	double end;
	uint32_t length;
	uint32_t flags;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	length = typed_view_length(typed_view_cast(view));
	status = typed_relative(realm, js_argument(args, count, 0), (double)length, 0.0, &begin);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 1), (double)length, (double)length, &end);
	if (status != 0)
		return status;
	if (end < begin)
		end = begin;
	/* A view that tracks its buffer's length, asked for no end, gives one that tracks it too. */
	flags = 0;
	if ((typed_view_cast(view)->flags & TYPED_VIEW_TRACKING) && js_argument(args, count, 1) == VM_VALUE_UNDEFINED)
		flags = TYPED_VIEW_TRACKING;
	return typed_species_create(realm, this_value, typed_view_cast(view), 1, typed_view_cast(view)->offset + (uint32_t)begin * typed_sizes[typed_view_cast(view)->type], (uint32_t)(end - begin), flags, result);
}

/* %TypedArray%.prototype.slice(begin, end): a copy. */
static int
typed_slice(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	struct typed_view *copy;
	unsigned char *from;
	unsigned char *to;
	vm_value element;
	double begin;
	double end;
	size_t size;
	size_t bytes;
	size_t index;
	uint32_t length;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &element);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.slice on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	status = typed_relative(realm, js_argument(args, count, 0), (double)length, 0.0, &begin);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 1), (double)length, (double)length, &end);
	if (status != 0)
		return status;
	if (end < begin)
		end = begin;
	status = typed_species_create(realm, this_value, typed_view_cast(view), 0, 0, (uint32_t)(end - begin), 0, result);
	if (status != 0)
		return status;
	if (end == begin)
		return 0;

	/* A conversion or the species may have detached the buffer: only a slice that reads bytes then fails. */
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.slice on a detached ArrayBuffer");
	/* Or shrunk it: only the elements it still holds are copied. */
	if (end > (double)typed_view_length(typed_view_cast(view)))
		end = (double)typed_view_length(typed_view_cast(view));
	if (end <= begin)
		return 0;
	copy = typed_view_of(*result);
	if (copy->type == typed_view_cast(view)->type) {
		/* The same type: the bytes, in order one by one (the species may view the same buffer, overlapping). */
		size = typed_sizes[typed_view_cast(view)->type];
		from = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)begin * size;
		to = copy->buffer->data + copy->offset;
		bytes = (size_t)(end - begin) * size;
		if (copy->buffer != typed_view_cast(view)->buffer) {
			memcpy(to, from, bytes);
		} else {
			for (index = 0; index < bytes; index++)
				to[index] = from[index];
		}
		return 0;
	}

	/* Another type of the same content type: each element read and set (converted). */
	for (index = 0; index < (size_t)(end - begin); index++) {
		status = typed_load(realm->heap, typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + ((size_t)begin + index) * typed_sizes[typed_view_cast(view)->type], (int)typed_view_cast(view)->type, &element);
		if (status != 0)
			return status;
		status = vm_set(realm, *result, vm_value_int32((int32_t)index), element, 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/* %TypedArray%.prototype.fill(value, start, end): the value converted once, then stored over the range the view still reaches. */
static int
typed_fill(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	unsigned char element[8];
	unsigned char *bytes;
	double number;
	double begin;
	double end;
	uint64_t big;
	size_t size;
	size_t index;
	uint32_t length;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.fill on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	status = typed_convert(realm, (int)typed_view_cast(view)->type, js_argument(args, count, 0), &number, &big);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 1), (double)length, 0.0, &begin);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 2), (double)length, (double)length, &end);
	if (status != 0)
		return status;

	/* The conversions may have detached or shrunk the buffer: out of bounds throws, a shorter view cuts the range. */
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.fill on a detached ArrayBuffer");
	if (end > (double)typed_view_length(typed_view_cast(view)))
		end = (double)typed_view_length(typed_view_cast(view));
	size = typed_sizes[typed_view_cast(view)->type];
	typed_store((int)typed_view_cast(view)->type, element, number, big);
	bytes = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset;
	for (index = (size_t)begin; (double)index < end; index++)
		memcpy(bytes + index * size, element, size);
	*result = this_value;
	return 0;
}

/* %TypedArray%.prototype.copyWithin(target, start, end): moves elements within the view, the bytes as by memmove. */
static int
typed_copy_within(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	unsigned char *bytes;
	double target;
	double begin;
	double end;
	double elements;
	size_t size;
	uint32_t length;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.copyWithin on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	status = typed_relative(realm, js_argument(args, count, 0), (double)length, 0.0, &target);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 1), (double)length, 0.0, &begin);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 2), (double)length, (double)length, &end);
	if (status != 0)
		return status;
	elements = fmin(end - begin, (double)length - target);
	*result = this_value;
	if (elements <= 0.0)
		return 0;

	/* The conversions may have detached or shrunk the buffer: out of bounds throws, a shorter view cuts the count. */
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.copyWithin on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	elements = fmin(elements, fmin((double)length - begin, (double)length - target));
	if (elements <= 0.0)
		return 0;
	size = typed_sizes[typed_view_cast(view)->type];
	bytes = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset;
	memmove(bytes + (size_t)target * size, bytes + (size_t)begin * size, (size_t)elements * size);
	return 0;
}

/* %TypedArray%.prototype.with(index, value): a copy of the same type with one element replaced. */
static int
typed_with(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	struct typed_view *copy;
	double index;
	double number;
	uint64_t big;
	size_t size;
	size_t at;
	uint32_t length;
	uint32_t reach;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.with on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	status = js_builtin_integer(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;
	if (index < 0.0)
		index += (double)length;
	status = typed_convert(realm, (int)typed_view_cast(view)->type, js_argument(args, count, 1), &number, &big);
	if (status != 0)
		return status;

	/* IsValidIntegerIndex: the index against what the view reaches after the conversions (none once it is out of bounds). */
	reach = typed_view_length(typed_view_cast(view));
	if (index < 0.0 || index >= (double)reach)
		return vm_throw_range_error(realm, "Invalid typed array index");
	status = typed_make_array(realm, (int)typed_view_cast(view)->type, typed_prototype_of(realm, typed_view_cast(view)), length, result);
	if (status != 0)
		return status;
	copy = typed_view_of(*result);
	size = typed_sizes[typed_view_cast(view)->type];
	if (reach > length)
		reach = length;
	memcpy(copy->buffer->data, typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset, (size_t)reach * size);

	/* Past what a shrunk view reaches, the elements read undefined: NaN for numbers, a TypeError for BigInts. */
	if (reach < length && typed_type_is_bigint(typed_view_cast(view)->type))
		return vm_throw_type_error(realm, "Cannot convert undefined to a BigInt");
	for (at = reach; at < length; at++)
		typed_store((int)typed_view_cast(view)->type, copy->buffer->data + at * size, NAN, 0);
	typed_store((int)typed_view_cast(view)->type, copy->buffer->data + (size_t)index * size, number, big);
	return 0;
}

/* What a search looks for, as the elements hold it. */
enum typed_key {
	TYPED_KEY_NONE,		/* no element can equal it */
	TYPED_KEY_BYTES,	/* an element's bytes */
	TYPED_KEY_NUMBER,	/* a float element's value */
	TYPED_KEY_NAN		/* NaN: only includes finds it */
};

/* The searches over a view's elements. */
enum typed_search {
	TYPED_SEARCH_INDEX,
	TYPED_SEARCH_LAST,
	TYPED_SEARCH_INCLUDES
};

/* Reads a float element (Float16, Float32 or Float64) as a number. */
static double
typed_load_float(
	const unsigned char *bytes,
	int type)
{
	uint16_t u16;
	float f32;
	double f64;

	if (type == TYPED_FLOAT32) {
		memcpy(&f32, bytes, 4);
		return (double)f32;
	}
	if (type == TYPED_FLOAT16) {
		memcpy(&u16, bytes, 2);
		return js_half_to_double(u16);
	}
	memcpy(&f64, bytes, 8);
	return f64;
}

/* Tells whether an integer element type holds a number exactly (a whole number in its range). */
static int
typed_integer_holds(
	int type,
	double number)
{
	if (number != trunc(number))
		return 0;
	switch (type) {
	case TYPED_INT8:
		return number >= -128.0 && number <= 127.0;
	case TYPED_UINT8:
	case TYPED_UINT8_CLAMPED:
		return number >= 0.0 && number <= 255.0;
	case TYPED_INT16:
		return number >= -32768.0 && number <= 32767.0;
	case TYPED_UINT16:
		return number >= 0.0 && number <= 65535.0;
	case TYPED_INT32:
		return number >= -2147483648.0 && number <= 2147483647.0;
	default:
		return number >= 0.0 && number <= 4294967295.0;
	}
}

/* Turns a searched value into what the elements hold: the bytes of an integer element, or a float's number. */
static int
typed_search_key(
	int type,
	vm_value wanted,
	unsigned char *bytes,
	double *number)
{
	struct vm_bigint *big;
	uint64_t low;

	/* The number is defined on every path (a key of bytes does not use it). */
	*number = 0.0;

	/* A BigInt type: a BigInt in its range (its low 64 bits then carry the sign). */
	if (typed_type_is_bigint((uint32_t)type)) {
		big = vm_value_as_bigint(wanted);
		if (big == NULL || big->length > 2U)
			return TYPED_KEY_NONE;
		low = vm_bigint_to_uint64(big);
		if (type == TYPED_BIGUINT64 ? big->negative != 0U : (low >> 63) != (uint64_t)(big->negative != 0U))
			return TYPED_KEY_NONE;
		memcpy(bytes, &low, 8);
		return TYPED_KEY_BYTES;
	}

	/* A number type: only numbers; a float type compares values (+0 equals -0). */
	if (!vm_value_is_number(wanted))
		return TYPED_KEY_NONE;
	*number = vm_value_as_number(wanted);
	if (*number != *number)
		return TYPED_KEY_NAN;
	if (type == TYPED_FLOAT16 || type == TYPED_FLOAT32 || type == TYPED_FLOAT64)
		return TYPED_KEY_NUMBER;
	if (!typed_integer_holds(type, *number))
		return TYPED_KEY_NONE;
	typed_store(type, bytes, *number, 0);
	return TYPED_KEY_BYTES;
}

/* Tells whether the element at bytes is the key. */
static int
typed_key_matches(
	const unsigned char *element,
	int type,
	int kind,
	const unsigned char *bytes,
	double number)
{
	double value;

	/* The bytes, by each width (a fixed width compiles to one comparison). */
	if (kind == TYPED_KEY_BYTES) {
		switch (typed_sizes[type]) {
		case 1:
			return element[0] == bytes[0];
		case 2:
			return memcmp(element, bytes, 2) == 0;
		case 4:
			return memcmp(element, bytes, 4) == 0;
		default:
			return memcmp(element, bytes, 8) == 0;
		}
	}
	value = typed_load_float(element, type);
	if (kind == TYPED_KEY_NAN)
		return value != value;
	return value == number;
}

/* %TypedArray%.prototype.indexOf, lastIndexOf and includes over the elements the view reaches after fromIndex's conversion. */
static int
typed_search(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int search,
	vm_value *result)
{
	static const char *const failures[] = {
		"Cannot perform %TypedArray%.prototype.indexOf on a detached ArrayBuffer",
		"Cannot perform %TypedArray%.prototype.lastIndexOf on a detached ArrayBuffer",
		"Cannot perform %TypedArray%.prototype.includes on a detached ArrayBuffer"};
	vm_value view;
	const unsigned char *data;
	const unsigned char *hit;
	unsigned char bytes[8];
	double number;
	double from;
	size_t size;
	uint32_t length;
	uint32_t reach;
	uint32_t index;
	int type;
	int kind;
	struct typed_view *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &view);

	/* The array, its length and where to start (lastIndexOf with no fromIndex: the last element). */
	*result = search == TYPED_SEARCH_INCLUDES ? VM_VALUE_FALSE : vm_value_int32(-1);
	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view))) {
		status = vm_throw_type_error(realm, failures[search]);
		return vm_pin_return(realm->heap, mark, status);
	}
	length = typed_view_length(typed_view_cast(view));
	if (length == 0U)
		return vm_pin_return(realm->heap, mark, 0);
	from = (double)length - 1.0;
	if (search != TYPED_SEARCH_LAST || count > 1U) {
		status = js_builtin_integer(realm, js_argument(args, count, 1), &from);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	if (search == TYPED_SEARCH_LAST) {
		from = from < 0.0 ? (double)length + from : fmin(from, (double)length - 1.0);
		if (from < 0.0)
			return vm_pin_return(realm->heap, mark, 0);
	} else {
		if (from < 0.0)
			from = fmax((double)length + from, 0.0);
		if (from >= (double)length)
			return vm_pin_return(realm->heap, mark, 0);
	}

	/* The conversion may have shrunk or detached the buffer: the elements past what the view reaches read undefined. */
	reach = typed_view_length(typed_view_cast(view));
	type = (int)typed_view_cast(view)->type;
	if (search == TYPED_SEARCH_INCLUDES && js_argument(args, count, 0) == VM_VALUE_UNDEFINED) {
		if (fmax(from, (double)reach) < (double)length)
			*result = VM_VALUE_TRUE;
		return vm_pin_return(realm->heap, mark, 0);
	}
	kind = typed_search_key(type, js_argument(args, count, 0), bytes, &number);
	if (kind == TYPED_KEY_NONE || (kind == TYPED_KEY_NAN && search != TYPED_SEARCH_INCLUDES))
		return vm_pin_return(realm->heap, mark, 0);
	size = typed_sizes[type];
	data = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset;

	/* lastIndexOf: back from the start. */
	if (search == TYPED_SEARCH_LAST) {
		if (reach == 0U)
			return vm_pin_return(realm->heap, mark, 0);
		index = (uint32_t)fmin(from, (double)reach - 1.0) + 1U;
		if (size == 1U && kind == TYPED_KEY_BYTES) {
			while (index > 0U && data[index - 1U] != bytes[0])
				index--;
		} else {
			while (index > 0U && !typed_key_matches(data + (size_t)(index - 1U) * size, type, kind, bytes, number))
				index--;
		}
		if (index > 0U)
			*result = vm_value_int32((int32_t)(index - 1U));
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* indexOf and includes: forward to the end (a byte element by memchr). */
	if (reach < length)
		length = reach;
	index = (uint32_t)from;
	if (index >= length)
		return vm_pin_return(realm->heap, mark, 0);
	if (size == 1U && kind == TYPED_KEY_BYTES) {
		hit = memchr(data + index, bytes[0], length - index);
		if (hit == NULL)
			return vm_pin_return(realm->heap, mark, 0);
		index = (uint32_t)(hit - data);
	} else {
		while (index < length && !typed_key_matches(data + (size_t)index * size, type, kind, bytes, number))
			index++;
		if (index >= length)
			return vm_pin_return(realm->heap, mark, 0);
	}
	*result = search == TYPED_SEARCH_INCLUDES ? VM_VALUE_TRUE : vm_value_int32((int32_t)index);
	return vm_pin_return(realm->heap, mark, 0);
}

static int
typed_index_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return typed_search(realm, this_value, args, count, TYPED_SEARCH_INDEX, result);
}

static int
typed_last_index_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return typed_search(realm, this_value, args, count, TYPED_SEARCH_LAST, result);
}

static int
typed_includes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return typed_search(realm, this_value, args, count, TYPED_SEARCH_INCLUDES, result);
}

/* Writes an element's decimal text (Number::toString or BigInt::toString in radix 10) after what the buffer holds. */
static int
typed_element_text(
	struct vm_heap *heap,
	const unsigned char *element,
	int type,
	struct wb_buffer *out)
{
	char digits[24];
	uint64_t magnitude;
	vm_value value;
	size_t start;
	int negative;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &value);

	/* A number element (its load makes no cell). */
	if (!typed_type_is_bigint((uint32_t)type)) {
		status = typed_load(heap, element, type, &value);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
		status = vm_number_to_text(vm_value_as_number(value), 10, out);
		return vm_pin_return(heap, mark, status);
	}

	/* A BigInt element: its sign and digits, without making a BigInt. */
	memcpy(&magnitude, element, 8);
	negative = type == TYPED_BIGINT64 && (magnitude >> 63) != 0U;
	if (negative)
		magnitude = (uint64_t)0 - magnitude;
	start = sizeof(digits);
	do {
		start--;
		digits[start] = (char)('0' + magnitude % 10U);
		magnitude /= 10U;
	} while (magnitude != 0U);
	if (negative) {
		start--;
		digits[start] = '-';
	}
	status = wb_buffer_append(out, digits + start, sizeof(digits) - start);

	/* Gives the answer back. */
	return vm_pin_return(heap, mark, status);
}

/* %TypedArray%.prototype.join(separator): the elements' text; those past what the view reaches after the separator's conversion are empty. */
static int
typed_join(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	static const uint16_t comma = ',';
	vm_value view;
	struct vm_string *separator;
	struct vm_string *joined;
	struct wb_units text;
	struct wb_units between;
	struct wb_buffer digits;
	const unsigned char *data;
	size_t size;
	size_t unit;
	uint32_t length;
	uint32_t reach;
	uint32_t index;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	/* The array, its length and the separator ("," by default; its conversion may run page code). */
	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.join on a detached ArrayBuffer");
	length = typed_view_length(typed_view_cast(view));
	wb_units_init(&between);
	if (js_argument(args, count, 0) == VM_VALUE_UNDEFINED) {
		status = wb_units_append(&between, &comma, 1);
	} else {
		status = vm_to_string(realm, args[0], &separator);
		if (status == 0)
			status = vm_string_append_units(separator, &between);
	}
	if (status != 0) {
		wb_units_release(&between);
		return status;
	}

	/* Each element's text after the separator. */
	reach = typed_view_length(typed_view_cast(view));
	size = typed_sizes[typed_view_cast(view)->type];
	data = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset;
	wb_units_init(&text);
	wb_buffer_init(&digits);
	for (index = 0; status == 0 && index < length; index++) {
		if (index > 0U) {
			status = vm_string_room(realm, text.length, between.length);
			if (status == 0)
				status = wb_units_append(&text, between.data, between.length);
		}
		if (status != 0 || index >= reach)
			continue;
		wb_buffer_clear(&digits);
		status = typed_element_text(realm->heap, data + (size_t)index * size, (int)typed_view_cast(view)->type, &digits);
		if (status == 0)
			status = vm_string_room(realm, text.length, digits.length);
		if (status == 0)
			status = wb_units_reserve(&text, digits.length);
		for (unit = 0; status == 0 && unit < digits.length; unit++)
			text.data[text.length++] = digits.data[unit];
	}
	if (status == 0)
		status = vm_units_string(realm, text.data, text.length, &joined);
	wb_buffer_release(&digits);
	wb_units_release(&text);
	wb_units_release(&between);
	if (status != 0)
		return status;
	*result = vm_value_cell(joined);
	return 0;
}

/* The default order of numbers: numeric, -0 before +0, NaN last. */
static int
typed_order_number(
	const void *left,
	const void *right)
{
	double x;
	double y;

	memcpy(&x, left, sizeof(x));
	memcpy(&y, right, sizeof(y));
	if (x != x)
		return y != y ? 0 : 1;
	if (y != y)
		return -1;
	if (x != y)
		return x < y ? -1 : 1;
	return (signbit(y) != 0) - (signbit(x) != 0);
}

/* The default order of BigInt64 elements. */
static int
typed_order_int64(
	const void *left,
	const void *right)
{
	int64_t x;
	int64_t y;

	memcpy(&x, left, sizeof(x));
	memcpy(&y, right, sizeof(y));
	return (x > y) - (x < y);
}

/* The default order of BigUint64 elements. */
static int
typed_order_uint64(
	const void *left,
	const void *right)
{
	uint64_t x;
	uint64_t y;

	memcpy(&x, left, sizeof(x));
	memcpy(&y, right, sizeof(y));
	return (x > y) - (x < y);
}

/* The prelude's sort with no comparator: the elements in their default order, in place (no page code runs). */
static int
typed_prelude_sort(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct typed_view *view;
	unsigned char *data;
	double *numbers;
	size_t counts[256];
	size_t index;
	size_t at;
	uint32_t length;
	vm_value value;
	unsigned flip;
	unsigned byte;
	int type;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = js_argument(args, count, 0);
	view = typed_view_of(*result);
	if (view == NULL)
		return vm_throw_type_error(realm, "this is not a typed array.");
	if (typed_view_out_of_bounds(view))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.sort on a detached ArrayBuffer");
	length = typed_view_length(view);
	if (length < 2U)
		return 0;
	type = (int)view->type;
	data = view->buffer->data + view->offset;

	/* Bytes: counted (Int8's sign bit flipped, so that its order is the bytes' order). */
	if (typed_sizes[type] == 1U) {
		flip = type == TYPED_INT8 ? 0x80U : 0U;
		memset(counts, 0, sizeof(counts));
		for (index = 0; index < length; index++)
			counts[data[index] ^ flip]++;
		for (byte = 0, at = 0; byte < 256U; byte++) {
			memset(data + at, (int)(byte ^ flip), counts[byte]);
			at += counts[byte];
		}
		return 0;
	}

	/* BigInts: their 64 bits, in place. */
	if (type == TYPED_BIGINT64 || type == TYPED_BIGUINT64) {
		qsort(data, length, 8, type == TYPED_BIGINT64 ? typed_order_int64 : typed_order_uint64);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);

	/* The other numbers: as doubles (each type's values are exact in one), then stored back. */
	numbers = malloc((size_t)length * sizeof(*numbers));
	if (numbers == NULL)
		return ENOMEM;
	for (index = 0; index < length; index++) {
		status = typed_load(realm->heap, data + index * typed_sizes[type], type, &value);
		if (status != 0) {
			free(numbers);
			return status;
		}
		numbers[index] = vm_value_as_number(value);
	}
	qsort(numbers, length, sizeof(*numbers), typed_order_number);
	for (index = 0; index < length; index++)
		typed_store(type, data + index * typed_sizes[type], numbers[index], 0);
	free(numbers);
	return 0;
}

/*
 * Copies a typed array's elements into a view from an element on (the range checked).  The same element type,
 * or one BigInt type to the other (the same 64 bits), copies the bytes as they are: memmove, so an overlap in
 * one buffer reads the old bytes and a NaN keeps its bits.  Another type converts each element, from a copy of
 * the source's bytes when the two share their bytes.
 */
static int
typed_set_from_typed(
	struct vm_realm *realm,
	const struct typed_view *view,
	uint32_t offset,
	const struct typed_view *source,
	uint32_t total)
{
	unsigned char *target;
	const unsigned char *from;
	unsigned char *copy;
	vm_value element;
	double number;
	uint64_t big;
	size_t target_size;
	size_t source_size;
	uint32_t index;
	vm_value view_value;
	vm_value source_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &element);
	source_value = vm_value_cell(source);
	vm_pin_argument(realm->heap, &source_value);
	view_value = vm_value_cell(view);
	vm_pin_argument(realm->heap, &view_value);

	if (typed_type_is_bigint(typed_view_cast(view_value)->type) != typed_type_is_bigint(typed_view_cast(source_value)->type)) {
		status = vm_throw_type_error(realm, "Cannot mix BigInt and other types, use explicit conversions");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (total == 0)
		return vm_pin_return(realm->heap, mark, 0);
	target_size = typed_sizes[typed_view_cast(view_value)->type];
	source_size = typed_sizes[typed_view_cast(source_value)->type];
	target = typed_view_cast(view_value)->buffer->data + typed_view_cast(view_value)->offset + (size_t)offset * target_size;
	from = typed_view_cast(source_value)->buffer->data + typed_view_cast(source_value)->offset;
	if (typed_view_cast(source_value)->type == typed_view_cast(view_value)->type || typed_type_is_bigint(typed_view_cast(view_value)->type)) {
		memmove(target, from, (size_t)total * target_size);
		return vm_pin_return(realm->heap, mark, 0);
	}
	copy = NULL;
	if (typed_view_cast(source_value)->buffer->data == typed_view_cast(view_value)->buffer->data) {
		copy = malloc((size_t)total * source_size);
		if (copy == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		memcpy(copy, from, (size_t)total * source_size);
		from = copy;
	}
	status = 0;
	for (index = 0; index < total && status == 0; index++) {
		status = typed_load(realm->heap, from + (size_t)index * source_size, (int)typed_view_cast(source_value)->type, &element);
		if (status == 0)
			status = typed_convert(realm, (int)typed_view_cast(view_value)->type, element, &number, &big);
		if (status == 0)
			typed_store((int)typed_view_cast(view_value)->type, target + (size_t)index * target_size, number, big);
	}
	free(copy);
	return vm_pin_return(realm->heap, mark, status);
}

/* %TypedArray%.prototype.set(source, offset): copies an array-like or a typed array in. */
static int
typed_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	vm_value view;
	struct typed_view *source;
	vm_value element;
	vm_value list;
	double offset;
	double target_length;
	uint32_t total;
	uint32_t index;
	int thrown;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &element);
	vm_pin_local(realm->heap, &list);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &view);

	status = typed_this(realm, this_value, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	*result = VM_VALUE_UNDEFINED;
	status = typed_to_index(realm, js_argument(args, count, 1), &offset, &thrown);
	if (status != 0)
		return status;
	if (typed_view_out_of_bounds(typed_view_cast(view)))
		return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.set on a detached ArrayBuffer");
	/* The target's length is taken now: a source's length getter may detach the target. */
	target_length = (double)typed_view_length(typed_view_cast(view));
	list = js_argument(args, count, 0);
	source = typed_view_of(list);
	if (source != NULL) {
		if (typed_view_out_of_bounds(source))
			return vm_throw_type_error(realm, "Cannot perform %TypedArray%.prototype.set on a detached ArrayBuffer");
		total = typed_view_length(source);
	} else {
		status = vm_to_object(realm, list, &list);
		if (status != 0)
			return status;
		status = js_builtin_length(realm, list, &total);
		if (status != 0)
			return status;
	}
	if (offset + (double)total > target_length)
		return vm_throw_range_error(realm, "offset is out of bounds");
	if (source != NULL)
		return typed_set_from_typed(realm, typed_view_cast(view), (uint32_t)offset, source, total);
	for (index = 0; index < total; index++) {
		status = vm_get(realm, list, vm_value_int32((int32_t)index), &element);
		if (status != 0)
			return status;
		status = vm_set(realm, this_value, vm_value_int32((int32_t)((uint32_t)offset + index)), element, 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/* ArrayBuffer. */

static int
buffer_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);
	return vm_throw_type_error(realm, "Constructor ArrayBuffer requires 'new'");
}

/* ToIndex for a buffer's sizes: any integer from 0 to 2^53 - 1 (what cannot be allocated fails later, after the prototype is read). */
static int
buffer_to_index(
	struct vm_realm *realm,
	vm_value value,
	double *index)
{
	int status;

	status = js_builtin_integer(realm, value, index);
	if (status != 0)
		return status;
	if (*index < 0.0 || *index > 9007199254740991.0)
		return vm_throw_range_error(realm, "Invalid array buffer length");
	return 0;
}

static int
buffer_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct vm_object *prototype;
	vm_value options;
	vm_value key;
	vm_value max;
	double length;
	double max_length;
	int resizable;
	int status;

	UNUSED_PARAMETER(this_value);
	status = buffer_to_index(realm, js_argument(args, count, 0), &length);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &max);

	/* An options object's maxByteLength makes the buffer resizable up to it (GetArrayBufferMaxByteLengthOption). */
	resizable = 0;
	max_length = length;
	options = js_argument(args, count, 1);
	if (vm_value_is_object(options)) {
		key = vm_key_from_ascii(realm->heap, "maxByteLength");
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		status = vm_get(realm, options, key, &max);
		if (status != 0)
			return status;
		if (max != VM_VALUE_UNDEFINED) {
			status = buffer_to_index(realm, max, &max_length);
			if (status != 0)
				return status;
			if (length > max_length)
				return vm_throw_range_error(realm, "Invalid array buffer max length");
			resizable = 1;
		}
	}
	status = vm_construct_prototype(realm, realm->new_target, realm->intrinsics[VM_INTRINSIC_ARRAY_BUFFER_PROTOTYPE], &prototype);
	if (status != 0)
		return status;
	if (length > (double)TYPED_BYTES_MAX || max_length > (double)TYPED_BYTES_MAX)
		return vm_throw_range_error(realm, "Array buffer allocation failed");
	return typed_alloc_buffer(realm, (size_t)length, (size_t)max_length, resizable, prototype, result);
}

/* ArrayBuffer.prototype.resize(newLength): a resizable buffer's new length (bytes past the old length read as 0). */
static int
buffer_resize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;
	double length;
	size_t mark;
	int thrown;
	int status;

	/* Keeps the ArrayBuffer object pinned while converting the new length may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	/* Rejects non-ArrayBuffer or non-resizable receivers before converting the argument. */
	buffer = typed_buffer_of(this_value);
	if (buffer == NULL || !buffer->resizable) {
		status = vm_throw_type_error(realm, "Method ArrayBuffer.prototype.resize called on incompatible receiver");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Converts the target length, which may run script that detaches this buffer. */
	status = typed_to_index(realm, js_argument(args, count, 0), &length, &thrown);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Rejects buffers detached during argument conversion. */
	if (buffer->detached) {
		status = vm_throw_type_error(realm, "Cannot perform ArrayBuffer.prototype.resize on a detached ArrayBuffer");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Rejects target lengths above the buffer's maximum byte length. */
	if (length > (double)buffer->max_length) {
		status = vm_throw_range_error(realm, "ArrayBuffer.prototype.resize: Invalid length parameter");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The bytes a shrink lets go are cleared now, so a later grow shows zeros there. */
	if ((size_t)length < buffer->length)
		memset(buffer->data + (size_t)length, 0, buffer->length - (size_t)length);
	buffer->length = (size_t)length;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the buffer reports its updated byte length. */
	return vm_pin_return(realm->heap, mark, 0);
}

static int
buffer_byte_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	buffer = typed_buffer_of(this_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
	*result = vm_value_number((double)buffer->length);
	return 0;
}

static int
buffer_detached(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	buffer = typed_buffer_of(this_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
	*result = vm_value_boolean(buffer->detached);
	return 0;
}

/* ArrayBuffer.prototype.resizable: whether the buffer was made with a maxByteLength (still so once detached). */
static int
buffer_resizable(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	buffer = typed_buffer_of(this_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
	*result = vm_value_boolean(buffer->resizable);
	return 0;
}

/* ArrayBuffer.prototype.maxByteLength: a resizable buffer's limit, a fixed-length one's byteLength (0 once detached). */
static int
buffer_max_byte_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	buffer = typed_buffer_of(this_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
	if (buffer->detached)
		*result = vm_value_number(0.0);
	else
		*result = vm_value_number((double)(buffer->resizable ? buffer->max_length : buffer->length));
	return 0;
}

/* ArrayBufferCopyAndDetach: transfer keeps a resizable buffer resizable (preserve), transferToFixedLength does not. */
static int
buffer_copy_and_detach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int preserve, vm_value *result)
{
	struct typed_buffer *buffer;
	struct typed_buffer *copy;
	double length;
	size_t copied;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	buffer = typed_buffer_of(this_value);
	if (buffer == NULL) {
		status = vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
		return vm_pin_return(realm->heap, mark, status);
	}
	length = (double)buffer->length;
	if (js_argument(args, count, 0) != VM_VALUE_UNDEFINED) {
		status = js_builtin_integer(realm, js_argument(args, count, 0), &length);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (length < 0.0 || length > 9007199254740991.0) {
			status = vm_throw_range_error(realm, "Invalid array buffer length");
			return vm_pin_return(realm->heap, mark, status);
		}
	}
	if (buffer->detached) {
		status = vm_throw_type_error(realm, "Cannot transfer a detached ArrayBuffer");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (buffer->held) {
		status = vm_throw_type_error(realm, "ArrayBuffer is not detachable and could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (length > (double)TYPED_BYTES_MAX) {
		status = vm_throw_range_error(realm, "Array buffer allocation failed");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (preserve && buffer->resizable) {
		if (length > (double)buffer->max_length) {
			status = vm_throw_range_error(realm, "Invalid array buffer length");
			return vm_pin_return(realm->heap, mark, status);
		}
		status = typed_alloc_buffer(realm, (size_t)length, buffer->max_length, 1, NULL, result);
	} else {
		status = typed_make_buffer(realm, (size_t)length, NULL, result);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	copy = typed_buffer_of(*result);
	copied = copy->length < buffer->length ? copy->length : buffer->length;
	if (copied != 0U)
		memcpy(copy->data, buffer->data, copied);
	js_typed_detach(realm->heap, this_value);
	return vm_pin_return(realm->heap, mark, 0);
}

static int
buffer_transfer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return buffer_copy_and_detach(realm, this_value, args, count, 1, result);
}

static int
buffer_transfer_fixed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return buffer_copy_and_detach(realm, this_value, args, count, 0, result);
}

static int
buffer_slice(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct typed_buffer *buffer;
	struct typed_buffer *copy;
	struct vm_object *object;
	struct vm_function *function;
	vm_value key;
	vm_value constructor;
	vm_value argument;
	double length;
	double begin;
	double end;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &constructor);
	vm_pin_argument(realm->heap, &this_value);

	buffer = typed_buffer_of(this_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "Receiver is not an ArrayBuffer");
	if (buffer->detached)
		return vm_throw_type_error(realm, "Cannot perform ArrayBuffer.prototype.slice on a detached ArrayBuffer");
	length = (double)buffer->length;
	status = typed_relative(realm, js_argument(args, count, 0), length, 0.0, &begin);
	if (status != 0)
		return status;
	status = typed_relative(realm, js_argument(args, count, 1), length, length, &end);
	if (status != 0)
		return status;
	if (end < begin)
		end = begin;

	/* SpeciesConstructor(this, %ArrayBuffer%). */
	key = vm_key_from_ascii(realm->heap, "constructor");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, this_value, key, &constructor);
	if (status != 0)
		return status;
	if (constructor != VM_VALUE_UNDEFINED) {
		if (!vm_value_is_object(constructor))
			return vm_throw_type_error(realm, "object.constructor is not an object");
		status = vm_get(realm, constructor, vm_symbol_key(realm, VM_SYMBOL_SPECIES), &constructor);
		if (status != 0)
			return status;
		if (constructor == VM_VALUE_NULL)
			constructor = VM_VALUE_UNDEFINED;
		if (constructor != VM_VALUE_UNDEFINED && !vm_value_is_constructor(constructor))
			return vm_throw_type_error(realm, "object.constructor[Symbol.species] is not a constructor");
		if (constructor != VM_VALUE_UNDEFINED) {
			object = vm_object_of(constructor);
			if (object->kind == VM_KIND_FUNCTION) {
				function = (struct vm_function *)object;
				if (vm_function_now(function)->construct == buffer_construct && function->realm == realm)
					constructor = VM_VALUE_UNDEFINED;
			}
		}
	}
	if (constructor == VM_VALUE_UNDEFINED) {
		status = typed_make_buffer(realm, (size_t)(end - begin), NULL, result);
		if (status != 0)
			return status;
	} else {
		argument = vm_value_number(end - begin);
		status = vm_construct(realm, constructor, &argument, 1, constructor, result);
		if (status != 0)
			return status;
		copy = typed_buffer_of(*result);
		if (copy == NULL)
			return vm_throw_type_error(realm, "species constructor did not return an ArrayBuffer");
		if (copy->detached)
			return vm_throw_type_error(realm, "species constructor returned a detached ArrayBuffer");
		if (copy == buffer)
			return vm_throw_type_error(realm, "species constructor returned the same ArrayBuffer");
		if ((double)copy->length < end - begin)
			return vm_throw_type_error(realm, "species constructor returned an ArrayBuffer that is too small");
	}
	if (buffer->detached)
		return vm_throw_type_error(realm, "Cannot perform ArrayBuffer.prototype.slice on a detached ArrayBuffer");
	copy = typed_buffer_of(*result);
	/* The species may have shrunk a resizable buffer: only the bytes it still holds are copied. */
	if (end > (double)buffer->length)
		end = (double)buffer->length;
	if (begin < end)
		memcpy(copy->data, buffer->data + (size_t)begin, (size_t)(end - begin));
	return 0;
}

static int
buffer_is_view(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	unsigned char *bytes;
	size_t length;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	if (typed_buffer_of(js_argument(args, count, 0)) == NULL && js_typed_bytes(js_argument(args, count, 0), &bytes, &length))
		*result = VM_VALUE_TRUE;
	return 0;
}

/* DataView. */

static int
view_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);
	return vm_throw_type_error(realm, "Constructor DataView requires 'new'");
}

static int
view_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct vm_object *prototype;
	struct typed_buffer *buffer;
	vm_value buffer_value;
	double offset;
	double length;
	double buffer_length;
	uint32_t flags;
	int thrown;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps the ArrayBuffer object registered while reading its owned buffer across conversions. */
	vm_pin_local(realm->heap, &buffer_value);
	buffer_value = js_argument(args, count, 0);
	buffer = typed_buffer_of(buffer_value);
	if (buffer == NULL)
		return vm_throw_type_error(realm, "First argument to DataView constructor must be an ArrayBuffer");
	status = typed_to_index(realm, js_argument(args, count, 1), &offset, &thrown);
	if (status != 0)
		return status;
	if (buffer->detached)
		return vm_throw_type_error(realm, "Cannot perform DataView constructor on a detached ArrayBuffer");
	/* The buffer's length is taken now: a later argument's conversion may detach the buffer. */
	buffer_length = (double)buffer->length;
	if (offset > buffer_length)
		return vm_throw_range_error(realm, "Start offset is outside the bounds of the buffer");
	length = buffer_length - offset;
	/* No length over a resizable buffer: the view tracks the buffer's length. */
	flags = 0;
	if (js_argument(args, count, 2) == VM_VALUE_UNDEFINED && buffer->resizable) {
		flags = TYPED_VIEW_TRACKING;
		length = 0.0;
	}
	if (js_argument(args, count, 2) != VM_VALUE_UNDEFINED) {
		status = typed_to_index(realm, js_argument(args, count, 2), &length, &thrown);
		if (status != 0)
			return status;
		if (offset + length > buffer_length)
			return vm_throw_range_error(realm, "Invalid DataView length");
	}

	/* The prototype comes from new.target after the arguments (a getter there may detach the buffer). */
	status = vm_construct_prototype(realm, realm->new_target, realm->intrinsics[VM_INTRINSIC_DATA_VIEW_PROTOTYPE], &prototype);
	if (status != 0)
		return status;
	if (buffer->detached)
		return vm_throw_type_error(realm, "Cannot perform DataView constructor on a detached ArrayBuffer");
	if (offset > (double)buffer->length)
		return vm_throw_range_error(realm, "Start offset is outside the bounds of the buffer");
	if (!(flags & TYPED_VIEW_TRACKING) && offset + length > (double)buffer->length)
		return vm_throw_range_error(realm, "Invalid DataView length");
	return typed_make_view(realm, 0, prototype, buffer_value, (uint32_t)offset, (uint32_t)length, 1, flags, result);
}

/* Finds a DataView's view. */
static int
view_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct typed_view **view)
{
	struct vm_object *object;

	*view = NULL;
	if (vm_value_is_object(this_value)) {
		object = vm_object_of(this_value);
		if (object->kind == VM_KIND_DATA_VIEW) {
			*view = (struct typed_view *)vm_value_as_cell(object->internal);
			return 0;
		}
	}
	return vm_throw_type_error(realm, "Receiver is not a DataView");
}

static int
view_accessor(struct vm_realm *realm, vm_value this_value, int which, vm_value *result)
{
	struct typed_view *view;
	int status;

	status = view_this(realm, this_value, &view);
	if (status != 0)
		return status;
	if (which == 0) {
		*result = view->buffer_object;
		return 0;
	}
	if (typed_view_out_of_bounds(view))
		return vm_throw_type_error(realm, which == 1 ? "Cannot perform DataView.prototype.byteLength on a detached ArrayBuffer" : "Cannot perform DataView.prototype.byteOffset on a detached ArrayBuffer");
	if (which == 1)
		*result = vm_value_number((double)typed_view_length(view));
	else
		*result = vm_value_number((double)view->offset);
	return 0;
}

static int
view_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return view_accessor(realm, this_value, 0, result);
}

static int
view_byte_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return view_accessor(realm, this_value, 1, result);
}

static int
view_byte_offset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return view_accessor(realm, this_value, 2, result);
}

/* Reads or writes one element of a DataView: (byteOffset, littleEndian) or (byteOffset, value, littleEndian). */
static int
view_access(
	struct vm_realm *realm,
	vm_value this_value,
	int type,
	int write,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value view;
	unsigned char scratch[8];
	unsigned char flipped[8];
	double offset;
	double number;
	uint64_t big;
	unsigned size;
	unsigned i;
	int little;
	int thrown;
	struct typed_view *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &view);

	status = view_this(realm, this_value, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	view = vm_value_cell(made);
	size = typed_sizes[type];
	status = typed_to_index(realm, js_argument(args, count, 0), &offset, &thrown);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	number = 0.0;
	big = 0;
	if (write) {
		status = typed_convert(realm, type, js_argument(args, count, 1), &number, &big);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	little = vm_to_boolean(js_argument(args, count, write ? 2U : 1U));
	if (typed_view_out_of_bounds(typed_view_cast(view))) {
		status = vm_throw_type_error(realm, write ? "Cannot perform DataView.prototype.set on a detached ArrayBuffer" : "Cannot perform DataView.prototype.get on a detached ArrayBuffer");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (offset + (double)size > (double)typed_view_length(typed_view_cast(view))) {
		status = vm_throw_range_error(realm, "Offset is outside the bounds of the DataView");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (write) {
		typed_store(type, scratch, number, big);
		for (i = 0; i < size; i++)
			flipped[i] = little ? scratch[i] : scratch[size - 1U - i];
		memcpy(typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)offset, flipped, size);
		*result = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, 0);
	}
	memcpy(scratch, typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)offset, size);
	for (i = 0; i < size; i++)
		flipped[i] = little ? scratch[i] : scratch[size - 1U - i];
	status = typed_load(realm->heap, flipped, type, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* One getter and one setter per element type of DataView (there is no Uint8Clamped one). */
#define VIEW_METHODS(n, name) \
	static int view_get_##name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		return view_access(realm, this_value, n, 0, args, count, result); \
	} \
	static int view_set_##name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		return view_access(realm, this_value, n, 1, args, count, result); \
	}

VIEW_METHODS(TYPED_INT8, int8)
VIEW_METHODS(TYPED_UINT8, uint8)
VIEW_METHODS(TYPED_INT16, int16)
VIEW_METHODS(TYPED_UINT16, uint16)
VIEW_METHODS(TYPED_INT32, int32)
VIEW_METHODS(TYPED_UINT32, uint32)
VIEW_METHODS(TYPED_FLOAT32, float32)
VIEW_METHODS(TYPED_FLOAT64, float64)
VIEW_METHODS(TYPED_FLOAT16, float16)
VIEW_METHODS(TYPED_BIGINT64, bigint64)
VIEW_METHODS(TYPED_BIGUINT64, biguint64)

/* The random bytes crypto.getRandomValues fills (from the system's source). */
int
js_typed_random_fill(
	vm_value value)
{
	unsigned char *bytes;
	size_t length;
	int error;

	if (!js_typed_bytes(value, &bytes, &length))
		return EINVAL;
	error = wb_os_random(bytes, length);
	if (error != 0)
		return EIO;
	return 0;
}

/*
 * Atomics.  The engine runs one thread and has no shared buffers, so each
 * operation reads and writes its element in place (an operation cannot be
 * seen half done), wait and waitAsync (which need a shared buffer) throw
 * once their arguments are checked, and notify has no waiter to wake.
 */

/* The read-modify-write operations. */
enum atomics_operation {
	ATOMICS_ADD,
	ATOMICS_AND,
	ATOMICS_EXCHANGE,
	ATOMICS_OR,
	ATOMICS_SUB,
	ATOMICS_XOR,
	ATOMICS_STORE,
	ATOMICS_COMPARE_EXCHANGE
};

/* ValidateIntegerTypedArray: the view of an integer typed array (only Int32 and BigInt64 when the call waits). */
static int
atomics_validate(
	struct vm_realm *realm,
	vm_value array,
	int waitable,
	struct typed_view **view)
{
	*view = typed_view_of(array);
	if (*view == NULL)
		return vm_throw_type_error(realm, "Argument is not a typed array.");
	if (typed_view_out_of_bounds(*view))
		return vm_throw_type_error(realm, "Cannot perform Atomics operation on a detached ArrayBuffer");
	if (waitable) {
		if ((*view)->type != TYPED_INT32 && (*view)->type != TYPED_BIGINT64)
			return vm_throw_type_error(realm, "Argument is not an Int32Array or a BigInt64Array.");
		return 0;
	}
	if ((*view)->type == TYPED_UINT8_CLAMPED || (*view)->type == TYPED_FLOAT32 || (*view)->type == TYPED_FLOAT64 || (*view)->type == TYPED_FLOAT16)
		return vm_throw_type_error(realm, "Argument is not an integer typed array.");
	return 0;
}

/* ValidateAtomicAccess: the element an index argument names. */
static int
atomics_index(
	struct vm_realm *realm,
	const struct typed_view *view,
	vm_value value,
	uint32_t *index)
{
	double number;
	double length;
	int thrown;
	int status;

	*index = 0;

	/* The length is read before the index is converted: a conversion that detaches the buffer does not change it. */
	length = (double)typed_view_length(view);
	status = typed_to_index(realm, value, &number, &thrown);
	if (status != 0)
		return status;
	if (number >= length)
		return vm_throw_range_error(realm, "Invalid atomic access index");
	*index = (uint32_t)number;
	return 0;
}

/* RevalidateAtomicAccess: the element is still there after the conversions, which may have run script that detached or shrank the buffer. */
static int
atomics_revalidate(
	struct vm_realm *realm,
	const struct typed_view *view,
	uint32_t index)
{
	uint32_t length;
	int outside;

	/* The buffer was detached, or ends before the view does. */
	outside = typed_view_out_of_bounds(view);
	if (outside)
		return vm_throw_type_error(realm, "Cannot perform Atomics operation on a detached ArrayBuffer");

	/* A view that follows its buffer's length may end before the element now. */
	length = typed_view_length(view);
	if (index >= length)
		return vm_throw_range_error(realm, "Invalid atomic access index");

	/* Succeeded: the element's bytes may be read and written until script runs again. */
	return 0;
}

/* The bytes of an element as an unsigned integer of the element's size. */
static uint64_t
atomics_raw(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t raw;

	raw = 0;
	memcpy(&raw, bytes, size);
	return raw;
}

/* Every operation but wait, waitAsync and notify: (typedArray, index, value) and, for compareExchange, (typedArray, index, expected, replacement). */
static int
atomics_access(
	struct vm_realm *realm,
	int operation,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value view;
	unsigned char *element;
	unsigned char scratch[8];
	unsigned char expected_bytes[8];
	vm_value converted;
	double number;
	double expected_number;
	uint64_t big;
	uint64_t expected_big;
	uint64_t operand;
	uint64_t old;
	uint64_t updated;
	uint32_t index;
	unsigned size;
	int bigint;
	struct typed_view *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &converted);
	vm_pin_local(realm->heap, &view);

	status = atomics_validate(realm, js_argument(args, count, 0), 0, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	view = vm_value_cell(made);
	status = atomics_index(realm, typed_view_cast(view), js_argument(args, count, 1), &index);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	bigint = typed_type_is_bigint(typed_view_cast(view)->type);
	size = typed_sizes[typed_view_cast(view)->type];

	/* The operands, converted before anything is read (a conversion may run script that detaches the buffer). */
	number = 0.0;
	big = 0;
	converted = VM_VALUE_UNDEFINED;
	if (bigint) {
		status = vm_to_bigint(realm, js_argument(args, count, 2), &converted);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		big = vm_bigint_to_uint64(vm_value_as_bigint(converted));
	} else {
		status = js_builtin_integer(realm, js_argument(args, count, 2), &number);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	expected_number = number;
	expected_big = big;
	if (operation == ATOMICS_COMPARE_EXCHANGE) {
		/* The first operand was the expected value; the replacement follows it. */
		if (bigint) {
			status = vm_to_bigint(realm, js_argument(args, count, 3), &converted);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			big = vm_bigint_to_uint64(vm_value_as_bigint(converted));
		} else {
			status = js_builtin_integer(realm, js_argument(args, count, 3), &number);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}
	}
	status = atomics_revalidate(realm, typed_view_cast(view), index);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Atomics.store gives back the converted value itself. */
	if (operation == ATOMICS_STORE) {
		element = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)index * size;
		typed_store((int)typed_view_cast(view)->type, element, number, big);
		if (bigint)
			*result = converted;
		else
			*result = vm_value_number(number);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The operand as the element's bytes would hold it. */
	element = typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)index * size;
	typed_store((int)typed_view_cast(view)->type, scratch, number, big);
	operand = atomics_raw(scratch, size);
	old = atomics_raw(element, size);
	updated = operand;
	switch (operation) {
	case ATOMICS_ADD:
		updated = old + operand;
		break;
	case ATOMICS_AND:
		updated = old & operand;
		break;
	case ATOMICS_OR:
		updated = old | operand;
		break;
	case ATOMICS_SUB:
		updated = old - operand;
		break;
	case ATOMICS_XOR:
		updated = old ^ operand;
		break;
	case ATOMICS_COMPARE_EXCHANGE:
		typed_store((int)typed_view_cast(view)->type, expected_bytes, expected_number, expected_big);
		if (atomics_raw(expected_bytes, size) != old)
			updated = old;
		break;
	default:
		break;
	}
	status = typed_load(realm->heap, element, (int)typed_view_cast(view)->type, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	memcpy(element, &updated, size);
	return vm_pin_return(realm->heap, mark, 0);
}

#define ATOMICS_OPERATION(name, operation) \
	static int atomics_##name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(this_value); \
		return atomics_access(realm, operation, args, count, result); \
	}

ATOMICS_OPERATION(add, ATOMICS_ADD)
ATOMICS_OPERATION(and, ATOMICS_AND)
ATOMICS_OPERATION(exchange, ATOMICS_EXCHANGE)
ATOMICS_OPERATION(or, ATOMICS_OR)
ATOMICS_OPERATION(sub, ATOMICS_SUB)
ATOMICS_OPERATION(xor, ATOMICS_XOR)
ATOMICS_OPERATION(store, ATOMICS_STORE)
ATOMICS_OPERATION(compare_exchange, ATOMICS_COMPARE_EXCHANGE)

/* Atomics.load(typedArray, index). */
static int
atomics_load(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value view;
	uint32_t index;
	struct typed_view *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	UNUSED_PARAMETER(this_value);
	status = atomics_validate(realm, js_argument(args, count, 0), 0, &made);
	if (status != 0)
		return status;
	view = vm_value_cell(made);
	status = atomics_index(realm, typed_view_cast(view), js_argument(args, count, 1), &index);
	if (status != 0)
		return status;

	/* The index's conversion may have run script that detached or shrank the buffer. */
	status = atomics_revalidate(realm, typed_view_cast(view), index);
	if (status != 0)
		return status;

	/* The element's value (a BigInt's is a new cell). */
	return typed_load(realm->heap, typed_view_cast(view)->buffer->data + typed_view_cast(view)->offset + (size_t)index * typed_sizes[typed_view_cast(view)->type], (int)typed_view_cast(view)->type, result);
}

/* Atomics.isLockFree(size): whether an access of that many bytes is done without a lock. */
static int
atomics_is_lock_free(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	status = js_builtin_integer(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;
	*result = (number == 1.0 || number == 2.0 || number == 4.0 || number == 8.0) ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* Atomics.notify(typedArray, index, count): the arrays here are never shared, so no agent waits on one. */
static int
atomics_notify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct typed_view *view;
	double number;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	status = atomics_validate(realm, js_argument(args, count, 0), 1, &view);
	if (status != 0)
		return status;
	status = atomics_index(realm, view, js_argument(args, count, 1), &index);
	if (status != 0)
		return status;
	if (js_argument(args, count, 2) != VM_VALUE_UNDEFINED) {
		status = js_builtin_integer(realm, js_argument(args, count, 2), &number);
		if (status != 0)
			return status;
	}
	*result = vm_value_int32(0);
	return 0;
}

/* Atomics.wait and Atomics.waitAsync: both need a shared buffer, which this engine has none of. */
static int
atomics_wait(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct typed_view *view;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(result);
	status = atomics_validate(realm, js_argument(args, count, 0), 1, &view);
	if (status != 0)
		return status;
	return vm_throw_type_error(realm, "Atomics.wait cannot be called on a buffer that is not shared.");
}

/* Atomics.pause([iterations]): a hint that the caller spins; it only checks its argument. */
static int
atomics_pause(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;
	double number;

	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 0);
	if (value != VM_VALUE_UNDEFINED) {
		if (!vm_value_is_number(value))
			return vm_throw_type_error(realm, "Atomics.pause: the argument is not an integral Number.");
		number = vm_value_as_number(value);
		if (number != number || isinf(number) || trunc(number) != number)
			return vm_throw_type_error(realm, "Atomics.pause: the argument is not an integral Number.");
	}
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Installs Atomics. */
static int
atomics_install(
	struct vm_realm *realm)
{
	vm_value atomics;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &atomics);

	atomics = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (atomics == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_value(realm, realm->global, "Atomics", atomics, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "load", 2, atomics_load);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "store", 3, atomics_store);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "add", 3, atomics_add);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "sub", 3, atomics_sub);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "and", 3, atomics_and);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "or", 3, atomics_or);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "xor", 3, atomics_xor);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "exchange", 3, atomics_exchange);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "compareExchange", 4, atomics_compare_exchange);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "isLockFree", 1, atomics_is_lock_free);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "wait", 4, atomics_wait);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "waitAsync", 4, atomics_wait);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "notify", 3, atomics_notify);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(atomics), "pause", 0, atomics_pause);
	if (error == 0)
		error = js_builtin_tag(realm, vm_object_of(atomics), "Atomics");
	return vm_pin_return(realm->heap, mark, error);
}

/* Installs ArrayBuffer, the typed arrays and DataView. */
int
js_builtin_install_typed(
	struct vm_realm *realm)
{
	struct vm_function *constructor;
	vm_value base;
	vm_value array_buffer;
	struct vm_function *data_view;
	vm_value prototype;
	vm_value base_prototype;
	struct vm_function *validate;
	struct vm_function *species;
	struct vm_function *copy;
	struct vm_function *sort;
	vm_value values;
	struct vm_function *tag;
	struct vm_accessor *accessor;
	vm_value function;
	vm_value arguments[6];
	vm_value ignored;
	int type;
	int status;
	struct vm_function *made;
	size_t mark;
	size_t slot;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 6U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 6U);
	vm_pin_local(realm->heap, &array_buffer);
	vm_pin_local(realm->heap, &base);
	vm_pin_local(realm->heap, &base_prototype);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &values);

	/* ArrayBuffer. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_ARRAY_BUFFER_PROTOTYPE] = vm_object_of(prototype);
	error = js_builtin_constructor(realm, "ArrayBuffer", 1, buffer_call, buffer_construct, vm_object_of(prototype), &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	array_buffer = vm_value_cell(made);
	error = js_builtin_accessor(realm, vm_object_of(prototype), "byteLength", buffer_byte_length, NULL);
	if (error == 0)
		error = js_builtin_species(realm, vm_object_of(array_buffer));
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "detached", buffer_detached, NULL);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "slice", 2, buffer_slice);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "maxByteLength", buffer_max_byte_length, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "resizable", buffer_resizable, NULL);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "transfer", 0, buffer_transfer);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "transferToFixedLength", 0, buffer_transfer_fixed);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "resize", 1, buffer_resize);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(array_buffer), "isView", 1, buffer_is_view);
	if (error == 0)
		error = js_builtin_tag(realm, vm_object_of(prototype), "ArrayBuffer");
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %TypedArray% and its prototype. */
	base_prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (base_prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_TYPED_ARRAY_PROTOTYPE] = vm_object_of(base_prototype);
	/* %TypedArray% has no global name: it is reached through the concrete constructors and its prototype. */
	error = js_builtin_function(realm, "TypedArray", 0, typed_abstract, typed_abstract, &made);
	if (error == 0)
		base = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(base), "prototype", base_prototype, 0);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(base_prototype), "constructor", base, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_species(realm, vm_object_of(base));
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(base_prototype), "buffer", typed_buffer_get, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(base_prototype), "byteLength", typed_byte_length_get, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(base_prototype), "byteOffset", typed_byte_offset_get, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(base_prototype), "length", typed_length_get, NULL);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "subarray", 2, typed_subarray);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "slice", 2, typed_slice);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "set", 1, typed_set);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "fill", 1, typed_fill);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "copyWithin", 2, typed_copy_within);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "with", 2, typed_with);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "indexOf", 1, typed_index_of);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "lastIndexOf", 1, typed_last_index_of);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "includes", 1, typed_includes);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "join", 1, typed_join);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "keys", 0, typed_keys);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base_prototype), "entries", 0, typed_entries);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* values, which is also Symbol.iterator, and the Symbol.toStringTag getter (no setter). */
	error = js_builtin_function(realm, "values", 0, typed_values, NULL, &made);
	if (error == 0)
		values = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(base_prototype), "values", values, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_symbol_value(realm, vm_object_of(base_prototype), VM_SYMBOL_ITERATOR, values, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_function(realm, "get [Symbol.toStringTag]", 0, typed_tag_get, NULL, &tag);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* values as the engine's own iteration recognizes it, and how that iteration reads the length. */
	realm->intrinsics[VM_INTRINSIC_TYPED_ARRAY_VALUES] = vm_object_of(values);
	realm->typed_length = typed_iteration_length;
	accessor = vm_accessor_create(realm->heap, vm_value_cell(tag), VM_VALUE_UNDEFINED);
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_symbol_value(realm, vm_object_of(base_prototype), VM_SYMBOL_TO_STRING_TAG, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The concrete types: each a constructor whose prototype chain leads to %TypedArray%. */
	for (type = 0; type < TYPED_TYPES; type++) {
		prototype = vm_value_cell(vm_object_create(realm->heap, vm_object_of(base_prototype)));
		if (prototype == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		if (type == TYPED_FLOAT16)
			realm->intrinsics[VM_INTRINSIC_FLOAT16_PROTOTYPE] = vm_object_of(prototype);
		else
			realm->intrinsics[VM_INTRINSIC_TYPED_PROTOTYPE_0 + type] = vm_object_of(prototype);
		error = js_builtin_constructor(realm, typed_names[type], 3, typed_calls[type], typed_news[type], vm_object_of(prototype), &constructor);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		vm_object_put_prototype(realm->heap, &vm_function_now(constructor)->object, vm_object_of(base));
		error = js_builtin_value(realm, &constructor->object, "BYTES_PER_ELEMENT", vm_value_int32((int32_t)typed_sizes[type]), 0);
		if (error == 0)
			error = js_builtin_value(realm, vm_object_of(prototype), "BYTES_PER_ELEMENT", vm_value_int32((int32_t)typed_sizes[type]), 0);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);

		/* Uint8Array alone has the base64 and hex conversions. */
		if (type == TYPED_UINT8) {
			error = js_builtin_install_base64(realm, vm_value_cell(&vm_function_now(constructor)->object), prototype);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}
	}

	/* DataView. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_DATA_VIEW_PROTOTYPE] = vm_object_of(prototype);
	error = js_builtin_constructor(realm, "DataView", 1, view_call, view_construct, vm_object_of(prototype), &data_view);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_accessor(realm, vm_object_of(prototype), "buffer", view_buffer, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "byteLength", view_byte_length, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "byteOffset", view_byte_offset, NULL);
	if (error == 0)
		error = js_builtin_tag(realm, vm_object_of(prototype), "DataView");
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getInt8", 1, view_get_int8);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setInt8", 2, view_set_int8);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getUint8", 1, view_get_uint8);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setUint8", 2, view_set_uint8);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getInt16", 1, view_get_int16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setInt16", 2, view_set_int16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getUint16", 1, view_get_uint16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setUint16", 2, view_set_uint16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getInt32", 1, view_get_int32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setInt32", 2, view_set_int32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getUint32", 1, view_get_uint32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setUint32", 2, view_set_uint32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getFloat32", 1, view_get_float32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setFloat32", 2, view_set_float32);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getFloat16", 1, view_get_float16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setFloat16", 2, view_set_float16);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getFloat64", 1, view_get_float64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setFloat64", 2, view_set_float64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getBigInt64", 1, view_get_bigint64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setBigInt64", 2, view_set_bigint64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "getBigUint64", 1, view_get_biguint64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setBigUint64", 2, view_set_biguint64);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The page-language half, run once over %TypedArray%.prototype. */
	status = js_builtin_evaluate_static(realm, typed_prelude, typed_prelude, sizeof(typed_prelude) - 1U, 0, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	arguments[0] = base_prototype;
	arguments[1] = base;
	validate = vm_function_create_native(realm, "validate", 1, typed_validate);
	if (validate == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[2] = vm_value_cell(validate);
	species = vm_function_create_native(realm, "species", 2, typed_prelude_species);
	if (species == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[3] = vm_value_cell(species);
	copy = vm_function_create_native(realm, "copy", 1, typed_prelude_copy);
	if (copy == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[4] = vm_value_cell(copy);
	sort = vm_function_create_native(realm, "sort", 1, typed_prelude_sort);
	if (sort == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[5] = vm_value_cell(sort);
	status = vm_call(realm, function, VM_VALUE_UNDEFINED, arguments, 6, &ignored);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* WeakRef and FinalizationRegistry on the global object. */
	status = js_builtin_evaluate_static(realm, typed_weak_prelude, typed_weak_prelude, sizeof(typed_weak_prelude) - 1U, 0, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	arguments[0] = vm_value_cell(realm->global);
	copy = vm_function_create_native(realm, "brand", 2, typed_weak_brand);
	if (copy == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[1] = vm_value_cell(copy);
	status = vm_call(realm, function, VM_VALUE_UNDEFINED, arguments, 2, &ignored);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Atomics. */
	error = atomics_install(realm);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the buffers and views are installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Classifies canonical numeric keys and valid fixed-view indices without script or VM allocation. */
static int
typed_numeric_index(
	const struct typed_view *view,
	vm_value key,
	int *canonical,
	int *valid,
	uint32_t *index)
{
	double number;
	double whole;
	int negative_zero;
	int status;

	/* Noncanonical names continue into ordinary property storage. */
	*valid = 0;
	*index = 0;
	status = vm_canonical_numeric_index(key, &number, canonical);
	if (status != 0)
		return status;
	if (!*canonical)
		return 0;
	if (number != number)
		return 0;

	/* Negative zero is an invalid integer index even though its numeric value equals zero. */
	negative_zero = 0;
	if (number == 0.0)
		negative_zero = signbit(number);
	if (negative_zero)
		return 0;
	if (number < 0.0 || number >= (double)typed_view_length(view))
		return 0;

	/* Bounds exclude infinities before integral conversion. */
	whole = floor(number);
	if (whole != number)
		return 0;
	*index = (uint32_t)number;
	*valid = 1;

	/* Succeeded: the key is either ordinary, invalid numeric, or a valid fixed-view index. */
	return 0;
}

/* Marks a WeakRef or FinalizationRegistry instance with its internal kind and name. */
static int
typed_weak_brand(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *object;
	struct vm_string *atom;
	vm_value target;
	vm_value name;
	size_t mark;
	int is_object;
	int is_string;

	UNUSED_PARAMETER(this_value);

	/* Refuses calls without an object and a string name. */
	*result = VM_VALUE_UNDEFINED;
	target = js_argument(args, count, 0);
	name = js_argument(args, count, 1);
	is_object = vm_value_is_object(target);
	is_string = vm_value_is_string(name);
	if (!is_object || !is_string)
		return 0;

	/* Keeps target and name rooted across atom interning. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &name);

	/* Interns the interface name before mutating the object's kind and internal slot. */
	atom = vm_atom_from_text(realm->heap, vm_text_of(name));
	if (atom == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	object = vm_object_of(target);
	if (object->kind != VM_KIND_OBJECT)
		return vm_pin_return(realm->heap, mark, 0);
	object->kind = VM_KIND_PLATFORM;
	vm_write(realm->heap, object, &object->internal, vm_value_cell(atom));

	/* Succeeded: the instance carries its internal brand. */
	return vm_pin_return(realm->heap, mark, 0);
}
