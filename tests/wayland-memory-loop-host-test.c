/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the event loop when memory is refused (main.c, wire.c,
 * memory-short.c): a client's send or receive is kept and tried again, its
 * bytes in order and its descriptor with them, and the client is let go
 * only at the queue's limit; a wait on the whole set that stays refused
 * still serves the timers, the clients and the threads' results; the set
 * it waits on is tried again; an accept refused holds the listener for a
 * while, and a connection that cannot be had is turned away alone.  Each way round is counted as often as it was taken, said at
 * thinned numbers, kept out of the log while a secret is typed, and totalled
 * at the end; a failed run says its first failure again.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wall -Wextra -Werror -g -I. \
 *    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    -Wl,--wrap=send -Wl,--wrap=sendmsg -Wl,--wrap=recvmsg -Wl,--wrap=poll \
 *    -Wl,--wrap=realloc -Wl,--wrap=calloc -Wl,--wrap=accept4 \
 *    -Wl,--wrap=syslog -Wl,--wrap=openlog \
 *    tests/wayland-memory-loop-host-test.c \
 *    userland/desktop/wayland/wire.c userland/desktop/wayland/memory-short.c \
 *    userland/desktop/wayland/threads.c userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -pthread && <out>
 */

#define main compositor_main
#include "userland/desktop/wayland/main.c"
#undef main

#include <sys/stat.h>

/* How many turns of the loop a case may take before it is given up. */
#define TEST_TURNS	2000U

/* The server under test. */
static struct kwl_server test_server;

/* How many of each call the wraps still refuse. */
static unsigned test_send_refusals;
static unsigned test_recv_refusals;
static unsigned test_poll_refusals;
static unsigned test_realloc_refusals;
static unsigned test_client_refusals;
static unsigned test_accept_refusals;

/* The errno a refused send gives, and a refused wait. */
static int test_send_errno;
static int test_poll_errno;

/* Whether every wait on more than 32 entries is refused, as one the kernel must allocate for. */
static unsigned test_poll_stuck;

/* What the parts of a pass saw: the seat's ticks, the threads' results taken after a wake, the most watched at a tick. */
static unsigned test_seat_ticks;
static unsigned test_woken_drains;
static int test_watch_descriptor = -1;
static unsigned test_watched_max;

/* The waits that had the listener held back. */
static unsigned test_listener_held;

/* The turns of the loop taken, when the case is done, and the waits on a held connection that were wrong. */
static unsigned test_turns;
static int (*test_done)(void);
static unsigned test_held_waits;
static unsigned test_held_wrong;

/* The clients let go. */
static unsigned test_destroyed;

/* The lines to the session manager the backend says it put off, and the hand-over's ticks asked for them. */
static uint32_t test_deferred;
static unsigned test_handoffs;

/* The system log's lines, one after another. */
static char test_syslog[4096];

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

ssize_t __real_send(int descriptor, const void *bytes, size_t size, int flags);
ssize_t __real_sendmsg(int descriptor, const struct msghdr *message, int flags);
ssize_t __real_recvmsg(int descriptor, struct msghdr *message, int flags);
int __real_poll(struct pollfd *descriptors, nfds_t count, int timeout);
void *__real_realloc(void *pointer, size_t size);
void *__real_calloc(size_t count, size_t size);
int __real_accept4(int descriptor, struct sockaddr *address, socklen_t *length, int flags);

