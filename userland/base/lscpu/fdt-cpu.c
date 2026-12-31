/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Processor identity and cache extraction from a flattened device tree.
 *
 * Reads /cpus/cpu@* nodes to populate model name (from compatible),
 * RISC-V feature flags (from riscv,isa and riscv,isa-extensions), RISC-V
 * virtual address width (from mmu-type), and any caches described on the
 * CPU nodes or linked through next-level-cache phandles.
 */

#include "userland/base/lscpu/lscpu.h"
#include "userland/base/common/fdt-read.h"

#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Maximum distinct (cache node, cache type) records tracked during decode. */
#define FDT_CPU_CACHE_TRACK_MAX		64U

/* Maximum depth followed along next-level-cache phandles to prevent loops. */
#define FDT_CPU_CACHE_CHAIN_MAX		8U

/* Maximum length of one normalized ISA extension token. */
#define FDT_CPU_ISA_TOKEN_MAX		64U

/*
 * One tracked cache instance discovered while walking /cpus/cpu@*.
 *
 * node is FDT_READ_NO_NODE for L1 caches defined inline on CPU nodes (so
 * every CPU shares the per-CPU shape with sharing 1), or the phandle target
 * node offset for separate cache nodes so sharing counts referencing CPUs.
 */
struct fdt_cpu_cache_entry {
	uint32_t node;
	unsigned int level;
	unsigned int type;
	uint64_t size;
	unsigned int line_size;
	unsigned int sets;
	unsigned int sharing;
};

/*
 * Known compatible string to display model name mappings.
 *
 * Unlisted strings are kept verbatim so new SoCs remain identifiable.
 */
struct fdt_cpu_model_map {
	const char *compatible;
	const char *display_name;
};

static const struct fdt_cpu_model_map model_map[] = {
	{ "arm,cortex-a35", "Cortex-A35" },
	{ "arm,cortex-a53", "Cortex-A53" },
	{ "arm,cortex-a55", "Cortex-A55" },
	{ "arm,cortex-a57", "Cortex-A57" },
	{ "arm,cortex-a72", "Cortex-A72" },
	{ "arm,cortex-a76", "Cortex-A76" },
	{ "arm,cortex-a78", "Cortex-A78" },
	{ "arm,cortex-a510", "Cortex-A510" },
	{ "arm,cortex-a710", "Cortex-A710" },
	{ "arm,neoverse-n1", "Neoverse-N1" },
	{ "arm,neoverse-n2", "Neoverse-N2" },
	{ "arm,neoverse-v1", "Neoverse-V1" },
	{ NULL, NULL }
};

static int is_cpu_node(const struct fdt_read *fdt, uint32_t node);
static void decode_model_name(const struct fdt_read *fdt, uint32_t cpu_node, struct lscpu_identity *identity);
static void decode_mmu_type(const struct fdt_read *fdt, uint32_t cpu_node, struct lscpu_identity *identity);
static int flag_present(const char *flags, const char *token);
static void append_flag(struct lscpu_identity *identity, const char *token);
static void decode_isa_string(struct lscpu_identity *identity, const char *isa, size_t length);
static void decode_isa_extensions(struct lscpu_identity *identity, const uint8_t *list, uint32_t length);
static void decode_flags(const struct fdt_read *fdt, uint32_t cpu_node, struct lscpu_identity *identity);
static uint32_t read_u32_prop(const struct fdt_read *fdt, uint32_t node, const char *name);
static void track_cache(struct fdt_cpu_cache_entry *tracked, size_t *tracked_count, uint32_t node_key, unsigned int level, unsigned int type, uint64_t size, unsigned int line_size, unsigned int sets, int count_sharing);
static void collect_node_caches(const struct fdt_read *fdt, uint32_t node, uint32_t node_key, unsigned int level, int count_sharing, struct fdt_cpu_cache_entry *tracked, size_t *tracked_count);
static void collect_cpu_caches(const struct fdt_read *fdt, uint32_t cpu_node, struct fdt_cpu_cache_entry *tracked, size_t *tracked_count);
static void finalize_caches(const struct fdt_cpu_cache_entry *tracked, size_t tracked_count, struct lscpu_identity *identity);

/*
 * Extracts CPU model, ISA flags, virtual address width, and cache geometry
 * from a device tree blob into identity.
 */
