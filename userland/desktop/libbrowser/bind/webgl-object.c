/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's objects of WebGL (WebGLBuffer and the others) and the values a
 * query of the context gives.
 *
 * A page's object is a script object with a body that never moves, which
 * holds one object of the layer.  The layer's object keeps the address of the
 * body (struct webgl_object's wrapper), so the page is given the same object
 * each time while it keeps it.  The body's finalizer clears that address and
 * lets the hold go: a marking stops the scripts and finalizes the dead bodies
 * in the same collection, so an address that is not NULL is always that of a
 * body whose object is alive.  A page that let every reference go may be
 * given a new object later, without the properties it put on the old one.
 *
 * A buffer's bytes are outside the heap, so the heap is told of them: a page
 * that fills buffers and lets them go brings the collection that frees them
 * nearer.
 */

#include "bind/webgl-internal.h"

#include "bind/surface.h"
#include "js/builtin.h"
#include "js/js.h"

#include <errno.h>
#include <stddef.h>

/* The body of a page's object. */
struct bind_webgl_object {
	struct vm_cell cell;
	vm_value native_object;		/* the script object, which the collector keeps right */
	struct webgl_object *object;	/* held, until the body goes */
	size_t told;			/* the bytes of its store the heap was told of (bind_external_tell) */
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct bind_webgl_object, cell) == offsetof(struct vm_native, cell),
	       "bind_webgl_object cell matches vm_native");
_Static_assert(offsetof(struct bind_webgl_object, native_object) == offsetof(struct vm_native, object),
	       "bind_webgl_object native_object matches vm_native");
#endif

/* The interface of each kind of object, by enum webgl_kind, constant for the life of the program. */
static const char *const webgl_kind_names[] = {
	NULL,
	"WebGLBuffer",
	"WebGLShader",
	"WebGLProgram",
	"WebGLTexture",
	"WebGLFramebuffer",
	"WebGLRenderbuffer"
};

#if VM_HEAP_NEW
static void webgl_object_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void webgl_object_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void webgl_object_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void webgl_object_part(struct vm_heap *heap, struct bind_webgl_object *body);
static struct bind_webgl_object *webgl_object_body(vm_value value);
static int webgl_object_new(struct vm_realm *realm, struct webgl_object *object, vm_value *result);
static int webgl_bools_make(struct vm_realm *realm, const struct webgl_value *value, vm_value *result);
static vm_value webgl_truth(int flag);

#if VM_HEAP_NEW
/*
 * The shared native body class of a page's object: it has no slot of its own,
 * and lets the layer's object go at its end.
 */
static const struct vm_native_class webgl_object_class = {
	{ "webgl-object", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	webgl_object_finalize_native,
	NULL,
	0U
};
#else
/* The body of a page's object: it keeps the script object and lets the layer's object go at its end. */
static const struct vm_cell_type webgl_object_type = { "webgl-object", webgl_object_trace, webgl_object_finalize, VM_CELL_PRETENURE };
#endif

/*
 * Gives the page's object for one of the layer's: the one it has, or a new
 * one.  taken nonzero gives the caller's hold to it; NULL gives null.  0,
 * ENOMEM or VM_THROWN.
 */
int
bind_webgl_wrap(
	struct vm_realm *realm,
	struct webgl_object *object,
	int taken,
	vm_value *result)
{
	const struct bind_webgl_object *body;
	int status;

	/* No object is null. */
	*result = VM_VALUE_NULL;
	if (object == NULL)
		return 0;

	/* A hold of this call's, which a new wrapper keeps: making one may collect, and nothing else need hold it. */
	if (!taken)
		webgl_object_retain(object);

	/* The wrapper it has holds it already. */
	if (object->wrapper != NULL) {
		body = object->wrapper;
		*result = body->native_object;
		webgl_object_drop(object);
		return 0;
	}

	/* A new one takes the hold. */
	status = webgl_object_new(realm, object, result);
	if (status != 0) {
		webgl_object_drop(object);
		return status;
	}

	/* Succeeded: the new object. */
	return 0;
}

/*
 * Finds the layer's object of a kind behind a value; 0 when the value is
 * another.
 */
int
bind_webgl_unwrap(
	vm_value value,
	enum webgl_kind kind,
	struct webgl_object **object)
{
	const struct bind_webgl_object *body;

	/* A page's object of WebGL. */
	body = webgl_object_body(value);
	if (body == NULL)
		return 0;

	/* Of the kind asked. */
	if (body->object->kind != kind)
		return 0;
	*object = body->object;

	/* Succeeded: the layer's object. */
	return 1;
}

/*
 * Tells the heap the bytes the store of the layer's object takes outside it,
 * through the page's object.  An object the page let go of is left untold:
 * its body is gone.
 */
void
bind_webgl_weigh(
	struct vm_heap *heap,
	struct webgl_object *object,
	size_t bytes)
{
	struct bind_webgl_object *body;

	/* No page's object to tell through. */
	body = object->wrapper;
	if (body == NULL)
		return;

	/* The change from what was told before. */
	bind_external_tell(heap, &body->told, bytes);
}

/*
 * Makes the page's value of the answer of a query: a new array each time for
 * the arrays.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_value(
	struct vm_realm *realm,
	const struct webgl_value *value,
	vm_value *result)
{
	int status;

	/* Each kind of answer the layer gives. */
	status = 0;
	*result = VM_VALUE_NULL;
	switch (value->kind) {
	case WEBGL_VALUE_BOOL:
		*result = webgl_truth(value->as.integers[0]);
		break;
	case WEBGL_VALUE_INT:
		*result = vm_value_int32(value->as.integers[0]);
		break;
	case WEBGL_VALUE_UINT:
		*result = vm_value_number((double)value->as.unsigneds[0]);
		break;
	case WEBGL_VALUE_FLOAT:
		*result = vm_value_number((double)value->as.floats[0]);
		break;
	case WEBGL_VALUE_BOOLS:
		status = webgl_bools_make(realm, value, result);
		break;
	case WEBGL_VALUE_INTS:
		status = js_typed_from_elements(realm, JS_TYPED_INT32, value->as.integers, value->count, result);
		break;
	case WEBGL_VALUE_UINTS:
		status = js_typed_from_elements(realm, JS_TYPED_UINT32, value->as.unsigneds, value->count, result);
		break;
	case WEBGL_VALUE_FLOATS:
		status = js_typed_from_elements(realm, JS_TYPED_FLOAT32, value->as.floats, value->count, result);
		break;
	case WEBGL_VALUE_STRING:
		status = bind_string(realm, value->as.string, result);
		break;
	case WEBGL_VALUE_OBJECT:
		status = bind_webgl_wrap(realm, value->as.object, 0, result);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

#if VM_HEAP_NEW
/* Lets go of the object of a collected body. */
static void
webgl_object_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	/* The layer's object. */
	webgl_object_part(heap, (struct bind_webgl_object *)(void *)native);
}
#else
/* Marks the script object. */
static void
webgl_object_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_webgl_object *body;

	body = (struct bind_webgl_object *)cell;
	vm_visit_value(visitor, &body->native_object);
}

