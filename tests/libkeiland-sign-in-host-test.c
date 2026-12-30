/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libkeiland's sign-in calls (kl_system_account_pin_state
 * and kl_system_account_change): system.c over the host's libwayland-client,
 * against a fake compositor of the host's libwayland-server on a socket pair.
 * The fake compositor runs on a thread of its own under one lock, so that the
 * test posts the events it wants and reads what the library sent.
 */

#include <keiland/keiland.h>

#include "userland/desktop/libkeiland/process.h"
#include "userland/desktop/libkeiland/system/kl-system-protocol.h"
#include "userland/desktop/libkeiland/system/system-protocol.h"
#include "userland/desktop/libkeiland/ui/window.h"

#include <wayland-client.h>
#include <wayland-server.h>

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define UNUSED_PARAMETER(name) ((void)(name))

/* The values a place holds before a call that is to leave it as it was. */
#define UNTOUCHED_STATE	77U
#define UNTOUCHED_FLAG	78

/*
 * One fake compositor: its display and clients, the thread that serves them
 * under lock, what it offers, the account object the library made, and what
 * the last change request carried.
 */
struct fake_server {
	struct wl_display *display;
	struct wl_client *client;
	struct wl_client *other_client;
	pthread_t thread;
	pthread_mutex_t lock;
	int quit;
	uint32_t capabilities;
	struct wl_resource *account;
	unsigned changes;
	uint32_t change_request;
	uint32_t change_surface;
	uint32_t change_what;
};

/*
 * One application against the fake compositor: its two connections (the
 * second only for a window of another one), its surface and the window and
 * application the library looks at, and its system.
 */
struct fixture {
	struct fake_server server;
	struct wl_display *display;
	struct wl_display *other_display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_surface *surface;
	struct kl_app *app;
	struct kl_window *window;
	struct kl_system *system;
};

/* The manager's requests as far as get_account, the only one used besides destroy. */
struct fake_manager_interface {
	void (*destroy)(struct wl_client *client, struct wl_resource *resource);
	void (*before[6])(void);
	void (*get_account)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*after[10])(void);
};

/* The account's requests: destroy, the eleven that are not sent here, and change. */
struct fake_account_interface {
	void (*destroy)(struct wl_client *client, struct wl_resource *resource);
	void (*unused[11])(void);
	void (*change)(struct wl_client *client, struct wl_resource *resource, uint32_t request, struct wl_resource *surface, uint32_t what);
};

/* Counts of checks and failures. */
static int checks;
static int failures;

static void check(int condition, const char *format, ...);
static void fake_destroy(struct wl_client *client, struct wl_resource *resource);
static void fake_get_account(struct wl_client *client, struct wl_resource *resource, uint32_t id);
static void fake_account_gone(struct wl_resource *resource);
static void fake_change(struct wl_client *client, struct wl_resource *resource, uint32_t request, struct wl_resource *surface, uint32_t what);
static void fake_create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id);
static void fake_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id);
static void fake_manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
static void fake_compositor_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
static void *fake_thread(void *argument);
static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name);
static int fixture_open(struct fixture *fixture, uint32_t version, uint32_t capabilities);
static void fixture_close(struct fixture *fixture);
static unsigned fixture_dispatch(struct fixture *fixture);
static void post_sign_in(struct fixture *fixture, uint32_t pin, uint32_t secure, uint32_t password);
static void post_enrolled(struct fixture *fixture);
static void post_result(struct fixture *fixture, uint32_t request, uint32_t applied);
static void post_refused(struct fixture *fixture, uint32_t request, const char *reason);
static void check_pin_state(struct fixture *fixture, unsigned want_state, int want_secure, int want_password, const char *name);
static void check_pin_state_error(struct fixture *fixture, int want_error, const char *name);
static void check_change_sent(struct fixture *fixture, uint32_t what, uint32_t want_what, uint32_t *request);
static void test_not_offered(uint32_t version, uint32_t capabilities, const char *name);
static void test_pin_state(void);
static void test_change(void);

/* The manager's requests the fake answers. */
static const struct fake_manager_interface fake_manager = {
	fake_destroy,
	{ NULL },
	fake_get_account,
	{ NULL }
};

