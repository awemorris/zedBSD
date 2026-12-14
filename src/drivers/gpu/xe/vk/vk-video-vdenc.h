/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The H.264 encoder of the media GT: the Xe2 VDEnc + MFX command builder,
 * the layout of an encode session's scratch binding, and the packers of
 * the H.264 headers an encode writes (Annex-B SPS and PPS, and the slice
 * header the PAK inserts before the slice data).
 *
 * vk-video.c resolves an encode -- its parameter sets, its picture, its
 * reference and the GPU addresses of everything the encoder reads and
 * writes -- into a struct xe_video_vdenc_encode, and the builder writes
 * the commands of that one frame into a batch.  The module reads nothing
 * else: it touches no object, takes no lock and allocates nothing, so it
 * can be run and compared on the host.
 *
 * What the encoder takes: constant QP (no bit rate control, so the HuC is
 * not used), one slice a frame, I and P frames with at most one L0
 * reference, 8-bit 4:2:0 progressive frames of the Baseline, Main and High
 * profiles up to 4096 x 4096 samples and 36864 macroblocks (the limits of
 * vk-video-h264.h).  The source, the reconstruction and every reference
 * picture are Tile4 NV12 images (the only layout a video image has).
 *
 * Conventions of this module:
 *
 *  - Errors are uapi/errno.h values: EINVAL for an input outside what the
 *    function takes, ENOBUFS for an output buffer too small.  The checks
 *    of drv_xe_video_vdenc_check_sets() come back as a reason string, as
 *    drv_xe_video_mfx_check_sets() does for a decode.
 *  - No undefined arithmetic: every size is computed from inputs the
 *    function has bounded first, products that can pass 32 bits are made
 *    in 64 bits, a signed value is written to the bitstream through its
 *    H.264 mapping (9.1.1, never a shift of a negative value), and a value
 *    written in v bits is masked to those bits.
 *  - ANSI C as plan/coding-style.md has it; no kernel header but the
 *    executor's own and uapi/errno.h.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_VIDEO_VDENC_H
#define DRIVERS_GPU_XE_VK_VK_VIDEO_VDENC_H

#include "vk-batch.h"
#include "vk-video-h264.h"
#include "vk-video-mfx.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The most dwords the commands of one frame take, the batch's end
 * included.  The commands of drv_xe_video_vdenc_build() add up to 604
 * dwords for a P frame whose slice header takes the 64 bytes below (the
 * sum is in the description of the function); the rest is margin.  The
 * session's batch (XE_VIDEO_BATCH_BYTES, 8192 dwords) holds it.
 */
#define XE_VIDEO_VDENC_MAX_DWORDS	1024U

/*
 * The largest Annex-B SPS or PPS the packers write, in bytes, start code
 * included.  An SPS the checks take has at most 208 bits (26 bytes) of
 * RBSP (the longest Exp-Golomb codes of every field H.264 7.3.2.1.1 has,
 * the cropping offsets bounded by the picture), and emulation prevention
 * adds at most one byte for every two, so 44 bytes in all; a PPS is
 * shorter.  The margin leaves the packers' bound checks to say ENOBUFS.
 */
#define XE_VIDEO_VDENC_PS_MAX_BYTES	256U

/*
 * The largest slice header the packer writes, in bytes: the start code
 * (4), the NAL header (1) and at most 131 bits of slice_header() (the
 * longest code of every field H.264 7.3.3 has, with the bounds of the
 * checks), 22 bytes in all, with room to spare in whole dwords.
 */
#define XE_VIDEO_VDENC_SLICE_HDR_MAX	64U

/* The slice types the encoder writes (H.264 Table 7-6, slice_type 0 and 2). */
#define XE_VIDEO_SLICE_P		0U
#define XE_VIDEO_SLICE_I		2U

/*
 * The sizes of the fixed regions of an encode session's scratch binding,
 * in bytes: the MFX frame statistics stream-out, the MFX macroblock status
 * and the VDEnc statistics stream-out.  Each is one page, more than the
 * encoder writes for one slice of one frame.
 */
#define XE_VIDEO_VDENC_STREAMOUT_BYTES	4096U
#define XE_VIDEO_VDENC_MB_STATUS_BYTES	4096U
#define XE_VIDEO_VDENC_STATS_BYTES	4096U

