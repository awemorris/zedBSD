/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A compile-only check of <omp.h> as programs use it, in C from C89 on and
 * in C++ from C++11 on (check-skeleton.sh compiles it; nothing runs it).
 *
 * It uses omp_sched_monotonic as a case label and in constant expressions,
 * alone and or-ed with a kind, and checks at compile time that its bits are
 * 0x80000000.  In C++ it also makes the or-ed kinds constexpr values of
 * omp_sched_t and calls the allocator routines with their default
 * arguments.
 */

#include "../omp.h"

/* The bits of the modifier are those the specification gives. */
typedef char check_monotonic_bits[((unsigned int)omp_sched_monotonic == 0x80000000u) ? 1 : -1];

/* The enumeration is as large as int. */
typedef char check_sched_size[(sizeof(omp_sched_t) == sizeof(int)) ? 1 : -1];

#if defined(__cplusplus) && __cplusplus >= 201103L
/* Every kind or-ed with the modifier is a value of the enumeration. */
constexpr omp_sched_t check_dynamic_monotonic = static_cast<omp_sched_t>(omp_sched_dynamic | omp_sched_monotonic);
constexpr omp_sched_t check_monotonic = omp_sched_monotonic;
static_assert((static_cast<unsigned int>(check_dynamic_monotonic) & 0xffu) == 2u, "the kind survives the modifier");
static_assert(static_cast<unsigned int>(check_monotonic) == 0x80000000u, "the modifier's bits");
#endif

/*
 * Reports which of the five forms the schedule kind is, by a switch whose
 * labels use the modifier.
 */
int check_omp_h_kind(int kind);

int
check_omp_h_kind(
	int kind)
{
	/* Each label is a constant expression with the modifier in it. */
	switch (kind) {
	case omp_sched_static:
		return 1;
	case omp_sched_static | omp_sched_monotonic:
		return 2;
	case omp_sched_dynamic | omp_sched_monotonic:
		return 3;
	case omp_sched_guided | omp_sched_monotonic:
		return 4;
	case omp_sched_monotonic:
		return 5;
	default:
		break;
	}

	/* Any other value is none of the five. */
	return 0;
}

#if defined(__cplusplus)
/*
 * Calls the allocator routines with the default arguments of their C++
 * forms (never run).
 */
void check_omp_h_allocators(void);

void
check_omp_h_allocators(void)
{
	void *memory;

	/* Each call leaves out the allocator arguments. */
	memory = omp_alloc(16);
	memory = omp_realloc(memory, 32);
	omp_free(memory);
	memory = omp_aligned_alloc(64, 64);
	omp_free(memory);
	memory = omp_calloc(4, 4);
	omp_free(memory);
	memory = omp_aligned_calloc(64, 4, 4);
	omp_free(memory);
}
#endif
