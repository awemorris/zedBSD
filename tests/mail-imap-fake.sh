#!/bin/sh
# Starts tests/mail-imap-fake.py for the host tests of Mail's IMAP and SMTP.
# Source tests/online-fake.sh first: the server joins ONLINE_FAKE_PIDS, so
# that online_fake_stop_all stops it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

# Starts the server.  Its ports are in DIR/ports as
# "imaps imap smtps submission control"; its second certificate, from another
# CA, is made in DIR/bad-certs.
mail_imap_fake_start() {
	imap_root=$1
	imap_certs=$2
	imap_dir=$3
	imap_data=$4

	mkdir -p "$imap_dir"
	online_fake_certs "$imap_dir/bad-certs"
	/usr/bin/python3 -I "$imap_root/tests/mail-imap-fake.py" \
		--cert "$imap_certs/server.pem" --key "$imap_certs/server.key" \
		--bad-cert "$imap_dir/bad-certs/server.pem" --bad-key "$imap_dir/bad-certs/server.key" \
		--port-file "$imap_dir/ports" --data "$imap_data" > "$imap_dir/server.log" 2>&1 &
	MAIL_IMAP_FAKE_PID=$!
	ONLINE_FAKE_PIDS="$ONLINE_FAKE_PIDS $MAIL_IMAP_FAKE_PID"
	online_fake_wait_file "$imap_dir/ports" >/dev/null
}

# Prints the number of one of the five ports: imaps, imap, smtps, submission
# or control.
mail_imap_fake_port() {
	read -r port_imaps port_imap port_smtps port_submission port_control < "$1/ports"
	case $2 in
	imaps) echo "$port_imaps" ;;
	imap) echo "$port_imap" ;;
	smtps) echo "$port_smtps" ;;
	submission) echo "$port_submission" ;;
	control) echo "$port_control" ;;
	*) return 1 ;;
	esac
}
