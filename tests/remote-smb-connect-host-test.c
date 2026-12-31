/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the SMB connection and sign-in of Remote Files (smb-connect.h and
 * smb-link.h) on the host against the fake server.
 *
 *   remote-smb-connect-host-test SERVER DIRECTORY SHARE
 *
 * SERVER is tests/smb-server-fake.py, DIRECTORY takes the logs and SHARE is
 * prepared by tests/remote-smb-connect-host-test.sh.  The times of the
 * connection are built 20 times shorter.
 */

#include "tests/smb-client-link.h"
#include "userland/desktop/remotefiles/smb-connect.h"

#include <errno.h>
#include <pthread.h>
#include <pwd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The answers of one connect and what was asked. */
#define STEPS		4

#define WRONG		"Zz9-wrong-kettle"

struct step {
	int result;
	const char *secret;
	int delay_ms;
};

struct script {
	struct step steps[STEPS];
	int count;
	int asked;
	char subject[STEPS][512];
	int again[STEPS];
	enum rf_ask_kind kind[STEPS];
};

/* A tree request made by the test itself. */
struct tree_ask {
	struct rf_smb_ask ask;
	uint32_t status;
};

static char account[128];
static char account_option[160];

static void
pause_ms(
	int ms)
{
	struct timespec pause;

	pause.tv_sec = ms / 1000;
	pause.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

static int
ask_script(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	struct script *script;
	const struct step *step;
	int number;

	script = context;
	number = script->asked;
	script->asked++;
	if (number >= script->count || number >= STEPS)
		return ECANCELED;
	step = &script->steps[number];
	script->kind[number] = question->kind;
	script->again[number] = question->again;
	(void)snprintf(script->subject[number], sizeof(script->subject[number]), "%s", question->subject);
	if (step->delay_ms != 0)
		pause_ms(step->delay_ms);
	if (step->result != 0)
		return step->result;
	answer->yes = 1;
	(void)snprintf(answer->secret, sizeof(answer->secret), "%s", step->secret);
	return 0;
}

static void
script_add(
	struct script *script,
	int result,
	const char *secret,
	int delay_ms)
{
	script->steps[script->count].result = result;
	script->steps[script->count].secret = secret;
	script->steps[script->count].delay_ms = delay_ms;
	script->count++;
}

static void
script_password(
	struct script *script)
{
	memset(script, 0, sizeof(*script));
	script_add(script, 0, PASSWORD, 0);
}

/* Connects with the script's answers; returns the errno. */
static int
connect_to(
	const struct server *server,
	const char *user,
	const char *place,
	const char *folder,
	int guest,
	struct script *script,
	struct rf_call *call,
	int64_t timeout_ms,
	struct rf_smb_server **out)
{
	struct rf_target target;
	struct rf_asker asker;

	memset(&target, 0, sizeof(target));
	target.host = "127.0.0.1";
	target.port = (unsigned)server->port;
	target.user = user;
	target.domain = "";
	target.place = place;
	target.folder = folder;
	target.key_file = "";
	target.guest = guest;
	asker.ask = ask_script;
	asker.context = script;
	rf_call_begin(call, NULL, timeout_ms, 0);
	return rf_smb_connect(&target, &asker, call, out);
}

/* One server, one connect with the right password, the expected errno and detail. */
static void
expect(
	const char *name,
	const char *const *arguments,
	const char *user,
	const char *place,
	const char *folder,
	int guest,
	int wanted,
	const char *detail)
{
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *made;
	int error;

	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, arguments);
	script_password(&script);
	error = connect_to(&server, user, place, folder, guest, &script, &call, 10000, &made);
	check(error == wanted, "the errno");
	if (error != wanted)
		printf("  got %d (%s) detail \"%s\", wanted %d\n", error, strerror(error), call.detail, wanted);
	if (detail != NULL) {
		check(strncmp(call.detail, detail, strlen(detail)) == 0, "the detail");
		if (strncmp(call.detail, detail, strlen(detail)) != 0)
			printf("  detail \"%s\"\n", call.detail);
	}
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);
}

