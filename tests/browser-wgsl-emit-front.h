/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU drivers' SPIR-V front ends on the host: the shared parser
 * (src/drivers/gpu/compiler/spirv.c) with the features each of its drivers
 * asks for, and PowerVR's compiler.  A module must get past them all.
 */

#ifndef BROWSER_WGSL_EMIT_FRONT_H
#define BROWSER_WGSL_EMIT_FRONT_H

#include <stddef.h>
#include <stdint.h>

/* The stage a module's one entry point is. */
#define EMIT_STAGE_VERTEX	0
#define EMIT_STAGE_FRAGMENT	1
#define EMIT_STAGE_COMPUTE	2

/* The reason PowerVR's compiler refusing a module is given as (it gives none itself). */
#define EMIT_POWERVR_REFUSED	"the PowerVR compiler refused the module"

/* The drivers of the shared parser, all of them, as an allowance names them. */
#define EMIT_DRIVER_COMMON	"common"

/* Lets the next module read be refused with this reason (up to eight may be given). */
void emit_front_allow(const char *reason);

/* As emit_front_allow, only for the driver of this name ("PowerVR", EMIT_DRIVER_COMMON, ...). */
void emit_front_allow_driver(const char *driver, const char *reason);

/*
 * Reads a module as each driver does: 0 when all take it (or refuse it only
 * with a reason allowed); else -1, with the driver's name and its reason in
 * the texts.
 */
int emit_front_read(const uint32_t *words, size_t count, int stage, const char **driver, const char **reason);

/* What PowerVR's compiler answered for the last module read: 0 when it took it, else its error. */
int emit_front_powervr_error(void);

#endif
