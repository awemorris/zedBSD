/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD getty userland command.
 */

#include "userland/base/service/rcconf.h"

#include <uapi/console.h>

#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <termios.h>
#include <unistd.h>
#include <utmpx.h>

/* The most bytes of the kernel's line, with its NUL. */
#define GETTY_BANNER_MAX 160U

static void apply_key_swaps(const char *device, int descriptor);
static int login_failed_before(const char *device);
static void show_banner(void);
static void record_login_process(const char *device);

/*
 * Runs the getty command.
 */
int
main(
	int argc,
	char **argv)
{
	char path[96], hostname[256];
	struct termios attributes;
	int descriptor;
	int failed_before;
	char *login_arguments[] = {"login", NULL};

	/* Validates the command-line arguments. */
	if (argc != 2 || strchr(argv[1], '/') != NULL) {
		fprintf(stderr, "usage: getty device\n");

		/* Reports operation failure. */
		return 2;
	}

	/* Validates the command-line arguments. */
	if (snprintf(path, sizeof(path), "/dev/%s", argv[1]) >= (int)sizeof(path)) {
		fprintf(stderr, "getty: device name is too long\n");

		/* Reports operation failure. */
		return 2;
	}

	descriptor = open(path, O_RDWR | O_NOCTTY);

	/* Checks the file descriptor. */
	if (descriptor < 0) {
		fprintf(stderr, "getty: %s: %s\n", path, strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* The console takes its keys' swaps from the system's configuration. */
	apply_key_swaps(argv[1], descriptor);

	/* Handles a failed tcgetattr operation. */
	if (tcgetattr(descriptor, &attributes) == 0) {
		/*
		 * The speed of the line is the one it had at start-up, which
		 * the firmware and the terminal at the other end use, and
		 * getty leaves it as it is.
		 */
		attributes.c_iflag = BRKINT | ICRNL | IXON;
		attributes.c_oflag = OPOST | ONLCR;
		attributes.c_cflag = CREAD | CS8 | CLOCAL;

		/*
		 * A control character is shown as ^X, as on every other
		 * terminal of the system.  Echoed as it is, it would move
		 * the cursor, and erasing it would wipe the wrong place.
		 */
		attributes.c_lflag =
		    ECHO | ECHOE | ECHOK | ECHOCTL | ICANON | IEXTEN | ISIG;
		attributes.c_cc[VINTR] = 3;
		attributes.c_cc[VQUIT] = 28;
		attributes.c_cc[VERASE] = 127;
		attributes.c_cc[VKILL] = 21;
		attributes.c_cc[VEOF] = 4;
		attributes.c_cc[VMIN] = 1;
		attributes.c_cc[VTIME] = 0;
		(void)tcsetattr(descriptor, TCSAFLUSH, &attributes);
	}

	/* Handles a failed login tty operation. */
	if (login_tty(descriptor) != 0) {
		fprintf(stderr, "getty: cannot acquire %s: %s\n", path,
			strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* The accounting record left on the line tells whether this is a new login or another try. */
	failed_before = login_failed_before(argv[1]);
	record_login_process(path);

	/* Handles a failed gethostname operation. */
	if (gethostname(hostname, sizeof(hostname)) != 0)
		strcpy(hostname, "zedbsd");

	hostname[sizeof(hostname) - 1] = '\0';

	/* The system's name stands over a new login, and not again over each try after a wrong password. */
	if (!failed_before)
		show_banner();

	printf("\n");

	execv("/bin/login", login_arguments);

	fprintf(stderr, "getty: /bin/login: %s\n", strerror(errno));

	/* Reports operation failure. */
	return 1;
}

/*
 * Gives the text console the key swaps /etc/rc.conf names for getty_console.
 *
 * Only the getty of the console does this.  A configuration that cannot be
 * read leaves the value the console has, and no failure stops the login: an
 * older kernel does not know the request.
 */
static void
apply_key_swaps(
	const char *device,
	int descriptor)
{
	struct rcconf_model *model;
	uint32_t swaps;
	int differs;
	int status;
	int ctrl_caps;
	int alt_super;

	/* The other lines do not read a keyboard. */
	differs = strcmp(device, "console");
	if (differs != 0)
		return;

	/* The model is too large for the stack. */
	model = malloc(sizeof(*model));
	if (model == NULL)
		return;

	/* A configuration that cannot be read changes nothing. */
	status = rcconf_load_system(model);
	if (status != 0) {
		free(model);
		return;
	}

	/* A setting that is absent is off, so that removing it takes effect. */
	ctrl_caps = rcconf_setting_on(model, "getty_console", "swap_ctrl_caps", 0);
	alt_super = rcconf_setting_on(model, "getty_console", "swap_alt_super", 0);
	free(model);

	/* The bits the console is told. */
	swaps = 0;
	if (ctrl_caps)
		swaps |= KERN_CONSOLE_SWAP_CTRL_CAPS;
	if (alt_super)
		swaps |= KERN_CONSOLE_SWAP_ALT_SUPER;

	(void)ioctl(descriptor, KERN_CONSOLE_SET_KEY_SWAPS, &swaps);
}

/*
 * Reports whether the last login on the line ended without a session.
 *
 * getty leaves a LOGIN_PROCESS record on the line, and login turns it into a
 * session's and then into an ended one's.  The records do not outlive the
 * start of the system, so the first getty of a line finds none.
 */
static int
login_failed_before(
	const char *line)
{
	struct utmpx key;
	struct utmpx *found;
	int failed;

	/* Looks for a login or a session on the line. */
	memset(&key, 0, sizeof(key));
	strncpy(key.ut_line, line, sizeof(key.ut_line) - 1);
	setutxent();
	found = getutxline(&key);

	/* A login that never became a session. */
	failed = 0;
	if (found != NULL && found->ut_type == LOGIN_PROCESS)
		failed = 1;
	endutxent();

	/* Whether this getty follows such a login. */
	return failed;
}

/* Shows the line the kernel names the system with when it starts. */
static void
show_banner(
	void)
{
	char banner[GETTY_BANNER_MAX];
	size_t size;
	int error;

	/* A kernel that does not give the line leaves the prompt alone. */
	size = sizeof(banner);
	error = sysctlbyname("kern.banner", banner, &size, NULL, 0);
	if (error != 0)
		return;

	/* The line, under an empty one. */
	printf("\n%s\n", banner);
}

/* Supports the record login process operation. */
static void
record_login_process(
	const char *device)
{
	struct utmpx record;
	const char *line;

	line = strrchr(device, '/');

	memset(&record, 0, sizeof(record));
	record.ut_type = LOGIN_PROCESS;
	record.ut_pid = getpid();
	line = line != NULL ? line + 1 : device;
	strncpy(record.ut_line, line, sizeof(record.ut_line) - 1);
	strncpy(record.ut_id, line, sizeof(record.ut_id));
	(void)pututxline(&record);
}
