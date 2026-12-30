/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names of attributes and uniforms: which a page may give, and which are
 * reserved.
 */

#include "webgl/internal.h"

#include <string.h>

/* The most characters of a name WebGL takes. */
#define UNIFORM_NAME_CHARACTERS		256U

static int uniform_name_character(unsigned char character);

/*
 * Tells whether a name may be given to a call: no longer than WebGL takes, and
 * only of the characters GLSL has.  Else records INVALID_VALUE.
 */
int
webgl_name_check(
	struct webgl_context *context,
	const char *name,
	const char *function)
{
	size_t length;
	size_t index;
	int allowed;

	/* Held to the length. */
	length = strlen(name);
	if (length > UNIFORM_NAME_CHARACTERS) {
		webgl_error(context, function, GL_INVALID_VALUE, "the name is longer than 256 characters");
		return 0;
	}

	/* Each character must be one of GLSL's. */
	for (index = 0U; index < length; index++) {
		allowed = uniform_name_character((unsigned char)name[index]);
		if (!allowed) {
			webgl_error(context, function, GL_INVALID_VALUE, "the name has a character GLSL has not");
			return 0;
		}
	}

	/* Succeeded: the name may be given. */
	return 1;
}

/*
 * Tells whether a name starts with one of the prefixes kept from pages.
 */
int
webgl_name_reserved(
	const char *name)
{
	int differs;

	/* OpenGL ES's. */
	differs = strncmp(name, "gl_", 3U);
	if (differs == 0)
		return 1;

	/* WebGL's two. */
	differs = strncmp(name, "webgl_", 6U);
	if (differs == 0)
		return 1;
	differs = strncmp(name, "_webgl_", 7U);
	if (differs == 0)
		return 1;

	/* Not reserved. */
	return 0;
}

/* Whether a byte is of GLSL's character set: printable ASCII but six marks, or a white space. */
static int
uniform_name_character(
	unsigned char character)
{
	/* Tab, the line ends, vertical tab and form feed. */
	if (character >= 9U && character <= 13U)
		return 1;

	/* Other control characters and everything past ASCII. */
	if (character < 32U || character > 126U)
		return 0;

	/* The marks GLSL has no use for. */
	if (character == '"' ||
	    character == '$' ||
	    character == '`' ||
	    character == '@' ||
	    character == '\\' ||
	    character == '\'')
		return 0;

	/* Succeeded: one of GLSL's. */
	return 1;
}