/* The fakes of the compositor's other parts. */
int kwl_system_dialog_showing(void) { return 0; }
int kwl_system_account_running(void) { return 0; }
int kwl_text_input_secret(struct kwl_server *server) { (void)server; return 0; }
int kwl_text_input_enabled(struct kwl_server *server) { (void)server; return 1; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return 0; }
int kwl_keyboard_showing(void) { return 0; }
void kwl_gpu_release(struct kwl_server *server) { (void)server; }
void kwl_gpu_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
void kwl_input_scan(struct kwl_server *server) { server->input_scan_time = 1U; }
int kl_backend_input_events(const struct kl_backend *backend) { (void)backend; return 1; }
int kl_backend_wakes(const struct kl_backend *backend) { (void)backend; return 1; }
uint32_t kl_backend_session_deferred(const struct kl_backend *backend) { (void)backend; return test_deferred; }
void kwl_handoff_tick(struct kwl_server *server) { (void)server; test_handoffs++; }
void kwl_window_bounds_refresh(struct kwl_server *server) { (void)server; }
void
kwl_settings_tick(struct kwl_server *server)
{
	if (server->watched_count > test_watched_max)
		test_watched_max = server->watched_count;
	kwl_watch(server, test_watch_descriptor, POLLIN);
}
void kwl_system_tick(struct kwl_server *server) { (void)server; }
void kwl_ime_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
void kwl_input_mode_tick(struct kwl_server *server) { (void)server; }
void kwl_app_indicator_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
int kwl_netdisp_rdp_fd(const struct kwl_server *server) { (void)server; return -1; }
size_t kwl_os_poll_count(const struct kwl_server *server) { (void)server; return 0U; }
void kwl_os_poll_fill(struct kwl_server *server, struct pollfd *descriptors) { (void)server; (void)descriptors; }
void kwl_os_poll_done(struct kwl_server *server, const struct pollfd *descriptors) { (void)server; (void)descriptors; }
void kwl_input_sync(struct kwl_server *server) { (void)server; }
void kwl_compose_give_tasks(struct kwl_server *server) { (void)server; }
int kwl_netdisp_timeout(const struct kwl_server *server, uint64_t now) { (void)server; (void)now; return -1; }
void kwl_netdisp_poll(struct kwl_server *server) { (void)server; }
void kwl_netdisp_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
void kwl_io_take(struct kwl_server *server) { (void)server; }
void kwl_screenshot_take(struct kwl_server *server) { (void)server; }
void kwl_scanout_take(struct kwl_server *server) { (void)server; }
void kwl_compose_poll(struct kwl_server *server) { (void)server; }
void kwl_display_take(struct kwl_server *server) { (void)server; }
void kwl_glass_glyphs_poll(struct kwl_server *server) { (void)server; }
void kwl_glass_blur_take(struct kwl_server *server) { (void)server; }
void kwl_keyboard_hand_take(struct kwl_server *server) { (void)server; }
void kwl_output_hotplug_take(struct kwl_server *server) { (void)server; }
void kwl_input_drain(struct kwl_server *server) { if (server->woken != 0U) test_woken_drains++; }
void kwl_backend_seat_tick(struct kwl_server *server) { (void)server; test_seat_ticks++; }
void kwl_clipboard_poll(struct kwl_server *server) { (void)server; }
void kwl_data_tick(struct kwl_server *server) { (void)server; }
void kwl_shot_tick(struct kwl_server *server) { (void)server; }
void kwl_record_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
int kwl_record_child_ended(struct kwl_server *server, long child, int status) { (void)server; (void)child; (void)status; return 0; }
void kwl_record_finish(struct kwl_server *server) { (void)server; }
void kwl_record_panel_tick(struct kwl_server *server) { (void)server; }
void kwl_bridge_tick(struct kwl_server *server) { (void)server; }
void kwl_rdp_poll(struct kwl_server *server) { (void)server; }
int kwl_retire_tick(struct kwl_server *server) { (void)server; return 0; }
void kwl_schedule(struct kwl_server *server) { server->dirty = 0U; }
int kwl_retire_ready(struct kwl_server *server, uint64_t now) { (void)server; (void)now; return 0; }
void kwl_retire_pace(struct kwl_server *server) { (void)server; }
char *kwl_client_program(struct kwl_client *client) { (void)client; return NULL; }
struct kwl_object *kwl_create(struct kwl_client *client, uint32_t id, enum kwl_kind kind, uint32_t version) { static struct kwl_object object; (void)client; (void)id; (void)kind; (void)version; return &object; }
void __wrap_openlog(const char *identity, int options, int facility) { (void)identity; (void)options; (void)facility; }

/* Keeps the system log's lines. */
void
__wrap_syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	(void)priority;
	used = strlen(test_syslog);
	va_start(arguments, format);
	(void)vsnprintf(test_syslog + used, sizeof(test_syslog) - used, format, arguments);
	va_end(arguments);
	used = strlen(test_syslog);
	(void)snprintf(test_syslog + used, sizeof(test_syslog) - used, "\n");
}

