/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sysinst: system upgrade and package management CLI for zedBSD.
 */

#include "report.h"
#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

int
su_become_root(void)
{
	if (geteuid() != 0) {
		fprintf(stderr, "sysinst: must run as root\n");
		return EPERM;
	}
	if (setresgid(0, 0, 0) != 0 || setresuid(0, 0, 0) != 0)
		return errno;
	umask(022);
	signal(SIGPIPE, SIG_IGN);
	return 0;
}

/*
 * Takes the lock that keeps two sysinst commands from changing the system at
 * once.  Returns the descriptor that holds it (it is kept to the end of the
 * command), -1 when another sysinst holds it, or -2 when it cannot be taken.
 */
int
su_take_lock(void)
{
	int root_fd;
	int fd;
	int error;

	/* Opens the base system's root and the place of the lock. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return -2;
	(void)mkdirat(root_fd, "run", 0755);
	fd = openat(root_fd, SYSINST_LOCK_REL, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
	close(root_fd);
	if (fd < 0)
		return -2;

	/* Takes it, or finds that another command has it. */
	error = flock(fd, LOCK_EX | LOCK_NB);
	if (error != 0) {
		error = errno;
		close(fd);
		if (error == EWOULDBLOCK)
			return -1;
		return -2;
	}

	/* Succeeded: the lock is held while fd is open. */
	return fd;
}

static int
su_cmd_resume(void)
{
	int root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	int err;

	if (root_fd < 0)
		return 1;
	err = su_switch_resume(root_fd, "var/db/sysinst/work/journal");
	close(root_fd);
	if (err != 0) {
		fprintf(stderr, "sysinst: resume failed: %s\n", strerror(err));
		return 1;
	}
	return 0;
}

static int
su_cmd_kernel(const char *sub)
{
	int status;

	/* Going back to the previous kernel. */
	if (sub != NULL && strcmp(sub, "previous") == 0) {
		status = su_kernel_previous();
		return status;
	}

	/* The kernels are shown. */
	status = su_kernel_status();
	return status;
}

/*
 * What the options before a command said.
 *
 * -r, -c and -m come before the command and are read once; a command that works
 * only on the running system refuses -r and -c.
 */
struct su_options {
	/* The root given with -r, or NULL. */
	const char *root;

	/* The settings file given with -c, or NULL. */
	const char *settings;

	/* Set by -m: the lines that other programs read are written. */
	int machine;
};

static int su_read_options(int argc, char **argv, struct su_options *options, int *first);
static int su_refuse_options(const char *command, const struct su_options *options);
static int su_refuse_environment(const char *command);
static int su_start_writer(int *lock_fd);
static int su_start_package_lock(const struct su_options *options, int *lock_fd);
static int su_main_update(const struct su_options *options, int argc, char **argv);
static int su_main_list(const struct su_options *options, int argc, char **argv);
static int su_main_upgrade(const struct su_options *options, int argc, char **argv);
static int su_main_clean(const struct su_options *options, int argc);
static int su_main_resume(const struct su_options *options, int argc, char **argv);
static int su_main_kernel(const struct su_options *options, int argc, char **argv);
static int su_main_package(const struct su_options *options, int argc, char **argv);
static int su_main_after(const struct su_options *options, int argc, char **argv);
static int su_inherit_lock(int *lock_fd);

int
main(int argc, char **argv)
{
	struct su_options options;
	const char *command;
	int first;
	int error;

	/* Reads -r, -c and -m, which come before the command. */
	error = su_read_options(argc, argv, &options, &first);
	if (error != 0) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* The form of what is written is chosen before anything is. */
	report_set_machine(options.machine);

	/* A command is required. */
	if (first >= argc) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	command = argv[first];

	/* prune-moved takes its own -r, after the command, and the administrator and the lock itself. */
	if (strcmp(command, "prune-moved") == 0) {
		if (su_refuse_options(command, &options) != 0)
			return SU_EXIT_USAGE;
		return su_prune_main(argc - first, argv + first);
	}

	/* The commands of the base system and the ones that look at both. */
	if (strcmp(command, "update") == 0)
		return su_main_update(&options, argc - first, argv + first);
	if (strcmp(command, "list") == 0)
		return su_main_list(&options, argc - first, argv + first);
	if (strcmp(command, "upgrade") == 0)
		return su_main_upgrade(&options, argc - first, argv + first);
	if (strcmp(command, "clean") == 0)
		return su_main_clean(&options, argc - first);
	if (strcmp(command, "resume") == 0)
		return su_main_resume(&options, argc - first, argv + first);
	if (strcmp(command, "kernel") == 0)
		return su_main_kernel(&options, argc - first, argv + first);
	if (strcmp(command, "__after-rootfs") == 0)
		return su_main_after(&options, argc - first, argv + first);

	/* Any other command is a package command, or is not a command. */
	if (!pkgcmd_is_command(command)) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	return su_main_package(&options, argc - first, argv + first);
}

