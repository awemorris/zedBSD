/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The crontab command (userland/base/crontab/main.c) as the host test of
 * crontab and at (cron-command-host-test.c) runs it: on the test's spool
 * and lists, through the test's stand-ins for the calls on user IDs and
 * files.
 */

#include "cron-command-host-test.h"

#define CRON_SPOOL test_cron_spool
#define CRON_ALLOW test_cron_allow
#define CRON_DENY test_cron_deny
#define CRONTAB_TMP_FALLBACK test_tmp_fallback
#define main crontab_main
#include "../userland/base/crontab/main.c"