/* A client let go: out of the list, its descriptor closed. */
void
kwl_client_destroy(
	struct kwl_client *client)
{
	struct kwl_client **link;
	struct kwl_packet *packet;

	for (link = &client->server->clients; *link != NULL; link = &(*link)->next) {
		if (*link == client) {
			*link = client->next;
			break;
		}
	}
	while (client->output_head != NULL) {
		packet = client->output_head;
		client->output_head = packet->next;
		kwl_packet_free(packet);
	}
	close(client->fd);
	free(client);
	test_destroyed++;
}

/* A send that finds no memory while told to. */
ssize_t
__wrap_send(
	int descriptor,
	const void *bytes,
	size_t size,
	int flags)
{
	if (test_send_refusals != 0U) {
		test_send_refusals--;
		errno = test_send_errno;
		return -1;
	}
	return __real_send(descriptor, bytes, size, flags);
}

/* The same for a send with a descriptor. */
ssize_t
__wrap_sendmsg(
	int descriptor,
	const struct msghdr *message,
	int flags)
{
	if (test_send_refusals != 0U) {
		test_send_refusals--;
		errno = test_send_errno;
		return -1;
	}
	return __real_sendmsg(descriptor, message, flags);
}

/* A receive that finds no memory while told to. */
ssize_t
__wrap_recvmsg(
	int descriptor,
	struct msghdr *message,
	int flags)
{
	if (test_recv_refusals != 0U) {
		test_recv_refusals--;
		errno = ENOMEM;
		return -1;
	}
	return __real_recvmsg(descriptor, message, flags);
}

/* The loop's wait: refused while told to; a held connection must not be waited on; the case ends when done. */
int
__wrap_poll(
	struct pollfd *descriptors,
	nfds_t count,
	int timeout)
{
	struct kwl_client *client;
	nfds_t index;

	test_turns++;
	if (test_turns >= TEST_TURNS)
		stop_requested = 1;
	/* A look at a part of the set does not wait, and is never refused. */
	if (timeout != 0 && test_poll_refusals != 0U) {
		test_poll_refusals--;
		errno = test_poll_errno;
		return -1;
	}
	if (test_poll_stuck && count > 32U) {
		errno = test_poll_errno;
		return -1;
	}

	/* A listener held back has no events asked for. */
	if (test_server.listener >= 0 && test_server.accept_retry_ms > kwl_milliseconds()) {
		for (index = 0; index < count; index++) {
			if (descriptors[index].fd != test_server.listener)
				continue;
			test_listener_held++;
			if (descriptors[index].events != 0)
				test_held_wrong++;
		}
	}

	/* A client held back has no events asked for. */
	for (client = test_server.clients; client != NULL; client = client->next) {
		if (client->retry_ms <= kwl_milliseconds())
			continue;
		for (index = 0; index < count; index++) {
			if (descriptors[index].fd != client->fd)
				continue;
			test_held_waits++;
			if (descriptors[index].events != 0)
				test_held_wrong++;
		}
	}

	if (test_done != NULL && test_done())
		stop_requested = 1;
	return __real_poll(descriptors, count, 2);
}

/* The loop's wait set that cannot grow while told to. */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	if (test_realloc_refusals != 0U) {
		test_realloc_refusals--;
		return NULL;
	}
	return __real_realloc(pointer, size);
}

/* A client's storage that cannot be had while told to. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	if (size == sizeof(struct kwl_client) && test_client_refusals != 0U) {
		test_client_refusals--;
		return NULL;
	}
	return __real_calloc(count, size);
}

/* An accept that finds no memory while told to. */
int
__wrap_accept4(
	int descriptor,
	struct sockaddr *address,
	socklen_t *length,
	int flags)
{
	if (test_accept_refusals != 0U) {
		test_accept_refusals--;
		errno = ENOMEM;
		return -1;
	}
	return __real_accept4(descriptor, address, length, flags);
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Reports whether the log holds a text. */
static int
log_holds(
	const char *text)
{
	static char content[65536];
	size_t size;
	FILE *file;

	fflush(stdout);
	file = fopen("/proc/self/fd/1", "r");
	if (file == NULL)
		return 0;
	size = fread(content, 1U, sizeof(content) - 1U, file);
	content[size] = '\0';
	fclose(file);
	return strstr(content, text) != NULL;
}

/* A client on one end of a socket pair; the test holds the other. */
static struct kwl_client *
client_make(
	int *peer)
{
	struct kwl_client *client;
	int pair[2];

	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0, "socket pair");
	client = __real_calloc(1U, sizeof(*client));
	client->server = &test_server;
	client->fd = pair[0];
	client->number = ++test_server.client_serial;
	client->next = test_server.clients;
	test_server.clients = client;
	*peer = pair[1];
	return client;
}

