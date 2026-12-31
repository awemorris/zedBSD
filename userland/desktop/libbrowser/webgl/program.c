/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shaders and programs of a page: their sources and compiles, the links
 * and what a link gave, the program in use, and when each is gone.
 *
 * A page's delete only marks an object while something uses it.  A shader is
 * handed to OpenGL ES's delete at once, which keeps it while a program has it.
 * A program in use is not: the layer's own drawing uses other programs, which
 * would make OpenGL ES let a deleted one go at once, so the layer deletes it
 * when the page stops using it.  Names OpenGL ES let go are set to 0, since it
 * gives them again.
 */

#include "webgl/internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The longest source the compiler takes (GLSL_WEBGL_SOURCE_BYTES of libGLESv2). */
#define PROGRAM_SOURCE_BYTES		1048576U

/* The room for the name of an active attribute or uniform. */
#define PROGRAM_NAME_BYTES		1024

/*
 * A page's shader.  It keeps the source the page gave, which only compileShader
 * gives to OpenGL ES, and whether the last compile worked.  attached counts the
 * programs that have it.
 */
struct webgl_shader {
	struct webgl_object object;
	GLenum type;
	char *source;
	size_t bytes;
	char *log;
	int compiled;
	unsigned attached;
};

/*
 * A page's program.  It holds the shaders attached.  current is nonzero while
 * the page uses it, released once OpenGL ES's delete was called.
 */
struct webgl_program {
	struct webgl_object object;
	struct webgl_shader *vertex;
	struct webgl_shader *fragment;
	struct webgl_link link;

	/* The attributes the last link reads, by location; meaningful while it is linked. */
	struct webgl_inputs inputs;

	char *log;
	int validated;
	int current;
	int released;
};

static int program_object_of(struct webgl_context *context, const struct webgl_object *object, enum webgl_kind kind, const char *function);
static struct webgl_shader *program_shader_usable(struct webgl_context *context, struct webgl_object *object, const char *function);
static struct webgl_shader *program_shader_ready(struct webgl_context *context, struct webgl_object *object, const char *function);
static struct webgl_program *program_usable(struct webgl_context *context, struct webgl_object *object, const char *function);
static int program_shader_alive(const struct webgl_shader *shader);
static int program_alive(const struct webgl_program *program);
static void program_release(struct webgl_program *program);
static void program_let_shaders(struct webgl_program *program);
static void program_let_go(struct webgl_shader *shader);
static void program_unbind(struct webgl_object *previous);
static void program_link_reset(struct webgl_context *context, struct webgl_program *program);
static void program_link_free(struct webgl_link *link);
static int program_tables_read(struct webgl_program *program);
static int program_uniforms_read(struct webgl_program *program);
static int program_attributes_read(struct webgl_program *program);
static void program_inputs_fill(struct webgl_program *program);
static unsigned program_attribute_columns(GLenum type);
static GLenum program_attribute_base(GLenum type);
static char *program_text_copy(const char *text);
static char *program_text_give(struct webgl_context *context, const char *text, const char *function);
static char *program_shader_log(GLuint name);
static char *program_program_log(GLuint name);
static void program_active_clear(struct webgl_active *active);
static void program_answer_bool(struct webgl_value *value, int on);
static void program_answer_int(struct webgl_value *value, GLint number);

/*
 * Makes a shader of a type.
 */
struct webgl_object *
webgl_create_shader(
	struct webgl_context *context,
	GLenum type)
{
	struct webgl_object *object;
	struct webgl_shader *shader;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of, whatever the type. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_SHADER, sizeof(*shader));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The two types WebGL has. */
	if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) {
		webgl_error(context, "createShader", GL_INVALID_ENUM, "type is not a shader type");
		return NULL;
	}

	/* The shader of OpenGL ES (a failure it records itself). */
	name = glCreateShader(type);
	if (name == 0U)
		return NULL;

	/* The object of it. */
	object = webgl_object_make(context, WEBGL_SHADER, sizeof(*shader), name);
	if (object == NULL) {
		glDeleteShader(name);
		webgl_error(context, "createShader", GL_OUT_OF_MEMORY, "no memory");
		return NULL;
	}
	shader = (struct webgl_shader *)object;
	shader->type = type;

	/* Succeeded: the shader. */
	return object;
}

/*
 * Deletes a shader, which lives on while a program has it.
 */
void
webgl_delete_shader(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_shader *shader;
	int begun;
	int mine;

	/* Deleting no object does nothing. */
	if (object == NULL)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A second delete does nothing, nor one of a shader of a context that went. */
	if (object->deleted)
		return;

	/* One of this context's shaders. */
	mine = program_object_of(context, object, WEBGL_SHADER, "deleteShader");
	if (!mine)
		return;

	/* OpenGL ES keeps the name while a program has it. */
	object->deleted = 1;
	glDeleteShader(object->name);
	shader = (struct webgl_shader *)object;
	if (shader->attached == 0U)
		object->name = 0U;
}

/*
 * Tells whether an object is a shader of the context that is still there.
 */
