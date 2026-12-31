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
 * A page's object is a script object with a body that never moves.  The body
 * holds one object of the layer, a uniform's place, or the values of a
 * WebGLActiveInfo or a WebGLShaderPrecisionFormat.  A place is the body's
 * alone and holds its program; a shader's body keeps the UTF-16 source the
 * page gave, so that getShaderSource gives back the same string (a page that
 * let the object go and takes a new one for the shader gets the layer's
 * bytes, where a surrogate without its pair became U+FFFD).
 *
 * For an object of the layer, the layer's object keeps the address of the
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
#include <stdlib.h>
#include <string.h>

/* What a body holds. */
enum webgl_body_kind {
	WEBGL_BODY_OBJECT,	/* one object of the layer */
	WEBGL_BODY_LOCATION,	/* a uniform's place */
	WEBGL_BODY_INFO,	/* an active attribute's or uniform's values */
	WEBGL_BODY_PRECISION	/* a shader precision's values */
};

/* The body of a page's object. */
struct bind_webgl_object {
	struct vm_cell cell;
	vm_value native_object;		/* the script object, which the collector keeps right */
	enum webgl_body_kind holding;	/* which of the fields below the body uses */
	struct webgl_object *object;	/* held, until the body goes */
	struct webgl_uniform_location *location;	/* the body's own, freed with it */

	/* The source a shader's object was given (malloc; sourced once it was). */
	uint16_t *source;
	size_t source_length;
	int sourced;

	/* A WebGLActiveInfo's values; name is a malloc copy. */
	char *name;
	GLenum type;
	GLint size;

	/* A WebGLShaderPrecisionFormat's values. */
	GLint range[2];
	GLint bits;

	size_t told;			/* the bytes of its store or source the heap was told of (bind_external_tell) */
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
	"WebGLRenderbuffer",
	"WebGLVertexArrayObjectOES"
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
static int webgl_body_new(struct vm_realm *realm, const char *interface, enum webgl_body_kind holding, struct bind_webgl_object **made_body, vm_value *result);
static int webgl_body_make(struct vm_realm *realm, vm_value prototype, enum webgl_body_kind holding, struct bind_webgl_object **made_body, vm_value *result);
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
 * bind_webgl_wrap for a vertex array: WebGLVertexArrayObjectOES has no name
 * on the window, so its prototype is made with the context's first and kept.
 */
int
bind_webgl_wrap_vertex_array(
	struct webgl_call *call,
	struct webgl_object *array,
	int taken,
	vm_value *result)
{
	struct bind_webgl_object *body;
	struct vm_realm *realm;
	struct vm_object *prototype;
	vm_value made;
	size_t mark;
	int status;

	/* No object, and one that has a wrapper already, are as for the others. */
	if (array == NULL || array->wrapper != NULL) {
		status = bind_webgl_wrap(call->realm, array, taken, result);
		return status;
	}
	*result = VM_VALUE_NULL;
	if (!taken)
		webgl_object_retain(array);

	/* The prototype, an object of Object's named by the interface; kept in a slot while it is made. */
	realm = call->realm;
	mark = vm_pin_enter(realm->heap);
	made = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &made);
	status = 0;
	if (call->webgl->vertex_array_prototype == VM_VALUE_UNDEFINED) {
		made = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
		if (made == VM_VALUE_EMPTY)
			status = ENOMEM;
		if (status == 0) {
			prototype = vm_object_of(made);
			status = js_builtin_tag(realm, prototype, webgl_kind_names[WEBGL_VERTEX_ARRAY]);
		}
		if (status == 0)
			vm_write(realm->heap, &call->webgl->cell, &call->webgl->vertex_array_prototype, made);
	}

	/* A new wrapper takes the hold. */
	if (status == 0)
		status = webgl_body_make(realm, call->webgl->vertex_array_prototype, WEBGL_BODY_OBJECT, &body, result);
	if (status != 0) {
		webgl_object_drop(array);
		return vm_pin_return(realm->heap, mark, status);
	}
	body->object = array;
	array->wrapper = body;

	/* Succeeded: the new object. */
	return vm_pin_return(realm->heap, mark, 0);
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

	/* An object of the layer, of the kind asked. */
	if (body->holding != WEBGL_BODY_OBJECT)
		return 0;
	if (body->object->kind != kind)
		return 0;
	*object = body->object;

