#!/bin/sh
#
# Builds and runs the host test of the Japanese keyboard's keys in Remote
# Desktop, and of "rdpd --fingerprint": its two lines against the host's
# openssl, and a certificate that cannot be read, which must not be made.
#
#   sh tests/rdp-keys-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-keys-host-test.sh OUTDIR}
mkdir -p "$out/include/truetype" "$out/include/keiland" "$out/certs"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/"
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/"
for name in crypto ssl vulkan; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"

status=0

# The keys: the four tables, with what they do not reach dropped by the linker.
desktop=$root/userland/desktop
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$out/include" -I"$root" -I"$desktop/libtruetype" \
	-o "$out/rdp-keys-host-test" "$root/tests/rdp-keys-host-test.c" \
	"$desktop/rdp/input.c" "$desktop/rdpd/hid.c" "$root/apps/terminal/common/rdp-tab.c"
timeout 60 "$out/rdp-keys-host-test" || status=1

# rdpd itself, with the tree's libcrypto and libssl, from their own source lists.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
mkdir -p "$out/obj"
objects=""
for file in $(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES) \
	$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES) \
	$(list userland/base/libssl/sources.mk LIBSSL_SOURCES) \
	$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES); do
	o=$out/obj/$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -I"$root/userland/base/libcrypto" -I"$root/userland/base/libssl" \
		-c "$root/$file" -o "$o"
	objects="$objects $o"
done
# shellcheck disable=SC2086
"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -o "$out/rdpd" \
	"$desktop/rdpd/main.c" "$desktop/rdpd/hid.c" "$desktop/rdpd/session.c" \
	"$desktop/sessiond/runtime-dir.c" "$desktop/wayland/rdp-headless-proto.c" $objects -lpthread

# Two certificates of the host's openssl; the second lies in a file with no key beside it.
certs=$out/certs
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 \
	-keyout "$certs/one.key" -out "$certs/one.pem" -subj "/CN=one" 2>/dev/null
openssl req -x509 -newkey rsa:2048 -nodes -days 30 \
	-keyout "$certs/two.key" -out "$certs/two.pem" -subj "/CN=two" 2>/dev/null

failed=0
check() {
	if ! eval "$2"; then
		echo "FAIL fingerprint: $1"
		failed=$((failed + 1))
	fi
}

for name in one two; do
	# The host's fingerprint as 64 small digits, and in capitals in groups of four.
	want=$(openssl x509 -in "$certs/$name.pem" -noout -fingerprint -sha256 | sed 's/.*=//; s/://g')
	small=$(printf '%s' "$want" | tr 'A-F' 'a-f')
	grouped=$(printf '%s' "$want" | sed 's/..../&  /g; s/  $//')
	printf '%s\n%s\n' "$small" "$grouped" > "$certs/$name.want"
	code=0
	timeout 60 "$out/rdpd" --fingerprint -c "$certs/$name.pem" > "$certs/$name.got" 2> "$certs/$name.err" || code=$?
	check "$name exit status $code" '[ $code -eq 0 ]'
	check "$name lines differ from openssl" 'cmp -s "$certs/$name.want" "$certs/$name.got"'
	check "$name wrote to stderr" '[ ! -s "$certs/$name.err" ]'
done

# A file that is not there, one without a certificate, and the key alone: status 1, the path and a
# reason on stderr, nothing on stdout, and no file made or changed.
printf 'not a certificate\n' > "$certs/text.pem"
before=$(ls "$certs" | grep -v '^bad\.' ; cksum "$certs/text.pem" "$certs/one.key")
for path in "$certs/absent.pem" "$certs/text.pem" "$certs/one.key"; do
	code=0
	timeout 60 "$out/rdpd" --fingerprint -c "$path" > "$certs/bad.got" 2> "$certs/bad.err" || code=$?
	check "$path exit status $code" '[ $code -eq 1 ]'
	check "$path printed a fingerprint" '[ ! -s "$certs/bad.got" ]'
	check "$path not named on stderr" 'grep -q -F "rdpd: $path: " "$certs/bad.err"'
done
after=$(ls "$certs" | grep -v '^bad\.' ; cksum "$certs/text.pem" "$certs/one.key")
check "a file was made or changed" '[ "$before" = "$after" ]'
check "the absent certificate was made" '[ ! -e "$certs/absent.pem" ]'

# -c with no file: the usage and status 1, never the default certificate's fingerprint.
code=0
timeout 60 "$out/rdpd" --fingerprint -c > "$certs/bad.got" 2> "$certs/bad.err" || code=$?
check "-c without a file exit status $code" '[ $code -eq 1 ]'
check "-c without a file printed a fingerprint" '[ ! -s "$certs/bad.got" ]'
check "-c without a file gave no usage" 'grep -q -F "usage: rdpd --fingerprint [-c certificate]" "$certs/bad.err"'

# The default certificate, where the host has none.
if [ ! -e /var/db/rdpd/cert.pem ]; then
	code=0
	timeout 60 "$out/rdpd" --fingerprint > "$certs/bad.got" 2> "$certs/bad.err" || code=$?
	check "default path exit status $code" '[ $code -eq 1 ]'
	check "default path not named on stderr" 'grep -q -F "rdpd: /var/db/rdpd/cert.pem: " "$certs/bad.err"'
fi

if [ $failed -ne 0 ]; then
	echo "rdp-fingerprint: FAIL ($failed)"
	status=1
else
	echo "rdp-fingerprint: PASS"
fi
exit $status
