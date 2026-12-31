#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The tests of scp, built for the host with the sanitizers: copies through
# the host's sftp-server and zedBSD's own (both run with -D), the
# arguments given to ssh, signals and the progress line, a server that
# misbehaves (bad-sftp-server.c), and, when the host has an sshd, copies
# through ssh to a server on 127.0.0.1 started for the test.  Nothing
# outside the output directory is read for keys or written, and the port
# of another server is never used.
#
# usage: sh run-scp.sh OUT
#
# The crypto library of sftp-server and ssh is the host's OpenSSL 3.  CC
# names the compiler (default cc).  Last line: run-scp: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-scp.sh OUT"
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
	if ! timeout 600 $compiler $flags -I"$ssh_dir" -I"$work/include" "$@" -lcrypto -o "$work/bin/$name" > "$work/$name.log" 2>&1; then
		head -30 "$work/$name.log"
		echo "run-scp: FAIL (building $name)"
		exit 1
	fi
}

build scp "$ssh_dir/scp-main.c" "$ssh_dir"/xfer-*.c "$ssh_dir/sftp-client.c" $modules
build bad-sftp-server "$script_dir/bad-sftp-server.c" $modules
build sftp-server "$ssh_dir/sftp-server-main.c" $modules
build ssh "$ssh_dir/ssh-main.c" "$ssh_dir"/ssh-client-*.c $modules

ASAN_OPTIONS=detect_leaks=1:exitcode=99
UBSAN_OPTIONS=halt_on_error=1:exitcode=99
export ASAN_OPTIONS UBSAN_OPTIONS
SCP="$work/bin/scp"

servers="$work/bin/sftp-server"
for host_server in /usr/lib/openssh/sftp-server /usr/libexec/openssh/sftp-server /usr/libexec/sftp-server; do
	if [ -x "$host_server" ]; then
		servers="$servers $host_server"
		break
	fi
done

# run ARGS...: scp within 60 seconds; the status is left in $status and the output in $log.
log="$work/scp.log"
run() {
	timeout 60 "$SCP" "$@" > "$log" 2>&1
	status=$?
	if grep -q "Sanitizer\|runtime error\|child exit" "$log"; then
		cp "$log" "$work/report-$checks.log"
		check "no sanitizer report and no failing child ($work/report-$checks.log)" 1
	fi
}

# expect STATUS LABEL: the status of the last run.
expect() {
	check "$2 (status $status, wanted $1)" $([ "$status" = "$1" ] && echo 0 || echo 1)
}

# printed TEXT LABEL: the last run printed the text.
printed() {
	grep -q -- "$1" "$log"
	check "$2" $?
}

same() {
	cmp -s "$1" "$2"
	check "$3" $?
}

same_tree() {
	diff -r "$1" "$2" > "$work/diff.log" 2>&1
	check "$3" $?
}

mode_of() {
	stat -c %a "$1" 2>/dev/null
}

