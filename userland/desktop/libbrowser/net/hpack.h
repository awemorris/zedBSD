/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HPACK, the field compression of HTTP/2 (RFC 7541): the integers and the
 * strings of its representations, the static Huffman code, the static and
 * the dynamic table, a decoder and an encoder.  hpack.c holds the tables
 * and the coders, hpack-huffman.c the Huffman code.
 *
 * The module knows nothing of frames, sockets, clocks or threads: a
 * decoder or an encoder is one connection's, used by one thread at a time,
 * and keeps no state outside its struct.  It builds on the C library and
 * the byte buffers of base/base.h only, so the host tests and the fuzzers
 * build it alone.
 *
 * Conventions of every function here:
 *
 *  - Fallible functions return 0 or one errno value:
 *      EPROTO  the input breaks RFC 7541 (a decoding error; HTTP/2 makes
 *              it a connection error of type COMPRESSION_ERROR, RFC 9113
 *              4.3)
 *      EOVERFLOW  a block makes the decoder copy more than it may
 *              (HPACK_DECODER_COPY_PER_OCTET; HTTP/2 makes it a
 *              connection error of type ENHANCE_YOUR_CALM, RFC 9113 10.5)
 *      E2BIG   a decoded field list is larger than the caller allows (the
 *              table is kept in step all the same)
 *      ENOMEM  memory ran out
 *      EINVAL  the caller broke the function's stated contract
 *  - The bytes being decoded come from the network and are not trusted:
 *    whatever they hold, no function reads or writes outside the given
 *    bytes and its own memory, and every call ends after a number of steps
 *    bounded by the input's size.  Sizes are size_t; a sum or a product is
 *    compared with its limit before it is formed, so none wraps.
 *  - Names and values are octets, not C strings: they are not
 *    NUL-terminated and may hold any byte (the HTTP/2 layer checks what
 *    HTTP allows, h2-fields.h).
 */

#ifndef KEILAND_BROWSER_NET_HPACK_H
#define KEILAND_BROWSER_NET_HPACK_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The number of entries of the static table (RFC 7541 2.3.1, Appendix
 * A): indices 1 to 61.
 * Value referenced: RFC 7541 Appendix A (the static table).
 */
#define HPACK_STATIC_ENTRIES	61U

/*
 * What an entry adds to the size of a dynamic table besides its name and
 * value, in octets (RFC 7541 4.1).
 * Value referenced: RFC 7541 section 4.1 (the size of an entry).
 */
#define HPACK_ENTRY_OVERHEAD	32U

/*
 * The largest integer a decoder accepts as an index or a string length
 * (RFC 7541 5.1, 7.4 leave the limit to the implementation).  16 MiB - 1
 * is at least the size of any field block given to the decoder (the
 * HTTP/2 layer's limit of a block, header_block of h2.h, is at most this
 * value) and past any table size a decoder allows; a larger integer is a
 * decoding error.
 */
#define HPACK_INTEGER_LIMIT	((uint32_t)0x00ffffffU)

/*
 * The most continuation octets an integer may have after its prefix (RFC
 * 7541 5.1): four octets of 7 bits each carry 2^28 - 1, which covers
 * HPACK_INTEGER_LIMIT with any prefix; a fifth octet is a decoding error.
 */
#define HPACK_INTEGER_BYTES	4U

/*
 * The most a block may make the decoder copy out of the dynamic table:
 * the names that literals with incremental indexing take from it by index
 * are copied into the new entries, and their octets in one block may come
 * to HPACK_DECODER_COPY_PER_OCTET per octet of the block and
 * HPACK_DECODER_COPY_BASE more.  An encoder that refers to names of up to
 * 64 octets stays below it; without it a dynamic name nearly as large as
 * the table could be copied once per 2 octets of the block.
 */
#define HPACK_DECODER_COPY_PER_OCTET	((size_t)32U)
#define HPACK_DECODER_COPY_BASE		((size_t)4096U)

/* The largest table a decoder may be started with (hpack_decoder_init), in octets. */
#define HPACK_DECODER_LIMIT_MAX	((size_t)1024U * 1024U)

/*
 * The largest table an encoder may use (hpack_encoder_init), in octets:
 * the initial value of SETTINGS_HEADER_TABLE_SIZE (RFC 9113 6.5.2), which
 * every HTTP/2 decoder supports.
 * Value referenced: RFC 9113 section 6.5.2 (the initial value of
 * SETTINGS_HEADER_TABLE_SIZE).
 */
