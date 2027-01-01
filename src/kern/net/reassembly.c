/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reassembly of fragmented IP datagrams, shared by the IP families.
 *
 * A family parses its own fragments and hands each one here with the key
 * of its datagram: the family, the device it came in on, the source and
 * destination addresses, the identification and the protocol.  A record
 * keeps the packets of one datagram as a list in the order of their
 * offsets, chained through packet->next.  Each piece's offset is kept in
 * packet->l4_offset, a field nothing reads between a packet's arrival and
 * its reassembly; its length is packet->length.  When the record holds the
 * whole, the pieces are copied into one packet after the offset-zero
 * fragment's header.
 *
 * A record lasts the family's time from its first fragment.  When it runs
 * out with the offset-zero fragment kept, that fragment goes to the family,
 * which answers it with a Time Exceeded.  Overlapping fragments throw the
 * whole datagram away, and the record stays, empty and dead, for the
 * family's dead time (never past its own time), so that the datagram's
 * later fragments are thrown away too (RFC 5722); an exact duplicate is
 * the one exception, dropped alone.  The pieces' ECN codepoints are merged
 * as RFC 3168 section 5.3 says.
 *
 * A datagram is reassembled only as large as one packet holds, and a TCP
 * segment only as large as a standard packet holds, so that fragments
 * cannot make the connections queue jumbo packets.  The records, the
 * fragments a record keeps, the fragments kept and the jumbo packets among
 * them are bounded, in all and (but for the jumbo ones) for one source
 * (reassembly.h).  A source at its own bound pushes out its own records:
 * its oldest dead one, else its oldest live one however young.  At a bound
 * on all, the oldest record makes way, a dead one first, but not one whose
 * first fragment came less than a second ago: a stream of new datagrams
 * cannot push out one whose fragments are still arriving; failing that the
 * source's own oldest record makes way, and failing that the fragment that
 * came is dropped.
 *
 * One lock covers the records.  Nothing is freed, sent or referenced
 * while it is held: what leaves a record is chained and freed after.
 */

#include "reassembly.h"

#include "kern/net/net-device.h"
#include "kern/lock.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* How long after its first fragment a live record is kept from making way for another. */
#define REASSEMBLY_YOUNG_MS		1000U

/* The protocol whose datagrams are held to a standard packet. */
#define REASSEMBLY_PROTOCOL_TCP		6U

/*
 * The ECN codepoints (RFC 3168 section 5) as the bits of a set of those a
 * datagram's pieces came with.
 */
#define REASSEMBLY_ECN_NOT_ECT		0x1U
#define REASSEMBLY_ECN_CE		0x8U

/* What a fragment's arrival came to. */
#define REASSEMBLY_KEPT			1U	/* kept in its record, the datagram not yet whole */
#define REASSEMBLY_DROPPED		2U	/* not kept: a duplicate, no room, or its datagram is dead */
#define REASSEMBLY_WHOLE		3U	/* kept, and its datagram is whole */

/* What keeping one more fragment is short of. */
#define REASSEMBLY_SHORT_NONE		0U	/* nothing: there is room */
#define REASSEMBLY_SHORT_SOURCE		1U	/* a fragment: the source's are at their bound */
#define REASSEMBLY_SHORT_JUMBO		2U	/* a jumbo packet: the jumbo ones kept are at their bound */
#define REASSEMBLY_SHORT_ANY		3U	/* a fragment: those kept in all are at their bound */

/*
 * One datagram being reassembled, or a dead one whose fragments are thrown
 * away until it runs out.  Its pieces are a list from head to tail in the
 * order of their offsets and never overlap; jumbo counts the jumbo packets
 * among them.  The end is known once the last fragment came; the
 * offset-zero fragment gives the header's length, the upper layer, whether
 * it may be quoted in a Time Exceeded, and what the family goes on with.
 * ecn is the set of the pieces' ECN codepoints.
 */
struct reassembly_record {
	int used;
	int dead;
	struct reassembly_key key;
	uint64_t arrived_ms;
	uint64_t expire_ms;
	int end_known;
	unsigned end;
	unsigned received;
	int first_known;
	size_t header_length;
	uint8_t upper;
	int quotable;
	uint8_t next_header;
	size_t field;
	unsigned ecn;
	unsigned count;
	unsigned jumbo;
	struct packet_buf *head;
	struct packet_buf *tail;
};