/* The VDEnc row store: one 64-byte cache line for each macroblock column of the widest picture. */
#define XE_VIDEO_VDENC_ROW_STORE_MB_BYTES	64U

/*
 * One reference picture of an encode, in the order of the encode's
 * pReferenceSlots[].
 *
 * vk-video.c fills it from the reference slot and its image view; the
 * builder reads it.  slot_index is the DPB slot (0 to the session's slots
 * minus one), frame_num and poc the slot's StdVideoEncodeH264ReferenceInfo
 * FrameNum and PicOrderCnt, picture the GPU address of the slot's picture
 * (the Y plane of its Tile4 NV12 image) and ds_picture the GPU address of
 * the slot's 4x down-scaled surface in the scratch binding
 * (drv_xe_video_vdenc_scratch_layout()), never 0.
 */
struct xe_video_vdenc_reference {
	int32_t slot_index;
	uint32_t frame_num;
	int32_t poc;
	uint64_t picture;
	uint64_t ds_picture;
};

/*
 * The geometry of a picture's 4x down-scaled surface, which the encoder
 * writes for the reconstruction and reads for a reference: an NV12 surface
 * in Tile4 whose chroma plane starts at row `height`.
 *
 * width is in samples, a multiple of 16; height in rows, a multiple of 64
 * (twice a 32-row aligned luma height, so the chroma plane starts on a
 * tile row); pitch in bytes, a multiple of 128 and at least width; bytes
 * is the size of the surface (luma and chroma), a multiple of 4096.  All
 * four are written by drv_xe_video_vdenc_ds_layout() and read by the
 * scratch layout and the builder.
 */
struct xe_video_vdenc_ds_layout {
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t bytes;
};

/*
 * Where each region of an encode session's scratch binding starts, in
 * bytes from the binding's start, and how large the binding must be.
 *
 * The regions do not overlap, each starts on a 4096-byte boundary and all
 * end within `bytes`: the stream-out, the macroblock status, the VDEnc row
 * store (row_store_bytes long), the VDEnc statistics, then one 4x
 * down-scaled surface for each DPB slot, ds_slice_bytes apart, slot 0
 * first (ds_slots of them).  Written by drv_xe_video_vdenc_scratch_layout();
 * read by vk-video.c, which sizes the binding with `bytes` and resolves the
 * addresses of an encode with the offsets.
 */
struct xe_video_vdenc_scratch {
	uint32_t streamout_offset;
	uint32_t mb_status_offset;
	uint32_t row_store_offset;
	uint32_t row_store_bytes;
	uint32_t stats_offset;
	uint32_t ds_offset;
	uint32_t ds_slice_bytes;
	uint32_t ds_slots;
	uint32_t bytes;
};

/*
 * The slice of one encode (the encoder writes one slice a frame).
 *
 * vk-video.c fills it from the slice's StdVideoEncodeH264SliceHeader and
 * constantQp and from the encode's reference; the packer and the builder
 * read it.  Ranges (checked by drv_xe_video_vdenc_pack_slice_header(), the
 * builder takes only what it took):
 *
 *  - slice_type: XE_VIDEO_SLICE_I, or XE_VIDEO_SLICE_P with one reference.
 *  - first_mb_in_slice: 0 (one slice a frame).
 *  - qp: the constant QP, 0 to 51 (H.264 7.4.3, SliceQPY for 8 bits).
 *  - cabac_init_idc: 0 to 2; disable_deblocking_filter_idc: 0 to 2.
 *  - slice_alpha_c0_offset_div2, slice_beta_offset_div2: -6 to 6.
 *  - num_ref_idx_l0_active_minus1: 0 (one L0 reference) for a P slice,
 *    unused for an I slice.
 *  - l0_slot, l0_frame_num, l0_poc: the L0 reference's DPB slot, FrameNum
 *    and PicOrderCnt (those of references[0] of the encode) for a P slice;
 *    0 for an I slice.
 */
struct xe_video_vdenc_slice {
	uint32_t slice_type;
	uint32_t first_mb_in_slice;
	int32_t qp;
	uint32_t cabac_init_idc;
	uint32_t disable_deblocking_filter_idc;
	int32_t slice_alpha_c0_offset_div2;
	int32_t slice_beta_offset_div2;
	uint32_t num_ref_idx_l0_active_minus1;
	uint32_t l0_slot;
	uint32_t l0_frame_num;
	int32_t l0_poc;
};

