#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop session thread: the
# tree's librdp, libssl, libcrypto and libkeiland socket and thread code, a
# server on 127.0.0.1, and a certificate made with the host's openssl.
#
#   sh tests/rdp-session-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-session-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/certs"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto ssl keiland; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"

# The source lists of the libraries, as their Makefiles read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
library="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)
$(list userland/base/libssl/sources.mk LIBSSL_SOURCES)"
client="userland/desktop/rdp/rdp-client.c
userland/desktop/librdp/rdp-tls.c
$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)
userland/desktop/libkeiland/platform/socket-posix.c
userland/desktop/libkeiland/platform/thread-posix.c"

# The server's certificate, and its fingerprint as the host's openssl writes it.
certs=$out/certs
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/self.key" -out "$certs/self.pem" -subj "/CN=self" \
	-addext "subjectAltName=DNS:localhost" 2>/dev/null
fingerprint=$(openssl x509 -in "$certs/self.pem" -noout -fingerprint -sha256 |
	sed 's/.*=//; s/://g' | tr 'A-F' 'a-f')

# Short time limits, so that each is reached.
limits="-DRDP_CONNECT_TIMEOUT_MS=1000 -DRDP_TLS_TIMEOUT_MS=1500
	-DRDP_LOGON_TIMEOUT_MS=1500 -DRDP_SEND_TIMEOUT_MS=1000"

# Built and run with the address and undefined checkers, and with the thread checker.
for check in address,undefined thread; do
	obj=$out/obj-$check
	mkdir -p "$obj"
	objects=""
	for file in $library; do
		o=$obj/$(basename "$file" .c).o
		"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=$check -fno-sanitize-recover=all \
			-I"$out/include" -I"$root/userland/base/libcrypto" -I"$root/userland/base/libssl" \
			-c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	for file in $client tests/rdp-session-host-test.c; do
		o=$obj/client-$(basename "$file" .c).o
		# shellcheck disable=SC2086
		"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE $limits \
			-fsanitize=$check -fno-sanitize-recover=all -I"$out/include" -I"$root" \
			-I"$root/userland/desktop/libkeiland" -c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	"$cc" -fsanitize=$check -Wl,--wrap=free -Wl,--wrap=realloc \
		-o "$obj/rdp-session-host-test" $objects -lpthread

	# The whole suite, then the start and stop loop; neither may print the password.
	for run in cases stress; do
		log=$obj/$run.log
		status=0
		timeout 120 "$obj/rdp-session-host-test" "$certs" "$fingerprint" $run > "$log" 2>&1 ||
			status=$?
		cat "$log"
		if grep -q -a 'Pa55-Secret' "$log"; then
			echo "rdp-session: FAIL (1): the output holds the password"
			exit 1
		fi
		if [ $status -ne 0 ]; then
			echo "rdp-session: FAIL (1): $check $run status $status"
			exit 1
		fi
	done
done
echo "rdp-session: PASS"
