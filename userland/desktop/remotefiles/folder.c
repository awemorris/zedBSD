/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The folders of folder.h.  One lock guards the tree of names, the lists and
 * attributes kept on its nodes, the questions under way and who waits for them.
 * Nothing of a backend and no answer is called with it held.
 *
 * A question to the server (a "look" at one name or a "list" of a folder) is
 * asked once however many wait for it; its answer goes into the cache, and
 * everybody who waited is answered from the cache.  A thread of its own, the
 * clock, answers ETIMEDOUT to who waited too long, or to everybody while the
 * server is silent, and drops the lists that are too old.
 *
 * A node with open files keeps the version they read.  A later answer that
 * tells another version of that name takes the node out of the tree and gives
 * the name a new one, so that the open files keep what they have.
 */

#include "userland/desktop/remotefiles/folder.h"

#include "userland/desktop/remotefiles/names.h"
#include "userland/desktop/remotefiles/node.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long the worker waits for a connection for a look and for a list. */
#define FOLDERS_LOOK_ENTER_MS	30000
#define FOLDERS_LIST_ENTER_MS	60000

/* How long the backend may take to list a folder. */
#define FOLDERS_LIST_CALL_MS	120000

/* The time one link may take to follow, and the links of one list together. */
#define FOLDERS_LINK_MS		2000
#define FOLDERS_LINKS_MS	5000

/* How long a list's word about a link may stand in for following it again. */
#define FOLDERS_REUSE_MS	60000

/* The most folders reached through links above a folder that may still be one. */
#define FOLDERS_LINK_DEPTH	4

/* The most names one list may have. */
#define FOLDERS_ENTRIES_MOST	1000000

/* How often a long list tells the server's keeper that it hears the server. */
#define FOLDERS_HEARD_EVERY	64

/* How many names are put into the tree before the lock is let go of for a moment. */
#define FOLDERS_ADD_CHUNK	4096

/* How often a question is asked again when the connection ended or the folder moved. */
#define FOLDERS_TRIES		3

/* The most ancestors whose identity a link is compared with. */
#define FOLDERS_IDS_MOST	64

/* What the cache knows of one name. */
enum folders_known {
	FOLDERS_MISS,		/* nothing fresh: ask */
	FOLDERS_HIT,		/* the name and its attributes */
	FOLDERS_ABSENT		/* a fresh list does not have the name */
};

/* One name of a list. */
struct rf_entry {
	const char *name;	/* into the list's text */
	size_t offset;		/* of the name in the text, while the list is collected */
	struct rf_info info;	/* what is shown: a link as what it leads to */
	struct timespec link_modified;
	int link;		/* the name is a link */
	int known;		/* 0: only the kind is, and maybe not right */
};

/*
 * One folder's list as it was told; never changed once made but for its ends.
 * The folder's facts and each answer being made hold it.
 */
struct rf_names {
	unsigned holders;
	int64_t began_ms;
	int64_t until_ms;		/* for a name's attributes */
	int64_t fresh_until_ms;		/* for OPENDIR */
	size_t count;
	struct rf_entry *entries;	/* by strcmp of the names */
	char *text;
	int links;			/* some name is a link */
};

/*
 * What was told of one node outside a list; node->data.  It lives as long as
 * its node.
 */
struct rf_facts {
	struct rf_folders *folders;
	struct rf_info info;		/* what is shown */
	int told;			/* info is filled */
	int64_t began_ms;		/* when the call that told it began */
	int64_t until_ms;		/* good until */
	int link;			/* the name is a link */
	struct rf_names *names;		/* a folder's list, or NULL */
	struct rf_facts *list_next;	/* the facts with a list */
	struct rf_facts *list_previous;
	const struct rf_version *held;	/* the version of the files open on it, or NULL */
	unsigned holds;			/* the opens that hold it */
	int64_t held_ms;		/* when the version was taken */
	struct rf_node *node;		/* the node, while held or pinned */
	struct rf_facts *held_next;	/* the facts that are held */
	unsigned pinned;		/* the changes not sent that hold it */
	struct rf_info kept;		/* what a pinned node is shown as while the server cannot be asked or does not have it */
	struct rf_facts *pinned_next;	/* the facts that are pinned */
	int wrote;			/* what follows is filled */
	struct rf_version wrote_version;	/* the version our own writing made */
	struct timespec wrote_modified;	/* the times shown for that version */
	struct timespec wrote_changed;
};

/* What somebody waits for. */
enum folders_waiter_kind {
	FOLDERS_WAITER_LOOK,
	FOLDERS_WAITER_ATTR,
	FOLDERS_WAITER_LIST
};

/* One who waits for an answer; freed once answered. */
struct rf_waiter {
	enum folders_waiter_kind kind;
	uint64_t number;		/* LOOK and LIST: the folder; ATTR: the node */
	char name[RF_NAME_MOST + 1];	/* LOOK and ATTR: the name in the folder */
	int64_t deadline_ms;
	int64_t since_ms;		/* what was told before this does not count; 0: anything */
	rf_look_done *looked;
	rf_list_done *listed;
	void *context;
	int error;			/* the answer, once settled */
	struct rf_shown shown;
	struct rf_waiter *next;
};

/* What is asked of the server. */
enum folders_asking_kind {
	FOLDERS_ASK_LOOK,
	FOLDERS_ASK_LIST
};

/* One question under way; in the list of the folders until it is answered. */
struct rf_asking {
	struct rf_job job;		/* first: the job is the question */
	struct rf_folders *folders;
	enum folders_asking_kind kind;
	uint64_t folder;		/* 0: the look at the top */
	char name[RF_NAME_MOST + 1];	/* LOOK only */
	struct rf_waiter *waiters;
	struct rf_asking *next;
};

/* A list answered from the cache, made on a worker. */
struct rf_answering {
	struct rf_job job;		/* first: the job is the answer */
	struct rf_folders *folders;
	uint64_t folder;
	struct rf_names *names;		/* held */
	struct rf_waiter *waiter;
};

/* The folders above a name, as a link's target must not lead back to them. */
struct folders_chain {
	int links;			/* how many of them were reached through a link */
	uint64_t ids[FOLDERS_IDS_MOST];	/* the identities the server told */
	size_t count;
	int top_known;			/* the top's identity is among them */
};

/* What one question found, before it goes into the cache. */
struct folders_result {
	int error;			/* 0, or the errno */
	int ours;			/* the errno is the framework's, shown as it is */
	struct rf_info info;		/* a look's */
	int link;			/* a look's name is a link */
	struct rf_names *names;		/* a list's */
};

/* A list being collected from the backend. */
struct folders_collect {
	struct rf_server *server;
	char *text;
	size_t text_used;
	size_t text_room;
	struct rf_entry *entries;
	size_t count;
	size_t room;
	size_t skipped;			/* names that cannot be shown */
	uint32_t name_max;
};

/*
 * The names of one mount.  lock guards everything below it; clock_wake is
 * signalled when somebody waits, a call starts or a list is stored.
 */
struct rf_folders {
	struct rf_folders_options options;
	uint64_t top;			/* the top's number */
	pthread_mutex_t lock;
	pthread_cond_t clock_wake;
	pthread_t clock;
	int halted;			/* everybody is answered ECANCELED */
	struct rf_tree *tree;
	struct rf_asking *askings;
	struct rf_facts *lists;		/* the facts that hold a list */
	struct rf_facts *held;		/* the facts of the nodes with open files */
	struct rf_facts *pinned;	/* the facts of the nodes with changes not sent */
};

static int64_t folders_now_ms(void);
static int folders_make_wake(pthread_cond_t *wake);
static void folders_release(void *data);
static void folders_names_release(struct rf_names *names);
static struct rf_entry *folders_names_find(const struct rf_names *names, const char *name);
static int folders_entry_compare(const void *left, const void *right);
static struct rf_facts *folders_facts(struct rf_folders *folders, struct rf_node *node);
static void folders_set_names(struct rf_folders *folders, struct rf_facts *facts, struct rf_names *names);
static struct rf_node *folders_node(struct rf_folders *folders, uint64_t number);
static void folders_expire_folder(struct rf_node *folder);
static void folders_note_link(struct rf_folders *folders, struct rf_node *node, int link);
static void folders_unhold(struct rf_folders *folders, struct rf_facts *facts);
static void folders_unpin_facts(struct rf_folders *folders, struct rf_facts *facts);
static void folders_info_of(struct rf_node *node, struct rf_info *info);
static int folders_pinned_below(const struct rf_folders *folders, const struct rf_node *node);
static int folders_request_kept(struct rf_folders *folders, struct rf_waiter *waiter);
static void folders_drop_gone(struct rf_folders *folders, struct rf_node *node);
static void folders_renew(struct rf_folders *folders, struct rf_node *node, const struct rf_info *info, int64_t began_ms);
static void folders_renew_listed(struct rf_folders *folders, const struct rf_node *folder, const struct rf_names *names);
static enum folders_known folders_cache(struct rf_folders *folders, struct rf_node *folder, const char *name, int64_t now_ms, int any, int64_t since_ms, struct rf_entry *found);
static int folders_show(struct rf_folders *folders, struct rf_node *folder, const char *name, const struct rf_entry *found, struct rf_shown *shown);
static int folders_request(struct rf_folders *folders, struct rf_waiter *waiter);
static int folders_request_list(struct rf_folders *folders, struct rf_waiter *waiter, struct rf_node *folder, int connected);
static int folders_ask(struct rf_folders *folders, enum folders_asking_kind kind, uint64_t folder, const char *name, struct rf_waiter *waiter);
static int folders_again(struct rf_folders *folders, struct rf_waiter *waiter);
static void folders_answer(struct rf_waiter *waiters);
static void folders_start(struct rf_folders *folders, struct rf_waiter *waiter);
static struct rf_waiter *folders_waiter(struct rf_folders *folders, enum folders_waiter_kind kind, uint64_t number, int64_t wait_ms, void *context);
static void folders_ask_run(struct rf_job *job);
static void folders_answering_run(struct rf_job *job);
static void folders_answer_list(struct rf_folders *folders, uint64_t number, struct rf_names *names, struct rf_waiter *waiters);
static int folders_moved(struct rf_folders *folders, const struct rf_asking *asking, const char *path);
static int folders_prepare(struct rf_folders *folders, const struct rf_asking *asking, char *path, size_t size, struct folders_chain *chain, struct rf_names **old);
static void folders_make_chain(struct rf_folders *folders, struct rf_node *folder, struct folders_chain *chain);
static void folders_call(struct rf_asking *asking, const char *path, struct folders_chain *chain, const struct rf_names *old, struct folders_result *result);
static int folders_look_backend(struct rf_turn *turn, const struct rf_backend *backend, const char *path, struct folders_chain *chain, struct folders_result *result);
static int folders_list_backend(struct rf_asking *asking, struct rf_turn *turn, const char *path, struct folders_chain *chain, const struct rf_names *old, int64_t began_ms, struct folders_result *result);
static int folders_each(void *context, const char *name, const struct rf_info *info);
static int folders_resolve_entry(struct rf_turn *turn, const struct rf_backend *backend, const char *folder, struct rf_entry *entry, struct folders_chain *chain, const struct rf_names *old, int64_t began_ms, int64_t deadline_ms);
static int folders_follow(struct rf_turn *turn, const struct rf_backend *backend, const char *path, const struct rf_info *own, struct folders_chain *chain, int64_t deadline_ms, struct rf_info *shown, int *known);
static int folders_leads_back(struct rf_turn *turn, const struct rf_backend *backend, const char *path, const struct rf_info *target, struct folders_chain *chain, int64_t deadline_ms, int *back);
static int folders_text_leads_back(const char *path, const char *target);
static void folders_broken(const struct rf_info *own, struct rf_info *shown);
static int folders_store(struct rf_folders *folders, const struct rf_asking *asking, struct folders_result *result, int64_t began_ms);
static void folders_store_error(struct rf_folders *folders, const struct rf_asking *asking, int error);
static void folders_unlink_asking(struct rf_folders *folders, struct rf_asking *asking);
static void *folders_clock(void *argument);
static int64_t folders_clock_lists(struct rf_folders *folders, int64_t now_ms);
static int64_t folders_clock_waiters(struct rf_folders *folders, int64_t now_ms, int silent, struct rf_waiter **expired);

