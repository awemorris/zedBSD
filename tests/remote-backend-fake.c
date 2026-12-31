/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake backend of remote-backend-fake.h: a tree of files in memory behind
 * the table a protocol fills.  One lock per server guards its tree, its plan
 * and its connections; every wait is made without it.
 */

#include "tests/remote-backend-fake.h"

#include "userland/desktop/remotefiles/names.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest file a fake server keeps. */
#define FAKE_FILE_MOST		(1ULL << 30)

/* The space a server without a limit claims to have. */
#define FAKE_ENDLESS_TOTAL	(1ULL << 40)

/* The steps a waiting call takes to look at its end. */
#define FAKE_STEP_NS		5000000L

/* The most links one path walk follows. */
#define FAKE_HOPS_MOST		8

/* The size of one piece a read gives. */
#define FAKE_PIECE		(1024U * 1024U)

/* The operations, in the order of fake_operation_names. */
enum fake_operation {
	FAKE_OPEN,
	FAKE_BROWSE,
	FAKE_LIST,
	FAKE_LOOK,
	FAKE_READ_LINK,
	FAKE_OPEN_FILE,
	FAKE_READ,
	FAKE_WRITE,
	FAKE_RESIZE,
	FAKE_FLUSH,
	FAKE_CLOSE_FILE,
	FAKE_LOOK_FILE,
	FAKE_SET_FILE,
	FAKE_SET,
	FAKE_MAKE_FOLDER,
	FAKE_REMOVE_FILE,
	FAKE_REMOVE_FOLDER,
	FAKE_RENAME,
	FAKE_SPACE,
	FAKE_OPERATIONS
};

/*
 * One file, folder or link of a fake server.  It is freed when it is out of
 * the tree and no open file or connection holds it.
 */
struct fake_entry {
	enum rf_kind kind;
	char *name;
	struct fake_entry *parent;
	struct fake_entry *children;
	struct fake_entry *next;
	unsigned mode;
	struct timespec modified;
	struct timespec changed;
	struct timespec accessed;
	uint64_t id;
	uint64_t change;
	unsigned char *bytes;
	size_t size;
	size_t capacity;
	char *target;		/* what a link leads to */
	unsigned holds;
	int removed;
};

/* An open file of a connection. */
struct rf_file {
	struct rf_file *next;
	struct fake_entry *entry;
	unsigned flags;
};

/* One connection to a fake server; dead is 0 while it works. */
struct fake_server {
	struct fake_server *next;
	struct fake_store *store;
	struct fake_entry *top;
	struct rf_file *files;
	int dead;
};

/*
 * One fake server.  It is made by rf_fake_reset and lives until the program
 * ends; lock guards everything below it.
 */
struct fake_store {
	struct fake_store *next;
	char host[256];
	pthread_mutex_t lock;
	struct fake_entry *top;
	struct rf_fake_plan plan;
	char operation[32];	/* the plan's operation, "" for any */
	unsigned passed;
	int stalled;
	uint64_t next_id;
	uint64_t used;
	unsigned calls[FAKE_OPERATIONS];
	struct fake_server *servers;
};

/* The names of the operations, as plans and rf_fake_calls write them. */
static const char *const fake_operation_names[FAKE_OPERATIONS] = {
	"open", "browse", "list", "look", "read_link", "open_file", "read", "write", "resize",
	"flush", "close_file", "look_file", "set_file", "set", "make_folder", "remove_file", "remove_folder", "rename", "space"
};

/* Every server rf_fake_reset made; guarded by fake_stores_lock. */
static struct fake_store *fake_stores;

/* Guards fake_stores. */
static pthread_mutex_t fake_stores_lock = PTHREAD_MUTEX_INITIALIZER;

