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
userland/desktop/rdp/rdp-audio.c
userland/desktop/librdp/rdp-tls.c
$(list userland/desktop/librdp/sources.mk LIBRDP_SOURCES)
userland/desktop/libkeiland/platform/socket-posix.c
userland/desktop/libkeiland/platform/thread-posix.c"

# The server's certificates, DER bytes, and SHA-256 fingerprints.
certs=$out/certs
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
	-keyout "$certs/self.key" -out "$certs/self.pem" -subj "/CN=self" \
	-addext "subjectAltName=DNS:localhost" 2>/dev/null
openssl x509 -in "$certs/self.pem" -outform DER -out "$certs/self.der" 2>/dev/null
fingerprint=$(openssl x509 -in "$certs/self.pem" -noout -fingerprint -sha256 |
	sed 's/.*=//; s/://g' | tr 'A-F' 'a-f')

# RSA 2048 self-signed certificate with only keyUsage = keyEncipherment, dataEncipherment.
cat > "$certs/rsa-ku.cnf" << 'EOF'
[req]
distinguished_name = dn
x509_extensions = v3_ext
prompt = no
[dn]
CN = rsa-ku-only
[v3_ext]
keyUsage = critical, keyEncipherment, dataEncipherment
EOF
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 \
	-keyout "$certs/rsa-ku.key" -out "$certs/rsa-ku.pem" \
	-config "$certs/rsa-ku.cnf" 2>/dev/null
openssl x509 -in "$certs/rsa-ku.pem" -outform DER -out "$certs/rsa-ku.der" 2>/dev/null
rsa_ku_fp=$(openssl x509 -in "$certs/rsa-ku.pem" -noout -fingerprint -sha256 |
	sed 's/.*=//; s/://g' | tr 'A-F' 'a-f')

# Minimal host-OpenSSL TLS server serving the RSA 2048 keyUsage-only certificate.
cat > "$out/rsa-ku-server.py" << 'PYEOF'
import socket, ssl, struct, sys

cert, key, port_file, bytes_file = sys.argv[1:5]
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(certfile=cert, keyfile=key)
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", 0))
srv.listen(4)
with open(port_file, "w") as f:
    f.write(str(srv.getsockname()[1]))
    f.flush()
srv.settimeout(30.0)
conn, _ = srv.accept()
conn.settimeout(10.0)
cr = conn.recv(4096)
# Reply X.224 CC selecting PROTOCOL_HYBRID (0x02).
cc = bytearray(19)
cc[0] = 3
cc[3] = 19
cc[4] = 14
cc[5] = 0xD0
cc[11] = 0x02
cc[13] = 8
cc[15] = 0x02
conn.sendall(cc)
tls_bytes = 0
try:
    sconn = ctx.wrap_socket(conn, server_side=True)
    sconn.settimeout(2.0)
    try:
        data = sconn.recv(4096)
        tls_bytes = len(data)
    except (socket.timeout, ssl.SSLError, OSError):
        pass
    try:
        sconn.close()
    except OSError:
        pass
except (ssl.SSLError, OSError) as exc:
    with open(bytes_file, "w") as f:
        f.write("err:" + str(exc))
    sys.exit(1)
with open(bytes_file, "w") as f:
    f.write(str(tls_bytes))
srv.close()
PYEOF

# Short time limits, so that each is reached.
limits="-DRDP_CONNECT_TIMEOUT_MS=1000 -DRDP_TLS_TIMEOUT_MS=1500
	-DRDP_LOGON_TIMEOUT_MS=1500 -DRDP_SEND_TIMEOUT_MS=1000
	-DRDP_REACTIVATE_TIMEOUT_MS=1500 -DRDP_GRAPHICS_TIMEOUT_MS=1500
	-DRDP_LOG_WINDOW_MS=2000"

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
		rsa_port=0
		rsa_pid=""
		if [ "$run" = "cases" ]; then
			port_file=$obj/rsa-ku.port
			bytes_file=$obj/rsa-ku.bytes

			# An earlier run's port must not be read before this server writes its own.
			: > "$port_file"
			/usr/bin/python3 "$out/rsa-ku-server.py" \
				"$certs/rsa-ku.pem" "$certs/rsa-ku.key" "$port_file" "$bytes_file" \
				> "$obj/rsa-ku-srv.log" 2>&1 &
			rsa_pid=$!
			tries=0
			while [ ! -s "$port_file" ] && [ $tries -lt 50 ]; do
				sleep 0.1
				tries=$((tries + 1))
			done
			rsa_port=$(cat "$port_file")
		fi
		status=0
		timeout 120 "$obj/rdp-session-host-test" "$certs" "$fingerprint" "$rsa_ku_fp" "$rsa_port" $run > "$log" 2>&1 ||
			status=$?
		if [ -n "$rsa_pid" ]; then
			wait "$rsa_pid" || status=$?
			if [ $status -eq 0 ]; then
				got_bytes=$(cat "$bytes_file" 2>/dev/null || echo "missing")
				if [ "$got_bytes" != "0" ]; then
					echo "rdp-session: FAIL (1): rsa-ku server saw $got_bytes TLS bytes"
					exit 1
				fi
			fi
		fi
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
