/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The errors of a context: WebGL remembers one of each kind until getError
 * asks for it, its own and those OpenGL ES recorded, and tells whoever wants
 * to know why a call was refused.  A lost context tells of its loss once.
 */

#include "webgl/internal.h"

/* The most reports one context makes. */
#define ERROR_REPORTS		32U

/*
 * The kinds of error there are, in the order getError gives them: the smallest
 * number first.  A kind's bit in the context is its place here.
 */
static const GLenum error_kinds[] = {
	GL_INVALID_ENUM,
	GL_INVALID_VALUE,
	GL_INVALID_OPERATION,
	GL_OUT_OF_MEMORY,
	GL_INVALID_FRAMEBUFFER_OPERATION
};

/* The count of the kinds. */
#define ERROR_KINDS		(sizeof(error_kinds) / sizeof(error_kinds[0]))

static void error_note(struct webgl_context *context, GLenum error);
static GLenum error_lost(struct webgl_context *context);

/*
 * Sets whom a refused call is told to.
 */
void
webgl_context_report(
	struct webgl_context *context,
	webgl_report *report,
	void *owner)
{
	context->report = report;
	context->report_owner = owner;
}

/*
 * Gives one error and forgets it: the context's own, in the order of their
 * numbers, else what OpenGL ES recorded.  A lost context says so once and has
 * nothing after that.
 */
GLenum
webgl_get_error(
	struct webgl_context *context)
{
	GLenum error;
	size_t index;
	int lost;
	int begun;

	/* The loss is told once, and nothing else after it. */
	lost = webgl_context_lost(context);
	if (lost) {
		error = error_lost(context);
		return error;
	}

	/* The context's own, the smallest first. */
	for (index = 0U; index < ERROR_KINDS; index++) {
		if ((context->errors & (1U << index)) == 0U)
			continue;
		context->errors &= ~(1U << index);
		return error_kinds[index];
	}

	/* Else what OpenGL ES recorded; the context may turn out lost here. */
	begun = webgl_context_begin(context);
	if (begun != 0) {
		lost = webgl_context_lost(context);
		if (!lost)
			return GL_NO_ERROR;
		error = error_lost(context);
		return error;
	}
	error = glGetError();

	/* Succeeded: the error, or none. */
	return error;
}

/*
 * Refuses a name with a zero character, which the calls that take a name as a
 * C string cannot be given.  A lost context records nothing.
 */
void
webgl_refuse_name(
	struct webgl_context *context,
	const char *function)
{
	/* The error of a name WebGL does not take. */
	webgl_error(context, function, GL_INVALID_VALUE, "the name has a zero character");
}

/*
 * Remembers an error of a WebGL call and reports it.  A lost context records
 * nothing.
 */
void
webgl_error(
	struct webgl_context *context,
	const char *function,
	GLenum error,
	const char *message)
{
	int lost;

	/* A lost context has no errors. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	error_note(context, error);

	/* Told, a limited number of times. */
	if (context->report == NULL)
		return;
	if (context->reports >= ERROR_REPORTS)
		return;
	context->reports++;
	context->report(context->report_owner, function, error, message);
}

/*
 * Moves the errors OpenGL ES recorded into the context's, so that the layer's
 * own calls can read theirs away without losing the page's.
 */
void
webgl_error_gather(
	struct webgl_context *context)
{
	GLenum error;

	/* Each kind OpenGL ES holds is remembered once. */
	error = glGetError();
	while (error != GL_NO_ERROR) {
		error_note(context, error);
		error = glGetError();
	}
}

/* Sets the bit of a kind; a kind WebGL has not is an invalid operation. */
static void
error_note(
	struct webgl_context *context,
	GLenum error)
{
	size_t index;

	/* The kind's place. */
	for (index = 0U; index < ERROR_KINDS; index++) {
		if (error_kinds[index] != error)
			continue;
		context->errors |= 1U << index;
		return;
	}

	error_note(context, GL_INVALID_OPERATION);
}

/* The loss the first time, then nothing; what was recorded before it goes. */
static GLenum
error_lost(
	struct webgl_context *context)
{
	/* Told already. */
	if (context->lost_told)
		return GL_NO_ERROR;

	context->lost_told = 1;
	context->errors = 0U;

	/* Succeeded: the loss. */
	return WEBGL_CONTEXT_LOST_WEBGL;
}
