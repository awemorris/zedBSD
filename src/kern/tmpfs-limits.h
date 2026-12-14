/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node ceiling all tmpfs mounts share.
 *
 * Only arithmetic lives here, so that a host test can check it without a
 * kernel: how many files and directories tmpfs may hold on a machine is
 * the share of physical memory its nodes may use, divided by what one node
 * costs in kernel memory.
 */

#ifndef KERN_TMPFS_LIMITS_H
#define KERN_TMPFS_LIMITS_H

#include <stddef.h>
#include <stdint.h>

/*
 * The part of physical memory the kernel memory of all tmpfs nodes may use,
 * as a divisor: one eighth.  A Linux tmpfs allows half the page count in
 * inodes, which at about a kilobyte each is also about an eighth of memory.
 */
#define TMPFS_NODE_MEMORY_SHARE 8U

/*
 * The fewest nodes a machine's tmpfs mounts may hold together, however small
 * its memory, so that a machine of a few MiB still has a usable /tmp.
 */
#define TMPFS_MINIMUM_NODES 1024U

/*
 * The most nodes a 32-bit kernel allows.  Its directly mapped memory is
 * narrow, and the kernel memory of a node comes from it.
 */
#define TMPFS_NODES_MAX_32 16384U

/*
 * Computes how many nodes all tmpfs mounts may hold together.
 *
 * physical_total is the machine's physical memory in bytes and node_bytes
 * the kernel memory one node costs.  The result is never below
 * TMPFS_MINIMUM_NODES, and a 32-bit kernel never exceeds
 * TMPFS_NODES_MAX_32.  A node cost of zero gives the minimum, because no
 * division by it is meaningful.
 */
static inline size_t
tmpfs_nodes_for_memory(
	uint64_t physical_total,
	size_t node_bytes)
{
	uint64_t share;
	uint64_t nodes;

	/* A zero cost cannot measure the share, so the minimum stands. */
	if (node_bytes == 0)
		return (size_t)TMPFS_MINIMUM_NODES;

	/* Divides before multiplying so that no step can overflow. */
	share = physical_total / TMPFS_NODE_MEMORY_SHARE;
	nodes = share / (uint64_t)node_bytes;

	/* A small machine still gets the minimum. */
	if (nodes < TMPFS_MINIMUM_NODES)
		nodes = TMPFS_MINIMUM_NODES;

#if UINTPTR_MAX == UINT32_MAX
	/* A 32-bit kernel's directly mapped memory is too narrow for more. */
	if (nodes > TMPFS_NODES_MAX_32)
		nodes = TMPFS_NODES_MAX_32;
#endif

	/* Succeeded: the nodes that fit in a size_t on this kernel. */
	return (size_t)nodes;
}

#endif
