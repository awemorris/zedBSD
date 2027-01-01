/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the libwayland client's xdg_toplevel events up to version 6 of
 * xdg-shell: wm_capabilities (version 5) and the suspended state (version 6).
 *
 * A fake compositor on the other end of a Unix socket pair reads the client's
 * requests far enough to learn the object IDs, and the test itself writes the
 * raw toplevel events.  The expected values come from the xdg-shell protocol
 * description: wm_capabilities is opcode 3 with one array of uint32 values,
 * and suspended is state 9.
 */

#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The largest number of object IDs tracked and the largest wire message. */
#define FAKE_IDS_MAX		64U
#define FAKE_MESSAGE_MAX	512U

/* The largest number of array values one callback keeps. */
#define SEEN_VALUES_MAX		8U

/* Global numeric names announced by the fake compositor. */
#define GLOBAL_COMPOSITOR	1U
#define GLOBAL_XDG_WM_BASE	2U

/* Wire opcodes of the core and xdg-shell requests and events used here. */
#define DISPLAY_SYNC		0U
#define DISPLAY_GET_REGISTRY	1U
#define DISPLAY_DELETE_ID	1U
#define CALLBACK_DONE		0U
#define REGISTRY_BIND		0U
#define REGISTRY_GLOBAL		0U
#define COMPOSITOR_CREATE_SURF	0U
#define WM_BASE_GET_XDG_SURF	2U
#define XDG_SURF_GET_TOPLEVEL	1U
#define TOPLEVEL_CONFIGURE	0U
#define TOPLEVEL_WM_CAPABILITIES 3U
#define TOPLEVEL_UNKNOWN	4U

/* What kind of Wayland object each client-allocated ID represents. */
enum fake_object_kind {
	OBJ_NONE = 0,
	OBJ_DISPLAY,
	OBJ_REGISTRY,
	OBJ_COMPOSITOR,
	OBJ_SURFACE,
	OBJ_WM_BASE,
	OBJ_XDG_SURFACE,
	OBJ_XDG_TOPLEVEL
};

/*
 * The fake compositor serving one test connection on a background thread.
 *
 * lock serializes writes to the socket and the object table between the
 * server thread and the test thread.
 */
struct fake_compositor {
	int fd;
	enum fake_object_kind objects[FAKE_IDS_MAX];
	uint32_t toplevel_id;
	unsigned wire_errors;
	pthread_t thread;
	pthread_mutex_t lock;
};

/* What the toplevel listener of one connection has received. */
struct seen_events {
	unsigned capabilities_count;
	size_t capabilities_size;
	uint32_t capabilities[SEEN_VALUES_MAX];
	unsigned configure_count;
	size_t states_size;
	uint32_t states[SEEN_VALUES_MAX];
};

/*
 * One client connection with a toplevel, alive for one test case; the proxies
 * are destroyed by session_close.
 */
struct session {
	struct fake_compositor comp;
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct xdg_wm_base *wm_base;
	struct wl_surface *surface;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *toplevel;
	struct seen_events seen;
};

/* Counts of executed checks and failed checks across all test cases. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *what);
static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name);
static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height, struct wl_array *states);
static void toplevel_wm_capabilities(void *data, struct xdg_toplevel *toplevel, struct wl_array *capabilities);
static void fake_send_bytes(struct fake_compositor *comp, const void *bytes, size_t size);
static void fake_write(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const void *payload, size_t size);
static void fake_answer_sync(struct fake_compositor *comp, uint32_t callback);
static void fake_announce(struct fake_compositor *comp, uint32_t registry, uint32_t name, const char *interface, uint32_t version);
static void fake_handle_request(struct fake_compositor *comp, uint32_t object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int fake_read_exact(int fd, void *buffer, size_t size);
static void *fake_thread_main(void *data);
static void fake_send_toplevel(struct fake_compositor *comp, uint32_t opcode, const void *payload, size_t size);
static void fake_send_array(struct fake_compositor *comp, const uint32_t *values, unsigned count);
static void fake_send_configure(struct fake_compositor *comp, const uint32_t *states, unsigned count);
static int session_open(struct session *session, const struct xdg_toplevel_listener *listener);
static void session_close(struct session *session);
static void case_capabilities_delivered(void);
static void case_capabilities_without_listener(void);
static void case_suspended_state(void);
static void case_unknown_opcode(void);

/* The registry listener that binds the two globals of the session. */
static const struct wl_registry_listener registry_listener = {
	registry_global,
	registry_global_remove
};

