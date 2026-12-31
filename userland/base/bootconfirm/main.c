/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * bootconfirm: makes the settings saved in the start menu the usual ones once
 * a start with them reaches the login.
 *
 *   bootconfirm          what the service boot_confirm runs at every start
 *   bootconfirm -y       keep the saved settings now, without waiting
 *   bootconfirm -n [-f]  drop them
 *
 * The boot loader saves settings as zedtry.cfg on the volume of the
 * configuration, /boot/boot0, tries them once and marks that start with a
 * firmware variable.  This program moves them to zedbsd.cfg, keeping the one
 * before as zedbsd.bak, or removes them when they did not start the system.
 * At the end the service keeps a copy of zedbsd.cfg on the root partition, as
 * /boot/zedbsd.cfg (copy.c).
 */

#include "confirm.h"
#include "copy.h"
#include "login.h"

#include "bootloader/common/boot-files.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/sysctl.h>
#include <syslog.h>
#include <time.h>
#include <uapi/system.h>
#include <unistd.h>

/* The volume of the configuration, and the file the runs are serialized by. */
#define MAIN_VOLUME "/boot/boot0"
#define MAIN_LOCK "/run/bootconfirm.lock"

/* The directory of the root partition that keeps the copy of the usual file. */
#define MAIN_ROOT_BOOT "/boot"

/* The kernel's report of the login this start asked for and the volume it read. */
#define MAIN_LOGIN_SYSCTL "kern.boot.login"
#define MAIN_PARTITION_SYSCTL "kern.boot.config_partition"

/* What the messages say. */
#define MAIN_KEPT "the settings saved in the start menu are now the usual ones"
#define MAIN_DISCARDED "The settings saved before did not start zedBSD. The usual ones are used."
#define MAIN_UNKNOWN "cannot tell whether this start uses the saved settings; run bootconfirm -y to keep them"

/* What the command line asks for. */
struct main_options {
	int keep;
	int drop;
	int force;
};

static int main_options(int argument_count, char **arguments, struct main_options *options);
static void usage(void);
static int volume_is_of(const char *path, const char *type);
static int volume_open(struct confirm_volume *volume);
static int command_service(struct confirm_volume *volume);
static void root_copy(struct confirm_volume *volume, struct confirm_login *login);
static int command_keep(struct confirm_volume *volume);
static int command_drop(struct confirm_volume *volume, int force);
static int variable_read(unsigned char *value, size_t capacity, size_t *size);
static int boot_graphical(void);
static void elsewhere_log(void);
static void console_line(const char *text);
static int wait_for_login(void *context);
static int wait_never(void *context);
static long long now_milliseconds(void);

/*
 * Runs bootconfirm.
 */
int
main(
	int argc,
	char **argv)
{
	struct main_options options;
	struct confirm_volume volume;
	int parsed;
	int fat;
	int opened;
	int status;
	uid_t user;

	/* A command line that is not understood changes nothing. */
	parsed = main_options(argc, argv, &options);
	if (parsed != 0) {
		usage();
		return 2;
	}

	/* Only root may write the boot volume. */
	user = geteuid();
	if (user != 0) {
		fprintf(stderr, "bootconfirm: only root can do this\n");
		return 1;
	}

	openlog("bootconfirm", LOG_PID, LOG_DAEMON);

	/* A boot volume that is not FAT, or not there, holds nothing to confirm. */
	fat = volume_is_of(MAIN_VOLUME, "fat");
	if (!fat) {
		if (options.keep || options.drop) {
			fprintf(stderr, "bootconfirm: %s is not a FAT volume\n", MAIN_VOLUME);
			return 1;
		}
		syslog(LOG_INFO, "%s is not a FAT volume; nothing to do", MAIN_VOLUME);
		return 0;
	}

	/* Opens the volume and the lock. */
	opened = volume_open(&volume);
	if (opened != 0)
		return 1;

	/* Does what was asked. */
	if (options.keep)
		status = command_keep(&volume);
	else if (options.drop)
		status = command_drop(&volume, options.force);
	else
		status = command_service(&volume);

	(void)close(volume.lock);
	(void)close(volume.directory);

	/* Reports how the command went. */
	return status;
}

