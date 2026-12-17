/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86 source of lscpu's identity: executes CPUID and decodes the
 * values it gave (x86-cpuid.h is the specification).
 */

#include "userland/base/lscpu/lscpu.h"
#include "userland/base/lscpu/x86-cpuid.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The leaves the capture and the decoding read. */
#define CPUID_LEAF_VENDOR		0x00000000U
#define CPUID_LEAF_FEATURES		0x00000001U
#define CPUID_LEAF_CACHE		0x00000004U
#define CPUID_LEAF_EXTENDED_FEATURES	0x00000007U
#define CPUID_LEAF_HYPERVISOR		0x40000000U
#define CPUID_LEAF_EXTENDED_MAX		0x80000000U
#define CPUID_LEAF_EXTENDED_SIGNATURE	0x80000001U
#define CPUID_LEAF_BRAND_FIRST		0x80000002U
#define CPUID_LEAF_BRAND_SECOND		0x80000003U
#define CPUID_LEAF_BRAND_THIRD		0x80000004U
#define CPUID_LEAF_ADDRESS_SIZES	0x80000008U
#define CPUID_LEAF_AMD_CACHE		0x8000001DU

/* The registers a table row names, in the order of struct lscpu_cpuid_leaf. */
#define CPUID_REGISTER_EAX	0U
#define CPUID_REGISTER_EBX	1U
#define CPUID_REGISTER_ECX	2U
#define CPUID_REGISTER_EDX	3U

/* The bits of the feature leaves that decide what is read next. */
#define CPUID_FEATURES_ECX_VMX			5U
#define CPUID_FEATURES_ECX_HYPERVISOR		31U
#define CPUID_EXTENDED_ECX_SVM			2U
#define CPUID_EXTENDED_ECX_TOPOLOGY_EXTENSIONS	22U
#define CPUID_EXTENDED_EDX_LONG_MODE		29U

/* The fields of the signature in CPUID.01H:EAX (Table 21-6). */
#define CPUID_FAMILY_EXTENDED_RANGE	0x0FU
#define CPUID_FAMILY_SIX		0x06U

/* The cache types of CPUID.04H:EAX[4:0] (Table 21-14). */
#define CPUID_CACHE_TYPE_NONE		0U
#define CPUID_CACHE_TYPE_DATA		1U
#define CPUID_CACHE_TYPE_INSTRUCTION	2U
#define CPUID_CACHE_TYPE_UNIFIED	3U

/* The size of the processor brand string of leaves 80000002H-80000004H. */
#define CPUID_BRAND_LENGTH	48U

/* The size of the hypervisor signature of leaf 40000000H (EBX, ECX, EDX). */
#define CPUID_HYPERVISOR_LENGTH	12U

/*
 * One row of the table of feature names: the name that lscpu shows when the
 * bit of the register is set in the leaf.
 */
struct cpuid_flag {
	uint32_t leaf;
	uint32_t subleaf;
	unsigned int reg;
	unsigned int bit;
	const char *name;
};

/*
 * One row of the table of hypervisor signatures: the twelve bytes a
 * hypervisor returns in EBX, ECX and EDX (NUL-terminated here for the
 * array's sake) and the name lscpu shows for it.
 */
struct cpuid_hypervisor_signature {
	char signature[CPUID_HYPERVISOR_LENGTH + 1U];
	const char *name;
};

/*
 * The names of the features, in the order lscpu shows them: leaf 01H's EDX
 * and ECX, leaf 80000001H's EDX and ECX, then leaf 07H's registers; inside
 * a register by bit.  The names are the ones Linux's /proc/cpuinfo uses so
 * that the output reads alike.  A bit that is not here is not shown.
 *
 * Constant data; nothing writes it.
 */
