/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The name tables of the arm64 instruction decoder of the zedBSD objdump
 * command, as dis-arm64.c reads them: the condition codes, the barrier
 * options, the shifts and extensions of a register, the system registers, the
 * hints, the operations of SYS, and the names of the floating-point and
 * integer operations that the instruction diagrams number by a field.
 */

#include "userland/base/objdump/dis-arm64.h"

/*
 * Builds the key of a system register from the fields of MRS and MSR: op0 in
 * bits 15:14 of the key, op1 in 13:11, CRn in 10:7, CRm in 6:3 and op2 in 2:0,
 * which is the order of bits 20:5 of the instruction word.
 */
#define SYSREG(op0, op1, crn, crm, op2) \
	(((op0) << 14) | ((op1) << 11) | ((crn) << 7) | ((crm) << 3) | (op2))

/*
 * Builds the key of an operation of SYS from op1, CRn, CRm and op2, which is
 * the order of bits 18:5 of the instruction word (op0 is 1 for all of them).
 */
#define SYSOP(op1, crn, crm, op2) \
	(((op1) << 11) | ((crn) << 7) | ((crm) << 3) | (op2))

/*
 * The condition codes.
 *
 * Values referenced: [ARMARM] the condition codes table of the A64 instruction
 * set description (EQ 0000, NE 0001, CS or HS 0010, CC or LO 0011, MI 0100, PL
 * 0101, VS 0110, VC 0111, HI 1000, LS 1001, GE 1010, LT 1011, GT 1100, LE 1101,
 * AL 1110, NV 1111).  HS and LO are the preferred spellings.
 */
const char *const dis_arm64_conditions[16] = {
	"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc",
	"hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
};

/*
 * The barrier options of DMB and DSB.
 *
 * Values referenced: [ARMARM] the DMB instruction description, the table of
 * the options (OSHLD 0001, OSHST 0010, OSH 0011, NSHLD 0101, NSHST 0110, NSH
 * 0111, ISHLD 1001, ISHST 1010, ISH 1011, LD 1101, ST 1110, SY 1111).
 */
const char *const dis_arm64_barrier_options[16] = {
	NULL, "oshld", "oshst", "osh", NULL, "nshld", "nshst", "nsh",
	NULL, "ishld", "ishst", "ish", NULL, "ld", "st", "sy"
};

/*
 * The shifts of a register: LSL 00, LSR 01, ASR 10, ROR 11.
 */
const char *const dis_arm64_shifts[4] = {
	"lsl", "lsr", "asr", "ror"
};

/*
 * The extensions of a register in ADD and SUB (extended register) and in the
 * register offset of a load and store: UXTB 000, UXTH 001, UXTW 010, UXTX 011,
 * SXTB 100, SXTH 101, SXTW 110, SXTX 111.
 */
const char *const dis_arm64_extends[8] = {
	"uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"
};

/*
 * The system registers that have a name, with the fields of MRS and MSR.
 *
 * Values referenced: [ARMARM] the system register descriptions (the op0, op1,
 * CRn, CRm and op2 of each register, in the AArch64 System Register
 * encodings).  A register that is not here is written by its fields.
 */