	/* Succeeded: the layer's object. */
	return 1;
}

/*
 * Makes a new page's object for a uniform's place, which takes the place;
 * the place goes when it cannot be made.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_wrap_location(
	struct vm_realm *realm,
	struct webgl_uniform_location *location,
	vm_value *result)
{
	struct bind_webgl_object *body;
	int status;

	/* The object, which owns the place from here. */
	status = webgl_body_new(realm, "WebGLUniformLocation", WEBGL_BODY_LOCATION, &body, result);
	if (status != 0) {
		webgl_uniform_location_free(location);
		return status;
	}
	body->location = location;

	/* Succeeded: the new object. */
	return 0;
}

/*
 * Finds the place behind a page's WebGLUniformLocation; 0 when the value is
 * another.
 */
int
bind_webgl_unwrap_location(
	vm_value value,
	struct webgl_uniform_location **location)
{
	const struct bind_webgl_object *body;

	/* A page's object that holds a place. */
	body = webgl_object_body(value);
	if (body == NULL || body->holding != WEBGL_BODY_LOCATION)
		return 0;
	*location = body->location;

	/* Succeeded: the place. */
	return 1;
}

/*
 * Makes a WebGLActiveInfo of an active attribute or uniform, which keeps a
 * copy of the name.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_wrap_info(
	struct vm_realm *realm,
	const struct webgl_active *active,
	vm_value *result)
{
	struct bind_webgl_object *body;
	size_t length;
	char *name;
	int status;

	/* The name's copy, which the object frees. */
	length = strlen(active->name);
	name = malloc(length + 1U);
	if (name == NULL)
		return ENOMEM;
	memcpy(name, active->name, length + 1U);

	/* The object and its values. */
	status = webgl_body_new(realm, "WebGLActiveInfo", WEBGL_BODY_INFO, &body, result);
	if (status != 0) {
		free(name);
		return status;
	}
	body->name = name;
	body->type = active->type;
	body->size = active->size;

	/* Succeeded: the new object. */
	return 0;
}

/*
 * Makes a WebGLShaderPrecisionFormat of a precision's range and bits.  0,
 * ENOMEM or VM_THROWN.
 */
int
bind_webgl_wrap_precision(
	struct vm_realm *realm,
	const GLint *range,
	GLint bits,
	vm_value *result)
{
	struct bind_webgl_object *body;
	int status;

	/* The object and its values. */
	status = webgl_body_new(realm, "WebGLShaderPrecisionFormat", WEBGL_BODY_PRECISION, &body, result);
	if (status != 0)
		return status;
	body->range[0] = range[0];
	body->range[1] = range[1];
	body->bits = bits;

	/* Succeeded: the new object. */
	return 0;
}

/*
 * Keeps on a shader's page object the UTF-16 source the page gave it: the
 * units are taken and source left empty.  A shader without a page object
 * keeps nothing.
 */
void
bind_webgl_source_keep(
	struct vm_heap *heap,
	struct webgl_object *shader,
	struct wb_units *source)
{
	struct bind_webgl_object *body;

	/* No page's object to keep it on. */
	body = shader->wrapper;
	if (body == NULL)
		return;

	/* The new source replaces the old one. */
	free(body->source);
	body->source = source->data;
	body->source_length = source->length;
	body->sourced = 1;
	bind_external_tell(heap, &body->told, source->capacity * sizeof(*source->data));
	wb_units_init(source);
}

/*
 * Gives the source kept on a shader's page object; 0 when none is.  An empty
 * source may have units NULL.
 */
int
bind_webgl_source_kept(
	const struct webgl_object *shader,
	const uint16_t **units,
	size_t *length)
{
	const struct bind_webgl_object *body;

	/* A page's object that was given one. */
	body = shader->wrapper;
	if (body == NULL || !body->sourced)
		return 0;
	*units = body->source;
	*length = body->source_length;

	/* Succeeded: the source kept. */
	return 1;
}

/*
 * Reads an attribute of WebGLActiveInfo or of WebGLShaderPrecisionFormat.
 * *answered is 0, and nothing else done, for a member of another interface.
 * Throws the TypeError of an illegal invocation when this is no such object.
 */
