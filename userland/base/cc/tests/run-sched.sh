#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares the programs gen-prog writes, built by the host's clang -O0, with
# the same programs built by zcc for riscv64 and the Sukuna RISC processor at
# -O2 and -Os, once with the instruction scheduling pass and once without it,
# and run with qemu-riscv64 (user mode).  All four outputs must equal the
# reference's.
#
# usage: sh run-sched.sh --zcc PATH --out DIR [--seeds A-B] [--jobs N]
#
# The seeds default to 1-300 and the jobs to 2 (at most 4).  The programs are
# linked statically with the host's riscv64 C library; on a host that cannot
# link or run such a program the script writes SKIP and does not count it as
# PASS.  DIR/on and DIR/off keep what run-prog.sh left of each build.
#
# The last line is "run-sched: PASS ...", "run-sched: SKIP ..." or
# "run-sched: FAIL ...".  The exit status is 0 (also for SKIP), 1 for a failed
# seed and 2 for a wrong call.
#

set -u

usage="usage: sh run-sched.sh --zcc PATH --out DIR [--seeds A-B] [--jobs N]"

script_dir=$(cd "$(dirname "$0")" && pwd)

zcc=
out=
seeds=1-300
jobs=2
while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	--seeds) seeds=$2 ;;
	--jobs) jobs=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

if [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "run-sched: no compiler at $zcc" >&2
	exit 2
fi

mkdir -p "$out"

# The host must link a riscv64 program against its C library and run it.
if ! command -v qemu-riscv64 >/dev/null 2>&1; then
	echo "run-sched: SKIP (qemu-riscv64 not found; not counted as PASS)"
	exit 0
fi
printf 'int printf(const char *, ...);\nint main(void) { printf("ok\\n"); return 0; }\n' > "$out/probe.c"
if ! clang --target=riscv64-linux-gnu -static -w -o "$out/probe.bin" "$out/probe.c" > "$out/probe.log" 2>&1; then
	echo "run-sched: SKIP (cannot link a riscv64 program; not counted as PASS)"
	exit 0
fi
if ! timeout 60 qemu-riscv64 "$out/probe.bin" > "$out/probe.out" 2>&1; then
	echo "run-sched: SKIP (cannot run a riscv64 program; not counted as PASS)"
	exit 0
fi

# Runs the seeds with the pass on, then with it off.
failed=
for side in on off; do
	flags="--target=riscv64 -mcpu=sukuna"
	if [ "$side" = off ]; then
		flags="$flags -fno-zcc-pass=schedule"
	fi

	if ! sh "$script_dir/run-prog.sh" --seeds "$seeds" --zcc "$zcc" --out "$out/$side" --levels O2,Os --jobs "$jobs" \
		--zcc-flags "$flags" --link "clang --target=riscv64-linux-gnu -static" --run qemu-riscv64 > "$out/$side.log" 2>&1; then
		failed="$failed $side"
	fi
	tail -n 1 "$out/$side.log"
done

if [ -n "$failed" ]; then
	echo "run-sched: FAIL (pass$failed; see $out)"
	exit 1
fi
echo "run-sched: PASS (seeds $seeds, -O2 and -Os, pass on and off)"
exit 0
