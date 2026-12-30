/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection of the SMB client: what it is opened with, the frames it
 * receives and the messages it sends, the credits and message ids, and the
 * messages on their way (MS-SMB2 3.2.4.1, 3.2.5.1).  It does no I/O and
 * keeps no clock.
 *
 * Only smb_engine_send, which queues, and message_take, which takes an
 * answer, change the credits and the tables.  Every frame and every message
 * of the server is checked before anything of it is used.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libcrypto/cryc-os.h"
#include "userland/base/libcrypto/cryc.h"
#include "userland/base/libntlm/ntlm.h"
#include "userland/base/libsmbclient/smb-client-private.h"
#include "userland/base/libsmbclient/smb-name.h"

/* The longest host, user and domain, in bytes of UTF-8. */
#define ACCOUNT_MAX		255U

/* The least room kept for a frame that is received. */
#define FRAME_ROOM_LEAST	4096U

/* The least room of the output. */
#define OUTPUT_ROOM_LEAST	4096U

/* The body of a CANCEL (MS-SMB2 2.2.30). */
#define CANCEL_BODY		4U

static int options_check(const struct smb_client_options *options);
static int text_take(char *out, const char *text, size_t length);
static int account_take(struct smb_client *client, const struct smb_client_options *options);
static int random_take(struct smb_client *client, const struct smb_client_options *options);
static int buffer_grow(uint8_t **buffer, size_t *room, size_t used, size_t target);
static void secrets_wipe(struct smb_client *client);
static uint32_t message_charge(const struct smb_message *message);
static void credits_ask(struct smb_client *client);
static int output_reserve(struct smb_client *client, size_t size);
static void frame_drop(struct smb_client *client);
static void frame_open(struct smb_client *client);
static void message_take(struct smb_client *client);
static void reply_fill(struct smb_client *client, struct smb_group *group, const struct smb_pending *answered, const struct smb_header *header, const uint8_t *message, size_t size);
static void group_end(struct smb_client *client, struct smb_group *group);
static struct smb_group *group_find(struct smb_client *client, uint32_t id);
static void group_cancel(struct smb_client *client, struct smb_group *group);
static struct smb_pending *pending_find(struct smb_client *client, uint64_t message_id);
static void credits_add(struct smb_client *client, uint16_t granted);

/*
 * Makes a client and queues its NEGOTIATE.
 */
int
smb_client_open(
	const struct smb_client_options *options,
	struct smb_client **client)
{
	struct smb_client *made;
	int error;

	/* Gives nothing on a failure. */
	if (client == NULL)
		return EINVAL;
	*client = NULL;

	/* Refuses options that cannot be used. */
	error = options_check(options);
	if (error != 0)
		return error;

	/* Allocates the connection, with every table empty. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Copies what the login needs; the password is hashed and not kept. */
	error = account_take(made, options);
	if (error == 0)
		error = random_take(made, options);

	/* Gives up, wiping what was already taken. */
	if (error != 0) {
		smb_client_close(made);
		return error;
	}

	/* The connection starts with one credit and the message id 0. */
	made->credits = 1U;
	made->previous_session = options->previous_session;
	made->wall_time = smb_time_write(&options->wall_time);

	/* Queues the first request. */
	made->state = SMB_STATE_NEGOTIATE;
	error = smb_session_start(made);
	if (error != 0) {
		smb_client_close(made);
		return error;
	}

	/* Succeeded. */
	*client = made;
	return 0;
}

/*
 * Frees a client and wipes what it kept.
 */
void
smb_client_close(
	struct smb_client *client)
{
	/* Nothing to free. */
	if (client == NULL)
		return;

	/* The frame may hold decrypted answers. */
	if (client->frame != NULL) {
		cryc_wipe(client->frame, client->frame_room);
		free(client->frame);
	}

	/* The output may hold a sealed login. */
	if (client->output != NULL) {
		cryc_wipe(client->output, client->output_room);
		free(client->output);
	}

	/* The keys, the hashes and the rest of the state. */
	cryc_wipe(client, sizeof(*client));
	free(client);
}

/*
 * Takes bytes the server sent: at most one frame of them, kept until
 * smb_client_next has given all of its messages.
 */
