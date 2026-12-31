/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the control socket (requests.h).  Only the parent's one
 * thread calls in here.
 *
 * A question of a child is kept while somebody answers it, under a number of
 * the parent's own; the answer goes back to the child under the child's number.
 * An answer may carry a password: the request, the tree parsed from it and the
 * message to the child are wiped as soon as they were used.
 *
 * A change of the questions is told by the status and by STORE_CHANGED (the
 * id of the registration, or RF_QUESTIONS_OF_TESTS), as a test belongs to no
 * account of the status.
 */

#include "userland/desktop/remotefiles/requests.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/mount.h"
#include "userland/desktop/remotefiles/wire.h"
#include "userland/desktop/remotefiles/words.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* How many clients may say that they answer questions. */
#define REQUESTS_ANSWERERS_MOST		16U

/* How many tests and disconnections may wait for their results. */
#define REQUESTS_PENDING_MOST		64U

/* How many questions wait: one of each registration's child and of each test. */
#define REQUESTS_QUESTIONS_MOST		36U

/* How many kept folders of removed servers are told of. */
#define REQUESTS_KEPT_MOST		16U

/* How many registrations one LIST tells, when they fit in one message. */
#define REQUESTS_LIST_MOST		6U

/* How many shared folders one test tells, as many as a child gives. */
#define REQUESTS_SHARES_MOST		256U

/* The longest words of a notification, in bytes with the NUL. */
#define REQUESTS_TITLE_SIZE		129U
#define REQUESTS_BODY_SIZE		513U

/* The name of the notifications. */
#define REQUESTS_NOTIFY_TITLE		"Remote Files"

/* What a pending token waits for. */
#define REQUESTS_TEST			1
#define REQUESTS_DISCONNECT		2

/* One client that answers: the questions of the registration id, or of all with "". */
struct requests_answerer {
	int used;
	uint64_t client_id;
	char id[RF_SERVER_ID_SIZE];
};

/* A test or a disconnection whose result goes back to a client. */
struct requests_pending {
	int kind;			/* 0 free, or REQUESTS_* */
	uint64_t token;
	uint64_t client_id;
	uint32_t request;
	char slot[RF_SERVER_ID_SIZE];	/* the child's name */
	char name[256];			/* of the registration that is tested */
};

/* A question that waits for an answer. */
struct requests_question {
	int used;
	uint32_t number;		/* of the parent */
	uint32_t child_number;		/* of the child */
	char slot[RF_SERVER_ID_SIZE];
	int test;			/* only the client that asked for the test sees it */
	uint64_t owner;
	char name[256];
	char kind[16];
	char subject[512];
	char detail[256];
	int again;
	int echo;
	int remember;
};

/* The notifications a registration has had since it was last connected. */
struct requests_told {
	char id[RF_SERVER_ID_SIZE];
	int question;
	int failed;
};

/*
 * The state of the requests, on the heap for the parent's life: the list is
 * large, and so is the copy a change is made in before it is kept.
 */
struct rf_requests {
	struct rf_requests_sources sources;
	struct rf_requests_calls calls;
	char home[PATH_MAX];
	struct requests_answerer answerers[REQUESTS_ANSWERERS_MOST];
	struct requests_pending pending[REQUESTS_PENDING_MOST];
	struct requests_question questions[REQUESTS_QUESTIONS_MOST];
	struct requests_told told[RF_SERVERS_MOST];
	char kept[REQUESTS_KEPT_MOST][RF_SERVER_ID_SIZE];
	size_t kept_count;
	uint64_t next_token;
	uint32_t next_number;
	uint64_t serial;		/* of the STORE_CHANGED of the questions */
	char *status;
	size_t status_length;
	struct rf_servers scratch;
};

