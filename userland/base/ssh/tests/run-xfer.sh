#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The tests of the transfer parts of scp and sftp (xfer-*.c), built for the
# host with the sanitizers: the tables of test-xfer unit, copies against
# the host's sftp-server and zedBSD's own (both run directly), a server
# that misbehaves (bad-sftp-server.c), and, when the host has an sshd, the
# same through ssh to a server on 127.0.0.1 started for the test.  Nothing
# outside the output directory is read for keys or written.
#
# usage: sh run-xfer.sh OUT
#
# The crypto library of sftp-server and ssh is the host's OpenSSL 3.  CC
# names the compiler (default cc).  Last line: run-xfer: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-xfer.sh OUT"
	exit 2
fi
mkdir -p "$1" || exit 1
out=$(cd "$1" && pwd -P)
work=$(mktemp -d "$out/run.XXXXXX") || exit 1
export TMPDIR="$work"
checks=0
failures=0

check() {
	checks=$((checks + 1))
	if [ "$2" != 0 ]; then
		failures=$((failures + 1))
		echo "FAIL: $1"
	fi
}

flags="-std=c89 -O1 -g -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=700 -fsanitize=address,undefined -fno-sanitize-recover=all"
parts="$ssh_dir/xfer-text.c $ssh_dir/xfer-link.c $ssh_dir/xfer-remote.c $ssh_dir/xfer-copy.c $ssh_dir/sftp-client.c"

mkdir -p "$work/include/crypto" "$work/bin" || exit 1
for header in crypto evp rand; do
	echo "#include <openssl/$header.h>" > "$work/include/crypto/$header.h"
done
modules=""
for file in "$ssh_dir"/ssh-*.c; do
	case "$file" in
	*-main.c|*/ssh-client-*.c) ;;
	*) modules="$modules $file" ;;
	esac
done

build() {
	name=$1
	shift
	if ! timeout 600 $compiler $flags -I"$ssh_dir" -I"$work/include" "$@" -o "$work/bin/$name" > "$work/$name.log" 2>&1; then
		head -30 "$work/$name.log"
		echo "run-xfer: FAIL (building $name)"
		exit 1
	fi
}

build test-xfer "$script_dir/test-xfer.c" $parts $modules -lcrypto
build bad-sftp-server "$script_dir/bad-sftp-server.c" $modules -lcrypto
build sftp-server "$ssh_dir/sftp-server-main.c" $modules -lcrypto
build ssh "$ssh_dir/ssh-main.c" "$ssh_dir"/ssh-client-*.c $modules -lcrypto
build ssh-keygen "$ssh_dir/ssh-keygen-main.c" $modules -lcrypto

ASAN_OPTIONS=detect_leaks=1:exitcode=99
UBSAN_OPTIONS=halt_on_error=1:exitcode=99
export ASAN_OPTIONS UBSAN_OPTIONS
T="$work/bin/test-xfer"

timeout 60 "$T" unit > "$work/unit.log" 2>&1
check "unit" $?
cat "$work/unit.log"

# The servers run directly.
servers="$work/bin/sftp-server"
for host_server in /usr/lib/openssh/sftp-server /usr/libexec/openssh/sftp-server /usr/libexec/sftp-server; do
	if [ -x "$host_server" ]; then
		servers="$servers $host_server"
		break
	fi
done

run() {
	# run LOG ARGS...: a test-xfer command within 60 seconds; the status is left in $status.
	log=$1
	shift
	timeout 120 "$T" "$@" > "$log" 2>&1
	status=$?
	if grep -q "Sanitizer\|runtime error\|child exit" "$log"; then
		cp "$log" "$work/report-$checks.log"
		check "no sanitizer report and no failing child ($work/report-$checks.log)" 1
	fi
}

same() {
	cmp -s "$1" "$2"
	check "$3" $?
}

mode_of() {
	stat -c %a "$1" 2>/dev/null
}

big="$work/big"
head -c 5242880 /dev/urandom > "$big"
head -c 321 /dev/urandom >> "$big"

number=0
for server in $servers; do
	number=$((number + 1))
	S="$work/s$number"
	mkdir -p "$S/src" "$S/down" "$S/up"

	# S1: sizes around a request, and names with spaces, stars, other scripts, newlines and a leading "-".
	for size in 0 1 32767 32768 32769; do
		head -c $size /dev/urandom > "$S/src/f$size"
	done
	cp "$big" "$S/src/big"
	printf 'x' > "$S/src/a b"
	printf 'y' > "$S/src/st*r"
	printf 'z' > "$S/src/日本語"
	printf 'w' > "$S/src/new