/*
 * The numbers of the session a connection signed in: its own and the one it
 * named as replaced, both 0 when the log has none for it.
 */
static void
session_of(
	const struct server *server,
	unsigned connection,
	unsigned long long *identifier,
	unsigned long long *previous)
{
	char word[32];
	char line[128];

	*identifier = 0ULL;
	*previous = 0ULL;
	(void)snprintf(word, sizeof(word), "session %u ", connection);
	if (log_last(server, word, line, sizeof(line)) == 0)
		return;
	(void)sscanf(line + strlen(word), "id=%llx previous=%llx", identifier, previous);
}

/*
 * A new sign-in ends the session of the last connection this process closed,
 * and only that one.  It runs first: the number is kept for the process.
 */
static void
test_previous(
	void)
{
	static const char *const none[] = { NULL };
	static const char *const cut[] = { "--fault", "cut-before@CREATE", NULL };
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *first;
	struct rf_smb_server *second;
	struct rf_smb_server *made;
	struct smb_info info;
	unsigned long long first_id;
	unsigned long long second_id;
	unsigned long long third_id;
	unsigned long long fourth_id;
	unsigned long long identifier;
	unsigned long long previous;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "previous session");
	server_start(&server, none);

	/* The first sign-in of the process names no session. */
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &first);
	check(error == 0, "connected with no old session");
	if (error != 0) {
		server_stop(&server);
		return;
	}
	session_of(&server, 1U, &first_id, &previous);
	check(first_id != 0ULL && previous == 0ULL, "no session named at first");

	/* A second connection beside a living one names none, so the living one stays. */
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &second);
	check(error == 0, "a second connection");
	if (error != 0) {
		rf_smb_disconnect(first);
		server_stop(&server);
		return;
	}
	session_of(&server, 2U, &second_id, &previous);
	check(second_id != 0ULL && previous == 0ULL, "no living session named");
	rf_call_begin(&call, NULL, 10000, 0);
	check(rf_smb_look_path(first, &call, "file.txt", &info) == 0, "the first still works");

	/* The next one names the closed one. */
	rf_smb_disconnect(second);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected again");
	session_of(&server, 3U, &third_id, &previous);
	check(previous == second_id, "the closed session is named");
	rf_call_begin(&call, NULL, 10000, 0);
	check(rf_smb_look_path(first, &call, "file.txt", &info) == 0, "the first works beside it");
	if (error == 0)
		rf_smb_disconnect(made);

	/* A wrong password does not use the number up: the second try names it. */
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, PASSWORD, 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected after a wrong password");
	session_of(&server, 5U, &fourth_id, &previous);
	check(third_id != 0ULL && previous == third_id, "named after a wrong password");
	if (error == 0)
		rf_smb_disconnect(made);

	/* Nor does a connect that fails altogether. */
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, WRONG, 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == EPERM, "refused");
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected after a refused connect");
	session_of(&server, 9U, &identifier, &previous);
	check(fourth_id != 0ULL && previous == fourth_id, "named after a refused connect");

	/* One number is named once. */
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &second);
	check(error == 0, "a second connection");
	session_of(&server, 10U, &identifier, &previous);
	check(identifier != 0ULL && previous == 0ULL, "not named twice");
	if (error == 0)
		rf_smb_disconnect(second);
	rf_smb_disconnect(made);
	rf_smb_disconnect(first);
	server_stop(&server);

	/* A connection the network ended is named by the one that replaces it. */
	(void)snprintf(context, sizeof(context), "%s", "previous after a cut");
	server_start(&server, cut);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error != 0) {
		server_stop(&server);
		return;
	}
	session_of(&server, 1U, &first_id, &previous);
	rf_call_begin(&call, NULL, 10000, 0);
	check(rf_smb_look_path(made, &call, "file.txt", &info) == ENOTCONN, "cut");
	check(rf_smb_state(made->smb) != 0, "the connection ended");
	rf_smb_disconnect(made);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected again");
	session_of(&server, 2U, &second_id, &previous);
	check(first_id != 0ULL && previous == first_id, "the cut session is named");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);
}

