#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, /usr/sbin/passkey's
# side of the Secure PIN (userland/base/passkey): the tries it counts, the
# lines of /etc/passkey it reads and rewrites, and the run of
# /usr/libexec/passkey-tpm.  passkey is built three times: with the whole
# passkey-tpm (userland/base/passkey-tpm, against the false chip
# tests/passkey-tpm-chip.py through tests/passkey-tpm-node.c), with a script
# the test writes in passkey-tpm's place, and with no program there.  The
# accounts and /etc/passkey are files of a new directory of its own; no chip and
# no device is used.  It needs /usr/bin/python3 with the cryptography package,
# and openssl.  The compiler is $CC, cc by default.  The last line is
# `passkey-secure-pin-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/passkey-secure-pin-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/passkey-secure-pin-host}
mkdir -p "$out/shim/crypto" "$out/obj" || exit 2

# The test's files and its socket, in a directory of a new name for each run.
dir=$(mktemp -d "$out/run.XXXXXX") || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

# passkey clears its environment before it starts passkey-tpm, so the sanitizers take their settings from here.
cat > "$dir/sanitizers.c" <<EOF || exit 2
const char *__asan_default_options(void);
const char *__ubsan_default_options(void);
const char *
__asan_default_options(void)
{
	return "detect_leaks=0:exitcode=99:log_path=$dir/sanitizer";
}
const char *
__ubsan_default_options(void)
{
	return "exitcode=99:log_path=$dir/sanitizer";
}
EOF

# Compiles one source with the test's directory, files and socket in it.
compile() {
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I. -I"$out/shim" \
		-DTPM_TEST_DIR="\"$dir\"" \
		-DTPM_TEST_SOCKET="\"$dir/chip\"" \
		-DPASSKEY_FILE="\"$dir/passkey\"" \
		-DPASSKEY_TRIES_DIRECTORY="\"$dir/tries\"" \
		-DPASSKEY_FIDO2_PATH="\"$dir/no-passkey-fido2\"" \
		-DACCOUNT_SHADOW_LOCK="\"$dir/shadow.lock\"" \
		"$@"
}

# Compiles sources into objects named after them and lists them in $objects.
gather() {
	kind=$1
	shift
	objects=
	for source in "$@"; do
		object="$out/obj/$kind-$(printf '%s' "$source" | tr / -).o"
		if [ "$kind" = stand ]; then
			compile -c "$source" -o "$object" || return 1
		else
			compile -include tests/passkey-tpm-host.h -c "$source" -o "$object" || return 1
		fi
		objects="$objects $object"
	done
}

build() {
	# The stand-ins keep the host's calls.
	gather stand tests/passkey-tpm-host.c "$dir/sanitizers.c" || return 1
	stands=$objects
	gather stand tests/passkey-tpm-node.c || return 1
	node=$objects

	# passkey-tpm, the whole program.
	gather tpm userland/base/passkey-tpm/*.c \
		userland/base/passkey-fido2/wire.c \
		userland/base/passkey/record.c \
		userland/base/passkey/request.c \
		userland/base/common/account.c \
		userland/base/login/verify.c \
		userland/base/libsecurity/tpm2-codec.c \
		userland/base/libsecurity/tpm2-key.c \
		userland/base/libsecurity/tpm2-session.c \
		userland/base/libsecurity/tpm2-template.c \
		userland/base/libpasskey/crypto-openssl.c || return 1
	${CC:-cc} -fsanitize=address,undefined $objects $node $stands -o "$dir/passkey-tpm" -lcrypto -lcrypt || return 1

	# passkey's parts other than main.c.
	gather passkey userland/base/passkey/request.c \
		userland/base/passkey/record.c \
		userland/base/passkey/tries.c \
		userland/base/passkey/recovery.c \
		userland/base/common/account.c \
		userland/base/login/verify.c || return 1
	parts=$objects

	# passkey with each thing in passkey-tpm's place: the program, the test's script, nothing.
	for place in real:passkey-tpm script:tpm-script none:no-passkey-tpm; do
		object="$out/obj/main-${place%%:*}.o"
		compile -include tests/passkey-tpm-host.h -DPASSKEY_TPM_PATH="\"$dir/${place#*:}\"" \
			-c userland/base/passkey/main.c -o "$object" || return 1
		${CC:-cc} -fsanitize=address,undefined "$object" $parts $stands -o "$dir/passkey-${place%%:*}" -lcrypt ||
			return 1
	done
}

build || { echo "passkey-secure-pin-host-test.sh: FAIL (build)"; exit 2; }

if timeout 600 /usr/bin/python3 -I -B tests/passkey-secure-pin-host-test.py "$dir"; then
	echo "passkey-secure-pin-host-test.sh: PASS"
else
	echo "passkey-secure-pin-host-test.sh: FAIL"
	exit 1
fi