/* Lets go of the object of a collected body. */
static void
webgl_object_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	/* The layer's object. */
	webgl_object_part(heap, (struct bind_webgl_object *)cell);
}
#endif

/* Parts a dead body from its object: no EGL, as the layer only queues the GL name. */
static void
webgl_object_part(
	struct vm_heap *heap,
	struct bind_webgl_object *body)
{
	struct webgl_object *object;

	/* A body without its object has nothing to let go. */
	object = body->object;
	if (object == NULL)
		return;
	body->object = NULL;
	if (object->wrapper == body)
		object->wrapper = NULL;
	webgl_object_drop(object);

	/* The bytes it was told of are no longer this body's. */
	bind_external_tell(heap, &body->told, 0U);
}

/* The body behind a page's object of WebGL, or NULL. */
static struct bind_webgl_object *
webgl_object_body(
	vm_value value)
{
#if VM_HEAP_NEW
	/* An object with a body of this class. */
	return (struct bind_webgl_object *)(void *)vm_native_of(value, &webgl_object_class);
#else
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* A platform object whose internal cell is of this type. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return NULL;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &webgl_object_type)
		return NULL;

	/* Succeeded: the body. */
	return (struct bind_webgl_object *)cell;
#endif
}

/* Makes the script object and body of a layer's object that has none, which take the caller's hold. */
static int
webgl_object_new(
	struct vm_realm *realm,
	struct webgl_object *object,
	vm_value *result)
{
	struct bind_webgl_object *body;
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *carrier;
	vm_value prototype_value;
	vm_value made;
	uint32_t number;
	size_t mark;
	int status;

	/* The prototype of the kind's interface in the realm of the function that runs. */
	window = bind_window_of(realm);
	status = bind_surface_number(webgl_kind_names[object->kind], &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &made);
	made = vm_value_cell(vm_object_create(realm->heap, vm_object_of(prototype_value)));
	if (made == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The body; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	body = (struct bind_webgl_object *)(void *)vm_native_new(realm->heap, &webgl_object_class, sizeof(*body));
#else
	body = vm_heap_alloc(realm->heap, &webgl_object_type, sizeof(*body));
#endif
	if (body == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	body->object = object;
	body->told = 0U;
	carrier = vm_object_of(made);
	carrier->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_native_tie(realm->heap, (struct vm_native *)(void *)body, &carrier->cell);
#else
	body->native_object = made;
	vm_heap_barrier(realm->heap, &body->cell, carrier);
	carrier->internal = vm_value_cell(body);
	vm_heap_barrier(realm->heap, &carrier->cell, body);
#endif

	/* The layer's object is given the same wrapper from now on. */
	object->wrapper = body;

	/* Succeeded: the script object. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* A new Array of the booleans of an answer. */
static int
webgl_bools_make(
	struct vm_realm *realm,
	const struct webgl_value *value,
	vm_value *result)
{
	struct vm_object *array;
	vm_value made;
	vm_value flag;
	size_t mark;
	unsigned at;
	int status;

	/* The array, kept in a slot while its elements are defined. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = bind_array_create(realm, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_value_cell(array);

	/* One element each boolean. */
	for (at = 0U; at < value->count; at++) {
		flag = webgl_truth(value->as.integers[at]);
		status = vm_object_define(realm->heap, vm_object_of(made), vm_value_int32((int32_t)at), flag, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the new array. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* The script's true or false. */
static vm_value
webgl_truth(
	int flag)
{
	if (flag)
		return VM_VALUE_TRUE;

	/* Succeeded: false. */
	return VM_VALUE_FALSE;
}