/* The account's requests the fake answers. */
static const struct fake_account_interface fake_account = {
	fake_destroy,
	{ NULL },
	fake_change
};

/* The compositor's requests, which make the surface the change names. */
static const struct wl_compositor_interface fake_compositor = {
	fake_create_surface,
	fake_create_region
};

/* The registry's callbacks while the compositor is bound. */
static const struct wl_registry_listener registry_listener = {
	registry_global,
	registry_global_remove
};

/* The reports of a system action's process, which system.c names; none is started here. */
void
keiui_descriptor_close(
	int descriptor)
{
	/* A descriptor that came is closed. */
	if (descriptor >= 0)
		(void)close(descriptor);
}

/* A stream of a system action, which no test starts. */
void
keiui_process_admin_stream(
	struct kl_process *process,
	unsigned which,
	int descriptor)
{
	UNUSED_PARAMETER(process);
	UNUSED_PARAMETER(which);

	/* Nothing takes it. */
	keiui_descriptor_close(descriptor);
}

/* The start of a system action, which no test starts. */
void
keiui_process_admin_started(
	struct kl_process *process)
{
	UNUSED_PARAMETER(process);
}

/* The refusal of a system action, which no test starts. */
void
keiui_process_admin_refused(
	struct kl_process *process,
	unsigned reason)
{
	UNUSED_PARAMETER(process);
	UNUSED_PARAMETER(reason);
}

/* The loss of a system action, which no test starts. */
void
keiui_process_admin_lost(
	struct kl_process *process)
{
	UNUSED_PARAMETER(process);
}

