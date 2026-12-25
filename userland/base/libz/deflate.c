/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * deflate: the compression of libz (libpdf compresses the images and
 * the content it writes with it, and gzip the files).  A deflate stream
 * (RFC 1951) in a zlib wrapper (RFC 1950, its Adler-32 last) or raw: LZ77
 * over a 32 KB window (hash chains of three bytes, a lazy match), each block
 * written stored, with the fixed Huffman codes or with dynamic ones,
 * whichever is the shortest.
 *
 * It is written to be read, not to be fast, and it
 * compresses as the input comes, in memory that does not depend on the size
 * of the stream: everything it needs is allocated when the stream is set up
 * (the window of the input, the hash chains, the symbols of a block and the
 * output of a block waiting to be handed out; about 0.5 MiB), and deflate()
 * itself allocates nothing.
 *
 * The stream is compressed block after block.  A block ends when it holds
 * DEFLATE_BLOCK_SYMBOLS symbols, when it covers DEFLATE_BLOCK_BYTES bytes of
 * input, or when the caller asks for a flush; every block but the last of a
 * stream or one ended by a flush therefore covers at least 16384 bytes,
 * which is what compressBound counts on.  A block is only made when the
 * output of the one before it has been handed out, so the caller's room for
 * output is the only thing that makes deflate() wait.  The input waits in
 * the window, which slides over the stream in steps of the window's size;
 * symbols are made only while DEFLATE_AHEAD_NEEDED bytes of input are ahead of
 * the position (enough for a longest match, a longest match one byte on, and
 * hashing the last bytes of a match) unless a flush asks for everything taken
 * so far to be written.
 *
 * Z_SYNC_FLUSH writes the block of the symbols so far and an empty stored
 * block (the bytes 00 00 ff ff after the byte boundary); Z_FULL_FLUSH also
 * forgets the window, so that the data after it can be read from there on
 * its own.  Z_PARTIAL_FLUSH, Z_BLOCK and Z_TREES are taken as Z_SYNC_FLUSH.
 */

#include <zlib/zlib.h>

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The window, the longest and shortest match, and the hash's size.  The hash
 * has 15 bits so that there are as many chain heads as the window has
 * positions.
 */
#define DEFLATE_WINDOW		32768U
#define DEFLATE_COPY_LONGEST	258U
#define DEFLATE_COPY_SHORTEST	3U
#define DEFLATE_BUCKET_WIDTH	15U
#define DEFLATE_BUCKETS		(1U << DEFLATE_BUCKET_WIDTH)

/*
 * The symbols of one block, the literal/length and distance alphabets, and the
 * code-length alphabet.  16384 symbols: enough that a dynamic block's
 * description, about 100 bytes, is well under 1% of the block, few enough that
 * the codes still follow a change in the data; compressBound counts on it.
 */
#define DEFLATE_BLOCK_SYMBOLS	16384U
#define DEFLATE_LITERALS	286U
#define DEFLATE_DISTANCES	30U
#define DEFLATE_LENGTH_CODES	19U

/* The longest code of the two alphabets, and of the code-length alphabet. */
#define DEFLATE_CODE_MAX	15U
#define DEFLATE_LENGTH_CODE_MAX	7U

/* The most bytes one stored block holds. */
#define DEFLATE_VERBATIM_LIMIT	65535U

/* No position in the hash chains. */
#define DEFLATE_NONE		0xffffffffU

/*
 * The input a block covers at the most (a block is ended at the first symbol
 * that reaches it, so it may be 257 bytes more).  A build may set it to
 * another size of at least 32768; a block of 16384 symbols covers 4227072
 * bytes at the most, and from 4227073 on only the symbols end a block.
 */
#ifndef DEFLATE_BLOCK_BYTES
#define DEFLATE_BLOCK_BYTES	65535U
#endif

#if DEFLATE_BLOCK_BYTES < 32768U
#error "DEFLATE_BLOCK_BYTES must be at least the size of the window"
#endif

/*
 * The bytes of input that must lie ahead of a position before a symbol is made
 * there, unless a flush asks for the rest, so that the symbol does not depend on
 * how the input was split.  From the position the loop reads at most: a match
 * there, DEFLATE_COPY_LONGEST bytes; a match one byte on (the lazy one),
 * 1 + DEFLATE_COPY_LONGEST; and the hashing of the last byte of a longest match
 * into its chain, DEFLATE_COPY_LONGEST - 1 + DEFLATE_COPY_SHORTEST.  As long as
 * DEFLATE_COPY_SHORTEST is at least 2 the last is the largest and covers the
 * others.
 */
#define DEFLATE_AHEAD_NEEDED	(DEFLATE_COPY_LONGEST + DEFLATE_COPY_SHORTEST - 1U)

/*
 * The size of the window of the input: the 32 KB the matches look back, the
 * bytes of the block being made, and the lookahead, in whole windows (the
 * window slides by whole windows, which keeps the hash chains' slots in
 * place).
 */
#define DEFLATE_BUFFER		(((DEFLATE_WINDOW + DEFLATE_BLOCK_BYTES + 2U * DEFLATE_AHEAD_NEEDED + DEFLATE_WINDOW - 1U) / DEFLATE_WINDOW) * DEFLATE_WINDOW)

/*
 * The room for what one step puts out: a block stored (its bytes and, for
 * each piece of 65535, five bytes and a padding byte), the empty stored block
 * of a flush, the padding and the Adler-32.
 */
#define DEFLATE_PENDING		(DEFLATE_BLOCK_BYTES + DEFLATE_COPY_LONGEST + 6U * (DEFLATE_BLOCK_BYTES / DEFLATE_VERBATIM_LIMIT + 4U) + 64U)

/* How far a stream is: its header not written, running, or its last block and trailer written. */
#define DEFLATE_STAGE_OPENING	0
#define DEFLATE_STAGE_BODY	1
#define DEFLATE_STAGE_CLOSED	2

/* How deflate_work ends: everything possible done, or the caller's room for output is full. */
#define DEFLATE_WORK_DONE	0
#define DEFLATE_WORK_ROOM	1

/*
 * One symbol of a block: a literal (distance 0, value the byte) or a match
 * (value its length, distance its distance).
 */
struct deflate_symbol {
	unsigned short value;
	unsigned short distance;
};

/*
 * The output being made: the bytes written so far (in a buffer of a fixed
 * size, which a block never overflows), and the bits written, least
 * significant first, that do not yet fill a byte.  failed is set if a byte
 * did not fit.
 */
struct deflate_bits {
	unsigned char *data;
	size_t length;
	size_t capacity;
	uint32_t buffer;
	unsigned count;
	int failed;
};

/*
 * The state of one stream.  window holds the input from the position the
 * hash chains and unwritten_from are counted from; fill bytes of it are in
 * use, the symbols are made up to position, and unwritten_from is where the
 * block being made begins.  count symbols of the block are in symbols.  The
 * output waits in bits.data, of which pending_given bytes have been handed
 * out.  input_adler is the Adler-32 of the input taken, flush_done the flush
 * whose marker is the last thing written with no input taken since (0 if
 * none).  room_filled tells that the last call returned Z_OK with no room
 * left, so the caller may ask once more whether output is left.  latest_of_hash
 * holds for each hash of 3 bytes the position last recorded with it.
 * older_same_hash holds for each position, modulo the window size, the
 * position before it with the same hash.  DEFLATE_NONE stands for no
 * position in both.
 */
struct deflate_compressor {
	int zlib_framed;
	int level;
	int stream_stage;
	int flush_done;
	int room_filled;
	unsigned probe_limit;
	uLong input_adler;
	struct deflate_bits bits;
	size_t pending_given;
	unsigned char *window;
	size_t fill;
	size_t position;
	size_t unwritten_from;
	size_t count;
	uint32_t *latest_of_hash;
	uint32_t *older_same_hash;
	struct deflate_symbol *symbols;
};

/* A Huffman code: each symbol's length and its code (bits reversed, ready to write). */
struct deflate_code {
	unsigned char lengths[DEFLATE_LITERALS + 2U];
	unsigned short codes[DEFLATE_LITERALS + 2U];
};

