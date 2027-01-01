#!/bin/sh
#
# Builds and runs the host test of rdpd's connections that have not signed in,
# with the tree's libcrypto, libssl and librdp, under ASan and UBSan.
#
#   sh tests/rdpd-startup-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdpd-startup-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/obj" "$out/state"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto ssl; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

# The source lists of the libraries, as their Makefiles read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
sources="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)
$(list userland/base/libssl/sources.mk LIBSSL_SOURCES)
$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)
userland/desktop/librdp/rdp-tls.c"
check="-fsanitize=address,undefined -fno-sanitize-recover=all"
objects=""
for file in $sources; do
	o=$out/obj/$(echo "$file" | tr / _).o
	# shellcheck disable=SC2086
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE $check \
		-I"$out/include" -I"$root" -I"$root/userland/base/libcrypto" -I"$root/userland/base/libssl" \
		-c "$root/$file" -o "$o"
	objects="$objects $o"
done

# The parts of rdpd the test does not reach are dropped, or left without a body.
# shellcheck disable=SC2086
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -D_GNU_SOURCE -U_FORTIFY_SOURCE -no-pie $check \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	-I"$out/include" -I"$root" -DTEST_DIR="\"$out\"" \
	-o "$out/rdpd-startup-host-test" "$root/tests/rdpd-startup-host-test.c" \
	"$root/userland/desktop/wayland/rdp-headless-proto.c" $objects -lpthread
timeout 120 "$out/rdpd-startup-host-test"