/* Reads the command line; returns 0 or EINVAL. */
static int
main_options(
	int argument_count,
	char **arguments,
	struct main_options *options)
{
	int option;

	/* Takes -y, -n and -f, and no operand. */
	memset(options, 0, sizeof(*options));
	for (;;) {
		option = getopt(argument_count, arguments, "ynf");
		if (option < 0)
			break;
		if (option == 'y')
			options->keep = 1;
		else if (option == 'n')
			options->drop = 1;
		else if (option == 'f')
			options->force = 1;
		else
			return EINVAL;
	}

	/* -f only goes with -n, and -y with neither. */
	if (optind != argument_count)
		return EINVAL;
	if (options->keep && (options->drop || options->force))
		return EINVAL;
	if (options->force && !options->drop)
		return EINVAL;

	/* Succeeded: the command line is understood. */
	return 0;
}

/* Writes how the program is used. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: bootconfirm [-y | -n [-f]]\n");
}

/* Reports whether the directory is on a volume of the file system type. */
static int
volume_is_of(
	const char *path,
	const char *type)
{
	struct statvfs volume;
	int asked;
	int difference;

	/* Asks which kind of volume holds the directory. */
	asked = statvfs(path, &volume);
	if (asked != 0)
		return 0;

	/* The kernel names a volume by its file system driver, "fat" or "ufs". */
	volume.f_basetype[sizeof(volume.f_basetype) - 1U] = '\0';
	difference = strcmp(volume.f_basetype, type);
	if (difference != 0)
		return 0;

	/* The directory is on a volume of that type. */
	return 1;
}

/* Opens the volume's directory and the lock file. */
static int
volume_open(
	struct confirm_volume *volume)
{
	int error;

