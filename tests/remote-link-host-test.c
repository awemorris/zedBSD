/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the network thread of Remote Files (link.h) on the host, against a
 * small server of the test's own on 127.0.0.1 and an engine that only sends a
 * line and waits for the same line back.
 *
 * Names are made up by a wrapper of getaddrinfo (--wrap=getaddrinfo):
 * "two.test" has a silent address (127.0.0.2) before the answering one,
 * "slow.test" answers after two seconds and "hang.test" after sixteen.
 */

#include "userland/desktop/remotefiles/link.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* The requests that can be waited for at once. */
#define SLOTS		8
#define LINE_MOST	512

/* The size of the block sent both ways at once. */
#define BULK_BYTES	(16U * 1024U * 1024U)

/* The most connections one server takes. */
#define HANDLERS	64

/* What the server does with a connection. */
enum server_mode {
	SERVER_ECHO,		/* gives back every byte */
	SERVER_ONE_BYTE,	/* gives back every byte, one send each */
	SERVER_SILENT,		/* accepts and never reads */
	SERVER_CUT,		/* closes once it has eight lines */
	SERVER_SEND_CLOSE	/* sends one line and closes */
};

/* The engine of a test: bytes to send, bytes received and the requests waited for. */
struct test_engine {
	uint8_t *out;
	size_t out_size;
	size_t out_room;
	size_t out_taken;
	uint8_t *in;
	size_t in_size;
	size_t in_room;
	struct rf_wait *slot[SLOTS];
	char expected[SLOTS][LINE_MOST];
	struct rf_wait *bulk_wait;
	size_t bulk_expected;
	size_t bulk_got;
	size_t take_limit;
	int paused;
	int end;
	int tick_ms;
	unsigned long inputs;
	unsigned long ticks;
};

/* One server: a listening socket, its thread and the connections it took. */
struct server {
	int listener;
	unsigned port;
	enum server_mode mode;
	int stop[2];
	pthread_t accepting;
	pthread_t handlers[HANDLERS];
	int handler_count;
	atomic_int lines;
	atomic_long closed_at_ms;
};

/* What one handler works on. */
struct handler {
	struct server *server;
	int descriptor;
};

/* What one asking thread works with. */
struct asker {
	struct rf_link *link;
	struct test_engine *engine;
	int slot;
	int rounds;
	int64_t timeout_ms;
	int expected;
	int failures;
	int64_t ended_at_ms;
};

/* The checks that failed, over the whole run. */
static int failures;

/* The look ups of the made up names now running, and the most that ran at once. */
static atomic_int lookups_now;
static atomic_int lookups_most;

int __real_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found);
int __wrap_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found);