line"
	printf 'v' > "$S/src/-dash"
	for name in f0 f1 f32767 f32768 f32769 big 'a b' 'st*r' '日本語' 'new
line' -dash; do
		run "$work/get.log" get -q -D "$server" "h:$S/src/$name" "$S/down/"
		check "get $name ($number)" $status
		same "$S/src/$name" "$S/down/$name" "get content $name ($number)"
		run "$work/put.log" put -q -D "$server" "$S/src/$name" "h:$S/up"
		check "put $name ($number)" $status
		same "$S/src/$name" "$S/up/$name" "put content $name ($number)"
	done
	# A large request size, and one request at a time.
	run "$work/get.log" get -q -D "$server" -B 65536 -R 64 "h:$S/src/big" "$S/down/big64"
	same "$S/src/big" "$S/down/big64" "get with 64 KiB requests ($number)"
	run "$work/put.log" put -q -D "$server" -B 65536 -R 64 "$S/src/big" "h:$S/up/big64"
	check "put with 64 KiB requests ($number)" $status
	same "$S/src/big" "$S/up/big64" "put content with 64 KiB requests ($number)"
	run "$work/get.log" get -q -D "$server" -R 1 -B 1000 "h:$S/src/f32769" "$S/down/one"
	same "$S/src/f32769" "$S/down/one" "get one request at a time ($number)"
	# To /dev/stdout on a pipe, and a source that is not regular.
	timeout 60 "$T" get -q -D "$server" "h:$S/src/big" /dev/stdout 2>"$work/pipe.log" | cmp -s - "$S/src/big"
	check "get to a pipe ($number)" $?
	mkfifo "$S/src/fifo"
	run "$work/put.log" put -q -D "$server" "$S/src/fifo" "h:$S/up"
	check "put of a fifo fails ($number)" $([ $status = 1 ] && grep -q "not a regular file" "$work/put.log" && echo 0 || echo 1)
	run "$work/get.log" get -q -D "$server" "h:$S/src/fifo" "$S/down/"
	check "get of a fifo fails ($number)" $([ $status = 1 ] && grep -q "not a regular file" "$work/get.log" && echo 0 || echo 1)
	mv "$S/src/fifo" "$S/fifo"
	run "$work/get.log" get -q -D "$server" "h:$S/src/missing" "$S/down/"
	check "get of nothing fails ($number)" $([ $status = 1 ] && grep -q "No such file" "$work/get.log" && echo 0 || echo 1)
	run "$work/put.log" put -q -D "$server" "$S/src/missing" "h:$S/up/"
	check "put of nothing fails ($number)" $([ $status = 1 ] && [ ! -e "$S/up/missing" ] && echo 0 || echo 1)

	# The same file copied onto itself through the server keeps its contents.
	cp "$big" "$S/self"
	run "$work/self.log" get -q -D "$server" "h:$S/self" "$S/self"
	check "get onto itself ($number)" $status
	same "$big" "$S/self" "get onto itself keeps the contents ($number)"
	run "$work/self.log" put -q -D "$server" "$S/self" "h:$S/self"
	check "put onto itself ($number)" $status
	same "$big" "$S/self" "put onto itself keeps the contents ($number)"
	run "$work/self.log" relay -q -D "$server" "h:$S/self" "h:$S/self"
	check "relay onto itself ($number)" $status
	same "$big" "$S/self" "relay onto itself keeps the contents ($number)"

	# A longer destination is cut to the new length.
	head -c 100000 /dev/urandom > "$S/down/long"
	run "$work/get.log" get -q -D "$server" "h:$S/src/f1" "$S/down/long"
	same "$S/src/f1" "$S/down/long" "get over a longer file ($number)"
	head -c 100000 /dev/urandom > "$S/up/long"
	run "$work/put.log" put -q -D "$server" "$S/src/f1" "h:$S/up/long"
	same "$S/src/f1" "$S/up/long" "put over a longer file ($number)"

	# Offsets past 4 GiB: a copy continued on a sparse file.
	truncate -s 4294967296 "$S/src/huge"
	head -c 200000 /dev/urandom >> "$S/src/huge"
	truncate -s 4294967296 "$S/down/huge"
	run "$work/huge.log" get -q -a -D "$server" "h:$S/src/huge" "$S/down/huge"
	check "continued get past 4 GiB ($number)" $status
	cmp -s -i 4294967296 "$S/src/huge" "$S/down/huge" && [ "$(stat -c %s "$S/down/huge")" = 4295167296 ]
	check "continued get content past 4 GiB ($number)" $?
	truncate -s 4294967296 "$S/up/huge"
	run "$work/huge.log" put -q -a -D "$server" "$S/src/huge" "h:$S/up/huge"
	check "continued put past 4 GiB ($number)" $status
	cmp -s -i 4294967296 "$S/src/huge" "$S/up/huge" && [ "$(stat -c %s "$S/up/huge")" = 4295167296 ]
	check "continued put content past 4 GiB ($number)" $?
	truncate -s 0 "$S/src/huge" "$S/down/huge" "$S/up/huge"

	# A copy is not continued onto a destination longer than its source, an empty one too.
	: > "$S/src/none"
	printf 'abc' > "$S/down/none"
	run "$work/cont.log" get -q -a -D "$server" "h:$S/src/none" "$S/down/none"
	check "no continued get onto a longer file ($number)" $([ $status = 1 ] && [ "$(cat "$S/down/none")" = abc ] && echo 0 || echo 1)
	printf 'abc' > "$S/up/none"
	run "$work/cont.log" put -q -a -D "$server" "$S/src/none" "h:$S/up/none"
	check "no continued put onto a longer file ($number)" $([ $status = 1 ] && [ "$(cat "$S/up/none")" = abc ] && echo 0 || echo 1)

	# S2: trees.
	D="$S/tree/dir"
	mkdir -p "$D/empty" "$D/sub/deeper"
	cp "$S/src/f32769" "$D/sub/deeper/f"
	printf 'top' > "$D/top"
	ln -s top "$D/link"
	for way in get put relay; do
		R="$S/r-$way"
		mkdir -p "$R/exists"
		case $way in
		get) from="h:$D"; new="$R/new"; old="$R/exists" ;;
		put) from="$D"; new="h:$R/new"; old="h:$R/exists" ;;
		relay) from="h:$D"; new="h:$R/new"; old="h:$R/exists" ;;
		esac
		run "$work/tree.log" $way -q -r -D "$server" "$from" "$new"
		check "$way -r to a new name ($number)" $status
		diff -r "$D" "$R/new" > "$work/diff.log" 2>&1
		check "$way -r contents ($number)" $?
		check "$way -r makes no link ($number)" $([ ! -L "$R/new/link" ] && [ -f "$R/new/link" ] && echo 0 || echo 1)
		run "$work/tree.log" $way -q -r -D "$server" "$from/" "$old"
		check "$way -r dir/ into a directory ($number)" $status
		check "$way -r dir/ keeps the name ($number)" $([ -f "$R/exists/dir/top" ] && echo 0 || echo 1)
		mkdir -p "$R/dots"
		case $way in
		put) dots="h:$R/dots" ;;
		get) dots="$R/dots" ;;
		relay) dots="h:$R/dots" ;;
		esac
		run "$work/tree.log" $way -q -r -D "$server" "$from/." "$dots"
		check "$way -r dir/. ($number)" $status
		check "$way -r dir/. gives the contents ($number)" $([ -f "$R/dots/top" ] && [ ! -e "$R/dots/dir" ] && echo 0 || echo 1)
		run "$work/tree.log" $way -q -D "$server" "$from" "$new"
		check "$way of a directory without -r ($number)" $([ $status = 1 ] && grep -q "not a regular file" "$work/tree.log" && echo 0 || echo 1)
		run "$work/tree.log" $way -q -r -D "$server" "$from" "$([ $way = get ] && echo "$R/new/top" || echo "h:$R/new/top")"
		check "$way -r onto a file fails ($number)" $([ $status = 1 ] && [ -f "$R/new/top" ] && echo 0 || echo 1)
		run "$work/tree.log" $way -q -r -N -D "$server" "$from" "$([ $way = get ] && echo "$R/nolink" || echo "h:$R/nolink")"
		check "$way -r without following links ($number)" $([ $status = 1 ] && [ ! -e "$R/nolink/link" ] && [ -f "$R/nolink/top" ] && echo 0 || echo 1)
	done
	# The home directory "~" keeps its own name; "." gives its contents.
	mkdir -p "$S/homes/vhome" "$S/into1" "$S/into2"
	printf 'h' > "$S/homes/vhome/inhome"
	(cd "$S/homes/vhome" && timeout 60 "$T" get -q -r -D "$server" "h:~" "$S/into1") > "$work/home.log" 2>&1
	check "get -r of ~ ($number)" $?
	check "~ keeps the home's name ($number)" $([ -f "$S/into1/vhome/inhome" ] && [ ! -e "$S/into1/~" ] && echo 0 || echo 1)
	(cd "$S/homes/vhome" && timeout 60 "$T" get -q -r -D "$server" "h:" "$S/into2") > "$work/home.log" 2>&1
	check "get -r of the empty path gives the contents ($number)" $([ -f "$S/into2/inhome" ] && echo 0 || echo 1)
	mkdir -p "$S/putdot" && (cd "$D" && timeout 60 "$T" put -q -r -D "$server" . "h:$S/putdot") > "$work/home.log" 2>&1
	check "put -r . gives the contents ($number)" $([ -f "$S/putdot/top" ] && echo 0 || echo 1)
	# A tree copied onto itself keeps its contents.
	cp -a "$D" "$S/tree/keep"
	run "$work/self.log" put -q -r -D "$server" "$D" "h:$S/tree"
	check "put -r onto itself ($number)" $status
	diff -r "$D" "$S/tree/keep" > "$work/diff.log" 2>&1
	check "put -r onto itself keeps the contents ($number)" $?

	# S3: several sources; one that fails leaves the rest, the end is 1.
	mkdir -p "$S/multi"
	run "$work/multi.log" get -q -D "$server" "h:$S/src/f1" "h:$S/src/missing" "h:$S/src/f32767" "$S/multi"
	check "get of several with one missing ($number)" $([ $status = 1 ] && [ -f "$S/multi/f1" ] && [ -f "$S/multi/f32767" ] && echo 0 || echo 1)
	run "$work/multi.log" get -q -D "$server" "h:$S/src/f*" "$S/down/long"
	check "several matches onto a file fail ($number)" $([ $status = 1 ] && grep -q "Not a directory" "$work/multi.log" && echo 0 || echo 1)

	# S4: modes and times.
	mkdir -p "$S/modes/d" "$S/modes/get" "$S/modes/put"
	printf 'm' > "$S/modes/d/suid"
	chmod 4751 "$S/modes/d/suid"
	printf 'r' > "$S/modes/d/ro"
	chmod 0440 "$S/modes/d/ro"
	touch -d '2001-02-03 04:05:06' "$S/modes/d/suid" "$S/modes/d/ro"
	chmod 0500 "$S/modes/d"
	for way in get put; do
		case $way in
		get) from="h:$S/modes/d"; to="$S/modes/get/p"; plain="$S/modes/get/n" ;;
		put) from="$S/modes/d"; to="h:$S/modes/put/p"; plain="h:$S/modes/put/n" ;;
		esac
		run "$work/mode.log" $way -q -r -p -D "$server" "$from" "$to"
		check "$way -r -p ($number)" $status
		P="$S/modes/$way/p"
		check "$way -p setuid dropped ($number)" $([ "$(mode_of "$P/suid")" = 751 ] && echo 0 || echo 1)
		check "$way -p read-only file ($number)" $([ "$(mode_of "$P/ro")" = 440 ] && echo 0 || echo 1)
		check "$way -p directory mode ($number)" $([ "$(mode_of "$P")" = 500 ] && echo 0 || echo 1)
		check "$way -p time ($number)" $([ "$(stat -c %Y "$P/suid")" = "$(stat -c %Y "$S/modes/d/suid")" ] && echo 0 || echo 1)
		(umask 027; timeout 60 "$T" $way -q -r -D "$server" "$from" "$plain") > "$work/mode.log" 2>&1
		check "$way -r without -p ($number)" $?
		P="$S/modes/$way/n"
		check "$way umask on a new file ($number)" $([ "$(mode_of "$P/suid")" = 750 ] && echo 0 || echo 1)
		# A copy to this machine adds the owner's write bit, one to a server does not.
		case $way in
		get) wanted=640 ;;
		put) wanted=440 ;;
		esac
		check "$way mode of a new read-only file ($number)" $([ "$(mode_of "$P/ro")" = $wanted ] && echo 0 || echo 1)
		check "$way a new read-only directory ($number)" $([ "$(mode_of "$P")" = 500 ] && echo 0 || echo 1)
		chmod -R u+w "$S/modes/$way"
	done
	chmod 0700 "$S/modes/d"

	# S5: wildcards.
	W="$S/wild"
	mkdir -p "$W/d1" "$W/d2" "$W/out1" "$W/out2" "$W/out3" "$W/out4"
	printf '1' > "$W/d1/a1"
	printf '2' > "$W/d2/a2"
	printf 'h' > "$W/d1/.hidden"
	printf 's' > "$W/d1/a*b"
	printf 'q' > "$W/d1/q?"
	run "$work/wild.log" get -q -D "$server" "h:$W/d*/a?" "$W/out1"
	check "get wildcard in two components ($number)" $([ $status = 0 ] && [ -f "$W/out1/a1" ] && [ -f "$W/out1/a2" ] && echo 0 || echo 1)
	run "$work/wild.log" get -q -D "$server" "h:$W/d1/*" "$W/out2"
	check "a leading dot needs a dot ($number)" $([ -f "$W/out2/a1" ] && [ ! -e "$W/out2/.hidden" ] && echo 0 || echo 1)
	run "$work/wild.log" get -q -D "$server" "h:$W/d1/a*b" "$W/out3"
	check "a name that is there is taken as written ($number)" $([ "$(ls "$W/out3")" = 'a*b' ] && echo 0 || echo 1)
	run "$work/wild.log" get -q -D "$server" "h:$W/d1/q\\?" "$W/out4"
	check "a quoted wildcard ($number)" $([ -f "$W/out4/q?" ] && echo 0 || echo 1)
	run "$work/wild.log" get -q -D "$server" "h:$W/d1/zz*" "$W/out4"
	check "no match ($number)" $([ $status = 1 ] && grep -q "No such file" "$work/wild.log" && echo 0 || echo 1)

	# S7: from one server to another.
	mkdir -p "$S/relay"
	run "$work/relay.log" relay -q -D "$server" "h:$S/src/big" "h:$S/relay/big"
	check "relay ($number)" $status
	same "$S/src/big" "$S/relay/big" "relay content ($number)"

	# -l: 300 KB at 100 KB a second takes at least two seconds.
	head -c 300000 /dev/urandom > "$S/src/slow"
	start=$(date +%s%N)
	run "$work/limit.log" get -q -l 100000 -D "$server" "h:$S/src/slow" "$S/down/slow"
	elapsed=$(( ($(date +%s%N) - start) / 1000000 ))
	same "$S/src/slow" "$S/down/slow" "limited get content ($number)"
	check "limited get takes its time ($elapsed ms) ($number)" $([ $elapsed -ge 1700 ] && [ $elapsed -lt 8000 ] && echo 0 || echo 1)
	start=$(date +%s%N)
	run "$work/limit.log" put -q -l 100000 -D "$server" "$S/src/slow" "h:$S/up/slow"
	elapsed=$(( ($(date +%s%N) - start) / 1000000 ))
	same "$S/src/slow" "$S/up/slow" "limited put content ($number)"
	check "limited put takes its time ($elapsed ms) ($number)" $([ $elapsed -ge 1700 ] && [ $elapsed -lt 8000 ] && echo 0 || echo 1)

	# S8: a write that fails (a file size limit) ends with 1 and keeps the destination's former length.
	head -c 3000000 /dev/urandom > "$S/down/limited"
	cp "$S/down/limited" "$S/limited.before"
	(trap '' XFSZ; ulimit -f 2048; timeout 60 "$T" get -q -D "$server" "h:$S/src/big" "$S/down/limited") > "$work/full.log" 2>&1
	status=$?
	check "a full disk ends with 1 ($number)" $([ $status = 1 ] && grep -q "File too large" "$work/full.log" && echo 0 || echo 1)
	check "a failed get does not shorten what was there ($number)" $([ "$(stat -c %s "$S/down/limited")" = 3000000 ] && echo 0 || echo 1)
	(trap '' XFSZ; ulimit -f 2048; timeout 60 "$T" get -q -D "$server" "h:$S/src/big" "$S/down/fresh") > "$work/full.log" 2>&1
	size=$(stat -c %s "$S/down/fresh" 2>/dev/null || echo 0)
	check "a failed get of a new file keeps a whole start ($size) ($number)" $([ "$size" -le 2097152 ] && cmp -s -n "$size" "$S/src/big" "$S/down/fresh" && echo 0 || echo 1)
