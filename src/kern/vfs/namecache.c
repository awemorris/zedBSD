/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directory name cache.
 *
 * An entry remembers that a name in a parent directory resolved to a child
 * inode, together with the parent's directory sequence at that time.  A
 * lookup that finds a stale sequence drops the entry instead of trusting
 * it.  Every entry holds references to both inodes, released outside the
 * cache lock.  The entries are chained in buckets by directory and name, so
 * that a lookup, an entry and a removal look at the entries of one bucket
 * rather than at every entry.
 */

#include "kern/namecache.h"
#include <hal/hal.h>
#include "kern/atomic.h"
#include "kern/namei.h"
#include "kern/lock.h"
#include "kern/test-checkpoint.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

struct namecache_entry {
	struct inode *parent;
	struct inode *child;
	uint64_t parent_dirseq;
	size_t length;
	char name[NAME_MAX + 1U];
};

static struct namecache_entry entries[NAMECACHE_MAX]
	__attribute__((section(".vfs_bss")));

/*
 * The chains of the entries by directory and name: as many buckets as
 * entries, each head an entry's index plus one (0 for an empty bucket),
 * each entry's next in entry_next.  free_slots holds the slots emptied
 * since they were used, and fresh_slots counts the slots ever used, so that
 * an entry finds a free slot without a walk.  All under namecache_lock.
 */
static unsigned bucket_head[NAMECACHE_MAX] __attribute__((section(".vfs_bss")));
static unsigned entry_next[NAMECACHE_MAX] __attribute__((section(".vfs_bss")));
static unsigned free_slots[NAMECACHE_MAX] __attribute__((section(".vfs_bss")));
static unsigned free_count;
static unsigned fresh_slots;

static unsigned replacement;
static struct spinlock namecache_lock = {
	{ 0 }, LOCK_RANK_NAMECACHE, "namecache", 0, 0
};

static int matches(const struct namecache_entry *entry, struct inode *parent, const struct componentname *name);
static void detach(struct namecache_entry *entry, struct inode **parent, struct inode **child);
static unsigned bucket_of(const struct inode *parent, const char *name, size_t length);
static unsigned *link_of(unsigned slot);
static unsigned take_slot(void);
static void release_pair(struct inode *parent, struct inode *child);
static void purge_matching(struct inode *inode, struct mount *mountp, int all);

/*
 * Resolves a name in a directory from the cache.
 *
 * A hit returns a referenced child.  A stale entry is dropped and reported
 * as a miss so that the caller consults the filesystem.
 */
int
namecache_lookup(
	struct inode *parent,
	const struct componentname *name,
	struct inode **result)
{
	struct inode *old_parent;
	struct inode *old_child;
	unsigned i;
	unsigned link;
	unsigned long irq;

	/* Rejects a missing operand or an impossible name length. */
	if (parent == NULL ||
	    name == NULL ||
	    result == NULL ||
	    name->cn_namelen == 0 ||
	    name->cn_namelen > NAME_MAX)
		return EINVAL;

	/* Searches until a hit, a miss, or after dropping a stale entry. */
	for (;;) {
		old_parent = NULL;
		old_child = NULL;
		irq = spin_lock_irqsave(&namecache_lock);
		for (link = bucket_head[bucket_of(parent, name->cn_nameptr, name->cn_namelen)];
		     link != 0U;
		     link = entry_next[i]) {
			i = link - 1U;
			if (!matches(&entries[i], parent, name))
				continue;

			/* Drops an entry whose directory changed since. */
			if (entries[i].parent_dirseq !=
			    atomic_u64_load_acquire(&parent->i_dirseq)) {
				detach(&entries[i], &old_parent, &old_child);
				break;
			}

			/* Hands out a referenced child. */
			KERN_TEST_CHECKPOINT(KERN_TEST_NAMECACHE_HIT_BEFORE_REF,
			    entries[i].child);
			inode_ref(entries[i].child);
			*result = entries[i].child;
			spin_unlock_irqrestore(&namecache_lock, irq);
			return 0;
		}

		spin_unlock_irqrestore(&namecache_lock, irq);

		/* Reports a miss when nothing stale was dropped. */
		if (old_parent == NULL)
			return ENOENT;

		release_pair(old_parent, old_child);
	}
}