big="$work/big"
head -c 67108864 /dev/urandom > "$big"
middle="$work/middle"
head -c 5243201 /dev/urandom > "$middle"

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
		run -q -D "$server" "h:$S/src/$name" "$S/down/"
		expect 0 "download $name ($number)"
		same "$S/src/$name" "$S/down/$name" "download content $name ($number)"
		run -q -D "$server" "$S/src/$name" "h:$S/up"
		expect 0 "upload $name ($number)"
		same "$S/src/$name" "$S/up/$name" "upload content $name ($number)"
	done
	(cd "$S/src" && timeout 60 "$SCP" -q -D "$server" -- -dash "h:$S/up/dash2") > "$log" 2>&1
	status=$?
	expect 0 "a source that starts with - after -- ($number)"
	same "$S/src/-dash" "$S/up/dash2" "its content ($number)"
	cp "$middle" "$S/self"
	run -q -D "$server" "h:$S/self" "$S/self"
	expect 0 "download onto itself ($number)"
	run -q -D "$server" "$S/self" "h:$S/self"
	expect 0 "upload onto itself ($number)"
	run -q -D "$server" "h:$S/self" "h:$S/self"
	expect 0 "relay onto itself ($number)"
	same "$middle" "$S/self" "a file copied onto itself keeps its contents ($number)"

	# S2: trees, to a destination that is there and one that is not; the sources "dir", "dir/", "dir/." and ".".
	T="$S/tree"
	mkdir -p "$T/src/deep/a/b/c/d/e" "$T/src/empty"
	printf '1' > "$T/src/one"
	printf '2' > "$T/src/deep/a/b/c/d/e/two"
	printf '3' > "$T/src/.hidden"
	ln -s one "$T/src/link"
	for way in down up relay; do
		case $way in
		down) from="h:$T/src" ;;
		up) from="$T/src" ;;
		relay) from="h:$T/src" ;;
		esac
		D="$T/$way"
		mkdir -p "$D/there" "$D/dot" "$D/cwd"
		case $way in
		down) to="$D" ;;
		*) to="h:$D" ;;
		esac
		run -q -r -D "$server" "$from" "$to/new"
		expect 0 "$way tree to a new name ($number)"
		same_tree "$T/src" "$D/new" "$way tree content ($number)"
		check "$way tree follows the source's link ($number)" $([ -f "$D/new/link" ] && [ ! -L "$D/new/link" ] && echo 0 || echo 1)
		run -q -r -D "$server" "$from" "$to/there"
		expect 0 "$way tree into a directory ($number)"
		same_tree "$T/src" "$D/there/src" "$way tree into a directory content ($number)"
		run -q -r -D "$server" "$from/" "$to/dot"
		expect 0 "$way dir/ keeps its name ($number)"
		same_tree "$T/src" "$D/dot/src" "$way dir/ content ($number)"
		run -q -r -D "$server" "$from/." "$to/cwd"
		expect 0 "$way dir/. gives the contents ($number)"
		same_tree "$T/src" "$D/cwd" "$way dir/. content ($number)"
		run -q -D "$server" "$from" "$to/norec"
		expect 1 "$way a directory without -r ($number)"
		printed "not a regular file" "$way says why ($number)"
	done
	mkdir -p "$T/here"
	(cd "$T/src" && timeout 60 "$SCP" -q -r -D "$server" . "h:$T/here") > "$log" 2>&1
	status=$?
	expect 0 "upload of \".\" ($number)"
	same_tree "$T/src" "$T/here" "upload of \".\" gives the contents ($number)"

	# S3: several sources; one failure does not stop the rest, and ends with 1.
	M="$S/multi"
	mkdir -p "$M/src" "$M/down" "$M/up" "$M/local"
	printf 'a' > "$M/src/a"
	printf 'b' > "$M/src/b"
	chmod 600 "$M/src/a"
	printf 'f' > "$M/file"
	run -q -D "$server" "h:$M/src/a" "h:$M/src/nothing" "h:$M/src/b" "$M/down"
	expect 1 "several downloads with one missing ($number)"
	printed "nothing: No such file" "the missing one is named ($number)"
	same_tree "$M/src" "$M/down" "the others are downloaded ($number)"
	run -q -D "$server" "$M/src/a" "$M/src/nothing" "$M/src/b" "h:$M/up"
	expect 1 "several uploads with one missing ($number)"
	same_tree "$M/src" "$M/up" "the others are uploaded ($number)"
	run -q -D "$server" "$M/src/a" "$M/src/b" "h:$M/made"
	expect 0 "several uploads make the destination directory ($number)"
	same_tree "$M/src" "$M/made" "and fill it ($number)"
	check "made with the first source's mode ($number)" $([ "$(mode_of "$M/made")" = 700 ] && echo 0 || echo 1)
	run -q -D "$server" "$M/src/a" "$M/src/b" "h:$M/file"
	expect 1 "several uploads onto a file ($number)"
	printed "not a directory" "says why ($number)"
	run -q -D "$server" "h:$M/src/a" "h:$M/src/b" "$M/nodir"
	expect 1 "several downloads with no directory ($number)"
	check "nothing is made then ($number)" $([ ! -e "$M/nodir" ] && echo 0 || echo 1)
	run -q -D "$server" "h:$M/src/a" "h:$M/src/b" "$M/file"
	expect 1 "several downloads onto a file ($number)"
	run -q -D "$server" "h:$M/src/a" "h:$M/src/b" "h:$M/nodir"
	expect 1 "several relays with no directory ($number)"
	printed "destination is not a directory" "says why ($number)"
	run -q -D "$server" "$M/src/a" "h:$M/src/b" "$M/local/"
	expect 0 "a source of this machine and one of a server ($number)"
	same_tree "$M/src" "$M/local" "both arrive ($number)"
	check "the file is as it was ($number)" $([ "$(cat "$M/file")" = f ] && echo 0 || echo 1)

	# S4: modes and times; no set-user-ID; read-only sources.
	P="$S/modes"
	mkdir -p "$P/src/ro"
	printf 'm' > "$P/src/ro/file"
	printf 's' > "$P/src/suid"
	chmod 444 "$P/src/ro/file"
	chmod 4755 "$P/src/suid"
	touch -d '2001-02-03 04:05:06 UTC' "$P/src/ro/file" "$P/src/suid"
	chmod 500 "$P/src/ro"
	touch -d '2002-03-04 05:06:07 UTC' "$P/src/ro"
	for way in down up relay; do
		D="$P/$way"
		mkdir -p "$D"
		case $way in
		down) from="h:$P/src"; to="$D" ;;
		up) from="$P/src"; to="h:$D" ;;
		relay) from="h:$P/src"; to="h:$D" ;;
		esac
		run -q -r -p -D "$server" "$from" "$to/kept"
		expect 0 "$way -p ($number)"
		check "$way -p keeps modes ($number)" $([ "$(mode_of "$D/kept/ro/file")" = 444 ] && [ "$(mode_of "$D/kept/ro")" = 500 ] && echo 0 || echo 1)
		check "$way -p drops set-user-ID ($number)" $([ "$(mode_of "$D/kept/suid")" = 755 ] && echo 0 || echo 1)
		check "$way -p keeps times ($number)" $([ "$(stat -c %Y "$D/kept/ro/file")" = 981173106 ] && [ "$(stat -c %Y "$D/kept/ro")" = 1015218367 ] && echo 0 || echo 1)
		(umask 077; timeout 60 "$SCP" -q -r -D "$server" "$from" "$to/plain") > "$log" 2>&1
		status=$?
		expect 0 "$way without -p ($number)"
		check "$way without -p is under the umask ($number)" $([ "$(mode_of "$D/plain/suid")" = 700 ] || [ "$way" != down ] && echo 0 || echo 1)
		check "$way without -p takes no time ($number)" $([ "$(stat -c %Y "$D/plain/suid")" != 981173106 ] && echo 0 || echo 1)
		chmod -R u+w "$D"
	done
	chmod 700 "$P/src/ro"

	# S5: wildcards.
	W="$S/wild"
	mkdir -p "$W/d1" "$W/d2" "$W/out1" "$W/out2" "$W/out3" "$W/out4"
	printf '1' > "$W/d1/a1"
	printf '2' > "$W/d2/a2"
	printf 'h' > "$W/d1/.hidden"
	printf 's' > "$W/d1/a*b"
	printf 'q' > "$W/d1/q?"
	run -q -D "$server" "h:$W/d*/a?" "$W/out1"
	check "wildcard in two components ($number)" $([ $status = 0 ] && [ -f "$W/out1/a1" ] && [ -f "$W/out1/a2" ] && echo 0 || echo 1)
	run -q -D "$server" "h:$W/d1/*" "$W/out2"
	check "a leading dot needs a dot ($number)" $([ -f "$W/out2/a1" ] && [ ! -e "$W/out2/.hidden" ] && echo 0 || echo 1)
	run -q -D "$server" "h:$W/d1/a*b" "$W/out3"
	check "a name that is there is taken as written ($number)" $([ "$(ls "$W/out3")" = 'a*b' ] && echo 0 || echo 1)
	run -q -D "$server" "h:$W/d1/q\\?" "$W/out4"
	check "a quoted wildcard ($number)" $([ -f "$W/out4/q?" ] && echo 0 || echo 1)
	run -q -D "$server" "h:$W/d1/zz*" "$W/out4"
	expect 1 "no match ($number)"
	printed "No such file" "no match says why ($number)"

	# S7: from one server to another, and within this machine.
	mkdir -p "$S/relay" "$S/local"
	run -q -3 -D "$server" "h:$S/src/big" "h:$S/relay/big"
	expect 0 "relay ($number)"
	same "$S/src/big" "$S/relay/big" "relay content ($number)"
	run -q "$S/src/a b" "$S/local/copy"
	expect 0 "a copy within this machine ($number)"
	same "$S/src/a b" "$S/local/copy" "its content ($number)"
	run -q -r -p "$T/src" "$S/local/tree"
	expect 0 "a tree within this machine ($number)"
	same_tree "$T/src" "$S/local/tree" "its content ($number)"
	run -q "$S/src/nothing" "$S/local/copy"
	expect 1 "cp's failure ($number)"

	# -l: 300 KB at 800 Kbit/s takes at least two seconds.
	head -c 300000 /dev/urandom > "$S/src/slow"
	start=$(date +%s%N)
	run -q -l 800 -D "$server" "h:$S/src/slow" "$S/down/slow"
	elapsed=$(( ($(date +%s%N) - start) / 1000000 ))
	same "$S/src/slow" "$S/down/slow" "limited download content ($number)"
	check "limited download takes its time ($elapsed ms) ($number)" $([ $elapsed -ge 1700 ] && [ $elapsed -lt 8000 ] && echo 0 || echo 1)

	# S8: a destination that cannot be written, and a write that fails.
	mkdir -p "$S/closed"
	chmod 500 "$S/closed"
	run -q -D "$server" "h:$S/src/f1" "$S/closed/"
	expect 1 "a download into a closed directory ($number)"
	printed "Permission denied" "it says why ($number)"
	run -q -D "$server" "$S/src/f1" "h:$S/closed/"
	expect 1 "an upload into a closed directory ($number)"
	printed "Permission denied" "it says why ($number)"
	chmod 700 "$S/closed"
	head -c 3000000 /dev/urandom > "$S/down/limited"
	(trap '' XFSZ; ulimit -f 2048; timeout 60 "$SCP" -q -D "$server" "h:$S/src/big" "$S/down/limited") > "$log" 2>&1
	status=$?
	expect 1 "a full disk ($number)"
	check "a failed download does not shorten what was there ($number)" $([ "$(stat -c %s "$S/down/limited")" = 3000000 ] && echo 0 || echo 1)

	# The big files are emptied so the disk does not fill with them.
	truncate -s 0 "$S/src/big" "$S/down/big" "$S/up/big" "$S/relay/big"
