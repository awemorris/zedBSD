/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendars kept by a CalDAV service (RFC 4791), which is iCloud's for an
 * Apple account: the way to the account's calendars and their list
 * (caldav.c).
 */

#ifndef CALENDARSYNC_CALDAV_H
#define CALENDARSYNC_CALDAV_H

#include "userland/desktop/calendarsync/calendarsync.h"

const struct cs_service *cd_service(void);

#endif
