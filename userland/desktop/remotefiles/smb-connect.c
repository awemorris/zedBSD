/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection and sign-in of the SMB backend (smb-connect.h), on the
 * thread that opens: the socket, a password, the sign-in (the password is
 * asked again after a refusal, three times in all), then the share and the
 * folder.
 *
 * A question to the user is asked without any lock and its time is added to
 * the call's deadline.  A server drops a connection that has not signed in,
 * so after a slow answer the socket is opened again.  The answer is wiped
 * after use and no password is ever written to a message.
 *
 * A sign-in names the session of the last connection this process closed, so
 * the server ends that session first and drops the writes still on their way
 * from a connection that was cut.
 */

#include "userland/desktop/remotefiles/smb-connect.h"

#include <errno.h>
#include <pthread.h>
#include <pwd.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Divides every time of the connection; a test build shortens them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* The port of SMB. */
#define CONNECT_PORT		445U

/* How long an answer may take before the connection is made again. */
#define CONNECT_SLOW_MS		(5000LL / RF_TIME_DIV)

/* How many times a password is asked. */
#define CONNECT_TRIES		3

/* The most getentropy gives at once. */
#define CONNECT_ENTROPY_MAX	256U

/* The reparse tags of a symbolic link and of a junction. */
#define CONNECT_TAG_SYMLINK	0xa000000cU
#define CONNECT_TAG_JUNCTION	0xa0000003U

/* The status of an open of a folder without asking for one. */
#define CONNECT_STATUS_FOLDER	0xc00000baU

/* What a request of the connection asks. */
enum connect_kind {
	CONNECT_TREE,
	CONNECT_LOOK,
	CONNECT_OPEN,
	CONNECT_OPEN_FOLDER
};

/* One request of the connection; the answer is copied, without its data. */
struct connect_ask {
	struct rf_smb_ask ask;
	struct smb_client_reply reply;
};

/* The id of this process's SMB client, the same for every connection; made once. */
static uint8_t connect_guid[16];
static int connect_guid_made;
static pthread_once_t connect_guid_once = PTHREAD_ONCE_INIT;

/*
 * The session of the last connection closed, 0 when there is none to end.  A
 * living connection is never here, so a new sign-in does not end it.
 */
static atomic_ullong connect_previous;

static int connect_sign_in(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_smb_server *server);
static int connect_try(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_smb_server *server, const char *user, unsigned flags, int again);
static void connect_keep_previous(unsigned long long previous);
static int connect_ask_password(const struct rf_asker *asker, struct rf_call *call, const char *host, const char *user, int again, struct rf_answer *answer);
static int connect_share(struct rf_smb_server *server, struct rf_call *call, const char *share);
static int connect_follow(struct rf_smb_server *server, struct rf_call *call, const char *path, struct smb_info *info);
static int connect_request(struct rf_smb *smb, struct rf_call *call, enum connect_kind kind, uint32_t tree, const char *path, struct smb_client_reply *reply);
static int connect_reply(struct rf_smb_ask *base, const struct smb_client_reply *reply);
static int connect_status(struct rf_call *call, const struct smb_client_reply *reply);
static int connect_trim(const char *text, char *out, size_t size);
static void connect_guid_make(void);
static int connect_random(void *context, uint8_t *bytes, size_t size);
static int64_t connect_now_ms(void);

/*
 * Connects to an SMB server, signs in and finds its top.
 */
int
rf_smb_connect(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	struct rf_smb_server **server)
{
	struct rf_smb_server *made;
	char share[256];
	size_t length;
	int error;

	/* Nothing is connected yet. */
	*server = NULL;

	/* A call that already ended goes no further. */
	error = rf_call_ended(call);
	if (error != 0)
		return error;

	/* What the server and its top are. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = connect_trim(target->place, share, sizeof(share));
	if (error == 0)
		error = connect_trim(target->folder, made->folder, sizeof(made->folder));
	length = strlen(target->host);
	if (error == 0 && length >= sizeof(made->host))
		error = ENAMETOOLONG;
	if (error != 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "the server's address is too long");
		free(made);
		return error;
	}
	(void)snprintf(made->host, sizeof(made->host), "%s", target->host);

	/* Signs in, then finds the share; without a share there is no top yet. */
	error = connect_sign_in(target, asker, call, made);
	if (error == 0 && share[0] != '\0')
		error = connect_share(made, call, share);
	if (error != 0) {
		rf_smb_disconnect(made);
		return error;
	}

	/* Succeeded: the caller owns the server. */
	*server = made;
	return 0;
}

/*
 * Ends a connection that has no request under way.
 */
void
rf_smb_disconnect(
	struct rf_smb_server *server)
{
	struct smb_client_facts facts;

	/* A server that was never made has nothing to end. */
	if (server == NULL)
		return;