/* Runs the three parts. */
int
main(void)
{
	uint32_t without;

	/* The capabilities of a compositor that has the account and the PIN but no sign-in. */
	without = KL_SYSTEM_CAPABILITY_ACCOUNT | KL_SYSTEM_CAPABILITY_PIN;

	/* An older manager, and a compositor without the capability, offer nothing. */
	test_not_offered(41U, without | KL_SYSTEM_CAPABILITY_SIGN_IN, "version 41");
	test_not_offered(42U, without, "no capability");

	/* The state the compositor tells, and the changes asked of it. */
	test_pin_state();
	test_change();

	/* Reports the failures. */
	if (failures != 0) {
		fprintf(stderr, "libkeiland-sign-in-host-test: %d of %d checks failed\n", failures, checks);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("libkeiland-sign-in-host-test: %d checks passed\n", checks);
	return 0;
}

/* Records one check, printing what failed. */
static void
check(
	int condition,
	const char *format,
	...)
{
	va_list arguments;

	/* Counted, and nothing more when it holds. */
	checks++;
	if (condition)
		return;

	/* The failure's own words. */
	failures++;
	fprintf(stderr, "FAIL: ");
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fprintf(stderr, "\n");
}

/* Destroys the object the client destroys. */
static void
fake_destroy(
	struct wl_client *client,
	struct wl_resource *resource)
{
	UNUSED_PARAMETER(client);

	/* Gone. */
	wl_resource_destroy(resource);
}

/* Makes the account object, telling nothing: the test posts what it wants. */
static void
fake_get_account(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id)
{
	struct fake_server *server;
	int version;

	/* The object, at the manager's version. */
	server = wl_resource_get_user_data(resource);
	version = wl_resource_get_version(resource);
	server->account = wl_resource_create(client, &kl_system_account_v1_interface, version, id);
	if (server->account == NULL) {
		wl_client_post_no_memory(client);
		return;
	}

	/* Its requests, and the note that it went. */
	wl_resource_set_implementation(server->account, &fake_account, server, fake_account_gone);
}

/* Forgets the account object that went. */
static void
fake_account_gone(
	struct wl_resource *resource)
{
	struct fake_server *server;

	/* No event is posted to it any more. */
	server = wl_resource_get_user_data(resource);
	server->account = NULL;
}

/* Keeps what a change request carried. */
static void
fake_change(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t request,
	struct wl_resource *surface,
	uint32_t what)
{
	struct fake_server *server;

	UNUSED_PARAMETER(client);

	/* The number, the surface's object and what is changed. */
	server = wl_resource_get_user_data(resource);
	server->changes++;
	server->change_request = request;
	server->change_surface = wl_resource_get_id(surface);
	server->change_what = what;
}

/* Makes a surface, which is only named. */
static void
fake_create_surface(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id)
{
	struct wl_resource *surface;

	UNUSED_PARAMETER(resource);

	/* The object; no request is sent to it. */
	surface = wl_resource_create(client, &wl_surface_interface, 1, id);
	if (surface == NULL)
		wl_client_post_no_memory(client);
}

/* No region is made here. */
static void
fake_create_region(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id)
{
	UNUSED_PARAMETER(resource);
	UNUSED_PARAMETER(id);

	/* Refused. */
	wl_client_post_no_memory(client);
}

/* Binds the manager and tells what the compositor offers. */
static void
fake_manager_bind(
	struct wl_client *client,
	void *data,
	uint32_t version,
	uint32_t id)
{
	struct fake_server *server;
	struct wl_resource *resource;

	/* The manager's object at the version bound. */
	server = data;
	resource = wl_resource_create(client, &kl_system_manager_v1_interface, (int)version, id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}

	/* Its requests and its capabilities. */
	wl_resource_set_implementation(resource, &fake_manager, server, NULL);
	wl_resource_post_event(resource, KL_SYSTEM_MANAGER_EVENT_CAPABILITIES, server->capabilities);
}

/* Binds the compositor, for the surface. */
static void
fake_compositor_bind(
	struct wl_client *client,
	void *data,
	uint32_t version,
	uint32_t id)
{
	struct wl_resource *resource;

	/* The compositor's object. */
	resource = wl_resource_create(client, &wl_compositor_interface, (int)version, id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}

	/* Its requests. */
	wl_resource_set_implementation(resource, &fake_compositor, data, NULL);
}

/* Serves the clients, holding the lock while it does, until told to end. */
static void *
fake_thread(
	void *argument)
{
	struct fake_server *server;
	struct wl_event_loop *loop;

	/* One turn of the loop after another. */
	server = argument;
	loop = wl_display_get_event_loop(server->display);
	for (;;) {
		(void)pthread_mutex_lock(&server->lock);

		if (server->quit) {
			(void)pthread_mutex_unlock(&server->lock);
			break;
		}

		(void)wl_event_loop_dispatch(loop, 0);
		wl_display_flush_clients(server->display);

		(void)pthread_mutex_unlock(&server->lock);

		/* Lets the test take the lock. */
		(void)usleep(1000);
	}

	/* The thread ends. */
	return NULL;
}

/* Binds the compositor's global. */
static void
registry_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct fixture *fixture;
	int differs;

	UNUSED_PARAMETER(version);

	/* Only the compositor; the system binds the manager itself. */
	fixture = data;
	differs = strcmp(interface, "wl_compositor");
	if (differs == 0)
		fixture->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 1U);
}

/* No global goes here. */
static void
registry_global_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(registry);
	UNUSED_PARAMETER(name);
}

/*
 * Starts a compositor offering capabilities at a manager version, and an
 * application with a surface, a window and its system against it.
 */
