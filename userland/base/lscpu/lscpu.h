/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What lscpu knows of the processors, whatever source it came from, and the
 * pure calculations on it (summary.c).
 *
 * The identity of the processor (vendor, model, flags, caches, address
 * sizes) is filled by one architecture's source: on x86 the CPUID
 * instruction (x86-cpuid.h).  Another source, such as the machine's device
 * tree on arm64 and riscv64, fills the same structure; each field group has
 * a bit in known, and lscpu shows only what is known.
 *
 * The CPUs themselves (how many, their package, core and thread, their
 * class and rates) come from /dev/thermal's KERN_THERMAL_GET_CPU, or from
 * hw.ncpu alone when /dev/thermal is missing; main.c reads them into
 * struct lscpu_cpu records and summary.c summarizes them.
 *
 * Conventions: a function that can fail returns 0 or an errno value
 * (EINVAL for an argument out of range, ENOBUFS for a buffer too small).
 * Text buffers are always terminated when their size is at least 1.
 */

#ifndef USERLAND_BASE_LSCPU_LSCPU_H
#define USERLAND_BASE_LSCPU_LSCPU_H

#include <stddef.h>
#include <stdint.h>

/*
 * The sizes of the text fields of struct lscpu_identity, NUL included.
 *
 * The vendor is twelve characters on x86 (CPUID leaf 0); the model name is
 * at most 48 (the brand string of leaves 80000002H-80000004H), and a
 * longer name from another source is cut.  The flags are the names of the
 * features separated by single spaces; 4096 bytes hold every name of the
 * x86 table with room to spare.
 */
#define LSCPU_VENDOR_MAX	16U
#define LSCPU_MODEL_NAME_MAX	64U
#define LSCPU_VIRTUALIZATION_MAX	16U
#define LSCPU_HYPERVISOR_MAX	32U
#define LSCPU_FLAGS_MAX		4096U

/* The most caches one identity describes (L1d, L1i, L2, L3 and a few more). */
#define LSCPU_CACHE_MAX		8U

/*
 * The field groups of struct lscpu_identity that a source filled
 * (lscpu_identity's known).  A field outside a known group is zero or
 * empty and is not shown.
 */
#define LSCPU_KNOWN_VENDOR		0x0001U	/* vendor */
#define LSCPU_KNOWN_MODEL_NAME		0x0002U	/* model_name */
#define LSCPU_KNOWN_SIGNATURE		0x0004U	/* family, model, stepping */
#define LSCPU_KNOWN_OP_MODES		0x0008U	/* op_modes */
#define LSCPU_KNOWN_ADDRESS_SIZES	0x0010U	/* physical_bits, virtual_bits */
#define LSCPU_KNOWN_FLAGS		0x0020U	/* flags */
#define LSCPU_KNOWN_VIRTUALIZATION	0x0040U	/* virtualization */
#define LSCPU_KNOWN_HYPERVISOR		0x0080U	/* hypervisor */
#define LSCPU_KNOWN_CACHES		0x0100U	/* caches, cache_count */

/* The modes the processor can run programs in (lscpu_identity's op_modes). */
#define LSCPU_OP_MODE_32	0x1U
#define LSCPU_OP_MODE_64	0x2U

/* What a cache holds (lscpu_cache's type). */
#define LSCPU_CACHE_DATA	1U
#define LSCPU_CACHE_INSTRUCTION	2U
#define LSCPU_CACHE_UNIFIED	3U

/*
 * The size of a buffer that always holds lscpu_cache_name's text ("L1d",
 * "L2", "L10i").
 */
#define LSCPU_CACHE_NAME_MAX	8U

/*
 * One cache as the processor describes it: one instance of it, and how
 * many logical CPUs share that instance.
 *
 * level: 1 and up.  type: LSCPU_CACHE_*.  size: bytes of one instance.
 * ways: the associativity, 0 when the cache is fully associative or the
 * source does not say.  line_size: bytes of a coherency line.  sets: number
 * of sets.  partitions: physical line partitions (PHY-LINE), 0 when not
 * known.  sharing: the most logical CPUs that share one instance, as the
 * source reports it (x86: 1 + CPUID.04H:EAX[25:14]), 0 when not known.
 * Written by the identity's source, read by lscpu's output.
 */
struct lscpu_cache {
	unsigned int level;
	unsigned int type;
	uint64_t size;
	unsigned int ways;
	unsigned int line_size;
	unsigned int sets;
	unsigned int partitions;
	unsigned int sharing;
};

/*
 * The identity of the machine's processors, as one source describes them.
 *
 * known says which field groups the source filled (LSCPU_KNOWN_*).  The
 * caller zeroes the structure before a source fills it; a source sets the
 * bits of the groups it filled and leaves the others alone, so a second
 * source may fill what the first could not.
 *
 * vendor: "GenuineIntel", "AuthenticAMD" and the like.  model_name: the
 * processor's name with leading and trailing spaces removed.  family,
 * model, stepping: the display values (x86: DisplayFamily, DisplayModel and
 * the stepping ID).  op_modes: LSCPU_OP_MODE_* or-ed.  physical_bits,
 * virtual_bits: the address sizes.  flags: feature names separated by one
 * space, in the order of the source's table, no space at either end.
 * virtualization: "VT-x" or "AMD-V".  hypervisor: the vendor of the
 * hypervisor the system runs under ("KVM", "Microsoft"), empty on bare
 * metal.  caches: cache_count entries in the order the source lists them.
 */
