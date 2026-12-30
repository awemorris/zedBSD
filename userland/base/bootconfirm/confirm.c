/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "confirm.h"

int
confirm_state_read(
	struct confirm_volume *volume,
	struct confirm_state *state)
{
	(void)volume;
	(void)state;
	return 0;
}

int
confirm_step(
	struct confirm_volume *volume,
	const struct confirm_state *state,
	enum zbl_boot_confirm_step step)
{
	(void)volume;
	(void)state;
	(void)step;
	return 0;
}

int
confirm_run(
	struct confirm_volume *volume,
	int booted_trial,
	int (*login_reached)(void *context),
	void *context,
	enum confirm_end *end)
{
	(void)volume;
	(void)booted_trial;
	(void)login_reached;
	(void)context;
	*end = CONFIRM_NOTHING;
	return 0;
}

int
confirm_keep(
	struct confirm_volume *volume,
	enum confirm_end *end,
	enum zbl_boot_file_state *trial)
{
	(void)volume;
	*end = CONFIRM_NOTHING;
	*trial = ZBL_BOOT_FILE_ABSENT;
	return 0;
}

int
confirm_drop(
	struct confirm_volume *volume,
	int force,
	struct confirm_state *state,
	enum confirm_drop_end *end)
{
	(void)volume;
	(void)force;
	(void)state;
	*end = CONFIRM_DROP_NONE;
	return 0;
}

enum confirm_trial
confirm_trial_booted(
	const struct confirm_state *state,
	int error,
	const void *value,
	size_t size)
{
	(void)state;
	(void)error;
	(void)value;
	(void)size;
	return CONFIRM_TRIAL_NO;
}

int
confirm_trial_elsewhere(
	const struct confirm_state *state,
	int error,
	const void *value,
	size_t size)
{
	(void)state;
	(void)error;
	(void)value;
	(void)size;
	return 0;
}
