#!/bin/sh
# Shared helpers sourced by online-* host test scripts to create test CAs and
# certificates, start tests/online-fake/server.py and tests/accountd-fake,
# wait for port/socket files, and tear down background processes on exit.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

ONLINE_FAKE_PIDS=""

online_fake_certs() {
	cert_dir=$1
	mkdir -p "$cert_dir"
	cat > "$cert_dir/server.ext" <<'EOF'
basicConstraints=CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=IP:127.0.0.1,DNS:localhost
EOF

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$cert_dir/ca.key" 2>>"$cert_dir/openssl.log"
	openssl req -new -x509 -key "$cert_dir/ca.key" -subj "/CN=Online Fake Test CA" -days 7 \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
		-out "$cert_dir/ca.pem" 2>>"$cert_dir/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$cert_dir/server.key" 2>>"$cert_dir/openssl.log"
	openssl req -new -key "$cert_dir/server.key" -subj "/CN=localhost" -out "$cert_dir/server.csr" 2>>"$cert_dir/openssl.log"
	openssl x509 -req -in "$cert_dir/server.csr" -CA "$cert_dir/ca.pem" -CAkey "$cert_dir/ca.key" -CAcreateserial \
		-days 7 -extfile "$cert_dir/server.ext" -out "$cert_dir/server.pem" 2>>"$cert_dir/openssl.log"
}

online_fake_wait_file() {
	target=$1
	tries=0
	while [ ! -s "$target" ]; do
		tries=$((tries + 1))
		if [ "$tries" -ge 200 ]; then
			echo "online-fake: timed out waiting for $target" >&2
			return 1
		fi
		sleep 0.05
	done
	tr -d '\r\n' < "$target"
}

online_fake_wait_socket() {
	sock=$1
	tries=0
	while [ ! -S "$sock" ]; do
		tries=$((tries + 1))
		if [ "$tries" -ge 200 ]; then
			echo "online-fake: timed out waiting for socket $sock" >&2
			return 1
		fi
		sleep 0.05
	done
}

online_fake_start_server() {
	root_dir=$1
	cert_pem=$2
	cert_key=$3
	port_file=$4
	ctrl_file=$5
	modules=$6
	data_json=$7
	log_file=${8:-}

	if [ -n "$log_file" ]; then
		/usr/bin/python3 -I "$root_dir/tests/online-fake/server.py" \
			--cert "$cert_pem" --key "$cert_key" \
			--port-file "$port_file" --control-file "$ctrl_file" \
			--module "$modules" --data "$data_json" \
			--log-file "$log_file" &
	else
		/usr/bin/python3 -I "$root_dir/tests/online-fake/server.py" \
			--cert "$cert_pem" --key "$cert_key" \
			--port-file "$port_file" --control-file "$ctrl_file" \
			--module "$modules" --data "$data_json" &
	fi
	ONLINE_FAKE_PID=$!
	ONLINE_FAKE_PIDS="$ONLINE_FAKE_PIDS $ONLINE_FAKE_PID"
	online_fake_wait_file "$port_file" >/dev/null
	online_fake_wait_file "$ctrl_file" >/dev/null
}

online_fake_start_accountd() {
	fake_bin=$1
	sock_file=$2
	accounts_file=$3

	"$fake_bin" -s "$sock_file" -f "$accounts_file" &
	ONLINE_ACCOUNTD_PID=$!
	ONLINE_FAKE_PIDS="$ONLINE_FAKE_PIDS $ONLINE_ACCOUNTD_PID"
	online_fake_wait_socket "$sock_file"
}

online_fake_stop_all() {
	for pid in $ONLINE_FAKE_PIDS; do
		kill "$pid" 2>/dev/null || true
	done
	for pid in $ONLINE_FAKE_PIDS; do
		wait "$pid" 2>/dev/null || true
	done
	ONLINE_FAKE_PIDS=""
}
