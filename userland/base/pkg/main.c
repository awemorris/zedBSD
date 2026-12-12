/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pkg command: installs and removes packages, and tells what is
 * installed.
 *
 *   pkg [-r ROOT] install [-f] FILE.tar.gz
 *   pkg [-r ROOT] uninstall [-f] NAME
 *   pkg [-r ROOT] list
 *   pkg [-r ROOT] info [-l] NAME
 *   pkg [-r ROOT] which PATH
 *   pkg [-r ROOT] verify [NAME]
 *
 * -r ROOT (or PKG_ROOT) makes every path relative to ROOT, as DESTDIR does
 * for a build, which is how the installer fills a new system.  search,
 * update and upgrade are for the repository and are not written yet.
 * The commands that write need root unless a ROOT was given.
 */

#include "pkg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * One command: its name, the function that runs it, and whether it writes
 * the system.
 */
struct pkg_command {
	const char *name;
	int (*run)(struct pkg_conf *conf, int argc, char **argv);
	int writes;
};

static int main_install(struct pkg_conf *conf, int argc, char **argv);
static int main_uninstall(struct pkg_conf *conf, int argc, char **argv);
static int main_list(struct pkg_conf *conf, int argc, char **argv);
static int main_info(struct pkg_conf *conf, int argc, char **argv);
static int main_which(struct pkg_conf *conf, int argc, char **argv);
static int main_verify(struct pkg_conf *conf, int argc, char **argv);
static int main_not_written(struct pkg_conf *conf, int argc, char **argv);
static int main_flags(int argc, char **argv, const char *allowed, unsigned char *seen, int *first);
static int main_usage(void);
static int main_is_local_file(const char *argument);

/*
 * The commands, looked up by name.
 *
 * The functions are declared above because the table names them.  search,
 * update and upgrade need the repository and answer that they are not
 * written yet.
 */
static const struct pkg_command main_commands[] = {
	{ "install", main_install, 1 },
	{ "uninstall", main_uninstall, 1 },
	{ "list", main_list, 0 },
	{ "info", main_info, 0 },
	{ "which", main_which, 0 },
	{ "verify", main_verify, 0 },
	{ "search", main_not_written, 0 },
	{ "update", main_not_written, 0 },
	{ "upgrade", main_not_written, 0 }
};

/*
 * Runs the pkg command.
 *
 * Exits 0 when the command succeeds, 1 when it fails or finds a problem,
 * 2 when the command line is wrong.
 */
int
main(
	int argc,
	char **argv)
{
	struct pkg_conf conf;
	const struct pkg_command *command;
	const char *root;
	size_t index;
	size_t i;
	int difference;
	int error;

	/* Reads the options before the command name: only -r. */
	root = NULL;
	i = 1;
	while ((int)i < argc &&
	       argv[i][0] == '-' &&
	       argv[i][1] != '\0') {
		difference = strcmp(argv[i], "--");
		if (difference == 0) {
			i++;
			break;
		}
		difference = strcmp(argv[i], "-r");
		if (difference == 0) {
			if ((int)i + 1 >= argc)
				return main_usage();
			root = argv[i + 1U];
			i += 2U;
			continue;
		}
		if (argv[i][1] == 'r') {
			root = argv[i] + 2;
			i++;
			continue;
		}
		return main_usage();
	}

	/* A command is required. */
	if ((int)i >= argc)
		return main_usage();

	/* Finds the command. */
	command = NULL;
	for (index = 0; index < sizeof(main_commands) / sizeof(main_commands[0]); index++) {
		difference = strcmp(argv[i], main_commands[index].name);
		if (difference == 0) {
			command = &main_commands[index];
			break;
		}
	}
	if (command == NULL)
		return main_usage();

	/* Files a package makes are readable by all, as the package says. */
	umask(022);

	/* Reads the configuration. */
	error = conf_init(&conf, root);
	if (error != 0)
		return 1;

	/* A command that writes needs the right to. */
	if (command->writes) {
		error = conf_require_writer(&conf);
		if (error != 0)
			return 1;
	}

	/* Runs the command; its arguments start with its name. */
	error = command->run(&conf, argc - (int)i, argv + i);
	if (error != 0)
		return 1;

	/* Succeeded: the command is done. */
	return 0;
}

