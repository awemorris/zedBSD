/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of the usual configuration kept on the root partition as
 * /boot/zedbsd.cfg, so that the settings are still to be had when the files on
 * the volume of the configuration are gone.
 *
 * The volume of the configuration is only read here.  The copy is replaced
 * through a second file and a rename, so it is the old one or the new one,
 * whole, after a power cut at any point.
 */

#ifndef BOOTCONFIRM_COPY_H
#define BOOTCONFIRM_COPY_H

#include "confirm.h"

int copy_run(struct confirm_volume *volume, int root_directory, int (*login_reached)(void *context), void *context);
int copy_wanted(const struct confirm_state *state, int root_directory);
int copy_write(const struct zbl_config *zedbsd, int root_directory);

#endif