int
smb_client_input(
	struct smb_client *client,
	const uint8_t *bytes,
	size_t size,
	size_t *taken)
{
	uint32_t length;
	size_t limit;
	size_t target;
	size_t count;
	size_t used;
	int error;

	/* Takes nothing once the connection ended. */
	*taken = 0U;
	if (client->state == SMB_STATE_FAILED)
		return client->error;

	/* A whole frame waits for smb_client_next first. */
	if (client->frame_whole)
		return 0;

	/* Gathers the four bytes in front of the frame. */
	used = 0U;
	while (used < size && client->length_have < SMB_LENGTH_SIZE)
		client->length[client->length_have++] = bytes[used++];

	/* They have not all arrived yet. */
	if (client->length_have < SMB_LENGTH_SIZE) {
		*taken = used;
		return 0;
	}

	/* Refuses a frame the connection cannot hold, before room is made for it. */
	if (client->frame_have == 0U) {
		limit = SMB_ENGINE_FRAME_EARLY;
		if (client->state == SMB_STATE_READY || client->state == SMB_STATE_LEAVING)
			limit = SMB_ENGINE_FRAME_MAX;

		/* The first byte is 0, the other three are the length. */
		length = ((uint32_t)client->length[1] << 16) | ((uint32_t)client->length[2] << 8) | client->length[3];
		if (client->length[0] != 0U || length < SMB_HEADER_SIZE || length > limit) {
			smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
			*taken = used;
			return EPROTO;
		}

		client->frame_size = length;
	}

	/* Copies the frame as it arrives, growing its room only as far as that. */
	while (used < size && client->frame_have < client->frame_size) {
		/* Makes room, twice what arrived and at most the whole frame. */
		if (client->frame_have == client->frame_room) {
			target = 2U * client->frame_have;
			if (target < FRAME_ROOM_LEAST)
				target = FRAME_ROOM_LEAST;

			/* Never more than the frame holds. */
			if (target > client->frame_size)
				target = client->frame_size;

			error = buffer_grow(&client->frame, &client->frame_room, client->frame_have, target);
			if (error != 0) {
				smb_engine_fail(client, ENOMEM, SMB_FAILURE_MEMORY, 0U);
				*taken = used;
				return ENOMEM;
			}
		}

		/* As many bytes as there are, fit in the room and belong to the frame. */
		count = client->frame_room - client->frame_have;
		if (count > client->frame_size - client->frame_have)
			count = client->frame_size - client->frame_have;

		/* Never more than were given. */
		if (count > size - used)
			count = size - used;

		memcpy(client->frame + client->frame_have, bytes + used, count);
		client->frame_have += count;
		used += count;
	}

	/* A whole frame waits for smb_client_next. */
	if (client->frame_have == client->frame_size) {
		client->frame_whole = 1;
		client->frame_opened = 0;
		client->frame_position = 0U;
	}

	/* Succeeded. */
	*taken = used;
	return 0;
}

/*
 * The bytes waiting to be sent.
 */
const uint8_t *
smb_client_output(
	struct smb_client *client,
	size_t *size)
{
	/* Nothing waits. */
	*size = client->output_end - client->output_start;
	if (*size == 0U)
		return NULL;

	/* Succeeded. */
	return client->output + client->output_start;
}

/*
 * Takes note that the first size bytes of the output were sent.
 */
void
smb_client_written(
	struct smb_client *client,
	size_t size)
{
	size_t waiting;

	/* Never past the end. */
	waiting = client->output_end - client->output_start;
	if (size > waiting)
		size = waiting;
	client->output_start += size;

	/* An empty output starts again at the front. */
	if (client->output_start == client->output_end) {
		client->output_start = 0U;
		client->output_end = 0U;
	}
}

/*
 * Gives the next answer, taking the messages of the frame one at a time.
 */
int
smb_client_next(
	struct smb_client *client,
	struct smb_client_reply *reply)
{
	/* Takes messages until one of them answers, or there are none. */
	for (;;) {
		/* An answer waits to be given. */
		if (client->reported) {
			*reply = client->report;
			client->reported = 0;
			return 0;
		}

		/* The answer of LOGOFF was given: the session is over. */
		if (client->state == SMB_STATE_LEAVING && client->report.type == SMB_REPLY_LOGOFF)
			smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, 0U);

		/* The connection ended; every answer that arrived before is given. */
		if (client->state == SMB_STATE_FAILED)
			return client->error;

		/* No whole frame yet. */
		if (!client->frame_whole)
			return EAGAIN;

		/* A new frame is first decrypted if it is encrypted. */
		if (!client->frame_opened) {
			frame_open(client);
			continue;
		}

		/* A frame whose messages were all taken makes room for the next. */
		if (client->frame_position >= client->frame_size) {
			frame_drop(client);
			continue;
		}

		/* Takes one message, then does what it left to do. */
		message_take(client);
		if (client->state != SMB_STATE_FAILED) {
			smb_session_poll(client);
			smb_file_poll(client);
		}
	}
}

/*
 * Why the connection ended.
 */
void
smb_client_failure(
	const struct smb_client *client,
	struct smb_client_failure *failure)
{
	/* The first reason, or none. */
	*failure = client->failure;
}

/*
 * What was agreed with the server.
 */
void
smb_client_facts(
	const struct smb_client *client,
	struct smb_client_facts *facts)
{
	/* Nothing before the session is set up. */
	memset(facts, 0, sizeof(*facts));
	if (client->facts.session != 0U)
		*facts = client->facts;
}

/*
 * How many bytes a read or a write queued now would carry.
 */
size_t
smb_client_room(
	const struct smb_client *client)
{
	uint64_t room;
	uint64_t paid;

	/* A request can be queued only when the tables, the output and the credits allow. */
	if (client->state != SMB_STATE_READY || client->pending_count >= SMB_CLIENT_REQUESTS ||
	    client->group_count + client->closing_count >= SMB_CLIENT_REQUESTS || client->credits == 0U ||
	    client->output_end - client->output_start > SMB_ENGINE_UNSENT_MAX)
		return 0U;

	/* The largest of the server's sizes, as far as the credits pay. */
	room = client->facts.read_max;
	if (client->facts.write_max > room)
		room = client->facts.write_max;

	/* Each credit pays for one unit of the data. */
	paid = (uint64_t)client->credits * SMB_ENGINE_CREDIT_BYTES;
	if (room > paid)
		room = paid;

	/* Succeeded. */
	return (size_t)room;
}

