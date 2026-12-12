/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 video commands of the executor's decode: the MFX commands of an
 * H.264 VLD decode in the short format driver interface and the HCP
 * commands of an H.265 decode in the long format, with the MI and VD
 * commands around them -- the command opcodes and packet lengths, and the
 * dwords and bits of the fields the decodes program.
 *
 * A video command's header dword is
 *   (Command Type 3 << 29) | (Pipeline 2 << 27) | (Media Command Opcode << 24) |
 *   (SubOpcode A << 21) | (SubOpcode B << 16) | (DWord Length = dwords - 2)
 * and the high sixteen bits are the opcode constants below; the MI commands
 * and MFX_WAIT, whose headers have another form, are given as whole header
 * dwords.  A field at bit b of the command is bit (b % 32) of dword
 * (b / 32).  An address field keeps the address's own bits where they are.
 * The memory object control state of an address is not kept here: the
 * caller gives it.
 *
 * Every name here starts with XE_VCMD_; the constants of the decodes
 * themselves (XE_VIDEO_*) live in vk-video-h264.h, vk-video-h265.h,
 * vk-video-mfx.h and vk-video-hcp.h.
 *
 * XXX: only the header's form is defined yet.  Still to come, each with
 * its opcode, its _DWORDS and the fields the builders write: MI_FLUSH_DW,
 * MI_FORCE_WAKEUP, MFX_WAIT, VD_CONTROL_STATE, MFX_PIPE_MODE_SELECT,
 * MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE,
 * MFX_BSP_BUF_BASE_ADDR_STATE, MFX_QM_STATE, MFX_AVC_IMG_STATE,
 * MFX_AVC_DIRECTMODE_STATE, MFD_AVC_PICID_STATE, MFD_AVC_DPB_STATE,
 * MFX_AVC_REF_IDX_STATE, MFX_AVC_WEIGHTOFFSET_STATE, MFX_AVC_SLICE_STATE,
 * MFD_AVC_BSD_OBJECT, HCP_PIPE_MODE_SELECT, HCP_SURFACE_STATE,
 * HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE, HCP_QM_STATE,
 * HCP_FQM_STATE, HCP_PIC_STATE, HCP_TILE_STATE, HCP_REF_IDX_STATE,
 * HCP_WEIGHTOFFSET_STATE, HCP_SLICE_STATE, HCP_BSD_OBJECT, and the memory
 * address attributes dword that follows an address.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GENXML_VIDEO_H
#define DRIVERS_GPU_XE_VK_VK_GENXML_VIDEO_H

#include <stdint.h>

/* Builds a video command header from an opcode and the packet's dword count. */
#define XE_VCMD_HEADER(opcode, dwords)	(((uint32_t)(opcode) << 16) | ((dwords) - 2U))

#endif