/*
 * Fills the options with the usual numbers and nothing else.
 */
void
rf_folders_defaults(
	struct rf_folders_options *options)
{
	memset(options, 0, sizeof(*options));
	options->most = 200000;
	options->life_ms = 3000;
	options->fresh_ms = 1000;
	options->look_ms = 10000;
	options->list_ms = 25000;
}

/*
 * Makes the folders of one mount, holding only the top.
 */
int
rf_folders_open(
	const struct rf_folders_options *options,
	struct rf_folders **folders)
{
	struct rf_folders *made;
	struct rf_node *top;
	int error;

	/* The folders need somebody to ask and somebody to do the asking. */
	if (options->server == NULL || options->work == NULL)
		return EINVAL;

	/* Makes the folders and their tree. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the options and makes the tree the facts hang on. */
	made->options = *options;
	error = rf_tree_open(options->boot_seconds, options->most, folders_release, &made->tree);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The top's number never changes. */
	top = rf_tree_top(made->tree);
	made->top = top->number;

	/* Makes the lock. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		rf_tree_close(made->tree);
		free(made);
		return error;
	}

	/* Makes the condition of the clock. */
	error = folders_make_wake(&made->clock_wake);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		rf_tree_close(made->tree);
		free(made);
		return error;
	}

	/* Starts the clock. */
	error = pthread_create(&made->clock, NULL, folders_clock, made);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->clock_wake);
		(void)pthread_mutex_destroy(&made->lock);
		rf_tree_close(made->tree);
		free(made);
		return error;
	}

	*folders = made;

	/* Succeeded: the folders answer from now on. */
	return 0;
}

/*
 * Answers everybody who waits with ECANCELED, now and from now on.
 */
void
rf_folders_halt(
	struct rf_folders *folders)
{
	struct rf_asking *asking;
	struct rf_waiter *waiter;
	struct rf_waiter *next;
	struct rf_waiter *waiting;

	(void)pthread_mutex_lock(&folders->lock);

	/* Takes everybody who waits off the questions; the questions run on. */
	folders->halted = 1;
	waiting = NULL;
	for (asking = folders->askings; asking != NULL; asking = asking->next) {
		for (waiter = asking->waiters; waiter != NULL; waiter = next) {
			next = waiter->next;
			waiter->error = ECANCELED;
			waiter->next = waiting;
			waiting = waiter;
		}

		asking->waiters = NULL;
	}

	(void)pthread_cond_signal(&folders->clock_wake);

	(void)pthread_mutex_unlock(&folders->lock);

	/* Answers them without the lock. */
	folders_answer(waiting);
}

/*
 * Frees the folders, after the workers are gone.
 */
void
rf_folders_close(
	struct rf_folders *folders)
{
	/* Ends the clock. */
	(void)pthread_mutex_lock(&folders->lock);

	folders->halted = 1;
	(void)pthread_cond_signal(&folders->clock_wake);

	(void)pthread_mutex_unlock(&folders->lock);

	(void)pthread_join(folders->clock, NULL);

	/* The tree frees what was told of each node. */
	rf_tree_close(folders->tree);
	(void)pthread_cond_destroy(&folders->clock_wake);
	(void)pthread_mutex_destroy(&folders->lock);
	free(folders);
}

/*
 * Gives the number of the top.
 */
uint64_t
rf_folders_top(
	const struct rf_folders *folders)
{
	/* The number is set once, before anybody can ask. */
	return folders->top;
}

/*
 * Answers what a name in a folder is.
 */
void
rf_folders_look(
	struct rf_folders *folders,
	uint64_t folder,
	const char *name,
	rf_look_done *done,
	void *context)
{
	struct rf_waiter *waiter;
	size_t length;

	/* A name longer than any is not copied at all. */
	length = strlen(name);
	if (length > RF_NAME_MOST) {
		done(context, ENAMETOOLONG, NULL);
		return;
	}

	/* Makes who waits for the answer. */
	waiter = folders_waiter(folders, FOLDERS_WAITER_LOOK, folder, folders->options.look_ms, context);
	if (waiter == NULL) {
		done(context, EIO, NULL);
		return;
	}

	waiter->looked = done;
	memcpy(waiter->name, name, length + 1);
	folders_start(folders, waiter);
}

/*
 * Answers what a node is.
 */
void
rf_folders_attr(
	struct rf_folders *folders,
	uint64_t number,
	rf_look_done *done,
	void *context)
{
	struct rf_waiter *waiter;

	/* Makes who waits for the answer. */
	waiter = folders_waiter(folders, FOLDERS_WAITER_ATTR, number, folders->options.look_ms, context);
	if (waiter == NULL) {
		done(context, EIO, NULL);
		return;
	}

	waiter->looked = done;
	folders_start(folders, waiter);
}

/*
 * Answers the names of a folder.
 */
void
rf_folders_list(
	struct rf_folders *folders,
	uint64_t number,
	rf_list_done *done,
	void *context)
{
	struct rf_waiter *waiter;

	/* Makes who waits for the answer. */
	waiter = folders_waiter(folders, FOLDERS_WAITER_LIST, number, folders->options.list_ms, context);
	if (waiter == NULL) {
		done(context, EIO, NULL, 0);
		return;
	}

	waiter->listed = done;
	folders_start(folders, waiter);
}

/*
 * Answers what a node is from what the server told a moment ago at most, which
 * an open needs to see what another client changed.
 */
void
rf_folders_fresh(
	struct rf_folders *folders,
	uint64_t number,
	rf_look_done *done,
	void *context)
{
	struct rf_waiter *waiter;
	int64_t now_ms;

	/* Makes who waits for the answer. */
	waiter = folders_waiter(folders, FOLDERS_WAITER_ATTR, number, folders->options.look_ms, context);
	if (waiter == NULL) {
		done(context, EIO, NULL);
		return;
	}

	/* Only what was told within the freshness of a list counts. */
	now_ms = folders_now_ms();
	waiter->since_ms = now_ms - folders->options.fresh_ms;
	waiter->looked = done;
	folders_start(folders, waiter);
}

/*
 * Keeps a file's node while programs have it open, with the version they read,
 * and gives the file's path.
 */
int
rf_folders_hold(
	struct rf_folders *folders,
	uint64_t number,
	const struct rf_version *version,
	char **path)
{
	struct rf_version *copy;
	struct rf_node *node;
	struct rf_facts *facts;
	char above[RF_PATH_MOST + 1];
	char *made;
	int written;
	int error;

	/* Keeps the version before the lock is taken. */
	copy = malloc(sizeof(*copy));
	if (copy == NULL)
		return EIO;

	*copy = *version;

	(void)pthread_mutex_lock(&folders->lock);

	/* Only a file that is still in the tree can be opened. */
	error = 0;
	made = NULL;
	facts = NULL;
	node = folders_node(folders, number);
	if (node == NULL || node->kind != RF_KIND_FILE)
		error = ESTALE;

	/* The path by which the server knows it. */
	if (error == 0) {
		written = rf_tree_path(folders->tree, node, above, sizeof(above));
		if (written != 0)
			error = ESTALE;
	}

	/* A copy of the path for the caller. */
	if (error == 0) {
		made = strdup(above);
		if (made == NULL)
			error = EIO;
	}

	/* The facts that keep the version. */
	if (error == 0) {
		facts = folders_facts(folders, node);
		if (facts == NULL)
			error = EIO;
	}

	/* The newest open's version is the one that names are compared with. */
	if (error == 0) {
		if (facts->held == NULL) {
			facts->held_next = folders->held;
			folders->held = facts;
		}

		free((void *)facts->held);
		facts->held = copy;
		facts->node = node;
		facts->held_ms = folders_now_ms();
		facts->holds++;
		node->uses++;
	}

	(void)pthread_mutex_unlock(&folders->lock);

	/* A failure keeps nothing. */
	if (error != 0) {
		free(made);
		free(copy);
		return error;
	}

	*path = made;

	/* Succeeded: the node stays until it is let go of. */
	return 0;
}

/*
 * Gives back a hold of rf_folders_hold.
 */
void
rf_folders_let(
	struct rf_folders *folders,
	uint64_t number)
{
	struct rf_node *node;
	struct rf_facts *facts;
	int error;

	(void)pthread_mutex_lock(&folders->lock);

	/* A node taken out of the tree is still found by its number while held. */
	facts = NULL;
	error = rf_tree_find(folders->tree, number, &node);
	if (error == 0)
		facts = node->data;

	/* The last open that lets go forgets the version. */
	if (facts != NULL && facts->holds > 0U) {
		facts->holds--;
		node->uses--;
		if (facts->holds == 0U)
			folders_unhold(folders, facts);
	}

	/* A node nothing holds any more may go now. */
	rf_tree_settle(folders->tree);

	(void)pthread_mutex_unlock(&folders->lock);
}

/*
 * Keeps a file's node while it has changes that were not sent.
 */
int
rf_folders_pin(
	struct rf_folders *folders,
	uint64_t number)
{
	struct rf_node *node;
	struct rf_facts *facts;
	int error;

	(void)pthread_mutex_lock(&folders->lock);

	/* Only a file that is still in the tree can be written. */
	error = 0;
	facts = NULL;
	node = folders_node(folders, number);
	if (node == NULL || node->kind != RF_KIND_FILE)
		error = ESTALE;

	/* The facts that keep the pin. */
	if (error == 0) {
		facts = folders_facts(folders, node);
		if (facts == NULL)
			error = EIO;
	}

	/* The first pin keeps what the node is shown as and puts it on the list. */
	if (error == 0) {
		if (facts->pinned == 0U) {
			facts->node = node;
			folders_info_of(node, &facts->kept);
			facts->pinned_next = folders->pinned;
			folders->pinned = facts;
		}

		facts->pinned++;
		node->pinned++;
	}

	(void)pthread_mutex_unlock(&folders->lock);

	/* Reports why it could not be held. */
	if (error != 0)
		return error;

	/* Succeeded: the node stays until it is unpinned. */
	return 0;
}

/*
 * Gives back a pin of rf_folders_pin.
 */
void
rf_folders_unpin(
	struct rf_folders *folders,
	uint64_t number)
{
	struct rf_node *node;
	struct rf_facts *facts;
	int error;

	(void)pthread_mutex_lock(&folders->lock);

	/* A node taken out of the tree is still found by its number while pinned. */
	facts = NULL;
	error = rf_tree_find(folders->tree, number, &node);
	if (error == 0)
		facts = node->data;

	/* The last pin takes it off the list. */
	if (facts != NULL && facts->pinned > 0U) {
		node->pinned--;
		facts->pinned--;
		if (facts->pinned == 0U)
			folders_unpin_facts(folders, facts);
	}

	/* A node nothing holds any more may go now. */
	rf_tree_settle(folders->tree);

	(void)pthread_mutex_unlock(&folders->lock);
}

/*
 * Takes the server's word of what our own writing made, and the times the
 * programs go on seeing for it.
 */