static int
fixture_open(
	struct fixture *fixture,
	uint32_t version,
	uint32_t capabilities)
{
	int sockets[2];
	int other_sockets[2];
	int status;

	/* The two connections' sockets. */
	memset(fixture, 0, sizeof(*fixture));
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, sockets);
	check(status == 0, "fixture: socketpair");
	if (status != 0)
		return -1;
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, other_sockets);
	check(status == 0, "fixture: second socketpair");
	if (status != 0)
		return -1;

	/* The fake compositor, its globals and its two clients. */
	fixture->server.capabilities = capabilities;
	fixture->server.display = wl_display_create();
	check(fixture->server.display != NULL, "fixture: server display");
	if (fixture->server.display == NULL)
		return -1;
	(void)wl_global_create(fixture->server.display, &kl_system_manager_v1_interface, (int)version, &fixture->server, fake_manager_bind);
	(void)wl_global_create(fixture->server.display, &wl_compositor_interface, 1, &fixture->server, fake_compositor_bind);
	fixture->server.client = wl_client_create(fixture->server.display, sockets[0]);
	fixture->server.other_client = wl_client_create(fixture->server.display, other_sockets[0]);

	/* Its thread. */
	status = pthread_mutex_init(&fixture->server.lock, NULL);
	check(status == 0, "fixture: lock");
	status = pthread_create(&fixture->server.thread, NULL, fake_thread, &fixture->server);
	check(status == 0, "fixture: thread");
	if (status != 0)
		return -1;

	/* The application's connections, and its surface. */
	fixture->display = wl_display_connect_to_fd(sockets[1]);
	fixture->other_display = wl_display_connect_to_fd(other_sockets[1]);
	check(fixture->display != NULL && fixture->other_display != NULL, "fixture: client displays");
	if (fixture->display == NULL || fixture->other_display == NULL)
		return -1;
	fixture->registry = wl_display_get_registry(fixture->display);
	(void)wl_registry_add_listener(fixture->registry, &registry_listener, fixture);
	(void)wl_display_roundtrip(fixture->display);
	check(fixture->compositor != NULL, "fixture: compositor bound");
	if (fixture->compositor == NULL)
		return -1;
	fixture->surface = wl_compositor_create_surface(fixture->compositor);
	(void)wl_display_roundtrip(fixture->display);

	/* The window and its application, only with what the library reads of them. */
	fixture->app = calloc(1U, sizeof(*fixture->app));
	fixture->window = calloc(1U, sizeof(*fixture->window));
	check(fixture->app != NULL && fixture->window != NULL, "fixture: window");
	if (fixture->app == NULL || fixture->window == NULL)
		return -1;
	fixture->app->display = fixture->display;
	fixture->window->app = fixture->app;
	fixture->window->display = fixture->display;
	fixture->window->surface = fixture->surface;

	/* The system. */
	fixture->system = kl_system_open(fixture->display);
	check(fixture->system != NULL, "fixture: kl_system_open");
	if (fixture->system == NULL)
		return -1;

	/* Succeeded: ready. */
	return 0;
}

/* Ends the application and then the compositor. */
static void
fixture_close(
	struct fixture *fixture)
{
	/* The system and the application's objects. */
	if (fixture->system != NULL)
		kl_system_close(fixture->system);
	if (fixture->surface != NULL)
		wl_proxy_destroy((struct wl_proxy *)fixture->surface);
	if (fixture->compositor != NULL)
		wl_compositor_destroy(fixture->compositor);
	if (fixture->registry != NULL)
		wl_registry_destroy(fixture->registry);
	if (fixture->display != NULL)
		wl_display_disconnect(fixture->display);
	if (fixture->other_display != NULL)
		wl_display_disconnect(fixture->other_display);
	free(fixture->window);
	free(fixture->app);

	/* The compositor's thread, then its display. */
	(void)pthread_mutex_lock(&fixture->server.lock);

	fixture->server.quit = 1;

	(void)pthread_mutex_unlock(&fixture->server.lock);

	(void)pthread_join(fixture->server.thread, NULL);
	wl_display_destroy_clients(fixture->server.display);
	wl_display_destroy(fixture->server.display);
	(void)pthread_mutex_destroy(&fixture->server.lock);
}

/* Reads what the compositor sent and dispatches it, reporting what changed. */
static unsigned
fixture_dispatch(
	struct fixture *fixture)
{
	unsigned changed;

	/* The round trip reads the events into the library's queue. */
	(void)wl_display_roundtrip(fixture->display);

	/* The library takes them. */
	changed = 0U;
	(void)kl_system_dispatch(fixture->system, &changed);
	return changed;
}

/* Sends sign_in. */
static void
post_sign_in(
	struct fixture *fixture,
	uint32_t pin,
	uint32_t secure,
	uint32_t password)
{
	(void)pthread_mutex_lock(&fixture->server.lock);

	wl_resource_post_event(fixture->server.account, KL_SYSTEM_ACCOUNT_EVENT_SIGN_IN, pin, secure, password);
	wl_display_flush_clients(fixture->server.display);

	(void)pthread_mutex_unlock(&fixture->server.lock);
}

/* Sends enrolled: a PIN and no key. */
static void
post_enrolled(
	struct fixture *fixture)
{
	(void)pthread_mutex_lock(&fixture->server.lock);