/* A toplevel listener that takes wm_capabilities. */
static const struct xdg_toplevel_listener full_listener = {
	toplevel_configure,
	NULL,
	NULL,
	toplevel_wm_capabilities
};

/* A toplevel listener that leaves the wm_capabilities slot empty. */
static const struct xdg_toplevel_listener partial_listener = {
	toplevel_configure,
	NULL,
	NULL,
	NULL
};

/*
 * Runs every toplevel event test case and reports the verdict.
 */
int
main(void)
{
	/* Checks the numbers the protocol description fixes. */
	check(XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION == 5U, "wm_capabilities arrived in version 5");
	check(XDG_TOPLEVEL_STATE_SUSPENDED == 9U, "suspended is state 9");
	check(XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION == 6U, "suspended arrived in version 6");
	check(XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU == 1U, "window_menu is capability 1");
	check(XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE == 2U, "maximize is capability 2");
	check(XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN == 3U, "fullscreen is capability 3");
	check(XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE == 4U, "minimize is capability 4");

	/* Runs the four event scenarios, each on its own connection. */
	case_capabilities_delivered();
	case_capabilities_without_listener();
	case_suspended_state();
	case_unknown_opcode();

	/* Reports any failures and exits non-zero if any check failed. */
	if (failures != 0U) {
		printf("libwayland-toplevel-events-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every event reached the listener as described. */
	printf("libwayland-toplevel-events-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Counts one check and prints its label when it fails. */
static void
check(
	int condition,
	const char *what)
{
	/* Counts every check evaluated. */
	checks++;
	if (condition != 0)
		return;

	/* Records and reports the failing assertion. */
	failures++;
	printf("FAIL: %s\n", what);
}

/* Binds the compositor and xdg_wm_base version 6 as the registry names them. */
static void
registry_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct session *session;
	int differs;

	(void)version;

	/* Binds the compositor at the version the surface needs. */
	session = data;
	differs = strcmp(interface, "wl_compositor");
	if (differs == 0)
		session->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4U);

	/* Binds the shell at version 6, which has both new features. */
	differs = strcmp(interface, "xdg_wm_base");
	if (differs == 0)
		session->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 6U);
}

/* Ignores a removed global; the fake compositor removes none. */
static void
registry_global_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	(void)data;
	(void)registry;
	(void)name;
}

/* Keeps the states of one configure. */
static void
toplevel_configure(
	void *data,
	struct xdg_toplevel *toplevel,
	int32_t width,
	int32_t height,
	struct wl_array *states)
{
	struct seen_events *seen;
	size_t size;

	(void)toplevel;
	(void)width;
	(void)height;

	/* Counts the delivery and keeps as many states as there is room for. */
	seen = data;
	seen->configure_count++;
	seen->states_size = states->size;
	size = states->size;
	if (size > sizeof(seen->states))
		size = sizeof(seen->states);
	if (size != 0U)
		memcpy(seen->states, states->data, size);
}

/* Keeps the values of one wm_capabilities while the array is still valid. */
static void
toplevel_wm_capabilities(
	void *data,
	struct xdg_toplevel *toplevel,
	struct wl_array *capabilities)
{
	struct seen_events *seen;
	size_t size;

	(void)toplevel;

	/* Counts the delivery and keeps as many values as there is room for. */
	seen = data;
	seen->capabilities_count++;
	seen->capabilities_size = capabilities->size;
	size = capabilities->size;
	if (size > sizeof(seen->capabilities))
		size = sizeof(seen->capabilities);
	if (size != 0U)
		memcpy(seen->capabilities, capabilities->data, size);
}