void
rf_folders_wrote(
	struct rf_folders *folders,
	uint64_t number,
	const struct rf_info *info,
	const struct timespec *modified,
	const struct timespec *changed)
{
	struct rf_node *node;
	struct rf_facts *facts;
	struct rf_version version;
	int64_t now_ms;
	int error;

	rf_version_of(info, &version);
	now_ms = folders_now_ms();

	(void)pthread_mutex_lock(&folders->lock);

	/* A node let go of has nothing to remember. */
	facts = NULL;
	error = rf_tree_find(folders->tree, number, &node);
	if (error == 0)
		facts = folders_facts(folders, node);

	if (facts != NULL) {
		/* The answer is as new as can be, and newer than the lists. */
		facts->info = *info;
		facts->told = 1;
		facts->began_ms = now_ms;
		facts->until_ms = now_ms + folders->options.life_ms;
		if (node->parent != NULL)
			folders_expire_folder(node->parent);

		/* The open files are of this version now. */
		if (facts->held != NULL) {
			*(struct rf_version *)facts->held = version;
			facts->held_ms = now_ms;
		}

		/* The times of this version. */
		facts->wrote = 1;
		facts->wrote_version = version;
		facts->wrote_modified = *modified;
		facts->wrote_changed = *changed;
		if (facts->pinned != 0U)
			facts->kept = *info;
	}

	(void)pthread_mutex_unlock(&folders->lock);
}

/*
 * Shows the times of our own writing while the server tells the version it
 * made.
 */
void
rf_folders_show_times(
	struct rf_folders *folders,
	uint64_t number,
	struct rf_info *info)
{
	struct rf_node *node;
	const struct rf_facts *facts;
	struct rf_version version;
	int same;
	int error;

	rf_version_of(info, &version);

	(void)pthread_mutex_lock(&folders->lock);

	/* Only a node that was written through this mount has times to show. */
	facts = NULL;
	error = rf_tree_find(folders->tree, number, &node);
	if (error == 0)
		facts = node->data;

	if (facts != NULL && facts->wrote != 0) {
		same = rf_version_same(&facts->wrote_version, &version);
		if (same != 0) {
			info->modified = facts->wrote_modified;
			info->changed = facts->wrote_changed;
			info->known |= RF_INFO_MODIFIED | RF_INFO_CHANGED;
		}
	}

	(void)pthread_mutex_unlock(&folders->lock);
}

/*
 * Gives what is known of a node without asking the server.
 */
int
rf_folders_kept(
	struct rf_folders *folders,
	uint64_t number,
	struct rf_info *info)
{
	struct rf_node *node;
	const struct rf_facts *facts;
	int error;

	(void)pthread_mutex_lock(&folders->lock);

	error = rf_tree_find(folders->tree, number, &node);
	if (error == 0) {
		facts = node->data;
		if (facts != NULL && facts->pinned != 0U)
			*info = facts->kept;
		else
			folders_info_of(node, info);
	}

	(void)pthread_mutex_unlock(&folders->lock);

	/* Reports a node that is not there. */
	if (error != 0)
		return ESTALE;