/*
 * Guards the records and the counts below.  Taken by the input and the
 * timer (the network worker) and by a device going away, with no other
 * lock of the stack held.
 */
static struct spinlock reassembly_lock;

/*
 * The records.  A record with used 0 is free; a dead one keeps its key and
 * no pieces.  Emptied at boot, filled by the input, emptied by the timer,
 * by a datagram made whole, by a record making way, and by a device going
 * away.
 */
static struct reassembly_record reassembly_records[REASSEMBLY_RECORDS];

/*
 * The records in use, so that the timer and the deadline, run on every pass
 * of the network worker, look at none when there is none.
 */
static unsigned reassembly_records_used;

/*
 * The fragments kept in all the records (the sum of their counts) and the
 * jumbo packets among them (the sum of their jumbo counts), kept at most
 * REASSEMBLY_HELD and REASSEMBLY_HELD_JUMBO so that the packet pool keeps
 * the rest for everything else.
 */
static unsigned reassembly_held;
static unsigned reassembly_held_jumbo;

static struct reassembly_record *reassembly_find_locked(const struct reassembly_key *key);
static struct reassembly_record *reassembly_take_locked(const struct reassembly_key *key, uint64_t now_ms, struct packet_buf **release);
static int reassembly_same_source(const struct reassembly_key *first, const struct reassembly_key *second);
static unsigned reassembly_place_locked(struct reassembly_record *record, const struct reassembly_fragment *fragment, uint64_t now_ms, struct packet_buf **release);
static int reassembly_room_locked(const struct reassembly_record *keep, int jumbo, uint64_t now_ms, struct packet_buf **release);
static unsigned reassembly_shortage_locked(const struct reassembly_key *key, int jumbo);
static struct reassembly_record *reassembly_expired_locked(uint64_t now_ms);
static void reassembly_kill_locked(struct reassembly_record *record, uint64_t now_ms, struct packet_buf **release);
static void reassembly_empty_locked(struct reassembly_record *record, struct packet_buf **release);
static void reassembly_unchain_locked(struct reassembly_record *record, struct packet_buf **release);
static void reassembly_forget_locked(struct reassembly_record *record);
static int reassembly_assemble(struct reassembly_record *record, struct reassembly_whole *whole);
static void reassembly_release(struct packet_buf *release);

/*
 * Initializes the reassembly: no records, nothing kept.
 */
void
reassembly_init(
	void)
{
	/* The lock, and empty records. */
	spin_init(&reassembly_lock, LOCK_RANK_NETWORK, "IP fragments");
	kern_memset(reassembly_records, 0, sizeof(reassembly_records));
	reassembly_records_used = 0U;
	reassembly_held = 0U;
	reassembly_held_jumbo = 0U;
}

/*
 * Takes a fragment into the record of its datagram and consumes its packet.
 * Returns 0 with *whole when the fragment made the datagram whole,
 * EINPROGRESS when it was kept, EINVAL when it was dropped, or ENOBUFS when
 * no packet for the whole was had or the pieces' ECN codepoints did not go
 * together.
 */
int
reassembly_input(
	const struct reassembly_key *key,
	const struct reassembly_fragment *fragment,
	uint64_t now_ms,
	struct reassembly_whole *whole)
{
	struct reassembly_record *record;
	struct reassembly_record made;
	struct packet_buf *arrived;
	struct packet_buf *release;
	unsigned long irq;
	unsigned outcome;
	int error;

	/* The fragment's packet, and the outcome of a fragment no record takes. */
	arrived = fragment->packet;
	release = NULL;
	outcome = REASSEMBLY_DROPPED;

	/*
	 * The fragment placed in its datagram's record, made when it is the
	 * first to come (or dropped when no record can make way); a whole
	 * datagram's record is copied out and freed.
	 */
	irq = spin_lock_irqsave(&reassembly_lock);

	/* Finds the record its datagram already has. */
	record = reassembly_find_locked(key);