static int fake_open(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void fake_stop(void *server);
static void fake_close(void *server);
static int fake_state(void *server);
static void fake_abilities(void *server, struct rf_abilities *abilities);
static int fake_browse(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);
static int fake_list(void *server, struct rf_call *call, const char *path, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int fake_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int fake_read_link(void *server, struct rf_call *call, const char *path, char *target, size_t size);
static int fake_open_file(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static int fake_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);
static int fake_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static int fake_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
static int fake_flush(void *server, struct rf_call *call, struct rf_file *file);
static int fake_close_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int fake_look_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int fake_set_file(void *server, struct rf_call *call, struct rf_file *file, unsigned which, const struct rf_info *info);
static int fake_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
static int fake_make_folder(void *server, struct rf_call *call, const char *path, unsigned mode);
static int fake_remove_file(void *server, struct rf_call *call, const char *path);
static int fake_remove_folder(void *server, struct rf_call *call, const char *path);
static int fake_rename(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);
static int fake_space(void *server, struct rf_call *call, uint64_t *total, uint64_t *left);
static struct fake_store *fake_find_store(const char *host);
static void fake_wait_step(void);
static int fake_enter(struct fake_server *server, struct rf_call *call, enum fake_operation operation, int *after);
static int fake_leave(struct fake_server *server, struct rf_call *call, int error, int after, int change);
static int fake_is_dead(struct fake_server *server);
static int fake_is_stalled(struct fake_store *store);
static struct fake_entry *fake_new_entry(struct fake_store *store, const char *name, enum rf_kind kind, unsigned mode);
static void fake_attach(struct fake_entry *folder, struct fake_entry *entry);
static void fake_detach(struct fake_entry *entry);
static void fake_free_entry(struct fake_store *store, struct fake_entry *entry);
static void fake_release(struct fake_store *store, struct fake_entry *entry);
static void fake_remove(struct fake_store *store, struct fake_entry *entry);
static void fake_remove_tree(struct fake_store *store, struct fake_entry *entry);
static struct fake_entry *fake_child(struct fake_store *store, struct fake_entry *folder, const char *name);
static int fake_walk(struct fake_store *store, struct fake_entry *from, const char *path, int follow_last, struct fake_entry **found);
static int fake_walk_parent(struct fake_store *store, struct fake_entry *from, const char *path, struct fake_entry **folder, char *name);
static void fake_apply(struct fake_store *store, struct fake_entry *entry, unsigned which, const struct rf_info *info);
static void fake_info(struct fake_store *store, const struct fake_entry *entry, struct rf_info *info);
static struct timespec fake_now(const struct fake_store *store);
static struct timespec fake_round(const struct fake_store *store, struct timespec time);
static int fake_resize_entry(struct fake_store *store, struct fake_entry *entry, uint64_t size);
static int fake_write_requests(struct fake_store *store, struct fake_entry *entry, uint64_t offset, const unsigned char *bytes, size_t size);
static int fake_store_bytes(struct fake_entry *entry, size_t size);
static void fake_changed(struct fake_store *store, struct fake_entry *entry);

/* The table of the fake backend. */
const struct rf_backend rf_fake_backend = {
	"fake",
	"Fake",
	1,
	RF_FIELD_USER | RF_FIELD_PASSWORD | RF_FIELD_FOLDER,
	fake_open,
	fake_stop,
	fake_close,
	fake_state,
	fake_abilities,
	fake_browse,
	fake_list,
	fake_look,
	fake_read_link,
	fake_open_file,
	fake_read,
	fake_write,
	fake_resize,
	fake_flush,
	fake_close_file,
	fake_look_file,
	fake_set_file,
	fake_set,
	fake_make_folder,
	fake_remove_file,
	fake_remove_folder,
	fake_rename,
	fake_space
};

/*
 * Makes the server of a host anew, empty and with the plain plan.
 */
void
rf_fake_reset(
	const char *host)
{
	struct fake_store *store;

	/* Makes the store the first time the host is named. */
	store = fake_find_store(host);
	if (store == NULL) {
		store = calloc(1, sizeof(*store));
		if (store == NULL)
			abort();

		(void)strncpy(store->host, host, sizeof(store->host) - 1);
		(void)pthread_mutex_init(&store->lock, NULL);
		store->next_id = 1;

		(void)pthread_mutex_lock(&fake_stores_lock);
		store->next = fake_stores;
		fake_stores = store;
		(void)pthread_mutex_unlock(&fake_stores_lock);
	}

	/* Empties the tree. */
	(void)pthread_mutex_lock(&store->lock);

	if (store->top != NULL)
		fake_remove_tree(store, store->top);
	store->top = fake_new_entry(store, "", RF_KIND_FOLDER, 0700);
	if (store->top == NULL)
		abort();

	/* Forgets what was counted and planned. */
	memset(store->calls, 0, sizeof(store->calls));
	rf_fake_plain(&store->plan);
	store->operation[0] = '\0';
	store->passed = 0;
	store->stalled = 0;
	store->used = 0;

	(void)pthread_mutex_unlock(&store->lock);
}

/*
 * Fills the plan of a server that does all it can and fails nothing.
 */
void
rf_fake_plain(
	struct rf_fake_plan *plan)
{
	memset(plan, 0, sizeof(*plan));
	plan->can = RF_CAN_REPLACE | RF_CAN_MODE | RF_CAN_TIME | RF_CAN_SPACE | RF_CAN_FLUSH | RF_CAN_FOLLOW_LINK;
	plan->grain_ns = 1;
	plan->room = UINT64_MAX;
}

/*
 * Changes how a server behaves.
 */
void
rf_fake_set(
	const char *host,
	const struct rf_fake_plan *plan)
{
	struct fake_store *store;

	store = fake_find_store(host);
	if (store == NULL)
		abort();

	(void)pthread_mutex_lock(&store->lock);

	store->plan = *plan;
	store->operation[0] = '\0';
	if (plan->operation != NULL)
		(void)strncpy(store->operation, plan->operation, sizeof(store->operation) - 1);
	store->plan.operation = NULL;
	store->passed = 0;

	(void)pthread_mutex_unlock(&store->lock);
}

/*
 * Writes a whole file as another client would, making the folders above it.
 */
int
rf_fake_put(
	const char *host,
	const char *path,
	const void *bytes,
	size_t size,
	unsigned mode,
	int64_t modified_s)
{
	struct fake_store *store;
	struct fake_entry *folder;
	struct fake_entry *entry;
	char name[RF_PATH_MOST + 1];
	const char *at;
	size_t length;
	struct timespec modified;
	int error;

	store = fake_find_store(host);
	if (store == NULL)
		return ENOENT;

	(void)pthread_mutex_lock(&store->lock);

	/* Makes the folders above the last part. */
	folder = store->top;
	at = path;
	error = 0;
	for (;;) {
		length = strcspn(at, "/");
		memcpy(name, at, length);
		name[length] = '\0';
		if (at[length] == '\0')
			break;

		entry = fake_child(store, folder, name);
		if (entry == NULL) {
			entry = fake_new_entry(store, name, RF_KIND_FOLDER, 0755);
			if (entry == NULL) {
				error = ENOMEM;
				break;
			}

			fake_attach(folder, entry);
		}

		folder = entry;
		at += length + 1;
	}

	/* Writes the file over, or makes it. */
	entry = NULL;
	if (error == 0) {
		entry = fake_child(store, folder, name);
		if (entry == NULL) {
			entry = fake_new_entry(store, name, RF_KIND_FILE, mode);
			if (entry == NULL)
				error = ENOMEM;
			else
				fake_attach(folder, entry);
		} else if (entry->kind != RF_KIND_FILE) {
			error = EISDIR;
		}
	}

	if (error == 0) {
		store->used -= entry->size;
		entry->size = 0;
		error = fake_store_bytes(entry, size);
	}

	if (error == 0) {
		if (size != 0)
			memcpy(entry->bytes, bytes, size);
		entry->size = size;
		store->used += size;
		entry->mode = mode & 07777U;
		modified.tv_sec = (time_t)modified_s;
		modified.tv_nsec = 0;
		fake_changed(store, entry);
		entry->modified = fake_round(store, modified);
	}

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	return 0;
}

/*
 * Makes a link as another client would.
 */
int
rf_fake_link(
	const char *host,
	const char *path,
	const char *target)
{
	struct fake_store *store;
	struct fake_entry *folder;
	struct fake_entry *entry;
	char name[RF_PATH_MOST + 1];
	int error;

	store = fake_find_store(host);
	if (store == NULL)
		return ENOENT;

	(void)pthread_mutex_lock(&store->lock);

	error = fake_walk_parent(store, store->top, path, &folder, name);
	entry = NULL;
	if (error == 0) {
		entry = fake_child(store, folder, name);
		if (entry != NULL)
			error = EEXIST;
	}

	if (error == 0) {
		entry = fake_new_entry(store, name, RF_KIND_LINK, 0777);
		if (entry == NULL)
			error = ENOMEM;
	}

	if (error == 0) {
		entry->target = strdup(target);
		if (entry->target == NULL) {
			fake_free_entry(store, entry);
			error = ENOMEM;
		} else {
			fake_attach(folder, entry);
		}
	}

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	return 0;
}

/*
 * Removes a name and all below it as another client would.
 */
int
rf_fake_take(
	const char *host,
	const char *path)
{
	struct fake_store *store;
	struct fake_entry *entry;
	int error;

	store = fake_find_store(host);
	if (store == NULL)
		return ENOENT;

	(void)pthread_mutex_lock(&store->lock);

	error = fake_walk(store, store->top, path, 0, &entry);
	if (error == 0 && entry == store->top)
		error = EBUSY;
	if (error == 0)
		fake_remove_tree(store, entry);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	return 0;
}

/*
 * Copies a file's bytes out of a server.
 */
int
rf_fake_get(
	const char *host,
	const char *path,
	void **bytes,
	size_t *size)
{
	struct fake_store *store;
	struct fake_entry *entry;
	unsigned char *copy;
	int error;

	store = fake_find_store(host);
	if (store == NULL)
		return ENOENT;

	(void)pthread_mutex_lock(&store->lock);

	error = fake_walk(store, store->top, path, 1, &entry);
	if (error == 0 && entry->kind != RF_KIND_FILE)
		error = EISDIR;

	if (error == 0) {
		copy = malloc(entry->size + 1);
		if (copy == NULL) {
			error = ENOMEM;
		} else {
			if (entry->size != 0)
				memcpy(copy, entry->bytes, entry->size);
			*bytes = copy;
			*size = entry->size;
		}
	}

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	return 0;
}

/*
 * Counts the calls of one operation since the reset.
 */
unsigned
rf_fake_calls(
	const char *host,
	const char *operation)
{
	struct fake_store *store;
	unsigned count;
	int index;
	int differ;

	store = fake_find_store(host);
	if (store == NULL)
		return 0;

	count = 0;
	(void)pthread_mutex_lock(&store->lock);

	for (index = 0; index < FAKE_OPERATIONS; index++) {
		differ = strcmp(fake_operation_names[index], operation);
		if (differ == 0)
			count = store->calls[index];
	}

	(void)pthread_mutex_unlock(&store->lock);

	return count;
}

/*
 * Ends every open connection of a server.
 */
void
rf_fake_cut(
	const char *host)
{
	struct fake_store *store;
	struct fake_server *server;

	store = fake_find_store(host);
	if (store == NULL)
		return;

	(void)pthread_mutex_lock(&store->lock);

	for (server = store->servers; server != NULL; server = server->next)
		server->dead = ENOTCONN;

	(void)pthread_mutex_unlock(&store->lock);
}

/*
 * Stops or starts a server's answering.
 */
void
rf_fake_stall(
	const char *host,
	int on)
{
	struct fake_store *store;

	store = fake_find_store(host);
	if (store == NULL)
		return;

	(void)pthread_mutex_lock(&store->lock);

	store->stalled = on;

	(void)pthread_mutex_unlock(&store->lock);
}

/* Connects to a server and takes the folder of the target as the top. */
static int
fake_open(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	struct fake_store *store;
	struct fake_server *made;
	struct fake_entry *folder;
	int after;
	int error;

	(void)asker;

	store = fake_find_store(target->host);
	if (store == NULL)
		return EADDRNOTAVAIL;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->store = store;

	error = fake_enter(made, call, FAKE_OPEN, &after);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The folder of the target is the top of this connection. */
	folder = store->top;
	if (target->folder[0] != '\0')
		error = fake_walk(store, store->top, target->folder, 1, &folder);
	if (error == 0 && folder->kind != RF_KIND_FOLDER)
		error = ENOTDIR;

	if (error == 0 && after == 0) {
		folder->holds++;
		made->top = folder;
		made->next = store->servers;
		store->servers = made;
	}

	error = fake_leave(made, call, error, after, 0);
	if (error != 0) {
		free(made);
		return error;
	}

	*server = made;

	/* Succeeded: the connection works. */
	return 0;
}

/* Ends the connection's calls. */
static void
fake_stop(
	void *server)
{
	struct fake_server *fake;

	fake = server;

	(void)pthread_mutex_lock(&fake->store->lock);

	fake->dead = ENOTCONN;

	(void)pthread_mutex_unlock(&fake->store->lock);
}

/* Lets go of the connection and of the files still open on it. */
static void
fake_close(
	void *server)
{
	struct fake_server *fake;
	struct fake_server **at;
	struct fake_store *store;
	struct rf_file *file;

	fake = server;
	store = fake->store;

	(void)pthread_mutex_lock(&store->lock);

	while (fake->files != NULL) {
		file = fake->files;
		fake->files = file->next;
		fake_release(store, file->entry);
		free(file);
	}

	fake_release(store, fake->top);

	for (at = &store->servers; *at != NULL; at = &(*at)->next) {
		if (*at == fake) {
			*at = fake->next;
			break;
		}
	}

	(void)pthread_mutex_unlock(&store->lock);

	free(fake);
}

/* Tells whether the connection works. */
static int
fake_state(
	void *server)
{
	int dead;

	dead = fake_is_dead(server);

	return dead;
}

/* Tells what the server can do. */
static void
fake_abilities(
	void *server,
	struct rf_abilities *abilities)
{
	struct fake_server *fake;

	fake = server;

	(void)pthread_mutex_lock(&fake->store->lock);

	abilities->can = fake->store->plan.can;
	abilities->time_grain_ns = fake->store->plan.grain_ns;
	abilities->read_best = 65536;
	abilities->write_best = 65536;
	abilities->name_max = RF_NAME_MOST;
	abilities->read_only = fake->store->plan.read_only;

	(void)pthread_mutex_unlock(&fake->store->lock);
}

/* Lists the folders at the top of the server, which stand for its shares. */
static int
fake_browse(
	void *server,
	struct rf_call *call,
	int (*each)(void *context, const char *name, const char *note),
	void *context)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	char names[64][RF_NAME_MOST + 1];
	size_t count;
	size_t index;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_BROWSE, &after);
	if (error != 0)
		return error;

	count = 0;
	if ((fake->store->plan.can & RF_CAN_BROWSE) == 0) {
		error = EOPNOTSUPP;
	} else {
		for (entry = fake->store->top->children; entry != NULL && count < 64; entry = entry->next) {
			if (entry->kind == RF_KIND_FOLDER) {
				(void)strcpy(names[count], entry->name);
				count++;
			}
		}
	}

	error = fake_leave(fake, call, error, after, 0);
	if (error != 0)
		return error;

	for (index = 0; index < count; index++) {
		error = each(context, names[index], "");
		if (error != 0)
			return error;
	}

	return 0;
}

