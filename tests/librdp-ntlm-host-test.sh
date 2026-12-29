#!/bin/sh
#
# Builds and runs the host unit tests for librdp's shared NTLMv2 primitives
# and CredSSP wire codecs against the tree's libcrypto under ASan and UBSan.
#
#   sh tests/librdp-ntlm-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: librdp-ntlm-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/obj"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

# The source lists of libcrypto and librdp, as their Makefiles read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"
rdp="$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)"

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done
for file in $rdp; do
	o=$out/obj/rdp-$(basename "$file" .c).o
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -c "$root/$file" -o "$o"
	objects="$objects $o"
done
# shellcheck disable=SC2086
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-Wl,--wrap=free -Wl,--wrap=RAND_bytes \
	-I"$out/include" -I"$root" \
	-o "$out/librdp-ntlm-host-test" "$root/tests/librdp-ntlm-host-test.c" $objects -lpthread

status=0
timeout 60 "$out/librdp-ntlm-host-test" || status=$?
if [ $status -ne 0 ]; then
	echo "librdp-ntlm: FAIL (1)"
	exit 1
fi
status=0
ASAN_OPTIONS=detect_stack_use_after_return=0 timeout 60 "$out/librdp-ntlm-host-test" || status=$?
if [ $status -ne 0 ]; then
	echo "librdp-ntlm: FAIL (1)"
	exit 1
fi
echo "librdp-ntlm: PASS"
