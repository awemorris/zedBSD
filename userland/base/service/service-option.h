/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the options a service definition names: the settings of
 * /etc/rc.conf that the program of the service reads.
 */

#ifndef KERN_SERVICE_OPTION_H
#define KERN_SERVICE_OPTION_H

#include "userland/base/service/rcconf.h"

#include <stddef.h>

#define SERVICE_OPTION_DESCRIPTION_CAPACITY 256

/* What kind of value an option takes. */
enum service_option_kind {
	SERVICE_OPTION_SWITCH,
	SERVICE_OPTION_TEXT,
};

/* One option as the definition of its service declares it. */
struct service_option {
	char name[RCCONF_SETTING_NAME_CAPACITY];
	enum service_option_kind kind;
	int on;				/* a switch's default */
	char description[SERVICE_OPTION_DESCRIPTION_CAPACITY];
};

/* 0, or -1 with ENOENT (not declared) or EINVAL (a broken declaration). */
int service_option_find(const char *definition, const char *name, struct service_option *option);

/* The declared options in their order; a definition declares at most RCCONF_SETTING_MAX. */
int service_option_list(const char *definition, struct service_option *options, size_t capacity, size_t *count);

#endif