/*
 * Reads the options that come before the command: -r ROOT and -c CONF, apart
 * or joined to their values, and -m, up to a "--" or the first word that is not
 * an option.  first is the index of the command.  Returns EINVAL for another
 * option or an option without its value.
 */
static int
su_read_options(
	int argc,
	char **argv,
	struct su_options *options,
	int *first)
{
	int i;

	/* Nothing was given yet. */
	options->root = NULL;
	options->settings = NULL;
	options->machine = 0;

	/* Each argument that starts with a dash. */
	i = 1;
	while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-m") == 0) {
			options->machine = 1;
			i++;
			continue;
		}
		if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "-c") == 0) {
			if (i + 1 >= argc)
				return EINVAL;
			if (argv[i][1] == 'r')
				options->root = argv[i + 1];
			else
				options->settings = argv[i + 1];
			i += 2;
			continue;
		}
		if (argv[i][1] == 'r') {
			options->root = argv[i] + 2;
			i++;
			continue;
		}
		if (argv[i][1] == 'c') {
			options->settings = argv[i] + 2;
			i++;
			continue;
		}
		return EINVAL;
	}

	/* The command comes next. */
	*first = i;

	/* Succeeded: the options are read. */
	return 0;
}

/*
 * Refuses -r and -c for a command that works on the running system alone.
 * Says so and returns EINVAL when either was given.
 */
static int
su_refuse_options(
	const char *command,
	const struct su_options *options)
{
	/* The running system has no other root, and its settings are its own. */
	if (options->root != NULL || options->settings != NULL) {
		fprintf(stderr, "sysinst: %s works on the running system and takes no -r or -c\n", command);
		return EINVAL;
	}

	/* Succeeded: no option is in the way. */
	return 0;
}

/*
 * Refuses PKG_ROOT in the environment for a command of the base system: the
 * base system and the packages are not put under different roots.  Says so
 * and returns EINVAL when it is set.
 */
static int
su_refuse_environment(
	const char *command)
{
	const char *environment;

	/* The variable names a root for the packages only. */
	environment = getenv("PKG_ROOT");
	if (environment != NULL && environment[0] != '\0') {
		fprintf(stderr, "sysinst: %s works on the running system and takes no PKG_ROOT\n", command);
		return EINVAL;
	}

	/* Succeeded: the environment is clean. */
	return 0;
}

/*
 * Makes the process the administrator and takes the lock, for a command of the
 * base system that changes it.  Returns 0 with the lock descriptor, or the
 * exit value of the command (1 or 4) after saying why.
 */
static int
su_start_writer(
	int *lock_fd)
{
	int error;

	/* The administrator. */
	error = su_become_root();
	if (error != 0)
		return SU_EXIT_FAIL;

	/* The lock. */
	*lock_fd = su_take_lock();
	if (*lock_fd == -1) {
		fprintf(stderr, "sysinst: another instance is running\n");
		return SU_EXIT_BUSY;
	}
	if (*lock_fd < 0) {
		fprintf(stderr, "sysinst: the lock could not be taken: %s\n", strerror(errno));
		return SU_EXIT_FAIL;
	}

	/* Succeeded: the command may go on. */
	return 0;
}

/*
 * Takes the lock for a package command that changes the running system, or
 * that writes the INDEX where an administrator keeps it.
 *
 * Nothing is taken for a root named with -r or PKG_ROOT (the caller is its
 * only writer), and nothing for a user other than root, who is refused later.
 * Returns 0 (the descriptor is -1 when nothing was taken), or 4 when another
 * sysinst has the lock, or 1.
 */
static int
su_start_package_lock(
	const struct su_options *options,
	int *lock_fd)
{
	/* No lock was taken yet. */
	*lock_fd = -1;

	/* A named root, or a user who may not write the system. */
	if (su_root_given(options->root))
		return 0;
	if (geteuid() != 0)
		return 0;

	/* The lock. */
	*lock_fd = su_take_lock();
	if (*lock_fd == -1) {
		fprintf(stderr, "sysinst: another instance is running\n");
		return SU_EXIT_BUSY;
	}
	if (*lock_fd < 0) {
		fprintf(stderr, "sysinst: the lock could not be taken: %s\n", strerror(errno));
		return SU_EXIT_FAIL;
	}

	/* Succeeded: the lock is held. */
	return 0;
}

