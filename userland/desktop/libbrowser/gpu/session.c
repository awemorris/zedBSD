/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The process's table of GPU sessions (gpu/session.h): the places taken, the
 * sites refused after their work lost a session, and the GPU memory charged.
 * Everything lives as long as the process, under one lock that is held over
 * no call outside this file.
 */

#include "gpu/session.h"

#include "base/thread.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* How many sites that lost a session are remembered. */
#define SESSION_REFUSALS	64U

/*
 * The bytes a refusal keeps of an origin, with the NUL.  A longer origin is
 * compared by its first bytes, so that it is refused together with the others
 * that share them rather than let through.
 */
#define SESSION_ORIGIN_BYTES	256U

/* The least and the most GPU memory the sessions may hold together, and the part of the largest heap they may have. */
#define SESSION_MEMORY_LEAST	((uint64_t)256U * 1024U * 1024U)
#define SESSION_MEMORY_MOST	((uint64_t)2048U * 1024U * 1024U)
#define SESSION_MEMORY_PART	4U

/*
 * One site that lost a session.  losses is 0 while the record is free, 1
 * after the first loss (refused until lifted by a reload of its page) and 2
 * from the second (refused for the rest of the process).  order is the number
 * of the blame that last marked it, which tells the oldest.
 */
struct session_refusal {
	char origin[SESSION_ORIGIN_BYTES];
	uint32_t losses;
	int lifted;
	uint64_t order;
};

/* The lock of every state below; it is a leaf, taken while any other lock may be held. */
static struct wb_static_mutex session_lock = WB_STATIC_MUTEX_INIT;

/* The places taken (1) or free (0); a place is taken from gpu_session_take to gpu_session_give. */
static int session_taken[GPU_SESSIONS];

/* The sites that lost a session, kept for the life of the process unless pushed out by newer ones. */
static struct session_refusal session_refusals[SESSION_REFUSALS];

/* How many blames were made, which numbers the order of the records. */
static uint64_t session_blames;

/* The most bytes the sessions may hold together, 0 until a heap was told, and the bytes charged now. */
static uint64_t session_memory_most;
static uint64_t session_memory_held;

static struct session_refusal *session_refusal_find(const char *origin);
static struct session_refusal *session_refusal_room(void);
static int session_is_refused(const char *origin);

/*
 * Takes a free place for a session of a site that is not refused.
 */
int
gpu_session_take(
	const char *origin,
	struct gpu_session_place *place)
{
	uint32_t index;
	int refused;
	int error;

	/* Without the program's threads there is no lock to keep the table with. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return error;

	/* A refused site gets none, whether or not a place is free. */
	refused = session_is_refused(origin);
	if (refused) {
		wb_static_mutex_unlock(&session_lock);

		return EPERM;
	}

	/* The first free place. */
	for (index = 0U; index < GPU_SESSIONS; index++) {
		if (session_taken[index] == 0)
			break;
	}
	if (index == GPU_SESSIONS) {
		wb_static_mutex_unlock(&session_lock);

		return EBUSY;
	}

	/* Taken until it is given back. */
	session_taken[index] = 1;

	wb_static_mutex_unlock(&session_lock);

	/* Succeeded: the caller holds the place. */
	place->index = index;
	return 0;
}

/*
 * Gives back a place taken.
 */
void
gpu_session_give(
	const struct gpu_session_place *place)
{
	int error;

	/* Without the lock no place was ever taken. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return;

	/* Free for the next session. */
	if (place->index < GPU_SESSIONS)
		session_taken[place->index] = 0;

	wb_static_mutex_unlock(&session_lock);
}

/*
 * Records that a site's work lost a session.
 */
void
gpu_session_blame(
	const char *origin)
{
	struct session_refusal *refusal;
	size_t length;
	int error;

	/* Without the program's threads no session exists to be lost. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return;

	/* The site's record, or a new one with as much of the origin as fits. */
	refusal = session_refusal_find(origin);
	if (refusal == NULL) {
		refusal = session_refusal_room();
		length = strlen(origin);
		if (length > SESSION_ORIGIN_BYTES - 1U)
			length = SESSION_ORIGIN_BYTES - 1U;
		memcpy(refusal->origin, origin, length);
		refusal->origin[length] = '\0';
		refusal->losses = 0U;
	}

	/* One loss more (two and more are the same), and refused again until the next reload or for good. */
	if (refusal->losses < 2U)
		refusal->losses++;
	refusal->lifted = 0;
	session_blames++;
	refusal->order = session_blames;

	wb_static_mutex_unlock(&session_lock);
}

/*
 * Lifts the refusal of a site's first loss, as its page is loaded again.
 */
void
gpu_session_forgive(
	const char *origin)
{
	struct session_refusal *refusal;
	int error;

	/* Without the lock no site was ever recorded. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return;

	/* Only the first loss is forgiven; the site stays recorded, so that a second is told apart. */
	refusal = session_refusal_find(origin);
	if (refusal != NULL && refusal->losses == 1U)
		refusal->lifted = 1;

	wb_static_mutex_unlock(&session_lock);
}

