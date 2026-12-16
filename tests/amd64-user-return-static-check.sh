#!/bin/sh
# Static check of how the x86_64 kernel treats a user return address.
#
#   sh tests/amd64-user-return-static-check.sh [ROOT]
#
# The host test covers the pure policy of src/hal/x86_64/user-return.c; the
# promises below live in the glue that calls it and in the task code, which
# no host test runs.  This reads the sources.  Prints `ok: ...` or `FAIL: ...`
# per check and `PASS` or `FAIL` last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
X=$ROOT/src/hal/x86_64
fail=0

ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# cfunc FILE NAME: one function of a C file, without comments, from the line that
# starts with its name to the closing brace in the first column.
cfunc() {
	awk '
		{
			line = $0
			out = ""
			while (1) {
				if (incomment) {
					i = index(line, "*/")
					if (i == 0) { line = ""; break }
					line = substr(line, i + 2)
					incomment = 0
					continue
				}
				i = index(line, "/*")
				if (i == 0) break
				out = out substr(line, 1, i - 1)
				line = substr(line, i + 2)
				incomment = 1
			}
			print out line
		}' "$1" | awk -v name="$2" '
		index($0, name "(") == 1 { f = 1 }
		f { print }
		f && /^}/ { exit }'
}

# first TEXT PATTERN: the number of the first line of the text that holds the fixed pattern, or 0.
first() {
	echo "$1" | grep -nF -- "$2" | head -n 1 | cut -d: -f1 | grep . || echo 0
}

# ordered WHAT A B C: A, B and C are found in the text of one function, in this order.
ordered() {
	a=$(first "$1" "$3")
	b=$(first "$1" "$4")
	c=$(first "$1" "$5")
	if [ "$a" -gt 0 ] && [ "$b" -gt "$a" ] && [ "$c" -gt "$b" ]; then ok "$2"; else bad "$2"; fi
}

# The fault on a return to ring 3 is converted for the process before anything is reported.
fault=$(cfunc "$X/int.c" amd64_user_return_fault)
ordered "$fault" 'a refused return address is converted before the kernel reports and stops' \
	'amd64_user_return_convertible(frame, (uintptr_t)amd64_user_return_iretq, stack_top)' \
	'return amd64_user_return_rebuild(frame);' \
	'pcat_cons_output_fatal();'

# The conversion is given the top of this processor's kernel stack, from the per-processor area.
if echo "$fault" | tr '\n' ' ' | grep -qE 'stack_top = \(uintptr_t\)amd64_percpu_current\(\)->syscall_rsp;'; then
	ok 'the conversion is given the top of the kernel stack of this processor'
else
	bad 'the conversion is given the top of the kernel stack of this processor'
fi

# The frame of a SYSRET is never read: the stack the processor pushed on is the user's.
a=$(first "$fault" 'amd64_user_return_sysretq')
b=$(first "$fault" 'amd64_user_return_iret_words(')
if [ "$a" -gt 0 ] && [ "$b" -gt "$a" ]; then
	ok 'the report tests for the SYSRET before it reads a frame'
else
	bad 'the report tests for the SYSRET before it reads a frame'
fi

# An exec checks the entry and the stack, where a fork does not check the stack it copies.
exec_validate=$(cfunc "$X/task.c" hal_task_exec_validate)
if echo "$exec_validate" | grep -qF 'amd64_user_address_valid(entry)' &&
    echo "$exec_validate" | grep -qF 'amd64_user_address_valid(user_stack_pointer)'; then
	ok 'hal_task_exec_validate checks the entry and the stack'
else
	bad 'hal_task_exec_validate checks the entry and the stack'
fi
create=$(cfunc "$X/task.c" hal_task_create)
if echo "$create" | grep -qF 'amd64_user_address_valid((uint64_t)(uintptr_t)start)'; then
	ok 'hal_task_create checks the entry'
else
	bad 'hal_task_create checks the entry'
fi
create_flat=$(echo "$create" | tr '\n' ' ')
if echo "$create_flat" | grep -qE 'amd64_user_address_valid\([^;]*user_stack_pointer'; then
	bad 'hal_task_create does not check the stack a fork copies'
else
	ok 'hal_task_create does not check the stack a fork copies'
fi

if [ "$fail" = 0 ]; then echo PASS; else echo FAIL; fi
exit "$fail"