/*
 * Writes complete messages to the client socket in one call.  A client that
 * has already closed its end (after a protocol error) is not a wire error.
 */
static void
fake_send_bytes(
	struct fake_compositor *comp,
	const void *bytes,
	size_t size)
{
	ssize_t written;

	/* Sends without raising SIGPIPE when the client has gone. */
	written = send(comp->fd, bytes, size, MSG_NOSIGNAL);
	if (written == (ssize_t)size)
		return;
	if (written < 0 && errno == EPIPE)
		return;

	comp->wire_errors++;
}

/* Writes one complete Wayland event packet to the client socket. */
static void
fake_write(
	struct fake_compositor *comp,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	unsigned char packet[FAKE_MESSAGE_MAX];
	uint32_t header[2];

	/* Packs the standard 8-byte header followed by the payload. */
	header[0] = object;
	header[1] = (uint32_t)((size + 8U) << 16) | opcode;
	memcpy(packet, header, sizeof(header));
	if (size != 0U)
		memcpy(packet + 8, payload, size);

	/* Writes the complete message. */
	fake_send_bytes(comp, packet, size + 8U);
}

/* Answers wl_display.sync with the callback's done and the deletion of its ID. */
static void
fake_answer_sync(
	struct fake_compositor *comp,
	uint32_t callback)
{
	uint32_t words[6];

	/* Packs both events together, so the client cannot close between them. */
	words[0] = callback;
	words[1] = (12U << 16) | CALLBACK_DONE;
	words[2] = 1U;
	words[3] = 1U;
	words[4] = (12U << 16) | DISPLAY_DELETE_ID;
	words[5] = callback;
	fake_send_bytes(comp, words, sizeof(words));
}

/* Announces one wl_registry.global event with its padded interface string. */
static void
fake_announce(
	struct fake_compositor *comp,
	uint32_t registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	unsigned char payload[128];
	uint32_t length;
	size_t aligned;

	/* Encodes name, string length, NUL-terminated string, padding, and version. */
	memset(payload, 0, sizeof(payload));
	length = (uint32_t)strlen(interface) + 1U;
	aligned = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(payload, &name, 4U);
	memcpy(payload + 4U, &length, 4U);
	memcpy(payload + 8U, interface, length);
	memcpy(payload + 8U + aligned, &version, 4U);
	fake_write(comp, registry, REGISTRY_GLOBAL, payload, 12U + aligned);
}

/* Handles one client request, far enough to answer syncs and learn object IDs. */
static void
fake_handle_request(
	struct fake_compositor *comp,
	uint32_t object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t words[FAKE_MESSAGE_MAX / 4U];
	uint32_t word_count;
	uint32_t name;
	uint32_t name_words;
	uint32_t new_id;
	enum fake_object_kind kind;

	/* Copies the payload into aligned 32-bit words. */
	memset(words, 0, sizeof(words));
	if (size != 0U && size <= sizeof(words))
		memcpy(words, bytes, size);
	word_count = (uint32_t)(size / 4U);

	/* Rejects out-of-range object IDs. */
	if (object >= FAKE_IDS_MAX) {
		comp->wire_errors++;
		return;
	}

	/* Dispatches according to the object's protocol interface. */
	pthread_mutex_lock(&comp->lock);

	kind = comp->objects[object];
	if (kind == OBJ_DISPLAY) {
		/* Answers wl_display.sync and wl_display.get_registry. */
		if (opcode == DISPLAY_SYNC && size == 4U) {
			fake_answer_sync(comp, words[0]);
		} else if (opcode == DISPLAY_GET_REGISTRY && size == 4U && words[0] < FAKE_IDS_MAX) {
			comp->objects[words[0]] = OBJ_REGISTRY;
			fake_announce(comp, words[0], GLOBAL_COMPOSITOR, "wl_compositor", 4U);
			fake_announce(comp, words[0], GLOBAL_XDG_WM_BASE, "xdg_wm_base", 6U);
		}
	} else if (kind == OBJ_REGISTRY && opcode == REGISTRY_BIND && word_count >= 4U) {
		/* Records the kind of the object a bind creates. */
		name = words[0];
		name_words = (words[1] + 3U) / 4U;
		if (3U + name_words < word_count) {
			new_id = words[3U + name_words];
			if (new_id < FAKE_IDS_MAX) {
				if (name == GLOBAL_COMPOSITOR)
					comp->objects[new_id] = OBJ_COMPOSITOR;
				else if (name == GLOBAL_XDG_WM_BASE)
					comp->objects[new_id] = OBJ_WM_BASE;
			}
		}
	} else if (kind == OBJ_COMPOSITOR && opcode == COMPOSITOR_CREATE_SURF && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* Records the surface. */
		comp->objects[words[0]] = OBJ_SURFACE;
	} else if (kind == OBJ_WM_BASE && opcode == WM_BASE_GET_XDG_SURF && size == 8U && words[0] < FAKE_IDS_MAX) {
		/* Records the xdg_surface. */
		comp->objects[words[0]] = OBJ_XDG_SURFACE;
	} else if (kind == OBJ_XDG_SURFACE && opcode == XDG_SURF_GET_TOPLEVEL && size == 4U && words[0] < FAKE_IDS_MAX) {
		/* Records the toplevel the test sends its events to. */
		comp->objects[words[0]] = OBJ_XDG_TOPLEVEL;
		comp->toplevel_id = words[0];
	}

	pthread_mutex_unlock(&comp->lock);
}

