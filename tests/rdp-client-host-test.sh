#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop program's command line,
# password from standard input and keyboard mapping.  No password given to it
# may appear in what it prints.
#
#   sh tests/rdp-client-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-client-host-test.sh OUTDIR}
mkdir -p "$out/include"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto keiland; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

# The tree's libcrypto, from its own source list, for OPENSSL_cleanse.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
mkdir -p "$out/obj-crypto"
objects=""
for file in $(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES) \
	$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES); do
	o=$out/obj-crypto/$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

# shellcheck disable=SC2086
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$out/include" -I"$root" \
	-o "$out/rdp-client-host-test" "$root/tests/rdp-client-host-test.c" \
	"$root/userland/desktop/rdp/args.c" "$root/userland/desktop/rdp/input.c" \
	"$root/apps/terminal/common/rdp-hosts.c" $objects -lpthread

status=0
timeout 60 "$out/rdp-client-host-test" > "$out/client.log" 2>&1 || status=$?
cat "$out/client.log"
if grep -q -a 'Pa55-Secret' "$out/client.log"; then
	echo "rdp-client: FAIL (1): the output holds a password"
	exit 1
fi
if [ $status -ne 0 ]; then
	echo "rdp-client: FAIL (1): status $status"
	exit 1
fi
echo "rdp-client: PASS"
