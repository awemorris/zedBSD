/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for machine time zone reading (time-zone.c), install stub
 * (install-unsupported.c), system view state machine (system-view.c), and
 * wire version gating / string validation (system.c + system-protocol.c).
 */

#include <keiland/keiland.h>

#include "userland/desktop/libkeiland/process.h"
#include "userland/desktop/libkeiland/system/kl-system-protocol.h"
#include "userland/desktop/libkeiland/system/system-private.h"
#include "userland/desktop/libkeiland/system/system-protocol.h"
#include "userland/desktop/wayland/backend/backend-private.h"

#include <wayland-client.h>
#include <wayland-server.h>

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* Counts of checks and failures. */
static int checks;
static int failures;

/* Server fixture state for the wire test. */
struct wire_server {
	struct wl_display *display;
	struct wl_global *global;
	struct wl_client *client;
	uint32_t advertised_version;
	int inject_bad_strings;
	pthread_t thread;
	int started;
};

static void check(int condition, const char *format, ...);
static void write_file_bytes(const char *path, const void *bytes, size_t size);
static void write_file_text(const char *path, const char *text);
static void test_time_zone_from(const char *root);
static void test_install_unsupported(void);
static void test_system_view(void);
static void test_wire_case(uint32_t version, int inject_bad);
static void *wire_server_thread(void *argument);
static void wire_manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
static void wire_manager_destroy(struct wl_client *client, struct wl_resource *resource);
static void wire_manager_get_machine(struct wl_client *client, struct wl_resource *resource, uint32_t id);
static void wire_manager_noop(struct wl_client *client, struct wl_resource *resource, uint32_t id);
static void wire_manager_get_monitor(struct wl_client *client, struct wl_resource *resource, uint32_t id, uint32_t period_ms);
static void wire_machine_destroy(struct wl_client *client, struct wl_resource *resource);
static void wire_machine_query(struct wl_client *client, struct wl_resource *resource, uint32_t request, uint32_t what);

/* Stubs for process admin callbacks referenced by system.c. */
void keiui_descriptor_close(int descriptor) { if (descriptor >= 0) (void)close(descriptor); }
void keiui_process_admin_stream(struct kl_process *process, unsigned which, int descriptor) { (void)process; (void)which; if (descriptor >= 0) (void)close(descriptor); }
void keiui_process_admin_started(struct kl_process *process) { (void)process; }
void keiui_process_admin_refused(struct kl_process *process, unsigned reason) { (void)process; (void)reason; }
void keiui_process_admin_lost(struct kl_process *process) { (void)process; }

/* Server manager request dispatch table (only get_machine and destroy are exercised). */
static const struct {
	void (*destroy)(struct wl_client *client, struct wl_resource *resource);
	void (*get_settings)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_network)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_audio)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_power)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_devices)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_monitor)(struct wl_client *client, struct wl_resource *resource, uint32_t id, uint32_t period_ms);
	void (*get_account)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_sharing)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_notify)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_mail)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_phone)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_printers)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_displays)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_machine)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_bluetooth)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_media)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
	void (*get_admin)(struct wl_client *client, struct wl_resource *resource, uint32_t id);
} wire_manager_impl = {
	wire_manager_destroy,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_get_monitor,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_get_machine,
	wire_manager_noop,
	wire_manager_noop,
	wire_manager_noop
};

/* Server machine request dispatch table. */
static const struct {
	void (*destroy)(struct wl_client *client, struct wl_resource *resource);
	void (*query)(struct wl_client *client, struct wl_resource *resource, uint32_t request, uint32_t what);
} wire_machine_impl = {
	wire_machine_destroy,
	wire_machine_query
};

/* Records one assertion check. */
static void
check(
	int condition,
	const char *format,
	...)
{
	va_list args;

	checks++;
	if (condition)
		return;
	failures++;
	fprintf(stderr, "FAIL: ");
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fprintf(stderr, "\n");
}