int
webgl_is_shader(
	struct webgl_context *context,
	const struct webgl_object *object)
{
	int lost;
	int alive;

	/* A lost context has none. */
	lost = webgl_context_lost(context);
	if (lost || object == NULL)
		return 0;

	/* One of this context's shaders. */
	if (object->context != context || object->kind != WEBGL_SHADER)
		return 0;
	alive = program_shader_alive((const struct webgl_shader *)object);

	/* Succeeded: whether it is still there. */
	return alive;
}

/*
 * Keeps a shader's source.  Its compile does not change until compileShader.
 */
void
webgl_shader_source(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *source,
	size_t bytes)
{
	struct webgl_shader *shader;
	char *copy;

	/* A shader that is there. */
	shader = program_shader_ready(context, object, "shaderSource");
	if (shader == NULL)
		return;

	/* The copy, with a terminator after the page's bytes. */
	copy = NULL;
	if (bytes < SIZE_MAX)
		copy = malloc(bytes + 1U);
	if (copy == NULL) {
		webgl_error(context, "shaderSource", GL_OUT_OF_MEMORY, "no memory");
		return;
	}
	if (bytes != 0U)
		memcpy(copy, source, bytes);
	copy[bytes] = '\0';

	/* The new source replaces the old one. */
	free(shader->source);
	shader->source = copy;
	shader->bytes = bytes;
}

/*
 * Compiles a shader's source as a page's, of the context's version.
 */
void
webgl_compile_shader(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_shader *shader;
	const GLchar *source;
	const char *zero;
	GLint length;
	GLint status;

	/* A shader that is there. */
	shader = program_shader_ready(context, object, "compileShader");
	if (shader == NULL)
		return;

	/* The earlier result goes. */
	free(shader->log);
	shader->log = NULL;
	shader->compiled = 0;

	/* A source the compiler would not take is refused here. */
	source = shader->source;
	if (source == NULL)
		source = "";
	if (shader->bytes > PROGRAM_SOURCE_BYTES) {
		shader->log = program_text_copy("0:0: error: the shader is longer than 1048576 bytes\n");
		return;
	}
	zero = memchr(source, '\0', shader->bytes);
	if (zero != NULL) {
		shader->log = program_text_copy("0:0: error: the source has a zero character\n");
		return;
	}

	/* The source to OpenGL ES, and compiled as a page's. */
	length = (GLint)shader->bytes;
	glShaderSource(shader->object.name, 1, &source, &length);
	glCompileWebShaderZEDBSD(shader->object.name, context->version, context->shader_extensions);

	/* The result and the log. */
	status = GL_FALSE;
	glGetShaderiv(shader->object.name, GL_COMPILE_STATUS, &status);
	if (status != GL_FALSE)
		shader->compiled = 1;
	shader->log = program_shader_log(shader->object.name);
}

/*
 * Gives the source the page gave a shader.
 */
const char *
webgl_get_shader_source(
	struct webgl_context *context,
	struct webgl_object *object,
	size_t *bytes)
{
	struct webgl_shader *shader;

	*bytes = 0U;

	/* A shader that is there. */
	shader = program_shader_ready(context, object, "getShaderSource");
	if (shader == NULL)
		return NULL;

	/* None given yet is an empty one. */
	if (shader->source == NULL)
		return "";
	*bytes = shader->bytes;

	/* Succeeded: the source. */
	return shader->source;
}

/*
 * Gives a copy of a shader's log.
 */
char *
webgl_get_shader_info_log(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_shader *shader;
	char *copy;

	/* A shader that is there. */
	shader = program_shader_ready(context, object, "getShaderInfoLog");
	if (shader == NULL)
		return NULL;
	copy = program_text_give(context, shader->log, "getShaderInfoLog");

	/* Succeeded: the copy, or NULL without memory. */
	return copy;
}

/*
 * Answers getShaderParameter.
 */
void
webgl_get_shader_parameter(
	struct webgl_context *context,
	struct webgl_object *object,
	GLenum parameter,
	struct webgl_value *value)
{
	struct webgl_shader *shader;

	memset(value, 0, sizeof(*value));

	/* A shader that is there. */
	shader = program_shader_ready(context, object, "getShaderParameter");
	if (shader == NULL)
		return;

	/* The three parameters WebGL has. */
	switch (parameter) {
	case GL_SHADER_TYPE:
		value->kind = WEBGL_VALUE_UINT;
		value->count = 1U;
		value->as.unsigneds[0] = shader->type;
		return;
	case GL_DELETE_STATUS:
		program_answer_bool(value, shader->object.deleted);
		return;
	case GL_COMPILE_STATUS:
		program_answer_bool(value, shader->compiled);
		return;
	default:
		break;
	}

	webgl_error(context, "getShaderParameter", GL_INVALID_ENUM, "pname is not a shader parameter");
}

/*
 * Answers getShaderPrecisionFormat: every precision is a 32-bit float or int.
 */
