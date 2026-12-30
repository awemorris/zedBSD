/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the list of an SMB server's shares of Remote Files (smb-browse.c) on
 * the host against the fake server.
 *
 *   remote-smb-browse-host-test SERVER DIRECTORY SHARE
 *
 * SERVER is tests/smb-server-fake.py, DIRECTORY takes the logs and SHARE is a
 * folder the server shows as "files".  The times of the connection are built
 * 20 times shorter.
 */

#include "tests/smb-client-link.h"
#include "userland/desktop/remotefiles/smb-connect.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int rf_smb_browse(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);

/* How many shares are kept, and how many times a browse is cancelled at a random moment. */
#define KEPT		16U
#define RANDOM_TRIES	80

/* What each was told. */
struct listing {
	unsigned count;
	char name[KEPT][256];
	char note[KEPT][512];
	char last[256];
	unsigned fail_at;		/* each fails at this share, 1 the first; 0: never */
	unsigned give_up_at;		/* each gives the call up at this share; 0: never */
};

/* A thread that acts after a while. */
struct later {
	long wait_us;
	struct rf_smb *stop;		/* NULL: give the call up instead */
};

static atomic_int given_up;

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
ask_password(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context;
	(void)question;
	answer->yes = 1;
	(void)snprintf(answer->secret, sizeof(answer->secret), "%s", PASSWORD);
	return 0;
}

/* Signs in without a share; NULL when it fails. */
static struct rf_smb_server *
connect_server(
	const struct server *server)
{
	struct rf_target target;
	struct rf_asker asker;
	struct rf_call call;
	struct rf_smb_server *made;
	int error;

	memset(&target, 0, sizeof(target));
	target.host = "127.0.0.1";
	target.port = (unsigned)server->port;
	target.user = "kei";
	target.domain = "";
	target.place = "";
	target.folder = "";
	target.key_file = "";
	asker.ask = ask_password;
	asker.context = NULL;
	rf_call_begin(&call, NULL, 10000, 0);
	error = rf_smb_connect(&target, &asker, &call, &made);
	check(error == 0, "signed in");
	if (error != 0)
		return NULL;
	return made;
}

static int
keep(
	void *context,
	const char *name,
	const char *note)
{
	struct listing *listing;

	listing = context;
	if (listing->count < KEPT) {
		(void)snprintf(listing->name[listing->count], sizeof(listing->name[0]), "%s", name);
		(void)snprintf(listing->note[listing->count], sizeof(listing->note[0]), "%s", note);
	}
	(void)snprintf(listing->last, sizeof(listing->last), "%s", name);
	listing->count++;
	if (listing->give_up_at == listing->count)
		atomic_store(&given_up, 1);
	if (listing->fail_at == listing->count)
		return EDQUOT;
	return 0;
}

/* One browse into an empty listing whose fail_at and give_up_at are kept. */
static int
browse(
	struct rf_smb_server *made,
	struct listing *listing,
	struct rf_call *call)
{
	listing->count = 0;
	listing->last[0] = '\0';
	return rf_smb_browse(made, call, keep, listing);
}

/* A browse with a call of its own; returns the errno. */
static int
browse_now(
	struct rf_smb_server *made,
	struct listing *listing,
	struct rf_call *call)
{
	atomic_store(&given_up, 0);
	rf_call_begin(call, &given_up, 20000, 0);
	return browse(made, listing, call);
}

/* Every share connected is left. */
static void
check_trees(
	const struct server *server)
{
	pause_ms(200);
	check(log_count(server, "request 1 TREE_CONNECT ") == log_count(server, "request 1 TREE_DISCONNECT "), "no share left connected");
}

/* Every handle the server opened is closed by the client too. */
static void
check_clean(
	const struct server *server)
{
	check_trees(server);
	check(log_count(server, "open 1 ") == log_count(server, "close 1 "), "no handle left open");
}

static void *
act_later(
	void *argument)
{
	struct later *later;
	struct timespec pause;

	later = argument;
	pause.tv_sec = later->wait_us / 1000000L;
	pause.tv_nsec = (later->wait_us % 1000000L) * 1000L;
	(void)nanosleep(&pause, NULL);
	if (later->stop != NULL)
		rf_smb_stop(later->stop);
	else
		atomic_store(&given_up, 1);
	return NULL;
}