done

# The command line: what is refused, before anything is copied.
C="$work/line"
mkdir -p "$C"
printf 'l' > "$C/a"
run
expect 1 "no arguments"
printed "usage: scp" "the usage"
run "$C/a"
expect 1 "one argument"
run -z "$C/a" "$C/b"
expect 1 "an unknown option"
printed "unknown option -- z" "it is named"
run "$C/a" "$C/b" -P
run -P
expect 1 "an option without its argument"
printed "requires an argument -- P" "it is named"
for value in 0 65536 -1 x 22x; do
	run -P "$value" "$C/a" "h:x"
	expect 1 "-P $value"
	printed "bad port" "-P $value says so"
done
for value in 0 100000001 -1 x; do
	run -l "$value" "$C/a" "$C/b"
	expect 1 "-l $value"
done
for option in -4 -6 -A -O -R; do
	run $option "$C/a" "$C/b"
	expect 1 "$option"
	printed "$option is not supported" "$option is named"
done
for option in -J -c -X; do
	run $option x "$C/a" "$C/b"
	expect 1 "$option"
	printed "$option is not supported" "$option is named"
done
check "nothing was copied" $([ ! -e "$C/b" ] && echo 0 || echo 1)
run -C -v -T -3 -s -B "$C/a" "$C/b"
expect 0 "the options that change nothing"
printed "compression is not supported" "-C says so with -v"
run "$C/a" "scp://bad%00@host/x"
expect 1 "a bad URI"