int
webgl_get_shader_precision_format(
	struct webgl_context *context,
	GLenum type,
	GLenum precision,
	GLint *range,
	GLint *bits)
{
	int lost;

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* The two shader types and the six precisions. */
	if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) {
		webgl_error(context, "getShaderPrecisionFormat", GL_INVALID_ENUM, "shadertype is not a shader type");
		return 0;
	}
	if (precision < GL_LOW_FLOAT || precision > GL_HIGH_INT) {
		webgl_error(context, "getShaderPrecisionFormat", GL_INVALID_ENUM, "precisiontype is not a precision");
		return 0;
	}

	/* IEEE single precision for the floats, two's complement for the ints. */
	range[0] = 127;
	range[1] = 127;
	*bits = 23;
	if (precision >= GL_LOW_INT) {
		range[0] = 31;
		range[1] = 30;
		*bits = 0;
	}

	/* Succeeded: answered. */
	return 1;
}

/*
 * Makes a program.
 */
struct webgl_object *
webgl_create_program(
	struct webgl_context *context)
{
	struct webgl_object *object;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_PROGRAM, sizeof(struct webgl_program));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The program of OpenGL ES (a failure it records itself). */
	name = glCreateProgram();
	if (name == 0U)
		return NULL;

	/* The object of it. */
	object = webgl_object_make(context, WEBGL_PROGRAM, sizeof(struct webgl_program), name);
	if (object == NULL) {
		glDeleteProgram(name);
		webgl_error(context, "createProgram", GL_OUT_OF_MEMORY, "no memory");
		return NULL;
	}

	/* Succeeded: the program. */
	return object;
}

/*
 * Deletes a program, which lives on while it is in use.
 */
void
webgl_delete_program(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_program *program;
	int begun;
	int mine;

	/* Deleting no object does nothing. */
	if (object == NULL)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A second delete does nothing, nor one of a program of a context that went. */
	if (object->deleted)
		return;

	/* One of this context's programs. */
	mine = program_object_of(context, object, WEBGL_PROGRAM, "deleteProgram");
	if (!mine)
		return;

	/* In use: it goes when it is left. */
	object->deleted = 1;
	program = (struct webgl_program *)object;
	if (!program->current)
		program_release(program);
}

/*
 * Tells whether an object is a program of the context that is still there.
 */
int
webgl_is_program(
	struct webgl_context *context,
	const struct webgl_object *object)
{
	int lost;
	int alive;

	/* A lost context has none. */
	lost = webgl_context_lost(context);
	if (lost || object == NULL)
		return 0;

	/* One of this context's programs. */
	if (object->context != context || object->kind != WEBGL_PROGRAM)
		return 0;
	alive = program_alive((const struct webgl_program *)object);

	/* Succeeded: whether it is still there. */
	return alive;
}

/*
 * Attaches a shader to a program, one of each type.
 */
void
webgl_attach_shader(
	struct webgl_context *context,
	struct webgl_object *object,
	struct webgl_object *shader_object)
{
	struct webgl_program *program;
	struct webgl_shader *shader;
	struct webgl_shader **slot;

	/* A program and a shader that are there. */
	program = program_usable(context, object, "attachShader");
	if (program == NULL)
		return;
	shader = program_shader_usable(context, shader_object, "attachShader");
	if (shader == NULL)
		return;

	/* The place of its type, which must be free (also of itself). */
	slot = &program->fragment;
	if (shader->type == GL_VERTEX_SHADER)
		slot = &program->vertex;
	if (*slot != NULL) {
		webgl_error(context, "attachShader", GL_INVALID_OPERATION, "a shader of that type is attached");
		return;
	}

	/* Attached, and held by the program. */
	glAttachShader(program->object.name, shader->object.name);
	webgl_object_retain(&shader->object);
	shader->attached++;
	*slot = shader;
}

/*
 * Detaches a shader from a program.
 */
void
webgl_detach_shader(
	struct webgl_context *context,
	struct webgl_object *object,
	struct webgl_object *shader_object)
{
	struct webgl_program *program;
	struct webgl_shader *shader;

	/* A program and a shader that are there. */
	program = program_usable(context, object, "detachShader");
	if (program == NULL)
		return;
	shader = program_shader_usable(context, shader_object, "detachShader");
	if (shader == NULL)
		return;

	/* The place that has it. */
	if (program->vertex == shader) {
		program->vertex = NULL;
	} else if (program->fragment == shader) {
		program->fragment = NULL;
	} else {
		webgl_error(context, "detachShader", GL_INVALID_OPERATION, "the shader is not attached");
		return;
	}

	/* Let go; a deleted one goes with it. */
	glDetachShader(program->object.name, shader->object.name);
	program_let_go(shader);
}

/*
 * Gives the shaders attached to a program.
 */
int
webgl_get_attached_shaders(
	struct webgl_context *context,
	struct webgl_object *object,
	struct webgl_object **shaders,
	unsigned *count)
{
	struct webgl_program *program;
	unsigned found;

	*count = 0U;

	/* A program that is there. */
	program = program_usable(context, object, "getAttachedShaders");
	if (program == NULL)
		return 0;

	/* The vertex shader, then the fragment shader. */
	found = 0U;
	if (program->vertex != NULL) {
		shaders[found] = &program->vertex->object;
		found++;
	}
	if (program->fragment != NULL) {
		shaders[found] = &program->fragment->object;
		found++;
	}
	*count = found;

	/* Succeeded: answered. */
	return 1;
}