/* update: fetches the releases and the INDEX. */
static int
su_main_update(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;

	/* No option or operand, and no root of the packages. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* Fetches. */
	status = su_cmd_update();
	close(lock_fd);
	return status;
}

/* list [-u]: the base system and the packages. */
static int
su_main_list(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int sync;
	int lock_fd;
	int status;

	/* Only -u is an option, and there is no operand. */
	sync = 0;
	if (argc == 2 && strcmp(argv[1], "-u") == 0) {
		sync = 1;
	} else if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* An administrator's synchronisation writes the cache: the lock. */
	lock_fd = -1;
	if (sync) {
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
	}

	/* Lists. */
	status = su_cmd_list(options->root, options->settings, sync);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}

/*
 * upgrade: the base system, or one package.
 *
 *   upgrade [kernel|rootfs] [-p [VERSION]] [-f] [-n]
 *   upgrade [-f] NAME
 *
 * The operand may come before the options or after them; the word after -p
 * is its version unless it starts with a dash, so a name that follows -p
 * directly is read as a version.
 */
static int
su_main_upgrade(
	const struct su_options *options,
	int argc,
	char **argv)
{
	const char *operand;
	const char *version;
	char *package_argv[4];
	struct su_upgrade request;
	int prereleases;
	int force;
	int dry_run;
	int lock_fd;
	int status;
	int count;
	int i;

	/* Reads the options and the operand. */
	operand = NULL;
	version = NULL;
	prereleases = 0;
	force = 0;
	dry_run = 0;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-p") == 0) {
			prereleases = 1;
			if (i + 1 < argc && argv[i + 1][0] != '-') {
				i++;
				version = argv[i];
			}
		} else if (strcmp(argv[i], "-f") == 0) {
			force = 1;
		} else if (strcmp(argv[i], "-n") == 0) {
			dry_run = 1;
		} else if (argv[i][0] == '-' || operand != NULL) {
			sysinst_usage();
			return SU_EXIT_USAGE;
		} else {
			operand = argv[i];
		}
	}

	/* A package: only -f, and under any root. */
	if (operand != NULL && !su_base_is_part(operand)) {
		if (prereleases || dry_run) {
			fprintf(stderr, "sysinst: upgrade of a package takes no -p or -n\n");
			return SU_EXIT_USAGE;
		}
		count = 0;
		package_argv[count++] = argv[0];
		if (force)
			package_argv[count++] = (char *)"-f";
		package_argv[count++] = (char *)operand;
		package_argv[count] = NULL;
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
		status = pkgcmd_run(su_package_root(options->root), options->settings, count, package_argv);
		if (lock_fd >= 0)
			close(lock_fd);
		return status;
	}

	/* The base system: the running system alone. */
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* Upgrades: one part of the base system, or both and then the packages. */
	request.part = operand;
	request.nightly = prereleases;
	request.version = version;
	request.force = force;
	request.dry_run = dry_run;
	request.lock_fd = lock_fd;
	status = su_base_upgrade(&request);
	close(lock_fd);
	return status;
}

/*
 * __after-rootfs: the last steps of an upgrade, which the sysinst that put
 * the root file system in place starts as this one (the one the upgrade
 * brought), with the lock held across the start.  It is not for people and is
 * not in the usage.
 *
 *   __after-rootfs [-a] [-e]
 *
 * -a upgrades the packages too, and -e says that a step after the root file
 * system failed.  It answers 2 when it cannot take the lock over, so that the
 * program that started it goes on by itself.
 *
 * It writes the lines for a program unless the program that started it says, in
 * the environment, that it writes sentences: an older sysinst says nothing,
 * and another program may be reading the output.
 */
