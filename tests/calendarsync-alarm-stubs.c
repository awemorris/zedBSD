/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The desktop's calls of calendarsync's alarms, for the host tests that run
 * the daemon without a desktop: nothing is shown and the words stay English.
 */

#include <keiland/keiland_system.h>
#include <keiland/keiland_tr.h>
#include <wayland-client.h>

#include <errno.h>

int
wl_display_roundtrip(
	struct wl_display *display)
{
	(void)display;
	return -1;
}

int
kl_system_notify_lock(
	struct kl_system *system,
	const struct kl_notification *notification,
	const char *lock_text,
	uint32_t *request)
{
	(void)system;
	(void)notification;
	(void)lock_text;
	(void)request;
	return ENOTSUP;
}

const char *
kl_tr(
	const char *english)
{
	return english;
}

int
kl_tr_follow(
	struct kl_settings *settings,
	const char *domain,
	kl_tr_changed_fn changed,
	void *data)
{
	(void)settings;
	(void)domain;
	(void)changed;
	(void)data;
	return 0;
}