/*
 * Tells whether a site is refused a session now.
 */
int
gpu_session_refused(
	const char *origin)
{
	int refused;
	int error;

	/* Without the lock no site was ever recorded. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return 0;

	/* What the site's record says now. */
	refused = session_is_refused(origin);

	wb_static_mutex_unlock(&session_lock);

	/* The answer. */
	return refused;
}

/*
 * Tells whether a site is refused for the rest of the process.
 */
int
gpu_session_banned(
	const char *origin)
{
	const struct session_refusal *refusal;
	int banned;
	int error;

	/* Without the lock no site was ever recorded. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return 0;

	/* Two losses are never forgiven. */
	banned = 0;
	refusal = session_refusal_find(origin);
	if (refusal != NULL && refusal->losses >= 2U)
		banned = 1;

	wb_static_mutex_unlock(&session_lock);

	/* The answer. */
	return banned;
}

/*
 * Bounds the GPU memory of all sessions by the largest heap of a device.
 */
void
gpu_memory_limit(
	uint64_t heap)
{
	uint64_t most;
	int error;

	/* A quarter of the heap, kept between the least and the most. */
	most = heap / SESSION_MEMORY_PART;
	if (most < SESSION_MEMORY_LEAST)
		most = SESSION_MEMORY_LEAST;
	if (most > SESSION_MEMORY_MOST)
		most = SESSION_MEMORY_MOST;

	/* Without the lock nothing is charged either. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return;

	/* The first one told, then only a smaller one. */
	if (session_memory_most == 0U || most < session_memory_most)
		session_memory_most = most;

	wb_static_mutex_unlock(&session_lock);
}

/*
 * Counts GPU memory that is about to be allocated, when it fits.
 */
int
gpu_memory_charge(
	uint64_t bytes)
{
	uint64_t most;
	uint64_t room;
	int error;

	/* Without the program's threads there is no lock to keep the count with. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return error;

	/* What is left under the bound; a bound lowered since may leave nothing. */
	most = session_memory_most;
	if (most == 0U)
		most = SESSION_MEMORY_LEAST;
	room = 0U;
	if (session_memory_held < most)
		room = most - session_memory_held;

	/* Compared before it is added, so that no size wraps the count. */
	if (bytes > room) {
		wb_static_mutex_unlock(&session_lock);

		return ENOMEM;
	}
	session_memory_held += bytes;

	wb_static_mutex_unlock(&session_lock);

	/* Succeeded: the bytes are counted. */
	return 0;
}

/*
 * Gives back GPU memory that was charged.
 */
void
gpu_memory_credit(
	uint64_t bytes)
{
	int error;

	/* Without the lock nothing was charged. */
	error = wb_static_mutex_lock(&session_lock);
	if (error != 0)
		return;

	/* The count never goes below nothing. */
	if (bytes > session_memory_held)
		session_memory_held = 0U;
	else
		session_memory_held -= bytes;

	wb_static_mutex_unlock(&session_lock);
}

/* Returns the record of a site, or NULL; called with the lock held. */
static struct session_refusal *
session_refusal_find(
	const char *origin)
{
	struct session_refusal *refusal;
	uint32_t index;
	int differs;

	/* Every record in use, compared by as many bytes as are kept. */
	for (index = 0U; index < SESSION_REFUSALS; index++) {
		refusal = &session_refusals[index];
		if (refusal->losses == 0U)
			continue;
		differs = strncmp(refusal->origin, origin, SESSION_ORIGIN_BYTES - 1U);
		if (differs != 0)
			continue;

		/* Succeeded: the site's record. */
		return refusal;
	}

	/* The site never lost a session, or was pushed out. */
	return NULL;
}

/*
 * Returns a record for a new site: a free one, else the oldest of the first
 * losses, else (all have lost twice) the oldest of all, so that the newest
 * offender is always recorded.  Called with the lock held.
 */
static struct session_refusal *
session_refusal_room(
	void)
{
	struct session_refusal *refusal;
	struct session_refusal *first;
	struct session_refusal *oldest;
	uint32_t index;

	first = NULL;
	oldest = &session_refusals[0];

	/* A free one is taken at once; the two oldest are noted on the way. */
	for (index = 0U; index < SESSION_REFUSALS; index++) {
		refusal = &session_refusals[index];
		if (refusal->losses == 0U)
			return refusal;
		if (refusal->order < oldest->order)
			oldest = refusal;
		if (refusal->losses != 1U)
			continue;
		if (first == NULL || refusal->order < first->order)
			first = refusal;
	}

	/* The oldest site that lost only once goes. */
	if (first != NULL)
		return first;

	/* Every record lost twice: the oldest goes. */
	return oldest;
}

/* Tells whether a site is refused (1) or not (0); called with the lock held. */
static int
session_is_refused(
	const char *origin)
{
	const struct session_refusal *refusal;

	/* A site that never lost a session. */
	refusal = session_refusal_find(origin);
	if (refusal == NULL)
		return 0;

	/* The first loss was lifted by a reload. */
	if (refusal->losses == 1U && refusal->lifted != 0)
		return 0;

	/* Refused. */
	return 1;
}