/*
 * Records that a name in a directory resolved to a child.
 *
 * An identical current entry is kept; a conflicting one is replaced.  With
 * no free slot the cache evicts entries round-robin.
 */
int
namecache_enter(
	struct inode *parent,
	const struct componentname *name,
	struct inode *child,
	uint64_t observed_sequence)
{
	struct inode *old_parent;
	struct inode *old_child;
	unsigned i;
	unsigned slot;
	unsigned link;
	unsigned bucket;
	unsigned long irq;

	old_parent = NULL;
	old_child = NULL;

	/* Rejects a missing operand or an impossible name length. */
	if (parent == NULL ||
	    child == NULL ||
	    name == NULL ||
	    name->cn_namelen == 0 ||
	    name->cn_namelen > NAME_MAX)
		return EINVAL;

	/* Hold the references before publishing the entry. */
	inode_ref(parent);
	inode_ref(child);

	/* Rejects a lookup invalidated before cache publication. */
	irq = spin_lock_irqsave(&namecache_lock);
	if (atomic_u64_load_acquire(&parent->i_dirseq) != observed_sequence) {
		spin_unlock_irqrestore(&namecache_lock, irq);
		release_pair(parent, child);
		return EAGAIN;
	}

	/* Finds the matching entry in the name's bucket. */
	for (link = bucket_head[bucket_of(parent, name->cn_nameptr, name->cn_namelen)];
	     link != 0U;
	     link = entry_next[i]) {
		i = link - 1U;
		if (matches(&entries[i], parent, name)) {
			/* Keeps an entry that is already current. */
			if (entries[i].child == child &&
			    entries[i].parent_dirseq == observed_sequence) {
				spin_unlock_irqrestore(&namecache_lock, irq);
				release_pair(parent, child);
				return 0;
			}

			/* Replaces a conflicting entry, whose slot it takes. */
			detach(&entries[i], &old_parent, &old_child);
			break;
		}
	}

	/* A free slot (a replaced entry's), or one evicted round-robin when the cache is full. */
	slot = take_slot();
	if (slot == NAMECACHE_MAX) {
		detach(&entries[replacement++ % NAMECACHE_MAX], &old_parent, &old_child);
		slot = take_slot();
	}

	/* Publishes the entry with the directory sequence it is valid for, in its name's bucket. */
	entries[slot].parent = parent;
	entries[slot].child = child;
	/*
	 * A concurrent mutation after admission leaves an old sequence, which
	 * lookup rejects.  Never promote an older lookup to the current sequence.
	 */
	entries[slot].parent_dirseq = observed_sequence;
	entries[slot].length = name->cn_namelen;
	kern_memcpy(entries[slot].name, name->cn_nameptr, name->cn_namelen);
	entries[slot].name[name->cn_namelen] = '\0';
	bucket = bucket_of(parent, name->cn_nameptr, name->cn_namelen);
	entry_next[slot] = bucket_head[bucket];
	bucket_head[bucket] = slot + 1U;

	spin_unlock_irqrestore(&namecache_lock, irq);

	/* Releases the references of the replaced or evicted entry, if any. */
	release_pair(old_parent, old_child);

	/* Reports the recorded entry. */
	return 0;
}

/*
 * Finds a directory and a name that a child was last looked up by.
 *
 * A file other than a directory has no way up to its parent, so this is
 * the one record of where it was found.  Only an entry whose directory has
 * not changed since counts.  A hit returns a referenced parent and copies
 * the name into name, which holds NAME_MAX + 1 bytes; a miss reports ENOENT.
 */
