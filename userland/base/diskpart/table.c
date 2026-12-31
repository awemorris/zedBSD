/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Userspace GPT/MBR parser and metadata editor. No kernel-private interfaces.
 */

#include "table.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int load_protective(struct dp_table *t, unsigned *protective, unsigned *hybrid, int *sector_read);
static int copies_same(const struct dp_copy *primary, const struct dp_copy *backup);
static int write_copy(struct dp_table *t, const struct dp_copy *c, const uint8_t *header, const uint8_t *entries);
static int unchanged(struct dp_table *t, uint64_t lba, const uint8_t *expected, size_t size);
static int inspect_copy(struct dp_repair *repair, unsigned index, const struct dp_io *io, const uint8_t *mbr);
static void judge_repair(struct dp_repair *repair, const struct dp_table *protective_record, int mbr_error, unsigned protective, unsigned hybrid);
static void refuse_repair(struct dp_repair *repair, int refusal, const char *reason);
static int foreign_copy(const struct dp_repair *repair, unsigned index);
static int layout_refused(const struct dp_repair *repair, unsigned index);
static int entries_misplaced(const struct dp_repair *repair, unsigned index);
static int ranges_meet(uint64_t first, uint64_t length, uint64_t other, uint64_t other_length);

static uint32_t get32(const uint8_t *p)
{ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p)
{ return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put32(uint8_t *p, uint32_t v)
{ p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put64(uint8_t *p, uint64_t v)
{ put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static int zero(const uint8_t *p, size_t n)
{ while (n--) if (*p++) return 0; return 1; }

uint32_t dp_crc32(const void *data, size_t size)
{
	const uint8_t *p = data;
	uint32_t crc = UINT32_MAX;
	while (size--) {
		crc ^= *p++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1));
	}
	return ~crc;
}

static const unsigned guid_order[16] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
static int unhex(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}
int dp_guid_parse(const char *s, uint8_t output[16])
{
	unsigned at = 0;
	if (!s || strlen(s) != 36) return EINVAL;
	for (unsigned i = 0; i < 16; i++) {
		int a, b;
		if (i == 4 || i == 6 || i == 8 || i == 10)
			if (s[at++] != '-') return EINVAL;
		a = unhex(s[at++]); b = unhex(s[at++]);
		if (a < 0 || b < 0) return EINVAL;
		output[guid_order[i]] = (uint8_t)(a * 16 + b);
	}
	return zero(output, 16) ? EINVAL : 0;
}
void dp_guid_text(const uint8_t input[16], char output[37])
{
	const char *hex = "0123456789abcdef";
	unsigned at = 0;
	for (unsigned i = 0; i < 16; i++) {
		unsigned v = input[guid_order[i]];
		if (i == 4 || i == 6 || i == 8 || i == 10) output[at++] = '-';
		output[at++] = hex[v >> 4]; output[at++] = hex[v & 15];
	}
	output[at] = 0;
}

static int name_decode(const uint8_t *raw, char *out)
{
	unsigned at = 0;
	for (unsigned i = 0; i < 36; i++) {
		uint32_t c = raw[i * 2] | (uint32_t)raw[i * 2 + 1] << 8;
		if (!c) break;
		if (c >= 0xd800 && c <= 0xdbff) {
			uint32_t low;
			if (++i == 36) return EINVAL;
			low = raw[i * 2] | (uint32_t)raw[i * 2 + 1] << 8;
			if (low < 0xdc00 || low > 0xdfff) return EINVAL;
			c = 0x10000 + ((c - 0xd800) << 10) + low - 0xdc00;
		} else if (c >= 0xdc00 && c <= 0xdfff) return EINVAL;
		/* Never print terminal control sequences from untrusted disk names. */
		if (c < 32 || (c >= 127 && c <= 159)) c = '?';
		if (c < 0x80) out[at++] = (char)c;
		else {
			if (c >= 0x10000) out[at++] = (char)(0xf0 | (c >> 18));
			if (c >= 0x800) out[at++] = (char)((c < 0x10000 ? 0xe0 : 0x80) | ((c >> 12) & 63));
			out[at++] = (char)((c < 0x800 ? 0xc0 : 0x80) | ((c >> 6) & 63));
			out[at++] = (char)(0x80 | (c & 63));
		}
	}
	out[at] = 0;
	return 0;
}

static int name_encode(const char *s, uint8_t *out)
{
	unsigned units = 0;
	memset(out, 0, 72);
	if (!s) return 0;
	while (*s) {
		uint32_t c = (unsigned char)*s++, minimum = 0;
		unsigned more = 0;
		if (c >= 0xc2 && c <= 0xdf) { c &= 31; more = 1; minimum = 0x80; }
		else if (c >= 0xe0 && c <= 0xef) { c &= 15; more = 2; minimum = 0x800; }
		else if (c >= 0xf0 && c <= 0xf4) { c &= 7; more = 3; minimum = 0x10000; }
		else if (c >= 0x80) return EINVAL;
		while (more--) {
			unsigned v = (unsigned char)*s++;
			if ((v & 0xc0) != 0x80) return EINVAL;
			c = (c << 6) | (v & 63);
		}
		if (c < minimum || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff) ||
		    c < 32 || (c >= 127 && c <= 159)) return EINVAL;
		if (units + (c >= 0x10000 ? 2U : 1U) > 36) return ENAMETOOLONG;
		if (c >= 0x10000) {
			uint32_t hi = 0xd800 + ((c - 0x10000) >> 10);
			out[units * 2] = hi; out[units++ * 2 + 1] = hi >> 8;
			c = 0xdc00 + ((c - 0x10000) & 1023);
		}
		out[units * 2] = c; out[units++ * 2 + 1] = c >> 8;
	}
	return 0;
}

