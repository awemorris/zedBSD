/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the writing of the desktop folder's lines
 * (userland/desktop/user-dirs-write.c): turning an online account's folder
 * on, moving it and turning it off again, what stays as it was, and two
 * processes writing at once.  Each case has a home of its own.
 *
 * sh tests/user-dirs-write-host-test.sh
 */

#include "userland/desktop/user-dirs-write.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The file the session makes, as it is on a new home. */
#define DEFAULT_FILE	"XDG_DESKTOP_DIR=\"$HOME/Desktop\"\nXDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n"

/* The room of a file read back whole. */
#define TEXT_ROOM	(128U * 1024U)

static unsigned failures;
static unsigned checks;

/* The work directory, the home of the case and its directories' file. */
static const char *work_folder;
static char home_folder[512];
static char config_folder[600];
static char dirs_file[700];

/* Reports a failed check. */
static void
check(int condition, const char *what)
{
	checks++;
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Starts a case: a new home, with an empty .config when config is not 0. */
static void
new_home_with(const char *name, int config)
{
	snprintf(home_folder, sizeof(home_folder), "%s/%s", work_folder, name);
	if (mkdir(home_folder, 0700) != 0) {
		printf("FAIL cannot make %s\n", home_folder);
		exit(1);
	}
	snprintf(config_folder, sizeof(config_folder), "%s/.config", home_folder);
	if (config)
		(void)mkdir(config_folder, 0700);
	snprintf(dirs_file, sizeof(dirs_file), "%s/user-dirs.dirs", config_folder);
}

/* Starts a case with an empty .config, as a user's home has. */
static void
new_home(const char *name)
{
	new_home_with(name, 1);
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

/* Reads a file whole; "" without it. */
static const char *
read_file(const char *path)
{
	static char text[TEXT_ROOM];
	FILE *in;
	size_t length;

	text[0] = '\0';
	in = fopen(path, "r");
	if (in == NULL)
		return text;
	length = fread(text, 1U, sizeof(text) - 1U, in);
	text[length] = '\0';
	fclose(in);
	return text;
}

/* Checks the home's file holds a text exactly. */
static void
check_file(const char *expected, const char *what)
{
	const char *text;
	int differs;

	text = read_file(dirs_file);
	differs = strcmp(text, expected);
	check(differs == 0, what);
	if (differs != 0)
		printf("     got \"%s\", wanted \"%s\"\n", text, expected);
}

/* Checks what the file says: on or off, the account, the folder and this computer's. */
static void
check_cloud(int on, const char *account, const char *folder, const char *local, const char *what)
{
	struct user_dirs_cloud cloud;
	int error;
	int good;

	error = user_dirs_cloud_read(home_folder, &cloud);
	good = error == 0 && cloud.on == on &&
	       strcmp(cloud.account, account) == 0 &&
	       strcmp(cloud.folder, folder) == 0 &&
	       strcmp(cloud.local, local) == 0;
	check(good, what);
	if (!good)
		printf("     got error=%d on=%d account=%s folder=%s local=%s\n", error, cloud.on, cloud.account, cloud.folder, cloud.local);
}

/* A path under the home, in one of a few rooms. */
static const char *
under(const char *rest)
{
	static char paths[4][1024];
	static unsigned next;
	char *path;

	path = paths[next++ % 4U];
	snprintf(path, sizeof(paths[0]), "%s/%s", home_folder, rest);
	return path;
}

/* On and off again leave the session's file as it was. */
static void
test_default(void)
{
	int error;

	new_home("default");
	write_file(dirs_file, DEFAULT_FILE);
	check_cloud(0, "", under("Desktop"), under("Desktop"), "off at first");

	error = user_dirs_cloud_on(home_folder, "one-1_a", under("Cloud/OneDrive/Desk"));
	check(error == 0, "on");
	check_file("XDG_DESKTOP_DIR=\"$HOME/Cloud/OneDrive/Desk\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"one-1_a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/Desktop\"\n"
		   "XDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n", "the three lines");
	check_cloud(1, "one-1_a", under("Cloud/OneDrive/Desk"), under("Desktop"), "read while on");

	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off");
	check_file(DEFAULT_FILE, "off leaves the file as it was");
	check_cloud(0, "", under("Desktop"), under("Desktop"), "read while off");

	/* Off again: nothing to do. */
	error = user_dirs_cloud_off(home_folder, "one-1_a");
	check(error == 0, "off when off");
	check_file(DEFAULT_FILE, "off when off writes nothing");
}

/* Comments, other lines, their order and blanks, and a value changed before. */
static void
test_kept(void)
{
	const char *before;
	int error;

	before = "# written by hand\n\n"
		 "XDG_DOWNLOAD_DIR=\"$HOME/Down\"\n"
		 "  XDG_DESKTOP_DIR=\"$HOME/My \\\"Work\\\"\"  # the desk\n"
		 "\tXDG_MUSIC_DIR=\"$HOME/Music\"\n"
		 "   \n";
	new_home("kept");
	write_file(dirs_file, before);
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/OneDrive/Desk"));
	check(error == 0, "on over a changed value");
	check_file("# written by hand\n\n"
		   "XDG_DOWNLOAD_DIR=\"$HOME/Down\"\n"
		   "  XDG_DESKTOP_DIR=\"$HOME/Cloud/OneDrive/Desk\"  # the desk\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/My \\\"Work\\\"\"\n"
		   "\tXDG_MUSIC_DIR=\"$HOME/Music\"\n"
		   "   \n", "the other lines stay");
	check_cloud(1, "a", under("Cloud/OneDrive/Desk"), under("My \"Work\""), "the changed value is this computer's");
	error = user_dirs_cloud_off(home_folder, "a");
	check(error == 0, "off a changed value");
	check_file(before, "the changed value is back");

	/* An absolute folder, outside the home. */
	new_home("absolute");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"/srv/desk/\"\n");
	error = user_dirs_cloud_on(home_folder, "a", "/mnt/cloud/Desk");
	check(error == 0, "on outside the home");
	check_file("XDG_DESKTOP_DIR=\"/mnt/cloud/Desk\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"/srv/desk/\"\n", "the raw value is kept");
	check_cloud(1, "a", "/mnt/cloud/Desk", "/srv/desk", "read outside the home");
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off outside the home");
	check_file("XDG_DESKTOP_DIR=\"/srv/desk/\"\n", "the raw value is back");
}

/* A on, then B on, then off; and moving. */
static void
test_accounts(void)
{
	struct stat first;
	struct stat second;
	int error;

	new_home("accounts");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/Work\"\n");
	error = user_dirs_cloud_on(home_folder, "aaa", under("Cloud/OneDrive/Desk"));
	check(error == 0, "A on");
	error = user_dirs_cloud_on(home_folder, "bbb", under("Cloud/OneDrive 2/Desk"));
	check(error == 0, "B on");
	check_cloud(1, "bbb", under("Cloud/OneDrive 2/Desk"), under("Work"), "B keeps this computer's");

	/* Moving the account's folder. */
	error = user_dirs_cloud_move(home_folder, "bbb", under("Cloud/OneDrive 2/Other"));
	check(error == 0, "move");
	check_cloud(1, "bbb", under("Cloud/OneDrive 2/Other"), under("Work"), "read after a move");
	error = user_dirs_cloud_move(home_folder, "aaa", under("Cloud/OneDrive/Desk"));
	check(error == ENOENT, "move of another account");
	check_cloud(1, "bbb", under("Cloud/OneDrive 2/Other"), under("Work"), "another account moves nothing");

	/* The same folder: no new file. */
	(void)stat(dirs_file, &first);
	error = user_dirs_cloud_move(home_folder, "bbb", under("Cloud/OneDrive 2/Other"));
	check(error == 0, "move to the same folder");
	(void)stat(dirs_file, &second);
	check(first.st_ino == second.st_ino, "the same folder writes nothing");

	error = user_dirs_cloud_off(home_folder, "aaa");
	check(error == ENOENT, "off of another account");
	check_cloud(1, "bbb", under("Cloud/OneDrive 2/Other"), under("Work"), "another account's off does nothing");
	error = user_dirs_cloud_off(home_folder, "bbb");
	check(error == 0, "B off");
	check_file("XDG_DESKTOP_DIR=\"$HOME/Work\"\n", "LOCAL was the first value");
	error = user_dirs_cloud_move(home_folder, "bbb", under("x"));
	check(error == ENOENT, "move while off");
}