const struct dis_arm64_system_register dis_arm64_system_registers[] = {
	/* The processor state: NZCV, DAIF, the exception level, the stack pointer select and the other state bits. */
	{ SYSREG(3, 3, 4, 2, 0), "nzcv" },
	{ SYSREG(3, 3, 4, 2, 1), "daif" },
	{ SYSREG(3, 0, 4, 2, 2), "currentel" },
	{ SYSREG(3, 0, 4, 2, 0), "spsel" },
	{ SYSREG(3, 0, 4, 2, 3), "pan" },
	{ SYSREG(3, 0, 4, 2, 4), "uao" },
	{ SYSREG(3, 3, 4, 2, 5), "dit" },
	{ SYSREG(3, 3, 4, 2, 6), "ssbs" },
	{ SYSREG(3, 3, 4, 2, 7), "tco" },
	{ SYSREG(3, 3, 4, 4, 0), "fpcr" },
	{ SYSREG(3, 3, 4, 4, 1), "fpsr" },

	/* The saved state and the stack pointers of the exception levels. */
	{ SYSREG(3, 0, 4, 0, 0), "spsr_el1" },
	{ SYSREG(3, 0, 4, 0, 1), "elr_el1" },
	{ SYSREG(3, 0, 4, 1, 0), "sp_el0" },
	{ SYSREG(3, 4, 4, 0, 0), "spsr_el2" },
	{ SYSREG(3, 4, 4, 0, 1), "elr_el2" },
	{ SYSREG(3, 4, 4, 1, 0), "sp_el1" },
	{ SYSREG(3, 6, 4, 0, 0), "spsr_el3" },
	{ SYSREG(3, 6, 4, 0, 1), "elr_el3" },
	{ SYSREG(3, 6, 4, 1, 0), "sp_el2" },

	/* The identification registers. */
	{ SYSREG(3, 0, 0, 0, 0), "midr_el1" },
	{ SYSREG(3, 0, 0, 0, 5), "mpidr_el1" },
	{ SYSREG(3, 0, 0, 0, 6), "revidr_el1" },
	{ SYSREG(3, 4, 0, 0, 0), "vpidr_el2" },
	{ SYSREG(3, 4, 0, 0, 5), "vmpidr_el2" },
	{ SYSREG(3, 3, 0, 0, 1), "ctr_el0" },
	{ SYSREG(3, 3, 0, 0, 7), "dczid_el0" },
	{ SYSREG(3, 1, 0, 0, 0), "ccsidr_el1" },
	{ SYSREG(3, 1, 0, 0, 1), "clidr_el1" },
	{ SYSREG(3, 2, 0, 0, 0), "csselr_el1" },
	{ SYSREG(3, 0, 0, 4, 0), "id_aa64pfr0_el1" },
	{ SYSREG(3, 0, 0, 4, 1), "id_aa64pfr1_el1" },
	{ SYSREG(3, 0, 0, 4, 4), "id_aa64zfr0_el1" },
	{ SYSREG(3, 0, 0, 5, 0), "id_aa64dfr0_el1" },
	{ SYSREG(3, 0, 0, 5, 1), "id_aa64dfr1_el1" },
	{ SYSREG(3, 0, 0, 5, 4), "id_aa64afr0_el1" },
	{ SYSREG(3, 0, 0, 5, 5), "id_aa64afr1_el1" },
	{ SYSREG(3, 0, 0, 6, 0), "id_aa64isar0_el1" },
	{ SYSREG(3, 0, 0, 6, 1), "id_aa64isar1_el1" },
	{ SYSREG(3, 0, 0, 6, 2), "id_aa64isar2_el1" },
	{ SYSREG(3, 0, 0, 7, 0), "id_aa64mmfr0_el1" },
	{ SYSREG(3, 0, 0, 7, 1), "id_aa64mmfr1_el1" },
	{ SYSREG(3, 0, 0, 7, 2), "id_aa64mmfr2_el1" },

	/* The system control registers. */
	{ SYSREG(3, 0, 1, 0, 0), "sctlr_el1" },
	{ SYSREG(3, 0, 1, 0, 1), "actlr_el1" },
	{ SYSREG(3, 0, 1, 0, 2), "cpacr_el1" },
	{ SYSREG(3, 0, 1, 2, 0), "zcr_el1" },
	{ SYSREG(3, 4, 1, 0, 0), "sctlr_el2" },
	{ SYSREG(3, 4, 1, 0, 1), "actlr_el2" },
	{ SYSREG(3, 4, 1, 1, 0), "hcr_el2" },
	{ SYSREG(3, 4, 1, 1, 1), "mdcr_el2" },
	{ SYSREG(3, 4, 1, 1, 2), "cptr_el2" },
	{ SYSREG(3, 4, 1, 1, 3), "hstr_el2" },
	{ SYSREG(3, 4, 1, 1, 7), "hacr_el2" },
	{ SYSREG(3, 4, 1, 2, 0), "zcr_el2" },
	{ SYSREG(3, 6, 1, 0, 0), "sctlr_el3" },
	{ SYSREG(3, 6, 1, 0, 1), "actlr_el3" },
	{ SYSREG(3, 6, 1, 1, 0), "scr_el3" },
	{ SYSREG(3, 6, 1, 1, 2), "cptr_el3" },
	{ SYSREG(3, 6, 1, 3, 1), "mdcr_el3" },

	/* The translation tables and the pointer authentication keys. */
	{ SYSREG(3, 0, 2, 0, 0), "ttbr0_el1" },
	{ SYSREG(3, 0, 2, 0, 1), "ttbr1_el1" },
	{ SYSREG(3, 0, 2, 0, 2), "tcr_el1" },
	{ SYSREG(3, 4, 2, 0, 0), "ttbr0_el2" },
	{ SYSREG(3, 4, 2, 0, 1), "ttbr1_el2" },
	{ SYSREG(3, 4, 2, 0, 2), "tcr_el2" },
	{ SYSREG(3, 4, 2, 1, 0), "vttbr_el2" },
	{ SYSREG(3, 4, 2, 1, 2), "vtcr_el2" },
	{ SYSREG(3, 6, 2, 0, 0), "ttbr0_el3" },
	{ SYSREG(3, 6, 2, 0, 2), "tcr_el3" },
	{ SYSREG(3, 0, 2, 1, 0), "apiakeylo_el1" },
	{ SYSREG(3, 0, 2, 1, 1), "apiakeyhi_el1" },
	{ SYSREG(3, 0, 2, 1, 2), "apibkeylo_el1" },
	{ SYSREG(3, 0, 2, 1, 3), "apibkeyhi_el1" },
	{ SYSREG(3, 0, 2, 2, 0), "apdakeylo_el1" },
	{ SYSREG(3, 0, 2, 2, 1), "apdakeyhi_el1" },
	{ SYSREG(3, 0, 2, 2, 2), "apdbkeylo_el1" },
	{ SYSREG(3, 0, 2, 2, 3), "apdbkeyhi_el1" },
	{ SYSREG(3, 0, 2, 3, 0), "apgakeylo_el1" },
	{ SYSREG(3, 0, 2, 3, 1), "apgakeyhi_el1" },
	{ SYSREG(3, 3, 2, 4, 0), "rndr" },
	{ SYSREG(3, 3, 2, 4, 1), "rndrrs" },

	/* The fault status and address registers. */
	{ SYSREG(3, 4, 3, 0, 0), "dacr32_el2" },
	{ SYSREG(3, 0, 5, 1, 0), "afsr0_el1" },
	{ SYSREG(3, 0, 5, 1, 1), "afsr1_el1" },
	{ SYSREG(3, 0, 5, 2, 0), "esr_el1" },
	{ SYSREG(3, 4, 5, 0, 1), "ifsr32_el2" },
	{ SYSREG(3, 4, 5, 2, 0), "esr_el2" },
	{ SYSREG(3, 4, 5, 3, 0), "fpexc32_el2" },
	{ SYSREG(3, 6, 5, 2, 0), "esr_el3" },
	{ SYSREG(3, 0, 6, 0, 0), "far_el1" },
	{ SYSREG(3, 4, 6, 0, 0), "far_el2" },
	{ SYSREG(3, 4, 6, 0, 4), "hpfar_el2" },
	{ SYSREG(3, 6, 6, 0, 0), "far_el3" },
	{ SYSREG(3, 0, 7, 4, 0), "par_el1" },

	/* The performance monitors. */
	{ SYSREG(3, 3, 9, 12, 0), "pmcr_el0" },
	{ SYSREG(3, 3, 9, 12, 1), "pmcntenset_el0" },
	{ SYSREG(3, 3, 9, 12, 2), "pmcntenclr_el0" },
	{ SYSREG(3, 3, 9, 12, 3), "pmovsclr_el0" },
	{ SYSREG(3, 3, 9, 12, 4), "pmswinc_el0" },
	{ SYSREG(3, 3, 9, 12, 5), "pmselr_el0" },
	{ SYSREG(3, 3, 9, 12, 6), "pmceid0_el0" },
	{ SYSREG(3, 3, 9, 12, 7), "pmceid1_el0" },
	{ SYSREG(3, 3, 9, 13, 0), "pmccntr_el0" },
	{ SYSREG(3, 3, 9, 13, 1), "pmxevtyper_el0" },
	{ SYSREG(3, 3, 9, 13, 2), "pmxevcntr_el0" },
	{ SYSREG(3, 3, 9, 14, 0), "pmuserenr_el0" },
	{ SYSREG(3, 0, 9, 14, 1), "pmintenset_el1" },
	{ SYSREG(3, 0, 9, 14, 2), "pmintenclr_el1" },
	{ SYSREG(3, 3, 9, 14, 3), "pmovsset_el0" },
	{ SYSREG(3, 3, 14, 15, 7), "pmccfiltr_el0" },

	/* The memory attributes. */
	{ SYSREG(3, 0, 10, 2, 0), "mair_el1" },
	{ SYSREG(3, 0, 10, 3, 0), "amair_el1" },
	{ SYSREG(3, 4, 10, 2, 0), "mair_el2" },
	{ SYSREG(3, 6, 10, 2, 0), "mair_el3" },

	/* The vector base addresses and the interrupt status. */
	{ SYSREG(3, 0, 12, 0, 0), "vbar_el1" },
	{ SYSREG(3, 0, 12, 0, 1), "rvbar_el1" },
	{ SYSREG(3, 0, 12, 1, 0), "isr_el1" },
	{ SYSREG(3, 4, 12, 0, 0), "vbar_el2" },
	{ SYSREG(3, 6, 12, 0, 0), "vbar_el3" },

	/* The interrupt controller registers of the CPU interface. */
	{ SYSREG(3, 0, 4, 6, 0), "icc_pmr_el1" },
	{ SYSREG(3, 0, 12, 8, 0), "icc_iar0_el1" },
	{ SYSREG(3, 0, 12, 8, 1), "icc_eoir0_el1" },
	{ SYSREG(3, 0, 12, 8, 2), "icc_hppir0_el1" },
	{ SYSREG(3, 0, 12, 8, 3), "icc_bpr0_el1" },
	{ SYSREG(3, 0, 12, 11, 1), "icc_dir_el1" },
	{ SYSREG(3, 0, 12, 11, 3), "icc_rpr_el1" },
	{ SYSREG(3, 0, 12, 11, 5), "icc_sgi1r_el1" },
	{ SYSREG(3, 0, 12, 11, 6), "icc_asgi1r_el1" },
	{ SYSREG(3, 0, 12, 11, 7), "icc_sgi0r_el1" },
	{ SYSREG(3, 0, 12, 12, 0), "icc_iar1_el1" },
	{ SYSREG(3, 0, 12, 12, 1), "icc_eoir1_el1" },
	{ SYSREG(3, 0, 12, 12, 2), "icc_hppir1_el1" },
	{ SYSREG(3, 0, 12, 12, 3), "icc_bpr1_el1" },
	{ SYSREG(3, 0, 12, 12, 4), "icc_ctlr_el1" },
	{ SYSREG(3, 0, 12, 12, 5), "icc_sre_el1" },
	{ SYSREG(3, 0, 12, 12, 6), "icc_igrpen0_el1" },
	{ SYSREG(3, 0, 12, 12, 7), "icc_igrpen1_el1" },
	{ SYSREG(3, 4, 12, 9, 5), "icc_sre_el2" },
	{ SYSREG(3, 6, 12, 12, 5), "icc_sre_el3" },

	/* The thread and context identification. */
	{ SYSREG(3, 0, 13, 0, 1), "contextidr_el1" },
	{ SYSREG(3, 0, 13, 0, 4), "tpidr_el1" },
	{ SYSREG(3, 3, 13, 0, 2), "tpidr_el0" },
	{ SYSREG(3, 3, 13, 0, 3), "tpidrro_el0" },
	{ SYSREG(3, 4, 13, 0, 2), "tpidr_el2" },
	{ SYSREG(3, 6, 13, 0, 2), "tpidr_el3" },

	/* The generic timer. */
	{ SYSREG(3, 3, 14, 0, 0), "cntfrq_el0" },
	{ SYSREG(3, 3, 14, 0, 1), "cntpct_el0" },
	{ SYSREG(3, 3, 14, 0, 2), "cntvct_el0" },
	{ SYSREG(3, 4, 14, 0, 3), "cntvoff_el2" },
	{ SYSREG(3, 0, 14, 1, 0), "cntkctl_el1" },
	{ SYSREG(3, 4, 14, 1, 0), "cnthctl_el2" },
	{ SYSREG(3, 3, 14, 2, 0), "cntp_tval_el0" },
	{ SYSREG(3, 3, 14, 2, 1), "cntp_ctl_el0" },
	{ SYSREG(3, 3, 14, 2, 2), "cntp_cval_el0" },
	{ SYSREG(3, 3, 14, 3, 0), "cntv_tval_el0" },
	{ SYSREG(3, 3, 14, 3, 1), "cntv_ctl_el0" },
	{ SYSREG(3, 3, 14, 3, 2), "cntv_cval_el0" },
	{ SYSREG(3, 4, 14, 2, 0), "cnthp_tval_el2" },
	{ SYSREG(3, 4, 14, 2, 1), "cnthp_ctl_el2" },
	{ SYSREG(3, 4, 14, 2, 2), "cnthp_cval_el2" },
	{ SYSREG(3, 7, 14, 2, 1), "cntps_ctl_el1" },

	/* The debug registers. */
	{ SYSREG(2, 0, 0, 2, 0), "mdccint_el1" },
	{ SYSREG(2, 0, 0, 2, 2), "mdscr_el1" },
	{ SYSREG(2, 3, 0, 1, 0), "mdccsr_el0" },
	{ SYSREG(2, 0, 1, 0, 4), "oslar_el1" },
	{ SYSREG(2, 0, 1, 1, 4), "oslsr_el1" },
	{ SYSREG(2, 0, 1, 3, 4), "osdlr_el1" },

	/* The end of the table. */
	{ 0, NULL }
};

