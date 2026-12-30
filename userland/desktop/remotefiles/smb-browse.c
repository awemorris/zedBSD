/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of an SMB server's shares, for the browse function of the SMB
 * backend.  The server given is the struct rf_smb_server of a signed-in
 * connection (smb-connect.h).
 *
 * The list is asked on the pipe "srvsvc" of the share "IPC$": bind the
 * interface, call NetrShareEnum and collect the answer (smb-rpc.h makes and
 * reads the bytes).  The pipe and "IPC$" are let go of before the first share
 * is told, also after a failure.  Only disk shares that are not hidden are
 * told, with the comment as the note.
 */

#include "userland/desktop/remotefiles/smb-connect.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "userland/base/libsmbclient/smb-rpc.h"

/* The share that holds the pipes, and the pipe of the server service. */
#define BROWSE_SHARE		"IPC$"
#define BROWSE_PIPE		"srvsvc"

/* Room for a request on the pipe: the bind, or NetrShareEnum with the longest host name. */
#define BROWSE_REQUEST_ROOM	1024U

/* The most one transaction or one read of the pipe asks for. */
#define BROWSE_IO		65536U

/* The type of a share with files (smb-rpc.h). */
#define BROWSE_TYPE_DISK	0U

/* What a request of the listing asks. */
enum browse_kind {
	BROWSE_TREE,
	BROWSE_OPEN,
	BROWSE_TRANSACT,
	BROWSE_READ,
	BROWSE_TREE_END
};

/* What one request sends; only the members its kind uses are set. */
struct browse_request {
	enum browse_kind kind;
	uint32_t tree;
	const struct smb_handle *handle;
	const uint8_t *bytes;
	size_t size;
};

/* What an answer told: the reply without its data, and what the data added to the pipe's answer. */
struct browse_result {
	struct smb_client_reply reply;
	int added;
};

/* One request under way; answer takes the bytes of a transaction or a read and is NULL for the others. */
struct browse_ask {
	struct rf_smb_ask ask;
	struct browse_result result;
	struct smb_rpc_answer *answer;
};

static int browse_list(struct rf_smb_server *server, struct rf_call *call, struct smb_rpc_answer *answer);
static int browse_pipe(struct rf_smb_server *server, struct rf_call *call, uint32_t tree, struct smb_rpc_answer *answer);
static int browse_enum(struct rf_smb_server *server, struct rf_call *call, const struct smb_handle *handle, struct smb_rpc_answer *answer);
static int browse_call(struct rf_smb *smb, struct rf_call *call, const struct smb_handle *handle, const uint8_t *bytes, size_t size, struct smb_rpc_answer *answer);
static int browse_request(struct rf_smb *smb, struct rf_call *call, const struct browse_request *request, struct smb_rpc_answer *answer, struct browse_result *result);
static int browse_queue(struct smb_client *client, const struct browse_request *request, uint32_t *id);
static int browse_reply(struct rf_smb_ask *base, const struct smb_client_reply *reply);
static int browse_status(struct rf_call *call, const struct smb_client_reply *reply);
static void browse_detail(struct rf_call *call, int error);

/*
 * Tells each disk share of the server that is not hidden, with its comment.
 */
int
rf_smb_browse(
	void *server,
	struct rf_call *call,
	int (*each)(void *context, const char *name, const char *note),
	void *context)
{
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	size_t index;
	int error;

	/* A call that already ended asks nothing. */
	error = rf_call_ended(call);
	if (error != 0)
		return error;

	/* Collects the whole list first; the server keeps nothing open while it is told. */
	answer = NULL;
	error = smb_rpc_answer_open(&answer);
	if (error != 0)
		return error;
	error = browse_list(server, call, answer);
	if (error != 0) {
		smb_rpc_answer_close(answer);
		return error;
	}

	/* Tells the shares one after another, in the server's order. */
	for (index = 0;; index++) {
		error = smb_rpc_share(answer, index, &share);
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0) {
			browse_detail(call, error);
			break;
		}

		/* Printers, pipes and hidden shares are not places for files. */
		if (share.type != BROWSE_TYPE_DISK || share.hidden != 0)
			continue;

		/* A call given up while the shares are told stops here. */
		error = rf_call_ended(call);
		if (error != 0)
			break;
		error = each(context, share.name, share.comment);
		if (error != 0)
			break;
		rf_call_progress(call);
	}
	smb_rpc_answer_close(answer);
	if (error != 0)
		return error;

	/* Succeeded: every share was told. */
	return 0;
}

/* Connects IPC$, collects the list on its pipe and lets the share go. */
static int
browse_list(
	struct rf_smb_server *server,
	struct rf_call *call,
	struct smb_rpc_answer *answer)
{
	struct browse_request request;
	struct browse_result result;
	uint32_t tree;
	int error;

