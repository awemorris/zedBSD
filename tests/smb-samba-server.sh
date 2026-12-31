#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# A Samba of our own for the host test of the SMB client: smbd run by the
# calling account on a high port of 127.0.0.1, with all of its state in one
# directory, apart from any Samba of the host.
#
#   sh tests/smb-samba-server.sh account RUN
#   sh tests/smb-samba-server.sh start RUN PORT GLOBAL_LINES_FILE SHARE_LINES_FILE [SMALL_SIZE]
#   sh tests/smb-samba-server.sh stop RUN
#
# account makes a new password for the account in RUN/private/password.
# start serves the share "files" (RUN/share) and, with SMALL_SIZE, the share
# "small" on a tmpfs of that size that only this smbd sees; it ends with 77
# when such a tmpfs cannot be made.  stop ends the processes that start made.
set -eu
umask 077

smbd=/usr/sbin/smbd
pdbedit=/usr/bin/pdbedit

command=${1:-}
run=${2:-}
case $run in
/*) ;;
*)
	echo "smb-samba-server: RUN must be an absolute path" >&2
	exit 1
	;;
esac

# A unix socket name has a small limit; RUN is the start of those names.
if [ "${#run}" -gt 80 ]; then
	echo "smb-samba-server: RUN is longer than 80 bytes: $run" >&2
	exit 1
fi
me=$(id -un)

# Makes the directories of the state.
directories() {
	for name in lock state cache private pid ncalrpc log share small usershares; do
		mkdir -p "$run/$name"
	done
	chmod 755 "$run/lock" "$run/state" "$run/cache" "$run/ncalrpc"
}

# Writes the configuration: GLOBAL_LINES_FILE SHARE_LINES_FILE SMALL_SIZE.
configure() {
	{
		cat <<CONF
[global]
	server role = standalone server
	workgroup = TESTGROUP
	netbios name = SMBREAL
	server string = test
	disable netbios = yes
	smb ports = $port
	interfaces = 127.0.0.1/8
	bind interfaces only = yes
	hosts allow = 127.0.0.1
	security = user
	passdb backend = tdbsam:$run/private/passdb.tdb
	private dir = $run/private
	lock directory = $run/lock
	state directory = $run/state
	cache directory = $run/cache
	pid directory = $run/pid
	ncalrpc dir = $run/ncalrpc
	winbindd socket directory = $run/ncalrpc
	usershare path = $run/usershares
	usershare max shares = 0
	log file = $run/log/smbd.log
	max log size = 0
	log level = 1
	load printers = no
	printing = bsd
	printcap name = /dev/null
	disable spoolss = yes
	server min protocol = SMB2_10
	server max protocol = SMB3_11
	map to guest = never
	guest account = $me
CONF
		cat "$1"
		printf '[files]\n\tpath = %s/share\n\tread only = no\n' "$run"
		cat "$2"
		if [ -n "$3" ]; then
			printf '\n[small]\n\tpath = %s/small\n\tread only = no\n' "$run"
		fi
	} >"$run/smb.conf"
}

# Ends the process of a pid file when it is one of ours: its command line has our configuration.
ours() {
	[ -n "$1" ] && [ -r "/proc/$1/cmdline" ] &&
		tr '\0' ' ' 2>/dev/null <"/proc/$1/cmdline" | grep -q -F -- "$run/smb.conf"
}

# The pids that start and Samba wrote down.
pids() {
	for file in "$run/server.pid" "$run/pid/smbd.pid" "$run/pid/samba-dcerpcd.pid"; do
		if [ -s "$file" ]; then
			head -n 1 "$file"
		fi
	done
}

case $command in
account)
	directories
	# pdbedit reads the configuration; nothing listens on the port in it.
	port=1
	: >"$run/empty"
	configure "$run/empty" "$run/empty" ""
	od -An -N12 -tx1 /dev/urandom | tr -d ' \n' >"$run/private/password"

	# The password goes to pdbedit on its standard input only.
	if ! message=$({
		cat "$run/private/password"
		echo
		cat "$run/private/password"
		echo
	} | timeout 30 "$pdbedit" -s "$run/smb.conf" -a -t -u "$me" 2>&1); then
		printf '%s\n' "$message" | grep -v -F -f "$run/private/password" >&2 || true
		echo "smb-samba-server: pdbedit failed" >&2
		exit 1
	fi
	;;
start)
	port=${3:?a port}
	global_lines=${4:?a file of global lines}
	share_lines=${5:?a file of share lines}
	small=${6:-}
	directories
	configure "$global_lines" "$share_lines" "$small"
	for file in "$run/server.pid" "$run/pid/smbd.pid" "$run/pid/samba-dcerpcd.pid"; do
		: >"$file"
	done

	# The small disk is a tmpfs in a namespace of our own, so no root is needed.
	if [ -n "$small" ]; then
		if ! unshare --user --map-current-user --mount --keep-caps \
			sh -c 'mount -t tmpfs -o size=1m tmpfs "$1"' sh "$run/small" >>"$run/log/out" 2>&1; then
			echo "smb-samba-server: no tmpfs of our own here" >&2
			exit 77
		fi
		unshare --user --map-current-user --mount --keep-caps sh -c \
			'mount -t tmpfs -o size="$1",mode=0700 tmpfs "$2" && shift 2 && exec setpriv --ambient-caps -all --inh-caps -all "$@"' \
			sh "$small" "$run/small" timeout 280 "$smbd" -F --no-process-group -s "$run/smb.conf" -l "$run/log" \
			</dev/null >>"$run/log/out" 2>&1 &
	else
		timeout 280 "$smbd" -F --no-process-group -s "$run/smb.conf" -l "$run/log" \
			</dev/null >>"$run/log/out" 2>&1 &
	fi
	echo $! >"$run/server.pid"

	# Waits until the port answers, for 5 seconds at most.
	i=0
	while [ $i -lt 50 ]; do
		if ss -ltnp "sport = :$port" 2>/dev/null | grep -q '"smbd"'; then
			exit 0
		fi
		if ! ours "$(head -n 1 "$run/server.pid")"; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
	echo "smb-samba-server: smbd does not listen on port $port" >&2
	exit 1
	;;
stop)
	for pid in $(pids); do
		if ours "$pid"; then
			kill "$pid" 2>/dev/null || true
		fi
	done

	# Waits up to 5 seconds, then ends what is left of the same processes.
	i=0
	while [ $i -lt 50 ]; do
		left=0
		for pid in $(pids); do
			if ours "$pid"; then
				left=1
			fi
		done
		[ $left -eq 0 ] && exit 0
		sleep 0.1
		i=$((i + 1))
	done
	for pid in $(pids); do
		if ours "$pid"; then
			kill -9 "$pid" 2>/dev/null || true
		fi
	done
	;;
*)
	echo "usage: smb-samba-server.sh account|start|stop RUN ..." >&2
	exit 1
	;;
esac