	/* The first fragment of a datagram starts a record, if one is free or can make way. */
	if (record == NULL) {
		record = reassembly_take_locked(key, now_ms, &release);

		/* A record taken is filled with the datagram's key and its time. */
		if (record != NULL) {
			record->used = 1;
			record->key = *key;
			record->arrived_ms = now_ms;
			record->expire_ms = now_ms + key->family->timeout_ms;
			reassembly_records_used++;
		}
	}

	/* A live record takes the fragment; a dead one drops it. */
	if (record != NULL && !record->dead)
		outcome = reassembly_place_locked(record, fragment, now_ms, &release);

	/* A datagram made whole is copied out of its record, which is freed. */
	if (outcome == REASSEMBLY_WHOLE) {
		made = *record;
		reassembly_forget_locked(record);
	}

	spin_unlock_irqrestore(&reassembly_lock, irq);

	/* What left the records, freed now that the lock is let go. */
	reassembly_release(release);

	/* A fragment not kept. */
	if (outcome == REASSEMBLY_DROPPED) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/* A fragment kept, its datagram still waiting for others. */
	if (outcome == REASSEMBLY_KEPT)
		return EINPROGRESS;

	/* The whole datagram in one packet; its pieces are freed. */
	error = reassembly_assemble(&made, whole);
	if (error != 0)
		return error;

	/* Succeeded: the datagram is whole. */
	return 0;
}

/*
 * Runs the reassembly's timer: each record whose time is up is emptied, and
 * a live one that kept its offset-zero fragment gives it to its family for
 * the Time Exceeded.
 */
void
reassembly_timer_run(
	uint64_t now_ms)
{
	const struct reassembly_family *family;
	struct reassembly_record *record;
	struct packet_buf *first;
	struct packet_buf *release;
	unsigned long irq;

	/* One record that ran out at a time, so that the family is called with the lock let go. */
	for (;;) {
		first = NULL;
		release = NULL;
		family = NULL;
		irq = spin_lock_irqsave(&reassembly_lock);

		record = reassembly_expired_locked(now_ms);

		/* The record emptied, its quotable offset-zero fragment kept back for the answer. */
		if (record != NULL) {
			family = record->key.family;

			/* The offset-zero fragment, when kept, is the first piece. */
			if (!record->dead && record->first_known && record->quotable) {
				first = record->head;
				record->head = first->next;
				first->next = NULL;
				first->l4_offset = PACKET_OFFSET_NONE;
			}

			/* The other pieces go with the record, each chained to be freed. */
			reassembly_empty_locked(record, &release);
		}

		spin_unlock_irqrestore(&reassembly_lock, irq);

		/* No record is left that ran out. */
		if (record == NULL)
			return;

		/* The pieces freed. */
		reassembly_release(release);

		/* The family answers, and consumes the fragment. */
		if (first != NULL)
			family->timed_out(first);
	}
}

/*
 * Gives the time in milliseconds since boot at which the first record runs
 * out (0 for none).
 */
uint64_t
reassembly_deadline(
	void)
{
	unsigned long irq;
	unsigned index;
	uint64_t deadline;

	/* The earliest time of the records in use. */
	deadline = 0U;
	irq = spin_lock_irqsave(&reassembly_lock);

	/* Each record in use. */
	for (index = 0U; reassembly_records_used != 0U && index < REASSEMBLY_RECORDS; index++) {
		/* A free record has no time. */
		if (!reassembly_records[index].used)
			continue;

		/* The earliest time so far, or this one when it is earlier. */
		if (deadline == 0U || reassembly_records[index].expire_ms < deadline)
			deadline = reassembly_records[index].expire_ms;
	}

	spin_unlock_irqrestore(&reassembly_lock, irq);

	/* Succeeded: the earliest, or none. */
	return deadline;
}

/*
 * Forgets the datagrams that came in on a device going away, and frees
 * their fragments (and the device references they hold).
 */
void
reassembly_purge_device(
	struct net_device *device)
{
	struct packet_buf *release;
	unsigned long irq;
	unsigned index;

	/* The device's records emptied. */
	release = NULL;
	irq = spin_lock_irqsave(&reassembly_lock);

	/* Each record in use. */
	for (index = 0U; index < REASSEMBLY_RECORDS; index++) {
		/* A record free, or of another device, stays. */
		if (!reassembly_records[index].used || reassembly_records[index].key.device != device)
			continue;

		/* The device's record emptied, its fragments chained to be freed. */
		reassembly_empty_locked(&reassembly_records[index], &release);
	}

