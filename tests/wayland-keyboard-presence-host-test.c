/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what counts as a keyboard: the real classification of
 * the input nodes (input.c) and the real telling of the clients (seat.c).
 *
 * A node with volume or brightness keys alone gives the clients a
 * wl_keyboard, so that its keys arrive, but the screens that show a keypad
 * where nothing types letters (greeter.c, confirm-ask.c, by
 * server->capabilities) do not take it for a keyboard.  A real keyboard
 * that comes or goes beside such a node changes that at once.
 *
 * Built and run by wayland-keyboard-presence-host-test.sh.
 */

#include "userland/desktop/wayland/input.c"

/* wl_seat's capability bits. */
#define TEST_POINTER	1U
#define TEST_KEYBOARD	2U
#define TEST_TOUCH	4U

/* The kinds of node a machine is put together from. */
#define NODE_VOLUME	0x01U
#define NODE_LIGHT	0x02U
#define NODE_LETTERS	0x04U
#define NODE_FULL	0x08U
#define NODE_MOUSE	0x10U
#define NODE_BUTTONS	0x20U
#define NODE_POWER	0x40U
#define NODE_KINDS	7U

/* One machine, and what the clients and the screens are to know of it. */
struct test_machine {
	const char *name;
	unsigned nodes;
	unsigned touch;
	unsigned clients;
	unsigned person;
};

/* The compositor, one client with one seat, and the word that client heard last. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_seat;
static uint32_t test_heard;
static unsigned test_events;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* No secret is typed (input-secret.c). */
int kwl_input_secret(struct kwl_server *server) { (void)server; return 0; }

/* The client's connection: the seat's capabilities event is kept. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *body,
	size_t size)
{
	(void)client;
	(void)object;
	if (opcode == 0U && size == sizeof(test_heard)) {
		memcpy(&test_heard, body, sizeof(test_heard));
		test_events++;
	}
	return 0;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *where,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s: %s (person %u, clients %u, heard %u)\n", where, what,
		    test_server.capabilities, test_server.seat_capabilities, (unsigned)test_heard);
	}
}

/* Sets one bit of a capability bitmap. */
static void
set(
	unsigned long *bits,
	unsigned code)
{
	bits[code / BITMAP_WORD_BITS] |= 1UL << (code % BITMAP_WORD_BITS);
}

/* Offers a node of one kind to the seat. Returns whether the seat keeps it. */
static int
plug(
	unsigned kind)
{
	struct kl_backend_input_caps caps;
	char path[32];
	unsigned code;

	memset(&caps, 0, sizeof(caps));
	set(caps.event, EV_KEY);
	if (kind == NODE_VOLUME || kind == NODE_FULL || kind == NODE_BUTTONS) {
		set(caps.key, 114U);
		set(caps.key, 115U);
	}
	if (kind == NODE_BUTTONS)
		set(caps.key, 125U);
	if (kind == NODE_LIGHT || kind == NODE_FULL) {
		set(caps.key, 224U);
		set(caps.key, 225U);
	}
	if (kind == NODE_LETTERS || kind == NODE_FULL)
		for (code = 1U; code < 84U; code++)
			set(caps.key, code);
	if (kind == NODE_POWER)
		set(caps.key, 116U);
	if (kind == NODE_MOUSE) {
		set(caps.key, 0x110U);
		set(caps.event, EV_REL);
		set(caps.relative, REL_X);
		set(caps.relative, REL_Y);
	}
	snprintf(path, sizeof(path), "/dev/input/event%u", kind);
	return kwl_input_probe(&test_server, 50 + (int)kind, path, &caps);
}

/* Takes the node of one kind away. */
static void
unplug(
	unsigned kind)
{
	unsigned index;

	for (index = 0U; index < KWL_INPUT_MAX; index++)
		if (test_server.inputs[index].live && test_server.inputs[index].fd == 50 + (int)kind)
			(void)kwl_input_forget(&test_server, &test_server.inputs[index]);
}

/* Readies the compositor on the lock screen with one client, a touch screen when asked, and no other device. */
static void
ready(
	unsigned touch)
{
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_client, 0, sizeof(test_client));
	memset(&test_seat, 0, sizeof(test_seat));
	test_heard = 0U;
	test_events = 0U;
	test_server.locked = 1U;
	test_server.clients = &test_client;
	test_client.server = &test_server;
	test_client.objects = &test_seat;
	test_client.fd = -1;
	test_seat.client = &test_client;
	test_seat.kind = KWL_SEAT;
	test_seat.version = 1U;
	test_seat.id = 7U;
	if (touch) {
		test_server.inputs[0].live = 1U;
		test_server.inputs[0].touch = 1U;
		test_server.inputs[0].fd = 40;
		update_capabilities(&test_server);
	}
}

