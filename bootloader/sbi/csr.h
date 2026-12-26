/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numbers of the machine-mode firmware: the control registers, their
 * bits, the trap causes, the page-table bits and the SBI's extension,
 * function and error numbers.
 *
 * The assembly reads this header too, so outside the C part it holds only
 * macros.
 */

#ifndef BOOTLOADER_SBI_CSR_H
#define BOOTLOADER_SBI_CSR_H

/*
 * Values referenced: The RISC-V Instruction Set Manual, Volume II:
 * Privileged Architecture, document version 20211203 (machine ISA 1.12),
 * section 2.2 (the CSR listing).
 */
#define SBI_CSR_SSTATUS			0x100
#define SBI_CSR_STVEC			0x105
#define SBI_CSR_SCOUNTEREN		0x106
#define SBI_CSR_SEPC			0x141
#define SBI_CSR_SCAUSE			0x142
#define SBI_CSR_STVAL			0x143
#define SBI_CSR_SATP			0x180
#define SBI_CSR_MSTATUS			0x300
#define SBI_CSR_MEDELEG			0x302
#define SBI_CSR_MIDELEG			0x303
#define SBI_CSR_MIE			0x304
#define SBI_CSR_MTVEC			0x305
#define SBI_CSR_MCOUNTEREN		0x306
#define SBI_CSR_MENVCFG			0x30a
#define SBI_CSR_MSCRATCH		0x340
#define SBI_CSR_MEPC			0x341
#define SBI_CSR_MCAUSE			0x342
#define SBI_CSR_MTVAL			0x343
#define SBI_CSR_MIP			0x344
#define SBI_CSR_PMPCFG0			0x3a0
#define SBI_CSR_PMPADDR0		0x3b0
#define SBI_CSR_PMPADDR1		0x3b1
#define SBI_CSR_TIME			0xc01
#define SBI_CSR_MVENDORID		0xf11
#define SBI_CSR_MARCHID			0xf12
#define SBI_CSR_MIMPID			0xf13
#define SBI_CSR_MHARTID			0xf14

/*
 * The fields of mstatus and of its supervisor view, sstatus.
 *
 * Values referenced: Privileged Architecture 1.12, section 3.1.6 (the
 * mstatus register) and section 4.1.1 (the sstatus register).
 */
#define SBI_STATUS_SIE			0x00000002
#define SBI_STATUS_MIE			0x00000008
#define SBI_STATUS_SPIE			0x00000020
#define SBI_STATUS_MPIE			0x00000080
#define SBI_STATUS_SPP			0x00000100
#define SBI_STATUS_MPP_SHIFT		11
#define SBI_STATUS_MPP_MASK		0x00001800
#define SBI_STATUS_MPP_SUPERVISOR	0x00000800
#define SBI_STATUS_FS			0x00006000
#define SBI_STATUS_MPRV			0x00020000
#define SBI_STATUS_SUM			0x00040000
#define SBI_STATUS_MXR			0x00080000
#define SBI_STATUS_TVM			0x00100000
#define SBI_STATUS_TW			0x00200000
#define SBI_STATUS_TSR			0x00400000

/*
 * The pending and enable bits of mip and mie.
 *
 * Values referenced: Privileged Architecture 1.12, section 3.1.9 (the mip
 * and mie registers).
 */
#define SBI_MIP_SSIP			0x002
#define SBI_MIP_MSIP			0x008
#define SBI_MIP_STIP			0x020
#define SBI_MIP_MTIP			0x080
#define SBI_MIP_SEIP			0x200

/*
 * The trap causes.
 *
 * Values referenced: Privileged Architecture 1.12, section 3.1.15 (the
 * mcause register's table of interrupt and exception codes).
 */
#define SBI_CAUSE_INTERRUPT		0x8000000000000000
#define SBI_CAUSE_MACHINE_SOFTWARE	3
#define SBI_CAUSE_MACHINE_TIMER		7
#define SBI_CAUSE_ILLEGAL_INSTRUCTION	2
#define SBI_CAUSE_SUPERVISOR_ECALL	9

/*
 * The traps the supervisor handles: every exception but the illegal
 * instruction (2) and the supervisor's and machine's environment calls (9,
 * 11), and the three supervisor interrupts.
 *
 * Values referenced: Privileged Architecture 1.12, section 3.1.8 (the
 * medeleg and mideleg registers).
 */
#define SBI_MEDELEG_VALUE		0xb1fb
#define SBI_MIDELEG_VALUE		0x222

/*
 * The privilege levels mstatus.MPP names.
 *
 * Values referenced: Privileged Architecture 1.12, section 1.2.
 */
#define SBI_MODE_USER			0
#define SBI_MODE_SUPERVISOR		1

/*
 * The bits of scounteren.
 *
 * Values referenced: Privileged Architecture 1.12, sections 3.1.11 and
 * 4.1.5 (the counter-enable registers).
 */
#define SBI_COUNTEREN_TM		0x2
#define SBI_COUNTEREN_ALL		0x7

/*
 * The configuration of a PMP entry that opens the range its address register
 * names: NAPOT with R, W and X.  The pair of entries puts before it an entry
 * of NAPOT with no permission; the entry with the lower number wins, and
 * machine mode passes both, as neither is locked.  An address no entry covers
 * is closed to the supervisor and user.
 *
 * Values referenced: Privileged Architecture 1.12, section 3.7.1 (the
 * pmpcfg fields, the NAPOT encoding and the priority of the entries).
 */