done

# S6: the arguments ssh is given, and no child for a host that looks like an option.
cat > "$work/fake-ssh" <<EOF2
#!/bin/sh
printf '%s\n' "\$@" > "$work/arguments"
: > "$work/started"
exec "$work/bin/sftp-server"
EOF2
chmod 755 "$work/fake-ssh"
timeout 60 "$T" open -S "$work/fake-ssh" -o BatchMode=yes -F /dev/null scp://me@example.test:2022/x > "$work/open.log" 2>&1
check "open with a fake ssh" $?
printf '%s\n' -oPermitLocalCommand=no -oClearAllForwardings=yes -oRemoteCommand=none -oRequestTTY=no -oControlMaster=no -oForwardAgent=no \
	-oBatchMode=yes -F /dev/null -p 2022 -l me -s -- example.test sftp > "$work/expected"
cmp -s "$work/expected" "$work/arguments"
check "ssh's arguments in order" $?
mv "$work/started" "$work/started.first"
timeout 60 "$T" open -S "$work/fake-ssh" "u@-oProxyCommand=touch $work/pwned:x" > "$work/open.log" 2>&1
check "a host like an option starts nothing" $([ ! -e "$work/started" ] && [ ! -e "$work/pwned" ] && echo 0 || echo 1)
timeout 60 "$T" open -S "$work/no-such-ssh" h:x > "$work/open.log" 2>&1
check "a missing ssh is a failed connection" $([ $? = 1 ] && grep -q "exec:" "$work/open.log" && echo 0 || echo 1)