# S6: the arguments ssh is given, and no child for a host that looks like an option.
cat > "$work/fake-ssh" <<EOF2
#!/bin/sh
printf '%s\n' "\$@" > "$work/arguments"
: > "$work/started"
exec "$work/bin/sftp-server"
EOF2
chmod 755 "$work/fake-ssh"
run -q -S "$work/fake-ssh" -i /dev/null -o ConnectTimeout=5 -F /dev/null -v -B -P 2022 "$C/a" "me@example.test:$C/sent"
expect 0 "upload through a fake ssh"
printf '%s\n' -oPermitLocalCommand=no -oClearAllForwardings=yes -oRemoteCommand=none -oRequestTTY=no -oControlMaster=no -oForwardAgent=no \
	-q -i /dev/null -o ConnectTimeout=5 -F /dev/null -v -oBatchMode=yes -p 2022 -l me -s -- example.test sftp > "$work/expected"
same "$work/expected" "$work/arguments" "ssh's arguments in order"
run -S "$work/fake-ssh" -vvvvvvvvvvvvvvqB "$C/a" "example.test:$C/sent"
expect 0 "bundled ssh options through a fake ssh"
printf '%s\n' -oPermitLocalCommand=no -oClearAllForwardings=yes -oRemoteCommand=none -oRequestTTY=no -oControlMaster=no -oForwardAgent=no \
	-v -v -v -v -v -v -v -v -v -v -v -v -v -v -q -oBatchMode=yes -s -- example.test sftp > "$work/expected"
