/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the xe driver and the GuC firmware agree on: the firmware image's
 * header, the load parameters, the status the GuC reports while it starts,
 * the register messages, the rings and messages of the command transport,
 * and the layout of its additional data structures (ADS).  These are the
 * firmware's interface, fixed by the firmware and not chosen by the driver;
 * nothing here touches hardware.
 */

#ifndef DRIVERS_GPU_XE_GUC_ABI_H
#define DRIVERS_GPU_XE_GUC_ABI_H

#include <stddef.h>
#include <stdint.h>

/*
 * The image header (CSS) at the start of a GuC file, by byte offset: the
 * header's size and the whole module's in 32-bit words, the RSA key, modulus
 * and exponent sizes in words, the release and submission interface
 * versions (major in bits 23:16, minor in 15:8, patch in 7:0), the private
 * data the GuC needs in its ADS, and the build type in bits 3:2 of the
 * kernel information.  The header is 128 bytes; the code follows it and the
 * RSA key follows the code.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw_abi.h
 * (struct uc_css_header, struct uc_css_rsa_info, struct uc_css_guc_info,
 * CSS_SW_VERSION_UC_MAJOR, CSS_SW_VERSION_UC_MINOR, CSS_SW_VERSION_UC_PATCH,
 * CSS_UKERNEL_INFO_BUILDTYPE).
 */
#define XE_CSS_HEADER_WORDS		0x04U
#define XE_CSS_MODULE_WORDS		0x18U
#define XE_CSS_KEY_WORDS		0x1cU
#define XE_CSS_MODULUS_WORDS		0x20U
#define XE_CSS_EXPONENT_WORDS		0x24U
#define XE_CSS_RELEASE_VERSION		0x40U
#define XE_CSS_SUBMISSION_VERSION	0x44U
#define XE_CSS_PRIVATE_DATA_BYTES	0x78U
#define XE_CSS_KERNEL_INFO		0x7cU
#define XE_CSS_HEADER_BYTES		128U
#define XE_CSS_BUILD_TYPE_SHIFT		2U
#define XE_CSS_BUILD_TYPE_MASK		0x3U

/*
 * A HuC file in the code partition directory (CPD) layout, which every
 * HuC this driver loads has: a 20-byte header (its marker, the number of
 * entries in the word at 0x04, the header's length in the byte at 0x0a)
 * followed by 24-byte entries (a 12-byte name, then the entry's offset
 * from the file's start in bits 24:0 of the word at 0x0c).  The entry
 * "HUCP.man" is the manifest, whose release version is four 16-bit words
 * (major, minor, hotfix, build) at 0x24 of its 128 bytes; the entry
 * "huc_fw" is the CSS header the HuC's code and RSA key follow, as a GuC
 * file's do.  A HuC file without the marker is a bare CSS image.
 *
 * The HuC is authenticated by the GuC: the request carries the GGTT address
 * of the image's RSA key (right after its code); the HuC's status register
 * shows bit 0 once it is authenticated, within 100 ms.  The DMA engine
 * copies a HuC image with the HuC bit of its control set, to the WOPCM's
 * start.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw_abi.h
 * (struct gsc_cpd_header_v2, GSC_CPD_HEADER_MARKER, struct gsc_cpd_entry,
 * GSC_CPD_ENTRY_OFFSET_MASK, struct gsc_manifest_header, struct
 * gsc_version), drivers/gpu/drm/xe/xe_uc_fw.c (parse_headers(),
 * parse_cpd_header(): "HUCP.man" and "huc_fw"),
 * drivers/gpu/drm/xe/xe_uc_fw.h (xe_uc_fw_rsa_offset()),
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (XE_GUC_ACTION_AUTHENTICATE_HUC),
 * drivers/gpu/drm/xe/regs/xe_guc_regs.h (HUC_KERNEL_LOAD_INFO,
 * HUC_LOAD_SUCCESSFUL, HUC_UKERNEL) and drivers/gpu/drm/xe/xe_huc.c
 * (xe_huc_upload(): offset 0; xe_huc_auth(): the 100 ms wait).
 */
#define XE_CPD_MARKER			0x44504324U
#define XE_CPD_ENTRY_COUNT		0x04U
#define XE_CPD_HEADER_LENGTH		0x0aU
#define XE_CPD_HEADER_BYTES		20U
#define XE_CPD_ENTRY_BYTES		24U
#define XE_CPD_ENTRY_NAME_BYTES		12U
#define XE_CPD_ENTRY_OFFSET		0x0cU
#define XE_CPD_ENTRY_OFFSET_MASK	0x01ffffffU
#define XE_CPD_MANIFEST_VERSION		0x24U
#define XE_CPD_MANIFEST_BYTES		128U
#define XE_CPD_HUC_MANIFEST		"HUCP.man"
#define XE_CPD_HUC_CSS			"huc_fw"
#define XE_GUC_ACTION_AUTHENTICATE_HUC	0x4000U
#define XE_REG_HUC_STATUS		0x0c1dcU
#define XE_HUC_AUTHENTICATED		0x00000001U
#define XE_GUC_DMA_HUC			0x00000200U
#define XE_HUC_WOPCM_OFFSET		0U
#define XE_HUC_AUTH_TIMEOUT_US		100000U

/*
 * The oldest GuC release the interface here describes, and where the code
 * is placed in WOPCM (the GuC's stack lies below it).  An RSA key up to 256
 * bytes is written into 64 scratch registers; a larger one is read by the
 * boot ROM from the GGTT address written into the first of them.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (guc_read_css_info(): 70.29.2) and drivers/gpu/drm/xe/xe_guc.c
 * (__xe_guc_upload(): 0x2000, guc_xfer_rsa(): 256 bytes,
 * UOS_RSA_SCRATCH_COUNT).
 */
#define XE_GUC_OLDEST_MAJOR		70U
#define XE_GUC_OLDEST_MINOR		29U
#define XE_GUC_OLDEST_PATCH		2U
#define XE_GUC_CODE_WOPCM_OFFSET	0x2000U
#define XE_GUC_RSA_REGISTER_BYTES	256U
#define XE_GUC_RSA_REGISTERS		64U

/*
 * The WOPCM's fixed parts: 16 KiB kept above the HuC, 16 KiB at the start
 * of the GuC's part (8 KiB of it the stack), 36 KiB kept at the WOPCM's
 * end, and the 16 KiB alignment of the GuC's base.  The GuC's size is a
 * multiple of 4 KiB.  A split found locked is checked against the largest
 * WOPCM of the described devices, 8 MiB, as the firmware may have locked
 * it for any of them.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (WOPCM_RESERVED_SIZE, GUC_WOPCM_RESERVED, GUC_WOPCM_STACK_RESERVED,
 * WOPCM_HW_CTX_RESERVED, GUC_WOPCM_OFFSET_ALIGNMENT) and
 * drivers/gpu/drm/xe/regs/xe_guc_regs.h (GUC_WOPCM_SIZE_MASK,
 * GUC_WOPCM_OFFSET_MASK); Linux 7.2 drivers/gpu/drm/xe/xe_wopcm.c
 * lines 192 to 198 (max_wopcm_size()) and lines 233 to 247
 * (xe_wopcm_init(): a locked split is checked against it).
 */