	/* Succeeded: info is what was last told. */
	return 0;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
folders_now_ms(
	void)
{
	struct timespec now;
	int read_clock;
	int64_t now_ms;

	/* Reads the clock that never goes back. */
	read_clock = clock_gettime(CLOCK_MONOTONIC, &now);
	if (read_clock != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* Makes a condition that waits on the monotonic clock. */
static int
folders_make_wake(
	pthread_cond_t *wake)
{
	pthread_condattr_t attributes;
	int error;

	/* Makes the attributes that choose the clock. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;

	/* Chooses the clock that never jumps, then makes the condition. */
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(wake, &attributes);

	/* The condition keeps nothing of the attributes. */
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is ready. */
	return 0;
}

/* Frees the facts of a node the tree lets go of; the lock is held. */
static void
folders_release(
	void *data)
{
	struct rf_facts *facts;

	facts = data;
	folders_set_names(facts->folders, facts, NULL);

	/* A held node's version goes with it, and a pinned node leaves the list. */
	if (facts->held != NULL)
		folders_unhold(facts->folders, facts);
	if (facts->pinned != 0U)
		folders_unpin_facts(facts->folders, facts);

	free(facts);
}

/* Takes a node's facts off those of the open files and forgets their version; the lock is held. */
static void
folders_unhold(
	struct rf_folders *folders,
	struct rf_facts *facts)
{
	struct rf_facts **at;

	/* Unlinks them from the list of the held. */
	for (at = &folders->held; *at != NULL; at = &(*at)->held_next) {
		if (*at == facts) {
			*at = facts->held_next;
			break;
		}
	}

	free((void *)facts->held);
	facts->held = NULL;
	facts->held_next = NULL;
	facts->holds = 0U;
}

/* Takes a node's facts off the list of the pinned; the lock is held. */
static void
folders_unpin_facts(
	struct rf_folders *folders,
	struct rf_facts *facts)
{
	struct rf_facts **at;

	/* Unlinks them. */
	for (at = &folders->pinned; *at != NULL; at = &(*at)->pinned_next) {
		if (*at == facts) {
			*at = facts->pinned_next;
			break;
		}
	}

	facts->pinned_next = NULL;
	facts->pinned = 0U;
}

/*
 * What is known of a node: its own word, else its folder's list's, else only
 * its kind.  The lock is held.
 */
static void
folders_info_of(
	struct rf_node *node,
	struct rf_info *info)
{
	const struct rf_facts *facts;
	const struct rf_facts *above;
	const struct rf_entry *entry;

	/* What was told of the node itself. */
	facts = node->data;
	if (facts != NULL && facts->told != 0) {
		*info = facts->info;
		return;
	}

	/* What the list of its folder says. */
	entry = NULL;
	above = NULL;
	if (node->parent != NULL)
		above = node->parent->data;
	if (above != NULL && above->names != NULL)
		entry = folders_names_find(above->names, node->name);
	if (entry != NULL && entry->known != 0) {
		*info = entry->info;
		return;
	}

	/* Only the kind is known. */
	memset(info, 0, sizeof(*info));
	info->kind = node->kind;
}

/* Tells whether a node is pinned or above a pinned one; the lock is held. */
static int
folders_pinned_below(
	const struct rf_folders *folders,
	const struct rf_node *node)
{
	const struct rf_facts *facts;
	const struct rf_node *up;

	/* The changes not sent are few; the way up from each is walked. */
	for (facts = folders->pinned; facts != NULL; facts = facts->pinned_next) {
		for (up = facts->node; up != NULL; up = up->parent) {
			if (up == node)
				return 1;
		}
	}

	/* Nothing below it is held. */
	return 0;
}

/*
 * Answers a look or an attribute question from memory for a node that changes
 * not sent keep, when the server cannot be asked or says that it is not there.
 * Returns 1 when the waiter has its answer.  The lock is held.
 */
static int
folders_request_kept(
	struct rf_folders *folders,
	struct rf_waiter *waiter)
{
	struct rf_node *node;
	struct rf_node *child;
	const struct rf_facts *facts;
	int kept;

	/* A list is not answered this way. */
	if (folders->pinned == NULL || waiter->kind == FOLDERS_WAITER_LIST)
		return 0;

	/* The node asked about, or the name looked up in it. */
	node = folders_node(folders, waiter->number);
	if (node == NULL)
		return 0;
	if (waiter->kind == FOLDERS_WAITER_LOOK) {
		child = rf_tree_child(folders->tree, node, waiter->name);
		if (child == NULL)
			return 0;
		node = child;
	}

	/* Only what holds a change, or leads to one. */
	kept = folders_pinned_below(folders, node);
	if (kept == 0)
		return 0;

	facts = node->data;
	if (facts != NULL && facts->pinned != 0U)
		waiter->shown.info = facts->kept;
	else
		folders_info_of(node, &waiter->shown.info);
	waiter->shown.number = node->number;
	waiter->error = 0;

	/* Succeeded: answered from memory. */
	return 1;
}

/*
 * Takes out of the tree a node the server no longer has, with all below it.
 * One that changes not sent keep stays, for its name must not get another node
 * that does not know them; it is only asked again.  The lock is held.
 */
static void
folders_drop_gone(
	struct rf_folders *folders,
	struct rf_node *node)
{
	struct rf_facts *facts;
	int kept;

	/* Nothing unsent is lost with it. */
	kept = folders_pinned_below(folders, node);
	if (kept == 0) {
		rf_tree_drop(folders->tree, node);
		return;
	}

	/* What was told of it before is old now. */
	facts = node->data;
	if (facts != NULL)
		facts->until_ms = 0;
}

/* Takes out of the tree a node with open files whose name tells another version now; the lock is held. */
static void
folders_renew(
	struct rf_folders *folders,
	struct rf_node *node,
	const struct rf_info *info,
	int64_t began_ms)
{
	struct rf_facts *facts;
	struct rf_version version;
	int same;

	/* Only a node with open files keeps what they read. */
	facts = node->data;
	if (facts == NULL || facts->held == NULL)
		return;

	/* What is not sent holds the node, whatever the server tells now. */
	if (facts->pinned != 0U)
		return;

	/* What was asked before the open says nothing newer than the open saw. */
	if (began_ms < facts->held_ms)
		return;

	/* The same content keeps the node. */
	rf_version_of(info, &version);
	same = rf_version_same(facts->held, &version);
	if (same != 0)
		return;

	/* The name gets a new node when it is next given one. */
	rf_tree_drop(folders->tree, node);
}

/* folders_renew for every open file of a folder that a new list names; the lock is held. */
static void
folders_renew_listed(
	struct rf_folders *folders,
	const struct rf_node *folder,
	const struct rf_names *names)
{
	struct rf_facts *facts;
	struct rf_entry *entry;

	/* The open files are few; each is looked for in the list. */
	for (facts = folders->held; facts != NULL; facts = facts->held_next) {
		if (facts->node->parent != folder)
			continue;

		/* A link the list did not follow tells nothing of its target. */
		entry = folders_names_find(names, facts->node->name);
		if (entry == NULL || entry->known == 0)
			continue;

		folders_renew(folders, facts->node, &entry->info, names->began_ms);
	}
}

/* Lets go of one hold on a list; the lock is held. */
static void
folders_names_release(
	struct rf_names *names)
{
	/* Frees the list when nobody holds it any more. */
	names->holders--;
	if (names->holders != 0)
		return;

	free(names->entries);
	free(names->text);
	free(names);
}

/* Finds a name in a list. */
static struct rf_entry *
folders_names_find(
	const struct rf_names *names,
	const char *name)
{
	struct rf_entry wanted;
	struct rf_entry *found;

	/* An empty list has no array to search. */
	if (names->count == 0)
		return NULL;

	wanted.name = name;
	found = bsearch(&wanted, names->entries, names->count, sizeof(*names->entries), folders_entry_compare);

	/* Succeeded: the entry of the name, or NULL. */
	return found;
}

/* Orders two entries by their names. */
static int
folders_entry_compare(
	const void *left,
	const void *right)
{
	const struct rf_entry *a;
	const struct rf_entry *b;
	int order;

	a = left;
	b = right;
	order = strcmp(a->name, b->name);

	/* Succeeded: less, equal or greater, as strcmp says. */
	return order;
}

/* Gives a node's facts, making them when there are none; NULL on no memory. */
static struct rf_facts *
folders_facts(
	struct rf_folders *folders,
	struct rf_node *node)
{
	struct rf_facts *facts;

	/* The node may have them already. */
	if (node->data != NULL)
		return node->data;

	/* Makes them empty. */
	facts = calloc(1, sizeof(*facts));
	if (facts == NULL)
		return NULL;

	facts->folders = folders;
	node->data = facts;

	/* Succeeded: the node keeps the facts until it is let go of. */
	return facts;
}

/* Puts a list, or none, on a folder's facts, keeping the list of lists; the lock is held. */
static void
folders_set_names(
	struct rf_folders *folders,
	struct rf_facts *facts,
	struct rf_names *names)
{
	/* Lets go of the old list and takes the facts off the list of lists. */
	if (facts->names != NULL) {
		folders_names_release(facts->names);
		facts->names = NULL;
		if (facts->list_previous != NULL)
			facts->list_previous->list_next = facts->list_next;
		else
			folders->lists = facts->list_next;

		/* The facts after it point back past it. */
		if (facts->list_next != NULL)
			facts->list_next->list_previous = facts->list_previous;

		/* It is on no list now. */
		facts->list_next = NULL;
		facts->list_previous = NULL;
	}

	/* The new list is held by the facts from here on. */
	if (names == NULL)
		return;

	/* Puts the facts at the head of the list of lists. */
	facts->names = names;
	facts->list_next = folders->lists;
	if (folders->lists != NULL)
		folders->lists->list_previous = facts;

	/* The new head is these. */
	folders->lists = facts;
}

/* Finds the node of a number that is still in the tree; NULL when it is not. */
static struct rf_node *
folders_node(
	struct rf_folders *folders,
	uint64_t number)
{
	struct rf_node *node;
	struct rf_node *top;
	int error;

	/* Finds the node the number was given to. */
	error = rf_tree_find(folders->tree, number, &node);
	if (error != 0)
		return NULL;

	/* A dropped node has no folder; the top never has one. */
	top = rf_tree_top(folders->tree);
	if (node != top && node->parent == NULL)
		return NULL;

	/* Succeeded: the node of the number. */
	return node;
}

/* Makes a folder's list old, so that it is asked again. */
static void
folders_expire_folder(
	struct rf_node *folder)
{
	struct rf_facts *facts;

	/* Only a folder with a list has something to expire. */
	facts = folder->data;
	if (facts == NULL || facts->names == NULL)
		return;

	facts->names->until_ms = 0;
	facts->names->fresh_until_ms = 0;
}

/* Remembers on a node whether its name is a link. */
static void
folders_note_link(
	struct rf_folders *folders,
	struct rf_node *node,
	int link)
{
	struct rf_facts *facts;

	/* A name that is no link needs no facts made for it. */
	if (link == 0) {
		facts = node->data;
		if (facts != NULL)
			facts->link = 0;

		/* The link is noted, or goes unnoted. */
		return;
	}

	/* On no memory the link goes unnoted and is found again on the next look. */
	facts = folders_facts(folders, node);
	if (facts != NULL)
		facts->link = 1;
}

/*
 * Finds what is known of a name in a folder: of what was told of the node
 * itself and of the folder's list, the newer one.  any: age does not matter;
 * else what was told before since_ms does not count either.
 */
static enum folders_known
folders_cache(
	struct rf_folders *folders,
	struct rf_node *folder,
	const char *name,
	int64_t now_ms,
	int any,
	int64_t since_ms,
	struct rf_entry *found)
{
	struct rf_facts *facts;
	struct rf_facts *own;
	struct rf_names *names;
	struct rf_node *child;
	struct rf_entry *entry;
	int newer;

	/* The folder's list, while it is fresh. */
	names = NULL;
	facts = folder->data;
	if (facts != NULL && facts->names != NULL) {
		if (any != 0 || (now_ms < facts->names->until_ms && facts->names->began_ms >= since_ms))
			names = facts->names;
	}

	/* What was told of the name itself. */
	child = rf_tree_child(folders->tree, folder, name);
	own = NULL;
	if (child != NULL)
		own = child->data;

	/* The node's own word counts when it is newer than the list, or there is no list. */
	newer = 0;
	if (own != NULL && own->told != 0) {
		if (names == NULL || own->began_ms >= names->began_ms)
			newer = 1;
	}

	/* The node's own word decides when it is the newer one. */
	if (newer != 0) {
		if (any == 0 && (now_ms >= own->until_ms || own->began_ms < since_ms))
			return FOLDERS_MISS;

		/* Hands over what was told of the node itself. */
		memset(found, 0, sizeof(*found));
		found->info = own->info;
		found->link = own->link;
		found->known = 1;
		return FOLDERS_HIT;
	}

	/* Without a list there is nothing to say. */
	if (names == NULL)
		return FOLDERS_MISS;

	/* A list without the name says it is not there. */
	entry = folders_names_find(names, name);
	if (entry == NULL)
		return FOLDERS_ABSENT;

	*found = *entry;

	/* Succeeded: what the list said. */
	return FOLDERS_HIT;
}

/* Gives a name a number and describes it; returns 0 or an errno. */
static int
folders_show(
	struct rf_folders *folders,
	struct rf_node *folder,
	const char *name,
	const struct rf_entry *found,
	struct rf_shown *shown)
{
	struct rf_node *node;
	int error;

	/* Gives the name its node. */
	error = rf_tree_add(folders->tree, folder, name, found->info.kind, &node);
	if (error != 0)
		return EIO;

	folders_note_link(folders, node, found->link);
	shown->number = node->number;
	shown->info = found->info;

	/* Succeeded: the kernel can hold the name by its number. */
	return 0;
}

/*
 * Answers a waiter from the cache or parks it on a question.  Returns 1 when
 * the waiter has its answer, 0 when somebody else will give it.  The lock is
 * held.
 */
static int
folders_request(
	struct rf_folders *folders,
	struct rf_waiter *waiter)
{
	struct rf_abilities abilities;
	struct rf_node *folder;
	struct rf_node *node;
	struct rf_facts *facts;
	struct rf_entry found;
	enum folders_known known;
	enum folders_asking_kind asking;
	int64_t now_ms;
	uint32_t name_max;
	int connected;
	int differ;
	int settled;
	int error;

	/* A halted mount answers only ECANCELED. */
	if (folders->halted != 0) {
		waiter->error = ECANCELED;
		return 1;
	}

	/* ".." is the folder above, the top's above being itself. */
	if (waiter->kind == FOLDERS_WAITER_LOOK) {
		differ = strcmp(waiter->name, "..");
		if (differ == 0) {
			folder = folders_node(folders, waiter->number);
			if (folder == NULL) {
				waiter->error = ESTALE;
				return 1;
			}

			/* Turns the question into one about the node above. */
			node = folder;
			if (folder->parent != NULL)
				node = folder->parent;

			/* From here it is a question about a node. */
			waiter->kind = FOLDERS_WAITER_ATTR;
			waiter->number = node->number;
		}
	}

	/* The node asked about must still be in the tree. */
	node = folders_node(folders, waiter->number);
	if (node == NULL) {
		waiter->error = ESTALE;
		return 1;
	}

	/* A look or a list needs a folder. */
	if (waiter->kind != FOLDERS_WAITER_ATTR && node->kind != RF_KIND_FOLDER) {
		waiter->error = ENOTDIR;
		return 1;
	}

	/* A name the server could not have is refused before anything is asked. */
	if (waiter->kind == FOLDERS_WAITER_LOOK) {
		error = rf_server_abilities(folders->options.server, &abilities);
		name_max = RF_NAME_MOST;
		if (error == 0)
			name_max = abilities.name_max;

		/* Refuses what the server could not have. */
		error = rf_name_check(waiter->name, name_max);
		if (error != 0) {
			waiter->error = error;
			return 1;
		}
	}

	/* A server that cannot be reached or is silent answers nothing, but what a change keeps. */
	error = rf_server_ready(folders->options.server, &connected);
	if (error != 0 || connected == 0) {
		settled = folders_request_kept(folders, waiter);
		if (settled != 0)
			return 1;
	}

	/* Anything else waits for the server, or says why it cannot. */
	if (error != 0) {
		waiter->error = error;
		return 1;
	}

	/* A list is answered its own way. */
	if (waiter->kind == FOLDERS_WAITER_LIST) {
		error = folders_request_list(folders, waiter, node, connected);
		return error;
	}

	/* The top is looked at by itself, being in no folder. */
	now_ms = folders_now_ms();
	if (waiter->kind == FOLDERS_WAITER_ATTR && node->number == folders->top) {
		facts = node->data;
		if (connected != 0 && facts != NULL && facts->told != 0 && now_ms < facts->until_ms && facts->began_ms >= waiter->since_ms) {
			waiter->shown.number = node->number;
			waiter->shown.info = facts->info;
			waiter->error = 0;
			return 1;
		}

		/* Asks the server for the top's attributes. */
		error = folders_ask(folders, FOLDERS_ASK_LOOK, 0, "", waiter);
		if (error != 0) {
			waiter->error = error;
			return 1;
		}

		/* The question will answer. */
		return 0;
	}

	/* A node's attributes are what its name in its folder has. */
	folder = node;
	if (waiter->kind == FOLDERS_WAITER_ATTR) {
		folder = node->parent;
		(void)snprintf(waiter->name, sizeof(waiter->name), "%s", node->name);
	}

	/* The cache is only trusted while the connection stands. */
	known = FOLDERS_MISS;
	if (connected != 0)
		known = folders_cache(folders, folder, waiter->name, now_ms, 0, waiter->since_ms, &found);

	/* A link its list did not follow must be looked at. */
	if (known == FOLDERS_HIT && found.known == 0)
		known = FOLDERS_MISS;

	/* A fresh list without the name answers that it is not there, but for what a change keeps. */
	if (known == FOLDERS_ABSENT) {
		settled = folders_request_kept(folders, waiter);
		if (settled != 0)
			return 1;

		waiter->error = ENOENT;
		if (waiter->kind == FOLDERS_WAITER_ATTR)
			waiter->error = ESTALE;

		/* Answered without asking. */
		return 1;
	}

	/* The cache answers what it has. */
	if (known == FOLDERS_HIT) {
		if (waiter->kind == FOLDERS_WAITER_ATTR) {
			waiter->error = 0;
			if (found.info.kind != node->kind)
				waiter->error = ESTALE;

			/* Answers with what was known. */
			waiter->shown.number = node->number;
			waiter->shown.info = found.info;
			return 1;
		}

		/* Gives the name its number and answers. */
		waiter->error = folders_show(folders, folder, waiter->name, &found, &waiter->shown);
		rf_tree_settle(folders->tree);
		return 1;
	}

	/* A server whose names differ only in case is asked for the list, which has the one spelling. */
	asking = FOLDERS_ASK_LOOK;
	error = rf_server_abilities(folders->options.server, &abilities);
	if (error == 0 && (abilities.can & RF_CAN_FOLD) != 0)
		asking = FOLDERS_ASK_LIST;

	/* Asks the server. */
	error = folders_ask(folders, asking, folder->number, waiter->name, waiter);
	if (error != 0) {
		waiter->error = error;
		return 1;
	}

	/* The question will answer. */
	return 0;
}

/* folders_request for a list; the lock is held. */
static int
folders_request_list(
	struct rf_folders *folders,
	struct rf_waiter *waiter,
	struct rf_node *folder,
	int connected)
{
	struct rf_answering *answering;
	struct rf_facts *facts;
	int64_t now_ms;
	int error;

	/* A fresh list is answered on a worker, so that a big one keeps no receiving thread. */
	now_ms = folders_now_ms();
	facts = folder->data;
	if (connected != 0 && facts != NULL && facts->names != NULL && now_ms < facts->names->fresh_until_ms) {
		answering = calloc(1, sizeof(*answering));
		if (answering == NULL) {
			waiter->error = EIO;
			return 1;
		}

		/* Hands the held list to a worker. */
		answering->job.run = folders_answering_run;
		answering->job.lane = RF_LANE_BULK;
		answering->folders = folders;
		answering->folder = folder->number;
		answering->names = facts->names;
		answering->waiter = waiter;
		facts->names->holders++;
		error = rf_work_add(folders->options.work, &answering->job);
		if (error != 0) {
			folders_names_release(answering->names);
			free(answering);
			waiter->error = error;
			return 1;
		}

		/* The worker answers. */
		return 0;
	}

	/* Asks for a new list. */
	error = folders_ask(folders, FOLDERS_ASK_LIST, folder->number, "", waiter);
	if (error != 0) {
		waiter->error = error;
		return 1;
	}

	/* The question will answer. */
	return 0;
}

/* Joins a question under way, or starts it; the waiter is the question's then.  The lock is held. */
static int
folders_ask(
	struct rf_folders *folders,
	enum folders_asking_kind kind,
	uint64_t folder,
	const char *name,
	struct rf_waiter *waiter)
{
	struct rf_asking *asking;
	int differ;
	int error;

	/* A list is the same question whatever name somebody wants from it. */
	for (asking = folders->askings; asking != NULL; asking = asking->next) {
		if (asking->kind != kind || asking->folder != folder)
			continue;

		/* Any list of the folder is this question. */
		if (kind == FOLDERS_ASK_LIST)
			break;

		/* A look is the same when it is about the same name. */
		differ = strcmp(asking->name, name);
		if (differ == 0)
			break;
	}

	/* A new question goes to a worker. */
	if (asking == NULL) {
		asking = calloc(1, sizeof(*asking));
		if (asking == NULL)
			return EIO;

		/* Fills the new question. */
		asking->job.run = folders_ask_run;
		asking->job.lane = RF_LANE_NAME;
		if (kind == FOLDERS_ASK_LIST)
			asking->job.lane = RF_LANE_BULK;

		/* Says whom it is about. */
		asking->folders = folders;
		asking->kind = kind;
		asking->folder = folder;
		if (kind == FOLDERS_ASK_LOOK)
			(void)snprintf(asking->name, sizeof(asking->name), "%s", name);

		/* Hands it to a worker. */
		error = rf_work_add(folders->options.work, &asking->job);
		if (error != 0) {
			free(asking);
			return error;
		}

		asking->next = folders->askings;
		folders->askings = asking;
	}

	waiter->next = asking->waiters;
	asking->waiters = waiter;

	/* The clock has a new deadline to watch. */
	(void)pthread_cond_signal(&folders->clock_wake);

	/* Succeeded: the question answers the waiter. */
	return 0;
}

/*
 * Answers a waiter of a finished question from the cache, whatever its age.
 * Returns 0 when the waiter has moved to another question.  The lock is held.
 */
static int
folders_again(
	struct rf_folders *folders,
	struct rf_waiter *waiter)
{
	struct rf_node *folder;
	struct rf_node *node;
	struct rf_facts *facts;
	struct rf_entry found;
	enum folders_known known;
	int64_t now_ms;
	int gone;
	int kept;
	int error;

	/* What is not there is not there, for a name ENOENT and for a node ESTALE. */
	gone = ENOENT;
	if (waiter->kind == FOLDERS_WAITER_ATTR)
		gone = ESTALE;

	/* Finds what the waiter is about. */
	node = folders_node(folders, waiter->number);
	if (node == NULL) {
		waiter->error = ESTALE;
		return 1;
	}

	/* The top's attributes are its own. */
	if (waiter->kind == FOLDERS_WAITER_ATTR && node->number == folders->top) {
		facts = node->data;
		if (facts == NULL || facts->told == 0) {
			waiter->error = EIO;
			return 1;
		}

		/* Answers with the top's attributes. */
		waiter->shown.number = node->number;
		waiter->shown.info = facts->info;
		waiter->error = 0;
		return 1;
	}

	/* Finds what the cache says of the name, now that the answer is in it. */
	folder = node;
	if (waiter->kind == FOLDERS_WAITER_ATTR)
		folder = node->parent;

	/* Any age is good: the answer just came in. */
	now_ms = folders_now_ms();
	known = folders_cache(folders, folder, waiter->name, now_ms, 1, 0, &found);
	if (known != FOLDERS_HIT) {
		kept = folders_request_kept(folders, waiter);
		if (kept == 0)
			waiter->error = gone;

		/* Told that it is not there, or what a change keeps of it. */
		return 1;
	}

	/* A link the list did not follow is looked at. */
	if (found.known == 0) {
		error = folders_ask(folders, FOLDERS_ASK_LOOK, folder->number, waiter->name, waiter);
		if (error != 0) {
			waiter->error = error;
			return 1;
		}

		/* The new question answers. */
		return 0;
	}

	/* Answers a node's attributes. */
	if (waiter->kind == FOLDERS_WAITER_ATTR) {
		waiter->error = 0;
		if (found.info.kind != node->kind)
			waiter->error = ESTALE;

		/* Answers with what was known. */
		waiter->shown.number = node->number;
		waiter->shown.info = found.info;
		return 1;
	}

	waiter->error = folders_show(folders, folder, waiter->name, &found, &waiter->shown);

	/* Succeeded: the waiter has its answer. */
	return 1;
}

/* Calls the done of each waiter of a chain and frees them; no lock is held. */
static void
folders_answer(
	struct rf_waiter *waiters)
{
	struct rf_waiter *waiter;
	struct rf_waiter *next;

	/* Answers each in turn and lets go of it. */
	for (waiter = waiters; waiter != NULL; waiter = next) {
		next = waiter->next;
		if (waiter->kind == FOLDERS_WAITER_LIST)
			waiter->listed(waiter->context, waiter->error, NULL, 0);
		else if (waiter->error != 0)
			waiter->looked(waiter->context, waiter->error, NULL);
		else
			waiter->looked(waiter->context, 0, &waiter->shown);

		/* The waiter is done with. */
		free(waiter);
	}
}

/* Takes a new waiter to its answer or its question. */
static void
folders_start(
	struct rf_folders *folders,
	struct rf_waiter *waiter)
{
	int answered;

	(void)pthread_mutex_lock(&folders->lock);

	answered = folders_request(folders, waiter);

	(void)pthread_mutex_unlock(&folders->lock);

	/* An answer known at once is given at once. */
	if (answered != 0) {
		waiter->next = NULL;
		folders_answer(waiter);
	}
}

/* Makes a waiter whose time is up wait_ms from now; NULL on no memory. */
static struct rf_waiter *
folders_waiter(
	struct rf_folders *folders,
	enum folders_waiter_kind kind,
	uint64_t number,
	int64_t wait_ms,
	void *context)
{
	struct rf_waiter *waiter;
	int64_t now_ms;

	(void)folders;

	/* Makes an empty waiter. */
	waiter = calloc(1, sizeof(*waiter));
	if (waiter == NULL)
		return NULL;

	now_ms = folders_now_ms();
	waiter->kind = kind;
	waiter->number = number;
	waiter->deadline_ms = now_ms + wait_ms;
	waiter->context = context;

	/* Succeeded: the caller fills in what it waits for. */
	return waiter;
}

/* Asks the server one question and hands its answer to everybody who waits; on a worker. */
static void
folders_ask_run(
	struct rf_job *job)
{
	struct rf_asking *asking;
	struct rf_folders *folders;
	struct rf_waiter *waiter;
	struct rf_waiter *next;
	struct rf_waiter *answers;
	struct rf_waiter *lists;
	struct rf_names *names;
	struct rf_names *old;
	struct rf_node *folder;
	struct rf_facts *facts;
	struct folders_chain *chain;
	struct folders_result result;
	char path[RF_PATH_MOST + 1];
	int64_t began_ms;
	int attempt;
	int moved;
	int settled;
	int kept;
	int halted;
	int error;

	asking = (struct rf_asking *)job;
	folders = asking->folders;
	memset(&result, 0, sizeof(result));
	began_ms = folders_now_ms();
	old = NULL;

	chain = malloc(sizeof(*chain));

	(void)pthread_mutex_lock(&folders->lock);

	/* Finds out whether there is anything to ask. */
	halted = folders->halted;
	if (halted != 0) {
		result.error = ECANCELED;
		result.ours = 1;
	} else if (chain == NULL) {
		result.error = EIO;
		result.ours = 1;
	}

	/* Asks, and asks again when the folder moved while the server was asked. */
	for (attempt = 0; result.error == 0 && attempt < FOLDERS_TRIES; attempt++) {
		error = folders_prepare(folders, asking, path, sizeof(path), chain, &old);
		if (error != 0) {
			result.error = error;
			result.ours = 1;
			break;
		}

		(void)pthread_mutex_unlock(&folders->lock);

		began_ms = folders_now_ms();
		folders_call(asking, path, chain, old, &result);

		/* A backend's errno becomes one a program may see; a lost connection is an unreachable server. */
		if (result.error != 0 && result.ours == 0) {
			if (result.error == ENOTCONN)
				result.error = ENETUNREACH;
			else
				result.error = rf_error_shown(result.error);
		}

		(void)pthread_mutex_lock(&folders->lock);

		/* Lets go of the list reused by the last round. */
		if (old != NULL) {
			folders_names_release(old);
			old = NULL;
		}

		/* A failure is told as it is; an answer only about a folder that is still where it was. */
		if (result.error != 0 || asking->folder == 0)
			break;

		/* Stops when the folder is still where the question was. */
		moved = folders_moved(folders, asking, path);
		if (moved == 0)
			break;

		/* Throws away a list of the folder that moved. */
		if (result.names != NULL) {
			folders_names_release(result.names);
			result.names = NULL;
		}

		/* Gives up on a folder that keeps moving. */
		if (attempt == FOLDERS_TRIES - 1) {
			result.error = EIO;
			result.ours = 1;
		}
	}

	/* Lets go of the list held for reuse. */
	if (old != NULL)
		folders_names_release(old);

	/* The answer goes into the cache first. */
	if (result.error == 0) {
		result.error = folders_store(folders, asking, &result, began_ms);
	} else if (result.ours == 0) {
		folders_store_error(folders, asking, result.error);
	}

	/* The question is over; who asks now finds the cache. */
	folders_unlink_asking(folders, asking);

	/* Takes a hold on the new list for the list waiters. */
	names = NULL;
	if (result.error == 0 && asking->kind == FOLDERS_ASK_LIST) {
		folder = folders_node(folders, asking->folder);
		facts = NULL;
		if (folder != NULL)
			facts = folder->data;

		/* Holds the new list while its waiters are answered. */
		if (facts != NULL && facts->names != NULL) {
			names = facts->names;
			names->holders++;
		}
	}

	/* Sorts the waiters into those answered now and those of the new list. */
	answers = NULL;
	lists = NULL;
	for (waiter = asking->waiters; waiter != NULL; waiter = next) {
		next = waiter->next;
		settled = 1;
		kept = 0;
		if (result.error == ENETUNREACH || result.error == ETIMEDOUT || result.error == ENOENT || result.error == ENOTDIR)
			kept = folders_request_kept(folders, waiter);

		/* What a change keeps is answered from memory when the server could not be reached or has lost it. */
		if (kept != 0) {
			waiter->next = answers;
			answers = waiter;
			continue;
		}

		if (result.error != 0) {
			waiter->error = result.error;

			/* A node whose name is gone is stale, and so is a folder that could not be listed. */
			if (waiter->kind == FOLDERS_WAITER_ATTR && result.error == ENOENT)
				waiter->error = ESTALE;

			/* A folder that could not be listed is gone. */
			if (waiter->kind == FOLDERS_WAITER_LIST && (result.error == ENOENT || result.error == ENOTDIR))
				waiter->error = ESTALE;
		} else if (waiter->kind == FOLDERS_WAITER_LIST) {
			if (names != NULL) {
				waiter->next = lists;
				lists = waiter;
				continue;
			}

			waiter->error = ESTALE;
		} else {
			settled = folders_again(folders, waiter);
		}

		/* Keeps the settled one for answering. */
		if (settled != 0) {
			waiter->next = answers;
			answers = waiter;
		}
	}

	/* The question has no waiters left. */
	asking->waiters = NULL;
	rf_tree_settle(folders->tree);

	(void)pthread_mutex_unlock(&folders->lock);

	/* Answers without the lock. */
	folders_answer(answers);
	if (names != NULL)
		folders_answer_list(folders, asking->folder, names, lists);

	free(chain);
	free(asking);
}

/* Answers a list the cache had; on a worker. */
static void
folders_answering_run(
	struct rf_job *job)
{
	struct rf_answering *answering;

	answering = (struct rf_answering *)job;
	folders_answer_list(answering->folders, answering->folder, answering->names, answering->waiter);
	free(answering);
}

/*
 * Gives every waiter of a chain the names of a list, each with its number.  The
 * list is held on the way in and let go of here.
 */
static void
folders_answer_list(
	struct rf_folders *folders,
	uint64_t number,
	struct rf_names *names,
	struct rf_waiter *waiters)
{
	struct rf_shown_name *shown;
	struct rf_waiter *waiter;
	struct rf_waiter *next;
	struct rf_node *folder;
	struct rf_node *node;
	const struct rf_entry *entry;
	size_t index;
	int error;
	int added;

	/* Makes room for the names with their numbers. */
	shown = NULL;
	error = 0;
	if (names->count != 0 && waiters != NULL) {
		shown = calloc(names->count, sizeof(*shown));
		if (shown == NULL)
			error = EIO;
	}

	(void)pthread_mutex_lock(&folders->lock);

	/* Puts each name into the tree, letting others in between chunks. */
	folder = folders_node(folders, number);
	if (folder == NULL && error == 0)
		error = ESTALE;

	/* A halted mount answers only ECANCELED. */
	if (folders->halted != 0)
		error = ECANCELED;

	/* Keeps the folder from being let go of between chunks. */
	if (folder != NULL)
		folder->uses++;

	/* Gives each name its node. */
	for (index = 0; error == 0 && waiters != NULL && index < names->count; index++) {
		entry = &names->entries[index];

		/* A link not followed keeps the node it had, whatever kind was guessed. */
		node = NULL;
		if (entry->known == 0)
			node = rf_tree_child(folders->tree, folder, entry->name);

		/* A new name, or a known one, gets its node. */
		if (node == NULL) {
			added = rf_tree_add(folders->tree, folder, entry->name, entry->info.kind, &node);
			if (added != 0) {
				error = EIO;
				if (added == ENOENT)
					error = ESTALE;

				/* The list cannot be answered. */
				break;
			}
		}

		folders_note_link(folders, node, entry->link);
		shown[index].number = node->number;
		shown[index].kind = node->kind;
		shown[index].name = entry->name;

		/* Lets others in between chunks. */
		if ((index + 1) % FOLDERS_ADD_CHUNK == 0) {
			(void)pthread_mutex_unlock(&folders->lock);
			(void)pthread_mutex_lock(&folders->lock);
			if (folders->halted != 0)
				error = ECANCELED;
		}
	}

	/* Lets the folder be let go of again. */
	if (folder != NULL)
		folder->uses--;

	/* Lets go of what is beyond the limit. */
	rf_tree_settle(folders->tree);

	(void)pthread_mutex_unlock(&folders->lock);

	/* Answers without the lock; the names stay while the list is held. */
	for (waiter = waiters; waiter != NULL; waiter = next) {
		next = waiter->next;
		if (error != 0)
			waiter->listed(waiter->context, error, NULL, 0);
		else
			waiter->listed(waiter->context, 0, shown, names->count);

		/* The waiter is done with. */
		free(waiter);
	}

	/* The numbers are with the kernel now. */
	free(shown);

	(void)pthread_mutex_lock(&folders->lock);

	folders_names_release(names);

	(void)pthread_mutex_unlock(&folders->lock);
}

/* Tells whether the folder asked about went elsewhere, or away, since path was made. */
static int
folders_moved(
	struct rf_folders *folders,
	const struct rf_asking *asking,
	const char *path)
{
	struct rf_node *folder;
	char above[RF_PATH_MOST + 1];
	char again[RF_PATH_MOST + 1];
	const char *now;
	int differ;
	int error;

	/* A folder let go of has moved. */
	folder = folders_node(folders, asking->folder);
	if (folder == NULL)
		return 1;

	/* Makes the folder's path again. */
	error = rf_tree_path(folders->tree, folder, above, sizeof(above));
	if (error != 0)
		return 1;

	/* A look was about a name in the folder. */
	now = above;
	if (asking->kind == FOLDERS_ASK_LOOK) {
		error = rf_path_join(above, asking->name, again, sizeof(again));
		if (error != 0)
			return 1;

		/* The question is about the name in the folder. */
		now = again;
	}

	/* Compares with the path asked about. */
	differ = strcmp(now, path);
	if (differ != 0)
		return 1;

	/* Succeeded: the answer is about where the folder still is. */
	return 0;
}

/*
 * Finds the path a question is about, what is above it, and a folder's last
 * list; returns 0, ESTALE or ENAMETOOLONG.  The lock is held.
 */
static int
folders_prepare(
	struct rf_folders *folders,
	const struct rf_asking *asking,
	char *path,
	size_t size,
	struct folders_chain *chain,
	struct rf_names **old)
{
	struct rf_node *folder;
	struct rf_facts *facts;
	char above[RF_PATH_MOST + 1];
	int error;

	memset(chain, 0, sizeof(*chain));
	path[0] = '\0';

	/* The look at the top is about "". */
	if (asking->folder == 0)
		return 0;

	/* Finds the folder asked about. */
	folder = folders_node(folders, asking->folder);
	if (folder == NULL)
		return ESTALE;

	/* Builds its path. */
	error = rf_tree_path(folders->tree, folder, above, sizeof(above));
	if (error != 0)
		return ENAMETOOLONG;

	/* A look is about a name in the folder. */
	if (asking->kind == FOLDERS_ASK_LOOK) {
		error = rf_path_join(above, asking->name, path, size);
		if (error != 0)
			return ENAMETOOLONG;
	} else {
		(void)snprintf(path, size, "%s", above);
	}

	folders_make_chain(folders, folder, chain);

	/* A list may reuse what the last one said of a link. */
	facts = folder->data;
	if (asking->kind == FOLDERS_ASK_LIST && facts != NULL && facts->names != NULL && facts->names->links != 0) {
		*old = facts->names;
		facts->names->holders++;
	}

	/* Succeeded: the question can be asked. */
	return 0;
}

/* Collects the identities and the links of a folder and all above it. */
static void
folders_make_chain(
	struct rf_folders *folders,
	struct rf_node *folder,
	struct folders_chain *chain)
{
	struct rf_node *node;
	struct rf_node *top;
	struct rf_facts *facts;
	struct rf_facts *above;
	const struct rf_entry *entry;
	const struct rf_info *info;

	/* Walks from the folder to the top. */
	top = rf_tree_top(folders->tree);
	for (node = folder; node != NULL; node = node->parent) {
		/* What was told of the folder itself, else what its folder's list said. */
		info = NULL;
		facts = node->data;
		if (facts != NULL && facts->link != 0)
			chain->links++;

		/* The node's own word, when it has one. */
		if (facts != NULL && facts->told != 0) {
			info = &facts->info;
		} else if (node != top && node->parent != NULL) {
			above = node->parent->data;
			entry = NULL;
			if (above != NULL && above->names != NULL)
				entry = folders_names_find(above->names, node->name);

			/* Only a followed name tells its identity. */
			if (entry != NULL && entry->known != 0)
				info = &entry->info;
		}

		/* Only identities the server told are compared. */
		if (info == NULL || (info->known & RF_INFO_ID) == 0)
			continue;

		/* Keeps the identity while there is room. */
		if (chain->count < FOLDERS_IDS_MOST) {
			chain->ids[chain->count] = info->id;
			chain->count++;
			if (node == top)
				chain->top_known = 1;
		}
	}
}

/* Makes the backend calls of one question, on the connection that stands. */
static void
folders_call(
	struct rf_asking *asking,
	const char *path,
	struct folders_chain *chain,
	const struct rf_names *old,
	struct folders_result *result)
{
	struct rf_folders *folders;
	struct rf_server *server;
	const struct rf_backend *backend;
	struct rf_turn turn;
	int64_t enter_ms;
	int64_t began_ms;
	int tried;
	int error;

	folders = asking->folders;
	server = folders->options.server;

	/* The server's keeper gave the backend with the options it was opened with. */
	backend = rf_server_backend(server);
	enter_ms = FOLDERS_LOOK_ENTER_MS;
	if (asking->kind == FOLDERS_ASK_LIST)
		enter_ms = FOLDERS_LIST_ENTER_MS;

	/* A connection that ends under the call is replaced, and the question asked again. */
	for (tried = 0; tried < FOLDERS_TRIES; tried++) {
		result->error = 0;
		result->ours = 0;
		error = rf_server_enter(server, &turn, enter_ms, 0, 0);
		if (error != 0) {
			result->error = error;
			result->ours = 1;
			return;
		}

		/* The clock learns of the call that may become silent. */
		(void)pthread_mutex_lock(&folders->lock);

		(void)pthread_cond_signal(&folders->clock_wake);

		(void)pthread_mutex_unlock(&folders->lock);

		/* Makes the call. */
		began_ms = folders_now_ms();
		if (asking->kind == FOLDERS_ASK_LOOK)
			error = folders_look_backend(&turn, backend, path, chain, result);
		else
			error = folders_list_backend(asking, &turn, path, chain, old, began_ms, result);

		/* Tells the keeper how the call went. */
		rf_server_leave(server, &turn, error);
		result->error = error;
		if (error != ENOTCONN)
			return;
	}
}

/* Looks at one name (or the top), following a link; returns the errno. */
static int
folders_look_backend(
	struct rf_turn *turn,
	const struct rf_backend *backend,
	const char *path,
	struct folders_chain *chain,
	struct folders_result *result)
{
	struct rf_info own;
	int64_t deadline_ms;
	int follow;
	int known;
	int error;

	/* The top is what it leads to; a name is first itself. */
	follow = 0;
	if (path[0] == '\0')
		follow = 1;

	/* The name is no link until it turns out to be one. */
	result->link = 0;
	error = backend->look(turn->object, &turn->call, path, follow, &own);
	if (error != 0)
		return error;

	/* The top is what it leads to and must be a folder. */
	if (path[0] == '\0') {
		if (own.kind != RF_KIND_FOLDER)
			return EIO;

		/* Succeeded: the top is a folder. */
		result->info = own;
		return 0;
	}

	/* Shows a link as what it leads to. */
	if (own.kind == RF_KIND_LINK) {
		deadline_ms = folders_now_ms() + FOLDERS_LINK_MS;
		error = folders_follow(turn, backend, path, &own, chain, deadline_ms, &result->info, &known);
		if (error != 0)
			return error;

		/* A look needs the attributes, so a link too slow to follow is too slow. */
		if (known == 0)
			return ETIMEDOUT;

		/* Succeeded: what the link leads to. */
		result->link = 1;
		return 0;
	}

	/* A device or a socket is not shown. */
	if (own.kind != RF_KIND_FILE && own.kind != RF_KIND_FOLDER)
		return ENOENT;

	result->info = own;

	/* Succeeded: what the name is. */
	return 0;
}

/* Lists a folder, follows its links within the budget and sorts it; returns the errno. */
static int
folders_list_backend(
	struct rf_asking *asking,
	struct rf_turn *turn,
	const char *path,
	struct folders_chain *chain,
	const struct rf_names *old,
	int64_t began_ms,
	struct folders_result *result)
{
	struct rf_server *server;
	const struct rf_backend *backend;
	struct folders_collect collect;
	struct rf_abilities abilities;
	struct rf_names *names;
	struct rf_entry *entry;
	int64_t deadline_ms;
	size_t index;
	size_t kept;
	int links;
	int differ;
	int error;

	/* Asks the server for the longest name it allows. */
	server = asking->folders->options.server;
	backend = rf_server_backend(server);
	memset(&collect, 0, sizeof(collect));
	collect.server = server;
	collect.name_max = RF_NAME_MOST;
	error = rf_server_abilities(server, &abilities);
	if (error == 0)
		collect.name_max = abilities.name_max;

	/* A list may take longer than a connection is waited for. */
	rf_call_begin(&turn->call, &turn->given_up, FOLDERS_LIST_CALL_MS, 0);
	error = backend->list(turn->object, &turn->call, path, folders_each, &collect);
	if (collect.skipped != 0)
		(void)fprintf(stderr, "remotefiles: %lu names cannot be shown\n", (unsigned long)collect.skipped);

	/* A failed list keeps nothing. */
	if (error != 0) {
		free(collect.entries);
		free(collect.text);
		return error;
	}

	/* The text no longer moves, so the names can point into it. */
	for (index = 0; index < collect.count; index++)
		collect.entries[index].name = collect.text + collect.entries[index].offset;

	/* Asks what the list did not tell and follows the links, within one budget. */
	deadline_ms = folders_now_ms() + FOLDERS_LINKS_MS;
	links = 0;
	kept = 0;
	for (index = 0; index < collect.count; index++) {
		entry = &collect.entries[index];
		error = folders_resolve_entry(turn, backend, path, entry, chain, old, began_ms, deadline_ms);
		if (error == ENOENT)
			continue;

		/* A connection or a server that failed fails the list. */
		if (error != 0) {
			free(collect.entries);
			free(collect.text);
			return error;
		}

		/* Notes a link. */
		if (entry->link != 0)
			links = 1;

		/* Moves it down over those left out. */
		collect.entries[kept] = *entry;
		kept++;
	}

	/* Sorts, and keeps the first of two equal names. */
	if (kept != 0)
		qsort(collect.entries, kept, sizeof(*collect.entries), folders_entry_compare);

	/* Drops the second of two equal names. */
	collect.count = 0;
	for (index = 0; index < kept; index++) {
		differ = 1;
		if (collect.count != 0)
			differ = strcmp(collect.entries[collect.count - 1].name, collect.entries[index].name);

		/* An equal name is left out. */
		if (differ == 0)
			continue;

		/* Keeps this one. */
		collect.entries[collect.count] = collect.entries[index];
		collect.count++;
	}

	/* Makes the list of what was collected. */
	names = calloc(1, sizeof(*names));
	if (names == NULL) {
		free(collect.entries);
		free(collect.text);
		return EIO;
	}

	names->holders = 1;
	names->count = collect.count;
	names->entries = collect.entries;
	names->text = collect.text;
	names->links = links;
	result->names = names;

	/* Succeeded: the list is the result's to hand to the cache. */
	return 0;
}

/* Adds one name of a list to what is collected. */
static int
folders_each(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct folders_collect *collect;
	struct rf_entry *entries;
	struct rf_entry *entry;
	char *text;
	size_t length;
	size_t room;
	int error;

	/* A list may not be endless. */
	collect = context;
	if (collect->count >= FOLDERS_ENTRIES_MOST)
		return EFBIG;

	/* A long list keeps the server from looking silent. */
	if (collect->count % FOLDERS_HEARD_EVERY == 0)
		rf_server_heard(collect->server);

	/* Devices and names no program could use are left out. */
	error = rf_name_check(name, collect->name_max);
	if (info->kind == RF_KIND_OTHER || error != 0) {
		collect->skipped++;
		return 0;
	}

	/* Grows the text to hold the name. */
	length = strlen(name) + 1;
	if (collect->text_used + length > collect->text_room) {
		room = collect->text_room * 2;
		if (room < collect->text_used + length)
			room = collect->text_used + length + 4096;

		/* Moves the names to the larger room. */
		text = realloc(collect->text, room);
		if (text == NULL)
			return EIO;

		/* Keeps the larger room. */
		collect->text = text;
		collect->text_room = room;
	}

	/* Grows the entries to hold one more. */
	if (collect->count == collect->room) {
		room = collect->room * 2;
		if (room == 0)
			room = 64;

		/* Moves the entries to the larger room. */
		entries = realloc(collect->entries, room * sizeof(*entries));
		if (entries == NULL)
			return EIO;

		/* Keeps the larger room. */
		collect->entries = entries;
		collect->room = room;
	}

	entry = &collect->entries[collect->count];
	memset(entry, 0, sizeof(*entry));
	entry->offset = collect->text_used;
	entry->info = *info;
	entry->known = 1;
	memcpy(collect->text + collect->text_used, name, length);
	collect->text_used += length;
	collect->count++;

	/* Succeeded: the name is kept. */
	return 0;
}

/* Completes one entry of a list: its kind when untold, a link's target; ENOENT drops it. */
static int
folders_resolve_entry(
	struct rf_turn *turn,
	const struct rf_backend *backend,
	const char *folder,
	struct rf_entry *entry,
	struct folders_chain *chain,
	const struct rf_names *old,
	int64_t began_ms,
	int64_t deadline_ms)
{
	const struct rf_entry *before;
	struct rf_info own;
	struct rf_call call;
	char path[RF_PATH_MOST + 1];
	int64_t now_ms;
	int64_t left_ms;
	int known;
	int error;

	/* Only a link and a name of unknown kind need anything. */
	if (entry->info.kind != RF_KIND_NONE && entry->info.kind != RF_KIND_LINK)
		return 0;

	/* A path too long to look at is left as a file of unknown attributes. */
	error = rf_path_join(folder, entry->name, path, sizeof(path));
	now_ms = folders_now_ms();
	left_ms = deadline_ms - now_ms;
	if (error != 0 || left_ms <= 0) {
		entry->link = entry->info.kind == RF_KIND_LINK;
		entry->info.kind = RF_KIND_FILE;
		entry->info.known = 0;
		entry->known = 0;
		return 0;
	}

	/* The list did not say what the name is. */
	own = entry->info;
	if (entry->info.kind == RF_KIND_NONE) {
		if (left_ms > FOLDERS_LINK_MS)
			left_ms = FOLDERS_LINK_MS;

		/* Looks at the name within the budget. */
		rf_call_begin(&call, &turn->given_up, left_ms, 0);
		error = backend->look(turn->object, &call, path, 0, &own);
		if (error == ENOENT)
			return ENOENT;

		/* A look too slow or refused leaves a file of unknown attributes. */
		if (error == ETIMEDOUT || error == EACCES) {
			entry->info.kind = RF_KIND_FILE;
			entry->info.known = 0;
			entry->known = 0;
			return 0;
		}

		/* Any other failure is the list's. */
		if (error != 0)
			return error;

		/* A name that is no link is shown as it is. */
		if (own.kind != RF_KIND_LINK) {
			if (own.kind != RF_KIND_FILE && own.kind != RF_KIND_FOLDER)
				return ENOENT;

			/* Succeeded: the kind is known now. */
			entry->info = own;
			return 0;
		}
	}

	/* A link keeps its own time, to be compared later. */
	entry->link = 1;
	if ((own.known & RF_INFO_MODIFIED) != 0)
		entry->link_modified = own.modified;

	/* A link unchanged since a recent list keeps the kind that list saw. */
	before = NULL;
	if (old != NULL && began_ms - old->began_ms < FOLDERS_REUSE_MS)
		before = folders_names_find(old, entry->name);

	/* Reuses the kind of a link that did not change. */
	if (before != NULL &&
	    before->link != 0 &&
	    (own.known & RF_INFO_MODIFIED) != 0 &&
	    before->link_modified.tv_sec == own.modified.tv_sec &&
	    before->link_modified.tv_nsec == own.modified.tv_nsec) {
		entry->info = before->info;
		entry->info.known = 0;
		entry->info.size = 0;
		entry->known = 0;
		return 0;
	}

	/* Follows the link. */
	error = folders_follow(turn, backend, path, &own, chain, deadline_ms, &entry->info, &known);
	if (error != 0)
		return error;

	/* The attributes may not be known. */
	entry->known = known;

	/* Succeeded: the entry shows what the link leads to. */
	return 0;
}

/*
 * Finds what a link leads to and how it is shown: *known 0 when it was too slow
 * to find.  Returns an errno for a connection or server that failed.
 */
static int
folders_follow(
	struct rf_turn *turn,
	const struct rf_backend *backend,
	const char *path,
	const struct rf_info *own,
	struct folders_chain *chain,
	int64_t deadline_ms,
	struct rf_info *shown,
	int *known)
{
	struct rf_info target;
	struct rf_call call;
	int64_t now_ms;
	int64_t left_ms;
	int back;
	int error;

	/* Looks at what the link leads to. */
	*known = 1;
	now_ms = folders_now_ms();
	left_ms = deadline_ms - now_ms;
	if (left_ms > FOLDERS_LINK_MS)
		left_ms = FOLDERS_LINK_MS;

	/* Within what is left of the budget. */
	rf_call_begin(&call, &turn->given_up, left_ms, 0);
	error = backend->look(turn->object, &call, path, 1, &target);
	if (error == ETIMEDOUT) {
		memset(shown, 0, sizeof(*shown));
		shown->kind = RF_KIND_FILE;
		*known = 0;
		return 0;
	}

	/* A link to nothing, to itself or to what may not be seen is shown as broken. */
	if (error == ENOENT || error == ELOOP || error == EACCES || error == ENOTDIR) {
		folders_broken(own, shown);
		return 0;
	}

	/* Any other failure is the caller's. */
	if (error != 0)
		return error;

	/* Only a file or a folder is shown as such. */
	if (target.kind != RF_KIND_FILE && target.kind != RF_KIND_FOLDER) {
		folders_broken(own, shown);
		return 0;
	}

	/* A folder that leads back above itself would be walked into without end. */
	if (target.kind == RF_KIND_FOLDER) {
		error = folders_leads_back(turn, backend, path, &target, chain, deadline_ms, &back);
		if (error == ETIMEDOUT) {
			memset(shown, 0, sizeof(*shown));
			shown->kind = RF_KIND_FILE;
			*known = 0;
			return 0;
		}

		/* Any other failure is the caller's. */
		if (error != 0)
			return error;

		/* One leading back is shown as broken. */
		if (back != 0) {
			folders_broken(own, shown);
			return 0;
		}
	}

	*shown = target;

	/* Succeeded: the link is shown as its target. */
	return 0;
}

/* Tells whether a link to a folder leads to a folder above it, or too deep. */
static int
folders_leads_back(
	struct rf_turn *turn,
	const struct rf_backend *backend,
	const char *path,
	const struct rf_info *target,
	struct folders_chain *chain,
	int64_t deadline_ms,
	int *back)
{
	struct rf_info top;
	struct rf_call call;
	char text[RF_PATH_MOST + 1];
	int64_t now_ms;
	int64_t left_ms;
	size_t index;
	int leads;
	int error;

	/* Refused until found to lead somewhere new. */
	*back = 1;
	if (chain->links >= FOLDERS_LINK_DEPTH)
		return 0;

	/* What the link says, folded from the folder it is in. */
	now_ms = folders_now_ms();
	left_ms = deadline_ms - now_ms;
	if (left_ms > FOLDERS_LINK_MS)
		left_ms = FOLDERS_LINK_MS;

	/* Reads the link's words within the budget. */
	rf_call_begin(&call, &turn->given_up, left_ms, 0);
	error = backend->read_link(turn->object, &call, path, text, sizeof(text));
	if (error == ENOENT || error == EACCES || error == EINVAL || error == ENAMETOOLONG)
		return 0;

	/* Any other failure is the caller's. */
	if (error != 0)
		return error;

	/* Tells from the words whether it leads back. */
	leads = folders_text_leads_back(path, text);
	if (leads != 0)
		return 0;

	/* The identity finds what the words do not; the top's is asked once. */
	if ((target->known & RF_INFO_ID) == 0) {
		*back = 0;
		return 0;
	}

	/* Asks the top's identity once, as no list tells it. */
	if (chain->top_known == 0 && chain->count < FOLDERS_IDS_MOST) {
		rf_call_begin(&call, &turn->given_up, FOLDERS_LINK_MS, 0);
		error = backend->look(turn->object, &call, "", 1, &top);
		if (error == 0 && (top.known & RF_INFO_ID) != 0) {
			chain->ids[chain->count] = top.id;
			chain->count++;
		}

		/* Asked once, whatever it answered. */
		chain->top_known = 1;
	}

	/* Compares with every folder above. */
	for (index = 0; index < chain->count; index++) {
		if (chain->ids[index] == target->id)
			return 0;
	}

	*back = 0;

	/* Succeeded: the folder leads somewhere new. */
	return 0;
}

/*
 * Folds a link's target from the link's folder and tells whether it names the
 * link itself or a folder above it.  A target above the top or from the
 * server's root cannot be told from the words.
 */
static int
folders_text_leads_back(
	const char *path,
	const char *target)
{
	char folded[RF_PATH_MOST + 1];
	const char *slash;
	const char *part;
	size_t length;
	size_t used;
	size_t part_length;
	int differ;

	/* A target from the server's root says nothing here. */
	if (target[0] == '/')
		return 0;

	/* Starts from the folder the link is in. */
	used = 0;
	slash = strrchr(path, '/');
	if (slash != NULL) {
		used = (size_t)(slash - path);
		memcpy(folded, path, used);
	}

	/* Ends the folder's path. */
	folded[used] = '\0';

	/* Walks the parts of the target. */
	part = target;
	while (*part != '\0') {
		part_length = strcspn(part, "/");
		if (part_length == 2 && part[0] == '.' && part[1] == '.') {
			/* Above the top the words say no more. */
			if (used == 0)
				return 0;

			/* Takes the last name off. */
			while (used != 0 && folded[used - 1] != '/')
				used--;

			/* And the '/' before it. */
			if (used != 0)
				used--;

			/* Ends the shorter path. */
			folded[used] = '\0';
		} else if (part_length != 0 && !(part_length == 1 && part[0] == '.')) {
			if (used + 1 + part_length > RF_PATH_MOST)
				return 0;

			/* Adds a '/' after what is there. */
			if (used != 0)
				folded[used++] = '/';

			/* Appends the name. */
			memcpy(folded + used, part, part_length);
			used += part_length;
			folded[used] = '\0';
		}

		/* Steps past the part and its '/'. */
		part += part_length;
		if (*part == '/')
			part++;
	}

	/* The top is above everything. */
	if (used == 0)
		return 1;

	/* The link's own path, or a folder of it. */
	length = strlen(path);
	differ = strncmp(path, folded, used);
	if (differ == 0 && (length == used || path[used] == '/'))
		return 1;

	/* Succeeded: the words lead elsewhere. */
	return 0;
}

/* Shows a link that leads nowhere useful: a file of nothing, with the link's times. */
static void
folders_broken(
	const struct rf_info *own,
	struct rf_info *shown)
{
	*shown = *own;
	shown->kind = RF_KIND_FILE;
	shown->size = 0;
	shown->mode = 0;
	shown->known = RF_INFO_MODE | (own->known & (RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ACCESSED));
}

/* Puts the answer of a question into the cache; returns 0 or EIO.  The lock is held. */
static int
folders_store(
	struct rf_folders *folders,
	const struct rf_asking *asking,
	struct folders_result *result,
	int64_t began_ms)
{
	struct rf_node *folder;
	struct rf_node *node;
	struct rf_facts *facts;
	struct rf_names *names;
	int64_t took_ms;
	int64_t now_ms;
	int error;

	now_ms = folders_now_ms();
	took_ms = now_ms - began_ms;

	/* A list: kept on its folder unless a newer one is there. */
	if (asking->kind == FOLDERS_ASK_LIST) {
		names = result->names;
		folder = folders_node(folders, asking->folder);
		facts = NULL;
		if (folder != NULL) {
			facts = folders_facts(folders, folder);
			if (facts == NULL) {
				folders_names_release(names);
				result->names = NULL;
				return EIO;
			}
		}

		/* A newer list stays. */
		if (facts == NULL || (facts->names != NULL && facts->names->began_ms > began_ms)) {
			folders_names_release(names);
			result->names = NULL;
			return 0;
		}

		/* A list that took long to make is trusted for longer, or it would never be used. */
		names->began_ms = began_ms;
		names->until_ms = began_ms + folders->options.life_ms + 4 * took_ms;
		names->fresh_until_ms = began_ms + folders->options.fresh_ms + 2 * took_ms;
		folders_set_names(folders, facts, names);
		folders_renew_listed(folders, folder, names);
		(void)pthread_cond_signal(&folders->clock_wake);
		return 0;
	}

	/* A look at the top, or at a name in a folder. */
	if (asking->folder == 0) {
		node = rf_tree_top(folders->tree);
	} else {
		/* A folder gone meanwhile leaves the waiters to find that out. */
		folder = folders_node(folders, asking->folder);
		if (folder == NULL)
			return 0;

		/* A node with open files of another content than the answer tells goes first. */
		node = rf_tree_child(folders->tree, folder, asking->name);
		if (node != NULL)
			folders_renew(folders, node, &result->info, began_ms);

		/* Gives the name looked at its node. */
		error = rf_tree_add(folders->tree, folder, asking->name, result->info.kind, &node);
		if (error != 0)
			return EIO;
	}

	/* Keeps what was told on the node. */
	facts = folders_facts(folders, node);
	if (facts == NULL)
		return EIO;

	/* A newer word stays. */
	if (facts->told != 0 && facts->began_ms > began_ms)
		return 0;

	facts->info = result->info;
	facts->told = 1;
	facts->began_ms = began_ms;
	facts->until_ms = began_ms + folders->options.life_ms + 4 * took_ms;
	facts->link = result->link;

	/* Succeeded: the cache has the answer. */
	return 0;
}

/* Lets the cache learn from a question that failed, and makes the errno one a program may see; the lock is held. */
static void
folders_store_error(
	struct rf_folders *folders,
	const struct rf_asking *asking,
	int error)
{
	struct rf_node *folder;
	struct rf_node *node;

	/* A name that is not there is forgotten, and its folder's list is old. */
	if (asking->folder == 0)
		return;

	/* Finds the folder asked about. */
	folder = folders_node(folders, asking->folder);
	if (folder == NULL)
		return;

	/* A name not there is forgotten. */
	if (asking->kind == FOLDERS_ASK_LOOK && error == ENOENT) {
		node = rf_tree_child(folders->tree, folder, asking->name);
		if (node != NULL)
			folders_drop_gone(folders, node);

		/* The folder's list still had it. */
		folders_expire_folder(folder);
		return;
	}

	/* A folder that is gone, or is no folder now, goes with its list. */
	if (asking->kind == FOLDERS_ASK_LIST && (error == ENOENT || error == ENOTDIR)) {
		if (folder->parent != NULL) {
			folders_expire_folder(folder->parent);
			folders_drop_gone(folders, folder);
		}
	}
}

/* Takes a question out of those under way; the lock is held. */
static void
folders_unlink_asking(
	struct rf_folders *folders,
	struct rf_asking *asking)
{
	struct rf_asking **at;

	/* Unlinks the question from those under way. */
	for (at = &folders->askings; *at != NULL; at = &(*at)->next) {
		if (*at == asking) {
			*at = asking->next;
			return;
		}
	}
}

/* Answers who has waited too long and drops old lists, until the folders are halted. */
static void *
folders_clock(
	void *argument)
{
	struct rf_folders *folders;
	struct rf_waiter *expired;
	struct timespec until;
	int64_t now_ms;
	int64_t lists_ms;
	int64_t waiters_ms;
	int64_t silent_ms;
	int64_t next_ms;
	int silent;

	folders = argument;

	(void)pthread_mutex_lock(&folders->lock);

	/* Watches until the folders are halted. */
	while (folders->halted == 0) {
		now_ms = folders_now_ms();
		silent = rf_server_silent(folders->options.server, now_ms, &silent_ms);
		expired = NULL;
		waiters_ms = folders_clock_waiters(folders, now_ms, silent, &expired);
		lists_ms = folders_clock_lists(folders, now_ms);

		/* Answers without the lock, then looks again. */
		if (expired != NULL) {
			(void)pthread_mutex_unlock(&folders->lock);
			folders_answer(expired);
			(void)pthread_mutex_lock(&folders->lock);
			continue;
		}

		/* Sleeps until the next thing is due; with nothing to watch, until woken. */
		next_ms = lists_ms;
		if (waiters_ms < next_ms)
			next_ms = waiters_ms;

		/* A silence ends the waits sooner. */
		if (waiters_ms != INT64_MAX && silent_ms < next_ms)
			next_ms = silent_ms;

		/* Waits for a wake-up, or for the time. */
		if (next_ms == INT64_MAX) {
			(void)pthread_cond_wait(&folders->clock_wake, &folders->lock);
		} else {
			until.tv_sec = (time_t)(next_ms / 1000);
			until.tv_nsec = (long)(next_ms % 1000) * 1000000L;
			(void)pthread_cond_timedwait(&folders->clock_wake, &folders->lock, &until);
		}
	}

	(void)pthread_mutex_unlock(&folders->lock);

	/* Succeeded: the folders are halted. */
	return NULL;
}

/* Drops the lists too old to use; returns when the next one will be. */
static int64_t
folders_clock_lists(
	struct rf_folders *folders,
	int64_t now_ms)
{
	struct rf_facts *facts;
	struct rf_facts *next;
	int64_t due_ms;
	int64_t next_ms;

	/* Looks at every list. */
	next_ms = INT64_MAX;
	for (facts = folders->lists; facts != NULL; facts = next) {
		next = facts->list_next;

		/* A list with links is kept a while longer, so that the next one can reuse it. */
		due_ms = facts->names->until_ms;
		if (facts->names->links != 0)
			due_ms += FOLDERS_REUSE_MS;

		/* Drops the list or remembers when. */
		if (due_ms <= now_ms)
			folders_set_names(folders, facts, NULL);
		else if (due_ms < next_ms)
			next_ms = due_ms;
	}

	/* Succeeded: the time of the next drop, or INT64_MAX. */
	return next_ms;
}

/* Takes off the waiters whose time is up, or all when silent; returns the next deadline. */
static int64_t
folders_clock_waiters(
	struct rf_folders *folders,
	int64_t now_ms,
	int silent,
	struct rf_waiter **expired)
{
	struct rf_asking *asking;
	struct rf_waiter *waiter;
	struct rf_waiter **at;
	int64_t next_ms;

	/* Walks the waiters of every question. */
	next_ms = INT64_MAX;
	for (asking = folders->askings; asking != NULL; asking = asking->next) {
		at = &asking->waiters;
		while (*at != NULL) {
			waiter = *at;
			if (silent != 0 || waiter->deadline_ms <= now_ms) {
				*at = waiter->next;
				waiter->error = ETIMEDOUT;
				waiter->next = *expired;
				*expired = waiter;
				continue;
			}

			/* Keeps the first deadline. */
			if (waiter->deadline_ms < next_ms)
				next_ms = waiter->deadline_ms;

			/* Goes on to the next. */
			at = &waiter->next;
		}
	}

	/* Succeeded: the first deadline left, or INT64_MAX. */
	return next_ms;
}
