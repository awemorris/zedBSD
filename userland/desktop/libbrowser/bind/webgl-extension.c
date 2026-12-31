/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The extensions of the WebGL context: getSupportedExtensions, getExtension
 * and the objects of the extensions.  Which of them a context has, and what
 * turning one on changes, is the layer's (webgl/extension.c); here are their
 * names, their constants and their methods.
 *
 * An extension's object is made when the page first asks for it and the
 * context keeps it, so that every getExtension gives the same object.  Its
 * body never moves and keeps the context's body: a page that holds only the
 * extension keeps its context.  The interface of an extension has no name on
 * the window; its prototype is made with the object.
 */

#include "bind/webgl-internal.h"

#include "bind/internal.h"
#include "js/builtin.h"
#include "js/js.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The most names of a drawBuffersWEBGL list given to the layer, which refuses far fewer. */
#define WEBGL_DRAW_BUFFERS_MOST	64U

/* One method of an extension: the function a script calls, and what it runs on the context. */
struct webgl_extension_method {
	vm_native native;
	struct webgl_method method;
};

/* One constant of an extension's object. */
struct webgl_extension_constant {
	const char *name;
	uint32_t value;
};

/*
 * One extension: its name, the interface of its object, its constants and its
 * methods, each list ending with a NULL name or native.
 */
struct webgl_extension_entry {
	const char *name;
	const char *interface;
	const struct webgl_extension_constant *constants;
	const struct webgl_extension_method *methods;
};

/* The body of an extension's object. */
struct bind_webgl_extension {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct bind_webgl *webgl;	/* the context's body, traced */
	size_t index;			/* which extension of webgl_extensions */
	uint32_t generation;		/* the context's generation the object was given in */
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct bind_webgl_extension, cell) == offsetof(struct vm_native, cell),
	       "bind_webgl_extension cell matches vm_native");
_Static_assert(offsetof(struct bind_webgl_extension, native_object) == offsetof(struct vm_native, object),
	       "bind_webgl_extension native_object matches vm_native");
#endif