#define XE_WOPCM_ABOVE_HUC_BYTES	(16U * 1024U)
#define XE_WOPCM_GUC_HEAD_BYTES		(16U * 1024U)
#define XE_WOPCM_GUC_STACK_BYTES	(8U * 1024U)
#define XE_WOPCM_END_BYTES		(36U * 1024U)
#define XE_WOPCM_GUC_BASE_ALIGNMENT	(16U * 1024U)
#define XE_WOPCM_GUC_SIZE_MASK		0xfffff000U
#define XE_WOPCM_GUC_BASE_MASK		0xffffc000U
#define XE_WOPCM_LOCKED_MAX_BYTES	(8U * 1024U * 1024U)

/*
 * The load parameters, one word each in the scratch registers 1 to 14 (0 is
 * cleared): the log buffer (valid, notify at half, capture in 1 MiB units,
 * the crash, debug and capture sizes less one, the address in 4 KiB pages
 * in bits 31:12), workarounds (the dual queue and the timestamp counter
 * check on leaving RC6), features, debug, the ADS address in 4 KiB pages in
 * bits 21:1, and the device and revision.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_fwif.h
 * (GUC_CTL_LOG_PARAMS, GUC_LOG_VALID, GUC_LOG_NOTIFY_ON_HALF_FULL,
 * GUC_LOG_CAPTURE_ALLOC_UNITS, GUC_LOG_CRASH, GUC_LOG_DEBUG,
 * GUC_LOG_CAPTURE, GUC_LOG_BUF_ADDR, GUC_CTL_WA, GUC_WA_DUAL_QUEUE,
 * GUC_CTL_FEATURE, GUC_CTL_ENABLE_SLPC, GUC_CTL_ENABLE_LITE_RESTORE,
 * GUC_CTL_DEBUG, GUC_LOG_DISABLED, GUC_CTL_ADS, GUC_ADS_ADDR,
 * GUC_CTL_DEVID, GUC_CTL_MAX_DWORDS).
 * Linux 7.2 drivers/gpu/drm/xe/xe_guc_fwif.h line 61
 * (GUC_WA_ENABLE_TSC_CHECK_ON_RC6).
 */
#define XE_GUC_PARAM_LOG		0U
#define XE_GUC_PARAM_WORKAROUNDS	1U
#define XE_GUC_PARAM_FEATURES		2U
#define XE_GUC_PARAM_DEBUG		3U
#define XE_GUC_PARAM_ADS		4U
#define XE_GUC_PARAM_DEVICE		5U
#define XE_GUC_PARAM_COUNT		14U
#define XE_GUC_LOG_VALID		0x00000001U
#define XE_GUC_LOG_NOTIFY_HALF		0x00000002U
#define XE_GUC_LOG_CAPTURE_IN_MIB	0x00000004U
#define XE_GUC_LOG_CRASH_SHIFT		4U
#define XE_GUC_LOG_DEBUG_SHIFT		6U
#define XE_GUC_LOG_CAPTURE_SHIFT	10U
#define XE_GUC_LOG_ADDRESS_SHIFT	12U
#define XE_GUC_WA_DUAL_QUEUE		0x00000800U
#define XE_GUC_WA_TSC_CHECK_ON_RC6	0x00400000U
#define XE_GUC_FEATURE_SLPC		0x00000004U
#define XE_GUC_FEATURE_LITE_RESTORE	0x00000010U
#define XE_GUC_DEBUG_VERBOSE_OFF	0x00000040U
#define XE_GUC_ADS_ADDRESS_SHIFT	1U

/*
 * The GuC's log buffer: a page of state headers, then the crash, debug and
 * capture logs of a release build.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_log.h
 * (CRASH_BUFFER_SIZE, DEBUG_BUFFER_SIZE, CAPTURE_BUFFER_SIZE without
 * CONFIG_DRM_XE_DEBUG_GUC) and drivers/gpu/drm/xe/xe_guc_log.c
 * (guc_log_size()).
 */
#define XE_GUC_LOG_HEADER_BYTES		(4U * 1024U)
#define XE_GUC_LOG_CRASH_BYTES		(16U * 1024U)
#define XE_GUC_LOG_DEBUG_BYTES		(64U * 1024U)
#define XE_GUC_LOG_CAPTURE_BYTES	(1024U * 1024U)

/*
 * The status register's fields while the GuC starts: the kernel's state in
 * bits 15:8 (0xf0 ready, the others listed failures) and the boot ROM's in
 * bits 7:1 (the listed failures), and bit 0 set while the GuC's core is held
 * in reset.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_guc_regs.h
 * (GS_UKERNEL_MASK, GS_BOOTROM_MASK, GS_MIA_IN_RESET) and
 * drivers/gpu/drm/xe/abi/guc_errors_abi.h (XE_GUC_LOAD_STATUS_*,
 * XE_BOOTROM_STATUS_*) as drivers/gpu/drm/xe/xe_guc.c (guc_load_done())
 * classifies them.
 */
#define XE_GUC_STATUS_KERNEL_SHIFT	8U
#define XE_GUC_STATUS_KERNEL_MASK	0xffU
#define XE_GUC_STATUS_BOOT_SHIFT	1U
#define XE_GUC_STATUS_BOOT_MASK		0x7fU
#define XE_GUC_STATUS_IN_RESET		0x00000001U
#define XE_GUC_KERNEL_READY		0xf0U

/*
 * A register message to the GuC (HXG): the origin in bit 31 (0 host, 1
 * GuC), the type in bits 30:28 (0 request; 3 busy, 5 retry, 6 failure, 7
 * success in a reply), and for a request the action in bits 15:0; a
 * success carries data in bits 27:0, a failure its error in bits 15:0 and a
 * hint in bits 27:16.  The action that reads the hardware configuration
 * table takes its GGTT address (low, high) and size; with both zero the
 * reply's data is the table's size.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_messages_abi.h (GUC_HXG_MSG_0_ORIGIN,
 * GUC_HXG_MSG_0_TYPE, GUC_HXG_TYPE_*, GUC_HXG_REQUEST_MSG_0_ACTION,
 * GUC_HXG_RESPONSE_MSG_0_DATA0, GUC_HXG_FAILURE_MSG_0_ERROR,
 * GUC_HXG_FAILURE_MSG_0_HINT), drivers/gpu/drm/xe/abi/guc_actions_abi.h
 * (XE_GUC_ACTION_GET_HWCONFIG) and drivers/gpu/drm/xe/xe_guc_hwconfig.c
 * (send_get_hwconfig()).
 */
