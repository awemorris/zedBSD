/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What networkd does with a saved key that a network refused.
 *
 * A network that refuses the key it was joined with (EACCES, during the
 * association itself) has shown the key is wrong, so the saved key is
 * removed from the store it came from and the person is asked for a new
 * one.  It does not matter how often that key worked before.  A failure
 * of the device or the air says nothing of the key, so it stays.
 *
 * This part is only the decision, so that the host tests run it alone.
 */

#ifndef KERN_NETWORKD_WIFI_REFUSAL_H
#define KERN_NETWORKD_WIFI_REFUSAL_H

/*
 * Tells whether a failed join, of errno value error, means the saved key is
 * removed: the network refused it (EACCES) before the link was up
 * (l2_succeeded 0).  Returns 1 or 0.
 */
int networkd_wifi_refusal_removes_key(int error, int l2_succeeded);

#endif
