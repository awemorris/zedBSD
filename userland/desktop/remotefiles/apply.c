/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The steps of the form's Connect or Save (apply.h).  Connect tries the
 * server first; SMB without a shared folder ends there with the folders the
 * test listed.  A kept server that is running and whose place or name changed
 * is disconnected, then the registration is saved and, for Connect, connected.
 *
 * The password typed in the form is held once and answers the first password
 * question of the test and of the connection, and only one for the host the
 * form names; what the user types into a card during the test takes its
 * place.  It is wiped once the connection has used it, when a step fails, when
 * it is stopped and when another one starts.  Questions left from a test given
 * up are given up too.
 */

#include "userland/desktop/remotefiles/apply.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest secret kept, as long as the daemon takes, and the room of a key file's name. */
#define APPLY_SECRET		1025U
#define APPLY_SUBJECT		512U

/* What is under way. */
enum apply_stage {
	APPLY_IDLE,
	APPLY_TESTING,
	APPLY_LISTED,		/* a test listed the shared folders; the form chooses one */
	APPLY_LEAVING,
	APPLY_SAVING,
	APPLY_STARTING,		/* CONNECT is asked */
	APPLY_CONNECTING	/* the connection is being made */
};

/*
 * One way: the registration it saves, whether it connects, the request waited
 * for, and the secrets with whether this step's question had one already.
 */
struct rf_apply {
	enum apply_stage stage;
	uint32_t ticket;
	struct rf_registration entry;
	int connect;
	char password[APPLY_SECRET];
	char passphrase[APPLY_SECRET];
	char subject[APPLY_SUBJECT];	/* the key file of the passphrase */
	int password_given;
	int passphrase_given;
};

static void apply_drop_tests(struct rf_client *client);
static int apply_leave(struct rf_apply *apply, struct rf_client *client);
static int apply_save(struct rf_apply *apply, struct rf_client *client);
static int apply_changed(const struct rf_registration *first, const struct rf_registration *second);
static int apply_same_server(const struct rf_registration *first, const struct rf_registration *second);
static int apply_failed(struct rf_apply *apply, const struct rf_client_result *result, int error, struct rf_client_result *failed);
static int apply_password(struct rf_apply *apply, struct rf_client *client, const struct rf_client_question *question);
static int apply_passphrase(struct rf_apply *apply, struct rf_client *client, const struct rf_client_question *question);
static void apply_wipe(struct rf_apply *apply);

/*
 * Makes the way, with nothing under way.
 */
int
rf_apply_open(
	struct rf_apply **apply)
{
	struct rf_apply *made;

	/* Idle, with no secret. */
	made = calloc(1U, sizeof(*made));
	*apply = made;
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: it can be started. */
	return 0;
}

/*
 * Lets go of the way, wiping the secrets.
 */
void
rf_apply_close(
	struct rf_apply *apply)
{
	/* Nothing was made. */
	if (apply == NULL)
		return;

	/* The secrets go first. */
	apply_wipe(apply);
	free(apply);
}

/*
 * Starts the form's Connect (connect 1) or Save; tested says that a test of
 * these fields listed the folders already.  0 or the errno of the first
 * request.
 */
int
rf_apply_start(
	struct rf_apply *apply,
	struct rf_client *client,
	const struct rf_registration *entry,
	const char *password,
	int connect,
	int tested)
{
	int goes_on;
	int same;
	int error;

	/* What a test before this one asked is over. */
	apply_drop_tests(client);

	/* After the folders of this server were listed, what the user typed in a card stays. */
	goes_on = 0;
	if (apply->stage == APPLY_LISTED && tested) {
		same = apply_same_server(entry, &apply->entry);
		if (same)
			goes_on = 1;
	}
	if (!goes_on)
		apply_wipe(apply);

	/* A Save needs no password; a Connect takes the form's, when it has one. */
	if (connect && password != NULL && password[0] != '\0')
		(void)snprintf(apply->password, sizeof(apply->password), "%s", password);
	apply->entry = *entry;
	apply->connect = connect;
	apply->password_given = 0;
	apply->passphrase_given = 0;

	/* A Connect tries first, unless the folders were listed. */
	if (connect && !tested) {
		error = rf_client_test(client, &apply->entry, &apply->ticket);
		apply->stage = APPLY_TESTING;
	} else {
		error = apply_leave(apply, client);
	}

	/* A request not taken ends it. */
	if (error != 0) {
		apply_wipe(apply);
		apply->stage = APPLY_IDLE;
		return error;
	}

	/* Succeeded: its result moves it on. */
	return 0;
}

