#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the tests of ssh-bcrypt.c with the host compiler and the
# sanitizers, runs them, and prints one result line:
#   - the table of pi in ssh-bcrypt.c is the one tools/make-pi-table.py
#     computes;
#   - test-bcrypt: the known answers and the refusals;
#   - compare-random: random derivations against python3-bcrypt, skipped
#     ("not run") on a host without that module;
#   - test-key-failure: ssh-key.c when SHA-512 fails.
#
# usage: sh run-host.sh
#
# The crypto library is the host's OpenSSL 3, whose names ssh-crypto.c
# includes as <crypto/...>.  CC names the compiler (default cc).  TMPDIR names
# the directory under which a new directory of build products is made
# (default: build/tmp of the checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
compiler=${CC:-cc}
base=${TMPDIR:-$root/build/tmp}
mkdir -p "$base" || exit 1
work=$(mktemp -d "$base/ssh-tests.XXXXXX") || exit 1
export PYTHONDONTWRITEBYTECODE=1

fail() {
	echo "ssh-tests: FAIL ($1)"
	exit 1
}

flags="-std=c89 -O1 -g -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

# Gives ssh-crypto.c the host's OpenSSL under the names it includes.
mkdir -p "$work/include/crypto" || fail "making the include directory"
for header in crypto evp rand; do
	echo "#include <openssl/$header.h>" > "$work/include/crypto/$header.h" || fail "writing $header.h"
done

# The table of pi in the source is the computed one.
timeout 120 /usr/bin/python3 -I "$ssh_dir/tools/make-pi-table.py" --check "$ssh_dir/ssh-bcrypt.c" ||
	fail "the table of pi"

# The known answers; test-bcrypt.c includes ssh-bcrypt.c.
timeout 300 $compiler $flags -I"$ssh_dir" -o "$work/test-bcrypt" \
	"$script_dir/test-bcrypt.c" "$script_dir/stubs.c" -lcrypto || fail "building test-bcrypt"
timeout 600 "$work/test-bcrypt" || fail "test-bcrypt"

# Random derivations against python3-bcrypt, where the host has it.
has_bcrypt=1
timeout 60 /usr/bin/python3 -I -c 'import bcrypt' 2>/dev/null || has_bcrypt=0
if [ "$has_bcrypt" = 1 ]; then
	timeout 300 $compiler $flags -I"$ssh_dir" -o "$work/derive" \
		"$script_dir/derive.c" "$ssh_dir/ssh-bcrypt.c" "$script_dir/stubs.c" -lcrypto || fail "building derive"
	timeout 900 /usr/bin/python3 -I "$script_dir/compare-random.py" "$work/derive" 500 || fail "compare-random"
else
	echo "compare-random: not run (no python3-bcrypt module)"
fi

# ssh-key.c when SHA-512 fails.  Only ssh-crypto.c's ssh_sha512 is renamed.
timeout 300 $compiler $flags -I"$ssh_dir" -I"$work/include" -Dssh_sha512=ssh_sha512_real \
	-c -o "$work/ssh-crypto.o" "$ssh_dir/ssh-crypto.c" || fail "building ssh-crypto.o"
timeout 300 $compiler $flags -I"$ssh_dir" -o "$work/test-key-failure" \
	"$script_dir/test-key-failure.c" "$work/ssh-crypto.o" \
	"$ssh_dir/ssh-key.c" "$ssh_dir/ssh-bcrypt.c" "$ssh_dir/ssh-buf.c" "$ssh_dir/ssh-common.c" \
	-lcrypto || fail "building test-key-failure"
timeout 600 "$work/test-key-failure" || fail "test-key-failure"

echo "ssh-tests: PASS"
exit 0
