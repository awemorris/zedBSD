/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the user's desktop folder (userland/desktop/user-dirs.h):
 * the folder XDG_DESKTOP_DIR of the user's directories' file names, and
 * Desktop in the home without the file, the line or a value it takes.
 * None of the folders named is there: the header asks about none.
 *
 * sh tests/user-dirs-host-test.sh
 */

#include "userland/desktop/user-dirs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static unsigned failures;

/* The home of the run, and its directories' file under .config. */
static char home_folder[USER_DIRS_ROOM / 2U];
static char dirs_file[USER_DIRS_ROOM];

/* Reports a failed check. */
static void
check(int condition, const char *what)
{
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Writes a file anew with a text. */
static void
write_file(const char *path, const char *text)
{
	FILE *out;

	out = fopen(path, "w");
	if (out == NULL) {
		printf("FAIL cannot write %s\n", path);
		exit(1);
	}
	fputs(text, out);
	fclose(out);
}

/* Checks the folder given for a home; under_home puts the home before the expected text. */
static void
check_for(const char *home, int under_home, const char *expected, const char *what)
{
	char folder[USER_DIRS_ROOM];
	char wanted[USER_DIRS_ROOM];
	int error;
	int differs;

	if (under_home) {
		snprintf(wanted, sizeof(wanted), "%s/%s", home, expected);
	} else {
		snprintf(wanted, sizeof(wanted), "%s", expected);
	}
	memset(folder, 0, sizeof(folder));
	error = user_dirs_desktop(home, folder, sizeof(folder));
	check(error == 0, what);
	differs = strcmp(folder, wanted);
	check(differs == 0, what);
	if (differs != 0)
		printf("     got \"%s\", wanted \"%s\"\n", folder, wanted);
}

/* Writes the home's file with a text and checks the folder under the home. */
static void
check_under(const char *text, const char *expected, const char *what)
{
	write_file(dirs_file, text);
	check_for(home_folder, 1, expected, what);
}

/* The lines the file may hold. */
static void
test_lines(void)
{
	check_under("XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n", "Desktop", "the default line");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work\"\n", "Work", "a folder of the home");
	check_under("  \tXDG_DESKTOP_DIR=\"$HOME/Work\"\n", "Work", "blanks before the name");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work\"", "Work", "a last line without a newline");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"/srv/desk\"\n");
	check_for(home_folder, 0, "/srv/desk", "an absolute path");

	/* "work of the desk", in Japanese, with blanks. */
	check_under("XDG_DESKTOP_DIR=\"$HOME/\xe4\xbd\x9c\xe6\xa5\xad \xe3\x81\xae \xe6\x9c\xba\"\n",
		    "\xe4\xbd\x9c\xe6\xa5\xad \xe3\x81\xae \xe6\x9c\xba", "a Japanese name with blanks");
	check_under("XDG_DESKTOP_DIR=\"$HOME/a\\\"b\\\\c\"\n", "a\"b\\c", "a backslash takes the next character");
	check_under("XDG_DESKTOP_DIR=\"$HOME/One\"\nXDG_DESKTOP_DIR=\"$HOME/Two\"\n", "Two", "the later of two lines");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work\"\nXDG_DESKTOP_DIR=broken\n", "Work", "a wrong line keeps the one before");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work//\"\n", "Work", "the slashes at the end");

	/* Lines that name no folder. */
	check_under("#XDG_DESKTOP_DIR=\"$HOME/No\"\n", "Desktop", "a comment");
	check_under("XDG_DESKTOP_DIR=$HOME/Work\n", "Desktop", "no quote");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work\n", "Desktop", "a quote not closed");
	check_under("XDG_DESKTOP_DIR=\"$HOME/Work\\\"\n", "Desktop", "a quote taken by a backslash");
	check_under("XDG_DESKTOP_DIR=\"$HOMEX/a\"\n", "Desktop", "another variable");
	check_under("XDG_DESKTOP_DIR=\"Work\"\n", "Desktop", "a relative path");
	check_under("XDG_DESKTOP_DIR=\"$HOME\"\n", "Desktop", "the home itself");
	check_under("XDG_DESKTOP_DIR=\"$HOME/\"\n", "Desktop", "the home with a slash");
	check_under("XDG_DESKTOP_DIR=\"/\"\n", "Desktop", "the root");
	check_under("XDG_DESKTOP_DIR=\"///\"\n", "Desktop", "slashes alone");
	check_under("XDG_DOWNLOAD_DIR=\"$HOME/Down\"\n", "Desktop", "another key alone");
	check_under("", "Desktop", "an empty file");
}

/* A line longer than the buffer is passed over whole, its end with it. */
static void
test_long_lines(void)
{
	char text[3U * USER_DIRS_ROOM];
	size_t at;

	/* The first buffer is full of 'x', and the rest of the line looks like a line of its own. */
	at = USER_DIRS_ROOM - 1U;
	memset(text, 'x', at);
	snprintf(text + at, sizeof(text) - at, "XDG_DESKTOP_DIR=\"$HOME/Tail\"\n");
	check_under(text, "Desktop", "the end of a long line");

	/* The line after it counts. */
	snprintf(text + at, sizeof(text) - at, "XDG_DESKTOP_DIR=\"$HOME/Tail\"\nXDG_DESKTOP_DIR=\"$HOME/After\"\n");
	check_under(text, "After", "the line after a long one");
}