same "$work/expected" "$work/arguments" "bundled ssh options in order"
many_v=$(printf '%260s' '' | tr ' ' 'v')
run -S "$work/fake-ssh" "-$many_v" "$C/a" "example.test:$C/sent"
expect 255 "more ssh options than xfer_link allows"
printed "Argument list too long" "too many ssh options says why"
run -q -S "$work/fake-ssh" -P 1 "$C/a" "scp://example.test:2022/$C/sent"
expect 0 "upload to a URI"
check "the port of a URI wins over -P" $(grep -x -A1 -- -p "$work/arguments" | grep -qx 2022 && echo 0 || echo 1)
run -q -S "$work/fake-ssh" "$C/a" "[::1]:$C/sent"
expect 0 "upload to an address in brackets"
check "the address is the host" $(tail -2 "$work/arguments" | head -1 | grep -qx '::1' && echo 0 || echo 1)
mv "$work/started" "$work/started.first"
run -S "$work/fake-ssh" -- "$C/a" "u@-oProxyCommand=touch $work/pwned:x"
check "a host like an option starts nothing" $([ $status = 1 ] && [ ! -e "$work/started" ] && [ ! -e "$work/pwned" ] && echo 0 || echo 1)
run -S "$work/no-such-ssh" "$C/a" h:x
expect 255 "a missing ssh"
run -S /bin/false "$C/a" h:x
expect 255 "a connection that closes"
printed "Connection closed" "it says so"
run -S /bin/false h:x h:y "$C/dir"
check "several sources with no directory and no connection" $([ $status = 1 ] && echo 0 || echo 1)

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
	(cd "$B/dst" && timeout 60 "$SCP" -q -r -p -D "$B/server" "$from" "$B/dst/") > "$B/log" 2>&1
	status=$?
	chmod -R u+w "$B/dst"
	check "$scenario does not crash or hang (status $status)" $([ $status != 124 ] && [ $status != 99 ] && [ $status -lt 128 -o $status = 255 ] && echo 0 || echo 1)
	check "$scenario leaves the sentinel" $([ "$(cat "$B/sentinel")" = sentinel ] && [ "$(ls -A "$B" | LC_ALL=C sort | tr '\n' ' ')" = "dst log sentinel server " ] && echo 0 || echo 1)
	check "$scenario makes no symbolic link" $([ -z "$(find "$B/dst" -type l)" ] && echo 0 || echo 1)
	check "$scenario has no sanitizer report" $([ -z "$(grep -a 'Sanitizer\|runtime error\|child exit' "$B/log")" ] && echo 0 || echo 1)
	check "$scenario prints no raw escape" $([ -z "$(LC_ALL=C grep -a "$(printf '\033')" "$B/log")" ] && echo 0 || echo 1)
	check "$scenario leaves no setuid file" $([ -z "$(find "$B/dst" -perm /7000)" ] && echo 0 || echo 1)
	case $scenario in
	dotdot|absolute|slash|empty|nul|loop|deep|endless|zero-data|long-data) check "$scenario ends with 1" $([ $status = 1 ] && echo 0 || echo 1) ;;
	truncated|mid-die) check "$scenario ends as a lost connection" $([ $status = 255 ] && grep -q "connection closed" "$B/log" && echo 0 || echo 1) ;;
	short-data|huge|realpath-dots) check "$scenario ends with 0" $([ $status = 0 ] && echo 0 || echo 1) ;;
	unasked) check "only the name the pattern matches is taken" $([ $status = 1 ] && [ "$(ls -A "$B/dst")" = fa ] && echo 0 || echo 1) ;;
	esac