/* The server arguments are cut at ARGUMENTS_MAX (smb-client-link.h), so only so many shares are named. */
static const char *const listed[] = {
	"--share-info", "files=0:the files",
	"--share-info", "plain=0",
	"--share-info", "empty=0:",
	"--share-info", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e=0:\xe5\x85\xb1\xe6\x9c\x89\xe3\x81\xae\xe8\xaa\xac\xe6\x98\x8e",
	"--share-info", "admin$=0:hidden by the name",
	"--share-info", "printer=1:a printer",
	"--share-info", "secret=80000000:special without the sign",
	"--rpc-fragment", NULL,
	NULL
};

/* The disk shares that are not hidden, in the server's order, with their comments. */
static void
test_list(
	const char *fragment)
{
	const char *arguments[32];
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	unsigned index;
	int error;

	(void)snprintf(context, sizeof(context), "list, fragment %s", fragment);
	for (index = 0; listed[index] != NULL; index++)
		arguments[index] = listed[index];
	arguments[index++] = fragment;
	arguments[index] = NULL;
	server_start(&server, arguments);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		error = browse_now(made, &listing, &call);
		check(error == 0, "listed");
		check(listing.count == 4U, "four shares");
		check(strcmp(listing.name[0], "files") == 0 && strcmp(listing.note[0], "the files") == 0, "the first");
		check(strcmp(listing.name[1], "plain") == 0 && listing.note[1][0] == '\0', "no comment");
		check(strcmp(listing.name[2], "empty") == 0 && listing.note[2][0] == '\0', "an empty comment");
		check(strcmp(listing.name[3], "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e") == 0 &&
		      strcmp(listing.note[3], "\xe5\x85\xb1\xe6\x9c\x89\xe3\x81\xae\xe8\xaa\xac\xe6\x98\x8e") == 0, "Japanese");

		/* The connection lists again. */
		error = browse_now(made, &listing, &call);
		check(error == 0 && listing.count == 4U, "listed again");
		check_clean(&server);
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

/* One connection with the arguments, one browse that must give a count and the last name. */
static void
test_count(
	const char *name,
	const char *const *arguments,
	unsigned count,
	const char *last)
{
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	int error;

	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, arguments);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		error = browse_now(made, &listing, &call);
		check(error == 0, "listed");
		check(listing.count == count, "the count");
		check(strcmp(listing.last, last) == 0, "the last name");
		check_clean(&server);
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

/* A server that spoils one answer: the errno, then the same connection lists. */
static void
test_fault(
	const char *name,
	const char *fragment,
	int wanted,
	const char *detail,
	int clean)
{
	const char *arguments[5];
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	int error;

	(void)snprintf(context, sizeof(context), "%s", name);
	arguments[0] = "--fault";
	arguments[1] = name;
	arguments[2] = "--rpc-fragment";
	arguments[3] = fragment;
	arguments[4] = NULL;
	server_start(&server, arguments);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		error = browse_now(made, &listing, &call);
		check(error == wanted, "the errno");
		if (error != wanted)
			printf("  got %d (%s) detail \"%s\"\n", error, strerror(error), call.detail);
		check(listing.count == 0U, "nothing told");
		if (detail != NULL) {
			check(strcmp(call.detail, detail) == 0, "the detail");
			if (strcmp(call.detail, detail) != 0)
				printf("  detail \"%s\"\n", call.detail);
		}
		error = browse_now(made, &listing, &call);
		check(error == 0 && listing.count == 1U, "the connection lists after it");
		if (clean != 0)
			check_clean(&server);
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

/* Each stops the listing: by an error of its own and by giving the call up. */
static void
test_each(
	void)
{
	static const char *const many[] = { "--share-many", "5", NULL };
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "each");
	server_start(&server, many);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		listing.fail_at = 2U;
		error = browse_now(made, &listing, &call);
		check(error == EDQUOT && listing.count == 2U, "the error of each");
		listing.fail_at = 0U;
		listing.give_up_at = 3U;
		error = browse_now(made, &listing, &call);
		check(error == ECANCELED && listing.count == 3U, "given up while telling");
		listing.give_up_at = 0U;
		error = browse_now(made, &listing, &call);
		check(error == 0 && listing.count == 6U, "listed after them");
		check_clean(&server);

		/* A call that already ended sends nothing. */
		atomic_store(&given_up, 1);
		rf_call_begin(&call, &given_up, 20000, 0);
		error = browse(made, &listing, &call);
		check(error == ECANCELED && listing.count == 0U, "ended before");
		check_clean(&server);
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

/* A server that never answers one request: the call is given up, or the connection stopped. */
static void
test_stall(
	const char *fault,
	int stop)
{
	const char *arguments[3];
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	struct later later;
	pthread_t thread;
	int error;

	(void)snprintf(context, sizeof(context), "%s, stop %d", fault, stop);
	arguments[0] = "--fault";
	arguments[1] = fault;
	arguments[2] = NULL;
	server_start(&server, arguments);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		later.wait_us = 150000L;
		later.stop = NULL;
		if (stop != 0)
			later.stop = made->smb;
		atomic_store(&given_up, 0);
		rf_call_begin(&call, &given_up, 20000, 0);
		(void)pthread_create(&thread, NULL, act_later, &later);
		error = browse(made, &listing, &call);
		(void)pthread_join(thread, NULL);
		if (stop != 0) {
			check(error == ENOTCONN && listing.count == 0U, "not connected");
		} else {
			check(error == ECANCELED && listing.count == 0U, "cancelled");
			error = browse_now(made, &listing, &call);
			check(error == 0 && listing.count == 1U, "the connection lists after it");
			check_clean(&server);
		}
		rf_smb_disconnect(made);
	}
	server_stop(&server);
}

/* Giving the call up at any moment leaves no handle and no share behind. */
static void
test_random(
	void)
{
	static const char *const none[] = { NULL };
	struct server server;
	struct rf_smb_server *made;
	struct listing listing;
	struct rf_call call;
	struct later later;
	pthread_t thread;
	int cancelled;
	int index;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "cancel at random moments");
	server_start(&server, none);
	made = connect_server(&server);
	if (made != NULL) {
		memset(&listing, 0, sizeof(listing));
		cancelled = 0;
		srand(1);
		for (index = 0; index < RANDOM_TRIES; index++) {
			/* A whole browse of the fake server takes some tens of milliseconds. */
			later.wait_us = (long)(rand() % 60000);
			later.stop = NULL;
			atomic_store(&given_up, 0);
			rf_call_begin(&call, &given_up, 20000, 0);
			(void)pthread_create(&thread, NULL, act_later, &later);
			error = browse(made, &listing, &call);
			(void)pthread_join(thread, NULL);
			check(error == 0 || error == ECANCELED, "listed or cancelled");
			if (error != 0 && error != ECANCELED)
				printf("  got %d (%s) detail \"%s\"\n", error, strerror(error), call.detail);
			if (error == ECANCELED)
				cancelled++;
		}
		printf("  %d of %d cancelled\n", cancelled, RANDOM_TRIES);
		error = browse_now(made, &listing, &call);
		check(error == 0 && listing.count == 1U, "the connection lists after them");

		/* A pipe opened as the call was given up is closed with its share, so only the shares are counted. */
		check_trees(&server);
		rf_smb_disconnect(made);
	}
	server_stop(&server);
	check(log_has(&server, "\nleft 1 0\n"), "no handle left when the connection ended");
}

