/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rule that decides how a fault may hold a private page.
 *
 * Nothing here takes a lock or reads kernel state: the function maps four
 * facts about a page to an answer, so that a host test can check every
 * combination.  The kernel side (vm_private_page_io_acquire_or_pin()) reads
 * the facts under the page's state lock and acts on the answer.
 *
 * The facts are plain integers rather than the page's flag word, because
 * the header that defines the flag word cannot be included outside the
 * kernel.
 */

#ifndef KERN_VM_PRIVATE_PAGE_LOGIC_H
#define KERN_VM_PRIVATE_PAGE_LOGIC_H

/*
 * How a fault may hold a private page.
 *
 * OWN takes exclusive I/O ownership, which is the only hold that may bring
 * a swapped-out page back.  PIN joins the pins already on a resident page,
 * which is enough to map it or to copy it.  WAIT means neither is possible
 * yet.
 */
enum vm_private_claim {
	VM_PRIVATE_CLAIM_WAIT,
	VM_PRIVATE_CLAIM_OWN,
	VM_PRIVATE_CLAIM_PIN
};

/*
 * Decides how a fault may hold a private page now.
 *
 * busy is non-zero while another owner holds the page for I/O.  resident is
 * non-zero while the page has a frame.  active_operations counts the
 * operations running against the page and pin_count counts the pins on it;
 * only whether each is zero matters.
 *
 * A page nobody holds is owned, resident or not, because bringing a page
 * back from swap is the owner's work.  A resident page that only pins hold
 * is pinned: a pin keeps other owners, reclaim and swap away just as
 * ownership does, so the frame stays where it is.  Every other state waits
 * for the holder to let go.
 */
static __inline enum vm_private_claim
vm_private_page_claim(
	int busy,
	int resident,
	unsigned active_operations,
	unsigned pin_count)
{
	/* Takes ownership of a page nothing holds, wherever its data is. */
	if (busy == 0 &&
	    active_operations == 0 &&
	    pin_count == 0)
		return VM_PRIVATE_CLAIM_OWN;

	/* Joins the pins on a page that has a frame to keep in place. */
	if (busy == 0 &&
	    active_operations == 0 &&
	    pin_count != 0 &&
	    resident != 0)
		return VM_PRIVATE_CLAIM_PIN;

	/* Waits for the owner, the operations or the pins to go. */
	return VM_PRIVATE_CLAIM_WAIT;
}

#endif /* KERN_VM_PRIVATE_PAGE_LOGIC_H */
