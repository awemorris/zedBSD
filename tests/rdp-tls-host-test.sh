#!/bin/sh
#
# Builds and runs the host test of the RDP client's TLS: the tree's libcrypto
# and libssl, a server on 127.0.0.1, and certificates made with the host's
# openssl.
#
#   sh tests/rdp-tls-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-tls-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/certs"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto ssl; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

# The source lists of the two libraries, as their Makefiles read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
sources="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)
$(list userland/base/libssl/sources.mk LIBSSL_SOURCES)
$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)"

# A test CA, a certificate it signed, and a self-signed one.
certs=$out/certs
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/ca.key" -out "$certs/ca.pem" -subj "/CN=RDP test CA" \
	-addext "basicConstraints=critical,CA:TRUE" \
	-addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
	-keyout "$certs/leaf.key" -out "$certs/leaf.csr" -subj "/CN=rdp test server" 2>/dev/null
printf '%s\n' 'subjectAltName=DNS:localhost,IP:127.0.0.1,IP:::1' \
	'basicConstraints=CA:FALSE' 'keyUsage=critical,digitalSignature' \
	'extendedKeyUsage=serverAuth' > "$certs/leaf.ext"
openssl x509 -req -in "$certs/leaf.csr" -CA "$certs/ca.pem" -CAkey "$certs/ca.key" \
	-set_serial 2 -days 3650 -extfile "$certs/leaf.ext" -out "$certs/leaf.pem" 2>/dev/null
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/self.key" -out "$certs/self.pem" -subj "/CN=self" \
	-addext "subjectAltName=DNS:localhost" 2>/dev/null
openssl x509 -in "$certs/leaf.pem" -outform DER -out "$certs/leaf.der" 2>/dev/null
openssl x509 -in "$certs/self.pem" -outform DER -out "$certs/self.der" 2>/dev/null

# The fingerprints as the host's openssl writes them.
fingerprint() {
	openssl x509 -in "$1" -noout -fingerprint -sha256 | sed 's/.*=//; s/://g' | tr 'A-F' 'a-f'
}
leaf_fp=$(fingerprint "$certs/leaf.pem")
self_fp=$(fingerprint "$certs/self.pem")

# Built and run once with the address and undefined checkers, once with the thread checker.
for check in address,undefined thread; do
	obj=$out/obj-$check
	mkdir -p "$obj"
	objects=""
	for file in $sources; do
		o=$obj/$(basename "$file" .c).o
		"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=$check -fno-sanitize-recover=all \
			-I"$out/include" -I"$root" -I"$root/userland/base/libcrypto" -I"$root/userland/base/libssl" \
			-c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
		-fsanitize=$check -fno-sanitize-recover=all -I"$out/include" -I"$root" \
		-o "$obj/rdp-tls-host-test" "$root/tests/rdp-tls-host-test.c" \
		"$root/userland/desktop/librdp/rdp-tls.c" $objects -lpthread
	timeout 60 "$obj/rdp-tls-host-test" "$certs" "$leaf_fp" "$self_fp"
done
echo "rdp-tls: PASS"
