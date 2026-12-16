/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How Settings sorts what went wrong when a Wi-Fi join, or the saving of a
 * key, was answered with an errno value: the network refusing the key is
 * one thing, the Wi-Fi device failing while it joined (the key was never
 * checked) another, and the store of the keys that could not be written a
 * third.  The words for each come from network.c.  Nothing here draws or
 * asks the desktop, so the host tests build network-words.c alone.
 */

#ifndef SETTINGS_NETWORK_WORDS_H
#define SETTINGS_NETWORK_WORDS_H

/* What a join's answer says went wrong. */
enum se_network_failure {
	SE_FAILURE_NONE,
	SE_FAILURE_KEY_LENGTH,
	SE_FAILURE_NO_KEY,
	SE_FAILURE_REFUSED,
	SE_FAILURE_UNREACHABLE,
	SE_FAILURE_WIFI_OFF,
	SE_FAILURE_NOT_ALLOWED,
	SE_FAILURE_DEVICE,
	SE_FAILURE_NOT_SAVED,
	SE_FAILURE_OTHER
};

/*
 * Sorts an answer: key_request is 1 for a key typed and saved, 0 for the
 * join of a saved network; wifi_off is 1 when the radio is off.
 */
enum se_network_failure se_network_failure_of(int key_request, int error, int wifi_off);

/*
 * Tells whether the answer opens the line for a key again: a key typed that
 * did not work, and a saved network whose key the network refused.
 */
int se_network_failure_asks_key(int key_request, int error, enum se_network_failure failure);

#endif