/*
 * Links a program's shaders.  Without two compiled shaders it fails without an
 * error.  Every link makes the uniform places of the earlier ones invalid.
 */
void
webgl_link_program(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_program *program;
	GLint status;
	GLuint name;
	int ready;
	int read;

	/* A program that is there. */
	program = program_usable(context, object, "linkProgram");
	if (program == NULL)
		return;
	program_link_reset(context, program);

	/* Both shaders, each compiled. */
	ready = 0;
	if (program->vertex != NULL && program->fragment != NULL) {
		if (program->vertex->compiled && program->fragment->compiled)
			ready = 1;
	}

	/* The link of OpenGL ES, its log and its tables. */
	if (ready) {
		status = GL_FALSE;
		glLinkProgram(program->object.name);
		glGetProgramiv(program->object.name, GL_LINK_STATUS, &status);
		program->log = program_program_log(program->object.name);
		if (status != GL_FALSE) {
			read = program_tables_read(program);
			if (!read)
				webgl_error(context, "linkProgram", GL_OUT_OF_MEMORY, "no memory");
		}
	} else {
		program->log = program_text_copy("error: a program needs a compiled vertex shader and a compiled fragment shader\n");
	}

	/* The program in use stays in use, with the new link when it worked. */
	if (program->current) {
		name = webgl_program_name_in_use(context);
		glUseProgram(name);
	}
}

/*
 * Takes a linked program into use, or leaves none.
 */
void
webgl_use_program(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_object *previous;
	struct webgl_program *program;
	GLuint name;
	int begun;

	/* A lost context does nothing. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A linked program, or none. */
	program = NULL;
	name = 0U;
	if (object != NULL) {
		program = program_usable(context, object, "useProgram");
		if (program == NULL)
			return;
		if (!program->link.linked) {
			webgl_error(context, "useProgram", GL_INVALID_OPERATION, "the program is not linked");
			return;
		}
		name = program->object.name;
	}

	/* The new one held and in use. */
	previous = context->bindings.program;
	if (program != NULL && previous != object) {
		webgl_object_retain(object);
		program->current = 1;
	}
	context->bindings.program = object;
	glUseProgram(name);

	/* The one before is left. */
	if (previous != object)
		program_unbind(previous);
}

/*
 * Records whether a program is fit to draw with: whether it is linked.
 */
void
webgl_validate_program(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_program *program;

	/* A program that is there. */
	program = program_usable(context, object, "validateProgram");
	if (program == NULL)
		return;

	/* OpenGL ES says no more than the link does. */
	glValidateProgram(program->object.name);
	program->validated = program->link.linked;
}

/*
 * Answers getProgramParameter.
 */
void
webgl_get_program_parameter(
	struct webgl_context *context,
	struct webgl_object *object,
	GLenum parameter,
	struct webgl_value *value)
{
	struct webgl_program *program;
	GLint attached;

	memset(value, 0, sizeof(*value));

	/* A program that is there. */
	program = program_usable(context, object, "getProgramParameter");
	if (program == NULL)
		return;

	/* The parameters WebGL 1 has. */
	switch (parameter) {
	case GL_DELETE_STATUS:
		program_answer_bool(value, program->object.deleted);
		return;
	case GL_LINK_STATUS:
		program_answer_bool(value, program->link.linked);
		return;
	case GL_VALIDATE_STATUS:
		program_answer_bool(value, program->validated);
		return;
	case GL_ATTACHED_SHADERS:
		attached = 0;
		if (program->vertex != NULL)
			attached++;
		if (program->fragment != NULL)
			attached++;
		program_answer_int(value, attached);
		return;
	case GL_ACTIVE_ATTRIBUTES:
		program_answer_int(value, (GLint)program->link.attribute_count);
		return;
	case GL_ACTIVE_UNIFORMS:
		program_answer_int(value, (GLint)program->link.uniform_count);
		return;
	default:
		break;
	}

	webgl_error(context, "getProgramParameter", GL_INVALID_ENUM, "pname is not a program parameter");
}

/*
 * Gives a copy of a program's link log.
 */
char *
webgl_get_program_info_log(
	struct webgl_context *context,
	struct webgl_object *object)
{
	struct webgl_program *program;
	char *copy;

	/* A program that is there. */
	program = program_usable(context, object, "getProgramInfoLog");
	if (program == NULL)
		return NULL;
	copy = program_text_give(context, program->log, "getProgramInfoLog");

	/* Succeeded: the copy, or NULL without memory. */
	return copy;
}

/*
 * Gives an attribute a place for the program's next link.
 */
void
webgl_bind_attrib_location(
	struct webgl_context *context,
	struct webgl_object *object,
	GLuint index,
	const char *name)
{
	struct webgl_program *program;
	int allowed;
	int reserved;

	/* A program that is there, and a place it can have. */
	program = program_usable(context, object, "bindAttribLocation");
	if (program == NULL)
		return;
	if (index >= (GLuint)context->limits.vertex_attributes) {
		webgl_error(context, "bindAttribLocation", GL_INVALID_VALUE, "the index is not an attribute");
		return;
	}

	/* A name a page may give. */
	allowed = webgl_name_check(context, name, "bindAttribLocation");
	if (!allowed)
		return;
	reserved = webgl_name_reserved(name);
	if (reserved) {
		webgl_error(context, "bindAttribLocation", GL_INVALID_OPERATION, "the name is reserved");
		return;
	}

	/* Kept by OpenGL ES for the next link. */
	glBindAttribLocation(program->object.name, index, name);
}