#define SBI_PMPCFG_ALL			0x1f
#define SBI_PMPCFG_CLOSED_THEN_ALL	0x1f18
#define SBI_PMPCFG_PAIR_MASK		0xffff

/*
 * The cache-block fields of menvcfg: the value of CBIE that makes cbo.inval
 * below machine mode a flush, and CBCFE, which lets cbo.clean and cbo.flush
 * run there.
 *
 * Values referenced: RISC-V Base Cache Management Operation ISA Extensions
 * 1.0, section 2.5 (the envcfg controls).
 */
#define SBI_ENVCFG_CBIE_MASK		0x30
#define SBI_ENVCFG_CBIE_FLUSH		0x10
#define SBI_ENVCFG_CBCFE		0x40

/* The bits of an address space identifier in Sv39. */
#define SBI_SATP_ASID_MASK		0xffff

/*
 * The satp fields and the Sv39 page table.
 *
 * Values referenced: Privileged Architecture 1.12, sections 4.1.11 (satp),
 * 4.3.2 (the translation process) and 4.4 (Sv39's entry format).
 */
#define SBI_SATP_MODE_SHIFT		60
#define SBI_SATP_MODE_BARE		0
#define SBI_SATP_MODE_SV39		8
#define SBI_SATP_PPN_MASK		0x00000fffffffffff
#define SBI_PTE_V			0x001
#define SBI_PTE_R			0x002
#define SBI_PTE_W			0x004
#define SBI_PTE_X			0x008
#define SBI_PTE_PPN_SHIFT		10
#define SBI_PTE_PPN_MASK		0x00000fffffffffff

/*
 * The SBI's extension and function numbers.
 *
 * Values referenced: RISC-V Supervisor Binary Interface Specification
 * version 2.0, chapters 4 (base), 6 (timer), 7 (IPI), 8 (remote fence), 9
 * (hart state management), 10 (system reset) and 12 (debug console).
 */
#define SBI_EXT_BASE			0x10
#define SBI_EXT_TIME			0x54494d45
#define SBI_EXT_IPI			0x735049
#define SBI_EXT_RFENCE			0x52464e43
#define SBI_EXT_HSM			0x48534d
#define SBI_EXT_SRST			0x53525354
#define SBI_EXT_DBCN			0x4442434e
#define SBI_EXT_LEGACY_LAST		0x0f
#define SBI_BASE_SPEC_VERSION		0
#define SBI_BASE_IMPL_ID		1
#define SBI_BASE_IMPL_VERSION		2
#define SBI_BASE_PROBE_EXTENSION	3
#define SBI_BASE_MVENDORID		4
#define SBI_BASE_MARCHID		5
#define SBI_BASE_MIMPID			6
#define SBI_TIME_SET_TIMER		0
#define SBI_IPI_SEND			0
#define SBI_RFENCE_FENCE_I		0
#define SBI_RFENCE_SFENCE_VMA		1
#define SBI_RFENCE_SFENCE_VMA_ASID	2
#define SBI_HSM_HART_START		0
#define SBI_HSM_HART_STOP		1
#define SBI_HSM_HART_STATUS		2
#define SBI_SRST_SYSTEM_RESET		0
#define SBI_DBCN_WRITE			0
#define SBI_DBCN_READ			1
#define SBI_DBCN_WRITE_BYTE		2

/*
 * The SBI's error numbers, the system reset's types and reasons, and the
 * hart states.
 *
 * Values referenced: SBI Specification 2.0, chapter 3 (the standard error
 * codes), section 10.1 (reset types and reasons) and chapter 9 (the hart
 * states).
 */
#define SBI_SUCCESS			0
#define SBI_ERR_FAILED			(-1)
#define SBI_ERR_NOT_SUPPORTED		(-2)
#define SBI_ERR_INVALID_PARAM		(-3)
#define SBI_ERR_INVALID_ADDRESS		(-5)
#define SBI_ERR_ALREADY_AVAILABLE	(-6)
#define SBI_RESET_SHUTDOWN		0
#define SBI_RESET_COLD_REBOOT		1
#define SBI_RESET_WARM_REBOOT		2
#define SBI_RESET_REASON_NONE		0
#define SBI_RESET_REASON_FAILURE	1
#define SBI_HSM_STARTED			0
#define SBI_HSM_STOPPED			1
#define SBI_HSM_START_PENDING		2
#define SBI_HSM_STOP_PENDING		3

#ifndef __ASSEMBLER__

/*
 * The CSR instructions, whose register number is part of the instruction
 * and therefore must be a constant.
 */
#define SBI_STRING_OF(text)		#text
#define SBI_STRING(number)		SBI_STRING_OF(number)

/* Reads the control register into variable. */
#define SBI_CSR_READ(number, variable) \
	__asm__ volatile("csrr %0, " SBI_STRING(number) : "=r"(variable) : : "memory")

/* Writes value to the control register. */
#define SBI_CSR_WRITE(number, value) \
	__asm__ volatile("csrw " SBI_STRING(number) ", %0" : : "r"((uint64_t)(value)) : "memory")

/* Sets the bits of mask in the control register. */
#define SBI_CSR_SET(number, mask) \
	__asm__ volatile("csrs " SBI_STRING(number) ", %0" : : "r"((uint64_t)(mask)) : "memory")

/* Clears the bits of mask in the control register. */
#define SBI_CSR_CLEAR(number, mask) \
	__asm__ volatile("csrc " SBI_STRING(number) ", %0" : : "r"((uint64_t)(mask)) : "memory")

#endif

#endif