/*
 * The operations of SYS that have a name.
 *
 * Values referenced: [ARMARM] the IC, DC, AT and TLBI instruction
 * descriptions (the op1, CRm and op2 of each operation; CRn is 7 for IC, DC
 * and AT, and 8 for TLBI).
 */
const struct dis_arm64_system_operation dis_arm64_system_operations[] = {
	/* Instruction cache maintenance. */
	{ SYSOP(0, 7, 1, 0), "ic", "ialluis", 0 },
	{ SYSOP(0, 7, 5, 0), "ic", "iallu", 0 },
	{ SYSOP(3, 7, 5, 1), "ic", "ivau", 1 },

	/* Data cache maintenance. */
	{ SYSOP(0, 7, 6, 1), "dc", "ivac", 1 },
	{ SYSOP(0, 7, 6, 2), "dc", "isw", 1 },
	{ SYSOP(0, 7, 10, 2), "dc", "csw", 1 },
	{ SYSOP(0, 7, 14, 2), "dc", "cisw", 1 },
	{ SYSOP(3, 7, 4, 1), "dc", "zva", 1 },
	{ SYSOP(3, 7, 10, 1), "dc", "cvac", 1 },
	{ SYSOP(3, 7, 11, 1), "dc", "cvau", 1 },
	{ SYSOP(3, 7, 12, 1), "dc", "cvap", 1 },
	{ SYSOP(3, 7, 13, 1), "dc", "cvadp", 1 },
	{ SYSOP(3, 7, 14, 1), "dc", "civac", 1 },

	/* Address translation. */
	{ SYSOP(0, 7, 8, 0), "at", "s1e1r", 1 },
	{ SYSOP(0, 7, 8, 1), "at", "s1e1w", 1 },
	{ SYSOP(0, 7, 8, 2), "at", "s1e0r", 1 },
	{ SYSOP(0, 7, 8, 3), "at", "s1e0w", 1 },
	{ SYSOP(0, 7, 9, 0), "at", "s1e1rp", 1 },
	{ SYSOP(0, 7, 9, 1), "at", "s1e1wp", 1 },
	{ SYSOP(4, 7, 8, 0), "at", "s1e2r", 1 },
	{ SYSOP(4, 7, 8, 1), "at", "s1e2w", 1 },
	{ SYSOP(4, 7, 8, 4), "at", "s12e1r", 1 },
	{ SYSOP(4, 7, 8, 5), "at", "s12e1w", 1 },
	{ SYSOP(4, 7, 8, 6), "at", "s12e0r", 1 },
	{ SYSOP(4, 7, 8, 7), "at", "s12e0w", 1 },
	{ SYSOP(6, 7, 8, 0), "at", "s1e3r", 1 },
	{ SYSOP(6, 7, 8, 1), "at", "s1e3w", 1 },

	/* TLB maintenance of EL1, outer shareable, inner shareable and local. */
	{ SYSOP(0, 8, 1, 0), "tlbi", "vmalle1os", 0 },
	{ SYSOP(0, 8, 1, 1), "tlbi", "vae1os", 1 },
	{ SYSOP(0, 8, 1, 2), "tlbi", "aside1os", 1 },
	{ SYSOP(0, 8, 1, 3), "tlbi", "vaae1os", 1 },
	{ SYSOP(0, 8, 1, 5), "tlbi", "vale1os", 1 },
	{ SYSOP(0, 8, 1, 7), "tlbi", "vaale1os", 1 },
	{ SYSOP(0, 8, 3, 0), "tlbi", "vmalle1is", 0 },
	{ SYSOP(0, 8, 3, 1), "tlbi", "vae1is", 1 },
	{ SYSOP(0, 8, 3, 2), "tlbi", "aside1is", 1 },
	{ SYSOP(0, 8, 3, 3), "tlbi", "vaae1is", 1 },
	{ SYSOP(0, 8, 3, 5), "tlbi", "vale1is", 1 },
	{ SYSOP(0, 8, 3, 7), "tlbi", "vaale1is", 1 },
	{ SYSOP(0, 8, 7, 0), "tlbi", "vmalle1", 0 },
	{ SYSOP(0, 8, 7, 1), "tlbi", "vae1", 1 },
	{ SYSOP(0, 8, 7, 2), "tlbi", "aside1", 1 },
	{ SYSOP(0, 8, 7, 3), "tlbi", "vaae1", 1 },
	{ SYSOP(0, 8, 7, 5), "tlbi", "vale1", 1 },
	{ SYSOP(0, 8, 7, 7), "tlbi", "vaale1", 1 },

	/* TLB maintenance of EL2 and of the second stage. */
	{ SYSOP(4, 8, 0, 1), "tlbi", "ipas2e1is", 1 },
	{ SYSOP(4, 8, 0, 5), "tlbi", "ipas2le1is", 1 },
	{ SYSOP(4, 8, 3, 0), "tlbi", "alle2is", 0 },
	{ SYSOP(4, 8, 3, 1), "tlbi", "vae2is", 1 },
	{ SYSOP(4, 8, 3, 4), "tlbi", "alle1is", 0 },
	{ SYSOP(4, 8, 3, 5), "tlbi", "vale2is", 1 },
	{ SYSOP(4, 8, 3, 6), "tlbi", "vmalls12e1is", 0 },
	{ SYSOP(4, 8, 4, 1), "tlbi", "ipas2e1", 1 },
	{ SYSOP(4, 8, 4, 5), "tlbi", "ipas2le1", 1 },
	{ SYSOP(4, 8, 7, 0), "tlbi", "alle2", 0 },
	{ SYSOP(4, 8, 7, 1), "tlbi", "vae2", 1 },
	{ SYSOP(4, 8, 7, 4), "tlbi", "alle1", 0 },
	{ SYSOP(4, 8, 7, 5), "tlbi", "vale2", 1 },
	{ SYSOP(4, 8, 7, 6), "tlbi", "vmalls12e1", 0 },

	/* TLB maintenance of EL3. */
	{ SYSOP(6, 8, 3, 0), "tlbi", "alle3is", 0 },
	{ SYSOP(6, 8, 3, 1), "tlbi", "vae3is", 1 },
	{ SYSOP(6, 8, 3, 5), "tlbi", "vale3is", 1 },
	{ SYSOP(6, 8, 7, 0), "tlbi", "alle3", 0 },
	{ SYSOP(6, 8, 7, 1), "tlbi", "vae3", 1 },
	{ SYSOP(6, 8, 7, 5), "tlbi", "vale3", 1 },

	/* The end of the table. */
	{ 0, NULL, NULL, 0 }
};