/* Gives every name of a folder, from a copy taken under the lock. */
static int
fake_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct fake_server *fake;
	struct fake_entry *folder;
	struct fake_entry *entry;
	struct rf_info *infos;
	char (*names)[RF_NAME_MOST + 1];
	size_t count;
	size_t index;
	int after;
	int error;

	fake = server;
	infos = NULL;
	names = NULL;

	error = fake_enter(fake, call, FAKE_LIST, &after);
	if (error != 0)
		return error;

	count = 0;
	error = fake_walk(fake->store, fake->top, path, 1, &folder);
	if (error == 0 && folder->kind != RF_KIND_FOLDER)
		error = ENOTDIR;

	if (error == 0) {
		for (entry = folder->children; entry != NULL; entry = entry->next)
			count++;
		infos = calloc(count + 1, sizeof(*infos));
		names = calloc(count + 1, sizeof(*names));
		if (infos == NULL || names == NULL)
			error = ENOMEM;
	}

	if (error == 0) {
		index = 0;
		for (entry = folder->children; entry != NULL; entry = entry->next) {
			(void)strcpy(names[index], entry->name);
			fake_info(fake->store, entry, &infos[index]);
			index++;
		}
	}

	error = fake_leave(fake, call, error, after, 0);
	if (error == 0) {
		for (index = 0; index < count; index++) {
			error = each(context, names[index], &infos[index]);
			if (error != 0)
				break;
			rf_call_progress(call);
		}
	}

	free(infos);
	free(names);

	if (error != 0)
		return error;

	return 0;
}

