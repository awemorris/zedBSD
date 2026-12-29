#!/bin/sh
# Builds and runs tests/dispsink-identity-host-test.c against
# userland/desktop/dispsink/identity.c, libkeiland's settings-cache.c and
# settings-app.c, settings-keys.c, and the tree's libcrypto under ASan and
# UBSan with isolated temporary HOME directories under OUTDIR.
#
#   sh tests/dispsink-identity-host-test.sh [OUTDIR]
#
# The last line is `dispsink-identity-host-test: PASS` or `FAIL (N)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:-$root/build/tmp/dispsink-identity-host-test}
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
	userland/desktop/libkeiland/settings-cache.c \
	userland/desktop/libkeiland/settings-app.c \
	userland/desktop/settings-keys/settings-keys.c; do
	o="$out/obj/kl-$(basename "$file" .c).o"
	timeout 120 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE $san \
		-I"$out/include" -I"$root" -I"$root/userland/desktop/libkeiland" \
		-c "$root/$file" -o "$o" || exit 2
	objects="$objects $o"
done

for file in \
	userland/desktop/dispsink/identity.c \
	tests/dispsink-identity-host-test.c; do
	o="$out/obj/ds-$(basename "$file" .c).o"
	timeout 120 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -Wdeclaration-after-statement \
		-D_POSIX_C_SOURCE=200809L $san \
		-I"$out/include" -I"$root" -I"$root/userland/desktop/libkeiland" \
		-c "$root/$file" -o "$o" || exit 2
	objects="$objects $o"
done

timeout 120 "$cc" $san -Wl,--wrap=RAND_bytes \
	-o "$out/dispsink-identity-host-test" $objects || exit 2

base_dir=$(mktemp -d "$out/run.XXXXXX") || exit 2
exec timeout 120 "$out/dispsink-identity-host-test" "$base_dir"