/* Each machine, its nodes found in both orders. */
static void
machines(void)
{
	static const struct test_machine all[] = {
		{ "nothing", 0U, 0U, 0U, 0U },
		{ "touch alone", 0U, 1U, TEST_POINTER | TEST_TOUCH, TEST_POINTER | TEST_TOUCH },
		{ "volume", NODE_VOLUME, 0U, TEST_KEYBOARD, 0U },
		{ "light", NODE_LIGHT, 0U, TEST_KEYBOARD, 0U },
		{ "touch, volume", NODE_VOLUME, 1U, 7U, TEST_POINTER | TEST_TOUCH },
		{ "touch, light", NODE_LIGHT, 1U, 7U, TEST_POINTER | TEST_TOUCH },
		{ "touch, volume and home", NODE_BUTTONS, 1U, 7U, TEST_POINTER | TEST_TOUCH },
		{ "touch, volume, light", NODE_VOLUME | NODE_LIGHT, 1U, 7U, TEST_POINTER | TEST_TOUCH },
		{ "touch, power", NODE_POWER, 1U, TEST_POINTER | TEST_TOUCH, TEST_POINTER | TEST_TOUCH },
		{ "letters", NODE_LETTERS, 0U, TEST_KEYBOARD, TEST_KEYBOARD },
		{ "touch, letters", NODE_LETTERS, 1U, 7U, 7U },
		{ "touch, letters with media keys", NODE_FULL, 1U, 7U, 7U },
		{ "touch, letters, volume, light", NODE_LETTERS | NODE_VOLUME | NODE_LIGHT, 1U, 7U, 7U },
		{ "mouse, volume", NODE_MOUSE | NODE_VOLUME, 0U, TEST_POINTER | TEST_KEYBOARD, TEST_POINTER }
	};
	unsigned index;
	unsigned order;
	unsigned place;
	unsigned kind;
	int kept;

	for (index = 0U; index < sizeof(all) / sizeof(all[0]); index++) {
		for (order = 0U; order < 2U; order++) {
			ready(all[index].touch);
			for (place = 0U; place < NODE_KINDS; place++) {
				kind = order ? 1U << (NODE_KINDS - 1U - place) : 1U << place;
				if ((all[index].nodes & kind) == 0U)
					continue;
				kept = plug(kind);
				check(kept == (kind != NODE_POWER), all[index].name, "which nodes the seat keeps");
			}
			check(test_server.capabilities == all[index].person, all[index].name, "what the screens ask");
			check(test_server.seat_capabilities == all[index].clients, all[index].name, "what the clients are offered");
			check(test_heard == all[index].clients, all[index].name, "what the clients heard");

			/* A client that binds the seat now hears the same. */
			test_heard = ~0U;
			(void)kwl_seat_bind(&test_seat);
			check(test_heard == all[index].clients, all[index].name, "what a new client hears");
		}
	}
}

/* A tablet with volume buttons whose keyboard is taken off and put on again. */
static void
detachable(void)
{
	unsigned events;

	ready(1U);
	(void)plug(NODE_VOLUME);
	(void)plug(NODE_LETTERS);
	events = test_events;

	/* Off: the keypads come, drawn at once; the clients keep their wl_keyboard and hear nothing. */
	test_server.dirty = 0U;
	unplug(NODE_LETTERS);
	check(test_server.capabilities == (TEST_POINTER | TEST_TOUCH), "detachable", "taken off");
	check(test_server.dirty != 0U, "detachable", "drawn when taken off");
	check(test_events == events && test_server.seat_capabilities == 7U, "detachable", "clients untouched when taken off");

	/* On again. */
	test_server.dirty = 0U;
	(void)plug(NODE_LETTERS);
	check(test_server.capabilities == 7U, "detachable", "put on");
	check(test_server.dirty != 0U, "detachable", "drawn when put on");
	check(test_events == events, "detachable", "clients untouched when put on");

	/* The volume buttons and the keyboard gone: the clients hear it. */
	unplug(NODE_LETTERS);
	unplug(NODE_VOLUME);
	check(test_heard == (TEST_POINTER | TEST_TOUCH), "detachable", "no keys left");
}

int
main(void)
{
	machines();
	detachable();

	/* The count, and failure when a check failed. */
	fprintf(stderr, "wayland-keyboard-presence: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
