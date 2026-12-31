/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the keyboard of an extended display (a viewer's keyboard,
 * whose keys come over the display's stream): the real reader of the
 * stream (netdisp.c) and the real tracking of the modifiers (input.c),
 * with the seat faked.
 *
 * Ctrl, Shift and Caps Lock reach the seat as modifiers, a held key's
 * repeat is given once, and a key still held when the display goes away
 * is released.
 */

#include "userland/desktop/wayland/netdisp.c"

#include <sys/socket.h>

/* The scancodes sent, the flags of a release, and the keys they are. */
#define SCAN_CTRL	0x1DU
#define SCAN_SHIFT	0x2AU
#define SCAN_CAPS	0x3AU
#define SCAN_C		0x2EU
#define FLAG_RELEASE	0x8000U
#define TEST_KEY_C	46U

/* The modifiers' bits of the seat. */
#define TEST_SHIFT	0x01U
#define TEST_CAPS	0x02U
#define TEST_CONTROL	0x04U

/* The compositor, and the display's stream with the viewer's end of it. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;
static int test_viewer = -1;

/* What the seat heard: the presses and releases of each key, and the times the modifiers were told. */
static unsigned test_presses[256];
static unsigned test_releases[256];
static unsigned test_told;

/* Whether the security key's dialog is up. */
static int test_asking;

/* The checks failed. */
static unsigned test_failures;

/* The fakes of the compositor's parts the stream reaches. */
int kwl_system_dialog_showing(void) { return test_asking; }
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_seat_modifiers(struct kwl_server *server) { (void)server; test_told++; }
void kwl_compose_park(struct kwl_server *server) { (void)server; }
void kwl_compose_unpark(struct kwl_server *server) { (void)server; }
void kwl_displays_tell(struct kwl_server *server) { (void)server; }

/* The seat's key. */
void
kwl_seat_key(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)time;
	if (state != 0U)
		test_presses[key & 0xFFU]++;
	else
		test_releases[key & 0xFFU]++;
}

/* The windows of the display that goes away: there are none. */
void
kwl_heads_evacuate_slot(
	struct kwl_server *server,
	unsigned output)
{
	(void)server;
	(void)output;
}

/* The pictures of the display that goes away: there are none. */
void
kwl_compose_forget(
	struct kwl_server *server,
	unsigned kept,
	unsigned gone)
{
	(void)server;
	(void)kept;
	(void)gone;
}

/* The encoder of the display that goes away: there is none. */
void
kwl_remote_encoder_close(
	struct kwl_remote_encoder *remote)
{
	(void)remote;
}

/* Says a check that failed. */
static void
check(
	int passed,
	const char *what)
{
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Opens the display with an empty stream. */
static void
open_display(void)
{
	struct kwl_rdp_ext *ext;
	int pair[2];

	/* The two ends; the compositor's does not wait. */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		exit(1);
	(void)fcntl(pair[0], F_SETFL, O_NONBLOCK);
	test_viewer = pair[1];
	ext = calloc(1U, sizeof(*ext));
	if (ext == NULL)
		exit(1);
	ext->fd = pair[0];
	(void)pthread_mutex_init(&ext->mu, NULL);
	(void)pthread_cond_init(&ext->cond, NULL);

	/* The display, in the first slot. */
	test_server.compose = &test_compose;
	test_compose.heads[0].open = 1U;
	test_compose.heads[0].virtual_rdp = 1U;
	test_compose.heads[0].rdp_ext = ext;
	netdisp_state.head_slot = 0U;
	netdisp_state.head_open = 1;
}

/* Sends a key from the viewer and has the compositor read it. */
static void
send_key(
	uint32_t scancode,
	uint32_t flags)
{
	uint8_t message[KWL_RDP_CTRL_HDR_SIZE];

	kwl_rdp_pack_ctrl(message, KWL_RDP_MSG_KEY, scancode, flags);
	if (write(test_viewer, message, sizeof(message)) != (ssize_t)sizeof(message))
		exit(1);
	kwl_netdisp_poll(&test_server);
}

int
main(void)
{
	open_display();

	/* Ctrl and C: the modifier is held around the key. */
	send_key(SCAN_CTRL, 0U);
	check(test_server.modifiers == TEST_CONTROL, "Ctrl is a held modifier");
	check(test_told == 1U, "the clients are told of Ctrl");
	send_key(SCAN_C, 0U);
	send_key(SCAN_C, FLAG_RELEASE);
	check(test_presses[TEST_KEY_C] == 1U, "the letter is pressed");
	check(test_releases[TEST_KEY_C] == 1U, "the letter is released");
	send_key(SCAN_CTRL, FLAG_RELEASE);
	check(test_server.modifiers == 0U, "Ctrl is let go");

	/* Caps Lock held with its repeats toggles once. */
	send_key(SCAN_CAPS, 0U);
	send_key(SCAN_CAPS, 0U);
	send_key(SCAN_CAPS, FLAG_RELEASE);
	check(test_server.locked_modifiers == TEST_CAPS, "Caps Lock toggles once");

	/* A held letter's repeats are the clients' own. */
	send_key(SCAN_C, 0U);
	send_key(SCAN_C, 0U);
	send_key(SCAN_C, 0U);
	check(test_presses[TEST_KEY_C] == 2U, "a held letter is pressed once");
	send_key(SCAN_C, FLAG_RELEASE);

	/* Under the dialog a press is refused, and a release is not. */
	send_key(SCAN_SHIFT, 0U);
	test_asking = 1;
	send_key(SCAN_C, 0U);
	check(test_presses[TEST_KEY_C] == 2U, "a press under the dialog is refused");
	send_key(SCAN_SHIFT, FLAG_RELEASE);
	check(test_server.modifiers == 0U, "a release under the dialog is given");
	test_asking = 0;

	/* The viewer goes away with Shift and a letter down. */
	send_key(SCAN_SHIFT, 0U);
	send_key(SCAN_C, 0U);
	(void)close(test_viewer);
	kwl_netdisp_poll(&test_server);
	check(netdisp_state.head_open == 0, "the display is gone");
	check(test_releases[TEST_KEY_C] == test_presses[TEST_KEY_C], "the letter does not stay down");
	check(test_server.modifiers == 0U, "Shift does not stay down");

	/* The verdict. */
	if (test_failures != 0U)
		return 1;
	printf("wayland-netdisp-keys: PASS\n");
	return 0;
}