/* Reads exactly size bytes from fd; returns 1 on success or 0 on EOF or error. */
static int
fake_read_exact(
	int fd,
	void *buffer,
	size_t size)
{
	unsigned char *cursor;
	ssize_t count;

	/* Loops until the entire block arrives or the peer closes. */
	cursor = buffer;
	while (size != 0U) {
		count = read(fd, cursor, size);
		if (count <= 0)
			return 0;
		cursor += count;
		size -= (size_t)count;
	}

	/* Succeeded: all requested bytes were read. */
	return 1;
}

/* Reads and handles raw Wayland requests until the client disconnects. */
static void *
fake_thread_main(
	void *data)
{
	struct fake_compositor *comp;
	unsigned char payload[FAKE_MESSAGE_MAX];
	uint32_t header[2];
	uint32_t total;
	size_t size;
	int ok;

	/* Processes every client message in wire order until EOF. */
	comp = data;
	for (;;) {
		ok = fake_read_exact(comp->fd, header, sizeof(header));
		if (!ok)
			break;

		/* Extracts the message length from the upper 16 bits of word 1. */
		total = header[1] >> 16;
		if (total < 8U || (size_t)(total - 8U) > sizeof(payload)) {
			pthread_mutex_lock(&comp->lock);
			comp->wire_errors++;
			pthread_mutex_unlock(&comp->lock);
			break;
		}

		/* Reads the payload, when present, and handles the request. */
		size = (size_t)(total - 8U);
		if (size != 0U) {
			ok = fake_read_exact(comp->fd, payload, size);
			if (!ok)
				break;
		}
		fake_handle_request(comp, header[0], header[1] & 0xffffU, payload, size);
	}

	/* Succeeded: the client closed the connection. */
	return NULL;
}

/* Writes one event on the toplevel of the connection. */
static void
fake_send_toplevel(
	struct fake_compositor *comp,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	/* Shares the socket with the server thread's sync answers. */
	pthread_mutex_lock(&comp->lock);

	fake_write(comp, comp->toplevel_id, opcode, payload, size);

	pthread_mutex_unlock(&comp->lock);
}

/* Sends wm_capabilities with the given values. */
static void
fake_send_array(
	struct fake_compositor *comp,
	const uint32_t *values,
	unsigned count)
{
	uint32_t words[1U + SEEN_VALUES_MAX];

	/* Encodes the array as its byte length followed by its values. */
	words[0] = (uint32_t)(count * sizeof(uint32_t));
	if (count != 0U)
		memcpy(&words[1], values, count * sizeof(uint32_t));
	fake_send_toplevel(comp, TOPLEVEL_WM_CAPABILITIES, words, (1U + count) * sizeof(uint32_t));
}

