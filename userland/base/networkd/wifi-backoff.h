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
 * until its store changes, so the search goes on at its ordinary pace, as it
 * does for a network out of reach or one that did not answer in time.  Only
 * a failure of the device itself (EIO, ENXIO, ENODEV) leaves the key
 * unchecked and would fail again the same way: each such failure doubles the
 * wait, from the ordinary pace up to a limit, and a join, a change of the
 * saved networks or a request of the person puts the pace back.  The time
 * before which no attempt runs is kept as well (a route event must not
 * start one earlier).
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

/* Tells whether an errno value is a failure of the device itself (EIO, ENXIO, ENODEV). */
int networkd_wifi_backoff_is_device_failure(int error);

/*
 * Counts one failed attempt of errno value error and returns the seconds to
 * wait before the next one: the wait so far, then doubled for the next
 * time, for a failure of the device; the ordinary wait, with the pace put
 * back, for any other failure.
 */
unsigned networkd_wifi_backoff_failed(struct networkd_wifi_backoff *backoff, int error);

/*
 * Returns the time (microseconds) an attempt may start at: candidate, but
 * never before not_before (0 when nothing holds the attempts back).
 */
unsigned long long networkd_wifi_backoff_start(unsigned long long candidate, unsigned long long not_before);

#endif
