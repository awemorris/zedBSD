/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of WOFF 2.0 files of libwoff (the W3C Recommendation "WOFF File
 * Format 2.0").
 *
 * A WOFF 2.0 file is a table directory followed by one Brotli stream that holds
 * the data of every table.  Most tables are stored as they are.  glyf, loca and
 * optionally hmtx are stored in a transformed form that is smaller: the outlines
 * are split into seven streams of numbers, the glyph index is dropped, and the
 * left side bearings that equal the glyphs' lowest points are left out.  A font
 * of CFF outlines has its tables stored as they are.  This file puts the tables
 * back and writes the sfnt (TrueType or OpenType) file around them.
 *
 * Every number read from the file goes through a reader that checks the end of
 * its data, so a damaged or hostile file ends in an error and never in a read
 * outside the file.  Nothing here keeps state between calls.
 */

#include <woff/woff2.h>

#include <brotli/decode.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The signature at the start of a WOFF 2.0 file ("wOF2").
 *
 * Value referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 3.2 "WOFF2 Header" (signature).
 */
#define WOFF2_SIGNATURE		0x774F4632U

/*
 * The flavors (the sfnt version of the font inside): TrueType outlines, Apple's
 * TrueType, CFF outlines and a collection.
 *
 * Values referenced: OpenType specification 1.9.1, "OpenType font file" (Table
 * Directory: sfntVersion 0x00010000 and 'OTTO', and the note on 'true'; TTC
 * Header: 'ttcf').
 */
#define WOFF2_FLAVOR_TRUETYPE	0x00010000U
#define WOFF2_FLAVOR_TRUE	0x74727565U
#define WOFF2_FLAVOR_CFF	0x4F54544FU
#define WOFF2_FLAVOR_COLLECTION	0x74746366U

/* The tags of the tables this file has to treat on their own ("glyf", "loca", "hmtx", "head", "hhea", "maxp", "CFF "). */
#define WOFF2_TAG_GLYF		0x676C7966U
#define WOFF2_TAG_LOCA		0x6C6F6361U
#define WOFF2_TAG_HMTX		0x686D7478U
#define WOFF2_TAG_HEAD		0x68656164U
#define WOFF2_TAG_HHEA		0x68686561U
#define WOFF2_TAG_MAXP		0x6D617870U
#define WOFF2_TAG_CFF		0x43464620U

/*
 * The directory entry number that says the tag follows as four bytes, and how
 * many tags have a number.
 *
 * Values referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 4.1 "Table directory format" (the Known Table Tags table).
 */
#define WOFF2_TAG_ESCAPE	63U
#define WOFF2_KNOWN_TAG_COUNT	63

/*
 * The sizes of an sfnt's header and table record.
 *
 * Values referenced: OpenType specification 1.9.1, "OpenType font file" (the
 * fields of TableDirectory before its records, and of TableRecord).
 */
#define WOFF2_SFNT_HEADER	12U
#define WOFF2_SFNT_RECORD	16U

/*
 * The size of the header of a transformed glyf table.
 *
 * Value referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.1 "Transformed glyf table format" (the fields before the first
 * stream).
 */
#define WOFF2_GLYF_HEADER	36U

/*
 * The most tables a file may have: the sfnt header keeps 16 times the largest
 * power of two not above the number of tables in 16 bits.
 */
#define WOFF2_TABLE_COUNT_MAX	4095U

/*
 * The value the checksum of the whole sfnt adds up to, with head's
 * checksumAdjustment.
 *
 * Value referenced: OpenType specification 1.9.1, "head - Font header table"
 * (checksumAdjustment).
 */
#define WOFF2_CHECKSUM_MAGIC	0xB1B0AFBAU

/*
 * The sizes of the head table that matter here: up to the end of
 * checksumAdjustment, and up to the end of indexToLocFormat.
 *
 * Values referenced: OpenType specification 1.9.1, "head - Font header table"
 * (the types of the fields).
 */
#define WOFF2_HEAD_ADJUSTMENT_END	12U
#define WOFF2_HEAD_INDEX_FORMAT_END	52U

/*
 * The composite glyph flags that say how long a component is, and that more
 * components and instructions follow.
 *
 * Values referenced: OpenType specification 1.9.1, "glyf - Glyf data table"
 * (Component Glyph flags).
 */
#define WOFF2_COMPONENT_WORDS		0x0001U
#define WOFF2_COMPONENT_SCALE		0x0008U
#define WOFF2_COMPONENT_MORE		0x0020U
#define WOFF2_COMPONENT_XY_SCALE	0x0040U
#define WOFF2_COMPONENT_MATRIX		0x0080U
#define WOFF2_COMPONENT_INSTRUCTIONS	0x0100U

/*
 * A cursor over bytes the file or the decompressed data holds.
 *
 * It lives as long as one pass over those bytes; place never passes length, so
 * a read that is not wholly inside the data fails before it touches a byte.
 */
struct woff2_reader {
	const unsigned char *data;
	size_t length;
	size_t place;
};

/*
 * One table of the file: what the directory says of it and where its bytes
 * are, in the decompressed stream and in the sfnt being made.
 *
 * Instances are made by reading the directory and live for one decoding.
 */
struct woff2_table {
	uint32_t tag;
	int transformed;
	uint32_t original_length;
	uint32_t stream_length;
	size_t stream_place;
	size_t out_place;
	size_t out_length;
	uint32_t checksum;
};

/*
 * The sfnt being made.
 *
 * data is memory from malloc() that grows as tables are written; length is what
 * has been written and limit is the most the sfnt may take.  The caller of
 * the decoder gets the memory when the decoding succeeds.
 */
struct woff2_output {
	unsigned char *data;
	size_t length;
	size_t capacity;
	size_t limit;
};

/*
 * The seven streams a transformed glyf table is made of, and the two bit
 * arrays that go with them.
 *
 * The readers point into the decompressed table; the bit arrays are in it too.
 * overlap_bitmap is NULL when the table has no overlap flags.
 */
struct woff2_glyf_streams {
	struct woff2_reader contour_counts;
	struct woff2_reader point_counts;
	struct woff2_reader point_flags;
	struct woff2_reader glyph_data;
	struct woff2_reader composites;
	struct woff2_reader boxes;
	struct woff2_reader instructions;
	const unsigned char *box_bitmap;
	const unsigned char *overlap_bitmap;
};

/*
 * One point of a simple glyph while it is rebuilt: how far it is from the
 * point before it, whether it is on the curve, the flag byte it is written
 * with, and, for the first point of a run of equal flags, how many points the
 * run has.
 */
struct woff2_point {
	int32_t dx;
	int32_t dy;
	uint32_t run;
	unsigned char on_curve;
	unsigned char flag;
};

/*
 * How one of the 128 flag values stores a step.
 *
 * The packed bytes, read as one big-endian number, hold the X field above the
 * Y field and nothing else, so the width of the Y field alone parts them.  A
 * step along an axis is sign * (field + add).  An axis the format leaves out
 * has a sign of 0, which makes its step 0.
 */
struct woff2_point_format {
	uint8_t triplet_bytes;
	uint8_t y_bits;
	uint16_t x_add;
	uint16_t y_add;
	int8_t x_sign;
	int8_t y_sign;
};

/*
 * Everything one decoding holds.
 *
 * It lives on the stack of woff2_decode, and woff2_release gives back every
 * block it points to when the decoding ends, whether it succeeded or not.
 * glyph_offsets and x_min are made when a transformed glyf table is rebuilt and
 * are read by the tables that come after it.
 */
struct woff2_job {
	const unsigned char *bytes;
	size_t length;
	size_t limit;
	uint32_t flavor;
	uint32_t table_count;
	uint32_t compressed_length;
	size_t compressed_place;
	struct woff2_table *tables;
	unsigned char *stream;
	size_t stream_length;
	struct woff2_output output;
	uint32_t glyph_count;
	uint32_t index_format;
	uint32_t *glyph_offsets;
	int16_t *x_min;
	struct woff2_point *points;
	size_t point_capacity;
	uint32_t *end_points;
	size_t end_capacity;
};

/*
 * The tags the directory names by number, in the order of the specification.
 * The table is constant; number 63 is not in it (the tag follows in the file).
 *
 * Values referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 4.1 "Table directory format" (the Known Table Tags table).
 */
static const char woff2_known_tags[WOFF2_KNOWN_TAG_COUNT][5] = {
	"cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post", "cvt ", "fpgm",
	"glyf", "loca", "prep", "CFF ", "VORG", "EBDT", "EBLC", "gasp", "hdmx", "kern",
	"LTSH", "PCLT", "VDMX", "vhea", "vmtx", "BASE", "GDEF", "GPOS", "GSUB", "EBSC",
	"JSTF", "MATH", "CBDT", "CBLC", "COLR", "CPAL", "SVG ", "sbix", "acnt", "avar",
	"bdat", "bloc", "bsln", "cvar", "fdsc", "feat", "fmtx", "fvar", "gvar", "hsty",
	"just", "lcar", "mort", "morx", "opbd", "prop", "trak", "Zapf", "Silf", "Glat",
	"Gloc", "Feat", "Sill"
};

/*
 * The format of every flag value, indexed by the value.
 *
 * It never changes.  The columns are Byte Count, Y bits, Delta X, Delta Y, X
 * sign and Y sign.  Byte Count is kept as the specification prints it, so it
 * also counts the flag byte.
 *
 * Values referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.2 "Decoding of variable-length X and Y coordinates" (the table of
 * the triplet encoding).
 */
static const struct woff2_point_format woff2_point_formats[128] = {
	{ 2,  8,    0,    0,  0, -1 },	/* 0 */
	{ 2,  8,    0,    0,  0,  1 },	/* 1 */
	{ 2,  8,    0,  256,  0, -1 },	/* 2 */
	{ 2,  8,    0,  256,  0,  1 },	/* 3 */
	{ 2,  8,    0,  512,  0, -1 },	/* 4 */
	{ 2,  8,    0,  512,  0,  1 },	/* 5 */
	{ 2,  8,    0,  768,  0, -1 },	/* 6 */
	{ 2,  8,    0,  768,  0,  1 },	/* 7 */
	{ 2,  8,    0, 1024,  0, -1 },	/* 8 */
	{ 2,  8,    0, 1024,  0,  1 },	/* 9 */
	{ 2,  0,    0,    0, -1,  0 },	/* 10 */
	{ 2,  0,    0,    0,  1,  0 },	/* 11 */
	{ 2,  0,  256,    0, -1,  0 },	/* 12 */
	{ 2,  0,  256,    0,  1,  0 },	/* 13 */
	{ 2,  0,  512,    0, -1,  0 },	/* 14 */
	{ 2,  0,  512,    0,  1,  0 },	/* 15 */
	{ 2,  0,  768,    0, -1,  0 },	/* 16 */
	{ 2,  0,  768,    0,  1,  0 },	/* 17 */
	{ 2,  0, 1024,    0, -1,  0 },	/* 18 */
	{ 2,  0, 1024,    0,  1,  0 },	/* 19 */
	{ 2,  4,    1,    1, -1, -1 },	/* 20 */
	{ 2,  4,    1,    1,  1, -1 },	/* 21 */
	{ 2,  4,    1,    1, -1,  1 },	/* 22 */
	{ 2,  4,    1,    1,  1,  1 },	/* 23 */
	{ 2,  4,    1,   17, -1, -1 },	/* 24 */
	{ 2,  4,    1,   17,  1, -1 },	/* 25 */
	{ 2,  4,    1,   17, -1,  1 },	/* 26 */
	{ 2,  4,    1,   17,  1,  1 },	/* 27 */
	{ 2,  4,    1,   33, -1, -1 },	/* 28 */
	{ 2,  4,    1,   33,  1, -1 },	/* 29 */
	{ 2,  4,    1,   33, -1,  1 },	/* 30 */
	{ 2,  4,    1,   33,  1,  1 },	/* 31 */
	{ 2,  4,    1,   49, -1, -1 },	/* 32 */
	{ 2,  4,    1,   49,  1, -1 },	/* 33 */
	{ 2,  4,    1,   49, -1,  1 },	/* 34 */
	{ 2,  4,    1,   49,  1,  1 },	/* 35 */
	{ 2,  4,   17,    1, -1, -1 },	/* 36 */
	{ 2,  4,   17,    1,  1, -1 },	/* 37 */
	{ 2,  4,   17,    1, -1,  1 },	/* 38 */
	{ 2,  4,   17,    1,  1,  1 },	/* 39 */
	{ 2,  4,   17,   17, -1, -1 },	/* 40 */
	{ 2,  4,   17,   17,  1, -1 },	/* 41 */
	{ 2,  4,   17,   17, -1,  1 },	/* 42 */
	{ 2,  4,   17,   17,  1,  1 },	/* 43 */
	{ 2,  4,   17,   33, -1, -1 },	/* 44 */
	{ 2,  4,   17,   33,  1, -1 },	/* 45 */
	{ 2,  4,   17,   33, -1,  1 },	/* 46 */
	{ 2,  4,   17,   33,  1,  1 },	/* 47 */
	{ 2,  4,   17,   49, -1, -1 },	/* 48 */
	{ 2,  4,   17,   49,  1, -1 },	/* 49 */
	{ 2,  4,   17,   49, -1,  1 },	/* 50 */
	{ 2,  4,   17,   49,  1,  1 },	/* 51 */
	{ 2,  4,   33,    1, -1, -1 },	/* 52 */
	{ 2,  4,   33,    1,  1, -1 },	/* 53 */
	{ 2,  4,   33,    1, -1,  1 },	/* 54 */
	{ 2,  4,   33,    1,  1,  1 },	/* 55 */
	{ 2,  4,   33,   17, -1, -1 },	/* 56 */
	{ 2,  4,   33,   17,  1, -1 },	/* 57 */
	{ 2,  4,   33,   17, -1,  1 },	/* 58 */
	{ 2,  4,   33,   17,  1,  1 },	/* 59 */
	{ 2,  4,   33,   33, -1, -1 },	/* 60 */
	{ 2,  4,   33,   33,  1, -1 },	/* 61 */
	{ 2,  4,   33,   33, -1,  1 },	/* 62 */
	{ 2,  4,   33,   33,  1,  1 },	/* 63 */
	{ 2,  4,   33,   49, -1, -1 },	/* 64 */
	{ 2,  4,   33,   49,  1, -1 },	/* 65 */
	{ 2,  4,   33,   49, -1,  1 },	/* 66 */
	{ 2,  4,   33,   49,  1,  1 },	/* 67 */
	{ 2,  4,   49,    1, -1, -1 },	/* 68 */
	{ 2,  4,   49,    1,  1, -1 },	/* 69 */
	{ 2,  4,   49,    1, -1,  1 },	/* 70 */
	{ 2,  4,   49,    1,  1,  1 },	/* 71 */
	{ 2,  4,   49,   17, -1, -1 },	/* 72 */
	{ 2,  4,   49,   17,  1, -1 },	/* 73 */
	{ 2,  4,   49,   17, -1,  1 },	/* 74 */
	{ 2,  4,   49,   17,  1,  1 },	/* 75 */
	{ 2,  4,   49,   33, -1, -1 },	/* 76 */
	{ 2,  4,   49,   33,  1, -1 },	/* 77 */
	{ 2,  4,   49,   33, -1,  1 },	/* 78 */
	{ 2,  4,   49,   33,  1,  1 },	/* 79 */
	{ 2,  4,   49,   49, -1, -1 },	/* 80 */
	{ 2,  4,   49,   49,  1, -1 },	/* 81 */
	{ 2,  4,   49,   49, -1,  1 },	/* 82 */
	{ 2,  4,   49,   49,  1,  1 },	/* 83 */
	{ 3,  8,    1,    1, -1, -1 },	/* 84 */
	{ 3,  8,    1,    1,  1, -1 },	/* 85 */
	{ 3,  8,    1,    1, -1,  1 },	/* 86 */
	{ 3,  8,    1,    1,  1,  1 },	/* 87 */
	{ 3,  8,    1,  257, -1, -1 },	/* 88 */
	{ 3,  8,    1,  257,  1, -1 },	/* 89 */
	{ 3,  8,    1,  257, -1,  1 },	/* 90 */
	{ 3,  8,    1,  257,  1,  1 },	/* 91 */
	{ 3,  8,    1,  513, -1, -1 },	/* 92 */
	{ 3,  8,    1,  513,  1, -1 },	/* 93 */
	{ 3,  8,    1,  513, -1,  1 },	/* 94 */
	{ 3,  8,    1,  513,  1,  1 },	/* 95 */
	{ 3,  8,  257,    1, -1, -1 },	/* 96 */
	{ 3,  8,  257,    1,  1, -1 },	/* 97 */
	{ 3,  8,  257,    1, -1,  1 },	/* 98 */
	{ 3,  8,  257,    1,  1,  1 },	/* 99 */
	{ 3,  8,  257,  257, -1, -1 },	/* 100 */
	{ 3,  8,  257,  257,  1, -1 },	/* 101 */
	{ 3,  8,  257,  257, -1,  1 },	/* 102 */
	{ 3,  8,  257,  257,  1,  1 },	/* 103 */
	{ 3,  8,  257,  513, -1, -1 },	/* 104 */
	{ 3,  8,  257,  513,  1, -1 },	/* 105 */
	{ 3,  8,  257,  513, -1,  1 },	/* 106 */
	{ 3,  8,  257,  513,  1,  1 },	/* 107 */
	{ 3,  8,  513,    1, -1, -1 },	/* 108 */
	{ 3,  8,  513,    1,  1, -1 },	/* 109 */
	{ 3,  8,  513,    1, -1,  1 },	/* 110 */
	{ 3,  8,  513,    1,  1,  1 },	/* 111 */
	{ 3,  8,  513,  257, -1, -1 },	/* 112 */
	{ 3,  8,  513,  257,  1, -1 },	/* 113 */
	{ 3,  8,  513,  257, -1,  1 },	/* 114 */
	{ 3,  8,  513,  257,  1,  1 },	/* 115 */
	{ 3,  8,  513,  513, -1, -1 },	/* 116 */
	{ 3,  8,  513,  513,  1, -1 },	/* 117 */
	{ 3,  8,  513,  513, -1,  1 },	/* 118 */
	{ 3,  8,  513,  513,  1,  1 },	/* 119 */
	{ 4, 12,    0,    0, -1, -1 },	/* 120 */
	{ 4, 12,    0,    0,  1, -1 },	/* 121 */
	{ 4, 12,    0,    0, -1,  1 },	/* 122 */
	{ 4, 12,    0,    0,  1,  1 },	/* 123 */
	{ 5, 16,    0,    0, -1, -1 },	/* 124 */
	{ 5, 16,    0,    0,  1, -1 },	/* 125 */
	{ 5, 16,    0,    0, -1,  1 },	/* 126 */
	{ 5, 16,    0,    0,  1,  1 },	/* 127 */
};

static uint32_t woff2_get16(const unsigned char *bytes);
static uint32_t woff2_get32(const unsigned char *bytes);
static void woff2_put16(unsigned char *bytes, uint32_t value);
static void woff2_put32(unsigned char *bytes, uint32_t value);
static uint32_t woff2_checksum(const unsigned char *bytes, size_t length);
static int woff2_bit(const unsigned char *bitmap, uint32_t index);
static int woff2_read_bytes(struct woff2_reader *reader, size_t count, const unsigned char **start);
static int woff2_read8(struct woff2_reader *reader, uint32_t *value);
static int woff2_read16(struct woff2_reader *reader, uint32_t *value);
static int woff2_read_s16(struct woff2_reader *reader, int32_t *value);
static int woff2_read32(struct woff2_reader *reader, uint32_t *value);
static int woff2_read_base128(struct woff2_reader *reader, uint32_t *value);
static int woff2_read_255(struct woff2_reader *reader, uint32_t *value);
static int woff2_output_reserve(struct woff2_output *output, size_t extra);
static int woff2_output_append(struct woff2_output *output, const unsigned char *bytes, size_t count);
static int woff2_output_pad(struct woff2_output *output);
static void woff2_release(struct woff2_job *job);
static int woff2_run(struct woff2_job *job);
static int woff2_read_header(struct woff2_job *job, struct woff2_reader *reader);
static int woff2_read_directory(struct woff2_job *job, struct woff2_reader *reader);
static int woff2_read_table(struct woff2_reader *reader, struct woff2_table *table);
static int woff2_compare_tables(const void *left, const void *right);
static struct woff2_table *woff2_find_table(struct woff2_job *job, uint32_t tag);
static int woff2_check_tables(struct woff2_job *job);
static int woff2_estimate_output(struct woff2_job *job, size_t *estimate);
static int woff2_inflate_stream(struct woff2_job *job);
static int woff2_build(struct woff2_job *job);
static int woff2_build_table(struct woff2_job *job, struct woff2_table *table);
static int woff2_copy_table(struct woff2_job *job, struct woff2_table *table);
static int woff2_copy_head(struct woff2_job *job, struct woff2_table *table);
static int woff2_write_loca(struct woff2_job *job);
static int woff2_rebuild_hmtx(struct woff2_job *job, struct woff2_table *table);
static int woff2_rebuild_glyf(struct woff2_job *job, struct woff2_table *table);
static int woff2_open_glyf(const unsigned char *data, size_t length, struct woff2_glyf_streams *streams, uint32_t *glyph_count, uint32_t *index_format);
static int woff2_rebuild_simple_glyph(struct woff2_job *job, struct woff2_glyf_streams *streams, int has_box, int overlap, uint32_t contour_count, int16_t *x_min);
static int woff2_rebuild_composite_glyph(struct woff2_job *job, struct woff2_glyf_streams *streams, int has_box, int16_t *x_min);
static int woff2_read_point_deltas(struct woff2_reader *glyph_data, unsigned flag, int32_t *dx, int32_t *dy);
static size_t woff2_coordinate_size(int32_t delta);
static unsigned char woff2_point_flag(const struct woff2_point *point, int first_with_overlap);
static size_t woff2_write_coordinate(unsigned char *out, int32_t delta);
static int woff2_finish(struct woff2_job *job);

/*
 * Decodes a WOFF 2.0 file into the sfnt (TrueType) file it carries.
 *
 * TrueType and CFF outlines are read; a collection of fonts, or CFF2 outlines,
 * is reported as not supported, before any data is decompressed.  The
 * sfnt is returned in memory from malloc() with one zero byte after it; limit
 * is the most the decompressed data and the sfnt may each take.
 */
int
woff2_decode(
	const unsigned char *bytes,
	size_t length,
	unsigned face,
	size_t limit,
	unsigned char **sfnt,
	size_t *sfnt_length)
{
	struct woff2_job job;
	int error;

	/* Refuses a call that gives no place to put the result. */
	if (sfnt == NULL || sfnt_length == NULL)
		return EINVAL;

	/* Starts with nothing to return. */
	*sfnt = NULL;
	*sfnt_length = 0;

	/* Refuses a call that gives no data. */
	if (bytes == NULL)
		return EINVAL;

	/* A font that is not a collection has one face only. */
	if (face != 0U)
		return EINVAL;

	/* No limit above what sizes and the sfnt's 32-bit offsets both hold. */
	if (limit > WOFF2_LIMIT_MAX)
		limit = WOFF2_LIMIT_MAX;

	/* Prepares the state of this decoding. */
	memset(&job, 0, sizeof(job));
	job.bytes = bytes;
	job.length = length;
	job.limit = limit;
	job.output.limit = limit;

	/* Reads the file and makes the sfnt. */
	error = woff2_run(&job);

	/* Hands the sfnt to the caller when it was made. */
	if (error == 0) {
		*sfnt = job.output.data;
		*sfnt_length = job.output.length;
		job.output.data = NULL;
	}

	/* Gives back everything the decoding still holds. */
	woff2_release(&job);

	/* Reports whether the sfnt was made. */
	return error;
}

/* Reads a big-endian 16-bit number. */
static uint32_t
woff2_get16(
	const unsigned char *bytes)
{
	/* The two bytes, the first the higher. */
	return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/* Reads a big-endian 32-bit number. */
static uint32_t
woff2_get32(
	const unsigned char *bytes)
{
	/* The four bytes, the first the highest. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/* Writes the low 16 bits of a number, big-endian. */
static void
woff2_put16(
	unsigned char *bytes,
	uint32_t value)
{
	/* The higher byte first. */
	bytes[0] = (unsigned char)((value >> 8) & 0xFFU);
	bytes[1] = (unsigned char)(value & 0xFFU);
}

/* Writes a 32-bit number, big-endian. */
static void
woff2_put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* The highest byte first. */
	bytes[0] = (unsigned char)((value >> 24) & 0xFFU);
	bytes[1] = (unsigned char)((value >> 16) & 0xFFU);
	bytes[2] = (unsigned char)((value >> 8) & 0xFFU);
	bytes[3] = (unsigned char)(value & 0xFFU);
}

/*
 * Adds up the 32-bit big-endian words of bytes, which is the checksum of an
 * sfnt table.  length is a multiple of four (a table is followed by zeros up
 * to the next four bytes, and those are counted).
 */
static uint32_t
woff2_checksum(
	const unsigned char *bytes,
	size_t length)
{
	size_t place;
	uint32_t sum;

	/* Adds every word, dropping what passes 32 bits. */
	sum = 0;
	for (place = 0;
	     place + 4U <= length;
	     place += 4U) {
		sum += woff2_get32(bytes + place);
	}

	/* The sum the words make. */
	return sum;
}

/* Tells whether bit number index of a bit array is set; bit 0 is the highest bit of the first byte. */
static int
woff2_bit(
	const unsigned char *bitmap,
	uint32_t index)
{
	unsigned byte;
	unsigned shift;

	/* Finds the byte and the place of the bit in it. */
	byte = bitmap[index >> 3];
	shift = 7U - (unsigned)(index & 7U);

	/* The bit. */
	return (int)((byte >> shift) & 1U);
}

/*
 * Takes the next count bytes of a reader, and leaves *start at the first of
 * them.  Fails when fewer than count bytes remain.
 */
static int
woff2_read_bytes(
	struct woff2_reader *reader,
	size_t count,
	const unsigned char **start)
{
	size_t remaining;

	/* Refuses a read that would pass the end of the data. */
	remaining = reader->length - reader->place;
	if (count > remaining)
		return EINVAL;

	/* Hands out the bytes and moves past them. */
	*start = reader->data + reader->place;
	reader->place += count;

	/* Succeeded: *start holds the bytes. */
	return 0;
}

/* Reads one byte. */
static int
woff2_read8(
	struct woff2_reader *reader,
	uint32_t *value)
{
	const unsigned char *bytes;
	int error;

	/* Takes the byte. */
	error = woff2_read_bytes(reader, 1U, &bytes);
	if (error != 0)
		return error;

	/* Succeeded: the byte's value. */
	*value = (uint32_t)bytes[0];
	return 0;
}

/* Reads a big-endian unsigned 16-bit number. */
static int
woff2_read16(
	struct woff2_reader *reader,
	uint32_t *value)
{
	const unsigned char *bytes;
	int error;

	/* Takes the two bytes. */
	error = woff2_read_bytes(reader, 2U, &bytes);
	if (error != 0)
		return error;

	/* Succeeded: the number. */
	*value = woff2_get16(bytes);
	return 0;
}

/* Reads a big-endian signed 16-bit number. */
static int
woff2_read_s16(
	struct woff2_reader *reader,
	int32_t *value)
{
	uint32_t unsigned_value;
	int error;

	/* Takes the two bytes. */
	error = woff2_read16(reader, &unsigned_value);
	if (error != 0)
		return error;

	/* Succeeded: the number with its sign. */
	if (unsigned_value >= 0x8000U)
		*value = (int32_t)unsigned_value - 0x10000;
	else
		*value = (int32_t)unsigned_value;
	return 0;
}

/* Reads a big-endian unsigned 32-bit number. */
static int
woff2_read32(
	struct woff2_reader *reader,
	uint32_t *value)
{
	const unsigned char *bytes;
	int error;

	/* Takes the four bytes. */
	error = woff2_read_bytes(reader, 4U, &bytes);
	if (error != 0)
		return error;

	/* Succeeded: the number. */
	*value = woff2_get32(bytes);
	return 0;
}

/*
 * Reads a UIntBase128: 7 bits of the number in each byte, the highest group
 * first, every byte but the last with its top bit set.  The shortest form is the
 * only one allowed, and the number must fit 32 bits.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 3.1 "Data types" (UIntBase128 Data Type).
 */
static int
woff2_read_base128(
	struct woff2_reader *reader,
	uint32_t *value)
{
	uint32_t accumulator;
	uint32_t byte;
	int index;
	int error;

	/* Reads up to five groups of seven bits. */
	accumulator = 0;
	for (index = 0;
	     index < 5;
	     index++) {
		error = woff2_read8(reader, &byte);
		if (error != 0)
			return error;

		/* A leading group of zeros is not the shortest form. */
		if (index == 0 && byte == 0x80U)
			return EINVAL;

		/* Another group would pass 32 bits. */
		if ((accumulator & 0xFE000000U) != 0U)
			return EINVAL;

		/* Adds the group. */
		accumulator = (accumulator << 7) | (byte & 0x7FU);

		/* Ends at the byte whose top bit is clear. */
		if ((byte & 0x80U) == 0U) {
			*value = accumulator;
			return 0;
		}
	}

	/* A number of more than five bytes is damaged. */
	return EINVAL;
}

/*
 * Reads a 255UInt16: a byte below 253 is the number; 253 is followed by a
 * 16-bit number; 254 and 255 are followed by a byte that is added to 506 and
 * 253.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 3.1 "Data types" (255UInt16 Data Type).
 */
static int
woff2_read_255(
	struct woff2_reader *reader,
	uint32_t *value)
{
	uint32_t code;
	uint32_t next;
	int error;

	/* Takes the first byte, which says how the number is written. */
	error = woff2_read8(reader, &code);
	if (error != 0)
		return error;

	/* Reads the rest of the number the first byte announces. */
	if (code == 253U) {
		error = woff2_read16(reader, &next);
		if (error != 0)
			return error;
		*value = next;
	} else if (code == 255U) {
		error = woff2_read8(reader, &next);
		if (error != 0)
			return error;
		*value = next + 253U;
	} else if (code == 254U) {
		error = woff2_read8(reader, &next);
		if (error != 0)
			return error;
		*value = next + 506U;
	} else {
		*value = code;
	}

	/* Succeeded: the number. */
	return 0;
}

/*
 * Makes room for extra more bytes after what the sfnt has so far.
 *
 * The memory grows by half at a time, and never past one byte more than the
 * limit (the sfnt is followed by a zero byte).  A request that would pass the
 * limit is refused.
 */
static int
woff2_output_reserve(
	struct woff2_output *output,
	size_t extra)
{
	unsigned char *grown;
	size_t maximum;
	size_t needed;
	size_t capacity;

	/* The most memory the sfnt may take: the limit and the final zero byte. */
	maximum = output->limit;
	if (maximum < (size_t)-1)
		maximum++;

	/* Refuses a request that passes the limit. */
	if (extra > maximum - output->length)
		return EINVAL;

	/* Keeps the memory it has when that is enough. */
	needed = output->length + extra;
	if (needed <= output->capacity)
		return 0;

	/* Grows by half, at least to what is needed and at most to the limit. */
	capacity = output->capacity + output->capacity / 2U;
	if (capacity < needed)
		capacity = needed;
	if (capacity > maximum)
		capacity = maximum;
	grown = (unsigned char *)realloc(output->data, capacity);
	if (grown == NULL)
		return ENOMEM;

	/* Succeeded: the memory is larger. */
	output->data = grown;
	output->capacity = capacity;
	return 0;
}

/* Writes bytes after what the sfnt has so far. */
static int
woff2_output_append(
	struct woff2_output *output,
	const unsigned char *bytes,
	size_t count)
{
	int error;

	/* Makes room for the bytes. */
	error = woff2_output_reserve(output, count);
	if (error != 0)
		return error;

	/* Copies the bytes. */
	if (count != 0U)
		memcpy(output->data + output->length, bytes, count);
	output->length += count;

	/* Succeeded: the bytes are in the sfnt. */
	return 0;
}

/* Writes zeros until the sfnt's length is a multiple of four, where the next table starts. */
static int
woff2_output_pad(
	struct woff2_output *output)
{
	size_t padding;
	int error;

	/* How many zeros reach the next multiple of four. */
	padding = (4U - (output->length & 3U)) & 3U;

	/* Makes room for them. */
	error = woff2_output_reserve(output, padding);
	if (error != 0)
		return error;

	/* Writes them. */
	if (padding != 0U)
		memset(output->data + output->length, 0, padding);
	output->length += padding;

	/* Succeeded: the length is a multiple of four. */
	return 0;
}

/* Gives back every block a decoding holds. */
static void
woff2_release(
	struct woff2_job *job)
{
	/* The blocks, each one only when it was made. */
	free(job->output.data);
	free(job->tables);
	free(job->stream);
	free(job->glyph_offsets);
	free(job->x_min);
	free(job->points);
	free(job->end_points);
}

/*
 * Runs the decoding: reads the file's header and directory, refuses what is
 * not read, decompresses the data of the tables and writes the sfnt.
 */
static int
woff2_run(
	struct woff2_job *job)
{
	struct woff2_reader reader;
	int error;

	/* Prepares to read the file from its start. */
	reader.data = job->bytes;
	reader.length = job->length;
	reader.place = 0;

	/* Reads the header. */
	error = woff2_read_header(job, &reader);
	if (error != 0)
		return error;

	/* Reads the table directory, which ends where the compressed data starts. */
	error = woff2_read_directory(job, &reader);
	if (error != 0)
		return error;

	/* Checks that the tables fit together. */
	error = woff2_check_tables(job);
	if (error != 0)
		return error;

	/* Decompresses the data of all tables. */
	error = woff2_inflate_stream(job);
	if (error != 0)
		return error;

	/* Writes the tables. */
	error = woff2_build(job);
	if (error != 0)
		return error;

	/* Writes the sfnt's header and the table records and the checksums. */
	error = woff2_finish(job);
	if (error != 0)
		return error;

	/* Succeeded: the sfnt is in job->output. */
	return 0;
}

/*
 * Reads the 48-byte header: it must say it is the whole file, and the font in
 * it must be one this reader writes (TrueType or CFF outlines).  What the header says
 * of the sfnt's size, the font's version, the metadata and the private data is
 * not used.
 */
static int
woff2_read_header(
	struct woff2_job *job,
	struct woff2_reader *reader)
{
	uint32_t signature;
	uint32_t length;
	uint32_t table_count;
	uint32_t ignored;
	int index;
	int error;

	/* The signature. */
	error = woff2_read32(reader, &signature);
	if (error != 0)
		return error;
	if (signature != WOFF2_SIGNATURE)
		return EINVAL;

	/* The flavor and the length of the file. */
	error = woff2_read32(reader, &job->flavor);
	if (error != 0)
		return error;
	error = woff2_read32(reader, &length);
	if (error != 0)
		return error;

	/* A length that is not the file's is a damaged or a cut file. */
	if ((size_t)length != job->length || (uint32_t)job->length != length)
		return EINVAL;

	/* How many tables the directory has, and the reserved 16 bits. */
	error = woff2_read16(reader, &table_count);
	if (error != 0)
		return error;
	if (table_count == 0U || table_count > WOFF2_TABLE_COUNT_MAX)
		return EINVAL;
	job->table_count = table_count;
	error = woff2_read16(reader, &ignored);
	if (error != 0)
		return error;

	/* The size of the sfnt, which is worked out here and not taken from the file. */
	error = woff2_read32(reader, &ignored);
	if (error != 0)
		return error;

	/* The size of the compressed data. */
	error = woff2_read32(reader, &job->compressed_length);
	if (error != 0)
		return error;

	/* The version of the font (two 16-bit numbers) and the places of the metadata and the private data (five 32-bit numbers). */
	error = woff2_read32(reader, &ignored);
	if (error != 0)
		return error;
	for (index = 0;
	     index < 5;
	     index++) {
		error = woff2_read32(reader, &ignored);
		if (error != 0)
			return error;
	}

	/* A collection of fonts is not read; the answer is given before any work. */
	if (job->flavor == WOFF2_FLAVOR_COLLECTION)
		return ENOTSUP;

	/* Any other flavor than TrueType's or CFF's is not a font this reader knows. */
	if (job->flavor != WOFF2_FLAVOR_TRUETYPE && job->flavor != WOFF2_FLAVOR_TRUE && job->flavor != WOFF2_FLAVOR_CFF)
		return EINVAL;

	/* Succeeded: the font inside is one this reader writes and the file is whole. */
	return 0;
}

/*
 * Reads the directory: one entry for each table.  Where each table's data is in
 * the decompressed stream is worked out as the sum of the lengths before it, and
 * the sum may not pass the limit.
 */
static int
woff2_read_directory(
	struct woff2_job *job,
	struct woff2_reader *reader)
{
	struct woff2_table *table;
	size_t total;
	size_t remaining;
	uint32_t index;
	int error;

	/* Makes the list of tables. */
	job->tables = (struct woff2_table *)calloc((size_t)job->table_count, sizeof(struct woff2_table));
	if (job->tables == NULL)
		return ENOMEM;

	/* Reads each entry and places its data after the data of the entries before. */
	total = 0;
	for (index = 0;
	     index < job->table_count;
	     index++) {
		table = &job->tables[index];
		error = woff2_read_table(reader, table);
		if (error != 0)
			return error;

		/* The data of all tables may not pass the limit. */
		if ((size_t)table->stream_length > job->limit - total)
			return EINVAL;
		table->stream_place = total;
		total += (size_t)table->stream_length;
	}
	job->stream_length = total;

	/* The compressed data follows the directory and must be wholly in the file. */
	remaining = reader->length - reader->place;
	if ((size_t)job->compressed_length > remaining)
		return EINVAL;
	job->compressed_place = reader->place;

	/* Succeeded: the tables are known. */
	return 0;
}

/*
 * Reads one directory entry: a flag byte (a tag number in its low 6 bits and a
 * transform in its high 2), the tag when the number says it is written out, the
 * length of the table, and the length of its transformed form when it has one.
 *
 * Values referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, sections 4.1, 5.1, 5.3 and 5.4 (the flag byte and the transformation
 * versions).
 */
static int
woff2_read_table(
	struct woff2_reader *reader,
	struct woff2_table *table)
{
	const unsigned char *tag_bytes;
	const char *known;
	uint32_t flags;
	uint32_t tag_number;
	uint32_t version;
	uint32_t original_length;
	uint32_t stream_length;
	int transformed;
	int allowed;
	int error;

	/* The flag byte. */
	error = woff2_read8(reader, &flags);
	if (error != 0)
		return error;
	tag_number = flags & 0x3FU;
	version = flags >> 6;

	/* The tag, from the number or as the four bytes that follow. */
	if (tag_number == WOFF2_TAG_ESCAPE) {
		error = woff2_read_bytes(reader, 4U, &tag_bytes);
		if (error != 0)
			return error;
		table->tag = woff2_get32(tag_bytes);
	} else {
		known = woff2_known_tags[tag_number];
		table->tag = woff2_get32((const unsigned char *)known);
	}

	/* The length of the table when it is whole. */
	error = woff2_read_base128(reader, &original_length);
	if (error != 0)
		return error;

	/*
	 * Which tables are transformed: glyf and loca are, unless the transform is
	 * 3 (then they are stored as they are); the others are only when the transform
	 * is not 0.  A transform the specification does not define is damage.
	 */
	if (table->tag == WOFF2_TAG_GLYF || table->tag == WOFF2_TAG_LOCA) {
		transformed = (version == 0U);
		allowed = (version == 0U || version == 3U);
	} else if (table->tag == WOFF2_TAG_HMTX) {
		transformed = (version != 0U);
		allowed = (version == 0U || version == 1U);
	} else {
		transformed = (version != 0U);
		allowed = (version == 0U);
	}
	if (!allowed)
		return EINVAL;

	/* A transformed table has the length of its transformed form written after its own. */
	stream_length = original_length;
	if (transformed) {
		error = woff2_read_base128(reader, &stream_length);
		if (error != 0)
			return error;
	}

	/* The transformed loca is empty: its data is rebuilt from the glyf table. */
	if (table->tag == WOFF2_TAG_LOCA && transformed && stream_length != 0U)
		return EINVAL;

	/* Succeeded: the entry. */
	table->transformed = transformed;
	table->original_length = original_length;
	table->stream_length = stream_length;
	return 0;
}

/* Tells the order of two tables of the directory, by tag. */
static int
woff2_compare_tables(
	const void *left,
	const void *right)
{
	const struct woff2_table *first;
	const struct woff2_table *second;

	/* The two tables. */
	first = (const struct woff2_table *)left;
	second = (const struct woff2_table *)right;

	/* The lower tag first. */
	if (first->tag < second->tag)
		return -1;
	if (first->tag > second->tag)
		return 1;

	/* The same tag. */
	return 0;
}

/* Finds the table of a tag, or NULL when the font has none. */
static struct woff2_table *
woff2_find_table(
	struct woff2_job *job,
	uint32_t tag)
{
	uint32_t index;

	/* Looks at each table in turn. */
	for (index = 0;
	     index < job->table_count;
	     index++) {
		if (job->tables[index].tag == tag)
			return &job->tables[index];
	}

	/* The font has no such table. */
	return NULL;
}

/*
 * Puts the tables in the order of their tags, which is the order the sfnt keeps
 * them in, checks that the tables the transforms need are there, and that a font
 * of CFF outlines has its CFF table.
 */
static int
woff2_check_tables(
	struct woff2_job *job)
{
	struct woff2_table *glyf;
	struct woff2_table *loca;
	struct woff2_table *hmtx;
	struct woff2_table *head;
	struct woff2_table *hhea;
	struct woff2_table *cff;
	uint32_t index;

	/* Sorts the tables by tag. */
	qsort(job->tables, (size_t)job->table_count, sizeof(struct woff2_table), woff2_compare_tables);

	/* A font has each table once. */
	for (index = 1;
	     index < job->table_count;
	     index++) {
		if (job->tables[index].tag == job->tables[index - 1U].tag)
			return EINVAL;
	}

	/* Finds the tables that take part in the transforms. */
	glyf = woff2_find_table(job, WOFF2_TAG_GLYF);
	loca = woff2_find_table(job, WOFF2_TAG_LOCA);
	hmtx = woff2_find_table(job, WOFF2_TAG_HMTX);
	head = woff2_find_table(job, WOFF2_TAG_HEAD);
	hhea = woff2_find_table(job, WOFF2_TAG_HHEA);

	/* glyf and loca are transformed together or not at all. */
	if (glyf != NULL && loca != NULL && glyf->transformed != loca->transformed)
		return EINVAL;
	if (glyf != NULL && glyf->transformed && loca == NULL)
		return EINVAL;
	if (loca != NULL && loca->transformed && glyf == NULL)
		return EINVAL;

	/* A transformed glyf table writes the index format into head. */
	if (glyf != NULL && glyf->transformed) {
		if (head == NULL)
			return EINVAL;
		if (head->stream_length < WOFF2_HEAD_INDEX_FORMAT_END)
			return EINVAL;
	}

	/* A transformed hmtx table takes the lowest points of the glyphs and the number of metrics. */
	if (hmtx != NULL && hmtx->transformed) {
		if (glyf == NULL || !glyf->transformed)
			return EINVAL;
		if (hhea == NULL)
			return EINVAL;
		if (hhea->stream_length < 36U)
			return EINVAL;
	}

	/* CFF outlines are in the CFF table; CFF2's, which the text reader does not read, are not passed on. */
	if (job->flavor == WOFF2_FLAVOR_CFF) {
		cff = woff2_find_table(job, WOFF2_TAG_CFF);
		if (cff == NULL)
			return ENOTSUP;
	}

	/* Succeeded: the tables fit together. */
	return 0;
}

/*
 * Works out how many bytes the sfnt takes if every table keeps the length the
 * directory gives it: the header, the records and each table up to four bytes.
 * That is the size the output starts with.  A font that needs more than the
 * limit is refused.
 */
static int
woff2_estimate_output(
	struct woff2_job *job,
	size_t *estimate)
{
	size_t total;
	size_t padded;
	uint32_t index;

	/* The header and the records. */
	total = WOFF2_SFNT_HEADER + (size_t)job->table_count * WOFF2_SFNT_RECORD;
	if (total > job->limit)
		return EINVAL;

	/* Adds each table. */
	for (index = 0;
	     index < job->table_count;
	     index++) {
		padded = ((size_t)job->tables[index].original_length + 3U) & ~(size_t)3U;
		if (padded < (size_t)job->tables[index].original_length)
			return EINVAL;
		if (padded > job->limit)
			return EINVAL;
		if (total > job->limit - padded)
			return EINVAL;
		total += padded;
	}

	/* Succeeded: the estimate. */
	*estimate = total;
	return 0;
}

/*
 * Decompresses the Brotli stream into one block that holds the data of all
 * tables, one after another, and checks that it is as long as the directory said.
 * A stream that is longer does not fit the block and is refused by the decoder.
 */
static int
woff2_inflate_stream(
	struct woff2_job *job)
{
	BrotliDecoderResult result;
	size_t decoded;

	/* Makes the block. */
	job->stream = (unsigned char *)malloc(job->stream_length + 1U);
	if (job->stream == NULL)
		return ENOMEM;

	/* Decompresses the stream. */
	decoded = job->stream_length;
	result = BrotliDecoderDecompress((size_t)job->compressed_length, job->bytes + job->compressed_place, &decoded, job->stream);
	if (result != BROTLI_DECODER_RESULT_SUCCESS)
		return EINVAL;

	/* The stream must have exactly the length of the tables. */
	if (decoded != job->stream_length)
		return EINVAL;

	/* Succeeded: the tables' data. */
	return 0;
}

/*
 * Writes the tables after room for the header and the records, one after
 * another in the order of their tags, each starting on four bytes.
 */
static int
woff2_build(
	struct woff2_job *job)
{
	struct woff2_table *table;
	size_t estimate;
	size_t header_length;
	uint32_t index;
	int error;

	/* Makes the output as large as the tables are expected to need. */
	error = woff2_estimate_output(job, &estimate);
	if (error != 0)
		return error;
	error = woff2_output_reserve(&job->output, estimate + 1U);
	if (error != 0)
		return error;

	/* Leaves room for the header and the records, which are written when the tables' places are known. */
	header_length = WOFF2_SFNT_HEADER + (size_t)job->table_count * WOFF2_SFNT_RECORD;
	memset(job->output.data, 0, header_length);
	job->output.length = header_length;

	/* Writes each table. */
	for (index = 0;
	     index < job->table_count;
	     index++) {
		table = &job->tables[index];
		table->out_place = job->output.length;
		error = woff2_build_table(job, table);
		if (error != 0)
			return error;

		/* The table's length, and the checksum of its bytes with the zeros that pad it. */
		table->out_length = job->output.length - table->out_place;
		error = woff2_output_pad(&job->output);
		if (error != 0)
			return error;
		table->checksum = woff2_checksum(job->output.data + table->out_place, job->output.length - table->out_place);
	}

	/* Succeeded: every table is written. */
	return 0;
}

/* Writes one table in the way its tag and its transform ask. */
static int
woff2_build_table(
	struct woff2_job *job,
	struct woff2_table *table)
{
	int error;

	/* A transformed glyf table is rebuilt from its streams. */
	if (table->tag == WOFF2_TAG_GLYF && table->transformed) {
		error = woff2_rebuild_glyf(job, table);
		return error;
	}

	/* A transformed loca table is the offsets the glyf rebuilding made. */
	if (table->tag == WOFF2_TAG_LOCA && table->transformed) {
		error = woff2_write_loca(job);
		return error;
	}

	/* A transformed hmtx table gets the left side bearings back. */
	if (table->tag == WOFF2_TAG_HMTX && table->transformed) {
		error = woff2_rebuild_hmtx(job, table);
		return error;
	}

	/* head has the checksum adjustment cleared and the index format of the rebuilt loca. */
	if (table->tag == WOFF2_TAG_HEAD) {
		error = woff2_copy_head(job, table);
		return error;
	}

	/* Every other table is copied as it is. */
	error = woff2_copy_table(job, table);
	return error;
}

/* Copies a table that the file stores as it is. */
static int
woff2_copy_table(
	struct woff2_job *job,
	struct woff2_table *table)
{
	int error;

	/* The bytes of the table are its data in the decompressed stream. */
	error = woff2_output_append(&job->output, job->stream + table->stream_place, (size_t)table->stream_length);
	if (error != 0)
		return error;

	/* Succeeded: the table is written. */
	return 0;
}

/*
 * Copies the head table.  checkSumAdjustment (at 8) is cleared, because it is
 * worked out when the sfnt is whole; and when loca was rebuilt, indexToLocFormat
 * (at 50) is the format the rebuilding chose.
 */
static int
woff2_copy_head(
	struct woff2_job *job,
	struct woff2_table *table)
{
	struct woff2_table *glyf;
	unsigned char *written;
	int error;

	/* Copies the table. */
	error = woff2_copy_table(job, table);
	if (error != 0)
		return error;
	written = job->output.data + table->out_place;

	/* Clears the checksum adjustment, when the table is long enough to have it. */
	if (table->stream_length >= WOFF2_HEAD_ADJUSTMENT_END)
		woff2_put32(written + 8, 0U);

	/* Writes the index format of the loca table made from the glyf table. */
	glyf = woff2_find_table(job, WOFF2_TAG_GLYF);
	if (glyf != NULL && glyf->transformed)
		woff2_put16(written + 50, job->index_format);

	/* Succeeded: the head table is written. */
	return 0;
}

/*
 * Writes the loca table: the place of each glyph in glyf and the end of the last,
 * as 16-bit numbers of half the offset (format 0) or 32-bit numbers (format 1).
 */
static int
woff2_write_loca(
	struct woff2_job *job)
{
	unsigned char *out;
	size_t entry_size;
	size_t count;
	size_t index;
	int error;

	/* How large the table is. */
	count = (size_t)job->glyph_count + 1U;
	if (job->index_format == 0U)
		entry_size = 2U;
	else
		entry_size = 4U;

	/* Makes room for the table. */
	error = woff2_output_reserve(&job->output, count * entry_size);
	if (error != 0)
		return error;
	out = job->output.data + job->output.length;

	/* Writes the offsets in the format glyf's header chose. */
	for (index = 0;
	     index < count;
	     index++) {
		if (job->index_format == 0U)
			woff2_put16(out + index * 2U, job->glyph_offsets[index] >> 1);
		else
			woff2_put32(out + index * 4U, job->glyph_offsets[index]);
	}
	job->output.length += count * entry_size;

	/* Succeeded: the loca table is written. */
	return 0;
}

/*
 * Rebuilds the hmtx table of the transformed form: the advances, then the left
 * side bearings that the flags did not say are the glyphs' lowest points.  The
 * lowest points come from the glyf rebuilding.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.4 "Transformed hmtx table format".
 */
static int
woff2_rebuild_hmtx(
	struct woff2_job *job,
	struct woff2_table *table)
{
	struct woff2_reader reader;
	struct woff2_table *hhea;
	const unsigned char *advances;
	const unsigned char *bearings;
	const unsigned char *rest;
	unsigned char *out;
	uint32_t flags;
	uint32_t metric_count;
	uint32_t index;
	size_t out_length;
	int error;

	/* Reads the table from its flags. */
	reader.data = job->stream + table->stream_place;
	reader.length = (size_t)table->stream_length;
	reader.place = 0;
	error = woff2_read8(&reader, &flags);
	if (error != 0)
		return error;

	/* The flags have two bits only, and at least one of the two lists of bearings is left out. */
	if ((flags & 0xFCU) != 0U || (flags & 3U) == 0U)
		return EINVAL;

	/* How many metrics the hhea table says there are, which cannot be more than the glyphs. */
	hhea = woff2_find_table(job, WOFF2_TAG_HHEA);
	metric_count = woff2_get16(job->stream + hhea->stream_place + 34U);
	if (metric_count < 1U || metric_count > job->glyph_count)
		return EINVAL;

	/* The advances, then the bearings the flags kept. */
	error = woff2_read_bytes(&reader, (size_t)metric_count * 2U, &advances);
	if (error != 0)
		return error;
	bearings = NULL;
	if ((flags & 1U) == 0U) {
		error = woff2_read_bytes(&reader, (size_t)metric_count * 2U, &bearings);
		if (error != 0)
			return error;
	}
	rest = NULL;
	if ((flags & 2U) == 0U) {
		error = woff2_read_bytes(&reader, (size_t)(job->glyph_count - metric_count) * 2U, &rest);
		if (error != 0)
			return error;
	}

	/* Nothing may be left in the table. */
	if (reader.place != reader.length)
		return EINVAL;

	/* Makes room for the metrics. */
	out_length = (size_t)metric_count * 4U + (size_t)(job->glyph_count - metric_count) * 2U;
	error = woff2_output_reserve(&job->output, out_length);
	if (error != 0)
		return error;
	out = job->output.data + job->output.length;

	/* Writes each metric: the advance and the bearing, which is the glyph's lowest point when the flags left it out. */
	for (index = 0;
	     index < metric_count;
	     index++) {
		out[index * 4U] = advances[index * 2U];
		out[index * 4U + 1U] = advances[index * 2U + 1U];
		if (bearings != NULL)
			woff2_put16(out + index * 4U + 2U, woff2_get16(bearings + index * 2U));
		else
			woff2_put16(out + index * 4U + 2U, (uint32_t)(uint16_t)job->x_min[index]);
	}

	/* Writes the bearings of the glyphs that have no advance of their own. */
	for (index = metric_count;
	     index < job->glyph_count;
	     index++) {
		if (rest != NULL)
			woff2_put16(out + (size_t)metric_count * 4U + (size_t)(index - metric_count) * 2U, woff2_get16(rest + (size_t)(index - metric_count) * 2U));
		else
			woff2_put16(out + (size_t)metric_count * 4U + (size_t)(index - metric_count) * 2U, (uint32_t)(uint16_t)job->x_min[index]);
	}
	job->output.length += out_length;

	/* Succeeded: the hmtx table is written. */
	return 0;
}

/*
 * Opens a transformed glyf table: reads its header, cuts the seven streams out of
 * it, and finds the bit arrays.  The header is the version (0), the options, the
 * number of glyphs, the format of the index the loca table will have and the
 * lengths of the seven streams.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.1 "Transformed glyf table format".
 */
static int
woff2_open_glyf(
	const unsigned char *data,
	size_t length,
	struct woff2_glyf_streams *streams,
	uint32_t *glyph_count,
	uint32_t *index_format)
{
	struct woff2_reader header;
	struct woff2_reader *list[7];
	uint32_t sizes[7];
	uint32_t reserved;
	uint32_t options;
	uint32_t count;
	uint32_t format;
	size_t remaining;
	size_t offset;
	size_t box_bitmap_length;
	size_t overlap_length;
	const unsigned char *bitmap;
	int index;
	int error;

	/* Reads the header from the start of the table. */
	header.data = data;
	header.length = length;
	header.place = 0;
	error = woff2_read16(&header, &reserved);
	if (error != 0)
		return error;
	if (reserved != 0U)
		return EINVAL;
	error = woff2_read16(&header, &options);
	if (error != 0)
		return error;
	error = woff2_read16(&header, &count);
	if (error != 0)
		return error;
	error = woff2_read16(&header, &format);
	if (error != 0)
		return error;
	if (format > 1U)
		return EINVAL;

	/* The lengths of the seven streams. */
	for (index = 0;
	     index < 7;
	     index++) {
		error = woff2_read32(&header, &sizes[index]);
		if (error != 0)
			return error;
	}

	/* Cuts the streams out of the table, one after another; each must be wholly inside it. */
	list[0] = &streams->contour_counts;
	list[1] = &streams->point_counts;
	list[2] = &streams->point_flags;
	list[3] = &streams->glyph_data;
	list[4] = &streams->composites;
	list[5] = &streams->boxes;
	list[6] = &streams->instructions;
	offset = WOFF2_GLYF_HEADER;
	for (index = 0;
	     index < 7;
	     index++) {
		remaining = length - offset;
		if ((size_t)sizes[index] > remaining)
			return EINVAL;
		list[index]->data = data + offset;
		list[index]->length = (size_t)sizes[index];
		list[index]->place = 0;
		offset += (size_t)sizes[index];
	}

	/* The bounding box stream starts with a bit array that says which glyphs have a box in it. */
	box_bitmap_length = (((size_t)count + 31U) >> 5) * 4U;
	error = woff2_read_bytes(&streams->boxes, box_bitmap_length, &bitmap);
	if (error != 0)
		return error;
	streams->box_bitmap = bitmap;

	/* An optional bit array after the streams says which glyphs have overlapping contours. */
	streams->overlap_bitmap = NULL;
	if ((options & 1U) != 0U) {
		overlap_length = ((size_t)count + 7U) >> 3;
		remaining = length - offset;
		if (overlap_length > remaining)
			return EINVAL;
		streams->overlap_bitmap = data + offset;
	}

	/* Succeeded: the streams are open. */
	*glyph_count = count;
	*index_format = format;
	return 0;
}

/*
 * Rebuilds the glyf table from its seven streams, a glyph after another, and
 * records where each glyph starts (for loca) and its lowest point on the x axis
 * (for hmtx).  Every glyph is padded to four bytes.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.1 "Transformed glyf table format".
 */
static int
woff2_rebuild_glyf(
	struct woff2_job *job,
	struct woff2_table *table)
{
	struct woff2_glyf_streams streams;
	struct woff2_table *maxp;
	size_t glyf_start;
	size_t glyph_start;
	uint32_t glyph;
	uint32_t maxp_glyph_count;
	int32_t contour_count;
	int overlap;
	int has_box;
	int error;

	/* Opens the streams of the table. */
	error = woff2_open_glyf(job->stream + table->stream_place, (size_t)table->stream_length, &streams, &job->glyph_count, &job->index_format);
	if (error != 0)
		return error;

	/* The glyph count must be the one the maxp table says. */
	maxp = woff2_find_table(job, WOFF2_TAG_MAXP);
	if (maxp != NULL && maxp->stream_length >= 6U) {
		maxp_glyph_count = woff2_get16(job->stream + maxp->stream_place + 4U);
		if (maxp_glyph_count != job->glyph_count)
			return EINVAL;
	}

	/* Makes the lists the loca and hmtx tables are written from. */
	job->glyph_offsets = (uint32_t *)calloc((size_t)job->glyph_count + 1U, sizeof(uint32_t));
	if (job->glyph_offsets == NULL)
		return ENOMEM;
	job->x_min = (int16_t *)calloc((size_t)job->glyph_count + 1U, sizeof(int16_t));
	if (job->x_min == NULL)
		return ENOMEM;

	/* Rebuilds each glyph. */
	glyf_start = job->output.length;
	for (glyph = 0;
	     glyph < job->glyph_count;
	     glyph++) {
		glyph_start = job->output.length - glyf_start;
		if ((size_t)(uint32_t)glyph_start != glyph_start)
			return EINVAL;
		job->glyph_offsets[glyph] = (uint32_t)glyph_start;

		/* The number of contours says what kind of glyph it is: none is an empty glyph. */
		error = woff2_read_s16(&streams.contour_counts, &contour_count);
		if (error != 0)
			return error;
		has_box = woff2_bit(streams.box_bitmap, glyph);
		overlap = 0;
		if (streams.overlap_bitmap != NULL)
			overlap = woff2_bit(streams.overlap_bitmap, glyph);

		/* An empty glyph has no bytes and no box; a positive count is a simple glyph and -1 a composite one. */
		if (contour_count == 0) {
			if (has_box)
				return EINVAL;
			job->x_min[glyph] = 0;
		} else if (contour_count > 0) {
			error = woff2_rebuild_simple_glyph(job, &streams, has_box, overlap, (uint32_t)contour_count, &job->x_min[glyph]);
			if (error != 0)
				return error;
		} else if (contour_count == -1) {
			error = woff2_rebuild_composite_glyph(job, &streams, has_box, &job->x_min[glyph]);
			if (error != 0)
				return error;
		} else {
			return EINVAL;
		}

		/* The next glyph starts on four bytes. */
		error = woff2_output_pad(&job->output);
		if (error != 0)
			return error;
	}

	/* The end of the last glyph closes the index. */
	glyph_start = job->output.length - glyf_start;
	if ((size_t)(uint32_t)glyph_start != glyph_start)
		return EINVAL;
	job->glyph_offsets[job->glyph_count] = (uint32_t)glyph_start;

	/* The short index holds half of each offset in 16 bits. */
	if (job->index_format == 0U && job->glyph_offsets[job->glyph_count] > 0x1FFFEU)
		return EINVAL;

	/* Succeeded: the glyf table is written. */
	return 0;
}

/*
 * Rebuilds a glyph with contours: the points are read from the streams (a
 * triplet encoding with a flag byte), then written as TrueType does, with the
 * flags that repeat, and the coordinates as bytes where they are small.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.1 "Transformed glyf table format".
 */
static int
woff2_rebuild_simple_glyph(
	struct woff2_job *job,
	struct woff2_glyf_streams *streams,
	int has_box,
	int overlap,
	uint32_t contour_count,
	int16_t *x_min)
{
	struct woff2_point *grown_points;
	struct woff2_point *point;
	uint32_t *grown_ends;
	const unsigned char *flags;
	const unsigned char *instructions;
	unsigned char *out;
	uint32_t point_count;
	uint32_t contour_points;
	uint32_t contour;
	uint32_t index;
	uint32_t run;
	uint32_t run_start;
	uint32_t run_end;
	uint32_t instruction_length;
	int32_t box[4];
	int32_t x;
	int32_t y;
	int32_t dx;
	int32_t dy;
	size_t flag_bytes;
	size_t x_bytes;
	size_t y_bytes;
	size_t worst;
	size_t place;
	size_t x_place;
	size_t y_place;
	int error;

	/* Makes room for the end point of every contour. */
	if ((size_t)contour_count > job->end_capacity) {
		grown_ends = (uint32_t *)realloc(job->end_points, (size_t)contour_count * sizeof(uint32_t));
		if (grown_ends == NULL)
			return ENOMEM;
		job->end_points = grown_ends;
		job->end_capacity = (size_t)contour_count;
	}

	/* Reads how many points each contour has; the end point of a contour is the number of points up to it, less one. */
	point_count = 0;
	for (contour = 0;
	     contour < contour_count;
	     contour++) {
		error = woff2_read_255(&streams->point_counts, &contour_points);
		if (error != 0)
			return error;
		if (contour_points == 0U)
			return EINVAL;
		if (contour_points > 65535U - point_count)
			return EINVAL;
		point_count += contour_points;
		job->end_points[contour] = point_count - 1U;
	}

	/* Makes room for the points. */
	if ((size_t)point_count > job->point_capacity) {
		grown_points = (struct woff2_point *)realloc(job->points, (size_t)point_count * sizeof(struct woff2_point));
		if (grown_points == NULL)
			return ENOMEM;
		job->points = grown_points;
		job->point_capacity = (size_t)point_count;
	}

	/*
	 * Reads the flag bytes, then the step each flag says how to read; the points are the sums of the steps.
	 * Each point's TrueType flag, the bytes the flags and the coordinates take, and the extent of the points
	 * are worked out on the way.
	 */
	error = woff2_read_bytes(&streams->point_flags, (size_t)point_count, &flags);
	if (error != 0)
		return error;
	x = 0;
	y = 0;
	box[0] = 32767;
	box[1] = 32767;
	box[2] = -32768;
	box[3] = -32768;
	flag_bytes = 0;
	x_bytes = 0;
	y_bytes = 0;
	run_start = 0;
	for (index = 0;
	     index < point_count;
	     index++) {
		error = woff2_read_point_deltas(&streams->glyph_data, (unsigned)(flags[index] & 0x7FU), &dx, &dy);
		if (error != 0)
			return error;

		/* A point outside the range of 16 bits cannot be a coordinate of a glyph, and a step outside it cannot be written. */
		x += dx;
		y += dy;
		if (x < -32768 || x > 32767 ||
		    y < -32768 || y > 32767)
			return EINVAL;
		if (dx < -32768 || dx > 32767 ||
		    dy < -32768 || dy > 32767)
			return EINVAL;

		/* The extent of the points is the bounding box when the stream does not give one. */
		if (!has_box) {
			if (x < box[0])
				box[0] = x;
			if (y < box[1])
				box[1] = y;
			if (x > box[2])
				box[2] = x;
			if (y > box[3])
				box[3] = y;
		}

		/* The point's step and flag, and the bytes its coordinates take. */
		point = &job->points[index];
		point->dx = dx;
		point->dy = dy;
		point->on_curve = (unsigned char)((flags[index] & 0x80U) == 0U);
		point->flag = woff2_point_flag(point, (index == 0U && overlap));
		x_bytes += woff2_coordinate_size(dx);
		y_bytes += woff2_coordinate_size(dy);

		/* A flag equal to its run's joins it (up to 256 flags, written as a flag and a count); another starts a run. */
		if (index > 0U &&
		    point->flag == job->points[run_start].flag &&
		    job->points[run_start].run < 256U) {
			job->points[run_start].run++;
			if (job->points[run_start].run == 2U)
				flag_bytes++;
		} else {
			run_start = index;
			point->run = 1;
			flag_bytes++;
		}
	}

	/* The instructions: how many (in the glyph stream) and which (in their own stream). */
	error = woff2_read_255(&streams->glyph_data, &instruction_length);
	if (error != 0)
		return error;
	error = woff2_read_bytes(&streams->instructions, (size_t)instruction_length, &instructions);
	if (error != 0)
		return error;

	/* The bounding box given in the stream. */
	if (has_box) {
		for (index = 0;
		     index < 4U;
		     index++) {
			error = woff2_read_s16(&streams->boxes, &box[index]);
			if (error != 0)
				return error;
		}
	}
	*x_min = (int16_t)box[0];

	/* Makes room for the whole glyph: its header, end points, instructions, flags and coordinates, and the padding. */
	worst = 10U + (size_t)contour_count * 2U + 2U + (size_t)instruction_length + flag_bytes + x_bytes + y_bytes + 3U;
	error = woff2_output_reserve(&job->output, worst);
	if (error != 0)
		return error;
	out = job->output.data + job->output.length;

	/* The glyph header: the number of contours and the bounding box. */
	woff2_put16(out, contour_count);
	woff2_put16(out + 2, (uint32_t)(uint16_t)box[0]);
	woff2_put16(out + 4, (uint32_t)(uint16_t)box[1]);
	woff2_put16(out + 6, (uint32_t)(uint16_t)box[2]);
	woff2_put16(out + 8, (uint32_t)(uint16_t)box[3]);
	place = 10U;

	/* The end point of every contour. */
	for (contour = 0;
	     contour < contour_count;
	     contour++) {
		woff2_put16(out + place, job->end_points[contour]);
		place += 2U;
	}

	/* The instructions. */
	woff2_put16(out + place, instruction_length);
	place += 2U;
	if (instruction_length != 0U)
		memcpy(out + place, instructions, (size_t)instruction_length);
	place += (size_t)instruction_length;

	/*
	 * Writes the flags, a run of equal flags as the flag with the repeat bit and the number of repeats, and
	 * the x and the y coordinates of the run's points, each as the step from the point before.
	 */
	x_place = place + flag_bytes;
	y_place = x_place + x_bytes;
	index = 0;
	while (index < point_count) {
		run = job->points[index].run;
		if (run > 1U) {
			out[place] = (unsigned char)(job->points[index].flag | 0x08U);
			out[place + 1U] = (unsigned char)(run - 1U);
			place += 2U;
		} else {
			out[place] = job->points[index].flag;
			place += 1U;
		}
		run_end = index + run;
		for (;
		     index < run_end;
		     index++) {
			x_place += woff2_write_coordinate(out + x_place, job->points[index].dx);
			y_place += woff2_write_coordinate(out + y_place, job->points[index].dy);
		}
	}

	/* Succeeded: the glyph is written, and the y coordinates end where it ends. */
	job->output.length += y_place;
	return 0;
}

/*
 * Rebuilds a glyph that is made of other glyphs: its header (a box is
 * required), the components copied as they are, and the instructions when a
 * component says there are some.
 *
 * Procedure referenced: W3C Recommendation "WOFF File Format 2.0", 08 August
 * 2024, section 5.1 "Transformed glyf table format".
 */
static int
woff2_rebuild_composite_glyph(
	struct woff2_job *job,
	struct woff2_glyf_streams *streams,
	int has_box,
	int16_t *x_min)
{
	const unsigned char *components;
	const unsigned char *skipped;
	const unsigned char *instructions;
	unsigned char *out;
	uint32_t component_flags;
	uint32_t ignored;
	uint32_t instruction_length;
	int32_t box[4];
	size_t start;
	size_t component_length;
	size_t extra;
	int has_instructions;
	int index;
	int error;

	/* A composite glyph always has its box given. */
	if (!has_box)
		return EINVAL;
	for (index = 0;
	     index < 4;
	     index++) {
		error = woff2_read_s16(&streams->boxes, &box[index]);
		if (error != 0)
			return error;
	}
	*x_min = (int16_t)box[0];

	/* Reads the components: flags, glyph number, the placement (words or bytes) and the optional scale. */
	start = streams->composites.place;
	has_instructions = 0;
	for (;;) {
		error = woff2_read16(&streams->composites, &component_flags);
		if (error != 0)
			return error;
		error = woff2_read16(&streams->composites, &ignored);
		if (error != 0)
			return error;
		if ((component_flags & WOFF2_COMPONENT_WORDS) != 0U)
			extra = 4U;
		else
			extra = 2U;
		error = woff2_read_bytes(&streams->composites, extra, &skipped);
		if (error != 0)
			return error;
		if ((component_flags & WOFF2_COMPONENT_SCALE) != 0U)
			extra = 2U;
		else if ((component_flags & WOFF2_COMPONENT_XY_SCALE) != 0U)
			extra = 4U;
		else if ((component_flags & WOFF2_COMPONENT_MATRIX) != 0U)
			extra = 8U;
		else
			extra = 0U;
		error = woff2_read_bytes(&streams->composites, extra, &skipped);
		if (error != 0)
			return error;
		if ((component_flags & WOFF2_COMPONENT_INSTRUCTIONS) != 0U)
			has_instructions = 1;

		/* The last component has no more-components bit. */
		if ((component_flags & WOFF2_COMPONENT_MORE) == 0U)
			break;
	}
	components = streams->composites.data + start;
	component_length = streams->composites.place - start;

	/* The instructions are there when a component said so. */
	instruction_length = 0;
	instructions = NULL;
	if (has_instructions) {
		error = woff2_read_255(&streams->glyph_data, &instruction_length);
		if (error != 0)
			return error;
		error = woff2_read_bytes(&streams->instructions, (size_t)instruction_length, &instructions);
		if (error != 0)
			return error;
	}

	/* Makes room for the glyph and the padding. */
	error = woff2_output_reserve(&job->output, 10U + component_length + 2U + (size_t)instruction_length + 3U);
	if (error != 0)
		return error;
	out = job->output.data + job->output.length;

	/* The header: -1 contours says it is a composite glyph, and the bounding box. */
	woff2_put16(out, 0xFFFFU);
	for (index = 0;
	     index < 4;
	     index++)
		woff2_put16(out + 2 + index * 2, (uint32_t)(uint16_t)box[index]);

	/* The components. */
	memcpy(out + 10, components, component_length);
	job->output.length += 10U + component_length;

	/* The instructions after them. */
	if (has_instructions) {
		out = job->output.data + job->output.length;
		woff2_put16(out, instruction_length);
		if (instruction_length != 0U)
			memcpy(out + 2, instructions, (size_t)instruction_length);
		job->output.length += 2U + (size_t)instruction_length;
	}

	/* Succeeded: the glyph is written. */
	return 0;
}

/* Reads one point's step in the format its flag names; a failed read changes neither the reader nor the step. */
static int
woff2_read_point_deltas(
	struct woff2_reader *glyph_data,
	unsigned flag,
	int32_t *dx,
	int32_t *dy)
{
	const struct woff2_point_format *format;
	const unsigned char *bytes;
	size_t count;
	size_t index;
	uint32_t packed;
	uint32_t x_field;
	uint32_t y_field;
	int error;

	/* Finds the format; the bit above the low seven only says whether the point is on the curve. */
	format = &woff2_point_formats[flag & 0x7FU];

	/* Takes the coordinate bytes from the glyph stream; the flag byte the format counts came from its own stream. */
	count = (size_t)format->triplet_bytes - 1U;
	error = woff2_read_bytes(glyph_data, count, &bytes);
	if (error != 0)
		return error;

	/* Joins the one to four bytes into one number, the first byte highest. */
	packed = 0;
	for (index = 0; index < count; index++)
		packed = (packed << 8) | bytes[index];

	/* Parts the number into the X field and the Y field below it. */
	x_field = packed >> format->y_bits;
	y_field = packed & (((uint32_t)1 << format->y_bits) - 1U);

	/* Turns the fields into signed steps; a field and its increment together stay below 65536. */
	*dx = format->x_sign * (int32_t)(x_field + format->x_add);
	*dy = format->y_sign * (int32_t)(y_field + format->y_add);

	/* Succeeded: *dx and *dy hold the step. */
	return 0;
}

/* Tells how many bytes a step takes in a TrueType glyph: none when it is zero, one up to 255 and two otherwise. */
static size_t
woff2_coordinate_size(
	int32_t delta)
{
	/* A zero step is not written; the flag says it repeats the point before. */
	if (delta == 0)
		return 0U;

	/* A step of up to 255 takes a byte, the flag keeping its sign. */
	if (delta >= -255 && delta <= 255)
		return 1U;

	/* A larger step takes a signed 16-bit number. */
	return 2U;
}

/*
 * Works out the TrueType flag of a point: on the curve, the steps' short and same
 * bits (a zero step is "same", a step of up to 255 is "short" with the "same" bit
 * giving its sign), and the overlap bit for the first point of a glyph that has
 * overlapping contours.
 *
 * Values referenced: OpenType specification 1.9.1, "glyf - Glyf data table"
 * (Simple Glyph flags).
 */
static unsigned char
woff2_point_flag(
	const struct woff2_point *point,
	int first_with_overlap)
{
	unsigned flag;

	/* On the curve. */
	flag = 0;
	if (point->on_curve)
		flag |= 0x01U;

	/* The overlap bit of the first point. */
	if (first_with_overlap)
		flag |= 0x40U;

	/* The x step: bit 0x02 says one byte, and bit 0x10 is its sign or, with no bytes, that x is the same. */
	if (point->dx == 0) {
		flag |= 0x10U;
	} else if (point->dx >= -255 && point->dx <= 255) {
		flag |= 0x02U;
		if (point->dx > 0)
			flag |= 0x10U;
	}

	/* The y step the same way with 0x04 and 0x20. */
	if (point->dy == 0) {
		flag |= 0x20U;
	} else if (point->dy >= -255 && point->dy <= 255) {
		flag |= 0x04U;
		if (point->dy > 0)
			flag |= 0x20U;
	}

	/* The flag. */
	return (unsigned char)flag;
}

/* Writes a step as the flag said it would be: nothing, a byte of its size, or a signed 16-bit number; tells how many bytes. */
static size_t
woff2_write_coordinate(
	unsigned char *out,
	int32_t delta)
{
	int32_t magnitude;

	/* A zero step takes no byte. */
	if (delta == 0)
		return 0U;

	/* A small step is the byte of its size. */
	if (delta >= -255 && delta <= 255) {
		magnitude = delta;
		if (magnitude < 0)
			magnitude = -magnitude;
		out[0] = (unsigned char)magnitude;
		return 1U;
	}

	/* A large step is a signed 16-bit number. */
	woff2_put16(out, (uint32_t)(uint16_t)delta);
	return 2U;
}

/*
 * Writes the sfnt's header and its table records, now that the tables'
 * places and checksums are known, and the checksum adjustment of head that makes
 * the checksum of the whole file the constant of the format.  Then it puts the
 * zero byte after the sfnt and gives back the memory the estimate over-allocated.
 */
static int
woff2_finish(
	struct woff2_job *job)
{
	struct woff2_table *table;
	struct woff2_table *head;
	unsigned char *out;
	unsigned char *shrunk;
	uint32_t selector;
	uint32_t range;
	uint32_t sum;
	uint32_t index;
	int error;

	/* The header: the flavor, the number of tables and the fields of a binary search over them. */
	out = job->output.data;
	selector = 0;
	while ((2UL << selector) <= (unsigned long)job->table_count)
		selector++;
	range = (1U << selector) * WOFF2_SFNT_RECORD;
	woff2_put32(out, job->flavor);
	woff2_put16(out + 4, job->table_count);
	woff2_put16(out + 6, range);
	woff2_put16(out + 8, selector);
	woff2_put16(out + 10, job->table_count * WOFF2_SFNT_RECORD - range);

	/* A record for every table: its tag, its checksum, where it starts and how long it is. */
	for (index = 0;
	     index < job->table_count;
	     index++) {
		table = &job->tables[index];
		woff2_put32(out + WOFF2_SFNT_HEADER + (size_t)index * WOFF2_SFNT_RECORD, table->tag);
		woff2_put32(out + WOFF2_SFNT_HEADER + (size_t)index * WOFF2_SFNT_RECORD + 4U, table->checksum);
		woff2_put32(out + WOFF2_SFNT_HEADER + (size_t)index * WOFF2_SFNT_RECORD + 8U, (uint32_t)table->out_place);
		woff2_put32(out + WOFF2_SFNT_HEADER + (size_t)index * WOFF2_SFNT_RECORD + 12U, (uint32_t)table->out_length);
	}

	/* The checksum of the file is that of the header and the records and of every table (head's adjustment is zero so far). */
	sum = woff2_checksum(out, WOFF2_SFNT_HEADER + (size_t)job->table_count * WOFF2_SFNT_RECORD);
	for (index = 0;
	     index < job->table_count;
	     index++)
		sum += job->tables[index].checksum;

	/* The adjustment that makes the checksum of the whole file the constant of the format. */
	head = woff2_find_table(job, WOFF2_TAG_HEAD);
	if (head != NULL && head->out_length >= WOFF2_HEAD_ADJUSTMENT_END)
		woff2_put32(out + head->out_place + 8U, WOFF2_CHECKSUM_MAGIC - sum);

	/* The zero byte after the sfnt, for a caller that takes the sfnt as a string of bytes with room after it. */
	error = woff2_output_reserve(&job->output, 1U);
	if (error != 0)
		return error;
	job->output.data[job->output.length] = 0;

	/* Gives back the memory the estimate took and the sfnt did not need; keeping the larger block is no failure. */
	if (job->output.capacity > job->output.length + 1U) {
		shrunk = (unsigned char *)realloc(job->output.data, job->output.length + 1U);
		if (shrunk != NULL) {
			job->output.data = shrunk;
			job->output.capacity = job->output.length + 1U;
		}
	}

	/* Succeeded: the sfnt is whole. */
	return 0;
}
