/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86 source of lscpu's identity: capturing the CPUID leaves and
 * decoding them (x86-cpuid.h is the specification).
 */

#include "userland/base/lscpu/x86-cpuid.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Executes CPUID and records every leaf the decoding reads.
 */
int
lscpu_cpuid_capture(
	struct lscpu_cpuid_dump *dump)
{
	UNUSED_PARAMETER(dump);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Finds one leaf of a dump.
 */
int
lscpu_cpuid_lookup(
	const struct lscpu_cpuid_dump *dump,
	uint32_t leaf,
	uint32_t subleaf,
	struct lscpu_cpuid_leaf *out)
{
	UNUSED_PARAMETER(dump);
	UNUSED_PARAMETER(leaf);
	UNUSED_PARAMETER(subleaf);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Decodes a dump into the identity of the processor.
 */
int
lscpu_cpuid_decode(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	UNUSED_PARAMETER(dump);
	UNUSED_PARAMETER(identity);

	/* Not implemented yet. */
	return ENOSYS;
}