/* Tells about one name. */
static int
fake_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_LOOK, &after);
	if (error != 0)
		return error;

	error = fake_walk(fake->store, fake->top, path, follow, &entry);
	if (error == 0)
		fake_info(fake->store, entry, info);

	error = fake_leave(fake, call, error, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Reads what a link leads to. */
static int
fake_read_link(
	void *server,
	struct rf_call *call,
	const char *path,
	char *target,
	size_t size)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	size_t length;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_READ_LINK, &after);
	if (error != 0)
		return error;

	error = 0;
	entry = NULL;
	if ((fake->store->plan.can & RF_CAN_FOLLOW_LINK) == 0)
		error = EOPNOTSUPP;
	if (error == 0)
		error = fake_walk(fake->store, fake->top, path, 0, &entry);
	if (error == 0 && entry->kind != RF_KIND_LINK)
		error = EINVAL;

	if (error == 0) {
		length = strlen(entry->target);
		if (length >= size)
			error = ENAMETOOLONG;
		else
			memcpy(target, entry->target, length + 1);
	}

	error = fake_leave(fake, call, error, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Opens a file, making it when asked to. */
static int
fake_open_file(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	struct fake_server *fake;
	struct fake_store *store;
	struct fake_entry *folder;
	struct fake_entry *entry;
	struct fake_entry *taken;
	struct rf_file *made;
	char name[RF_PATH_MOST + 1];
	int after;
	int error;
	int change;

	fake = server;
	store = fake->store;

	error = fake_enter(fake, call, FAKE_OPEN_FILE, &after);
	if (error != 0)
		return error;

	change = 0;
	entry = NULL;
	made = NULL;
	if ((flags & (RF_OPEN_WRITE | RF_OPEN_NEW)) != 0 && store->plan.read_only != 0)
		error = EROFS;

	if (error == 0 && (flags & RF_OPEN_NEW) != 0) {
		change = 1;
		error = fake_walk_parent(store, fake->top, path, &folder, name);
		taken = NULL;
		if (error == 0)
			taken = fake_child(store, folder, name);
		if (taken != NULL)
			error = EEXIST;
		if (error == 0) {
			if ((store->plan.can & RF_CAN_MODE) == 0)
				mode = 0644;
			entry = fake_new_entry(store, name, RF_KIND_FILE, mode);
			if (entry == NULL)
				error = ENOMEM;
			else
				fake_attach(folder, entry);
		}
	} else if (error == 0) {
		error = fake_walk(store, fake->top, path, 1, &entry);
		if (error == 0 && entry->kind == RF_KIND_FOLDER)
			error = EISDIR;
		if (error == 0 && entry->kind != RF_KIND_FILE)
			error = EACCES;
	}

	/* The handle is made last, so that a cut connection keeps none. */
	if (error == 0 && after == 0) {
		made = calloc(1, sizeof(*made));
		if (made == NULL) {
			error = ENOMEM;
		} else {
			made->entry = entry;
			made->flags = flags;
			made->next = fake->files;
			fake->files = made;
			entry->holds++;
			if (info != NULL)
				fake_info(store, entry, info);
		}
	}

	error = fake_leave(fake, call, error, after, change);
	if (error != 0)
		return error;

	*file = made;

	return 0;
}

/* Gives a file's bytes to sink in pieces, copying each under the lock. */
static int
fake_read(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size),
	void *context,
	uint64_t *end)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	unsigned char *piece;
	uint64_t left;
	uint64_t at;
	size_t size;
	int after;
	int error;
	int ended;
	int dead;

	fake = server;

	error = fake_enter(fake, call, FAKE_READ, &after);
	if (error != 0)
		return error;

	entry = file->entry;
	if ((file->flags & RF_OPEN_READ) == 0)
		error = EACCES;

	/* The end is told when the file is shorter than what was asked for. */
	left = 0;
	if (error == 0 && offset < entry->size) {
		left = entry->size - offset;
		if (length < left)
			left = length;
	}

	if (error == 0 && (offset > entry->size || length > entry->size - offset))
		*end = entry->size;

	error = fake_leave(fake, call, error, after, 0);
	if (error != 0)
		return error;
	if (left == 0)
		return 0;

	piece = malloc(FAKE_PIECE);
	if (piece == NULL)
		return ENOMEM;

	at = offset;
	while (left != 0) {
		/* Ends between two pieces when the call ended or the connection did. */
		ended = rf_call_ended(call);
		if (ended != 0) {
			error = ended;
			break;
		}

		dead = fake_is_dead(fake);
		if (dead != 0) {
			error = dead;
			break;
		}

		/* Copies the piece; the file may have shrunk since the last one. */
		(void)pthread_mutex_lock(&fake->store->lock);

		size = 0;
		if (at < entry->size) {
			size = FAKE_PIECE;
			if (left < size)
				size = (size_t)left;
			if (entry->size - at < size)
				size = (size_t)(entry->size - at);
			memcpy(piece, entry->bytes + at, size);
		} else {
			*end = entry->size;
		}

		(void)pthread_mutex_unlock(&fake->store->lock);

		if (size == 0)
			break;
		error = sink(context, at, piece, size);
		if (error != 0)
			break;
		rf_call_progress(call);
		at += size;
		left -= size;
	}

	free(piece);

	if (error != 0)
		return error;

	return 0;
}

