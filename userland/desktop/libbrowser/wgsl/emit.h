/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translating one entry point of a WGSL module into a SPIR-V 1.0 module.
 *
 * The module has been read (tree.h), checked (check.h) and validated
 * (validate.h).  What comes out has one function, main: every function of the
 * shader that it calls is written into it.
 */

#ifndef KEILAND_BROWSER_WGSL_EMIT_H
#define KEILAND_BROWSER_WGSL_EMIT_H

#include <stddef.h>
#include <stdint.h>

#include "base/base.h"
#include "wgsl/validate.h"

/* Where a resource goes: a buffer or a storage texture alone, or a texture and the sampler it is used with. */
struct wgsl_binding {
	uint32_t variable;	/* the VAR node of the buffer or the texture */
	uint32_t sampler;	/* the VAR node of the sampler, or 0 */
	uint32_t set;
	uint32_t binding;
};

/* The value a page gives an override. */
struct wgsl_setting {
	uint32_t override;	/* the OVERRIDE node */
	double value;
};

/* What to translate.  Everything it points at stays the caller's. */
struct wgsl_emit_request {
	const struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct wgsl_binding *bindings;
	uint32_t binding_count;
	const struct wgsl_setting *settings;
	uint32_t setting_count;
	uint32_t flags;			/* WGSL_EMIT_* */
};

/* The vertex shader draws points: it writes their size, 1. */
#define WGSL_EMIT_POINTS	0x01U

/* The module, which the caller releases. */
struct wgsl_emitted {
	uint32_t *words;
	size_t count;
	uint32_t size[3];		/* the workgroup's; 0 for the other stages */
	uint64_t shared;		/* the bytes of workgroup memory it uses */
};

/* 0; EINVAL: the page's mistake, *why says it; ENOTSUP: this browser cannot translate it, *why says it; ENOMEM. */
int wgsl_emit(const struct wgsl_emit_request *request, struct wgsl_emitted *emitted, const char **why);
void wgsl_emitted_release(struct wgsl_emitted *emitted);

/*
 * The resources an entry point needs, struct wgsl_binding, all in set 0 and
 * numbered from 0, added to the vector: 0 or ENOMEM (emit-binding.c).
 */
int wgsl_emit_bindings(const struct wgsl_validated *validated, const struct wgsl_entry *entry, struct wb_vector *bindings);

#endif
