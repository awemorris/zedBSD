/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext on shaders and programs.
 * webgl-call.c converts the arguments; the layer (webgl/) checks them,
 * records the errors and keeps the sources, the links and their tables.
 *
 * The layer takes names and sources as bytes.  A name is given as UTF-8, and
 * one with a zero character is refused here, since a C string would end at it
 * and name another.  A source is given as UTF-8 too, but the page's own
 * UTF-16 is kept on the shader's page object, so that getShaderSource gives
 * the same string back.
 */

#include "bind/webgl-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Which operation of this file a member is. */
enum webgl_program_operation {
	WEBGL_OP_ATTACH_SHADER,
	WEBGL_OP_BIND_ATTRIB_LOCATION,
	WEBGL_OP_COMPILE_SHADER,
	WEBGL_OP_CREATE_PROGRAM,
	WEBGL_OP_CREATE_SHADER,
	WEBGL_OP_DELETE_PROGRAM,
	WEBGL_OP_DELETE_SHADER,
	WEBGL_OP_DETACH_SHADER,
	WEBGL_OP_GET_ACTIVE_ATTRIB,
	WEBGL_OP_GET_ACTIVE_UNIFORM,
	WEBGL_OP_GET_ATTACHED_SHADERS,
	WEBGL_OP_GET_ATTRIB_LOCATION,
	WEBGL_OP_GET_PROGRAM_LOG,
	WEBGL_OP_GET_PROGRAM_PARAMETER,
	WEBGL_OP_GET_SHADER_LOG,
	WEBGL_OP_GET_SHADER_PARAMETER,
	WEBGL_OP_GET_PRECISION,
	WEBGL_OP_GET_SHADER_SOURCE,
	WEBGL_OP_IS_PROGRAM,
	WEBGL_OP_IS_SHADER,
	WEBGL_OP_LINK_PROGRAM,
	WEBGL_OP_SHADER_SOURCE,
	WEBGL_OP_USE_PROGRAM,
	WEBGL_OP_VALIDATE_PROGRAM
};

/* What an empty string's characters are read from. */
static const uint16_t webgl_no_units = 0U;

static int webgl_program_run(struct webgl_call *call, vm_value *result);
static void webgl_program_left(int operation, vm_value *result);
static int webgl_program_answer(struct webgl_call *call, vm_value *result);
static int webgl_location_answer(struct webgl_call *call, vm_value *result);
static int webgl_source_give(struct webgl_call *call);
static int webgl_source_answer(struct webgl_call *call, vm_value *result);
static int webgl_log_answer(struct webgl_call *call, vm_value *result);
static int webgl_text_value(struct vm_realm *realm, const char *text, size_t bytes, vm_value *result);
static int webgl_attached_answer(struct webgl_call *call, vm_value *result);
static int webgl_active_answer(struct webgl_call *call, vm_value *result);
static int webgl_precision_answer(struct webgl_call *call, vm_value *result);

