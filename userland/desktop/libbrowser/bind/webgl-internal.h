/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the WebGL context share: its state, one call of the page
 * on it, and the operations of the context.  Only webgl.c and webgl-call.c
 * include it.
 */

#ifndef KEILAND_BROWSER_BIND_WEBGL_INTERNAL_H
#define KEILAND_BROWSER_BIND_WEBGL_INTERNAL_H

#include "bind/webgl.h"
#include "base/base.h"
#include "webgl/webgl.h"

#include <pthread.h>
#include <stdint.h>

/* The most arguments an operation takes. */
#define WEBGL_ARGUMENTS		9U

/* The powerPreference a page asked for. */
enum webgl_power {
	WEBGL_POWER_DEFAULT,
	WEBGL_POWER_LOW,
	WEBGL_POWER_HIGH
};

/* The attributes of getContext a page asked for. */
struct webgl_asked {
	struct webgl_attributes drawing;
	int desynchronized;
	int fail_if_major_performance_caveat;
	enum webgl_power power_preference;
	int xr_compatible;
};

/*
 * What is kept of one context apart from its cell, on a list of the process
 * under its lock (webgl.c): a finalizer cannot close the context, so the
 * thread it is of closes it.  The list's lock guards next, body and noted;
 * the rest is the thread's own.
 */
struct webgl_record {
	struct webgl_record *next;
	struct webgl_context *context;
	pthread_t thread;		/* the thread the context's calls are made on */
	void *host;			/* the window's page */
	struct bind_window *window;
	struct bind_webgl *body;	/* NULL once the collector let it go */
	int noted;			/* drawn into since the last rendering update */
	uint32_t round;			/* the last bind_webgl_deliver that presented it */
	uint32_t width;			/* the canvas's size the drawing buffer was made for */
	uint32_t height;
	uint64_t lineage;		/* of the pictures the page is given */
	struct wb_buffer said;		/* the refused calls to be written on the console */
};

/* The state of a WebGL context: a body that never moves, which keeps its canvas. */
struct bind_webgl {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct dom_element *element;
	struct webgl_record *record;	/* NULL once the context was closed */
	struct img_bitmap shown;	/* the picture the page shows: a shared image, no pixels */
	int has;
	int desynchronized;		/* the attributes asked that the layer does not give back */
	int fail_if_major_performance_caveat;
	enum webgl_power power_preference;
	int xr_compatible;
};

/* One argument, converted. */
union webgl_argument {
	GLenum number;		/* e: GLenum, GLuint, GLbitfield */
	GLint integer;		/* i: GLint, GLsizei */
	GLfloat real;		/* f: GLfloat */
	GLboolean flag;		/* b: GLboolean */
};

/* One call of the page: the context is NULL when the page left it. */
struct webgl_call {
	struct vm_realm *realm;
	struct bind_webgl *webgl;
	struct webgl_context *context;
	const char *name;
	union webgl_argument arguments[WEBGL_ARGUMENTS];
	unsigned count;		/* how many the page gave */
};

/*
 * An operation or an attribute: its name; a letter for each argument (e, i,
 * f and b as union webgl_argument says, and s for a string that is converted
 * and not kept); whether it draws into the drawing buffer; and what runs it.
 */
struct webgl_method {
	const char *name;
	const char *signature;
	int draws;
	int (*run)(struct webgl_call *call, vm_value *result);
};

/* The operations and attributes of the context's state; the list ends with a NULL name. */
extern const struct webgl_method webgl_state_methods[];

/* Makes the drawing buffer the canvas's size, when its attributes changed it since (webgl.c). */
void webgl_size_fit(struct bind_webgl *webgl);

/* Notes that the context drew, for the next rendering update to give the page its picture (webgl.c). */
void webgl_drawn_note(struct bind_webgl *webgl);

/* Writes on the console the refused calls the layer told of (webgl.c). */
void webgl_said_flush(struct bind_webgl *webgl);

#endif