/* The base lengths and their extra bits of the length codes 257 to 285 (RFC 1951, 3.2.5). */
static const unsigned short deflate_shortest_of_length_code[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const unsigned char deflate_suffix_width_of_length_code[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};

/* The base distances and their extra bits of the distance codes 0 to 29 (RFC 1951, 3.2.5). */
static const unsigned short deflate_nearest_of_distance_code[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
	6145, 8193, 12289, 16385, 24577
};
static const unsigned char deflate_suffix_width_of_distance_code[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

/* The order the code-length code's lengths are written in (RFC 1951, 3.2.7). */
static const unsigned char deflate_length_order[DEFLATE_LENGTH_CODES] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

/*
 * The fixed literal/length code (RFC 1951, 3.2.6): lengths of 8 bits for 0 to
 * 143, 9 for 144 to 255, 7 for 256 to 279 and 8 for 280 to 287, and the codes
 * 3.2.2 assigns to them, the bits of each reversed, which is the order
 * deflate_put writes them in.  Constant, so that streams in several threads
 * can share it.
 */
static const struct deflate_code deflate_fixed_literals = {
	{
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
		9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
		9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
		9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
		9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
		9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 7, 7, 7, 7, 7, 7, 7, 7,
		7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8
	},
	{
		0x00c, 0x08c, 0x04c, 0x0cc, 0x02c, 0x0ac, 0x06c, 0x0ec, 0x01c, 0x09c, 0x05c, 0x0dc,
		0x03c, 0x0bc, 0x07c, 0x0fc, 0x002, 0x082, 0x042, 0x0c2, 0x022, 0x0a2, 0x062, 0x0e2,
		0x012, 0x092, 0x052, 0x0d2, 0x032, 0x0b2, 0x072, 0x0f2, 0x00a, 0x08a, 0x04a, 0x0ca,
		0x02a, 0x0aa, 0x06a, 0x0ea, 0x01a, 0x09a, 0x05a, 0x0da, 0x03a, 0x0ba, 0x07a, 0x0fa,
		0x006, 0x086, 0x046, 0x0c6, 0x026, 0x0a6, 0x066, 0x0e6, 0x016, 0x096, 0x056, 0x0d6,
		0x036, 0x0b6, 0x076, 0x0f6, 0x00e, 0x08e, 0x04e, 0x0ce, 0x02e, 0x0ae, 0x06e, 0x0ee,
		0x01e, 0x09e, 0x05e, 0x0de, 0x03e, 0x0be, 0x07e, 0x0fe, 0x001, 0x081, 0x041, 0x0c1,
		0x021, 0x0a1, 0x061, 0x0e1, 0x011, 0x091, 0x051, 0x0d1, 0x031, 0x0b1, 0x071, 0x0f1,
		0x009, 0x089, 0x049, 0x0c9, 0x029, 0x0a9, 0x069, 0x0e9, 0x019, 0x099, 0x059, 0x0d9,
		0x039, 0x0b9, 0x079, 0x0f9, 0x005, 0x085, 0x045, 0x0c5, 0x025, 0x0a5, 0x065, 0x0e5,
		0x015, 0x095, 0x055, 0x0d5, 0x035, 0x0b5, 0x075, 0x0f5, 0x00d, 0x08d, 0x04d, 0x0cd,
		0x02d, 0x0ad, 0x06d, 0x0ed, 0x01d, 0x09d, 0x05d, 0x0dd, 0x03d, 0x0bd, 0x07d, 0x0fd,
		0x013, 0x113, 0x093, 0x193, 0x053, 0x153, 0x0d3, 0x1d3, 0x033, 0x133, 0x0b3, 0x1b3,
		0x073, 0x173, 0x0f3, 0x1f3, 0x00b, 0x10b, 0x08b, 0x18b, 0x04b, 0x14b, 0x0cb, 0x1cb,
		0x02b, 0x12b, 0x0ab, 0x1ab, 0x06b, 0x16b, 0x0eb, 0x1eb, 0x01b, 0x11b, 0x09b, 0x19b,
		0x05b, 0x15b, 0x0db, 0x1db, 0x03b, 0x13b, 0x0bb, 0x1bb, 0x07b, 0x17b, 0x0fb, 0x1fb,
		0x007, 0x107, 0x087, 0x187, 0x047, 0x147, 0x0c7, 0x1c7, 0x027, 0x127, 0x0a7, 0x1a7,
		0x067, 0x167, 0x0e7, 0x1e7, 0x017, 0x117, 0x097, 0x197, 0x057, 0x157, 0x0d7, 0x1d7,
		0x037, 0x137, 0x0b7, 0x1b7, 0x077, 0x177, 0x0f7, 0x1f7, 0x00f, 0x10f, 0x08f, 0x18f,
		0x04f, 0x14f, 0x0cf, 0x1cf, 0x02f, 0x12f, 0x0af, 0x1af, 0x06f, 0x16f, 0x0ef, 0x1ef,
		0x01f, 0x11f, 0x09f, 0x19f, 0x05f, 0x15f, 0x0df, 0x1df, 0x03f, 0x13f, 0x0bf, 0x1bf,
		0x07f, 0x17f, 0x0ff, 0x1ff, 0x000, 0x040, 0x020, 0x060, 0x010, 0x050, 0x030, 0x070,
		0x008, 0x048, 0x028, 0x068, 0x018, 0x058, 0x038, 0x078, 0x004, 0x044, 0x024, 0x064,
		0x014, 0x054, 0x034, 0x074, 0x003, 0x083, 0x043, 0x0c3, 0x023, 0x0a3, 0x063, 0x0e3
	}
};

/*
 * The fixed distance code (RFC 1951, 3.2.6): 5 bits for each of the codes 0 to
 * 29, the codes in symbol order, their bits reversed likewise.
 */
static const struct deflate_code deflate_fixed_distances = {
	{
		5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5
	},
	{
		0x00, 0x10, 0x08, 0x18, 0x04, 0x14, 0x0c, 0x1c, 0x02, 0x12,
		0x0a, 0x1a, 0x06, 0x16, 0x0e, 0x1e, 0x01, 0x11, 0x09, 0x19,
		0x05, 0x15, 0x0d, 0x1d, 0x03, 0x13, 0x0b, 0x1b, 0x07, 0x17
	}
};

static int deflate_setup(z_streamp strm, int level, int windowBits);
static void deflate_release(struct deflate_compressor *state);
static void deflate_header(struct deflate_compressor *state);
static unsigned deflate_hash(const unsigned char *bytes);
static void deflate_give(z_streamp strm, struct deflate_compressor *state);
static void deflate_take(z_streamp strm, struct deflate_compressor *state);
static int deflate_work(z_streamp strm, struct deflate_compressor *state, int flush);
static int deflate_run(struct deflate_compressor *state, int drain, int last_ok, int *emitted);
static int deflate_run_stored(struct deflate_compressor *state, int last_ok, int *emitted);
static int deflate_emit(struct deflate_compressor *state, int last);
static int deflate_flush(struct deflate_compressor *state, int flush);
static int deflate_slide(struct deflate_compressor *state);
static int deflate_block(struct deflate_bits *bits, const unsigned char *data, size_t start, size_t end, const struct deflate_symbol *symbols, size_t count, int last);
static void deflate_put_verbatim(struct deflate_bits *bits, const unsigned char *data, size_t start, size_t end, int last);
static size_t deflate_symbols_cost(const struct deflate_symbol *symbols, size_t count, const struct deflate_code *literals, const struct deflate_code *distances);
static void deflate_write_symbols(struct deflate_bits *bits, const struct deflate_symbol *symbols, size_t count, const struct deflate_code *literals, const struct deflate_code *distances);
static void deflate_lengths(const unsigned long *frequencies, unsigned count, unsigned limit, unsigned char *lengths);
static void deflate_canonical(struct deflate_code *code, unsigned count);
static unsigned deflate_length_code(unsigned length);
static unsigned deflate_distance_code(unsigned distance);
static void deflate_put(struct deflate_bits *bits, uint32_t value, unsigned count);
static void deflate_pad_to_byte(struct deflate_bits *bits);
static void deflate_byte(struct deflate_bits *bits, unsigned char byte);

/*
 * Sets a stream up for compression with a zlib wrapper.
 */
int
deflateInit_(
	z_streamp strm,
	int level,
	const char *version,
	int stream_size)
{
	/* The default window with its wrapper. */
	return deflateInit2_(strm, level, Z_DEFLATED, MAX_WBITS, 8, Z_DEFAULT_STRATEGY, version, stream_size);
}

/*
 * Sets a stream up for compression: windowBits 8 to 15 for a zlib wrapper,
 * -8 to -15 for raw deflate (the window is always 32 KB; a smaller one is
 * only a stream's promise to its reader, and 32 KB is always good).  All
 * the memory the stream will use is allocated here.
 * Returns Z_OK, Z_STREAM_ERROR, Z_MEM_ERROR or Z_VERSION_ERROR.
 */
int
deflateInit2_(
	z_streamp strm,
	int level,
	int method,
	int windowBits,
	int memLevel,
	int strategy,
	const char *version,
	int stream_size)
{
	/* A caller built against another stream layout, or with no stream. */
	(void)memLevel;
	(void)strategy;
	if (version == NULL || version[0] != ZLIB_VERSION[0] || stream_size != (int)sizeof(z_stream))
		return Z_VERSION_ERROR;
	if (strm == NULL || method != Z_DEFLATED)
		return Z_STREAM_ERROR;

	/* A level from 0 to 9, or the default. */
	if (level == Z_DEFAULT_COMPRESSION)
		level = 6;
	if (level < 0 || level > 9)
		return Z_STREAM_ERROR;

	/* The state. */
	return deflate_setup(strm, level, windowBits);
}

/*
 * Compresses: takes the input in next_in and puts the compressed stream in
 * next_out, as far as avail_in and avail_out allow.  flush says what is
 * written once the input is taken: Z_NO_FLUSH nothing more than what is
 * ready, Z_SYNC_FLUSH and Z_FULL_FLUSH everything so far followed by a
 * marker (see the top of the file), Z_FINISH the end of the stream.
 * Returns Z_STREAM_END once the end of the stream has all been handed out,
 * Z_OK when progress was made (more room for output is wanted when
 * avail_out is 0), Z_BUF_ERROR when nothing could be done (no room for
 * output, or no input and nothing new to flush), Z_STREAM_ERROR for a stream
 * that was not set up, a flush that is not one or input after Z_FINISH.
 * A call that returns Z_OK with avail_out at 0 may have left output waiting;
 * the next call then returns Z_OK even when nothing was left, and writes
 * nothing.
 */
int
deflate(
	z_streamp strm,
	int flush)
{
	struct deflate_compressor *state;
	int was_filled;
	int error;

	/* Refuses calls that cannot be served, changing nothing. */
	if (strm == NULL)
		return Z_STREAM_ERROR;
	if (strm->state == NULL)
		return Z_STREAM_ERROR;
	if (flush < Z_NO_FLUSH || flush > Z_TREES)
		return Z_STREAM_ERROR;
	if (strm->next_out == NULL)
		return Z_STREAM_ERROR;
	if (strm->avail_in > 0 && strm->next_in == NULL)
		return Z_STREAM_ERROR;

	/* The stream that deflateInit2_ set up. */
	state = (struct deflate_compressor *)strm->state;

	/*
	 * Partial, block and trees flushes are written as a sync flush; the four
	 * values left then grow with how much each of them writes.
	 */
	if (flush == Z_PARTIAL_FLUSH ||
	    flush == Z_BLOCK ||
	    flush == Z_TREES)
		flush = Z_SYNC_FLUSH;

	/* After the last block only Z_FINISH and no new input are taken. */
	if (state->stream_stage == DEFLATE_STAGE_CLOSED) {
		if (flush != Z_FINISH)
			return Z_STREAM_ERROR;
		if (strm->avail_in > 0)
			return Z_BUF_ERROR;
	}

	/* A call needs room for output. */
	if (strm->avail_out == 0)
		return Z_BUF_ERROR;

	/* The first call starts the stream, with the header of a zlib stream. */
	if (state->stream_stage == DEFLATE_STAGE_OPENING) {
		if (state->zlib_framed)
			deflate_header(state);
		state->stream_stage = DEFLATE_STAGE_BODY;
	}

	/*
	 * Nothing new: no output waiting, no input, and a flush no stronger than
	 * the one already written.  A call that stopped with output waiting does
	 * not end here, so the same flush again continues it.  The flush of an
	 * earlier call is not kept: what is remembered is the marker written
	 * (flush_done, until new input is taken, so it is not written twice) and
	 * the room used up (room_filled).  When the last byte of the work met the
	 * end of the room, the caller saw only that no room was left, and calling
	 * again is its way to learn that nothing waits: that one call succeeds
	 * and writes nothing.  The record is for this call alone, so it is read
	 * and cleared here.
	 *
	 * Procedure referenced: zlib 1.3.1, zlib.h (the description of deflate)
	 */
	was_filled = state->room_filled;
	state->room_filled = 0;
	if (state->bits.length == 0 &&
	    strm->avail_in == 0 &&
	    flush != Z_FINISH &&
	    flush <= state->flush_done) {
		/* Tells the caller who asks after filling the room that nothing is left. */
		if (was_filled)
			return Z_OK;

		/* Nothing could be done. */
		return Z_BUF_ERROR;
	}

	/* Compresses and hands out as far as the input and the room allow. */
	error = deflate_work(strm, state, flush);
	if (error == Z_STREAM_ERROR)
		return error;

	/* The end of the stream has all been handed out. */
	if (state->stream_stage == DEFLATE_STAGE_CLOSED && state->bits.length == 0)
		return Z_STREAM_END;

	/*
	 * With no room left the caller cannot tell whether output waits, so its
	 * next call is not refused even when nothing does.
	 */
	if (strm->avail_out == 0)
		state->room_filled = 1;

	/* Succeeded: the call made progress. */
	return Z_OK;
}

/*
 * Ends a stream.
 */
int
deflateEnd(
	z_streamp strm)
{
	struct deflate_compressor *state;

	/* A stream that was set up. */
	if (strm == NULL || strm->state == NULL)
		return Z_STREAM_ERROR;
	state = (struct deflate_compressor *)strm->state;

	/* The memory of the stream, then the state. */
	deflate_release(state);
	free(state);
	strm->state = NULL;

	/* Succeeded. */
	return Z_OK;
}

/*
 * Reports the most bytes compress2 may write for sourceLen bytes: stored
 * blocks of the whole, with the wrapper.
 */
uLong
compressBound(
	uLong sourceLen)
{
	/*
	 * Stored pieces: one at least for each block of symbols (a block covers
	 * DEFLATE_BLOCK_SYMBOLS bytes or more, and a block of more than 65535
	 * bytes is two pieces, which one more for each 65535 bytes counts);
	 * each piece's five bytes and the byte its header may pad, the
	 * wrapper's six, and a little more.
	 */
	return sourceLen + (sourceLen / DEFLATE_BLOCK_SYMBOLS + sourceLen / DEFLATE_VERBATIM_LIMIT + 2UL) * 6UL + 6UL + 16UL;
}

/*
 * Compresses a buffer into another with a zlib wrapper at the default
 * level.
 */
int
compress(
	Bytef *dest,
	uLongf *destLen,
	const Bytef *source,
	uLong sourceLen)
{
	/* The default level. */
	return compress2(dest, destLen, source, sourceLen, Z_DEFAULT_COMPRESSION);
}

/*
 * Compresses a buffer into another with a zlib wrapper.  destLen is the
 * room and becomes the length written.  Returns Z_OK, Z_BUF_ERROR when the
 * room is too small, Z_MEM_ERROR, or Z_STREAM_ERROR for a bad level.
 *
 * The caller's lengths are uLong and what a stream has left is uInt, so the
 * input and the room for output are each cut into pieces, and only the side
 * that has used its piece up is given the next one.  The end of the stream is
 * asked for from the time the last piece of input is handed over.  deflate()
 * is called as long as it returns Z_OK, and the total written is reported.
 *
 * Procedure referenced: zlib 1.3.1, compress.c (compress2)
 */
int
compress2(
	Bytef *dest,
	uLongf *destLen,
	const Bytef *source,
	uLong sourceLen,
	int level)
{
	z_stream stream;
	uLong in_left;
	uLong out_left;
	uInt piece;
	int flush;
	int error;

	/* Refuses missing buffers. */
	if (dest == NULL || destLen == NULL || (source == NULL && sourceLen != 0UL))
		return Z_STREAM_ERROR;

	/* Sets up a stream over the two buffers, which are contiguous. */
	memset(&stream, 0, sizeof(stream));
	error = deflateInit2_(&stream, level, Z_DEFLATED, MAX_WBITS, 8, Z_DEFAULT_STRATEGY, ZLIB_VERSION, (int)sizeof(stream));
	if (error != Z_OK)
		return error;
	stream.next_in = source;
	stream.next_out = dest;
	in_left = sourceLen;
	out_left = *destLen;

	/*
	 * The lengths may be beyond what a uInt holds, so they are handed to
	 * deflate() in pieces; the end of the stream is asked for with the last
	 * piece of input.  deflate() gives Z_BUF_ERROR once all the room is used.
	 */
	for (;;) {
		/* The next piece of the input, when the last one is used up. */
		if (stream.avail_in == 0) {
			piece = (uInt)in_left;
			if ((uLong)piece != in_left)
				piece = UINT_MAX;
			stream.avail_in = piece;
			in_left -= piece;
		}

		/* The next piece of the room, when the last one is full. */
		if (stream.avail_out == 0) {
			piece = (uInt)out_left;
			if ((uLong)piece != out_left)
				piece = UINT_MAX;
			stream.avail_out = piece;
			out_left -= piece;
		}

		/* Compresses with both pieces. */
		flush = Z_NO_FLUSH;
		if (in_left == 0)
			flush = Z_FINISH;
		error = deflate(&stream, flush);
		if (error != Z_OK)
			break;
	}

	/* Reports the length written, whatever the outcome, and releases the stream. */
	*destLen = stream.total_out;
	(void)deflateEnd(&stream);

	/* A stream that did not end is the answer of the last call. */
	if (error != Z_STREAM_END)
		return error;

	/* Succeeded: the whole stream is in dest. */
	return Z_OK;
}

/* Makes a stream's state for a level and a wrapper, with all its memory. */
static int
deflate_setup(
	z_streamp strm,
	int level,
	int windowBits)
{
	struct deflate_compressor *state;

	/* The wrapper asked for. */
	if (!((windowBits >= 8 && windowBits <= 15) || (windowBits >= -15 && windowBits <= -8)))
		return Z_STREAM_ERROR;

	/* The state, empty. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return Z_MEM_ERROR;
	state->zlib_framed = windowBits > 0;
	state->level = level;
	state->stream_stage = DEFLATE_STAGE_OPENING;
	state->input_adler = adler32(0UL, Z_NULL, 0U);

	/* How long the chains are searched: longer for a higher level. */
	state->probe_limit = 8U;
	if (level >= 4)
		state->probe_limit = 64U;
	if (level >= 7)
		state->probe_limit = 512U;

	/* The window, the hash chains, the symbols of a block and the output waiting. */
	state->window = malloc(DEFLATE_BUFFER);
	state->latest_of_hash = malloc(DEFLATE_BUCKETS * sizeof(*state->latest_of_hash));
	state->older_same_hash = malloc(DEFLATE_WINDOW * sizeof(*state->older_same_hash));
	state->symbols = malloc(DEFLATE_BLOCK_SYMBOLS * sizeof(*state->symbols));
	state->bits.data = malloc(DEFLATE_PENDING);
	if (state->window == NULL || state->latest_of_hash == NULL || state->older_same_hash == NULL || state->symbols == NULL || state->bits.data == NULL) {
		deflate_release(state);
		free(state);
		return Z_MEM_ERROR;
	}
	state->bits.capacity = DEFLATE_PENDING;

	/* No position in any chain yet. */
	memset(state->latest_of_hash, 0xff, DEFLATE_BUCKETS * sizeof(*state->latest_of_hash));
	memset(state->older_same_hash, 0xff, DEFLATE_WINDOW * sizeof(*state->older_same_hash));

	/* Succeeded: the stream is ready for input. */
	strm->state = (struct internal_state *)state;
	strm->total_in = 0;
	strm->total_out = 0;
	strm->msg = NULL;
	strm->adler = 1;
	return Z_OK;
}

/* Frees the memory of a stream, not the state. */
static void
deflate_release(
	struct deflate_compressor *state)
{
	/* Each piece (a piece that was not allocated is null). */
	free(state->window);
	free(state->latest_of_hash);
	free(state->older_same_hash);
	free(state->symbols);
	free(state->bits.data);
}

/* Puts the two bytes of the zlib wrapper at the start of the output (RFC 1950, 2.2). */
static void
deflate_header(
	struct deflate_compressor *state)
{
	unsigned level_code;
	unsigned pair;

	/*
	 * FLEVEL, a hint of how hard the data was compressed: 0 for the fastest
	 * algorithm, 1 for a fast one, 2 for the default one and 3 for the one
	 * with the most compression (RFC 1950, 2.2).
	 *
	 * Which level is written as which of these values:
	 * Value(s) referenced: zlib 1.3.1, deflate.c (deflate)
	 */
	level_code = 3U;
	if (state->level <= 1)
		level_code = 0U;
	else if (state->level <= 5)
		level_code = 1U;
	else if (state->level == 6)
		level_code = 2U;

	/* CMF 0x78 is deflate with a 32 KB window; FCHECK makes the pair a multiple of 31. */
	pair = 0x7800U | (level_code << 6);
	pair += 31U - pair % 31U;

	/* CMF goes first. */
	deflate_byte(&state->bits, (unsigned char)(pair >> 8));
	deflate_byte(&state->bits, (unsigned char)pair);
}

/* Gives the chain of the three bytes at a position, 0 to DEFLATE_BUCKETS - 1. */
static unsigned
deflate_hash(
	const unsigned char *bytes)
{
	uint32_t key;

	/* The three bytes as one number, the same on every byte order. */
	key = (uint32_t)bytes[0];
	key |= (uint32_t)bytes[1] << 8;
	key |= (uint32_t)bytes[2] << 16;

	/*
	 * Multiplicative hashing (D. E. Knuth, The Art of Computer Programming,
	 * vol. 3, 6.4) with 2^32 over the golden ratio: every byte of the key
	 * reaches the top bits, which are taken.  It gave the smallest output of
	 * the three tried (this, the remainder by a prime, an xor fold) and was
	 * no slower than the others.
	 */
	key *= 0x9e3779b9U;

	/* The top DEFLATE_BUCKET_WIDTH bits. */
	return key >> (32U - DEFLATE_BUCKET_WIDTH);
}

/* Hands out as much of the output waiting as there is room for. */
static void
deflate_give(
	z_streamp strm,
	struct deflate_compressor *state)
{
	size_t left;
	size_t count;

	/* As much as there is room for. */
	left = state->bits.length - state->pending_given;
	count = left;
	if (count > strm->avail_out)
		count = strm->avail_out;
	if (count > 0U) {
		memcpy(strm->next_out, state->bits.data + state->pending_given, count);
		strm->next_out += count;
		strm->avail_out -= (uInt)count;
		strm->total_out += count;
		state->pending_given += count;
	}

	/* All of it given: the room for the next output is the whole of it. */
	if (state->pending_given == state->bits.length) {
		state->bits.length = 0;
		state->pending_given = 0;
	}
}

/* Takes as much of the input as the window has room for, and sums it. */
static void
deflate_take(
	z_streamp strm,
	struct deflate_compressor *state)
{
	size_t room;
	size_t count;

	/* As much as there is room for. */
	room = DEFLATE_BUFFER - state->fill;
	count = strm->avail_in;
	if (count > room)
		count = room;
	if (count == 0U)
		return;
	memcpy(state->window + state->fill, strm->next_in, count);

	/* The Adler-32 of the input goes in the trailer of a zlib stream. */
	if (state->zlib_framed) {
		state->input_adler = adler32(state->input_adler, state->window + state->fill, (uInt)count);
		strm->adler = state->input_adler;
	}

	/* Taken: new input means a flush is new again. */
	state->fill += count;
	strm->next_in += count;
	strm->avail_in -= (uInt)count;
	strm->total_in += count;
	state->flush_done = 0;
}

/*
 * Takes input and makes blocks until the input and the room for output are
 * used or the flush is written: the output waiting is handed out, the input
 * taken into the window, symbols made, a block written when it is full (and
 * handed out before the next symbols), the window slid when it is full, and
 * at the end of the input the flush.  Returns DEFLATE_WORK_ROOM when the room
 * for output is full with output waiting, DEFLATE_WORK_DONE when all that can
 * be done is done, or Z_STREAM_ERROR.
 */
static int
deflate_work(
	z_streamp strm,
	struct deflate_compressor *state,
	int flush)
{
	size_t ahead;
	int drain;
	int ready;
	int emitted;
	int error;

	/* Step after step. */
	for (;;) {
		/* The output waiting goes out first; a block is made only once it has. */
		deflate_give(strm, state);
		if (state->bits.length > 0U)
			return DEFLATE_WORK_ROOM;

		/* The stream is complete. */
		if (state->stream_stage == DEFLATE_STAGE_CLOSED)
			return DEFLATE_WORK_DONE;

		/* The input waits in the window. */
		deflate_take(strm, state);

		/* Whether symbols are made: with enough input ahead, or for what is left at a flush. */
		drain = 0;
		if (flush != Z_NO_FLUSH && strm->avail_in == 0U)
			drain = 1;
		ready = 0;
		ahead = state->fill - state->position;
		if (state->level == 0 && ahead > 0U)
			ready = 1;
		else if (ahead >= DEFLATE_AHEAD_NEEDED)
			ready = 1;
		else if (drain && ahead > 0U)
			ready = 1;

		/* The symbols, until the input ahead is used or a block is written. */
		if (ready) {
			emitted = 0;
			if (state->level == 0)
				error = deflate_run_stored(state, drain && flush == Z_FINISH, &emitted);
			else
				error = deflate_run(state, drain, drain && flush == Z_FINISH, &emitted);
			if (error != Z_OK)
				return error;

			/* A block was written: out it goes. */
			if (emitted)
				continue;
		}

		/* More input than the window holds: the window slides to make room. */
		if (strm->avail_in != 0U) {
			error = deflate_slide(state);
			if (error != Z_OK)
				return error;
			continue;
		}

		/* All the input is taken and used; with no flush it waits for more. */
		if (flush == Z_NO_FLUSH)
			return DEFLATE_WORK_DONE;

		/* A flush already written for this input is not written again. */
		if (flush <= state->flush_done)
			return DEFLATE_WORK_DONE;

		/* The flush: the block so far and its marker, or the end of the stream. */
		error = deflate_flush(state, flush);
		if (error != Z_OK)
			return error;
		state->flush_done = flush;
	}
}

/*
 * Makes symbols from the position while the lookahead allows (or to the end
 * of the window when drain is set) and writes a block when it is full: it
 * holds DEFLATE_BLOCK_SYMBOLS symbols or covers DEFLATE_BLOCK_BYTES bytes.
 * A block that reaches the end of the input when last_ok is set (the stream
 * is being finished and nothing more is to come) is the last one.  emitted
 * tells whether a block was written (the function returns when it has).
 * Returns Z_OK or Z_STREAM_ERROR.
 */
static int
deflate_run(
	struct deflate_compressor *state,
	int drain,
	int last_ok,
	int *emitted)
{
	uint32_t *latest_of_hash;
	uint32_t *older_same_hash;
	struct deflate_symbol *symbols;
	const unsigned char *data;
	size_t length;
	size_t position;
	size_t count;
	size_t candidate;
	size_t here_length;
	size_t here_distance;
	size_t onward_length;
	size_t match;
	size_t same;
	size_t limit;
	unsigned chain;
	unsigned probe_limit;
	unsigned hash;
	int full;
	int last;
	int error;

	/* The window, the chains and the symbols; where the symbols are made from. */
	data = state->window;
	latest_of_hash = state->latest_of_hash;
	older_same_hash = state->older_same_hash;
	symbols = state->symbols;
	probe_limit = state->probe_limit;
	length = state->fill;
	position = state->position;
	count = state->count;
	*emitted = 0;

	/* A symbol at each position, a match taking the positions it covers. */
	while (position < length) {
		/* Without enough input ahead the symbols wait, unless all of it is to be written. */
		if (!drain && length - position < DEFLATE_AHEAD_NEEDED)
			break;

		/*
		 * The longest match at this position (and, lazily, at the next one),
		 * found along the chains of the positions that hash alike.
		 *
		 * Procedure referenced: RFC 1951, section 4
		 */
		here_length = 0;
		here_distance = 0;
		onward_length = 0;
		for (match = 0; match < 2U && position + match + DEFLATE_COPY_SHORTEST <= length; match++) {
			/* The chain of earlier positions with the same three bytes. */
			hash = deflate_hash(data + position + match);
			candidate = latest_of_hash[hash];
			for (chain = 0; chain < probe_limit && candidate != DEFLATE_NONE && position + match - candidate <= DEFLATE_WINDOW; chain++) {
				/* How far the candidate matches (at most the longest match, and what is left). */
				limit = length - (position + match);
				if (limit > DEFLATE_COPY_LONGEST)
					limit = DEFLATE_COPY_LONGEST;
				same = 0;
				while (same < limit && data[candidate + same] == data[position + match + same])
					same++;

				/* The longest so far. */
				if (match == 0 && same > here_length) {
					here_length = same;
					here_distance = position - candidate;
				} else if (match == 1 && same > onward_length) {
					onward_length = same;
				}

				/* The next older candidate. */
				candidate = older_same_hash[candidate % DEFLATE_WINDOW];
			}

			/* This position joins its chain (once it has been searched). */
			if (match == 0) {
				older_same_hash[position % DEFLATE_WINDOW] = latest_of_hash[hash];
				latest_of_hash[hash] = (uint32_t)position;
			}

			/* Without a match here there is nothing to be lazy about. */
			if (here_length < DEFLATE_COPY_SHORTEST)
				break;
		}

		/* A literal when no match, or a better one starts at the next byte; else the match. */
		if (here_length < DEFLATE_COPY_SHORTEST || onward_length > here_length) {
			symbols[count].value = data[position];
			symbols[count].distance = 0;
			count++;
			position++;
		} else {
			symbols[count].value = (unsigned short)here_length;
			symbols[count].distance = (unsigned short)here_distance;
			count++;

			/* The matched bytes join the chains too. */
			for (match = 1; match < here_length; match++) {
				if (position + match + DEFLATE_COPY_SHORTEST > length)
					break;
				hash = deflate_hash(data + position + match);
				older_same_hash[(position + match) % DEFLATE_WINDOW] = latest_of_hash[hash];
				latest_of_hash[hash] = (uint32_t)(position + match);
			}

			/* Past the match. */
			position += here_length;
		}

		/* A block is full with its symbols, or with the input it covers. */
		full = 0;
		if (count == DEFLATE_BLOCK_SYMBOLS)
			full = 1;
		else if (position - state->unwritten_from >= DEFLATE_BLOCK_BYTES)
			full = 1;

		/* The full block is written; at the end of a stream that is finished it is the last. */
		if (full) {
			state->position = position;
			state->count = count;
			last = 0;
			if (last_ok && position == length)
				last = 1;
			error = deflate_emit(state, last);
			*emitted = 1;
			return error;
		}
	}

	/* The symbols made wait for the block to fill. */
	state->position = position;
	state->count = count;
	return Z_OK;
}

/*
 * The level 0 counterpart of deflate_run: no symbols, the input is cut into
 * blocks of DEFLATE_VERBATIM_LIMIT bytes, each written stored.  Returns Z_OK or
 * Z_STREAM_ERROR.
 */
static int
deflate_run_stored(
	struct deflate_compressor *state,
	int last_ok,
	int *emitted)
{
	size_t room;
	size_t available;
	size_t taken;
	int last;
	int error;

	/* The input is covered by blocks as it comes. */
	*emitted = 0;
	while (state->position < state->fill) {
		/* As much as the block has room for. */
		room = DEFLATE_VERBATIM_LIMIT - (state->position - state->unwritten_from);
		available = state->fill - state->position;
		taken = available;
		if (taken > room)
			taken = room;
		state->position += taken;

		/* A block that is full is written; at the end of a stream that is finished it is the last. */
		if (state->position - state->unwritten_from == DEFLATE_VERBATIM_LIMIT) {
			last = 0;
			if (last_ok && state->position == state->fill)
				last = 1;
			error = deflate_emit(state, last);
			*emitted = 1;
			return error;
		}
	}

	/* The bytes taken wait for the block to fill. */
	return Z_OK;
}

/*
 * Writes the block from unwritten_from to the position (stored at level 0, else
 * with the symbols made); the last one also ends the stream: the bits
 * waiting are padded to a byte and a zlib stream gets its Adler-32.  Returns
 * Z_OK, or Z_STREAM_ERROR when the output did not fit (it always does).
 */
static int
deflate_emit(
	struct deflate_compressor *state,
	int last)
{
	/* The block. */
	if (state->level == 0)
		deflate_put_verbatim(&state->bits, state->window, state->unwritten_from, state->position, last);
	else
		(void)deflate_block(&state->bits, state->window, state->unwritten_from, state->position, state->symbols, state->count, last);
	state->unwritten_from = state->position;
	state->count = 0;

	/* The end of the stream: the last byte padded, then the wrapper's Adler-32, highest byte first (RFC 1950, 2.2). */
	if (last) {
		deflate_pad_to_byte(&state->bits);
		if (state->zlib_framed) {
			deflate_byte(&state->bits, (unsigned char)(state->input_adler >> 24));
			deflate_byte(&state->bits, (unsigned char)(state->input_adler >> 16));
			deflate_byte(&state->bits, (unsigned char)(state->input_adler >> 8));
			deflate_byte(&state->bits, (unsigned char)state->input_adler);
		}
		state->stream_stage = DEFLATE_STAGE_CLOSED;
	}

	/* The output always fits; if it did not, the stream is unusable. */
	if (state->bits.failed)
		return Z_STREAM_ERROR;

	/* Succeeded. */
	return Z_OK;
}

/*
 * Writes a flush once all the input taken has had its symbols made: the end
 * of the stream for Z_FINISH; else the block of the symbols so far and an
 * empty stored block as the marker (and, for Z_FULL_FLUSH, the chains
 * forgotten, so that nothing after it matches the data before it).  Returns
 * Z_OK or Z_STREAM_ERROR.
 */
static int
deflate_flush(
	struct deflate_compressor *state,
	int flush)
{
	int error;

	/* The end of the stream: its last block, empty if all the input is in the blocks before. */
	if (flush == Z_FINISH)
		return deflate_emit(state, 1);

	/* The block so far. */
	if (state->position > state->unwritten_from) {
		error = deflate_emit(state, 0);
		if (error != Z_OK)
			return error;
	}

	/* The marker: an empty stored block, which ends on a byte boundary. */
	deflate_put_verbatim(&state->bits, state->window, state->position, state->position, 0);

	/* A full flush forgets the window. */
	if (flush == Z_FULL_FLUSH)
		memset(state->latest_of_hash, 0xff, DEFLATE_BUCKETS * sizeof(*state->latest_of_hash));

	/* The output always fits; if it did not, the stream is unusable. */
	if (state->bits.failed)
		return Z_STREAM_ERROR;

	/* Succeeded. */
	return Z_OK;
}

/*
 * Slides the window to make room for input: what lies before the block being
 * made and before the 32 KB the matches look back from is dropped, in whole
 * windows (the chains' slots do not move), and every position is counted
 * from the new start.  A chain position before the new start becomes none.
 * Returns Z_OK, or Z_STREAM_ERROR when nothing could be dropped (the window
 * is sized so that something always can).
 */
static int
deflate_slide(
	struct deflate_compressor *state)
{
	size_t kept;
	size_t shift;
	unsigned at;

	/* The first byte still needed: the block's, or the start of the 32 KB behind the position. */
	kept = state->unwritten_from;
	if (state->position < DEFLATE_WINDOW)
		kept = 0;
	else if (state->position - DEFLATE_WINDOW < kept)
		kept = state->position - DEFLATE_WINDOW;

	/* Whole windows of it can go. */
	shift = kept / DEFLATE_WINDOW * DEFLATE_WINDOW;
	if (shift == 0U)
		return Z_STREAM_ERROR;

	/* The bytes kept move to the start, and the positions follow. */
	memmove(state->window, state->window + shift, state->fill - shift);
	state->fill -= shift;
	state->position -= shift;
	state->unwritten_from -= shift;

	/* The chains: a position that was dropped is none. */
	for (at = 0; at < DEFLATE_BUCKETS; at++) {
		if (state->latest_of_hash[at] == DEFLATE_NONE)
			continue;
		if (state->latest_of_hash[at] >= shift)
			state->latest_of_hash[at] -= (uint32_t)shift;
		else
			state->latest_of_hash[at] = DEFLATE_NONE;
	}
	for (at = 0; at < DEFLATE_WINDOW; at++) {
		if (state->older_same_hash[at] == DEFLATE_NONE)
			continue;
		if (state->older_same_hash[at] >= shift)
			state->older_same_hash[at] -= (uint32_t)shift;
		else
			state->older_same_hash[at] = DEFLATE_NONE;
	}

	/* Succeeded. */
	return Z_OK;
}

/*
 * Writes one block of symbols the shortest way: stored (the bytes it
 * covers), with the fixed codes, or with dynamic codes (and their
 * description).  The output must fit in what is left of bits' buffer.  Returns 0.
 *
 * Procedure referenced: RFC 1951, 3.2.3 and 3.2.7
 */
static int
deflate_block(
	struct deflate_bits *bits,
	const unsigned char *data,
	size_t start,
	size_t end,
	const struct deflate_symbol *symbols,
	size_t count,
	int last)
{
	struct deflate_code literals;
	struct deflate_code distances;
	struct deflate_code lengths_code;
	unsigned long frequencies[DEFLATE_LITERALS + 2U];
	unsigned long distance_frequencies[DEFLATE_DISTANCES];
	unsigned long length_frequencies[DEFLATE_LENGTH_CODES];
	unsigned char all[DEFLATE_LITERALS + DEFLATE_DISTANCES];
	unsigned char runs[DEFLATE_LITERALS + DEFLATE_DISTANCES];
	unsigned char repeats[DEFLATE_LITERALS + DEFLATE_DISTANCES];
	size_t run_count;
	size_t fixed_cost;
	size_t own_codes_bits;
	size_t stored_cost;
	size_t at;
	unsigned literal_count;
	unsigned distance_count;
	unsigned length_count;
	unsigned total;
	unsigned value;
	unsigned repeat;
	unsigned symbol;
	uint32_t final;

	/* The symbols' frequencies, the end of the block among them. */
	memset(frequencies, 0, sizeof(frequencies));
	memset(distance_frequencies, 0, sizeof(distance_frequencies));
	for (at = 0; at < count; at++) {
		if (symbols[at].distance == 0) {
			frequencies[symbols[at].value]++;
		} else {
			frequencies[257U + deflate_length_code(symbols[at].value)]++;
			distance_frequencies[deflate_distance_code(symbols[at].distance)]++;
		}
	}

	/* The end of the block, once. */
	frequencies[256]++;

	/*
	 * The dynamic codes.  The format allows a single distance code (RFC 1951,
	 * 3.2.7); at least two are made here all the same, for the reader's
	 * convenience: the distance code is then a complete one even for a block
	 * of literals alone.
	 */
	memset(&literals, 0, sizeof(literals));
	memset(&distances, 0, sizeof(distances));
	deflate_lengths(frequencies, DEFLATE_LITERALS, DEFLATE_CODE_MAX, literals.lengths);
	if (distance_frequencies[0] == 0)
		distance_frequencies[0] = 1;
	if (distance_frequencies[1] == 0)
		distance_frequencies[1] = 1;
	deflate_lengths(distance_frequencies, DEFLATE_DISTANCES, DEFLATE_CODE_MAX, distances.lengths);
	deflate_canonical(&literals, DEFLATE_LITERALS);
	deflate_canonical(&distances, DEFLATE_DISTANCES);

	/* How many of each are written (the trailing zeros left out). */
	literal_count = DEFLATE_LITERALS;
	while (literal_count > 257U && literals.lengths[literal_count - 1U] == 0U)
		literal_count--;
	distance_count = DEFLATE_DISTANCES;
	while (distance_count > 1U && distances.lengths[distance_count - 1U] == 0U)
		distance_count--;

	/* The two lists of lengths run-length coded with the code-length alphabet (16 a repeat, 17 and 18 zeros). */
	memcpy(all, literals.lengths, literal_count);
	memcpy(all + literal_count, distances.lengths, distance_count);
	total = literal_count + distance_count;
	run_count = 0;
	memset(length_frequencies, 0, sizeof(length_frequencies));
	for (at = 0; at < total; at += repeat) {
		/* How many times the length repeats from here. */
		value = all[at];
		repeat = 1;
		while (at + repeat < total && all[at + repeat] == value && repeat < 138U)
			repeat++;

		/* Zeros by 17 or 18; another length once, then by 16; a short run as it is. */
		if (value == 0U && repeat >= 11U) {
			symbol = 18U;
		} else if (value == 0U && repeat >= 3U) {
			if (repeat > 10U)
				repeat = 10U;
			symbol = 17U;
		} else if (value != 0U && at > 0U && all[at - 1U] == value && repeat >= 3U) {
			if (repeat > 6U)
				repeat = 6U;
			symbol = 16U;
		} else {
			repeat = 1;
			symbol = value;
		}

		/* The run, counted. */
		runs[run_count] = (unsigned char)symbol;
		repeats[run_count] = (unsigned char)repeat;
		run_count++;
		length_frequencies[symbol]++;
	}

	/* The code-length code, and how many of its lengths are written (at least four). */
	memset(&lengths_code, 0, sizeof(lengths_code));
	deflate_lengths(length_frequencies, DEFLATE_LENGTH_CODES, DEFLATE_LENGTH_CODE_MAX, lengths_code.lengths);
	deflate_canonical(&lengths_code, DEFLATE_LENGTH_CODES);
	length_count = DEFLATE_LENGTH_CODES;
	while (length_count > 4U && lengths_code.lengths[deflate_length_order[length_count - 1U]] == 0U)
		length_count--;

	/* The three costs in bits. */
	fixed_cost = 3U + deflate_symbols_cost(symbols, count, &deflate_fixed_literals, &deflate_fixed_distances) + 7U;
	own_codes_bits = 3U + 14U + 3U * length_count + deflate_symbols_cost(symbols, count, &literals, &distances) + literals.lengths[256];
	for (at = 0; at < run_count; at++) {
		own_codes_bits += lengths_code.lengths[runs[at]];
		if (runs[at] == 16U)
			own_codes_bits += 2U;
		if (runs[at] == 17U)
			own_codes_bits += 3U;
		if (runs[at] == 18U)
			own_codes_bits += 7U;
	}

	/* Stored: every byte, and each piece's header. */
	stored_cost = (end - start) * 8U + ((end - start) / DEFLATE_VERBATIM_LIMIT + 1U) * 40U + 8U;

	/* Stored, when it is the shortest (and there are bytes to store). */
	if (end > start && stored_cost <= fixed_cost && stored_cost <= own_codes_bits) {
		deflate_put_verbatim(bits, data, start, end, last);
		return 0;
	}

	/* Whether this is the last block. */
	final = 0U;
	if (last)
		final = 1U;

	/* The fixed codes. */
	if (fixed_cost <= own_codes_bits) {
		deflate_put(bits, final, 1U);
		deflate_put(bits, 1U, 2U);
		deflate_write_symbols(bits, symbols, count, &deflate_fixed_literals, &deflate_fixed_distances);
		deflate_put(bits, deflate_fixed_literals.codes[256], deflate_fixed_literals.lengths[256]);
		return 0;
	}

	/* The dynamic codes: the header, the code-length code, the run-length coded lengths. */
	deflate_put(bits, final, 1U);
	deflate_put(bits, 2U, 2U);
	deflate_put(bits, literal_count - 257U, 5U);
	deflate_put(bits, distance_count - 1U, 5U);
	deflate_put(bits, length_count - 4U, 4U);
	for (at = 0; at < length_count; at++)
		deflate_put(bits, lengths_code.lengths[deflate_length_order[at]], 3U);
	for (at = 0; at < run_count; at++) {
		/* The symbol, and a repeat's extra bits. */
		deflate_put(bits, lengths_code.codes[runs[at]], lengths_code.lengths[runs[at]]);
		if (runs[at] == 16U)
			deflate_put(bits, repeats[at] - 3U, 2U);
		if (runs[at] == 17U)
			deflate_put(bits, repeats[at] - 3U, 3U);
		if (runs[at] == 18U)
			deflate_put(bits, repeats[at] - 11U, 7U);
	}

	/* The symbols and the end of the block. */
	deflate_write_symbols(bits, symbols, count, &literals, &distances);
	deflate_put(bits, literals.codes[256], literals.lengths[256]);
	return 0;
}

/*
 * Writes bytes as stored blocks (of at most 65535 bytes each), the last one
 * marked when asked.
 *
 * Procedure referenced: RFC 1951, 3.2.4
 */
static void
deflate_put_verbatim(
	struct deflate_bits *bits,
	const unsigned char *data,
	size_t start,
	size_t end,
	int last)
{
	uint32_t final;
	size_t piece;
	size_t at;

	/* Piece after piece (an empty one once for empty bytes). */
	do {
		/* The header on its own byte boundary, then the length and its complement. */
		piece = end - start;
		if (piece > DEFLATE_VERBATIM_LIMIT)
			piece = DEFLATE_VERBATIM_LIMIT;
		final = 0U;
		if (last && start + piece == end)
			final = 1U;
		deflate_put(bits, final, 1U);
		deflate_put(bits, 0U, 2U);
		deflate_pad_to_byte(bits);
		deflate_byte(bits, (unsigned char)piece);
		deflate_byte(bits, (unsigned char)(piece >> 8));
		deflate_byte(bits, (unsigned char)~piece);
		deflate_byte(bits, (unsigned char)(~piece >> 8));

		/* The bytes. */
		for (at = 0; at < piece; at++)
			deflate_byte(bits, data[start + at]);
		start += piece;
	} while (start < end);
}

/* Counts the bits the symbols take with codes (their extra bits too). */
static size_t
deflate_symbols_cost(
	const struct deflate_symbol *symbols,
	size_t count,
	const struct deflate_code *literals,
	const struct deflate_code *distances)
{
	unsigned length;
	unsigned distance;
	size_t cost;
	size_t at;

	/* Each symbol. */
	cost = 0;
	for (at = 0; at < count; at++) {
		if (symbols[at].distance == 0) {
			cost += literals->lengths[symbols[at].value];
			continue;
		}

		/* A match: its length's and distance's codes and extra bits. */
		length = deflate_length_code(symbols[at].value);
		distance = deflate_distance_code(symbols[at].distance);
		cost += literals->lengths[257U + length] + deflate_suffix_width_of_length_code[length];
		cost += distances->lengths[distance] + deflate_suffix_width_of_distance_code[distance];
	}

	/* The bits. */
	return cost;
}

/* Writes the symbols with codes. */
static void
deflate_write_symbols(
	struct deflate_bits *bits,
	const struct deflate_symbol *symbols,
	size_t count,
	const struct deflate_code *literals,
	const struct deflate_code *distances)
{
	unsigned length;
	unsigned distance;
	size_t at;

	/* Each symbol: a literal's code, or a length's and a distance's codes with their extra bits. */
	for (at = 0; at < count; at++) {
		if (symbols[at].distance == 0) {
			deflate_put(bits, literals->codes[symbols[at].value], literals->lengths[symbols[at].value]);
			continue;
		}

		/* A match. */
		length = deflate_length_code(symbols[at].value);
		distance = deflate_distance_code(symbols[at].distance);
		deflate_put(bits, literals->codes[257U + length], literals->lengths[257U + length]);
		deflate_put(bits, symbols[at].value - deflate_shortest_of_length_code[length], deflate_suffix_width_of_length_code[length]);
		deflate_put(bits, distances->codes[distance], distances->lengths[distance]);
		deflate_put(bits, symbols[at].distance - deflate_nearest_of_distance_code[distance], deflate_suffix_width_of_distance_code[distance]);
	}
}

/*
 * Gives each symbol of an alphabet a code length from the frequencies: a
 * Huffman code, built by joining the two lightest nodes again and again (D. A.
 * Huffman, "A Method for the Construction of Minimum-Redundancy Codes",
 * Proceedings of the IRE, vol. 40, no. 9, 1952).  No length passes limit: the
 * frequencies are halved and the code built again until the longest fits.
 * That halving is a simple approximation and is not part of the paper's
 * method.  A symbol that never comes has none; an alphabet with one symbol
 * gives it length 1.
 */
static void
deflate_lengths(
	const unsigned long *frequencies,
	unsigned count,
	unsigned limit,
	unsigned char *lengths)
{
	unsigned long weights[2U * (DEFLATE_LITERALS + 2U)];
	unsigned long scaled[DEFLATE_LITERALS + 2U];
	unsigned parents[2U * (DEFLATE_LITERALS + 2U)];
	unsigned nodes[2U * (DEFLATE_LITERALS + 2U)];
	unsigned node_count;
	unsigned used;
	unsigned symbol;
	unsigned first;
	unsigned second;
	unsigned at;
	unsigned depth;
	unsigned longest;
	unsigned next;

	/* The weights as given. */
	for (symbol = 0; symbol < count; symbol++)
		scaled[symbol] = frequencies[symbol];

	/* Until the longest length fits. */
	for (;;) {
		/* The leaves: the symbols that come. */
		memset(lengths, 0, count);
		node_count = 0;
		used = 0;
		for (symbol = 0; symbol < count; symbol++) {
			if (scaled[symbol] == 0)
				continue;
			weights[symbol] = scaled[symbol];
			nodes[used] = symbol;
			used++;
		}

		/* None or one symbol: one gets length 1. */
		if (used == 0)
			return;
		if (used == 1) {
			lengths[nodes[0]] = 1U;
			return;
		}

		/* Joins the two lightest nodes into a new one (numbered after the symbols) until one is left. */
		node_count = count;
		while (used > 1U) {
			/* The lightest two of the nodes left. */
			first = 0;
			for (at = 1; at < used; at++) {
				if (weights[nodes[at]] < weights[nodes[first]])
					first = at;
			}

			/* Taken out, then the next lightest. */
			symbol = nodes[first];
			nodes[first] = nodes[used - 1U];
			used--;
			second = 0;
			for (at = 1; at < used; at++) {
				if (weights[nodes[at]] < weights[nodes[second]])
					second = at;
			}

			/* Their parent in the second's place. */
			weights[node_count] = weights[symbol] + weights[nodes[second]];
			parents[symbol] = node_count;
			parents[nodes[second]] = node_count;
			nodes[second] = node_count;
			node_count++;
		}

		/* Each symbol's depth, and the longest. */
		longest = 0;
		for (symbol = 0; symbol < count; symbol++) {
			if (scaled[symbol] == 0)
				continue;
			depth = 0;
			for (next = symbol; next != node_count - 1U; next = parents[next])
				depth++;
			lengths[symbol] = (unsigned char)depth;
			if (depth > longest)
				longest = depth;
		}

		/* Fits: done; or the weights halved (each that comes keeps at least 1). */
		if (longest <= limit)
			return;
		for (symbol = 0; symbol < count; symbol++) {
			if (scaled[symbol] != 0)
				scaled[symbol] = scaled[symbol] / 2UL + 1UL;
		}
	}
}

/* Gives a code's canonical codes from its lengths (RFC 1951 section 3.2.2), bits reversed for writing. */
static void
deflate_canonical(
	struct deflate_code *code,
	unsigned count)
{
	unsigned short counts[DEFLATE_CODE_MAX + 1U];
	unsigned short next[DEFLATE_CODE_MAX + 2U];
	unsigned symbol;
	unsigned bits;
	unsigned value;
	unsigned reversed;
	unsigned at;

	/* How many codes each length has. */
	memset(counts, 0, sizeof(counts));
	for (symbol = 0; symbol < count; symbol++)
		counts[code->lengths[symbol]]++;
	counts[0] = 0;

	/* The first code of each length. */
	value = 0;
	next[0] = 0;
	for (bits = 1; bits <= DEFLATE_CODE_MAX; bits++) {
		value = (value + counts[bits - 1U]) << 1;
		next[bits] = (unsigned short)value;
	}

	/* Each symbol's code, reversed (deflate writes a code's first bit first). */
	for (symbol = 0; symbol < count; symbol++) {
		bits = code->lengths[symbol];
		if (bits == 0U)
			continue;
		value = next[bits];
		next[bits]++;
		reversed = 0;
		for (at = 0; at < bits; at++)
			reversed |= ((value >> at) & 1U) << (bits - 1U - at);
		code->codes[symbol] = (unsigned short)reversed;
	}
}

/* Gives the length code (0 to 28, for 257 to 285) of a match's length. */
static unsigned
deflate_length_code(
	unsigned length)
{
	unsigned code;

	/* The last base not past the length. */
	code = 28U;
	while (code > 0U && deflate_shortest_of_length_code[code] > length)
		code--;
	return code;
}

/* Gives the distance code (0 to 29) of a match's distance. */
static unsigned
deflate_distance_code(
	unsigned distance)
{
	unsigned code;

	/* The last base not past the distance. */
	code = 29U;
	while (code > 0U && deflate_nearest_of_distance_code[code] > distance)
		code--;
	return code;
}

/* Writes count bits of value, least significant first. */
static void
deflate_put(
	struct deflate_bits *bits,
	uint32_t value,
	unsigned count)
{
	/* The bits join those waiting; whole bytes go out. */
	bits->buffer |= (value & ((1UL << count) - 1UL)) << bits->count;
	bits->count += count;
	while (bits->count >= 8U) {
		deflate_byte(bits, (unsigned char)bits->buffer);
		bits->buffer >>= 8;
		bits->count -= 8U;
	}
}

/* Writes the bits waiting, the last byte padded with zeros. */
static void
deflate_pad_to_byte(
	struct deflate_bits *bits)
{
	/* A partial byte. */
	if (bits->count > 0U)
		deflate_byte(bits, (unsigned char)bits->buffer);
	bits->buffer = 0;
	bits->count = 0;
}

/* Appends a byte to the output (a byte that does not fit is noted, and later bytes are dropped). */
static void
deflate_byte(
	struct deflate_bits *bits,
	unsigned char byte)
{
	/* The output buffer has a fixed size. */
	if (bits->failed)
		return;
	if (bits->length == bits->capacity) {
		bits->failed = 1;
		return;
	}

	/* The byte. */
	bits->data[bits->length] = byte;
	bits->length++;
}