	/* A connection that signed in has a session the server may still keep. */
	if (server->smb != NULL) {
		rf_smb_lock(server->smb);

		smb_client_facts(rf_smb_client(server->smb), &facts);

		rf_smb_unlock(server->smb);

		/* The next sign-in names it, so the server ends it. */
		if (facts.session != 0U)
			atomic_store(&connect_previous, (unsigned long long)facts.session);
	}

	/* The connection, then the server. */
	rf_smb_close(server->smb);
	free(server);
}

/*
 * Gives the facts of a path, following a link the server lets be opened.
 */
int
rf_smb_look_path(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *path,
	struct smb_info *info)
{
	struct smb_client_reply reply;
	int error;

	/* Looks at the name itself. */
	error = connect_request(server->smb, call, CONNECT_LOOK, server->tree, path, &reply);
	if (error != 0)
		return error;
	error = connect_status(call, &reply);
	if (error != 0)
		return error;
	*info = reply.info;

	/* A link or a junction is told as what it leads to when it can be opened. */
	if (info->kind == SMB_KIND_OTHER && (info->have & SMB_INFO_TAG) != 0 &&
	    (info->reparse_tag == CONNECT_TAG_SYMLINK || info->reparse_tag == CONNECT_TAG_JUNCTION)) {
		error = connect_follow(server, call, path, info);
		if (error != 0)
			return error;
	}

	/* Succeeded: the facts of the name or of what it leads to. */
	return 0;
}

/* Signs in, asking the password again after a refusal. */
static int
connect_sign_in(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	struct rf_smb_server *server)
{
	struct passwd *account;
	const char *user;
	unsigned flags;
	int tries;
	int refused;
	int differs;
	int again;
	int error;

	/* A guest without a name is not asked for anything. */
	user = target->user;
	flags = 0;
	if (target->guest != 0) {
		flags = SMB_CLIENT_GUEST;
		if (user[0] == '\0')
			flags |= SMB_CLIENT_ANONYMOUS;
	}

	/* Otherwise a name left out is the local account's. */
	if (user[0] == '\0' && (flags & SMB_CLIENT_ANONYMOUS) == 0) {
		account = getpwuid(getuid());
		if (account == NULL) {
			(void)snprintf(call->detail, sizeof(call->detail), "%s", "no user name");
			return EINVAL;
		}
		user = account->pw_name;
	}

	/* One connection per try; only a refused password is tried again. */
	for (tries = 0; tries < CONNECT_TRIES; tries++) {
		call->detail[0] = '\0';
		again = 0;
		if (tries != 0)
			again = 1;
		error = connect_try(target, asker, call, server, user, flags, again);

		/* The refusal of a password is told by the words of the detail. */
		refused = 0;
		if (error == EPERM && (flags & SMB_CLIENT_ANONYMOUS) == 0) {
			differs = strncmp(call->detail, "password: ", strlen("password: "));
			if (differs == 0)
				refused = 1;
		}

		if (refused == 0)
			break;
	}

	/* Reports why nobody signed in. */
	if (error != 0)
		return error;

	/* Succeeded: signed in. */
	return 0;
}

/* Connects, asks the password and signs in once. */
static int
connect_try(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	struct rf_smb_server *server,
	const char *user,
	unsigned flags,
	int again)
{
	struct smb_client_options options;
	struct rf_answer answer;
	struct rf_smb *smb;
	struct timespec now;
	unsigned long long previous;
	unsigned port;
	int64_t before_ms;
	int64_t taken_ms;
	int descriptor;
	int anonymous;
	int status;
	int error;

	/* Connects, each address within the usual time. */
	port = target->port;
	if (port == 0)
		port = CONNECT_PORT;
	descriptor = -1;
	error = rf_link_dial(server->host, port, 0, call, &descriptor);
	if (error != 0)
		return error;

	/* The password, and a new socket after a slow answer. */
	memset(&answer, 0, sizeof(answer));
	anonymous = 0;
	if ((flags & SMB_CLIENT_ANONYMOUS) != 0)
		anonymous = 1;
	if (anonymous == 0) {
		before_ms = connect_now_ms();
		error = connect_ask_password(asker, call, server->host, user, again, &answer);
		taken_ms = connect_now_ms() - before_ms;
		if (error == 0 && taken_ms > CONNECT_SLOW_MS) {
			(void)close(descriptor);
			descriptor = -1;
			error = rf_link_dial(server->host, port, 0, call, &descriptor);
		}
		if (error != 0) {
			if (descriptor >= 0)
				(void)close(descriptor);
			explicit_bzero(&answer, sizeof(answer));
			return error;
		}
		answer.secret[sizeof(answer.secret) - 1U] = '\0';
		answer.user[sizeof(answer.user) - 1U] = '\0';
	}

	/* What the connection is opened with; the newest version both sides speak. */
	(void)pthread_once(&connect_guid_once, connect_guid_make);
	memset(&options, 0, sizeof(options));
	options.host = server->host;
	options.user = user;
	if (answer.user[0] != '\0')
		options.user = answer.user;
	options.domain = target->domain;
	options.password = answer.secret;
	options.dialect_min = SMB_DIALECT_210;
	options.dialect_max = SMB_DIALECT_311;
	options.flags = flags;
	options.random = connect_random;
	if (connect_guid_made != 0)
		options.client_guid = connect_guid;
	status = clock_gettime(CLOCK_REALTIME, &now);
	if (status == 0)
		options.wall_time = now;
	if (anonymous != 0)
		options.password = NULL;

	/* The session of the last connection closed ends with this sign-in. */
	previous = atomic_exchange(&connect_previous, 0ULL);
	options.previous_session = previous;

	/* The client hashes the password at once; it is wiped right after. */
	smb = NULL;
	error = rf_smb_open(descriptor, &options, &smb);
	explicit_bzero(&answer, sizeof(answer));
	if (error != 0) {
		connect_keep_previous(previous);
		return error;
	}

	/* Waits for the server to accept the account. */
	error = rf_smb_ready(smb, call);
	if (error != 0) {
		rf_smb_close(smb);
		connect_keep_previous(previous);
		return error;
	}

	/* Succeeded: the server is signed in. */
	server->smb = smb;
	return 0;
}

