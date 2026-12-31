#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The tests of sftp, built for the host with the sanitizers: the word
# splitting table, batch files through the host's sftp-server and zedBSD's
# own (both run with -D), the interactive mode on a terminal, a server that
# misbehaves (bad-sftp-server.c), and, when the host has an sshd, sessions
# through ssh to a server on 127.0.0.1 started for the test.  Nothing
# outside the output directory is read for keys or written, and the port
# of another server is never used.
#
# usage: sh run-sftp.sh OUT
#
# The crypto library of sftp-server and ssh is the host's OpenSSL 3, and
# the line editor of sftp is the host's readline.  CC names the compiler
# (default cc).  Last line: run-sftp: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-sftp.sh OUT"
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
		echo "run-sftp: FAIL (building $name)"
		exit 1
	fi
}

build sftp "$ssh_dir/sftp-main.c" "$ssh_dir/sftp-command.c" "$ssh_dir/sftp-list.c" "$ssh_dir"/xfer-*.c "$ssh_dir/sftp-client.c" $modules -lreadline
build words "$script_dir/test-sftp-words.c" "$ssh_dir/sftp-command.c" "$ssh_dir/sftp-list.c" "$ssh_dir"/xfer-*.c "$ssh_dir/sftp-client.c" $modules
build bad-sftp-server "$script_dir/bad-sftp-server.c" $modules
build sftp-server "$ssh_dir/sftp-server-main.c" $modules
build ssh "$ssh_dir/ssh-main.c" "$ssh_dir"/ssh-client-*.c $modules

ASAN_OPTIONS=detect_leaks=1:exitcode=99
UBSAN_OPTIONS=halt_on_error=1:exitcode=99
export ASAN_OPTIONS UBSAN_OPTIONS
SFTP="$work/bin/sftp"

# F3: the words of a line.
"$work/bin/words" > "$work/words.log" 2>&1
check "word splitting tables ($work/words.log)" $?

servers="$work/bin/sftp-server"
for host_server in /usr/lib/openssh/sftp-server /usr/libexec/openssh/sftp-server /usr/libexec/sftp-server; do
	if [ -x "$host_server" ]; then
		servers="$servers $host_server"
		break
	fi
done

log="$work/sftp.log"

# run ARGS...: sftp within 60 seconds; the status is left in $status and the output in $log.
run() {
	timeout 60 "$SFTP" "$@" > "$log" 2>&1
	status=$?
	if grep -q "Sanitizer\|runtime error\|child exit" "$log"; then
		cp "$log" "$work/report-$checks.log"
		check "no sanitizer report and no failing child ($work/report-$checks.log)" 1
	fi
}