/* Runs the event loop until the case is done. */
static void
loop_run(
	int (*done)(void))
{
	stop_requested = 0;
	test_server.failed = 0;
	test_turns = 0U;
	test_done = done;
	(void)event_loop(&test_server);
	check(test_turns < TEST_TURNS, "the case ended in time");
}

/* Done when every client's queue has gone out. */
static int
queues_empty(
	void)
{
	struct kwl_client *client;

	for (client = test_server.clients; client != NULL; client = client->next) {
		if (client->output_head != NULL)
			return 0;
	}
	return 1;
}

/* Done when the first client's input arrived. */
static int
input_arrived(
	void)
{
	if (test_server.clients == NULL)
		return 1;
	return test_server.clients->input_size == 4U;
}

/* Done when the clients are gone. */
static int
clients_gone(
	void)
{
	return test_server.clients == NULL;
}

/* Done once the loop has waited a few times. */
static int
a_few_turns(
	void)
{
	return test_turns > 8U;
}

/* Done when a connection was taken. */
static int
client_had(
	void)
{
	return test_server.clients != NULL;
}

/* Never done: the case ends by its own bound. */
static int
never_done(
	void)
{
	return 0;
}

/* Reads what the peer holds, with a descriptor if one came; returns the bytes. */
static size_t
peer_read(
	int peer,
	unsigned char *bytes,
	size_t room,
	int *descriptor)
{
	struct msghdr message;
	struct iovec vector;
	union {
		struct cmsghdr alignment;
		unsigned char bytes[CMSG_SPACE(sizeof(int))];
	} control;
	struct cmsghdr *header;
	size_t used;
	ssize_t got;

	used = 0U;
	for (;;) {
		memset(&message, 0, sizeof(message));
		vector.iov_base = bytes + used;
		vector.iov_len = room - used;
		message.msg_iov = &vector;
		message.msg_iovlen = 1;
		message.msg_control = control.bytes;
		message.msg_controllen = sizeof(control.bytes);
		got = __real_recvmsg(peer, &message, MSG_DONTWAIT);
		if (got <= 0)
			break;
		header = CMSG_FIRSTHDR(&message);
		if (header != NULL && header->cmsg_type == SCM_RIGHTS)
			memcpy(descriptor, CMSG_DATA(header), sizeof(int));
		used += (size_t)got;
	}
	return used;
}

