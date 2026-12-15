#!/bin/sh
# Mutation check of tests/usb-deadline-host-test.c.
#
#   sh tests/usb-deadline-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-deadline.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated header must PASS
# first.  No file of the tree is changed or removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-deadline-mut}
HEADER=include/drivers/usb/usb-deadline.h
mkdir -p "$WORK"
survived=0
n=0

# build_run INCLUDE-DIR OUT: builds the test with the header found in
# INCLUDE-DIR first and runs it; the status is the test's.
build_run() {
	cc -std=c99 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -I"$1" -I"$ROOT/include" "$ROOT/tests/usb-deadline-host-test.c" \
	    -o "$2/test" >"$2/build.log" 2>&1 || return 2
	timeout 60 "$2/test" >"$2/run.log" 2>&1
}

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header
# and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/drivers/usb"
	target="$WORK/$id/drivers/usb/usb-deadline.h"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	build_run "$WORK/$id" "$WORK/$id"
	status=$?
	if [ "$status" -eq 2 ]; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

mkdir -p "$WORK/base"
build_run "$ROOT/include" "$WORK/base" || {
	echo "unmutated header fails"
	cat "$WORK/base/build.log" "$WORK/base/run.log"
	exit 1
}

# M1: an entry whose time is exactly now has not expired.
mutate M1 's/if \(entry->when > now\)/if (entry->when >= now)/'
# M2: remove leaves the entry before it pointing at the removed one.
mutate M2 's/entry->prev->next = entry->next;/entry->prev->next = entry->prev->next;/'
# M3: remove leaves the entry after it pointing back at the removed one.
mutate M3 's/\tif \(entry->next != NULL\)\n\t\tentry->next->prev = entry->prev;\n//'
# M4: the next deadline is the latest entry, not the earliest.
mutate M4 's/\*when = \(\*head\)->when;/{ struct drv_usb_deadline *t = *head; while (t->next != NULL) t = t->next; *when = t->when; }/'
# M5: equal times are taken last-in first-out.
mutate M5 's/if \(after->when > when\)/if (after->when >= when)/'
# M6: the list is in descending order.
mutate M6 's/if \(after->when > when\)/if (after->when < when)/'
# M7: removing an entry that is not linked is not a no-op.
mutate M7 's/\tif \(entry->linked == 0\)\n\t\treturn;\n//'
# M8: a removed entry stays marked as linked.
mutate M8 's/\tentry->next = NULL;\n\tentry->linked = 0;/\tentry->next = NULL;/'
# M9: an entry already linked is linked a second time, not moved.
mutate M9 's/\tdrv_usb_deadline_remove\(head, entry\);\n\n\t\/\* The tick this entry expires at/\n\t\/* The tick this entry expires at/'
# M10: the empty list leaves *when as it was.
mutate M10 's/\t\t\*when = 0;\n//'
# M11: an entry earlier than all is not made the head.
mutate M11 's/\t\tentry->next = \*head;\n\t\t\*head = entry;/\t\tentry->next = *head;/'
# M12: the time is not stored in the entry.
mutate M12 's/\tentry->when = when;\n//'
# M13: take_expired returns the entry but leaves it on the list.
mutate M13 's/\tdrv_usb_deadline_remove\(head, entry\);\n\treturn entry;/\treturn entry;/'
# M14: an inserted entry is not marked as linked.
mutate M14 's/\tentry->linked = 1;\n//'
# M15: insert leaves the entry after it pointing back past the new one.
mutate M15 's/\tif \(entry->next != NULL\)\n\t\tentry->next->prev = entry;\n//'
# M16: the empty list reports a next deadline.
mutate M16 's/return 0;\n\t\}\n\n\t\/\* The head is the earliest/return 1;\n\t}\n\n\t\/* The head is the earliest/'
# M17: the walk stops at the first entry, so every entry goes to the head.
mutate M17 's/\t\tif \(after->when > when\)\n\t\t\tbreak;\n//'
# M18: take_expired takes an entry that is still in the future.
mutate M18 's/\tif \(entry->when > now\)\n\t\treturn NULL;\n//'

# M19: the check that the deadline was already taken off is missing.
mutate M19 's/\tif \(armed == 0\)\n\t\treturn DRV_USB_DEADLINE_DROP;\n//'
# M20: the check that another path claimed the end is missing.
mutate M20 's/\tif \(terminal_claimed != 0\)\n\t\treturn DRV_USB_DEADLINE_DROP;\n//'
# M21: a cancel that is already under way is put back.
mutate M21 's/if \(cancel_error == EALREADY\)\n\t\treturn DRV_USB_DEADLINE_DROP;/if (cancel_error == EALREADY)\n\t\treturn DRV_USB_DEADLINE_REARM;/'
# M22: a cancel that races with completion is reported, not put back.
mutate M22 's/cancel_error == EAGAIN \|\| cancel_error == EBUSY/cancel_error == EAGAIN/'
# M23: a transfer that is not yet pending is reported, not put back.
mutate M23 's/cancel_error == EAGAIN \|\| cancel_error == EBUSY/cancel_error == EBUSY/'
# M24: one put-back more than the limit is allowed.
mutate M24 's/rearms < DRV_USB_DEADLINE_REARM_MAX/rearms <= DRV_USB_DEADLINE_REARM_MAX/'
# M25: EINVAL is dropped whether or not the transfer is pending.
mutate M25 's/cancel_error == EINVAL && pending == 0/cancel_error == EINVAL/'
# M26: EINVAL on a transfer that is not pending is reported.
mutate M26 's/\tif \(cancel_error == EINVAL && pending == 0\)\n\t\treturn DRV_USB_DEADLINE_DROP;\n//'
# M27: a failed cancel is dropped, not reported.
mutate M27 's/return DRV_USB_DEADLINE_REPORT;\n\}\n\n#endif/return DRV_USB_DEADLINE_DROP;\n}\n\n#endif/'
# M28: a stopped bus is reported, not dropped.
mutate M28 's/\tif \(cancel_error == ENODEV\)\n\t\treturn DRV_USB_DEADLINE_DROP;\n//'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