/*
 * Stops what is under way: a test's questions are given up and the secrets are
 * wiped.  A connection already asked for goes on.
 */
void
rf_apply_stop(
	struct rf_apply *apply,
	struct rf_client *client)
{
	apply_drop_tests(client);

	/* Nothing is waited for any more. */
	apply_wipe(apply);
	apply->stage = APPLY_IDLE;
}

/*
 * Answers or gives up a question that is the way's to handle; 0 leaves it to
 * the user.
 */
int
rf_apply_question(
	struct rf_apply *apply,
	struct rf_client *client,
	const struct rf_client_question *question)
{
	const char *host;
	const char *at;
	int ours;
	int same;

	/* The window has no way to accept a certificate. */
	if (question->kind == RF_ASK_CERTIFICATE) {
		(void)rf_client_cancel(client, question->number);
		return 1;
	}

	/* A test's question has no id: without a test under way it is left from one given up. */
	ours = 0;
	if (question->id[0] == '\0') {
		if (apply->stage != APPLY_TESTING) {
			(void)rf_client_cancel(client, question->number);
			return 1;
		}
		ours = 1;
	}

	/* Else only the questions of the connection this way asked for are its own. */
	if (apply->stage == APPLY_STARTING || apply->stage == APPLY_CONNECTING) {
		same = strcmp(question->id, apply->entry.id);
		if (same == 0)
			ours = 1;
	}
	if (!ours)
		return 0;

	/*
	 * A password is only sent for the host the form names.  An alias of the
	 * user's ssh configuration names another, which the user answers.
	 */
	if (question->kind == RF_ASK_PASSWORD) {
		host = question->subject;
		at = strrchr(question->subject, '@');
		if (at != NULL)
			host = at + 1;
		same = strcmp(host, apply->entry.place.host);
		if (same != 0)
			return 0;
		return apply_password(apply, client, question);
	}

	/* A passphrase is that of one key file. */
	if (question->kind == RF_ASK_PASSPHRASE)
		return apply_passphrase(apply, client, question);

	/* Succeeded: a new key is the user's to check. */
	return 0;
}

/*
 * Keeps what the user typed into a test's card, for the connection after it.
 */
void
rf_apply_typed(
	struct rf_apply *apply,
	const struct rf_client_question *question,
	const char *secret)
{
	/* Only the test under way needs its answers again. */
	if (question->id[0] != '\0' || apply->stage != APPLY_TESTING)
		return;

	/* The password, or the passphrase with its key file. */
	if (question->kind == RF_ASK_PASSWORD) {
		(void)snprintf(apply->password, sizeof(apply->password), "%s", secret);
		apply->password_given = 1;
	}
	if (question->kind == RF_ASK_PASSPHRASE) {
		(void)snprintf(apply->passphrase, sizeof(apply->passphrase), "%s", secret);
		(void)snprintf(apply->subject, sizeof(apply->subject), "%s", question->subject);
		apply->passphrase_given = 1;
	}
}

/*
 * Moves on with the result of the step waited for.
 */