struct lscpu_identity {
	unsigned int known;
	char vendor[LSCPU_VENDOR_MAX];
	char model_name[LSCPU_MODEL_NAME_MAX];
	unsigned int family;
	unsigned int model;
	unsigned int stepping;
	unsigned int op_modes;
	unsigned int physical_bits;
	unsigned int virtual_bits;
	char flags[LSCPU_FLAGS_MAX];
	char virtualization[LSCPU_VIRTUALIZATION_MAX];
	char hypervisor[LSCPU_HYPERVISOR_MAX];
	size_t cache_count;
	struct lscpu_cache caches[LSCPU_CACHE_MAX];
};

/*
 * The class of a CPU's core (lscpu_cpu's core_class), the same numbers as
 * KERN_THERMAL_CPU_CORE_* of <uapi/thermal.h>.
 */
#define LSCPU_CORE_UNKNOWN	0U
#define LSCPU_CORE_PERFORMANCE	1U
#define LSCPU_CORE_EFFICIENCY	2U

/* A topology number nobody knows (KERN_THERMAL_UNKNOWN of <uapi/thermal.h>). */
#define LSCPU_UNKNOWN		0xffffffffU

/*
 * One logical CPU, as /dev/thermal describes it.
 *
 * index: the kernel's CPU number.  package, core, thread: its place, or
 * LSCPU_UNKNOWN.  core_class: LSCPU_CORE_*.  highest_mhz: its highest
 * rate, 0 when not known.  lowest_mhz: the lowest rate of its domain, 0
 * when not known.  current_mhz: the rate it ran at lately, 0 when not
 * known.  online: 1 when it runs (every CPU the kernel lists runs today).
 * Filled by main.c, read by summary.c and the output.
 */
struct lscpu_cpu {
	unsigned int index;
	unsigned int package;
	unsigned int core;
	unsigned int thread;
	unsigned int core_class;
	unsigned int highest_mhz;
	unsigned int lowest_mhz;
	unsigned int current_mhz;
	int online;
};

/*
 * The counts of the summary, worked out from the CPU records.
 *
 * cpus: records given.  online: those online.  sockets: distinct known
 * packages, 0 when no package is known.  cores_per_socket: distinct
 * (package, core) pairs divided by sockets, rounded up; 0 when not known.
 * threads_per_core: the most threads any one (package, core) pair has; 0
 * when not known.  performance_cores, efficiency_cores: distinct (package,
 * core) pairs of each class (a hybrid processor has both); both 0 when no
 * class is known.  max_mhz: the largest highest_mhz, min_mhz: the smallest
 * nonzero lowest_mhz, 0 when not known.
 */
struct lscpu_topology {
	unsigned int cpus;
	unsigned int online;
	unsigned int sockets;
	unsigned int cores_per_socket;
	unsigned int threads_per_core;
	unsigned int performance_cores;
	unsigned int efficiency_cores;
	unsigned int max_mhz;
	unsigned int min_mhz;
};

/*
 * Summarizes the CPU records into the counts of lscpu's summary.
 *
 * cpus: count records (count 0 is allowed and gives all zeros; cpus may be
 * NULL only then).  A record whose package or core is LSCPU_UNKNOWN takes
 * no part in sockets, cores_per_socket, threads_per_core or the classes.
 * When some records know their package and core and others do not, the
 * three topology counts are 0 (shown as unknown).
 *
 * Returns 0 and fills out, or EINVAL for a NULL out or a NULL cpus with a
 * nonzero count.
 *
 * Hand calculation for the tests: four records (package 0, core 0, thread
 * 0), (0, 0, 1), (0, 1, 0), (0, 1, 1) give sockets 1, cores_per_socket 2,
 * threads_per_core 2.
 */
int lscpu_topology_summarize(const struct lscpu_cpu *cpus, size_t count, struct lscpu_topology *out);

/*
 * Writes a cache's name as lscpu shows it: "L" and the level, then "d" for
 * a data cache or "i" for an instruction cache ("L1d", "L1i", "L2", "L3").
 *
 * Returns 0, or EINVAL for a NULL cache or text, a size of 0 or a level of
 * 0, or ENOBUFS when the name does not fit (text is then "").
 */
int lscpu_cache_name(const struct lscpu_cache *cache, char *text, size_t size);

/*
 * Tells how many instances of a cache the machine has: the online CPUs
 * divided by the CPUs that share one instance, rounded up.
 *
 * online: the number of online CPUs.  Returns that count, at least 1, or 0
 * when the cache's sharing or online is 0 (not known).
 *
 * Hand calculation: a cache shared by 2 CPUs on 8 online CPUs has 4
 * instances; one shared by 16 on 8 has 1; one shared by 3 on 8 has 3.
 */
unsigned int lscpu_cache_instances(const struct lscpu_cache *cache, unsigned int online);

/*
 * Writes the list of CPUs whose bits are set, as ranges ("0-3,5,7-8").
 *
 * mask: words of 64 bits, CPU n being bit n % 64 of word n / 64.  bits: how
 * many bits of the mask to read.  An empty set gives "".  A run of two CPUs
 * is written as a range ("4-5").
 *
 * Returns 0, or EINVAL for a NULL mask with a nonzero bits or a NULL text or
 * a size of 0, or ENOBUFS when the list does not fit (text is then "").
 */
int lscpu_range_text(const uint64_t *mask, unsigned int bits, char *text, size_t size);

/*
 * Extracts model name, RISC-V ISA flags, virtual address width, and cache
 * descriptions from a flattened device tree blob.
 *
 * Returns 0 on success, ENOENT when the tree has no /cpus node, or an
 * errno value when the blob is malformed.
 */
int lscpu_fdt_decode(const void *blob, size_t size, struct lscpu_identity *identity);

#endif