static int
su_main_after(
	const struct su_options *options,
	int argc,
	char **argv)
{
	const char *environment;
	int packages;
	int failed;
	int difference;
	int machine;
	int lock_fd;
	int status;
	int error;
	int i;

	/* Reads the options. */
	packages = 0;
	failed = 0;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-a") == 0) {
			packages = 1;
		} else if (strcmp(argv[i], "-e") == 0) {
			failed = 1;
		} else {
			return SU_EXIT_USAGE;
		}
	}

	/* The form the program that started this one writes in. */
	machine = 1;
	environment = getenv(REPORT_ENVIRONMENT);
	if (environment != NULL) {
		difference = strcmp(environment, REPORT_ENVIRONMENT_PERSON);
		if (difference == 0)
			machine = 0;
	}
	report_set_machine(machine);

	/* The running system alone. */
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator, and the lock that the program that started this one holds. */
	error = su_become_root();
	if (error != 0)
		return SU_EXIT_USAGE;
	error = su_inherit_lock(&lock_fd);
	if (error != 0)
		return SU_EXIT_USAGE;

	/* The end of the upgrade. */
	status = su_base_after(1, packages, 1, failed);
	close(lock_fd);

	/* Reports how the upgrade ended. */
	return status;
}

/*
 * Takes over the lock that the program which started this one holds: the
 * descriptor is named in SYSINST_LOCK_FD, and has to be the lock file of the
 * base system, locked.  Returns 0 with the descriptor, or EINVAL.
 */
static int
su_inherit_lock(
	int *lock_fd)
{
	struct stat held;
	struct stat file;
	const char *text;
	char *end;
	long number;
	int root_fd;
	int error;

	/* The descriptor's number. */
	text = getenv("SYSINST_LOCK_FD");
	if (text == NULL || text[0] == '\0')
		return EINVAL;
	number = strtol(text, &end, 10);
	if (*end != '\0' || number < 3 || number > 1023)
		return EINVAL;

	/* It is a file, the lock file. */
	error = fstat((int)number, &held);
	if (error != 0 || !S_ISREG(held.st_mode))
		return EINVAL;
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return EINVAL;
	error = fstatat(root_fd, SYSINST_LOCK_REL, &file, 0);
	close(root_fd);
	if (error != 0 || file.st_dev != held.st_dev || file.st_ino != held.st_ino)
		return EINVAL;

	/* It is locked, by this open file description (the lock is taken again, which a holder may). */
	error = flock((int)number, LOCK_EX | LOCK_NB);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the lock is this process's. */
	*lock_fd = (int)number;
	return 0;
}

/* clean: removes what was downloaded. */
static int
su_main_clean(
	const struct su_options *options,
	int argc)
{
	int lock_fd;
	int status;

	/* No option or operand. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* The lock, when the running system is the one cleaned. */
	status = su_start_package_lock(options, &lock_fd);
	if (status != 0)
		return status;

	/* Cleans. */
	status = su_cmd_clean(options->root, options->settings);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}

/* resume: finishes an interrupted upgrade. */
static int
su_main_resume(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;

	/* No option or operand, and the running system alone. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* Resumes. */
	status = su_cmd_resume();
	close(lock_fd);
	return status;
}

/* kernel status|previous: shows the kernels, or goes back to the previous one. */
static int
su_main_kernel(
	const struct su_options *options,
	int argc,
	char **argv)
{
	const char *sub;
	int lock_fd;
	int status;

	/* The running system alone. */
	if (argc > 2) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* Without a word, the kernels are shown. */
	sub = "status";
	if (argc == 2)
		sub = argv[1];

	/* Anyone may look, and nothing is locked. */
	if (strcmp(sub, "status") == 0)
		return su_cmd_kernel("status");

	/* Going back to the previous kernel changes the system. */
	if (strcmp(sub, "previous") == 0) {
		status = su_start_writer(&lock_fd);
		if (status != 0)
			return status;
		status = su_cmd_kernel("previous");
		close(lock_fd);
		return status;
	}

	/* Any other word is no command. */
	sysinst_usage();
	return SU_EXIT_USAGE;
}

/*
 * A package command: install, uninstall, search, info, which, verify.
 *
 * pkgcmd checks the rest of the command line.  The lock is taken for what
 * changes the running system, and for the search of an administrator, which
 * keeps the INDEX it fetches.
 */
static int
su_main_package(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;
	int locks;

	/* Which commands write to the running system, or to the cache an administrator keeps. */
	locks = 0;
	if (strcmp(argv[0], "install") == 0 || strcmp(argv[0], "uninstall") == 0 || strcmp(argv[0], "search") == 0)
		locks = 1;

	/* Takes the lock. */
	lock_fd = -1;
	if (locks) {
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
	}

	/* Runs the command. */
	status = pkgcmd_run(su_package_root(options->root), options->settings, argc, argv);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}
