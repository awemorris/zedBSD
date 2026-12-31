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

#include <stdint.h>

/* The most arguments an operation takes. */
#define WEBGL_ARGUMENTS		9U

/* The longest origin a session is kept for. */
#define WEBGL_ORIGIN_TEXT	(BIND_ORIGIN_TEXT_MAX + 32)

/* What a member does to the drawing buffer (struct webgl_method's draws); 0 is neither. */
#define WEBGL_DRAWS		1	/* writes it: it is sized first and shown after */
#define WEBGL_READS		2	/* reads it: it is sized first */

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
 * thread that runs its heap's scripts closes it.  The list's lock guards
 * next, body and noted; the rest belongs to the thread that runs those
 * scripts.
 */
struct webgl_record {
	struct webgl_record *next;
	struct webgl_context *context;
	struct vm_heap *heap;		/* the heap whose scripts draw with it: one thread at a time runs them */
	void *host;			/* the window's page */
	struct bind_window *window;
	struct bind_webgl *body;	/* NULL once the collector let it go */
	int noted;			/* drawn into since the last rendering update */
	int flying;			/* a picture of it was submitted and not yet given to the page */
	uint32_t round;			/* the last bind_webgl_deliver that presented it */
	uint32_t width;			/* the canvas's size the drawing buffer was made for */
	uint32_t height;
	uint64_t lineage;		/* of the pictures the page is given */
	struct wb_buffer said;		/* the refused calls to be written on the console */
	int loss_due;			/* webglcontextlost is to be fired by the task of its window */
	int loss_told;			/* the loss was taken for that task, which tells it once */
	struct webgl_attributes asked;	/* what getContext asked of the drawing, for a context made again */
	int by_page;			/* loseContext lost the context, so the page may ask for it back */
	int telling;			/* webglcontextlost is being delivered */
	int restorable;			/* the page canceled webglcontextlost of a loss it made */
	int restore_due;		/* restoreContext asked: the window's task makes the context again */
};

/* The state of a WebGL context: a body that never moves, which keeps its canvas. */
struct bind_webgl {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct dom_element *element;	/* the <canvas> the context draws for, NULL for an OffscreenCanvas's */
	struct canvas_offscreen *offscreen;	/* the OffscreenCanvas it draws for, NULL for an element's */
	struct webgl_record *record;	/* NULL once the context was closed */
	struct img_bitmap shown;	/* the picture the page shows: a shared image, no pixels */
	int has;
	struct vm_heap *heap;		/* the heap the body is of */
	struct img_bitmap picture;	/* the drawing buffer as read back for a script, until the next reading or change */
	size_t told;			/* the bytes of picture the heap was told of (bind_external_tell) */
	size_t drawing_told;		/* the bytes of the drawing buffer and its images the heap was told of */
	int desynchronized;		/* the attributes asked that the layer does not give back */
	int fail_if_major_performance_caveat;
	enum webgl_power power_preference;
	int xr_compatible;
	vm_value extensions[WEBGL_EXTENSIONS];	/* each extension's object, undefined until the page asks for it */
	vm_value loss_task;		/* the function of the task that restores and tells of losses, made with the context */
	int lost_operation;		/* a loseContext or restoreContext refused: the next getError tells it */
	uint32_t generation;		/* one more at each restore: an extension's object of before it does nothing */
	vm_value vertex_array_prototype;	/* of the context's WebGLVertexArrayObjectOES, undefined until one is wrapped */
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
	struct webgl_object *object;	/* B, K, S, s, P, p, C, A and R: one of the page's objects, NULL for the page's null */
	struct webgl_uniform_location *location;	/* U and u: a WebGLUniformLocation's place, NULL for the page's null */
	struct webgl_list list;		/* F, I, Y and D given bytes */
	struct webgl_bytes bytes;	/* V and v: the view's bytes; data is NULL for the page's null */
};

