#!/bin/sh
# Builds and runs tests/sudo-sudoers-host-test.c (sudo's reading of
# /etc/sudoers, its match and the canonical path) under ASan and UBSan, from the
# top of the tree.  The compiler is $CC, cc by default.
# The last line is `sudo-sudoers-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
#   sh tests/sudo-sudoers-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-sudoers-host}
mkdir -p "$out" || exit 2
TMPDIR=$(cd "$out" && pwd) || exit 2
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

# The owner of the file of rules, and the group that may write it, are the test's.
cat > "$out/sudoers-stand-ins.h" <<'EOT' || exit 2
#include <sys/types.h>
extern uid_t sudo_test_owner;
extern gid_t sudo_test_group;
EOT
defines="-DSUDOERS_OWNER=sudo_test_owner -DSUDOERS_GROUP=sudo_test_group"
objects=
for source in sudoers-read sudoers-parse sudoers-match sudoers-list command; do
	object=$out/$source.o
	# shellcheck disable=SC2086
	${CC:-cc} $flags $defines -include "$out/sudoers-stand-ins.h" -c "userland/base/sudo/$source.c" -o "$object" ||
		{ echo "sudo-sudoers-host-test: FAIL (build)"; exit 2; }
	objects="$objects $object"
done
# shellcheck disable=SC2086
${CC:-cc} $flags tests/sudo-sudoers-host-test.c $objects -o "$out/test" ||
	{ echo "sudo-sudoers-host-test: FAIL (build)"; exit 2; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$TMPDIR" || { echo "sudo-sudoers-host-test: FAIL"; exit 1; }