/* No file, no newline at the end, two lines of a key. */
static void
test_forms(void)
{
	struct stat status;
	int error;

	/* No file and no .config: off does nothing, on makes it. */
	new_home_with("nofile", 0);
	check_cloud(0, "", under("Desktop"), under("Desktop"), "no file");
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off without a file");
	check(access(dirs_file, F_OK) != 0, "off without a file makes none");
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on without a file");
	check_file("XDG_DESKTOP_DIR=\"$HOME/Cloud/X/Desk\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/Desktop\"\n", "the new file");
	(void)stat(dirs_file, &status);
	check((status.st_mode & 0777) == 0600, "a new file is the user's alone");
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off after on without a file");
	check_file("XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n", "the usual line is left");

	/* The mode of the file is kept. */
	(void)chmod(dirs_file, 0644);
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on over a readable file");
	(void)stat(dirs_file, &status);
	check((status.st_mode & 0777) == 0644, "the mode is kept");

	/* No newline at the end. */
	new_home("nonewline");
	write_file(dirs_file, "XDG_DOWNLOAD_DIR=\"$HOME/D\"\nXDG_DESKTOP_DIR=\"$HOME/Desktop\"");
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on without a newline");
	check_file("XDG_DOWNLOAD_DIR=\"$HOME/D\"\n"
		   "XDG_DESKTOP_DIR=\"$HOME/Cloud/X/Desk\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/Desktop\"\n", "a newline is put first");

	/* The desktop's line missing: the lines go to the end. */
	new_home("noline");
	write_file(dirs_file, "# nothing here");
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on without the line");
	check_file("# nothing here\n"
		   "XDG_DESKTOP_DIR=\"$HOME/Cloud/X/Desk\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"a\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/Desktop\"\n", "the lines at the end");

	/* Two lines of each key: one stays, where the last was. */
	new_home("twice");
	write_file(dirs_file,
		   "XDG_DESKTOP_DIR=\"$HOME/One\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"old\"\n"
		   "# between\n"
		   "XDG_DESKTOP_DIR=\"$HOME/Two\"\n"
		   "KEILAND_DESKTOP_ACCOUNT=\"older\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/L1\"\n"
		   "KEILAND_DESKTOP_LOCAL=\"$HOME/L2\"\n"
		   "# end\n");
	check_cloud(1, "older", under("Two"), under("L2"), "the later lines count");
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off with two lines");
	check_file("# between\n"
		   "XDG_DESKTOP_DIR=\"$HOME/L2\"\n"
		   "# end\n", "one line stays, the others go");

	/* An account's line that is no account, or a folder's line that names none: off. */
	new_home("broken");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/W\"\nKEILAND_DESKTOP_ACCOUNT=\"a b\"\n");
	check_cloud(0, "", under("W"), under("W"), "a blank in the account");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/W\"\nKEILAND_DESKTOP_ACCOUNT=\"\"\n");
	check_cloud(0, "", under("W"), under("W"), "an empty account");
	write_file(dirs_file, "XDG_DESKTOP_DIR=broken\nKEILAND_DESKTOP_ACCOUNT=\"a\"\n");
	check_cloud(0, "", under("Desktop"), under("Desktop"), "no folder's line");
	write_file(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/W\"\nKEILAND_DESKTOP_ACCOUNT=\"a\"\nKEILAND_DESKTOP_LOCAL=\"rel\"\n");
	check_cloud(1, "a", under("W"), under("Desktop"), "a wrong LOCAL is the usual one");
	error = user_dirs_cloud_off(home_folder, "a");
	check(error == 0, "off a wrong LOCAL");
	check_file("XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n", "the usual folder is back");
}

