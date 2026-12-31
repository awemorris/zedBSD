/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the WebGL context share: its state, one call of the page
 * on it, the operations of the context and the page's objects.  Only the
 * webgl*.c files of bind/ include it.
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

/*
 * The numbers a list or the bytes of a buffer source give: data is the typed
 * array's or the call's own copy, and count the floats, or the bytes.
 */
struct webgl_list {
	const void *data;
	size_t count;
};

/* What a value of the second argument of bufferData is (letter D), and of a list or a buffer source. */
enum webgl_form {
	WEBGL_FORM_NULL,	/* null or undefined */
	WEBGL_FORM_VIEW,	/* bytes of a buffer source, or a Float32Array's floats */
	WEBGL_FORM_LIST,	/* floats copied from an iterable */
	WEBGL_FORM_SIZE		/* a size in bytes */
};

/* One argument, converted. */
union webgl_argument {
	GLenum number;			/* e: GLenum, GLuint, GLbitfield */
	GLint integer;			/* i: GLint, GLsizei */
	GLfloat real;			/* f: GLfloat */
	GLboolean flag;			/* b: GLboolean */
	int64_t offset;			/* l: GLintptr, GLsizeiptr, and D given a size */
	struct webgl_object *object;	/* B and K: a WebGLBuffer, NULL for the page's null */
	struct webgl_list list;		/* F, Y and D given bytes */
};

/* One call of the page: the context is NULL when the page left it. */
struct webgl_call {
	struct vm_realm *realm;
	struct bind_webgl *webgl;
	struct webgl_context *context;
	const char *name;
	int operation;		/* which of the method's file it is */
	union webgl_argument arguments[WEBGL_ARGUMENTS];
	unsigned char forms[WEBGL_ARGUMENTS];	/* enum webgl_form of F, Y and D */
	vm_value values[WEBGL_ARGUMENTS];	/* the page's arguments, pinned: they keep the objects and typed arrays */
	GLfloat *lists[WEBGL_ARGUMENTS];	/* copies of iterated lists, freed as the call ends */
	unsigned count;		/* how many the page gave */
};

/*
 * An operation or an attribute: its name; a letter for each argument (e, i,
 * f, b, l, B, K, F, Y and D as union webgl_argument says, and s for a string
 * that is converted and not kept); whether it draws into the drawing buffer;
 * which operation of its file it is; and what runs it.
 */
struct webgl_method {
	const char *name;
	const char *signature;
	int draws;
	int operation;
	int (*run)(struct webgl_call *call, vm_value *result);
};

/* The operations of the context's state and getParameter (webgl-state.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_state_methods[];

/* The operations of the buffers, the vertex attributes and the draws (webgl-buffer.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_buffer_methods[];

/* An object of the page's: a body that holds one object of the layer, or a uniform's place, and lets it go when it is finalized. */
struct bind_webgl_object;

/* The page's object for one of the layer's: the one it has, or a new one that takes the caller's hold (taken nonzero) or one of its own.  NULL gives null. */
int bind_webgl_wrap(struct vm_realm *realm, struct webgl_object *object, int taken, vm_value *result);

/* The layer's object behind a value of the kind; 0 when the value is another. */
int bind_webgl_unwrap(vm_value value, enum webgl_kind kind, struct webgl_object **object);

/* Tells the heap the bytes the object's store takes outside it, through the page's object. */
void bind_webgl_weigh(struct vm_heap *heap, struct webgl_object *object, size_t bytes);

/* The answer of a query as the page's value. */
int bind_webgl_value(struct vm_realm *realm, const struct webgl_value *value, vm_value *result);

/* Makes the drawing buffer the canvas's size, when its attributes changed it since (webgl.c). */
void webgl_size_fit(struct bind_webgl *webgl);

/* Notes that the context drew, for the next rendering update to give the page its picture (webgl.c). */
void webgl_drawn_note(struct bind_webgl *webgl);

/* Writes on the console the refused calls the layer told of (webgl.c). */
void webgl_said_flush(struct bind_webgl *webgl);

#endif