	/* The files are reached through the directory. */
	volume->directory = open(MAIN_VOLUME, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (volume->directory < 0) {
		error = errno;
		syslog(LOG_ERR, "%s: %s", MAIN_VOLUME, strerror(error));
		fprintf(stderr, "bootconfirm: %s: %s\n", MAIN_VOLUME, strerror(error));
		return -1;
	}

	/* The lock keeps a command and the service from stepping at once. */
	volume->lock = open(MAIN_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (volume->lock < 0) {
		error = errno;
		syslog(LOG_ERR, "%s: %s", MAIN_LOCK, strerror(error));
		fprintf(stderr, "bootconfirm: %s: %s\n", MAIN_LOCK, strerror(error));
		(void)close(volume->directory);
		return -1;
	}

	/* Succeeded: the caller closes both descriptors. */
	return 0;
}

/* Waits for the login as long as it takes, then confirms or drops the trial. */
static int
command_service(
	struct confirm_volume *volume)
{
	static struct confirm_state state;
	struct confirm_login login;
	unsigned char value[ZBL_BOOT_TRY_SIZE];
	enum confirm_trial booted;
	enum confirm_end end;
	size_t size;
	int variable_error;
	int elsewhere;
	int graphical;
	int booted_trial;
	int error;

	/* Finds out whether this start used the trial; a failure to read shows later. */
	(void)confirm_state_read(volume, &state);
	variable_error = variable_read(value, sizeof(value), &size);
	booted = confirm_trial_booted(&state, variable_error, value, size);
	elsewhere = confirm_trial_elsewhere(&state, variable_error, value, size);
	if (elsewhere)
		elsewhere_log();

	/* The boot parameters say which login to wait for. */
	graphical = boot_graphical();
	confirm_login_start(&login, graphical);

	/* A start whose kind is unknown only finishes what was already confirmed. */
	booted_trial = 0;
	if (booted == CONFIRM_TRIAL_YES)
		booted_trial = 1;
	if (booted == CONFIRM_TRIAL_UNKNOWN)
		error = confirm_run(volume, 1, wait_never, NULL, &end);
	else
		error = confirm_run(volume, booted_trial, wait_for_login, &login, &end);
	if (error != 0)
		return 1;

	/* Says what came of it. */
	switch (end) {
	case CONFIRM_KEPT:
		syslog(LOG_NOTICE, "%s", MAIN_KEPT);
		break;
	case CONFIRM_DISCARDED:
		syslog(LOG_WARNING, "%s", MAIN_DISCARDED);
		if (!graphical)
			console_line(MAIN_DISCARDED);
		break;
	case CONFIRM_WAITS:
		syslog(LOG_WARNING, "%s", MAIN_UNKNOWN);
		break;
	case CONFIRM_STOPPED:
		return 1;
	default:
		break;
	}

	/* A save that is still waiting is not copied; anything else may be. */
	if (end != CONFIRM_WAITS)
		root_copy(volume, &login);

	/* Succeeded: nothing is left that this run should do. */
	return 0;
}

/*
 * Keeps the copy on the root partition.  Only a /boot that is on the UFS root
 * is written, not an overlay or a FAT one, and a failure is only logged.
 */
static void
root_copy(
	struct confirm_volume *volume,
	struct confirm_login *login)
{
	int directory;
	int ufs;
	int error;

	/* Looks at which file system holds /boot. */
	ufs = volume_is_of(MAIN_ROOT_BOOT, "ufs");
	if (!ufs)
		return;

	/* The copy is reached through the directory. */
	directory = open(MAIN_ROOT_BOOT, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory < 0) {
		error = errno;
		syslog(LOG_WARNING, "%s: %s", MAIN_ROOT_BOOT, strerror(error));
		return;
	}

	/* Copies the usual file when the copy differs; what fails is logged there. */
	(void)copy_run(volume, directory, wait_for_login, login);
	(void)close(directory);
}

/* Keeps the saved settings without waiting for the login. */
static int
command_keep(
	struct confirm_volume *volume)
{
	enum zbl_boot_file_state trial;
	enum confirm_end end;
	int error;

	/* Confirms what is there, if it is valid. */
	error = confirm_keep(volume, &end, &trial);
	if (error != 0) {
		fprintf(stderr, "bootconfirm: %s\n", strerror(error));
		return 1;
	}

	/* Without valid saved settings nothing was changed. */
	if (trial == ZBL_BOOT_FILE_ABSENT) {
		fprintf(stderr, "bootconfirm: there are no saved settings (%s) to keep\n", ZBL_BOOT_NAME_TRIAL);
		return 1;
	}
	if (trial == ZBL_BOOT_FILE_REJECTED) {
		fprintf(stderr, "bootconfirm: %s is not a valid configuration; nothing was changed\n", ZBL_BOOT_NAME_TRIAL);
		return 1;
	}
	if (trial == ZBL_BOOT_FILE_UNREADABLE) {
		fprintf(stderr, "bootconfirm: %s cannot be read; nothing was changed\n", ZBL_BOOT_NAME_TRIAL);
		return 1;
	}
	if (end == CONFIRM_STOPPED) {
		fprintf(stderr, "bootconfirm: a file on %s cannot be read; see the system log\n", MAIN_VOLUME);
		return 1;
	}

	syslog(LOG_NOTICE, "%s", MAIN_KEPT);
	printf("bootconfirm: %s\n", MAIN_KEPT);

	/* Succeeded: the saved settings are the usual ones. */
	return 0;
}

/* Drops the saved settings, refusing when that could lose a confirmation. */
static int
command_drop(
	struct confirm_volume *volume,
	int force)
{
	static struct confirm_state state;
	enum confirm_drop_end end;
	int error;

	/* Removes the mark and the trial, or says why not. */
	error = confirm_drop(volume, force, &state, &end);
	if (error != 0) {
		fprintf(stderr, "bootconfirm: %s\n", strerror(error));
		return 1;
	}

	/* Says what came of it. */
	switch (end) {
	case CONFIRM_DROP_NONE:
		printf("bootconfirm: there are no saved settings to drop\n");
		break;
	case CONFIRM_DROP_REFUSED:
		(void)fwrite(state.zedbsd.text, 1U, state.zedbsd.size, stdout);
		(void)fflush(stdout);
		fprintf(stderr, "bootconfirm: the saved settings may already be confirmed and %s half written; its text, when it can be read, is shown above\n", ZBL_BOOT_NAME_ZEDBSD);
		fprintf(stderr, "bootconfirm: use bootconfirm -n -f to drop them anyway\n");
		return 1;
	case CONFIRM_DROP_BROKEN:
		fprintf(stderr, "bootconfirm: %s cannot be read or is not valid, so the saved settings are kept\n", ZBL_BOOT_NAME_ZEDBSD);
		return 1;
	default:
		syslog(LOG_NOTICE, "the saved settings were dropped");
		printf("bootconfirm: the saved settings were dropped\n");
		break;
	}

	/* Succeeded: the usual settings are used from now on. */
	return 0;
}

/*
 * Reads the variable that marks a trial start into value.  Returns 0 with its
 * size, ENOENT when there is none, ERANGE when it is longer than capacity, and
 * any other error when it cannot be told.
 */
static int
variable_read(
	unsigned char *value,
	size_t capacity,
	size_t *size)
{
	struct system_firmware_variable variable;
	int descriptor;
	int status;
	int error;

	/* Nothing is known until the kernel answers. */
	*size = 0;
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);

	/* A missing device must not read as a missing variable. */
	if (descriptor < 0)
		return ENODEV;

	/* Asks the kernel for the variable. */
	memset(&variable, 0, sizeof(variable));
	variable.version = KERN_SYSTEM_FIRMWARE_VARIABLE_VERSION;
	variable.value = (uintptr_t)value;
	variable.value_size = (uint32_t)capacity;
	(void)snprintf(variable.space, sizeof(variable.space), "%s", ZBL_BOOT_TRY_SPACE);
	(void)snprintf(variable.name, sizeof(variable.name), "%s", ZBL_BOOT_TRY_VARIABLE);
	status = ioctl(descriptor, KERN_SYSTEM_FIRMWARE_VARIABLE_GET, &variable);
	error = 0;
	if (status < 0)
		error = errno;
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded: value holds size bytes of the variable. */
	*size = variable.value_size;
	return 0;
}

/* Reports whether this start asked for the graphical login. */
static int
boot_graphical(
	void)
{
	char value[32];
	size_t size;
	int error;
	int difference;

	/* Asks the kernel for the login= boot parameter. */
	memset(value, 0, sizeof(value));
	size = sizeof(value) - 1U;
	error = sysctlbyname(MAIN_LOGIN_SYSCTL, value, &size, NULL, 0);
	if (error != 0)
		return 0;

	/* Only login=graphical asks for it, as sessiond reads it. */
	difference = strcmp(value, "graphical");
	if (difference != 0)
		return 0;

	/* Succeeded: the boot parameters ask for the graphical login. */
	return 1;
}

/* Says that the loader may have read another volume than the one looked at. */
static void
elsewhere_log(
	void)
{
	char partition[128];
	size_t size;
	int error;

	/* The kernel says which partition the configuration was read from. */
	memset(partition, 0, sizeof(partition));
	size = sizeof(partition) - 1U;
	error = sysctlbyname(MAIN_PARTITION_SYSCTL, partition, &size, NULL, 0);
	if (error != 0)
		(void)snprintf(partition, sizeof(partition), "unknown");

	syslog(LOG_WARNING, "the boot loader may have used another volume than %s (%s=%s)", MAIN_VOLUME, MAIN_PARTITION_SYSCTL, partition);
}

/* Writes one line on the console, where a console login would see it. */
static void
console_line(
	const char *text)
{
	int descriptor;

	/* Opens the console without taking it as the controlling terminal. */
	descriptor = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (descriptor < 0)
		return;

	(void)dprintf(descriptor, "%s\n", text);
	(void)close(descriptor);
}

/* Waits a second and asks whether this start has come to the login. */
static int
wait_for_login(
	void *context)
{
	long long now;
	int reached;

	/* The login is looked for once a second, with no end to the wait. */
	(void)sleep(1);
	now = now_milliseconds();
	reached = confirm_login_reached(context, now);

	/* Reports 1 once the login is reached, 0 to be asked again. */
	return reached;
}

/* Answers that whether this start used the trial cannot be told. */
static int
wait_never(
	void *context)
{
	(void)context;
	return -1;
}

/* The time of a clock that only runs forward, in milliseconds. */
static long long
now_milliseconds(
	void)
{
	struct timespec now;
	long long milliseconds;
	int error;

	/* Reads the clock that starts at the boot. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	/* Converts it to milliseconds. */
	milliseconds = (long long)now.tv_sec * 1000;
	milliseconds += now.tv_nsec / 1000000;

	/* Succeeded: the time since the boot. */
	return milliseconds;
}