#define XE_HXG_FROM_GUC			0x80000000U
#define XE_HXG_TYPE_SHIFT		28U
#define XE_HXG_TYPE_MASK		0x7U
#define XE_HXG_TYPE_REQUEST		0U
#define XE_HXG_TYPE_BUSY		3U
#define XE_HXG_TYPE_RETRY		5U
#define XE_HXG_TYPE_FAILURE		6U
#define XE_HXG_TYPE_SUCCESS		7U
#define XE_HXG_ACTION_MASK		0xffffU
#define XE_HXG_DATA_MASK		0x0fffffffU
#define XE_HXG_ERROR_MASK		0xffffU
#define XE_HXG_HINT_SHIFT		16U
#define XE_HXG_HINT_MASK		0xfffU
#define XE_GUC_ACTION_READ_HWCONFIG	0x4100U

/*
 * The other message types: an event the GuC sends on its own, and a
 * request that wants no reply unless it fails.  Both carry their action in
 * bits 15:0.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_messages_abi.h (GUC_HXG_TYPE_EVENT,
 * GUC_HXG_TYPE_FAST_REQUEST, GUC_HXG_EVENT_MSG_0_ACTION).
 */
#define XE_HXG_TYPE_EVENT		1U
#define XE_HXG_TYPE_POSTED		2U

/*
 * The actions that set the command transport up, both sent through the
 * message registers.  The first gives the GuC one key, length and value
 * (the key in bits 31:16 and the value's length in words, 1 or 2, in bits
 * 15:0 of the second word, the value's low and high words after it), and
 * its reply's data is 1 when the key was taken (0 for a key it does not
 * know).  The keys name each ring's GGTT address, its descriptor's and its
 * size in bytes.  The second turns the transport on (1) or off (0).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (GUC_ACTION_HOST2GUC_SELF_CFG,
 * HOST2GUC_SELF_CFG_REQUEST_MSG_1_KLV_KEY,
 * HOST2GUC_SELF_CFG_REQUEST_MSG_1_KLV_LEN, GUC_ACTION_HOST2GUC_CONTROL_CTB,
 * GUC_CTB_CONTROL_ENABLE), drivers/gpu/drm/xe/abi/guc_klvs_abi.h
 * (GUC_KLV_SELF_CFG_H2G_CTB_ADDR_KEY,
 * GUC_KLV_SELF_CFG_H2G_CTB_DESCRIPTOR_ADDR_KEY,
 * GUC_KLV_SELF_CFG_H2G_CTB_SIZE_KEY, GUC_KLV_SELF_CFG_G2H_CTB_ADDR_KEY,
 * GUC_KLV_SELF_CFG_G2H_CTB_DESCRIPTOR_ADDR_KEY,
 * GUC_KLV_SELF_CFG_G2H_CTB_SIZE_KEY, GUC_KLV_0_KEY, GUC_KLV_0_LEN) and
 * drivers/gpu/drm/xe/xe_guc.c (guc_self_cfg()).
 */
#define XE_GUC_ACTION_CONFIGURE		0x0508U
#define XE_GUC_ACTION_TRANSPORT		0x4509U
#define XE_GUC_TRANSPORT_ON		1U
#define XE_KLV_KEY_SHIFT		16U
#define XE_KLV_WORDS_MASK		0xffffU
#define XE_KLV_SEND_RING		0x0902U
#define XE_KLV_SEND_DESCRIPTOR		0x0903U
#define XE_KLV_SEND_RING_BYTES		0x0904U
#define XE_KLV_RECEIVE_RING		0x0905U
#define XE_KLV_RECEIVE_DESCRIPTOR	0x0906U
#define XE_KLV_RECEIVE_RING_BYTES	0x0907U

/*
 * The events the GuC sends that the driver acts on without contexts: a
 * crash dump it wrote into its log, and an exception it took.  Before the
 * transport is on, the GuC reports the same two in the last scratch
 * register (bit 1 the crash dump, bit 30 the exception).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h
 * (XE_GUC_ACTION_NOTIFY_CRASH_DUMP_POSTED, XE_GUC_ACTION_NOTIFY_EXCEPTION),
 * drivers/gpu/drm/xe/xe_guc_fwif.h (XE_GUC_RECV_MSG_CRASH_DUMP_POSTED,
 * XE_GUC_RECV_MSG_EXCEPTION) and drivers/gpu/drm/xe/xe_guc.c
 * (guc_handle_mmio_msg(): SOFT_SCRATCH(15)).
 */
#define XE_GUC_EVENT_CRASH_DUMP		0x8004U
#define XE_GUC_EVENT_EXCEPTION		0x8005U
#define XE_GUC_EARLY_SCRATCH		15U
#define XE_GUC_EARLY_CRASH_DUMP		0x00000002U
#define XE_GUC_EARLY_EXCEPTION		0x40000000U

/*
 * The actions that drive contexts: schedule a context's new work, set its
 * scheduling on or off (answered by an event with the ID and 1 or 0),
 * register it, deregister it (answered by an event with the ID), and set
 * its policies; the GuC's reports that it reset a context (the ID) and
 * that an engine reset failed (the GuC class, the instance and a reason);
 * and the action that sets the GuC's global scheduling policies.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (XE_GUC_ACTION_SCHED_CONTEXT,
 * XE_GUC_ACTION_SCHED_CONTEXT_MODE_SET,
 * XE_GUC_ACTION_SCHED_CONTEXT_MODE_DONE,
 * XE_GUC_ACTION_CONTEXT_RESET_NOTIFICATION,
 * XE_GUC_ACTION_ENGINE_FAILURE_NOTIFICATION,
 * XE_GUC_ACTION_HOST2GUC_UPDATE_CONTEXT_POLICIES,
 * XE_GUC_ACTION_REGISTER_CONTEXT, XE_GUC_ACTION_DEREGISTER_CONTEXT,
 * XE_GUC_ACTION_DEREGISTER_CONTEXT_DONE,
 * XE_GUC_ACTION_UPDATE_SCHEDULING_POLICIES_KLV) and
 * drivers/gpu/drm/xe/xe_guc_fwif.h (GUC_CONTEXT_DISABLE,
 * GUC_CONTEXT_ENABLE).
 */
#define XE_GUC_ACTION_SCHEDULE		0x1000U
#define XE_GUC_ACTION_SCHEDULING	0x1001U
#define XE_GUC_EVENT_SCHEDULING_DONE	0x1002U
#define XE_GUC_EVENT_CONTEXT_RESET	0x1008U
#define XE_GUC_EVENT_ENGINE_FAILURE	0x1009U
#define XE_GUC_ACTION_CONTEXT_POLICIES	0x100bU
#define XE_GUC_ACTION_REGISTER		0x4502U
#define XE_GUC_ACTION_DEREGISTER	0x4503U
#define XE_GUC_EVENT_DEREGISTER_DONE	0x4600U
#define XE_GUC_ACTION_GLOBAL_POLICIES	0x0509U
#define XE_GUC_SCHEDULING_OFF		0U
#define XE_GUC_SCHEDULING_ON		1U

