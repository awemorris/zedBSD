/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pace of networkd's automatic Wi-Fi attempts (wifi-backoff.h).
 */

#include "userland/base/networkd/wifi-backoff.h"

#include <errno.h>

/*
 * Puts the pace back to the ordinary wait.
 */
void
networkd_wifi_backoff_reset(
	struct networkd_wifi_backoff *backoff)
{
	/* The ordinary wait, as if no attempt had failed. */
	backoff->seconds = NETWORKD_WIFI_BACKOFF_BASE_SECONDS;
}

/*
 * Counts one failed attempt and returns the wait before the next one.
 */
unsigned
networkd_wifi_backoff_failed(
	struct networkd_wifi_backoff *backoff,
	int error)
{
	unsigned wait;

	/* A key the network refused is set aside by the search itself: no failure of the device, so the ordinary pace. */
	if (error == EACCES) {
		networkd_wifi_backoff_reset(backoff);
		return NETWORKD_WIFI_BACKOFF_BASE_SECONDS;
	}

	/* A record that was never set starts from the ordinary wait. */
	if (backoff->seconds < NETWORKD_WIFI_BACKOFF_BASE_SECONDS)
		backoff->seconds = NETWORKD_WIFI_BACKOFF_BASE_SECONDS;

	/* This failure waits as long as the record says; the next one waits twice as long, up to the limit. */
	wait = backoff->seconds;
	if (backoff->seconds >= NETWORKD_WIFI_BACKOFF_MAX_SECONDS / 2U) {
		backoff->seconds = NETWORKD_WIFI_BACKOFF_MAX_SECONDS;
	} else {
		backoff->seconds = backoff->seconds * 2U;
	}
	if (wait > NETWORKD_WIFI_BACKOFF_MAX_SECONDS)
		wait = NETWORKD_WIFI_BACKOFF_MAX_SECONDS;
	return wait;
}