/*
 * Gives the place of an active attribute, or -1.
 */
GLint
webgl_get_attrib_location(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *name)
{
	struct webgl_program *program;
	unsigned index;
	int allowed;
	int reserved;
	int differs;

	/* A program that is there, and a name a page may give. */
	program = program_usable(context, object, "getAttribLocation");
	if (program == NULL)
		return -1;
	allowed = webgl_name_check(context, name, "getAttribLocation");
	if (!allowed)
		return -1;

	/* Of a linked program. */
	if (!program->link.linked) {
		webgl_error(context, "getAttribLocation", GL_INVALID_OPERATION, "the program is not linked");
		return -1;
	}

	/* A reserved name has none. */
	reserved = webgl_name_reserved(name);
	if (reserved)
		return -1;

	/* The attribute of that name. */
	for (index = 0U; index < program->link.attribute_count; index++) {
		differs = strcmp(program->link.attributes[index].name, name);
		if (differs == 0)
			return program->link.attributes[index].location;
	}

	/* None. */
	return -1;
}

/*
 * Gives one of a program's active attributes.
 */
int
webgl_get_active_attrib(
	struct webgl_context *context,
	struct webgl_object *object,
	GLuint index,
	struct webgl_active *active)
{
	struct webgl_program *program;
	const struct webgl_attribute *attribute;

	program_active_clear(active);

	/* A program that is there, and one it has. */
	program = program_usable(context, object, "getActiveAttrib");
	if (program == NULL)
		return 0;
	if (index >= program->link.attribute_count) {
		webgl_error(context, "getActiveAttrib", GL_INVALID_VALUE, "the index is out of range");
		return 0;
	}
	attribute = &program->link.attributes[index];

	/* Its name, type and size. */
	active->name = program_text_give(context, attribute->name, "getActiveAttrib");
	if (active->name == NULL)
		return 0;
	active->type = attribute->type;
	active->size = attribute->size;

	/* Succeeded: answered. */
	return 1;
}

/*
 * Gives one of a program's active uniforms, an array's name with "[0]".
 */
int
webgl_get_active_uniform(
	struct webgl_context *context,
	struct webgl_object *object,
	GLuint index,
	struct webgl_active *active)
{
	struct webgl_program *program;
	const struct webgl_uniform *uniform;
	size_t length;
	char *name;

	program_active_clear(active);

	/* A program that is there, and one it has. */
	program = program_usable(context, object, "getActiveUniform");
	if (program == NULL)
		return 0;
	if (index >= program->link.uniform_count) {
		webgl_error(context, "getActiveUniform", GL_INVALID_VALUE, "the index is out of range");
		return 0;
	}
	uniform = &program->link.uniforms[index];

	/* The name, with "[0]" for an array. */
	length = strlen(uniform->name);
	name = malloc(length + 4U);
	if (name == NULL) {
		webgl_error(context, "getActiveUniform", GL_OUT_OF_MEMORY, "no memory");
		return 0;
	}
	memcpy(name, uniform->name, length + 1U);
	if (uniform->array)
		memcpy(name + length, "[0]", 4U);

	/* Its type and size. */
	active->name = name;
	active->type = uniform->type;
	active->size = uniform->size;

	/* Succeeded: answered. */
	return 1;
}

/*
 * Readies the context and gives the link of a program that is there.
 */
struct webgl_link *
webgl_program_link(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *function)
{
	struct webgl_program *program;

	/* A program that is there. */
	program = program_usable(context, object, function);
	if (program == NULL)
		return NULL;

	/* Succeeded: its link. */
	return &program->link;
}

/*
 * Gives the link of the program in use, or NULL.
 */
struct webgl_link *
webgl_program_current_link(
	const struct webgl_context *context)
{
	struct webgl_program *program;

	/* None in use. */
	if (context->bindings.program == NULL)
		return NULL;
	program = (struct webgl_program *)context->bindings.program;

	/* Succeeded: its link. */
	return &program->link;
}

/*
 * Gives the GL name of the program to draw with, 0 when none can.
 */
GLuint
webgl_program_name_in_use(
	const struct webgl_context *context)
{
	int ready;

	/* None, or one whose last link failed. */
	ready = webgl_program_ready(context);
	if (!ready)
		return 0U;

	/* Succeeded: its name. */
	return context->bindings.program->name;
}

/*
 * Tells whether the program in use can draw: there is one and its last link
 * worked.
 */
int
webgl_program_ready(
	const struct webgl_context *context)
{
	const struct webgl_link *link;

	/* The program in use. */
	link = webgl_program_current_link(context);
	if (link == NULL)
		return 0;

	/* Succeeded: whether it is linked. */
	return link->linked;
}