/*
 * One frame to encode, resolved: what the commands of the frame are built
 * from.
 *
 * It lives on the stack of the encode (vk-video.c fills it, starting from
 * all zeros, and the builder reads it); the sets it points to are the
 * parameters object's and outlive the build.  Every address is a GPU
 * address in the node session's address space, of memory the encode's
 * objects own for the length of the submission.
 */
struct xe_video_vdenc_encode {
	/*
	 * The frame's sets (they passed drv_xe_video_vdenc_check_sets()) and
	 * its StdVideoEncodeH264PictureInfo: whether it is an IDR picture and
	 * a reference (flags.IdrPicFlag, flags.is_reference), frame_num,
	 * idr_pic_id and PicOrderCnt.
	 */
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	int is_idr;
	int is_reference;
	uint32_t frame_num;
	uint32_t idr_pic_id;
	int32_t poc;

	/*
	 * The coded picture: its extent in samples (the session's coded
	 * extent of the encode, a whole number of macroblocks, at most 4096
	 * each way), the pitch of its images in bytes and the rows of their Y
	 * planes (where their CbCr planes start).  The source, the
	 * reconstruction and the references share them.
	 */
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t chroma_rows;

	/* The source picture and the reconstruction (the setup slot's picture). */
	uint64_t source;
	uint64_t reconstructed;

	/*
	 * The session's MFX row stores, in their binding order (intra,
	 * deblocking, BSD/MPC, MPR; the sizes of vk-video.h).  The intra row
	 * store is also the VDEnc intra prediction row store, which is kept
	 * in memory, not in the engine's cache.
	 */
	uint64_t row_stores[XE_VIDEO_MFX_ROW_STORES];

	/*
	 * The regions of the scratch binding (drv_xe_video_vdenc_scratch_layout()):
	 * the VDEnc row store, the MFX stream-out, the MFX macroblock status,
	 * the VDEnc statistics and the 4x down-scaled surface of the setup
	 * slot, which the encoder writes from the reconstruction.
	 */
	uint64_t vdenc_row_store;
	uint64_t streamout_buffer;
	uint64_t mb_status_buffer;
	uint64_t vdenc_stats_buffer;
	uint64_t ds_recon_buffer;

	/*
	 * The motion vector buffer of the setup slot (the session's binding
	 * of that slot), which a P frame that is a reference writes for a
	 * later B frame; 0 for an I frame or a frame that is no reference,
	 * which write none.
	 */
	uint64_t motion_write;

	/*
	 * The bitstream: where the PAK writes (the destination buffer's
	 * address at the encode's offset) and the end of the range it may
	 * write (bitstream_base plus the encode's range), bitstream_base <
	 * bitstream_end.
	 */
	uint64_t bitstream_base;
	uint64_t bitstream_end;

	/*
	 * Where the frame's byte count is stored once the PAK has ended: one
	 * dword, 4-byte aligned, of memory the CPU reads after the run.
	 */
	uint64_t feedback_addr;

	/* The references, in the encode's order: 0 for an I frame, 1 for a P frame. */
	uint32_t reference_count;
	struct xe_video_vdenc_reference references[XE_VIDEO_MFX_REFERENCES];

	/* The frame's one slice. */
	struct xe_video_vdenc_slice slice;

	/* The MOCS value of every buffer the commands name (vk-genxml.h's, as a decode has). */
	uint32_t mocs;
};

/*
 * Works out the 4x down-scaled surface of a picture.
 *
 * Input: `width` and `height` are the picture's extent in samples, 1 to
 * XE_VIDEO_MAX_EXTENT each; `ds` is not NULL.
 *
 * Output: `*ds`, always written: width = 16 * ceil(width / 64); a luma
 * height of 16 * ceil(ceil(height / 64) / 2) rows aligned up to 32, and
 * height twice that; pitch = width aligned up to 128; bytes = pitch *
 * height * 3 / 2 aligned up to 4096.
 *
 * Preconditions: none.
 *
 * Errors: none.  An extent past the range still gives a layout without
 * overflow (every intermediate is at most 2^28 for an extent below 2^20)
 * but nothing uses one.
 *
 * References: the layout of the 4x down-scaled surface of the media
 * engine's VDEnc, Procedure referenced: Mesa 26.3.1
 * src/intel/vulkan/anv_private.h (anv_video_get_enc_ds_layout, the 4x
 * part).
 *
 * Untrusted input: the extent is the session's, which its create bounded.
 */