static int read_lba(const struct dp_io *io, uint64_t lba, void *p, size_t n)
{
	if (lba >= io->sectors || n > (io->sectors - lba) * io->sector_size)
		return EOVERFLOW;
	return io->read(io->context, lba * io->sector_size, p, n);
}

static int load_copy(const struct dp_io *io, uint64_t lba, struct dp_copy *c)
{
	uint32_t crc;
	uint64_t blocks, reserved;
	int error;
	/* Zeroed, so that a header that was not read holds nothing. */
	c->header = calloc(1, io->sector_size);
	if (!c->header) return ENOMEM;
	error = read_lba(io, lba, c->header, io->sector_size);
	if (error) return error;
	if (memcmp(c->header, "EFI PART", 8) || get32(c->header + 8) != 0x10000 ||
	    get32(c->header + 20)) return EINVAL;
	c->header_size = get32(c->header + 12);
	if (c->header_size < 92 || c->header_size > io->sector_size) return EINVAL;
	crc = get32(c->header + 16); put32(c->header + 16, 0);
	error = dp_crc32(c->header, c->header_size) == crc ? 0 : EINVAL;
	put32(c->header + 16, crc);
	if (error) return error;
	c->lba = get64(c->header + 24); c->alternate = get64(c->header + 32);
	c->first = get64(c->header + 40); c->last = get64(c->header + 48);
	c->table_lba = get64(c->header + 72);
	c->slots = get32(c->header + 80); c->entry_size = get32(c->header + 84);
	if (c->lba != lba || c->alternate >= io->sectors || c->alternate == lba ||
	    c->alternate == 0 || (lba != 1 && c->alternate != 1) ||
	    c->first > c->last || c->last >= io->sectors ||
	    zero(c->header + 56, 16) || !c->slots || c->slots > DP_MAX_SLOTS ||
	    c->entry_size < 128 || c->entry_size > 4096 ||
	    (c->entry_size & (c->entry_size - 1))) return EINVAL;
	c->bytes = (size_t)c->slots * c->entry_size;
	if (c->bytes > 1024U * 1024U) return EOPNOTSUPP;
	blocks = (c->bytes + io->sector_size - 1) / io->sector_size;
	reserved = (16384U + io->sector_size - 1) / io->sector_size;
	if (c->first < 2 + reserved || c->table_lba < 2 ||
	    c->table_lba >= io->sectors || blocks > io->sectors - c->table_lba)
		return EINVAL;
	if (lba == 1) {
		if (c->table_lba + blocks > c->first || c->alternate <= c->last ||
		    c->alternate - c->last <= reserved) return EINVAL;
	} else if (c->table_lba <= c->last || c->table_lba + blocks > lba ||
	    lba - c->last <= reserved) return EINVAL;
	c->entries = malloc(c->bytes);
	if (!c->entries) return ENOMEM;
	error = read_lba(io, c->table_lba, c->entries, c->bytes);
	if (error) return error;
	return dp_crc32(c->entries, c->bytes) == get32(c->header + 88) ? 0 : EINVAL;
}

static int parse_parts(struct dp_table *t, const uint8_t *raw)
{
	struct dp_copy *c = &t->copy[t->selected];
	t->count = 0;
	for (unsigned i = 0; i < t->slots; i++) {
		const uint8_t *p = raw + (t->format == DP_GPT ? i * c->entry_size : 446 + i * 16);
		struct dp_part *part = &t->parts[t->count];
		uint64_t last;
		memset(part, 0, sizeof(*part));
		part->slot = i + 1;
		if (t->format == DP_GPT) {
			if (zero(p, 16)) continue;
			part->start = get64(p + 32); last = get64(p + 40);
			if (zero(p + 16, 16) || part->start < c->first || last > c->last ||
			    part->start > last) return EINVAL;
			part->count = last - part->start + 1;
			part->attributes = get64(p + 48);
			dp_guid_text(p, part->type); dp_guid_text(p + 16, part->uuid);
			if (name_decode(p + 56, part->name)) return EINVAL;
		} else {
			part->start = get32(p + 8); part->count = get32(p + 12);
			if (!p[4]) {
				if (part->start || part->count || p[0]) return EINVAL;
				continue;
			}
			if (!part->start || !part->count || part->start >= t->io.sectors ||
			    part->count > t->io.sectors - part->start ||
			    (p[0] != 0 && p[0] != 0x80)) return EINVAL;
			if (p[4] == 5 || p[4] == 15 || p[4] == 0x85)
				t->restrictions |= DP_UNSUPPORTED;
			snprintf(part->type, sizeof(part->type), "%02x", p[4]);
			snprintf(part->uuid, sizeof(part->uuid), "%08x-%02x", get32(raw + 440), i + 1);
			part->attributes = p[0];
		}
		for (unsigned j = 0; j < t->count; j++) {
			struct dp_part *other = &t->parts[j];
			if ((part->start < other->start + other->count &&
			    other->start < part->start + part->count) ||
			    (t->format == DP_GPT && !strcmp(part->uuid, other->uuid))) return EINVAL;
		}
		t->count++;
	}
	return 0;
}

void dp_free(struct dp_table *t)
{
	free(t->mbr); free(t->edited); free(t->parts);
	free(t->new_mbr);
	for (unsigned i = 0; i < 2; i++) {
		free(t->copy[i].header);
		free(t->copy[i].entries);
		free(t->copy[i].before_header);
	}
	memset(t, 0, sizeof(*t));
}

