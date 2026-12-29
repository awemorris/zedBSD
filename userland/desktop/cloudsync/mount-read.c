/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading side of the mount (mount.h).
 *
 * The store asks two things of the queue while the account is locked: whether
 * the same bytes already wait to be sent to the same place, and to add a
 * change.  Both are answered here.  Asked whether the bytes wait, a doubt is
 * always answered "no": that costs one more sending, while a wrong "yes" would
 * lose the bytes.
 */

#include "userland/desktop/cloudsync/mount.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/queue.h"

static void mount_store_lock(void *context);
static void mount_store_unlock(void *context);
static int mount_store_last(void *context, const char *object, const struct cl_write *write, const char *sha256, int *waiting, int *there);
static int mount_store_add(void *context, const char *object, const struct cl_edit *edit, const char *base, const char *uuid, uint64_t size, const char *sha256);
static int mount_same_place(struct cl_account *account, const struct cl_edit *edit, const struct cl_write *write);
static int mount_same_object(struct cl_account *account, const char *one, const char *other);
static int mount_same_bytes(struct cl_account *account, const char *object, size_t count, const char *sha256);

/*
 * Sets the hash and the queue callbacks of an account's store options.
 */
void
cl_mount_store_options(
	struct cl_account *account,
	struct cl_store_options *options)
{
	/* Refuses missing arguments. */
	if (account == NULL || account->remote == NULL || options == NULL)
		return;

	/* The version of a finished write is named as the service names bytes. */
	options->hash = cl_digest_file_q;
	if (account->remote->hash == 's')
		options->hash = cl_digest_file_s;

	/* The store reaches the queue only under the account's lock. */
	options->lock = mount_store_lock;
	options->unlock = mount_store_unlock;
	options->last = mount_store_last;
	options->add = mount_store_add;
	options->context = account;
}

/* Takes the account lock for the store. */
static void
mount_store_lock(
	void *context)
{
	/* Also brings the tree and the order up to date with the tables. */
	cl_account_lock((struct cl_account *)context);
}

/* Gives the account lock back for the store. */
static void
mount_store_unlock(
	void *context)
{
	/* Lets the other threads of the account go on. */
	cl_account_unlock((struct cl_account *)context);
}

/*
 * Reports whether changes wait for object, and whether the last bytes among
 * them are the written bytes, going to the place the write names.  Called
 * with the account locked.
 */
static int
mount_store_last(
	void *context,
	const char *object,
	const struct cl_write *write,
	const char *sha256,
	int *waiting,
	int *there)
{
	struct cl_account *account;
	const struct cl_change *entry;
	size_t at;
	int differs;
	int same;
	int error;

	/* Refuses missing arguments. */
	if (context == NULL || object == NULL || write == NULL || waiting == NULL || there == NULL)
		return EINVAL;
	*waiting = 0;
	*there = 0;
	account = (struct cl_account *)context;

	/* Walks every waiting change of the object, the earliest first. */
	differs = 0;
	at = 0U;
	for (;;) {
		error = cl_order_of(account->order, object, &at, &entry);
		if (error != 0)
			break;
		*waiting = 1;

		/* A change that cannot be read, or removes the thing, ends any sameness. */
		if (entry->edit == NULL || entry->edit->op == CL_REMOVE) {
			differs = 1;
			continue;
		}

		/* A change that goes somewhere else than the write ends it too. */
		same = mount_same_place(account, entry->edit, write);
		if (same == 0)
			differs = 1;
	}

	/* Nothing waits, or something waiting does not fit: the bytes are sent. */
	if (*waiting == 0 || differs != 0)
		return 0;

	/* Without a hash of the write there is nothing to compare. */
	if (sha256 == NULL || sha256[0] == '\0')
		return 0;

	/* Compares with the last bytes among the waiting changes. */
	same = mount_same_bytes(account, object, at, sha256);
	if (same != 0)
		*there = 1;

	/* Succeeded: waiting and there say what the queue holds. */
	return 0;
}

