/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A Web Audio context as the engine shares it: the graph, held by the
 * handles of a script and by the thread that computes, counted so that the
 * last to let go frees it, and the news the computing thread leaves for the
 * thread of the scripts.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_CONTEXT_H
#define KEILAND_BROWSER_WEBAUDIO_CONTEXT_H

#include "base/thread.h"
#include "webaudio/graph.h"

#include <stdint.h>

/* What a context has to tell the thread of its scripts. */
#define WEBAUDIO_NEWS_ENDED	1U	/* a source ended */
#define WEBAUDIO_NEWS_SUSPENDED	2U	/* an offline rendering stopped at a time asked for */
#define WEBAUDIO_NEWS_COMPLETE	4U	/* an offline rendering is done */
#define WEBAUDIO_NEWS_SCRIPT	8U	/* a script processor has a block waiting */

struct webaudio_offline;		/* the computing of an offline context (offline.c) */

/*
 * A graph shared by the handles of a script and the thread that computes
 * it.  The last one to let it go frees the graph.
 */
struct webaudio_context {
	int references;			/* atomic */
	int closing;			/* atomic: the thread that computes stops at the next quantum */
	uint32_t number;		/* of the process, never 0 */
	uint32_t channels;
	double rate;
	struct webaudio_graph *graph;
	struct webaudio_offline *offline;	/* the computing of an offline one, or NULL */
	void (*offline_free)(struct webaudio_offline *offline);	/* frees it, at the last release */
	struct wb_mutex lock;		/* over the three below */
	uint32_t news;
	void (*wake)(void *owner);
	void *owner;
};

/* Makes a context of a new graph, held once; 0, or the error of the graph or the memory. */
int webaudio_context_create(double rate, uint32_t channels, struct webaudio_context **context);

/* Takes one more hold, and lets one go: any thread may, and the last frees the graph and its nodes. */
struct webaudio_context *webaudio_context_keep(struct webaudio_context *context);
void webaudio_context_release(struct webaudio_context *context);

/*
 * Names whom to wake, on any thread, when there is news; NULL for nobody,
 * after which no wake of it runs.  The wake is called with the context's
 * lock held: it must not call back into the context.
 */
void webaudio_context_watch(struct webaudio_context *context, void (*wake)(void *owner), void *owner);
void webaudio_context_tell(struct webaudio_context *context, uint32_t news);

/* Gives the news since the last call, and forgets them. */
uint32_t webaudio_context_take(struct webaudio_context *context);

/* Gives the news not taken yet, and keeps them. */
uint32_t webaudio_context_pending(struct webaudio_context *context);

/* Asks the thread that computes to stop, and tells whether it was asked. */
void webaudio_context_close(struct webaudio_context *context);
int webaudio_context_closing(struct webaudio_context *context);

#endif
