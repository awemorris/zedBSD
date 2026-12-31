/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_DISKPART_TABLE_H
#define KERN_DISKPART_TABLE_H

#include <stddef.h>
#include <stdint.h>

#define DP_MBR 1
#define DP_GPT 2
#define DP_DEGRADED 1U
#define DP_UNSUPPORTED 2U
#define DP_MAX_SLOTS 4096U

struct dp_io {
	void *context;
	uint64_t sectors;
	uint32_t sector_size;
	int (*read)(void *, uint64_t, void *, size_t);
	int (*write)(void *, uint64_t, const void *, size_t);
	int (*flush)(void *);
};

struct dp_part {
	uint64_t start, count, attributes;
	unsigned slot;
	char type[37], uuid[37], name[109];
};

struct dp_copy {
	uint8_t *header, *entries;
	/* Initialization retains the old header separately from its replacement. */
	uint8_t *before_header;
	uint64_t lba, alternate, first, last, table_lba;
	uint32_t slots, entry_size, header_size;
	size_t bytes;
};

struct dp_table {
	struct dp_io io;
	unsigned format, restrictions, slots, count;
	uint8_t *mbr, *edited;
	uint8_t *new_mbr;
	struct dp_copy copy[2];
	struct dp_part *parts;
	unsigned selected;
	int changed;
};

/* What dp_inspect found of one copy of a GPT. */
enum dp_copy_state {
	DP_COPY_VALID,
	DP_COPY_HEADER_BAD,
	DP_COPY_ENTRIES_BAD,
	DP_COPY_RECORDS_BAD,
	DP_COPY_UNREADABLE
};

/* What may be done about a GPT's two copies. */
enum dp_repair_verdict {
	DP_REPAIR_SAME,		/* both are valid and agree */
	DP_REPAIR_ONE,		/* one is valid, the other is damaged */
	DP_REPAIR_DIFFERENT,	/* both are valid and disagree */
	DP_REPAIR_REFUSED	/* reason and refusal say why */
};

/*
 * The two copies of a disk's GPT, each looked at alone: index 0 is the
 * primary at sector 1, index 1 the backup at the last sector.  view[i] is a
 * table that holds only that copy; its parts are set only for a valid one.
 * dp_repair_free frees it all.
 */
struct dp_repair {
	struct dp_table view[2];
	enum dp_copy_state state[2];
	int read_error[2];
	enum dp_repair_verdict verdict;
	int refusal;
	const char *reason;
};

int dp_load(struct dp_table *, const struct dp_io *);

/*
 * Snapshot and prepare only. Caller must provide exclusive media
 * ownership through dp_write; this codec cannot acquire a kernel
 * device reservation.
 */
int dp_initialize_gpt(struct dp_table *, const struct dp_io *, const char *);

void dp_free(struct dp_table *);
int dp_guid_parse(const char *, uint8_t[16]);
void dp_guid_text(const uint8_t[16], char[37]);
uint32_t dp_crc32(const void *, size_t);
int dp_add(struct dp_table *, unsigned, uint64_t, uint64_t,
	const char *, const char *, const char *);
int dp_delete(struct dp_table *, unsigned);

/*
 * Replaces one GPT entry's type, PARTUUID, name and attributes in
 * place.
 */
int dp_modify(struct dp_table *, unsigned, const char *, const char *, const char *, uint64_t);

/*
 * Persist metadata only; does not issue reload or promise crash
 * atomicity.  started distinguishes preflight rejection from
 * potentially partial writes.
 */
int dp_write(struct dp_table *, int *started);

/*
 * Looks at both copies of a GPT, each alone, and says what may be done about
 * them.  Writes nothing.  Returns 0 once it has looked, also when it refuses
 * (the verdict is DP_REPAIR_REFUSED, with the errno value and a sentence),
 * and an errno value only when it could not look, with nothing left to free.
 */
int dp_inspect(struct dp_repair *, const struct dp_io *);

/*
 * Writes the copy that is not source from the valid copy source, 0 for the
 * primary or 1 for the backup; the source copy and the MBR are not written.
 * The caller holds the media as for dp_write.  started distinguishes a
 * preflight rejection from potentially partial writes.
 */
int dp_repair_write(struct dp_repair *, unsigned source, int *started);

void dp_repair_free(struct dp_repair *);
#endif