static void
test_signin(
	void)
{
	static const char *const none[] = { NULL };
	static const char *const guest[] = { "--guest", NULL };
	static const char *const anonymous[] = { "--anonymous", NULL };
	static const char *const dialect[] = { "--dialect-min", "311", "--dialect", "210", NULL };
	static const char *const mechanism[] = { "--blob", "no-ntlm", NULL };
	static const char *const cipher[] = { "--cipher", "none", "--encrypt-session", NULL };
	static const char *const signature[] = { "--fault", "bad-signature", NULL };
	static const char *const busy[] = { "--login-status", "c00000d0", NULL };
	static const char *const cut[] = { "--fault", "cut-before@SESSION_SETUP:2", NULL };
	static const char *const smb2[] = { "--dialect", "210", NULL };
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *made;
	const char *arguments[4];
	char subject[512];
	int error;

	/* The password is asked once and the sign-in succeeds. */
	(void)snprintf(context, sizeof(context), "%s", "password");
	server_start(&server, none);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	(void)snprintf(subject, sizeof(subject), "kei@127.0.0.1");
	check(script.asked == 1 && script.again[0] == 0 && script.kind[0] == RF_ASK_PASSWORD, "one password question");
	check(strcmp(script.subject[0], subject) == 0, "the subject");
	if (error == 0) {
		check(made->has_tree != 0 && made->folder[0] == '\0', "the tree and no folder");
		check(rf_smb_state(made->smb) == 0, "the connection works");
		rf_smb_disconnect(made);
	}
	check(log_has(&server, "login 1 kei account"), "signed in as the account");
	server_stop(&server);

	/* A wrong password and then the right one. */
	(void)snprintf(context, sizeof(context), "%s", "wrong once");
	server_start(&server, smb2);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, PASSWORD, 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	check(script.asked == 2 && script.again[1] == 1, "asked again");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);

	/* Three wrong ones end it. */
	(void)snprintf(context, sizeof(context), "%s", "wrong thrice");
	server_start(&server, none);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, WRONG, 0);
	script_add(&script, 0, WRONG, 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == EPERM, "refused");
	check(strcmp(call.detail, "password: STATUS_LOGON_FAILURE") == 0, "the detail");
	check(script.asked == 3 && log_count(&server, "connect ") == 3, "three tries");
	server_stop(&server);

	/* A name left out is the local account's. */
	(void)snprintf(context, sizeof(context), "%s", "local account");
	arguments[0] = "--user";
	arguments[1] = account_option;
	arguments[2] = NULL;
	server_start(&server, arguments);
	script_password(&script);
	error = connect_to(&server, "", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	(void)snprintf(subject, sizeof(subject), "%s@127.0.0.1", account);
	check(strcmp(script.subject[0], subject) == 0, "the account in the subject");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);

	expect("guest refused", guest, "stranger", "files", "", 0, EPERM, "guest: ");
	expect("guest allowed", guest, "stranger", "files", "", 1, 0, NULL);

	/* A guest without a name is asked nothing. */
	(void)snprintf(context, sizeof(context), "%s", "anonymous");
	server_start(&server, anonymous);
	memset(&script, 0, sizeof(script));
	error = connect_to(&server, "", "files", "", 1, &script, &call, 10000, &made);
	check(error == 0 && script.asked == 0, "connected without a question");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);

	expect("no dialect", dialect, "kei", "files", "", 0, EPROTONOSUPPORT, "no SMB version");
	expect("no mechanism", mechanism, "kei", "files", "", 0, EPROTONOSUPPORT, "the server does not accept NTLM");
	expect("no cipher", cipher, "kei", "files", "", 0, EPROTONOSUPPORT, "encryption");
	expect("bad signature", signature, "kei", "files", "", 0, EPROTO, "a signature");
	expect("ended by the server", busy, "kei", "files", "", 0, ENOTCONN, "STATUS_REQUEST_NOT_ACCEPTED");
	expect("cut", cut, "kei", "files", "", 0, ENOTCONN, "the server closed the connection");
}

