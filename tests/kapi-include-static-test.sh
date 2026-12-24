#!/bin/sh
# Static check of the kernel interface drivers include (include/drivers/kapi/).
#
#   sh tests/kapi-include-static-test.sh [file ...]
#
# With no argument every file of src/drivers and include/drivers that git
# knows or would add is checked (git ls-files).  Files are classified by the part of their path that
# starts at src/drivers/ or include/drivers/, so a copy of a file in a
# directory of the same shape is checked like the original.  Checks:
#
#   1. A driver source (src/drivers and include/drivers, except the kapi
#      headers and */tests/*) has no #include of kern/...; it includes
#      drivers/kapi/... instead.
#   2. A kapi header include/drivers/kapi/X.h includes <kern/X.h> and no other
#      kernel header.
#   4. The kapi headers are the ones listed below: a kernel header that is not
#      for drivers (the scheduler's, the file systems', the types only) has no
#      kapi header.
#   5. A name of tests/kapi-unhidden-names.txt (a name that cannot be hidden
#      from drivers inside its enum) is not used by a driver source.
#
# Prints PASS, or what is wrong and exits 1.  Nothing is written.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
fail=0

# Driver directories that are not checked yet, as path prefixes.  The Xe
# driver (src/drivers/gpu/xe/) still includes kernel headers directly; it is
# converted in a separate step.  Remove the prefix, and this comment, when it
# is.
EXCLUDE_PREFIXES="src/drivers/gpu/xe/"

# The kernel headers that have a kapi header.  A new one is added here when
# its header in include/kern/ has a part drivers may see.
KAPI_HEADERS="
atomic.h backlight.h boot.h cache-memory.h cdev.h clock.h cpu.h cpuperf.h
cred.h dcache.h desktop-balancer.h device-io.h disk.h file.h firmware-file.h
graphics-backend.h graphics-device.h handle.h input-capability.h
input-device.h input-keymap.h input-queue.h io-stats.h irq.h kcrt.h klog.h
kmem.h lock.h net/net-device.h net/packet-buf.h net/wlan-link.h net/wlan.h
page.h panic.h partition.h platform.h pmem.h poll.h random.h sched-priority.h
sha256.h sleep.h slow-report.h syscall.h sysctl.h system-event.h text-display.h thermal.h
thread.h
tty.h types.h uaccess.h vfs.h vm-device.h waitq.h
"

if [ "$#" -gt 0 ]; then
	files=$(printf '%s\n' "$@")
else
	files=$(git ls-files --cached --others --exclude-standard -- src/drivers include/drivers)
fi

# "path<TAB>part of the path from src/drivers or include/drivers".
classified=$(printf '%s\n' "$files" | awk '
	/\.[ch]$/ {
		if (match($0, /(^|\/)(src|include)\/drivers\//)) {
			start = RSTART
			if (substr($0, start, 1) == "/")
				start++
			print $0 "\t" substr($0, start)
		}
	}')

# Driver sources: not the kapi headers, not tests, not the excluded prefixes.
drivers=$(printf '%s\n' "$classified" | awk -F '\t' -v exclude="$EXCLUDE_PREFIXES" '
	BEGIN { n = split(exclude, prefix, " ") }
	NF == 2 {
		rel = $2
		if (rel ~ /^include\/drivers\/kapi\//)
			next
		if (rel ~ /\/tests\//)
			next
		for (i = 1; i <= n; i++)
			if (index(rel, prefix[i]) == 1)
				next
		print $1
	}')
kapi=$(printf '%s\n' "$classified" | awk -F '\t' '
	NF == 2 && $2 ~ /^include\/drivers\/kapi\// { print $1 "\t" $2 }')

# 1. No driver source includes a kernel header directly.
if [ -n "$drivers" ]; then
	out=$(printf '%s\n' "$drivers" | xargs -d '\n' grep -H -n -E \
	    '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]kern/' 2>/dev/null)
	if [ -n "$out" ]; then
		printf '%s\n' "$out"
		echo "a driver includes a kernel header directly (use drivers/kapi/)"
		fail=1
	fi
fi

# 2 and 4. The kapi headers.
checked=0
while IFS='	' read -r path rel; do
	[ -n "$path" ] || continue
	name=${rel#include/drivers/kapi/}
	checked=$((checked + 1))
	known=0
	for h in $KAPI_HEADERS; do
		if [ "$h" = "$name" ]; then
			known=1
		fi
	done
	if [ "$known" -eq 0 ]; then
		echo "$path: a kapi header for kern/$name, which has none"
		fail=1
	fi
	includes=$(grep -n -E '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]kern/' "$path")
	if [ -z "$includes" ]; then
		echo "$path: does not include <kern/$name>"
		fail=1
	elif [ "$(printf '%s\n' "$includes" | wc -l)" -ne 1 ] ||
	    ! printf '%s\n' "$includes" | grep -q -E "^[0-9]+:[[:space:]]*#[[:space:]]*include[[:space:]]*<kern/$name>[[:space:]]*\$"; then
		echo "$path: must include <kern/$name> and no other kernel header:"
		printf '%s\n' "$includes"
		fail=1
	fi
done <<EOF
$kapi
EOF

# 5. The names that cannot be hidden are not used.
names=$(grep -v -e '^#' -e '^[[:space:]]*$' tests/kapi-unhidden-names.txt)
if [ -z "$names" ]; then
	echo "tests/kapi-unhidden-names.txt has no names"
	fail=1
elif [ -n "$drivers" ]; then
	args=""
	for n in $names; do
		args="$args -e $n"
	done
	# shellcheck disable=SC2086
	out=$(printf '%s\n' "$drivers" | xargs -d '\n' grep -H -n -w -F $args 2>/dev/null)
	if [ -n "$out" ]; then
		printf '%s\n' "$out"
		echo "a driver uses a name that cannot be hidden from drivers"
		fail=1
	fi
fi

# The checks saw files (a check of nothing would pass whatever is done).
if [ "$#" -eq 0 ]; then
	if [ -z "$drivers" ] || [ "$checked" -lt 50 ]; then
		echo "expected driver sources and 50 or more kapi headers, found $checked kapi headers"
		fail=1
	fi
fi

if [ "$fail" -ne 0 ]; then
	echo "kapi-include-static-test: FAIL"
	exit 1
fi
echo "kapi-include-static-test: PASS"