static void requests_handle(struct rf_requests *requests, const struct ol_control_request *request);
static int requests_dispatch(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_mounts(struct rf_requests *requests, const struct ol_control_request *request);
static int requests_list(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_list_body(struct rf_requests *requests, size_t first, size_t count, struct mj_value **body);
static int requests_list_server(struct rf_requests *requests, const struct rf_registration *entry, struct mj_value *array);
static int requests_save(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_save_changes(const struct rf_registration *old, const struct rf_registration *entry);
static int requests_remove(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_shares_label(struct rf_requests *requests, const struct rf_registration *removed);
static int requests_password_label(const struct rf_registration *entry, char *label, size_t size);
static int requests_connect(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_disconnect(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_questions(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_questions_add(const struct requests_question *question, struct mj_value *array);
static int requests_answer(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_answer_send(struct rf_requests *requests, const struct requests_question *question, const char *action, struct mj_value *root);
static int requests_test(struct rf_requests *requests, const struct ol_control_request *request, struct mj_value *root);
static int requests_copy_shares(struct mj_value *from, struct mj_value *to);
static int requests_commit(struct rf_requests *requests);
static int requests_reply(struct rf_requests *requests, uint64_t client_id, unsigned op, uint32_t request, struct mj_value *body);
static int requests_reply_field(struct rf_requests *requests, const struct ol_control_request *request, int error, const char *key, const char *field, int64_t number);
static struct requests_pending *requests_pending_free(struct rf_requests *requests);
static int requests_answered(const struct rf_requests *requests, const char *id);
static void requests_answered_all(const struct rf_requests *requests, int answered[RF_SERVERS_MOST]);
static void requests_answered_tell(struct rf_requests *requests, const int before[RF_SERVERS_MOST]);
static void requests_answerer_set(struct rf_requests *requests, struct requests_answerer *answerer, uint64_t client_id, const char *id);
static void requests_drop_questions(struct rf_requests *requests, const char *slot, uint32_t child_number);
static void requests_changed_questions(struct rf_requests *requests, const char *account);
static void requests_refresh(struct rf_requests *requests);
static struct requests_told *requests_told_of(struct rf_requests *requests, const char *id);
static void requests_told_forget(struct rf_requests *requests, const char *id);
static void requests_notify(struct rf_requests *requests, const char *title, const char *body);
static const char *requests_words(const struct rf_requests *requests, const char *english);
static void requests_cut(char *out, size_t size, const char *text);
static void requests_wipe_secrets(struct mj_value *value);
static int requests_id(struct mj_value *root, const char *key, const char **id);

/*
 * Makes the requests of a parent; the status is built at once.
 */
int
rf_requests_open(
	const struct rf_requests_sources *sources,
	const struct rf_requests_calls *calls,
	struct rf_requests **requests)
{
	struct rf_requests *made;
	const char *home;

	/* The state holds a copy of the list, so it is large. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->sources = *sources;
	made->calls = *calls;

	/* The home, for the places of servers that are not mounted. */
	home = getenv("HOME");
	if (home != NULL)
		(void)snprintf(made->home, sizeof(made->home), "%s", home);

	/* The status the watchers get at once. */
	requests_refresh(made);
	if (made->status == NULL) {
		free(made);
		return ENOMEM;
	}

	*requests = made;

	/* Succeeded: the requests can be taken. */
	return 0;
}

/*
 * Lets go of the requests; what waits is not answered.
 */
void
rf_requests_close(
	struct rf_requests *requests)
{
	/* Nothing was made. */
	if (requests == NULL)
		return;

	free(requests->status);
	free(requests);
}

/*
 * Takes and answers every request that waits.
 */
void
rf_requests_take(
	struct rf_requests *requests,
	int ending)
{
	struct ol_control_request request;
	int taken;

	/* One after another. */
	for (;;) {
		taken = ol_control_server_take(requests->sources.control, &request);
		if (taken == 0)
			break;

		/* While ending, nothing is begun. */
		if (ending != 0)
			(void)ol_control_server_reply_error(requests->sources.control, request.client_id, request.request, ECANCELED);
		else
			requests_handle(requests, &request);

		/* The body may hold a secret. */
		if (request.json != NULL)
			explicit_bzero(request.json, request.length);
		free(request.json);
	}
}

/*
 * Forgets the answerers and the waiting results of clients that went; a test of
 * a client that went is ended.
 */
void
rf_requests_step(
	struct rf_requests *requests)
{
	struct requests_answerer *answerer;
	struct requests_pending *pending;
	int before[RF_SERVERS_MOST];
	size_t index;
	int there;
	int gone;

	/* Answerers whose clients went. */
	gone = 0;
	requests_answered_all(requests, before);
	for (index = 0; index < REQUESTS_ANSWERERS_MOST; index++) {
		answerer = &requests->answerers[index];
		if (answerer->used == 0)
			continue;
		there = ol_control_server_has_client(requests->sources.control, answerer->client_id);
		if (there == 0) {
			answerer->used = 0;
			gone = 1;
		}
	}
	if (gone != 0)
		requests_answered_tell(requests, before);

	/* What waits for a client that went. */
	for (index = 0; index < REQUESTS_PENDING_MOST; index++) {
		pending = &requests->pending[index];
		if (pending->kind == 0)
			continue;
		there = ol_control_server_has_client(requests->sources.control, pending->client_id);
		if (there != 0)
			continue;

		/* A test nobody waits for is ended, its questions with it. */
		if (pending->kind == REQUESTS_TEST) {
			(void)rf_children_disconnect(requests->sources.children, pending->slot, "now", 0U);
			requests_drop_questions(requests, pending->slot, 0U);
		}
		pending->kind = 0;
	}
}

/*
 * Gives the status as the watchers get it.
 */
const char *
rf_requests_status(
	struct rf_requests *requests,
	size_t *length)
{
	/* The text is kept until the next change. */
	*length = requests->status_length;
	return requests->status;
}

/*
 * A child's view changed: the status follows, and a failure is told once.
 */
void
rf_requests_changed(
	struct rf_requests *requests,
	const char *id)
{
	struct rf_registration *entry;
	struct requests_told *told;
	struct rf_child_view view;
	char body[REQUESTS_BODY_SIZE];
	const char *english;
	const char *pattern;
	int connected;
	int failed;
	int canceled;

	/* A test has no registration and no row in the status. */
	entry = rf_servers_find(requests->sources.servers, id);
	if (entry != NULL) {
		rf_children_view(requests->sources.children, id, &view);
		connected = strcmp(view.phase, "connected");
		failed = strcmp(view.phase, "failed");
		canceled = strcmp(view.error, "canceled");
		told = requests_told_of(requests, id);
		if (told != NULL && connected == 0) {
			told->question = 0;
			told->failed = 0;
		}

		/* A connection the user gave up is no news. */
		if (told != NULL && failed == 0 && canceled != 0 && told->failed == 0) {
			told->failed = 1;

			/* The reason's sentence in the user's language, with the server's details. */
			english = rf_word_text(view.error, entry->place.scheme);
			pattern = requests_words(requests, english);
			rf_word_fill(pattern, view.error, entry, body, sizeof(body));
			requests_notify(requests, entry->name, body);
		}
	}

	requests_refresh(requests);
}

/*
 * A child asked something.  A question nobody answers is only told of, once.
 */
void
rf_requests_question(
	struct rf_requests *requests,
	const char *id,
	struct mj_value *body)
{
	struct requests_question *question;
	struct requests_pending *pending;
	struct rf_registration *entry;
	struct requests_told *told;
	const char *kind;
	const char *subject;
	const char *detail;
	const char *words;
	int64_t number;
	int answered;
	int new_key;
	int certificate;
	int test;
	int same;
	size_t index;
	int error;

	/* The number of the child and whether it waits. */
	number = 0;
	error = ol_json_integer(body, "number", &number);
	if (error != 0 || number <= 0 || number > (int64_t)UINT32_MAX)
		return;
	answered = 0;
	(void)ol_json_boolean(body, "answered", &answered);
	kind = ol_json_text(body, "kind");
	if (kind == NULL)
		return;

	/* An earlier question of the child is over. */
	requests_drop_questions(requests, id, 0U);

	/* Nobody waits: the user learns that one is asked. */
	entry = rf_servers_find(requests->sources.servers, id);
	if (answered == 0) {
		told = requests_told_of(requests, id);
		if (entry != NULL && told != NULL && told->question == 0) {
			told->question = 1;
			new_key = strcmp(kind, "new-key");
			certificate = strcmp(kind, "certificate");

			/* What is asked, in the user's language. */
			if (new_key == 0)
				words = requests_words(requests, "The server's key is new. Check it before connecting.");
			else if (certificate == 0)
				words = requests_words(requests, "The server's certificate is new. Check it before connecting.");
			else
				words = requests_words(requests, "Needs your password.");
			requests_notify(requests, entry->name, words);
		}
		requests_changed_questions(requests, id);
		return;
	}

	/* The test it may belong to. */
	pending = NULL;
	for (index = 0; index < REQUESTS_PENDING_MOST; index++) {
		if (requests->pending[index].kind != REQUESTS_TEST)
			continue;
		same = strcmp(requests->pending[index].slot, id);
		if (same == 0)
			pending = &requests->pending[index];
	}
	test = pending != NULL;
	if (test == 0 && entry == NULL)
		return;

	/* Keeps it under a number of the parent. */
	question = NULL;
	for (index = 0; index < REQUESTS_QUESTIONS_MOST && question == NULL; index++) {
		if (requests->questions[index].used == 0)
			question = &requests->questions[index];
	}
	if (question == NULL)
		return;
	memset(question, 0, sizeof(*question));
	question->used = 1;
	requests->next_number++;
	question->number = requests->next_number;
	question->child_number = (uint32_t)number;
	(void)snprintf(question->slot, sizeof(question->slot), "%s", id);
	question->test = test;
	question->owner = test != 0 ? pending->client_id : 0U;
	requests_cut(question->name, sizeof(question->name), test != 0 ? pending->name : entry->name);
	requests_cut(question->kind, sizeof(question->kind), kind);
	subject = ol_json_text(body, "subject");
	requests_cut(question->subject, sizeof(question->subject), subject != NULL ? subject : "");
	detail = ol_json_text(body, "detail");
	requests_cut(question->detail, sizeof(question->detail), detail != NULL ? detail : "");
	(void)ol_json_boolean(body, "again", &question->again);
	(void)ol_json_boolean(body, "echo", &question->echo);
	(void)ol_json_boolean(body, "remember", &question->remember);

	requests_changed_questions(requests, test != 0 ? RF_QUESTIONS_OF_TESTS : id);
}

/*
 * A child gave up a question; number 0 gives up every question of the child.
 */
void
rf_requests_question_gone(
	struct rf_requests *requests,
	const char *id,
	uint32_t number)
{
	requests_drop_questions(requests, id, number);
}

/*
 * A child's result, or what a removal left behind.
 */
void
rf_requests_result(
	struct rf_requests *requests,
	const char *id,
	uint64_t token,
	struct mj_value *body)
{
	struct requests_pending *pending;
	struct mj_value *reply;
	char text[REQUESTS_BODY_SIZE];
	const char *word;
	const char *detail;
	int64_t busy;
	int64_t waiting;
	size_t index;
	int success;
	int canceled;
	int error;

	/* A removed server's folder or secret is left; it is cleared at a later start. */
	if (token == RF_CHILDREN_FORGET_TOKEN) {
		(void)snprintf(text, sizeof(text), "Some files of a removed server could not be cleared. They are in %s/%s.", requests->sources.directory, id);
		requests_notify(requests, REQUESTS_NOTIFY_TITLE, text);
		return;
	}

	/* The request that waits for the token. */
	pending = NULL;
	for (index = 0; index < REQUESTS_PENDING_MOST && pending == NULL; index++) {
		if (requests->pending[index].kind != 0 && requests->pending[index].token == token)
			pending = &requests->pending[index];
	}
	if (pending == NULL)
		return;
	word = ol_json_text(body, "error");
	if (word == NULL)
		word = "lost";

	/* A test tells its word; the questions of it are over. */
	if (pending->kind == REQUESTS_TEST) {
		pending->kind = 0;
		requests_drop_questions(requests, pending->slot, 0U);
		detail = ol_json_text(body, "detail");
		reply = mj_new(MJ_OBJECT);
		if (reply == NULL)
			return;
		error = ol_json_set_text(reply, "error", word);
		if (error == 0)
			error = ol_json_set_text(reply, "detail", detail != NULL ? detail : "");
		if (error == 0)
			error = requests_copy_shares(body, reply);
		if (error != 0) {
			mj_free(reply);
			return;
		}
		(void)requests_reply(requests, pending->client_id, RF_OP_TEST, pending->request, reply);
		return;
	}

	/* A disconnection tells what was left open, or that it was not made. */
	pending->kind = 0;
	success = strcmp(word, "");
	canceled = strcmp(word, "canceled");
	if (success != 0) {
		(void)ol_control_server_reply_error(requests->sources.control, pending->client_id, pending->request, canceled == 0 ? ECANCELED : EIO);
		return;
	}
	busy = 0;
	waiting = 0;
	(void)ol_json_integer(body, "busy", &busy);
	(void)ol_json_integer(body, "pending", &waiting);
	reply = mj_new(MJ_OBJECT);
	if (reply == NULL)
		return;
	error = ol_json_set_integer(reply, "busy", busy);
	if (error == 0)
		error = ol_json_set_integer(reply, "pending", waiting);
	if (error != 0) {
		mj_free(reply);
		return;
	}
	(void)requests_reply(requests, pending->client_id, RF_OP_DISCONNECT, pending->request, reply);
}

/*
 * Keeps that a removed server's folder holds changes that were not sent, and
 * tells the user.
 */
void
rf_requests_left(
	struct rf_requests *requests,
	const char *id)
{
	char text[REQUESTS_BODY_SIZE];

	/* LIST tells the folders that are kept. */
	if (requests->kept_count < REQUESTS_KEPT_MOST) {
		(void)snprintf(requests->kept[requests->kept_count], RF_SERVER_ID_SIZE, "%s", id);
		requests->kept_count++;
	}

	(void)snprintf(text, sizeof(text), "Changes to a removed server were not sent. They are kept in %s/%s/edit.", requests->sources.directory, id);
	requests_notify(requests, REQUESTS_NOTIFY_TITLE, text);
}

/*
 * Counts the changes that were not sent: each has a file of its number in edit/,
 * with ".edit" and ".hash" files beside it.
 */
unsigned
rf_requests_unsent(
	const char *directory,
	const char *id)
{
	char path[PATH_MAX];
	struct dirent *found;
	const char *dot;
	DIR *folder;
	unsigned count;
	unsigned others;
	int written;
	int own;
	int parent;
	int edit;
	int hash;

	/* The place of what was written and not sent. */
	written = snprintf(path, sizeof(path), "%s/%s/edit", directory, id);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 1U;
	folder = opendir(path);
	if (folder == NULL)
		return errno != ENOENT && errno != ENOTDIR ? 1U : 0U;

	/* One change for each file that is not beside another. */
	count = 0U;
	others = 0U;
	for (;;) {
		found = readdir(folder);
		if (found == NULL)
			break;
		own = strcmp(found->d_name, ".");
		parent = strcmp(found->d_name, "..");
		if (own == 0 || parent == 0)
			continue;
		others++;
		dot = strrchr(found->d_name, '.');
		edit = 1;
		hash = 1;
		if (dot != NULL) {
			edit = strcmp(dot, ".edit");
			hash = strcmp(dot, ".hash");
		}
		if (edit != 0 && hash != 0)
			count++;
	}

	(void)closedir(folder);

	/* Something that is there is at least one change. */
	if (count == 0U && others != 0U)
		count = 1U;
	return count;
}

/* Parses one request and answers it; the parsed secrets are wiped. */
static void
requests_handle(
	struct rf_requests *requests,
	const struct ol_control_request *request)
{
	struct mj_value *root;
	int error;

	/* Every request is an object. */
	root = NULL;
	error = ol_json_parse(request->json, request->length, &root);
	if (error == 0 && root->type != MJ_OBJECT)
		error = EINVAL;

	/* An operation that answered for itself gives 0. */
	if (error == 0)
		error = requests_dispatch(requests, request, root);
	if (error != 0)
		(void)ol_control_server_reply_error(requests->sources.control, request->client_id, request->request, error);

	/* No secret stays in the tree. */
	requests_wipe_secrets(root);
	mj_free(root);
}

/* Does one operation.  0 when it was answered or waits, else the errno to answer with. */
static int
requests_dispatch(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	int error;

	switch (request->op) {
	case OL_OP_STATUS:
		error = ol_control_server_reply(requests->sources.control,
						request->client_id,
						OL_OP_STATUS,
						request->request,
						requests->status,
						requests->status_length);
		if (error != 0)
			return error;
		return 0;
	case RF_OP_MOUNTS:
		error = requests_mounts(requests, request);
		break;
	case RF_OP_LIST:
		error = requests_list(requests, request, root);
		break;
	case RF_OP_SAVE:
		error = requests_save(requests, request, root);
		break;
	case RF_OP_REMOVE:
		error = requests_remove(requests, request, root);
		break;
	case RF_OP_CONNECT:
		error = requests_connect(requests, request, root);
		break;
	case RF_OP_DISCONNECT:
		error = requests_disconnect(requests, request, root);
		break;
	case RF_OP_QUESTIONS:
		error = requests_questions(requests, request, root);
		break;
	case RF_OP_ANSWER:
		error = requests_answer(requests, request, root);
		break;
	case RF_OP_TEST:
		error = requests_test(requests, request, root);
		break;
	default:
		/* The problems, the addresses and the shares come later. */
		error = EOPNOTSUPP;
		break;
	}

	return error;
}

/* MOUNTS: where every registration is, or is to be, mounted. */
static int
requests_mounts(
	struct rf_requests *requests,
	const struct ol_control_request *request)
{
	const struct rf_registration *entry;
	struct rf_child_view view;
	struct mj_value *body;
	struct mj_value *array;
	struct mj_value *mount;
	char path[PATH_MAX];
	size_t index;
	int written;
	int error;

	/* The object with its array. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	array = mj_new(MJ_ARRAY);
	if (array == NULL || mj_attach(body, "mounts", array) != 0) {
		mj_free(array);
		mj_free(body);
		return ENOMEM;
	}

	/* One entry for each registration. */
	error = 0;
	for (index = 0; index < requests->sources.servers->count && error == 0; index++) {
		entry = &requests->sources.servers->entries[index];
		rf_children_view(requests->sources.children, entry->id, &view);
		written = snprintf(path, sizeof(path), "%s/%s/%s", requests->home, RF_MOUNT_FOLDER, entry->name);
		if (written < 0 || (size_t)written >= sizeof(path))
			path[0] = '\0';
		mount = mj_new(MJ_OBJECT);
		if (mount == NULL) {
			error = ENOMEM;
			break;
		}
		mj_append(array, mount);
		error = ol_json_set_text(mount, "account", entry->id);
		if (error == 0)
			error = ol_json_set_text(mount, "service", entry->place.scheme);
		if (error == 0)
			error = ol_json_set_text(mount, "name", entry->name);
		if (error == 0)
			error = ol_json_set_text(mount, "path", view.path[0] != '\0' ? view.path : path);
		if (error == 0)
			error = ol_json_set_boolean(mount, "mounted", view.path[0] != '\0');
	}

	/* The answer. */
	if (error != 0) {
		mj_free(body);
		return error;
	}
	return requests_reply(requests, request->client_id, request->op, request->request, body);
}

/* LIST: the registrations after the one named, as many as fit in one message. */
static int
requests_list(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	const struct rf_servers *servers;
	const char *after;
	struct mj_value *body;
	char *text;
	size_t length;
	size_t first;
	size_t count;
	size_t index;
	int found;
	int same;
	int error;

	/* Where to go on from. */
	servers = requests->sources.servers;
	after = ol_json_text(root, "after");
	first = 0U;
	if (after != NULL && after[0] != '\0') {
		found = 0;
		for (index = 0; index < servers->count && found == 0; index++) {
			same = strcmp(servers->entries[index].id, after);
			if (same == 0) {
				found = 1;
				first = index + 1U;
			}
		}
		if (found == 0)
			return ENOENT;
	}

	/* Fewer of them when the message would be too long. */
	count = servers->count - first;
	if (count > REQUESTS_LIST_MOST)
		count = REQUESTS_LIST_MOST;
	for (;;) {
		error = requests_list_body(requests, first, count, &body);
		if (error != 0)
			return error;
		text = NULL;
		length = 0U;
		error = ol_json_write(body, &text, &length);
		if (error != 0) {
			mj_free(body);
			return error;
		}
		free(text);
		if (length <= OL_CONTROL_PAYLOAD_MAX || count <= 1U)
			break;
		mj_free(body);
		count--;
	}

	/* The answer. */
	return requests_reply(requests, request->client_id, request->op, request->request, body);
}

/* Builds one answer of LIST for count registrations from first. */
static int
requests_list_body(
	struct rf_requests *requests,
	size_t first,
	size_t count,
	struct mj_value **body)
{
	struct mj_value *made;
	struct mj_value *array;
	struct mj_value *kept;
	struct mj_value *folder;
	const struct rf_servers *servers;
	char path[PATH_MAX];
	size_t index;
	int written;
	int error;

	/* The object with its two arrays. */
	servers = requests->sources.servers;
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	array = mj_new(MJ_ARRAY);
	if (array == NULL || mj_attach(made, "servers", array) != 0) {
		mj_free(array);
		mj_free(made);
		return ENOMEM;
	}
	kept = mj_new(MJ_ARRAY);
	if (kept == NULL || mj_attach(made, "kept", kept) != 0) {
		mj_free(kept);
		mj_free(made);
		return ENOMEM;
	}

	/* The registrations of this part. */
	error = 0;
	for (index = first; index < first + count && error == 0; index++)
		error = requests_list_server(requests, &servers->entries[index], array);

	/* The folders of removed servers that hold changes not sent. */
	for (index = 0; index < requests->kept_count && error == 0; index++) {
		written = snprintf(path, sizeof(path), "%s/%s", requests->sources.directory, requests->kept[index]);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		folder = mj_new(MJ_STRING);
		if (folder == NULL) {
			error = ENOMEM;
			break;
		}
		folder->text = strdup(path);
		if (folder->text == NULL) {
			mj_free(folder);
			error = ENOMEM;
			break;
		}
		mj_append(kept, folder);
	}

	/* Whether there is more, and whether the list can be read. */
	if (error == 0)
		error = ol_json_set_boolean(made, "more", first + count < servers->count);
	if (error == 0)
		error = ol_json_set_boolean(made, "broken", servers->broken);
	if (error != 0) {
		mj_free(made);
		return error;
	}

	*body = made;

	/* Succeeded: the answer is the caller's. */
	return 0;
}

/* Adds one registration with what is known of it now. */
static int
requests_list_server(
	struct rf_requests *requests,
	const struct rf_registration *entry,
	struct mj_value *array)
{
	struct rf_child_view view;
	struct mj_value *server;
	struct mj_value *now;
	int error;

	/* The registration as it is kept. */
	server = mj_new(MJ_OBJECT);
	if (server == NULL)
		return ENOMEM;
	mj_append(array, server);
	error = rf_registration_to_json(entry, server);
	if (error != 0)
		return error;

	/* And what its child tells. */
	rf_children_view(requests->sources.children, entry->id, &view);
	now = mj_new(MJ_OBJECT);
	if (now == NULL || mj_attach(server, "now", now) != 0) {
		mj_free(now);
		return ENOMEM;
	}
	error = ol_json_set_text(now, "phase", view.phase);
	if (error == 0)
		error = ol_json_set_text(now, "error", view.error);
	if (error == 0)
		error = ol_json_set_text(now, "detail", view.detail);
	if (error == 0)
		error = ol_json_set_text(now, "path", view.path);
	if (error == 0)
		error = ol_json_set_integer(now, "total", (int64_t)view.total);
	if (error == 0)
		error = ol_json_set_integer(now, "left", (int64_t)view.left);
	if (error == 0)
		error = ol_json_set_integer(now, "pending", (int64_t)view.pending);
	if (error == 0)
		error = ol_json_set_integer(now, "blocked", (int64_t)view.blocked);

	/* 0 or what failed. */
	return error;
}

/* SAVE: adds a registration or replaces one that is not running. */
static int
requests_save(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct rf_registration entry;
	struct rf_registration *old;
	struct rf_child_view view;
	struct mj_value *server;
	struct mj_value *reply;
	const char *field;
	int remembered;
	int changed;
	int off;
	int error;

	/* The registration as the client gives it. */
	server = ol_json_object(root, "server");
	if (server == NULL)
		return EINVAL;
	error = rf_registration_from_json(server, &entry);
	if (error != 0)
		return EINVAL;
	if (requests->sources.servers->broken != 0)
		return EIO;
	old = NULL;
	if (entry.id[0] != '\0') {
		old = rf_servers_find(requests->sources.servers, entry.id);
		if (old == NULL)
			return ENOENT;
	}

	/* Changes a copy, which is kept only when it was written. */
	requests->scratch = *requests->sources.servers;
	error = rf_servers_put(&requests->scratch, &entry, &field);
	if (error == EINVAL || error == EEXIST)
		return requests_reply_field(requests, request, error, "field", field, 0);
	if (error != 0)
		return error;

	/* Where a running one goes is not changed under it. */
	remembered = 0;
	if (old != NULL) {
		remembered = old->remember;
		changed = requests_save_changes(old, &entry);
		rf_children_view(requests->sources.children, entry.id, &view);
		off = strcmp(view.phase, "off");
		if (changed != 0 && off != 0)
			return EBUSY;
	}
	error = requests_commit(requests);
	if (error != 0)
		return error;

	/* A password that is no longer to be kept is erased. */
	if (remembered != 0 && entry.remember == 0)
		(void)rf_children_forget(requests->sources.children, &entry, 0, 1);
	requests_refresh(requests);

	/* The id and the name it has now. */
	reply = mj_new(MJ_OBJECT);
	if (reply == NULL)
		return ENOMEM;
	error = ol_json_set_text(reply, "id", entry.id);
	if (error == 0)
		error = ol_json_set_text(reply, "name", entry.name);
	if (error != 0) {
		mj_free(reply);
		return error;
	}
	return requests_reply(requests, request->client_id, request->op, request->request, reply);
}

/* Tells whether a registration goes somewhere else, or is shown elsewhere. */
static int
requests_save_changes(
	const struct rf_registration *old,
	const struct rf_registration *entry)
{
	int host;
	int user;
	int domain;
	int place;
	int folder;
	int key_file;
	int name;

	/* The fields a running child has taken. */
	host = strcmp(old->place.host, entry->place.host);
	user = strcmp(old->place.user, entry->place.user);
	domain = strcmp(old->place.domain, entry->place.domain);
	place = strcmp(old->place.place, entry->place.place);
	folder = strcmp(old->place.folder, entry->place.folder);
	key_file = strcmp(old->key_file, entry->key_file);
	name = strcmp(old->name, entry->name);
	if (host != 0 || user != 0 || domain != 0 || place != 0)
		return 1;
	if (folder != 0 || key_file != 0 || name != 0)
		return 1;
	if (old->place.port != entry->place.port || old->guest != entry->guest)
		return 1;

	/* The same place. */
	return 0;
}

/* REMOVE: takes a registration out, unless it is mounted or holds changes not sent. */
static int
requests_remove(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct rf_registration removed;
	struct rf_registration *entry;
	struct rf_child_view view;
	struct mj_value *reply;
	const char *id;
	const char *unsent;
	unsigned waiting;
	int connected;
	int discard;
	int secret;
	int error;

	/* The registration. */
	error = requests_id(root, "id", &id);
	if (error != 0)
		return error;
	if (requests->sources.servers->broken != 0)
		return EIO;
	entry = rf_servers_find(requests->sources.servers, id);
	if (entry == NULL)
		return ENOENT;

	/* A mounted one is disconnected first. */
	rf_children_view(requests->sources.children, id, &view);
	connected = strcmp(view.phase, "connected");
	if (view.path[0] != '\0' || connected == 0)
		return EBUSY;

	/* Changes that were not sent go only when the client says to discard them. */
	waiting = rf_requests_unsent(requests->sources.directory, id);
	unsent = ol_json_text(root, "unsent");
	discard = unsent != NULL ? strcmp(unsent, "discard") : 1;
	if (waiting != 0U && discard != 0)
		return requests_reply_field(requests, request, ENOTEMPTY, "pending", NULL, (int64_t)waiting);

	/* Takes it out of the list, then clears what it left. */
	removed = *entry;
	requests->scratch = *requests->sources.servers;
	error = rf_servers_remove(&requests->scratch, removed.id);
	if (error != 0)
		return error;
	error = requests_commit(requests);
	if (error != 0)
		return error;
	secret = requests_shares_label(requests, &removed) == 0;
	requests_drop_questions(requests, removed.id, 0U);
	requests_told_forget(requests, removed.id);
	error = rf_children_forget(requests->sources.children, &removed, 1, secret);
	if (error != 0)
		rf_requests_result(requests, removed.id, RF_CHILDREN_FORGET_TOKEN, NULL);
	requests_refresh(requests);

	/* The registration is gone. */
	reply = mj_new(MJ_OBJECT);
	if (reply == NULL)
		return ENOMEM;
	return requests_reply(requests, request->client_id, request->op, request->request, reply);
}

/* Tells whether another registration keeps its password under the same label. */
static int
requests_shares_label(
	struct rf_requests *requests,
	const struct rf_registration *removed)
{
	const struct rf_servers *servers;
	char label[1024];
	char other[1024];
	size_t index;
	int error;
	int same;

	/* Without a label nothing is shared; the child erases nothing then either. */
	error = requests_password_label(removed, label, sizeof(label));
	if (error != 0)
		return 0;

	/* Any other registration with the same one. */
	servers = requests->sources.servers;
	for (index = 0; index < servers->count; index++) {
		error = requests_password_label(&servers->entries[index], other, sizeof(other));
		if (error != 0)
			continue;
		same = strcmp(label, other);
		if (same == 0)
			return 1;
	}

	return 0;
}

/* The label of a registration's password as its child makes it: the local account signs in without a user. */
static int
requests_password_label(
	const struct rf_registration *entry,
	char *label,
	size_t size)
{
	char subject[512];
	struct passwd *account;
	const char *user;

	user = "";
	account = getpwuid(getuid());
	if (account != NULL)
		user = account->pw_name;
	(void)snprintf(subject, sizeof(subject), "%s@%s", user, entry->place.host);
	return rf_registration_label(entry, RF_ASK_PASSWORD, subject, label, size);
}

/* CONNECT: starts the child, or has it try again. */
static int
requests_connect(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct rf_registration changed_entry;
	struct rf_registration *entry;
	struct requests_told *told;
	struct rf_child_view view;
	struct mj_value *reply;
	const char *id;
	const char *field;
	int guest;
	int changed;
	int off;
	int error;

	/* The registration. */
	error = requests_id(root, "id", &id);
	if (error != 0)
		return error;
	entry = rf_servers_find(requests->sources.servers, id);
	if (entry == NULL)
		return ENOENT;

	/* Signing in as a guest is kept in the registration. */
	guest = 0;
	(void)ol_json_boolean(root, "guest", &guest);
	changed = 0;
	if (guest != 0 && entry->guest == 0) {
		changed_entry = *entry;
		changed_entry.guest = 1;
		requests->scratch = *requests->sources.servers;
		error = rf_servers_put(&requests->scratch, &changed_entry, &field);
		if (error == EINVAL)
			return requests_reply_field(requests, request, error, "field", field, 0);
		if (error != 0)
			return error;
		error = requests_commit(requests);
		if (error != 0)
			return error;
		entry = rf_servers_find(requests->sources.servers, changed_entry.id);
		changed = 1;
	}

	/* A running child that knows the old choice ends first. */
	rf_children_view(requests->sources.children, entry->id, &view);
	off = strcmp(view.phase, "off");
	if (changed != 0 && off != 0) {
		requests->next_token++;
		(void)rf_children_disconnect(requests->sources.children, entry->id, "now", requests->next_token);
	}

	/* It is asked for again, so a failure is told again. */
	told = requests_told_of(requests, entry->id);
	if (told != NULL) {
		told->question = 0;
		told->failed = 0;
	}
	error = rf_children_start(requests->sources.children, entry, requests_answered(requests, entry->id));
	if (error != 0)
		return error;
	requests_refresh(requests);

	/* Only the start is told; the status tells the rest. */
	reply = mj_new(MJ_OBJECT);
	if (reply == NULL)
		return ENOMEM;
	return requests_reply(requests, request->client_id, request->op, request->request, reply);
}

/* DISCONNECT: the answer comes with the child's result. */
static int
requests_disconnect(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct requests_pending *pending;
	struct mj_value *reply;
	const char *id;
	const char *how;
	int ask;
	int now;
	int error;

	/* The registration and how. */
	error = requests_id(root, "id", &id);
	if (error != 0)
		return error;
	how = ol_json_text(root, "how");
	if (how == NULL)
		return EINVAL;
	ask = strcmp(how, "ask");
	now = strcmp(how, "now");
	if (ask != 0 && now != 0)
		return EINVAL;
	if (rf_servers_find(requests->sources.servers, id) == NULL)
		return ENOENT;

	/* The place of the waiting result. */
	pending = requests_pending_free(requests);
	if (pending == NULL)
		return EAGAIN;
	requests->next_token++;
	error = rf_children_disconnect(requests->sources.children, id, how, requests->next_token);

	/* One that does not run is disconnected already. */
	if (error == ENOTCONN) {
		reply = mj_new(MJ_OBJECT);
		if (reply == NULL)
			return ENOMEM;
		error = ol_json_set_integer(reply, "busy", 0);
		if (error == 0)
			error = ol_json_set_integer(reply, "pending", 0);
		if (error != 0) {
			mj_free(reply);
			return error;
		}
		requests_refresh(requests);
		return requests_reply(requests, request->client_id, request->op, request->request, reply);
	}
	if (error != 0)
		return error;

	memset(pending, 0, sizeof(*pending));
	pending->kind = REQUESTS_DISCONNECT;
	pending->token = requests->next_token;
	pending->client_id = request->client_id;
	pending->request = request->request;
	(void)snprintf(pending->slot, sizeof(pending->slot), "%s", id);

	/* Succeeded: the result answers. */
	return 0;
}

/* QUESTIONS: says whether the client answers, and lists what it may see. */
static int
requests_questions(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct requests_answerer *answerer;
	struct requests_answerer *free_one;
	const struct requests_question *question;
	struct mj_value *body;
	struct mj_value *array;
	const char *id;
	int answers;
	int fine;
	size_t index;
	int filtered;
	int error;

	/* Whether it answers, and for which. */
	answers = 0;
	(void)ol_json_boolean(root, "answers", &answers);
	id = ol_json_text(root, "id");
	if (id == NULL)
		id = "";
	if (id[0] != '\0') {
		fine = rf_servers_id_fine(id);
		if (fine == 0)
			return EINVAL;
	}

	/* The client's own entry, or a free one. */
	answerer = NULL;
	free_one = NULL;
	for (index = 0; index < REQUESTS_ANSWERERS_MOST; index++) {
		if (requests->answerers[index].used != 0 && requests->answerers[index].client_id == request->client_id)
			answerer = &requests->answerers[index];
		if (requests->answerers[index].used == 0 && free_one == NULL)
			free_one = &requests->answerers[index];
	}
	if (answers != 0 && answerer == NULL) {
		if (free_one == NULL)
			return EAGAIN;
		answerer = free_one;
	}
	if (answers != 0)
		requests_answerer_set(requests, answerer, request->client_id, id);
	else if (answerer != NULL)
		requests_answerer_set(requests, answerer, 0U, "");

	/* The questions: its own tests', and those of the registrations it named. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	array = mj_new(MJ_ARRAY);
	if (array == NULL || mj_attach(body, "questions", array) != 0) {
		mj_free(array);
		mj_free(body);
		return ENOMEM;
	}
	error = 0;
	for (index = 0; index < REQUESTS_QUESTIONS_MOST && error == 0; index++) {
		question = &requests->questions[index];
		if (question->used == 0)
			continue;
		if (question->test != 0 && question->owner != request->client_id)
			continue;
		filtered = id[0] != '\0' ? strcmp(question->slot, id) : 0;
		if (question->test == 0 && filtered != 0)
			continue;
		error = requests_questions_add(question, array);
	}
	if (error != 0) {
		mj_free(body);
		return error;
	}
	return requests_reply(requests, request->client_id, request->op, request->request, body);
}

/* Adds one question to the answer of QUESTIONS. */
static int
requests_questions_add(
	const struct requests_question *question,
	struct mj_value *array)
{
	struct mj_value *item;
	int error;

	item = mj_new(MJ_OBJECT);
	if (item == NULL)
		return ENOMEM;
	mj_append(array, item);
	error = ol_json_set_integer(item, "number", (int64_t)question->number);
	if (error == 0)
		error = ol_json_set_text(item, "id", question->test != 0 ? "" : question->slot);
	if (error == 0)
		error = ol_json_set_text(item, "name", question->name);
	if (error == 0)
		error = ol_json_set_text(item, "kind", question->kind);
	if (error == 0)
		error = ol_json_set_text(item, "subject", question->subject);
	if (error == 0)
		error = ol_json_set_text(item, "detail", question->detail);
	if (error == 0)
		error = ol_json_set_boolean(item, "again", question->again);
	if (error == 0)
		error = ol_json_set_boolean(item, "echo", question->echo);
	if (error == 0)
		error = ol_json_set_boolean(item, "remember", question->remember);

	/* 0 or what failed. */
	return error;
}

/* ANSWER: hands an answer to the child that asked. */
static int
requests_answer(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct requests_question *question;
	struct mj_value *reply;
	const char *action;
	int64_t number;
	size_t index;
	int answer;
	int cancel;
	int error;

	/* The question, which a test's asker alone may answer. */
	number = 0;
	error = ol_json_integer(root, "number", &number);
	if (error != 0)
		return EINVAL;
	action = ol_json_text(root, "action");
	if (action == NULL)
		return EINVAL;
	answer = strcmp(action, "answer");
	cancel = strcmp(action, "cancel");
	if (answer != 0 && cancel != 0)
		return EINVAL;
	question = NULL;
	for (index = 0; index < REQUESTS_QUESTIONS_MOST && question == NULL; index++) {
		if (requests->questions[index].used != 0 && (int64_t)requests->questions[index].number == number)
			question = &requests->questions[index];
	}
	if (question == NULL || (question->test != 0 && question->owner != request->client_id))
		return ENOENT;

	/* To the child; then the question is over. */
	error = requests_answer_send(requests, question, action, root);
	if (error != 0)
		return error;
	question->used = 0;
	requests_changed_questions(requests, question->test != 0 ? RF_QUESTIONS_OF_TESTS : question->slot);

	reply = mj_new(MJ_OBJECT);
	if (reply == NULL)
		return ENOMEM;
	return requests_reply(requests, request->client_id, request->op, request->request, reply);
}

/* Sends ANSWER to a child; the copy of the secret in the message is wiped. */
static int
requests_answer_send(
	struct rf_requests *requests,
	const struct requests_question *question,
	const char *action,
	struct mj_value *root)
{
	struct mj_value *body;
	const char *user;
	const char *secret;
	int yes;
	int remember;
	int error;

	/* What the client answered. */
	user = ol_json_text(root, "user");
	secret = ol_json_text(root, "secret");
	yes = 0;
	remember = 0;
	(void)ol_json_boolean(root, "yes", &yes);
	(void)ol_json_boolean(root, "remember", &remember);

	/* The same under the child's own number. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	error = ol_json_set_integer(body, "number", (int64_t)question->child_number);
	if (error == 0)
		error = ol_json_set_text(body, "action", action);
	if (error == 0)
		error = ol_json_set_boolean(body, "yes", yes);
	if (error == 0 && user != NULL)
		error = ol_json_set_text(body, "user", user);
	if (error == 0 && secret != NULL)
		error = ol_json_set_text(body, "secret", secret);
	if (error == 0)
		error = ol_json_set_boolean(body, "remember", remember);
	if (error == 0)
		error = rf_children_send(requests->sources.children, question->slot, RF_WIRE_ANSWER, body, 1);
	requests_wipe_secrets(body);
	mj_free(body);

	/* 0 or what failed. */
	return error;
}

/* TEST: one connection of a registration that is not kept; the answer comes with its result. */
static int
requests_test(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	struct mj_value *root)
{
	struct requests_pending *pending;
	struct rf_registration entry;
	struct mj_value *server;
	const char *field;
	int error;

	/* The registration to try, which keeps the rules of a kept one. */
	server = ol_json_object(root, "server");
	if (server == NULL)
		return EINVAL;
	error = rf_registration_from_json(server, &entry);
	if (error != 0)
		return EINVAL;
	error = rf_registration_check(&entry, &field);
	if (error != 0)
		return requests_reply_field(requests, request, error, "field", field, 0);

	/* Its child. */
	pending = requests_pending_free(requests);
	if (pending == NULL)
		return EAGAIN;
	requests->next_token++;
	error = rf_children_try(requests->sources.children, &entry, requests->next_token);
	if (error != 0)
		return error;
	memset(pending, 0, sizeof(*pending));
	pending->kind = REQUESTS_TEST;
	pending->token = requests->next_token;
	pending->client_id = request->client_id;
	pending->request = request->request;
	rf_children_test_id(pending->token, pending->slot);
	(void)snprintf(pending->name, sizeof(pending->name), "%s", entry.name);

	/* Succeeded: the result answers. */
	return 0;
}

/* Gives a test's shared folders, when its child listed them, on to the answer.  0 or an errno. */
static int
requests_copy_shares(
	struct mj_value *from,
	struct mj_value *to)
{
	struct mj_value *list;
	struct mj_value *array;
	struct mj_value *item;
	struct mj_value *copy;
	const char *name;
	const char *note;
	size_t count;
	int more;
	int error;

	list = ol_json_array(from, "shares");
	if (list == NULL)
		return 0;
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(to, "shares", array);
	if (error != 0) {
		mj_free(array);
		return ENOMEM;
	}

	/* Only objects with a name and a note, as many as a child gives. */
	count = 0;
	for (item = list->child; item != NULL && count < REQUESTS_SHARES_MOST; item = item->next) {
		if (item->type != MJ_OBJECT)
			continue;
		name = ol_json_text(item, "name");
		note = ol_json_text(item, "note");
		if (name == NULL || note == NULL)
			continue;
		copy = mj_new(MJ_OBJECT);
		if (copy == NULL)
			return ENOMEM;
		mj_append(array, copy);
		error = ol_json_set_text(copy, "name", name);
		if (error == 0)
			error = ol_json_set_text(copy, "note", note);
		if (error != 0)
			return error;
		count++;
	}

	more = 0;
	error = ol_json_boolean(from, "more", &more);
	if (error == 0 && more != 0)
		return ol_json_set_boolean(to, "more", 1);

	/* Succeeded. */
	return 0;
}

/* Writes the changed copy of the list, then takes it as the list. */
static int
requests_commit(
	struct rf_requests *requests)
{
	int error;

	/* The file first: a list that was not written is not kept. */
	error = rf_servers_save(requests->sources.config, &requests->scratch);
	if (error != 0)
		return error;
	*requests->sources.servers = requests->scratch;

	/* A registration keeps the parent. */
	if (requests->sources.servers->count != 0U && requests->calls.hold != NULL)
		requests->calls.hold(requests->calls.context);

	/* Succeeded. */
	return 0;
}

/* Sends the answer of a request and frees its body. */
static int
requests_reply(
	struct rf_requests *requests,
	uint64_t client_id,
	unsigned op,
	uint32_t request,
	struct mj_value *body)
{
	char *text;
	size_t length;
	int error;

	/* The text of the body. */
	text = NULL;
	length = 0U;
	error = ol_json_write(body, &text, &length);
	mj_free(body);
	if (error != 0)
		return error;

	/* A client that went no longer waits. */
	(void)ol_control_server_reply(requests->sources.control, client_id, op, request, text, length);
	free(text);

	/* Succeeded: the request is answered. */
	return 0;
}

/* Answers with an errno and one more field: a text, or a number when field is NULL. */
static int
requests_reply_field(
	struct rf_requests *requests,
	const struct ol_control_request *request,
	int error,
	const char *key,
	const char *field,
	int64_t number)
{
	struct mj_value *body;
	int made;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return error;
	made = ol_json_set_integer(body, "error", (int64_t)error);
	if (made == 0 && field != NULL)
		made = ol_json_set_text(body, key, field);
	if (made == 0 && field == NULL)
		made = ol_json_set_integer(body, key, number);
	if (made != 0) {
		mj_free(body);
		return error;
	}
	return requests_reply(requests, request->client_id, OL_OP_RESULT, request->request, body);
}

/* A free place for a waiting result, or NULL. */
static struct requests_pending *
requests_pending_free(
	struct rf_requests *requests)
{
	size_t index;

	for (index = 0; index < REQUESTS_PENDING_MOST; index++) {
		if (requests->pending[index].kind == 0)
			return &requests->pending[index];
	}
	return NULL;
}

/* Tells whether a client answers the questions of a registration. */
static int
requests_answered(
	const struct rf_requests *requests,
	const char *id)
{
	const struct requests_answerer *answerer;
	size_t index;
	int same;

	for (index = 0; index < REQUESTS_ANSWERERS_MOST; index++) {
		answerer = &requests->answerers[index];
		if (answerer->used == 0)
			continue;
		if (answerer->id[0] == '\0')
			return 1;
		same = strcmp(answerer->id, id);
		if (same == 0)
			return 1;
	}
	return 0;
}

/* Notes which registrations are answered now. */
static void
requests_answered_all(
	const struct rf_requests *requests,
	int answered[RF_SERVERS_MOST])
{
	size_t index;

	for (index = 0; index < requests->sources.servers->count; index++)
		answered[index] = requests_answered(requests, requests->sources.servers->entries[index].id);
}

/* Tells each child whose registration is now answered, or no longer is. */
static void
requests_answered_tell(
	struct rf_requests *requests,
	const int before[RF_SERVERS_MOST])
{
	const struct rf_registration *entry;
	struct mj_value *body;
	size_t index;
	int now;
	int error;

	for (index = 0; index < requests->sources.servers->count; index++) {
		entry = &requests->sources.servers->entries[index];
		now = requests_answered(requests, entry->id);
		if (now == before[index])
			continue;
		body = mj_new(MJ_OBJECT);
		if (body == NULL)
			return;
		error = ol_json_set_boolean(body, "on", now);
		if (error == 0)
			(void)rf_children_send(requests->sources.children, entry->id, RF_WIRE_ANSWERS, body, 0);
		mj_free(body);
	}
}

/* Sets or, with client 0, clears an answerer, and tells the children. */
static void
requests_answerer_set(
	struct rf_requests *requests,
	struct requests_answerer *answerer,
	uint64_t client_id,
	const char *id)
{
	int before[RF_SERVERS_MOST];

	requests_answered_all(requests, before);
	answerer->used = client_id != 0U;
	answerer->client_id = client_id;
	(void)snprintf(answerer->id, sizeof(answerer->id), "%s", id);
	requests_answered_tell(requests, before);
}

/* Drops the questions of a child: all of them with number 0. */
static void
requests_drop_questions(
	struct rf_requests *requests,
	const char *slot,
	uint32_t child_number)
{
	struct requests_question *question;
	char account[RF_SERVER_ID_SIZE];
	size_t index;
	int dropped;
	int test;
	int same;

	dropped = 0;
	test = 0;
	for (index = 0; index < REQUESTS_QUESTIONS_MOST; index++) {
		question = &requests->questions[index];
		if (question->used == 0)
			continue;
		same = strcmp(question->slot, slot);
		if (same != 0)
			continue;
		if (child_number != 0U && question->child_number != child_number)
			continue;
		test = question->test;
		question->used = 0;
		dropped = 1;
	}

	/* The watchers read the questions again. */
	if (dropped == 0)
		return;
	(void)snprintf(account, sizeof(account), "%s", test != 0 ? RF_QUESTIONS_OF_TESTS : slot);
	requests_changed_questions(requests, account);
}

/* Has the watchers read the status and the questions again. */
static void
requests_changed_questions(
	struct rf_requests *requests,
	const char *account)
{
	requests_refresh(requests);
	ol_control_server_notify_status(requests->sources.control);
	requests->serial++;
	ol_control_server_notify_store(requests->sources.control, account, requests->serial);
}

/* Builds the status of every registration; a change is told to the watchers. */
static void
requests_refresh(
	struct rf_requests *requests)
{
	struct ol_status_account accounts[RF_SERVERS_MOST];
	const struct rf_servers *servers;
	struct rf_child_view view;
	char *status;
	size_t length;
	size_t index;
	int same;
	int error;

	/* One row for each registration. */
	servers = requests->sources.servers;
	memset(accounts, 0, sizeof(accounts));
	for (index = 0; index < servers->count; index++) {
		rf_children_view(requests->sources.children, servers->entries[index].id, &view);
		(void)snprintf(accounts[index].id, sizeof(accounts[index].id), "%s", servers->entries[index].id);
		(void)snprintf(accounts[index].phase, sizeof(accounts[index].phase), "%s", view.phase);
		(void)snprintf(accounts[index].error, sizeof(accounts[index].error), "%s", view.error);
		accounts[index].pending = view.pending;
		accounts[index].blocked = view.blocked;
		accounts[index].total = -1;
	}
	status = NULL;
	length = 0U;
	error = ol_status_to_json("remote", accounts, servers->count, &status, &length);
	if (error != 0)
		return;

	/* Only a change is kept and told. */
	if (requests->status != NULL && length == requests->status_length) {
		same = memcmp(status, requests->status, length);
		if (same == 0) {
			free(status);
			return;
		}
	}
	free(requests->status);
	requests->status = status;
	requests->status_length = length;
	ol_control_server_notify_status(requests->sources.control);
}

/* What a registration has been told of; NULL when the table is full. */
static struct requests_told *
requests_told_of(
	struct rf_requests *requests,
	const char *id)
{
	struct requests_told *free_one;
	size_t index;
	int same;

	free_one = NULL;
	for (index = 0; index < RF_SERVERS_MOST; index++) {
		if (requests->told[index].id[0] == '\0') {
			if (free_one == NULL)
				free_one = &requests->told[index];
			continue;
		}
		same = strcmp(requests->told[index].id, id);
		if (same == 0)
			return &requests->told[index];
	}
	if (free_one != NULL)
		(void)snprintf(free_one->id, sizeof(free_one->id), "%s", id);
	return free_one;
}

/* A removed registration's notes go. */
static void
requests_told_forget(
	struct rf_requests *requests,
	const char *id)
{
	size_t index;
	int same;

	for (index = 0; index < RF_SERVERS_MOST; index++) {
		same = strcmp(requests->told[index].id, id);
		if (same == 0)
			memset(&requests->told[index], 0, sizeof(requests->told[index]));
	}
}

/* Shows a notification, cut to what the desktop takes. */
static void
requests_notify(
	struct rf_requests *requests,
	const char *title,
	const char *body)
{
	char short_title[REQUESTS_TITLE_SIZE];
	char short_body[REQUESTS_BODY_SIZE];

	if (requests->calls.notify == NULL)
		return;
	requests_cut(short_title, sizeof(short_title), title);
	requests_cut(short_body, sizeof(short_body), body);
	requests->calls.notify(requests->calls.context, short_title, short_body);
}

/* Gives a notification's words in the user's language, the English without a translator. */
static const char *
requests_words(
	const struct rf_requests *requests,
	const char *english)
{
	const char *words;

	/* Without a translator the English stands. */
	if (requests->calls.words == NULL)
		return english;

	/* The translator's words stand until the next notification is made. */
	words = requests->calls.words(requests->calls.context, english);

	/* Succeeded: the words of the user's language. */
	return words;
}

/* Copies text, cut between characters when it does not fit. */
static void
requests_cut(
	char *out,
	size_t size,
	const char *text)
{
	size_t length;

	length = strlen(text);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(out, text, length);
	out[length] = '\0';
}

/* Wipes every text kept under "secret" in a tree. */
static void
requests_wipe_secrets(
	struct mj_value *value)
{
	struct mj_value *child;
	int same;

	if (value == NULL)
		return;
	for (child = value->child; child != NULL; child = child->next) {
		same = child->key != NULL ? strcmp(child->key, "secret") : 1;
		if (same == 0 && child->text != NULL)
			explicit_bzero(child->text, strlen(child->text));
		requests_wipe_secrets(child);
	}
}

/* Reads a registration's id out of a request. */
static int
requests_id(
	struct mj_value *root,
	const char *key,
	const char **id)
{
	const char *text;
	int fine;

	text = ol_json_text(root, key);
	if (text == NULL)
		return EINVAL;
	fine = rf_servers_id_fine(text);
	if (fine == 0)
		return EINVAL;
	*id = text;
	return 0;
}
