/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the solid look (userland/desktop/wayland/settings.c,
 * glass.c): how a session comes to draw it, and how it draws.
 *
 * S1 checks the choice: the command line's --solid is desktop.look's default,
 * the file's value comes over it, the plain look and the login screen never
 * draw it, and a change after the start leaves the look as it is.  The
 * expected values are worked out from the rules written in settings.c and
 * the design, not from the output.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iuserland/desktop/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-glass-solid-host-test.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/settings-keys/settings-keys.c"
#include "userland/desktop/wayland/settings-store.c"
#include "userland/desktop/wayland/settings.c"

#include <stdio.h>
#include <stdlib.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static struct kwl_server *make_server(unsigned glass, unsigned greeter, unsigned option, const char *file);
static void free_server(struct kwl_server *server);
static void case_choice(void);

int
main(void)
{
	case_choice();

	printf("glass-solid host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", name);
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
 * Makes a server whose settings are opened as a session does at its start,
 * up to desktop.look: the command line's option is the default, the file
 * (NULL: none) is read over it.
 */
static struct kwl_server *
make_server(
	unsigned glass,
	unsigned greeter,
	unsigned option,
	const char *file)
{
	struct kwl_server *server;
	struct kwl_settings_store *store;
	const char *folder;
	char home[256];
	char path[300];
	FILE *conf;

	/* The server and the store. */
	server = calloc(1, sizeof(*server));
	store = calloc(1, sizeof(*store));
	if (server == NULL || store == NULL) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	server->glass = glass;
	server->greeter = greeter;
	server->glass_solid = option;

	/* A home under the build's own folder, with the file the case wants. */
	folder = getenv("TMPDIR");
	if (folder == NULL || folder[0] != '/')
		folder = "/nonexistent";
	(void)snprintf(home, sizeof(home), "%s/solid-home", folder);
	(void)snprintf(path, sizeof(path), "%s/.config", home);
	(void)mkdir(home, 0700);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/.config/keiland", home);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/.config/keiland/desktop.conf", home);
	if (file == NULL) {
		(void)unlink(path);
	} else {
		conf = fopen(path, "w");
		if (conf == NULL) {
			printf("FAIL: cannot write %s\n", path);
			exit(1);
		}
		(void)fputs(file, conf);
		(void)fclose(conf);
	}

	/* What kwl_settings_open does before the look is made, for this key. */
	(void)kwl_settings_store_open(store, home);
	settings_look_default(store, server);
	(void)kwl_settings_store_load(store);
	server->settings = store;
	settings_apply(server, "desktop.look", 1);
	return server;
}

/*
 * Frees a server made.
 */
static void
free_server(
	struct kwl_server *server)
{
	kwl_settings_store_close(server->settings);
	free(server->settings);
	free(server);
}

/*
 * S1: how the look is chosen.
 *
 * No option and no file: glass (0).  The option alone: solid (1).  The file's
 * value over the option, either way.  The plain look (no glass) and the login
 * screen never solid, whatever the option and the file say.  A change made
 * after the start (starting 0) does not move the look in use.  The key is a
 * number of 0 to 1, kept in the file, and the store has room for the table.
 */
static void
case_choice(void)
{
	const struct kl_settings_key *key;
	struct kwl_settings_entry *entry;
	struct kwl_server *server;
	int error;

	server = make_server(1U, 0U, 0U, NULL);
	check_int(server->glass_solid, 0, "S1 glass, no option, no file: glass");
	free_server(server);

	server = make_server(1U, 0U, 1U, NULL);
	check_int(server->glass_solid, 1, "S1 glass, --solid: solid");
	free_server(server);

	server = make_server(1U, 0U, 1U, "desktop.look=0\n");
	check_int(server->glass_solid, 0, "S1 glass, --solid, file 0: glass");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=1\n");
	check_int(server->glass_solid, 1, "S1 glass, file 1: solid");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=7\n");
	check_int(server->glass_solid, 1, "S1 glass, file 7 moved into the range: solid");
	free_server(server);

	server = make_server(1U, 0U, 0U, "desktop.look=x\n");
	check_int(server->glass_solid, 0, "S1 glass, file not a number: glass");
	free_server(server);

	server = make_server(0U, 0U, 1U, "desktop.look=1\n");
	check_int(server->glass_solid, 0, "S1 plain look, option and file: never solid");
	free_server(server);

	server = make_server(1U, 1U, 1U, "desktop.look=1\n");
	check_int(server->glass_solid, 0, "S1 login screen, option and file: never solid");
	free_server(server);

	/* A change after the start is the next login's: the look in use stays. */
	server = make_server(1U, 0U, 0U, NULL);
	error = kwl_settings_store_choose(server->settings, "desktop.look", "1");
	check_int(error, 0, "S1 runtime choose is accepted");
	settings_apply(server, "desktop.look", 0);
	check_int(server->glass_solid, 0, "S1 runtime change to 1 leaves glass");
	entry = kwl_settings_store_find(server->settings, "desktop.look");
	check(entry != NULL && entry->chosen && strcmp(entry->value, "1") == 0, "S1 runtime change is held in the store");
	free_server(server);

	server = make_server(1U, 0U, 1U, NULL);
	error = kwl_settings_store_choose(server->settings, "desktop.look", "0");
	check_int(error, 0, "S1 runtime choose 0 is accepted");
	settings_apply(server, "desktop.look", 0);
	check_int(server->glass_solid, 1, "S1 runtime change to 0 leaves solid");
	free_server(server);

	/* The pure rule. */
	check_int(settings_look_solid(1U, 0U, 1), 1, "S1 rule: glass, session, 1");
	check_int(settings_look_solid(1U, 0U, 0), 0, "S1 rule: glass, session, 0");
	check_int(settings_look_solid(0U, 0U, 1), 0, "S1 rule: no glass");
	check_int(settings_look_solid(1U, 1U, 1), 0, "S1 rule: greeter");

	/* The key: a kept 0..1 number, default 0, and room in the store. */
	key = kl_settings_key_find("desktop.look");
	check(key != NULL, "S1 key exists");
	if (key != NULL) {
		check_int(key->type, KL_SETTINGS_TYPE_INT, "S1 key is an int");
		check_int(key->minimum, 0, "S1 key minimum");
		check_int(key->maximum, 1, "S1 key maximum");
		check_int(key->fallback, 0, "S1 key default");
		check_int(key->resolver, KL_SETTINGS_RESOLVER_COMPOSITOR, "S1 key resolver");
		check((key->flags & KL_SETTINGS_KEY_KEPT) != 0U, "S1 key is kept");
	}
	server = make_server(1U, 0U, 0U, NULL);
	check(server->settings->count < KWL_SETTINGS_ENTRIES, "S1 the store has room beyond the table");
	check(kwl_settings_store_find(server->settings, "phone.backend") != NULL, "S1 an old key is still held");
	check(kwl_settings_store_find(server->settings, "power.lock") != NULL, "S1 the last compositor key is still held");
	free_server(server);
}
