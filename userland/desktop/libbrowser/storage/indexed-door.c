/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The doors of the IndexedDB engine (storage/indexed-engine-internal.h): one
 * door orders the opens and deletes of one database, a database being a name
 * of a storage key in a store (the disk's or the memory clients'), so that two
 * windows that make and delete the same one never race.  Opening, closing,
 * deleting and listing databases are here; asking the connections of others
 * to close and the change of version are in storage/indexed-door-change.c.
 *
 * A listing of the databases (databases()) is not in any door: it starts when
 * it comes, and reads the version of one database a round.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-database.h"

#include <stdlib.h>
#include <string.h>

static void door_enqueue(struct wb_idb_engine *engine, struct idb_mail *mail);
static struct idb_door *door_find(struct wb_idb_engine *engine, const struct wb_idb_store *store, const struct wb_buffer *key, const struct wb_units *name);
static struct idb_door *door_get(struct wb_idb_engine *engine, struct wb_idb_store *store, const struct wb_buffer *key, const struct wb_units *name);
static void door_run(struct idb_door *door);
static struct idb_mail *door_pop(struct idb_door *door);
static void door_open(struct idb_door *door, struct idb_mail *mail);
static void door_delete(struct idb_door *door, struct idb_mail *mail);
static size_t door_path_bytes(const struct wb_idb_manifest_path *path);
static void door_drop_waiting(struct idb_door *door, const struct wb_idb_client *client);
static void door_sweep(struct wb_idb_engine *engine);
static void listing_start(struct wb_idb_engine *engine, struct idb_mail *mail);
static int listing_names(struct idb_listing *listing);
static void listing_step(struct wb_idb_engine *engine);
static int listing_version(struct wb_idb_engine *engine, const struct idb_listing *listing, struct wb_idb_database_info *info);
static void listing_finish(struct wb_idb_engine *engine, struct idb_listing *listing, int failure);
static void listing_drop(struct wb_idb_engine *engine, const struct wb_idb_client *client);

/*
 * Takes a mail about the databases: an open or a delete waits at its door, a
 * listing starts, a close is carried out at once.
 */
void
idb_door_accept(
	struct wb_idb_engine *engine,
	struct idb_mail *mail)
{
	struct idb_connection *connection;

	/* What it asks for. */
	switch (mail->request->kind) {
	case WB_IDB_REQUEST_OPEN:
	case WB_IDB_REQUEST_DELETE_DATABASE:
		door_enqueue(engine, mail);
		break;
	case WB_IDB_REQUEST_DATABASES:
		listing_start(engine, mail);
		break;
	case WB_IDB_REQUEST_CLOSE:
		/* A number that is not known was closed by the engine already. */
		connection = idb_connection_find(mail->client, mail->request->connection);
		if (connection != NULL)
			idb_connection_close(connection);
		idb_engine_done(mail);
		break;
	default:
		/* TOLD: the connection answered the last question; an older one is dropped. */
		connection = idb_connection_find(mail->client, mail->request->connection);
		if (connection != NULL && mail->request->version == connection->door->serial)
			connection->told = 1;
		idb_engine_done(mail);
		break;
	}
}

/*
 * Moves the doors and the listings on until the deadline; returns 1 when more
 * can be done at once.
 */
int
idb_doors_work(
	struct wb_idb_engine *engine,
	uint64_t deadline_ms)
{
	struct idb_door *door;
	uint64_t now;
	int ready;
	int more;

	/* One database of one listing a round, so that other pages do not wait. */
	if (engine->listings_head != NULL)
		engine->serving = engine->listings_head->mail->client;
	listing_step(engine);
	engine->serving = NULL;

	/* The waiting requests of each door, first come first, as long as the head can go on. */
	more = 0;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (;;) {
			ready = idb_door_ready(door);
			if (ready == 0)
				break;

			/* What did not fit in the round goes on in the next. */
			now = idb_engine_now_ms(engine);
			if (now >= deadline_ms) {
				more = 1;
				break;
			}

			/* A head not looked at yet is carried out; one that waited moves on. */
			engine->serving = door->waiting_head->client;
			if (door->state == IDB_DOOR_IDLE) {
				door_run(door);
			} else {
				idb_door_advance(door);
			}
			engine->serving = NULL;
		}
	}

	/* A listing that has not finished goes on too. */
	if (engine->listings_head != NULL)
		more = 1;

	/* The doors nothing uses go, now that no pointer to one is held. */
	door_sweep(engine);

	/* Succeeded: whether there is work left. */
	return more;
}

