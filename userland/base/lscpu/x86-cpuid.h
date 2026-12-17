/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86 source of lscpu's identity: the CPUID instruction.
 *
 * The work is split in two so that the decoding is tested on any host
 * with recorded register values:
 *   - lscpu_cpuid_capture executes CPUID for every leaf and sub-leaf the
 *     decoding reads and records the four registers of each in a dump.
 *   - lscpu_cpuid_decode reads only a dump and fills struct lscpu_identity.
 *
 * The specification is the Intel 64 and IA-32 Architectures Software
 * Developer's Manual, order number 325462-093US (September 2026), Volume 1
 * chapter 21 "Processor Identification and Feature Determination"; the
 * table numbers below are of that edition.  The leaves AMD defines alone
 * (8000001DH) and AMD's reading of the signature follow the AMD64
 * Architecture Programmer's Manual Volume 3, appendix E.  The hypervisor
 * leaf 40000000H is the convention the hypervisors share (the leaf range is
 * reserved for software by the SDM's CPUID instruction description).
 */

#ifndef USERLAND_BASE_LSCPU_X86_CPUID_H
#define USERLAND_BASE_LSCPU_X86_CPUID_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/lscpu/lscpu.h"

/*
 * The most leaves one dump holds.  The capture records at most: leaf 0,
 * 1, up to 16 sub-leaves of 04H, 07H sub-leaves 0 and 1, 40000000H,
 * 80000000H, 80000001H, 80000002H-80000004H, 80000008H and up to 16
 * sub-leaves of 8000001DH; 48 in all.
 */
#define LSCPU_CPUID_DUMP_MAX	64U

/* The most sub-leaves of a cache leaf (04H, 8000001DH) the capture reads. */
#define LSCPU_CPUID_CACHE_SUBLEAF_MAX	16U

/*
 * One execution of CPUID: the leaf (EAX on input), the sub-leaf (ECX on
 * input, 0 for a leaf without sub-leaves) and the four registers it gave.
 */
struct lscpu_cpuid_leaf {
	uint32_t leaf;
	uint32_t subleaf;
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
};

/*
 * The CPUID values of one logical CPU, as captured or as a test records
 * them.  count leaves are valid, in any order; a (leaf, subleaf) pair
 * appears at most once.  A leaf absent from the dump is a leaf the
 * processor does not report (above its maximum leaf).  The caller owns the
 * structure; nothing in it is allocated.
 */
struct lscpu_cpuid_dump {
	size_t count;
	struct lscpu_cpuid_leaf leaves[LSCPU_CPUID_DUMP_MAX];
};

/*
 * Executes CPUID on the CPU the program runs on and records every leaf the
 * decoding reads.
 *
 * The leaves recorded, each only when the maximum leaf of its range
 * (CPUID.00H:EAX for the basic range, CPUID.80000000H:EAX for the
 * extended range) is at least the leaf:
 *   - 00H, 01H;
 *   - 04H sub-leaves 0, 1, ... up to and including the first whose
 *     EAX[4:0] is 0, at most LSCPU_CPUID_CACHE_SUBLEAF_MAX (Table 21-14);
 *   - 07H sub-leaf 0, and sub-leaf 1 when CPUID.07H.00H:EAX is at least 1
 *     (Table 21-17);
 *   - 40000000H, only when CPUID.01H:ECX[31] is set (a hypervisor is
 *     present; Table 21-9); it is recorded whatever the basic maximum;
 *   - 80000000H always; 80000001H, 80000002H, 80000003H, 80000004H,
 *     80000008H;
 *   - 8000001DH sub-leaves as for 04H, only when CPUID.80000001H:ECX[22]
 *     (topology extensions) is set and the vendor is "AuthenticAMD" or
 *     "HygonGenuine".
 *
 * The CPU is whichever the scheduler runs the program on; zedBSD's libc
 * has no call to choose it.
 *
 * Returns 0 and fills dump; or EINVAL for a NULL dump; or ENOTSUP on an
 * architecture other than x86_64 (dump is then empty).
 */
int lscpu_cpuid_capture(struct lscpu_cpuid_dump *dump);

/*
 * Finds one leaf of a dump.
 *
 * Returns 0 and copies the leaf into out, or ENOENT when the dump does not
 * hold that (leaf, subleaf), or EINVAL for a NULL dump or out.
 */
int lscpu_cpuid_lookup(const struct lscpu_cpuid_dump *dump, uint32_t leaf, uint32_t subleaf, struct lscpu_cpuid_leaf *out);

/*
 * Decodes a dump into the identity of the processor.
 *
 * Fills, and sets the bit in identity->known of, each group the dump has
 * the leaves for; leaves the other fields of identity as they were:
 *   - VENDOR (00H): EBX, EDX, ECX as twelve characters in that order.
 *   - SIGNATURE (01H:EAX, Table 21-6): stepping EAX[3:0]; family
 *     EAX[11:8], plus EAX[27:20] when EAX[11:8] is 0FH; model EAX[7:4],
 *     with EAX[19:16] put above it (shifted left 4) when EAX[11:8] is 06H
 *     or 0FH for vendor "GenuineIntel" and when it is 0FH for any other
 *     vendor (AMD's reading).
 *   - MODEL_NAME (80000002H-80000004H, Tables 21-91 to 21-93): the 48
 *     bytes EAX, EBX, ECX, EDX of each leaf in order, little-endian, cut at
 *     the first NUL, leading and trailing spaces removed.  Not set when the
 *     name is empty.
 *   - OP_MODES (80000001H:EDX[29], Table 21-90): 32 always, and 64 when the
 *     bit is set.  Set whenever 80000001H is in the dump.
 *   - ADDRESS_SIZES (80000008H:EAX, Table 21-98): physical EAX[7:0],
 *     virtual EAX[15:8].
 *   - FLAGS: the names of the set bits of 01H:EDX, 01H:ECX, 80000001H:EDX,
 *     80000001H:ECX, 07H.00H:EBX, 07H.00H:ECX, 07H.00H:EDX and 07H.01H:EAX,
 *     in that order and bit order, from the module's name table (bits
 *     without a name are skipped).  Set when 01H is in the dump.  When the
 *     names exceed LSCPU_FLAGS_MAX - 1 bytes, the list ends at the last
 *     whole name that fits.
 *   - VIRTUALIZATION: "VT-x" when 01H:ECX[5] (VMX) is set, "AMD-V" when
 *     80000001H:ECX[2] (SVM) is set.  Set only when one of them is.
 *   - HYPERVISOR (40000000H): the twelve bytes EBX, ECX, EDX compared with
 *     the module's table of signatures ("KVMKVMKVM\0\0\0" gives "KVM",
 *     "Microsoft Hv" gives "Microsoft", "VMwareVMware" gives "VMware",
 *     "XenVMMXenVMM" gives "Xen", "TCGTCGTCGTCG" gives "QEMU",
 *     "VBoxVBoxVBox" gives "Oracle", "bhyve bhyve " gives "bhyve",
 *     " lrpepyh  vr" gives "Parallels"); an unknown signature gives its
 *     bytes 21H-7EH in order (spaces, NULs and other bytes dropped).  Set
 *     when 40000000H is in the dump and the result is not empty.
 *   - CACHES (04H for "GenuineIntel", 8000001DH for the AMD vendors; the
 *     same layout, Table 21-14): for each sub-leaf in order until EAX[4:0]
 *     is 0: type EAX[4:0] (1 data, 2 instruction, 3 unified; other values
 *     end the list), level EAX[7:5], sharing EAX[25:14] + 1, line_size
 *     EBX[11:0] + 1, partitions EBX[21:12] + 1, ways EBX[31:22] + 1 (0 when
 *     EAX[9], fully associative, is set), sets ECX + 1, and size =
 *     ways x partitions x line_size x sets computed in 64 bits (with the
 *     fully associative cache's ways taken as EBX[31:22] + 1 for the
 *     size); a product that would exceed 64 bits gives UINT64_MAX.  At
 *     most LSCPU_CACHE_MAX caches; set when at least one is.
 *
 * The dump is untrusted data: any register values give a terminated
 * identity, no read outside the dump and no overflow.
 *
 * Returns 0; or EINVAL for a NULL dump or identity, or a dump whose count
 * exceeds LSCPU_CPUID_DUMP_MAX; or ENOENT when the dump lacks leaf 00H
 * (identity is then unchanged).
 */
int lscpu_cpuid_decode(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);

#endif
