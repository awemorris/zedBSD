/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x BSS, station, key, block-ack and EDCA command builders.
 *
 * Declared in mt792x-cmdbss.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-cmdbss.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_dev_info_build(
	enum mt792x_gen gen,
	const struct mt792x_dev_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_bss_info_build(
	enum mt792x_gen gen,
	const struct mt792x_bss_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_sta_rec_build(
	enum mt792x_gen gen,
	const struct mt792x_sta_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_sta_key_build(
	enum mt792x_gen gen,
	const struct mt792x_key_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_sta_ba_build(
	enum mt792x_gen gen,
	const struct mt792x_ba_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_edca_build(
	enum mt792x_gen gen,
	const struct mt792x_edca_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}
