/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules a web page's shader keeps beyond the language's (WebGL 1 and
 * 2), where they do not depend on the SPIR-V made: the source's size, the
 * versions and stages of each context, the extensions the page enabled,
 * and the names a shader may declare.  A page's shader is trusted with
 * nothing.
 */

#include "internal.h"

#include <string.h>

/* The longest name a shader of each context may have. */
#define WEBGL_NAME_LENGTH_1	256U
#define WEBGL_NAME_LENGTH_2	1024U

/*
 * Refuses a web page's shader before it is read: a context version that is
 * not WebGL's, a stage WebGL does not have, or a source longer than
 * GLSL_WEBGL_SOURCE_BYTES.
 */
void
glsl_webgl_source(
	struct glsl_shader *shader,
	const char *source)
{
	const void *end;

	/* WebGL 1 or 2. */
	if (shader->webgl != 1U && shader->webgl != 2U) {
		glsl_error(shader, 0U, "no such WebGL version");
		return;
	}

	/* Vertex and fragment shaders only. */
	if (shader->stage != GLSL_STAGE_VERTEX && shader->stage != GLSL_STAGE_FRAGMENT) {
		glsl_error(shader, 0U, "WebGL has no such stage");
		return;
	}

	/* The terminator within the limit; memchr stops at it, so nothing past the source is read. */
	end = memchr(source, '\0', (size_t)GLSL_WEBGL_SOURCE_BYTES + 1U);
	if (end == NULL)
		glsl_error(shader, 0U, "the shader is longer than %u bytes", GLSL_WEBGL_SOURCE_BYTES);
}

/*
 * Reports whether a version (es: with the es profile) is one of the
 * context's: 1.00, and 3.00 es in WebGL 2.  Refuses any other.
 */
int
glsl_webgl_version(
	struct glsl_shader *shader,
	unsigned version,
	unsigned es,
	unsigned line)
{
	/* OpenGL ES Shading Language 1.00, in both contexts. */
	if (version == GLSL_VERSION_ES100 && es == 0U)
		return 1;

	/* 3.00 es, in WebGL 2. */
	if (shader->webgl == 2U && version == GLSL_VERSION_ES300 && es != 0U)
		return 1;

	/* Any other is not in the context. */
	glsl_error(shader, line, "version %u is not in WebGL %u", version, shader->webgl);
	return 0;
}

/*
 * Carries out #extension of a web page's shader when the context gave the
 * page the extension: enabled says whether it is turned on.  Returns
 * whether the extension is there.
 */
int
glsl_webgl_extension(
	struct glsl_shader *shader,
	const struct glsl_token *name,
	int enabled)
{
	int derivatives;

	/* GL_OES_standard_derivatives: a WebGL 1 shader of 1.00, when the page enabled it. */
	derivatives = glsl_token_is(name, "GL_OES_standard_derivatives");
	if (derivatives &&
	    shader->webgl == 1U &&
	    (shader->webgl_extensions & GLSL_WEBGL_STANDARD_DERIVATIVES) != 0U) {
		shader->derivatives = (unsigned)enabled;
		return 1;
	}

	/* No other extension is there. */
	return 0;
}

/*
 * Refuses a name a web page's shader may not declare: one starting with
 * webgl_ or _webgl_, which WebGL keeps to itself.
 */
void
glsl_webgl_name(
	struct glsl_shader *shader,
	const char *name,
	unsigned line)
{
	int differs;

	/* The webgl_ prefix. */
	differs = strncmp(name, "webgl_", 6U);
	if (differs == 0) {
		glsl_error(shader, line, "names starting with 'webgl_' are reserved ('%s')", name);
		return;
	}

	/* And the _webgl_ one. */
	differs = strncmp(name, "_webgl_", 7U);
	if (differs == 0)
		glsl_error(shader, line, "names starting with '_webgl_' are reserved ('%s')", name);
}

/*
 * Refuses a name longer than the context allows (256 characters in WebGL
 * 1, 1024 in WebGL 2); any other token passes.
 */
void
glsl_webgl_name_length(
	struct glsl_shader *shader,
	const struct glsl_token *token)
{
	unsigned limit;

	/* Only names are limited. */
	if (token->kind != GLSL_TOKEN_IDENTIFIER)
		return;

	/* The context's limit. */
	limit = WEBGL_NAME_LENGTH_1;
	if (shader->webgl == 2U)
		limit = WEBGL_NAME_LENGTH_2;

	/* A longer name. */
	if (token->length > limit)
		glsl_error(shader, token->line, "the name is longer than %u characters", limit);
}