/* Sends a configure of size 0x0 with the given states. */
static void
fake_send_configure(
	struct fake_compositor *comp,
	const uint32_t *states,
	unsigned count)
{
	uint32_t words[3U + SEEN_VALUES_MAX];

	/* Encodes width, height, the array's byte length and the states. */
	words[0] = 0U;
	words[1] = 0U;
	words[2] = (uint32_t)(count * sizeof(uint32_t));
	if (count != 0U)
		memcpy(&words[3], states, count * sizeof(uint32_t));
	fake_send_toplevel(comp, TOPLEVEL_CONFIGURE, words, (3U + count) * sizeof(uint32_t));
}

/* Connects a client to a fake compositor and creates its toplevel; returns 1 on success. */
static int
session_open(
	struct session *session,
	const struct xdg_toplevel_listener *listener)
{
	int pair[2];
	int status;
	uint32_t version;

	/* Initializes the compositor state before its thread starts. */
	memset(session, 0, sizeof(*session));
	pthread_mutex_init(&session->comp.lock, NULL);
	session->comp.objects[1] = OBJ_DISPLAY;

	/* Joins the client and the fake compositor with a socket pair. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	check(status == 0, "socketpair opens");
	if (status != 0)
		return 0;

	/* Starts the compositor thread on the first end. */
	session->comp.fd = pair[0];
	status = pthread_create(&session->comp.thread, NULL, fake_thread_main, &session->comp);
	check(status == 0, "compositor thread starts");
	if (status != 0) {
		close(pair[0]);
		close(pair[1]);
		return 0;
	}

	/* Connects the client to the second end. */
	session->display = wl_display_connect_to_fd(pair[1]);
	check(session->display != NULL, "client connects");
	if (session->display == NULL)
		return 0;

	/* Binds the globals. */
	session->registry = wl_display_get_registry(session->display);
	wl_registry_add_listener(session->registry, &registry_listener, session);
	status = wl_display_roundtrip(session->display);
	check(status >= 0, "registry roundtrip");
	check(session->compositor != NULL, "compositor bound");
	check(session->wm_base != NULL, "xdg_wm_base bound at version 6");
	if (session->compositor == NULL || session->wm_base == NULL)
		return 0;

	/* Creates the toplevel and lets the compositor learn its ID. */
	session->surface = wl_compositor_create_surface(session->compositor);
	session->xdg_surface = xdg_wm_base_get_xdg_surface(session->wm_base, session->surface);
	session->toplevel = xdg_surface_get_toplevel(session->xdg_surface);
	check(session->toplevel != NULL, "toplevel created");
	if (session->toplevel == NULL)
		return 0;

	/* Installs the listener under test and flushes the creation requests. */
	status = xdg_toplevel_add_listener(session->toplevel, listener, &session->seen);
	check(status == 0, "toplevel listener installs");
	status = wl_display_roundtrip(session->display);
	check(status >= 0, "toplevel roundtrip");
	version = xdg_toplevel_get_version(session->toplevel);
	check(version == 6U, "toplevel has version 6");

	/* Succeeded: the compositor may now send toplevel events. */
	return 1;
}

/* Destroys the proxies, disconnects and joins the compositor thread. */
static void
session_close(
	struct session *session)
{
	/* Releases the client objects in the reverse order of their creation. */
	xdg_toplevel_destroy(session->toplevel);
	xdg_surface_destroy(session->xdg_surface);
	wl_surface_destroy(session->surface);
	xdg_wm_base_destroy(session->wm_base);
	wl_compositor_destroy(session->compositor);
	wl_registry_destroy(session->registry);
	wl_display_disconnect(session->display);

	/* Joins the server thread and verifies it saw no malformed message. */
	pthread_join(session->comp.thread, NULL);
	check(session->comp.wire_errors == 0U, "no wire errors on the fake compositor");
	close(session->comp.fd);
	pthread_mutex_destroy(&session->comp.lock);
}