static const struct cpuid_flag cpuid_flags_table[] = {
	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-10 (leaf 01H, EDX).
	 */
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 0U, "fpu" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 1U, "vme" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 2U, "de" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 3U, "pse" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 4U, "tsc" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 5U, "msr" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 6U, "pae" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 7U, "mce" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 8U, "cx8" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 9U, "apic" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 11U, "sep" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 12U, "mtrr" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 13U, "pge" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 14U, "mca" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 15U, "cmov" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 16U, "pat" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 17U, "pse36" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 18U, "pn" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 19U, "clflush" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 21U, "dts" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 22U, "acpi" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 23U, "mmx" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 24U, "fxsr" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 25U, "sse" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 26U, "sse2" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 27U, "ss" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 28U, "ht" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 29U, "tm" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_EDX, 31U, "pbe" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-9 (leaf 01H, ECX).
	 */
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 0U, "pni" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 1U, "pclmulqdq" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 2U, "dtes64" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 3U, "monitor" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 4U, "ds_cpl" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 5U, "vmx" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 6U, "smx" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 7U, "est" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 8U, "tm2" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 9U, "ssse3" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 10U, "cid" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 11U, "sdbg" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 12U, "fma" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 13U, "cx16" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 14U, "xtpr" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 15U, "pdcm" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 17U, "pcid" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 18U, "dca" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 19U, "sse4_1" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 20U, "sse4_2" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 21U, "x2apic" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 22U, "movbe" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 23U, "popcnt" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 24U, "tsc_deadline_timer" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 25U, "aes" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 26U, "xsave" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 28U, "avx" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 29U, "f16c" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 30U, "rdrand" },
	{ CPUID_LEAF_FEATURES, 0U, CPUID_REGISTER_ECX, 31U, "hypervisor" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-90 (leaf 80000001H, EDX).
	 */
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_EDX, 11U, "syscall" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_EDX, 20U, "nx" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_EDX, 26U, "pdpe1gb" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_EDX, 27U, "rdtscp" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_EDX, 29U, "lm" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-90 (leaf 80000001H, ECX; bits 2 and 22 are AMD64 APM Vol. 3 appendix E).
	 */
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_ECX, 0U, "lahf_lm" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_ECX, 2U, "svm" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_ECX, 5U, "abm" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_ECX, 8U, "3dnowprefetch" },
	{ CPUID_LEAF_EXTENDED_SIGNATURE, 0U, CPUID_REGISTER_ECX, 22U, "topoext" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-19 (leaf 07H.00H, EBX).
	 */
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 0U, "fsgsbase" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 1U, "tsc_adjust" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 2U, "sgx" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 3U, "bmi1" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 4U, "hle" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 5U, "avx2" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 7U, "smep" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 8U, "bmi2" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 9U, "erms" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 10U, "invpcid" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 11U, "rtm" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 12U, "cqm" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 14U, "mpx" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 15U, "rdt_a" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 16U, "avx512f" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 17U, "avx512dq" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 18U, "rdseed" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 19U, "adx" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 20U, "smap" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 21U, "avx512ifma" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 23U, "clflushopt" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 24U, "clwb" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 25U, "intel_pt" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 26U, "avx512pf" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 27U, "avx512er" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 28U, "avx512cd" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 29U, "sha_ni" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 30U, "avx512bw" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EBX, 31U, "avx512vl" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-20 (leaf 07H.00H, ECX).
	 */
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 1U, "avx512vbmi" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 2U, "umip" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 3U, "pku" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 4U, "ospke" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 5U, "waitpkg" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 6U, "avx512_vbmi2" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 7U, "shstk" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 8U, "gfni" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 9U, "vaes" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 10U, "vpclmulqdq" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 11U, "avx512_vnni" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 12U, "avx512_bitalg" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 13U, "tme" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 14U, "avx512_vpopcntdq" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 16U, "la57" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 22U, "rdpid" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 24U, "bus_lock_detect" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 25U, "cldemote" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 27U, "movdiri" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 28U, "movdir64b" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 29U, "enqcmd" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_ECX, 30U, "sgx_lc" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-21 (leaf 07H.00H, EDX).
	 */
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 2U, "avx512_4vnniw" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 3U, "avx512_4fmaps" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 4U, "fsrm" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 5U, "uintr" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 8U, "avx512_vp2intersect" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 10U, "md_clear" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 14U, "serialize" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 15U, "hybrid_cpu" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 16U, "tsxldtrk" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 18U, "pconfig" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 19U, "arch_lbr" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 20U, "ibt" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 22U, "amx_bf16" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 23U, "avx512_fp16" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 24U, "amx_tile" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 25U, "amx_int8" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 26U, "spec_ctrl" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 27U, "intel_stibp" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 28U, "flush_l1d" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 29U, "arch_capabilities" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 30U, "core_capabilities" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 0U, CPUID_REGISTER_EDX, 31U, "spec_ctrl_ssbd" },

	/*
	 * Values referenced: Intel SDM 325462-093US Table 21-22 (leaf 07H.01H, EAX).
	 */
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 4U, "avx_vnni" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 5U, "avx512_bf16" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 7U, "cmpccxadd" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 10U, "fzrm" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 11U, "fsrs" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 12U, "fsrc" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 17U, "fred" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 18U, "lkgs" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 21U, "amx_fp16" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 23U, "avx_ifma" },
	{ CPUID_LEAF_EXTENDED_FEATURES, 1U, CPUID_REGISTER_EAX, 26U, "lam" },

};

/*
 * The hypervisor signatures the module knows; one that is not here is
 * shown by its printable bytes.
 *
 * Values referenced: the signatures the hypervisors document for CPUID
 * leaf 40000000H (KVM, Hyper-V, VMware, Xen, QEMU's TCG, VirtualBox, bhyve
 * and Parallels).
 *
 * Constant data; nothing writes it.
 */