	spin_unlock_irqrestore(&reassembly_lock, irq);

	/* Their fragments freed. */
	reassembly_release(release);
}

/* Finds the record of a datagram by its key (NULL for none). */
static struct reassembly_record *
reassembly_find_locked(
	const struct reassembly_key *key)
{
	struct reassembly_record *record;
	unsigned index;
	int different;

	/* Each record in use, by its family, device, identification, protocol and addresses. */
	for (index = 0U; index < REASSEMBLY_RECORDS; index++) {
		record = &reassembly_records[index];

		/* A record free, or of another family, device, identification or protocol, is not the one. */
		if (!record->used ||
		    record->key.family != key->family ||
		    record->key.device != key->device ||
		    record->key.identification != key->identification ||
		    record->key.protocol != key->protocol)
			continue;

		/* A record of another source is not the one. */
		different = kern_memcmp(record->key.source, key->source, sizeof(key->source));
		if (different != 0)
			continue;

		/* A record with this destination as well is the one. */
		different = kern_memcmp(record->key.destination, key->destination, sizeof(key->destination));
		if (different == 0)
			return record;
	}

	/* None has the key. */
	return NULL;
}

/*
 * Takes a record for a new datagram of key's source, emptying one to make
 * way when none is free.  A source at its bound of records gives up its
 * own: its oldest dead one, else its oldest live one, young or not.  Else
 * the oldest dead record, else the oldest live one that is not young, else
 * the source's own oldest.  Its fragments are chained on *release.  Returns
 * NULL when none may make way.
 */
static struct reassembly_record *
reassembly_take_locked(
	const struct reassembly_key *key,
	uint64_t now_ms,
	struct packet_buf **release)
{
	struct reassembly_record *record;
	struct reassembly_record *free_record;
	struct reassembly_record *oldest_dead;
	struct reassembly_record *oldest_live;
	struct reassembly_record *own_dead;
	struct reassembly_record *own_live;
	unsigned index;
	unsigned own;
	int same;

	/* A free record, and the oldest records that may make way: of all, and of this source. */
	free_record = NULL;
	oldest_dead = NULL;
	oldest_live = NULL;
	own_dead = NULL;
	own_live = NULL;
	own = 0U;
	for (index = 0U; index < REASSEMBLY_RECORDS; index++) {
		record = &reassembly_records[index];

		/* The first free record is kept in view. */
		if (!record->used) {
			if (free_record == NULL)
				free_record = record;
			continue;
		}

		/* The source's own records are counted, and the oldest of each kind kept. */
		same = reassembly_same_source(&record->key, key);
		if (same) {
			own++;
			if (record->dead) {
				if (own_dead == NULL || record->arrived_ms < own_dead->arrived_ms)
					own_dead = record;
			} else if (own_live == NULL || record->arrived_ms < own_live->arrived_ms) {
				own_live = record;
			}
		}

		/* A dead record, or a live one that is not young, may make way for any source. */
		if (record->dead) {
			/* The oldest dead record so far. */
			if (oldest_dead == NULL || record->arrived_ms < oldest_dead->arrived_ms)
				oldest_dead = record;
		} else if (now_ms - record->arrived_ms >= REASSEMBLY_YOUNG_MS) {
			/* The oldest live record that is not young so far. */
			if (oldest_live == NULL || record->arrived_ms < oldest_live->arrived_ms)
				oldest_live = record;
		}
	}

	/* A source at its bound gives up its own record, dead first. */
	if (own >= REASSEMBLY_RECORDS_SOURCE) {
		record = own_dead;
		if (record == NULL)
			record = own_live;
	} else {
		/* A free record is taken at once. */
		if (free_record != NULL)
			return free_record;

		/* A dead record makes way before an old live one, and either before the source's own young one. */
		record = oldest_dead;
		if (record == NULL)
			record = oldest_live;
		if (record == NULL)
			record = own_live;
	}

	/* No record may make way. */
	if (record == NULL)
		return NULL;

	/* The record chosen emptied, its fragments chained to be freed. */
	reassembly_empty_locked(record, release);