/*
 * Gives the connection of a client of a number, NULL when it has none.
 */
struct idb_connection *
idb_connection_find(
	struct wb_idb_client *client,
	uint64_t number)
{
	struct idb_connection *connection;

	/* The client gives each number once. */
	for (connection = client->connections; connection != NULL; connection = connection->client_next) {
		if (connection->number == number)
			return connection;
	}

	/* It has no connection of that number. */
	return NULL;
}

/*
 * Forces shut every connection of a door whose database is damaged, so that the
 * next open gets an empty one.  The connections of a door share one database.
 */
void
idb_door_lose(
	struct idb_door *door)
{
	struct idb_connection *connection;
	struct idb_connection *next_connection;
	struct wb_idb_database *database;
	struct wb_idb_site *site;
	struct idb_session *session;
	struct idb_session *next;

	/* No connection sees it, or the engine only finishes its commits. */
	connection = door->connections;
	if (connection == NULL || connection->client->engine->finishing != 0)
		return;

	/* The database is not to be used again. */
	database = connection->database;
	site = connection->site;
	database->lost = 1;
	for (; connection != NULL; connection = connection->next)
		connection->forced = 1;

	/* Every transaction not asked to commit is over; one that was waits for its done. */
	for (session = door->sessions_head; session != NULL; session = next) {
		next = session->next;
		if (session->commit == 0)
			idb_session_abort(session, WB_IDB_FAILURE_UNKNOWN);
	}

	/*
	 * Out of the page's sight, its records kept.  A catalogue that cannot be
	 * written yet is written again by the store, which refuses opens until
	 * then; without memory the next call tries again.
	 */
	(void)wb_idb_site_set_aside(site, database);

	/* Each connection goes once its last transaction has ended. */
	for (connection = door->connections; connection != NULL; connection = next_connection) {
		next_connection = connection->next;
		idb_connection_close(connection);
	}
}

/*
 * Closes a connection: at once when it has no transaction, otherwise when the
 * last of them ends.
 */
void
idb_connection_close(
	struct idb_connection *connection)
{
	struct idb_connection **link;

	/* Its transactions finish first. */
	connection->closing = 1;
	if (connection->sessions != 0)
		return;

	/* Out of its client. */
	for (link = &connection->client->connections; *link != NULL; link = &(*link)->client_next) {
		if (*link == connection) {
			*link = connection->client_next;
			break;
		}
	}

	/* Out of its door. */
	for (link = &connection->door->connections; *link != NULL; link = &(*link)->next) {
		if (*link == connection) {
			*link = connection->next;
			break;
		}
	}

	/* One the engine forced shut is told so, after the ends of its transactions. */
	if (connection->forced != 0) {
		idb_engine_post(connection->client, connection->closed);
		connection->closed = NULL;
	}

	/* The answers it was never sent. */
	wb_idb_answer_free(connection->version_change);
	wb_idb_answer_free(connection->closed);

	/* Its use of the database is given back; the database is not touched after. */
	wb_idb_site_leave(connection->site, connection->database);
	free(connection);
}

/*
 * Takes back what a client that left still has at the doors: its waiting opens,
 * deletes and listings are dropped, its connections close.
 */
void
idb_door_client_left(
	struct wb_idb_client *client)
{
	struct wb_idb_engine *engine;
	struct idb_door *door;
	struct idb_connection *connection;
	struct idb_connection *next;