#define HPACK_ENCODER_SIZE_MAX	((size_t)4096U)

/* The indexing a field is given (RFC 7541 6.2); the encoder reads it and the decoder reports it. */
#define HPACK_INDEX		0U	/* indexed, or a literal with incremental indexing (6.1, 6.2.1) */
#define HPACK_NO_INDEX		1U	/* a literal without indexing (6.2.2) */
#define HPACK_NEVER_INDEX	2U	/* a literal never indexed, which intermediaries keep (6.2.3) */

/* How an encoder codes its string literals (hpack_encoder_set_huffman, RFC 7541 5.2). */
#define HPACK_HUFFMAN_AUTO	0	/* the Huffman code when it is shorter than the octets (the default) */
#define HPACK_HUFFMAN_NEVER	1	/* the raw octets */
#define HPACK_HUFFMAN_ALWAYS	2	/* the Huffman code */

/*
 * One field: a name and a value, and its indexing.
 *
 * The views are octets owned by whoever made the field: for a decoded
 * field the decoder's table or the caller's scratch buffer, valid only
 * during the sink's call; for a field given to the encoder the caller's,
 * valid during the call.  name may be NULL when name_length is 0, and
 * value when value_length is 0.  indexing is one of HPACK_INDEX,
 * HPACK_NO_INDEX and HPACK_NEVER_INDEX.
 */
struct hpack_field {
	const uint8_t *name;
	size_t name_length;
	const uint8_t *value;
	size_t value_length;
	unsigned indexing;
};

/* One entry of a dynamic table; hpack.c defines it (its name and value in one allocation). */
struct hpack_entry;

/*
 * A dynamic table (RFC 7541 2.3.2, 4): the entries a decoder or an
 * encoder has indexed, the newest first.
 *
 * entries is a ring of capacity slots, allocated when the table is
 * started and never grown: capacity is limit / HPACK_ENTRY_OVERHEAD + 1,
 * more than the entries limit octets can ever hold (each entry is at least
 * 32).  first is the slot of the newest entry, and the count entries
 * follow it in the ring, older and older.  size is the sum of the
 * entries' sizes (name + value + 32, RFC 7541 4.1) and never exceeds
 * max_size; max_size is the size allowed now (the last dynamic table size
 * update, RFC 7541 6.3) and never exceeds limit; limit is the most
 * max_size may become.  Each entry's octets are the table's own (one
 * malloc per entry), freed when the entry is evicted or the table
 * released.  All of it is the owner's (the decoder or the encoder) and is
 * written only by hpack.c.
 */
struct hpack_table {
	struct hpack_entry *entries;
	size_t capacity;
	size_t first;
	size_t count;
	size_t size;
	size_t max_size;
	size_t limit;
};

/*
 * The decoding context of one connection's field blocks from the peer
 * (RFC 7541 2.2): its dynamic table, which lives as long as the
 * connection.  block_started is set by hpack_decode_block once a field
 * representation came in the block being decoded (a size update may no
 * longer come); it is the decoder's own.
 */
struct hpack_decoder {
	struct hpack_table table;
	int block_started;
};

/*
 * The encoding context of one connection's field blocks to the peer.
 *
 * table is the encoder's dynamic table; its limit is own_size, and its
 * max_size the size it uses now: the smaller of own_size and peer_limit,
 * the decoder's SETTINGS_HEADER_TABLE_SIZE (4096 until the peer says
 * otherwise, RFC 9113 4.3.1).  When max_size changes the next block
 * starts with dynamic table size updates (RFC 7541 4.2): update_due is
 * set, update_min is the smallest max_size the changes since the last
 * block reached (the size before the first change is not counted) and
 * update_to the max_size now.  huffman is one of HPACK_HUFFMAN_*.
 *
 * pending, evicted, evicted_count and added are the undo record of the
 * last block, kept from hpack_encode_block until hpack_encoder_commit or
 * hpack_encoder_rollback so that a block the caller cannot send leaves
 * the encoder as it was.  pending is 1 between those calls, else 0.
 * added is the number of entries the block added that are still in the
 * table (the newest ones).  evicted holds, in the order they were evicted
 * (the oldest first), the entries the block evicted that were in the
 * table when the block started, their octets still owned; an entry the
 * block both added and evicted is freed when it is evicted and added
 * drops by one, so evicted never holds one.  evicted_count is thus at
 * most the number of entries at the start of the block, which is below
 * table.capacity, the room of evicted.  Outside a pending block
 * evicted_count and added are 0.  The pending size updates (update_due,
 * update_min, update_to) are cleared by the commit only.
 */