/* Writes raw bytes to a test file. */
static void
write_file_bytes(
	const char *path,
	const void *bytes,
	size_t size)
{
	FILE *file;

	file = fopen(path, "wb");
	check(file != NULL, "open %s for write", path);
	if (file == NULL)
		return;
	if (size > 0U)
		check(fwrite(bytes, 1U, size, file) == size, "write %s", path);
	(void)fclose(file);
}

/* Writes a NUL-terminated string to a test file. */
static void
write_file_text(
	const char *path,
	const char *text)
{
	write_file_bytes(path, text, strlen(text));
}

/* Exercises kl_backend_time_zone_from across all path and edge cases. */
static void
test_time_zone_from(
	const char *root)
{
	char tz_path[512];
	char zi_path[512];
	char lt_path[512];
	char long64[66];
	char long65[67];
	char buf[KL_BACKEND_TIME_ZONE];
	char small[5];
	int error;
	int status;

	/* Builds distinct paths for each test scenario. */
	snprintf(tz_path, sizeof(tz_path), "%s/timezone", root);
	snprintf(zi_path, sizeof(zi_path), "%s/zoneinfo", root);
	snprintf(lt_path, sizeof(lt_path), "%s/localtime", root);

	/* Invalid arguments return EINVAL. */
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, NULL, sizeof(buf));
	check(error == EINVAL, "tz: NULL buffer returns EINVAL");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, 0U);
	check(error == EINVAL, "tz: zero size returns EINVAL");

	/* Missing files return empty string and 0. */
	buf[0] = 'x';
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && buf[0] == '\0', "tz: missing files yield empty string");

	/* Valid name in timezone file. */
	write_file_text(tz_path, "Asia/Tokyo\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "Asia/Tokyo") == 0, "tz: valid name read");

	/* Buffer too small returns ERANGE and clears output. */
	small[0] = 'x';
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, small, sizeof(small));
	check(error == ERANGE && small[0] == '\0', "tz: small buffer returns ERANGE");

	/* Priority: timezone beats zoneinfo and localtime. */
	write_file_text(zi_path, "UTC\n");
	check(symlink("/usr/share/zoneinfo/Europe/London", lt_path) == 0, "tz: symlink create");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "Asia/Tokyo") == 0, "tz: timezone has priority");

	/* Empty timezone falls through to zoneinfo. */
	write_file_text(tz_path, "");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: empty file falls back to zoneinfo");

	/* Missing newline is accepted. */
	write_file_text(tz_path, "Europe/Berlin");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "Europe/Berlin") == 0, "tz: name without newline");

	/* CRLF line ending is accepted and stripped. */
	write_file_text(tz_path, "America/New_York\r\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "America/New_York") == 0, "tz: CRLF stripped");

	/* Exactly 64 bytes is valid; 65 bytes is rejected and falls back. */
	memset(long64, 'a', 64U);
	long64[64] = '\n';
	long64[65] = '\0';
	write_file_text(tz_path, long64);
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	long64[64] = '\0';
	check(error == 0 && strcmp(buf, long64) == 0, "tz: 64-byte name accepted");

	memset(long65, 'b', 65U);
	long65[65] = '\n';
	long65[66] = '\0';
	write_file_text(tz_path, long65);
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: 65-byte name rejected");

	/* Path traversal and other invalid forms are rejected. */
	write_file_text(tz_path, "../etc/passwd\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: ../etc/passwd rejected");

	write_file_text(tz_path, "/Asia/Tokyo\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: leading slash rejected");

	write_file_text(tz_path, "-UTC\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: leading dash rejected");

	write_file_text(tz_path, "Asia//Tokyo\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: double slash rejected");

	write_file_text(tz_path, "Asia/Tokyo!\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: invalid character rejected");

	/* FIFO must not block and is ignored in favor of next valid source. */
	snprintf(tz_path, sizeof(tz_path), "%s/timezone-fifo", root);
	status = mkfifo(tz_path, 0600);
	check(status == 0, "tz: mkfifo");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: FIFO ignored nonblocking");

	/* Localtime absolute symlink when text files are missing or invalid. */
	snprintf(tz_path, sizeof(tz_path), "%s/no-timezone", root);
	snprintf(zi_path, sizeof(zi_path), "%s/no-zoneinfo", root);
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "Europe/London") == 0, "tz: absolute localtime symlink");

	/* Localtime relative symlink. */
	snprintf(lt_path, sizeof(lt_path), "%s/localtime-rel", root);
	check(symlink("../usr/share/zoneinfo/America/Chicago", lt_path) == 0, "tz: rel symlink create");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "America/Chicago") == 0, "tz: relative localtime symlink");

	snprintf(lt_path, sizeof(lt_path), "%s/localtime-rel2", root);
	check(symlink("zoneinfo/UTC", lt_path) == 0, "tz: zoneinfo/ relative symlink create");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && strcmp(buf, "UTC") == 0, "tz: zoneinfo/ relative symlink");

	/* Symlink outside zoneinfo or traversing out is rejected. */
	snprintf(lt_path, sizeof(lt_path), "%s/localtime-out", root);
	check(symlink("/etc/passwd", lt_path) == 0, "tz: outside symlink create");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && buf[0] == '\0', "tz: symlink outside zoneinfo rejected");

	snprintf(lt_path, sizeof(lt_path), "%s/localtime-dotdot", root);
	check(symlink("/usr/share/zoneinfo/../etc/passwd", lt_path) == 0, "tz: dotdot symlink create");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && buf[0] == '\0', "tz: symlink with .. rejected");

	/* Regular file at localtime (not symlink) is ignored. */
	snprintf(lt_path, sizeof(lt_path), "%s/localtime-reg", root);
	write_file_text(lt_path, "UTC\n");
	error = kl_backend_time_zone_from(tz_path, zi_path, lt_path, buf, sizeof(buf));
	check(error == 0 && buf[0] == '\0', "tz: non-symlink localtime ignored");
}

