/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the light a session sets at its start
 * (userland/desktop/wayland/displays-shell.c, kwl_displays_tick and
 * kwl_displays_light_done), on a simulated panel that answers EBUSY until
 * it is lit.
 *
 * It checks that a light refused by a panel still being lit is set again
 * until the panel takes it, a few times at most and only at the start; that
 * a light the user set meanwhile is never replaced by the one kept before;
 * that the lid's dark panel is left dark, with the light kept for its
 * opening; that the login screen, a choice without a light and a machine
 * without one set nothing more; and that one line says the result.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include \
 *    -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-boot-light-host-test.c -o <out> && <out>
 */

#include <stdio.h>

/* The displays' lines pass through here, so that they are counted. */
static int test_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

#define printf(...)	test_printf(__VA_ARGS__)
#include "userland/desktop/wayland/displays-shell.c"
#undef printf

#include <stdarg.h>

/* The simulated panel: whether it is lit, its error besides, its light, and the settings asked. */
static int panel_lit;
static int panel_error;
static unsigned panel_percent;
static unsigned settings;

/* A setting given to the display thread and not answered yet. */
static int asked;
static unsigned asked_percent;

/* The clock, and the start's timer: armed and when. */
static uint64_t clock_ms;
static int timer_armed;
static uint64_t timer_ms;

/* The lines about the light, and the last one. */
static unsigned lines;
static char line[256];

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The case's server and compositor state. */
static struct kwl_server *server;
static struct kwl_compose *compose;

static void check(int condition, const char *name);
static void start(unsigned percent);
static void answer(void);
static void pass(uint64_t ms);
static void busy_then_lit(void);
static void never_lit(void);
static void user_meanwhile(void);
static void lid_meanwhile(void);
static void nothing_to_set(void);

/* Counts a line about the light, and keeps it. */
static int
test_printf(
	const char *format,
	...)
{
	va_list arguments;
	char text[256];
	char *found;

	va_start(arguments, format);
	(void)vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	found = strstr(text, "light percent=");
	if (found == NULL)
		found = strstr(text, "light error=");
	if (found != NULL) {
		lines++;
		(void)snprintf(line, sizeof(line), "%s", text);
	}
	return 0;
}

/* The display thread's setting: only the latest one not answered is kept. */
int
kwl_backlight_set(
	struct kwl_server *owner,
	unsigned percent)
{
	(void)owner;
	settings++;
	if (panel_error == ENOENT)
		return ENOENT;
	asked = 1;
	asked_percent = percent;
	return 0;
}

/* The choice kept: nothing is written here. */
int
kwl_displays_apply(
	struct kwl_server *owner,
	const struct kwl_display_config *wanted,
	int *saved)
{
	(void)owner;
	(void)wanted;
	*saved = 0;
	return 0;
}

uint64_t
kwl_milliseconds(
	void)
{
	return clock_ms;
}

void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	timer->name = name;
	timer->fire = fire;
}

void
kwl_timer_set(
	struct kwl_server *owner,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)owner;
	(void)timer;
	timer_armed = 1;
	timer_ms = at_ms;
}

void
kwl_timer_disarm(
	struct kwl_timers *timers,
	struct kwl_timer *timer)
{
	(void)timers;
	(void)timer;
	timer_armed = 0;
}

/* Counts one check. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* A new session with a light kept, its first frame given, on a panel not lit yet. */
static void
start(
	unsigned percent)
{
	memset(&displays_state, 0, sizeof(displays_state));
	memset(server, 0, sizeof(*server));
	memset(compose, 0, sizeof(*compose));
	server->compose = compose;
	server->frame = 1U;
	compose->config_loaded = 1U;
	compose->config.has_brightness = 1U;
	compose->config.brightness = percent;
	panel_lit = 0;
	panel_error = 0;
	panel_percent = 100U;
	settings = 0U;
	asked = 0;
	timer_armed = 0;
	lines = 0U;
	line[0] = '\0';
}

/* The display thread answers the setting asked last. */
static void
answer(void)
{
	int error;

	if (!asked)
		return;
	asked = 0;
	error = panel_error;
	if (error == 0 && !panel_lit)
		error = EBUSY;
	if (error == 0)
		panel_percent = asked_percent;
	kwl_displays_light_done(server, asked_percent, error);
}

/* The time goes on, with the passes of the event loop, the due timer and the display thread's answers. */
static void
pass(
	uint64_t ms)
{
	uint64_t end;

	for (end = clock_ms + ms; clock_ms < end; clock_ms += 10U) {
		if (timer_armed && clock_ms >= timer_ms) {
			timer_armed = 0;
			displays_boot_light_timer.fire(server, &displays_boot_light_timer);
		}
		kwl_displays_tick(server);
		answer();
	}
}