/*
 * The GuC's reports of a memory fault by the hardware: the context's ID
 * (XE_GUC_ID_UNKNOWN when the GuC could not tell which context faulted)
 * and, in a second word, the fault's type, which is defined by the
 * hardware (a report without it has no type); and the GuC's notice that it captured the registers of an
 * engine after an error.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h
 * (XE_GUC_ACTION_NOTIFY_MEMORY_CAT_ERROR,
 * XE_GUC_ACTION_STATE_CAPTURE_NOTIFICATION, XE_GUC_CAT_ERR_TYPE_INVALID)
 * and drivers/gpu/drm/xe/xe_guc_fwif.h (GUC_ID_UNKNOWN).
 */
#define XE_GUC_EVENT_MEMORY_CAT_ERROR	0x6000U
#define XE_GUC_EVENT_STATE_CAPTURE	0x8002U
#define XE_GUC_ID_UNKNOWN		0xffffffffU
#define XE_GUC_CAT_ERR_TYPE_INVALID	0xdeadbeefU

/*
 * A context's registration: after the action, the flags (bit 0 a context
 * of the kernel driver, bits 2:1 the context's type, 0 for an ordinary
 * one), the ID, the GuC class, the engines it may run on as a mask of
 * logical instances, the work queue's descriptor and buffer (both zero
 * for a context that takes one ring) and size, and the descriptor (low,
 * high).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (enum
 * xe_guc_register_context_param_offsets) and
 * drivers/gpu/drm/xe/xe_guc_fwif.h (struct guc_ctxt_registration_info,
 * CONTEXT_REGISTRATION_FLAG_KMD, CONTEXT_REGISTRATION_FLAG_TYPE,
 * GUC_CONTEXT_NORMAL).
 */
#define XE_GUC_REGISTER_WORDS		12U
#define XE_GUC_REGISTER_FLAGS		1U
#define XE_GUC_REGISTER_ID		2U
#define XE_GUC_REGISTER_CLASS		3U
#define XE_GUC_REGISTER_ENGINES		4U
#define XE_GUC_REGISTER_QUEUE_SIZE	9U
#define XE_GUC_REGISTER_DESCRIPTOR_LOW	10U
#define XE_GUC_REGISTER_DESCRIPTOR_HIGH	11U
#define XE_GUC_REGISTER_KERNEL		0x00000001U

/*
 * A context's policies: after the action and the ID, one key-length word
 * (length 1) and one value per policy.  The keys set the time slice and
 * the preemption timeout (both in microseconds), the priority (0 kernel
 * high, 2 kernel normal) and the frequency hint (0 none).  A kernel
 * context of the driver's gets a time slice of 1 ms and a preemption
 * timeout of 640 ms.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/abi/guc_klvs_abi.h
 * (GUC_CONTEXT_POLICIES_KLV_ID_EXECUTION_QUANTUM,
 * GUC_CONTEXT_POLICIES_KLV_ID_PREEMPTION_TIMEOUT,
 * GUC_CONTEXT_POLICIES_KLV_ID_SCHEDULING_PRIORITY,
 * GUC_CONTEXT_POLICIES_KLV_ID_SLPM_GT_FREQUENCY),
 * drivers/gpu/drm/xe/xe_guc_fwif.h (GUC_CLIENT_PRIORITY_KMD_HIGH,
 * GUC_CLIENT_PRIORITY_KMD_NORMAL), drivers/gpu/drm/xe/xe_guc_submit.c
 * (init_policies(), xe_exec_queue_prio_to_guc[]) and
 * drivers/gpu/drm/xe/xe_hw_engine.c (hw_engine_init_early(): the time
 * slice of 1 ms, XE_HW_ENGINE_PREEMPT_TIMEOUT).
 */
#define XE_GUC_POLICY_QUANTUM		0x2001U
#define XE_GUC_POLICY_PREEMPT_TIMEOUT	0x2002U
#define XE_GUC_POLICY_PRIORITY		0x2003U
#define XE_GUC_POLICY_FREQUENCY		0x2005U
#define XE_GUC_POLICY_WORDS		10U
#define XE_GUC_PRIORITY_KERNEL_HIGH	0U
#define XE_GUC_PRIORITY_KERNEL_NORMAL	2U
#define XE_GUC_QUANTUM_US		1000U
#define XE_GUC_PREEMPT_TIMEOUT_US	640000U

/*
 * The global scheduling policy the driver sets on a GT with compute
 * engines, from submission interface 1.1.0 on: the render and compute
 * engines yield to each other for 20 percent of every 80 ms (key 0x1001,
 * two words).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/abi/guc_klvs_abi.h
 * (GUC_KLV_SCHEDULING_POLICIES_RENDER_COMPUTE_YIELD_KEY,
 * GUC_KLV_SCHEDULING_POLICIES_RENDER_COMPUTE_YIELD_LEN) and
 * drivers/gpu/drm/xe/xe_guc_submit.c (guc_init_global_schedule_policy(),
 * RC_YIELD_DURATION, RC_YIELD_RATIO).
 */
#define XE_GUC_POLICY_YIELD		0x1001U
#define XE_GUC_YIELD_PERIOD_MS		80U
#define XE_GUC_YIELD_PERCENT		20U
#define XE_GUC_YIELD_INTERFACE		0x010100U

/*
 * A TLB invalidation: the action and its answer (the seqno), then the
 * seqno (from 1, counting below 2^20) and the operation: the type in bits
 * 7:0 (0 every translation, 1 a range of one address space, 3 the GuC's
 * GGTT translations), the heavy mode (0) in bits 15:8 and bit 31 to flush
 * the caches with it.  A range adds the address space ID, the start (low,
 * high) and the length as a power of two of pages.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (XE_GUC_ACTION_TLB_INVALIDATION,
 * XE_GUC_ACTION_TLB_INVALIDATION_DONE, XE_GUC_TLB_INVAL_TYPE_SHIFT,
 * XE_GUC_TLB_INVAL_MODE_SHIFT, XE_GUC_TLB_INVAL_FLUSH_CACHE,
 * XE_GUC_TLB_INVAL_FULL, XE_GUC_TLB_INVAL_PAGE_SELECTIVE,
 * XE_GUC_TLB_INVAL_GUC, XE_GUC_TLB_INVAL_MODE_HEAVY),
 * drivers/gpu/drm/xe/xe_tlb_inval_types.h (TLB_INVALIDATION_SEQNO_MAX) and
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c (send_tlb_inval_ppgtt(): the 16 MiB
 * least range around 2 MiB pages).
 */
#define XE_GUC_ACTION_TLB		0x7000U
#define XE_GUC_EVENT_TLB_DONE		0x7001U
#define XE_GUC_TLB_EVERYTHING		0x0U
#define XE_GUC_TLB_RANGE		0x1U
#define XE_GUC_TLB_GGTT			0x3U
#define XE_GUC_TLB_MODE_SHIFT		8U
#define XE_GUC_TLB_FLUSH_CACHES		0x80000000U
#define XE_GUC_TLB_SEQNO_LIMIT		0x100000U
#define XE_GUC_TLB_WORDS_MAX		7U