int
bind_webgl_info_get(
	struct vm_realm *realm,
	vm_value this_value,
	int *answered,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	const struct bind_webgl_object *body;
	enum webgl_body_kind holding;
	uint32_t number;
	uint32_t index;
	size_t mark;
	int error;
	int info_differs;
	int precision_differs;
	int differs;
	int status;

	/* The interface of the member that runs. */
	*answered = 0;
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return 0;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return 0;
	info_differs = strcmp(entry->name, "WebGLActiveInfo");
	precision_differs = strcmp(entry->name, "WebGLShaderPrecisionFormat");
	if (info_differs != 0 && precision_differs != 0)
		return 0;
	*answered = 1;
	holding = WEBGL_BODY_INFO;
	if (precision_differs == 0)
		holding = WEBGL_BODY_PRECISION;

	/* This must be an object of the member's interface. */
	body = webgl_object_body(this_value);
	member = bind_surface_entry_member(entry, index);
	if (body == NULL || body->holding != holding || member == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A precision's three numbers. */
	if (holding == WEBGL_BODY_PRECISION) {
		differs = strcmp(member->name, "rangeMin");
		if (differs == 0) {
			*result = vm_value_int32(body->range[0]);
			return 0;
		}
		differs = strcmp(member->name, "rangeMax");
		if (differs == 0) {
			*result = vm_value_int32(body->range[1]);
			return 0;
		}
		*result = vm_value_int32(body->bits);
		return 0;
	}

	/* An info's name, size or type. */
	differs = strcmp(member->name, "name");
	if (differs == 0) {
		/* The name is the body's: making the string may collect, which this object must survive. */
		mark = vm_pin_enter(realm->heap);
		vm_pin_argument(realm->heap, &this_value);
		status = bind_string(realm, body->name, result);
		return vm_pin_return(realm->heap, mark, status);
	}
	differs = strcmp(member->name, "size");
	if (differs == 0) {
		*result = vm_value_int32(body->size);
		return 0;
	}
	*result = vm_value_number((double)body->type);

	/* Succeeded: the value. */
	return 0;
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

	/* The layer's object, when the body holds one. */
	object = body->object;
	if (object != NULL) {
		body->object = NULL;
		if (object->wrapper == body)
			object->wrapper = NULL;
		webgl_object_drop(object);
	}

	/* A place of the body's own, which lets its program go (no EGL). */
	webgl_uniform_location_free(body->location);
	body->location = NULL;

	/* The copies of its own. */
	free(body->source);
	body->source = NULL;
	free(body->name);
	body->name = NULL;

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
	int status;

	/* The object of the kind's interface. */
	status = webgl_body_new(realm, webgl_kind_names[object->kind], WEBGL_BODY_OBJECT, &body, result);
	if (status != 0)
		return status;
	body->object = object;

	/* The layer's object is given the same wrapper from now on. */
	object->wrapper = body;

	/* Succeeded: the script object. */
	return 0;
}

/*
 * Makes a script object of an interface in the realm of the function that
 * runs, with a new body that holds nothing yet; the caller fills it before
 * anything else is made.
 */
static int
webgl_body_new(
	struct vm_realm *realm,
	const char *interface,
	enum webgl_body_kind holding,
	struct bind_webgl_object **made_body,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	uint32_t number;
	int status;

	/* The prototype of the interface. */
	window = bind_window_of(realm);
	status = bind_surface_number(interface, &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* The object of it. */
	status = webgl_body_make(realm, vm_value_cell(prototype), holding, made_body, result);
	if (status != 0)
		return status;

	/* Succeeded: the script object and its body. */
	return 0;
}

/* Makes a script object of a prototype with a new body that holds nothing yet. */
static int
webgl_body_make(
	struct vm_realm *realm,
	vm_value prototype,
	enum webgl_body_kind holding,
	struct bind_webgl_object **made_body,
	vm_value *result)
{
	struct bind_webgl_object *body;
	struct vm_object *carrier;
	vm_value prototype_value;
	vm_value made;
	size_t mark;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = prototype;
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
	body->holding = holding;
	body->object = NULL;
	body->location = NULL;
	body->source = NULL;
	body->source_length = 0U;
	body->sourced = 0;
	body->name = NULL;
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

	/* Succeeded: the script object and its body. */
	*made_body = body;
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