	/* Connects the share of the pipes. */
	memset(&request, 0, sizeof(request));
	request.kind = BROWSE_TREE;
	error = browse_request(server->smb, call, &request, NULL, &result);
	if (error != 0)
		return error;
	error = browse_status(call, &result.reply);
	if (error != 0)
		return error;
	tree = result.reply.tree;

	/* The list itself; its errno is the listing's. */
	error = browse_pipe(server, call, tree, answer);

	/* Lets the share go; what the end answers changes nothing. */
	memset(&request, 0, sizeof(request));
	request.kind = BROWSE_TREE_END;
	request.tree = tree;
	(void)browse_request(server->smb, call, &request, NULL, &result);

	/* Succeeded or not: whether the answer holds the list. */
	return error;
}

/* Opens the server service's pipe, asks for the list on it and closes it. */
static int
browse_pipe(
	struct rf_smb_server *server,
	struct rf_call *call,
	uint32_t tree,
	struct smb_rpc_answer *answer)
{
	struct browse_request request;
	struct browse_result result;
	int error;

	/* Opens the pipe. */
	memset(&request, 0, sizeof(request));
	request.kind = BROWSE_OPEN;
	request.tree = tree;
	error = browse_request(server->smb, call, &request, NULL, &result);
	if (error != 0)
		return error;

	/* Uses it; a refused open may still have given a handle. */
	error = browse_status(call, &result.reply);
	if (error == 0)
		error = browse_enum(server, call, &result.reply.handle, answer);

	/* The handle is closed without waiting, before the share is left. */
	if (result.reply.has_handle != 0) {
		rf_smb_lock(server->smb);

		rf_smb_drop(server->smb, &result.reply.handle);

		rf_smb_unlock(server->smb);
	}

	/* Succeeded or not: whether the answer holds the list. */
	return error;
}

/* Binds the interface on the open pipe and collects the answer of NetrShareEnum. */
static int
browse_enum(
	struct rf_smb_server *server,
	struct rf_call *call,
	const struct smb_handle *handle,
	struct smb_rpc_answer *answer)
{
	uint8_t bytes[BROWSE_REQUEST_ROOM];
	size_t size;
	int error;

	/* Binds the interface of the server service. */
	error = smb_rpc_bind(bytes, sizeof(bytes), &size);
	if (error != 0)
		return error;
	error = browse_call(server->smb, call, handle, bytes, size, answer);
	if (error != 0)
		return error;
	error = smb_rpc_bind_check(answer);
	if (error != 0) {
		browse_detail(call, error);
		return error;
	}

	/* Asks for every share of the server. */
	error = smb_rpc_share_enum(server->host, bytes, sizeof(bytes), &size);
	if (error != 0)
		return error;
	error = browse_call(server->smb, call, handle, bytes, size, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer is whole. */
	return 0;
}

/* Sends one request on the pipe and reads until the answer is whole. */
static int
browse_call(
	struct rf_smb *smb,
	struct rf_call *call,
	const struct smb_handle *handle,
	const uint8_t *bytes,
	size_t size,
	struct smb_rpc_answer *answer)
{
	struct browse_request request;
	struct browse_result result;
	int error;

	/* The request and the head of its answer go in one transaction. */
	smb_rpc_answer_clear(answer);
	memset(&request, 0, sizeof(request));
	request.kind = BROWSE_TRANSACT;
	request.handle = handle;
	request.bytes = bytes;
	request.size = size;
	error = browse_request(smb, call, &request, answer, &result);
	if (error != 0)
		return error;
	error = browse_status(call, &result.reply);
	if (error != 0)
		return error;

	/* Reads the rest of the pipe while the answer is not whole. */
	request.kind = BROWSE_READ;
	while (result.added == EAGAIN) {
		error = rf_call_ended(call);
		if (error != 0)
			return error;
		error = browse_request(smb, call, &request, answer, &result);
		if (error != 0)
			return error;
		error = browse_status(call, &result.reply);
		if (error != 0)
			return error;

		/* A read that brings nothing would be asked for ever. */
		if (result.reply.size == 0) {
			browse_detail(call, EPROTO);
			return EPROTO;
		}
		rf_call_progress(call);
	}
	if (result.added != 0) {
		browse_detail(call, result.added);
		return result.added;
	}

	/* Succeeded: the answer is whole. */
	return 0;
}

/* Sends one request and waits for its answer. */
static int
browse_request(
	struct rf_smb *smb,
	struct rf_call *call,
	const struct browse_request *request,
	struct smb_rpc_answer *answer,
	struct browse_result *result)
{
	struct rf_smb_ask *base;
	struct browse_ask *ask;
	struct smb_client *client;
	int error;