	/* Succeeded: the record made free. */
	return record;
}

/* Tells whether two keys are of one source: the same family and source address. */
static int
reassembly_same_source(
	const struct reassembly_key *first,
	const struct reassembly_key *second)
{
	int different;

	/* A datagram of another family is of another source. */
	if (first->family != second->family)
		return 0;

	/* The addresses decide. */
	different = kern_memcmp(first->source, second->source, sizeof(first->source));
	if (different != 0)
		return 0;

	/* Succeeded: one source. */
	return 1;
}

/*
 * Places an arriving fragment in its datagram's live record: kept, dropped
 * as an exact duplicate, or, on an overlap, a contradiction or a bound
 * reached, the whole datagram killed and the fragment dropped.  What leaves
 * the records is chained on *release.  Returns REASSEMBLY_KEPT,
 * REASSEMBLY_DROPPED or REASSEMBLY_WHOLE.
 */
static unsigned
reassembly_place_locked(
	struct reassembly_record *record,
	const struct reassembly_fragment *fragment,
	uint64_t now_ms,
	struct packet_buf **release)
{
	struct packet_buf *previous;
	struct packet_buf *following;
	struct packet_buf *last;
	struct packet_buf *packet;
	unsigned length;
	unsigned end;
	unsigned furthest;
	size_t header_length;
	size_t largest;
	uint8_t upper;
	int jumbo;
	int different;
	int room;

	/* The fragment's packet, its length, and where its data ends. */
	packet = fragment->packet;
	length = (unsigned)packet->length;
	end = fragment->offset + length;

	/* A packet with more than a standard packet's storage is a jumbo one. */
	jumbo = 0;
	if (packet->capacity > PACKET_BUF_STORAGE_SIZE)
		jumbo = 1;

	/* The furthest any fragment reaches, this one's included: the last piece reaches furthest of those kept. */
	last = record->tail;
	furthest = end;
	if (record->count != 0U && last->l4_offset + (unsigned)last->length > furthest)
		furthest = last->l4_offset + (unsigned)last->length;

	/* The header and the upper layer, once the offset-zero fragment says (the family's smallest header until then). */
	header_length = record->key.family->header_min;
	upper = 0U;
	if (record->first_known) {
		header_length = record->header_length;
		upper = record->upper;
	}

	/* This fragment, when it is the offset-zero one, says it itself. */
	if (fragment->offset == 0U) {
		header_length = fragment->header_length;
		upper = fragment->upper;
	}

	/* The reassembled packet must fit its family's length field and one packet, and a TCP segment's a standard one. */
	largest = record->key.family->largest;
	if (largest > REASSEMBLY_LARGEST)
		largest = REASSEMBLY_LARGEST;
	if (upper == REASSEMBLY_PROTOCOL_TCP)
		largest = REASSEMBLY_TCP_LARGEST;

	/* A datagram too large for that is killed. */
	if (header_length + furthest > largest) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* The last fragment fixes the end: another end, or a fragment beyond it, contradicts it. */
	if (!fragment->more) {
		/* A second last fragment with another end: the datagram is killed. */
		if (record->end_known && end != record->end) {
			reassembly_kill_locked(record, now_ms, release);
			return REASSEMBLY_DROPPED;
		}

		/* A piece already kept that reaches beyond this end: the datagram is killed. */
		if (furthest > end) {
			reassembly_kill_locked(record, now_ms, release);
			return REASSEMBLY_DROPPED;
		}
	} else if (record->end_known && end > record->end) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/*
	 * Where it goes: after the pieces that start before it.  Fragments
	 * mostly come in order, so one past the last piece goes at the end at
	 * once; a duplicate or an overlap is found by walking the list.
	 */
	previous = NULL;
	following = record->head;
	if (last != NULL &&
	    fragment->offset > last->l4_offset &&
	    fragment->offset >= last->l4_offset + (unsigned)last->length) {
		previous = last;
		following = NULL;
	}

	/* The first piece that starts at or after it. */
	while (following != NULL && following->l4_offset < fragment->offset) {
		previous = following;
		following = following->next;
	}