/*
 * The hints that have a name, by CRm * 8 + op2.
 *
 * Values referenced: [ARMARM] the HINT instruction description and the
 * descriptions of the instructions that are hints (NOP, YIELD, WFE, WFI, SEV,
 * SEVL, DGH, XPACLRI, PACIA1716 and the pointer authentication hints, ESB,
 * PSB CSYNC, TSB CSYNC, CSDB, BTI).
 */
const struct dis_arm64_hint dis_arm64_hints[] = {
	{ 0, "nop" },
	{ 1, "yield" },
	{ 2, "wfe" },
	{ 3, "wfi" },
	{ 4, "sev" },
	{ 5, "sevl" },
	{ 6, "dgh" },
	{ 7, "xpaclri" },
	{ 8, "pacia1716" },
	{ 10, "pacib1716" },
	{ 12, "autia1716" },
	{ 14, "autib1716" },
	{ 16, "esb" },
	{ 17, "psb csync" },
	{ 18, "tsb csync" },
	{ 20, "csdb" },
	{ 24, "paciaz" },
	{ 25, "paciasp" },
	{ 26, "pacibz" },
	{ 27, "pacibsp" },
	{ 28, "autiaz" },
	{ 29, "autiasp" },
	{ 30, "autibz" },
	{ 31, "autibsp" },
	{ 32, "bti" },
	{ 34, "bti c" },
	{ 36, "bti j" },
	{ 38, "bti jc" },
	{ 0, NULL }
};