/*
 * Gives the attributes the program in use reads, or NULL when it cannot draw.
 * The table is the program's, so a new link or another program changes it.
 */
const struct webgl_inputs *
webgl_program_inputs(
	struct webgl_context *context)
{
	struct webgl_program *program;
	int ready;

	/* None, or one whose last link failed. */
	ready = webgl_program_ready(context);
	if (!ready)
		return NULL;
	program = (struct webgl_program *)context->bindings.program;

	/* Succeeded: its table. */
	return &program->inputs;
}

/*
 * Lets what a shader has go with its last hold.
 */
void
webgl_shader_end(
	struct webgl_object *object)
{
	struct webgl_shader *shader;

	shader = (struct webgl_shader *)object;
	free(shader->source);
	free(shader->log);

	/* OpenGL ES let a deleted one go with its last program. */
	if (object->deleted)
		object->name = 0U;
}

/*
 * Lets what a program has go with its last hold.  No call of OpenGL ES is made
 * here.
 */
void
webgl_program_end(
	struct webgl_object *object)
{
	struct webgl_program *program;

	program = (struct webgl_program *)object;
	program_let_shaders(program);
	program_link_free(&program->link);
	free(program->log);

	/* Deleted already. */
	if (program->released)
		object->name = 0U;
}

/* Whether an object is one of the context's of a kind (deleted or not); else records INVALID_OPERATION. */
static int
program_object_of(
	struct webgl_context *context,
	const struct webgl_object *object,
	enum webgl_kind kind,
	const char *function)
{
	/* One of another context, or of one that went. */
	if (object->context != context) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the object is not of this context");
		return 0;
	}

	/* One of another kind. */
	if (object->kind != kind) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the object is of another kind");
		return 0;
	}

	/* Succeeded: of this context and kind. */
	return 1;
}

/* A shader of the context that is still there, else NULL with the error recorded. */
static struct webgl_shader *
program_shader_usable(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *function)
{
	struct webgl_shader *shader;
	int mine;
	int alive;

	/* No object. */
	if (object == NULL) {
		webgl_error(context, function, GL_INVALID_VALUE, "no shader");
		return NULL;
	}

	/* Of this context, and a shader. */
	mine = program_object_of(context, object, WEBGL_SHADER, function);
	if (!mine)
		return NULL;

	/* Not gone. */
	shader = (struct webgl_shader *)object;
	alive = program_shader_alive(shader);
	if (!alive) {
		webgl_error(context, function, GL_INVALID_VALUE, "the shader was deleted");
		return NULL;
	}

	/* Succeeded: the shader. */
	return shader;
}

/* Readies the context and gives a shader that is there, else NULL. */
static struct webgl_shader *
program_shader_ready(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *function)
{
	struct webgl_shader *shader;
	int begun;

	/* A lost context does nothing. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;
	shader = program_shader_usable(context, object, function);

	/* Succeeded: the shader, or NULL with the error recorded. */
	return shader;
}

/* Readies the context and gives a program that is there, else NULL with the error recorded. */
static struct webgl_program *
program_usable(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *function)
{
	struct webgl_program *program;
	int begun;
	int mine;
	int alive;

	/* A lost context does nothing. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* No object. */
	if (object == NULL) {
		webgl_error(context, function, GL_INVALID_VALUE, "no program");
		return NULL;
	}

	/* Of this context, and a program. */
	mine = program_object_of(context, object, WEBGL_PROGRAM, function);
	if (!mine)
		return NULL;

	/* Not gone. */
	program = (struct webgl_program *)object;
	alive = program_alive(program);
	if (!alive) {
		webgl_error(context, function, GL_INVALID_VALUE, "the program was deleted");
		return NULL;
	}

	/* Succeeded: the program. */
	return program;
}

/* Whether a shader is still there: not deleted, or a program still has it. */
static int
program_shader_alive(
	const struct webgl_shader *shader)
{
	/* Deleted and in no program. */
	if (shader->object.deleted && shader->attached == 0U)
		return 0;

	/* Succeeded: there. */
	return 1;
}

/* Whether a program is still there: not deleted, or in use. */
static int
program_alive(
	const struct webgl_program *program)
{
	/* Deleted and not in use. */
	if (program->object.deleted && !program->current)
		return 0;

	/* Succeeded: there. */
	return 1;
}

/* Deletes a deleted program that nothing uses, and lets its shaders go.  The context is current. */
static void
program_release(
	struct webgl_program *program)
{
	glDeleteProgram(program->object.name);
	program->released = 1;
	program->object.name = 0U;
	program_let_shaders(program);
}

/* Lets the shaders a program has go. */
static void
program_let_shaders(
	struct webgl_program *program)
{
	if (program->vertex != NULL)
		program_let_go(program->vertex);
	if (program->fragment != NULL)
		program_let_go(program->fragment);
	program->vertex = NULL;
	program->fragment = NULL;
}

/* Lets one program's hold of a shader go; a deleted one that no program has is gone. */
static void
program_let_go(
	struct webgl_shader *shader)
{
	shader->attached--;
	if (shader->object.deleted && shader->attached == 0U)
		shader->object.name = 0U;
	webgl_object_drop(&shader->object);
}