/*
 * A register the GuC saves before and restores after an engine reset, in
 * an engine's register list: flag bit 0 marks a masked register (the bits
 * to change in 31:16), and bit 1 a replicated register the GuC reads
 * through the steering target in bits 16:12 (the group) and 23:20 (the
 * instance).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/abi/guc_capture_abi.h
 * (GUC_REGSET_MASKED, GUC_REGSET_STEERING_NEEDED,
 * GUC_REGSET_STEERING_GROUP, GUC_REGSET_STEERING_INSTANCE).
 */
#define XE_ADS_REGISTER_MASKED		0x00000001U
#define XE_ADS_REGISTER_STEERED		0x00000002U
#define XE_ADS_REGISTER_GROUP_SHIFT	12U
#define XE_ADS_REGISTER_GROUP_MASK	0x1fU
#define XE_ADS_REGISTER_INSTANCE_SHIFT	20U
#define XE_ADS_REGISTER_INSTANCE_MASK	0xfU

/*
 * The command transport's object: the host-to-GuC ring's descriptor at its
 * start, the GuC-to-host ring's 2 KiB in, then the host-to-GuC ring of 4
 * KiB and the GuC-to-host ring of 128 KiB.  A descriptor holds its ring's
 * head (the receiver's place) and tail (the sender's place) in 32-bit words
 * and the ring's status bits; the rest of its 64 bytes is zero.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c (the CTB
 * blob's layout, CTB_DESC_SIZE, CTB_H2G_BUFFER_SIZE, CTB_G2H_BUFFER_SIZE)
 * and drivers/gpu/drm/xe/abi/guc_communication_ctb_abi.h (struct
 * guc_ct_buffer_desc, GUC_CTB_STATUS_OVERFLOW, GUC_CTB_STATUS_UNDERFLOW,
 * GUC_CTB_STATUS_MISMATCH, GUC_CTB_STATUS_DISABLED).
 */
#define XE_CT_SEND_DESCRIPTOR		0x0000U
#define XE_CT_RECEIVE_DESCRIPTOR	0x0800U
#define XE_CT_SEND_RING			0x1000U
#define XE_CT_SEND_RING_BYTES		(4U * 1024U)
#define XE_CT_RECEIVE_RING		(XE_CT_SEND_RING + XE_CT_SEND_RING_BYTES)
#define XE_CT_RECEIVE_RING_BYTES	(128U * 1024U)
#define XE_CT_BYTES			(XE_CT_RECEIVE_RING + XE_CT_RECEIVE_RING_BYTES)
#define XE_CT_DESCRIPTOR_BYTES		64U
#define XE_CT_DESCRIPTOR_HEAD		0U
#define XE_CT_DESCRIPTOR_TAIL		4U
#define XE_CT_DESCRIPTOR_STATUS		8U
#define XE_CT_STATUS_OVERFLOW		0x1U
#define XE_CT_STATUS_UNDERFLOW		0x2U
#define XE_CT_STATUS_MISMATCH		0x4U
#define XE_CT_STATUS_DISABLED		0x8U

/*
 * A message in a ring: a header word with the fence in bits 31:16, the
 * format in bits 15:12 (0, a register message follows) and the following
 * words' count in bits 7:0, at most 255.  The fence is the driver's: it
 * comes back in the reply.  The driver counts its fences in bits 14:0 and
 * sets bit 15 on a request it wants no reply to, so a reply that names one
 * is a failure report.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_communication_ctb_abi.h (GUC_CTB_MSG_0_FENCE,
 * GUC_CTB_MSG_0_FORMAT, GUC_CTB_FORMAT_HXG, GUC_CTB_MSG_0_NUM_DWORDS,
 * GUC_CTB_MAX_DWORDS) and drivers/gpu/drm/xe/xe_guc_ct.c (CT_SEQNO_MASK,
 * CT_SEQNO_UNTRACKED).
 */
#define XE_CT_FENCE_SHIFT		16U
#define XE_CT_FENCE_MASK		0xffffU
#define XE_CT_FORMAT_SHIFT		12U
#define XE_CT_FORMAT_MASK		0xfU
#define XE_CT_FORMAT_REGISTER		0U
#define XE_CT_WORDS_MASK		0xffU
#define XE_CT_MESSAGE_WORDS		(1U + 255U)
#define XE_CT_FENCE_COUNTER_MASK	0x7fffU
#define XE_CT_FENCE_UNTRACKED		0x8000U

/*
 * What one message read from the GuC-to-host ring is.
 */
enum xe_ct_kind {
	XE_CT_REPLY = 0,
	XE_CT_EVENT
};

/*
 * One message read from the GuC-to-host ring, taken apart: its kind, the
 * fence and register message type of a reply, its data (the success's
 * data, the failure's error and hint, or the retry's or busy reply's
 * auxiliary bits), and an event's action and payload, which points into
 * the message read.
 */
struct xe_ct_message {
	enum xe_ct_kind kind;
	unsigned fence;
	unsigned type;
	uint32_t data;
	uint32_t error;
	uint32_t hint;
	unsigned action;
	const uint32_t *payload;
	unsigned payload_words;
};

/*
 * The ADS blob's fixed part, by byte offset from its start.  First the
 * ADS proper: the per-engine register lists (16 classes of 32 instances, 8
 * bytes each), the GGTT addresses of the scheduling policies and the system
 * information, the golden context addresses and engine state sizes per
 * class, the private data's address and the capture lists.  Then the
 * policies, the system information (the engine mapping table of bytes, the
 * enabled engine masks per class, and the generic words, of which word 2 is
 * the doorbells per SQIDI), the engine usage records and the unified memory
 * parameters.  Whatever the driver adds (register lists, golden contexts,
 * capture lists, the private data) follows the fixed part.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (struct __guc_ads_blob), drivers/gpu/drm/xe/xe_guc_fwif.h (struct
 * guc_ads, struct guc_policies, struct guc_gt_system_info, struct
 * guc_engine_usage, struct guc_um_init_params, GUC_MAX_ENGINE_CLASSES,
 * GUC_MAX_INSTANCES_PER_CLASS, GUC_GENERIC_GT_SYSINFO_MAX,
 * GUC_GENERIC_GT_SYSINFO_DOORBELL_COUNT_PER_SQIDI, GUC_UM_HW_QUEUE_MAX) and
 * drivers/gpu/drm/xe/abi/guc_capture_abi.h (struct guc_mmio_reg_set,
 * GUC_CAPTURE_LIST_INDEX_MAX).
 */
