/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe driver's reports, read through GPU_DIAGNOSE on its GPU device
 * (/dev/gpuN, the driver named "xe").
 *
 * The reports tell the state of the device and of each GT (its GuC, the
 * command transport, the submission, the resets), hand out a GT's GuC log
 * as the GuC wrote it, and list a GT's contexts one by one.
 *
 * Every structure holds fixed-width integers only and keeps its reserved
 * words zero; the status report starts with its version and size, which
 * the driver writes.
 */

#ifndef KERN_UAPI_XE_H
#define KERN_UAPI_XE_H

#include <stdint.h>
#include <uapi/gpu.h>

/*
 * The reports (gpu_diagnose.kind):
 *  - STATUS: struct xe_diagnose_status.
 *  - GUC_LOG (root): the GuC log buffer of the GT argument names (0 the
 *    primary GT, 1 the media GT), read on by offset.  It holds the
 *    firmware's own records and the kernel's GPU addresses.
 *  - CONTEXTS: struct xe_diagnose_context for each context of the GT
 *    argument names, read on by offset.
 * A GT the device does not have answers EINVAL.
 */
#define XE_DIAGNOSE_STATUS		1U
#define XE_DIAGNOSE_GUC_LOG		(GPU_DIAGNOSE_ROOT | 2U)
#define XE_DIAGNOSE_CONTEXTS		3U

/* The version struct xe_diagnose_status carries. */
#define XE_DIAGNOSE_VERSION		1U

/* The GTs a status report describes: the primary GT, then the media GT. */
#define XE_DIAGNOSE_GTS			2U

/* The context states a GT counts (the state numbers of xe_diagnose_context.state). */
#define XE_DIAGNOSE_CONTEXT_STATES	8U

/* xe_diagnose_context.flags: the context was asked to stop; its owner gave it up before the GuC let it go. */
#define XE_DIAGNOSE_CONTEXT_STOPPING	1U
#define XE_DIAGNOSE_CONTEXT_ABANDONED	2U

/*
 * One GT in the status report: whether the device has it, its GuC's state
 * (loaded, the status register, the transport on and broken), its
 * submission (on, and why new work is refused: 0, or an errno), its
 * engines, its resets, the events and strays the submission saw, and its
 * contexts by state and how many of them failed.
 */
struct xe_diagnose_gt {
	uint32_t present;
	uint32_t guc_loaded;
	uint32_t guc_status;
	uint32_t transport_enabled;
	uint32_t transport_broken;
	uint32_t submission_enabled;
	int32_t blocked;
	uint32_t engine_count;
	uint64_t resets;
	uint64_t events;
	uint64_t strays;
	uint32_t contexts[XE_DIAGNOSE_CONTEXT_STATES];
	uint32_t contexts_failed;
	uint32_t reserved;
};

/*
 * The status report: its layout's version and size, the PCI product,
 * whether the device failed and with what errno, how the last shutdown's
 * function reset ended (0, or an errno), the resets that failed, the
 * interrupts served and stray, and each GT.
 */
struct xe_diagnose_status {
	uint32_t version;
	uint32_t size;
	uint32_t product;
	uint32_t failed;
	int32_t failure;
	int32_t flr_result;
	uint64_t reset_failures;
	uint64_t interrupts;
	uint64_t interrupt_strays;
	struct xe_diagnose_gt gts[XE_DIAGNOSE_GTS];
};

/*
 * One context in the contexts report: its GuC ID, its engine (the driver's
 * engine number), its state with the GuC (0 unregistered, 1 registered,
 * 2 enabling, 3 enabled, 4 disabling, 5 deregistering, 6 lost), its error
 * (0, or an errno), its running jobs, the next seqno and the last one
 * written, its ring's head and tail, and its flags
 * (XE_DIAGNOSE_CONTEXT_*).
 */
struct xe_diagnose_context {
	uint32_t id;
	uint32_t engine;
	uint32_t state;
	int32_t error;
	uint32_t running;
	uint32_t next_seqno;
	uint32_t written_seqno;
	uint32_t ring_head;
	uint32_t ring_tail;
	uint32_t flags;
};

#endif