int
namecache_parent(
	struct inode *child,
	struct inode **parent,
	char *name)
{
	struct namecache_entry *entry;
	uint64_t sequence;
	unsigned i;
	unsigned long irq;

	/* Rejects a missing operand. */
	if (child == NULL || parent == NULL || name == NULL)
		return EINVAL;

	/* Looks for a current entry that resolved to the child. */
	irq = spin_lock_irqsave(&namecache_lock);

	/* Visits every slot, stopping at the first current match. */
	for (i = 0; i < NAMECACHE_MAX; i++) {
		/* Skips a free slot and an entry for another child. */
		entry = &entries[i];
		if (entry->parent == NULL || entry->child != child)
			continue;

		/* Skips an entry whose directory changed since the lookup. */
		sequence = atomic_u64_load_acquire(&entry->parent->i_dirseq);
		if (entry->parent_dirseq != sequence)
			continue;

		/* Hands out a referenced parent and the name it holds. */
		inode_ref(entry->parent);
		*parent = entry->parent;
		kern_memcpy(name, entry->name, entry->length + 1U);
		spin_unlock_irqrestore(&namecache_lock, irq);
		return 0;
	}

	/* Leaves the section without a match. */
	spin_unlock_irqrestore(&namecache_lock, irq);

	/* No recent lookup names the child. */
	return ENOENT;
}

/*
 * Forgets every entry for a name in a directory.
 */
void
namecache_remove(
	struct inode *parent,
	const struct componentname *name)
{
	struct inode *old_parent;
	struct inode *old_child;
	unsigned i;
	unsigned link;
	unsigned long irq;

	/* Ignores a missing directory or name. */
	if (parent == NULL || name == NULL)
		return;

	/* Drops matching entries one at a time, releasing outside the lock. */
	for (;;) {
		old_parent = NULL;
		old_child = NULL;
		irq = spin_lock_irqsave(&namecache_lock);
		for (link = bucket_head[bucket_of(parent, name->cn_nameptr, name->cn_namelen)];
		     link != 0U;
		     link = entry_next[i]) {
			i = link - 1U;
			if (matches(&entries[i], parent, name)) {
				detach(&entries[i], &old_parent, &old_child);
				break;
			}
		}

		spin_unlock_irqrestore(&namecache_lock, irq);

		/* Stops when no entry matched. */
		if (old_parent == NULL)
			return;

		release_pair(old_parent, old_child);
	}
}

/*
 * Forgets every entry that names an inode as parent or child.
 */
void
namecache_purge_inode(
	struct inode *inode)
{
	purge_matching(inode, NULL, 0);
}

/*
 * Forgets every entry that belongs to a mount.
 */
void
namecache_purge_mount(
	struct mount *mountp)
{
	purge_matching(NULL, mountp, 0);
}

/*
 * Forgets every entry.
 */
void
namecache_reset(
	void)
{
	purge_matching(NULL, NULL, 1);
}

/*
 * Counts the live entries.
 */
unsigned
namecache_count(
	void)
{
	unsigned i;
	unsigned count;
	unsigned long irq;

	count = 0;

	/* Counts the occupied slots under the lock. */
	irq = spin_lock_irqsave(&namecache_lock);

	for (i = 0; i < NAMECACHE_MAX; i++) {
		if (entries[i].parent != NULL)
			count++;
	}

	spin_unlock_irqrestore(&namecache_lock, irq);

	/* Reports the count. */
	return count;
}

/* Tests whether an entry records a name in a directory. */
static int
matches(
	const struct namecache_entry *entry,
	struct inode *parent,
	const struct componentname *name)
{
	/* The directory and the name length must match first. */
	if (entry->parent != parent)
		return 0;
	if (entry->length != name->cn_namelen)
		return 0;

	/* The name bytes must match. */
	if (kern_memcmp(entry->name, name->cn_nameptr, name->cn_namelen) != 0)
		return 0;

	/* Reports a match. */
	return 1;
}