/* Exercises kl_backend_install_read from install-unsupported.c. */
static void
test_install_unsupported(void)
{
	struct kl_backend_install install;
	int error;

	error = kl_backend_install_read(NULL);
	check(error == EINVAL, "install-unsupported: NULL returns EINVAL");

	memset(&install, 0xff, sizeof(install));
	error = kl_backend_install_read(&install);
	check(error == 0 && install.release[0] == '\0' && install.flags == 0U,
	      "install-unsupported: clears release and flags");
}

/* Exercises system_view state transitions for time_zone and install. */
static void
test_system_view(void)
{
	struct system_view view;
	struct kl_machine_install install;
	unsigned changed;

	/* Initializes view. */
	system_view_init(&view);
	check(view.machine_known == 0U && view.machine_serials[5] == 0U && view.machine_serials[6] == 0U,
	      "view: initial known and serials are zero");

	/* Events before parts are ignored. */
	memset(&install, 0, sizeof(install));
	snprintf(install.release, sizeof(install.release), "1.0.0");
	install.flags = KL_MACHINE_INSTALL_MEDIUM;
	system_view_machine_time_zone(&view, "Asia/Tokyo");
	system_view_machine_install(&view, &install);
	check(view.machine_time_zone_pending[0] == '\0' && view.machine_install_pending.release[0] == '\0',
	      "view: events before parts ignored");

	/* Event for an unrequested part is ignored. */
	system_view_machine_parts(&view, 1U, KL_MACHINE_TIME_ZONE);
	system_view_machine_install(&view, &install);
	check(view.machine_install_pending.release[0] == '\0', "view: unrequested install ignored");

	/* Commits both parts on OK result. */
	system_view_machine_parts(&view, 2U, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
	system_view_machine_time_zone(&view, "Asia/Tokyo");
	system_view_machine_install(&view, &install);
	system_view_machine_result(&view, 2U, KL_SYSTEM_RESULT_OK);
	changed = system_view_take_changed(&view);
	check((changed & KL_SYSTEM_CHANGED_MACHINE) != 0U, "view: changed bit set");
	check(view.machine_known == (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL), "view: both parts known");
	check(view.machine_serials[5] == 1U && view.machine_serials[6] == 1U, "view: serials 5 and 6 incremented");
	check(strcmp(view.machine_time_zone, "Asia/Tokyo") == 0, "view: time_zone committed");
	check(strcmp(view.machine_install.release, "1.0.0") == 0 && view.machine_install.flags == KL_MACHINE_INSTALL_MEDIUM,
	      "view: install committed");

	/* Interrupted query drops old pending and only commits the new query's parts. */
	system_view_machine_parts(&view, 3U, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
	system_view_machine_time_zone(&view, "Europe/London");
	snprintf(install.release, sizeof(install.release), "2.0.0");
	install.flags = 0U;
	system_view_machine_install(&view, &install);
	system_view_machine_parts(&view, 4U, KL_MACHINE_TIME_ZONE);
	system_view_machine_result(&view, 4U, KL_SYSTEM_RESULT_OK);
	check(view.machine_time_zone[0] == '\0' && view.machine_serials[5] == 2U,
	      "view: interrupted parts replaced with new empty time_zone");
	check(strcmp(view.machine_install.release, "1.0.0") == 0 && view.machine_serials[6] == 1U,
	      "view: interrupted install preserved");

	/* Non-OK result drops pending and preserves committed state. */
	system_view_machine_parts(&view, 5U, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
	system_view_machine_time_zone(&view, "UTC");
	system_view_machine_install(&view, &install);
	system_view_machine_result(&view, 5U, KL_SYSTEM_RESULT_BUSY);
	check(view.machine_time_zone[0] == '\0' && view.machine_serials[5] == 2U, "view: failed result drops time_zone");
	check(strcmp(view.machine_install.release, "1.0.0") == 0 && view.machine_serials[6] == 1U, "view: failed result drops install");
}

/* Mock server manager bind handler. */
static void
wire_manager_bind(
	struct wl_client *client,
	void *data,
	uint32_t version,
	uint32_t id)
{
	struct wire_server *server;
	struct wl_resource *resource;

	server = data;
	resource = wl_resource_create(client, &kl_system_manager_v1_interface, (int)version, id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &wire_manager_impl, server, NULL);
	wl_resource_post_event(resource, KL_SYSTEM_MANAGER_EVENT_CAPABILITIES, KL_SYSTEM_CAPABILITY_MACHINE);
}

static void
wire_manager_destroy(
	struct wl_client *client,
	struct wl_resource *resource)
{
	(void)client;
	wl_resource_destroy(resource);
}

static void
wire_manager_noop(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id)
{
	(void)client;
	(void)resource;
	(void)id;
}

static void
wire_manager_get_monitor(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id,
	uint32_t period_ms)
{
	(void)client;
	(void)resource;
	(void)id;
	(void)period_ms;
}

static void
wire_manager_get_machine(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t id)
{
	struct wire_server *server;
	struct wl_resource *machine;

	server = wl_resource_get_user_data(resource);
	machine = wl_resource_create(client, &kl_system_machine_v1_interface, wl_resource_get_version(resource), id);
	if (machine == NULL) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(machine, &wire_machine_impl, server, NULL);
}

static void
wire_machine_destroy(
	struct wl_client *client,
	struct wl_resource *resource)
{
	(void)client;
	wl_resource_destroy(resource);
}

/* Mock server machine query handler. */
static void
wire_machine_query(
	struct wl_client *client,
	struct wl_resource *resource,
	uint32_t request,
	uint32_t what)
{
	struct wire_server *server;
	char long_release[140];

	(void)client;
	server = wl_resource_get_user_data(resource);
	wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_PARTS, request, what);
	if ((what & KL_SYSTEM_MACHINE_TIME_ZONE) != 0U) {
		if (server->inject_bad_strings == 1)
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_TIME_ZONE, "../etc/passwd");
		else if (server->inject_bad_strings == 2)
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_TIME_ZONE, "Asia/Tokyo");
		else
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_TIME_ZONE, "Asia/Tokyo");
	}
	if ((what & KL_SYSTEM_MACHINE_INSTALL) != 0U) {
		if (server->inject_bad_strings == 1) {
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_INSTALL, "\x01" "bad", KL_SYSTEM_MACHINE_INSTALL_MEDIUM);
		} else if (server->inject_bad_strings == 2) {
			memset(long_release, 'r', 130U);
			long_release[130] = '\0';
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_INSTALL, long_release, 0U);
		} else {
			wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_INSTALL, "0.1.0", KL_SYSTEM_MACHINE_INSTALL_MEDIUM);
		}
	}
	wl_resource_post_event(resource, KL_SYSTEM_MACHINE_EVENT_RESULT, request, KL_SYSTEM_RESULT_OK, 0U);
}