/* Installs a package from a file. */
static int
main_install(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int local;
	int error;

	/* Reads -f and takes the one operand. */
	error = main_flags(argc, argv, "f", seen, &first);
	if (error != 0 || argc - first != 1)
		return main_usage();
	conf->force = seen['f'];

	/* A name that is no file would be fetched from the repository, which is not written yet. */
	local = main_is_local_file(argv[first]);
	if (!local) {
		pkg_error("%s: repository install is not implemented yet; give the path of a package file", argv[first]);
		return ENOSYS;
	}

	/* Installs the file. */
	error = install_package(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: the package is installed. */
	return 0;
}

/* Removes an installed package. */
static int
main_uninstall(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Reads -f and takes the one operand. */
	error = main_flags(argc, argv, "f", seen, &first);
	if (error != 0 || argc - first != 1)
		return main_usage();
	conf->force = seen['f'];

	/* Removes the package. */
	error = uninstall_package(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: the package is removed. */
	return 0;
}

/* Lists the installed packages. */
static int
main_list(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Takes no operand. */
	error = main_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first != 0)
		return main_usage();

	/* Lists them. */
	error = query_list(conf);
	if (error != 0)
		return error;

	/* Succeeded: the list is printed. */
	return 0;
}

/* Shows one installed package. */
static int
main_info(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Reads -l and takes the one operand. */
	error = main_flags(argc, argv, "l", seen, &first);
	if (error != 0 || argc - first != 1)
		return main_usage();

	/* Shows the package. */
	error = query_info(conf, argv[first], seen['l']);
	if (error != 0)
		return error;

	/* Succeeded: the package is shown. */
	return 0;
}

/* Tells which package a path belongs to. */
static int
main_which(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Takes the one operand. */
	error = main_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first != 1)
		return main_usage();

	/* Looks the path up. */
	error = query_which(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: the path is found. */
	return 0;
}

/* Checks one installed package, or all of them. */
static int
main_verify(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	const char *name;
	int first;
	int error;

	/* Takes at most one operand. */
	error = main_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first > 1)
		return main_usage();

	/* Without a name every package is checked. */
	name = NULL;
	if (argc - first == 1)
		name = argv[first];

	/* Checks the package or packages. */
	error = query_verify(conf, name);
	if (error != 0)
		return error;

	/* Succeeded: nothing is wrong. */
	return 0;
}

/* Answers a command that needs the repository. */
static int
main_not_written(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	(void)conf;
	(void)argc;

	/* Says so. */
	pkg_error("%s: not implemented yet", argv[0]);
	return ENOSYS;
}

/*
 * Reads a command's options.
 *
 * argv[0] is the command's name.  allowed lists the option letters the
 * command takes; seen[letter] is set for each given.  first is the index of
 * the first operand.  A "--" ends the options.  Returns EINVAL for a letter
 * not allowed.
 */
static int
main_flags(
	int argc,
	char **argv,
	const char *allowed,
	unsigned char *seen,
	int *first)
{
	const char *letter;
	const char *found;
	int index;

	/* Clears the letters seen. */
	memset(seen, 0, 256U);

	/* Reads each argument that starts with a dash. */
	index = 1;
	while (index < argc &&
	       argv[index][0] == '-' &&
	       argv[index][1] != '\0') {
		if (argv[index][1] == '-' && argv[index][2] == '\0') {
			index++;
			break;
		}

		/* Each letter of the argument has to be allowed. */
		for (letter = argv[index] + 1; *letter != '\0'; letter++) {
			found = strchr(allowed, *letter);
			if (found == NULL)
				return EINVAL;
			seen[(unsigned char)*letter] = 1;
		}
		index++;
	}

	/* Reports where the operands start. */
	*first = index;

	/* Succeeded: the options are read. */
	return 0;
}

/* Writes the usage and gives the exit status for a wrong command line. */
static int
main_usage(void)
{
	/* Writes the command forms. */
	fputs("usage: pkg [-r root] command [argument ...]\n"
	      "  pkg install [-f] file.tar.gz   install a package file\n"
	      "  pkg uninstall [-f] name        remove a package\n"
	      "  pkg list                       list the installed packages\n"
	      "  pkg info [-l] name             show a package (-l: its files)\n"
	      "  pkg which path                 name the package that has a file\n"
	      "  pkg verify [name]              check installed files against the records\n"
	      "  pkg search | update | upgrade  (not implemented yet)\n",
	      stderr);

	/* A wrong command line exits with 2. */
	exit(2);
}

/*
 * Tells whether an install argument names a package file.
 *
 * A path that exists is one.  A bare name (no slash and no .tar.gz or .tgz
 * ending) is a package of the repository.  Anything else is a file path,
 * and the install says why it cannot be read.
 */
static int
main_is_local_file(
	const char *argument)
{
	struct stat status;
	const char *slash;
	size_t length;
	int error;
	int difference;

	/* A file that is there is a local file. */
	error = stat(argument, &status);
	if (error == 0)
		return 1;

	/* A name with a slash is a path. */
	slash = strchr(argument, '/');
	if (slash != NULL)
		return 1;

	/* A name that ends as a package file does is a file. */
	length = strlen(argument);
	if (length > 7U) {
		difference = strcmp(argument + length - 7U, ".tar.gz");
		if (difference == 0)
			return 1;
	}
	if (length > 4U) {
		difference = strcmp(argument + length - 4U, ".tgz");
		if (difference == 0)
			return 1;
	}

	/* A bare name is the repository's. */
	return 0;
}