struct hpack_encoder {
	struct hpack_table table;
	size_t own_size;
	size_t peer_limit;
	size_t update_min;
	size_t update_to;
	int update_due;
	int huffman;
	int pending;
	struct hpack_entry *evicted;
	size_t evicted_count;
	size_t added;
};

/*
 * Receives one decoded field (hpack_decode_block): context is the
 * caller's, field the field (its views valid only during the call, its
 * indexing the representation it came in).  Returns 0 to go on, or an
 * errno value, which stops the calls for the rest of the block (the block
 * is still decoded, for the table) and becomes the block's result.
 */
typedef int (*hpack_sink)(void *context, const struct hpack_field *field);

/*
 * Starts a decoder whose dynamic table may hold up to limit octets: the
 * SETTINGS_HEADER_TABLE_SIZE the connection's client sends (65536).
 *
 * max_size starts at limit, not at the protocol's 4096: RFC 9113 4.3.1
 * gives the new maximum effect once the peer acknowledges the setting, and
 * RFC 7541 6.3 accepts size updates up to it from then on, but a decoder
 * that keeps a larger table than the encoder still decodes every block
 * the same way (the encoder's indices all lie in the newest entries, which
 * both tables hold), and accepting a size update up to limit a little
 * early harms nothing.  The ring of the table (limit / 32 + 1 entries) is
 * allocated here.
 *
 * decoder: not NULL; its previous content is ignored.  limit: 0 to
 * HPACK_DECODER_LIMIT_MAX.
 * Returns 0 with the decoder started (an empty table); EINVAL (limit above
 * HPACK_DECODER_LIMIT_MAX) or ENOMEM with the decoder all zero (releasing
 * it is harmless).
 */
int hpack_decoder_init(struct hpack_decoder *decoder, size_t limit);

/*
 * Frees what a decoder holds (its entries and the ring) and leaves it all
 * zero.  decoder: not NULL; a decoder already released or all zero is
 * fine (nothing to free).
 */
void hpack_decoder_release(struct hpack_decoder *decoder);

/*
 * Decodes one whole field block (RFC 7541 3): the fragments of a HEADERS
 * frame and its CONTINUATION frames, joined.  Each field goes to sink in
 * the block's order (RFC 7541 2.1), and the dynamic table changes as each
 * representation is processed (RFC 7541 3.2, 4.3, 4.4).
 *
 * decoder: started (hpack_decoder_init), not failed.  block: size octets
 * (NULL when size is 0); an empty block is a block of no fields.
 * list_limit: the most octets of the decoded field list, counting each
 * field as name + value + 32 (RFC 9113 6.5.2, SETTINGS_MAX_HEADER_LIST_SIZE).
 * scratch: a buffer of the caller's, used to hold a field's
 * Huffman-decoded name and value while sink is called; it is cleared per
 * field, grows to at most 8/5 of size (the shortest Huffman code is 5
 * bits), and is the caller's to release.  sink: not NULL; context is given
 * to it.
 *
 * Rules of the representations, each a decoding error (EPROTO) when
 * broken:
 *  - an index of 0 (RFC 7541 6.1) or past the static and the dynamic
 *    table (2.3.3);
 *  - a dynamic table size update after a field of the block (4.2: it must
 *    come at the start of a block; any number of them may lead), or above
 *    the table's limit (6.3);
 *  - an integer above HPACK_INTEGER_LIMIT or with more than
 *    HPACK_INTEGER_BYTES continuation octets (5.1, 7.4);
 *  - a string whose length runs past the end of the block, or a block
 *    that ends inside a representation;
 *  - a Huffman string with the EOS symbol, with padding of 8 bits or more,
 *    or with padding that is not all ones (5.2).
 * A literal with incremental indexing whose name is that of an entry the
 * insertion evicts keeps the name it referred to (4.4); an entry larger
 * than max_size empties the table and is not added (4.4).
 *
 * Once the decoded list passes list_limit, sink is no longer called; the
 * rest of the block is still decoded so the table stays in step with the
 * peer's encoder, and the call returns E2BIG.  The same goes on after
 * sink returns an error (the call returns that error).  The first of these
 * two results is the one returned.
 *
 * The names that literals with incremental indexing take from the dynamic
 * table by index are copied into the new entries; once the octets so
 * copied in one block pass size * HPACK_DECODER_COPY_PER_OCTET +
 * HPACK_DECODER_COPY_BASE, decoding stops at that literal before its
 * field goes to sink, and the call returns EOVERFLOW at once, in place of
 * E2BIG or an error of sink.
 *
 * Returns 0 (every field given to sink); E2BIG or the sink's error (the
 * table in step, the decoder usable); EPROTO, EOVERFLOW or ENOMEM (the
 * table is undefined: the decoder must only be released, and HTTP/2 ends
 * the connection with COMPRESSION_ERROR, ENHANCE_YOUR_CALM or
 * INTERNAL_ERROR).  EINVAL for a NULL
 * decoder, sink or scratch, or a NULL block with a size other than 0
 * (nothing decoded, the table unchanged).
 * RFC 7541 3, 4, 5, 6.
 */
