#!/bin/sh
#
# Builds and runs the host unit test of libcrypto's AES-CMAC and AES-CCM
# under ASan and UBSan.
#
#   sh tests/cryc-mac-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: cryc-mac-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/obj"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

# The source lists of libcrypto, as its Makefile reads them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

# The two parts under test once more, with the warnings on.
for name in cryc-cmac cryc-ccm; do
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsyntax-only \
		-I"$out/include" -I"$root/userland/base/libcrypto" "$root/userland/base/libcrypto/$name.c"
done

# shellcheck disable=SC2086
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -I"$root/tests" \
	-o "$out/cryc-mac-host-test" "$root/tests/cryc-mac-host-test.c" $objects -lpthread

status=0
timeout 300 "$out/cryc-mac-host-test" "$root/tests/data/smb-vectors.txt" || status=$?
if [ $status -ne 0 ]; then
	echo "cryc-mac: FAIL"
	exit 1
fi
echo "cryc-mac: PASS"