	/*
	 * A piece at the same place and of the same length: an exact duplicate
	 * is dropped alone, another is an overlap.  A last fragment where the
	 * kept piece said more follow (the end is not known) contradicts it.
	 */
	if (following != NULL &&
	    following->l4_offset == fragment->offset &&
	    following->length == length) {
		/* Compares the two pieces' bytes. */
		different = kern_memcmp(following->data, packet->data, length);

		/* The same bytes, saying nothing new of the end: an exact duplicate, dropped alone. */
		if (different == 0 && (fragment->more || record->end_known))
			return REASSEMBLY_DROPPED;

		/* Other bytes in the same place, or another word on the end: the datagram is killed. */
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* The piece before it must end where it starts or earlier (RFC 5722). */
	if (previous != NULL && previous->l4_offset + (unsigned)previous->length > fragment->offset) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* The piece after it must start where it ends or later (RFC 5722). */
	if (following != NULL && end > following->l4_offset) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* A datagram cut in more pieces than a record keeps. */
	if (record->count >= REASSEMBLY_PIECES) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* Room among the fragments kept in all (and the jumbo packets), made by older datagrams. */
	room = reassembly_room_locked(record, jumbo, now_ms, release);
	if (!room) {
		reassembly_kill_locked(record, now_ms, release);
		return REASSEMBLY_DROPPED;
	}

	/* The piece kept in its place, its offset on the packet. */
	packet->l4_offset = (uint16_t)fragment->offset;
	packet->next = following;
	if (previous == NULL)
		record->head = packet;
	else
		previous->next = packet;

	/* A piece with none after it is the last. */
	if (following == NULL)
		record->tail = packet;

	/*
	 * It counts among the fragments kept in all (and the jumbo packets
	 * when it is one), and its bytes toward the whole.
	 */
	record->count++;
	record->received += length;
	record->ecn |= 1U << fragment->ecn;
	reassembly_held++;

	/* A jumbo packet counts among the jumbo ones kept as well. */
	if (jumbo) {
		record->jumbo++;
		reassembly_held_jumbo++;
	}

	/* The offset-zero fragment gives the header, the upper layer and what the family goes on with. */
	if (fragment->offset == 0U) {
		record->first_known = 1;
		record->header_length = fragment->header_length;
		record->next_header = fragment->next_header;
		record->upper = fragment->upper;
		record->field = fragment->field;
		record->quotable = fragment->quotable;
	}

	/* The last fragment gives the end. */
	if (!fragment->more) {
		record->end_known = 1;
		record->end = end;
	}

	/*
	 * Whole when the end and the start are known and the bytes kept add
	 * up to the end: the pieces never overlap, so no gap is left.
	 */
	if (record->end_known && record->first_known && record->received == record->end)
		return REASSEMBLY_WHOLE;

	/* Succeeded: kept, the datagram still waiting. */
	return REASSEMBLY_KEPT;
}

/*
 * Makes room for one more fragment of keep's datagram: among its source's,
 * among the jumbo packets (for a jumbo one) and among all.  A source at its
 * bound gives up its own oldest records.  Else the oldest live record that
 * is not young makes way, or failing that the source's own oldest.  Records
 * that keep nothing of what is short, and keep, are passed over.  Returns 1
 * when there is room.
 */
static int
reassembly_room_locked(
	const struct reassembly_record *keep,
	int jumbo,
	uint64_t now_ms,
	struct packet_buf **release)
{
	struct reassembly_record *record;
	struct reassembly_record *oldest;
	struct reassembly_record *own;
	struct reassembly_record *victim;
	unsigned index;
	unsigned shortage;
	int same;