int
lscpu_fdt_decode(
	const void *blob,
	size_t size,
	struct lscpu_identity *identity)
{
	struct fdt_read fdt;
	struct fdt_cpu_cache_entry tracked[FDT_CPU_CACHE_TRACK_MAX];
	size_t tracked_count;
	uint32_t cpus_node;
	uint32_t child;
	int found_cpu;
	int error;

	/* Rejects missing buffers or outputs. */
	if (blob == NULL || identity == NULL)
		return EINVAL;

	/* Parses and validates the device tree blob. */
	error = fdt_read_open(&fdt, blob, size);
	if (error != 0)
		return error;

	/* Locates /cpus; trees without it have no CPU description. */
	error = fdt_read_node_by_path(&fdt, "/cpus", &cpus_node);
	if (error != 0)
		return error;

	/* Walks every CPU child under /cpus to gather identity and cache links. */
	tracked_count = 0U;
	found_cpu = 0;
	child = FDT_READ_NO_NODE;
	for (;;) {
		error = fdt_read_child(&fdt, cpus_node, child, &child);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;

		if (is_cpu_node(&fdt, child) == 0)
			continue;

		found_cpu = 1;
		decode_model_name(&fdt, child, identity);
		decode_mmu_type(&fdt, child, identity);
		decode_flags(&fdt, child, identity);
		collect_cpu_caches(&fdt, child, tracked, &tracked_count);
	}

	/* Reports absence when /cpus contains no CPU child nodes. */
	if (found_cpu == 0)
		return ENOENT;

	/* Deduplicates tracked cache records into identity->caches. */
	finalize_caches(tracked, tracked_count, identity);

	/* Succeeded: identity holds everything discovered in the device tree. */
	return 0;
}

/* Reports 1 if node under /cpus represents a CPU, 0 otherwise. */
static int
is_cpu_node(
	const struct fdt_read *fdt,
	uint32_t node)
{
	const uint8_t *value;
	const char *name;
	uint32_t length;
	int error;

	/* Accepts explicit device_type = "cpu". */
	error = fdt_read_property(fdt, node, "device_type", &value, &length);
	if (error == 0 && length == 4U && memcmp(value, "cpu", 4U) == 0)
		return 1;

	/* Falls back to node name "cpu" or "cpu@...". */
	error = fdt_read_node_name(fdt, node, &name);
	if (error != 0)
		return 0;
	if (strcmp(name, "cpu") == 0 || strncmp(name, "cpu@", 4U) == 0)
		return 1;

	/* Not a CPU node (for example cpu-map or l2-cache0). */
	return 0;
}

/* Extracts the processor model name from compatible if not already known. */
static void
decode_model_name(
	const struct fdt_read *fdt,
	uint32_t cpu_node,
	struct lscpu_identity *identity)
{
	const uint8_t *value;
	const char *first;
	const char *mapped;
	const char *candidate;
	uint32_t length;
	uint32_t offset;
	uint32_t end;
	size_t idx;
	size_t len;
	int error;

	/* Keeps the first model name discovered across CPU nodes. */
	if ((identity->known & LSCPU_KNOWN_MODEL_NAME) != 0U)
		return;

	error = fdt_read_property(fdt, cpu_node, "compatible", &value, &length);
	if (error != 0 || length == 0U)
		return;

	/* Scans the NUL-separated compatible list for a known mapping first. */
	first = NULL;
	mapped = NULL;
	offset = 0U;
	while (offset < length) {
		end = offset;
		while (end < length && value[end] != 0U)
			end++;

		if (end > offset && end < length) {
			candidate = (const char *)(value + offset);
			if (first == NULL)
				first = candidate;
			for (idx = 0U; model_map[idx].compatible != NULL; idx++) {
				if (strcmp(candidate, model_map[idx].compatible) == 0) {
					mapped = model_map[idx].display_name;
					break;
				}
			}
			if (mapped != NULL)
				break;
		}
		offset = end + 1U;
	}

	/* Falls back to the first compatible entry if no mapping matched. */
	if (mapped == NULL)
		mapped = first;
	if (mapped == NULL || mapped[0] == '\0')
		return;

	len = strlen(mapped);
	if (len >= sizeof(identity->model_name))
		len = sizeof(identity->model_name) - 1U;
	memcpy(identity->model_name, mapped, len);
	identity->model_name[len] = '\0';
	identity->known |= LSCPU_KNOWN_MODEL_NAME;
}

/* Extracts RISC-V virtual address width from mmu-type if not already known. */
static void
decode_mmu_type(
	const struct fdt_read *fdt,
	uint32_t cpu_node,
	struct lscpu_identity *identity)
{
	const uint8_t *value;
	const char *mmu;
	uint32_t length;
	unsigned int bits;
	int error;