#define XE_ADS_CLASSES			16U
#define XE_ADS_INSTANCES		32U
#define XE_ADS_REGISTER_LISTS		0U
#define XE_ADS_POLICIES_ADDRESS		4100U
#define XE_ADS_SYSTEM_INFO_ADDRESS	4104U
#define XE_ADS_GOLDEN_CONTEXTS		4116U
#define XE_ADS_ENGINE_STATE_SIZES	4180U
#define XE_ADS_PRIVATE_DATA_ADDRESS	4244U
#define XE_ADS_UNIFIED_MEMORY_ADDRESS	4248U
#define XE_ADS_CAPTURE_INSTANCE		4252U
#define XE_ADS_CAPTURE_CLASS		4380U
#define XE_ADS_CAPTURE_GLOBAL		4508U
#define XE_ADS_BYTES			4572U
#define XE_ADS_POLICIES			4572U
#define XE_ADS_POLICY_PROMOTE_TIME	64U
#define XE_ADS_POLICY_VALID		68U
#define XE_ADS_POLICY_WORK_ITEMS	72U
#define XE_ADS_POLICY_FLAGS		76U
#define XE_ADS_POLICIES_BYTES		96U
#define XE_ADS_SYSTEM_INFO		4668U
#define XE_ADS_INFO_MAPPING		0U
#define XE_ADS_INFO_ENGINE_MASKS	512U
#define XE_ADS_INFO_GENERIC		576U
#define XE_ADS_INFO_DOORBELLS		(576U + 2U * 4U)
#define XE_ADS_SYSTEM_INFO_BYTES	640U
#define XE_ADS_ENGINE_USAGE		5308U
#define XE_ADS_ENGINE_USAGE_BYTES	16384U
#define XE_ADS_UNIFIED_MEMORY		21692U
#define XE_ADS_UNIFIED_MEMORY_BYTES	128U
#define XE_ADS_FIXED_BYTES		21820U

/*
 * The scheduling policies the driver gives: the time before a waiting
 * context's priority is raised, and the most work items per context.  An
 * unused mapping table entry holds the instance count.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_fwif.h
 * (GLOBAL_POLICY_DEFAULT_DPC_PROMOTE_TIME_US, GLOBAL_POLICY_MAX_NUM_WI) and
 * drivers/gpu/drm/xe/xe_guc_ads.c (guc_policies_init(),
 * guc_mapping_table_init_invalid()).
 */
#define XE_ADS_PROMOTE_TIME_US		500000U
#define XE_ADS_WORK_ITEMS		15U
#define XE_ADS_UNMAPPED			32U

/*
 * The rest of the ADS proper: the GGTT address (low, high) and size of the
 * workaround list, a list of key-length words each followed by its data
 * words.  An engine's register list (address and count) is 8 bytes; each
 * register in it is 16 (offset, the GuC's saved value, flags and mask).
 * The capture lists are indexed by owner (the function itself and its
 * virtual functions) and by capture class (render with compute, video,
 * video enhancement, copy, the security engine); a capture list with no
 * registers is zero bytes.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_fwif.h
 * (struct guc_ads: wa_klv_addr_lo, wa_klv_addr_hi, wa_klv_size),
 * drivers/gpu/drm/xe/abi/guc_capture_abi.h (struct guc_mmio_reg, struct
 * guc_mmio_reg_set, GUC_CAPTURE_LIST_INDEX_MAX, GUC_CAPTURE_LIST_CLASS_MAX)
 * and drivers/gpu/drm/xe/xe_guc_capture.c (xe_guc_capture_getnullheader()).
 */
#define XE_ADS_WORKAROUNDS_LOW		4516U
#define XE_ADS_WORKAROUNDS_HIGH		4520U
#define XE_ADS_WORKAROUNDS_SIZE		4524U
#define XE_ADS_REGISTER_LIST_BYTES	8U
#define XE_ADS_REGISTER_BYTES		16U
#define XE_ADS_CAPTURE_OWNERS		2U
#define XE_ADS_CAPTURE_CLASSES		5U

/*
 * The GuC's engine classes, which index the ADS's per-class tables:
 * render, video, video enhancement, copy, compute and the security engine.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_fwif.h
 * (GUC_RENDER_CLASS, GUC_VIDEO_CLASS, GUC_VIDEOENHANCE_CLASS,
 * GUC_BLITTER_CLASS, GUC_COMPUTE_CLASS, GUC_GSC_OTHER_CLASS).
 */
#define XE_GUC_CLASS_RENDER		0U
#define XE_GUC_CLASS_VIDEO		1U
#define XE_GUC_CLASS_ENHANCE		2U
#define XE_GUC_CLASS_COPY		3U
#define XE_GUC_CLASS_COMPUTE		4U
#define XE_GUC_CLASS_SECURITY		5U

/*
 * The workarounds the ADS can ask the GuC to apply, by key.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/abi/guc_klvs_abi.h
 * (GUC_WORKAROUND_KLV_ID_GAM_PFQ_SHADOW_TAIL_POLLING,
 * GUC_WORKAROUND_KLV_ID_DISABLE_MTP_DURING_ASYNC_COMPUTE,
 * GUC_WA_KLV_NP_RD_WRITE_TO_CLEAR_RCSM_AT_CGP_LATE_RESTORE,
 * GUC_WORKAROUND_KLV_ID_BACK_TO_BACK_RCS_ENGINE_RESET,
 * GUC_WA_KLV_RESET_BB_STACK_PTR_ON_VF_SWITCH).
 * Linux 7.2 drivers/gpu/drm/xe/abi/guc_klvs_abi.h line 497
 * (GUC_WORKAROUND_KLV_BLOCK_INTERRUPTS_WHEN_MGSR_BLOCKED).
 */
#define XE_GUC_WA_BLOCK_INTERRUPTS_MGSR	0x9002U
#define XE_GUC_WA_SHADOW_TAIL_POLLING	0x9005U
#define XE_GUC_WA_NO_MTP_ASYNC_COMPUTE	0x9007U
#define XE_GUC_WA_RCSM_LATE_RESTORE	0x9008U
#define XE_GUC_WA_RCS_RESET_PAIR	0x9009U
#define XE_GUC_WA_STACK_RESET_SWITCH	0x900bU

/*
 * The room the driver keeps in the ADS: for each engine a register list of
 * up to 32 registers, 64 pages for the golden contexts, one page for the
 * workaround list and one for the capture lists.  The golden room holds
 * the largest set of the described IPs, a render and a compute context of
 * 14 pages each and a two-page copy context, with room to spare.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_gt_lrc_size(): the context sizes the golden room is measured
 * against).
 */
#define XE_ADS_REGISTERS_PER_ENGINE	32U
#define XE_ADS_GOLDEN_BYTES		(64U * 4096U)
#define XE_ADS_WORKAROUND_BYTES		4096U
#define XE_ADS_CAPTURE_BYTES		4096U

/*
 * A workaround the GuC applies when the ADS lists it: its key, the oldest
 * GuC release that knows it (major in bits 23:16, minor in 15:8, patch in
 * 7:0), and its data words.
 */
struct xe_guc_workaround {
	uint16_t key;
	uint32_t oldest_release;
	unsigned words;
	uint32_t data[2];
};