# S9: a server that misbehaves.  Nothing may appear outside the destination.
bad="$work/bin/bad-sftp-server"
for scenario in dotdot absolute slash empty nul thrice loop deep endless zero-data long-data truncated esc-names setuid huge short-data realpath-dots unasked mid-die; do
	B="$work/bad-$scenario"
	mkdir -p "$B/dst"
	echo sentinel > "$B/sentinel"
	cat > "$B/server" <<EOF2
#!/bin/sh
ASAN_OPTIONS=detect_leaks=0:exitcode=99 exec "$bad" $scenario "$B/outside"
EOF2
	chmod 755 "$B/server"
	from="h:v"
	case $scenario in
	realpath-dots) from="h:~" ;;
	unasked) from="h:v/f*" ;;
	zero-data|long-data|truncated|short-data|huge|mid-die) from="h:f1" ;;
	esac
	target="$B/dst/"
	ulimit_memory=unlimited
	(cd "$B/dst" && timeout 120 "$T" get -q -r -p -D "$B/server" "$from" "$target") > "$B/log" 2>&1
	status=$?
	chmod -R u+w "$B/dst"
	check "$scenario does not crash or hang (status $status)" $([ $status != 124 ] && [ $status != 99 ] && [ $status -lt 128 -o $status = 255 ] && echo 0 || echo 1)
	check "$scenario leaves the sentinel" $([ "$(cat "$B/sentinel")" = sentinel ] && [ "$(ls -A "$B" | LC_ALL=C sort | tr '\n' ' ')" = "dst log sentinel server " ] && echo 0 || echo 1)
	check "$scenario makes no symbolic link" $([ -z "$(find "$B/dst" -type l)" ] && echo 0 || echo 1)
	check "$scenario has no sanitizer report" $([ -z "$(grep -a 'Sanitizer\|runtime error\|child exit' "$B/log")" ] && echo 0 || echo 1)
	check "$scenario prints no raw escape" $([ -z "$(LC_ALL=C grep -a "$(printf '\033')" "$B/log")" ] && echo 0 || echo 1)
	check "$scenario leaves no setuid file" $([ -z "$(find "$B/dst" -perm /7000)" ] && echo 0 || echo 1)
	case $scenario in
	dotdot|absolute|slash|empty) check "$scenario is refused and the good name copied" $([ $status = 1 ] && [ -f "$B/dst/v/fgood" -o -f "$B/dst/fgood" ] && grep -q "refused a name" "$B/log" && echo 0 || echo 1) ;;
	nul) check "nul fails the listing" $([ $status = 1 ] && echo 0 || echo 1) ;;
	loop|deep) check "$scenario ends at the depth limit" $([ $status = 1 ] && grep -q "too deep" "$B/log" && echo 0 || echo 1) ;;
	endless) check "endless listing ends at the limit" $([ $status = 1 ] && grep -q "too many entries" "$B/log" && echo 0 || echo 1) ;;
	zero-data|long-data) check "$scenario fails the file" $([ $status = 1 ] && echo 0 || echo 1) ;;
	truncated|mid-die) check "$scenario ends as a lost connection" $([ $status = 255 ] && grep -q "connection closed" "$B/log" && echo 0 || echo 1) ;;
	short-data) check "short answers are asked again" $([ $status = 0 ] && [ "$(stat -c %s "$B/dst/f1")" = 5000 ] && echo 0 || echo 1) ;;
	huge) check "a lied size copies what is there" $([ $status = 0 ] && [ "$(cat "$B/dst/f1")" = hello ] && echo 0 || echo 1) ;;
	realpath-dots) check "a home named .. gives its contents, inside the destination" $([ $status = 0 ] && [ "$(ls -A "$B/dst")" = f1 ] && echo 0 || echo 1) ;;
	unasked) check "only names the pattern matches are taken" $([ "$(ls -A "$B/dst")" = fa ] && echo 0 || echo 1) ;;
	esac