# batch SERVER [ARGS...]: runs the commands on standard input as a batch file.
batch() {
	server=$1
	shift
	cat > "$work/batch"
	run "$@" -D "$server" -b "$work/batch"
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

not_printed() {
	grep -q -- "$1" "$log"
	check "$2" $([ $? = 1 ] && echo 0 || echo 1)
}

same() {
	cmp -s "$1" "$2"
	check "$3" $?
}

exists() {
	check "$2" $([ -e "$1" ] && echo 0 || echo 1)
}

absent() {
	check "$2" $([ ! -e "$1" ] && [ ! -L "$1" ] && echo 0 || echo 1)
}

mode_of() {
	stat -c %a "$1" 2>/dev/null
}

big="$work/big"
head -c 5243201 /dev/urandom > "$big"

number=0
for server in $servers; do
	number=$((number + 1))
	S="$work/s$number"
	R="$S/remote"
	L="$S/local"
	mkdir -p "$R" "$L"
	cp "$big" "$R/a"
	printf 'hidden' > "$R/.h"
	printf 'xx' > "$L/x"
	printf 'shown' > "$R/st*r"
	printf 'other' > "$R/stXr"
	printf 'spaced' > "$R/a b"

	# F1: every command once.
	batch "$server" <<EOF
pwd
cd $R
PWD
lcd $L
lpwd
ls
ls -l
ls -1a
ls -ltr
ls -S1
ls -fhl
ls -n a
ls -l "a b"
dir st*
get a
get a a-copy
put x
put x y
mkdir d
cd d
pwd
put $L/x
rm x
cd ..
rmdir d
rename y z
rm z
symlink a ln1
ln -s a ln2
chmod 600 a
chown $(id -u) a
chgrp $(id -g) a
lmkdir m
lumask 022
progress
progress
version
help
?
!true
!exit 3
lls
cd
pwd
bye
lmkdir never
EOF
	expect 0 "F1 every command ($number)"
	printed "sftp> pwd" "a batch command is shown ($number)"
	printed "Remote working directory: $R" "cd and pwd ($number)"
	printed "Local working directory: $L" "lcd and lpwd ($number)"
	printed "^st\*r" "ls lists a name with a star ($number)"
	printed "-rw.* a b$" "a long line ends with the name ($number)"
	printed "Shell exited with status 3" "! says how the shell ended ($number)"
	printed "SFTP protocol version 3" "version ($number)"
	printed "get \[-apR\] remote" "help ($number)"
	not_printed "^Fetching" "a batch says nothing of its copies ($number)"
	same "$big" "$L/a" "get ($number)"
	same "$big" "$L/a-copy" "get to a name ($number)"
	same "$L/x" "$R/x" "put ($number)"
	absent "$R/d" "rm and rmdir ($number)"
	absent "$R/y" "rename ($number)"
	absent "$R/z" "rm ($number)"
	check "symlink ($number)" $([ "$(readlink "$R/ln1")" = a ] && [ "$(readlink "$R/ln2")" = a ] && echo 0 || echo 1)
	check "chmod ($number)" $([ "$(mode_of "$R/a")" = 600 ] && echo 0 || echo 1)
	exists "$L/m" "lmkdir ($number)"
	absent "$L/never" "nothing runs after bye ($number)"

	# The listings by themselves: which names, in which order.
	mkdir -p "$S/order/dir"
	printf '1' > "$S/order/small"
	printf '1234' > "$S/order/large"
	touch -d '2001-01-01' "$S/order/small"
	touch -d '2002-01-01' "$S/order/large"
	touch -d '2000-01-01' "$S/order/dir"
	printf 'd' > "$S/order/.dot"
	batch "$server" -q <<EOF
cd $S/order
@ls -1
EOF
	check "ls -1 by name, without hidden ($number)" $([ "$(grep -v '^sftp>' "$log" | tr '\n' ' ')" = "dir large small " ] && echo 0 || echo 1)
	printf 'cd %s/order\n@ls -1t\n@ls -1tr\n@ls -1a\n' "$S" > "$work/order.batch"
	run -q -D "$server" -b "$work/order.batch"
	check "ls -t, -tr and -a ($number)" $([ "$(grep -v '^sftp>' "$log" | tr '\n' ' ')" = "large small dir dir small large . .. .dot dir large small " ] && echo 0 || echo 1)
	batch "$server" -q <<EOF
cd $S
@ls -1 order
@ls -1 $S/order/l*
@ls order/dir
EOF
	check "ls of a directory and of a pattern ($number)" $([ "$(grep -v '^sftp>' "$log" | tr '\n' ' ')" = "order/dir order/large order/small order/large " ] && echo 0 || echo 1)
	batch "$server" -q <<EOF
cd $S
@ls -l order/*
EOF
	check "ls -l of several shows each path ($number)" $([ "$(grep -c ' order/dir/*$\| order/large$\| order/small$' "$log")" = 3 ] && echo 0 || echo 1)

	# F2: a batch stops at a failure; "-" passes it and "@" hides the command.
	mkdir -p "$S/f2"
	batch "$server" <<EOF
lcd $S/f2
cd $S/nothing
lmkdir no
EOF
	expect 1 "F2 a failed command ends the batch ($number)"
	printed "No such file" "it says why ($number)"
	absent "$S/f2/no" "the next command did not run ($number)"
	batch "$server" <<EOF
lcd $S/f2
-cd $S/nothing
@-cd $S/nothing
-@ lmkdir yes
-df
-cp a b
-ln a b
-frob
-get -f a
-chmod -h 600 a
-chmod x a
-get
-rename a
-ls $S/nothing
-get $S/nothing
-put $S/nothing
-rm $S/nothing
-rmdir $S/nothing
-mkdir $S
-get $S/order
-put $S/order
-ls -z
-ls "open
lmkdir end
EOF
	expect 0 "F2 failures marked with - ($number)"
	exists "$S/f2/yes" "the command after - ran ($number)"
	exists "$S/f2/end" "the last command ran ($number)"
	not_printed "lmkdir yes" "@ hides the command ($number)"
	printed "df: not supported" "df ($number)"
	printed "cp: not supported" "cp ($number)"
	printed "hard links are not supported" "ln without -s ($number)"
	printed "Invalid command" "an unknown command ($number)"
	printed "get: -f is not supported" "get -f ($number)"
	printed "chmod: -h is not supported" "chmod -h ($number)"
	printed "You must supply a numeric argument to the chmod command" "chmod of a word ($number)"
	printed "You must specify at least one path after a get command" "get alone ($number)"
	printed "You must specify two paths after a rename command" "rename of one ($number)"
	printed "Can't ls: \"$S/nothing\" not found" "ls of nothing ($number)"
	printed "File \"$S/nothing\" not found" "get of nothing ($number)"
	printed "stat $S/nothing: No such file or directory" "put of nothing ($number)"
	printed "ls: Invalid flag -z" "a bad flag ($number)"
	printed "Unterminated quoted argument" "an open quote ($number)"
	printed "not a regular file" "a directory without -r ($number)"

	# F3: quoting and wildcards against the server.
	mkdir -p "$S/q1" "$S/q2"
	batch "$server" <<EOF
cd $R
lcd $S/q1
get "a b"
get 'st*r'
lcd $S/q2
get st\*r
get st?r
EOF
	expect 0 "F3 quoted names ($number)"
	check "a space and a quoted star ($number)" $([ "$(ls "$S/q1" | tr '\n' ' ')" = "a b st*r " ] && echo 0 || echo 1)
	check "a quoted star and a wildcard ($number)" $([ "$(ls "$S/q2" | tr '\n' ' ')" = "st*r stXr " ] && echo 0 || echo 1)
	printf 'l1' > "$S/q1/lo cal"
	batch "$server" <<EOF
lcd $S/q1
cd $S/q2
put "lo cal"
put lo\ c?l copy
EOF
	expect 0 "F3 local quoted names ($number)"
	same "$S/q1/lo cal" "$S/q2/lo cal" "a local name with a space ($number)"
	same "$S/q1/lo cal" "$S/q2/copy" "a local wildcard ($number)"

	# F4: resuming.
	mkdir -p "$S/f4/r" "$S/f4/l"
	cp "$big" "$S/f4/r/big"
	for name in part part2; do
		head -c 1000001 "$big" > "$S/f4/l/$name"
	done
	head -c 70000 "$big" > "$S/f4/r/up1"
	head -c 70000 "$big" > "$S/f4/r/up2"
	batch "$server" -N <<EOF
cd $S/f4/r
lcd $S/f4/l
reget big part
get -a big part2
reput part up1
put -a part up2
EOF
	expect 0 "F4 resume ($number)"
	printed "^Fetching $S/f4/r/big to part" "-N shows what is done ($number)"
	same "$big" "$S/f4/l/part" "reget ($number)"
	same "$big" "$S/f4/l/part2" "get -a ($number)"
	same "$big" "$S/f4/r/up1" "reput ($number)"
	same "$big" "$S/f4/r/up2" "put -a ($number)"
	cp "$big" "$S/f4/l/part3"
	head -c 1000 "$big" > "$S/f4/l/part4"
	batch "$server" -a <<EOF
cd $S/f4/r
lcd $S/f4/l
get big part4
EOF
	expect 0 "sftp -a ($number)"
	same "$big" "$S/f4/l/part4" "sftp -a continues ($number)"

	# Trees: get -r and put -r do not follow links, and pass over special files.
	T="$S/tree"
	mkdir -p "$T/src/deep/a/b" "$T/src/empty" "$T/down" "$T/up" "$T/dest"
	printf '1' > "$T/src/one"
	printf '2' > "$T/src/deep/a/b/two"
	ln -s one "$T/src/link"
	mkfifo "$T/src/pipe"
	touch -d '2001-02-03 04:05:06 UTC' "$T/src/one"
	chmod 640 "$T/src/one"
	batch "$server" <<EOF
lcd $T/down
get -rp $T/src
cd $T/up
put -R -P $T/src
pwd
EOF
	expect 0 "trees with a link and a pipe ($number)"
	printed "^Retrieving $T/src$" "get -r names directories ($number)"
	printed "^Entering $T/src$" "put -r names directories ($number)"
	printed "link: not a regular file" "the link is named ($number)"
	for way in down up; do
		same "$T/src/one" "$T/$way/src/one" "$way tree content ($number)"
		same "$T/src/deep/a/b/two" "$T/$way/src/deep/a/b/two" "$way deep content ($number)"
		exists "$T/$way/src/empty" "$way empty directory ($number)"
		absent "$T/$way/src/link" "$way link left ($number)"
		absent "$T/$way/src/pipe" "$way pipe left ($number)"
		check "$way -p keeps the mode and time ($number)" $([ "$(mode_of "$T/$way/src/one")" = 640 ] && [ "$(stat -c %Y "$T/$way/src/one")" = 981173106 ] && echo 0 || echo 1)
	done
	batch "$server" -r -q <<EOF
cd $T/dest
put $T/src/deep
EOF
	expect 0 "sftp -r -q ($number)"
	same "$T/src/deep/a/b/two" "$T/dest/deep/a/b/two" "-r copies trees ($number)"
	not_printed "^Entering" "-q names no directory ($number)"
	batch "$server" <<EOF
lcd $T/down
get -r $T/src/nothing*
EOF
	expect 1 "no match ($number)"

	# Several matches need a directory.
	batch "$server" <<EOF
get $R/st*r $S/nodir
EOF
	expect 1 "several downloads with no directory ($number)"
	printed "is not a directory" "says why ($number)"
	batch "$server" <<EOF
lcd $S/order
put * $S/f4/r/big
EOF
	expect 1 "several uploads onto a file ($number)"

	# The destination: a directory is where the session starts, a file is fetched.
	mkdir -p "$S/dest"
	(cd "$S/dest" && printf 'pwd\n' | timeout 60 "$SFTP" -D "$server" "h:$R") > "$log" 2>&1
	status=$?
	expect 0 "a directory destination ($number)"
	printed "Changing to: $R" "it says so ($number)"
	printed "Remote working directory: $R" "and is there ($number)"
	printed "sftp> pwd" "piped commands are shown ($number)"
	printed "Attached to $server" "attached ($number)"
	(cd "$S/dest" && timeout 60 "$SFTP" -D "$server" "h:$R/a b") > "$log" 2>&1 < /dev/null
	status=$?
	expect 0 "a file destination ($number)"
	same "$R/a b" "$S/dest/a b" "it is fetched ($number)"
	printed "^Fetching $R/a b to a b" "it says so ($number)"
	run -D "$server" "h:$R/a b" "$S/dest/named"
	expect 0 "a file destination with a local name ($number)"
	same "$R/a b" "$S/dest/named" "it is fetched there ($number)"
	run -D "$server" "h:$S/nothing" "$S/dest/nothing"
	expect 1 "a missing destination ($number)"
	printed "File \"$S/nothing\" not found" "says why ($number)"
	mkdir -p "$S/h[x]*/sub"
	printf 'i' > "$S/h[x]*/sub/in"
	(cd "$S/h[x]*" && printf 'pwd\n' | timeout 60 "$SFTP" -D "$server" h:sub) > "$log" 2>&1
	status=$?
	expect 0 "a directory under a home with wildcards in its name ($number)"
	printed "Remote working directory: $S/h\[x\]\*/sub" "the session starts there ($number)"
	run -r -D "$server" "h:$S/order" "$S/dest"
	expect 0 "a directory with a local name ($number)"
	same "$S/order/large" "$S/dest/order/large" "it is fetched ($number)"
	printf 'pwd\n-cd /nothing\nfrob\nlmkdir %s/piped\n' "$S" | timeout 60 "$SFTP" -q -D "$server" > "$log" 2>&1
	status=$?
	expect 0 "commands from a pipe go on after failures ($number)"
	exists "$S/piped" "the last one ran ($number)"
	{ head -c 20000 /dev/zero | tr '\0' 'a'; echo; echo pwd; } | timeout 60 "$SFTP" -q -D "$server" > "$log" 2>&1
	status=$?
	expect 1 "a line too long ($number)"

	# A write that fails, and a closed directory.
	mkdir -p "$S/closed"
	chmod 500 "$S/closed"
	batch "$server" <<EOF
put $L/x $S/closed/
EOF
	expect 1 "an upload into a closed directory ($number)"
	printed "Permission denied" "it says why ($number)"
	chmod 700 "$S/closed"
	truncate -s 0 "$S/remote/a" "$L/a" "$L/a-copy" "$S"/f4/*/*
done

# The command line.
run
expect 1 "no arguments"
printed "usage: sftp" "the usage"
run a b c
expect 1 "three operands"
run -z h
expect 1 "an unknown option"
printed "unknown option -- z" "it is named"
run -P
expect 1 "an option without its argument"
printed "requires an argument -- P" "it is named"
for value in 0 65536 -1 x 22x; do
	run -P "$value" h
	expect 1 "-P $value"
done
for option in -B -R -l; do
	run $option 0 h
	expect 1 "$option 0"
done
for option in -4 -6 -A -f; do
	run $option h
	expect 1 "$option"
	printed "$option is not supported" "$option is named"
done
for option in -J -c -X; do
	run $option x h
	expect 1 "$option"
	printed "$option is not supported" "$option is named"
done
run -C -v -D "$work/bin/sftp-server" < /dev/null
expect 0 "-C and -v change nothing"
printed "compression is not supported" "-C says so with -v"
run -b "$work/no-batch" -D "$work/bin/sftp-server"
expect 255 "a missing batch file"
printed "No such file or directory ($work/no-batch)" "it says why"
run "sftp://bad%00@host/x"
expect 1 "a bad URI"
run -S "$work/no-such-ssh" h
expect 255 "a missing ssh"
run -S /bin/false h
expect 255 "a connection that closes"
printed "Connection closed" "it says so"

# The arguments ssh is given.
cat > "$work/fake-ssh" <<EOF2
#!/bin/sh
printf '%s\n' "\$@" > "$work/arguments"
exec "$work/bin/sftp-server"
EOF2
chmod 755 "$work/fake-ssh"
run -S "$work/fake-ssh" -i /dev/null -o ConnectTimeout=5 -F /dev/null -v -q -P 2022 me@example.test < /dev/null
expect 0 "a session through a fake ssh"
printf '%s\n' -oPermitLocalCommand=no -oClearAllForwardings=yes -oRemoteCommand=none -oRequestTTY=no -oControlMaster=no -oForwardAgent=no \
	-i /dev/null -o ConnectTimeout=5 -F /dev/null -v -q -p 2022 -l me -s -- example.test sftp > "$work/expected"
same "$work/expected" "$work/arguments" "ssh's arguments in order"
run -S "$work/fake-ssh" -vvvvvvvvvvvvvvvq example.test < /dev/null
expect 0 "bundled ssh options through a fake ssh"
printf '%s\n' -oPermitLocalCommand=no -oClearAllForwardings=yes -oRemoteCommand=none -oRequestTTY=no -oControlMaster=no -oForwardAgent=no \
	-v -v -v -v -v -v -v -v -v -v -v -v -v -v -v -q -s -- example.test sftp > "$work/expected"
same "$work/expected" "$work/arguments" "bundled ssh options in order"
many_v=$(printf '%260s' '' | tr ' ' 'v')
run -S "$work/fake-ssh" "-$many_v" example.test < /dev/null
expect 255 "more ssh options than xfer_link allows"
printed "Argument list too long" "too many ssh options says why"
printf '' > "$work/empty-batch"
run -S "$work/fake-ssh" -b "$work/empty-batch" -s /usr/x/sftp-server "sftp://example.test:2023"
expect 0 "a batch through a fake ssh"
printed_args=$(tr '\n' ' ' < "$work/arguments")
check "-b is BatchMode and a subsystem with a slash is run ($printed_args)" $(echo "$printed_args" | grep -q -- '-oBatchMode=yes -p 2023 -- example.test /usr/x/sftp-server $' && echo 0 || echo 1)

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
	case $scenario in
	realpath-dots) fetch="get -r -p ." ;;
	unasked) fetch="get -r -p v/f*" ;;
	zero-data|long-data|truncated|short-data|huge|mid-die) fetch="get -p f1" ;;
	*) fetch="get -r -p v" ;;
	esac
	printf '%s\n' "lcd $B/dst" "$fetch" > "$B/fetch"
	printf '%s\n' '-ls' '-ls -l v' '-ls -la v' '-ls -l v/*' '-ls -n v/*' '-pwd' > "$B/list"
	timeout 60 "$SFTP" -D "$B/server" -b "$B/fetch" > "$B/log" 2>&1
	status=$?
	timeout 60 "$SFTP" -D "$B/server" -b "$B/list" > "$B/list.log" 2>&1
	listed=$?
	chmod -R u+w "$B/dst"
	check "$scenario does not crash or hang (status $status)" $([ $status != 124 ] && [ $status != 99 ] && [ $status -lt 128 -o $status = 255 ] && echo 0 || echo 1)
	check "$scenario lists without a crash (status $listed)" $([ $listed != 124 ] && [ $listed != 99 ] && [ $listed -lt 128 -o $listed = 255 ] && echo 0 || echo 1)
	check "$scenario leaves the sentinel" $([ "$(cat "$B/sentinel")" = sentinel ] && [ "$(ls -A "$B" | LC_ALL=C sort | tr '\n' ' ')" = "dst fetch list list.log log sentinel server " ] && echo 0 || echo 1)
	check "$scenario makes no symbolic link" $([ -z "$(find "$B/dst" -type l)" ] && echo 0 || echo 1)
	check "$scenario has no sanitizer report" $([ -z "$(grep -a 'Sanitizer\|runtime error\|child exit' "$B/log" "$B/list.log")" ] && echo 0 || echo 1)
	check "$scenario prints no raw escape" $([ -z "$(LC_ALL=C grep -a "$(printf '\033')" "$B/log" "$B/list.log")" ] && echo 0 || echo 1)
	check "$scenario leaves no setuid file" $([ -z "$(find "$B/dst" -perm /7000)" ] && echo 0 || echo 1)
	case $scenario in
	dotdot|absolute|slash|empty|nul|thrice|deep|endless|zero-data|long-data) check "$scenario ends with 1" $([ $status = 1 ] && echo 0 || echo 1) ;;
	truncated|mid-die) check "$scenario ends as a lost connection" $([ $status = 255 ] && grep -q "onnection closed" "$B/log" && echo 0 || echo 1) ;;
	loop|setuid|short-data|huge|realpath-dots) check "$scenario ends with 0" $([ $status = 0 ] && echo 0 || echo 1) ;;
	unasked) check "only the name the pattern matches is taken" $([ $status = 1 ] && [ "$(ls -A "$B/dst")" = fa ] && echo 0 || echo 1) ;;
	esac
done

# A starting directory that looks like a flag.
printf '#!/bin/sh\nASAN_OPTIONS=detect_leaks=0:exitcode=99 exec "%s" realpath-dash x\n' "$bad" > "$work/dash-server"
chmod 755 "$work/dash-server"
run -D "$work/dash-server" h:f1 "$work/dash-got"
expect 0 "a file under a starting directory that looks like a flag"

# F5 and signals: a terminal with editing and history, ^C during a copy, and a signal in a batch.
cat > "$work/terminal.py" <<'EOF2'
import os, pty, select, signal, subprocess, sys, time
sftp, server, work, big, bad = sys.argv[1:6]
ok = True
seen = b""

def check(what, value):
    global ok
    if not value:
        print("FAIL:", what, seen[-300:])
        ok = False

def until(fd, text, limit=20):
    global seen
    end = time.time() + limit
    start = len(seen)
    while text not in seen[start:]:
        left = end - time.time()
        if left <= 0 or not select.select([fd], [], [], left)[0]:
            return False
        try:
            chunk = os.read(fd, 4096)
        except OSError:
            return False
        if not chunk:
            return False
        seen += chunk
    return True

local = os.path.join(work, "terminal")
os.mkdir(local)
pid, fd = pty.fork()
if pid == 0:
    os.environ["TERM"] = "xterm"
    os.environ["INPUTRC"] = "/dev/null"
    os.environ["HOME"] = local
    os.chdir(local)
    os.execv(sftp, [sftp, "-l", "8000", "-D", server])
check("prompt", until(fd, b"sftp> "))
# "pd", left, "w": the line reads "pwd".
os.write(fd, b"pd\x1b[Dw\r")
check("editing", until(fd, b"Remote working directory: ") and until(fd, b"sftp> "))
os.write(fd, b"\x1b[A\r")
check("history", until(fd, b"Remote working directory: ") and until(fd, b"sftp> "))
os.write(fd, ("get " + big + " stopped\r").encode())
check("progress", until(fd, b"%"))
time.sleep(1.5)
os.write(fd, b"\x03")
check("prompt after ^C", until(fd, b"sftp> "))
os.write(fd, b"lpwd\r")
check("usable after ^C", until(fd, b"Local working directory: ") and until(fd, b"sftp> "))
with open(os.path.join(local, "stopped"), "rb") as f:
    head = f.read()
with open(big, "rb") as f:
    whole = f.read()
check("a whole start is kept (%d of %d)" % (len(head), len(whole)), 0 < len(head) < len(whole) and whole.startswith(head))
os.write(fd, ("reget " + big + " stopped\r").encode())
check("reget after ^C", until(fd, b"100%", 40) and until(fd, b"sftp> ", 40))
with open(os.path.join(local, "stopped"), "rb") as f:
    check("the rest arrives", f.read() == whole)
os.write(fd, b"\x04")
_, status = os.waitpid(pid, 0)
check("end of input ends with 0 (%d)" % status, status == 0)

# One ^C ends a long rm, chmod or ls, and two give up a get that has no answer; the session goes on.
def session(scenario):
    server = os.path.join(work, scenario + "-server")
    with open(server, "w") as f:
        f.write('#!/bin/sh\nASAN_OPTIONS=detect_leaks=0 exec "%s" %s x\n' % (bad, scenario))
    os.chmod(server, 0o755)
    pid, fd = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "dumb"
        os.environ["INPUTRC"] = "/dev/null"
        os.environ["HOME"] = local
        os.chdir(local)
        os.execv(sftp, [sftp, "-D", server])
    check(scenario + " prompt", until(fd, b"sftp> "))
    return pid, fd

def leave(name, pid, fd):
    os.write(fd, b"\x04")
    end = time.time() + 10
    while time.time() < end:
        try:
            if select.select([fd], [], [], 0.1)[0]:
                os.read(fd, 4096)
        except OSError:
            pass
        done, status = os.waitpid(pid, os.WNOHANG)
        if done:
            check(name + " ends with 0 (%d)" % status, status == 0)
            return
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    check(name + " ends", False)

pid, fd = session("slow-change")
for command, said in (("rm v/*", b"Removing "), ("chmod 600 v/*", b"Changing mode on ")):
    start = len(seen)
    os.write(fd, command.encode() + b"\r")
    check(command, until(fd, said))
    time.sleep(1.0)
    os.write(fd, b"\x03")
    check("prompt after ^C in " + command, until(fd, b"sftp> "))
    count = seen[start:].count(said)
    check("%s stopped (%d of 200)" % (command, count), 0 < count < 100)
leave("slow-change", pid, fd)
pid, fd = session("slow-list")
for command in ("ls v", "ls v/n*"):
    os.write(fd, command.encode() + b"\r")
    time.sleep(1.0)
    os.write(fd, b"\x03")
    check("prompt after ^C in " + command, until(fd, b"sftp> ", 5))
leave("slow-list", pid, fd)
pid, fd = session("stall")
os.write(fd, b"get f1 given-up\r")
for count in range(2):
    time.sleep(1.0)
    os.write(fd, b"\x03")
check("prompt after two ^C", until(fd, b"sftp> ", 2))
for count in range(2):
    os.write(fd, b"ls v\r")
    check("ls after a get given up", until(fd, b"v/f1"))
leave("stall", pid, fd)

# A signal in a batch ends sftp with 1.
with open(os.path.join(work, "signal.batch"), "w") as f:
    f.write("get %s %s\nlmkdir %s\n" % (big, os.path.join(local, "batch-stopped"), os.path.join(local, "never")))
for sig in (signal.SIGINT, signal.SIGTERM):
    p = subprocess.Popen([sftp, "-l", "8000", "-D", server, "-b", os.path.join(work, "signal.batch")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    p.send_signal(sig)
    try:
        status = p.wait(timeout=20)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
        status = -999
    check("signal %d ends a batch (%d)" % (int(sig), status), status == 1)
    check("no further command runs", not os.path.exists(os.path.join(local, "never")))
sys.exit(0 if ok else 1)
EOF2
timeout 200 /usr/bin/python3 -I "$work/terminal.py" "$SFTP" "$work/bin/sftp-server" "$work" "$big" "$work/bin/bad-sftp-server" > "$work/terminal.log" 2>&1
check "F5 the terminal and signals ($work/terminal.log)" $?

# Through ssh to a host sshd on a free port of 127.0.0.1.
sshd_program=/usr/sbin/sshd
if [ -x "$sshd_program" ] && [ -x /usr/bin/ssh-keygen ] && [ -x /usr/bin/ssh ]; then
	N="$work/net"
	mkdir -p "$N/home" "$N/src/sub"
	chmod 700 "$N" "$N/home"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/hostkey"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/userkey"
	cp "$N/userkey.pub" "$N/authorized"
	cp "$big" "$N/src/middle"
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
		printf '%s\n' "cd $N" "mkdir $tag" "cd $tag" "put -r $N/src" "ls -l src" "ls -lR" "lmkdir $N/$tag/down" "lcd $N/$tag/down" "get -r src" > "$N/batch"
		sed -i '/^ls -lR$/d' "$N/batch"
		run -S "$client" -F "$N/config" -P "$port" -b "$N/batch" 127.0.0.1
		expect 0 "a batch through ssh ($tag)"
		printed " src/middle$" "ls -l through ssh ($tag)"
		diff -r "$N/src" "$N/$tag/down/src" > "$work/diff.log" 2>&1
		check "trees through ssh ($tag)" $?
		printf 'pwd\nbye\n' | timeout 60 "$SFTP" -S "$client" -F "$N/config" "sftp://127.0.0.1:$port/$N/src" > "$log" 2>&1
		status=$?
		expect 0 "a URI of a directory ($tag)"
		printed "Connected to 127.0.0.1" "connected ($tag)"
		printed "Remote working directory: $N/src" "the directory of the URI ($tag)"
		run -q -S "$client" -F "$N/config" -P "$port" "127.0.0.1:$N/src/middle" "$N/$tag/fetched"
		expect 0 "a file through ssh ($tag)"
		same "$big" "$N/$tag/fetched" "its content ($tag)"
	done
	kill "$sshd_pid"
	wait "$sshd_pid" 2>/dev/null
	# The server is gone: its port refuses, and no other server is ever tried.
	run -S "$work/bin/ssh" -F "$N/config" -P "$port" 127.0.0.1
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
	echo "run-sftp: PASS"
	exit 0
fi
echo "run-sftp: FAIL"
exit 1
