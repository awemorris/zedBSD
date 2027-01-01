/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package commands of sysinst: installs and removes packages, and tells
 * what is installed.
 *
 *   sysinst [-r ROOT] [-c CONF] install [-f] FILE.tar.gz
 *   sysinst [-r ROOT] install [-f] NAME...
 *   sysinst [-r ROOT] uninstall [-f] NAME
 *   sysinst [-r ROOT] search TERM
 *   sysinst [-r ROOT] upgrade [-f] NAME
 *   sysinst [-r ROOT] info [-l] NAME
 *   sysinst [-r ROOT] which PATH
 *   sysinst [-r ROOT] verify [NAME]
 *
 * -r ROOT (or PKG_ROOT) makes every path relative to ROOT, as DESTDIR does
 * for a build, which is how the installer fills a new system.  install of
 * a name, search and upgrade use the repository (repo.c).  The commands
 * that write need root unless a ROOT was given.  The names "kernel" and
 * "rootfs" are the base system's: they are not installed, removed or
 * upgraded here, and info and verify answer for them from the base
 * system's records (base.c).  The list of what is installed, the
 * synchronisation with the repositories and the cleaning of what was
 * downloaded are sysinst's own commands (main.c, sync.c).  -c CONF reads the settings
 * from the file CONF in place of ROOT/etc/pkg.conf, so that the repository,
 * machine and ABI can be those of another system than the one running (a
 * host making an image for a target).  The options before the command are
 * read by the caller (main.c) and given to pkgcmd_run.
 */

#include "pkg.h"
#include "report.h"
#include "sysinst.h"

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