/* The configuration directory: an absolute XDG_CONFIG_HOME, else .config in the home. */
static void
test_config_home(
	const char *work)
{
	char config[USER_DIRS_ROOM / 2U];
	char path[USER_DIRS_ROOM];

	snprintf(config, sizeof(config), "%s/config", work);
	(void)mkdir(config, 0700);
	snprintf(path, sizeof(path), "%s/user-dirs.dirs", config);
	write_file(path, "XDG_DESKTOP_DIR=\"$HOME/There\"\n");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/Here\"\n");

	(void)setenv("XDG_CONFIG_HOME", config, 1);
	check_for(home_folder, 1, "There", "an absolute XDG_CONFIG_HOME");
	(void)setenv("XDG_CONFIG_HOME", "config", 1);
	check_for(home_folder, 1, "Here", "a relative XDG_CONFIG_HOME");
	(void)setenv("XDG_CONFIG_HOME", "", 1);
	check_for(home_folder, 1, "Here", "an empty XDG_CONFIG_HOME");
	(void)unsetenv("XDG_CONFIG_HOME");
}

/* The room the caller gives. */
static void
test_room(void)
{
	char folder[USER_DIRS_ROOM];
	size_t desktop;
	int error;
	int differs;

	/* The room of <home>/Desktop and its end, and one less. */
	desktop = strlen(home_folder) + strlen("/Desktop") + 1U;
	write_file(dirs_file, "");
	error = user_dirs_desktop_home(home_folder, folder, desktop);
	check(error == 0, "the room just enough for the usual folder");
	error = user_dirs_desktop_home(home_folder, folder, desktop - 1U);
	check(error == ENAMETOOLONG, "no room for the usual folder");
	error = user_dirs_desktop(home_folder, folder, desktop - 1U);
	check(error == ENAMETOOLONG, "no room, without a line");

	/* A folder of the file that does not fit gives the usual one. */
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/A-folder-with-a-long-name\"\n");
	error = user_dirs_desktop(home_folder, folder, desktop);
	check(error == 0, "a long folder: the usual one");
	differs = strcmp(folder + strlen(home_folder), "/Desktop");
	check(differs == 0, "a long folder: the usual one's name");
	error = user_dirs_desktop(home_folder, folder, desktop - 1U);
	check(error == ENAMETOOLONG, "neither fits");

	/* A later folder that does not fit keeps the one before. */
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/W\"\nXDG_DESKTOP_DIR=\"$HOME/A-folder-with-a-long-name\"\n");
	error = user_dirs_desktop(home_folder, folder, desktop);
	check(error == 0, "a long later folder: no error");
	differs = strcmp(folder + strlen(home_folder), "/W");
	check(differs == 0, "a long later folder keeps the one before");

	/* The file's folder fits where the usual one does not. */
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/W\"\n");
	error = user_dirs_desktop(home_folder, folder, desktop - 1U);
	check(error == 0, "a short folder fits alone");
}

/* The usual folder of a home that ends with a slash. */
static void
test_slash_home(
	const char *work)
{
	char folder[USER_DIRS_ROOM];
	char none[USER_DIRS_ROOM / 2U];
	char path[USER_DIRS_ROOM];
	int error;
	int differs;

	error = user_dirs_desktop_home("/", folder, sizeof(folder));
	check(error == 0, "the root as the home");
	differs = strcmp(folder, "/Desktop");
	check(differs == 0, "one slash under the root");
	error = user_dirs_desktop_home("/u/k/", folder, sizeof(folder));
	check(error == 0, "a home with a slash");
	differs = strcmp(folder, "/u/k/Desktop");
	check(differs == 0, "one slash after the home");

	/* No file of the host's is read: the configuration directory is an empty place. */
	snprintf(none, sizeof(none), "%s/none", work);
	(void)setenv("XDG_CONFIG_HOME", none, 1);
	check_for("/", 0, "/Desktop", "the desktop of the root");

	/* The default line and no file give the same folder, also for the root or a home with a slash. */
	(void)mkdir(none, 0700);
	snprintf(path, sizeof(path), "%s/user-dirs.dirs", none);
	write_file(path, "XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n");
	check_for("/", 0, "/Desktop", "the default line of the root");
	check_for("/home/x/", 0, "/home/x/Desktop", "the default line of a home with a slash");
	write_file(path, "XDG_DESKTOP_DIR=\"$HOME\"\n");
	check_for("/", 0, "/Desktop", "the root itself counts for none");
	(void)unsetenv("XDG_CONFIG_HOME");
}

int
main(int argc, char **argv)
{
	char folder[USER_DIRS_ROOM / 2U + 16U];

	if (argc != 2) {
		printf("usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	(void)unsetenv("XDG_CONFIG_HOME");
	snprintf(home_folder, sizeof(home_folder), "%s/home.XXXXXX", argv[1]);
	if (mkdtemp(home_folder) == NULL) {
		printf("FAIL cannot make the home\n");
		return 1;
	}
	check_for(home_folder, 1, "Desktop", "no file");
	snprintf(folder, sizeof(folder), "%s/.config", home_folder);
	(void)mkdir(folder, 0700);
	snprintf(dirs_file, sizeof(dirs_file), "%s/user-dirs.dirs", folder);
	check_for(home_folder, 1, "Desktop", "a directory without the file");

	test_lines();
	test_long_lines();
	test_config_home(argv[1]);
	test_room();
	test_slash_home(argv[1]);

	if (failures != 0) {
		printf("user-dirs-host-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("user-dirs-host-test: PASS\n");
	return 0;
}
