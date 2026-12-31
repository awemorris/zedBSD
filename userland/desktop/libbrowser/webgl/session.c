/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sessions of WebGL's layer: the table of the process (one per origin and
 * agent), each with an EGL display of its own key, so that each has a Vulkan
 * device of its own; which context is current; and the loss of a session.
 */

#include "webgl/internal.h"

#include "gpu/session.h"
#include "gpu/share.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The lock of the table of sessions.  It guards which places are taken and the
 * holds of each session, and is held over no call of EGL; the only lock taken
 * under it is the leaf lock of the process's GPU sessions (gpu/session.h).
 */
static pthread_mutex_t sessions_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * The open sessions of the process, each at the index of the place it has
 * among the process's GPU sessions.  A null place has none of WebGL's; a place
 * is freed only after its display was terminated, so that no two threads use
 * the display of one key at once.
 */
static struct webgl_session *sessions[WEBGL_SESSIONS];

static struct webgl_session *session_find(const void *agent, const char *origin);
static int session_reserve(struct gpu_share *share, const void *agent, const char *origin, struct webgl_session **session);
static int session_start(struct webgl_session *session);
static int session_choose_config(struct webgl_session *session);
static int session_egl_error(void);
static void session_end(struct webgl_session *session);

/*
 * Opens the session of an origin for an agent, or takes one more hold of the
 * one that is open.
 */
int
webgl_session_open(
	struct gpu_share *share,
	const void *agent,
	const char *origin,
	struct webgl_session **session)
{
	struct webgl_session *found;
	struct webgl_session *made;
	int error;

	*session = NULL;

	/* Without a maker of shared images no picture could reach the page. */
	if (share == NULL)
		return ENOTSUP;

	/* The one this origin already has for this agent takes one more hold; else a free place is reserved. */
	pthread_mutex_lock(&sessions_lock);

	error = 0;
	made = NULL;
	found = session_find(agent, origin);
	if (found != NULL)
		found->holds++;
	else
		error = session_reserve(share, agent, origin, &made);

	pthread_mutex_unlock(&sessions_lock);

	/* The open one is the answer. */
	if (found != NULL) {
		*session = found;
		return 0;
	}
	if (error != 0)
		return error;

	/* Its display, config and surface, made outside the lock: only this agent's thread finds the place. */
	error = session_start(made);
	if (error != 0) {
		session_end(made);
		return error;
	}

	/* Succeeded: the new session. */
	*session = made;
	return 0;
}

/*
 * Lets one hold of a session go.  The session ends when no hold and no
 * context is left.
 */
void
webgl_session_close(
	struct webgl_session *session)
{
	/* No session. */
	if (session == NULL)
		return;

	/* One hold fewer. */
	pthread_mutex_lock(&sessions_lock);

	session->holds--;

	pthread_mutex_unlock(&sessions_lock);

	/* Ends it when this was the last. */
	webgl_session_collect(session);
}

/*
 * Frees a session that no hold and no context has.
 */
void
webgl_session_collect(
	struct webgl_session *session)
{
	/* Still wanted. */
	if (session->holds != 0U || session->contexts != 0U)
		return;

	/* The display ends and the place is free. */
	session_end(session);
}

/*
 * Makes a context current on this thread with its session's surface, unless it
 * is already.  Reports 0, or EIO.
 */
int
webgl_session_current(
	struct webgl_context *context)
{
	struct webgl_session *session;
	EGLContext current;
	EGLBoolean made;
	EGLint error;

	/* A thread may have made another session's context current, so what EGL says is asked, not remembered. */
	current = eglGetCurrentContext();
	if (current == context->egl)
		return 0;

	/* Made current. */
	session = context->session;
	made = eglMakeCurrent(session->display, session->surface, session->surface, context->egl);
	if (made != EGL_TRUE) {
		error = eglGetError();
		if (error == EGL_CONTEXT_LOST)
			webgl_session_lose(session);
		return EIO;
	}

	/* Succeeded: it is current. */
	return 0;
}

/*
 * Releases a context from this thread when it is the current one.
 */
