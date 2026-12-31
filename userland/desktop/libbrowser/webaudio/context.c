/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared context of Web Audio (context.h): the count of its holders, the
 * news left for the thread of the scripts and the request to stop computing.
 * The count and the request are atomic; the news and whom to wake are under
 * the context's lock.
 */

#include "webaudio/context.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>

/*
 * The number given to the last context made in the process.
 *
 * It only grows, by atomic additions, so that a context is told from one that
 * was freed before it; 0 stands for no context and is passed over.
 */
static uint32_t context_numbers;

static uint32_t context_number(void);

/*
 * Makes a context of a new graph.
 *
 * The caller holds it once and lets it go with webaudio_context_release.
 */
int
webaudio_context_create(
	double rate,
	uint32_t channels,
	struct webaudio_context **context)
{
	struct webaudio_context *made;
	int error;

	*context = NULL;

	/* Allocates the context. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The lock of the news. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The graph the holders share. */
	error = webaudio_graph_create(rate, channels, &made->graph);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* One holder, the caller. */
	made->references = 1;
	made->channels = channels;
	made->rate = rate;
	made->number = context_number();

	/* Succeeded: the caller has a context. */
	*context = made;
	return 0;
}

/*
 * Takes one more hold on a context.
 */
struct webaudio_context *
webaudio_context_keep(
	struct webaudio_context *context)
{
	(void)portable_atomic_add_fetch(&context->references, 1, PORTABLE_RELAXED);

	/* The same context, held once more. */
	return context;
}

/*
 * Lets go of one hold; the last one frees the graph and the context.
 */
void
webaudio_context_release(
	struct webaudio_context *context)
{
	int left;

	/* Nothing held. */
	if (context == NULL)
		return;

	/* Another holder remains. */
	left = portable_atomic_sub_fetch(&context->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/* The computing of an offline one, which nothing runs any more. */
	if (context->offline != NULL)
		context->offline_free(context->offline);

	/* The last holder frees the graph, its nodes with it, and the context. */
	webaudio_graph_destroy(context->graph);
	wb_mutex_destroy(&context->lock);
	free(context);
}

/*
 * Names whom to wake when there is news, or nobody.
 */
void
webaudio_context_watch(
	struct webaudio_context *context,
	void (*wake)(void *owner),
	void *owner)
{
	/* A wake under way ends before the lock is taken, and none of the old one starts after. */
	wb_mutex_lock(&context->lock);

	context->wake = wake;
	context->owner = owner;

	wb_mutex_unlock(&context->lock);
}

/*
 * Adds news and wakes whoever watches.
 */
void
webaudio_context_tell(
	struct webaudio_context *context,
	uint32_t news)
{
	/* The wake is called with the lock held, so that watching nobody ends it for good. */
	wb_mutex_lock(&context->lock);

	context->news |= news;
	if (context->wake != NULL)
		context->wake(context->owner);

	wb_mutex_unlock(&context->lock);
}

/*
 * Gives the news since the last call and forgets them.
 */
uint32_t
webaudio_context_take(
	struct webaudio_context *context)
{
	uint32_t news;

	/* Reads and empties them together. */
	wb_mutex_lock(&context->lock);

	news = context->news;
	context->news = 0;

	wb_mutex_unlock(&context->lock);

	/* Reports the news. */
	return news;
}

/*
 * Gives the news not taken yet and keeps them.
 */
uint32_t
webaudio_context_pending(
	struct webaudio_context *context)
{
	uint32_t news;

	/* Reads them as they are now. */
	wb_mutex_lock(&context->lock);

	news = context->news;

	wb_mutex_unlock(&context->lock);

	/* Reports the news. */
	return news;
}

/*
 * Asks the thread that computes to stop at its next quantum.
 */
void
webaudio_context_close(
	struct webaudio_context *context)
{
	portable_atomic_store(&context->closing, 1, PORTABLE_RELEASE);
}

/*
 * Tells whether the context was asked to close.
 */
int
webaudio_context_closing(
	struct webaudio_context *context)
{
	int closing;

	closing = portable_atomic_load(&context->closing, PORTABLE_ACQUIRE);

	/* Reports the request. */
	return closing;
}

/* The number of a new context: the next of the process, never 0. */
static uint32_t
context_number(
	void)
{
	uint32_t number;

	/* The count goes on past 0 should it ever wrap round. */
	do {
		number = portable_atomic_add_fetch(&context_numbers, 1, PORTABLE_RELAXED);
	} while (number == 0);

	/* Reports the number. */
	return number;
}
