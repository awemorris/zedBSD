#!/bin/sh
# Builds and runs tests/dispsink-advert-host-test.c against
# userland/desktop/dispsink/main.c, libkeiland's POSIX socket and thread
# layers, apps/terminal/common/netdisp-proto.c, and the tree's libcrypto
# under ASan and UBSan.
#
#   sh tests/dispsink-advert-host-test.sh [OUTDIR]
#
# The last line is `dispsink-advert-host-test: PASS` or `FAIL (...)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:-$root/build/tmp/dispsink-advert-host-test}
cc=${HOST_CC:-cc}

mkdir -p "$out/include" "$out/obj" || exit 2
out=$(cd "$out" && pwd) || exit 2

for name in crypto keiland; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name" || exit 2
done

list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}

san="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
objects=""

for file in $(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES) \
	$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES); do
	o="$out/obj/crypto-$(basename "$file" .c).o"
	timeout 120 "$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE $san \
		-I"$out/include" -I"$root/userland/base/libcrypto" \
		-c "$root/$file" -o "$o" || exit 2
	objects="$objects $o"
done

for file in \
	userland/desktop/libkeiland/platform/socket-posix.c \
	userland/desktop/libkeiland/platform/thread-posix.c; do
	o="$out/obj/kl-$(basename "$file" .c).o"
	timeout 120 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE $san \
		-I"$out/include" -I"$root" \
		-c "$root/$file" -o "$o" || exit 2
	objects="$objects $o"
done

o="$out/obj/netdisp-proto.o"
timeout 120 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L $san \
	-I"$out/include" -I"$root" \
	-c "$root/apps/terminal/common/netdisp-proto.c" -o "$o" || exit 2
objects="$objects $o"

o="$out/obj/dispsink-advert-host-test.o"
timeout 120 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
	-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE $san \
	-I"$out/include" -I"$root" \
	-c "$root/tests/dispsink-advert-host-test.c" -o "$o" || exit 2
objects="$objects $o"

timeout 120 "$cc" $san \
	-o "$out/dispsink-advert-host-test" $objects -lpthread -lm || exit 2

run_dir=$(mktemp -d "$out/run.XXXXXX") || exit 2
exec timeout 120 "$out/dispsink-advert-host-test" "$run_dir"