	wl_resource_post_event(fixture->server.account, KL_SYSTEM_ACCOUNT_EVENT_ENROLLED, 1U, 0U);
	wl_display_flush_clients(fixture->server.display);

	(void)pthread_mutex_unlock(&fixture->server.lock);
}

/* Sends a result for a request. */
static void
post_result(
	struct fixture *fixture,
	uint32_t request,
	uint32_t applied)
{
	(void)pthread_mutex_lock(&fixture->server.lock);

	wl_resource_post_event(fixture->server.account, KL_SYSTEM_ACCOUNT_EVENT_RESULT, request, applied, 0U);
	wl_display_flush_clients(fixture->server.display);

	(void)pthread_mutex_unlock(&fixture->server.lock);
}

/* Sends the word of a refused request. */
static void
post_refused(
	struct fixture *fixture,
	uint32_t request,
	const char *reason)
{
	(void)pthread_mutex_lock(&fixture->server.lock);

	wl_resource_post_event(fixture->server.account, KL_SYSTEM_ACCOUNT_EVENT_REFUSED, request, reason);
	wl_display_flush_clients(fixture->server.display);

	(void)pthread_mutex_unlock(&fixture->server.lock);
}

/* Checks that pin_state answers these values. */
static void
check_pin_state(
	struct fixture *fixture,
	unsigned want_state,
	int want_secure,
	int want_password,
	const char *name)
{
	unsigned state;
	int secure;
	int password;
	int error;

	/* Asks, with every place filled with what the answer cannot be. */
	state = UNTOUCHED_STATE;
	secure = UNTOUCHED_FLAG;
	password = UNTOUCHED_FLAG;
	error = kl_system_account_pin_state(fixture->system, &state, &secure, &password);
	check(error == 0, "%s: error %d", name, error);
	check(state == want_state, "%s: state %u, want %u", name, state, want_state);
	check(secure == want_secure, "%s: secure %d, want %d", name, secure, want_secure);
	check(password == want_password, "%s: password %d, want %d", name, password, want_password);
}

/* Checks that pin_state fails so and leaves the three places as they were. */
static void
check_pin_state_error(
	struct fixture *fixture,
	int want_error,
	const char *name)
{
	unsigned state;
	int secure;
	int password;
	int error;

	/* Asks. */
	state = UNTOUCHED_STATE;
	secure = UNTOUCHED_FLAG;
	password = UNTOUCHED_FLAG;
	error = kl_system_account_pin_state(fixture->system, &state, &secure, &password);
	check(error == want_error, "%s: error %d, want %d", name, error, want_error);
	check(state == UNTOUCHED_STATE, "%s: state written", name);
	check(secure == UNTOUCHED_FLAG, "%s: secure written", name);
	check(password == UNTOUCHED_FLAG, "%s: password written", name);
}

/* Asks for a change and checks that the compositor got it: the number, the surface and what. */
static void
check_change_sent(
	struct fixture *fixture,
	uint32_t what,
	uint32_t want_what,
	uint32_t *request)
{
	unsigned before;
	uint32_t surface;
	int error;

	/* What the compositor had. */
	(void)pthread_mutex_lock(&fixture->server.lock);

	before = fixture->server.changes;

	(void)pthread_mutex_unlock(&fixture->server.lock);

	/* Asks, and lets the request arrive. */
	*request = 0U;
	error = kl_system_account_change(fixture->system, fixture->window, what, request);
	check(error == 0, "change %u: error %d", what, error);
	(void)wl_display_roundtrip(fixture->display);

	/* One request, carrying the number given back, the window's surface and the change. */
	surface = wl_proxy_get_id((struct wl_proxy *)fixture->surface);

	(void)pthread_mutex_lock(&fixture->server.lock);

	check(fixture->server.changes == before + 1U, "change %u: %u requests", what, fixture->server.changes - before);
	check(fixture->server.change_request == *request, "change %u: number %u, want %u", what, fixture->server.change_request, *request);
	check(fixture->server.change_surface == surface, "change %u: surface %u, want %u", what, fixture->server.change_surface, surface);
	check(fixture->server.change_what == want_what, "change %u: what %u, want %u", what, fixture->server.change_what, want_what);

	(void)pthread_mutex_unlock(&fixture->server.lock);
}