/*
 * Asks the server to give a request up.  Its answer still comes.
 */
void
smb_client_cancel(
	struct smb_client *client,
	uint32_t id)
{
	struct smb_group *group;

	/* Only a connection that still works carries a CANCEL. */
	if (client->state != SMB_STATE_READY && client->state != SMB_STATE_LEAVING)
		return;

	/* An id that is answered or unknown names nothing. */
	group = group_find(client, id);
	if (group == NULL)
		return;

	group_cancel(client, group);
}

/*
 * Gives a request up: its answer is not given out, and what it opens is
 * closed by the engine.
 */
void
smb_client_abandon(
	struct smb_client *client,
	uint32_t id)
{
	struct smb_group *group;

	/* Only a connection that still works carries a CANCEL. */
	if (client->state != SMB_STATE_READY && client->state != SMB_STATE_LEAVING)
		return;

	/* An id that is answered or unknown names nothing. */
	group = group_find(client, id);
	if (group == NULL)
		return;

	/* The trees and the end of the session are told whatever the caller wants. */
	if (group->reply.type == SMB_REPLY_TREE || group->reply.type == SMB_REPLY_LOGOFF)
		return;

	/* The answer is dropped when it comes, and the server is asked to hurry. */
	group->abandoned = 1;
	group_cancel(client, group);
}

/*
 * What a function that queues a request answers first.
 */
int
smb_engine_ready(
	const struct smb_client *client)
{
	/* The reason it ended. */
	if (client->state == SMB_STATE_FAILED)
		return client->error;

	/* Not yet, or no more. */
	if (client->state != SMB_STATE_READY)
		return EAGAIN;

	/* Succeeded. */
	return 0;
}

/*
 * Queues one request of count messages in one frame: spends the credits,
 * takes the places in the tables, writes, signs or encrypts.
 */