int
rf_apply_result(
	struct rf_apply *apply,
	struct rf_client *client,
	const struct rf_client_result *result,
	struct rf_client_result *failed,
	char id[RF_SERVER_ID_SIZE])
{
	int same;
	int error;

	/* Nothing waited for, or another request's result. */
	id[0] = '\0';
	if (apply->stage == APPLY_IDLE || apply->stage == APPLY_LISTED || apply->stage == APPLY_CONNECTING)
		return 0;
	if (result->ticket != apply->ticket)
		return 0;

	/* Each step and what follows it. */
	error = 0;
	switch (apply->stage) {
	case APPLY_TESTING:
		/* A test that did not connect tells why in a word. */
		if (result->error != 0 || result->word[0] != '\0')
			return apply_failed(apply, result, result->error, failed);

		/* SMB without a shared folder: the user chooses one of those listed. */
		same = strcmp(apply->entry.place.scheme, "smb");
		if (same == 0 && apply->entry.place.place[0] == '\0') {
			apply->stage = APPLY_LISTED;
			return 4;
		}
		error = apply_leave(apply, client);
		break;
	case APPLY_LEAVING:
		/* A disconnection already under way is as good. */
		if (result->error != 0 && result->error != EALREADY)
			return apply_failed(apply, result, result->error, failed);
		error = apply_save(apply, client);
		break;
	case APPLY_SAVING:
		if (result->error != 0)
			return apply_failed(apply, result, result->error, failed);
		(void)snprintf(apply->entry.id, sizeof(apply->entry.id), "%s", result->id);
		(void)snprintf(id, RF_SERVER_ID_SIZE, "%s", result->id);

		/* A Save ends here. */
		if (!apply->connect) {
			apply_wipe(apply);
			apply->stage = APPLY_IDLE;
			return 3;
		}

		/* A Connect asks for the connection, whose questions take the password again. */
		apply->password_given = 0;
		apply->passphrase_given = 0;
		error = rf_client_connect(client, apply->entry.id, 0, &apply->ticket);
		apply->stage = APPLY_STARTING;
		break;
	case APPLY_STARTING:
		(void)snprintf(id, RF_SERVER_ID_SIZE, "%s", apply->entry.id);
		if (result->error != 0)
			return apply_failed(apply, result, result->error, failed);

		/* The connection's questions still take the password. */
		apply->stage = APPLY_CONNECTING;
		return 3;
	default:
		return 0;
	}

	/* A next step the client did not take, after what was saved. */
	if (error != 0)
		return apply_failed(apply, result, error, failed);

	/* Succeeded: the next step's result is waited for. */
	id[0] = '\0';
	return 1;
}

/* Gives up every question of a test; from the last, as giving one up may take it out of the list. */
static void
apply_drop_tests(
	struct rf_client *client)
{
	const struct rf_client_question *questions;
	size_t count;
	size_t index;

	(void)rf_client_questions(client, &count);
	for (index = count; index > 0U; index--) {
		questions = rf_client_questions(client, &count);
		if (index > count)
			continue;
		if (questions[index - 1U].id[0] == '\0')
			(void)rf_client_cancel(client, questions[index - 1U].number);
	}
}

/* Disconnects a kept server that is running and whose place or name changed, else saves at once. */
static int
apply_leave(
	struct rf_apply *apply,
	struct rf_client *client)
{
	const struct rf_client_server *servers;
	size_t count;
	size_t index;
	int same;
	int off;
	int changed;
	int error;

	/* Only a kept server can be running. */
	servers = rf_client_servers(client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(servers[index].entry.id, apply->entry.id);
		if (same != 0)
			continue;
		off = strcmp(servers[index].now.phase, "off");
		changed = apply_changed(&apply->entry, &servers[index].entry);
		if (off == 0 || !changed)
			break;

		/* The daemon refuses to change one that runs, so it is ended first. */
		error = rf_client_disconnect(client, apply->entry.id, "now", &apply->ticket);
		apply->stage = APPLY_LEAVING;
		return error;
	}

	/* Succeeded or not as the save says. */
	error = apply_save(apply, client);
	return error;
}