/* Lets the page's earlier program go from use, deleting it when the page deleted it. */
static void
program_unbind(
	struct webgl_object *previous)
{
	struct webgl_program *program;

	/* None was in use. */
	if (previous == NULL)
		return;

	/* Left; a deleted one goes now. */
	program = (struct webgl_program *)previous;
	program->current = 0;
	if (previous->deleted)
		program_release(program);
	webgl_object_drop(previous);
}

/* Readies a program for a new link: a new number, no tables, no log. */
static void
program_link_reset(
	struct webgl_context *context,
	struct webgl_program *program)
{
	program_link_free(&program->link);
	free(program->log);
	program->log = NULL;
	program->validated = 0;
	context->link_serial++;
	program->link.serial = context->link_serial;
}

/* Frees the tables of a link, which is then not linked. */
static void
program_link_free(
	struct webgl_link *link)
{
	unsigned index;

	/* The names, then the tables. */
	for (index = 0U; index < link->uniform_count; index++) {
		free(link->uniforms[index].name);
		free(link->uniforms[index].units);
	}
	for (index = 0U; index < link->attribute_count; index++)
		free(link->attributes[index].name);
	free(link->uniforms);
	free(link->attributes);
	link->uniforms = NULL;
	link->uniform_count = 0U;
	link->attributes = NULL;
	link->attribute_count = 0U;
	link->linked = 0;
}

/* Reads the uniforms and attributes of a linked program into its link.  0 without memory, the link then not linked. */
static int
program_tables_read(
	struct webgl_program *program)
{
	GLint outputs;
	int read;

	read = program_uniforms_read(program);
	if (read)
		read = program_attributes_read(program);
	if (!read) {
		program_link_free(&program->link);
		return 0;
	}

	/* The attributes a draw reads, by location. */
	program_inputs_fill(program);

	/* The draw buffers the fragment shader writes, which a draw with several checks. */
	outputs = 0;
	glGetProgramiv(program->object.name, GL_PROGRAM_DRAW_OUTPUTS_ZEDBSD, &outputs);
	program->link.outputs = (unsigned)outputs;

	/* Succeeded: the link is whole. */
	program->link.linked = 1;
	return 1;
}

/* Reads the active uniforms of a linked program.  0 without memory. */
static int
program_uniforms_read(
	struct webgl_program *program)
{
	struct webgl_uniform *uniform;
	char name[PROGRAM_NAME_BYTES];
	GLsizei length;
	GLint count;
	GLint index;
	int differs;

	/* How many there are. */
	count = 0;
	glGetProgramiv(program->object.name, GL_ACTIVE_UNIFORMS, &count);
	if (count <= 0)
		return 1;
	program->link.uniforms = calloc((size_t)count, sizeof(*program->link.uniforms));
	if (program->link.uniforms == NULL)
		return 0;

	/* Each one: its name without "[0]", type, size and first place. */
	for (index = 0; index < count; index++) {
		uniform = &program->link.uniforms[index];
		length = 0;
		name[0] = '\0';
		glGetActiveUniform(program->object.name, (GLuint)index, (GLsizei)sizeof(name), &length, &uniform->size, &uniform->type, name);
		if (length > 3) {
			differs = strcmp(name + length - 3, "[0]");
			if (differs == 0) {
				uniform->array = 1;
				name[length - 3] = '\0';
			}
		}

		/* The place is -1 for a built-in one. */
		uniform->location = glGetUniformLocation(program->object.name, name);
		uniform->name = program_text_copy(name);
		if (uniform->name == NULL)
			return 0;
		program->link.uniform_count++;

		/* A sampler's elements read unit 0 until they are set. */
		if (uniform->type != GL_SAMPLER_2D && uniform->type != GL_SAMPLER_CUBE)
			continue;
		uniform->units = calloc((size_t)uniform->size, sizeof(*uniform->units));
		if (uniform->units == NULL)
			return 0;
	}

	/* Succeeded: all read. */
	return 1;
}

/* Reads the active attributes of a linked program.  0 without memory. */
static int
program_attributes_read(
	struct webgl_program *program)
{
	struct webgl_attribute *attribute;
	char name[PROGRAM_NAME_BYTES];
	GLsizei length;
	GLint count;
	GLint index;

	/* How many there are. */
	count = 0;
	glGetProgramiv(program->object.name, GL_ACTIVE_ATTRIBUTES, &count);
	if (count <= 0)
		return 1;
	program->link.attributes = calloc((size_t)count, sizeof(*program->link.attributes));
	if (program->link.attributes == NULL)
		return 0;

	/* Each one: its name, type, size and place. */
	for (index = 0; index < count; index++) {
		attribute = &program->link.attributes[index];
		length = 0;
		name[0] = '\0';
		glGetActiveAttrib(program->object.name, (GLuint)index, (GLsizei)sizeof(name), &length, &attribute->size, &attribute->type, name);
		attribute->location = glGetAttribLocation(program->object.name, name);
		attribute->name = program_text_copy(name);
		if (attribute->name == NULL)
			return 0;
		program->link.attribute_count++;
	}

	/* Succeeded: all read. */
	return 1;
}