/* One call of the page: the context is NULL when the page left it. */
struct webgl_call {
	struct vm_realm *realm;
	struct bind_webgl *webgl;
	struct webgl_context *context;
	const char *name;
	const char *signature;	/* the letters of the form the page called */
	unsigned form;		/* 0 for the shorter form of a method of two, else 1 */
	int operation;		/* which of the method's file it is */
	union webgl_argument arguments[WEBGL_ARGUMENTS];
	unsigned char forms[WEBGL_ARGUMENTS];	/* enum webgl_form of F, I, Y and D */
	vm_value values[WEBGL_ARGUMENTS];	/* the page's arguments, pinned: they keep the objects and typed arrays */
	void *lists[WEBGL_ARGUMENTS];	/* copies of iterated lists (GLfloat or GLint), freed as the call ends */
	struct wb_units source;		/* the string of letter T, freed as the call ends */
	struct wb_buffer text;		/* the name of letter N as UTF-8, freed as the call ends */
	int zero_text;			/* the name of letter N has a zero character */
	unsigned count;		/* how many the page gave */
};

/*
 * An operation or an attribute: its name; a letter for each argument; what it
 * does to the drawing buffer; which operation of its file it is; and what runs
 * it.  A method of two forms gives both, the shorter first, with '|' between
 * them; the number of arguments picks one.  The letters are:
 *
 *   e, i, f, b, l  the numbers of union webgl_argument
 *   B, K           a WebGLBuffer, B also null
 *   S, s           a WebGLShader, s also null
 *   P, p           a WebGLProgram, p also null
 *   C, A, R        a WebGLTexture, WebGLFramebuffer or WebGLRenderbuffer, or null
 *   V, v           an ArrayBufferView, v also null
 *   M              a picture: an element, an OffscreenCanvas, an ImageBitmap or an ImageData
 *   U, u           a uniform's place, u also null
 *   F, I           a Float32List, an Int32List
 *   Y, D           the bytes of a buffer source, or also null or a size
 *   N, T           a name, a source
 *   G              a string that is converted and not kept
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

/* The operations of the textures, readPixels and the copies (webgl-texture.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_texture_methods[];

/* The operations of the framebuffers and the renderbuffers (webgl-framebuffer.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_framebuffer_methods[];

/* The operations of the shaders and the programs (webgl-program.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_program_methods[];

/* The operations of the uniforms (webgl-uniform.c); the list ends with a NULL name. */
extern const struct webgl_method webgl_uniform_methods[];

/*
 * An object of the page's: a body that holds one object of the layer, a
 * uniform's place or the values of a WebGLActiveInfo or a
 * WebGLShaderPrecisionFormat, and lets them go when it is finalized.
 */
struct bind_webgl_object;

/* The page's object for one of the layer's: the one it has, or a new one that takes the caller's hold (taken nonzero) or one of its own.  NULL gives null. */
int bind_webgl_wrap(struct vm_realm *realm, struct webgl_object *object, int taken, vm_value *result);

/* bind_webgl_wrap for a vertex array, whose interface has no name on the window. */
int bind_webgl_wrap_vertex_array(struct webgl_call *call, struct webgl_object *array, int taken, vm_value *result);

/* The layer's object behind a value of the kind; 0 when the value is another. */
int bind_webgl_unwrap(vm_value value, enum webgl_kind kind, struct webgl_object **object);

/*
 * A new page's object for a uniform's place, which takes the place (also on
 * failure): it goes when the object is finalized.
 */
int bind_webgl_wrap_location(struct vm_realm *realm, struct webgl_uniform_location *location, vm_value *result);

/* The place behind a page's WebGLUniformLocation; 0 when the value is another. */
int bind_webgl_unwrap_location(vm_value value, struct webgl_uniform_location **location);

/* A new WebGLActiveInfo, which copies the name. */
int bind_webgl_wrap_info(struct vm_realm *realm, const struct webgl_active *active, vm_value *result);

/* A new WebGLShaderPrecisionFormat; range has two numbers. */
int bind_webgl_wrap_precision(struct vm_realm *realm, const GLint *range, GLint bits, vm_value *result);

/*
 * Keeps on a shader's page object the UTF-16 source the page gave, whose
 * units it takes (source is left empty).  Nothing is taken when the object
 * went.
 */
void bind_webgl_source_keep(struct vm_heap *heap, struct webgl_object *shader, struct wb_units *source);

/* The source kept on a shader's page object; 0 when there is none. */
int bind_webgl_source_kept(const struct webgl_object *shader, const uint16_t **units, size_t *length);

/*
 * The attributes of WebGLActiveInfo and WebGLShaderPrecisionFormat.
 * *answered is 0 when the running member is of another interface.
 */
int bind_webgl_info_get(struct vm_realm *realm, vm_value this_value, int *answered, vm_value *result);