/* Asks to save the registration. */
static int
apply_save(
	struct rf_apply *apply,
	struct rf_client *client)
{
	int error;

	apply->stage = APPLY_SAVING;
	error = rf_client_save(client, &apply->entry, &apply->ticket);

	/* Reports a save not taken. */
	if (error != 0)
		return error;

	/* Succeeded: its result is waited for. */
	return 0;
}

/* Tells whether something other than the two switches differs. */
static int
apply_changed(
	const struct rf_registration *first,
	const struct rf_registration *second)
{
	int same;

	/* The server and who signs in. */
	same = apply_same_server(first, second);
	if (!same)
		return 1;

	/* The name, the folders, the key file and signing in as a guest. */
	same = strcmp(first->name, second->name);
	if (same != 0)
		return 1;
	same = strcmp(first->place.place, second->place.place);
	if (same != 0)
		return 1;
	same = strcmp(first->place.folder, second->place.folder);
	if (same != 0)
		return 1;
	same = strcmp(first->key_file, second->key_file);
	if (same != 0)
		return 1;
	if (first->guest != second->guest)
		return 1;

	/* Succeeded: only the switches may differ. */
	return 0;
}

/* Tells whether two registrations sign in to the same server as the same user. */
static int
apply_same_server(
	const struct rf_registration *first,
	const struct rf_registration *second)
{
	int same;

	same = strcmp(first->place.scheme, second->place.scheme);
	if (same != 0)
		return 0;
	same = strcmp(first->place.host, second->place.host);
	if (same != 0)
		return 0;
	if (first->place.port != second->place.port)
		return 0;
	same = strcmp(first->place.user, second->place.user);
	if (same != 0)
		return 0;
	same = strcmp(first->place.domain, second->place.domain);
	if (same != 0)
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/* Ends the way with why, its secrets wiped. */
static int
apply_failed(
	struct rf_apply *apply,
	const struct rf_client_result *result,
	int error,
	struct rf_client_result *failed)
{
	*failed = *result;
	failed->error = error;
	apply_wipe(apply);
	apply->stage = APPLY_IDLE;

	/* Reports the end. */
	return 2;
}

/* Answers a password question with the held one, once in a step. */
static int
apply_password(
	struct rf_apply *apply,
	struct rf_client *client,
	const struct rf_client_question *question)
{
	int error;

	/* None held, or one was given already: the user is asked. */
	if (apply->password_given || apply->password[0] == '\0')
		return 0;
	error = rf_client_answer(client, question->number, NULL, apply->password, question->remember);
	if (error != 0)
		return 0;
	apply->password_given = 1;

	/* The connection has used it. */
	if (apply->stage != APPLY_TESTING)
		explicit_bzero(apply->password, sizeof(apply->password));

	/* Succeeded: answered here. */
	return 1;
}

/* Answers the passphrase question of the key file the held one is for, once in a step. */
static int
apply_passphrase(
	struct rf_apply *apply,
	struct rf_client *client,
	const struct rf_client_question *question)
{
	int same;
	int error;

	/* None held for this key file, or it was given already. */
	if (apply->passphrase_given || apply->passphrase[0] == '\0')
		return 0;
	same = strcmp(apply->subject, question->subject);
	if (same != 0)
		return 0;
	error = rf_client_answer(client, question->number, NULL, apply->passphrase, question->remember);
	if (error != 0)
		return 0;
	apply->passphrase_given = 1;

	/* The connection has used it. */
	if (apply->stage != APPLY_TESTING)
		explicit_bzero(apply->passphrase, sizeof(apply->passphrase));

	/* Succeeded: answered here. */
	return 1;
}

/* Wipes the secrets. */
static void
apply_wipe(
	struct rf_apply *apply)
{
	explicit_bzero(apply->password, sizeof(apply->password));
	explicit_bzero(apply->passphrase, sizeof(apply->passphrase));
	apply->subject[0] = '\0';
}