static void
test_share(
	void)
{
	static const char *const none[] = { NULL };
	static const char *const denied[] = { "--deny-share", "files", NULL };
	static const char *const bound[] = { "--reparse", "bound=a000000c", NULL };
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *made;
	struct smb_info info;
	int error;

	expect("no such share", none, "kei", "other", "", 0, ENOENT, "STATUS_BAD_NETWORK_NAME");
	expect("not a disk", none, "kei", "IPC$", "", 0, ENOTDIR, "share: not a disk");
	expect("share denied", denied, "kei", "files", "", 0, EACCES, "STATUS_ACCESS_DENIED");
	expect("folder a file", none, "kei", "files", "file.txt", 0, ENOTDIR, "folder: not a folder");
	expect("folder missing", none, "kei", "files", "nothere", 0, ENOENT, "STATUS_OBJECT_NAME_NOT_FOUND");
	expect("folder parent missing", none, "kei", "files", "nothere/x", 0, ENOENT, NULL);
	expect("folder denied", none, "kei", "files", "locked/inner", 0, EACCES, "STATUS_ACCESS_DENIED");
	expect("folder a link", none, "kei", "files", "link", 0, ENOTDIR, "folder: not a folder");

	/* The slashes at either end go; the folder is kept bare. */
	(void)snprintf(context, sizeof(context), "%s", "folder");
	server_start(&server, none);
	script_password(&script);
	error = connect_to(&server, "kei", "/files/", "/sub/dir/", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		check(strcmp(made->folder, "sub/dir") == 0, "the folder");
		check(rf_smb_look_path(made, &call, "file.txt", &info) == 0 && info.kind == SMB_KIND_FILE, "look a file");
		check(rf_smb_look_path(made, &call, "sub", &info) == 0 && info.kind == SMB_KIND_FOLDER, "look a folder");
		check(rf_smb_look_path(made, &call, "link", &info) == 0 && info.kind == SMB_KIND_OTHER, "a link not opened stays");
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* A share left out: signed in, no tree. */
	(void)snprintf(context, sizeof(context), "%s", "no share");
	server_start(&server, none);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0 && made->has_tree == 0, "signed in without a tree");
	check(log_count(&server, "request 1 TREE_CONNECT") == 0, "no tree asked");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);

	/* What a link's open opened is closed again. */
	(void)snprintf(context, sizeof(context), "%s", "reparse handle");
	server_start(&server, bound);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		check(rf_smb_look_path(made, &call, "bound", &info) == 0, "look the reparse point");
		pause_ms(200);
		check(log_count(&server, "open 1 ") == log_count(&server, "close 1 "), "no handle left open");
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

static void
test_questions(
	void)
{
	static const char *const none[] = { NULL };
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *made;
	int error;

	/* A quick answer keeps the socket; a slow one makes a new one. */
	(void)snprintf(context, sizeof(context), "%s", "slow answer");
	server_start(&server, none);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, PASSWORD, 400);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 300, &made);
	check(error == 0, "connected, and the question's time does not count");
	pause_ms(100);
	check(log_count(&server, "connect ") == 2, "connected again");
	if (error == 0)
		rf_smb_disconnect(made);
	server_stop(&server);

	(void)snprintf(context, sizeof(context), "%s", "cancelled");
	server_start(&server, none);
	memset(&script, 0, sizeof(script));
	script_add(&script, ECANCELED, "", 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == ECANCELED, "cancelled");
	server_stop(&server);

	(void)snprintf(context, sizeof(context), "%s", "nobody");
	server_start(&server, none);
	memset(&script, 0, sizeof(script));
	script_add(&script, EAGAIN, "", 0);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == EAGAIN, "nobody answers");
	server_stop(&server);
}