/* The file is a link: its target is written and the link stays. */
static void
test_link(void)
{
	struct stat status;
	char target[700];
	int error;

	new_home("link");
	snprintf(target, sizeof(target), "%s/real.dirs", home_folder);
	write_file(target, DEFAULT_FILE);
	if (symlink(target, dirs_file) != 0) {
		check(0, "cannot make the link");
		return;
	}
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on through a link");
	(void)lstat(dirs_file, &status);
	check(S_ISLNK(status.st_mode), "the link stays a link");
	check(strstr(read_file(target), "KEILAND_DESKTOP_ACCOUNT=\"a\"") != NULL, "the target is written");
	error = user_dirs_cloud_off(home_folder, "a");
	check(error == 0, "off through a link");
	check(strcmp(read_file(target), DEFAULT_FILE) == 0, "the target is as it was");
}

/* A file too large, and a directory that cannot be written: the file stays. */
static void
test_refused(
	void)
{
	static char large[70U * 1024U];
	size_t at;
	int error;

	new_home("large");
	memset(large, '\n', sizeof(large) - 1U);
	at = strlen("XDG_DESKTOP_DIR=\"$HOME/Big\"");
	memcpy(large, "XDG_DESKTOP_DIR=\"$HOME/Big\"", at);
	write_file(dirs_file, large);
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == EFBIG, "a large file is refused");
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == EFBIG, "a large file is refused off");
	check(strcmp(read_file(dirs_file), large) == 0, "a large file stays");
	check_cloud(0, "", under("Big"), under("Big"), "a large file is off");

	/* The superuser writes anywhere. */
	if (geteuid() != 0) {
		new_home("readonly");
		write_file(dirs_file, DEFAULT_FILE);
		error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
		check(error == 0, "on before the directory is closed");
		(void)chmod(config_folder, 0500);
		error = user_dirs_cloud_off(home_folder, NULL);
		check(error == EACCES, "a closed directory gives its error");
		check(strstr(read_file(dirs_file), "Cloud/X/Desk") != NULL, "the file stays as it was");
		(void)chmod(config_folder, 0700);
	}

	/* A link to nowhere is not made a file. */
	new_home("dangling");
	(void)symlink("nowhere/at/all", dirs_file);
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == ENOENT, "a link to nowhere is refused");
}

