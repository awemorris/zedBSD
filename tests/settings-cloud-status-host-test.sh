#!/bin/sh
# Builds and runs tests/settings-cloud-status-host-test.c (the sync lines of
# Settings' Cloud page on the fake online accounts of
# tests/settings-host-stubs.c, against stand-in daemons) under ASan and UBSan,
# from the top of the tree.  Pictures of the page are left in BUILD_DIR.  The
# directory's path must be short enough for the daemons' Unix sockets.  Last
# line: settings-cloud-status: PASS or FAIL.
#   sh tests/settings-cloud-status-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/scs}
mkdir -p "$out/libexec" "$out/h"
out=$(cd "$out" && pwd -P)

# The socket of the longest kind must fit a Unix socket's name.
if [ ${#out} -gt 58 ]; then
	echo "BUILD_DIR is too long for Unix socket paths: $out" >&2
	exit 2
fi

# The programs that stand for the daemons installed.
for program in mailsync calendarsync cloudsync; do
	printf '#!/bin/sh\n' > "$out/libexec/$program"
	chmod 755 "$out/libexec/$program"
done

# Every object of the host renderer, the renderer's own main left out.
SANITIZE=address,undefined EXTRA_CFLAGS="-DKEILAND_LIBEXECDIR=\"$out/libexec\"" \
    sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "settings-cloud-status: FAIL (build of Settings, $out/build.log)"; exit 1; }
cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-cloud-status-host-test.c -o "$out/test.o" ||
	{ echo "settings-cloud-status: FAIL (build)"; exit 1; }
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
$cc -fsanitize=address,undefined -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "settings-cloud-status: FAIL (link)"; exit 1; }
HOME="$out/h" TZ=UTC timeout 300 "$out/test" "$out/libexec" "$out"
