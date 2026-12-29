/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Persists and restores networkd's runtime Wi-Fi policy intent across daemon
 * restarts.
 *
 * Only non-secret intent is recorded under /run/networkd/wifi-state: whether
 * Wi-Fi is enabled, which account owns the policy, whether automatic joining
 * is paused because the user left Wi-Fi enabled and unconnected, and which
 * accounts have open login sessions in oldest-first order.  Because /run is
 * memory-backed and empty after a reboot, a fresh boot behaves unchanged,
 * while a service restart or crash recovery restores the policy once active
 * seat0 sessions are checked against utmpx and /var/db/wifi-off is absent.
 */

#ifndef KERN_NETWORKD_WIFI_STATE_H
#define KERN_NETWORKD_WIFI_STATE_H

#include "userland/base/networkd/managed-wlan-state.h"

#include <stddef.h>
#include <sys/types.h>

/* Runtime directory and state file path for persisted Wi-Fi policy intent. */
#define NETWORKD_WIFI_STATE_DIRECTORY	"/run/networkd"
#define NETWORKD_WIFI_STATE_PATH	"/run/networkd/wifi-state"

/* Maximum number of open login sessions tracked in the state file. */
#define NETWORKD_WIFI_STATE_SESSION_MAX	8U

/* Upper bound in bytes on a valid runtime Wi-Fi state file. */
#define NETWORKD_WIFI_STATE_FILE_MAX	4096U

/* The utmpx line written by sessiond for interactive seat sessions. */
#define NETWORKD_WIFI_STATE_SEAT_LINE	"seat0"

/*
 * Runtime Wi-Fi policy intent stored in /run/networkd/wifi-state.
 *
 * enabled is 0 or 1; owner_uid names the policy owner when enabled is 1;
 * paused is 0 or 1 (1 when Wi-Fi is enabled but the user left it unconnected);
 * sessions holds up to NETWORKD_WIFI_STATE_SESSION_MAX distinct UIDs in
 * oldest-first order.
 */
struct networkd_wifi_state {
	int enabled;
	uid_t owner_uid;
	int paused;
	uid_t sessions[NETWORKD_WIFI_STATE_SESSION_MAX];
	size_t session_count;
};

/*
 * Validated restoration decision derived from the runtime state file,
 * /var/db/wifi-off, and active seat0 utmpx sessions.
 */
struct networkd_wifi_restore_plan {
	int restore_enable;
	uid_t owner_uid;
	int paused;
	uid_t sessions[NETWORKD_WIFI_STATE_SESSION_MAX];
	size_t session_count;
};

/* Callback reporting whether an account currently has an active seat0 session. */
typedef int (*networkd_wifi_state_session_active_fn)(uid_t uid, void *context);

/* Callback resolving a login username from utmpx into a numeric UID. */
typedef int (*networkd_wifi_state_uid_lookup_fn)(const char *username, uid_t *uid, void *context);

/* Initializes a runtime Wi-Fi state structure to disabled with no sessions. */
void networkd_wifi_state_init(struct networkd_wifi_state *state);

/* Tells whether the policy is one the person left on and unconnected. */
int networkd_wifi_state_is_paused(enum networkd_managed_wlan_state state, enum networkd_managed_wlan_state retire_target, int asleep, enum networkd_managed_wlan_state recorded, int search_due);

/* Formats a runtime Wi-Fi state record into text lines. */
int networkd_wifi_state_format(const struct networkd_wifi_state *state, char *buffer, size_t capacity, size_t *length);

/* Parses text lines strictly into a runtime Wi-Fi state structure. */
int networkd_wifi_state_parse(const char *text, size_t length, struct networkd_wifi_state *state);

/* Writes a runtime Wi-Fi state file atomically with mode 0600 inside directory. */
int networkd_wifi_state_write_file(const char *directory, const char *path, const struct networkd_wifi_state *state);

/* Reads and validates a runtime Wi-Fi state file from disk. */
int networkd_wifi_state_read_file(const char *path, struct networkd_wifi_state *state);

/* Checks whether one utmpx entry matches an active seat0 session for target_uid. */
int networkd_wifi_state_utmpx_matches(short ut_type, const char *ut_line, size_t ut_line_size, const char *ut_user, size_t ut_user_size, uid_t target_uid, networkd_wifi_state_uid_lookup_fn lookup, void *context);

/* Loads the runtime state file, filters sessions, and decides whether to re-enable Wi-Fi. */
int networkd_wifi_state_plan_restore(const char *state_path, const char *wifi_off_path, networkd_wifi_state_session_active_fn session_active, void *session_context, struct networkd_wifi_restore_plan *plan);

#endif