/* Names of every kind read back as the same folder. */
static void
test_names(void)
{
	static const char *const names[] = {
		"Cloud/OneDrive 2/a folder",
		"Cloud/OneDrive/\xe3\x83\x87\xe3\x82\xb9\xe3\x82\xaf\xe3\x83\x88\xe3\x83\x83\xe3\x83\x97",
		"Cloud/X/q\"uote",
		"Cloud/X/back\\slash",
		"Cloud/X/$HOME",
		"Cloud/X/`tick`",
		"Cloud/X/all \"\\$`",
	};
	char folder[USER_DIRS_ROOM];
	char label[64];
	size_t index;
	int error;

	new_home("names");
	write_file(dirs_file, DEFAULT_FILE);
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		snprintf(label, sizeof(label), "name %u", (unsigned)index);
		error = user_dirs_cloud_on(home_folder, "a", under(names[index]));
		check(error == 0, label);
		error = user_dirs_desktop(home_folder, folder, sizeof(folder));
		check(error == 0 && strcmp(folder, under(names[index])) == 0, label);
		check_cloud(1, "a", under(names[index]), under("Desktop"), label);
	}
	error = user_dirs_cloud_off(home_folder, NULL);
	check(error == 0, "off after the names");
	check_file(DEFAULT_FILE, "the names leave nothing");
}

/* What is refused writes nothing. */
static void
test_invalid(void)
{
	char long_name[USER_DIRS_ROOM + 64U];
	char account[80];

	new_home("invalid");
	write_file(dirs_file, DEFAULT_FILE);
	check(user_dirs_cloud_on(home_folder, "a", "relative/folder") == EINVAL, "a relative folder");
	check(user_dirs_cloud_on(home_folder, "a", "/x\ny") == EINVAL, "a newline in the folder");
	check(user_dirs_cloud_on(home_folder, "a", home_folder) == EINVAL, "the home itself");
	check(user_dirs_cloud_on(home_folder, "a", under("")) == EINVAL, "the home with a slash");
	check(user_dirs_cloud_on(home_folder, "a", "/") == EINVAL, "the root");
	memset(long_name, 'n', sizeof(long_name) - 1U);
	long_name[0] = '/';
	long_name[sizeof(long_name) - 1U] = '\0';
	check(user_dirs_cloud_on(home_folder, "a", long_name) == EINVAL, "a folder too long to be read");
	long_name[USER_DIRS_ROOM - 4U] = '\0';
	check(user_dirs_cloud_on(home_folder, "a", long_name) == EINVAL, "a line too long to be read");
	check(user_dirs_cloud_on(home_folder, "", under("x")) == EINVAL, "no account");
	check(user_dirs_cloud_on(home_folder, "a\"b", under("x")) == EINVAL, "a quote in the account");
	memset(account, 'a', sizeof(account));
	account[64] = '\0';
	check(user_dirs_cloud_on(home_folder, account, under("x")) == EINVAL, "an account too long");
	check(user_dirs_cloud_move(home_folder, "a", "relative") == EINVAL, "a relative move");
	check_file(DEFAULT_FILE, "the refused write nothing");
	account[63] = '\0';
	check(user_dirs_cloud_on(home_folder, account, under("x")) == 0, "the longest account");
	check_cloud(1, account, under("x"), under("Desktop"), "the longest account is read");
}