/* Writes bytes into a file, growing it as needed. */
static int
fake_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	size_t head;
	int grown;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_WRITE, &after);
	if (error != 0)
		return error;

	entry = file->entry;
	if ((file->flags & RF_OPEN_WRITE) == 0)
		error = EACCES;
	if (error == 0 && fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0 && (offset > FAKE_FILE_MOST || size > FAKE_FILE_MOST - offset))
		error = EFBIG;

	/* A write whose connection goes may have had only some of its requests done. */
	if (error == 0 && after != 0 && fake->store->plan.request != 0) {
		error = fake_write_requests(fake->store, entry, offset, bytes, size);
		error = fake_leave(fake, call, error, after, 1);
		return error;
	}

	if (error == 0 && offset + size > entry->size) {
		error = fake_resize_entry(fake->store, entry, offset + size);

		/* With partial, the head of it that fits is written and the rest is refused. */
		if (error == ENOSPC && fake->store->plan.partial != 0 && offset < entry->size + fake->store->plan.room) {
			head = (size_t)(entry->size + fake->store->plan.room - offset);
			grown = fake_resize_entry(fake->store, entry, offset + head);
			if (grown == 0) {
				memcpy(entry->bytes + offset, bytes, head);
				fake_changed(fake->store, entry);
			}
		}
	}

	if (error == 0 && size != 0) {
		memcpy(entry->bytes + offset, bytes, size);
		fake_changed(fake->store, entry);
	}

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Grows or shrinks a file. */
static int
fake_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	struct fake_server *fake;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_RESIZE, &after);
	if (error != 0)
		return error;

	if ((file->flags & RF_OPEN_WRITE) == 0)
		error = EACCES;
	if (error == 0 && fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		error = fake_resize_entry(fake->store, file->entry, size);
	if (error == 0)
		fake_changed(fake->store, file->entry);

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Has nothing to write out, since memory is all there is. */
static int
fake_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	int after;
	int error;

	(void)file;

	error = fake_enter(server, call, FAKE_FLUSH, &after);
	if (error != 0)
		return error;

	error = fake_leave(server, call, 0, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Lets go of an open file, whatever the answer is. */
static int
fake_close_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	struct fake_server *fake;
	struct rf_file **at;
	int after;
	int error;
	int entered;

	fake = server;

	entered = fake_enter(fake, call, FAKE_CLOSE_FILE, &after);
	if (entered != 0)
		(void)pthread_mutex_lock(&fake->store->lock);
	else if (info != NULL)
		fake_info(fake->store, file->entry, info);

	for (at = &fake->files; *at != NULL; at = &(*at)->next) {
		if (*at == file) {
			*at = file->next;
			break;
		}
	}

	fake_release(fake->store, file->entry);
	free(file);

	if (entered != 0) {
		(void)pthread_mutex_unlock(&fake->store->lock);
		return entered;
	}

	error = fake_leave(fake, call, 0, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Tells about an open file, which lives on when its name is gone. */
static int
fake_look_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	struct fake_server *fake;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_LOOK_FILE, &after);
	if (error != 0)
		return error;

	fake_info(fake->store, file->entry, info);

	error = fake_leave(fake, call, 0, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Sets mode and times of an open file; nothing to set asks nothing. */
static int
fake_set_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	struct fake_server *fake;
	int after;
	int error;

	fake = server;

	if (which == 0)
		return 0;

	error = fake_enter(fake, call, FAKE_SET_FILE, &after);
	if (error != 0)
		return error;

	if (fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		fake_apply(fake->store, file->entry, which, info);

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Sets mode and times. */
static int
fake_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_SET, &after);
	if (error != 0)
		return error;

	if (fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		error = fake_walk(fake->store, fake->top, path, 1, &entry);

	if (error == 0)
		fake_apply(fake->store, entry, which, info);

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Makes a folder. */
static int
fake_make_folder(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned mode)
{
	struct fake_server *fake;
	struct fake_entry *folder;
	struct fake_entry *entry;
	struct fake_entry *taken;
	char name[RF_PATH_MOST + 1];
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_MAKE_FOLDER, &after);
	if (error != 0)
		return error;

	if (fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		error = fake_walk_parent(fake->store, fake->top, path, &folder, name);
	taken = NULL;
	if (error == 0)
		taken = fake_child(fake->store, folder, name);
	if (taken != NULL)
		error = EEXIST;

	if (error == 0) {
		if ((fake->store->plan.can & RF_CAN_MODE) == 0)
			mode = 0755;
		entry = fake_new_entry(fake->store, name, RF_KIND_FOLDER, mode);
		if (entry == NULL)
			error = ENOMEM;
		else
			fake_attach(folder, entry);
	}

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Removes a file or a link. */
static int
fake_remove_file(
	void *server,
	struct rf_call *call,
	const char *path)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_REMOVE_FILE, &after);
	if (error != 0)
		return error;

	if (fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		error = fake_walk(fake->store, fake->top, path, 0, &entry);
	if (error == 0 && entry->kind == RF_KIND_FOLDER)
		error = EISDIR;
	if (error == 0)
		fake_remove(fake->store, entry);

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Removes an empty folder. */
static int
fake_remove_folder(
	void *server,
	struct rf_call *call,
	const char *path)
{
	struct fake_server *fake;
	struct fake_entry *entry;
	int after;
	int error;

	fake = server;

	error = fake_enter(fake, call, FAKE_REMOVE_FOLDER, &after);
	if (error != 0)
		return error;

	if (fake->store->plan.read_only != 0)
		error = EROFS;
	if (error == 0)
		error = fake_walk(fake->store, fake->top, path, 0, &entry);
	if (error == 0 && entry == fake->top)
		error = EBUSY;
	if (error == 0 && entry->kind != RF_KIND_FOLDER)
		error = ENOTDIR;
	if (error == 0 && entry->children != NULL)
		error = ENOTEMPTY;
	if (error == 0)
		fake_remove(fake->store, entry);

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Renames, replacing only when asked to. */
static int
fake_rename(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	struct fake_server *fake;
	struct fake_store *store;
	struct fake_entry *source;
	struct fake_entry *folder;
	struct fake_entry *target;
	struct fake_entry *above;
	char name[RF_PATH_MOST + 1];
	char *copy;
	int after;
	int error;

	fake = server;
	store = fake->store;

	error = fake_enter(fake, call, FAKE_RENAME, &after);
	if (error != 0)
		return error;

	source = NULL;
	folder = NULL;
	target = NULL;
	if (store->plan.read_only != 0)
		error = EROFS;
	if (error == 0 && (flags & RF_RENAME_REPLACE) != 0 && (store->plan.can & RF_CAN_REPLACE) == 0)
		error = EOPNOTSUPP;
	if (error == 0)
		error = fake_walk(store, fake->top, from, 0, &source);
	if (error == 0 && source == fake->top)
		error = EBUSY;
	if (error == 0)
		error = fake_walk_parent(store, fake->top, to, &folder, name);

	/* A folder cannot go into itself. */
	if (error == 0 && source->kind == RF_KIND_FOLDER) {
		for (above = folder; above != NULL; above = above->parent) {
			if (above == source)
				error = EINVAL;
		}
	}

	if (error == 0) {
		target = fake_child(store, folder, name);
		if (target == source)
			target = NULL;
		if (target != NULL && (flags & RF_RENAME_REPLACE) == 0)
			error = EEXIST;
		else if (target != NULL && target->kind == RF_KIND_FOLDER && source->kind != RF_KIND_FOLDER)
			error = EISDIR;
		else if (target != NULL && target->kind != RF_KIND_FOLDER && source->kind == RF_KIND_FOLDER)
			error = ENOTDIR;
		else if (target != NULL && target->children != NULL)
			error = ENOTEMPTY;
	}

	if (error == 0) {
		copy = strdup(name);
		if (copy == NULL) {
			error = ENOMEM;
		} else {
			if (target != NULL)
				fake_remove(store, target);
			fake_detach(source);
			free(source->name);
			source->name = copy;
			fake_attach(folder, source);
			source->changed = fake_now(store);
		}
	}

	error = fake_leave(fake, call, error, after, 1);
	if (error != 0)
		return error;

	return 0;
}

/* Tells how much room there is. */
static int
fake_space(
	void *server,
	struct rf_call *call,
	uint64_t *total,
	uint64_t *left)
{
	struct fake_server *fake;
	struct fake_store *store;
	int after;
	int error;

	fake = server;
	store = fake->store;

	error = fake_enter(fake, call, FAKE_SPACE, &after);
	if (error != 0)
		return error;

	if ((store->plan.can & RF_CAN_SPACE) == 0) {
		error = EOPNOTSUPP;
	} else if (store->plan.room != UINT64_MAX) {
		*total = store->used + store->plan.room;
		*left = store->plan.room;
	} else {
		*total = FAKE_ENDLESS_TOTAL;
		*left = 0;
		if (store->used < FAKE_ENDLESS_TOTAL)
			*left = FAKE_ENDLESS_TOTAL - store->used;
	}

	error = fake_leave(fake, call, error, after, 0);
	if (error != 0)
		return error;

	return 0;
}

/* Finds the store of a host, NULL when none was made. */
static struct fake_store *
fake_find_store(
	const char *host)
{
	struct fake_store *store;
	int differ;

	(void)pthread_mutex_lock(&fake_stores_lock);

	for (store = fake_stores; store != NULL; store = store->next) {
		differ = strcmp(store->host, host);
		if (differ == 0)
			break;
	}

	(void)pthread_mutex_unlock(&fake_stores_lock);

	return store;
}

/* Waits for one step of a waiting call. */
static void
fake_wait_step(
	void)
{
	struct timespec step;

	step.tv_sec = 0;
	step.tv_nsec = FAKE_STEP_NS;
	(void)nanosleep(&step, NULL);
}

/*
 * Passes one call through the plan: counts it, waits, and decides what becomes
 * of it.  Returns 0 with the store locked when the operation is to be done,
 * else the errno with the lock let go of.  *after is set when the connection
 * is to end once it is done.
 */
static int
fake_enter(
	struct fake_server *server,
	struct rf_call *call,
	enum fake_operation operation,
	int *after)
{
	struct fake_store *store;
	int delay_ms;
	int waited_ms;
	int stalled;
	int dead;
	int ended;
	int differ;
	int error;

	store = server->store;
	*after = 0;

	(void)pthread_mutex_lock(&store->lock);

	store->calls[operation]++;
	delay_ms = store->plan.delay_ms;

	(void)pthread_mutex_unlock(&store->lock);

	/* Waits out the delay, then the stall, watching for the call's end. */
	waited_ms = 0;
	for (;;) {
		ended = rf_call_ended(call);
		if (ended != 0)
			return ended;
		dead = fake_is_dead(server);
		if (dead != 0)
			return dead;

		stalled = fake_is_stalled(store);
		if (waited_ms >= delay_ms && stalled == 0)
			break;

		fake_wait_step();
		waited_ms += (int)(FAKE_STEP_NS / 1000000L);
	}

	(void)pthread_mutex_lock(&store->lock);

	if (server->dead != 0) {
		error = server->dead;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* The plan's trouble comes to the calls of its operation, after the first few. */
	differ = 0;
	if (store->operation[0] != '\0')
		differ = strcmp(store->operation, fake_operation_names[operation]);
	if (differ == 0 && (store->plan.error != 0 || store->plan.cut != 0)) {
		if (store->passed < store->plan.after) {
			store->passed++;
		} else if (store->plan.error != 0) {
			error = store->plan.error;
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		} else if (store->plan.cut == 1) {
			store->plan.cut = 0;
			server->dead = ENOTCONN;
			(void)pthread_mutex_unlock(&store->lock);
			return ENOTCONN;
		} else {
			store->plan.cut = 0;
			*after = 1;
		}
	}

	/* Succeeded: the caller does the operation with the store locked. */
	return 0;
}

/* Ends the connection when planned, and lets go of the store. */
static int
fake_leave(
	struct fake_server *server,
	struct rf_call *call,
	int error,
	int after,
	int change)
{
	/* A connection cut after a change leaves it unknown whether it happened. */
	if (after != 0) {
		server->dead = ENOTCONN;
		error = ENOTCONN;
		if (change != 0)
			call->unsure = 1;
	}

	(void)pthread_mutex_unlock(&server->store->lock);

	if (error != 0)
		return error;

	return 0;
}

/* Reads why the connection ended, 0 while it works. */
static int
fake_is_dead(
	struct fake_server *server)
{
	int dead;

	(void)pthread_mutex_lock(&server->store->lock);

	dead = server->dead;

	(void)pthread_mutex_unlock(&server->store->lock);

	return dead;
}

/* Reads whether the server answers. */
static int
fake_is_stalled(
	struct fake_store *store)
{
	int stalled;

	(void)pthread_mutex_lock(&store->lock);

	stalled = store->stalled;

	(void)pthread_mutex_unlock(&store->lock);

	return stalled;
}

/* Makes an entry that is in no folder yet. */
static struct fake_entry *
fake_new_entry(
	struct fake_store *store,
	const char *name,
	enum rf_kind kind,
	unsigned mode)
{
	struct fake_entry *entry;

	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return NULL;

	entry->name = strdup(name);
	if (entry->name == NULL) {
		free(entry);
		return NULL;
	}

	entry->kind = kind;
	entry->mode = mode & 07777U;
	entry->id = store->next_id;
	store->next_id++;
	entry->change = 1;
	entry->modified = fake_now(store);
	entry->changed = entry->modified;
	entry->accessed = entry->modified;

	return entry;
}

/* Puts an entry into a folder. */
static void
fake_attach(
	struct fake_entry *folder,
	struct fake_entry *entry)
{
	entry->parent = folder;
	entry->next = folder->children;
	folder->children = entry;
}

/* Takes an entry out of its folder. */
static void
fake_detach(
	struct fake_entry *entry)
{
	struct fake_entry **at;

	if (entry->parent == NULL)
		return;

	for (at = &entry->parent->children; *at != NULL; at = &(*at)->next) {
		if (*at == entry) {
			*at = entry->next;
			break;
		}
	}

	entry->parent = NULL;
	entry->next = NULL;
}

/* Frees an entry that nothing holds. */
static void
fake_free_entry(
	struct fake_store *store,
	struct fake_entry *entry)
{
	store->used -= entry->size;
	free(entry->name);
	free(entry->bytes);
	free(entry->target);
	free(entry);
}

/* Drops one hold, freeing an entry that was removed and is held no more. */
static void
fake_release(
	struct fake_store *store,
	struct fake_entry *entry)
{
	entry->holds--;
	if (entry->holds == 0 && entry->removed != 0)
		fake_free_entry(store, entry);
}

/* Takes one entry without children out of the server. */
static void
fake_remove(
	struct fake_store *store,
	struct fake_entry *entry)
{
	fake_detach(entry);
	entry->removed = 1;
	if (entry->holds == 0)
		fake_free_entry(store, entry);
}

/* Takes an entry and all below it out, the deepest first. */
static void
fake_remove_tree(
	struct fake_store *store,
	struct fake_entry *entry)
{
	struct fake_entry *at;
	struct fake_entry *up;

	at = entry;
	for (;;) {
		while (at->children != NULL)
			at = at->children;

		up = at->parent;
		if (at == entry) {
			fake_remove(store, at);
			break;
		}

		fake_remove(store, at);
		at = up;
	}
}

/* Finds a name in a folder, without regard to case on a server that folds it. */
static struct fake_entry *
fake_child(
	struct fake_store *store,
	struct fake_entry *folder,
	const char *name)
{
	struct fake_entry *entry;
	int same;
	int differ;

	for (entry = folder->children; entry != NULL; entry = entry->next) {
		differ = strcmp(entry->name, name);
		if (differ == 0)
			break;
		if ((store->plan.can & RF_CAN_FOLD) != 0) {
			same = rf_name_folded(entry->name, name);
			if (same != 0)
				break;
		}
	}

	return entry;
}

/*
 * Walks a path from a folder, following the links on the way, and the last one
 * when asked.  A link's target is taken from its folder, or from the server's
 * top when it starts with "/".
 */
static int
fake_walk(
	struct fake_store *store,
	struct fake_entry *from,
	const char *path,
	int follow_last,
	struct fake_entry **found)
{
	char pending[2 * RF_PATH_MOST + 2];
	char rest[2 * RF_PATH_MOST + 2];
	struct fake_entry *at;
	struct fake_entry *next;
	char name[RF_PATH_MOST + 1];
	size_t length;
	size_t target_length;
	size_t rest_length;
	char *part;
	int hops;
	int differ;

	(void)strncpy(pending, path, sizeof(pending) - 1);
	pending[sizeof(pending) - 1] = '\0';

	at = from;
	part = pending;
	hops = 0;
	while (*part != '\0') {
		length = strcspn(part, "/");
		if (length > RF_PATH_MOST)
			return ENAMETOOLONG;
		memcpy(name, part, length);
		name[length] = '\0';
		part += length;
		while (*part == '/')
			part++;

		if (at->kind != RF_KIND_FOLDER)
			return ENOTDIR;

		/* "." and ".." only come from a link's target. */
		differ = strcmp(name, ".");
		if (differ == 0 || length == 0)
			continue;
		differ = strcmp(name, "..");
		if (differ == 0) {
			if (at->parent != NULL)
				at = at->parent;
			continue;
		}

		next = fake_child(store, at, name);
		if (next == NULL)
			return ENOENT;

		/* A link is followed unless it is the last part and was not asked to be. */
		if (next->kind == RF_KIND_LINK && (*part != '\0' || follow_last != 0)) {
			hops++;
			if (hops > FAKE_HOPS_MOST)
				return ELOOP;

			target_length = strlen(next->target);
			rest_length = strlen(part);
			if (target_length + rest_length + 2 > sizeof(rest))
				return ENAMETOOLONG;
			memcpy(rest, next->target, target_length);
			rest[target_length] = '/';
			memcpy(rest + target_length + 1, part, rest_length + 1);
			memcpy(pending, rest, target_length + rest_length + 2);
			part = pending;
			if (next->target[0] == '/') {
				at = store->top;
				part++;
			}
			continue;
		}

		at = next;
	}

	*found = at;

	return 0;
}

/* Finds the folder a path's last name is in, and gives the name. */
static int
fake_walk_parent(
	struct fake_store *store,
	struct fake_entry *from,
	const char *path,
	struct fake_entry **folder,
	char *name)
{
	char above[RF_PATH_MOST + 1];
	const char *slash;
	size_t length;
	int error;

	if (path[0] == '\0')
		return EBUSY;

	length = strlen(path);
	if (length > RF_PATH_MOST)
		return ENAMETOOLONG;

	slash = strrchr(path, '/');
	above[0] = '\0';
	if (slash != NULL) {
		memcpy(above, path, (size_t)(slash - path));
		above[slash - path] = '\0';
		path = slash + 1;
	}

	length = strlen(path);
	memcpy(name, path, length + 1);

	error = fake_walk(store, from, above, 1, folder);
	if (error != 0)
		return error;
	if ((*folder)->kind != RF_KIND_FOLDER)
		return ENOTDIR;

	return 0;
}

/* Fills what the server tells of an entry. */
static void
fake_info(
	struct fake_store *store,
	const struct fake_entry *entry,
	struct rf_info *info)
{
	memset(info, 0, sizeof(*info));
	info->kind = entry->kind;
	if (entry->kind == RF_KIND_LINK && (store->plan.can & RF_CAN_FOLLOW_LINK) == 0)
		info->kind = RF_KIND_OTHER;
	info->known = RF_INFO_MODE | RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ACCESSED | RF_INFO_ID | RF_INFO_CHANGE;
	info->size = entry->size;
	if (entry->kind == RF_KIND_LINK)
		info->size = strlen(entry->target);
	info->mode = entry->mode;
	info->modified = entry->modified;
	info->changed = entry->changed;
	info->accessed = entry->accessed;
	info->id = entry->id;
	info->change = entry->change;
	info->known &= ~store->plan.hide;
}

/* Keeps the mode and the times asked for; what the server cannot keep, it takes without keeping. */
static void
fake_apply(
	struct fake_store *store,
	struct fake_entry *entry,
	unsigned which,
	const struct rf_info *info)
{
	if ((which & RF_SET_MODE) != 0 && (store->plan.can & RF_CAN_MODE) != 0)
		entry->mode = info->mode & 07777U;
	if ((which & RF_SET_MODIFIED) != 0 && (store->plan.can & RF_CAN_TIME) != 0)
		entry->modified = fake_round(store, info->modified);
	if ((which & RF_SET_ACCESSED) != 0 && (store->plan.can & RF_CAN_TIME) != 0)
		entry->accessed = fake_round(store, info->accessed);
	entry->changed = fake_now(store);
}

/* Gives the time now, as the server keeps times. */
static struct timespec
fake_now(
	const struct fake_store *store)
{
	struct timespec now;
	struct timespec rounded;

	(void)clock_gettime(CLOCK_REALTIME, &now);
	rounded = fake_round(store, now);

	return rounded;
}

/* Rounds a time down to the server's grain. */
static struct timespec
fake_round(
	const struct fake_store *store,
	struct timespec time)
{
	unsigned long grain;

	grain = store->plan.grain_ns;
	if (grain >= 1000000000UL) {
		time.tv_sec -= time.tv_sec % (time_t)(grain / 1000000000UL);
		time.tv_nsec = 0;
	} else if (grain > 1) {
		time.tv_nsec -= time.tv_nsec % (long)grain;
	}

	return time;
}

/* Changes a file's length, taking from the room that is left. */
static int
fake_resize_entry(
	struct fake_store *store,
	struct fake_entry *entry,
	uint64_t size)
{
	uint64_t growth;
	int error;

	if (size > FAKE_FILE_MOST)
		return EFBIG;

	growth = 0;
	if (size > entry->size)
		growth = size - entry->size;
	if (store->plan.room != UINT64_MAX && growth > store->plan.room)
		return ENOSPC;

	error = fake_store_bytes(entry, (size_t)size);
	if (error != 0)
		return error;

	/* What was cut off is zero when the file grows again. */
	if (size > entry->size)
		memset(entry->bytes + entry->size, 0, (size_t)size - entry->size);

	if (store->plan.room != UINT64_MAX) {
		if (size > entry->size)
			store->plan.room -= growth;
		else
			store->plan.room += entry->size - size;
	}

	store->used += size;
	store->used -= entry->size;
	entry->size = (size_t)size;

	return 0;
}

/* Does the requests of a write that the plan marks, growing the file as far as each reaches. */
static int
fake_write_requests(
	struct fake_store *store,
	struct fake_entry *entry,
	uint64_t offset,
	const unsigned char *bytes,
	size_t size)
{
	uint64_t at;
	uint64_t length;
	unsigned number;
	int changed;
	int error;

	changed = 0;
	for (number = 0; number < 64U; number++) {
		at = (uint64_t)number * store->plan.request;
		if (at >= size)
			break;
		if ((store->plan.requests >> number & 1U) == 0)
			continue;
		length = store->plan.request;
		if (length > size - at)
			length = size - at;
		if (offset + at + length > entry->size) {
			error = fake_resize_entry(store, entry, offset + at + length);
			if (error != 0)
				return error;
		}
		memcpy(entry->bytes + offset + at, bytes + at, (size_t)length);
		changed = 1;
	}
	if (changed != 0)
		fake_changed(store, entry);

	/* Succeeded: the marked requests are done. */
	return 0;
}

/* Makes room for a file's bytes; the new ones are not set. */
static int
fake_store_bytes(
	struct fake_entry *entry,
	size_t size)
{
	unsigned char *bytes;
	size_t capacity;

	if (size <= entry->capacity)
		return 0;

	capacity = entry->capacity * 2;
	if (capacity < size)
		capacity = size;
	bytes = realloc(entry->bytes, capacity);
	if (bytes == NULL)
		return ENOMEM;

	entry->bytes = bytes;
	entry->capacity = capacity;

	return 0;
}

/* Marks that a file's bytes are new. */
static void
fake_changed(
	struct fake_store *store,
	struct fake_entry *entry)
{
	entry->modified = fake_now(store);
	entry->changed = entry->modified;
	entry->change++;
}