/* A compositor that does not offer the sign-in: neither call does anything. */
static void
test_not_offered(
	uint32_t version,
	uint32_t capabilities,
	const char *name)
{
	struct fixture fixture;
	unsigned offered;
	uint32_t request;
	int error;
	int status;

	/* The application. */
	status = fixture_open(&fixture, version, capabilities);
	if (status != 0)
		return;

	/* The account is there, the sign-in is not. */
	offered = kl_system_capabilities(fixture.system);
	check((offered & KL_SYSTEM_HAS_ACCOUNT) != 0U, "%s: account offered", name);
	check((offered & KL_SYSTEM_HAS_SIGN_IN) == 0U, "%s: sign-in offered", name);
	check_pin_state_error(&fixture, ENOTSUP, name);
	error = kl_system_account_change(fixture.system, fixture.window, KL_ACCOUNT_CHANGE_SET_PIN, &request);
	check(error == ENOTSUP, "%s: change %d", name, error);

	/* Done. */
	fixture_close(&fixture);
}

/* What the compositor tells of the PIN. */
static void
test_pin_state(void)
{
	struct fixture fixture;
	unsigned offered;
	unsigned changed;
	unsigned state;
	int secure;
	int password;
	int status;
	int error;

	/* The application, against a compositor with the sign-in. */
	status = fixture_open(&fixture, 42U, KL_SYSTEM_CAPABILITY_ACCOUNT | KL_SYSTEM_CAPABILITY_PIN | KL_SYSTEM_CAPABILITY_SIGN_IN);
	if (status != 0)
		return;
	offered = kl_system_capabilities(fixture.system);
	check((offered & KL_SYSTEM_HAS_SIGN_IN) != 0U, "sign-in offered");

	/* A place for each answer is needed. */
	error = kl_system_account_pin_state(NULL, &state, &secure, &password);
	check(error == EINVAL, "pin_state: no system %d", error);
	error = kl_system_account_pin_state(fixture.system, NULL, &secure, &password);
	check(error == EINVAL, "pin_state: no state %d", error);
	error = kl_system_account_pin_state(fixture.system, &state, NULL, &password);
	check(error == EINVAL, "pin_state: no secure %d", error);
	error = kl_system_account_pin_state(fixture.system, &state, &secure, NULL);
	check(error == EINVAL, "pin_state: no password %d", error);

	/* Nothing was told yet. */
	check_pin_state_error(&fixture, EAGAIN, "before sign_in");

	/* sign_in keeps the state; the enrolled that follows says it changed. */
	post_sign_in(&fixture, 1U, 1U, 1U);
	changed = fixture_dispatch(&fixture);
	check((changed & KL_SYSTEM_CHANGED_ENROLLED) == 0U, "sign_in alone: changed %x", changed);
	check_pin_state(&fixture, KL_ACCOUNT_PIN_SET, 1, 1, "sign_in(1,1,1)");
	post_enrolled(&fixture);
	changed = fixture_dispatch(&fixture);
	check((changed & KL_SYSTEM_CHANGED_ENROLLED) != 0U, "after enrolled: changed %x", changed);

	/* A Secure PIN; a flag that is not 0 is 1. */
	post_sign_in(&fixture, 2U, 5U, 0U);
	(void)fixture_dispatch(&fixture);
	check_pin_state(&fixture, KL_ACCOUNT_PIN_SECURE, 1, 0, "sign_in(2,5,0)");

	/* A Secure PIN whose chip was replaced. */
	post_sign_in(&fixture, 3U, 1U, 1U);
	(void)fixture_dispatch(&fixture);
	check_pin_state(&fixture, KL_ACCOUNT_PIN_AGAIN, 1, 1, "sign_in(3,1,1)");

	/* A state the library does not know is none. */
	post_sign_in(&fixture, 9U, 0U, 1U);
	(void)fixture_dispatch(&fixture);
	check_pin_state(&fixture, KL_ACCOUNT_PIN_NONE, 0, 1, "sign_in(9,0,1)");

	/* Done. */
	fixture_close(&fixture);
}

