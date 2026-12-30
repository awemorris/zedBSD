/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Editing zedbsd.cfg and deciding whether a text may be booted or saved.
 */

#include "boot-config-edit.h"

enum zbl_config_result
zbl_config_load(struct zbl_config *config, const void *bytes, size_t size)
{
	(void)config;
	(void)bytes;
	(void)size;
	return ZBL_CONFIG_OK;
}

size_t
zbl_config_get(const struct zbl_config *config, const char *name, unsigned index, const char **value)
{
	(void)config;
	(void)name;
	(void)index;
	(void)value;
	return 0;
}

enum zbl_config_result
zbl_config_set(struct zbl_config *config, const char *name, const char *value)
{
	(void)config;
	(void)name;
	(void)value;
	return ZBL_CONFIG_OK;
}

void
zbl_config_unset(struct zbl_config *config, const char *name)
{
	(void)config;
	(void)name;
}

size_t
zbl_config_strip_menu(const void *source, size_t size, void *output)
{
	(void)source;
	(void)size;
	(void)output;
	return 0;
}

unsigned
zbl_config_wait(const struct zbl_config *config)
{
	(void)config;
	return 0;
}

int
zbl_config_uses_image(const struct zbl_config *config)
{
	(void)config;
	return 0;
}

enum zbl_config_result
zbl_config_choose_image(struct zbl_config *config, struct zbl_config *scratch, const char *system, const char *data, const char *kernel)
{
	(void)config;
	(void)scratch;
	(void)system;
	(void)data;
	(void)kernel;
	return ZBL_CONFIG_OK;
}

enum zbl_config_result
zbl_config_choose_partition(struct zbl_config *config, struct zbl_config *scratch, const char *rootpart)
{
	(void)config;
	(void)scratch;
	(void)rootpart;
	return ZBL_CONFIG_OK;
}

int
zbl_config_boot0_is(const struct zbl_config *config, const char *uuid, const char *partuuid)
{
	(void)config;
	(void)uuid;
	(void)partuuid;
	return 0;
}

int
zbl_config_check(const void *source, size_t size, enum zbl_config_use use, const char *uuid, struct zbl_config_workspace *workspace, struct zbl_config_report *report)
{
	(void)source;
	(void)size;
	(void)use;
	(void)uuid;
	(void)workspace;
	report->usable = 0;
	report->reason = "";
	report->line = 0;
	return 0;
}

const char *
zbl_config_result_name(enum zbl_config_result result)
{
	(void)result;
	return "";
}
