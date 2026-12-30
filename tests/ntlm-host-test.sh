#!/bin/sh
#
# Builds and runs the host unit test of libntlm (NTLMv2 and SPNEGO) under
# ASan and UBSan.
#
#   sh tests/ntlm-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: ntlm-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/obj"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

# The source lists of libcrypto and libntlm, as their users read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"
ntlm="$(list userland/base/libntlm/sources.mk LIBNTLM_SOURCES)"

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done
for file in $ntlm; do
	o=$out/obj/ntlm-$(basename "$file" .c).o
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -c "$root/$file" -o "$o"
	objects="$objects $o"
done
# shellcheck disable=SC2086
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -I"$root/tests" \
	-o "$out/ntlm-host-test" "$root/tests/ntlm-host-test.c" $objects -lpthread

status=0
timeout 300 "$out/ntlm-host-test" "$root/tests/data/smb-vectors.txt" || status=$?
if [ $status -ne 0 ]; then
	echo "ntlm: FAIL"
	exit 1
fi
echo "ntlm: PASS"