/* The changes asked, their refusals and their results. */
static void
test_change(void)
{
	struct fixture fixture;
	struct kl_window *other;
	char reason[64];
	uint32_t first;
	uint32_t second;
	uint32_t done;
	uint32_t request;
	int result;
	int status;
	int taken;
	int error;

	/* The application, against a compositor with the sign-in. */
	status = fixture_open(&fixture, 42U, KL_SYSTEM_CAPABILITY_ACCOUNT | KL_SYSTEM_CAPABILITY_PIN | KL_SYSTEM_CAPABILITY_SIGN_IN);
	if (status != 0)
		return;

	/* Arguments that are wrong. */
	error = kl_system_account_change(NULL, fixture.window, KL_ACCOUNT_CHANGE_SET_PIN, &request);
	check(error == EINVAL, "change: no system %d", error);
	error = kl_system_account_change(fixture.system, NULL, KL_ACCOUNT_CHANGE_SET_PIN, &request);
	check(error == EINVAL, "change: no window %d", error);
	error = kl_system_account_change(fixture.system, fixture.window, 0U, &request);
	check(error == EINVAL, "change: what 0 %d", error);
	error = kl_system_account_change(fixture.system, fixture.window, 4U, &request);
	check(error == EINVAL, "change: what 4 %d", error);

	/* A window of another connection, and one without a surface. */
	other = calloc(1U, sizeof(*other));
	check(other != NULL, "change: other window");
	if (other != NULL) {
		*other = *fixture.window;
		other->display = fixture.other_display;
		other->app = NULL;
		error = kl_system_account_change(fixture.system, other, KL_ACCOUNT_CHANGE_SET_PIN, &request);
		check(error == EINVAL, "change: other display %d", error);
		*other = *fixture.window;
		other->surface = NULL;
		error = kl_system_account_change(fixture.system, other, KL_ACCOUNT_CHANGE_SET_PIN, &request);
		check(error == EINVAL, "change: no surface %d", error);
		free(other);
	}

	/* Each change is sent once; the person did not go on. */
	check_change_sent(&fixture, KL_ACCOUNT_CHANGE_SET_PIN, KL_SYSTEM_CHANGE_SET_PIN, &first);
	post_result(&fixture, first, KL_SYSTEM_RESULT_CANCELED);
	(void)fixture_dispatch(&fixture);
	done = 0U;
	result = -1;
	taken = kl_system_take_result(fixture.system, &done, &result);
	check(taken == 1 && done == first && result == ECANCELED, "canceled: taken %d request %u result %d", taken, done, result);

	/* A refusal: the word, then denied. */
	check_change_sent(&fixture, KL_ACCOUNT_CHANGE_SET_SECURE_PIN, KL_SYSTEM_CHANGE_SET_SECURE_PIN, &second);
	post_refused(&fixture, second, "locked");
	post_result(&fixture, second, KL_SYSTEM_RESULT_DENIED);
	(void)fixture_dispatch(&fixture);
	done = 0U;
	result = -1;
	taken = kl_system_take_result(fixture.system, &done, &result);
	check(taken == 1 && done == second && result == EPERM, "refused: taken %d request %u result %d", taken, done, result);
	reason[0] = '\0';
	taken = kl_system_account_refusal(fixture.system, second, reason, sizeof(reason));
	check(taken == 1 && strcmp(reason, "locked") == 0, "refused: word '%s'", reason);

	/* The next request drops the refusal of the one before. */
	check_change_sent(&fixture, KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, KL_SYSTEM_CHANGE_RENEW_SECURE_PIN, &request);
	taken = kl_system_account_refusal(fixture.system, second, reason, sizeof(reason));
	check(taken == 0, "next request: the old word stays");

	/* The compositor went: nothing can be asked of it. */
	(void)pthread_mutex_lock(&fixture.server.lock);

	wl_client_destroy(fixture.server.client);

	(void)pthread_mutex_unlock(&fixture.server.lock);

	(void)fixture_dispatch(&fixture);
	error = kl_system_account_change(fixture.system, fixture.window, KL_ACCOUNT_CHANGE_SET_PIN, &request);
	check(error == ENOTSUP, "compositor gone: change %d", error);

	/* Done. */
	fixture_close(&fixture);
}