/* Keeps a session no sign-in ended for the next one, unless a later one was closed meanwhile. */
static void
connect_keep_previous(
	unsigned long long previous)
{
	unsigned long long none;

	/* Only an empty place takes it back. */
	none = 0ULL;
	(void)atomic_compare_exchange_strong(&connect_previous, &none, previous);
}

/* Asks the password; 0 with the answer, EAGAIN, ECANCELED or why the call ended. */
static int
connect_ask_password(
	const struct rf_asker *asker,
	struct rf_call *call,
	const char *host,
	const char *user,
	int again,
	struct rf_answer *answer)
{
	struct rf_question question;
	char subject[512];
	int64_t before_ms;
	int64_t spent_ms;
	int result;
	int ended;

	/* Nobody to ask. */
	if (asker == NULL || asker->ask == NULL)
		return EAGAIN;

	/* Who and where. */
	(void)snprintf(subject, sizeof(subject), "%s@%s", user, host);
	memset(&question, 0, sizeof(question));
	question.kind = RF_ASK_PASSWORD;
	question.subject = subject;
	question.detail = "";
	question.again = again;
	question.echo = 0;

	/* The user may take long, and that time is not the connection's. */
	before_ms = connect_now_ms();
	result = asker->ask(asker->context, &question, answer);
	spent_ms = connect_now_ms() - before_ms;
	if (spent_ms > 0 && call->deadline_ms <= INT64_MAX - spent_ms)
		call->deadline_ms += spent_ms;

	/* The call may have been given up meanwhile. */
	ended = rf_call_ended(call);
	if (ended != 0)
		return ended;
	if (result == EAGAIN)
		return EAGAIN;
	if (result != 0)
		return ECANCELED;

	/* Succeeded: the answer is the caller's to wipe. */
	return 0;
}

/* Connects the share and checks that it is a disk and that the folder in it is one. */
static int
connect_share(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *share)
{
	struct smb_client_reply reply;
	struct smb_info info;
	int error;

	/* Connects the share. */
	error = connect_request(server->smb, call, CONNECT_TREE, 0, share, &reply);
	if (error != 0)
		return error;
	error = connect_status(call, &reply);
	if (error != 0)
		return error;

	/* A printer or a pipe has no files. */
	if ((reply.tree_flags & SMB_TREE_DISK) == 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "share: not a disk share");
		return ENOTDIR;
	}
	server->tree = reply.tree;
	server->has_tree = 1;
	server->access = reply.maximal_access;

	/* The folder that becomes the top. */
	if (server->folder[0] == '\0')
		return 0;
	error = rf_smb_look_path(server, call, server->folder, &info);
	if (error != 0)
		return error;
	if (info.kind != SMB_KIND_FOLDER) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "folder: not a folder");
		return ENOTDIR;
	}

	/* Succeeded: the top is found. */
	return 0;
}

/*
 * Opens what a link leads to and takes its facts; a target the server will not
 * open leaves them as they were.  Returns 0, or why the connection or the call
 * ended.
 */
static int
connect_follow(
	struct rf_smb_server *server,
	struct rf_call *call,
	const char *path,
	struct smb_info *info)
{
	struct smb_client_reply reply;
	char kept[sizeof(call->detail)];
	int failed;

	/* The words of the look stay when the target cannot be opened. */
	(void)snprintf(kept, sizeof(kept), "%s", call->detail);