/* Prepares an empty GPT without requiring the old partition map to be valid. */
int
dp_initialize_gpt(
	struct dp_table *t,
	const struct dp_io *io,
	const char *uuid)
{
	struct dp_copy *copy;
	uint8_t guid[16];
	uint8_t *entry;
	uint64_t table_blocks;
	uint64_t protected_blocks;
	unsigned index;
	int error;

	if (t == NULL)
		return EINVAL;
	memset(t, 0, sizeof(*t));
	if (io == NULL)
		return EINVAL;
	if (io->read == NULL || io->write == NULL || io->flush == NULL)
		return EINVAL;
	if (io->sector_size != 512 && io->sector_size != 4096)
		return EINVAL;
	if (io->sectors > INT64_MAX / io->sector_size)
		return EOVERFLOW;

	/* Both 16-KiB entry arrays and headers leave at least one usable LBA. */
	table_blocks = 16384U / io->sector_size;
	if (io->sectors < 2 * table_blocks + 4)
		return ENOSPC;
	error = dp_guid_parse(uuid, guid);
	if (error != 0)
		return error;

	t->io = *io;
	t->format = DP_GPT;
	t->slots = 128;
	t->mbr = malloc(io->sector_size);
	t->new_mbr = calloc(1, io->sector_size);
	t->edited = calloc(128, 128);
	t->parts = calloc(t->slots, sizeof(*t->parts));
	if (t->mbr == NULL || t->new_mbr == NULL ||
	    t->edited == NULL || t->parts == NULL) {
		error = ENOMEM;
		goto fail;
	}
	error = read_lba(io, 0, t->mbr, io->sector_size);
	if (error != 0)
		goto fail;

	/* The protective record covers the disk, saturating at the MBR limit. */
	protected_blocks = io->sectors - 1;
	if (protected_blocks > UINT32_MAX)
		protected_blocks = UINT32_MAX;
	entry = t->new_mbr + 446;
	entry[2] = 2;
	entry[4] = 0xee;
	memset(entry + 5, 0xff, 3);
	put32(entry + 8, 1);
	put32(entry + 12, (uint32_t)protected_blocks);
	t->new_mbr[510] = 0x55;
	t->new_mbr[511] = 0xaa;

	for (index = 0; index < 2; index++) {
		copy = &t->copy[index];
		copy->lba = index == 0 ? 1 : io->sectors - 1;
		copy->alternate = index == 0 ? io->sectors - 1 : 1;
		copy->first = 2 + table_blocks;
		copy->last = io->sectors - 2 - table_blocks;
		copy->table_lba = index == 0 ? 2 : copy->lba - table_blocks;
		copy->slots = 128;
		copy->entry_size = 128;
		copy->header_size = 92;
		copy->bytes = 16384;
		copy->header = calloc(1, io->sector_size);
		copy->before_header = malloc(io->sector_size);
		copy->entries = malloc(copy->bytes);
		if (copy->header == NULL || copy->before_header == NULL ||
		    copy->entries == NULL) {
			error = ENOMEM;
			goto fail;
		}

		/* Keep the old bytes for preflight, even on blank or corrupt media. */
		error = read_lba(io, copy->lba, copy->before_header, io->sector_size);
		if (error != 0)
			goto fail;
		error = read_lba(io, copy->table_lba, copy->entries, copy->bytes);
		if (error != 0)
			goto fail;

		memcpy(copy->header, "EFI PART", 8);
		put32(copy->header + 8, 0x10000);
		put32(copy->header + 12, copy->header_size);
		put64(copy->header + 24, copy->lba);
		put64(copy->header + 32, copy->alternate);
		put64(copy->header + 40, copy->first);
		put64(copy->header + 48, copy->last);
		memcpy(copy->header + 56, guid, sizeof(guid));
		put64(copy->header + 72, copy->table_lba);
		put32(copy->header + 80, copy->slots);
		put32(copy->header + 84, copy->entry_size);
		/* dp_write calculates both CRCs after the caller adds partitions. */
	}
	t->changed = 1;
	return 0;

fail:
	dp_free(t);
	return error;
}

int dp_load(struct dp_table *t, const struct dp_io *io)
{
	uint8_t probe[4096];
	unsigned protective = 0, hybrid = 0;
	int error, a, b, sector_read, same;
	uint64_t backup;
	const uint8_t *raw;
	size_t bytes;
	memset(t, 0, sizeof(*t));
	if (!io || !io->read || (io->sector_size != 512 && io->sector_size != 4096) ||
	    io->sectors < 3 || io->sectors > INT64_MAX / io->sector_size) return EINVAL;
	t->io = *io;

	/* Reads the MBR and counts its protective and other records. */
	error = load_protective(t, &protective, &hybrid, &sector_read);
	if (error) goto fail;
	if (!protective) {
		error = read_lba(io, 1, probe, io->sector_size);
		if (error) goto fail;
		if (!memcmp(probe, "EFI PART", 8)) { error = EINVAL; goto fail; }
		t->format = DP_MBR; t->slots = 4;
		if (io->sector_size != 512) t->restrictions |= DP_UNSUPPORTED;
		raw = t->mbr; bytes = io->sector_size;
	} else {
		if (protective != 1) { error = EINVAL; goto fail; }
		t->format = DP_GPT;
		if (hybrid) t->restrictions |= DP_UNSUPPORTED;
		a = load_copy(io, 1, &t->copy[0]);
		backup = a == 0 ? t->copy[0].alternate : io->sectors - 1;
		b = load_copy(io, backup, &t->copy[1]);
		if (a && b) { error = a; goto fail; }
		if (a || b) { t->restrictions |= DP_DEGRADED; t->selected = a ? 1 : 0; }
		else {
			/* Refuses two good copies that say different things. */
			same = copies_same(&t->copy[0], &t->copy[1]);
			if (!same) {
				error = EINVAL; goto fail;
			}
		}
		struct dp_copy *c = &t->copy[t->selected];
		if (backup != io->sectors - 1 || c->entry_size != 128 || c->header_size != 92)
			t->restrictions |= DP_UNSUPPORTED;
		t->slots = c->slots; raw = c->entries; bytes = c->bytes;
	}
	t->edited = malloc(bytes); t->parts = calloc(t->slots, sizeof(*t->parts));
	if (!t->edited || !t->parts) { error = ENOMEM; goto fail; }
	memcpy(t->edited, raw, bytes);
	error = parse_parts(t, t->edited);
	if (!error) return 0;
fail:
	dp_free(t); return error;
}