	/* Keeps the first virtual address width discovered. */
	if ((identity->known & LSCPU_KNOWN_ADDRESS_SIZES) != 0U)
		return;

	error = fdt_read_property(fdt, cpu_node, "mmu-type", &value, &length);
	if (error != 0 || length == 0U)
		return;
	if (memchr(value, '\0', length) == NULL)
		return;

	/* Maps RISC-V paging modes to their virtual address bit widths. */
	mmu = (const char *)value;
	bits = 0U;
	if (strcmp(mmu, "riscv,sv32") == 0)
		bits = 32U;
	else if (strcmp(mmu, "riscv,sv39") == 0)
		bits = 39U;
	else if (strcmp(mmu, "riscv,sv48") == 0)
		bits = 48U;
	else if (strcmp(mmu, "riscv,sv57") == 0)
		bits = 57U;

	if (bits == 0U)
		return;

	identity->virtual_bits = bits;
	identity->known |= LSCPU_KNOWN_ADDRESS_SIZES;
}

/* Reports 1 if token is already present as a space-delimited word in flags. */
static int
flag_present(
	const char *flags,
	const char *token)
{
	const char *cursor;
	const char *space;
	size_t word_len;
	size_t token_len;

	/* Scans space-delimited words in flags. */
	token_len = strlen(token);
	cursor = flags;
	while (*cursor != '\0') {
		while (*cursor == ' ')
			cursor++;
		if (*cursor == '\0')
			break;
		space = strchr(cursor, ' ');
		if (space != NULL)
			word_len = (size_t)(space - cursor);
		else
			word_len = strlen(cursor);

		if (word_len == token_len && memcmp(cursor, token, token_len) == 0)
			return 1;
		cursor += word_len;
	}

	/* Word not found. */
	return 0;
}

/* Appends one normalized feature flag to identity->flags without duplication. */
static void
append_flag(
	struct lscpu_identity *identity,
	const char *token)
{
	size_t existing_len;
	size_t token_len;

	/* Skips empty tokens or tokens already recorded. */
	if (token == NULL || token[0] == '\0')
		return;
	if (flag_present(identity->flags, token) != 0)
		return;

	existing_len = strlen(identity->flags);
	token_len = strlen(token);
	if (existing_len > 0U) {
		if (existing_len + 1U + token_len >= sizeof(identity->flags))
			return;
		identity->flags[existing_len++] = ' ';
	} else {
		if (token_len >= sizeof(identity->flags))
			return;
	}

	memcpy(identity->flags + existing_len, token, token_len);
	identity->flags[existing_len + token_len] = '\0';
	identity->known |= LSCPU_KNOWN_FLAGS;
}

/* Parses a riscv,isa string such as "rv64imafdc_zicsr" into flag tokens. */
static void
decode_isa_string(
	struct lscpu_identity *identity,
	const char *isa,
	size_t length)
{
	char token[FDT_CPU_ISA_TOKEN_MAX];
	unsigned char ch;
	size_t pos;
	size_t tlen;

	/* Skips the "rv32" or "rv64" architecture prefix. */
	pos = 0U;
	if (length >= 4U &&
	    (isa[0] == 'r' || isa[0] == 'R') &&
	    (isa[1] == 'v' || isa[1] == 'V') &&
	    ((isa[2] == '6' && isa[3] == '4') || (isa[2] == '3' && isa[3] == '2')))
		pos = 4U;

	/* Splits single-letter base extensions and underscore-separated names. */
	while (pos < length && isa[pos] != '\0') {
		ch = (unsigned char)isa[pos];
		if (ch == '_') {
			pos++;
			continue;
		}

		if (ch == 'z' || ch == 'Z' || ch == 's' || ch == 'S' || ch == 'x' || ch == 'X') {
			/* Multi-letter extension runs until '_' or end of string. */
			tlen = 0U;
			while (pos < length && isa[pos] != '\0' && isa[pos] != '_') {
				if (tlen + 1U < sizeof(token))
					token[tlen++] = (char)tolower((unsigned char)isa[pos]);
				pos++;
			}
			token[tlen] = '\0';
			append_flag(identity, token);
		} else if (isalpha(ch) != 0) {
			token[0] = (char)tolower(ch);
			token[1] = '\0';
			append_flag(identity, token);
			pos++;
		} else {
			pos++;
		}
	}
}