/*
 * The pictures texImage2D and texSubImage2D take (webgl-picture.c): check
 * tells whether an argument is one; upload reads it (the last argument of the
 * form called), throws SecurityError for one of another origin, and gives it
 * to the layer.
 */
int bind_webgl_picture_check(struct webgl_call *call, size_t at, int *found);
int bind_webgl_picture_upload(struct webgl_call *call, int sub);

/* Tells the heap the bytes the object's store takes outside it, through the page's object. */
void bind_webgl_weigh(struct vm_heap *heap, struct webgl_object *object, size_t bytes);

/* The answer of a query as the page's value. */
int bind_webgl_value(struct vm_realm *realm, const struct webgl_value *value, vm_value *result);

/*
 * Runs one method on a context for the arguments a script gave: converts
 * them as its signature says and runs it.  Used by the context's operations
 * and by its extensions' (webgl-call.c).
 */
int bind_webgl_method_run(struct vm_realm *realm, struct bind_webgl *webgl, const struct webgl_method *method, const vm_value *args, unsigned count, vm_value *result);

/* The body of an extension's object: which one it is, and its context's body (webgl-extension.c). */
struct bind_webgl_extension;

/* getExtension(name): the context's one object of the extension named, or null. */
int bind_webgl_extension_get(struct webgl_call *call, vm_value *result);

/* getSupportedExtensions(): a new array of the extensions' names, or null once lost. */
int bind_webgl_extension_names(struct webgl_call *call, vm_value *result);

/* Makes the function of the context's task of losses and restores, kept in loss_task (webgl-loss.c). */
int bind_webgl_loss_task_make(struct vm_realm *realm, struct bind_webgl *webgl);

/* Starts the task of every record of the window's heap whose context went and that was not told of. */
void bind_webgl_loss_look(struct bind_window *window);

/* Looks for losses when the context's is one not told of yet. */
void bind_webgl_loss_notice(struct bind_webgl *webgl);

/* Why the window's page or its site is given no context now, NULL when it may have one (webgl-loss.c). */
const char *bind_webgl_refused(const struct bind_window *window);

/* Notes that a context of the window's was lost with its device (webgl-loss.c). */
void bind_webgl_loss_count(struct bind_window *window);

/* Fires webglcontextcreationerror with the reason on the canvas; 0, ENOMEM or VM_THROWN (webgl-loss.c). */
int bind_webgl_creation_error(struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, const char *reason);

/* Writes the origin a window's session is kept for: its tuple, or "null#<id>" for another (webgl.c). */
void webgl_origin_write(const struct bind_window *window, char *text, size_t capacity);

/*
 * The next record of a heap whose context went and whose loss no task was
 * given, marked due and told; *queued says that its window has a task queued
 * already.  NULL when there is none (webgl.c).
 */
struct webgl_record *webgl_record_lost_take(const struct vm_heap *heap, int *queued);

/* The next context of a window whose loss is due, no longer due; NULL when there is none (webgl.c). */
struct bind_webgl *webgl_record_due_take(const struct bind_window *window);

/* restoreContext: asks for the lost context back; 0, or EINVAL when it is INVALID_OPERATION (webgl-loss.c). */
int bind_webgl_restore_ask(struct bind_webgl *webgl);

/* The next record of a window whose restore is due, no longer due; NULL when there is none (webgl.c). */
struct webgl_record *webgl_record_restore_take(const struct bind_window *window);

/* Makes the record's context anew, its state and drawing buffer at their start; 0 or why not (webgl.c). */
int webgl_record_restore(struct webgl_record *record, char *line, size_t capacity);

/* After a collection for memory: closes the contexts it let go and gives back its objects' memory in the others (webgl.c). */
void webgl_reclaimed(struct vm_heap *heap);

/* Tells the heap the bytes of the drawing buffer and its images, 0 for a closed context (webgl.c). */
void webgl_drawing_weigh(struct bind_webgl *webgl);

/* Makes the drawing buffer the canvas's size, when its attributes changed it since (webgl.c). */
void webgl_size_fit(struct bind_webgl *webgl);

/* Notes that the context drew, for the next rendering update to give the page its picture (webgl.c). */
void webgl_drawn_note(struct bind_webgl *webgl);

/* Writes on the console the refused calls the layer told of (webgl.c). */
void webgl_said_flush(struct bind_webgl *webgl);

#endif