int dp_add(struct dp_table *t, unsigned slot, uint64_t start, uint64_t count,
	const char *type, const char *uuid, const char *name)
{
	uint8_t entry[128];
	uint8_t *destination;
	unsigned size = t->format == DP_GPT ? 128 : 16;
	int error;
	if (t->restrictions) return EOPNOTSUPP;
	if (!slot || slot > t->slots || !count || start >= t->io.sectors ||
	    count > t->io.sectors - start) return EINVAL;
	destination = t->edited + (t->format == DP_GPT ? (slot - 1) * 128 : 446 + (slot - 1) * 16);
	/* Avoid silently overwriting nonzero unused/reserved records. */
	if (!zero(destination, size)) return EEXIST;
	memset(entry, 0, sizeof(entry));
	if (t->format == DP_GPT) {
		if (dp_guid_parse(type, entry) || dp_guid_parse(uuid, entry + 16)) return EINVAL;
		put64(entry + 32, start); put64(entry + 40, start + count - 1);
		error = name_encode(name, entry + 56); if (error) return error;
	} else {
		char *end;
		unsigned long v;
		if (!type || !*type || *type == '-' || *type == '+') return EINVAL;
		errno = 0; v = strtoul(type, &end, 16);
		if (errno || *end || !v || v > 255 || v == 5 || v == 15 || v == 0x85 || v == 0xee ||
		    start > UINT32_MAX || count > UINT32_MAX || uuid || name) return EINVAL;
		entry[4] = (uint8_t)v;
		memset(entry + 1, 0xff, 3); memset(entry + 5, 0xff, 3);
		put32(entry + 8, (uint32_t)start); put32(entry + 12, (uint32_t)count);
	}
	memcpy(destination, entry, size);
	error = parse_parts(t, t->edited);
	if (error) { memset(destination, 0, size); (void)parse_parts(t, t->edited); return error; }
	t->changed = 1;
	return 0;
}

int dp_delete(struct dp_table *t, unsigned slot)
{
	uint8_t *p;
	unsigned size = t->format == DP_GPT ? 128 : 16;
	if (t->restrictions) return EOPNOTSUPP;
	if (!slot || slot > t->slots) return EINVAL;
	p = t->edited + (t->format == DP_GPT ? (slot - 1) * 128 : 446 + (slot - 1) * 16);
	if (t->format == DP_GPT ? zero(p, 16) : !p[4]) return ENOENT;
	memset(p, 0, size); t->changed = 1;
	return parse_parts(t, t->edited);
}

/*
 * Replaces the type, PARTUUID, name and attributes of one GPT entry.
 *
 * The entry keeps its slot and its extent, so the data in the partition and
 * every other entry stay as they are.  A change the table would refuse (a
 * PARTUUID another entry has, a name GPT cannot hold) leaves the entry as it
 * was.
 */
int
dp_modify(
	struct dp_table *t,
	unsigned slot,
	const char *type,
	const char *uuid,
	const char *name,
	uint64_t attributes)
{
	uint8_t previous[128];
	uint8_t *entry;
	int unused;
	int error;

	/* Refuses a table the editor may not change and a slot past its end. */
	if (t->restrictions != 0)
		return EOPNOTSUPP;
	if (t->format != DP_GPT)
		return EOPNOTSUPP;
	if (slot == 0 || slot > t->slots)
		return EINVAL;

	/* Refuses an unused slot, which has nothing to change. */
	entry = t->edited + (size_t)(slot - 1) * 128U;
	unused = zero(entry, 16);
	if (unused)
		return ENOENT;

	/* Keeps the entry so that a refused change can be taken back. */
	memcpy(previous, entry, sizeof(previous));

	/* Writes the new type and PARTUUID, which must both be valid GUIDs. */
	error = dp_guid_parse(type, entry);
	if (error != 0) {
		memcpy(entry, previous, sizeof(previous));
		return EINVAL;
	}
	error = dp_guid_parse(uuid, entry + 16);
	if (error != 0) {
		memcpy(entry, previous, sizeof(previous));
		return EINVAL;
	}

	/* Writes the attribute bits and the name in GPT's UTF-16 form. */
	put64(entry + 48, attributes);
	error = name_encode(name, entry + 56);
	if (error != 0) {
		memcpy(entry, previous, sizeof(previous));
		return error;
	}

	/* Rereads the table, which refuses a PARTUUID that another entry has. */
	error = parse_parts(t, t->edited);
	if (error != 0) {
		memcpy(entry, previous, sizeof(previous));
		(void)parse_parts(t, t->edited);
		return error;
	}

	/* Succeeded: the entry is changed in the proposed table. */
	t->changed = 1;
	return 0;
}

static int unchanged(struct dp_table *t, uint64_t lba, const uint8_t *expected, size_t size)
{
	uint8_t *actual = malloc(size);
	int error;
	if (!actual) return ENOMEM;
	error = read_lba(&t->io, lba, actual, size);
	if (!error && memcmp(actual, expected, size)) error = EBUSY;
	free(actual); return error;
}