done
grep -q "refused a name" "$work/bad-absolute/log"
check "the absolute name is printed" $?

# The endless listing and the endless depth end within bounded memory (without the sanitizers, which reserve more).
plain() {
	name=$1
	shift
	timeout 600 $compiler -std=c89 -O1 -D_DEFAULT_SOURCE -I"$ssh_dir" -I"$work/include" "$@" -lcrypto -o "$work/bin/$name" > "$work/$name.log" 2>&1
}
plain test-xfer-plain "$script_dir/test-xfer.c" $parts $modules
check "building test-xfer without the sanitizers" $?
plain bad-sftp-server-plain "$script_dir/bad-sftp-server.c" $modules
check "building bad-sftp-server without the sanitizers" $?
for scenario in endless deep loop; do
	B="$work/bad-$scenario"
	mkdir -p "$B/plain"
	printf '#!/bin/sh\nexec "%s" %s x\n' "$work/bin/bad-sftp-server-plain" "$scenario" > "$B/plain-server"
	chmod 755 "$B/plain-server"
	(ulimit -v 1048576; timeout 120 "$work/bin/test-xfer-plain" get -q -r -D "$B/plain-server" h:v "$B/plain") > "$B/plain.log" 2>&1
	check "$scenario ends within 1 GiB" $([ $? = 1 ] && echo 0 || echo 1)