/*
 * Where each part of an ADS object begins, by byte offset: the register
 * lists right after the fixed part, then, each on a page, the golden
 * contexts, the workaround list, the capture lists and the private data
 * the GuC image asks for; and the object's whole size.
 */
struct xe_ads_layout {
	uint32_t register_lists;
	uint32_t golden;
	uint32_t workarounds;
	uint32_t capture;
	uint32_t private_data;
	uint32_t bytes;
};

/*
 * One register in an engine's register list: its offset and its flags.
 */
struct xe_ads_register {
	uint32_t offset;
	uint32_t flags;
};

/*
 * The registers the GuC saves and restores around a reset of one engine,
 * named by its GuC class and physical instance.
 */
struct xe_ads_engine_registers {
	unsigned guc_class;
	unsigned instance;
	const struct xe_ads_register *registers;
	unsigned count;
};

/*
 * What a full ADS describes of its GT: the engines by GuC class (physical
 * instance bits), the doorbells each SQIDI has, the GuC release (major in
 * bits 23:16, minor in 15:8, patch in 7:0) the workarounds are checked
 * against, and the workarounds of the GT's IP; per GuC class the size of
 * the class's golden image (0 for none) and where its engine state starts;
 * and the register list of each engine.
 */
struct xe_ads_config {
	uint32_t engine_masks[XE_ADS_CLASSES];
	uint32_t doorbells;
	uint32_t release;
	const struct xe_guc_workaround *workarounds;
	unsigned workaround_count;
	uint32_t golden_bytes[XE_ADS_CLASSES];
	uint32_t engine_state_offset;
	const struct xe_ads_engine_registers *engine_registers;
	unsigned engine_register_count;
};

/*
 * What a GuC image's header says.
 */
struct xe_guc_image_info {
	unsigned major;
	unsigned minor;
	unsigned patch;
	unsigned interface_major;
	unsigned interface_minor;
	unsigned interface_patch;
	unsigned build_type;
	uint32_t code_bytes;
	uint32_t rsa_bytes;
	uint32_t private_data_bytes;
};

/*
 * Reads a GuC image's header and checks that the image holds the header,
 * the code and the RSA key it describes.  Returns 0, EINVAL for an image
 * too short or inconsistent, or ENOTSUP for a release older than the
 * interface here describes.
 */
int
drv_xe_guc_image_parse(
	const uint8_t *image,
	size_t bytes,
	struct xe_guc_image_info *info);

/*
 * What a HuC file holds: the release its manifest names (its CSS header's
 * when it has no manifest), whether it is in the CPD layout, where its CSS
 * header starts, and the code and RSA key that follow the header.  The
 * DMA copies the header and the code; the key lies at css_offset + the
 * header + code_bytes.
 */
struct xe_huc_image_info {
	unsigned major;
	unsigned minor;
	unsigned patch;
	unsigned cpd;
	uint32_t css_offset;
	uint32_t code_bytes;
	uint32_t rsa_bytes;
};

/*
 * Reads a HuC file's headers: the CPD directory, its manifest and the CSS
 * header of its code, or a bare CSS header.  Returns 0, or EINVAL for a
 * file too short or inconsistent (a missing entry, an entry past the end,
 * a CSS header that does not describe the bytes after it).
 */
int
drv_xe_huc_image_parse(
	const uint8_t *image,
	size_t bytes,
	struct xe_huc_image_info *info);

/*
 * Splits the WOPCM between the HuC (at the bottom) and the GuC.  Returns 0
 * with the GuC's base and size, or E2BIG when the parts do not fit.
 */
int
drv_xe_wopcm_partition(
	uint32_t wopcm_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes,
	uint32_t *guc_base,
	uint32_t *guc_bytes);

/*
 * Checks that a GuC part of the WOPCM (computed, or found locked) holds the
 * GuC and leaves room below for the HuC.  Returns 0 or E2BIG.
 */
int
drv_xe_wopcm_check(
	uint32_t wopcm_bytes,
	uint32_t guc_base,
	uint32_t guc_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes);

/*
 * Finds a key of the GuC's hardware configuration table and reads its
 * first value.  Returns 0 with the value, ENOENT when the table does not
 * hold the key, or EINVAL for a table whose entry runs past its end.
 */
int
drv_xe_hwconfig_find(
	const uint32_t *table,
	size_t bytes,
	uint32_t key,
	uint32_t *value);

/*
 * Writes a minimal ADS blob, without engines: the policies, an unmapped
 * engine table, the doorbell count, and the GGTT addresses of its parts
 * (the blob is at ads_address, the private data at private_offset into it).
 * The blob must be at least XE_ADS_FIXED_BYTES and is zeroed first.
 */
void
drv_xe_ads_build_minimal(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	uint32_t private_offset,
	uint32_t doorbells);

/*
 * Works out where the parts of an ADS object go for a GT with the given
 * number of engines and an image asking for the given private data.
 * Returns 0, or E2BIG for an object past 4 GiB.
 */
int
drv_xe_ads_layout(
	unsigned engines,
	uint32_t private_data_bytes,
	struct xe_ads_layout *layout);

/*
 * Sorts a GT's engines (bits of platform.h) into the GuC's classes, each a
 * mask of physical instances.  Returns how many engines were sorted.
 */
unsigned
drv_xe_ads_engine_masks(
	uint64_t engine_mask,
	uint32_t *masks);

/*
 * Writes a full ADS blob: the policies, the engines' masks and mapping
 * table, the doorbells, the workarounds the GuC release knows, capture
 * lists without registers, the engines' register lists, the golden
 * images' addresses and engine state sizes (the images themselves are
 * copied in later, at drv_xe_ads_golden_offset()), and the GGTT addresses
 * of its parts (the blob is at ads_address).  The blob must be
 * layout->bytes long and is zeroed first.  Returns 0, or E2BIG when the
 * workarounds, the register lists or the golden images do not fit their
 * room.
 */
int
drv_xe_ads_build_full(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config);

/*
 * Reports where in the ADS blob a GuC class's golden image goes.  Returns
 * 0 with the offset, or ENOENT for a class without a golden image.
 */
int
drv_xe_ads_golden_offset(
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config,
	unsigned guc_class,
	uint32_t *offset);

/*
 * Writes a context's registration (XE_GUC_REGISTER_WORDS words): its ID,
 * GuC class, engines it may run on (logical instance bits) and descriptor.
 */
void
drv_xe_guc_register_message(
	uint32_t *message,
	unsigned id,
	unsigned guc_class,
	uint32_t engines,
	uint64_t descriptor);

/*
 * Writes a context's policies (XE_GUC_POLICY_WORDS words): its ID, time
 * slice, preemption timeout and priority, and no frequency hint.
 */
void
drv_xe_guc_policies_message(
	uint32_t *message,
	unsigned id,
	uint32_t quantum_us,
	uint32_t preempt_timeout_us,
	uint32_t priority);

