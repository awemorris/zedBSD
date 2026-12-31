#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, what
# passkey-tpm's helper does with the chip (userland/base/passkey-tpm/chip.c)
# against the false chip tests/passkey-tpm-chip.py, reached through
# tests/passkey-tpm-node.c.  No chip and no device is used.  It needs
# /usr/bin/python3 with the cryptography package.  The compiler is $CC, cc by
# default.  The last line is `passkey-tpm-chip-host-test.sh: PASS` or `FAIL`;
# exits 2 if it cannot build.
#   sh tests/passkey-tpm-chip-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/passkey-tpm-chip-host}
mkdir -p "$out/shim/crypto" || exit 2

# A socket of a new name for each run, in a directory of its own.
directory=$(mktemp -d "$out/s.XXXXXX") || exit 2
socket=$directory/chip

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-DTPM_TEST_SOCKET="\"$socket\"" \
	-I. -I"$out/shim" \
	tests/passkey-tpm-chip-host-test.c \
	tests/passkey-tpm-node.c \
	userland/base/passkey-tpm/chip.c \
	userland/base/passkey-tpm/wire.c \
	userland/base/passkey-fido2/wire.c \
	userland/base/passkey/record.c \
	userland/base/libsecurity/tpm2-codec.c \
	userland/base/libsecurity/tpm2-key.c \
	userland/base/libsecurity/tpm2-session.c \
	userland/base/libsecurity/tpm2-template.c \
	userland/base/libpasskey/crypto-openssl.c \
	-o "$out/test" -lcrypto ||
	{ echo "passkey-tpm-chip-host-test.sh: FAIL (build)"; exit 2; }

if ASAN_OPTIONS=detect_leaks=0 timeout 120 /usr/bin/python3 -I -B \
	tests/passkey-tpm-chip-host-test.py "$out/test" "$socket"; then
	echo "passkey-tpm-chip-host-test.sh: PASS"
else
	echo "passkey-tpm-chip-host-test.sh: FAIL"
	exit 1
fi