done

# A write the server refuses, with its words escaped; the destination is left.
W="$work/bad-write"
mkdir -p "$W"
printf '#!/bin/sh\nASAN_OPTIONS=detect_leaks=0 exec "%s" write-fail x\n' "$bad" > "$W/server"
chmod 755 "$W/server"
run "$W/log" put -q -D "$W/server" "$big" "h:f1"
check "a refused write ends with 1" $([ $status = 1 ] && grep -q "Failure" "$W/log" && [ -z "$(LC_ALL=C grep -a "$(printf '\033')" "$W/log")" ] && echo 0 || echo 1)

# S8: two ^C against a server that never answers end the copy; no child is left.  And the progress line on a terminal.
cat > "$work/signals.py" <<'EOF2'
import os, pty, signal, subprocess, sys, time, select
test, bad, sftp, work, big = sys.argv[1:6]
server = os.path.join(work, "hang-server")
with open(server, "w") as f:
    f.write('#!/bin/sh\nASAN_OPTIONS=detect_leaks=0 exec "%s" hang x\n' % bad)
os.chmod(server, 0o755)
ok = True
for count, sig in ((2, signal.SIGINT), (2, signal.SIGTERM)):
    p = subprocess.Popen([test, "get", "-q", "-D", server, "h:f1", os.path.join(work, "hung")], stderr=subprocess.PIPE)
    time.sleep(1.0)
    for i in range(count):
        p.send_signal(sig)
        time.sleep(0.6)
    try:
        status = p.wait(timeout=15)
    except subprocess.TimeoutExpired:
        p.kill()
        status = -1
    print("signal", sig, "status", status)
    ok = ok and status == 130
