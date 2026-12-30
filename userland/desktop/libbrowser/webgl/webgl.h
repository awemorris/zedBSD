/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebGL's layer under the JavaScript bindings: sessions, contexts, their
 * drawing buffers and the shared images that carry what they drew to the
 * page.  It draws with zedBSD's EGL and OpenGL ES, in a session of its own
 * for each origin and thread, so that a shader that loses one device leaves
 * the page's renderer alone.
 *
 * Every call on a session and on its contexts is made on the thread that
 * opened the session.
 */

#ifndef KEILAND_BROWSER_WEBGL_H
#define KEILAND_BROWSER_WEBGL_H

#include <stdint.h>

/* The images one canvas turns over: one shown, one committed and one to draw into. */
#define WEBGL_IMAGES		3U

/* The most sessions of a process. */
#define WEBGL_SESSIONS		8U

/* The maker of shared images (gpu/share.h) and a shared image the page holds (paint/shared-image.h). */
struct gpu_share;
struct paint_shared_image;

/* One origin's drawing on one thread: an EGL display with a Vulkan device of its own. */
struct webgl_session;

/* One canvas's context. */
struct webgl_context;

/* What a page asks of its context, and what it was given. */
struct webgl_attributes {
	int alpha;
	int depth;
	int stencil;
	int antialias;
	int premultiplied_alpha;
	int preserve_drawing_buffer;
};

/*
 * Opens the session of an origin on the calling thread, or takes one more
 * hold of the one that is open.  Every call on the session and its contexts
 * is made on that thread.  Reports 0, ENOTSUP when EGL cannot give this
 * machine a device, EBUSY when WEBGL_SESSIONS are open, ENOMEM or EIO.
 */
int webgl_session_open(struct gpu_share *share, const char *origin, struct webgl_session **session);
void webgl_session_close(struct webgl_session *session);

/*
 * Makes a context of WebGL 1 or 2 and its drawing buffer.  The session lives
 * until its contexts are gone.  Reports 0, ENOTSUP (no such version, or a
 * device that cannot share images with the page's), ENOMEM or EIO.
 */
int webgl_context_create(struct webgl_session *session, unsigned version, const struct webgl_attributes *wanted, uint32_t width, uint32_t height, struct webgl_context **context);
void webgl_context_destroy(struct webgl_context *context);

/* The attributes and the size the context really has. */
void webgl_context_attributes(const struct webgl_context *context, struct webgl_attributes *attributes);
void webgl_context_size(const struct webgl_context *context, uint32_t *width, uint32_t *height);

/* Gives the drawing buffer a new size, its contents cleared.  0, ENOMEM or EIO (the context is lost). */
int webgl_context_resize(struct webgl_context *context, uint32_t width, uint32_t height);

/*
 * Makes the picture drawn so far a shared image the page may show, held once
 * for the caller (paint_shared_image_drop).  Reports 0, EALREADY when nothing
 * was drawn since the last one, EAGAIN when every image is still in use (the
 * drawing stays, to be presented later), ENOMEM, or EIO (lost).
 */
int webgl_context_present(struct webgl_context *context, struct paint_shared_image **image);

/* Whether the context is lost. */
int webgl_context_lost(const struct webgl_context *context);

#endif