/* The operations of the shaders and the programs.  The table is constant for the life of the program. */
const struct webgl_method webgl_program_methods[] = {
	{ "attachShader", "PS", 0, WEBGL_OP_ATTACH_SHADER, webgl_program_run },
	{ "bindAttribLocation", "PeN", 0, WEBGL_OP_BIND_ATTRIB_LOCATION, webgl_program_run },
	{ "compileShader", "S", 0, WEBGL_OP_COMPILE_SHADER, webgl_program_run },
	{ "createProgram", "", 0, WEBGL_OP_CREATE_PROGRAM, webgl_program_run },
	{ "createShader", "e", 0, WEBGL_OP_CREATE_SHADER, webgl_program_run },
	{ "deleteProgram", "p", 0, WEBGL_OP_DELETE_PROGRAM, webgl_program_run },
	{ "deleteShader", "s", 0, WEBGL_OP_DELETE_SHADER, webgl_program_run },
	{ "detachShader", "PS", 0, WEBGL_OP_DETACH_SHADER, webgl_program_run },
	{ "getActiveAttrib", "Pe", 0, WEBGL_OP_GET_ACTIVE_ATTRIB, webgl_program_run },
	{ "getActiveUniform", "Pe", 0, WEBGL_OP_GET_ACTIVE_UNIFORM, webgl_program_run },
	{ "getAttachedShaders", "P", 0, WEBGL_OP_GET_ATTACHED_SHADERS, webgl_program_run },
	{ "getAttribLocation", "PN", 0, WEBGL_OP_GET_ATTRIB_LOCATION, webgl_program_run },
	{ "getProgramInfoLog", "P", 0, WEBGL_OP_GET_PROGRAM_LOG, webgl_program_run },
	{ "getProgramParameter", "Pe", 0, WEBGL_OP_GET_PROGRAM_PARAMETER, webgl_program_run },
	{ "getShaderInfoLog", "S", 0, WEBGL_OP_GET_SHADER_LOG, webgl_program_run },
	{ "getShaderParameter", "Se", 0, WEBGL_OP_GET_SHADER_PARAMETER, webgl_program_run },
	{ "getShaderPrecisionFormat", "ee", 0, WEBGL_OP_GET_PRECISION, webgl_program_run },
	{ "getShaderSource", "S", 0, WEBGL_OP_GET_SHADER_SOURCE, webgl_program_run },
	{ "isProgram", "p", 0, WEBGL_OP_IS_PROGRAM, webgl_program_run },
	{ "isShader", "s", 0, WEBGL_OP_IS_SHADER, webgl_program_run },
	{ "linkProgram", "P", 0, WEBGL_OP_LINK_PROGRAM, webgl_program_run },
	{ "shaderSource", "ST", 0, WEBGL_OP_SHADER_SOURCE, webgl_program_run },
	{ "useProgram", "p", 0, WEBGL_OP_USE_PROGRAM, webgl_program_run },
	{ "validateProgram", "P", 0, WEBGL_OP_VALIDATE_PROGRAM, webgl_program_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Runs one operation of the shaders or the programs. */
static int
webgl_program_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_context *context;
	const union webgl_argument *argument;
	int status;
	int is_object;

	/* A context the page left does nothing, and answers as WebGL says of a lost one. */
	*result = VM_VALUE_UNDEFINED;
	context = call->context;
	argument = call->arguments;
	if (context == NULL) {
		webgl_program_left(call->operation, result);
		return 0;
	}

	/* One operation of the layer each; those that answer make the page's value after the layer is done. */
	switch (call->operation) {
	case WEBGL_OP_ATTACH_SHADER:
		webgl_attach_shader(context, argument[0].object, argument[1].object);
		break;
	case WEBGL_OP_BIND_ATTRIB_LOCATION:
		if (call->zero_text) {
			webgl_refuse_name(context, call->name);
			break;
		}
		webgl_bind_attrib_location(context, argument[0].object, argument[1].number, wb_buffer_string(&call->text));
		break;
	case WEBGL_OP_COMPILE_SHADER:
		webgl_compile_shader(context, argument[0].object);
		break;
	case WEBGL_OP_CREATE_PROGRAM:
	case WEBGL_OP_CREATE_SHADER:
	case WEBGL_OP_GET_PROGRAM_PARAMETER:
	case WEBGL_OP_GET_SHADER_PARAMETER:
		status = webgl_program_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_DELETE_PROGRAM:
		webgl_delete_program(context, argument[0].object);
		break;
	case WEBGL_OP_DELETE_SHADER:
		webgl_delete_shader(context, argument[0].object);
		break;
	case WEBGL_OP_DETACH_SHADER:
		webgl_detach_shader(context, argument[0].object, argument[1].object);
		break;
	case WEBGL_OP_GET_ACTIVE_ATTRIB:
	case WEBGL_OP_GET_ACTIVE_UNIFORM:
		status = webgl_active_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_GET_ATTACHED_SHADERS:
		status = webgl_attached_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_GET_ATTRIB_LOCATION:
		status = webgl_location_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_GET_PROGRAM_LOG:
	case WEBGL_OP_GET_SHADER_LOG:
		status = webgl_log_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_GET_PRECISION:
		status = webgl_precision_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_GET_SHADER_SOURCE:
		status = webgl_source_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_IS_PROGRAM:
		is_object = webgl_is_program(context, argument[0].object);
		*result = VM_VALUE_FALSE;
		if (is_object)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_OP_IS_SHADER:
		is_object = webgl_is_shader(context, argument[0].object);
		*result = VM_VALUE_FALSE;
		if (is_object)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_OP_LINK_PROGRAM:
		webgl_link_program(context, argument[0].object);
		break;
	case WEBGL_OP_SHADER_SOURCE:
		status = webgl_source_give(call);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_USE_PROGRAM:
		webgl_use_program(context, argument[0].object);
		break;
	case WEBGL_OP_VALIDATE_PROGRAM:
		webgl_validate_program(context, argument[0].object);
		break;
	default:
		break;
	}

	/* Succeeded: the operation ran. */
	return 0;
}

/* What the members that answer give once the page left the context: null, false or -1. */
static void
webgl_program_left(
	int operation,
	vm_value *result)
{
	/* The kind of answer of each member that has one. */
	switch (operation) {
	case WEBGL_OP_CREATE_PROGRAM:
	case WEBGL_OP_CREATE_SHADER:
	case WEBGL_OP_GET_ACTIVE_ATTRIB:
	case WEBGL_OP_GET_ACTIVE_UNIFORM:
	case WEBGL_OP_GET_ATTACHED_SHADERS:
	case WEBGL_OP_GET_PROGRAM_LOG:
	case WEBGL_OP_GET_PROGRAM_PARAMETER:
	case WEBGL_OP_GET_SHADER_LOG:
	case WEBGL_OP_GET_SHADER_PARAMETER:
	case WEBGL_OP_GET_PRECISION:
	case WEBGL_OP_GET_SHADER_SOURCE:
		*result = VM_VALUE_NULL;
		break;
	case WEBGL_OP_IS_PROGRAM:
	case WEBGL_OP_IS_SHADER:
		*result = VM_VALUE_FALSE;
		break;
	case WEBGL_OP_GET_ATTRIB_LOCATION:
		*result = vm_value_int32(-1);
		break;
	default:
		break;
	}
}

/* createShader, createProgram and the parameter queries: the layer is done before the page's value is made. */
static int
webgl_program_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *object;
	struct webgl_value value;
	int status;

	/* A new shader or program, or null when the layer gives none; the wrapper takes its hold. */
	if (call->operation == WEBGL_OP_CREATE_PROGRAM || call->operation == WEBGL_OP_CREATE_SHADER) {
		if (call->operation == WEBGL_OP_CREATE_PROGRAM)
			object = webgl_create_program(call->context);
		else
			object = webgl_create_shader(call->context, call->arguments[0].number);
		status = bind_webgl_wrap(call->realm, object, 1, result);
		return status;
	}

	/* The answer of a query. */
	if (call->operation == WEBGL_OP_GET_SHADER_PARAMETER)
		webgl_get_shader_parameter(call->context, call->arguments[0].object, call->arguments[1].number, &value);
	else
		webgl_get_program_parameter(call->context, call->arguments[0].object, call->arguments[1].number, &value);
	status = bind_webgl_value(call->realm, &value, result);

	/* Reports the value made, or why not. */
	return status;
}

