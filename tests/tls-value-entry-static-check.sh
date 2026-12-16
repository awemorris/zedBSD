#!/bin/sh
# Static check of where a TLS value is validated before it reaches the
# thread-pointer register.
#
#   sh tests/tls-value-entry-static-check.sh [ROOT]
#
# The value is checked in the kernel at the two system calls that take one
# (thread_create and thread_self SET_TLS), before the thread is created or
# the value is handed to the hardware layer, and in the amd64 hardware
# layer before a debugger's register set is written.  No host test runs
# those paths, so this reads the sources.  Prints `ok: ...` or `FAIL: ...`
# per check and `PASS` or `FAIL` last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
SYSCALL=$ROOT/src/kern/syscall.c
TASK=$ROOT/src/hal/x86_64/task.c
fail=0

ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# body FILE NAME: the text of the function NAME (its name at the start of a line, up to the first closing brace in column 0).
body() {
	awk -v name="$2" '
	index($0, name "(") == 1 { inside = 1 }
	inside { print }
	inside && /^}/ { exit }' "$1"
}

# first BODYFILE PATTERN: the line number of the first line that holds the fixed pattern, or 0.
first() {
	awk -v p="$2" 'index($0, p) { print NR; found = 1; exit } END { if (!found) print 0 }' "$1"
}

# before BODYFILE EARLIER LATER WHAT: both are in the body and EARLIER comes first.
before() {
	a=$(first "$1" "$2")
	b=$(first "$1" "$3")
	if [ "$a" -gt 0 ] && [ "$b" -gt 0 ] && [ "$a" -lt "$b" ]; then ok "$4"; else bad "$4"; fi
}

W=${TMPDIR:-.}/tls-value-entry
mkdir -p "$W"

# thread_create: the value is refused before the user buffer is pinned and before the thread exists.
body "$SYSCALL" sys_thread_create_call >"$W/create"
before "$W/create" 'kern_tls_value_valid(args[3], vm_layout.user_limit)' 'uaccess_pin(' \
    "thread_create checks the TLS value before pinning the id buffer"
before "$W/create" 'kern_tls_value_valid(args[3], vm_layout.user_limit)' 'thread_create(process' \
    "thread_create checks the TLS value before creating the thread"
before "$W/create" 'kern_tls_value_valid(args[3], vm_layout.user_limit)' 'hal_task_set_tls(' \
    "thread_create checks the TLS value before handing it to the hardware layer"
if awk '/kern_tls_value_valid\(args\[3\]/ { f = 1; next } f { exit !/return -EINVAL;/ }' "$W/create"; then
	ok "thread_create refuses with EINVAL"
else
	bad "thread_create refuses with EINVAL"
fi

# thread_self SET_TLS: the value is refused before it is handed to the hardware layer.
body "$SYSCALL" sys_thread_self_call >"$W/self"
before "$W/self" 'kern_tls_value_valid(args[1], vm_layout.user_limit)' 'hal_task_set_tls(' \
    "thread_self SET_TLS checks the TLS value before handing it to the hardware layer"
if awk '/kern_tls_value_valid\(args\[1\]/ { f = 1; next } f { exit !/return -EINVAL;/ }' "$W/self"; then
	ok "thread_self SET_TLS refuses with EINVAL"
else
	bad "thread_self SET_TLS refuses with EINVAL"
fi

# ptrace: the register set is refused before anything is written.
body "$TASK" hal_task_set_user_gpregs >"$W/gpregs"
before "$W/gpregs" 'amd64_user_address_valid(registers->fs_base)' 'frame->rax = registers->rax;' \
    "hal_task_set_user_gpregs checks fs_base before writing the frame"
before "$W/gpregs" 'amd64_user_address_valid(registers->fs_base)' 'asm_write_msr(AMD64_MSR_FS_BASE' \
    "hal_task_set_user_gpregs checks fs_base before writing the register"
before "$W/gpregs" 'amd64_user_address_valid(registers->fs_base)' 'task->tls =' \
    "hal_task_set_user_gpregs checks fs_base before saving it"
if awk '/amd64_user_address_valid\(registers->fs_base\)/ { f = 1 } f && /return -1;/ { exit 0 } /frame->rax/ { exit 1 }' "$W/gpregs"; then
	ok "hal_task_set_user_gpregs refuses a bad fs_base with -1"
else
	bad "hal_task_set_user_gpregs refuses a bad fs_base with -1"
fi

if [ $fail -eq 0 ]; then echo PASS; else echo FAIL; fi
exit $fail