/* Records a failed check. */
static void
check(
	int ok,
	const char *what)
{
	/* A passed check says nothing. */
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Sleeps a number of milliseconds. */
static void
sleep_ms(
	int milliseconds)
{
	(void)poll(NULL, 0, milliseconds);
}

/*
 * The test's resolver: made up names, and the system's for everything else.
 */
int
__wrap_getaddrinfo(
	const char *host,
	const char *service,
	const struct addrinfo *hints,
	struct addrinfo **found)
{
	struct addrinfo *second;
	struct addrinfo *last;
	int status;
	int now;
	int most;
	int numeric;

	/* Only the made up names are special, and only for a look up that may take long. */
	numeric = hints != NULL && (hints->ai_flags & AI_NUMERICHOST) != 0;
	if (strcmp(host, "two.test") == 0) {
		if (numeric)
			return EAI_NONAME;
		status = __real_getaddrinfo("127.0.0.2", service, hints, found);
		if (status != 0)
			return status;
		status = __real_getaddrinfo("127.0.0.1", service, hints, &second);
		if (status != 0)
			return status;
		for (last = *found; last->ai_next != NULL; last = last->ai_next)
			;
		last->ai_next = second;
		return 0;
	}
	if (strcmp(host, "slow.test") == 0 || strcmp(host, "hang.test") == 0) {
		if (numeric)
			return EAI_NONAME;
		now = atomic_fetch_add(&lookups_now, 1) + 1;
		most = atomic_load(&lookups_most);
		while (now > most && !atomic_compare_exchange_weak(&lookups_most, &most, now))
			;
		sleep_ms(strcmp(host, "slow.test") == 0 ? 2000 : 16000);
		(void)atomic_fetch_sub(&lookups_now, 1);
		return __real_getaddrinfo("127.0.0.1", service, hints, found);
	}

	return __real_getaddrinfo(host, service, hints, found);
}

/* Appends bytes to a growing block. */
static void
block_put(
	uint8_t **block,
	size_t *size,
	size_t *room,
	const void *bytes,
	size_t count)
{
	while (*size + count > *room) {
		*room = *room == 0 ? 4096 : *room * 2;
		*block = realloc(*block, *room);
		if (*block == NULL) {
			printf("FAIL: out of memory\n");
			exit(1);
		}
	}
	memcpy(*block + *size, bytes, count);
	*size += count;
}

/* The byte at a place of the bulk block. */
static uint8_t
pattern(
	size_t index)
{
	return (uint8_t)(index * 31U + (index >> 11));
}

static int
engine_input(
	void *context,
	const uint8_t *bytes,
	size_t size,
	size_t *taken)
{
	struct test_engine *engine = context;

	engine->inputs++;
	if (size == 0) {
		engine->end = 1;
		*taken = 0;
		return 0;
	}
	if (engine->paused) {
		*taken = 0;
		return 0;
	}
	if (engine->take_limit != 0 && size > engine->take_limit)
		size = engine->take_limit;
	block_put(&engine->in, &engine->in_size, &engine->in_room, bytes, size);
	*taken = size;
	return 0;
}

static const uint8_t *
engine_output(
	void *context,
	size_t *size)
{
	struct test_engine *engine = context;

	*size = engine->out_size - engine->out_taken;
	if (*size == 0)
		return NULL;
	return engine->out + engine->out_taken;
}

static void
engine_written(
	void *context,
	size_t size)
{
	struct test_engine *engine = context;

	engine->out_taken += size;
	if (engine->out_taken == engine->out_size) {
		engine->out_taken = 0;
		engine->out_size = 0;
	}
}

static void
engine_tick(
	void *context,
	int64_t now,
	int64_t *wake)
{
	struct test_engine *engine = context;

	engine->ticks++;
	if (engine->tick_ms != 0)
		*wake = now + engine->tick_ms;
}

static int
engine_events(
	void *context,
	struct rf_link *link)
{
	struct test_engine *engine = context;
	char line[LINE_MOST];
	size_t length;
	size_t index;
	uint8_t *newline;
	int slot;

	(void)link;

	/* The bulk block is checked as it comes. */
	if (engine->bulk_expected != 0) {
		for (index = 0; index < engine->in_size; index++) {
			if (engine->in[index] != pattern(engine->bulk_got))
				return EPROTO;
			engine->bulk_got++;
		}
		engine->in_size = 0;
		if (engine->bulk_got == engine->bulk_expected && engine->bulk_wait != NULL) {
			rf_wait_finish(engine->bulk_wait, 0);
			engine->bulk_wait = NULL;
		}
	}

	/* Each whole line answers the request of its slot. */
	for (;;) {
		if (engine->bulk_expected != 0 || engine->in_size == 0)
			break;
		newline = memchr(engine->in, '\n', engine->in_size);
		if (newline == NULL)
			break;
		length = (size_t)(newline - engine->in) + 1;
		if (length >= sizeof(line))
			return EPROTO;
		memcpy(line, engine->in, length);
		line[length] = '\0';
		memmove(engine->in, engine->in + length, engine->in_size - length);
		engine->in_size -= length;
		slot = atoi(line);
		if (slot < 0 || slot >= SLOTS)
			return EPROTO;
		if (engine->slot[slot] != NULL) {
			rf_wait_finish(engine->slot[slot], strcmp(line, engine->expected[slot]) == 0 ? 0 : EIO);
			engine->slot[slot] = NULL;
		}
	}

	/* The end of the connection is the engine's word. */
	if (engine->end != 0 && engine->paused == 0)
		return ECONNABORTED;
	return 0;
}

static const struct rf_engine engine_functions = {
	engine_input,
	engine_output,
	engine_written,
	engine_tick,
	engine_events
};

static void
engine_free(
	struct test_engine *engine)
{
	free(engine->out);
	free(engine->in);
}

/* Waits for the line of a slot: registers it, queues it and waits. */
static int
ask(
	struct rf_link *link,
	struct test_engine *engine,
	int slot,
	const char *line,
	int64_t timeout_ms,
	atomic_int *given_up)
{
	struct rf_wait wait;
	struct rf_call call;
	int result;

	rf_call_begin(&call, given_up, timeout_ms, 0);
	rf_link_lock(link);
	if (rf_wait_begin(&wait) != 0) {
		rf_link_unlock(link);
		return ENOMEM;
	}
	engine->slot[slot] = &wait;
	(void)snprintf(engine->expected[slot], LINE_MOST, "%s", line);
	block_put(&engine->out, &engine->out_size, &engine->out_room, line, strlen(line));
	result = rf_link_wait(link, &wait, &call);
	engine->slot[slot] = NULL;
	rf_wait_end(&wait);
	rf_link_unlock(link);
	return result;
}

/* Serves one connection until the server stops or the mode ends it. */
static void *
handler_thread(
	void *argument)
{
	struct handler *handler = argument;
	struct server *server = handler->server;
	struct pollfd polls[2];
	uint8_t *held = NULL;
	size_t held_size = 0;
	size_t held_room = 0;
	size_t sent = 0;
	uint8_t read_block[65536];
	ssize_t got;
	ssize_t put;
	size_t index;
	size_t chunk;
	int lines = 0;
	int descriptor = handler->descriptor;

	free(handler);
	if (server->mode == SERVER_SEND_CLOSE) {
		(void)send(descriptor, "0 hello\n", 8, MSG_NOSIGNAL);
		(void)atomic_fetch_add(&server->lines, 1);
		sleep_ms(50);
		(void)close(descriptor);
		return NULL;
	}

	(void)fcntl(descriptor, F_SETFL, fcntl(descriptor, F_GETFL) | O_NONBLOCK);
	for (;;) {
		polls[0].fd = server->mode == SERVER_SILENT ? -1 : descriptor;
		polls[0].events = 0;
		if (held_size - sent < 4U * 1024U * 1024U)
			polls[0].events |= POLLIN;
		if (held_size > sent)
			polls[0].events |= POLLOUT;
		polls[0].revents = 0;
		polls[1].fd = server->stop[0];
		polls[1].events = POLLIN;
		polls[1].revents = 0;
		(void)poll(polls, 2, -1);
		if (polls[1].revents != 0)
			break;
		if ((polls[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			got = recv(descriptor, read_block, sizeof(read_block), 0);
			if (got == 0 || (got < 0 && errno != EAGAIN))
				break;
			if (got > 0) {
				for (index = 0; index < (size_t)got; index++) {
					if (read_block[index] == '\n') {
						lines++;
						(void)atomic_fetch_add(&server->lines, 1);
					}
				}
				block_put(&held, &held_size, &held_room, read_block, (size_t)got);
			}
			if (server->mode == SERVER_CUT && lines >= 8) {
				sleep_ms(50);
				atomic_store(&server->closed_at_ms, (long)now_ms());
				break;
			}
		}
		if (server->mode != SERVER_CUT && held_size > sent) {
			chunk = held_size - sent;
			if (server->mode == SERVER_ONE_BYTE)
				chunk = 1;
			put = send(descriptor, held + sent, chunk, MSG_NOSIGNAL);
			if (put > 0)
				sent += (size_t)put;
			if (put < 0 && errno != EAGAIN)
				break;
			if (sent == held_size) {
				sent = 0;
				held_size = 0;
			}
		}
	}

	free(held);
	(void)close(descriptor);
	return NULL;
}

/* Takes the connections of a server until it stops. */
static void *
accept_thread(
	void *argument)
{
	struct server *server = argument;
	struct handler *handler;
	struct pollfd polls[2];
	int descriptor;

	for (;;) {
		polls[0].fd = server->listener;
		polls[0].events = POLLIN;
		polls[0].revents = 0;
		polls[1].fd = server->stop[0];
		polls[1].events = POLLIN;
		polls[1].revents = 0;
		(void)poll(polls, 2, -1);
		if (polls[1].revents != 0)
			break;
		descriptor = accept(server->listener, NULL, NULL);
		if (descriptor < 0 || server->handler_count >= HANDLERS)
			continue;
		handler = calloc(1, sizeof(*handler));
		handler->server = server;
		handler->descriptor = descriptor;
		(void)pthread_create(&server->handlers[server->handler_count], NULL, handler_thread, handler);
		server->handler_count++;
	}
	return NULL;
}

/* Listens on an address and a port (0: any) and returns the socket. */
static int
listen_on(
	const char *host,
	unsigned *port,
	int backlog)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int made;
	int reuse = 1;

	made = socket(AF_INET, SOCK_STREAM, 0);
	(void)setsockopt(made, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	(void)inet_pton(AF_INET, host, &address.sin_addr);
	address.sin_port = htons((uint16_t)*port);
	if (bind(made, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(made, backlog) != 0) {
		printf("FAIL: cannot listen on %s\n", host);
		exit(1);
	}
	(void)getsockname(made, (struct sockaddr *)&address, &length);
	*port = ntohs(address.sin_port);
	return made;
}

static void
server_start(
	struct server *server,
	enum server_mode mode)
{
	memset(server, 0, sizeof(*server));
	server->mode = mode;
	server->listener = listen_on("127.0.0.1", &server->port, 64);
	(void)pipe(server->stop);
	(void)pthread_create(&server->accepting, NULL, accept_thread, server);
}

static void
server_stop(
	struct server *server)
{
	int index;

	(void)write(server->stop[1], "x", 1);
	(void)pthread_join(server->accepting, NULL);
	for (index = 0; index < server->handler_count; index++)
		(void)pthread_join(server->handlers[index], NULL);
	(void)close(server->listener);
	(void)close(server->stop[0]);
	(void)close(server->stop[1]);
}

/* Dials a port and starts a link with a fresh engine. */
static struct rf_link *
open_link(
	const char *host,
	unsigned port,
	struct test_engine *engine)
{
	struct rf_call call;
	struct rf_link *link = NULL;
	int descriptor;
	int error;

	rf_call_begin(&call, NULL, 10000, 0);
	error = rf_link_dial(host, port, 5000, &call, &descriptor);
	if (error != 0) {
		printf("FAIL: dial %s: %d %s\n", host, error, call.detail);
		exit(1);
	}
	error = rf_link_open(descriptor, &engine_functions, engine, &link);
	if (error != 0) {
		printf("FAIL: open: %d\n", error);
		exit(1);
	}
	return link;
}

static void *
round_thread(
	void *argument)
{
	struct asker *asker = argument;
	char line[LINE_MOST];
	int round;
	int result;

	for (round = 0; round < asker->rounds; round++) {
		(void)snprintf(line, sizeof(line), "%d round %d\n", asker->slot, round);
		result = ask(asker->link, asker->engine, asker->slot, line, asker->timeout_ms, NULL);
		if (result != asker->expected)
			asker->failures++;
		if (result != 0)
			break;
	}
	asker->ended_at_ms = now_ms();
	return NULL;
}

/* Runs a number of asking threads against a link and returns how many answers were not as expected. */
static int
run_askers(
	struct rf_link *link,
	struct test_engine *engine,
	int count,
	int rounds,
	int expected,
	struct asker *askers)
{
	pthread_t threads[SLOTS];
	int index;
	int wrong = 0;

	for (index = 0; index < count; index++) {
		askers[index].link = link;
		askers[index].engine = engine;
		askers[index].slot = index;
		askers[index].rounds = rounds;
		askers[index].timeout_ms = 60000;
		askers[index].expected = expected;
		askers[index].failures = 0;
		(void)pthread_create(&threads[index], NULL, round_thread, &askers[index]);
	}
	for (index = 0; index < count; index++) {
		(void)pthread_join(threads[index], NULL);
		wrong += askers[index].failures;
	}
	return wrong;
}

static void
test_round_trips(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	struct asker askers[SLOTS];
	int wrong;

	server_start(&server, SERVER_ECHO);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	wrong = run_askers(link, &engine, SLOTS, 1000, 0, askers);
	check(wrong == 0, "8 threads of 1000 round trips");
	check(rf_link_state(link) == 0, "the link still works");
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

static void
test_bulk(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	struct rf_wait wait;
	struct rf_call call;
	uint8_t *block;
	size_t index;
	int result;
	int64_t started;

	server_start(&server, SERVER_ECHO);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	block = malloc(BULK_BYTES);
	for (index = 0; index < BULK_BYTES; index++)
		block[index] = pattern(index);

	started = now_ms();
	rf_call_begin(&call, NULL, 120000, 0);
	rf_link_lock(link);
	(void)rf_wait_begin(&wait);
	engine.bulk_expected = BULK_BYTES;
	engine.bulk_wait = &wait;
	block_put(&engine.out, &engine.out_size, &engine.out_room, block, BULK_BYTES);
	result = rf_link_wait(link, &wait, &call);
	rf_wait_end(&wait);
	rf_link_unlock(link);

	check(result == 0 && engine.bulk_got == BULK_BYTES, "16 MiB both ways");
	printf("remote-link: 16 MiB both ways in %lld ms\n", (long long)(now_ms() - started));
	rf_link_close(link);
	free(block);
	engine_free(&engine);
	server_stop(&server);
}

/* A server that gives a byte at a time, and an engine that takes a few bytes at a time. */
static void
test_pieces(
	void)
{
	static const enum server_mode modes[2] = { SERVER_ONE_BYTE, SERVER_ECHO };
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	char line[LINE_MOST];
	int round;
	int which;
	int wrong = 0;

	for (which = 0; which < 2; which++) {
		server_start(&server, modes[which]);
		memset(&engine, 0, sizeof(engine));
		engine.take_limit = which == 1 ? 3 : 0;
		link = open_link("127.0.0.1", server.port, &engine);
		for (round = 0; round < 50; round++) {
			(void)snprintf(line, sizeof(line), "0 piece %d with a tail long enough to be cut into several parts\n", round);
			if (ask(link, &engine, 0, line, 30000, NULL) != 0)
				wrong++;
		}
		rf_link_close(link);
		engine_free(&engine);
		server_stop(&server);
	}
	check(wrong == 0, "one byte at a time, and an engine that takes 3 bytes");
}

/* An engine that takes nothing keeps the bytes, does not spin, and takes them once it is sent for. */
static void
test_paused(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	struct rf_wait wait;
	struct rf_call call;
	unsigned long inputs;
	int result;

	server_start(&server, SERVER_SEND_CLOSE);
	memset(&engine, 0, sizeof(engine));
	engine.paused = 1;
	link = open_link("127.0.0.1", server.port, &engine);
	sleep_ms(400);

	rf_link_lock(link);
	inputs = engine.inputs;
	check(inputs < 100, "a paused engine is not asked over and over");
	(void)rf_wait_begin(&wait);
	engine.slot[0] = &wait;
	(void)snprintf(engine.expected[0], LINE_MOST, "0 hello\n");
	engine.paused = 0;
	rf_call_begin(&call, NULL, 5000, 0);
	result = rf_link_wait(link, &wait, &call);
	engine.slot[0] = NULL;
	rf_wait_end(&wait);
	rf_link_unlock(link);

	check(result == 0, "the last bytes before the close are delivered");
	sleep_ms(200);
	check(rf_link_state(link) == ECONNABORTED, "the engine's reason ends the link");
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

/* A silent server: the deadline and the given up flag end the wait in time. */
static void
test_silent(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	atomic_int given_up;
	int64_t started;
	int64_t took;
	int result;
	struct rf_wait wait;
	struct rf_call call;

	server_start(&server, SERVER_SILENT);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);

	started = now_ms();
	result = ask(link, &engine, 0, "0 nothing\n", 300, NULL);
	took = now_ms() - started;
	check(result == ETIMEDOUT && took >= 290 && took < 800, "a deadline ends the wait within 500 ms after");

	/* A call given up before the wait ends it at once. */
	atomic_init(&given_up, 0);
	rf_call_begin(&call, &given_up, 30000, 0);
	rf_link_lock(link);
	(void)rf_wait_begin(&wait);
	rf_link_unlock(link);
	atomic_store(&given_up, 1);
	started = now_ms();
	rf_link_lock(link);
	result = rf_link_wait(link, &wait, &call);
	rf_wait_end(&wait);
	rf_link_unlock(link);
	took = now_ms() - started;
	check(result == ECANCELED && took < 500, "a given up call ends the wait within 500 ms");

	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

/* Raises a flag after a while, from another thread. */
struct later {
	atomic_int *flag;
	struct rf_link *link;
	int wait_ms;
};

static void *
later_thread(
	void *argument)
{
	struct later *later = argument;

	sleep_ms(later->wait_ms);
	if (later->flag != NULL)
		atomic_store(later->flag, 1);
	if (later->link != NULL) {
		rf_link_stop(later->link);
		rf_link_stop(later->link);
	}
	return NULL;
}

static void
test_given_up_while_waiting(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	atomic_int given_up;
	struct later later;
	pthread_t thread;
	int64_t started;
	int64_t took;
	int result;

	server_start(&server, SERVER_SILENT);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	atomic_init(&given_up, 0);
	later.flag = &given_up;
	later.link = NULL;
	later.wait_ms = 150;
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	result = ask(link, &engine, 0, "0 nothing\n", 30000, &given_up);
	took = now_ms() - started;
	(void)pthread_join(thread, NULL);
	check(result == ECANCELED && took >= 140 && took < 650, "a call given up from another thread ends within 500 ms");
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

/* The server closes: eight waiters all see ENOTCONN within a second. */
static void
test_cut(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	struct asker askers[SLOTS];
	int wrong;
	int index;
	int64_t slowest = 0;

	server_start(&server, SERVER_CUT);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	wrong = run_askers(link, &engine, SLOTS, 1, ENOTCONN, askers);
	check(wrong == 0, "a cut connection wakes every waiter with ENOTCONN");
	for (index = 0; index < SLOTS; index++) {
		int64_t took = askers[index].ended_at_ms - atomic_load(&server.closed_at_ms);

		if (took > slowest)
			slowest = took;
	}
	check(slowest < 1000, "within 1 s of the cut");
	check(rf_link_state(link) == ECONNABORTED, "the state keeps the reason");
	check(ask(link, &engine, 0, "0 later\n", 5000, NULL) == ENOTCONN, "a wait after the end gives ENOTCONN at once");
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

static void
test_stop(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	struct asker askers[SLOTS];
	struct later later;
	pthread_t thread;
	int wrong;
	int64_t started;

	server_start(&server, SERVER_SILENT);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	later.flag = NULL;
	later.link = link;
	later.wait_ms = 150;
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	wrong = run_askers(link, &engine, 4, 1, ENOTCONN, askers);
	(void)pthread_join(thread, NULL);
	check(wrong == 0 && now_ms() - started < 1000, "rf_link_stop from another thread wakes the waiters");
	check(rf_link_state(link) == ENOTCONN, "a stopped link says ENOTCONN");
	rf_link_stop(link);
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

/* What the engine queued before the stop still goes out. */
static void
test_goodbye(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;

	server_start(&server, SERVER_ECHO);
	memset(&engine, 0, sizeof(engine));
	link = open_link("127.0.0.1", server.port, &engine);
	sleep_ms(100);
	rf_link_lock(link);
	block_put(&engine.out, &engine.out_size, &engine.out_room, "0 bye\n", 6);
	rf_link_unlock(link);
	rf_link_stop(link);
	rf_link_close(link);
	sleep_ms(200);
	check(atomic_load(&server.lines) == 1, "the goodbye queued before the stop arrives");
	engine_free(&engine);
	server_stop(&server);
}

/* An address that never answers: a listener whose backlog is full. */
struct blocker {
	int listener;
	int clients[8];
};

static void
blocker_start(
	struct blocker *blocker,
	unsigned port)
{
	struct sockaddr_in address;
	int index;

	blocker->listener = listen_on("127.0.0.2", &port, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	(void)inet_pton(AF_INET, "127.0.0.2", &address.sin_addr);
	address.sin_port = htons((uint16_t)port);
	for (index = 0; index < 8; index++) {
		blocker->clients[index] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
		(void)connect(blocker->clients[index], (struct sockaddr *)&address, sizeof(address));
	}
	sleep_ms(100);
}

static void
blocker_stop(
	struct blocker *blocker)
{
	int index;

	for (index = 0; index < 8; index++)
		(void)close(blocker->clients[index]);
	(void)close(blocker->listener);
}

static void
test_dial(
	void)
{
	struct server server;
	struct blocker blocker;
	struct rf_call call;
	struct sockaddr_in peer;
	socklen_t length = sizeof(peer);
	atomic_int given_up;
	struct later later;
	pthread_t thread;
	unsigned closed_port = 0;
	int closed;
	int descriptor;
	int error;
	int64_t started;
	int64_t took;

	/* A port nobody waits on. */
	closed = listen_on("127.0.0.1", &closed_port, 1);
	(void)close(closed);
	rf_call_begin(&call, NULL, 10000, 0);
	error = rf_link_dial("127.0.0.1", closed_port, 5000, &call, &descriptor);
	check(error == ECONNREFUSED && descriptor == -1 && call.detail[0] != '\0', "a closed port is ECONNREFUSED");

	/* A silent address before an answering one. */
	server_start(&server, SERVER_ECHO);
	blocker_start(&blocker, server.port);
	rf_call_begin(&call, NULL, 10000, 0);
	started = now_ms();
	error = rf_link_dial("two.test", server.port, 5000, &call, &descriptor);
	took = now_ms() - started;
	check(error == 0 && took < 1000, "the second address connects within 1 s");
	if (error == 0) {
		(void)getpeername(descriptor, (struct sockaddr *)&peer, &length);
		check(peer.sin_addr.s_addr == htonl(0x7f000001U), "it is the answering address");
		(void)close(descriptor);
	}
	printf("remote-link: the second address connected after %lld ms\n", (long long)took);

	/* Only the silent one: the deadline, the flag and the time per address. */
	rf_call_begin(&call, NULL, 300, 0);
	started = now_ms();
	error = rf_link_dial("127.0.0.2", server.port, 10000, &call, &descriptor);
	took = now_ms() - started;
	check(error == ETIMEDOUT && took >= 290 && took < 800, "a deadline ends a connect within 500 ms after");

	atomic_init(&given_up, 0);
	later.flag = &given_up;
	later.link = NULL;
	later.wait_ms = 200;
	rf_call_begin(&call, &given_up, 30000, 0);
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	error = rf_link_dial("127.0.0.2", server.port, 10000, &call, &descriptor);
	took = now_ms() - started;
	(void)pthread_join(thread, NULL);
	check(error == ECANCELED && took >= 190 && took < 700, "a given up connect ends within 500 ms");

	rf_call_begin(&call, NULL, 30000, 0);
	started = now_ms();
	error = rf_link_dial("127.0.0.2", server.port, 400, &call, &descriptor);
	took = now_ms() - started;
	check(error == ETIMEDOUT && took >= 390 && took < 1200, "each address has its own time");

	blocker_stop(&blocker);
	server_stop(&server);
}

struct dialer {
	unsigned port;
	int error;
};

static void *
slow_dial_thread(
	void *argument)
{
	struct dialer *dialer = argument;
	struct rf_call call;
	int descriptor;

	rf_call_begin(&call, NULL, 20000, 0);
	dialer->error = rf_link_dial("slow.test", dialer->port, 5000, &call, &descriptor);
	if (dialer->error == 0)
		(void)close(descriptor);
	return NULL;
}

static void
test_names(
	void)
{
	struct server server;
	struct rf_call call;
	struct dialer dialers[6];
	pthread_t threads[6];
	struct later later;
	pthread_t thread;
	atomic_int given_up;
	int descriptor;
	int error;
	int index;
	int64_t started;
	int64_t took;

	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_link_dial("nobody.invalid", 22, 5000, &call, &descriptor);
	check(error == EADDRNOTAVAIL && call.detail[0] != '\0', "a name that does not exist is EADDRNOTAVAIL");
	printf("remote-link: nobody.invalid: %s\n", call.detail);

	server_start(&server, SERVER_ECHO);

	/* Six look ups at once use at most four helpers, and all of them end. */
	for (index = 0; index < 6; index++) {
		dialers[index].port = server.port;
		(void)pthread_create(&threads[index], NULL, slow_dial_thread, &dialers[index]);
	}
	for (index = 0; index < 6; index++) {
		(void)pthread_join(threads[index], NULL);
		check(dialers[index].error == 0, "a slow name is found");
	}
	check(atomic_load(&lookups_most) <= 4, "at most four helpers look names up at once");

	/* The flag given up while the helper still looks. */
	atomic_init(&given_up, 0);
	later.flag = &given_up;
	later.link = NULL;
	later.wait_ms = 200;
	rf_call_begin(&call, &given_up, 30000, 0);
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	error = rf_link_dial("slow.test", server.port, 5000, &call, &descriptor);
	took = now_ms() - started;
	(void)pthread_join(thread, NULL);
	check(error == ECANCELED && took < 700, "a look up given up ends within 500 ms");
	sleep_ms(2500);

	/* A resolver that does not answer is left after fifteen seconds. */
	rf_call_begin(&call, NULL, 60000, 0);
	started = now_ms();
	error = rf_link_dial("hang.test", server.port, 5000, &call, &descriptor);
	took = now_ms() - started;
	check(error == ETIMEDOUT && took >= 14900 && took < 15600, "a silent resolver ends after 15 s");
	sleep_ms(1800);
	server_stop(&server);
}

/* An idle link wakes only when the engine asked to. */
static void
test_idle(
	void)
{
	struct server server;
	struct test_engine engine;
	struct rf_link *link;
	unsigned long ticks;

	server_start(&server, SERVER_ECHO);
	memset(&engine, 0, sizeof(engine));
	engine.tick_ms = 1000;
	link = open_link("127.0.0.1", server.port, &engine);
	sleep_ms(10000);
	rf_link_lock(link);
	ticks = engine.ticks;
	rf_link_unlock(link);
	printf("remote-link: %lu wake ups in 10 idle seconds with a 1 s timer\n", ticks);
	check(ticks >= 9 && ticks <= 13, "an idle link wakes about once per tick");
	rf_link_close(link);
	engine_free(&engine);
	server_stop(&server);
}

/* Counts the entries of a directory of /proc/self. */
static int
entries(
	const char *path)
{
	DIR *directory;
	struct dirent *entry;
	int count = 0;

	directory = opendir(path);
	if (directory == NULL)
		return -1;
	while ((entry = readdir(directory)) != NULL) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(directory);
	return count;
}

int
main(
	void)
{
	struct rf_call call;
	int descriptors;
	int threads;
	int descriptor;
	int attempt;

	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The first link and look up make whatever the runtime keeps for good. */
	test_pieces();
	rf_call_begin(&call, NULL, 30000, 0);
	(void)rf_link_dial("nobody.invalid", 22, 5000, &call, &descriptor);
	sleep_ms(200);
	descriptors = entries("/proc/self/fd");
	threads = entries("/proc/self/task");

	test_round_trips();
	test_bulk();
	test_pieces();
	test_paused();
	test_silent();
	test_given_up_while_waiting();
	test_cut();
	test_stop();
	test_goodbye();
	test_dial();
	test_names();
	test_idle();

	/* Nothing is left behind; a joined thread may take a moment to leave the list. */
	for (attempt = 0; attempt < 50; attempt++) {
		if (entries("/proc/self/fd") == descriptors && entries("/proc/self/task") == threads)
			break;
		sleep_ms(100);
	}
	check(entries("/proc/self/fd") == descriptors, "no descriptor is left");
	check(entries("/proc/self/task") == threads, "no thread is left");

	if (failures != 0) {
		printf("remote-link: %d checks failed\n", failures);
		return 1;
	}
	printf("remote-link: all checks passed\n");
	return 0;
}