int hpack_decode_block(struct hpack_decoder *decoder, const uint8_t *block, size_t size, size_t list_limit,
    struct wb_buffer *scratch, hpack_sink sink, void *context);

/*
 * Starts an encoder whose dynamic table holds up to size octets of its
 * own choice (HTTP/2's client uses 4096).  The size it uses is the smaller
 * of size and the peer's limit (4096 until hpack_encoder_set_peer_limit
 * says otherwise); when that is below 4096, the size the peer's decoder
 * starts with (RFC 9113 4.3.1), the first block announces it (update_due
 * is set).  The ring of the table and the room of the undo record
 * (size / 32 + 1 entries each) are allocated here.  The strings are coded
 * HPACK_HUFFMAN_AUTO.
 *
 * encoder: not NULL; its previous content is ignored.  size: 0 to
 * HPACK_ENCODER_SIZE_MAX.
 * Returns 0 with the encoder started (an empty table); EINVAL (size above
 * HPACK_ENCODER_SIZE_MAX) or ENOMEM with the encoder all zero.
 */
int hpack_encoder_init(struct hpack_encoder *encoder, size_t size);

/*
 * Frees what an encoder holds (its entries, the ring and the undo record,
 * with the entries a pending block evicted) and leaves it all zero.
 * encoder: not NULL; one already released or all zero is fine, and so is
 * one with a pending block.
 */
void hpack_encoder_release(struct hpack_encoder *encoder);

/*
 * Takes the peer decoder's SETTINGS_HEADER_TABLE_SIZE (RFC 9113 6.5.2):
 * the size the encoder uses becomes min(own_size, limit).  When it
 * becomes smaller, entries are evicted from the end of the table at once
 * (RFC 7541 4.3).  When it changes, the next block starts with the
 * announcement (RFC 7541 4.2, 6.3): two dynamic table size updates (the
 * smallest size the changes since the last block reached, then the size
 * now) when that smallest is below the size now, else one (the size now).  The HTTP/2 layer calls this when it applies the
 * peer's SETTINGS, before it queues the acknowledgement, so every block
 * encoded afterwards follows the acknowledgement on the wire (RFC 7541
 * 4.2: the update follows a settings acknowledgement).
 *
 * encoder: started, without a pending block (the HTTP/2 layer commits or
 * rolls back a block before it returns to its caller, so this holds).
 * limit: any value (a value above own_size changes nothing past
 * own_size).  Cannot fail: evicting frees memory only.
 */
void hpack_encoder_set_peer_limit(struct hpack_encoder *encoder, size_t limit);

/*
 * Sets how the encoder codes its string literals: mode is one of
 * HPACK_HUFFMAN_AUTO, HPACK_HUFFMAN_NEVER and HPACK_HUFFMAN_ALWAYS (the
 * tests compare blocks with RFC 7541 Appendix C.3, raw octets, and C.4,
 * Huffman).  Another value is taken as HPACK_HUFFMAN_AUTO.  encoder:
 * started.
 */
void hpack_encoder_set_huffman(struct hpack_encoder *encoder, int mode);