	/* A folder is told apart from a file by the server's refusal. */
	failed = connect_request(server->smb, call, CONNECT_OPEN, server->tree, path, &reply);
	if (failed == 0 && reply.status == CONNECT_STATUS_FOLDER)
		failed = connect_request(server->smb, call, CONNECT_OPEN_FOLDER, server->tree, path, &reply);
	if (failed == ENOTCONN || failed == ETIMEDOUT || failed == ECANCELED)
		return failed;
	(void)snprintf(call->detail, sizeof(call->detail), "%s", kept);
	if (failed != 0)
		return 0;

	/* The facts of what was opened, then the handle goes. */
	if (reply.status == 0 && reply.error == 0)
		*info = reply.info;
	if (reply.has_handle != 0) {
		rf_smb_lock(server->smb);

		rf_smb_drop(server->smb, &reply.handle);

		rf_smb_unlock(server->smb);
	}

	/* Succeeded: what there is to tell is told. */
	return 0;
}

/* Sends one request and waits for its answer. */
static int
connect_request(
	struct rf_smb *smb,
	struct rf_call *call,
	enum connect_kind kind,
	uint32_t tree,
	const char *path,
	struct smb_client_reply *reply)
{
	struct rf_smb_ask *base;
	struct connect_ask *ask;
	struct smb_client *client;
	unsigned flags;
	int error;

	/* The request is queued with the lock held. */
	rf_smb_lock(smb);

	error = rf_smb_ask_new(smb, sizeof(*ask), connect_reply, &base);
	if (error != 0) {
		rf_smb_unlock(smb);
		return error;
	}
	ask = (struct connect_ask *)base;
	client = rf_smb_client(smb);
	if (kind == CONNECT_TREE)
		base->tree = 1;
	flags = SMB_OPEN_READ;
	if (kind == CONNECT_OPEN_FOLDER)
		flags |= SMB_OPEN_FOLDER;

	/* Queues it, waiting while the client has no room. */
	for (;;) {
		if (kind == CONNECT_TREE) {
			error = smb_client_tree(client, path, &base->id);
		} else if (kind == CONNECT_LOOK) {
			error = smb_client_look(client, tree, path, &base->id);
		} else {
			error = smb_client_create(client, tree, path, flags, 0, &base->id);
		}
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
			*reply = ask->reply;
	}
	rf_smb_ask_leave(base);

	rf_smb_unlock(smb);

	/* The connection that went away has no words of its own here. */
	if (error == ENOTCONN && call->detail[0] == '\0')
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "connection lost");

	/* Succeeded or not: whether the server answered. */
	return error;
}

/* Copies what an answer told into the request, on the link's thread. */
static int
connect_reply(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	struct connect_ask *ask;

	/* The data of the reply does not outlive it, and nothing here reads it. */
	ask = (struct connect_ask *)base;
	ask->reply = *reply;
	ask->reply.data = NULL;
	ask->reply.size = 0;

	/* Succeeded: the caller reads the status. */
	return 0;
}

/* Gives the errno of an answer's status and writes its name into the detail. */
static int
connect_status(
	struct rf_call *call,
	const struct smb_client_reply *reply)
{
	const char *name;
	int error;

	/* An answer that could not be read fails this request only. */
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

/* Copies a share or a folder without the "/" at either end. */
static int
connect_trim(
	const char *text,
	char *out,
	size_t size)
{
	size_t length;

	/* The slashes in front. */
	while (text[0] == '/')
		text++;

	/* The slashes behind. */
	length = strlen(text);
	while (length > 0 && text[length - 1U] == '/')
		length--;

	/* What is between them. */
	if (length >= size)
		return ENAMETOOLONG;
	memcpy(out, text, length);
	out[length] = '\0';

	/* Succeeded: the bare name. */
	return 0;
}

/* Makes the client id once; without it the engine makes one for each connection. */
static void
connect_guid_make(
	void)
{
	int status;

	/* Random bytes of the system. */
	status = getentropy(connect_guid, sizeof(connect_guid));
	if (status == 0)
		connect_guid_made = 1;
}

/* The random source of the engine, getentropy in pieces it takes. */
static int
connect_random(
	void *context,
	uint8_t *bytes,
	size_t size)
{
	size_t piece;
	int status;

	/* The system's source needs nothing of the caller. */
	(void)context;

	/* A piece at a time. */
	while (size > 0) {
		piece = size;
		if (piece > CONNECT_ENTROPY_MAX)
			piece = CONNECT_ENTROPY_MAX;
		status = getentropy(bytes, piece);
		if (status != 0)
			return errno;
		bytes += piece;
		size -= piece;
	}

	/* Succeeded: the bytes are random. */
	return 0;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
connect_now_ms(
	void)
{
	struct timespec now;
	int64_t now_ms;
	int status;

	/* Reads the clock that never goes back. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Counts in 64 bits. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}
