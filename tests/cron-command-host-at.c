/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The at command (userland/base/at/main.c) as the host test of crontab and
 * at (cron-command-host-test.c) runs it: on the test's spool and lists,
 * through the test's stand-ins for the calls on user IDs and files.
 */

#include "cron-command-host-test.h"

#define AT_SPOOL test_at_spool
#define AT_ALLOW test_at_allow
#define AT_DENY test_at_deny
#define main at_main
#include "../userland/base/at/main.c"
