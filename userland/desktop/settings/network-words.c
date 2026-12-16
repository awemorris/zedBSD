/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sorting of a Wi-Fi join's failures (network-words.h).
 */

#include "userland/desktop/settings/network-words.h"

#include <errno.h>

/*
 * Sorts an answer of the compositor to a join or to a saved key.
 */
enum se_network_failure
se_network_failure_of(
	int key_request,
	int error,
	int wifi_off)
{
	/* Joined (and kept). */
	if (error == 0)
		return SE_FAILURE_NONE;

	/* A key outside the bounds of a WPA key (only a typed key can be). */
	if (error == EINVAL && key_request)
		return SE_FAILURE_KEY_LENGTH;

	/* The store of the keys could not be written (the compositor answers not_saved). */
	if (error == EROFS)
		return SE_FAILURE_NOT_SAVED;

	/* Each failure the network daemon tells apart. */
	if (error == ENOENT)
		return SE_FAILURE_NO_KEY;
	if (error == EACCES)
		return SE_FAILURE_REFUSED;
	if (error == ENETUNREACH)
		return SE_FAILURE_UNREACHABLE;
	if (error == EPERM && wifi_off)
		return SE_FAILURE_WIFI_OFF;
	if (error == EPERM)
		return SE_FAILURE_NOT_ALLOWED;

	/* The Wi-Fi device failed or did not answer while it joined: the key was never checked. */
	if (error == EIO || error == ETIMEDOUT)
		return SE_FAILURE_DEVICE;

	/* Anything else is told with its own text. */
	return SE_FAILURE_OTHER;
}

/*
 * Tells whether an answer opens the line for a key again.
 */
int
se_network_failure_asks_key(
	int key_request,
	int error,
	enum se_network_failure failure)
{
	/* A key typed that did not work asks for another, whatever the reason. */
	if (key_request && error != 0)
		return 1;

	/* A saved network whose key the network refused: the saved key is wrong. */
	if (failure == SE_FAILURE_REFUSED)
		return 1;

	/* Nothing else asks for a key. */
	return 0;
}
