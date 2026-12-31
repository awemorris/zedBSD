/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The read of a file of the SMB backend (smb.h): up to 16 READs are kept
 * under way and their bytes given in the order they were asked, with no lock
 * held.  A piece the server or a lack of credits made short is asked again
 * from where it stopped before the next one is given.
 */

#include "userland/desktop/remotefiles/smb.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most READs one read keeps under way. */
#define SMB_READ_AHEAD		16U

/* One READ under way; bytes is behind the struct, asked of them. */
struct smb_read_ask {
	struct rf_smb_ask ask;
	uint64_t offset;
	uint32_t want;			/* of the range this one stands for */
	uint32_t asked;			/* by the request: less than want when credits are short */
	uint32_t got;			/* received */
	uint32_t status;
	int ended;			/* the file ends at offset or before */
	uint8_t *bytes;
};

/*
 * What one read carries: the ring of READs under way, head first, and the
 * range asked for.  Used by one thread with the connection's lock held.
 */
struct smb_reading {
	struct rf_smb_server *server;
	const struct rf_file *file;
	struct smb_read_ask *ring[SMB_READ_AHEAD];
	unsigned head;
	unsigned count;
	uint32_t piece;			/* the server's largest read */
	uint64_t start;			/* of the range asked for */
	uint64_t next;			/* the first byte not asked for yet */
	uint64_t stop;			/* one past the range */
};

static int smb_read_fill(struct smb_reading *reading, struct rf_call *call);
static int smb_read_queue(struct smb_reading *reading, uint64_t offset, uint32_t length, struct smb_read_ask **ask);
static int smb_read_rest(struct smb_reading *reading, struct rf_call *call, uint64_t offset, uint32_t length);
static int smb_read_reply(struct rf_smb_ask *base, const struct smb_client_reply *reply);

/*
 * Gives a range of a file to sink, with several READs under way.
 */
int
rf_smb_read(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size),
	void *context,
	uint64_t *end)
{
	struct rf_smb_server *place;
	struct smb_reading reading;
	struct smb_client_facts facts;
	struct smb_read_ask *ask;
	uint64_t position;
	uint32_t missing;
	int error;

	/* An empty range asks the server nothing. */
	if (length == 0)
		return 0;

	/* The range, cut at the last offset there is. */
	place = server;
	memset(&reading, 0, sizeof(reading));
	reading.server = place;
	reading.file = file;
	reading.start = offset;
	reading.next = offset;
	reading.stop = UINT64_MAX;
	if (length <= UINT64_MAX - offset)
		reading.stop = offset + length;

	/* Asks ahead and gives the answers in the order they were asked. */
	rf_smb_lock(place->smb);

	smb_client_facts(rf_smb_client(place->smb), &facts);
	reading.piece = facts.read_max;
	if (reading.piece == 0)
		reading.piece = SMB_CLIENT_IO_MAX;
	error = 0;
	for (;;) {
		/* Ends once every piece was asked for and given. */
		if (reading.count == 0 && reading.next >= reading.stop)
			break;

		/* A call that ended sends nothing more; else the ring is filled again. */
		error = rf_call_ended(call);
		if (error != 0)
			break;
		error = smb_read_fill(&reading, call);
		if (error != 0)
			break;

		/* The oldest READ is the next part of the range. */
		ask = reading.ring[reading.head];
		error = rf_smb_ask_wait(&ask->ask, call);
		if (error != 0) {
			(void)rf_smb_status(call, ask->status, 0);
			break;
		}

		/* The answered READ leaves the ring. */
		reading.head = (reading.head + 1U) % SMB_READ_AHEAD;
		reading.count--;

		/* The file ends here; past its size the first READ only says that nothing is there. */
		if (ask->ended != 0) {
			*end = ask->offset;
			if (ask->offset == reading.start && reading.start > file->info.size)
				*end = file->info.size;
			rf_smb_ask_leave(&ask->ask);
			break;
		}

		/* Nothing given and no end would not end. */
		if (ask->got == 0) {
			rf_smb_ask_leave(&ask->ask);
			error = EIO;
			break;
		}

		/* The bytes go to the caller with no lock held; the ask is this thread's alone. */
		rf_smb_unlock(place->smb);

		/* Tells that the server is answering, and hands over the bytes. */
		rf_call_progress(call);
		error = sink(context, ask->offset, ask->bytes, ask->got);

		/* Takes the lock again for the ring. */
		rf_smb_lock(place->smb);

		/* What a short answer left out is asked first. */
		position = ask->offset + ask->got;
		missing = 0;
		if (ask->got < ask->want)
			missing = ask->want - ask->got;
		rf_smb_ask_leave(&ask->ask);
		if (error == 0 && missing != 0)
			error = smb_read_rest(&reading, call, position, missing);
		if (error != 0)
			break;
	}

	/* Leaves the READs still under way; their answers are thrown away. */
	while (reading.count != 0) {
		rf_smb_ask_leave(&reading.ring[reading.head]->ask);
		reading.head = (reading.head + 1U) % SMB_READ_AHEAD;
		reading.count--;
	}

	rf_smb_unlock(place->smb);

	/* Reports why the range is not all there. */
	if (error != 0)
		return error;

	/* Succeeded: every byte up to the end was given. */
	return 0;
}