/* Appends entries from a NUL-separated riscv,isa-extensions list. */
static void
decode_isa_extensions(
	struct lscpu_identity *identity,
	const uint8_t *list,
	uint32_t length)
{
	uint32_t offset;
	uint32_t end;

	/* Scans each NUL-terminated extension string. */
	offset = 0U;
	while (offset < length) {
		end = offset;
		while (end < length && list[end] != 0U)
			end++;
		if (end > offset && end < length)
			append_flag(identity, (const char *)(list + offset));
		offset = end + 1U;
	}
}

/* Extracts RISC-V ISA feature flags from riscv,isa and riscv,isa-extensions. */
static void
decode_flags(
	const struct fdt_read *fdt,
	uint32_t cpu_node,
	struct lscpu_identity *identity)
{
	const uint8_t *value;
	uint32_t length;
	int error;

	/* Reads single- and multi-letter extensions from riscv,isa if present. */
	error = fdt_read_property(fdt, cpu_node, "riscv,isa", &value, &length);
	if (error == 0 && length > 0U && memchr(value, '\0', length) != NULL)
		decode_isa_string(identity, (const char *)value, length - 1U);

	/* Reads explicit extension names from riscv,isa-extensions if present. */
	error = fdt_read_property(fdt, cpu_node, "riscv,isa-extensions", &value, &length);
	if (error == 0 && length > 0U)
		decode_isa_extensions(identity, value, length);
}

/* Reads a 1-cell 32-bit property, returning 0 when absent or non-32-bit. */
static uint32_t
read_u32_prop(
	const struct fdt_read *fdt,
	uint32_t node,
	const char *name)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t out;
	int error;

	/* Looks up the named property and decodes one big-endian cell. */
	error = fdt_read_property(fdt, node, name, &value, &length);
	if (error != 0)
		return 0U;
	if (fdt_read_u32(value, length, &out) != 0)
		return 0U;

	/* Succeeded. */
	return out;
}

/* Records or updates one cache entry in the tracking table. */
static void
track_cache(
	struct fdt_cpu_cache_entry *tracked,
	size_t *tracked_count,
	uint32_t node_key,
	unsigned int level,
	unsigned int type,
	uint64_t size,
	unsigned int line_size,
	unsigned int sets,
	int count_sharing)
{
	size_t i;

	/* Ignores caches with no reported size. */
	if (size == 0U || level == 0U)
		return;

	/* Updates sharing or skips duplicates depending on whether the node is shared. */
	for (i = 0U; i < *tracked_count; i++) {
		if (count_sharing != 0) {
			if (tracked[i].node == node_key && tracked[i].type == type) {
				tracked[i].sharing++;
				return;
			}
		} else {
			if (tracked[i].node == FDT_READ_NO_NODE &&
			    tracked[i].level == level &&
			    tracked[i].type == type &&
			    tracked[i].size == size &&
			    tracked[i].line_size == line_size &&
			    tracked[i].sets == sets)
				return;
		}
	}

	/* Appends a new tracked cache entry if capacity remains. */
	if (*tracked_count >= FDT_CPU_CACHE_TRACK_MAX)
		return;

	tracked[*tracked_count].node = node_key;
	tracked[*tracked_count].level = level;
	tracked[*tracked_count].type = type;
	tracked[*tracked_count].size = size;
	tracked[*tracked_count].line_size = line_size;
	tracked[*tracked_count].sets = sets;
	tracked[*tracked_count].sharing = 1U;
	(*tracked_count)++;
}

