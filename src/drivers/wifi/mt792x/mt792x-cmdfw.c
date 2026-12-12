/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware-stage and chip-wide command builders.
 *
 * Declared in mt792x-cmdfw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-cmdfw.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_power_on_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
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
drv_mt792x_cmd_patch_lock_build(
	enum mt792x_gen gen,
	int take,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)take;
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
drv_mt792x_cmd_download_open_build(
	enum mt792x_gen gen,
	uint32_t address,
	uint32_t length,
	uint32_t mode,
	uint8_t *out,
	size_t capacity,
	size_t *length_out,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)address;
	(void)length;
	(void)mode;
	(void)out;
	(void)capacity;
	(void)length_out;
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_scatter_command(
	struct mt792x_mcu_command *command)
{
	(void)command;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_patch_finish_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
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
drv_mt792x_cmd_firmware_start_build(
	enum mt792x_gen gen,
	uint32_t override_address,
	uint32_t option,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)override_address;
	(void)option;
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
drv_mt792x_cmd_nic_capability_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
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
drv_mt792x_cmd_nic_capability_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	struct mt792x_nic_caps *caps)
{
	(void)gen;
	(void)payload;
	(void)length;
	(void)caps;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_efuse_mode_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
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
drv_mt792x_cmd_mac_enable_build(
	enum mt792x_gen gen,
	int enable,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)enable;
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
drv_mt792x_cmd_led_build(
	enum mt792x_gen gen,
	uint8_t control,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)control;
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
drv_mt792x_cmd_efuse_read_build(
	enum mt792x_gen gen,
	uint32_t offset,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)offset;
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
drv_mt792x_cmd_efuse_read_parse(
	enum mt792x_gen gen,
	uint32_t offset,
	const uint8_t *payload,
	size_t length,
	uint8_t *value)
{
	(void)gen;
	(void)offset;
	(void)payload;
	(void)length;
	(void)value;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_rts_threshold_build(
	enum mt792x_gen gen,
	uint32_t bytes,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)bytes;
	(void)out;
	(void)capacity;
	(void)length;
	(void)command;

	return ENOSYS;
}