static int pkgcmd_install(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_uninstall(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_info(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_which(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_verify(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_search(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_upgrade(struct pkg_conf *conf, int argc, char **argv);
static int pkgcmd_reserved(const char *name, const char *command);
static int pkgcmd_flags(int argc, char **argv, const char *allowed, unsigned char *seen, int *first);
static int pkgcmd_usage(void);
static int pkgcmd_is_local_file(const char *argument);

/*
 * The commands, looked up by name.
 *
 * The functions are declared above because the table names them.
 */
static const struct pkg_command pkgcmd_commands[] = {
	{ "install", pkgcmd_install, 1 },
	{ "uninstall", pkgcmd_uninstall, 1 },
	{ "info", pkgcmd_info, 0 },
	{ "which", pkgcmd_which, 0 },
	{ "verify", pkgcmd_verify, 0 },
	{ "search", pkgcmd_search, 0 },
	{ "upgrade", pkgcmd_upgrade, 1 }
};

/*
 * Tells whether a name is one of the package commands.
 */
int
pkgcmd_is_command(
	const char *name)
{
	size_t index;
	int difference;

	/* Looks for the name in the table. */
	for (index = 0; index < sizeof(pkgcmd_commands) / sizeof(pkgcmd_commands[0]); index++) {
		difference = strcmp(name, pkgcmd_commands[index].name);
		if (difference == 0)
			return 1;
	}

	/* Not a package command. */
	return 0;
}

/*
 * Runs one package command.
 *
 * root and settings are the -r and -c options the caller read (NULL when not
 * given); argv[0] is the command's name.
 *
 * Returns 0 when the command succeeds and 1 when it fails or finds a
 * problem; a wrong command line exits with 2.
 */
int
pkgcmd_run(
	const char *root,
	const char *settings,
	int argc,
	char **argv)
{
	struct pkg_conf conf;
	struct su_prune_options prune;
	const struct pkg_command *command;
	size_t index;
	int difference;
	int error;

	/* A command is required. */
	if (argc < 1)
		return pkgcmd_usage();

	/* Finds the command. */
	command = NULL;
	for (index = 0; index < sizeof(pkgcmd_commands) / sizeof(pkgcmd_commands[0]); index++) {
		difference = strcmp(argv[0], pkgcmd_commands[index].name);
		if (difference == 0) {
			command = &pkgcmd_commands[index];
			break;
		}
	}
	if (command == NULL)
		return pkgcmd_usage();

	/* Files a package makes are readable by all, as the package says. */
	umask(022);

	/* Reads the configuration. */
	error = conf_init(&conf, root, settings);
	if (error != 0)
		return 1;

	/* A command that writes needs the right to. */
	if (command->writes) {
		error = conf_require_writer(&conf);
		if (error != 0)
			return 1;
	}

	/* Runs the command; its arguments start with its name. */
	error = command->run(&conf, argc, argv);
	if (error != 0)
		return 1;

	/* What a package change makes obsolete is removed, for the base system's own root only. */
	if (command->writes) {
		difference = strcmp(conf.root, su_prune_root());
		if (difference == 0) {
			memset(&prune, 0, sizeof(prune));
			prune.root = su_prune_root();
			prune.quiet = !report_is_machine();
			(void)su_prune_obsolete(&prune);
		}
	}

	/* Succeeded: the command is done. */
	return 0;
}

/*
 * Updates every installed package of the base system's root that the
 * repository has a newer version of: the last step of a base upgrade.
 *
 * With dry_run only the packages that would be updated are listed.  changed is
 * set to the number of packages updated or listed.  Returns 0 when the packages
 * are up to date, 1 when the repository cannot be read or a package could not
 * be updated.
 */
int
pkgcmd_upgrade_all(
	int dry_run,
	unsigned *changed)
{
	struct pkg_conf conf;
	int error;

	/* Nothing is changed yet. */
	*changed = 0;

	/* Files a package makes are readable by all, as the package says. */
	umask(022);

	/* The configuration of the system the base commands work on. */
	error = conf_init(&conf, su_package_root(NULL), NULL);
	if (error != 0)
		return 1;

	/* An update writes the system. */
	if (!dry_run) {
		error = conf_require_writer(&conf);
		if (error != 0)
			return 1;
	}

	/* Updates, or lists, the packages. */
	error = upgrade_all(&conf, dry_run, changed);
	if (error != 0)
		return 1;

	/* Succeeded: the packages are up to date. */
	return 0;
}

/*
 * Installs a package from a file, or packages by name from the repository.
 *
 * One operand that is a package file's name (see pkgcmd_is_local_file) is
 * installed from that file; any other operands are package names, which are
 * taken from the repository with what they need.  A file and a name are not
 * given together.
 */
static int
pkgcmd_install(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int local;
	int other;
	int i;
	int error;

	/* Reads -f and takes the operands. */
	error = pkgcmd_flags(argc, argv, "f", seen, &first);
	if (error != 0 || argc - first < 1)
		return pkgcmd_usage();
	conf->force = seen['f'];

	/* Sees whether the operands are files or names: each is one or the other. */
	local = pkgcmd_is_local_file(argv[first]);
	for (i = first + 1; i < argc; i++) {
		other = pkgcmd_is_local_file(argv[i]);
		if (other != local)
			return pkgcmd_usage();
	}

	/* A file is installed alone. */
	if (local) {
		if (argc - first != 1)
			return pkgcmd_usage();
		error = install_package(conf, argv[first]);
		if (error != 0)
			return error;

		/* Succeeded: the package is installed. */
		return 0;
	}

	/* The base system's parts are not packages. */
	for (i = first; i < argc; i++) {
		error = pkgcmd_reserved(argv[i], "install");
		if (error != 0)
			return pkgcmd_usage();
	}

	/* Names are taken from the repository. */
	error = repo_install(conf, argv + first, argc - first);
	if (error != 0)
		return error;

	/* Succeeded: the packages are installed. */
	return 0;
}

/* Removes an installed package. */
static int
pkgcmd_uninstall(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Reads -f and takes the one operand. */
	error = pkgcmd_flags(argc, argv, "f", seen, &first);
	if (error != 0 || argc - first != 1)
		return pkgcmd_usage();
	conf->force = seen['f'];

	/* The base system's parts are not packages. */
	error = pkgcmd_reserved(argv[first], "uninstall");
	if (error != 0)
		return pkgcmd_usage();

	/* Removes the package. */
	error = uninstall_package(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: the package is removed. */
	return 0;
}

/* Shows one installed package. */
static int
pkgcmd_info(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Reads -l and takes the one operand. */
	error = pkgcmd_flags(argc, argv, "l", seen, &first);
	if (error != 0 || argc - first != 1)
		return pkgcmd_usage();

	/* A part of the base system is shown from its record. */
	if (su_base_is_part(argv[first]))
		return su_base_info(conf->root, argv[first], seen['l']);

	/* Shows the package. */
	error = query_info(conf, argv[first], seen['l']);
	if (error != 0)
		return error;

	/* Succeeded: the package is shown. */
	return 0;
}

/* Tells which package a path belongs to. */
static int
pkgcmd_which(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Takes the one operand. */
	error = pkgcmd_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first != 1)
		return pkgcmd_usage();

	/* Looks the path up. */
	error = query_which(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: the path is found. */
	return 0;
}

/* Checks one installed package, or all of them. */
static int
pkgcmd_verify(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	const char *name;
	int first;
	int error;

	/* Takes at most one operand. */
	error = pkgcmd_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first > 1)
		return pkgcmd_usage();

	/* Without a name every package is checked. */
	name = NULL;
	if (argc - first == 1)
		name = argv[first];

	/* A part of the base system is checked against its record. */
	if (name != NULL && su_base_is_part(name))
		return su_base_verify(conf->root, name);

	/* Checks the package or packages. */
	error = query_verify(conf, name);
	if (error != 0)
		return error;

	/* Succeeded: nothing is wrong. */
	return 0;
}

/* Searches the repository for a word. */
static int
pkgcmd_search(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int error;

	/* Takes the one operand. */
	error = pkgcmd_flags(argc, argv, "", seen, &first);
	if (error != 0 || argc - first != 1)
		return pkgcmd_usage();

	/* Searches. */
	error = query_search(conf, argv[first]);
	if (error != 0)
		return error;

	/* Succeeded: something matched. */
	return 0;
}

/*
 * Upgrades one installed package to the repository's version, or to the
 * version in a package file (see pkgcmd_is_local_file).
 *
 * The package is named: sysinst's own upgrade, which has no package to name,
 * is another command (main.c) and never comes here.  -f takes a version that
 * needs a newer base system than this one.
 */
static int
pkgcmd_upgrade(
	struct pkg_conf *conf,
	int argc,
	char **argv)
{
	unsigned char seen[256];
	int first;
	int local;
	int error;

	/* Reads -f and takes the one operand. */
	error = pkgcmd_flags(argc, argv, "f", seen, &first);
	if (error != 0 || argc - first != 1)
		return pkgcmd_usage();
	conf->force = seen['f'];

	/* The base system's parts are upgraded by their own command. */
	error = pkgcmd_reserved(argv[first], "upgrade");
	if (error != 0)
		return pkgcmd_usage();

	/* Takes the version of a package file, or else the repository's. */
	local = pkgcmd_is_local_file(argv[first]);
	if (local) {
		error = upgrade_package_file(conf, argv[first]);
	} else {
		error = update_package(conf, argv[first]);
	}
	if (error != 0)
		return error;

	/* Succeeded: the package is up to date. */
	return 0;
}

/*
 * Refuses the name of a part of the base system where a package is wanted.
 *
 * The kernel and the root file system are upgraded as a whole by
 * "sysinst upgrade", and there is nothing of them to install or remove.  Says
 * so and returns 1 for such a name, else 0.
 */
static int
pkgcmd_reserved(
	const char *name,
	const char *command)
{
	int part;

	/* A package's name passes. */
	part = su_base_is_part(name);
	if (!part)
		return 0;

	/* Tells what to use instead. */
	fprintf(stderr, "sysinst: %s is a part of the base system, not a package; %s does not take it (see sysinst upgrade %s)\n", name, command, name);
	return 1;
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
pkgcmd_flags(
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
pkgcmd_usage(void)
{
	/* Writes the command forms. */
	sysinst_usage();

	/* A wrong command line exits with 2. */
	exit(2);
}

/*
 * Tells whether an install argument names a package file.
 *
 * An argument with a slash, or one that ends in .tar.gz or .tgz, is a file
 * (write ./name to name a file that has no such ending).  Any other
 * argument is a package of the repository, whatever files the current
 * directory has.
 */
static int
pkgcmd_is_local_file(
	const char *argument)
{
	const char *slash;
	size_t length;
	int difference;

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