/* A client's events through refused sends: all of them in order, the descriptor with its event. */
static void
case_send(
	void)
{
	struct kwl_client *client;
	unsigned char bytes[256];
	uint32_t word;
	size_t size;
	int descriptor;
	int pipes[2];
	int peer;
	unsigned index;

	client = client_make(&peer);
	check(pipe(pipes) == 0, "pipe");
	for (index = 0U; index < 3U; index++) {
		word = 100U + index;
		if (index == 1U)
			check(kwl_emit_fd(client, 7U, index, &word, sizeof(word), pipes[0]) == 0, "emit with a descriptor");
		else
			check(kwl_emit(client, 7U, index, &word, sizeof(word)) == 0, "emit");
	}

	test_send_refusals = 3U;
	test_send_errno = ENOMEM;
	loop_run(queues_empty);
	check(test_server.clients == client && test_destroyed == 0U, "send refused: the client stays");
	check(test_server.short_count[KWL_SHORT_SEND] == 3U, "send refused: three counted");

	descriptor = -1;
	size = peer_read(peer, bytes, sizeof(bytes), &descriptor);
	check(size == 36U, "send refused: every byte arrived once");
	for (index = 0U; index < 3U; index++) {
		memcpy(&word, bytes + index * 12U + 8U, sizeof(word));
		check(word == 100U + index, "send refused: in order");
	}
	check(descriptor >= 0, "send refused: the descriptor arrived");

	/* The other refusal for want of memory is the same. */
	word = 1U;
	check(kwl_emit(client, 7U, 0U, &word, sizeof(word)) == 0, "emit");
	test_send_refusals = 1U;
	test_send_errno = ENOBUFS;
	loop_run(queues_empty);
	check(test_server.clients == client && test_server.short_count[KWL_SHORT_SEND] == 4U, "no buffer space: kept and counted");

	/* A peer that stopped reading for good is still let go. */
	test_send_refusals = 1U;
	test_send_errno = EPIPE;
	check(kwl_emit(client, 7U, 0U, &word, sizeof(word)) == 0, "emit");
	loop_run(clients_gone);
	check(test_destroyed == 1U && test_server.short_count[KWL_SHORT_SEND] == 4U, "another error ends the client, not counted");
	check(log_holds("reason=flush errno=32"), "the line says the error");
	close(peer);
	close(pipes[0]);
	close(pipes[1]);
}

/* While sends keep failing, the client goes only at the queue's limit. */
static void
case_limit(
	void)
{
	struct kwl_client *client;
	static unsigned char payload[4000];
	int peer;
	int error;
	unsigned emitted;

	client = client_make(&peer);
	test_send_refusals = 100000U;
	test_send_errno = ENOMEM;
	error = 0;
	for (emitted = 0U; emitted < 100000U && error == 0; emitted++) {
		error = kwl_emit(client, 7U, 0U, payload, sizeof(payload));
		(void)kwl_flush(client);
	}
	check(error == ENOBUFS, "the queue's limit refuses the event");
	check(client->output_bytes <= KWL_OUTPUT_MAX, "the queue stayed within its limit");
	test_send_refusals = 0U;
	test_destroyed = 0U;
	kwl_client_destroy(client);
	close(peer);
}

/* A client's requests through refused receives. */
static void
case_receive(
	void)
{
	struct kwl_client *client;
	uint32_t before;
	uint32_t word;
	int peer;

	client = client_make(&peer);
	before = test_server.short_count[KWL_SHORT_RECEIVE];
	word = 0x12345678U;
	check(write(peer, &word, sizeof(word)) == 4, "request written");
	test_recv_refusals = 2U;
	loop_run(input_arrived);
	check(test_server.clients == client, "receive refused: the client stays");
	check(client->input_size == 4U && memcmp(client->input, &word, 4U) == 0, "receive refused: the bytes arrived");
	check(test_server.short_count[KWL_SHORT_RECEIVE] == before + 2U, "receive refused: two counted");
	check(test_held_waits > 0U && test_held_wrong == 0U, "a held connection is not waited on");
	kwl_client_destroy(client);
	close(peer);
}