/*
 * Queues the READs of a range while the ring has a place.  A read with none
 * under way waits for room; one with some waits for its own answers.
 */
static int
smb_read_fill(
	struct smb_reading *reading,
	struct rf_call *call)
{
	struct smb_read_ask *ask;
	uint64_t left;
	uint32_t size;
	int error;

	/* Asks for the next pieces. */
	while (reading->count < SMB_READ_AHEAD && reading->next < reading->stop) {
		/* A piece is the server's size, or what is left. */
		left = reading->stop - reading->next;
		size = reading->piece;
		if (left < size)
			size = (uint32_t)left;
		error = smb_read_queue(reading, reading->next, size, &ask);
		if (error == EAGAIN && reading->count != 0)
			break;
		if (error == EAGAIN) {
			error = rf_smb_again(reading->server->smb, call);
			if (error != 0)
				return error;
			continue;
		}

		/* Ends the read on a READ that could not be sent. */
		if (error != 0)
			return error;

		/* A piece short of credits leaves the rest to the next one. */
		ask->want = ask->asked;
		reading->ring[(reading->head + reading->count) % SMB_READ_AHEAD] = ask;
		reading->count++;
		reading->next += ask->asked;
	}

	/* Succeeded: at least one is under way. */
	return 0;
}

/* Queues one READ with room for its bytes behind it; EAGAIN when the client has no room. */
static int
smb_read_queue(
	struct smb_reading *reading,
	uint64_t offset,
	uint32_t length,
	struct smb_read_ask **ask)
{
	struct rf_smb_ask *base;
	struct smb_read_ask *made;
	struct rf_smb *smb;
	size_t size;
	int error;

	/* The bytes are part of the same allocation. */
	smb = reading->server->smb;
	error = rf_smb_ask_new(smb, sizeof(*made) + length, smb_read_reply, &base);
	if (error != 0)
		return error;

	/* Keeps where the piece belongs. */
	made = (struct smb_read_ask *)base;
	made->offset = offset;
	made->bytes = (uint8_t *)(made + 1);

	/* Queues it on the file's handle; the client may ask for less. */
	size = length;
	error = smb_client_read(rf_smb_client(smb), &reading->file->handle, offset, &size, &base->id);
	if (error != 0) {
		rf_smb_ask_leave(base);
		return error;
	}

	/* Sends it off. */
	made->asked = (uint32_t)size;
	rf_smb_ask_queued(base);

	/* Succeeded: it is under way. */
	*ask = made;
	return 0;
}

/* Puts a READ of what a short answer left out at the head of the ring, so that it is given next. */
static int
smb_read_rest(
	struct smb_reading *reading,
	struct rf_call *call,
	uint64_t offset,
	uint32_t length)
{
	struct smb_read_ask *ask;
	int error;

	/* Waits while there is no room; the answers of the others make it. */
	for (;;) {
		error = smb_read_queue(reading, offset, length, &ask);
		if (error != EAGAIN)
			break;
		error = rf_smb_again(reading->server->smb, call);
		if (error != 0)
			break;
	}

	/* Ends the read when the rest could not be asked for. */
	if (error != 0)
		return error;

	/* The head's place was just freed. */
	ask->want = length;
	reading->head = (reading->head + SMB_READ_AHEAD - 1U) % SMB_READ_AHEAD;
	reading->ring[reading->head] = ask;
	reading->count++;

	/* Succeeded: it is under way. */
	return 0;
}

/* Copies what a READ told, on the link's thread. */
static int
smb_read_reply(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	struct smb_read_ask *ask;
	int refused;

	/* A refusal is kept for the caller's words. */
	ask = (struct smb_read_ask *)base;
	ask->status = reply->status;
	if (reply->status != 0) {
		refused = smb_status_errno(reply->status);
		if (refused == 0)
			refused = EIO;
		return refused;
	}

	/* An answer that could not be read, or longer than asked, fails the READ. */
	if (reply->error != 0 || reply->size > ask->asked)
		return EIO;

	/* The bytes, or the end of the file. */
	if (reply->size != 0)
		memcpy(ask->bytes, reply->data, reply->size);
	ask->got = (uint32_t)reply->size;
	ask->ended = reply->end;

	/* Succeeded: the caller gives them on. */
	return 0;
}