/* getAttribLocation: the place, -1 for a name with a zero character or when the layer has none. */
static int
webgl_location_answer(
	struct webgl_call *call,
	vm_value *result)
{
	GLint location;

	/* A C string cannot carry a zero character, so the layer is not asked. */
	if (call->zero_text) {
		webgl_refuse_name(call->context, call->name);
		*result = vm_value_int32(-1);
		return 0;
	}
	location = webgl_get_attrib_location(call->context, call->arguments[0].object, wb_buffer_string(&call->text));

	/* Succeeded: the place. */
	*result = vm_value_int32((int32_t)location);
	return 0;
}

/*
 * shaderSource: the layer is given the source's UTF-8, and the page's UTF-16
 * is kept on the shader's object when the layer took it.
 */
static int
webgl_source_give(
	struct webgl_call *call)
{
	struct webgl_object *shader;
	struct wb_buffer utf8;
	const char *kept;
	size_t bytes;
	int alive;
	int differs;
	int error;

	/* The bytes the layer keeps; a surrogate without its pair becomes U+FFFD. */
	shader = call->arguments[0].object;
	wb_buffer_init(&utf8);
	error = wb_units_to_utf8(call->source.data, call->source.length, &utf8);
	if (error != 0) {
		wb_buffer_release(&utf8);
		return error;
	}

	/* A shader that is there takes it; the layer records why another does not. */
	alive = webgl_is_shader(call->context, shader);
	webgl_shader_source(call->context, shader, wb_buffer_string(&utf8), utf8.length);

	/* The page's string replaces the kept one only when the layer now has its bytes. */
	if (alive) {
		kept = webgl_get_shader_source(call->context, shader, &bytes);
		if (kept != NULL && bytes == utf8.length) {
			differs = 0;
			if (bytes != 0U)
				differs = memcmp(kept, utf8.data, bytes);
			if (differs == 0)
				bind_webgl_source_keep(call->realm->heap, shader, &call->source);
		}
	}
	wb_buffer_release(&utf8);

	/* Succeeded: the call ran. */
	return 0;
}