/* Reads cache properties attached to one CPU or cache node. */
static void
collect_node_caches(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t node_key,
	unsigned int level,
	int count_sharing,
	struct fdt_cpu_cache_entry *tracked,
	size_t *tracked_count)
{
	const uint8_t *dummy;
	uint32_t dummy_len;
	uint64_t size;
	unsigned int line_size;
	unsigned int sets;
	int unified;

	/* Checks for a unified cache when cache-unified or cache-size is present. */
	unified = (fdt_read_property(fdt, node, "cache-unified", &dummy, &dummy_len) == 0);
	size = read_u32_prop(fdt, node, "cache-size");
	if (unified != 0 || size != 0U) {
		line_size = read_u32_prop(fdt, node, "cache-line-size");
		sets = read_u32_prop(fdt, node, "cache-sets");
		track_cache(tracked, tracked_count, node_key, level, LSCPU_CACHE_UNIFIED, size, line_size, sets, count_sharing);
		return;
	}

	/* Checks split data cache properties. */
	size = read_u32_prop(fdt, node, "d-cache-size");
	if (size != 0U) {
		line_size = read_u32_prop(fdt, node, "d-cache-line-size");
		sets = read_u32_prop(fdt, node, "d-cache-sets");
		track_cache(tracked, tracked_count, node_key, level, LSCPU_CACHE_DATA, size, line_size, sets, count_sharing);
	}

	/* Checks split instruction cache properties. */
	size = read_u32_prop(fdt, node, "i-cache-size");
	if (size != 0U) {
		line_size = read_u32_prop(fdt, node, "i-cache-line-size");
		sets = read_u32_prop(fdt, node, "i-cache-sets");
		track_cache(tracked, tracked_count, node_key, level, LSCPU_CACHE_INSTRUCTION, size, line_size, sets, count_sharing);
	}
}

/* Collects L1 caches on cpu_node and follows next-level-cache phandles. */
static void
collect_cpu_caches(
	const struct fdt_read *fdt,
	uint32_t cpu_node,
	struct fdt_cpu_cache_entry *tracked,
	size_t *tracked_count)
{
	uint32_t visited[FDT_CPU_CACHE_CHAIN_MAX];
	uint32_t current;
	uint32_t phandle;
	uint32_t next_node;
	unsigned int level;
	unsigned int prop_level;
	unsigned int depth;
	unsigned int i;
	int seen_before;

	/* Collects any inline L1 caches directly described on the CPU node. */
	collect_node_caches(fdt, cpu_node, FDT_READ_NO_NODE, 1U, 0, tracked, tracked_count);

	/* Walks next-level-cache phandles with cycle detection. */
	current = cpu_node;
	level = 1U;
	for (depth = 0U; depth < FDT_CPU_CACHE_CHAIN_MAX; depth++) {
		phandle = read_u32_prop(fdt, current, "next-level-cache");
		if (phandle == 0U)
			break;
		if (fdt_read_find_phandle(fdt, phandle, &next_node) != 0)
			break;

		seen_before = 0;
		for (i = 0U; i < depth; i++) {
			if (visited[i] == next_node) {
				seen_before = 1;
				break;
			}
		}
		if (seen_before != 0)
			break;

		visited[depth] = next_node;
		prop_level = read_u32_prop(fdt, next_node, "cache-level");
		if (prop_level != 0U)
			level = prop_level;
		else
			level++;

		collect_node_caches(fdt, next_node, next_node, level, 1, tracked, tracked_count);
		current = next_node;
	}
}

/* Deduplicates tracked cache records into identity->caches. */
static void
finalize_caches(
	const struct fdt_cpu_cache_entry *tracked,
	size_t tracked_count,
	struct lscpu_identity *identity)
{
	struct lscpu_cache *cache;
	uint64_t denom;
	size_t i;
	size_t j;
	int duplicate;

	/* Adds distinct cache shapes up to LSCPU_CACHE_MAX. */
	for (i = 0U; i < tracked_count; i++) {
		if (identity->cache_count >= LSCPU_CACHE_MAX)
			break;

		duplicate = 0;
		for (j = 0U; j < identity->cache_count; j++) {
			cache = &identity->caches[j];
			if (cache->level == tracked[i].level &&
			    cache->type == tracked[i].type &&
			    cache->size == tracked[i].size &&
			    cache->line_size == tracked[i].line_size &&
			    cache->sets == tracked[i].sets &&
			    cache->sharing == tracked[i].sharing) {
				duplicate = 1;
				break;
			}
		}
		if (duplicate != 0)
			continue;

		cache = &identity->caches[identity->cache_count];
		memset(cache, 0, sizeof(*cache));
		cache->level = tracked[i].level;
		cache->type = tracked[i].type;
		cache->size = tracked[i].size;
		cache->line_size = tracked[i].line_size;
		cache->sets = tracked[i].sets;
		cache->sharing = tracked[i].sharing;

		/* Computes associativity ways when sets and line size divide size evenly. */
		if (cache->sets != 0U && cache->line_size != 0U) {
			denom = (uint64_t)cache->sets * (uint64_t)cache->line_size;
			if (denom != 0U && (cache->size % denom) == 0U)
				cache->ways = (unsigned int)(cache->size / denom);
		}

		identity->cache_count++;
		identity->known |= LSCPU_KNOWN_CACHES;
	}
}