/* Empties an entry and hands its references to the caller. */
static void
detach(
	struct namecache_entry *entry,
	struct inode **parent,
	struct inode **child)
{
	unsigned slot;
	unsigned *link;

	/* Transfers the references before clearing the slot. */
	*parent = entry->parent;
	*child = entry->child;

	/* The slot leaves its bucket and becomes free. */
	slot = (unsigned)(entry - entries);
	link = link_of(slot);
	*link = entry_next[slot];
	entry_next[slot] = 0;
	free_slots[free_count++] = slot;
	kern_memset(entry, 0, sizeof(*entry));
}

/* Picks the bucket of a directory and a name. */
static unsigned
bucket_of(
	const struct inode *parent,
	const char *name,
	size_t length)
{
	uint64_t hash;
	size_t i;

	/* Hashes the name's bytes (FNV-1a) and the directory's address together. */
	hash = 14695981039346656037ULL ^ ((uint64_t)(uintptr_t)parent >> 4);
	for (i = 0; i < length; i++) {
		hash ^= (uint8_t)name[i];
		hash *= 1099511628211ULL;
	}
	hash ^= hash >> 32;

	/* Succeeded: the bucket. */
	return (unsigned)(hash % NAMECACHE_MAX);
}

/* Finds the link that refers to a used slot in its bucket's chain; the caller holds the lock. */
static unsigned *
link_of(
	unsigned slot)
{
	unsigned *link;

	/* Walks the chain of the slot's name to the link that holds it. */
	link = &bucket_head[bucket_of(entries[slot].parent, entries[slot].name, entries[slot].length)];
	while (*link != slot + 1U) {
		if (*link == 0U)
			HAL_FATAL("name cache entry missing from its bucket");
		link = &entry_next[*link - 1U];
	}

	/* Succeeded: the link. */
	return link;
}

/* Takes a free slot (one emptied, or one never used), or reports NAMECACHE_MAX when every slot is used; the caller holds the lock. */
static unsigned
take_slot(void)
{
	/* An emptied slot first. */
	if (free_count != 0U)
		return free_slots[--free_count];

	/* Then one never used. */
	if (fresh_slots < NAMECACHE_MAX)
		return fresh_slots++;

	/* Every slot holds an entry. */
	return NAMECACHE_MAX;
}

/* Releases the references that an entry held. */
static void
release_pair(
	struct inode *parent,
	struct inode *child)
{
	inode_release(parent);
	inode_release(child);
}

/* Drops every entry that matches an inode, a mount, or everything. */
static void
purge_matching(
	struct inode *inode,
	struct mount *mountp,
	int all)
{
	struct namecache_entry *entry;
	struct inode *old_parent;
	struct inode *old_child;
	unsigned long irq;
	unsigned i;
	int match;

	/* Drops matching entries one at a time, releasing outside the lock. */
	for (;;) {
		old_parent = NULL;
		old_child = NULL;
		irq = spin_lock_irqsave(&namecache_lock);
		for (i = 0; i < NAMECACHE_MAX; i++) {
			entry = &entries[i];

			/* Matches by inode, or by mount when one is given. */
			match = all || entry->parent == inode || entry->child == inode;
			if (mountp != NULL)
				match = entry->parent != NULL &&
				    (entry->parent->i_mount == mountp ||
				     entry->child->i_mount == mountp);
			if (entry->parent != NULL && match) {
				detach(entry, &old_parent, &old_child);
				break;
			}
		}

		/* Restarts the eviction cursor once a full purge is complete. */
		if (all && old_parent == NULL)
			replacement = 0;
		spin_unlock_irqrestore(&namecache_lock, irq);

		/* Stops when no entry matched. */
		if (old_parent == NULL)
			return;

		release_pair(old_parent, old_child);
	}
}
