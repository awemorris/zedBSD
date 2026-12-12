/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware file parsers.
 *
 * Declared in mt792x-fwfile.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-fwfile.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwfile_patch_parse(
	enum mt792x_gen gen,
	const uint8_t *bytes,
	size_t length,
	struct mt792x_patch_info *info)
{
	(void)gen;
	(void)bytes;
	(void)length;
	(void)info;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwfile_ram_parse(
	enum mt792x_gen gen,
	const uint8_t *bytes,
	size_t length,
	struct mt792x_ram_info *info)
{
	(void)gen;
	(void)bytes;
	(void)length;
	(void)info;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint32_t
drv_mt792x_fwfile_patch_mode(
	enum mt792x_gen gen,
	uint32_t security)
{
	(void)gen;
	(void)security;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint32_t
drv_mt792x_fwfile_ram_mode(
	enum mt792x_gen gen,
	uint8_t feature_set)
{
	(void)gen;
	(void)feature_set;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns MT792X_DOWNLOAD_PATCH_START.
 */
enum mt792x_download_start
drv_mt792x_fwfile_download_start(
	enum mt792x_gen gen,
	uint32_t address)
{
	(void)gen;
	(void)address;

	return MT792X_DOWNLOAD_PATCH_START;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwfile_clc_next(
	const uint8_t *bytes,
	size_t length,
	const struct mt792x_ram_info *info,
	size_t *cursor,
	struct mt792x_clc_table *table)
{
	(void)bytes;
	(void)length;
	(void)info;
	(void)cursor;
	(void)table;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwfile_clc_table_applies(
	const struct mt792x_clc_table *table,
	uint8_t hw_type)
{
	(void)table;
	(void)hw_type;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwfile_clc_rule_next(
	const uint8_t *bytes,
	size_t length,
	const struct mt792x_clc_table *table,
	const char alpha2[2],
	size_t *cursor,
	struct mt792x_clc_rule *rule)
{
	(void)bytes;
	(void)length;
	(void)table;
	(void)alpha2;
	(void)cursor;
	(void)rule;

	return ENOSYS;
}
