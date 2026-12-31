/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory arena a compile or a translation allocates from (arena.c).
 * The GLSL compiler and the SPIR-V module builder (module.h) share it.
 */

#ifndef GLSL_ARENA_H
#define GLSL_ARENA_H

#include "../../portable.h"

#include <setjmp.h>
#include <stddef.h>

/*
 * A memory arena: the blocks one compile or one link allocates from, all
 * freed together.  An allocation that fails jumps to `failure`.
 */
struct glsl_arena_block;

struct glsl_arena {
	struct glsl_arena_block *blocks;
	jmp_buf *failure;

	/* Why the allocation or the emitter gave up (a text that is never freed), NULL for a lack of memory. */
	const char *reason;
};

/* arena.c: memory. */
void *glsl_alloc(struct glsl_arena *arena, size_t size);
void glsl_arena_free(struct glsl_arena *arena);
char *glsl_strndup(struct glsl_arena *arena, const char *text, size_t length);
/* arena.c: gives a compile or a link up for a reason its log tells. */
PORTABLE_NORETURN void glsl_give_up(struct glsl_arena *arena, const char *reason);

#endif
