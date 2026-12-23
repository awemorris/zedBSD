#!/bin/sh
# Builds the zedBSD sh (userland/base/sh) for the host and checks that a simple
# command started in the background (BUG-849) is started with posix_spawn, not
# with a copy of the shell, and that everything else about it stays as it was:
# $!, wait, the redirections, the assignments, the input, the signals, and the
# commands that must still run in a forked subshell.
#
#   sh tests/sh-background-spawn-host-test.sh [SRC [WORKDIR]]
#
# SRC is the directory of the sh sources (default userland/base/sh), WORKDIR is
# where the shim headers, objects and the shell binary go (default
# build/tmp/sh-background-spawn).  Needs cc, libreadline, python3 (PYTHON, or
# /usr/bin/python3), strace.
# The last line is `sh-background-spawn-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/userland/base/sh}
WORK=${2:-$ROOT/build/tmp/sh-background-spawn}
SH=$WORK/sh
mkdir -p "$WORK/shim/uapi" "$WORK/obj" "$WORK/run" || exit 2

# Stands in for the two zedBSD headers the host's libc does not have.
printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

# Builds every source of the shell into one binary.
objects=
for source in "$SRC"/*.c; do
	object=$WORK/obj/$(basename "$source" .c).o
	cc -g -std=gnu11 -D_GNU_SOURCE -include stdio.h -include stddef.h \
		-include "$WORK/shim/compat.h" -I"$WORK/shim" -I"$ROOT" \
		-c "$source" -o "$object" || { echo "build failed: $source"; exit 2; }
	objects="$objects $object"
done
cc $objects -lreadline -o "$SH" || { echo "link failed"; exit 2; }

failures=0
cd "$WORK/run" || exit 2

# check NAME EXPECTED ACTUAL: compares the two and counts a failure.
check() {
	if [ "$2" = "$3" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected [$2] got [$3]"
		failures=$((failures + 1))
	fi
}

# run SECONDS SCRIPT: runs the script in the shell under test, with a time limit.
run() {
	timeout "$1" "$SH" -c "$2" 2>&1
}

# forks SCRIPT: how many times the shell under test copies itself for the
# script (a clone without CLONE_VM), and how many programs it starts with
# posix_spawn (a clone with CLONE_VM and CLONE_VFORK), as "forks spawns".
forks() {
	rm -f trace.log
	timeout 30 strace -f -qq -o trace.log -e trace=clone,clone3,fork,vfork "$SH" -c "$1" >/dev/null 2>&1
	copies=$(grep -E '^[0-9]+ +(clone|clone3|fork|vfork)' trace.log | grep -vc 'CLONE_VM')
	spawns=$(grep -E '^[0-9]+ +(clone|clone3|vfork)' trace.log | grep -c 'CLONE_VM')
	echo "$copies $spawns"
}

# B1: a simple external command in the background is spawned, not forked.
check "B1 simple command is spawned" "0 1" "$(forks '/bin/sleep 0.2 & wait')"
check "B1b with descriptor redirections and an assignment" "0 1" "$(forks 'X=1 /bin/sleep 0.2 2>&1 3>&- 4<&2 & wait')"

# B2: what must still be a copy of the shell is one.
check "B2 builtin is forked" "1 0" "$(forks 'echo hi >/dev/null & wait')"
check "B2b function is forked" "1 0" "$(forks 'f() { :; }; f & wait')"
check "B2c group is forked" "1 0" "$(forks '{ :; } & wait')"
check "B2d command substitution word is forked" "1 0" "$(forks '/bin/sleep $(echo 0.2) & wait')"

check "B2e here-document is forked" "1 0" "$(forks '/bin/cat >/dev/null <<EOT & wait
hi
EOT
')"

# A script without #! (the system will not run it; the shell reads it).
printf 'echo script-ran\n' > noshebang
chmod +x noshebang

# B2f: a redirection that opens a file may wait (a FIFO), so it is the subshell's.
check "B2f redirection to a file is forked" "1 0" "$(forks '/bin/sleep 0.2 >/dev/null 2>&1 </dev/null & wait')"
# A redirection that opens a file, whose word is a number, is a file named so, not a copy.
check "B2l output to a file named 5 is forked" "1 0" "$(forks '/bin/sleep 0.2 >5 & wait')"
check "B2m input from a file named 5 is forked" "1 0" "$(forks '/bin/cat <5 & wait')"
check "B2g input redirection is forked" "1 0" "$(forks '/bin/cat </dev/null & wait')"
check "B2h descriptor 0 as a source is forked" "1 0" "$(forks '/bin/sleep 0.2 3<&0 & wait')"
check "B2i a watched variable is forked" "1 0" "$(forks 'HISTSIZE=1 /bin/sleep 0.2 & wait')"
check "B2j a watched PATH is forked" "1 0" "$(forks 'PATH=/bin:/usr/bin sleep 0.2 & wait')"
check "B2k a script without #! is forked" "1 0" "$(forks './noshebang 2>&1 & wait')"

# B3: $!, wait and the status of a spawned command.
out=$(run 20 '/bin/sh -c "exit 7" & p=$!; wait $p; echo rc=$?
/bin/true & q=$!; [ "$p" != "$q" ] && echo distinct; wait; echo wait=$?
/bin/sleep 5 & r=$!; kill $r; wait $r; echo killed=$?
case $! in *[!0-9]*) echo bad;; *) echo numeric;; esac')
check "B3 \$! and wait" "rc=7
distinct
wait=0
Terminated
killed=143
numeric" "$out"

# B4: redirections apply to the program, and the shell's own are not changed.
rm -f out1 out2
out=$(run 20 '/bin/echo one > out1 &
wait
/bin/echo two >> out1 2>/dev/null &
wait
/bin/echo three 2>&1 > out2 &
wait
echo shell-still-here
/bin/cat out1 out2' | sort)
check "B4 redirections" "one
shell-still-here
three
two" "$out"

# B4b: a redirection around a spawn is the program's, and the shell's own descriptors are put back.
rm -f o3
out=$(run 20 'exec 3>o3; /bin/echo four >&3 & wait; /bin/echo five 1>&3 2>&1 3>&- & wait
echo shell-output-ok; echo six >&3; exec 3>&-; /bin/cat o3' | sort)
check "B4b redirections around a spawn" "five
four
shell-output-ok
six" "$out"
out=$(run 20 'exec 3>o3b; /bin/true 3>&- & wait; echo still-open >&3; exec 3>&-; /bin/cat o3b')
check "B4c a descriptor closed for the program stays open in the shell" "still-open" "$out"

# B5: a redirection that fails gives a job that ended with an error, once.
out=$(run 20 '/bin/echo x > /nonexistent-dir/file & p=$!; wait $p; echo rc=$?; echo after')
count=$(printf '%s\n' "$out" | grep -c nonexistent-dir)
check "B5 failed redirection: one message" "1" "$count"
check "B5b failed redirection: status and shell go on" "rc=2
after" "$(printf '%s\n' "$out" | grep -v nonexistent-dir)"
out=$(run 20 '/bin/echo x >&7 & p=$!; wait $p; echo rc=$?; echo after')
check "B5c failed descriptor copy: one message" "1" "$(printf '%s\n' "$out" | grep -c 'Bad file descriptor')"
check "B5d failed descriptor copy: status and shell go on" "rc=2
after" "$(printf '%s\n' "$out" | grep -v 'Bad file descriptor')"

# B6: assignments are the program's environment, and are put back after.
# (The output goes to descriptor 3, a copy: a redirection that opens a file is the subshell's.)
out=$(run 20 'X=old; export X; Y=1; exec 3>env.out
X=new Y=2 /usr/bin/env >&3 &
wait
exec 3>&-
grep -E "^(X|Y)=" env.out | sort
echo "X=$X Y=${Y-unset}"
unset Z; exec 3>env2.out; Z=1 /usr/bin/env >&3 & wait; exec 3>&-; echo "Z=${Z-unset}"; grep -c "^Z=1" env2.out')
check "B6 assignments" "X=new
Y=2
X=old Y=1
Z=unset
1" "$out"
check "B6b assignments with a spawn" "0 1" "$(forks 'exec 3>/dev/null; X=1 /bin/true >&3 & wait')"

# B7: a read-only name in an assignment is the subshell's error: the shell goes on.
out=$(run 20 'readonly R=1; R=2 /bin/true & p=$!; wait $p; echo rc=$?; echo "R=$R"')
check "B7 read-only assignment" "$(run 20 'readonly R=1; { R=2 /bin/true; } & p=$!; wait $p; echo rc=$?; echo "R=$R"')" "$out"

# B8: a command that is not found is 127, as before.
out=$(run 20 'no-such-command-849 & p=$!; wait $p; echo rc=$?' | grep -c "rc=127")
check "B8 not found" "1" "$out"

# B9: without job control the program reads /dev/null, not the shell's input,
# unless it redirects its input.
printf 'from-file\n' > in.txt
out=$(printf 'shell-input\n' | run 20 '/bin/cat > a1 & wait; /bin/cat < in.txt > a2 & wait; /bin/cat a1 a2; echo done')
check "B9 standard input" "from-file
done" "$out"
out=$(printf 'shell-input\n' | run 20 '/bin/cat 2>&1 & wait; echo done')
check "B9b spawned program reads /dev/null" "done" "$out"

# B9c: an input the command copies from another descriptor is its own (no /dev/null over it), and it is spawned.
out=$(printf 'shell-input\n' | run 20 'exec 3<in.txt 4>a3; /bin/cat <&3 >&4 & wait; exec 3<&- 4>&-; /bin/cat a3')
check "B9c copied standard input is kept" "from-file" "$out"
check "B9d copied standard input is spawned" "0 1" "$(forks 'exec 3</dev/null 4>/dev/null; /bin/cat <&3 >&4 & wait')"

# B10: without job control the program ignores SIGINT and SIGQUIT, and the
# shell's own handling is back after the spawn.
out=$(run 20 '/bin/sh -c "kill -INT \$\$; kill -QUIT \$\$; echo survived" & wait $!; echo rc=$?')
check "B10 background ignores interrupts" "survived
rc=0" "$out"
out=$(run 20 '/bin/sleep 0.1 & kill -INT $$; echo alive')
check "B10b the shell's own SIGINT is back" "" "$out"
out=$(run 20 'trap "echo trapped" INT; /bin/sleep 0.1 & kill -INT $$; echo alive')
check "B10c a trap of the shell is back" "trapped
alive" "$out"
out=$(run 20 'trap "echo trapped" INT; /bin/sh -c "kill -INT \$\$; echo survived" & wait $!')
check "B10d the program does not run the trap" "survived" "$out"

# B10e: the program has the two signals ignored and nothing blocked.
out=$(run 20 '/bin/grep -E "^(SigBlk|SigIgn)" /proc/self/status & wait $!')
check "B10e signal mask and ignored signals" "SigIgn:	0000000000000006
SigBlk:	0000000000000000" "$(printf '%s\n' "$out" | sort -r)"

# B11: a command that cannot be spawned (a script without #!) still runs.
out=$(run 20 './noshebang & wait $!; echo rc=$?')
check "B11 script without #!" "script-ran
rc=0" "$out"

# B11b: a script without #! with noclobber: the redirection is opened once.
rm -f clobout
out=$(run 20 'set -C; ./noshebang > clobout & wait $!; echo "status=$?"; cat clobout')
check "B11b noclobber and a script without #!" "status=0
script-ran" "$out"

# B11c: descriptor 0 as a source is the /dev/null of the background command.
out=$(printf 'shell-input\n' | run 20 '/usr/bin/readlink /proc/self/fd/3 3<&0 & wait')
check "B11c 3<&0 is /dev/null" "/dev/null" "$out"

# B11d: a FIFO that waits for its other end does not stop the shell.
rm -f p out
mkfifo p
out=$(run 10 'cat < p > out &
echo hi > p
wait
cat out')
check "B11d FIFO redirection does not stop the shell" "hi" "$out"

# B11e: a FIFO (or any file that is not a program) named as the command does
# not stop the shell: the system refuses to run it, as it always did.
rm -f fifoexec
mkfifo fifoexec
chmod 755 fifoexec
out=$(run 10 './fifoexec & p=$!; echo after; wait $p; echo st=$?')
check "B11e FIFO as the command does not stop the shell" "after
st=126" "$(printf '%s\n' "$out" | grep -v 'Permission denied' | sort)"
check "B11e FIFO as the command is left to the spawn first" "1 1" "$(forks './fifoexec & wait')"
check "B11e FIFO as the command: one message" "1" "$(printf '%s\n' "$out" | grep -c 'Permission denied')"

# B11f: a program that can be run but not read (mode 0111) is spawned.
rm -f xonly
cp /bin/echo xonly
chmod 0111 xonly
if [ -r xonly ]; then
	echo "NOTE B11f: this user reads a mode 0111 file; skipped"
else
	check "B11f execute-only program is spawned" "0 1" "$(forks './xonly hi & wait')"
	check "B11f execute-only program runs" "hi" "$(run 10 './xonly hi & wait')"
fi

# B13: a program whose arguments do not fit (E2BIG) is reported, its job ends
# with 126, and the shell goes on.
out=$(run 20 'x=$(head -c 200000 /dev/zero | tr "\0" a); /bin/true "$x" & p=$!; wait $p; echo rc=$?; echo after')
check "B13 too long arguments: message" "1" "$(printf '%s\n' "$out" | grep -c 'Argument list too long')"
check "B13b too long arguments: status and shell go on" "rc=126
after" "$(printf '%s\n' "$out" | grep -v 'Argument list too long')"

# B14: a spawn that fails for lack of memory (ENOMEM, made by a preloaded
# stand-in for posix_spawn) is the same: reported, 126, and the shell goes on.
cat > enomem.c <<'EOT'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <string.h>

int
posix_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions,
	    const posix_spawnattr_t *attr, char *const argv[], char *const envp[])
{
	int (*real)(pid_t *, const char *, const posix_spawn_file_actions_t *,
		    const posix_spawnattr_t *, char *const[], char *const[]);
	size_t length = strlen(path);

	if (length >= 6 && strcmp(path + length - 6, "enomem") == 0)
		return ENOMEM;
	real = (int (*)(pid_t *, const char *, const posix_spawn_file_actions_t *,
			const posix_spawnattr_t *, char *const[], char *const[]))
	    dlsym(RTLD_NEXT, "posix_spawn");
	return real(pid, path, actions, attr, argv, envp);
}
EOT
cc -shared -fPIC -o enomem.so enomem.c -ldl || { echo "build failed: enomem.so"; exit 2; }
cp /bin/true enomem
out=$(LD_PRELOAD="$PWD/enomem.so" timeout 20 "$SH" -c './enomem & p=$!; wait $p; echo rc=$?; echo after' 2>&1)
check "B14 no memory to spawn: message" "1" "$(printf '%s\n' "$out" | grep -c 'Cannot allocate memory')"
check "B14b no memory to spawn: status and shell go on" "rc=126
after" "$(printf '%s\n' "$out" | grep -v 'Cannot allocate memory')"
out=$(LD_PRELOAD="$PWD/enomem.so" timeout 20 "$SH" -c '/bin/true & wait; ./enomem & wait; echo second' 2>&1 | grep -v 'Cannot allocate')
check "B14c a script goes on past it" "second" "$out"

# B12: job control on a terminal (a pseudo terminal).
out=$(timeout 60 "${PYTHON:-/usr/bin/python3}" -I "$ROOT/tests/sh-background-spawn-host-test.py" "$SH" 2>&1)
check "B12 job control on a terminal" "spawned-leads-group
not-foreground
jobs-lists-it
fg-brings-it
wait-status-4
stopped-reported
spawned-reader-stops
redirected-reader-stops
pipeline-reader-stops
group-reader-stops
builtin-reader-stops
reader-continues
own-input-ends
null-input-ends
null-pipeline-ends" "$out"

if [ "$failures" -eq 0 ]; then
	echo "sh-background-spawn-host-test: PASS"
	exit 0
fi
echo "sh-background-spawn-host-test: FAIL ($failures)"
exit 1
