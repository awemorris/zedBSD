/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of who is shown the glass manager (userland/desktop/wayland/
 * panels.c, protocol.c).
 *
 * On the plain look (no glass look) the registry does not announce
 * kl_glass_manager_v1 and a bind of it ends in EPROTO, so a client draws on
 * an opaque ground; the titlebar manager is announced on either look; on the
 * glass look the registry announces the glass manager and the bind makes the
 * object as it always did.  The expected values are worked out from the
 * rules written in panels.c, not from the output.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-glass-global-host-test.c \
 *    userland/desktop/wayland/client-units.c -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/protocol.c"
#include "userland/desktop/wayland/panels.c"

#include <stdio.h>
#include <stdlib.h>

/* The names the registry announced to the one connection, and the objects made. */
static uint32_t told[64];
static unsigned told_count;
static unsigned objects_made;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check_int(long long got, long long want, const char *name);
static int is_told(uint32_t name);
static struct kwl_server *make_server(unsigned glass);
static void case_look(unsigned glass);
static int bind(struct kwl_object *registry, uint32_t name, const char *interface, uint32_t version);

/* Stub: the wire records the name of each global event. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	uint32_t name;

	(void)client;
	(void)id;
	(void)opcode;
	(void)size;
	memcpy(&name, payload, 4);
	if (told_count < sizeof(told) / sizeof(told[0]))
		told[told_count++] = name;
	return 0;
}

/* Stub: every client is an ordinary one that may see every global of these two checks. */
int
kwl_ime_global_visible(
	struct kwl_client *client,
	enum kwl_kind kind)
{
	(void)client;
	(void)kind;
	return 1;
}

int
kwl_settings_global_visible(
	struct kwl_client *client,
	enum kwl_kind kind)
{
	(void)client;
	(void)kind;
	return 1;
}

/* Stub: no heads, no GPU global. */
unsigned
kwl_output_head_globals(
	struct kwl_server *server,
	uint32_t *heads,
	unsigned room)
{
	(void)server;
	(void)heads;
	(void)room;
	return 0;
}

const char *
kl_backend_gpu_global_interface(void)
{
	return NULL;
}

uint32_t
kl_backend_gpu_global_version(void)
{
	return 0;
}

/* Stub: an object made is counted and given back. */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	static struct kwl_object object;

	object.client = client;
	object.id = id;
	object.kind = kind;
	object.version = version;
	objects_made++;
	return &object;
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

int
main(void)
{
	case_look(0U);
	case_look(1U);

	printf("glass-global host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/*
 * Tells whether the registry announced a name.
 */
static int
is_told(
	uint32_t name)
{
	unsigned index;

	for (index = 0; index < told_count; index++) {
		if (told[index] == name)
			return 1;
	}

	return 0;
}

/*
 * Makes a server of the look asked for, with one client and its registry.
 */
static struct kwl_server *
make_server(
	unsigned glass)
{
	struct kwl_server *server;

	server = calloc(1, sizeof(*server));
	if (server == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}

	server->glass = glass;
	return server;
}

/*
 * Sends a bind of one global: name, interface, version and the new id.
 */
static int
bind(
	struct kwl_object *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	unsigned char bytes[96];
	uint32_t word;
	size_t length;
	size_t offset;

	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &name, 4);
	length = strlen(interface) + 1U;
	word = (uint32_t)length;
	memcpy(bytes + 4, &word, 4);
	memcpy(bytes + 8, interface, length);
	offset = 8U + ((length + 3U) & ~(size_t)3U);
	memcpy(bytes + offset, &version, 4);
	word = 0x10U;
	memcpy(bytes + offset + 4U, &word, 4);
	return bind_global(registry, bytes, offset + 8U);
}

/*
 * G1: one look's registry and binds.  The glass manager is name 17 and the
 * titlebar manager name 16.
 */
static void
case_look(
	unsigned glass)
{
	struct kwl_server *server;
	struct kwl_client client;
	struct kwl_object registry;
	unsigned before;
	int error;

	server = make_server(glass);
	memset(&client, 0, sizeof(client));
	memset(&registry, 0, sizeof(registry));
	client.server = server;
	registry.client = &client;
	registry.kind = KWL_REGISTRY;
	registry.id = 2U;

	/* The announcement. */
	told_count = 0U;
	error = registry_events(&registry);
	check_int(error, 0, glass ? "G1 glass look: registry" : "G1 plain: registry");
	check_int(is_told(17U), glass ? 1 : 0, glass ? "G1 glass look: glass manager told" : "G1 plain: glass manager not told");
	check_int(is_told(16U), 1, glass ? "G1 glass look: titlebar manager told" : "G1 plain: titlebar manager told");
	check_int(is_told(1U), 1, glass ? "G1 glass look: compositor told" : "G1 plain: compositor told");

	/* The bind of the glass manager. */
	before = objects_made;
	error = bind(&registry, 17U, "kl_glass_manager_v1", 2U);
	if (glass) {
		check_int(error, 0, "G1 glass look: glass manager bound");
		check_int(objects_made, before + 1U, "G1 glass look: object made");
	} else {
		check_int(error, EPROTO, "G1 plain: glass manager bind is EPROTO");
		check_int(objects_made, before, "G1 plain: no object made");
	}

	/* Every other global binds on either look. */
	before = objects_made;
	error = bind(&registry, 16U, "kl_titlebar_manager_v1", 7U);
	check_int(error, 0, glass ? "G1 glass look: titlebar manager bound" : "G1 plain: titlebar manager bound");
	check_int(objects_made, before + 1U, glass ? "G1 glass look: titlebar object made" : "G1 plain: titlebar object made");

	/* The function itself, for each kind. */
	check_int(kwl_panels_global_visible(&client, KWL_GLASS_MANAGER), glass ? 1 : 0, glass ? "G1 glass look: visible" : "G1 plain: not visible");
	check_int(kwl_panels_global_visible(&client, KWL_TITLEBAR_MANAGER), 1, glass ? "G1 glass look: other kind" : "G1 plain: other kind");
	check_int(kwl_panels_global_visible(&client, KWL_COMPOSITOR), 1, glass ? "G1 glass look: compositor kind" : "G1 plain: compositor kind");

	free(server);
}
