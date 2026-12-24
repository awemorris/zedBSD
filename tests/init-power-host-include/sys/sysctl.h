/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The one call of <sys/sysctl.h> an init host test needs, on a host that has
 * no such header.  The test supplies the function.
 */

#ifndef TESTS_INIT_POWER_HOST_SYS_SYSCTL_H
#define TESTS_INIT_POWER_HOST_SYS_SYSCTL_H

#include <stddef.h>

int sysctlbyname(const char *name, void *old_value, size_t *old_length, const void *new_value, size_t new_length);

#endif