	/* Records make way, one at a time, until nothing is short. */
	shortage = reassembly_shortage_locked(&keep->key, jumbo);
	while (shortage != REASSEMBLY_SHORT_NONE) {
		/* The oldest record that may make way, of all (not young) and of this source. */
		oldest = NULL;
		own = NULL;
		for (index = 0U; index < REASSEMBLY_RECORDS; index++) {
			record = &reassembly_records[index];

			/* A record free, empty, or the one to keep frees nothing. */
			if (!record->used || record == keep || record->count == 0U)
				continue;

			/* A record with no jumbo packet frees none when those are short. */
			if (shortage == REASSEMBLY_SHORT_JUMBO && record->jumbo == 0U)
				continue;

			/* The source's own oldest, young or not. */
			same = reassembly_same_source(&record->key, &keep->key);
			if (same && (own == NULL || record->arrived_ms < own->arrived_ms))
				own = record;

			/* A young record never makes way for another source. */
			if (now_ms - record->arrived_ms < REASSEMBLY_YOUNG_MS)
				continue;

			/* The oldest of those left so far. */
			if (oldest == NULL || record->arrived_ms < oldest->arrived_ms)
				oldest = record;
		}

		/* A source at its bound gives up its own; else the oldest of all, else the source's own. */
		if (shortage == REASSEMBLY_SHORT_SOURCE) {
			victim = own;
		} else {
			victim = oldest;
			if (victim == NULL)
				victim = own;
		}

		/* None may make way: no room. */
		if (victim == NULL)
			return 0;

		/* It makes way; what is short is looked at again. */
		reassembly_empty_locked(victim, release);
		shortage = reassembly_shortage_locked(&keep->key, jumbo);
	}

	/* Succeeded: room for one more. */
	return 1;
}

/*
 * Tells what keeping one more fragment of key's source (a jumbo one when
 * jumbo is set) is short of: REASSEMBLY_SHORT_NONE,
 * REASSEMBLY_SHORT_SOURCE, REASSEMBLY_SHORT_JUMBO or REASSEMBLY_SHORT_ANY.
 */
static unsigned
reassembly_shortage_locked(
	const struct reassembly_key *key,
	int jumbo)
{
	unsigned index;
	unsigned held;
	int same;

	/* The fragments the source's records keep. */
	held = 0U;
	for (index = 0U; index < REASSEMBLY_RECORDS; index++) {
		/* A free record keeps none. */
		if (!reassembly_records[index].used)
			continue;

		/* The source's count among them. */
		same = reassembly_same_source(&reassembly_records[index].key, key);
		if (same)
			held += reassembly_records[index].count;
	}

	/* The source's fragments are at their bound. */
	if (held >= REASSEMBLY_HELD_SOURCE)
		return REASSEMBLY_SHORT_SOURCE;

	/* The jumbo packets kept are at their bound (a board without jumbo packets has a bound of 0). */
	if (jumbo && reassembly_held_jumbo + 1U > REASSEMBLY_HELD_JUMBO)
		return REASSEMBLY_SHORT_JUMBO;

	/* The fragments kept in all are at their bound. */
	if (reassembly_held >= REASSEMBLY_HELD)
		return REASSEMBLY_SHORT_ANY;

	/* Succeeded: room for one more. */
	return REASSEMBLY_SHORT_NONE;
}

/* Finds a record whose time is up (NULL for none). */
static struct reassembly_record *
reassembly_expired_locked(
	uint64_t now_ms)
{
	struct reassembly_record *record;
	unsigned index;

	/* Each record, none looked at when none is in use. */
	for (index = 0U; reassembly_records_used != 0U && index < REASSEMBLY_RECORDS; index++) {
		record = &reassembly_records[index];
		if (record->used && record->expire_ms <= now_ms)
			return record;
	}

	/* Every record has time left. */
	return NULL;
}

/*
 * Kills a datagram: its fragments are chained on *release, and its record
 * stays, dead, for the family's dead time, so that its later fragments are
 * dropped too (RFC 5722).
 */
static void
reassembly_kill_locked(
	struct reassembly_record *record,
	uint64_t now_ms,
	struct packet_buf **release)
{
	uint64_t expire_ms;

	/* The pieces chained to be freed, and no longer counted. */
	reassembly_unchain_locked(record, release);
	reassembly_held -= record->count;
	reassembly_held_jumbo -= record->jumbo;

	/*
	 * Dead: no pieces, no start or end known, nothing to answer when it
	 * runs out; the key stays.
	 */
	record->dead = 1;
	record->count = 0U;
	record->jumbo = 0U;
	record->received = 0U;
	record->end_known = 0;
	record->end = 0U;
	record->first_known = 0;
	record->ecn = 0U;