/* Runs the mock Wayland server event loop until terminated. */
static void *
wire_server_thread(
	void *argument)
{
	struct wire_server *server;

	server = argument;
	wl_display_run(server->display);
	return NULL;
}

/* Drives a client kl_system against a mock server at a specific manager version. */
static void
test_wire_case(
	uint32_t version,
	int inject_bad)
{
	struct wire_server server;
	struct wl_display *client_display;
	struct kl_system *system;
	struct kl_machine_install install;
	char tz[KL_MACHINE_TIME_ZONE_MAX];
	char small[4];
	int sockets[2];
	uint32_t request;
	uint32_t done_request;
	unsigned changed;
	int error;
	int status;
	int result_error;

	memset(&server, 0, sizeof(server));
	server.advertised_version = version;
	server.inject_bad_strings = inject_bad;
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, sockets);
	check(status == 0, "wire v%u: socketpair", version);
	if (status != 0)
		return;

	server.display = wl_display_create();
	check(server.display != NULL, "wire v%u: server display", version);
	server.global = wl_global_create(server.display, &kl_system_manager_v1_interface, (int)version, &server, wire_manager_bind);
	check(server.global != NULL, "wire v%u: global", version);
	server.client = wl_client_create(server.display, sockets[0]);
	check(server.client != NULL, "wire v%u: server client", version);
	status = pthread_create(&server.thread, NULL, wire_server_thread, &server);
	check(status == 0, "wire v%u: server thread", version);
	server.started = (status == 0);

	client_display = wl_display_connect_to_fd(sockets[1]);
	check(client_display != NULL, "wire v%u: client display", version);
	system = kl_system_open(client_display);
	check(system != NULL, "wire v%u: kl_system_open", version);

	if (system != NULL && version < 41U) {
		error = kl_system_machine_query(system, KL_MACHINE_TIME_ZONE, &request);
		check(error == ENOTSUP, "wire v40: query TIME_ZONE returns ENOTSUP");
		error = kl_system_machine_query(system, KL_MACHINE_INSTALL, &request);
		check(error == ENOTSUP, "wire v40: query INSTALL returns ENOTSUP");
		error = kl_system_machine_query(system, KL_MACHINE_ABOUT | KL_MACHINE_TIME_ZONE, &request);
		check(error == ENOTSUP, "wire v40: query mixed with TIME_ZONE returns ENOTSUP");
		error = kl_system_machine_time_zone(system, tz, sizeof(tz));
		check(error == ENOENT, "wire v40: time_zone returns ENOENT");
		error = kl_system_machine_install(system, &install);
		check(error == ENOENT, "wire v40: install returns ENOENT");
	} else if (system != NULL) {
		/* Before any query completes, getters return ENOENT and invalid args return EINVAL. */
		check(kl_system_machine_time_zone(NULL, tz, sizeof(tz)) == EINVAL, "wire v41: time_zone NULL system");
		check(kl_system_machine_time_zone(system, NULL, sizeof(tz)) == EINVAL, "wire v41: time_zone NULL buf");
		check(kl_system_machine_time_zone(system, tz, 0U) == EINVAL, "wire v41: time_zone zero size");
		check(kl_system_machine_time_zone(system, tz, sizeof(tz)) == ENOENT, "wire v41: time_zone ENOENT before query");
		check(kl_system_machine_install(NULL, &install) == EINVAL, "wire v41: install NULL system");
		check(kl_system_machine_install(system, NULL) == EINVAL, "wire v41: install NULL out");
		check(kl_system_machine_install(system, &install) == ENOENT, "wire v41: install ENOENT before query");

		error = kl_system_machine_query(system, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL, &request);
		check(error == 0, "wire v41: query succeeds");
		wl_display_roundtrip(client_display);
		changed = 0U;
		error = kl_system_dispatch(system, &changed);
		check(error == 0 && (changed & KL_SYSTEM_CHANGED_MACHINE) != 0U && (changed & KL_SYSTEM_CHANGED_RESULT) != 0U,
		      "wire v41: dispatch changed flags");
		done_request = 0U;
		result_error = -1;
		check(kl_system_take_result(system, &done_request, &result_error) == 1 && done_request == request && result_error == 0,
		      "wire v41: take_result ok");
		check(kl_system_machine_known(system) == (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL),
		      "wire v41: known bits set");
		check(kl_system_machine_serial(system, KL_MACHINE_TIME_ZONE) == 1U, "wire v41: time_zone serial 1");
		check(kl_system_machine_serial(system, KL_MACHINE_INSTALL) == 1U, "wire v41: install serial 1");

		if (inject_bad == 0) {
			small[0] = 'x';
			error = kl_system_machine_time_zone(system, small, sizeof(small));
			check(error == ERANGE && small[0] == '\0', "wire v41: small buffer returns ERANGE");
			error = kl_system_machine_time_zone(system, tz, sizeof(tz));
			check(error == 0 && strcmp(tz, "Asia/Tokyo") == 0, "wire v41: time_zone Asia/Tokyo");
			error = kl_system_machine_install(system, &install);
			check(error == 0 && strcmp(install.release, "0.1.0") == 0 && install.flags == KL_MACHINE_INSTALL_MEDIUM,
			      "wire v41: install 0.1.0 medium");
		} else if (inject_bad == 1) {
			error = kl_system_machine_time_zone(system, tz, sizeof(tz));
			check(error == 0 && tz[0] == '\0', "wire v41: invalid time_zone sanitized to empty");
			error = kl_system_machine_install(system, &install);
			check(error == 0 && install.release[0] == '\0' && install.flags == KL_MACHINE_INSTALL_MEDIUM,
			      "wire v41: invalid release control chars sanitized to empty");
		} else {
			error = kl_system_machine_install(system, &install);
			check(error == 0 && install.release[0] == '\0' && install.flags == 0U,
			      "wire v41: overlong release sanitized to empty");
		}
	}

	if (system != NULL)
		kl_system_close(system);
	if (client_display != NULL)
		wl_display_disconnect(client_display);
	if (server.started) {
		wl_display_terminate(server.display);
		pthread_join(server.thread, NULL);
	}
	if (server.display != NULL)
		wl_display_destroy(server.display);
}

int
main(
	int argc,
	char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: keiland-machine-install-host-test DIRECTORY\n");
		return 2;
	}

	test_time_zone_from(argv[1]);
	test_install_unsupported();
	test_system_view();
	test_wire_case(40U, 0);
	test_wire_case(41U, 0);
	test_wire_case(41U, 1);
	test_wire_case(41U, 2);

	if (failures != 0) {
		fprintf(stderr, "keiland-machine-install-host-test: %d of %d checks failed\n", failures, checks);
		return 1;
	}

	printf("keiland-machine-install-host-test: %d checks passed\n", checks);
	return 0;
}