	/* Nothing of the waiting ones has begun, so they are dropped. */
	engine = client->engine;
	for (door = engine->doors; door != NULL; door = door->next)
		door_drop_waiting(door, client);
	listing_drop(engine, client);

	/* Its connections close. */
	for (connection = client->connections; connection != NULL; connection = next) {
		next = connection->client_next;
		idb_connection_close(connection);
	}
}

/*
 * Gives a copy of a shape, without leaves and values; NULL without memory.
 */
struct wb_idb_manifest *
idb_door_shape(
	const struct wb_idb_manifest *manifest)
{
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest *shape;
	size_t i;
	int error;

	/* The copy, without leaves. */
	shape = malloc(sizeof(*shape));
	if (shape == NULL)
		return NULL;
	wb_idb_manifest_init(shape);
	error = wb_idb_manifest_copy(manifest, shape, 0);
	if (error != 0) {
		free(shape);
		return NULL;
	}

	/* The values are not part of the shape either. */
	for (i = 0; i < shape->stores.count; i++) {
		store = wb_vector_at(&shape->stores, i);
		wb_vector_release(&store->values);
	}

	/* Succeeded: the answer owns it. */
	return shape;
}

/*
 * Gives what a shape counts against the limit of the answers not taken.
 */
size_t
idb_door_shape_bytes(
	const struct wb_idb_manifest *shape)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	size_t bytes;
	size_t i;
	size_t j;

	/* The frame, its key and name. */
	bytes = sizeof(*shape) + shape->site.length + shape->name.length * sizeof(uint16_t);

	/* Each store and each of its indexes. */
	for (i = 0; i < shape->stores.count; i++) {
		store = wb_vector_at(&shape->stores, i);
		bytes += sizeof(*store) + store->name.length * sizeof(uint16_t);
		bytes += door_path_bytes(&store->path);
		for (j = 0; j < store->indexes.count; j++) {
			index = wb_vector_at(&store->indexes, j);
			bytes += sizeof(*index) + index->name.length * sizeof(uint16_t);
			bytes += door_path_bytes(&index->path);
		}
	}

	/* Succeeded: the count. */
	return bytes;
}

/* Puts an open or a delete at the end of the queue of its door. */
static void
door_enqueue(
	struct wb_idb_engine *engine,
	struct idb_mail *mail)
{
	struct wb_idb_client *client;
	struct wb_idb_store *store;
	struct idb_door *door;

	/* The store of the client; the memory one may not have been made. */
	client = mail->client;
	store = idb_engine_store(client);
	if (store == NULL) {
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}

	/* The door of the name. */
	door = door_get(engine, store, &client->key, &mail->request->name);
	if (door == NULL) {
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}

	/* At the end of the queue. */
	mail->next = NULL;
	if (door->waiting_tail != NULL) {
		door->waiting_tail->next = mail;
	} else {
		door->waiting_head = mail;
	}

	/* The end of the list; the client is kept while it waits. */
	door->waiting_tail = mail;
	client->waiting++;
}

/* Gives the door of a name of a storage key in a store, NULL when there is none. */
static struct idb_door *
door_find(
	struct wb_idb_engine *engine,
	const struct wb_idb_store *store,
	const struct wb_buffer *key,
	const struct wb_units *name)
{
	struct idb_door *door;
	int compared;

	/* The store, then the bytes of the key, then the units of the name as they are. */
	for (door = engine->doors; door != NULL; door = door->next) {
		if (door->store != store || door->key.length != key->length || door->name.length != name->length)
			continue;
		compared = memcmp(door->key.data, key->data, key->length);
		if (compared != 0)
			continue;
		if (name->length != 0)
			compared = memcmp(door->name.data, name->data, name->length * sizeof(uint16_t));
		if (compared == 0)
			return door;
	}

	/* None of that name. */
	return NULL;
}

