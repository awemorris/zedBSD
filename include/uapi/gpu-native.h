/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of a native compute kernel: machine code the user side has
 * already compiled for one GPU, which the GPU driver places and runs
 * without reading it.  The compiler that writes the blob, libvulkan that
 * carries it (VK_ZEDBSD_native_compute) and the driver that checks and
 * runs it all read this header.
 *
 * Every field is a 32-bit word, little-endian on the wire and in the blob.
 * A reserved field is 0; a driver refuses a blob or a record whose reserved
 * field is not 0.  The protection of other processes' memory is the GPU's
 * page tables alone: nothing here lets a driver know what the code does.
 */

#ifndef KERN_UAPI_GPU_NATIVE_H
#define KERN_UAPI_GPU_NATIVE_H

#include <stdint.h>

/* The first word of a blob ("ZGN1") and the version of these records. */
#define GPU_NATIVE_MAGIC		0x314e475aU
#define GPU_NATIVE_VERSION		1U

/*
 * The instruction set family of a device and of a blob.  0 is never valid.
 * isa_version tells the version within the family: for the Intel EU it is
 * 100 times the graphics version (900, 1100, 1200, 1270, 2004), for GSI1
 * the ISA's version word, for V3D 42 or 71.
 */
#define GPU_NATIVE_ISA_INTEL_EU		1U
#define GPU_NATIVE_ISA_GSI1		2U
#define GPU_NATIVE_ISA_SM75		3U
#define GPU_NATIVE_ISA_GFX10		4U
#define GPU_NATIVE_ISA_V3D		5U
#define GPU_NATIVE_ISA_VALHALL		6U
#define GPU_NATIVE_ISA_ROGUE		7U

/* What a program's code does, in gpu_native_program.flags: it has a barrier; it uses local (shared) memory. */
#define GPU_NATIVE_PROGRAM_BARRIER	1U
#define GPU_NATIVE_PROGRAM_SHARED	2U

/*
 * What a device takes of native kernels, the reply of
 * GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES: a blob is for one
 * (isa_family, isa_version, abi_version), and a dispatch stays within the
 * limits.
 */
struct gpu_native_properties {
	uint32_t version;		/* GPU_NATIVE_VERSION */
	uint32_t isa_family;		/* GPU_NATIVE_ISA_* */
	uint32_t isa_version;
	uint32_t abi_version;		/* the argument layout of this family */
	uint32_t address_bits;		/* 32 or 64: the pointer the kernel's code uses */
	uint32_t max_registers;		/* per lane (GSI1) or per thread (EU) */
	uint32_t lane_widths;		/* the widths taken, ORed: 8 | 16 | 32 | 64 */
	uint32_t hardware_lanes;	/* lanes a shader unit runs for one group, 0: not needed */
	uint32_t max_local_invocations;
	uint32_t max_local_size[3];
	uint32_t max_group_count[3];
	uint32_t max_shared_bytes;
	uint32_t max_push_bytes;
	uint32_t max_code_bytes;
	uint32_t max_scratch_bytes;	/* per thread or warp */
	uint32_t features;		/* no bit is defined yet */
	uint32_t watchdog_ms;		/* one native dispatch longer than this is taken for a hang */
	uint32_t reserved[13];
};

/*
 * The header at the start of a program blob; the sections follow it.  The
 * blob is what vkCreateNativePipelineZEDBSD takes and
 * GPU_OP_CREATE_NATIVE_PIPELINE carries.
 *
 * Besides a reserved field that is not 0, a driver refuses to make a
 * pipeline of a blob with a flag these records do not define, with
 * shared_bytes but no GPU_NATIVE_PROGRAM_SHARED, or with push_bytes or
 * shared_bytes past the device's limits.
 */
struct gpu_native_program {
	uint32_t magic;			/* GPU_NATIVE_MAGIC */
	uint32_t version;		/* GPU_NATIVE_VERSION */
	uint32_t total_bytes;
	uint32_t isa_family;
	uint32_t isa_version;
	uint32_t abi_version;
	uint32_t code_offset;		/* 64-byte aligned, from the blob's start */
	uint32_t code_bytes;
	uint32_t registers;
	uint32_t lanes;
	uint32_t scratch_bytes;		/* per thread or warp */
	uint32_t shared_bytes;		/* the fixed part; a dispatch gives the total */
	uint32_t push_bytes;		/* the size of the argument block the code reads: a multiple of 4, and every dispatch gives exactly this many bytes */
	uint32_t required_local_size[3];	/* all 0: any; else all nonzero */
	uint32_t flags;			/* GPU_NATIVE_PROGRAM_* */
	uint32_t reserved[15];
};

/* One dispatch of a native kernel, recorded with its push bytes (GPU_OP_CMD_DISPATCH_NATIVE). */
struct gpu_native_dispatch {
	uint32_t local_size[3];
	uint32_t groups[3];
	uint32_t shared_bytes;		/* the group's local memory, the fixed part included; not 0 exactly with _SHARED */
	uint32_t reserved;
};

#endif