/* Adds one change of a finished write, its bytes in payload/<uuid>. */
static int
mount_store_add(
	void *context,
	const char *object,
	const struct cl_edit *edit,
	const char *base,
	const char *uuid,
	uint64_t size,
	const char *sha256)
{
	struct ol_change change;
	struct cl_edit copy;
	uint64_t sequence;
	int error;

	/* Refuses missing arguments. */
	if (context == NULL || object == NULL || edit == NULL || base == NULL || uuid == NULL || sha256 == NULL)
		return EINVAL;

	/* The queue's record of the change; its strings are only borrowed. */
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%s", uuid);
	change.object = (char *)object;
	change.base = (char *)base;
	change.payload = (char *)uuid;
	change.payload_size = size;
	(void)snprintf(change.payload_hash, sizeof(change.payload_hash), "%s", sha256);

	/* The engine marks its own copy of the edit. */
	copy = *edit;
	sequence = 0ULL;
	error = cl_engine_add((struct cl_account *)context, &change, &copy, &sequence);
	if (error != 0)
		return error;

	/* Succeeded: the change is durable and waits to be sent. */
	return 0;
}

/* Reports 1 when every name and place the edit sets is what the write has. */
static int
mount_same_place(
	struct cl_account *account,
	const struct cl_edit *edit,
	const struct cl_write *write)
{
	const char *replaces;
	int same;

	/* A folder the edit moves to must be the write's folder, under either id. */
	if (edit->parent != NULL && edit->parent[0] != '\0') {
		same = mount_same_object(account, edit->parent, write->parent);
		if (same == 0)
			return 0;
	}

	/* A name the edit gives must be the write's name. */
	if (edit->name != NULL && edit->name[0] != '\0') {
		if (write->name == NULL || strcmp(edit->name, write->name) != 0)
			return 0;
	}

	/* A thing the edit replaces must be the one the write replaces. */
	if (edit->replaces != NULL && edit->replaces[0] != '\0') {
		replaces = write->replaces;
		if (replaces == NULL || strcmp(edit->replaces, replaces) != 0)
			return 0;
	}

	/* Succeeded: the edit goes where the write goes. */
	return 1;
}

/*
 * Reports 1 when two ids mean one thing: a thing that got its id at the
 * service may still be named by its "new-" id.
 */
static int
mount_same_object(
	struct cl_account *account,
	const char *one,
	const char *other)
{
	struct cl_seen first;
	struct cl_seen second;
	int error;
	int other_error;
	int compared;

	/* A write without the id can match nothing. */
	if (other == NULL)
		return 0;

	/* Equal ids need no lookup. */
	compared = strcmp(one, other);
	if (compared == 0)
		return 1;

	/* Resolves both ids; a thing that cannot be seen is not the same. */
	error = cl_tree_get(account->tree, one, &first);
	other_error = cl_tree_get(account->tree, other, &second);
	if (error != 0 || other_error != 0)
		return 0;

	/* Compares what each id means now. */
	compared = strcmp(first.object, second.object);
	if (compared != 0)
		return 0;

	/* Succeeded: both ids mean the same thing. */
	return 1;
}

/*
 * Reports 1 when the last waiting change of object that carries bytes carries
 * bytes with this SHA-256.  count: how many changes wait for object.
 */
static int
mount_same_bytes(
	struct cl_account *account,
	const char *object,
	size_t count,
	const char *sha256)
{
	const struct cl_change *entry;
	struct ol_change change;
	size_t index;
	size_t at;
	int carries;
	int same;
	int error;

	/* Goes back from the latest change until one has bytes. */
	for (index = count; index > 0U; index--) {
		at = index - 1U;
		error = cl_order_of(account->order, object, &at, &entry);
		if (error != 0)
			break;

		/* The queue's own record holds the hash of the bytes. */
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(account->queue, NULL, entry->seq - 1ULL, &change);
		if (error != 0)
			break;

		/* A change that was settled meanwhile is not compared. */
		if (change.seq != entry->seq) {
			ol_change_clear(&change);
			break;
		}

		/* A change without bytes says nothing: looks further back. */
		carries = 0;
		if (change.payload != NULL && change.payload[0] != '\0')
			carries = 1;
		if (carries == 0) {
			ol_change_clear(&change);
			continue;
		}

		/* The latest bytes decide. */
		same = 0;
		if (strcmp(change.payload_hash, sha256) == 0)
			same = 1;
		ol_change_clear(&change);
		return same;
	}

	/* No bytes to compare with. */
	return 0;
}