void drv_xe_video_vdenc_ds_layout(uint32_t width, uint32_t height, struct xe_video_vdenc_ds_layout *ds);

/*
 * Lays out the scratch binding of an encode session whose pictures are at
 * most width x height and which has `slots` DPB slots.
 *
 * Input: `width` and `height` are the session's largest coded extent,
 * 1 to XE_VIDEO_MAX_EXTENT each; `slots` is its DPB slots, 1 to
 * XE_VIDEO_MAX_DPB_SLOTS (0 is taken as 1); `layout` is not NULL.
 *
 * Output: `*layout`, always written, in the order of struct
 * xe_video_vdenc_scratch: the three fixed regions of XE_VIDEO_VDENC_*_BYTES,
 * the VDEnc row store of XE_VIDEO_VDENC_ROW_STORE_MB_BYTES for each
 * macroblock column aligned up to 4096, then `slots` surfaces of
 * drv_xe_video_vdenc_ds_layout(width, height).bytes.  Each region starts
 * where the one before it ends.  For 4096 x 4096 and 17 slots the binding
 * is 3 * 4096 + 256 * 64 + 17 * 1572864 = 26767360 bytes, far below 2^32.
 *
 * Preconditions: none.
 *
 * Errors: none.
 *
 * References: the buffers of the Xe2 VDEnc AVC encoder, Values referenced:
 * Intel media-driver intel-media-26.3.5 media_softlet/agnostic/common/
 * codec/hal/enc/avc/packet/encode_avc_vdenc_packet.cpp (the VDEnc intra
 * row store: one cache line a macroblock).
 *
 * Untrusted input: the extent and slots are the session's, bounded by its
 * create; a slot count above XE_VIDEO_MAX_DPB_SLOTS is not used by any
 * caller, and the arithmetic stays within 32 bits up to 64 slots.
 */
void drv_xe_video_vdenc_scratch_layout(uint32_t width, uint32_t height, uint32_t slots, struct xe_video_vdenc_scratch *layout);

/*
 * Checks a frame's sets against what the encoder takes.
 *
 * Input: `sps` and `pps` are the sets the encode names, not NULL.
 *
 * Output: NULL when the encoder takes them, otherwise a short constant
 * string that says why not (for the log line of a skipped encode).
 *
 * The encoder takes, and the packers below rely on: profile_idc 66, 77 or
 * 100; level_idc a StdVideoH264LevelIdc value (0 to 18); chroma_format_idc
 * 1 and both bit depths 8; frame_mbs_only_flag set; pic_order_cnt_type 0
 * or 2; log2_max_frame_num_minus4 and log2_max_pic_order_cnt_lsb_minus4 at
 * most 12; max_num_ref_frames at most 16; no scaling matrix in either set;
 * a picture of at most XE_VIDEO_MFX_MAX_SIDE_MBS macroblocks each way and
 * XE_VIDEO_MFX_MAX_FRAME_MBS in all; with frame_cropping_flag, offsets that
 * leave at least one sample each way (2 * (left + right) < width and
 * 2 * (top + bottom) < height, the crop units of 4:2:0 frames);
 * pic_init_qp_minus26 and pic_init_qs_minus26 in -26..25;
 * chroma_qp_index_offset and second_chroma_qp_index_offset in -12..12;
 * num_ref_idx_l0_default_active_minus1 and _l1_ at most 31;
 * weighted_bipred_idc at most 2 and no weighted_pred_flag (the encoder
 * writes no weight table); no redundant_pic_cnt_present_flag; for the
 * Baseline profile no CABAC; for a profile other than High no
 * transform_8x8_mode_flag and second_chroma_qp_index_offset equal to
 * chroma_qp_index_offset (a PPS without the High extension).
 *
 * Preconditions: none.
 *
 * Errors: none (the reason string is the answer).
 *
 * References: ITU-T H.264 (08/2021) 7.4.2.1.1, 7.4.2.2, A.2.1 to A.2.4
 * and Table A-1.
 *
 * Untrusted input: the sets are the program's; every field is compared
 * only, and the call reads nothing but the two sets.
 */
