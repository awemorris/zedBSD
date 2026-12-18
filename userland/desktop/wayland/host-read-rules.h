/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules for reading a drawn picture in place: which memory type an
 * image the processor reads lives in, whether the picture is read through a
 * mapping of that memory or copied into a buffer first, and how the rows of
 * a mapped image are packed.  Nothing here touches Vulkan, so a host test
 * can run every rule.
 */

#ifndef KWL_HOST_READ_RULES_H
#define KWL_HOST_READ_RULES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Memory property bits, the same values as Vulkan's VkMemoryPropertyFlagBits. */
#define KWL_MEMORY_DEVICE_LOCAL		0x1U
#define KWL_MEMORY_HOST_VISIBLE		0x2U
#define KWL_MEMORY_HOST_COHERENT	0x4U
#define KWL_MEMORY_HOST_CACHED		0x8U

/* The most memory types a device lists (VK_MAX_MEMORY_TYPES). */
#define KWL_MEMORY_TYPES_MAX		32U

/* The most memory heaps a device lists (VK_MAX_MEMORY_HEAPS). */
#define KWL_MEMORY_HEAPS_MAX		16U

/* The picture is copied by the GPU into a buffer, which the processor then reads. */
#define KWL_READBACK_COPY	0U

/* The picture is read in place, through a mapping of the image's own memory. */
#define KWL_READBACK_MAP	1U

/*
 * Picks the memory type an image the processor reads or writes in place
 * lives in.
 *
 * It is the first type i (the lowest) with bit i set in type_bits whose
 * flags have DEVICE_LOCAL, HOST_VISIBLE and HOST_COHERENT all set, and that
 * is either HOST_CACHED or the only heap of the device (heap_count == 1): a
 * unified device's memory, never a discrete GPU's uncached window onto its
 * video memory.
 *   type_flags: the property flags of each type (count entries).
 *   count: 1 to KWL_MEMORY_TYPES_MAX.
 *   heap_count: the device's memoryHeapCount, 1 to KWL_MEMORY_HEAPS_MAX.
 *   type_bits: the types the image accepts; bits at or above count are
 *     ignored.
 *   index: written only on success.
 * Returns 0; EINVAL for type_flags or index NULL, count or heap_count out
 * of range (checked in that order, before anything else); ENOTSUP when no
 * type qualifies (type_bits 0 included).
 */
int kwl_host_read_type_pick(const uint32_t *type_flags, uint32_t count, uint32_t heap_count, uint32_t type_bits, uint32_t *index);

/*
 * Decides the readback mode.
 *
 * Inputs: bridge (1 in the bridge form), env (the variable's value; NULL or
 * "" is auto; "auto" and "copy" are known), picked (1 when
 * kwl_host_read_type_pick succeeded) and linear_ok (1 when the linear image
 * with the usage asked, and for sampling its linear filter, is supported).
 * Always writes *reason (a static string) and *bad_env (1 for an unknown
 * env value, which counts as auto, else 0).
 *
 * The order is: not bridge -> COPY "not-bridge"; env "copy" -> COPY "env";
 * not picked -> COPY "no-type"; not linear_ok -> COPY "no-linear"; else MAP
 * "chosen".  reason and bad_env must not be NULL (the caller's contract; not
 * checked).
 */
unsigned kwl_readback_mode_pick(int bridge, const char *env, int picked, int linear_ok, const char **reason, int *bad_env);

/*
 * Copies height rows of width 4-byte pixels from src (rows pitch bytes
 * apart) to dst (rows packed, width * 4 bytes each).
 *
 * Checks in order: dst or src NULL -> EINVAL; width or height 0 -> 0 with
 * nothing written; pitch below width * 4 -> EINVAL with nothing written.
 * The products are computed in size_t.  dst and src do not overlap.
 */
int kwl_rows_pack(uint8_t *dst, const uint8_t *src, uint32_t width, uint32_t height, size_t pitch);

#ifdef __cplusplus
}
#endif

#endif