/* Gives the door of a name, making one when there is none; NULL without memory. */
static struct idb_door *
door_get(
	struct wb_idb_engine *engine,
	struct wb_idb_store *store,
	const struct wb_buffer *key,
	const struct wb_units *name)
{
	struct idb_door *door;
	int error;

	/* One that is there. */
	door = door_find(engine, store, key, name);
	if (door != NULL)
		return door;

	/* A new one, with its copies of the key and the name. */
	door = calloc(1, sizeof(*door));
	if (door == NULL)
		return NULL;
	door->store = store;
	wb_buffer_init(&door->key);
	wb_units_init(&door->name);
	error = wb_buffer_append(&door->key, key->data, key->length);
	if (error == 0)
		error = wb_units_append(&door->name, name->data, name->length);
	if (error != 0) {
		wb_buffer_release(&door->key);
		wb_units_release(&door->name);
		free(door);
		return NULL;
	}

	/* Succeeded: it is in the engine's list, freed by the sweep once it is empty. */
	door->next = engine->doors;
	engine->doors = door;
	return door;
}

/*
 * Carries out the request at the head of a door, or, when the connections of
 * the database have to close first, asks them and leaves it there.
 */
static void
door_run(
	struct idb_door *door)
{
	struct idb_mail *mail;
	uint64_t version;

	/* An open looks at the database, which decides. */
	mail = door->waiting_head;
	if (mail->request->kind == WB_IDB_REQUEST_OPEN) {
		door_open(door, mail);
		return;
	}

	/* A delete of a database that has connections asks them first. */
	if (door->connections != NULL) {
		version = door->connections->database->manifest.version;
		idb_door_ask(door, version, 0);
		return;
	}

	/* Otherwise it is carried out. */
	mail = door_pop(door);
	door_delete(door, mail);
}

/* Takes the head out of the queue of a door: from here on it is answered and done. */
static struct idb_mail *
door_pop(
	struct idb_door *door)
{
	struct idb_mail *mail;

	/* It leaves the queue. */
	mail = door->waiting_head;
	door->waiting_head = mail->next;
	if (door->waiting_head == NULL)
		door->waiting_tail = NULL;
	mail->next = NULL;
	mail->client->waiting--;

	/* Succeeded: the caller owns it. */
	return mail;
}

/*
 * Opens a database for the open at the head of a door: the client gets a
 * connection of the number it gave and the shape of the database, or the change
 * of version that a higher version or a new name needs.
 */
static void
door_open(
	struct idb_door *door,
	struct idb_mail *mail)
{
	struct idb_connection *connection;
	struct wb_idb_database *database;
	struct wb_idb_manifest *shape;
	struct wb_idb_answer *answer;
	struct wb_idb_request *request;
	struct wb_idb_site *site;
	enum wb_idb_result result;
	uint64_t version;
	uint64_t wanted;
	int present;

	/* The site of the storage key. */
	request = mail->request;
	result = wb_idb_site_open(door->store, door->key.data, door->key.length, &site);
	if (result != WB_IDB_OK) {
		mail = door_pop(door);
		idb_engine_fail(mail, wb_idb_failure_of(result));
		return;
	}

