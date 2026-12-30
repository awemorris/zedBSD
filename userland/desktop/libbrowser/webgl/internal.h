/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of WebGL's layer share with each other (and with its C
 * test): the session, the context and the calls that reach the GL state.
 */

#ifndef KEILAND_BROWSER_WEBGL_INTERNAL_H
#define KEILAND_BROWSER_WEBGL_INTERNAL_H

#define GL_GLEXT_PROTOTYPES	1

#include "webgl/webgl.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <pthread.h>

/*
 * One origin's drawing on one thread.  It lives while it is held (opens not
 * yet closed) or a context of it does.  A lost session stays for its
 * contexts; once nothing holds it, a new open makes another.
 */
struct webgl_session {
	/* The display of this session alone (its key is its place in the table plus one), the config and a 1x1 pbuffer to record into. */
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;

	/* The maker of the images, the origin's own copy and the one thread that draws. */
	struct gpu_share *share;
	char *origin;
	pthread_t thread;

	/* Its place in the table, the opens not yet closed and the contexts alive. */
	unsigned slot;
	unsigned holds;
	unsigned contexts;

	/* Whether the config offers OpenGL ES 3, and whether a fatal error took the device. */
	int three;
	int lost;
};

/*
 * One canvas's context: an OpenGL ES context of the session's display.
 */
struct webgl_context {
	/* The session it draws in, which lives at least as long. */
	struct webgl_session *session;

	/* The OpenGL ES context, the WebGL version asked for and whether the OpenGL ES context is of version 3. */
	EGLContext egl;
	unsigned version;
	int three;

	/* What the context was really given. */
	struct webgl_attributes attributes;
};

/* The session of a context (session.c): made current, released, its recording submitted, and the session freed when nothing holds it. */
int webgl_session_current(struct webgl_context *context);
void webgl_session_uncurrent(struct webgl_context *context);
int webgl_session_flush(struct webgl_session *session);
void webgl_session_collect(struct webgl_session *session);

/* Marks the session of the context, and so all its contexts, lost. */
void webgl_context_lose(struct webgl_context *context);

#endif