# Two signals end a tree copy too, without waiting on the server again.
p = subprocess.Popen([test, "get", "-q", "-r", "-p", "-D", server, "h:v", os.path.join(work, "hungtree")], stderr=subprocess.PIPE)
time.sleep(1.0)
for i in range(2):
    p.send_signal(signal.SIGINT)
    time.sleep(0.6)
try:
    status = p.wait(timeout=15)
except subprocess.TimeoutExpired:
    p.kill()
    status = -1
print("tree signals status", status)
ok = ok and status == 130
# One signal while data flows stops the copy, keeps a whole start and drains.
dst = os.path.join(work, "stopped")
p = subprocess.Popen([test, "get", "-q", "-l", "300000", "-D", sftp, "h:" + big, dst])
time.sleep(1.5)
p.send_signal(signal.SIGINT)
status = p.wait(timeout=30)
size = os.path.getsize(dst)
whole = open(big, "rb").read(size) == open(dst, "rb").read()
print("stopped status", status, "size", size, "whole", whole)
ok = ok and status == 130 and whole and 0 < size < os.path.getsize(big)
# SIGINT ignored at the start stays ignored.
dst = os.path.join(work, "ignored")
p = subprocess.Popen([test, "get", "-q", "-l", "2000000", "-D", sftp, "h:" + big, dst],
                     preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_IGN))
time.sleep(0.8)
p.send_signal(signal.SIGINT)
status = p.wait(timeout=60)
print("ignored status", status)
ok = ok and status == 0 and os.path.getsize(dst) == os.path.getsize(big)
pid, fd = pty.fork()
if pid == 0:
    os.execv(test, [test, "get", "-D", sftp, "h:" + big, os.path.join(work, "shown")])
seen = b""
while True:
    try:
        r, _, _ = select.select([fd], [], [], 60)
        if not r:
            break
        data = os.read(fd, 4096)
        if not data:
            break
        seen += data
    except OSError:
        break