const char *drv_xe_video_vdenc_check_sets(const struct xe_video_sps *sps, const struct xe_video_pps *pps);

/*
 * Packs an SPS into one Annex-B NAL unit: the start code 00 00 00 01, the
 * NAL header 0x67 (nal_ref_idc 3, nal_unit_type 7) and the RBSP of
 * seq_parameter_set_data() with rbsp_trailing_bits(), with emulation
 * prevention bytes inserted.
 *
 * The fields: profile_idc; constraint_set0_flag to constraint_set5_flag
 * from flags bits 0 to 5, then reserved_zero_2bits; level_idc as Table A-1
 * gives the StdVideoH264LevelIdc value (1.0 is 10, 1.1 is 11, ... 6.2 is
 * 62); seq_parameter_set_id; for High, chroma_format_idc, both bit depths,
 * qpprime_y_zero_transform_bypass_flag (flags bit 12) and
 * seq_scaling_matrix_present_flag 0; log2_max_frame_num_minus4;
 * pic_order_cnt_type and, for type 0, log2_max_pic_order_cnt_lsb_minus4;
 * max_num_ref_frames; gaps_in_frame_num_value_allowed_flag (flags bit 11);
 * the picture size in macroblocks; frame_mbs_only_flag 1;
 * direct_8x8_inference_flag (flags bit 6); frame_cropping_flag (flags bit
 * 13) and, when set, the four offsets; vui_parameters_present_flag 0.
 *
 * Input: `sps` not NULL; `out` holds `cap` bytes (NULL only with cap 0);
 * `out_len` not NULL.
 *
 * Output: 0 with the unit in out[0 .. *out_len) and *out_len at most cap.
 * On an error *out_len is 0 and the bytes of `out` are unspecified.
 *
 * Preconditions: none; a set that fails drv_xe_video_vdenc_check_sets()
 * may still be packed when its fields are in the ranges below.
 *
 * Errors: EINVAL for a level_idc past 18, a log2_max_frame_num_minus4 or
 * log2_max_pic_order_cnt_lsb_minus4 past 12, a pic_order_cnt_type past 2
 * or a profile_idc other than 66, 77 and 100; ENOBUFS when the unit does
 * not fit `cap`.
 *
 * References: ITU-T H.264 (08/2021) 7.3.1, 7.3.2.1.1, 7.4.1 (emulation
 * prevention), 9.1 (Exp-Golomb codes), Table A-1; the flag bits of
 * StdVideoH264SpsFlags (vulkan_video_codec_h264std.h, as libvulkan packs
 * them).
 *
 * Untrusted input: the set is the program's; every value is written with a
 * code whose length is bounded (an Exp-Golomb code of a 32-bit value is at
 * most 65 bits), every byte written is checked against `cap`, and the
 * call ends after a fixed number of fields.
 */
int drv_xe_video_vdenc_pack_sps(const struct xe_video_sps *sps, uint8_t *out, size_t cap, size_t *out_len);

/*
 * Packs a PPS into one Annex-B NAL unit: the start code, the NAL header
 * 0x68 (nal_ref_idc 3, nal_unit_type 8) and the RBSP of
 * pic_parameter_set_rbsp() with emulation prevention.
 *
 * The fields: pic_parameter_set_id, seq_parameter_set_id,
 * entropy_coding_mode_flag (flags bit 6),
 * bottom_field_pic_order_in_frame_present_flag (flags bit 5),
 * num_slice_groups_minus1 0, num_ref_idx_l0_default_active_minus1,
 * num_ref_idx_l1_default_active_minus1, weighted_pred_flag (flags bit 4),
 * weighted_bipred_idc (2 bits), pic_init_qp_minus26, pic_init_qs_minus26,
 * chroma_qp_index_offset, deblocking_filter_control_present_flag (bit 3),
 * constrained_intra_pred_flag (bit 2), redundant_pic_cnt_present_flag
 * (bit 1); then, when transform_8x8_mode_flag (bit 0) is set or
 * second_chroma_qp_index_offset differs from chroma_qp_index_offset,
 * transform_8x8_mode_flag, pic_scaling_matrix_present_flag 0 and
 * second_chroma_qp_index_offset; rbsp_trailing_bits().
 *
 * Input, output and preconditions: as drv_xe_video_vdenc_pack_sps().
 *
 * Errors: EINVAL for a weighted_bipred_idc past 3, a quantizer offset
 * outside -128..127 or an index count past 31; ENOBUFS when the unit does
 * not fit `cap`.
 *
 * References: ITU-T H.264 (08/2021) 7.3.2.2, 7.4.2.2; the flag bits of
 * StdVideoH264PpsFlags.
 *
 * Untrusted input: as drv_xe_video_vdenc_pack_sps().
 */