/*
 * Writes a TLB invalidation (at most XE_GUC_TLB_WORDS_MAX words): of the
 * GuC's GGTT translations (ggtt nonzero), of every translation (length 0),
 * or of a range of one address space, widened to an aligned power of two
 * of at least a page (16 MiB once it reaches 2 MiB).  Returns the number of
 * words.
 */
unsigned
drv_xe_guc_tlb_message(
	uint32_t *message,
	uint32_t seqno,
	unsigned ggtt,
	uint32_t address_space,
	uint64_t start,
	uint64_t length);

/*
 * Builds a ring message's header word: the fence and the number of words
 * that follow.
 */
uint32_t
drv_xe_ct_header(
	unsigned fence,
	unsigned words);

/*
 * Writes one message at a ring's tail, given the receiver's head (both in
 * words).  Returns 0 with the tail moved past the message; EAGAIN when the
 * message would have run past the ring's end, so the rest of the ring was
 * filled with empty messages and the tail is back at 0 (write again);
 * ENOSPC when the ring has no room for it yet; or EPROTO for a head or tail
 * outside the ring.
 */
int
drv_xe_ct_ring_write(
	uint32_t *ring,
	uint32_t ring_words,
	uint32_t head,
	uint32_t *tail,
	const uint32_t *message,
	uint32_t words);

/*
 * Reads one message at a ring's head, given the sender's tail (both in
 * words), into a buffer of XE_CT_MESSAGE_WORDS.  Returns 0 with the
 * message's words (0 for an empty ring) and the head moved past it, or
 * EPROTO for a head or tail outside the ring or a message longer than what
 * the sender wrote.
 */
int
drv_xe_ct_ring_read(
	const uint32_t *ring,
	uint32_t ring_words,
	uint32_t *head,
	uint32_t tail,
	uint32_t *message,
	uint32_t *words);

/*
 * Takes apart a message read from the GuC-to-host ring.  Returns 0, or
 * EPROTO for a message not in the register format, not from the GuC, too
 * short or of a type the GuC does not send.
 */
int
drv_xe_ct_parse(
	const uint32_t *message,
	uint32_t words,
	struct xe_ct_message *parsed);

/*
 * Classifies a status register value of a starting GuC: 1 ready, -1 a
 * failure the GuC or its boot ROM reported, 0 still starting.
 */
int
drv_xe_guc_status_done(
	uint32_t status);

/*
 * The GuC's power management (SLPC): its request action, the event and
 * the count of its arguments in the request's first word (bits 15:8 and
 * 7:0), its events (reset with the shared data's address, query of the
 * task state, set of a parameter), its parameters (the lowest and highest
 * unsliced frequency in MHz, the strategies, the power profile), the
 * strategy that favors compute, the base power profile, its global states
 * (running), and the action that hands the render C-states to the GuC.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_slpc_abi.h
 * (GUC_ACTION_HOST2GUC_PC_SLPC_REQUEST, HOST2GUC_PC_SLPC_REQUEST_MSG_1_EVENT_ID,
 * HOST2GUC_PC_SLPC_REQUEST_MSG_1_EVENT_ARGC, SLPC_EVENT_RESET,
 * SLPC_EVENT_QUERY_TASK_STATE, SLPC_EVENT_PARAMETER_SET,
 * SLPC_PARAM_GLOBAL_MIN_GT_UNSLICE_FREQ_MHZ,
 * SLPC_PARAM_GLOBAL_MAX_GT_UNSLICE_FREQ_MHZ, SLPC_PARAM_STRATEGIES,
 * SLPC_PARAM_POWER_PROFILE, SLPC_OPTIMIZED_STRATEGY_COMPUTE,
 * SLPC_POWER_PROFILE_BASE, SLPC_GLOBAL_STATE_RUNNING,
 * GUC_ACTION_HOST2GUC_SETUP_PC_GUCRC, GUCRC_HOST_CONTROL,
 * GUCRC_FIRMWARE_CONTROL).
 */
#define XE_GUC_ACTION_POWER		0x3003U
#define XE_POWER_EVENT_SHIFT		8U
#define XE_POWER_EVENT_RESET		0U
#define XE_POWER_EVENT_QUERY		5U
#define XE_POWER_EVENT_SET		6U
#define XE_POWER_PARAM_MIN_MHZ		6U
#define XE_POWER_PARAM_MAX_MHZ		7U
#define XE_POWER_PARAM_STRATEGIES	26U
#define XE_POWER_PARAM_PROFILE		27U
#define XE_POWER_STRATEGY_COMPUTE	0x00000001U
#define XE_POWER_PROFILE_BASE		0U
#define XE_POWER_STATE_RUNNING		3U
#define XE_GUC_ACTION_RENDER_SLEEP	0x3004U
#define XE_RENDER_SLEEP_HOST		0U
#define XE_RENDER_SLEEP_FIRMWARE	1U

/*
 * The power management's shared data: its size (two pages), and where the
 * size, the global state and the task state's frequency word (the highest
 * unsliced frequency in bits 7:0, the lowest in bits 15:8, both in the
 * frequency's raw units) sit in it.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_slpc_abi.h (struct slpc_shared_data,
 * struct slpc_shared_data_header, struct slpc_task_state_data,
 * SLPC_SHARED_DATA_SIZE_BYTE_HEADER,
 * SLPC_SHARED_DATA_SIZE_BYTE_PLATFORM_INFO, SLPC_MAX_UNSLICE_FREQ_MASK,
 * SLPC_MIN_UNSLICE_FREQ_MASK).
 */
#define XE_POWER_DATA_BYTES		8192U
#define XE_POWER_DATA_SIZE		0U
#define XE_POWER_DATA_STATE		4U
#define XE_POWER_DATA_FREQUENCY		132U
#define XE_POWER_MAX_SHIFT		0U
#define XE_POWER_MIN_SHIFT		8U
#define XE_POWER_FREQUENCY_MASK		0xffU

/*
 * How long the GuC's management may take to run after its reset: the
 * usual bound, then the longest the driver waits.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (SLPC_RESET_TIMEOUT_MS, SLPC_RESET_EXTENDED_TIMEOUT_MS).
 */
#define XE_POWER_START_MS		5U
#define XE_POWER_START_LONGEST_MS	1000U

/*
 * The host-to-GuC action that drops what the GuC keeps of the driver
 * before a sleep.  It is sent over the register path as one word with no
 * data; after the GuC answers, the driver treats the GuC as reset and
 * loads it again on the wake.
 *
 * Value referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/abi/guc_actions_abi.h (XE_GUC_ACTION_CLIENT_SOFT_RESET).
 */
#define XE_H2G_DROP_CLIENT_STATE	0x5507U

/*
 * Builds the first word of a power management request: the event and the
 * count of its arguments.
 */
uint32_t
drv_xe_power_event(
	unsigned event,
	unsigned arguments);

/*
 * Converts a frequency in the hardware's raw units (50/3 MHz) to MHz,
 * rounded to the nearest.
 */
uint32_t
drv_xe_frequency_decode(
	uint32_t raw);

#endif