	/* The request is queued with the lock held. */
	rf_smb_lock(smb);

	error = rf_smb_ask_new(smb, sizeof(*ask), browse_reply, &base);
	if (error != 0) {
		rf_smb_unlock(smb);
		return error;
	}
	ask = (struct browse_ask *)base;
	ask->answer = answer;

	/* A tree and its end cannot be given up; their answers are still taken. */
	if (request->kind == BROWSE_TREE || request->kind == BROWSE_TREE_END)
		base->tree = 1;

	/* Queues it, waiting while the client has no room. */
	client = rf_smb_client(smb);
	for (;;) {
		error = browse_queue(client, request, &base->id);
		if (error != EAGAIN)
			break;
		error = rf_smb_again(smb, call);
		if (error != 0)
			break;
	}

	/* The answer is copied out while the lock is still held. */
	if (error == 0) {
		rf_smb_ask_queued(base);
		error = rf_smb_ask_wait(base, call);
		if (error == 0)
			*result = ask->result;
	}
	rf_smb_ask_leave(base);

	rf_smb_unlock(smb);

	/* The connection that went away has no words of its own here. */
	if (error == ENOTCONN && call->detail[0] == '\0')
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "connection lost");

	/* Succeeded or not: whether the server answered. */
	return error;
}

/* Queues one request of the listing on the client. */
static int
browse_queue(
	struct smb_client *client,
	const struct browse_request *request,
	uint32_t *id)
{
	size_t wanted;
	int error;

	/* Each kind is one call of the client. */
	switch (request->kind) {
	case BROWSE_TREE:
		error = smb_client_tree(client, BROWSE_SHARE, id);
		break;
	case BROWSE_OPEN:
		error = smb_client_create(client, request->tree, BROWSE_PIPE, SMB_OPEN_READ | SMB_OPEN_WRITE, 0, id);
		break;
	case BROWSE_TRANSACT:
		error = smb_client_transact(client, request->handle, request->bytes, request->size, BROWSE_IO, id);
		break;
	case BROWSE_READ:
		wanted = BROWSE_IO;
		error = smb_client_read(client, request->handle, 0, &wanted, id);
		break;
	case BROWSE_TREE_END:
		error = smb_client_tree_end(client, request->tree, id);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Succeeded or not: whether it was queued. */
	return error;
}

/* Takes an answer on the link's thread; the data of the pipe goes into the RPC answer. */
static int
browse_reply(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	struct browse_ask *ask;
	uint32_t id;

	/* The data of the reply does not outlive this function. */
	ask = (struct browse_ask *)base;
	ask->result.reply = *reply;
	ask->result.reply.data = NULL;
	if (ask->answer != NULL && reply->status == 0 && reply->error == 0)
		ask->result.added = smb_rpc_answer_add(ask->answer, reply->data, reply->size);

	/* A share connected after its caller gave up is let go again. */
	if (base->left != 0 && reply->type == SMB_REPLY_TREE && reply->status == 0 && reply->error == 0)
		(void)smb_client_tree_end(rf_smb_client(base->smb), reply->tree, &id);

	/* Succeeded: the caller reads the status. */
	return 0;
}

/* Gives the errno of an answer's status and writes its name into the detail. */
static int
browse_status(
	struct rf_call *call,
	const struct smb_client_reply *reply)
{
	const char *name;
	int error;

	/* An answer that could not be read fails the listing only. */
	if (reply->status == 0)
		return reply->error;

	/* The server's own status, by its name or its number. */
	name = smb_status_name(reply->status);
	if (name != NULL) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", name);
	} else {
		(void)snprintf(call->detail, sizeof(call->detail), "%08x", (unsigned)reply->status);
	}
	error = smb_status_errno(reply->status);
	if (error == 0)
		error = EIO;

	/* Reports why the server refused. */
	return error;
}

/* Writes why the pipe's answer could not be used. */
static void
browse_detail(
	struct rf_call *call,
	int error)
{
	const char *words;

	/* One phrase for each way the RPC codec fails. */
	switch (error) {
	case EPROTO:
		words = "shares: the server's answer is wrong";
		break;
	case EOPNOTSUPP:
		words = "shares: the server does not list its shares";
		break;
	case EACCES:
		words = "shares: the server refused to list its shares";
		break;
	case ENOMEM:
		words = "out of memory";
		break;
	default:
		words = "shares: the server could not list its shares";
		break;
	}
	(void)snprintf(call->detail, sizeof(call->detail), "%s", words);
}