/*
 * Appends one field block's representations to out (RFC 7541 3, 6): the
 * pending dynamic table size updates first (hpack_encoder_set_peer_limit),
 * then each field in order (RFC 7541 2.1):
 *  - a field HPACK_INDEX that a table holds with the same name and value:
 *    an indexed field (6.1), the static table's index first, else the
 *    newest dynamic entry's;
 *  - else a literal of the field's indexing (6.2.1, 6.2.2, 6.2.3), its
 *    name by index when a table holds the name (the static table's
 *    first), else as a string;
 *  - a field HPACK_INDEX whose entry (name + value + 32) is larger than
 *    the table's max_size is written as HPACK_NO_INDEX instead (adding it
 *    would empty the table, RFC 7541 4.4).
 * The table changes field by field as the peer's decoder will change it:
 * an entry a field adds is index 62 for the next field, and an entry it
 * evicts is gone for the next field.  Strings are coded as the encoder's
 * huffman mode says (HPACK_HUFFMAN_AUTO: the Huffman code when strictly
 * shorter).
 *
 * encoder: started.  fields: count fields (NULL when count is 0); names
 * must already be in lower case (RFC 9113 8.2; the caller checks, h2-fields.h),
 * indexing one of HPACK_INDEX, HPACK_NO_INDEX, HPACK_NEVER_INDEX (another
 * value is taken as HPACK_NO_INDEX); name and value lengths each at most
 * HPACK_INTEGER_LIMIT.  out: the caller's buffer, appended to.
 *
 * The block is encoded in two steps so that the caller can undo it when
 * what it does with the octets fails (the HTTP/2 layer queues them as
 * frames, which needs memory, RFC 9113 4.3: a block the peer never
 * receives must not change the table).  hpack_encode_block appends the
 * block and leaves the encoder pending, with the undo record (struct
 * hpack_encoder); the caller then calls hpack_encoder_commit once the
 * block is sure to be sent, or hpack_encoder_rollback when it is not.  No
 * other function but hpack_encoder_release may be called on a pending
 * encoder.
 *
 * Returns 0 with the block appended and the encoder pending; ENOMEM with
 * out cut back to its length at the call and the encoder as it was, not
 * pending (the rollback is done here); EINVAL (a NULL encoder or out, a
 * NULL fields with a count, a length above HPACK_INTEGER_LIMIT, an
 * encoder already pending) with nothing changed.
 */
int hpack_encode_block(struct hpack_encoder *encoder, const struct hpack_field *fields, size_t count, struct wb_buffer *out);

/*
 * Makes the pending block final: frees the entries it evicted, clears
 * the pending size updates and the undo record (evicted_count and added
 * become 0, pending 0).  encoder: started; one not pending is left as it
 * is.  Cannot fail.
 */
void hpack_encoder_commit(struct hpack_encoder *encoder);

/*
 * Undoes the pending block: removes (and frees) the added newest entries,
 * puts the evicted entries back at the oldest end of the table, the last
 * evicted first, so the table holds what it held when the block started
 * (its entries, their order, size), keeps the pending size updates for the
 * next block, and clears the undo record (pending 0).  The block's octets
 * the caller appended are its own to cut back.  encoder: started; one not
 * pending is left as it is.  Cannot fail: the ring has room for every
 * entry put back and nothing is allocated.
 */
void hpack_encoder_rollback(struct hpack_encoder *encoder);

/*
 * The number of octets the Huffman code of size octets takes (RFC 7541
 * 5.2, Appendix B): the sum of the symbols' code lengths, rounded up to
 * whole octets.  bytes: size octets (NULL when size is 0).  Cannot fail;
 * size is at most HPACK_INTEGER_LIMIT, so the sum of bits (at most 30 per
 * octet) fits a size_t.
 */
size_t hpack_huffman_length(const uint8_t *bytes, size_t size);

/*
 * Appends the Huffman code of size octets to out, the last octet padded
 * with the most significant bits of the EOS code (all ones, RFC 7541 5.2).
 * bytes: size octets (NULL when size is 0), at most HPACK_INTEGER_LIMIT.
 * Returns 0; ENOMEM with out cut back to its length at the call; EINVAL
 * for a NULL out or a size above HPACK_INTEGER_LIMIT.
 */
int hpack_huffman_encode(const uint8_t *bytes, size_t size, struct wb_buffer *out);

/*
 * Appends the octets a Huffman-coded string decodes to (RFC 7541 5.2,
 * Appendix B) to out.  bytes: size octets of untrusted input (NULL when
 * size is 0); the output is at most size * 8 / 5 octets.  Returns 0;
 * EPROTO (the EOS symbol, padding of 8 bits or more, padding that is not
 * all ones) or ENOMEM, each with out cut back to its length at the call;
 * EINVAL for a NULL out.
 */
int hpack_huffman_decode(const uint8_t *bytes, size_t size, struct wb_buffer *out);

#endif
