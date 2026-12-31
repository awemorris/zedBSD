/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland rcconf interface.
 */

#ifndef KERN_RCCONF_H
#define KERN_RCCONF_H

#include <stddef.h>
#include <stdio.h>

/*
 * The machine's own configuration, the only one that is ever written, and
 * the release's defaults that it is read over.  A key the machine file names
 * replaces the same key of the defaults; every other key stays as the
 * defaults have it.
 */
#define RCCONF_PATH "/etc/rc.conf"
#define RCCONF_DEFAULTS_PATH "/etc/defaults/rc.conf"
#define RCCONF_VERSION 1U

#define RCCONF_LINE_CAPACITY 1024
#define RCCONF_HOSTNAME_CAPACITY 256
#define RCCONF_SERVICE_MAX 32
#define RCCONF_SERVICE_NAME_CAPACITY 64
#define RCCONF_SETTING_MAX 8
#define RCCONF_SETTING_NAME_CAPACITY 64
#define RCCONF_SETTING_VALUE_CAPACITY 512

struct rcconf_setting {
	char name[RCCONF_SETTING_NAME_CAPACITY];
	char value[RCCONF_SETTING_VALUE_CAPACITY];
};

struct rcconf_service {
	char name[RCCONF_SERVICE_NAME_CAPACITY];
	int enabled;

	/*
	 * Set when the service may not be installed at all.
	 *
	 * A configuration can then name a service that arrives with a
	 * package without having to be rewritten when the package is left
	 * out: init passes over it in silence rather than reporting a
	 * service it cannot find.  Without this, a name that matches nothing
	 * is a mistake worth reporting, which is the usual case.
	 */
	int optional;
	size_t setting_count;
	struct rcconf_setting settings[RCCONF_SETTING_MAX];
};

struct rcconf_model {
	unsigned int version;
	char hostname[RCCONF_HOSTNAME_CAPACITY];
	size_t service_count;
	struct rcconf_service services[RCCONF_SERVICE_MAX];
};

void rcconf_model_init(struct rcconf_model *);
int rcconf_model_validate(const struct rcconf_model *);
int rcconf_load(const char *, struct rcconf_model *);
int rcconf_load_merged(const char *, const char *, struct rcconf_model *);
int rcconf_load_system(struct rcconf_model *);
void rcconf_load_fallback(const char *, const char *, struct rcconf_model *);

int rcconf_service_enabled(const struct rcconf_model *, const char *, int *);
int rcconf_service_optional(const struct rcconf_model *, const char *, int *);
int rcconf_setting_get(const struct rcconf_model *, const char *, const char *,
		       char *, size_t);
int rcconf_switch_parse(const char *, int *);
int rcconf_setting_on(const struct rcconf_model *, const char *, const char *,
		      int);

/*
 * The writers of /etc/rc.conf change one line and leave the rest, comments
 * included, as it is.  rcconf_set_setting takes the defaults' path first and
 * a NULL value to remove the setting; a value the file cannot hold fails with
 * EILSEQ.
 */
int rcconf_set_setting(const char *, const char *, const char *, const char *,
		       const char *);
int rcconf_set_enabled(const char *, const char *, int);

#endif