/* The loop's own wait, its set and new connections refused. */
static void
case_loop(
	void)
{
	struct sockaddr_un address;
	socklen_t length;
	int listener;
	int connection;
	uint32_t word;
	int watched[2];
	int peer;

	/* The wait refused three times. */
	test_poll_refusals = 3U;
	test_poll_errno = ENOMEM;
	loop_run(a_few_turns);
	check(test_server.failed == 0 && test_server.short_count[KWL_SHORT_POLL] == 3U, "the wait refused: three counted");
	check(poll_capacity >= 128U, "the wait set's first room is taken at the start");

	/* The set cannot grow twice (a set of more connections than it holds); what a tick watches does not pile up. */
	(void)client_make(&peer);
	for (word = 0U; word < 200U; word++)
		(void)client_make(&connection);
	check(pipe(watched) == 0, "watched pipe");
	test_watch_descriptor = watched[0];
	test_watched_max = 0U;
	test_server.watched_count = 0U;
	test_realloc_refusals = 2U;
	loop_run(a_few_turns);
	check(test_server.failed == 0 && test_server.short_count[KWL_SHORT_POLL] == 5U, "the set refused: two more counted");
	check(test_watched_max <= 1U, "the watched set does not pile up over passes given up");
	test_watch_descriptor = -1;
	test_server.watched_count = 0U;
	close(watched[0]);
	close(watched[1]);
	while (test_server.clients != NULL)
		kwl_client_destroy(test_server.clients);
	close(peer);

	/* A listener in the abstract namespace. */
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path + 1, sizeof(address.sun_path) - 1U, "keiland-memory-test-%ld", (long)getpid());
	length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1U + strlen(address.sun_path + 1));
	check(bind(listener, (struct sockaddr *)&address, length) == 0 && listen(listener, 4) == 0, "listener");
	test_server.listener = listener;

	/* A connection whose storage cannot be had is closed alone. */
	connection = socket(AF_UNIX, SOCK_STREAM, 0);
	check(connect(connection, (struct sockaddr *)&address, length) == 0, "connect");
	test_client_refusals = 1U;
	loop_run(a_few_turns);
	check(test_server.failed == 0 && test_server.clients == NULL, "no storage: the connection is turned away");
	check(test_server.short_count[KWL_SHORT_ACCEPT] == 1U, "no storage: counted");
	check(read(connection, &word, sizeof(word)) == 0, "no storage: the peer sees it closed");
	close(connection);

	/* An accept without memory is tried again after a while, the listener not waited on meanwhile. */
	connection = socket(AF_UNIX, SOCK_STREAM, 0);
	check(connect(connection, (struct sockaddr *)&address, length) == 0, "connect");
	test_accept_refusals = 2U;
	test_listener_held = 0U;
	test_held_wrong = 0U;
	loop_run(client_had);
	check(test_listener_held > 0U && test_held_wrong == 0U, "accept refused: the listener is held back");
	check(test_server.failed == 0 && test_server.clients != NULL, "accept refused: the connection is had later");
	check(test_server.short_count[KWL_SHORT_ACCEPT] == 3U, "accept refused: two more counted");
	while (test_server.clients != NULL)
		kwl_client_destroy(test_server.clients);
	close(connection);
	close(listener);
	test_server.listener = -1;
}

/* The backend's put-off lines are taken into the numbers, and the hand-over armed once for them. */
static void
case_session(
	void)
{
	test_deferred = 2U;
	loop_run(a_few_turns);
	check(test_server.short_count[KWL_SHORT_SESSION] == 2U, "session: the backend's number is taken");
	check(test_handoffs == 1U, "session: the hand-over is armed once");
	check(log_holds("KWL MEMORY short step=session count=2\n"), "session: said");
}

/*
 * A wait that stays refused: the loop goes on in parts, so that a timer
 * fires, a client far down the set is read, a thread's wake is seen and the
 * seat is looked after.
 */
static void
case_stuck(
	int refusal)
{
	struct kwl_client *first;
	unsigned long before;
	uint32_t word;
	int connection;
	int peer;
	unsigned index;

	/* The first client made is the last in the set, beyond its first part. */
	first = client_make(&peer);
	for (index = 0U; index < 40U; index++)
		(void)client_make(&connection);
	word = 0x0badcafeU;
	check(write(peer, &word, sizeof(word)) == 4, "stuck: request written");
	check(write(test_server.wake[1], "w", 1U) == 1, "stuck: a thread's wake");

	test_poll_stuck = 1U;
	test_poll_errno = refusal;
	test_seat_ticks = 0U;
	test_woken_drains = 0U;
	before = test_server.short_count[KWL_SHORT_POLL];
	test_server.timeout_ms = 150U;
	test_server.time_up = 0U;
	loop_run(never_done);
	check(test_server.failed == 0 && test_server.time_up != 0U, "stuck: the timers still fire");
	check(first->input_size == 4U, "stuck: a client is still read");
	check(test_woken_drains > 0U, "stuck: the threads' results are still taken");
	check(test_seat_ticks > 3U, "stuck: the passes go on");
	check(test_server.short_count[KWL_SHORT_POLL] - before >= 3U, "stuck: counted");

	test_poll_stuck = 0U;
	test_server.timeout_ms = UINT64_MAX;
	test_server.time_up = 0U;
	while (test_server.clients != NULL)
		kwl_client_destroy(test_server.clients);
	close(peer);
}