/* wm_capabilities reaches a listener that takes it, full and empty. */
static void
case_capabilities_delivered(void)
{
	static const uint32_t capabilities[3] = { 2U, 3U, 4U };
	struct session session;
	int opened;
	int status;

	/* Opens a connection whose listener takes wm_capabilities. */
	opened = session_open(&session, &full_listener);
	if (!opened)
		return;

	/* Delivers an array of three capabilities. */
	fake_send_array(&session.comp, capabilities, 3U);
	status = wl_display_roundtrip(session.display);
	check(status >= 0, "three capabilities: connection stays up");
	check(session.seen.capabilities_count == 1U, "three capabilities: one callback");
	check(session.seen.capabilities_size == 12U, "three capabilities: 12 bytes");
	check(session.seen.capabilities[0] == 2U, "three capabilities: first is 2");
	check(session.seen.capabilities[1] == 3U, "three capabilities: second is 3");
	check(session.seen.capabilities[2] == 4U, "three capabilities: third is 4");

	/* Delivers an empty array. */
	session.seen.capabilities_count = 0U;
	fake_send_array(&session.comp, NULL, 0U);
	status = wl_display_roundtrip(session.display);
	check(status >= 0, "empty capabilities: connection stays up");
	check(session.seen.capabilities_count == 1U, "empty capabilities: one callback");
	check(session.seen.capabilities_size == 0U, "empty capabilities: 0 bytes");

	session_close(&session);
}

/* An empty wm_capabilities slot drops the event and the next one still arrives. */
static void
case_capabilities_without_listener(void)
{
	static const uint32_t capabilities[3] = { 2U, 3U, 4U };
	struct session session;
	int opened;
	int status;
	int error;

	/* Opens a connection whose listener leaves the slot empty. */
	opened = session_open(&session, &partial_listener);
	if (!opened)
		return;

	/* Sends the ignored event followed by a configure. */
	fake_send_array(&session.comp, capabilities, 3U);
	fake_send_configure(&session.comp, NULL, 0U);
	status = wl_display_roundtrip(session.display);
	check(status >= 0, "no listener: connection stays up");
	check(session.seen.capabilities_count == 0U, "no listener: no capabilities callback");
	check(session.seen.configure_count == 1U, "no listener: the next configure arrives");
	error = wl_display_get_error(session.display);
	check(error == 0, "no listener: no display error");

	session_close(&session);
}

/* The suspended state arrives in the configure's states. */
static void
case_suspended_state(void)
{
	static const uint32_t states[2] = { 4U, 9U };
	struct session session;
	int opened;
	int status;

	/* Opens a version 6 connection. */
	opened = session_open(&session, &full_listener);
	if (!opened)
		return;

	/* Sends activated and suspended together. */
	fake_send_configure(&session.comp, states, 2U);
	status = wl_display_roundtrip(session.display);
	check(status >= 0, "suspended: connection stays up");
	check(session.seen.configure_count == 1U, "suspended: one configure");
	check(session.seen.states_size == 8U, "suspended: 8 bytes of states");
	check(session.seen.states[0] == 4U, "suspended: activated first");
	check(session.seen.states[1] == 9U, "suspended: suspended second");

	session_close(&session);
}

/* An opcode beyond the version 6 events is still a protocol error. */
static void
case_unknown_opcode(void)
{
	struct session session;
	int opened;
	int status;
	int error;

	/* Opens a version 6 connection. */
	opened = session_open(&session, &full_listener);
	if (!opened)
		return;

	/* Sends an event the interface does not have. */
	fake_send_toplevel(&session.comp, TOPLEVEL_UNKNOWN, NULL, 0U);
	status = wl_display_roundtrip(session.display);
	error = wl_display_get_error(session.display);
	check(status < 0, "opcode 4: roundtrip fails");
	check(error == EPROTO, "opcode 4: the display error is EPROTO");

	session_close(&session);
}