done

# S8 and the progress line: signals against a silent server and in the middle of a file, on pipes and on a terminal.
cat > "$work/signals.py" <<'EOF2'
import os, pty, signal, subprocess, sys, time, select
scp, bad, sftp, work, big = sys.argv[1:6]
server = os.path.join(work, "hang-server")
with open(server, "w") as f:
    f.write('#!/bin/sh\nASAN_OPTIONS=detect_leaks=0 exec "%s" hang x\n' % bad)
os.chmod(server, 0o755)
ok = True

def finish(p):
    try:
        return p.wait(timeout=15)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
        return -999

for sig in (signal.SIGINT, signal.SIGTERM):
    p = subprocess.Popen([scp, "-q", "-D", server, "h:f1", os.path.join(work, "hung")], stderr=subprocess.PIPE)
    time.sleep(1.0)
    for i in range(2):
        p.send_signal(sig)
        time.sleep(0.6)
    status = finish(p)
    print("signal", int(sig), "status", status)
    ok = ok and status == 1
# One signal stops a listing that does not end.
slow = os.path.join(work, "slow-server")
with open(slow, "w") as f:
    f.write('#!/bin/sh\nASAN_OPTIONS=detect_leaks=0 exec "%s" slow-list x\n' % bad)
os.chmod(slow, 0o755)
os.mkdir(os.path.join(work, "listed"))
for source in ("h:v", "h:v/n*"):
    p = subprocess.Popen([scp, "-q", "-r", "-D", slow, source, os.path.join(work, "listed")], stderr=subprocess.PIPE)
    time.sleep(1.5)
    p.send_signal(signal.SIGINT)
    status = finish(p)
    print("listing", source, "status", status)
    ok = ok and status == 1
# One signal while data flows stops the copy, keeps a whole start and starts no further source.
dst = os.path.join(work, "stopped")
os.mkdir(dst)
p = subprocess.Popen([scp, "-q", "-l", "8000", "-D", sftp, "h:" + big, "h:" + big, dst], stderr=subprocess.PIPE)
time.sleep(1.5)
p.send_signal(signal.SIGINT)
status = finish(p)
with open(os.path.join(dst, os.path.basename(big)), "rb") as f:
    head = f.read()
with open(big, "rb") as f:
    whole = f.read()
