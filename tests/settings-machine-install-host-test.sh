#!/bin/sh
# Builds and runs tests/settings-machine-install-host-test.c under ASan and
# UBSan from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/settings-machine-install-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
out=${1:-build/tmp/settings-machine-install}
mkdir -p "$out/bin" "$out/home"

printf '#!/bin/sh\nexit 0\n' > "$out/bin/installer"
printf '#!/bin/sh\nexit 0\n' > "$out/bin/klsudo"
chmod +x "$out/bin/installer" "$out/bin/klsudo"

EXTRA_CFLAGS="-DKEILAND_BINDIR=\"$top/$out/bin\"" \
SANITIZE=address,undefined \
	sh tests/settings-host-build.sh "$out/build" > "$out/build.log" 2>&1 ||
	{ cat "$out/build.log" >&2; echo "FAIL (build of Settings)"; exit 1; }

cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/build/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-machine-install-host-test.c -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }

objects=$(ls "$out"/build/obj/*.o | grep -v '/host-settings-host-render\.o$')
$cc -fsanitize=address,undefined -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "FAIL (link)"; exit 1; }

env ASAN_OPTIONS=detect_leaks=0 HOME="$top/$out/home" timeout 120 "$out/test"