/* Marks the locations the attributes of a link take and what each is seen as. */
static void
program_inputs_fill(
	struct webgl_program *program)
{
	const struct webgl_attribute *attribute;
	GLenum base;
	unsigned columns;
	unsigned places;
	unsigned place;
	unsigned location;
	unsigned index;

	/* Nothing is read until an attribute says so. */
	memset(&program->inputs, 0, sizeof(program->inputs));

	/* Each attribute takes a place for every column of every element, from its location on. */
	for (index = 0U; index < program->link.attribute_count; index++) {
		attribute = &program->link.attributes[index];

		/* A built-in one has no place. */
		if (attribute->location < 0)
			continue;
		columns = program_attribute_columns(attribute->type);
		base = program_attribute_base(attribute->type);
		places = columns * (unsigned)attribute->size;
		for (place = 0U; place < places; place++) {
			location = (unsigned)attribute->location + place;
			if (location >= WEBGL_UNITS)
				break;
			program->inputs.used[location] = 1;
			program->inputs.base[location] = base;
		}
	}
}

/* The locations one element of an attribute of a type takes: a matrix one a column. */
static unsigned
program_attribute_columns(
	GLenum type)
{
	/* The matrices, by their columns. */
	switch (type) {
	case GL_FLOAT_MAT2:
	case GL_FLOAT_MAT2x3:
	case GL_FLOAT_MAT2x4:
		return 2U;
	case GL_FLOAT_MAT3:
	case GL_FLOAT_MAT3x2:
	case GL_FLOAT_MAT3x4:
		return 3U;
	case GL_FLOAT_MAT4:
	case GL_FLOAT_MAT4x2:
	case GL_FLOAT_MAT4x3:
		return 4U;
	default:
		break;
	}

	/* Anything else takes one. */
	return 1U;
}

/* What the shader sees an attribute of a type as: GL_INT, GL_UNSIGNED_INT or GL_FLOAT. */
static GLenum
program_attribute_base(
	GLenum type)
{
	/* The integer types. */
	switch (type) {
	case GL_INT:
	case GL_INT_VEC2:
	case GL_INT_VEC3:
	case GL_INT_VEC4:
		return GL_INT;
	case GL_UNSIGNED_INT:
	case GL_UNSIGNED_INT_VEC2:
	case GL_UNSIGNED_INT_VEC3:
	case GL_UNSIGNED_INT_VEC4:
		return GL_UNSIGNED_INT;
	default:
		break;
	}

	/* Anything else is floats. */
	return GL_FLOAT;
}

/* A copy of a text, or NULL without memory. */
static char *
program_text_copy(
	const char *text)
{
	size_t length;
	char *copy;

	length = strlen(text);
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length + 1U);

	/* Succeeded: the copy. */
	return copy;
}

/* A copy of a text for the page (NULL is empty), or NULL with OUT_OF_MEMORY. */
static char *
program_text_give(
	struct webgl_context *context,
	const char *text,
	const char *function)
{
	const char *given;
	char *copy;

	/* No text is an empty one. */
	given = text;
	if (given == NULL)
		given = "";
	copy = program_text_copy(given);
	if (copy == NULL)
		webgl_error(context, function, GL_OUT_OF_MEMORY, "no memory");

	/* Succeeded: the copy, or NULL. */
	return copy;
}

/* A copy of a shader's log in OpenGL ES, or NULL when there is none or no memory. */
static char *
program_shader_log(
	GLuint name)
{
	GLint length;
	char *log;

	/* The room it needs, its terminator included. */
	length = 0;
	glGetShaderiv(name, GL_INFO_LOG_LENGTH, &length);
	if (length <= 0)
		return NULL;
	log = calloc(1U, (size_t)length);
	if (log == NULL)
		return NULL;
	glGetShaderInfoLog(name, length, NULL, log);

	/* Succeeded: the log. */
	return log;
}

/* A copy of a program's link log in OpenGL ES, or NULL when there is none or no memory. */
static char *
program_program_log(
	GLuint name)
{
	GLint length;
	char *log;

	/* The room it needs, its terminator included. */
	length = 0;
	glGetProgramiv(name, GL_INFO_LOG_LENGTH, &length);
	if (length <= 0)
		return NULL;
	log = calloc(1U, (size_t)length);
	if (log == NULL)
		return NULL;
	glGetProgramInfoLog(name, length, NULL, log);

	/* Succeeded: the log. */
	return log;
}

/* An active attribute or uniform that is not there. */
static void
program_active_clear(
	struct webgl_active *active)
{
	active->name = NULL;
	active->type = GL_NONE;
	active->size = 0;
}

/* A truth value. */
static void
program_answer_bool(
	struct webgl_value *value,
	int on)
{
	value->kind = WEBGL_VALUE_BOOL;
	value->count = 1U;
	value->as.integers[0] = 0;
	if (on)
		value->as.integers[0] = 1;
}

/* A whole number. */
static void
program_answer_int(
	struct webgl_value *value,
	GLint number)
{
	value->kind = WEBGL_VALUE_INT;
	value->count = 1U;
	value->as.integers[0] = number;
}
