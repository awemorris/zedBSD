/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stand-in system of the Welcome's time zone host test
 * (tests/settings-welcome-timezone-host-test.sh), on top of the host
 * renderer's own (plan/ws089/tests/host-kl-system.c with the calls below
 * renamed host_ws089_*): with HOST_ADMIN in the environment the desktop
 * administers the accounts and the user is an administrator, and the admin
 * action the page starts is printed instead of run.  Without it the user is
 * not an administrator.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned host_576_capabilities(const struct kl_system *system);
size_t host_ws089_machine_users(const struct kl_system *system, struct kl_machine_user *list, size_t capacity);
uint32_t host_ws089_machine_serial(const struct kl_system *system, unsigned part);
int host_ws089_dispatch(struct kl_system *system, unsigned *changed);

/* The one process the stand-in starts: only its address matters. */
static int host_process_marker;

/* The answer the stand-in action gives when it is read: an account-admin's "ok" once. */
static int host_answer_read;

unsigned
kl_system_capabilities(const struct kl_system *system)
{
	unsigned caps;

	/* What the Welcome's host test already had, and the account administration for an administrator. */
	caps = host_576_capabilities(system);
	if (getenv("HOST_ADMIN") != NULL)
		caps |= KL_SYSTEM_HAS_ADMINISTER;
	return caps;
}

int
kl_system_dispatch(struct kl_system *system, unsigned *changed)
{
	int status;

	/* The renderer's own answer, then the machine's parts changed when the users are the stand-in's. */
	status = host_ws089_dispatch(system, changed);
	if (getenv("HOST_ADMIN") != NULL && changed != NULL)
		*changed |= KL_SYSTEM_CHANGED_MACHINE;
	return status;
}

uint32_t
kl_system_machine_serial(const struct kl_system *system, unsigned part)
{
	/* The users are read at once for an administrator, so that the card finds out who the user is. */
	if (getenv("HOST_ADMIN") != NULL && part == KL_MACHINE_USERS)
		return 1U;
	return host_ws089_machine_serial(system, part);
}

size_t
kl_system_machine_users(const struct kl_system *system, struct kl_machine_user *list, size_t capacity)
{
	/* One account, the user's own, an administrator. */
	if (getenv("HOST_ADMIN") != NULL && capacity >= 1U) {
		memset(&list[0], 0, sizeof(list[0]));
		(void)strcpy(list[0].name, "kei");
		(void)strcpy(list[0].full_name, "Kei");
		list[0].flags = KL_MACHINE_USER_PERSON | KL_MACHINE_USER_SELF | KL_MACHINE_USER_ADMIN;
		return 1U;
	}
	return host_ws089_machine_users(system, list, capacity);
}

int
kl_process_start_admin(struct kl_app *app, struct kl_system *system, const struct kl_admin_options *options, struct kl_process **process)
{
	(void)app;
	(void)system;
	printf("HOST admin action=%s\n", options->action);
	host_answer_read = 0;
	*process = (struct kl_process *)&host_process_marker;
	return 0;
}

int
kl_process_write(struct kl_process *process, const void *bytes, size_t size, size_t *written)
{
	const char *text;
	size_t i;

	/* The request, line ends shown as "|". */
	(void)process;
	text = (const char *)bytes;
	printf("HOST admin request=");
	for (i = 0; i < size; i++) {
		if (text[i] == '\n')
			putchar('|');
		else
			putchar(text[i]);
	}
	printf("\n");
	*written = size;
	return 0;
}

int
kl_process_close_input(struct kl_process *process)
{
	(void)process;
	return 0;
}

int
kl_process_read_line(struct kl_process *process, unsigned stream, char *line, size_t size)
{
	(void)process;
	(void)stream;
	(void)line;
	(void)size;
	return 0;
}

unsigned
kl_process_exit(const struct kl_process *process, int *code)
{
	(void)process;
	*code = 0;
	return KL_PROCESS_RUNNING;
}

void
kl_process_close(struct kl_process *process)
{
	(void)process;
}

int
kl_process_start(struct kl_app *app, const struct kl_process_options *options, struct kl_process **process)
{
	(void)app;
	(void)options;
	(void)process;
	return ENOTSUP;
}

int
kl_system_power_action(struct kl_system *system, unsigned action, uint32_t *request)
{
	(void)system;
	(void)action;
	(void)request;
	return ENOTSUP;
}