	/* The database, with one use of it kept. */
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &door->name, &database, &present);
	if (result != WB_IDB_OK) {
		mail = door_pop(door);
		idb_engine_fail(mail, wb_idb_failure_of(result));
		return;
	}

	/* The version there, 0 for none, and the one asked: none asked keeps it, or makes version 1. */
	version = 0;
	if (present != 0)
		version = database->manifest.version;
	wanted = request->version;
	if (wanted == 0) {
		wanted = version;
		if (present == 0)
			wanted = 1;
	}

	/* A lower version is refused; the database is not touched after. */
	if (wanted < version) {
		wb_idb_site_leave(site, database);
		mail = door_pop(door);
		idb_engine_fail(mail, WB_IDB_FAILURE_VERSION);
		return;
	}

	/* A higher one needs the change of version, which waits for the connections to go. */
	if (wanted > version) {
		if (door->connections != NULL) {
			if (present != 0)
				wb_idb_site_leave(site, database);
			idb_door_ask(door, version, wanted);
			return;
		}

		/* The use of the database goes with the change. */
		mail = door_pop(door);
		if (present == 0)
			database = NULL;
		idb_door_upgrade(door, mail, site, database, wanted);
		return;
	}

	/* The connection, and the shape the client is told. */
	mail = door_pop(door);
	connection = calloc(1, sizeof(*connection));
	shape = NULL;
	if (connection != NULL)
		shape = idb_door_shape(&database->manifest);

	/* A refused open gives the use back; the database is not touched after. */
	if (shape == NULL) {
		wb_idb_site_leave(site, database);
		free(connection);
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}

	/* The connection holds the use until it closes. */
	connection->client = mail->client;
	connection->door = door;
	connection->number = request->connection;
	connection->site = site;
	connection->database = database;
	connection->next = door->connections;
	door->connections = connection;
	connection->client_next = mail->client->connections;
	mail->client->connections = connection;
	connection->version_change = wb_idb_request_answer(request, WB_IDB_ANSWER_VERSION_CHANGE);
	connection->closed = wb_idb_request_answer(request, WB_IDB_ANSWER_CLOSED);

	/* The result, made with the request. */
	answer = wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT);
	answer->shape = shape;
	answer->to = version;
	answer->bytes = idb_door_shape_bytes(shape);
	idb_engine_post(mail->client, answer);
	idb_engine_done(mail);
}

/*
 * Deletes a database that has no connection; a name that has none is deleted
 * already.
 */
static void
door_delete(
	struct idb_door *door,
	struct idb_mail *mail)
{
	struct wb_idb_database *database;
	struct wb_idb_answer *answer;
	struct wb_idb_site *site;
	enum wb_idb_result result;
	uint64_t from;
	int present;

	/* The site of the storage key. */
	result = wb_idb_site_open(door->store, door->key.data, door->key.length, &site);
	if (result != WB_IDB_OK) {
		idb_engine_fail(mail, wb_idb_failure_of(result));
		return;
	}

	/* The version it had, as far as it can be known: one that cannot be read is deleted all the same. */
	from = 0;
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &door->name, &database, &present);
	if (result == WB_IDB_OK && present != 0) {
		from = database->manifest.version;
		wb_idb_site_leave(site, database);
	}

	/* The delete itself. */
	result = wb_idb_site_remove(site, &door->name);
	if (result != WB_IDB_OK) {
		idb_engine_fail(mail, wb_idb_failure_of(result));
		return;
	}

	/* The result, with the version that was deleted. */
	answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_RESULT);
	answer->from = from;
	idb_engine_post(mail->client, answer);
	idb_engine_done(mail);
}

/* Gives the bytes of the strings of a key path. */
static size_t
door_path_bytes(
	const struct wb_idb_manifest_path *path)
{
	const struct wb_units *string;
	size_t bytes;
	size_t i;

	/* Each string. */
	bytes = 0;
	for (i = 0; i < path->strings.count; i++) {
		string = wb_vector_at(&path->strings, i);
		bytes += sizeof(*string) + string->length * sizeof(uint16_t);
	}

	/* Succeeded: the count. */
	return bytes;
}