int
smb_engine_send(
	struct smb_client *client,
	const struct smb_message *messages,
	size_t count,
	enum smb_reply_type type,
	uint32_t tree,
	uint32_t *id)
{
	size_t places[SMB_ENGINE_PARTS];
	size_t starts[SMB_ENGINE_PARTS];
	size_t spans[SMB_ENGINE_PARTS];
	uint32_t charges[SMB_ENGINE_PARTS];
	struct smb_header header;
	struct smb_pending *pending;
	struct smb_group *group;
	struct smb_tree *connected;
	uint8_t *frame;
	uint8_t *message;
	uint64_t first_id;
	uint32_t total;
	size_t length;
	size_t found;
	size_t slot;
	size_t at;
	size_t index;
	uint32_t wanted;
	int sealed;
	int error;

	/* Only a ready connection takes a caller's request. */
	if (id != NULL) {
		error = smb_engine_ready(client);
		if (error != 0)
			return error;
	}

	/* The charge of each message, which the credits must pay. */
	total = 0U;
	for (index = 0U; index < count; index++) {
		/* Without several credits a request holds one unit at most. */
		if (!client->large && messages[index].length > SMB_ENGINE_CREDIT_BYTES)
			return EINVAL;

		charges[index] = message_charge(&messages[index]);
		total += charges[index];
	}

	/* The free credits must pay them all; a compound that cannot go while nothing is on its way asks for more. */
	if (total > client->credits) {
		if (count > 1U && id != NULL && client->pending_count == 0U && !client->hungry)
			credits_ask(client);
		return EAGAIN;
	}

	/* A place for each message. */
	found = 0U;
	for (slot = 0U; slot < SMB_CLIENT_REQUESTS && found < count; slot++) {
		/* Takes a free place. */
		if (!client->pending[slot].used)
			places[found++] = slot;
	}

	/* Too many are on their way. */
	if (found < count)
		return EAGAIN;

	/* A place for the id the caller holds, and no more output while much is unsent. */
	group = NULL;
	if (id != NULL) {
		/* The handles to close keep places free: each request can add one to them. */
		if (client->group_count + client->closing_count >= SMB_CLIENT_REQUESTS)
			return EAGAIN;

		for (slot = 0U; slot < SMB_CLIENT_REQUESTS && group == NULL; slot++) {
			/* Takes the first free one. */
			if (!client->groups[slot].used)
				group = &client->groups[slot];
		}

		/* All the ids are held. */
		if (group == NULL)
			return EAGAIN;

		/* The caller sends first. */
		if (client->output_end - client->output_start > SMB_ENGINE_UNSENT_MAX)
			return EAGAIN;
	}

	/* Only the messages after the login are encrypted, and only when asked. */
	sealed = 0;
	if (client->keyed && client->sealing && messages[0].command != SMB_COMMAND_NEGOTIATE &&
	    messages[0].command != SMB_COMMAND_SESSION_SETUP) {
		connected = smb_engine_tree(client, tree);
		if (client->facts.encrypted || (connected != NULL && (connected->flags & SMB_TREE_ENCRYPTED) != 0U))
			sealed = 1;
	}

	/* The sizes: each message but the last ends on a multiple of 8. */
	length = 0U;
	for (index = 0U; index < count; index++) {
		spans[index] = SMB_HEADER_SIZE + messages[index].head_size + messages[index].tail_size;
		if (index + 1U < count)
			spans[index] = (spans[index] + 7U) & ~(size_t)7U;
		starts[index] = length;
		length += spans[index];
	}

	/* The room in the output, with the length and the transform header in front. */
	at = SMB_LENGTH_SIZE;
	if (sealed)
		at += SMB_TRANSFORM_SIZE;
	error = output_reserve(client, at + length);
	if (error != 0)
		return error;

	/* Writes each message, its header asking for what the client is short of. */
	frame = client->output + client->output_end + SMB_LENGTH_SIZE;
	message = client->output + client->output_end + at;
	memset(message, 0, length);
	first_id = client->next_message;
	for (index = 0U; index < count; index++) {
		/* The first one also asks for what is missing to the wished number. */
		wanted = charges[index];
		if (index == 0U && client->credits + client->flying < SMB_ENGINE_CREDITS)
			wanted += SMB_ENGINE_CREDITS - (client->credits + client->flying);

		/* The header of the message. */
		memset(&header, 0, sizeof(header));
		header.charge = (uint16_t)charges[index];
		header.command = messages[index].command;
		header.credit = (uint16_t)wanted;

		/* The second and later ones continue the first. */
		if (index != 0U)
			header.flags = SMB_HEADER_RELATED;

		/* All but the last say where the next one starts. */
		if (index + 1U < count)
			header.next = (uint32_t)spans[index];

		header.message_id = client->next_message;
		header.tree = tree;
		header.session = client->session;
		smb_header_write(message + starts[index], &header);

		/* The body: the head, then the tail if there is one. */
		memcpy(message + starts[index] + SMB_HEADER_SIZE, messages[index].head, messages[index].head_size);
		if (messages[index].tail_size != 0U)
			memcpy(message + starts[index] + SMB_HEADER_SIZE + messages[index].head_size,
			    messages[index].tail, messages[index].tail_size);

		/* The credits are now on their way with the message. */
		client->credits -= charges[index];
		client->flying += charges[index];
		client->next_message += charges[index];
	}

	/* Encrypts the whole, or signs each message with its padding. */
	if (sealed) {
		error = smb_seal(&client->sending, client->session, frame, length);
		if (error != 0) {
			smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, 0U);
			return ENOTCONN;
		}

		length += SMB_TRANSFORM_SIZE;
	} else if (client->keyed) {
		for (index = 0U; index < count; index++)
			smb_sign(&client->signer, message + starts[index], spans[index]);
	}

	/* The login's messages go into the hash, without the length. */
	if (client->hashing)
		smb_preauth_add(client->preauth, message, length);

	/* The length in front, then the frame is queued. */
	client->output[client->output_end] = 0U;
	client->output[client->output_end + 1U] = (uint8_t)(length >> 16);
	client->output[client->output_end + 2U] = (uint8_t)(length >> 8);
	client->output[client->output_end + 3U] = (uint8_t)length;
	client->output_end += SMB_LENGTH_SIZE + length;

	/* The id the caller holds, never 0. */
	if (group != NULL) {
		client->last_id++;
		if (client->last_id == 0U)
			client->last_id++;

		/* The reply is filled as the answers arrive. */
		memset(group, 0, sizeof(*group));
		group->used = 1;
		group->parts = (uint8_t)count;
		group->tree = tree;
		group->reply.type = type;
		group->reply.id = client->last_id;
		client->group_count++;
		*id = client->last_id;
	}

	/* The messages on their way. */
	for (index = 0U; index < count; index++) {
		pending = &client->pending[places[index]];
		memset(pending, 0, sizeof(*pending));
		pending->used = 1;
		pending->message_id = first_id;
		first_id += charges[index];

		/* The engine's own requests have no group. */
		pending->group = SMB_ENGINE_OWN;
		if (group != NULL)
			pending->group = (uint32_t)(group - client->groups);

		pending->command = messages[index].command;
		pending->charge = (uint16_t)charges[index];
		pending->part = (uint8_t)index;
		pending->sealed = (uint8_t)sealed;
		pending->want = messages[index].want;
		client->pending_count++;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Writes one CANCEL of a message on its way, with its message id and, after
 * an interim answer, its async id.  It takes no credit and no message id.
 */
int
smb_engine_cancel(
	struct smb_client *client,
	const struct smb_pending *pending)
{
	struct smb_header header;
	uint8_t *frame;
	uint8_t *message;
	size_t length;
	size_t at;
	int error;

	/* The length, the transform header of an encrypted request, then the message. */
	length = SMB_HEADER_SIZE + CANCEL_BODY;
	at = SMB_LENGTH_SIZE;
	if (pending->sealed)
		at += SMB_TRANSFORM_SIZE;

	/* Room for it behind what is still unsent. */
	error = output_reserve(client, at + length);
	if (error != 0)
		return error;

	/* Where the frame and the message start. */
	frame = client->output + client->output_end + SMB_LENGTH_SIZE;
	message = client->output + client->output_end + at;
	memset(message, 0, length);

	/* The header names the request; after an interim answer by its async id, else by its tree. */
	memset(&header, 0, sizeof(header));
	header.command = SMB_COMMAND_CANCEL;
	header.message_id = pending->message_id;
	header.session = client->session;
	if (pending->async_id != 0U) {
		header.flags = SMB_HEADER_ASYNC;
		header.async_id = pending->async_id;
	} else {
		header.tree = client->groups[pending->group].tree;
	}

	/* The header, then the body of a CANCEL. */
	smb_header_write(message, &header);
	smb_put16(message + SMB_HEADER_SIZE, (uint16_t)CANCEL_BODY);

	/* Encrypted as the request was, else signed. */
	if (pending->sealed) {
		error = smb_seal(&client->sending, client->session, frame, length);
		if (error != 0) {
			smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, 0U);
			return ENOTCONN;
		}

		length += SMB_TRANSFORM_SIZE;
	} else if (client->keyed) {
		smb_sign(&client->signer, message, length);
	}

	/* The length in front, then it is queued. */
	client->output[client->output_end] = 0U;
	client->output[client->output_end + 1U] = (uint8_t)(length >> 16);
	client->output[client->output_end + 2U] = (uint8_t)(length >> 8);
	client->output[client->output_end + 3U] = (uint8_t)length;
	client->output_end += SMB_LENGTH_SIZE + length;

	/* Succeeded. */
	return 0;
}

