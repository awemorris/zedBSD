/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of init that stays in memory (resident.c).
 */

#ifndef USERLAND_BASE_INIT_RESIDENT_H
#define USERLAND_BASE_INIT_RESIDENT_H

/* Locks init's program, its libraries and its stack in memory; what cannot be locked is said on stderr. */
void stay_resident(void);

#endif /* USERLAND_BASE_INIT_RESIDENT_H */