static int
tree_reply(
	struct rf_smb_ask *base,
	const struct smb_client_reply *reply)
{
	((struct tree_ask *)base)->status = reply->status;
	return 0;
}

/* Queues a tree and returns the request; the lock is held on return. */
static struct rf_smb_ask *
tree_queue(
	struct rf_smb_server *made)
{
	struct rf_smb_ask *base;
	int error;

	rf_smb_lock(made->smb);
	error = rf_smb_ask_new(made->smb, sizeof(struct tree_ask), tree_reply, &base);
	check(error == 0, "ask made");
	base->tree = 1;
	error = smb_client_tree(rf_smb_client(made->smb), "files", &base->id);
	check(error == 0, "tree queued");
	rf_smb_ask_queued(base);
	return base;
}

static atomic_int given_up;

static void *
stop_later(
	void *argument)
{
	pause_ms(150);
	rf_smb_stop(argument);
	return NULL;
}

static void *
give_up_later(
	void *argument)
{
	(void)argument;
	pause_ms(150);
	atomic_store(&given_up, 1);
	return NULL;
}

static void *
look_many(
	void *argument)
{
	struct rf_smb_server *made;
	struct rf_call call;
	struct smb_info info;
	int index;
	int error;

	made = argument;
	for (index = 0; index < 20; index++) {
		rf_call_begin(&call, NULL, 20000, 0);
		error = rf_smb_look_path(made, &call, "file.txt", &info);
		if (error != 0 || info.kind != SMB_KIND_FILE)
			return argument;
	}
	return NULL;
}