/*
 * Ends the connection.  The first reason stays; the keys and the hashes are
 * wiped at once.
 */
void
smb_engine_fail(
	struct smb_client *client,
	int error,
	enum smb_failure_reason reason,
	uint32_t status)
{
	/* Only the first end counts. */
	if (client->state == SMB_STATE_FAILED)
		return;

	/* Keeps why. */
	client->state = SMB_STATE_FAILED;
	client->error = error;
	client->failure.reason = reason;
	client->failure.status = status;

	/* Nothing more is signed, encrypted or answered. */
	secrets_wipe(client);
}

/*
 * The connected tree with that id, or NULL.
 */
struct smb_tree *
smb_engine_tree(
	struct smb_client *client,
	uint32_t id)
{
	struct smb_tree *tree;
	size_t index;

	/* A tree being left takes no more requests. */
	for (index = 0U; index < SMB_ENGINE_TREES; index++) {
		tree = &client->trees[index];
		if (tree->used && !tree->leaving && tree->id == id)
			return tree;
	}

	/* No such tree. */
	return NULL;
}

/* Refuses options no connection can be made with. */
static int
options_check(
	const struct smb_client_options *options)
{
	uint16_t dialects[2];
	size_t index;
	int anonymous;

	/* A connection needs a host to name. */
	if (options == NULL || options->host == NULL || options->host[0] == '\0')
		return EINVAL;

	/* The two ends of the range are dialects. */
	dialects[0] = options->dialect_min;
	dialects[1] = options->dialect_max;
	for (index = 0U; index < 2U; index++) {
		/* Refuses a value that is none of the four. */
		if (dialects[index] != SMB_DIALECT_210 && dialects[index] != SMB_DIALECT_300 &&
		    dialects[index] != SMB_DIALECT_302 && dialects[index] != SMB_DIALECT_311)
			return EINVAL;
	}

	/* The range is in order. */
	if (options->dialect_min > options->dialect_max)
		return EINVAL;

	/* The flags are known ones. */
	if ((options->flags & ~(SMB_CLIENT_ANONYMOUS | SMB_CLIENT_GUEST | SMB_CLIENT_ENCRYPT)) != 0U)
		return EINVAL;

	/* An anonymous session has no key to encrypt with. */
	anonymous = (options->flags & SMB_CLIENT_ANONYMOUS) != 0U;
	if (anonymous && (options->flags & SMB_CLIENT_ENCRYPT) != 0U)
		return EINVAL;

	/* An account has a user and exactly one of a password and its hash. */
	if (!anonymous) {
		if (options->user == NULL)
			return EINVAL;

		/* Both or neither is a mistake. */
		if ((options->password == NULL) == (options->nt_hash == NULL))
			return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Copies length bytes of a host or account, and checks that it is UTF-8. */
static int
text_take(
	char *out,
	const char *text,
	size_t length)
{
	uint8_t units[2U * ACCOUNT_MAX + 2U];
	size_t size;
	int error;

	/* The buffers of the connection hold this many bytes. */
	if (length > ACCOUNT_MAX)
		return ENAMETOOLONG;
	memcpy(out, text, length);
	out[length] = '\0';

	/* The names go on the wire in UTF-16. */
	error = smb_name_text(out, units, sizeof(units), &size);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Copies the host and the account, splitting DOMAIN\user, and hashes the password. */
static int
account_take(
	struct smb_client *client,
	const struct smb_client_options *options)
{
	const char *user;
	const char *domain;
	const char *split;
	size_t domain_length;
	int error;

	/* What the connection was asked to agree. */
	client->dialect_min = options->dialect_min;
	client->dialect_max = options->dialect_max;
	client->flags = options->flags;

	/* The host's name. */
	error = text_take(client->host, options->host, strlen(options->host));
	if (error != 0)
		return error;

	/* An anonymous login names no account. */
	if ((options->flags & SMB_CLIENT_ANONYMOUS) != 0U)
		return 0;

	/* DOMAIN\user gives the domain when none is given; user@realm stays whole. */
	user = options->user;
	domain = options->domain;
	if (domain == NULL)
		domain = "";
	domain_length = strlen(domain);
	split = strchr(user, '\\');
	if (split != NULL && domain_length == 0U) {
		domain = user;
		domain_length = (size_t)(split - user);
		user = split + 1;
	}

	/* The user's name. */
	error = text_take(client->user, user, strlen(user));
	if (error != 0)
		return error;

	/* The domain's name. */
	error = text_take(client->domain, domain, domain_length);
	if (error != 0)
		return error;

	/* A hash given is taken as it is. */
	if (options->nt_hash != NULL) {
		memcpy(client->nt_hash, options->nt_hash, sizeof(client->nt_hash));
		return 0;
	}

	/* Only the hash of the password is kept. */
	error = ntlm_password_hash(options->password, client->nt_hash);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Draws every random byte of the connection at once, so that nothing later fails for want of them. */
static int
random_take(
	struct smb_client *client,
	const struct smb_client_options *options)
{
	int (*random)(void *context, uint8_t *bytes, size_t size);
	void *context;
	int error;

	/* The system's source unless one is given. */
	random = options->random;
	context = options->random_context;
	if (random == NULL) {
		random = cryc_os_random;
		context = NULL;
	}

	/* The client's id is given or random. */
	if (options->client_guid != NULL) {
		memcpy(client->guid, options->client_guid, sizeof(client->guid));
	} else {
		error = random(context, client->guid, sizeof(client->guid));
		if (error != 0)
			return error;
	}

	/* The salt of the negotiation. */
	error = random(context, client->salt, sizeof(client->salt));
	if (error != 0)
		return error;

	/* The client's challenge of NTLM. */
	error = random(context, client->client_challenge, sizeof(client->client_challenge));
	if (error != 0)
		return error;

	/* The session key of the login. */
	error = random(context, client->random_key, sizeof(client->random_key));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a buffer at least target bytes long, keeping its first used bytes.
 * The old one is wiped before it is freed.
 */
static int
buffer_grow(
	uint8_t **buffer,
	size_t *room,
	size_t used,
	size_t target)
{
	uint8_t *grown;

	/* It is large enough already. */
	if (target <= *room)
		return 0;

	/* Allocates the larger one. */
	grown = malloc(target);
	if (grown == NULL)
		return ENOMEM;

	/* Keeps what was in use. */
	if (used != 0U)
		memcpy(grown, *buffer, used);

	/* Wipes and frees the old one. */
	if (*buffer != NULL) {
		cryc_wipe(*buffer, *room);
		free(*buffer);
	}

	/* Succeeded. */
	*buffer = grown;
	*room = target;
	return 0;
}

/* Wipes the password's hash, the randomness of the login, the keys and the signing and encryption state. */
static void
secrets_wipe(
	struct smb_client *client)
{
	/* The secrets of the login. */
	cryc_wipe(client->nt_hash, sizeof(client->nt_hash));
	cryc_wipe(client->client_challenge, sizeof(client->client_challenge));
	cryc_wipe(client->random_key, sizeof(client->random_key));
	cryc_wipe(client->session_key, sizeof(client->session_key));

	/* The keys of the session. */
	smb_signer_clear(&client->signer);
	smb_sealer_clear(&client->sending);
	smb_sealer_clear(&client->receiving);
	client->keyed = 0;
}

/* The credits a message costs: one for each 64 KiB it sends or asks for. */
static uint32_t
message_charge(
	const struct smb_message *message)
{
	uint32_t length;

	/* Only these requests carry data that costs more. */
	if (message->command != SMB_COMMAND_READ && message->command != SMB_COMMAND_WRITE &&
	    message->command != SMB_COMMAND_IOCTL && message->command != SMB_COMMAND_QUERY_DIRECTORY)
		return 1U;

	/* A request of no length costs one. */
	length = message->length;
	if (length == 0U)
		length = 1U;

	/* One for each started unit. */
	return (length - 1U) / SMB_ENGINE_CREDIT_BYTES + 1U;
}

/*
 * Sends an ECHO of the engine's own, whose answer brings credits; without it a
 * compound that needs more than are free would wait for good.
 */
static void
credits_ask(
	struct smb_client *client)
{
	uint8_t body[4];
	struct smb_message message;
	int error;

	/* The ECHO (2.2.28). */
	memset(body, 0, sizeof(body));
	smb_put16(body, 4U);
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_ECHO;
	message.head = body;
	message.head_size = sizeof(body);

	/* Without a credit for it, the check after the last answer ends the connection. */
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_ECHO, 0U, NULL);
	if (error == 0)
		client->hungry = 1;
}

/* Makes room for size more bytes of output, first by moving what waits to the front. */
static int
output_reserve(
	struct smb_client *client,
	size_t size)
{
	size_t waiting;
	size_t target;
	int error;

	/* There is room at the end. */
	if (client->output_end + size <= client->output_room)
		return 0;

	/* What was sent makes room at the front. */
	waiting = client->output_end - client->output_start;
	if (client->output_start != 0U) {
		memmove(client->output, client->output + client->output_start, waiting);
		client->output_start = 0U;
		client->output_end = waiting;
	}

	/* That may have been enough. */
	if (client->output_end + size <= client->output_room)
		return 0;

	/* Grows by doubling. */
	target = 2U * client->output_room;
	if (target < client->output_end + size)
		target = client->output_end + size;
	if (target < OUTPUT_ROOM_LEAST)
		target = OUTPUT_ROOM_LEAST;
	error = buffer_grow(&client->output, &client->output_room, client->output_end, target);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Forgets the frame whose messages were all taken; its room is kept. */
static void
frame_drop(
	struct smb_client *client)
{
	/* The next bytes start another one. */
	client->frame_whole = 0;
	client->length_have = 0U;
	client->frame_have = 0U;
	client->frame_size = 0U;
}

/* Looks whether a whole frame is encrypted, and decrypts it in place. */
static void
frame_open(
	struct smb_client *client)
{
	int error;

	/* A frame that does not start with the transform mark is plain. */
	client->frame_opened = 1;
	client->frame_sealed = 0;
	client->frame_position = 0U;
	if (client->frame[0] != 0xfdU)
		return;

	/* Only a session with keys and a cipher has encrypted frames. */
	if (!client->keyed || !client->sealing) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* Decrypts it; a wrong tag is told apart from a wrong form. */
	error = smb_unseal(&client->receiving, client->session, client->frame, client->frame_size);
	if (error == EBADMSG) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
		return;
	} else if (error != 0) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* The messages start after the transform header. */
	client->frame_sealed = 1;
	client->frame_position = SMB_TRANSFORM_SIZE;
}

/*
 * Takes the next message of the frame: checks it against the request it
 * answers, its signature and its credits, and hands it on (MS-SMB2 3.2.5.1).
 */
static void
message_take(
	struct smb_client *client)
{
	struct smb_header header;
	struct smb_pending answered;
	struct smb_pending *pending;
	struct smb_group *group;
	uint8_t *message;
	size_t left;
	size_t size;
	int error;

	/* Reads the header, which is of an answer. */
	message = client->frame + client->frame_position;
	left = client->frame_size - client->frame_position;
	error = smb_header_read(message, left, &header);
	if (error != 0 || (header.flags & SMB_HEADER_RESPONSE) == 0U) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* Where the message ends: at the next one, or at the end of the frame. */
	size = left;
	if (header.next != 0U) {
		/* The next one is aligned, lies after this header and has room for its own. */
		if (header.next % 8U != 0U || header.next < SMB_HEADER_SIZE || header.next > left ||
		    left - header.next < SMB_HEADER_SIZE) {
			smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
			return;
		}

		size = header.next;
	}

	/* The next call takes the one after it. */
	client->frame_position += size;

	/* A message in an encrypted frame is of this session. */
	if (client->frame_sealed && header.session != client->session) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* What a server sends unasked is read past: no oplock or notification is asked for. */
	if (header.message_id == SMB_MESSAGE_UNASKED)
		return;

	/* The request it answers, of the same command. */
	pending = pending_find(client, header.message_id);
	if (pending == NULL || pending->command != header.command) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* The parts of a compound are answered in their order. */
	if (pending->group != SMB_ENGINE_OWN && pending->part != client->groups[pending->group].done) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
		return;
	}

	/* The answer to an encrypted request is encrypted. */
	if ((pending->sealed || client->facts.encrypted) && !client->frame_sealed) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
		return;
	}

	/* An interim answer gives credits and the id to cancel with, and the request goes on. */
	if (header.status == SMB_STATUS_PENDING) {
		/* It says that the request is asynchronous. */
		if ((header.flags & SMB_HEADER_ASYNC) == 0U) {
			smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
			return;
		}

		/* Takes the credits and the first id to cancel with. */
		credits_add(client, header.credit);
		if (pending->async_id == 0U)
			pending->async_id = header.async_id;
		return;
	}

	/* Every answer of a session with keys that was not encrypted is signed. */
	if (client->keyed && !client->frame_sealed) {
		error = smb_sign_check(&client->signer, message, size);
		if (error != 0) {
			smb_engine_fail(client, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
			return;
		}
	}

	/* The credits, then the place of the request is free. */
	credits_add(client, header.credit);
	answered = *pending;
	client->flying -= answered.charge;
	pending->used = 0;
	client->pending_count--;

	/* The server ended the session. */
	if ((client->state == SMB_STATE_READY || client->state == SMB_STATE_LEAVING) &&
	    (header.status == SMB_STATUS_NETWORK_SESSION_EXPIRED || header.status == SMB_STATUS_USER_SESSION_DELETED)) {
		smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, header.status);
		return;
	}

	/* The engine's own answers, and the ones a caller waits for. */
	if (answered.group == SMB_ENGINE_OWN) {
		smb_session_own(client, &answered, &header, message, size);
	} else {
		/* Takes this part into the reply. */
		group = &client->groups[answered.group];
		reply_fill(client, group, &answered, &header, message, size);
		if (client->state == SMB_STATE_FAILED)
			return;

		/* The last part gives the reply and frees the group. */
		group->done++;
		if (group->done == group->parts)
			group_end(client, group);
	}

	/* With no credit and nothing on its way, no request could ever go again. */
	if (client->state != SMB_STATE_FAILED && client->state != SMB_STATE_LEAVING &&
	    client->credits == 0U && client->pending_count == 0U)
		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
}

/*
 * Takes one part of a request into its reply.  The status of the whole is
 * that of the first part that failed; an answer framed well whose fields are
 * not fails this request only.
 */
static void
reply_fill(
	struct smb_client *client,
	struct smb_group *group,
	const struct smb_pending *answered,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	enum smb_reply_type type;
	uint32_t status;
	int error;

	/* The requests of the session are judged by its rules. */
	type = group->reply.type;
	if (type == SMB_REPLY_TREE || type == SMB_REPLY_TREE_END || type == SMB_REPLY_ECHO || type == SMB_REPLY_LOGOFF) {
		if (group->done == 0U || group->reply.status == 0U)
			group->reply.status = header->status;

		error = smb_session_answer(client, group, header, message, size);
		if (client->state != SMB_STATE_FAILED && error != 0)
			group->reply.error = error;

		/* The part is taken. */
		return;
	}

	/* Those on paths and on files say which statuses are successes. */
	status = header->status;
	if (type == SMB_REPLY_LOOK || type == SMB_REPLY_SET || type == SMB_REPLY_REMOVE ||
	    type == SMB_REPLY_RENAME || type == SMB_REPLY_SPACE || type == SMB_REPLY_LIST)
		error = smb_path_answer(client, group, answered, message, size, &status);
	else
		error = smb_file_answer(client, group, answered, message, size, &status);

	/* The first failure is the one the request ends with. */
	if (group->reply.status == 0U)
		group->reply.status = status;

	/* An answer framed well whose fields are not fails this request only. */
	if (error != 0 && group->reply.error == 0)
		group->reply.error = error;
}

/* Gives the reply of a request whose parts are all answered, and frees its group. */
static void
group_end(
	struct smb_client *client,
	struct smb_group *group)
{
	int given;

	/* A handle left open goes to the caller with a CREATE or a listing; else the engine closes it. */
	if (group->opened) {
		given = 0;
		if (!group->abandoned && (group->reply.type == SMB_REPLY_CREATE || group->reply.type == SMB_REPLY_LIST))
			given = 1;

		/* Told or closed. */
		if (given) {
			group->reply.has_handle = 1;
			group->reply.handle = group->handle;
		} else {
			smb_file_drop(client, &group->handle);
		}
	}

	/* A request given up is told to nobody. */
	if (!group->abandoned) {
		/* The first tree of a negotiation not yet checked waits for the check. */
		if (group->reply.type == SMB_REPLY_TREE && client->validate == SMB_VALIDATE_NEEDED &&
		    group->reply.status == 0U && group->reply.error == 0) {
			client->held = group->reply;
			client->validate = SMB_VALIDATE_WANTED;
		} else {
			client->report = group->reply;
			client->reported = 1;
		}
	}

	/* The place is free for the next request. */
	group->used = 0;
	client->group_count--;
}

/* The request of that id that is not yet answered, or NULL. */
static struct smb_group *
group_find(
	struct smb_client *client,
	uint32_t id)
{
	size_t index;

	/* Looks at every place that is taken. */
	for (index = 0U; index < SMB_CLIENT_REQUESTS; index++) {
		if (client->groups[index].used && client->groups[index].reply.id == id)
			return &client->groups[index];
	}

	/* No request has that id. */
	return NULL;
}

/*
 * Sends the CANCEL of a request, once: to the message the server said it is
 * pending, else to the first one not yet answered.
 */
static void
group_cancel(
	struct smb_client *client,
	struct smb_group *group)
{
	const struct smb_pending *pending;
	const struct smb_pending *later;
	const struct smb_pending *current;
	uint32_t place;
	size_t index;
	int error;

	/* A request is cancelled once. */
	if (group->cancelled)
		return;

	/* Looks for the message among those of this group. */
	place = (uint32_t)(group - client->groups);
	later = NULL;
	current = NULL;
	for (index = 0U; index < SMB_CLIENT_REQUESTS; index++) {
		pending = &client->pending[index];
		if (!pending->used || pending->group != place)
			continue;

		/* One the server answered with an interim answer. */
		if (pending->async_id != 0U)
			later = pending;

		/* The first one not yet answered. */
		if (pending->part == group->done)
			current = pending;
	}

	/* The pending one goes first. */
	if (later != NULL)
		current = later;

	/* Nothing of it is on its way. */
	if (current == NULL)
		return;

	/* Without room for it the request is simply left to end by itself. */
	error = smb_engine_cancel(client, current);
	if (error == 0)
		group->cancelled = 1;
}

/* The message on its way with that id, or NULL. */
static struct smb_pending *
pending_find(
	struct smb_client *client,
	uint64_t message_id)
{
	size_t index;

	/* Looks at every place that is taken. */
	for (index = 0U; index < SMB_CLIENT_REQUESTS; index++) {
		if (client->pending[index].used && client->pending[index].message_id == message_id)
			return &client->pending[index];
	}

	/* No request has that id. */
	return NULL;
}

/* Adds the credits an answer gives, without counting more than the client keeps. */
static void
credits_add(
	struct smb_client *client,
	uint16_t granted)
{
	uint32_t room;

	/* How many more are counted. */
	room = 0U;
	if (client->credits + client->flying < SMB_ENGINE_CREDITS_MAX)
		room = SMB_ENGINE_CREDITS_MAX - (client->credits + client->flying);

	/* The rest is not used. */
	if (granted > room)
		granted = (uint16_t)room;
	client->credits += granted;
}