static const struct cpuid_hypervisor_signature cpuid_hypervisor_table[] = {
	{ "KVMKVMKVM\0\0\0", "KVM" },
	{ "Microsoft Hv", "Microsoft" },
	{ "VMwareVMware", "VMware" },
	{ "XenVMMXenVMM", "Xen" },
	{ "TCGTCGTCGTCG", "QEMU" },
	{ "VBoxVBoxVBox", "Oracle" },
	{ "bhyve bhyve ", "bhyve" },
	{ " lrpepyh  vr", "Parallels" }
};

/* The forward declarations of the static functions. */
static uint32_t cpuid_register_value(const struct lscpu_cpuid_leaf *leaf, unsigned int reg);
static void cpuid_unpack(uint32_t value, unsigned char *bytes);
static void cpuid_printable_text(const unsigned char *bytes, size_t length, char *text);
static void cpuid_trim(char *text);
static void cpuid_vendor_text(const struct lscpu_cpuid_leaf *leaf, char *text);
static int cpuid_vendor_is_amd(const char *vendor);
static int cpuid_multiply_overflows(uint64_t first, uint64_t second, uint64_t *product);
static void cpuid_signature(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void cpuid_brand(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void cpuid_modes_and_addresses(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static int cpuid_append_flag(struct lscpu_identity *identity, const char *name);
static void cpuid_flags(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void cpuid_virtualization(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void cpuid_hypervisor(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void cpuid_caches(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity, uint32_t leaf);
#if defined(__x86_64__)
static void cpuid_execute(uint32_t leaf, uint32_t subleaf, struct lscpu_cpuid_leaf *result);
static void cpuid_record(struct lscpu_cpuid_dump *dump, uint32_t leaf, uint32_t subleaf, struct lscpu_cpuid_leaf *recorded);
static void cpuid_record_caches(struct lscpu_cpuid_dump *dump, uint32_t leaf);
#endif

/*
 * Executes CPUID on the running CPU and records every leaf the decoding reads.
 *
 * Gives ENOTSUP, with an empty dump, where the processor is not an x86_64.
 */
int
lscpu_cpuid_capture(
	struct lscpu_cpuid_dump *dump)
{
#if defined(__x86_64__)
	struct lscpu_cpuid_leaf vendor_leaf;
	struct lscpu_cpuid_leaf features_leaf;
	struct lscpu_cpuid_leaf structured_leaf;
	struct lscpu_cpuid_leaf extended_leaf;
	struct lscpu_cpuid_leaf signature_leaf;
	struct lscpu_cpuid_leaf scratch_leaf;
	char vendor[LSCPU_VENDOR_MAX];
	uint32_t maximum_basic;
	uint32_t maximum_extended;
	int vendor_is_amd;
	int hypervisor_present;
	int topology_extensions;

	/* Refuses a missing dump. */
	if (dump == NULL)
		return EINVAL;

	/* Starts with an empty dump and the leaves not read yet all zero. */
	dump->count = 0U;
	memset(&features_leaf, 0, sizeof(features_leaf));
	memset(&structured_leaf, 0, sizeof(structured_leaf));
	memset(&signature_leaf, 0, sizeof(signature_leaf));

	/* Reads leaf 0, which gives the highest basic leaf and the vendor. */
	cpuid_record(dump, CPUID_LEAF_VENDOR, 0U, &vendor_leaf);
	maximum_basic = vendor_leaf.eax;
	cpuid_vendor_text(&vendor_leaf, vendor);
	vendor_is_amd = cpuid_vendor_is_amd(vendor);

	/* Reads the version and feature leaf. */
	if (maximum_basic >= CPUID_LEAF_FEATURES)
		cpuid_record(dump, CPUID_LEAF_FEATURES, 0U, &features_leaf);

	/* Reads the caches of the basic range. */
	if (maximum_basic >= CPUID_LEAF_CACHE)
		cpuid_record_caches(dump, CPUID_LEAF_CACHE);

	/* Reads the structured feature leaf, and its second sub-leaf when there is one. */
	if (maximum_basic >= CPUID_LEAF_EXTENDED_FEATURES) {
		cpuid_record(dump, CPUID_LEAF_EXTENDED_FEATURES, 0U, &structured_leaf);
		if (structured_leaf.eax >= 1U)
			cpuid_record(dump, CPUID_LEAF_EXTENDED_FEATURES, 1U, &scratch_leaf);
	}

	/* Reads the hypervisor leaf when the feature leaf says a hypervisor is there. */
	hypervisor_present = (int)((features_leaf.ecx >> CPUID_FEATURES_ECX_HYPERVISOR) & 1U);
	if (hypervisor_present != 0)
		cpuid_record(dump, CPUID_LEAF_HYPERVISOR, 0U, &scratch_leaf);

	/* Reads leaf 80000000H, which gives the highest extended leaf. */
	cpuid_record(dump, CPUID_LEAF_EXTENDED_MAX, 0U, &extended_leaf);
	maximum_extended = extended_leaf.eax;

	/* Reads the extended signature and feature leaf. */
	if (maximum_extended >= CPUID_LEAF_EXTENDED_SIGNATURE)
		cpuid_record(dump, CPUID_LEAF_EXTENDED_SIGNATURE, 0U, &signature_leaf);

	/* Reads the three leaves of the brand string. */
	if (maximum_extended >= CPUID_LEAF_BRAND_FIRST)
		cpuid_record(dump, CPUID_LEAF_BRAND_FIRST, 0U, &scratch_leaf);
	if (maximum_extended >= CPUID_LEAF_BRAND_SECOND)
		cpuid_record(dump, CPUID_LEAF_BRAND_SECOND, 0U, &scratch_leaf);
	if (maximum_extended >= CPUID_LEAF_BRAND_THIRD)
		cpuid_record(dump, CPUID_LEAF_BRAND_THIRD, 0U, &scratch_leaf);

	/* Reads the address sizes. */
	if (maximum_extended >= CPUID_LEAF_ADDRESS_SIZES)
		cpuid_record(dump, CPUID_LEAF_ADDRESS_SIZES, 0U, &scratch_leaf);

	/* Reads AMD's caches, which only a processor with the topology extensions has. */
	topology_extensions = (int)((signature_leaf.ecx >> CPUID_EXTENDED_ECX_TOPOLOGY_EXTENSIONS) & 1U);
	if (maximum_extended >= CPUID_LEAF_AMD_CACHE && vendor_is_amd != 0 && topology_extensions != 0)
		cpuid_record_caches(dump, CPUID_LEAF_AMD_CACHE);

	/* Succeeded: the dump holds what the decoding reads. */
	return 0;
#else
	/* Refuses a missing dump. */
	if (dump == NULL)
		return EINVAL;

	/* A processor that has no CPUID leaves an empty dump. */
	dump->count = 0U;

	/* Reports that this processor cannot be asked. */
	return ENOTSUP;
#endif
}

/*
 * Finds one leaf of a dump by its leaf and sub-leaf.
 */
int
lscpu_cpuid_lookup(
	const struct lscpu_cpuid_dump *dump,
	uint32_t leaf,
	uint32_t subleaf,
	struct lscpu_cpuid_leaf *out)
{
	size_t index;
	size_t count;

	/* Refuses a missing dump or a missing place to copy to. */
	if (dump == NULL || out == NULL)
		return EINVAL;

	/* Never reads beyond the room a dump has, whatever its count says. */
	count = dump->count;
	if (count > LSCPU_CPUID_DUMP_MAX)
		count = LSCPU_CPUID_DUMP_MAX;

	/* Looks for the leaf and sub-leaf in the order the dump holds them. */
	for (index = 0U; index < count; index++) {
		if (dump->leaves[index].leaf != leaf)
			continue;
		if (dump->leaves[index].subleaf != subleaf)
			continue;

		/* Hands the leaf over. */
		*out = dump->leaves[index];

		/* Succeeded: the leaf is in the dump. */
		return 0;
	}

	/* Reports that the processor did not report this leaf. */
	return ENOENT;
}

/*
 * Decodes a dump into the identity of the processor.
 *
 * Every group whose leaves the dump holds is filled and marked in known; the
 * other fields stay as they were.  The dump is untrusted data.
 */
int
lscpu_cpuid_decode(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf vendor_leaf;
	int error;
	int vendor_is_amd;
	int vendor_is_intel;

	/* Refuses a missing dump or identity. */
	if (dump == NULL || identity == NULL)
		return EINVAL;

	/* Refuses a count that is more than a dump can hold. */
	if (dump->count > LSCPU_CPUID_DUMP_MAX)
		return EINVAL;

	/* Finds leaf 0; without it the dump says nothing, and the identity stays as it was. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_VENDOR, 0U, &vendor_leaf);
	if (error != 0)
		return error;

	/* Reads the vendor from leaf 0. */
	cpuid_vendor_text(&vendor_leaf, identity->vendor);
	identity->known |= LSCPU_KNOWN_VENDOR;

	/* Reads the version, name, modes, address sizes, features, virtualization and hypervisor. */
	cpuid_signature(dump, identity);
	cpuid_brand(dump, identity);
	cpuid_modes_and_addresses(dump, identity);
	cpuid_flags(dump, identity);
	cpuid_virtualization(dump, identity);
	cpuid_hypervisor(dump, identity);

	/* Reads the caches from the leaf the vendor defines them in. */
	vendor_is_amd = cpuid_vendor_is_amd(identity->vendor);
	vendor_is_intel = strcmp(identity->vendor, "GenuineIntel") == 0;
	if (vendor_is_intel != 0)
		cpuid_caches(dump, identity, CPUID_LEAF_CACHE);
	else if (vendor_is_amd != 0)
		cpuid_caches(dump, identity, CPUID_LEAF_AMD_CACHE);

	/* Succeeded: every group the dump could fill is filled. */
	return 0;
}

/*
 * Gives the four bytes of a register, least significant first.
 */
static void
cpuid_unpack(
	uint32_t value,
	unsigned char *bytes)
{
	/* The first byte is the register's lowest eight bits. */
	bytes[0] = (unsigned char)(value & 0xffU);

	/* The second byte is the next eight. */
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);

	/* The third byte is the next eight. */
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);

	/* The fourth byte is the register's highest eight bits. */
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

/*
 * Gives the value of one register of a leaf by the register's number.
 */
static uint32_t
cpuid_register_value(
	const struct lscpu_cpuid_leaf *leaf,
	unsigned int reg)
{
	/* Picks the register the table row names; an unknown number reads as no bits. */
	switch (reg) {
	case CPUID_REGISTER_EAX:
		return leaf->eax;
	case CPUID_REGISTER_EBX:
		return leaf->ebx;
	case CPUID_REGISTER_ECX:
		return leaf->ecx;
	case CPUID_REGISTER_EDX:
		return leaf->edx;
	default:
		break;
	}

	/* No such register has any bit set. */
	return 0U;
}

/*
 * Copies the bytes up to the first NUL into a text of length + 1 bytes,
 * writing '?' for a byte that is not printable ASCII (the text goes to a
 * terminal) and ending it with a NUL.
 */
static void
cpuid_printable_text(
	const unsigned char *bytes,
	size_t length,
	char *text)
{
	size_t index;

	/* Copies the characters before the first NUL. */
	for (index = 0U; index < length; index++) {
		if (bytes[index] == 0U)
			break;

		/* A byte outside the printable range would act on the terminal. */
		if (bytes[index] < 0x20U || bytes[index] > 0x7eU)
			text[index] = '?';
		else
			text[index] = (char)bytes[index];
	}

	/* Ends the text where the characters ended. */
	text[index] = '\0';
}

/*
 * Removes the spaces at both ends of a text.
 */
static void
cpuid_trim(
	char *text)
{
	size_t length;
	size_t start;

	/* Cuts the spaces at the end. */
	length = strlen(text);
	while (length > 0U && text[length - 1U] == ' ') {
		length--;
		text[length] = '\0';
	}

	/* Finds where the text begins after the spaces at the start. */
	start = 0U;
	while (text[start] == ' ')
		start++;

	/* Moves the text, with its NUL, to the start of the buffer. */
	if (start != 0U)
		memmove(text, text + start, length - start + 1U);
}

/*
 * Writes the vendor of leaf 0: EBX, EDX and ECX as twelve characters.
 *
 * text holds LSCPU_VENDOR_MAX bytes.
 */
static void
cpuid_vendor_text(
	const struct lscpu_cpuid_leaf *leaf,
	char *text)
{
	unsigned char bytes[12];

	/* Lays the three registers out in the order the vendor is spelled. */
	cpuid_unpack(leaf->ebx, bytes);
	cpuid_unpack(leaf->edx, bytes + 4);
	cpuid_unpack(leaf->ecx, bytes + 8);

	/* Makes the text. */
	cpuid_printable_text(bytes, sizeof(bytes), text);
}

/*
 * Tells whether a vendor defines the cache leaf 8000001DH: AMD and Hygon.
 */
static int
cpuid_vendor_is_amd(
	const char *vendor)
{
	/* AMD's own processors. */
	if (strcmp(vendor, "AuthenticAMD") == 0)
		return 1;

	/* Hygon's, which follow AMD's design. */
	if (strcmp(vendor, "HygonGenuine") == 0)
		return 1;

	/* Any other vendor reads the cache leaf 04H or none. */
	return 0;
}

/*
 * Multiplies two numbers.  Gives 1 when the product does not fit in 64
 * bits (the product is then not written), 0 when it does.
 */
static int
cpuid_multiply_overflows(
	uint64_t first,
	uint64_t second,
	uint64_t *product)
{
	/* A product with zero never overflows. */
	if (first == 0U || second == 0U) {
		*product = 0U;
		return 0;
	}

	/* Compares by division, which cannot itself overflow. */
	if (second > UINT64_MAX / first)
		return 1;

	/* Multiplies what fits. */
	*product = first * second;

	/* The product fits. */
	return 0;
}

/*
 * Reads the stepping, family and model of CPUID.01H:EAX (Table 21-6, and
 * the rule of the note after Table 21-7).
 */
static void
cpuid_signature(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf leaf;
	unsigned int family_id;
	unsigned int model_id;
	unsigned int extended_model;
	unsigned int extended_family;
	int vendor_is_intel;
	int extended_model_applies;
	int error;

	/* Finds the version leaf; a dump without it gives no signature. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_FEATURES, 0U, &leaf);
	if (error != 0)
		return;

	/* Splits the version register into its fields. */
	identity->stepping = leaf.eax & 0xfU;
	model_id = (leaf.eax >> 4) & 0xfU;
	family_id = (leaf.eax >> 8) & 0xfU;
	extended_model = (leaf.eax >> 16) & 0xfU;
	extended_family = (leaf.eax >> 20) & 0xffU;

	/* The family adds its extension only when the family number says so. */
	identity->family = family_id;
	if (family_id == CPUID_FAMILY_EXTENDED_RANGE)
		identity->family = family_id + extended_family;

	/*
	 * Intel prepends the extended model for family 06H and 0FH; AMD's
	 * reading is the same for family 0FH only.
	 */
	vendor_is_intel = strcmp(identity->vendor, "GenuineIntel") == 0;
	extended_model_applies = 0;
	if (family_id == CPUID_FAMILY_EXTENDED_RANGE)
		extended_model_applies = 1;
	else if (family_id == CPUID_FAMILY_SIX && vendor_is_intel != 0)
		extended_model_applies = 1;

	/* The model puts its extension above the model number when it applies. */
	identity->model = model_id;
	if (extended_model_applies != 0)
		identity->model = (extended_model << 4) + model_id;

	/* Marks the signature as known. */
	identity->known |= LSCPU_KNOWN_SIGNATURE;
}

/*
 * Reads the brand string of the leaves 80000002H to 80000004H (Tables 21-91
 * to 21-93).
 */
static void
cpuid_brand(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	static const uint32_t leaves[3] = {
		CPUID_LEAF_BRAND_FIRST,
		CPUID_LEAF_BRAND_SECOND,
		CPUID_LEAF_BRAND_THIRD
	};
	struct lscpu_cpuid_leaf leaf;
	unsigned char bytes[CPUID_BRAND_LENGTH];
	unsigned int index;
	int error;

	/* Gathers the 48 bytes, sixteen from each leaf, EAX first. */
	for (index = 0U; index < 3U; index++) {
		error = lscpu_cpuid_lookup(dump, leaves[index], 0U, &leaf);
		if (error != 0)
			return;

		/* The four registers of the leaf are the next sixteen characters. */
		cpuid_unpack(leaf.eax, bytes + index * 16U);
		cpuid_unpack(leaf.ebx, bytes + index * 16U + 4U);
		cpuid_unpack(leaf.ecx, bytes + index * 16U + 8U);
		cpuid_unpack(leaf.edx, bytes + index * 16U + 12U);
	}

	/* Makes the name, without the spaces the processor pads it with. */
	cpuid_printable_text(bytes, sizeof(bytes), identity->model_name);
	cpuid_trim(identity->model_name);

	/* An empty name is no name. */
	if (identity->model_name[0] == '\0')
		return;

	/* Marks the name as known. */
	identity->known |= LSCPU_KNOWN_MODEL_NAME;
}

/*
 * Reads the operating modes (80000001H:EDX, Table 21-90) and the address
 * sizes (80000008H:EAX, Table 21-98).
 */
static void
cpuid_modes_and_addresses(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf leaf;
	int error;

	/* Reads the operating modes: 32-bit always, 64-bit when long mode is there. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_EXTENDED_SIGNATURE, 0U, &leaf);
	if (error == 0) {
		identity->op_modes = LSCPU_OP_MODE_32;
		if (((leaf.edx >> CPUID_EXTENDED_EDX_LONG_MODE) & 1U) != 0U)
			identity->op_modes |= LSCPU_OP_MODE_64;
		identity->known |= LSCPU_KNOWN_OP_MODES;
	}

	/* Reads the address sizes: physical bits in the low byte, linear bits above. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_ADDRESS_SIZES, 0U, &leaf);
	if (error == 0) {
		identity->physical_bits = leaf.eax & 0xffU;
		identity->virtual_bits = (leaf.eax >> 8) & 0xffU;
		identity->known |= LSCPU_KNOWN_ADDRESS_SIZES;
	}
}

/*
 * Appends one feature name to the list of flags, a space before it when
 * the list is not empty.
 *
 * Returns 1 when the name was added, 0 when it does not fit whole (the list
 * is then left as it was).
 */
static int
cpuid_append_flag(
	struct lscpu_identity *identity,
	const char *name)
{
	size_t used;
	size_t name_length;
	size_t needed;

	/* Works out the room the name needs, the separator and the NUL included. */
	used = strlen(identity->flags);
	name_length = strlen(name);
	needed = used + name_length + 1U;
	if (used != 0U)
		needed++;

	/* Stops at the last name that fits whole. */
	if (needed > LSCPU_FLAGS_MAX)
		return 0;

	/* Separates the name from the one before it. */
	if (used != 0U) {
		identity->flags[used] = ' ';
		used++;
	}

	/* Writes the name and its NUL. */
	memcpy(identity->flags + used, name, name_length + 1U);

	/* The name is in the list. */
	return 1;
}

/*
 * Makes the list of the features whose bits are set, in the order of the
 * table of names.
 */
static void
cpuid_flags(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf version;
	struct lscpu_cpuid_leaf leaf;
	uint32_t value;
	size_t index;
	size_t table_count;
	int error;
	int added;

	/* Without the feature leaf the processor reports no features. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_FEATURES, 0U, &version);
	if (error != 0)
		return;

	/* Starts a new list. */
	identity->flags[0] = '\0';
	table_count = sizeof(cpuid_flags_table) / sizeof(cpuid_flags_table[0]);

	/* Adds the name of every feature bit that is set, in the table's order. */
	for (index = 0U; index < table_count; index++) {
		error = lscpu_cpuid_lookup(dump, cpuid_flags_table[index].leaf, cpuid_flags_table[index].subleaf, &leaf);
		if (error != 0)
			continue;

		/* Tests the bit the row names. */
		value = cpuid_register_value(&leaf, cpuid_flags_table[index].reg);
		if (((value >> cpuid_flags_table[index].bit) & 1U) == 0U)
			continue;

		/* Adds the name, and ends the list when it no longer fits. */
		added = cpuid_append_flag(identity, cpuid_flags_table[index].name);
		if (added == 0)
			break;
	}

	/* Marks the flags as known. */
	identity->known |= LSCPU_KNOWN_FLAGS;
}

/*
 * Tells which hardware virtualization the processor has: Intel's VMX
 * (01H:ECX[5], Table 21-9) or AMD's SVM (80000001H:ECX[2]).
 */
static void
cpuid_virtualization(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf leaf;
	int error;

	/* Looks for Intel's extensions first. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_FEATURES, 0U, &leaf);
	if (error == 0) {
		if (((leaf.ecx >> CPUID_FEATURES_ECX_VMX) & 1U) != 0U) {
			strcpy(identity->virtualization, "VT-x");
			identity->known |= LSCPU_KNOWN_VIRTUALIZATION;
			return;
		}
	}

	/* Then for AMD's. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_EXTENDED_SIGNATURE, 0U, &leaf);
	if (error == 0) {
		if (((leaf.ecx >> CPUID_EXTENDED_ECX_SVM) & 1U) != 0U) {
			strcpy(identity->virtualization, "AMD-V");
			identity->known |= LSCPU_KNOWN_VIRTUALIZATION;
		}
	}
}

/*
 * Names the hypervisor the system runs under, from the signature in the
 * leaf 40000000H (EBX, ECX, EDX).
 */
static void
cpuid_hypervisor(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_leaf leaf;
	unsigned char bytes[CPUID_HYPERVISOR_LENGTH];
	size_t index;
	size_t table_count;
	size_t length;
	int error;
	int same;

	/* Without the leaf there is no hypervisor to name. */
	error = lscpu_cpuid_lookup(dump, CPUID_LEAF_HYPERVISOR, 0U, &leaf);
	if (error != 0)
		return;

	/* Lays the signature out in the order the hypervisors spell it. */
	cpuid_unpack(leaf.ebx, bytes);
	cpuid_unpack(leaf.ecx, bytes + 4);
	cpuid_unpack(leaf.edx, bytes + 8);

	/* Looks for the signature among the ones the module knows. */
	table_count = sizeof(cpuid_hypervisor_table) / sizeof(cpuid_hypervisor_table[0]);
	for (index = 0U; index < table_count; index++) {
		same = memcmp(cpuid_hypervisor_table[index].signature, bytes, CPUID_HYPERVISOR_LENGTH);
		if (same != 0)
			continue;

		/* Names it. */
		strcpy(identity->hypervisor, cpuid_hypervisor_table[index].name);
		identity->known |= LSCPU_KNOWN_HYPERVISOR;
		return;
	}

	/* Shows an unknown signature as its printable bytes, spaces and NULs dropped. */
	length = 0U;
	for (index = 0U; index < CPUID_HYPERVISOR_LENGTH; index++) {
		if (bytes[index] < 0x21U || bytes[index] > 0x7eU)
			continue;
		identity->hypervisor[length] = (char)bytes[index];
		length++;
	}
	identity->hypervisor[length] = '\0';

	/* An empty signature names nothing. */
	if (length == 0U)
		return;

	/* Marks the hypervisor as known. */
	identity->known |= LSCPU_KNOWN_HYPERVISOR;
}

/*
 * Reads the caches from the sub-leaves of one cache leaf (04H, or AMD's
 * 8000001DH, which has the same layout; Table 21-14) until the type is none
 * or one the module does not know.
 */
static void
cpuid_caches(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity,
	uint32_t leaf)
{
	struct lscpu_cpuid_leaf entry;
	struct lscpu_cache *cache;
	uint64_t ways;
	uint64_t partitions;
	uint64_t line_size;
	uint64_t sets;
	uint64_t size;
	uint32_t subleaf;
	uint32_t type;
	size_t count;
	int overflow;
	int error;

	/* Reads the sub-leaves in order, up to as many caches as an identity holds. */
	count = 0U;
	for (subleaf = 0U; subleaf < LSCPU_CPUID_DUMP_MAX && count < LSCPU_CACHE_MAX; subleaf++) {
		error = lscpu_cpuid_lookup(dump, leaf, subleaf, &entry);
		if (error != 0)
			break;

		/* The list ends at the first sub-leaf whose type is none or not one of the three. */
		type = entry.eax & 0x1fU;
		if (type == CPUID_CACHE_TYPE_NONE)
			break;
		if (type > CPUID_CACHE_TYPE_UNIFIED)
			break;

		/* Splits the registers into the fields; each of them is one less than its value. */
		ways = (uint64_t)(entry.ebx >> 22) + 1U;
		partitions = (uint64_t)((entry.ebx >> 12) & 0x3ffU) + 1U;
		line_size = (uint64_t)(entry.ebx & 0xfffU) + 1U;
		sets = (uint64_t)entry.ecx + 1U;

		/* Fills the next cache of the identity. */
		cache = &identity->caches[count];
		memset(cache, 0, sizeof(*cache));
		cache->type = type;
		cache->level = (entry.eax >> 5) & 0x7U;
		cache->sharing = ((entry.eax >> 14) & 0xfffU) + 1U;
		cache->line_size = (unsigned int)line_size;
		cache->partitions = (unsigned int)partitions;

		/* A fully associative cache has no ways to count. */
		cache->ways = (unsigned int)ways;
		if (((entry.eax >> 9) & 1U) != 0U)
			cache->ways = 0U;

		/* The number of sets can need 33 bits; it is cut to what the field holds. */
		cache->sets = (unsigned int)UINT32_MAX;
		if (sets <= (uint64_t)UINT32_MAX)
			cache->sets = (unsigned int)sets;

		/* The size is the product of the four numbers; one too large is cut to the largest number. */
		size = ways;
		overflow = cpuid_multiply_overflows(size, partitions, &size);
		if (overflow == 0)
			overflow = cpuid_multiply_overflows(size, line_size, &size);
		if (overflow == 0)
			overflow = cpuid_multiply_overflows(size, sets, &size);
		if (overflow != 0)
			size = UINT64_MAX;
		cache->size = size;

		/* The cache is in the identity. */
		count++;
	}

	/* A list with no cache leaves the caches unknown. */
	if (count == 0U)
		return;

	/* Marks the caches as known. */
	identity->cache_count = count;
	identity->known |= LSCPU_KNOWN_CACHES;
}

#if defined(__x86_64__)
/*
 * Executes CPUID for one leaf and sub-leaf.
 *
 * The registers EBX and ECX are outputs too, so the instruction needs no
 * saving of them.
 */
static void
cpuid_execute(
	uint32_t leaf,
	uint32_t subleaf,
	struct lscpu_cpuid_leaf *result)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	/* Asks the processor. */
	__asm__ __volatile__("cpuid"
			     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
			     : "a"(leaf), "c"(subleaf));

	/* Keeps the question with the answer. */
	result->leaf = leaf;
	result->subleaf = subleaf;
	result->eax = eax;
	result->ebx = ebx;
	result->ecx = ecx;
	result->edx = edx;
}

/*
 * Executes CPUID for one leaf and sub-leaf, gives the answer, and appends
 * it to the dump when the dump has room.
 */
static void
cpuid_record(
	struct lscpu_cpuid_dump *dump,
	uint32_t leaf,
	uint32_t subleaf,
	struct lscpu_cpuid_leaf *recorded)
{
	/* Asks the processor. */
	cpuid_execute(leaf, subleaf, recorded);

	/* Keeps the answer for the decoding. */
	if (dump->count < LSCPU_CPUID_DUMP_MAX) {
		dump->leaves[dump->count] = *recorded;
		dump->count++;
	}
}

/*
 * Records the sub-leaves of a cache leaf: up to and including the first
 * whose type is none, and no more than LSCPU_CPUID_CACHE_SUBLEAF_MAX.
 */
static void
cpuid_record_caches(
	struct lscpu_cpuid_dump *dump,
	uint32_t leaf)
{
	struct lscpu_cpuid_leaf recorded;
	uint32_t subleaf;

	/* Asks for sub-leaf after sub-leaf until the processor says there are no more. */
	for (subleaf = 0U; subleaf < LSCPU_CPUID_CACHE_SUBLEAF_MAX; subleaf++) {
		cpuid_record(dump, leaf, subleaf, &recorded);
		if ((recorded.eax & 0x1fU) == CPUID_CACHE_TYPE_NONE)
			break;
	}
}
#endif
