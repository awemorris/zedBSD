#!/bin/sh
# Builds and runs tests/boot-source-mount-host-test.c, then checks the
# test with mutations of src/kern/boot.c.
#
#   sh tests/boot-source-mount-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.  CC (default clang) builds the test.
#
# The test and each mutation print PASS or FAIL / `Mn: KILLED` or
# `Mn: SURVIVED`; the script exits 1 if the test fails or a mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-source-mount.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -I$ROOT/include -I$ROOT/src -I$ROOT -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT -DCONFIG_DRIVER_FS_FAT=1 -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L -include time.h"

# build BOOT_C PANIC_C TEST_C DIRECTORY: compiles the three files and links them.
build() {
	for f in "$1" "$2" "$3"; do
		$CC $FLAGS -c "$f" -o "$4/$(basename "$f" .c).o" || return 1
	done
	$CC -fsanitize=address,undefined -Wl,--gc-sections \
	    "$4/boot.o" "$4/panic.o" "$4/boot-source-mount-host-test.o" \
	    -o "$4/test"
}

mkdir "$WORK/base" || exit 1
if ! build "$ROOT/src/kern/boot.c" "$ROOT/src/kern/panic.c" \
    "$ROOT/tests/boot-source-mount-host-test.c" "$WORK/base" \
    >"$WORK/base/build.log" 2>&1; then
	echo "BUILD FAILED"
	cat "$WORK/base/build.log"
	exit 1
fi
if ! timeout 60 "$WORK/base/test"; then
	echo "test FAILED"
	exit 1
fi

survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of boot.c and runs the test.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	cp "$ROOT/src/kern/boot.c" "$WORK/$id/boot.c"
	perl -0pi -e "$expr" "$WORK/$id/boot.c"
	if cmp -s "$ROOT/src/kern/boot.c" "$WORK/$id/boot.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build "$WORK/$id/boot.c" "$ROOT/src/kern/panic.c" \
	    "$ROOT/tests/boot-source-mount-host-test.c" "$WORK/$id" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run.log"))"
	fi
}


# M1: an absent slot that a parameter uses is left empty too.
mutate M1 's/if \(absent && !used\)/if (absent \&\& used >= 0)/'
# M2: an absent slot stops the boot again.
mutate M2 's/if \(absent && !used\)/if (0 && absent && !used)/'
# M3: a disk that cannot be read, or a second match, counts as absence.
mutate M3 's/if \(error == ENOENT\)\n\t\t\t\tabsent = 1;/if (error != 0)\n\t\t\t\tabsent = 1;/'
# M4: the overlay root does not count as a use.
mutate M4 's/values\[0\] = kern_boot_parameters_overlay_root\(parameters\);/values[0] = NULL;/'
# M5: the last swap source does not count as a use.
mutate M5 's/values\[2U \+ index\] = kern_boot_parameters_swap\(parameters, index\);/values[2U + index] = index == 3U ? NULL : kern_boot_parameters_swap(parameters, index);/'
# M6: a file of any slot counts as a use of every slot.
mutate M6 's/error == 0 && reference.slot == slot/error == 0 \&\& reference.slot < slot + 4U/'
# M7: the reference to the skipped origin disk is not given back.
mutate M7 's/if one was taken. \*\/\n\t\t\tdisk_release\(disk\);/if one was taken. *\/\n/'
# M8: an origin whose contents are not known counts as no FAT.
mutate M8 's/\(identity.flags & KERN_BLKID_TYPE\) != 0U/1/'
# M9: an origin that is a FAT counts as absent.
mutate M9 's/kern_strcmp\(identity.type, "vfat"\) != 0/1/'
# M10: an origin whose identity cannot be read stops the boot.
mutate M10 's/\n\t\t\terror = 0;\n\t\t\} else \{\n\t\t\tabsent = 1;/\n\t\t} else {\n\t\t\tabsent = 1;/'

# M11: the third swap source does not count as a use.
mutate M11 's/values\[2U \+ index\] = kern_boot_parameters_swap\(parameters, index\);/values[2U + index] = index == 2U ? NULL : kern_boot_parameters_swap(parameters, index);/'
# M12: an origin that holds a swap area does not count as absent.
mutate M12 's/kern_strcmp\(identity.type, "vfat"\) != 0/kern_strcmp(identity.type, "ufs") == 0/'
# M13: a use of a slot with a smaller number counts as a use of this one.
mutate M13 's/reference.slot == slot/reference.slot <= slot/'
# M14: contents that could not be identified count as absence.
mutate M14 's/if \(error == ENOENT\)\n\t\t\t\tabsent = 1;/if (error == ENOENT || error == EINVAL)\n\t\t\t\tabsent = 1;/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
