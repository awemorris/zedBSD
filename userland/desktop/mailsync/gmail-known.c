/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Gmail messages taken lately, up to GM_KNOWN_MAX of one account.  A
 * message with two labels is in two folders; keeping what was taken for one
 * spares asking for it again for the other.
 *
 * Each is kept with a history number: the changes up to it are in it.  It is
 * given only to one who asks for no newer than that.  The account's threads
 * share it, so a lock guards it, held only while a message is copied.
 */

#include "userland/desktop/mailsync/gmail-internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The heads of the chains the ids are looked up by. */
#define KNOWN_BUCKETS	2048U

/* The end of a chain. */
#define KNOWN_NONE	(-1)

/* One message kept, in a ring whose oldest is replaced. */
struct gm_kept {
	struct gm_message message;
	int64_t as_of;
	int used;
	int next;	/* in its chain; KNOWN_NONE at the end */
};

/* The ring and the chains over it. */
struct gm_known {
	pthread_mutex_t lock;
	struct gm_kept ring[GM_KNOWN_MAX];
	int heads[KNOWN_BUCKETS];
	size_t slot;	/* the one replaced next */
};

static unsigned known_bucket(const char *id);
static int known_find(const struct gm_known *known, const char *id);
static void known_unlink(struct gm_known *known, int index);

/*
 * Makes an empty memory of messages.  Returns 0, ENOMEM or the error of the
 * lock.
 */
int
gm_known_new(
	struct gm_known **known)
{
	struct gm_known *made;
	size_t at;
	int error;

	/* Room for all of it, and its lock. */
	*known = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}

	/* No chain has anything. */
	for (at = 0U; at < KNOWN_BUCKETS; at++)
		made->heads[at] = KNOWN_NONE;

	/* Succeeded: the caller frees it. */
	*known = made;
	return 0;
}

/*
 * Releases the memory and what it keeps (NULL is allowed).  No thread may be
 * using it.
 */
void
gm_known_free(
	struct gm_known *known)
{
	size_t at;

	/* Nothing. */
	if (known == NULL)
		return;

	/* Each message kept, the lock and the room. */
	for (at = 0U; at < GM_KNOWN_MAX; at++) {
		if (known->ring[at].used)
			gm_message_clear(&known->ring[at].message);
	}
	(void)pthread_mutex_destroy(&known->lock);
	free(known);
}

/*
 * Gives a copy of the message of id when what is kept has the changes up to
 * at_least.  Returns 0 (the caller clears the copy), ENOENT or ENOMEM.
 */
int
gm_known_take(
	struct gm_known *known,
	const char *id,
	int64_t at_least,
	struct gm_message *message)
{
	int index;
	int error;

	/* Looks it up and copies it under the lock. */
	(void)pthread_mutex_lock(&known->lock);
	error = ENOENT;
	index = known_find(known, id);
	if (index != KNOWN_NONE && known->ring[index].as_of >= at_least)
		error = gm_message_copy(&known->ring[index].message, message);
	(void)pthread_mutex_unlock(&known->lock);
	return error;
}

/*
 * Keeps a copy of a message as of the history number as_of, in place of an
 * older one of the same id.  Without memory it is not kept.
 */
void
gm_known_put(
	struct gm_known *known,
	const struct gm_message *message,
	int64_t as_of)
{
	struct gm_message copy;
	struct gm_kept *kept;
	unsigned bucket;
	int index;
	int error;

	/* The copy is made outside the lock. */
	error = gm_message_copy(message, &copy);
	if (error != 0)
		return;

	/* One of the same id stays in its place, when it is not newer. */
	(void)pthread_mutex_lock(&known->lock);
	index = known_find(known, message->id);
	if (index != KNOWN_NONE) {
		kept = &known->ring[index];
		if (kept->as_of > as_of) {
			(void)pthread_mutex_unlock(&known->lock);
			gm_message_clear(&copy);
			return;
		}
		gm_message_clear(&kept->message);
		kept->message = copy;
		kept->as_of = as_of;
		(void)pthread_mutex_unlock(&known->lock);
		return;
	}

	/* Else the oldest goes and this one takes its place. */
	index = (int)known->slot;
	known->slot = (known->slot + 1U) % GM_KNOWN_MAX;
	kept = &known->ring[index];
	if (kept->used) {
		known_unlink(known, index);
		gm_message_clear(&kept->message);
	}
	bucket = known_bucket(copy.id);
	kept->message = copy;
	kept->as_of = as_of;
	kept->used = 1;
	kept->next = known->heads[bucket];
	known->heads[bucket] = index;
	(void)pthread_mutex_unlock(&known->lock);
}

/* The chain of an id (FNV-1a). */
static unsigned
known_bucket(
	const char *id)
{
	uint32_t hash;
	size_t at;

	hash = 2166136261U;
	for (at = 0U; id[at] != '\0'; at++) {
		hash ^= (unsigned char)id[at];
		hash *= 16777619U;
	}
	return hash % KNOWN_BUCKETS;
}

/* The place of an id in the ring, or KNOWN_NONE (the lock held). */
static int
known_find(
	const struct gm_known *known,
	const char *id)
{
	unsigned bucket;
	int index;
	int differs;

	bucket = known_bucket(id);
	for (index = known->heads[bucket]; index != KNOWN_NONE; index = known->ring[index].next) {
		differs = strcmp(known->ring[index].message.id, id);
		if (differs == 0)
			break;
	}
	return index;
}

/* Takes a place out of its chain (the lock held). */
static void
known_unlink(
	struct gm_known *known,
	int index)
{
	unsigned bucket;
	int *link;

	bucket = known_bucket(known->ring[index].message.id);
	for (link = &known->heads[bucket]; *link != KNOWN_NONE; link = &known->ring[*link].next) {
		if (*link == index) {
			*link = known->ring[index].next;
			return;
		}
	}
}