print("stopped status", status, "kept", len(head), "of", len(whole))
ok = ok and status == 1 and 0 < len(head) < len(whole) and whole.startswith(head)
# The progress line, only on a terminal and not with -q.
for quiet in (False, True):
    out = os.path.join(work, "progress-quiet" if quiet else "progress")
    args = [scp] + (["-q"] if quiet else []) + ["-D", sftp, "h:" + big, out]
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(scp, args)
    seen = b""
    while True:
        ready, _, _ = select.select([fd], [], [], 20)
        if not ready:
            break
        try:
            chunk = os.read(fd, 4096)
        except OSError:
            break
        if not chunk:
            break
        seen += chunk
    _, status = os.waitpid(pid, 0)
    print("progress quiet", quiet, "status", status, seen[-120:])
    ok = ok and status == 0 and ((b"100%" in seen) != quiet)
p = subprocess.run([scp, "-D", sftp, "h:" + big, os.path.join(work, "piped")], capture_output=True)
ok = ok and p.returncode == 0 and p.stdout == b""
sys.exit(0 if ok else 1)
EOF2
timeout 200 /usr/bin/python3 -I "$work/signals.py" "$SCP" "$work/bin/bad-sftp-server" "$work/bin/sftp-server" "$work" "$middle" > "$work/signals.log" 2>&1
check "signals and the progress line ($work/signals.log)" $?

# Through ssh to a host sshd on a free port of 127.0.0.1.
sshd_program=/usr/sbin/sshd
if [ -x "$sshd_program" ] && [ -x /usr/bin/ssh-keygen ] && [ -x /usr/bin/ssh ]; then
	N="$work/net"
	mkdir -p "$N/home" "$N/src/sub" "$N/up" "$N/down" "$N/relay"
	chmod 700 "$N" "$N/home"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/hostkey"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/userkey"
	cp "$N/userkey.pub" "$N/authorized"
	cp "$middle" "$N/src/middle"
	printf 'n' > "$N/src/sub/n"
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
	HOME="$N/home"
	export HOME
	for client in "$work/bin/ssh" /usr/bin/ssh; do
		tag=host
		[ "$client" = /usr/bin/ssh ] || tag=own
		run -q -r -p -S "$client" -F "$N/config" -P "$port" "$N/src" "127.0.0.1:$N/up/$tag"
		expect 0 "upload through ssh ($tag)"
		same_tree "$N/src" "$N/up/$tag" "upload content through ssh ($tag)"
		run -q -r -p -S "$client" -F "$N/config" "scp://127.0.0.1:$port/$N/up/$tag" "$N/down/$tag"
		expect 0 "download through ssh ($tag)"
		same_tree "$N/src" "$N/down/$tag" "download content through ssh ($tag)"
		run -q -r -S "$client" -F "$N/config" -P "$port" "127.0.0.1:$N/src" "127.0.0.1:$N/relay/$tag"
		expect 0 "relay through ssh ($tag)"
		same_tree "$N/src" "$N/relay/$tag" "relay content through ssh ($tag)"
		run -q -S "$client" -F "$N/config" -P "$port" "127.0.0.1:$N/src/middle" "127.0.0.1:$N/src/middle"
		expect 0 "a file onto itself through ssh ($tag)"
		same "$middle" "$N/src/middle" "it keeps its contents ($tag)"
	done
	kill "$sshd_pid"
	wait "$sshd_pid" 2>/dev/null
	# The server is gone: its port refuses, and no other server is ever tried.
	run -S "$work/bin/ssh" -F "$N/config" -P "$port" "$N/src/middle" "127.0.0.1:x"
	expect 255 "a refused connection"
	printed "Connection refused" "it says so"
else
	echo "through ssh: not run (no sshd on this host)"
fi

# No server and no client is left running.
sleep 1
left=$(pgrep -f "$work/" | wc -l)
check "no child is left ($left)" $([ "$left" = 0 ] && echo 0 || echo 1)

truncate -s 0 "$big"
echo "checks: $checks, failures: $failures"
if [ "$failures" = 0 ]; then
	echo "run-scp: PASS"
	exit 0
fi
echo "run-scp: FAIL"
exit 1