static void
test_link(
	void)
{
	static const char *const none[] = { NULL };
	static const char *const tree_stall[] = { "--fault", "stall@TREE_CONNECT", NULL };
	static const char *const create_stall[] = { "--fault", "stall@CREATE", NULL };
	static const char *const narrow[] = { "--credits", "8", NULL };
	static const char *const silent[] = { "--fault", "stall@ECHO", "--fault", "stall@TREE_CONNECT", NULL };
	static const char *const unready[] = { "--fault", "stall@SESSION_SETUP", NULL };
	struct server server;
	struct script script;
	struct rf_call call;
	struct rf_smb_server *made;
	struct rf_smb_ask *ask;
	struct smb_info info;
	pthread_t thread;
	pthread_t lookers[4];
	void *answer;
	int index;
	int error;

	/* A stop wakes whoever waits. */
	(void)snprintf(context, sizeof(context), "%s", "stop while waiting");
	server_start(&server, tree_stall);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		ask = tree_queue(made);
		(void)pthread_create(&thread, NULL, stop_later, made->smb);
		error = rf_smb_ask_wait(ask, &call);
		check(error == ENOTCONN, "not connected");
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		(void)pthread_join(thread, NULL);
		check(rf_smb_state(made->smb) != 0, "the state says why");
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* A cancelled wait leaves the connection usable. */
	(void)snprintf(context, sizeof(context), "%s", "cancel while waiting");
	server_start(&server, tree_stall);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		atomic_store(&given_up, 0);
		rf_call_begin(&call, &given_up, 10000, 0);
		ask = tree_queue(made);
		(void)pthread_create(&thread, NULL, give_up_later, NULL);
		error = rf_smb_ask_wait(ask, &call);
		check(error == ECANCELED, "cancelled");
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		(void)pthread_join(thread, NULL);

		rf_call_begin(&call, NULL, 10000, 0);
		ask = tree_queue(made);
		error = rf_smb_ask_wait(ask, &call);
		check(error == 0 && ((struct tree_ask *)ask)->status == 0, "a second tree answers");
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* Closing with a request unanswered leaks nothing. */
	(void)snprintf(context, sizeof(context), "%s", "close unanswered");
	server_start(&server, tree_stall);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		ask = tree_queue(made);
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* A request given up is abandoned and the connection goes on. */
	(void)snprintf(context, sizeof(context), "%s", "abandon");
	server_start(&server, create_stall);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		atomic_store(&given_up, 0);
		rf_call_begin(&call, &given_up, 10000, 0);
		rf_smb_lock(made->smb);
		error = rf_smb_ask_new(made->smb, sizeof(struct tree_ask), tree_reply, &ask);
		check(error == 0, "ask made");
		error = smb_client_create(rf_smb_client(made->smb), made->tree, "file.txt", SMB_OPEN_READ, 0, &ask->id);
		check(error == 0, "create queued");
		rf_smb_ask_queued(ask);
		(void)pthread_create(&thread, NULL, give_up_later, NULL);
		error = rf_smb_ask_wait(ask, &call);
		check(error == ECANCELED, "cancelled");
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		(void)pthread_join(thread, NULL);
		rf_call_begin(&call, NULL, 10000, 0);
		check(rf_smb_look_path(made, &call, "file.txt", &info) == 0, "the connection is usable");
		check(log_has(&server, "request 1 CANCEL"), "a CANCEL was sent");
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* Few credits: the callers wait for room. */
	(void)snprintf(context, sizeof(context), "%s", "narrow credits");
	server_start(&server, narrow);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		for (index = 0; index < 4; index++)
			(void)pthread_create(&lookers[index], NULL, look_many, made);
		for (index = 0; index < 4; index++) {
			(void)pthread_join(lookers[index], &answer);
			check(answer == NULL, "every look answered");
		}
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* A silent connection gets ECHOs, and they keep it. */
	(void)snprintf(context, sizeof(context), "%s", "keepalive");
	server_start(&server, none);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		pause_ms(2200);
		check(rf_smb_state(made->smb) == 0, "still connected");
		check(log_count(&server, "request 1 ECHO") >= 2, "echoes sent");
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* An unanswered ECHO ends the connection, and who waits learns it. */
	(void)snprintf(context, sizeof(context), "%s", "silent server");
	server_start(&server, silent);
	script_password(&script);
	error = connect_to(&server, "kei", "", "", 0, &script, &call, 10000, &made);
	check(error == 0, "connected");
	if (error == 0) {
		rf_call_begin(&call, NULL, 20000, 0);
		ask = tree_queue(made);
		error = rf_smb_ask_wait(ask, &call);
		check(error == ENOTCONN, "the waiter is told");
		rf_smb_ask_leave(ask);
		rf_smb_unlock(made->smb);
		check(rf_smb_state(made->smb) == ETIMEDOUT, "no answer to the ECHO");
		rf_smb_disconnect(made);
	}
	server_stop(&server);

	/* A sign-in that never ends stops at the call's deadline. */
	(void)snprintf(context, sizeof(context), "%s", "sign-in timeout");
	server_start(&server, unready);
	script_password(&script);
	error = connect_to(&server, "kei", "files", "", 0, &script, &call, 600, &made);
	check(error == ETIMEDOUT, "timed out");
	check(strcmp(call.detail, "the server does not answer") == 0, "the detail");
	server_stop(&server);
}

int
main(
	int argc,
	char **argv)
{
	struct passwd *entry;

	if (argc != 4)
		return 2;
	server_script = argv[1];
	directory = argv[2];
	(void)snprintf(share_option, sizeof(share_option), "files=%s", argv[3]);
	entry = getpwuid(getuid());
	if (entry == NULL)
		return 2;
	(void)snprintf(account, sizeof(account), "%s", entry->pw_name);
	(void)snprintf(account_option, sizeof(account_option), "%s:%s", account, PASSWORD);

	test_previous();
	test_signin();
	test_share();
	test_questions();
	test_link();

	printf("%lu checks, %lu failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
