/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stand-in system and admin-process overrides for
 * tests/settings-welcome-timezone-host-test.sh, replacing the weak defaults in
 * tests/settings-host-stubs.c: when HOST_ADMIN is set in the environment the
 * desktop reports an administrator account and prints admin actions instead of
 * running them.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int host_process_marker;

unsigned
kl_system_capabilities(const struct kl_system *system)
{
	(void)system;
	if (getenv("HOST_ADMIN") != NULL)
		return KL_SYSTEM_HAS_ADMINISTER;
	return 0U;
}

int
kl_system_dispatch(struct kl_system *system, unsigned *changed)
{
	(void)system;
	if (changed != NULL)
		*changed = getenv("HOST_ADMIN") != NULL ? KL_SYSTEM_CHANGED_MACHINE : 0U;
	return 0;
}

uint32_t
kl_system_machine_serial(const struct kl_system *system, unsigned part)
{
	(void)system;
	if (getenv("HOST_ADMIN") != NULL &&
	    (part == KL_MACHINE_USERS || part == KL_MACHINE_TIME_ZONE))
		return 1U;
	return 0U;
}

int
kl_system_machine_time_zone(const struct kl_system *system, char *name, size_t size)
{
	const char *zone;

	(void)system;
	if (name == NULL || size == 0U)
		return EINVAL;
	if (getenv("HOST_ADMIN") == NULL) {
		name[0] = '\0';
		return ENOENT;
	}
	zone = getenv("HOST_TIMEZONE");
	if (zone == NULL)
		zone = "";
	if (strlen(zone) + 1U > size) {
		name[0] = '\0';
		return ERANGE;
	}
	(void)strcpy(name, zone);
	return 0;
}

size_t
kl_system_machine_users(const struct kl_system *system, struct kl_machine_user *list, size_t capacity)
{
	(void)system;
	if (getenv("HOST_ADMIN") != NULL && capacity >= 1U) {
		memset(&list[0], 0, sizeof(list[0]));
		(void)strcpy(list[0].name, "kei");
		(void)strcpy(list[0].full_name, "Kei");
		list[0].flags = KL_MACHINE_USER_PERSON | KL_MACHINE_USER_SELF | KL_MACHINE_USER_ADMIN;
		return 1U;
	}
	return 0U;
}

int
kl_process_start_admin(
	struct kl_app *app,
	struct kl_system *system,
	const struct kl_admin_options *options,
	struct kl_process **process)
{
	(void)app;
	(void)system;
	printf("HOST admin action=%s\n", options->action);
	*process = (struct kl_process *)&host_process_marker;
	return 0;
}

int
kl_process_write(struct kl_process *process, const void *bytes, size_t size, size_t *written)
{
	const char *text;
	size_t i;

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