/* A panel lit a moment after the first frame takes the light kept, once, with one line. */
static void
busy_then_lit(void)
{
	start(40U);
	pass(300U);
	check(settings == 1U && lines == 0U, "busy: waited for, nothing said");
	panel_lit = 1;
	pass(1000U);
	check(panel_percent == 40U, "busy: the lit panel gets the light kept");
	check(settings == 2U, "busy: set once more");
	check(lines == 1U && strstr(line, "boot light percent=40 error=0 tries=2") != NULL, "busy: one line, the result");

	/* The displays relit later (another mode of the two): nothing is set. */
	panel_lit = 0;
	pass(1000U);
	panel_lit = 1;
	pass(20000U);
	check(settings == 2U && lines == 1U, "busy: nothing more after it");

	/* A panel lit already takes it at once. */
	start(40U);
	panel_lit = 1;
	pass(20000U);
	check(panel_percent == 40U && settings == 1U && lines == 1U, "lit: set once");
}

/* A panel that stays dark (another display in its place) is asked a few times, and the failure is said once. */
static void
never_lit(void)
{
	start(40U);
	pass(60000U);
	check(settings == DISPLAYS_BOOT_LIGHT_TRIES, "dark: a few settings");
	check(lines == 1U && strstr(line, "boot light percent=40 error=") != NULL, "dark: one line");
	check(!timer_armed, "dark: nothing waits");

	/* Any other error is not tried again. */
	start(40U);
	panel_error = EIO;
	pass(60000U);
	check(settings == 1U && lines == 1U, "error: set once, said once");
}

/* A light the user sets while the start's waits stands. */
static void
user_meanwhile(void)
{
	int saved;
	int error;

	/* Taken by the panel at once. */
	start(40U);
	pass(100U);
	panel_lit = 1;
	error = displays_light_set(server, 90U, &saved);
	pass(20000U);
	check(error == 0 && panel_percent == 90U, "user: the light set stands");
	check(settings == 2U, "user: nothing set after it");

	/* Refused by the panel too: the user's is set again, not the one before. */
	start(40U);
	pass(100U);
	error = displays_light_set(server, 90U, &saved);
	pass(100U);
	panel_lit = 1;
	pass(20000U);
	check(error == 0 && panel_percent == 90U, "user busy: the light chosen last is set");

	/* A light set later and refused is not tried again. */
	panel_lit = 0;
	settings = 0U;
	lines = 0U;
	(void)displays_light_set(server, 50U, &saved);
	pass(20000U);
	check(settings == 1U && lines == 1U && strstr(line, "DISPLAYS light error=") != NULL, "later: said, not set again");
}

/* The lid put the panel out while the start's light waits: it stays dark. */
static void
lid_meanwhile(void)
{
	start(40U);
	pass(100U);
	server->backlight_out = 1U;
	server->backlight_saved = 100U;
	panel_lit = 1;
	pass(20000U);
	check(settings == 1U, "lid: the panel stays out");
	check(server->backlight_saved == 40U, "lid: the light kept comes back at the opening");
	check(!timer_armed && displays_state.boot_light_tries == 0U, "lid: nothing waits");

	/* The lid was closed already at the first frame. */
	start(40U);
	server->backlight_out = 1U;
	server->backlight_saved = 100U;
	pass(20000U);
	check(settings == 0U && server->backlight_saved == 40U, "lid before: kept for the opening");
}

/* The login screen, no light chosen, no light at all. */
static void
nothing_to_set(void)
{
	start(40U);
	server->greeter = 1U;
	pass(20000U);
	check(settings == 0U && lines == 0U, "login screen: nothing");

	start(40U);
	compose->config.has_brightness = 0U;
	pass(20000U);
	check(settings == 0U && lines == 0U, "no light chosen: nothing");

	/* Known at once, and by the display thread. */
	start(40U);
	panel_error = ENOENT;
	pass(20000U);
	check(settings == 1U && lines == 1U && !timer_armed, "no light: asked once");
	start(40U);
	panel_error = ENODEV;
	pass(20000U);
	check(settings == 1U && lines == 1U && !timer_armed, "no light, told later: asked once");
}

int
main(void)
{
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL)
		return 1;

	busy_then_lit();
	never_lit();
	user_meanwhile();
	lid_meanwhile();
	nothing_to_set();

	printf("wayland-boot-light-host-test: %u checks, %u failures\n", checks, failures);
	return failures != 0U;
}
