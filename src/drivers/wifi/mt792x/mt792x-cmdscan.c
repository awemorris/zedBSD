/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x scan, channel and regulatory command builders.
 *
 * Declared in mt792x-cmdscan.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-cmdscan.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_scan_build(
	enum mt792x_gen gen,
	const struct mt792x_scan_request *request,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)request;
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
drv_mt792x_cmd_scan_cancel_build(
	enum mt792x_gen gen,
	uint8_t seq,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)seq;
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
drv_mt792x_cmd_scan_done_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	uint8_t *seq)
{
	(void)gen;
	(void)payload;
	(void)length;
	(void)seq;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_roc_build(
	enum mt792x_gen gen,
	const struct mt792x_roc_request *request,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)request;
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
drv_mt792x_cmd_roc_abort_build(
	enum mt792x_gen gen,
	uint8_t bss_index,
	uint8_t token,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)bss_index;
	(void)token;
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
drv_mt792x_cmd_roc_grant_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	uint8_t *token,
	uint32_t *duration_ms)
{
	(void)gen;
	(void)payload;
	(void)length;
	(void)token;
	(void)duration_ms;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_cmd_channel_build(
	enum mt792x_gen gen,
	const struct mt792x_channel_info *info,
	int rx_path,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)info;
	(void)rx_path;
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
drv_mt792x_cmd_domain_build(
	enum mt792x_gen gen,
	const struct mt792x_domain *domain,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)domain;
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
drv_mt792x_cmd_clc_build(
	enum mt792x_gen gen,
	uint8_t table_index,
	const char alpha2[2],
	const uint8_t type[2],
	const uint8_t *rule,
	size_t rule_length,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)table_index;
	(void)alpha2;
	(void)type;
	(void)rule;
	(void)rule_length;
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
drv_mt792x_cmd_tx_power_build(
	enum mt792x_gen gen,
	const struct mt792x_power_limits *limits,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)limits;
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
drv_mt792x_cmd_beacon_loss_match(
	enum mt792x_gen gen,
	const struct mt792x_mcu_event *event,
	uint8_t bss_index)
{
	(void)gen;
	(void)event;
	(void)bss_index;

	return ENOSYS;
}