int
main(
	int argc,
	char **argv)
{
	static const char *const none[] = { "--share-info", "files=1:only a printer", NULL };
	static const char *const many[] = { "--share-many", "500", NULL };
	static const char *const cut[] = { "--share-many", "500", "--rpc-fragment", "100", NULL };

	if (argc != 4)
		return 2;
	server_script = argv[1];
	directory = argv[2];
	(void)snprintf(share_option, sizeof(share_option), "files=%s", argv[3]);

	test_list("4256");
	test_list("100");
	test_list("1");
	test_count("no disk share", none, 0U, "");
	test_count("500 shares", many, 501U, "s0499");
	test_count("500 shares in fragments", cut, 501U, "s0499");

	test_fault("rpc-nak", "4256", EOPNOTSUPP, "shares: the server does not list its shares", 1);
	test_fault("rpc-fault", "4256", EACCES, "shares: the server refused to list its shares", 1);
	test_fault("rpc-status", "4256", EACCES, "shares: the server refused to list its shares", 1);
	test_fault("rpc-length", "4256", EPROTO, "shares: the server's answer is wrong", 1);
	test_fault("rpc-cut", "50", EIO, "c00000b0", 1);
	test_fault("short-body@TREE_CONNECT:1", "4256", EPROTO, NULL, 0);

	test_each();
	test_stall("stall@CREATE", 0);
	test_stall("stall@IOCTL", 0);
	test_stall("stall@IOCTL", 1);
	test_random();

	printf("%lu checks, %lu failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