int drv_xe_video_vdenc_pack_pps(const struct xe_video_pps *pps, uint8_t *out, size_t cap, size_t *out_len);

/*
 * Packs the slice header the PAK inserts before the slice data: the start
 * code 00 00 00 01, the NAL header (0x65 for an IDR picture, 0x41 for
 * another reference picture, 0x01 for a picture that is no reference) and
 * the bits of slice_header() for the encode's slice, without emulation
 * prevention (the PAK inserts it) and without alignment (the slice data
 * follows at the next bit).
 *
 * The fields: first_mb_in_slice, slice_type, pic_parameter_set_id,
 * frame_num in log2_max_frame_num_minus4 + 4 bits (masked), idr_pic_id
 * for an IDR picture, pic_order_cnt_lsb (PicOrderCnt modulo
 * MaxPicOrderCntLsb) for pic_order_cnt_type 0, and
 * delta_pic_order_cnt_bottom 0 when the PPS has
 * bottom_field_pic_order_in_frame_present_flag; for a P slice
 * num_ref_idx_active_override_flag 1, num_ref_idx_l0_active_minus1 and
 * ref_pic_list_modification_flag_l0 0; for a reference picture
 * dec_ref_pic_marking() (an IDR picture: no_output_of_prior_pics_flag 0
 * and long_term_reference_flag 0; another: adaptive_ref_pic_marking_mode_flag
 * 0); cabac_init_idc for a P slice with CABAC; slice_qp_delta = qp - (26 +
 * pic_init_qp_minus26); with deblocking_filter_control_present_flag,
 * disable_deblocking_filter_idc and, unless it is 1, the two offsets.
 *
 * Input: `enc` not NULL, with its sets and slice filled; `out` holds `cap`
 * bytes; `out_bits` not NULL.
 *
 * Output: 0 with the header in `out`, the bits after the last one zero,
 * and *out_bits the number of bits from the start code's first (at least
 * 40 + 9, at most 8 * XE_VIDEO_VDENC_SLICE_HDR_MAX).  On an error
 * *out_bits is 0.
 *
 * Preconditions: the sets passed drv_xe_video_vdenc_check_sets().
 *
 * Errors: EINVAL for a NULL set, a slice outside the ranges of struct
 * xe_video_vdenc_slice, an idr_pic_id past 65535 (7.4.3), or a P slice of
 * an IDR picture; ENOBUFS when the header does not fit `cap`.
 *
 * References: ITU-T H.264 (08/2021) 7.3.3, 7.3.3.1, 7.3.3.3, 7.4.3,
 * 7.4.1.2 (the NAL header), Table 7-1, Table 7-6.
 *
 * Untrusted input: the slice and the picture values are the program's;
 * every field is checked or masked to its width, and every byte written is
 * checked against `cap`.
 */
int drv_xe_video_vdenc_pack_slice_header(const struct xe_video_vdenc_encode *enc, uint8_t *out, size_t cap, size_t *out_bits);