/*
 * The fields of the processor state that MSR (immediate) writes.
 *
 * Values referenced: [ARMARM] the MSR (immediate) instruction description, the
 * table of the PSTATE fields (SPSel op1 000 op2 101, DAIFSet 011 110, DAIFClr
 * 011 111, UAO 000 011, PAN 000 100, DIT 011 010, SSBS 011 001, TCO 011 100).
 */
const struct dis_arm64_state_field dis_arm64_state_fields[] = {
	{ 5, "spsel" },
	{ 30, "daifset" },
	{ 31, "daifclr" },
	{ 3, "uao" },
	{ 4, "pan" },
	{ 26, "dit" },
	{ 25, "ssbs" },
	{ 28, "tco" },
	{ 0, NULL }
};

/*
 * The floating-point operations with two source registers.
 *
 * Values referenced: [ARMARM] the floating-point data-processing (2 source)
 * diagram: opcode 0000 FMUL, 0001 FDIV, 0010 FADD, 0011 FSUB, 0100 FMAX, 0101
 * FMIN, 0110 FMAXNM, 0111 FMINNM, 1000 FNMUL.
 */
const char *const dis_arm64_fp_two_source[16] = {
	"fmul", "fdiv", "fadd", "fsub", "fmax", "fmin", "fmaxnm", "fminnm",
	"fnmul", NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/*
 * The floating-point operations with one source register that keep the type of
 * the register.
 *
 * Values referenced: [ARMARM] the floating-point data-processing (1 source)
 * diagram: opcode 000000 FMOV, 000001 FABS, 000010 FNEG, 000011 FSQRT, 001000
 * FRINTN, 001001 FRINTP, 001010 FRINTM, 001011 FRINTZ, 001100 FRINTA, 001110
 * FRINTX, 001111 FRINTI.  The opcodes 000100 to 000111 are FCVT, which the
 * decoder reads apart.
 */
const char *const dis_arm64_fp_one_source[64] = {
	"fmov", "fabs", "fneg", "fsqrt", NULL, NULL, NULL, NULL,
	"frintn", "frintp", "frintm", "frintz", "frinta", NULL, "frintx", "frinti",
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/*
 * The conversions of a floating-point value to an integer, by rmode * 8 +
 * opcode of the floating-point to integer conversion diagram.
 *
 * Values referenced: [ARMARM] the conversion between floating point and
 * integer diagram: rmode 00 opcode 000 FCVTNS, 001 FCVTNU, 100 FCVTAS, 101
 * FCVTAU; rmode 01 opcode 000 FCVTPS, 001 FCVTPU; rmode 10 opcode 000 FCVTMS,
 * 001 FCVTMU; rmode 11 opcode 000 FCVTZS, 001 FCVTZU.
 */
const char *const dis_arm64_fp_to_integer[32] = {
	"fcvtns", "fcvtnu", NULL, NULL, "fcvtas", "fcvtau", NULL, NULL,
	"fcvtps", "fcvtpu", NULL, NULL, NULL, NULL, NULL, NULL,
	"fcvtms", "fcvtmu", NULL, NULL, NULL, NULL, NULL, NULL,
	"fcvtzs", "fcvtzu", NULL, NULL, NULL, NULL, NULL, NULL
};

/*
 * The instructions of the load and store exclusive group, by o2 * 8 + L * 4 +
 * o1 * 2 + o0.
 *
 * Values referenced: [ARMARM] the load/store exclusive diagram: o2 0 L 0 o1 0
 * o0 0 STXR, o0 1 STLXR; o1 1 STXP, STLXP; L 1 LDXR, LDAXR, LDXP, LDAXP; o2 1
 * L 0 o1 0 o0 0 STLLR, o0 1 STLR; L 1 LDLAR, LDAR.  The rows with o2 1 and o1
 * 1 are the compare and swap instructions.
 */
const char *const dis_arm64_exclusive[16] = {
	"stxr", "stlxr", "stxp", "stlxp", "ldxr", "ldaxr", "ldxp", "ldaxp",
	"stllr", "stlr", NULL, NULL, "ldlar", "ldar", NULL, NULL
};

/*
 * The data-processing operations with one source register and opcode2 0.
 *
 * Values referenced: [ARMARM] the data-processing (1 source) diagram: opcode
 * 000000 RBIT, 000001 REV16, 000010 REV32 (REV for 32 bits), 000011 REV, 000100
 * CLZ, 000101 CLS.
 */
const char *const dis_arm64_one_source[8] = {
	"rbit", "rev16", "rev32", "rev", "clz", "cls", NULL, NULL
};

/*
 * The pointer authentication operations with one source register (opcode2
 * 00001), by the opcode field, and the instructions that strip the
 * authentication code (opcode 010000 XPACI, 010001 XPACD).
 *
 * Values referenced: [ARMARM] the data-processing (1 source) diagram, the rows
 * with opcode2 00001: PACIA, PACIB, PACDA, PACDB, AUTIA, AUTIB, AUTDA, AUTDB
 * (opcode 000000 to 000111), the same with a zero modifier (001000 to 001111),
 * and XPACI, XPACD.
 */
const char *const dis_arm64_pointer_authentication[32] = {
	"pacia", "pacib", "pacda", "pacdb", "autia", "autib", "autda", "autdb",
	"paciza", "pacizb", "pacdza", "pacdzb", "autiza", "autizb", "autdza", "autdzb",
	"xpaci", "xpacd", NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};