int dp_write(struct dp_table *t, int *started)
{
	int error;
	uint8_t header[4096];
	if (!started) return EINVAL;
	*started = 0;
	if (!t->changed || t->restrictions || !t->io.write || !t->io.flush) return EINVAL;
	error = unchanged(t, 0, t->mbr, t->io.sector_size);
	if (error) return error;
	if (t->format == DP_GPT) {
		for (unsigned i = 0; i < 2; i++) {
			struct dp_copy *c = &t->copy[i];
			const uint8_t *before = c->before_header != NULL ? c->before_header : c->header;
			error = unchanged(t, c->lba, before, t->io.sector_size);
			if (!error) error = unchanged(t, c->table_lba, c->entries, c->bytes);
			if (error) return error;
		}
	}
	*started = 1;
	if (t->format == DP_MBR) {
		error = t->io.write(t->io.context, 0, t->edited, t->io.sector_size);
		if (!error) error = t->io.flush(t->io.context);
		if (!error) error = unchanged(t, 0, t->edited, t->io.sector_size);
		return error;
	}
	for (unsigned step = 0; step < 2; step++) {
		struct dp_copy *c = &t->copy[1 - step];
		memcpy(header, c->header, t->io.sector_size);
		put32(header + 88, dp_crc32(t->edited, c->bytes));
		put32(header + 16, 0); put32(header + 16, dp_crc32(header, c->header_size));

		/* Writes the copy's entries and header, then reads them back. */
		error = write_copy(t, c, header, t->edited);
		if (error) return error;
	}
	/* Publish the protective MBR only after both new GPT copies verify.
	 * A failure here is still partial initialization, never a rollback. */
	if (t->new_mbr != NULL) {
		error = t->io.write(t->io.context, 0, t->new_mbr, t->io.sector_size);
		if (error != 0)
			return error;
		error = t->io.flush(t->io.context);
		if (error != 0)
			return error;
		error = unchanged(t, 0, t->new_mbr, t->io.sector_size);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Looks at both copies of a disk's GPT, each on its own, and says what may be
 * done about them.
 *
 * Nothing is written.  The copies are read at sector 1 and at the last
 * sector, never where a header says, so a damaged one cannot send the reader
 * elsewhere.
 */
int
dp_inspect(
	struct dp_repair *repair,
	const struct dp_io *io)
{
	struct dp_table protective_record;
	unsigned protective;
	unsigned hybrid;
	unsigned index;
	int sector_read;
	int mbr_error;
	int error;

	/* Starts with an empty result. */
	if (repair == NULL)
		return EINVAL;
	memset(repair, 0, sizeof(*repair));

	/* Refuses a disk whose geometry cannot be worked with. */
	if (io == NULL || io->read == NULL)
		return EINVAL;
	if (io->sector_size != 512 && io->sector_size != 4096)
		return EINVAL;
	if (io->sectors < 3 || io->sectors > INT64_MAX / io->sector_size)
		return EINVAL;

	/* Reads the MBR; without it there is nothing to look at. */
	memset(&protective_record, 0, sizeof(protective_record));
	protective_record.io = *io;
	mbr_error = load_protective(&protective_record, &protective, &hybrid, &sector_read);
	if (!sector_read) {
		dp_free(&protective_record);
		return mbr_error;
	}

	/* Looks at the primary, then at the backup. */
	for (index = 0; index < 2; index++) {
		error = inspect_copy(repair, index, io, protective_record.mbr);
		if (error != 0) {
			dp_free(&protective_record);
			dp_repair_free(repair);
			return error;
		}
	}

	/* Judges what may be done. */
	judge_repair(repair, &protective_record, mbr_error, protective, hybrid);
	dp_free(&protective_record);

	/* Succeeded: the copies were looked at. */
	return 0;
}

/*
 * Writes the copy that is not source from the valid copy source.
 *
 * The other copy and the MBR are never written.  Before anything is written,
 * the MBR and the source copy are compared with what was read; after it, the
 * source copy is compared once more.
 */
int
dp_repair_write(
	struct dp_repair *repair,
	unsigned source,
	int *started)
{
	uint8_t header[4096];
	struct dp_table *view;
	const struct dp_copy *from;
	struct dp_copy to;
	uint64_t sectors;
	uint64_t blocks;
	uint64_t alternate;
	uint64_t data;
	uint32_t sector_size;
	int meets;
	int error;

	/* Nothing is written yet. */
	if (started == NULL)
		return EINVAL;
	*started = 0;

	/* Refuses anything but a repair that dp_inspect allowed, from a valid copy. */
	if (repair == NULL || source > 1)
		return EINVAL;
	if (repair->verdict != DP_REPAIR_ONE && repair->verdict != DP_REPAIR_DIFFERENT)
		return EINVAL;
	if (repair->state[source] != DP_COPY_VALID)
		return EINVAL;
	view = &repair->view[source];
	if (view->io.write == NULL || view->io.flush == NULL)
		return EINVAL;

	/* The geometry and the source copy. */
	from = &view->copy[source];
	sectors = view->io.sectors;
	sector_size = view->io.sector_size;
	blocks = from->bytes / sector_size;
	if (sectors <= blocks + 1)
		return EINVAL;

	/* Places the other copy where the disk's size says it belongs. */
	memset(&to, 0, sizeof(to));
	to.bytes = from->bytes;
	if (source == 0) {
		/* The backup: its header in the last sector, its entries just below. */
		to.lba = sectors - 1;
		to.table_lba = sectors - 1 - blocks;
		alternate = 1;
	} else {
		/* The primary: its header in sector 1, its entries from sector 2. */
		to.lba = 1;
		to.table_lba = 2;
		alternate = sectors - 1;
	}

	/* Makes its header from the 92 bytes of the source's, and nothing else. */
	memset(header, 0, sizeof(header));
	memcpy(header, from->header, 92);
	put64(header + 24, to.lba);
	put64(header + 32, alternate);
	put64(header + 72, to.table_lba);
	put32(header + 16, 0);
	put32(header + 16, dp_crc32(header, 92));

	/* Refuses a destination outside the disk or on the MBR. */
	if (to.lba == 0 || to.lba >= sectors)
		return EINVAL;
	if (to.table_lba == 0 || to.table_lba >= sectors || blocks > sectors - to.table_lba)
		return EINVAL;

	/* Refuses one that would touch the source's header. */
	meets = ranges_meet(to.table_lba, blocks, from->lba, 1);
	if (meets || to.lba == from->lba)
		return EINVAL;

	/* Refuses one that would touch the source's entries. */
	meets = ranges_meet(to.table_lba, blocks, from->table_lba, blocks);
	if (meets)
		return EINVAL;
	meets = ranges_meet(to.lba, 1, from->table_lba, blocks);
	if (meets)
		return EINVAL;

	/* Refuses one that would touch the partitions' data. */
	data = from->last - from->first + 1;
	meets = ranges_meet(to.table_lba, blocks, from->first, data);
	if (meets)
		return EINVAL;
	meets = ranges_meet(to.lba, 1, from->first, data);
	if (meets)
		return EINVAL;

	/* The MBR must still be what was read. */
	error = unchanged(view, 0, view->mbr, sector_size);
	if (error != 0)
		return error;

	/* So must the source's header. */
	error = unchanged(view, from->lba, from->header, sector_size);
	if (error != 0)
		return error;

	/* So must its entries. */
	error = unchanged(view, from->table_lba, from->entries, from->bytes);
	if (error != 0)
		return error;

	/* Writes the other copy, its entries and then its header. */
	*started = 1;
	error = write_copy(view, &to, header, from->entries);
	if (error != 0)
		return error;

	/* Checks that the source copy was left as it was. */
	error = unchanged(view, from->lba, from->header, sector_size);
	if (error != 0)
		return error;
	error = unchanged(view, from->table_lba, from->entries, from->bytes);
	if (error != 0)
		return error;

	/* Succeeded: the other copy is on the medium and the source is intact. */
	return 0;
}

/* Frees what dp_inspect kept. */
void
dp_repair_free(
	struct dp_repair *repair)
{
	/* The two views hold all the memory. */
	dp_free(&repair->view[0]);
	dp_free(&repair->view[1]);
	memset(repair, 0, sizeof(*repair));
}

/*
 * Reads the MBR into t->mbr and counts its protective records (type 0xee)
 * and its other ones.  A protective record that does not say the disk's size
 * marks the table as one the editor may not change.  Returns 0, or why the
 * sector cannot be used; sector_read says whether it was read at all.
 */
static int
load_protective(
	struct dp_table *t,
	unsigned *protective,
	unsigned *hybrid,
	int *sector_read)
{
	const uint8_t *p;
	unsigned i;
	int error;
	int empty;
	uint32_t length;

	/* Nothing is read or counted yet. */
	*protective = 0;
	*hybrid = 0;
	*sector_read = 0;

	/* Allocates the sector. */
	t->mbr = malloc(t->io.sector_size);
	if (t->mbr == NULL)
		return ENOMEM;

	/* Reads it. */
	error = read_lba(&t->io, 0, t->mbr, t->io.sector_size);
	if (error != 0)
		return error;
	*sector_read = 1;

	/* Refuses a sector without the MBR's signature. */
	if (t->mbr[510] != 0x55 || t->mbr[511] != 0xaa)
		return EINVAL;

	/* Counts the four records. */
	for (i = 0; i < 4; i++) {
		p = t->mbr + 446 + i * 16;

		/* Counts a record that is not protective, unless it is empty. */
		if (p[4] != 0xee) {
			empty = zero(p, 16);
			if (!empty)
				(*hybrid)++;
			continue;
		}

		/* Refuses a protective record of the wrong form. */
		(*protective)++;
		length = get32(p + 12);
		if (p[0] != 0 || get32(p + 8) != 1 || length == 0)
			return EINVAL;

		/*
		 * Some tools write the largest size whatever the disk's is, and
		 * it is accepted; an edit of a GPT never rewrites this record.
		 */
		if (length != UINT32_MAX && length != t->io.sectors - 1)
			t->restrictions |= DP_UNSUPPORTED;
	}

	/* Succeeded: the records are counted. */
	return 0;
}

/* Says whether two copies that each are valid describe the same table. */
static int
copies_same(
	const struct dp_copy *primary,
	const struct dp_copy *backup)
{
	int differs;

	/* The backup must name the primary as its other copy. */
	if (backup->alternate != 1)
		return 0;

	/* The headers' fields. */
	if (primary->header_size != backup->header_size)
		return 0;
	if (primary->first != backup->first)
		return 0;
	if (primary->last != backup->last)
		return 0;
	if (primary->slots != backup->slots)
		return 0;
	if (primary->entry_size != backup->entry_size)
		return 0;

	/* The disk's GUID. */
	differs = memcmp(primary->header + 56, backup->header + 56, 16);
	if (differs != 0)
		return 0;

	/* The entry arrays. */
	differs = memcmp(primary->entries, backup->entries, primary->bytes);
	if (differs != 0)
		return 0;

	/* The copies agree. */
	return 1;
}

/*
 * Writes one GPT copy, its entries first and then its header, flushes, and
 * reads both back.  Every write of a copy goes through here.
 */
static int
write_copy(
	struct dp_table *t,
	const struct dp_copy *c,
	const uint8_t *header,
	const uint8_t *entries)
{
	int error;

	/* The entries, which the header's checksum covers. */
	error = t->io.write(t->io.context, c->table_lba * t->io.sector_size, entries, c->bytes);
	if (error != 0)
		return error;

	/* The header, which makes the entries the copy's. */
	error = t->io.write(t->io.context, c->lba * t->io.sector_size, header, t->io.sector_size);
	if (error != 0)
		return error;

	/* Forces both to the medium. */
	error = t->io.flush(t->io.context);
	if (error != 0)
		return error;

	/* Reads the header back. */
	error = unchanged(t, c->lba, header, t->io.sector_size);
	if (error != 0)
		return error;

	/* Reads the entries back. */
	error = unchanged(t, c->table_lba, entries, c->bytes);
	if (error != 0)
		return error;

	/* Succeeded: the copy is on the medium as written. */
	return 0;
}

/*
 * Looks at the copy of one index, 0 the primary and 1 the backup, into its
 * view, and records its state.  Returns ENOMEM, or 0 once the copy is judged.
 */
static int
inspect_copy(
	struct dp_repair *repair,
	unsigned index,
	const struct dp_io *io,
	const uint8_t *mbr)
{
	struct dp_table *view;
	struct dp_copy *copy;
	uint64_t lba;
	int error;

	/* The view holds only this copy of the table. */
	view = &repair->view[index];
	view->io = *io;
	view->format = DP_GPT;
	view->selected = index;

	/* It keeps its own copy of the MBR, for the check before a write. */
	view->mbr = malloc(io->sector_size);
	if (view->mbr == NULL)
		return ENOMEM;
	memcpy(view->mbr, mbr, io->sector_size);

	/* Reads the copy where it belongs. */
	copy = &view->copy[index];
	lba = 1;
	if (index == 1)
		lba = io->sectors - 1;
	error = load_copy(io, lba, copy);
	if (error == ENOMEM)
		return ENOMEM;

	/* A copy whose header or checksum does not hold. */
	if (error == EINVAL) {
		repair->state[index] = DP_COPY_HEADER_BAD;
		if (copy->entries != NULL)
			repair->state[index] = DP_COPY_ENTRIES_BAD;
		return 0;
	}

	/* A copy that cannot be read, or whose array is larger than the reader takes. */
	if (error != 0) {
		repair->state[index] = DP_COPY_UNREADABLE;
		repair->read_error[index] = error;
		return 0;
	}

	/* Allocates the entry array the view shows. */
	view->slots = copy->slots;
	view->edited = malloc(copy->bytes);
	if (view->edited == NULL)
		return ENOMEM;

	/* Allocates the partitions it names. */
	view->parts = calloc(view->slots, sizeof(*view->parts));
	if (view->parts == NULL)
		return ENOMEM;

	/* Reads the entries, which must also follow the rules. */
	memcpy(view->edited, copy->entries, copy->bytes);
	error = parse_parts(view, view->edited);
	if (error != 0) {
		repair->state[index] = DP_COPY_RECORDS_BAD;
		view->count = 0;
		return 0;
	}

	/* Succeeded: the copy is valid. */
	repair->state[index] = DP_COPY_VALID;
	return 0;
}

/*
 * Sets the verdict from the MBR and the two copies.  The refusals are tried
 * in order, and the first that applies is the one reported.
 */
static void
judge_repair(
	struct dp_repair *repair,
	const struct dp_table *protective_record,
	int mbr_error,
	unsigned protective,
	unsigned hybrid)
{
	unsigned rows;
	unsigned index;
	unsigned valid;
	int refused;
	int same;

	/* Counts the protective records, whatever the sector's signature says. */
	rows = 0;
	for (index = 0; index < 4; index++) {
		if (protective_record->mbr[446 + index * 16 + 4] == 0xee)
			rows++;
	}

	/* A disk without a protective record has no GPT. */
	if (rows == 0) {
		refuse_repair(repair, EOPNOTSUPP, "This is not a GPT disk.");
		return;
	}

	/* A protective MBR without its signature, malformed or doubled is left alone. */
	if (mbr_error != 0 || protective != 1) {
		refuse_repair(repair, EINVAL, "The protective MBR is damaged; this tool does not repair it.");
		return;
	}

	/* So is a hybrid one, or one that does not say the disk's size. */
	if (hybrid != 0 || (protective_record->restrictions & DP_UNSUPPORTED) != 0) {
		refuse_repair(repair, EOPNOTSUPP, "The protective MBR is a hybrid one or does not match the disk's size.");
		return;
	}

	/* A copy made for a disk of another size says so. */
	for (index = 0; index < 2; index++) {
		refused = foreign_copy(repair, index);
		if (refused) {
			refuse_repair(repair, EOPNOTSUPP, "The partition table belongs to a disk of another size.");
			return;
		}
	}

	/* A layout the writer cannot copy is refused. */
	for (index = 0; index < 2; index++) {
		refused = layout_refused(repair, index);
		if (refused) {
			refuse_repair(repair, EOPNOTSUPP, "The layout of a copy is not one this tool rewrites.");
			return;
		}
	}

	/* So is an entry array that is not where it belongs: boot code may sit there. */
	for (index = 0; index < 2; index++) {
		refused = entries_misplaced(repair, index);
		if (refused) {
			refuse_repair(repair, EOPNOTSUPP,
			    "A partition entry array is not in its usual place; this tool does not write over what may be there.");
			return;
		}
	}

	/* A copy that could not be read might be the good one. */
	for (index = 0; index < 2; index++) {
		if (repair->state[index] == DP_COPY_UNREADABLE) {
			refuse_repair(repair, EIO, "A copy of the partition table cannot be read.");
			return;
		}
	}

	/* Counts the valid copies, which are the only ones to copy from. */
	valid = 0;
	for (index = 0; index < 2; index++) {
		if (repair->state[index] == DP_COPY_VALID)
			valid++;
	}

	/* Refuses a disk with none. */
	if (valid == 0) {
		refuse_repair(repair, EINVAL, "Neither copy of the partition table is valid, so there is nothing to copy from.");
		return;
	}

	/* One valid copy repairs the other. */
	if (valid == 1) {
		repair->verdict = DP_REPAIR_ONE;
		return;
	}

	/* Two valid copies either agree or differ. */
	same = copies_same(&repair->view[0].copy[0], &repair->view[1].copy[1]);
	repair->verdict = DP_REPAIR_DIFFERENT;
	if (same)
		repair->verdict = DP_REPAIR_SAME;
}

/* Records a refusal. */
static void
refuse_repair(
	struct dp_repair *repair,
	int refusal,
	const char *reason)
{
	/* The verdict, the errno value and the sentence. */
	repair->verdict = DP_REPAIR_REFUSED;
	repair->refusal = refusal;
	repair->reason = reason;
}

/*
 * Says whether a copy's header was made for a disk of another size: a valid
 * one that does not name the other copy's place on this disk, or one whose
 * signature and checksum hold but which names sectors past this disk's end.
 */
static int
foreign_copy(
	const struct dp_repair *repair,
	unsigned index)
{
	const struct dp_table *view;
	const struct dp_copy *copy;
	const uint8_t *header;
	uint8_t checked[4096];
	uint32_t size;
	uint32_t crc;
	int differs;

	/* The copy and the disk it was read from. */
	view = &repair->view[index];
	copy = &view->copy[index];

	/* A valid primary names the last sector as the backup's place. */
	if (repair->state[index] == DP_COPY_VALID) {
		if (index == 0 && copy->alternate != view->io.sectors - 1)
			return 1;
		return 0;
	}

	/* Only a header that was read and rejected can name sectors past the end. */
	if (repair->state[index] != DP_COPY_HEADER_BAD)
		return 0;
	header = copy->header;

	/* It must be a GPT header: signature and a size that fits. */
	differs = memcmp(header, "EFI PART", 8);
	if (differs != 0)
		return 0;
	size = get32(header + 12);
	if (size < 92 || size > view->io.sector_size)
		return 0;

	/* Its checksum must hold. */
	memcpy(checked, header, size);
	put32(checked + 16, 0);
	crc = dp_crc32(checked, size);
	if (crc != get32(header + 16))
		return 0;

	/* The other copy or the usable area lies past the disk's end. */
	if (get64(header + 32) >= view->io.sectors)
		return 1;
	if (get64(header + 48) >= view->io.sectors)
		return 1;

	/* The header is damaged in some other way. */
	return 0;
}

/*
 * Says whether a valid copy has a layout the writer does not copy, or a
 * copy's array is larger than the reader takes.
 */
static int
layout_refused(
	const struct dp_repair *repair,
	unsigned index)
{
	const struct dp_table *view;
	const struct dp_copy *copy;
	uint64_t blocks;
	uint64_t sectors;

	/* The reader does not take an array this large. */
	if (repair->state[index] == DP_COPY_UNREADABLE && repair->read_error[index] == EOPNOTSUPP)
		return 1;

	/* Only a copy that could be copied has a layout to check. */
	if (repair->state[index] != DP_COPY_VALID)
		return 0;
	view = &repair->view[index];
	copy = &view->copy[index];

	/* The header and entries the writer knows, and an array of whole sectors. */
	if (copy->header_size != 92)
		return 1;
	if (copy->entry_size != 128)
		return 1;
	if (copy->bytes % view->io.sector_size != 0)
		return 1;

	/* The other copy's array must fit in its place without reaching the data. */
	blocks = copy->bytes / view->io.sector_size;
	sectors = view->io.sectors;
	if (index == 0) {
		if (blocks >= sectors - 1 || copy->last >= sectors - 1 - blocks)
			return 1;
	} else {
		if (2 + blocks > copy->first)
			return 1;
	}

	/* The layout can be copied. */
	return 0;
}

/*
 * Says whether a copy's entry array is elsewhere than in its usual place:
 * sectors 2 on for the primary, just below the last sector for the backup.
 */
static int
entries_misplaced(
	const struct dp_repair *repair,
	unsigned index)
{
	const struct dp_table *view;
	const struct dp_table *other;
	const struct dp_copy *copy;
	uint64_t table_lba;
	uint64_t blocks;
	uint64_t fixed;
	uint32_t sector_size;
	size_t bytes;
	int differs;

	/* The copy and the other one, whose size a damaged header borrows. */
	view = &repair->view[index];
	copy = &view->copy[index];
	other = &repair->view[1 - index];
	sector_size = view->io.sector_size;

	/* A header that holds says where its array is and how large it is. */
	if (repair->state[index] == DP_COPY_UNREADABLE)
		return 0;
	table_lba = copy->table_lba;
	bytes = copy->bytes;

	/* A damaged header is believed only for where it points, never for a size. */
	if (repair->state[index] == DP_COPY_HEADER_BAD) {
		differs = memcmp(copy->header, "EFI PART", 8);
		if (differs != 0)
			return 0;
		table_lba = get64(copy->header + 72);
		bytes = 0;
		if (repair->state[1 - index] == DP_COPY_VALID)
			bytes = other->copy[1 - index].bytes;
	}

	/* The primary's array starts right after its header. */
	if (index == 0) {
		if (table_lba != 2)
			return 1;
		return 0;
	}

	/* Without a size, the backup's place is not known; no copy is valid then. */
	if (bytes == 0)
		return 0;

	/* The backup's array ends right below its header. */
	blocks = (bytes + sector_size - 1) / sector_size;
	fixed = view->io.sectors - 1 - blocks;
	if (table_lba != fixed)
		return 1;

	/* It is where it belongs. */
	return 0;
}

/* Says whether two runs of sectors share a sector. */
static int
ranges_meet(
	uint64_t first,
	uint64_t length,
	uint64_t other,
	uint64_t other_length)
{
	/* Neither ends before the other begins. */
	if (first < other + other_length && other < first + length)
		return 1;

	/* They are apart. */
	return 0;
}
