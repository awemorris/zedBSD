#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds a UEFI application for x86_64 with the zcc compiler, linker and
# objcopy only, loads the result into memory of the host the way a firmware
# does, runs its entry point with the Microsoft calling convention, and prints
# one result line.
#
# usage: sh run-efi.sh
#
# The application is fixtures/hello-efi.c, which includes the firmware
# interface header of the loader, with the block copy of fixtures/efi-mem.c.
# It is compiled and linked as the loader of the platform is
# (position-independent, -pie -e efi_main --gc-sections), converted by
# "objcopy -O efi-app-x86_64", checked by mk/tools/check-efi-image.py, and run
# by the host program efi-run, which expects the values written in its source.
# The tools are built with "make PLATFORM=x86_64 toolchain-zcc" when they are
# missing.  TMPDIR names the directory of the build products (default:
# build/tmp of the checkout).  The host must be x86_64 with a System V
# convention.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/efi-run
mkdir -p "$work/sysroot"

fail() {
	echo "efi-run: FAIL ($1)"
	exit 1
}

# The tools: the zcc compiler, linker and objcopy.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/cc" ] || [ ! -x "$zcc/ld" ] || [ ! -x "$zcc/objcopy" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi

# Compiles the application and the block copy as the loader is compiled.
cflags="--target=x86_64-unknown-zedbsd --sysroot=$work/sysroot -nostdinc -I$root/include/libc -I$root/include -I$root/bootloader/uefi/include -I$root -std=c11 -fPIE -Os -Wall -Wextra -Werror -ffreestanding"
for name in hello-efi efi-mem; do
	"$zcc/cc" $cflags -c -o "$work/$name.o" "$script_dir/fixtures/$name.c" || fail "compiling $name.c"
done

# Links the position-independent file, converts it and checks the result.
"$zcc/ld" -pie -e efi_main --gc-sections -o "$work/hello.elf" "$work/hello-efi.o" "$work/efi-mem.o" ||
	fail "linking the application"
"$zcc/objcopy" -O efi-app-x86_64 "$work/hello.elf" "$work/hello.efi" || fail "converting the application"
/usr/bin/python3 "$root/mk/tools/check-efi-image.py" --machine x86_64 --elf "$work/hello.elf" "$work/hello.efi" > "$work/check.log" 2>&1 || {
	cat "$work/check.log"
	fail "check-efi-image of the application"
}

# Builds the host program that loads and runs the image.
gcc -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-o "$work/efi-run" "$script_dir/efi-run.c" || fail "building efi-run"

# Runs it; its last line is the result.
timeout 120 "$work/efi-run" "$work/hello.efi" > "$work/run.log" 2>&1
status=$?
cat "$work/run.log"
[ "$status" -eq 0 ] || fail "efi-run exited with status $status"
last=$(tail -n 1 "$work/run.log")
case $last in
"efi-run: PASS "*) ;;
*) fail "efi-run printed no result line" ;;
esac