/* The configuration directory the user set, with its own lock. */
static void
test_config_home(void)
{
	char config[600];
	char path[700];
	int error;

	new_home("confighome");
	write_file(dirs_file, DEFAULT_FILE);
	snprintf(config, sizeof(config), "%s/elsewhere", home_folder);
	(void)setenv("XDG_CONFIG_HOME", config, 1);
	error = user_dirs_cloud_on(home_folder, "a", under("Cloud/X/Desk"));
	check(error == 0, "on in XDG_CONFIG_HOME");
	snprintf(path, sizeof(path), "%s/user-dirs.dirs", config);
	check(strstr(read_file(path), "KEILAND_DESKTOP_ACCOUNT") != NULL, "XDG_CONFIG_HOME is written");
	snprintf(path, sizeof(path), "%s/keiland/desktop-dir.lock", config);
	check(access(path, F_OK) == 0, "the lock is there");
	check_file(DEFAULT_FILE, ".config is left alone");
	(void)unsetenv("XDG_CONFIG_HOME");
}

/* One of the two writers: on and off, each time with a folder of its own. */
static int
writer(
	const char *account)
{
	char folder[700];
	int index;
	int error;

	snprintf(folder, sizeof(folder), "%s/Cloud/%s/Desk", home_folder, account);
	for (index = 0; index < 200; index++) {
		error = user_dirs_cloud_on(home_folder, account, folder);
		if (error != 0)
			return 1;
		error = user_dirs_cloud_off(home_folder, NULL);
		if (error != 0)
			return 1;
	}
	return 0;
}

/* Two processes at once: the file is always whole, and ends as it began. */
static void
test_two_writers(void)
{
	struct user_dirs_cloud cloud;
	const char *text;
	pid_t first;
	pid_t second;
	pid_t ended;
	unsigned bad;
	int status_first;
	int status_second;
	int done_first;
	int done_second;

	new_home("two");
	write_file(dirs_file, DEFAULT_FILE);
	first = fork();
	if (first == 0)
		_exit(writer("one"));
	second = fork();
	if (second == 0)
		_exit(writer("two"));
	if (first < 0 || second < 0) {
		check(0, "cannot fork");
		return;
	}

	bad = 0U;
	done_first = 0;
	done_second = 0;
	status_first = 0;
	status_second = 0;
	while (!done_first || !done_second) {
		text = read_file(dirs_file);
		if (strstr(text, "XDG_DESKTOP_DIR=\"$HOME/") == NULL ||
		    strstr(text, "XDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n") == NULL)
			bad++;
		(void)user_dirs_cloud_read(home_folder, &cloud);
		if (cloud.on && strcmp(cloud.local, under("Desktop")) != 0)
			bad++;
		if (!done_first) {
			ended = waitpid(first, &status_first, WNOHANG);
			done_first = ended == first;
		}
		if (!done_second) {
			ended = waitpid(second, &status_second, WNOHANG);
			done_second = ended == second;
		}
	}
	check(WIFEXITED(status_first) && WEXITSTATUS(status_first) == 0, "the first writer");
	check(WIFEXITED(status_second) && WEXITSTATUS(status_second) == 0, "the second writer");
	check(bad == 0U, "the file is always whole");
	check_file(DEFAULT_FILE, "two writers leave the file as it was");
}

int
main(int argc, char **argv)
{
	if (argc != 2) {
		printf("usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	work_folder = argv[1];
	(void)unsetenv("XDG_CONFIG_HOME");
	(void)umask(022);

	test_default();
	test_kept();
	test_accounts();
	test_forms();
	test_link();
	test_refused();
	test_names();
	test_invalid();
	test_config_home();
	test_two_writers();

	if (failures != 0) {
		printf("user-dirs-write-host-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("user-dirs-write-host-test: PASS (%u checks)\n", checks);
	return 0;
}