/* The lines: thinned, without a secret's part, totalled. */
static void
case_lines(
	void)
{
	uint32_t sent;

	/*
	 * A kind is said at its first pass and then at twice the number: the
	 * receives at 1 and 2, the sends (two of them refused before the first
	 * pass) at 2 and 4, never at 3.
	 */
	check(log_holds("KWL MEMORY short step=receive count=1\n"), "the first is said");
	check(log_holds("KWL MEMORY short step=send count=2\n") && log_holds("KWL MEMORY short step=send count=4\n"), "then at twice the number");
	check(!log_holds("KWL MEMORY short step=send count=3\n"), "not in between");

	/* What happens while locked is neither said nor counted in the numbers. */
	sent = test_server.short_count[KWL_SHORT_SEND];
	test_server.locked = 1U;
	kwl_memory_short_report(&test_server);
	test_server.short_count[KWL_SHORT_SEND] += 100U;
	kwl_memory_short_report(&test_server);
	check(!log_holds("step=send count=104\n"), "nothing said under a secret");

	/* What is counted between the last look under a secret and the first after it is left out too. */
	kwl_memory_short_report(&test_server);
	test_server.short_count[KWL_SHORT_SEND] += 50U;
	test_server.locked = 0U;
	kwl_memory_short_report(&test_server);
	check(!log_holds("step=send count=54\n"), "the secret's last part is left out");
	test_server.short_count[KWL_SHORT_SEND] += 4U;
	kwl_memory_short_report(&test_server);
	check(log_holds("KWL MEMORY short step=send count=8\n"), "the secret's part is left out");
	check(!log_holds("step=send count=104\n") && !log_holds("step=send count=108\n"), "the secret's part never shows");

	/* The total line. */
	kwl_memory_short_total(&test_server);
	check(log_holds("KWL MEMORY total reset=0 send=8 "), "the total leaves the secret out");
	check(log_holds(" input=0 session=2\n"), "the total holds the session's lines");
	check(sent + 154U == test_server.short_count[KWL_SHORT_SEND], "the counter itself counts everything");

	/* The same for what the total says. */
	test_server.locked = 1U;
	kwl_memory_short_report(&test_server);
	test_server.locked = 0U;
	test_server.short_count[KWL_SHORT_RESET] += 5U;
	kwl_memory_short_total(&test_server);
	check(!log_holds("total reset=5 "), "the total leaves out what follows a secret before the next look");
}

/* A failed run says its first failure again after its line. */
static void
case_first_failure(
	void)
{
	test_syslog[0] = '\0';
	kwl_fatal("KWL FAILED site=first errno=%d", 5);
	kwl_fatal("KWL FAILED site=second errno=%d", 6);
	exit_report(&test_server, EIO, 0);
	check(strstr(test_syslog, "KWL EXIT first=\"KWL FAILED site=first errno=5\"\n") != NULL, "the system log holds the first failure");
	check(strstr(test_syslog, "KWL EXIT frames=") < strstr(test_syslog, "KWL EXIT first="), "after the run's line");
}

int
main(void)
{
	int wakes[2];

	/* The log goes to a file the checks read. */
	test_log = tmpfile();
	check(test_log != NULL, "log file");
	(void)dup2(fileno(test_log), 1);
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* A server with no listener, no backend and the loop's timers. */
	test_server.listener = -1;
	test_server.timeout_ms = UINT64_MAX;
	test_server.rdp_fd = -1;
	check(pipe(wakes) == 0, "wake pipe");
	(void)fcntl(wakes[0], F_SETFL, O_NONBLOCK);
	test_server.wake[0] = wakes[0];
	test_server.wake[1] = wakes[1];
	check(kwl_timers_init(&test_server.timers) == 0, "timers");
	kwl_timer_init(&test_server.timeout_timer, "timeout", timeout_fired);

	case_send();
	case_receive();
	case_loop();
	case_stuck(ENOMEM);
	case_stuck(ENOBUFS);
	case_session();
	case_limit();
	case_lines();
	case_first_failure();

	fprintf(stderr, "memory loop host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
