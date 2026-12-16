/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How long networkd waits between the automatic Wi-Fi attempts.
 *
 * A saved network whose key the access point refused (EACCES) is set aside
 * until its store changes, so the search goes on at its ordinary pace.  A
 * failure of the device or the air (anything but a refusal) leaves the key
 * unchecked, and the same attempt would fail again: each such failure
 * doubles the wait, from the ordinary pace up to a limit, and a join, a
 * change of the saved networks or a request of the person puts the pace
 * back.
 *
 * This part knows only the numbers, nothing of the radios or the sockets,
 * so the host tests run it alone.
 */

#ifndef KERN_NETWORKD_WIFI_BACKOFF_H
#define KERN_NETWORKD_WIFI_BACKOFF_H

/* The ordinary wait between two automatic attempts, and the longest wait a run of failures reaches (seconds). */
#define NETWORKD_WIFI_BACKOFF_BASE_SECONDS	5U
#define NETWORKD_WIFI_BACKOFF_MAX_SECONDS	300U

/*
 * The wait the next failed attempt will be followed by: the ordinary one
 * while no failure counts, then doubled by each failure.
 */
struct networkd_wifi_backoff {
	unsigned seconds;
};

/* Puts the pace back to the ordinary wait. */
void networkd_wifi_backoff_reset(struct networkd_wifi_backoff *backoff);

/*
 * Counts one failed attempt of errno value error and returns the seconds to
 * wait before the next one: the ordinary wait for a refused key (which is
 * set aside by itself) and the wait so far, then doubled for the next
 * time, for any other failure.
 */
unsigned networkd_wifi_backoff_failed(struct networkd_wifi_backoff *backoff, int error);

#endif