void
webgl_session_uncurrent(
	struct webgl_context *context)
{
	EGLContext current;

	/* Only the current one needs it. */
	current = eglGetCurrentContext();
	if (current != context->egl)
		return;

	/* No context, no surfaces. */
	(void)eglMakeCurrent(context->session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

/*
 * Leaves the calling thread without a current context, whichever session's it
 * was.
 */
void
webgl_thread_leave(
	void)
{
	EGLContext current;
	EGLDisplay display;

	/* A thread that drew nothing since it last left. */
	current = eglGetCurrentContext();
	if (current == EGL_NO_CONTEXT)
		return;

	/* What the context left open in the recording is closed, and the thread keeps nothing of it. */
	display = eglGetCurrentDisplay();
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

/*
 * Submits what is recorded in the session's surface, which every context of
 * the session records into, and leaves it to run.  A context of the session
 * must be current.  Reports 0, or EIO when the device is gone.
 */
int
webgl_session_submit(
	struct webgl_session *session)
{
	EGLBoolean swapped;

	/* The swap of this pbuffer shows nothing: it submits without waiting. */
	swapped = eglSwapBuffers(session->display, session->surface);
	if (swapped != EGL_TRUE) {
		webgl_session_lose(session);
		return EIO;
	}

	/* Succeeded: what was recorded runs. */
	return 0;
}

/*
 * Submits what is recorded in the session's surface and waits for it and for
 * all submitted before.  A context of the session must be current.  Reports 0,
 * or EIO when the device is gone.
 */
int
webgl_session_flush(
	struct webgl_session *session)
{
	int error;

	/* The wait comes first: glFinish waits on the recording's own fence, which gives up on a device that hangs. */
	glFinish();

	/* The frame it left is closed, and a device found lost by the wait shows here. */
	error = webgl_session_submit(session);
	if (error != 0)
		return error;

	/* Succeeded: nothing is pending. */
	return 0;
}

/*
 * Marks a session, and so all its contexts, lost: its device takes nothing
 * more.
 */
void
webgl_session_lose(
	struct webgl_session *session)
{
	session->lost = 1;
}

/* Returns the agent's open session of an origin, or NULL; called with the lock held. */
static struct webgl_session *
session_find(
	const void *agent,
	const char *origin)
{
	struct webgl_session *session;
	unsigned slot;
	int differs;

	/* Another agent's session is looked at no further than its agent and origin, which never change. */
	for (slot = 0U; slot < WEBGL_SESSIONS; slot++) {
		session = sessions[slot];
		if (session == NULL)
			continue;
		if (session->agent != agent)
			continue;
		differs = strcmp(session->origin, origin);
		if (differs != 0)
			continue;

		/* A lost one that nothing holds any more only waits for its contexts: a new one is made. */
		if (session->lost && session->holds == 0U)
			continue;

		/* Succeeded: the session. */
		return session;
	}

	/* None. */
	return NULL;
}

/* Takes a GPU session's place and puts a new session there with one hold; called with the lock held.  0, EBUSY, EPERM, ENOTSUP or ENOMEM. */
static int
session_reserve(
	struct gpu_share *share,
	const void *agent,
	const char *origin,
	struct webgl_session **session)
{
	struct gpu_session_place place;
	struct webgl_session *made;
	int error;

	/* One of the process's GPU sessions, which also refuses a site whose work lost one. */
	error = gpu_session_take(origin, &place);
	if (error != 0)
		return error;

	/* The session with its own copy of the origin. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL) {
		gpu_session_give(&place);
		return ENOMEM;
	}
	made->origin = strdup(origin);
	if (made->origin == NULL) {
		free(made);
		gpu_session_give(&place);
		return ENOMEM;
	}

	/* What it is from the start. */
	made->share = share;
	made->agent = agent;
	made->slot = place.index;
	made->holds = 1U;
	made->display = EGL_NO_DISPLAY;
	made->surface = EGL_NO_SURFACE;

	/* Succeeded: the place is its own. */
	sessions[place.index] = made;
	*session = made;
	return 0;
}

/* Makes a session's display of its own key, a config and the 1x1 pbuffer.  0, ENOTSUP, ENOMEM or EIO. */
static int
session_start(
	struct webgl_session *session)
{
	static const EGLint pbuffer[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_UNWAITED_SWAP_ZEDBSD, EGL_TRUE, EGL_NONE };
	EGLAttrib key[3];
	EGLBoolean initialized;
	uint64_t heap;
	int error;

	/* The GPU memory the process's sessions may hold together comes from the largest heap. */
	heap = gpu_share_heap_bytes(session->share);
	gpu_memory_limit(heap);

	/* The display of this key has a device of its own. */
	key[0] = EGL_DISPLAY_KEY_ZEDBSD;
	key[1] = (EGLAttrib)(session->slot + 1U);
	key[2] = EGL_NONE;
	session->display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, (void *)EGL_DEFAULT_DISPLAY, key);
	if (session->display == EGL_NO_DISPLAY) {
		error = session_egl_error();
		return error;
	}

	/* The device. */
	initialized = eglInitialize(session->display, NULL, NULL);
	if (initialized != EGL_TRUE) {
		error = session_egl_error();
		return error;
	}

	/* A config, with OpenGL ES 3 when the device has it. */
	error = session_choose_config(session);
	if (error != 0)
		return error;

	/* OpenGL ES records into a surface, so there is one, of one pixel, whose swaps do not wait for the device. */
	session->surface = eglCreatePbufferSurface(session->display, session->config, pbuffer);
	if (session->surface == EGL_NO_SURFACE) {
		error = session_egl_error();
		return error;
	}

	/* Succeeded: contexts can be made. */
	return 0;
}

/* Chooses the RGBA config without depth, of OpenGL ES 3 when there is one, else of OpenGL ES 2.  0 or ENOTSUP. */
static int
session_choose_config(
	struct webgl_session *session)
{
	EGLint wanted[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_NONE
	};
	EGLint count;
	EGLBoolean chosen;

	/* The first config of OpenGL ES 3. */
	count = 0;
	chosen = eglChooseConfig(session->display, wanted, &session->config, 1, &count);
	if (chosen == EGL_TRUE && count == 1) {
		session->three = 1;
		return 0;
	}

	/* A device of OpenGL ES 2 only: the renderable type is the entry before the list's end. */
	wanted[13] = EGL_OPENGL_ES2_BIT;
	count = 0;
	chosen = eglChooseConfig(session->display, wanted, &session->config, 1, &count);
	if (chosen != EGL_TRUE || count != 1)
		return ENOTSUP;

	/* Succeeded: an OpenGL ES 2 config. */
	return 0;
}

/* The errno value of the last EGL error of a call that failed. */
static int
session_egl_error(
	void)
{
	EGLint error;

	/* Memory ran short, the device was lost, or the machine has none to give. */
	error = eglGetError();
	if (error == EGL_BAD_ALLOC)
		return ENOMEM;
	if (error == EGL_CONTEXT_LOST)
		return EIO;

	/* Succeeded in naming it: nothing here can draw. */
	return ENOTSUP;
}

/* Ends a session's display and frees its place; no context of it is left. */
static void
session_end(
	struct webgl_session *session)
{
	struct gpu_session_place place;
	EGLDisplay current;

	/* The pbuffer is released from the thread before it goes, then the device with the display. */
	if (session->display != EGL_NO_DISPLAY) {
		current = eglGetCurrentDisplay();
		if (current == session->display)
			(void)eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (session->surface != EGL_NO_SURFACE)
			(void)eglDestroySurface(session->display, session->surface);
		(void)eglTerminate(session->display);
	}

	/* The place is free only now, when no thread of this key uses the display. */
	pthread_mutex_lock(&sessions_lock);

	sessions[session->slot] = NULL;

	pthread_mutex_unlock(&sessions_lock);

	/* Its GPU session goes back once the table no longer names it. */
	place.index = session->slot;
	gpu_session_give(&place);

	/* The record and its copy of the origin. */
	free(session->origin);
	free(session);
}