_, status = os.waitpid(pid, 0)
print("progress status", status, "line", seen[-120:])
ok = ok and status == 0 and b"100%" in seen and b"big" in seen
sys.exit(0 if ok else 1)
EOF2
timeout 300 /usr/bin/python3 -I "$work/signals.py" "$T" "$bad" "$work/bin/sftp-server" "$work" "$big" > "$work/signals.log" 2>&1
check "signals and progress" $?
cat "$work/signals.log"

# Through ssh to a server on 127.0.0.1, with keys made for the test.
sshd_program=/usr/sbin/sshd
if [ -x "$sshd_program" ] && [ -x /usr/bin/ssh-keygen ] && [ -x /usr/bin/ssh ]; then
	N="$work/net"
	mkdir -p "$N/home"
	chmod 700 "$N" "$N/home"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/hostkey"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/userkey"
	cp "$N/userkey.pub" "$N/authorized"
	port=$(/usr/bin/python3 -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
	cat > "$N/sshd_config" <<EOF2
Port $port
ListenAddress 127.0.0.1
HostKey $N/hostkey
AuthorizedKeysFile $N/authorized
PidFile none
UsePAM no
StrictModes no
PasswordAuthentication no
KbdInteractiveAuthentication no
Subsystem sftp $work/bin/sftp-server
EOF2
	printf '[127.0.0.1]:%s %s\n' "$port" "$(cut -d' ' -f1,2 "$N/hostkey.pub")" > "$N/known_hosts"
	cat > "$N/config" <<EOF2
IdentityFile $N/userkey
IdentitiesOnly yes
UserKnownHostsFile $N/known_hosts
GlobalKnownHostsFile /dev/null
StrictHostKeyChecking yes
BatchMode yes
EOF2
	"$sshd_program" -D -f "$N/sshd_config" -E "$N/sshd.log" &
	sshd_pid=$!
	sleep 1
	for client in "$work/bin/ssh" /usr/bin/ssh; do
		tag=host
		[ "$client" = /usr/bin/ssh ] || tag=own
		HOME="$N/home" timeout 120 "$T" put -q -S "$client" -F "$N/config" -o "Port=$port" "$big" "127.0.0.1:$N/up-$tag" > "$N/put.log" 2>&1
		check "put through ssh ($tag)" $?
		same "$big" "$N/up-$tag" "put content through ssh ($tag)"
		HOME="$N/home" timeout 120 "$T" get -q -S "$client" -F "$N/config" "scp://127.0.0.1:$port/$N/up-$tag" "$N/down-$tag" > "$N/get.log" 2>&1
		check "get through ssh ($tag)" $?
		same "$big" "$N/down-$tag" "get content through ssh ($tag)"
		cp "$big" "$N/self"
		HOME="$N/home" timeout 120 "$T" get -q -S "$client" -F "$N/config" "scp://127.0.0.1:$port/$N/self" "$N/self" > "$N/self.log" 2>&1
		check "get onto itself through ssh ($tag)" $?
		HOME="$N/home" timeout 120 "$T" put -q -S "$client" -F "$N/config" "$N/self" "scp://127.0.0.1:$port/$N/self" > "$N/self.log" 2>&1
		check "put onto itself through ssh ($tag)" $?
		HOME="$N/home" timeout 120 "$T" relay -q -S "$client" -F "$N/config" "scp://127.0.0.1:$port/$N/self" "scp://127.0.0.1:$port/$N/self" > "$N/self.log" 2>&1
		check "relay onto itself through ssh ($tag)" $?
		same "$big" "$N/self" "a file copied onto itself through ssh keeps its contents ($tag)"
	done
	kill "$sshd_pid"
	wait "$sshd_pid" 2>/dev/null
	# The server is gone: its port refuses, and no other server is ever tried.
	HOME="$N/home" timeout 60 "$T" open -S "$work/bin/ssh" -F "$N/config" "scp://127.0.0.1:$port/x" > "$N/refused.log" 2>&1
	check "a refused connection is reported" $([ $? = 1 ] && grep -q "Connection refused" "$N/refused.log" && echo 0 || echo 1)
else
	echo "through ssh: not run (no sshd on this host)"
fi

sleep 1
left=$(pgrep -f "$work/" | wc -l)
check "no process is left ($left)" $([ "$left" = 0 ] && echo 0 || echo 1)
echo "checks: $checks, failures: $failures"
if [ "$failures" = 0 ]; then
	echo "run-xfer: PASS"
	exit 0
fi
echo "run-xfer: FAIL (see $work)"
exit 1