/* Takes a client's requests out of the queue of a door. */
static void
door_drop_waiting(
	struct idb_door *door,
	const struct wb_idb_client *client)
{
	struct idb_mail *mail;
	struct idb_mail *next;
	struct idb_mail *kept_head;
	struct idb_mail *kept_tail;

	/* A head that waits for the connections starts again with the next one. */
	if (door->waiting_head != NULL && door->waiting_head->client == client &&
	    (door->state == IDB_DOOR_TELLING || door->state == IDB_DOOR_CLOSING))
		door->state = IDB_DOOR_IDLE;

	/* The queue is rebuilt of the others, in their order. */
	kept_head = NULL;
	kept_tail = NULL;
	for (mail = door->waiting_head; mail != NULL; mail = next) {
		next = mail->next;
		mail->next = NULL;
		if (mail->client == client) {
			mail->client->waiting--;
			idb_engine_done(mail);
			continue;
		}

		/* It stays. */
		if (kept_tail != NULL) {
			kept_tail->next = mail;
		} else {
			kept_head = mail;
		}

		/* The new end. */
		kept_tail = mail;
	}

	/* The queue is the others. */
	door->waiting_head = kept_head;
	door->waiting_tail = kept_tail;
}

/* Frees every door that holds no request, no connection and no transaction. */
static void
door_sweep(
	struct wb_idb_engine *engine)
{
	struct idb_door **link;
	struct idb_door *door;

	/* Each door in turn. */
	link = &engine->doors;
	while (*link != NULL) {
		door = *link;
		if (door->waiting_head != NULL || door->connections != NULL || door->sessions_head != NULL) {
			link = &door->next;
			continue;
		}

		/* It goes. */
		*link = door->next;
		wb_buffer_release(&door->key);
		wb_units_release(&door->name);
		free(door);
	}
}

/* Starts a listing of the databases of a client's storage key: their names are copied now. */
static void
listing_start(
	struct wb_idb_engine *engine,
	struct idb_mail *mail)
{
	struct idb_listing *listing;
	int failure;

	/* The listing; its answer is taken now, to hold the names. */
	listing = calloc(1, sizeof(*listing));
	if (listing == NULL) {
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}
	listing->mail = mail;
	listing->answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_RESULT);

	/* It joins the others at the end; the client is kept while it waits. */
	if (engine->listings_tail != NULL) {
		engine->listings_tail->next = listing;
	} else {
		engine->listings_head = listing;
	}

	/* The end of the list. */
	engine->listings_tail = listing;
	mail->client->waiting++;

	/* The names of every database, or a listing that failed. */
	failure = listing_names(listing);
	if (failure != WB_IDB_FAILURE_NONE)
		listing_finish(engine, listing, failure);
}

/* Copies the names of the databases into the answer of a listing; returns a failure or NONE. */
static int
listing_names(
	struct idb_listing *listing)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_idb_database_info info;
	struct wb_idb_client *client;
	struct wb_idb_store *store;
	struct wb_idb_site *site;
	enum wb_idb_result result;
	size_t count;
	size_t i;
	int error;

	/* The site of the client's storage key. */
	client = listing->mail->client;
	store = idb_engine_store(client);
	if (store == NULL)
		return WB_IDB_FAILURE_UNKNOWN;
	result = wb_idb_site_open(store, client->key.data, client->key.length, &site);
	if (result != WB_IDB_OK)
		return WB_IDB_FAILURE_UNKNOWN;

	/* Every name, in the order of the catalogue; the versions come one a round. */
	count = wb_idb_site_count(site);
	for (i = 0; i < count; i++) {
		listed = wb_idb_site_at(site, i);
		info.version = 0;
		wb_units_init(&info.name);
		error = wb_units_append(&info.name, listed->name.data, listed->name.length);
		if (error == 0)
			error = wb_vector_push(&listing->answer->databases, &info);
		if (error != 0) {
			wb_units_release(&info.name);
			return WB_IDB_FAILURE_UNKNOWN;
		}
	}

	/* Succeeded: the answer holds the names. */
	return WB_IDB_FAILURE_NONE;
}

/* Reads the version of one database of the first listing, and ends it when it was the last. */
static void
listing_step(
	struct wb_idb_engine *engine)
{
	struct idb_listing *listing;
	struct wb_idb_database_info *info;
	int failure;

	/* The first listing that waits. */
	listing = engine->listings_head;
	if (listing == NULL)
		return;