static void webgl_extension_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int webgl_extension_make(struct vm_realm *realm, struct bind_webgl *webgl, size_t index);
static int webgl_extension_prototype(struct vm_realm *realm, const struct webgl_extension_entry *extension, vm_value *prototype);
static int webgl_extension_same(const struct wb_buffer *text, const char *name);
static int webgl_extension_lose_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_restore_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_call(struct vm_realm *realm, vm_value this_value, size_t index, size_t method, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_create_vertex_array(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_delete_vertex_array(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_is_vertex_array(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_bind_vertex_array(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_draw_arrays(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_draw_elements(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_divisor(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_extension_draw_buffers(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_lose_run(struct webgl_call *call, vm_value *result);
static int webgl_vertex_array_run(struct webgl_call *call, vm_value *result);
static int webgl_draw_buffers_run(struct webgl_call *call, vm_value *result);
static int webgl_instanced_run(struct webgl_call *call, vm_value *result);
static int webgl_expired_run(struct webgl_call *call, vm_value *result);
static int webgl_restore_run(struct webgl_call *call, vm_value *result);

#if VM_HEAP_NEW
/* The class of an extension's body, which keeps the context's. */
static const struct vm_native_class webgl_extension_class = {
	{ "webgl-extension", webgl_extension_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};
#else
/* The body of an extension's object, which keeps the context's. */
static const struct vm_cell_type webgl_extension_type = { "webgl-extension", webgl_extension_trace, NULL, VM_CELL_PRETENURE };
#endif

/* WEBGL_lose_context's methods, in the order of the table of the extensions' methods. */
static const struct webgl_extension_method webgl_lose_context_methods[] = {
	{ webgl_extension_lose_context, { "loseContext", "", 0, 0, webgl_lose_run } },
	{ webgl_extension_restore_context, { "restoreContext", "", 0, 0, webgl_restore_run } },
	{ NULL, { NULL, NULL, 0, 0, NULL } }
};

/* What a method of an extension does (struct webgl_method's operation). */
enum webgl_extension_operation {
	WEBGL_EXTENSION_NONE,
	WEBGL_VERTEX_ARRAY_CREATE,
	WEBGL_VERTEX_ARRAY_DELETE,
	WEBGL_VERTEX_ARRAY_IS,
	WEBGL_VERTEX_ARRAY_BIND,
	WEBGL_INSTANCED_ARRAYS,
	WEBGL_INSTANCED_ELEMENTS,
	WEBGL_INSTANCED_DIVISOR
};

/* OES_vertex_array_object's methods. */
static const struct webgl_extension_method webgl_vertex_array_methods[] = {
	{ webgl_extension_create_vertex_array, { "createVertexArrayOES", "", 0, WEBGL_VERTEX_ARRAY_CREATE, webgl_vertex_array_run } },
	{ webgl_extension_delete_vertex_array, { "deleteVertexArrayOES", "O", 0, WEBGL_VERTEX_ARRAY_DELETE, webgl_vertex_array_run } },
	{ webgl_extension_is_vertex_array, { "isVertexArrayOES", "O", 0, WEBGL_VERTEX_ARRAY_IS, webgl_vertex_array_run } },
	{ webgl_extension_bind_vertex_array, { "bindVertexArrayOES", "O", 0, WEBGL_VERTEX_ARRAY_BIND, webgl_vertex_array_run } },
	{ NULL, { NULL, NULL, 0, 0, NULL } }
};

/* ANGLE_instanced_arrays' methods. */
static const struct webgl_extension_method webgl_instanced_methods[] = {
	{ webgl_extension_draw_arrays, { "drawArraysInstancedANGLE", "eiii", WEBGL_DRAWS, WEBGL_INSTANCED_ARRAYS, webgl_instanced_run } },
	{ webgl_extension_draw_elements, { "drawElementsInstancedANGLE", "eieli", WEBGL_DRAWS, WEBGL_INSTANCED_ELEMENTS, webgl_instanced_run } },
	{ webgl_extension_divisor, { "vertexAttribDivisorANGLE", "ee", 0, WEBGL_INSTANCED_DIVISOR, webgl_instanced_run } },
	{ NULL, { NULL, NULL, 0, 0, NULL } }
};

/* WEBGL_draw_buffers' method. */
static const struct webgl_extension_method webgl_draw_buffers_methods[] = {
	{ webgl_extension_draw_buffers, { "drawBuffersWEBGL", "I", 0, WEBGL_EXTENSION_NONE, webgl_draw_buffers_run } },
	{ NULL, { NULL, NULL, 0, 0, NULL } }
};

/* The methods of an extension that has none. */
static const struct webgl_extension_method webgl_no_methods[] = {
	{ NULL, { NULL, NULL, 0, 0, NULL } }
};

/* The constants of the extensions. */
static const struct webgl_extension_constant webgl_no_constants[] = {
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_vertex_array_constants[] = {
	{ "VERTEX_ARRAY_BINDING_OES", 0x85b5U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_instanced_constants[] = {
	{ "VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE", 0x88feU },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_derivatives_constants[] = {
	{ "FRAGMENT_SHADER_DERIVATIVE_HINT_OES", 0x8b8bU },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_minmax_constants[] = {
	{ "MIN_EXT", 0x8007U },
	{ "MAX_EXT", 0x8008U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_anisotropic_constants[] = {
	{ "TEXTURE_MAX_ANISOTROPY_EXT", 0x84feU },
	{ "MAX_TEXTURE_MAX_ANISOTROPY_EXT", 0x84ffU },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_half_float_constants[] = {
	{ "HALF_FLOAT_OES", 0x8d61U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_color_float_constants[] = {
	{ "RGBA32F_EXT", 0x8814U },
	{ "FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE_EXT", 0x8211U },
	{ "UNSIGNED_NORMALIZED_EXT", 0x8c17U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_color_half_float_constants[] = {
	{ "RGBA16F_EXT", 0x881aU },
	{ "RGB16F_EXT", 0x881bU },
	{ "FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE_EXT", 0x8211U },
	{ "UNSIGNED_NORMALIZED_EXT", 0x8c17U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_depth_texture_constants[] = {
	{ "UNSIGNED_INT_24_8_WEBGL", 0x84faU },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_draw_buffers_constants[] = {
	{ "COLOR_ATTACHMENT0_WEBGL", 0x8ce0U },
	{ "COLOR_ATTACHMENT1_WEBGL", 0x8ce1U },
	{ "COLOR_ATTACHMENT2_WEBGL", 0x8ce2U },
	{ "COLOR_ATTACHMENT3_WEBGL", 0x8ce3U },
	{ "COLOR_ATTACHMENT4_WEBGL", 0x8ce4U },
	{ "COLOR_ATTACHMENT5_WEBGL", 0x8ce5U },
	{ "COLOR_ATTACHMENT6_WEBGL", 0x8ce6U },
	{ "COLOR_ATTACHMENT7_WEBGL", 0x8ce7U },
	{ "COLOR_ATTACHMENT8_WEBGL", 0x8ce8U },
	{ "COLOR_ATTACHMENT9_WEBGL", 0x8ce9U },
	{ "COLOR_ATTACHMENT10_WEBGL", 0x8ceaU },
	{ "COLOR_ATTACHMENT11_WEBGL", 0x8cebU },
	{ "COLOR_ATTACHMENT12_WEBGL", 0x8cecU },
	{ "COLOR_ATTACHMENT13_WEBGL", 0x8cedU },
	{ "COLOR_ATTACHMENT14_WEBGL", 0x8ceeU },
	{ "COLOR_ATTACHMENT15_WEBGL", 0x8cefU },
	{ "DRAW_BUFFER0_WEBGL", 0x8825U },
	{ "DRAW_BUFFER1_WEBGL", 0x8826U },
	{ "DRAW_BUFFER2_WEBGL", 0x8827U },
	{ "DRAW_BUFFER3_WEBGL", 0x8828U },
	{ "DRAW_BUFFER4_WEBGL", 0x8829U },
	{ "DRAW_BUFFER5_WEBGL", 0x882aU },
	{ "DRAW_BUFFER6_WEBGL", 0x882bU },
	{ "DRAW_BUFFER7_WEBGL", 0x882cU },
	{ "DRAW_BUFFER8_WEBGL", 0x882dU },
	{ "DRAW_BUFFER9_WEBGL", 0x882eU },
	{ "DRAW_BUFFER10_WEBGL", 0x882fU },
	{ "DRAW_BUFFER11_WEBGL", 0x8830U },
	{ "DRAW_BUFFER12_WEBGL", 0x8831U },
	{ "DRAW_BUFFER13_WEBGL", 0x8832U },
	{ "DRAW_BUFFER14_WEBGL", 0x8833U },
	{ "DRAW_BUFFER15_WEBGL", 0x8834U },
	{ "MAX_COLOR_ATTACHMENTS_WEBGL", 0x8cdfU },
	{ "MAX_DRAW_BUFFERS_WEBGL", 0x8824U },
	{ NULL, 0U }
};
static const struct webgl_extension_constant webgl_renderer_info_constants[] = {
	{ "UNMASKED_VENDOR_WEBGL", 0x9245U },
	{ "UNMASKED_RENDERER_WEBGL", 0x9246U },
	{ NULL, 0U }
};

/*
 * The extensions a context may have, in the order of enum webgl_extension.
 * The table is constant for the life of the program.
 */
static const struct webgl_extension_entry webgl_extensions[WEBGL_EXTENSIONS] = {
	[WEBGL_EXT_LOSE] = { "WEBGL_lose_context", "WebGLLoseContext", webgl_no_constants, webgl_lose_context_methods },
	[WEBGL_EXT_VERTEX_ARRAY] = { "OES_vertex_array_object", "OESVertexArrayObject", webgl_vertex_array_constants, webgl_vertex_array_methods },
	[WEBGL_EXT_INDEX_UINT] = { "OES_element_index_uint", "OESElementIndexUint", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_INSTANCED] = { "ANGLE_instanced_arrays", "ANGLEInstancedArrays", webgl_instanced_constants, webgl_instanced_methods },
	[WEBGL_EXT_DERIVATIVES] = { "OES_standard_derivatives", "OESStandardDerivatives", webgl_derivatives_constants, webgl_no_methods },
	[WEBGL_EXT_MINMAX] = { "EXT_blend_minmax", "EXTBlendMinMax", webgl_minmax_constants, webgl_no_methods },
	[WEBGL_EXT_ANISOTROPIC] = { "EXT_texture_filter_anisotropic", "EXTTextureFilterAnisotropic", webgl_anisotropic_constants, webgl_no_methods },
	[WEBGL_EXT_RENDERER_INFO] = { "WEBGL_debug_renderer_info", "WEBGLDebugRendererInfo", webgl_renderer_info_constants, webgl_no_methods },
	[WEBGL_EXT_FLOAT] = { "OES_texture_float", "OESTextureFloat", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_FLOAT_LINEAR] = { "OES_texture_float_linear", "OESTextureFloatLinear", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_HALF_FLOAT] = { "OES_texture_half_float", "OESTextureHalfFloat", webgl_half_float_constants, webgl_no_methods },
	[WEBGL_EXT_HALF_FLOAT_LINEAR] = { "OES_texture_half_float_linear", "OESTextureHalfFloatLinear", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_TEXTURE_LOD] = { "EXT_shader_texture_lod", "EXTShaderTextureLod", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_FRAG_DEPTH] = { "EXT_frag_depth", "EXTFragDepth", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_COLOR_FLOAT] = { "WEBGL_color_buffer_float", "WEBGLColorBufferFloat", webgl_color_float_constants, webgl_no_methods },
	[WEBGL_EXT_COLOR_HALF_FLOAT] = { "EXT_color_buffer_half_float", "EXTColorBufferHalfFloat", webgl_color_half_float_constants, webgl_no_methods },
	[WEBGL_EXT_FLOAT_BLEND] = { "EXT_float_blend", "EXTFloatBlend", webgl_no_constants, webgl_no_methods },
	[WEBGL_EXT_DEPTH_TEXTURE] = { "WEBGL_depth_texture", "WEBGLDepthTexture", webgl_depth_texture_constants, webgl_no_methods },
	[WEBGL_EXT_DRAW_BUFFERS] = { "WEBGL_draw_buffers", "WebGLDrawBuffers", webgl_draw_buffers_constants, webgl_draw_buffers_methods }
};

/*
 * getSupportedExtensions(): a new array of the extensions' names, or null
 * once the context is lost or left.
 */
int
bind_webgl_extension_names(
	struct webgl_call *call,
	vm_value *result)
{
	struct vm_realm *realm;
	struct vm_object *array;
	vm_value made;
	vm_value name;
	size_t index;
	size_t mark;
	int32_t count;
	int offered;
	int lost;
	int status;

	/* Null once the context is lost or left. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;

	/* The array, kept in a slot while its names are defined. */
	realm = call->realm;
	mark = vm_pin_enter(realm->heap);
	made = VM_VALUE_UNDEFINED;
	name = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &name);
	status = bind_array_create(realm, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_value_cell(array);

	/* One name each extension the context has. */
	count = 0;
	for (index = 0U; index < WEBGL_EXTENSIONS; index++) {
		offered = webgl_extension_offered(call->context, (enum webgl_extension)index);
		if (!offered)
			continue;
		status = bind_string(realm, webgl_extensions[index].name, &name);
		if (status == 0)
			status = vm_object_define(realm->heap, vm_object_of(made), vm_value_int32(count), name, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		count++;
	}

	/* Succeeded: the names. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * getExtension(name): the context's object of the extension named, compared
 * without regard to the case of ASCII letters, which turns the extension on;
 * null for a name of none the context has, and once the context is lost or
 * left.
 */
int
bind_webgl_extension_get(
	struct webgl_call *call,
	vm_value *result)
{
	size_t index;
	int offered;
	int lost;
	int same;
	int status;

	/* Null once the context is lost or left, whether or not the object was given before. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;

	/* The extension of the name among those the context has. */
	for (index = 0U; index < WEBGL_EXTENSIONS; index++) {
		offered = webgl_extension_offered(call->context, (enum webgl_extension)index);
		if (!offered)
			continue;
		same = webgl_extension_same(&call->text, webgl_extensions[index].name);
		if (same)
			break;
	}
	if (index == WEBGL_EXTENSIONS)
		return 0;

	/* What it adds is allowed from now on. */
	webgl_extension_enable(call->context, (enum webgl_extension)index);

	/* Its object, made at the first asking. */
	if (call->webgl->extensions[index] == VM_VALUE_UNDEFINED) {
		status = webgl_extension_make(call->realm, call->webgl, index);
		if (status != 0)
			return status;
	}

	/* Succeeded: the extension's object. */
	*result = call->webgl->extensions[index];
	return 0;
}

/* Marks the context's body an extension's body keeps. */
static void
webgl_extension_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_webgl_extension *body;

	body = (struct bind_webgl_extension *)cell;
	if (body->webgl != NULL)
		vm_visit_fixed(visitor, &body->webgl->cell);
}

/* Makes the object of one of the context's extensions and keeps it on the context. */
static int
webgl_extension_make(
	struct vm_realm *realm,
	struct bind_webgl *webgl,
	size_t index)
{
	struct bind_webgl_extension *body;
	struct vm_object *carrier;
	vm_value prototype;
	vm_value object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype = VM_VALUE_UNDEFINED;
	object = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &object);

	/* The interface's prototype, and the object of it. */
	status = webgl_extension_prototype(realm, &webgl_extensions[index], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	object = vm_value_cell(vm_object_create(realm->heap, vm_object_of(prototype)));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The body; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	body = (struct bind_webgl_extension *)(void *)vm_native_new(realm->heap, &webgl_extension_class, sizeof(*body));
#else
	body = vm_heap_alloc(realm->heap, &webgl_extension_type, sizeof(*body));
#endif
	if (body == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	body->webgl = webgl;
	body->index = index;
	body->generation = webgl->generation;
	carrier = vm_object_of(object);
	carrier->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(realm->heap, carrier, &carrier->internal, vm_value_cell(body));
#else
	vm_heap_barrier(realm->heap, &body->cell, &webgl->cell);
	carrier->internal = vm_value_cell(body);
	vm_heap_barrier(realm->heap, &carrier->cell, body);
#endif

	/* The context keeps it. */
	vm_write(realm->heap, &webgl->cell, &webgl->extensions[index], object);

	/* Succeeded: the extension's object. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The prototype of an extension's interface, with its constants, methods and name; *prototype is the caller's pinned slot. */
static int
webgl_extension_prototype(
	struct vm_realm *realm,
	const struct webgl_extension_entry *extension,
	vm_value *prototype)
{
	const struct webgl_extension_constant *constant;
	const struct webgl_extension_method *method;
	struct vm_function *function;
	vm_value made;
	size_t mark;
	int status;

	/* An object that inherits from Object's prototype, named by the interface. */
	*prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (*prototype == VM_VALUE_EMPTY)
		return ENOMEM;
	status = js_builtin_tag(realm, vm_object_of(*prototype), extension->interface);
	if (status != 0)
		return status;

	/* Keeps in a slot each method's function while it is put on the prototype. */
	mark = vm_pin_enter(realm->heap);
	made = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &made);

	/* Each constant, read only as a constant of an interface is. */
	for (constant = extension->constants; constant->name != NULL; constant++) {
		status = js_builtin_value(realm, vm_object_of(*prototype), constant->name, vm_value_int32((int32_t)constant->value), VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Each method, enumerable as a method of an interface is. */
	for (method = extension->methods; method->native != NULL; method++) {
		status = js_builtin_function(realm, method->method.name, 0U, method->native, NULL, &function);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		made = vm_value_cell(function);
		status = js_builtin_value(realm, vm_object_of(*prototype), method->method.name, made, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the prototype. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a name the page gave is an extension's, the case of ASCII letters aside. */
static int
webgl_extension_same(
	const struct wb_buffer *text,
	const char *name)
{
	const unsigned char *given;
	unsigned char left;
	unsigned char right;
	size_t length;
	size_t at;

	/* As long as the name. */
	length = strlen(name);
	if (text->length != length)
		return 0;

	/* Each byte, ASCII capitals as small letters. */
	given = (const unsigned char *)text->data;
	for (at = 0U; at < length; at++) {
		left = given[at];
		right = (unsigned char)name[at];
		if (left >= 'A' && left <= 'Z')
			left = (unsigned char)(left - 'A' + 'a');
		if (right >= 'A' && right <= 'Z')
			right = (unsigned char)(right - 'A' + 'a');
		if (left != right)
			return 0;
	}

	/* Succeeded: the same name. */
	return 1;
}

/* loseContext(): the function of WEBGL_lose_context's first method. */
static int
webgl_extension_lose_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_LOSE, 0U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* restoreContext(): the function of WEBGL_lose_context's second method. */
static int
webgl_extension_restore_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_LOSE, 1U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* createVertexArrayOES(): the function of OES_vertex_array_object's first method. */
static int
webgl_extension_create_vertex_array(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_VERTEX_ARRAY, 0U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* deleteVertexArrayOES(): the function of OES_vertex_array_object's second method. */
static int
webgl_extension_delete_vertex_array(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_VERTEX_ARRAY, 1U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* isVertexArrayOES(): the function of OES_vertex_array_object's third method. */
static int
webgl_extension_is_vertex_array(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_VERTEX_ARRAY, 2U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* bindVertexArrayOES(): the function of OES_vertex_array_object's fourth method. */
static int
webgl_extension_bind_vertex_array(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_VERTEX_ARRAY, 3U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* drawArraysInstancedANGLE(): the function of ANGLE_instanced_arrays' first method. */
static int
webgl_extension_draw_arrays(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_INSTANCED, 0U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* drawElementsInstancedANGLE(): the function of ANGLE_instanced_arrays' second method. */
static int
webgl_extension_draw_elements(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_INSTANCED, 1U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* vertexAttribDivisorANGLE(): the function of ANGLE_instanced_arrays' third method. */
static int
webgl_extension_divisor(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_INSTANCED, 2U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* drawBuffersWEBGL(): the function of WEBGL_draw_buffers' method. */
static int
webgl_extension_draw_buffers(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = webgl_extension_call(realm, this_value, WEBGL_EXT_DRAW_BUFFERS, 0U, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* Runs a method of an extension on its context; a receiver that is not the extension's object is illegal. */
static int
webgl_extension_call(
	struct vm_realm *realm,
	vm_value this_value,
	size_t index,
	size_t method,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_webgl_extension *body;
	struct webgl_method run;
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object whose internal cell is an extension's body. */
	body = NULL;
	is_object = vm_value_is_object(this_value);
	if (is_object) {
		object = vm_object_of(this_value);
		is_cell = vm_value_is_cell(object->internal);
		if (object->kind == VM_KIND_PLATFORM && is_cell) {
			cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
			if (cell->type == &webgl_extension_class.cell)
				body = (const struct bind_webgl_extension *)cell;
#else
			if (cell->type == &webgl_extension_type)
				body = (const struct bind_webgl_extension *)cell;
#endif
		}
	}

	/* Of the extension the method is of. */
	if (body == NULL || body->index != index) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/*
	 * The method on the context; an object of before a restore only refuses,
	 * but WEBGL_lose_context's works on whichever context there is.
	 */
	run = webgl_extensions[index].methods[method].method;
	if (index != WEBGL_EXT_LOSE && body->generation != body->webgl->generation) {
		run.run = webgl_expired_run;
		run.draws = 0;
	}
	status = bind_webgl_method_run(realm, body->webgl, &run, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* drawBuffersWEBGL(buffers). */
static int
webgl_draw_buffers_run(
	struct webgl_call *call,
	vm_value *result)
{
	const struct webgl_list *list;
	size_t count;

	/* A context the page left takes no call. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* A list longer than a framebuffer's places is refused by the layer whatever its length, which then fits its count. */
	list = &call->arguments[0].list;
	count = list->count;
	if (count > WEBGL_DRAW_BUFFERS_MOST)
		count = WEBGL_DRAW_BUFFERS_MOST;
	webgl_draw_buffers(call->context, call->name, list->data, (GLsizei)count);

	/* Succeeded: asked. */
	return 0;
}

/* loseContext(): the context alone is lost; one lost already refuses it, as the next getError tells. */
static int
webgl_lose_run(
	struct webgl_call *call,
	vm_value *result)
{
	int lost;

	/* A context the page left has nothing to lose. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* Lost already. */
	lost = webgl_context_lost(call->context);
	if (lost) {
		call->webgl->lost_operation = 1;
		return 0;
	}

	/* A loss of the page's own, which it may ask back once webglcontextlost is canceled. */
	call->webgl->record->by_page = 1;
	call->webgl->record->restorable = 0;
	call->webgl->record->restore_due = 0;

	/* Succeeded: it is lost; the call's end tells the page. */
	webgl_context_lose(call->context);
	webgl_drawing_weigh(call->webgl);
	return 0;
}

/* restoreContext(): asks for the context back; refused, the next getError tells so. */
static int
webgl_restore_run(
	struct webgl_call *call,
	vm_value *result)
{
	int error;

	/* A context the page left is not restored. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* Only a loss of the page's own that it canceled. */
	error = bind_webgl_restore_ask(call->webgl);
	if (error != 0)
		call->webgl->lost_operation = 1;

	/* Succeeded: asked, or refused. */
	return 0;
}

/* The methods of OES_vertex_array_object. */
static int
webgl_vertex_array_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *array;
	int answer;
	int status;

	/* A context the page left has none. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL) {
		if (call->operation == WEBGL_VERTEX_ARRAY_CREATE)
			*result = VM_VALUE_NULL;
		if (call->operation == WEBGL_VERTEX_ARRAY_IS)
			*result = VM_VALUE_FALSE;
		return 0;
	}

	/* The layer's call of the method. */
	switch (call->operation) {
	case WEBGL_VERTEX_ARRAY_CREATE:
		array = webgl_create_vertex_array(call->context);
		status = bind_webgl_wrap_vertex_array(call, array, 1, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_VERTEX_ARRAY_DELETE:
		webgl_delete_vertex_array(call->context, call->arguments[0].object);
		break;
	case WEBGL_VERTEX_ARRAY_IS:
		answer = webgl_is_vertex_array(call->context, call->arguments[0].object);
		*result = VM_VALUE_FALSE;
		if (answer)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_VERTEX_ARRAY_BIND:
		webgl_bind_vertex_array(call->context, call->arguments[0].object);
		break;
	default:
		break;
	}

	/* Succeeded: it ran. */
	return 0;
}

/* The methods of ANGLE_instanced_arrays. */
static int
webgl_instanced_run(
	struct webgl_call *call,
	vm_value *result)
{
	/* A context the page left does nothing. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* The layer's call of the method; a lost context does nothing there. */
	switch (call->operation) {
	case WEBGL_INSTANCED_ARRAYS:
		webgl_draw_arrays_instanced(call->context, call->arguments[0].number, call->arguments[1].integer,
		    call->arguments[2].integer, call->arguments[3].integer);
		break;
	case WEBGL_INSTANCED_ELEMENTS:
		webgl_draw_elements_instanced(call->context, call->arguments[0].number, call->arguments[1].integer,
		    call->arguments[2].number, call->arguments[3].offset, call->arguments[4].integer);
		break;
	case WEBGL_INSTANCED_DIVISOR:
		webgl_vertex_attrib_divisor(call->context, call->arguments[0].number, call->arguments[1].number);
		break;
	default:
		break;
	}

	/* Succeeded: it ran. */
	return 0;
}

/*
 * A method of an extension's object that a restore left behind: nothing but
 * its error, except that createVertexArrayOES still gives an object and
 * isVertexArrayOES still answers false.
 */
static int
webgl_expired_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *array;
	int status;

	/* A context the page left records nothing. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* An object no call takes. */
	if (call->operation == WEBGL_VERTEX_ARRAY_CREATE) {
		array = webgl_expired_vertex_array(call->context);
		status = bind_webgl_wrap_vertex_array(call, array, 1, result);
		return status;
	}

	/* Succeeded: refused. */
	if (call->operation == WEBGL_VERTEX_ARRAY_IS)
		*result = VM_VALUE_FALSE;
	webgl_extension_expired(call->context, call->name);
	return 0;
}