/*
 * Writes the commands that encode one frame on the media GT's VCS0 into a
 * batch, then the batch's end.
 *
 * The commands, in order (dwords in brackets; the lengths are the Xe2
 * ones, vk-genxml-video.h):
 *
 *   MI_FLUSH_DW with the video pipeline cache invalidated [5];
 *   MI_FORCE_WAKEUP of the MFX power well [2];
 *   VDENC_CONTROL_STATE, VDEnc initialization [2]; MFX_WAIT [1];
 *   MFX_PIPE_MODE_SELECT: AVC, encode, VDEnc mode, frame statistics
 *   stream-out, the deblocked or the undeblocked output [5]; MFX_WAIT [1];
 *   MFX_SURFACE_STATE of the reconstruction (id 0), the source (id 4) and
 *   the 4x down-scaled reconstruction (id 5) [3 x 6];
 *   MFX_PIPE_BUF_ADDR_STATE [68]; MFX_IND_OBJ_BASE_ADDR_STATE, the PAK's
 *   bitstream base and upper bound [26]; MFX_BSP_BUF_BASE_ADDR_STATE [10];
 *   MFX_WAIT [1]; VDENC_PIPE_MODE_SELECT [6]; VDENC_SRC_SURFACE_STATE [6];
 *   VDENC_REF_SURFACE_STATE [6]; VDENC_DS_REF_SURFACE_STATE [10];
 *   VDENC_PIPE_BUF_ADDR_STATE [89]; MFX_AVC_IMG_STATE [21]; VDENC_CMD3
 *   [23]; VDENC_AVC_IMG_STATE [26]; MFX_QM_STATE x 4, flat [4 x 18];
 *   MFX_FQM_STATE x 4, flat [4 x 34]; for a P frame MFX_AVC_REF_IDX_STATE
 *   of L0 [10]; MFX_AVC_SLICE_STATE [11]; VDENC_AVC_SLICE_STATE [4];
 *   MFX_PAK_INSERT_OBJECT of the leading zero byte of the start code, no
 *   flags [3], then MFX_PAK_INSERT_OBJECT of the rest of the slice header
 *   (the 3-byte start code, the NAL header and slice_header(); the last
 *   header, emulation prevention after its first 4 bytes, the slice
 *   header indicator) [2 + at most 16]; VDENC_WEIGHTSOFFSETS_STATE, no
 *   weights [7]; VDENC_WALKER_STATE [3]; MFX_WAIT [1];
 *   VD_PIPELINE_FLUSH [2]; MI_FLUSH_DW with the video pipeline cache
 *   invalidated [5]; MI_STORE_REGISTER_MEM of the frame's bitstream byte
 *   count register (MFC_BITSTREAM_BYTECOUNT_FRAME, read relative to the
 *   engine's register block) to feedback_addr [4]; then
 *   drv_xe_batch_end() [1 or 2].  For a P frame that is 604 dwords at
 *   most.
 *
 * Input: `batch` not NULL, with room for XE_VIDEO_VDENC_MAX_DWORDS;
 * `enc` not NULL, filled as struct xe_video_vdenc_encode says.
 *
 * Output: 0 with the commands in the batch.  EINVAL when the slice header
 * cannot be packed (drv_xe_video_vdenc_pack_slice_header()'s EINVAL) or
 * the encode is not one the builder takes (below): nothing is written.
 * ENOBUFS when the batch overflowed (batch->overflow is set and nothing
 * was written past its capacity); the batch must not be run.
 *
 * Preconditions: the sets passed drv_xe_video_vdenc_check_sets(); a P
 * frame has reference_count 1 and slice.num_ref_idx_l0_active_minus1 0;
 * an I frame has reference_count 0; every address but motion_write is
 * nonzero; feedback_addr is 4-byte aligned.
 *
 * Errors: EINVAL, ENOBUFS as above.
 *
 * References: the order and the values of the Xe2 VDEnc AVC CQP encode,
 * Procedure referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/common/codec/hal/enc/avc/packet/
 * encode_avc_vdenc_packet.cpp (AvcVdencPkt) and Mesa 26.3.1
 * src/intel/vulkan/genX_cmd_video_enc.c (the GFX_VERx10 >= 125 path);
 * Values referenced: media-driver media_softlet/agnostic/Xe2_M_plus/
 * Xe2_LPM/hw/vdbox/mhw_vdbox_vdenc_hwcmd_xe2_lpm.h,
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h and Xe2_LPM/codec/hal/enc/avc/features/
 * encode_avc_vdenc_const_settings_xe2_lpm_open.h; ITU-T H.264 (08/2021)
 * 8.5.6 and Table 7-2 (the flat matrices).
 *
 * Untrusted input: the values that reach a field are the checked sets,
 * the checked slice and the addresses the caller resolved; every field is
 * masked to its width, and the count of dwords is bounded as above.
 */
int drv_xe_video_vdenc_build(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);

#endif