	/* It runs out after the family's dead time, and no later than it would have. */
	expire_ms = now_ms + record->key.family->dead_ms;
	if (expire_ms < record->expire_ms)
		record->expire_ms = expire_ms;
}

/* Empties a record, chaining its fragments on *release. */
static void
reassembly_empty_locked(
	struct reassembly_record *record,
	struct packet_buf **release)
{
	/* The pieces chained to be freed, then the record freed. */
	reassembly_unchain_locked(record, release);
	reassembly_forget_locked(record);
}

/*
 * Moves a record's list of pieces to the front of *release; the record's
 * counts are left to the caller.
 */
static void
reassembly_unchain_locked(
	struct reassembly_record *record,
	struct packet_buf **release)
{
	/* An empty list moves nothing. */
	if (record->head == NULL)
		return;

	/* The whole list in front of what already left. */
	record->tail->next = *release;
	*release = record->head;
	record->head = NULL;
	record->tail = NULL;
}

/* Frees a record whose pieces left it: they are no longer counted. */
static void
reassembly_forget_locked(
	struct reassembly_record *record)
{
	/* Its pieces no longer count among those kept. */
	reassembly_held -= record->count;
	reassembly_held_jumbo -= record->jumbo;

	/* The record free. */
	reassembly_records_used--;
	kern_memset(record, 0, sizeof(*record));
}

/*
 * Copies a whole datagram's pieces into one packet: the offset-zero
 * fragment's header, then the data.  The family writes the header's length
 * fields and checksum.  The pieces are freed.  Returns 0 with *whole, or
 * ENOBUFS when no packet was free or the pieces' ECN codepoints do not go
 * together (RFC 3168 section 5.3).
 */
static int
reassembly_assemble(
	struct reassembly_record *record,
	struct reassembly_whole *whole)
{
	struct packet_buf *first;
	struct packet_buf *packet;
	struct packet_buf *piece;
	uint8_t *data;
	size_t total;
	int error;

	/* A piece that is not ECN-capable among ones that are: the datagram is dropped. */
	if ((record->ecn & REASSEMBLY_ECN_NOT_ECT) != 0U && record->ecn != REASSEMBLY_ECN_NOT_ECT) {
		reassembly_release(record->head);
		return ENOBUFS;
	}

	/* The packet for the whole: the header and the data up to the end. */
	first = record->head;
	total = record->header_length + record->end;
	packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, total, 0U, &error);
	if (packet == NULL) {
		reassembly_release(record->head);
		return ENOBUFS;
	}

	/* Room in it for the whole. */
	data = packet_buf_append(packet, total);
	if (data == NULL) {
		packet_buf_free(packet);
		reassembly_release(record->head);
		return ENOBUFS;
	}

	/* The header from the offset-zero fragment, and each piece in its place after it. */
	kern_memcpy(data, first->storage + first->l3_offset, record->header_length);
	for (piece = record->head; piece != NULL; piece = piece->next)
		kern_memcpy(data + record->header_length + piece->l4_offset, piece->data, piece->length);

	/* Where its header is, and the device it came in on (with a reference of its own). */
	packet->l3_offset = (uint16_t)(packet->data - packet->storage);
	packet->l3_length = (uint32_t)total;
	packet->protocol = first->protocol;

	/* A device checks no transport checksum of a fragment: the whole one is checked above. */
	packet->flags = first->flags & ~PACKET_BUF_RX_CSUM_L4;
	packet->device = first->device;

	/* The reassembled packet holds a reference to the device of its own. */
	if (packet->device != NULL)
		net_device_ref(packet->device);

	/* Where the link-layer source came from. */
	packet->source_length = first->source_length;
	kern_memcpy(packet->source_address, first->source_address, sizeof(packet->source_address));

	/* The pieces freed. */
	reassembly_release(record->head);

	/* Succeeded: the reassembled packet and what the family goes on with. */
	whole->packet = packet;
	whole->header_length = record->header_length;
	whole->congested = 0;
	if ((record->ecn & REASSEMBLY_ECN_CE) != 0U)
		whole->congested = 1;
	whole->next_header = record->next_header;
	whole->field = record->field;
	return 0;
}

/* Frees a chain of packets that left the records. */
static void
reassembly_release(
	struct packet_buf *release)
{
	struct packet_buf *next;

	/* Each in turn, its link cleared first. */
	while (release != NULL) {
		next = release->next;
		release->next = NULL;
		packet_buf_free(release);
		release = next;
	}
}
