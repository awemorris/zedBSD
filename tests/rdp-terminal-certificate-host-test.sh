#!/bin/sh
#
# Builds and runs the host test of mikuterm's RDP certificate probing, worker
# verification, and launch-screen certificate prompt against loopback servers
# on 127.0.0.1.
#
#   sh tests/rdp-terminal-certificate-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-terminal-certificate-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/certs"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

for name in crypto ssl keiland truetype; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"
sed 's/@PROJECT_VERSION@/0.1.0/g' \
	"$root/apps/terminal/common/mikuterm-version.h.in" > "$out/include/mikuterm-version.h"

# The source lists of the libraries, as their Makefiles read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
library="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)
$(list userland/base/libssl/sources.mk LIBSSL_SOURCES)
$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)"

terminal="apps/terminal/common/rdp-thread.c
apps/terminal/common/rdp-hosts.c
apps/terminal/common/rdp-tab.c
apps/terminal/common/known-hosts.c
apps/terminal/linux/folder.c
userland/desktop/librdp/rdp-tls.c
userland/desktop/librdp/rdp-known.c
userland/desktop/libkeiland/platform/socket-posix.c
userland/desktop/libkeiland/platform/thread-posix.c"

# Certificates: a test CA, a CA-signed leaf, and two self-signed certificates.
certs=$out/certs
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/ca.key" -out "$certs/ca.pem" -subj "/CN=RDP Terminal Test CA" \
	-addext "basicConstraints=critical,CA:TRUE" \
	-addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
	-keyout "$certs/leaf.key" -out "$certs/leaf.csr" -subj "/CN=localhost" 2>/dev/null
printf '%s\n' 'subjectAltName=DNS:localhost,IP:127.0.0.1,IP:::1' \
	'basicConstraints=CA:FALSE' 'keyUsage=critical,digitalSignature' \
	'extendedKeyUsage=serverAuth' > "$certs/leaf.ext"
openssl x509 -req -in "$certs/leaf.csr" -CA "$certs/ca.pem" -CAkey "$certs/ca.key" \
	-set_serial 2 -days 3650 -extfile "$certs/leaf.ext" -out "$certs/leaf.pem" 2>/dev/null
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/self.key" -out "$certs/self.pem" -subj "/CN=self" \
	-addext "subjectAltName=DNS:localhost,IP:127.0.0.1" 2>/dev/null
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/other.key" -out "$certs/other.pem" -subj "/CN=other" \
	-addext "subjectAltName=DNS:localhost,IP:127.0.0.1" 2>/dev/null

fingerprint() {
	openssl x509 -in "$1" -noout -fingerprint -sha256 | sed 's/.*=//; s/://g' | tr 'A-F' 'a-f'
}
leaf_fp=$(fingerprint "$certs/leaf.pem")
self_fp=$(fingerprint "$certs/self.pem")
other_fp=$(fingerprint "$certs/other.pem")

# Built and run under AddressSanitizer+UBSan and under ThreadSanitizer.
for check in address,undefined thread; do
	obj=$out/obj-$check
	run_dir=$out/run-$check-$$
	mkdir -p "$obj" "$run_dir"
	objects=""
	for file in $library; do
		o=$obj/lib-$(basename "$file" .c).o
		"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=$check -fno-sanitize-recover=all \
			-ffunction-sections -fdata-sections \
			-I"$out/include" -I"$root" -I"$root/userland/base/libcrypto" -I"$root/userland/base/libssl" \
			-c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	for file in $terminal tests/rdp-terminal-certificate-host-test.c; do
		o=$obj/term-$(basename "$file" .c).o
		"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
			-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_GNU_SOURCE \
			-DMIKUTERM_HAVE_WSL=0 -D_stricmp=strcasecmp \
			-DRDP_THREAD_HANDSHAKE_TIMEOUT_MS=1500 \
			-fsanitize=$check -fno-sanitize-recover=all \
			-ffunction-sections -fdata-sections \
			-I"$out/include" -I"$root" -I"$root/apps/terminal/common" \
			-I"$root/userland/desktop/libkeiland" \
			-c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	# shellcheck disable=SC2086
	"$cc" -fsanitize=$check -Wl,--gc-sections \
		-Wl,--wrap=rdp_tls_context_new -Wl,--wrap=rdp_tls_judge \
		-o "$obj/rdp-terminal-certificate-host-test" $objects -lpthread

	log=$obj/run.log
	status=0
	timeout 60 "$obj/rdp-terminal-certificate-host-test" \
		"$certs" "$run_dir" "$leaf_fp" "$self_fp" "$other_fp" > "$log" 2>&1 || status=$?
	cat "$log"
	if grep -q -a 'Pa55-Secret-Term9' "$log"; then
		echo "rdp-terminal-certificate: FAIL (1): output holds password"
		exit 1
	fi
	if [ $status -ne 0 ]; then
		echo "rdp-terminal-certificate: FAIL (1): $check status $status"
		exit 1
	fi
done
echo "rdp-terminal-certificate: PASS"