/* getShaderSource: the string the page gave, or null when the layer refuses the shader. */
static int
webgl_source_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *shader;
	const uint16_t *units;
	const char *kept;
	size_t bytes;
	size_t length;
	int held;
	int status;

	/* The layer checks the shader and records why not. */
	*result = VM_VALUE_NULL;
	shader = call->arguments[0].object;
	kept = webgl_get_shader_source(call->context, shader, &bytes);
	if (kept == NULL)
		return 0;

	/* The page's own UTF-16, which the pinned argument keeps over the making of the string. */
	held = bind_webgl_source_kept(shader, &units, &length);
	if (held) {
		if (units == NULL)
			units = &webgl_no_units;
		status = bind_units(call->realm, units, length, result);
		return status;
	}

	/* A page object made anew for the shader has only the layer's bytes. */
	status = webgl_text_value(call->realm, kept, bytes, result);
	if (status != 0)
		return status;

	/* Succeeded: the source. */
	return 0;
}

/* getShaderInfoLog and getProgramInfoLog: the layer's copy, which is freed, as a string; null when the layer gave none. */
static int
webgl_log_answer(
	struct webgl_call *call,
	vm_value *result)
{
	size_t length;
	char *log;
	int status;

	/* A refused or lost context has none. */
	*result = VM_VALUE_NULL;
	if (call->operation == WEBGL_OP_GET_SHADER_LOG)
		log = webgl_get_shader_info_log(call->context, call->arguments[0].object);
	else
		log = webgl_get_program_info_log(call->context, call->arguments[0].object);
	if (log == NULL)
		return 0;

	/* The string of the log, and the copy goes whatever it reports. */
	length = strlen(log);
	status = webgl_text_value(call->realm, log, length, result);
	free(log);
	if (status != 0)
		return status;

	/* Succeeded: the log. */
	return 0;
}

/* Makes a string of a text in UTF-8. */
static int
webgl_text_value(
	struct vm_realm *realm,
	const char *text,
	size_t bytes,
	vm_value *result)
{
	struct wb_units units;
	const uint16_t *characters;
	int status;

	/* The characters, then the string of them. */
	wb_units_init(&units);
	status = wb_utf8_to_units((const unsigned char *)text, bytes, &units);
	if (status == 0) {
		characters = units.data;
		if (characters == NULL)
			characters = &webgl_no_units;
		status = bind_units(realm, characters, units.length, result);
	}
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the string. */
	return 0;
}

/* getAttachedShaders: a new Array of the page's shaders, or null when the layer gives none. */
static int
webgl_attached_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *shaders[2];
	struct vm_realm *realm;
	struct vm_object *array;
	vm_value made;
	vm_value shader;
	size_t mark;
	unsigned count;
	unsigned at;
	int answered;
	int status;

	/* The layer's shaders, which the pinned program holds. */
	*result = VM_VALUE_NULL;
	answered = webgl_get_attached_shaders(call->context, call->arguments[0].object, shaders, &count);
	if (!answered)
		return 0;

	/* The array, kept in a slot while its elements are made and defined. */
	realm = call->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &shader);
	status = bind_array_create(realm, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_value_cell(array);

	/* One element each shader: the page's object of it. */
	for (at = 0U; at < count; at++) {
		status = bind_webgl_wrap(realm, shaders[at], 0, &shader);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_object_define(realm->heap, vm_object_of(made), vm_value_int32((int32_t)at), shader, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the new array. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* getActiveAttrib and getActiveUniform: a WebGLActiveInfo, or null when the layer has none. */
static int
webgl_active_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_active active;
	int answered;
	int status;

	/* The layer's answer, whose name is this call's to free. */
	*result = VM_VALUE_NULL;
	if (call->operation == WEBGL_OP_GET_ACTIVE_ATTRIB)
		answered = webgl_get_active_attrib(call->context, call->arguments[0].object, call->arguments[1].number, &active);
	else
		answered = webgl_get_active_uniform(call->context, call->arguments[0].object, call->arguments[1].number, &active);
	if (!answered)
		return 0;

	/* The page's object, which copies the name. */
	status = bind_webgl_wrap_info(call->realm, &active, result);
	free(active.name);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}

/* getShaderPrecisionFormat: a WebGLShaderPrecisionFormat, or null when the call is refused. */
static int
webgl_precision_answer(
	struct webgl_call *call,
	vm_value *result)
{
	GLint range[2];
	GLint bits;
	int answered;
	int status;

	/* The layer's numbers. */
	*result = VM_VALUE_NULL;
	answered = webgl_get_shader_precision_format(call->context, call->arguments[0].number, call->arguments[1].number, range, &bits);
	if (!answered)
		return 0;

	/* The page's object of them. */
	status = bind_webgl_wrap_precision(call->realm, range, bits, result);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}
