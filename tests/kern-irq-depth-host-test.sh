#!/bin/sh
# Builds and runs tests/kern-irq-depth-host-test.c (BUG-819 S2b).
#
#   sh tests/kern-irq-depth-host-test.sh [WORKDIR]
#
# The test includes src/kern/dev/irq.c.  Cut out of other kernel sources by
# this script, and included as well:
#   src/kern/clock.c        kernel_timer_handler(), kernel_cpu_notify_handler()
#   src/kern/sched/sched.c  sched_switch_deferred() with its enum,
#                           sched_context_switch(), sched_switch_act()
# It is built twice, with and without CONFIG_VM_COMMIT_VERIFY (the debug
# build), and with every compiler named in CCS (default "clang gcc"; the
# sanitizers are used where the compiler has them).
#
# Then it checks the form of src/kern/sched/sched.c (the acceptance of
# design 6.7): hal_task_context_switch is called in one place; sched_yield,
# sched_preempt, place_spill and hint_handoff each call sched_switch_deferred
# before they take a thread off a queue.
#
# TREE (default: the top of this tree) names the tree the sources and the test
# are read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CCS=${CCS:-"clang gcc"}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/kern-irq-depth.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
status=0

CLOCK=$TREE/src/kern/clock.c
SCHED=$TREE/src/kern/sched/sched.c

# Cuts one function (the line before its name line is its type) out of a file.
# cut FILE NAME OUT: lines from the type line to the closing brace.
cut_function() {
	awk -v name="$2" '
		{ lines[NR] = $0 }
		END {
			for (i = 1; i <= NR; i++)
				if (index(lines[i], name "(") == 1) {
					for (j = i - 1; j <= NR; j++) {
						print lines[j]
						if (lines[j] == "}")
							break
					}
					exit
				}
		}' "$1" >>"$3"
}

: >"$WORK/clock-entries.inc"
cut_function "$CLOCK" kernel_timer_handler "$WORK/clock-entries.inc"
echo >>"$WORK/clock-entries.inc"
cut_function "$CLOCK" kernel_cpu_notify_handler "$WORK/clock-entries.inc"

# The enum and the two functions of the scheduler.
: >"$WORK/sched-switch.inc"
awk '/^enum sched_defer_kind \{/ { on = 1 } on { print } on && /^};/ { exit }' "$SCHED" >>"$WORK/sched-switch.inc"
echo >>"$WORK/sched-switch.inc"
cut_function "$SCHED" sched_switch_deferred "$WORK/sched-switch.inc"
echo >>"$WORK/sched-switch.inc"
cut_function "$SCHED" sched_context_switch "$WORK/sched-switch.inc"
echo >>"$WORK/sched-switch.inc"
cut_function "$SCHED" sched_switch_act "$WORK/sched-switch.inc"
for need in "kernel_timer_handler" "kernel_cpu_notify_handler"; do
	if ! grep -q "$need" "$WORK/clock-entries.inc"; then
		echo "$need NOT FOUND"
		exit 1
	fi
done
for need in "sched_defer_kind" "sched_switch_deferred" "sched_context_switch" "sched_switch_act"; do
	if ! grep -q "$need" "$WORK/sched-switch.inc"; then
		echo "$need NOT FOUND"
		exit 1
	fi
done

for cc in $CCS; do
	command -v "$cc" >/dev/null 2>&1 || { echo "$cc: not found, skipped"; continue; }
	inc=$("$cc" -print-file-name=include 2>/dev/null)
	if [ "$cc" = clang ]; then
		inc=$(clang -print-resource-dir)/include
	fi
	extra=
	[ "$cc" = gcc ] && extra=-Wno-maybe-uninitialized
	for verify in 0 1; do
		def=
		[ "$verify" = 1 ] && def=-DCONFIG_VM_COMMIT_VERIFY=1
		for san in "" "-fsanitize=address,undefined -fno-sanitize-recover=all"; do
			tag="$cc-v$verify-$([ -n "$san" ] && echo san || echo plain)"
			# shellcheck disable=SC2086
			if ! "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
			    -isystem "$inc" -DKERN_UAPI_NATIVE $extra $def $san \
			    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
			    "$TREE/tests/kern-irq-depth-host-test.c" -o "$WORK/test-$tag" \
			    >"$WORK/build-$tag.log" 2>&1; then
				if [ -n "$san" ] && grep -q "sanitize" "$WORK/build-$tag.log" 2>/dev/null &&
				    ! grep -q "error:.*\(irq\|kern\|sched\)" "$WORK/build-$tag.log"; then
					echo "$tag: sanitizer not available, skipped"
					continue
				fi
				echo "$tag: BUILD FAILED (see $WORK/build-$tag.log)"
				status=1
				continue
			fi
			if timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1; then
				echo "$tag: PASS"
			else
				echo "$tag: FAIL (see $WORK/run-$tag.log)"
				status=1
			fi
		done
	done
done

# The form of sched.c.
count=$(grep -c 'hal_task_context_switch(' "$SCHED")
if [ "$count" = 1 ]; then
	echo "form: hal_task_context_switch is called in one place: PASS"
else
	echo "form: hal_task_context_switch is called in $count places: FAIL"
	status=1
fi
inside=$(awk '/^sched_context_switch\(/ { on = 1 } on && /hal_task_context_switch\(/ { n++ } on && /^}/ { on = 0 } END { print n + 0 }' "$SCHED")
if [ "$inside" = 1 ]; then
	echo "form: the call is in sched_context_switch: PASS"
else
	echo "form: the call is not in sched_context_switch: FAIL"
	status=1
fi
total=$(grep -rn 'hal_task_context_switch' "$TREE/src/kern" | grep -v '^\S*:[0-9]*:\s*\(/\?\*\|//\)' | wc -l)
if [ "$total" = 1 ]; then
	echo "form: grep hal_task_context_switch src/kern is one line: PASS"
else
	echo "form: grep hal_task_context_switch src/kern is $total lines: FAIL"
	status=1
fi
for entry in sched_yield sched_preempt place_spill hint_handoff; do
	# The line of the call, and of the first thing that takes a thread off a queue.
	result=$(awk -v name="$entry" '
		index($0, name "(") == 1 { on = 1; next }
		on && /^}/ { on = 0 }
		on && !call && /sched_switch_deferred\(/ { call = NR }
		on && !take && /pick_next_locked\(|queue_append\(|queue_prepend\(|queue_remove|best_priority_locked\(|leave_idle\(|cpu->handoff = |cpu->preempt = 0|hint_handoff_due_locked\(|place_spill_target_locked\(/ { take = NR }
		END { if (call && take && call < take) print "ok"; else print "call=" call + 0 " take=" take + 0 }' "$SCHED")
	if [ "$result" = ok ]; then
		echo "form: $entry calls sched_switch_deferred before it takes a thread: PASS"
	else
		echo "form: $entry calls sched_switch_deferred before it takes a thread: FAIL ($result)"
		status=1
	fi
done
exit $status