	/* The next database of it. */
	if (listing->read < listing->answer->databases.count) {
		info = wb_vector_at(&listing->answer->databases, listing->read);
		failure = listing_version(engine, listing, info);
		if (failure != WB_IDB_FAILURE_NONE) {
			listing_finish(engine, listing, failure);
			return;
		}

		/* Read, or left out. */
		listing->read++;
	}

	/* The last one ends it. */
	if (listing->read == listing->answer->databases.count)
		listing_finish(engine, listing, WB_IDB_FAILURE_NONE);
}

/*
 * Finds the version of one database of a listing; one that cannot be read, or
 * that has no version yet, keeps 0 and is left out.  Returns a failure of the
 * whole listing, or NONE.
 */
static int
listing_version(
	struct wb_idb_engine *engine,
	const struct idb_listing *listing,
	struct wb_idb_database_info *info)
{
	struct wb_idb_database *database;
	struct wb_idb_client *client;
	struct wb_idb_store *store;
	struct wb_idb_site *site;
	struct idb_door *door;
	enum wb_idb_result result;
	int present;

	/* One that is open: what the connections see. */
	client = listing->mail->client;
	store = idb_engine_store(client);
	door = door_find(engine, store, &client->key, &info->name);
	if (door != NULL && door->connections != NULL) {
		info->version = door->connections->database->manifest.version;
		return WB_IDB_FAILURE_NONE;
	}

	/* Otherwise it is read, and given back at once. */
	result = wb_idb_site_open(store, client->key.data, client->key.length, &site);
	if (result != WB_IDB_OK)
		return WB_IDB_FAILURE_UNKNOWN;
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &info->name, &database, &present);
	if (result == WB_IDB_NO_MEMORY)
		return WB_IDB_FAILURE_UNKNOWN;
	if (result != WB_IDB_OK || present == 0)
		return WB_IDB_FAILURE_NONE;
	info->version = database->manifest.version;
	wb_idb_site_leave(site, database);

	/* Succeeded: the version is known. */
	return WB_IDB_FAILURE_NONE;
}

/*
 * Answers the first listing or one that just failed, and takes it out; with no
 * failure the databases of version 0 are left out.
 */
static void
listing_finish(
	struct wb_idb_engine *engine,
	struct idb_listing *listing,
	int failure)
{
	struct wb_idb_database_info *databases;
	struct wb_idb_answer *answer;
	struct idb_listing **link;
	struct idb_listing *last;
	size_t kept;
	size_t i;

	/* A failed one tells no database; a good one only those whose version was read. */
	answer = listing->answer;
	databases = answer->databases.items;
	kept = 0;
	for (i = 0; i < answer->databases.count; i++) {
		if (failure != WB_IDB_FAILURE_NONE || databases[i].version == 0) {
			wb_units_release(&databases[i].name);
			continue;
		}

		/* It stays, moved up over those left out. */
		databases[kept] = databases[i];
		answer->bytes += sizeof(*databases) + databases[kept].name.length * sizeof(uint16_t);
		kept++;
	}
	answer->databases.count = kept;
	answer->failure = failure;

	/* It leaves the list. */
	last = NULL;
	for (link = &engine->listings_head; *link != listing; link = &(*link)->next)
		last = *link;
	*link = listing->next;
	if (engine->listings_tail == listing)
		engine->listings_tail = last;

	/* The answer and the end of the request. */
	listing->mail->client->waiting--;
	idb_engine_post(listing->mail->client, answer);
	idb_engine_done(listing->mail);
	free(listing);
}

/* Drops the listings of a client that left. */
static void
listing_drop(
	struct wb_idb_engine *engine,
	const struct wb_idb_client *client)
{
	struct idb_listing *listing;
	struct idb_listing *next;

	/* Each one of the client is finished as failed; nobody reads the answer. */
	for (listing = engine->listings_head; listing != NULL; listing = next) {
		next = listing->next;
		if (listing->mail->client == client)
			listing_finish(engine, listing, WB_IDB_FAILURE_ABORTED);
	}
}
