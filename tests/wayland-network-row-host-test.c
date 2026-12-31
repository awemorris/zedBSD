/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the network's row in the status panel (network.c's
 * kwl_network_panel_state): a machine without a radio shows its cable's
 * connection and a switch that is off, and the Wi-Fi's states fit beside
 * the switch.  In the menu a long failure goes on to further notes.
 */

#include "userland/desktop/wayland/network.c"
#include "userland/desktop/wayland/text-wrap.c"

#include <stdarg.h>
#include <stdio.h>

/* The characters of a state's line that fit beside the switch, about. */
#define TEST_COLUMNS	27U

/* The checks failed. */
static unsigned test_failures;

/* The words are as the source has them. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

/* Fills the one place a text has. */
int
kl_tr_format(
	char *text,
	size_t size,
	const char *format,
	...)
{
	const char *place;
	const char *value;
	va_list list;

	/* The first value goes where {1} is. */
	va_start(list, format);
	value = va_arg(list, const char *);
	va_end(list);
	place = strstr(format, "{1}");
	(void)snprintf(text, size, "%.*s%s%s", (int)(place - format), format, value, place + 3);
	return 0;
}

/* A text's width: eight pixels a character. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)strlen(text) * 8;
}

/* Checks one thing. */
static void
check(
	int good,
	const char *what,
	const char *text)
{
	/* Counted when it fails. */
	if (!good)
		test_failures++;
	printf("%s: %s (%s)\n", good ? "ok" : "FAIL", what, text);
}

/* Runs the checks. */
int
main(
	void)
{
	static const unsigned states[] = { KL_BACKEND_WIFI_OFF, KL_BACKEND_WIFI_SEARCHING, KL_BACKEND_WIFI_DISCONNECTED };
	char text[128];
	unsigned index;
	unsigned usable;
	unsigned on;

	/* A cable and no radio. */
	network_view.state.reachable = 1;
	network_view.state.wifi = KL_BACKEND_WIFI_ABSENT;
	(void)snprintf(network_view.state.wired, sizeof(network_view.state.wired), "ue0");
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	check(usable == 0U && on == 0U, "no radio: the switch is off and cannot be used", text);
	check(strcmp(text, "Wired (ue0): connected") == 0, "no radio: the cable's connection", text);

	/* Neither. */
	network_view.state.wired[0] = '\0';
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	check(strcmp(text, "Wired: not connected") == 0, "no radio and no cable", text);

	/* A radio's own states. */
	for (index = 0; index < sizeof(states) / sizeof(states[0]); index++) {
		network_view.state.wifi = states[index];
		kwl_network_panel_state(&usable, &on, text, sizeof(text));
		check(usable == 1U && on == (states[index] != KL_BACKEND_WIFI_OFF), "a radio's switch", text);
		check(strlen(text) <= TEST_COLUMNS, "the state fits", text);
	}

	/* The daemon starts, then is not there. */
	network_view.state.reachable = 0;
	network_view.heard = 0;
	network_view.grace_over = 0;
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	check(usable == 0U && on == 0U && strlen(text) <= TEST_COLUMNS, "the service starts", text);
	network_view.grace_over = 1;
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	check(usable == 0U && on == 0U && strlen(text) <= TEST_COLUMNS, "the service is not there", text);

	/* A failure longer than the menu is wide is said on several notes, none of them cut. */
	(void)snprintf(network_view.failure, sizeof(network_view.failure), "Could not join a network with a long name: no saved key");
	network_view.row_count = 0U;
	network_add_failure(NULL);
	check(network_view.row_count == 2U, "a long failure takes two notes", network_view.rows[0].text);
	for (index = 0; index < network_view.row_count; index++)
		check(strlen(network_view.rows[index].text) * 8U <= NETWORK_MENU_WIDTH - 28, "a note fits", network_view.rows[index].text);
	check(strcmp(network_view.rows[1].text, "long name: no saved key") == 0, "its end is there", network_view.rows[1].text);

	/* No failure takes none. */
	network_view.failure[0] = '\0';
	network_view.row_count = 0U;
	network_add_failure(NULL);
	check(network_view.row_count == 0U, "no failure, no note", "");

	/* The outcome. */
	if (test_failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}
