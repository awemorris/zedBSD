/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the GPU's MMU records of the last fault no fault buffer took, and how
 * the driver judges it, which touches no hardware.
 *
 * The record holds the faulted address, the instance word whose low bits name
 * the engine, the information word (the client in bits 14:8, the access in
 * bits 19:16, the validity in bit 31) and the status word (bit 31 says a
 * record waits, bits 7:0 which window's accesses were dropped).  The firmware's
 * console lies at the start of the BAR1 window; the resource manager makes the
 * window virtual, and until the driver's tables are written the console's
 * writes (the boot splash's spinner) meet a window without tables, which the
 * MMU records.  Such a record is told from any other fault by the engine (the
 * BAR1 window), the client (the CPU's access) and an address inside the
 * console; a record that was there before the GSP started is not a fault of
 * this boot.
 *
 * Values referenced: NVIDIA open-gpu-doc manuals/turing/tu104/dev_vm.ref.txt
 * (NV_VIRTUAL_FUNCTION_PRIV_MMU_FAULT_INST_LO_ENGINE_ID,
 * NV_VIRTUAL_FUNCTION_PRIV_MMU_FAULT_INFO,
 * NV_VIRTUAL_FUNCTION_PRIV_MMU_FAULT_STATUS) and Mesa
 * src/nouveau/headers/nvidia/classes/hwref/turing/tu102/dev_fault.h
 * (NV_PFAULT_MMU_ENG_ID_BAR1 0x80; NV_PFAULT_CLIENT_HUB_HOST_CPU 0x07 and
 * NV_PFAULT_CLIENT_HUB_HOST_CPU_NB 0x08).
 */

#ifndef DRIVERS_GPU_NVRTX_FAULT_H
#define DRIVERS_GPU_NVRTX_FAULT_H

#include <stdint.h>

/*
 * The MMU's record, as the registers hold it: status (0xb83094), info
 * (0xb83090), the address (the high word, then the low word without its page
 * offset: 0xb83084, 0xb83080) and the instance word (0xb83088).
 */
struct nvrtx_fault_record {
	uint32_t status;
	uint32_t info;
	uint64_t address;
	uint32_t instance;
};

/* The information word's validity, and the status bits that say a record waits or accesses were dropped. */
#define NVRTX_FAULT_INFO_VALID		0x80000000U
#define NVRTX_FAULT_STATUS_PENDING	0x800000ffU

/* The engine, the instance word's low 9 bits: BAR1 is 0x80. */
#define NVRTX_FAULT_ENGINE_MASK		0x1ffU
#define NVRTX_FAULT_ENGINE_BAR1		0x80U

/* The client in the information word: the CPU's read through a BAR is 0x07, its posted write 0x08. */
#define NVRTX_FAULT_CLIENT_SHIFT	8U
#define NVRTX_FAULT_CLIENT_MASK		0x7fU
#define NVRTX_FAULT_CLIENT_CPU		0x07U
#define NVRTX_FAULT_CLIENT_CPU_POSTED	0x08U

/* What a record is: none, the console's early write, or a fault to show. */
#define NVRTX_FAULT_NONE		0U
#define NVRTX_FAULT_CONSOLE		1U
#define NVRTX_FAULT_OTHER		2U

unsigned nvrtx_fault_kind(const struct nvrtx_fault_record *before, const struct nvrtx_fault_record *now, uint64_t console_size);
int nvrtx_fault_waiting(const struct nvrtx_fault_record *record);

#endif
