#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The test of the secret question of ssh (ssh_client_ask), built for the
# host with the sanitizers: a small job-control shell on a pseudo terminal
# runs test-ask, stops it, continues it in the foreground or the
# background, and sees that the terminal echoes again once it is done.
#
# usage: sh run-ask.sh OUT
#
# CC names the compiler (default cc).  Last line: run-ask: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-ask.sh OUT"
	exit 2
fi
mkdir -p "$1" || exit 1
out=$(cd "$1" && pwd -P)
work=$(mktemp -d "$out/run.XXXXXX") || exit 1
export TMPDIR="$work"

flags="-std=c89 -O1 -g -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

if ! timeout 300 $compiler $flags -I"$ssh_dir" -o "$work/test-ask" "$script_dir/test-ask.c" \
    "$ssh_dir/ssh-client-file.c" "$ssh_dir/ssh-buf.c" "$ssh_dir/ssh-common.c" "$script_dir/stubs.c" -lcrypto > "$work/build.log" 2>&1; then
	head -30 "$work/build.log"
	echo "run-ask: FAIL (building test-ask)"
	exit 1
fi

cat > "$work/shell.py" <<'EOF2'
import os, pty, select, signal, sys, termios, time

program = sys.argv[1]
checks = 0
failures = 0


def check(name, ok):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print("FAIL:", name)


def echo_on():
    return (termios.tcgetattr(0)[3] & termios.ECHO) != 0


def set_modes(on):
    modes = termios.tcgetattr(0)
    if on:
        modes[3] |= termios.ECHO | termios.ICANON
    else:
        modes[3] &= ~(termios.ECHO | termios.ICANON)
    termios.tcsetattr(0, termios.TCSANOW, modes)


def say(text):
    os.write(1, ("\n@" + text + "@\n").encode())


# The shell on the terminal: runs test-ask as a job, and on each stop does
# what the scenario says.
def shell(scenario):
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    child = os.fork()
    if child == 0:
        os.setpgid(0, 0)
        os.tcsetpgrp(0, os.getpid())
        signal.signal(signal.SIGTTOU, signal.SIG_DFL)
        os.execv(program, [program])
    try:
        os.setpgid(child, child)
    except OSError:
        pass
    say("child %d" % child)
    stops = 0
    while True:
        waited, status = os.waitpid(child, os.WUNTRACED)
        if os.WIFEXITED(status) or os.WIFSIGNALED(status):
            break
        os.tcsetpgrp(0, os.getpgrp())
        stops += 1
        say("stopped %d echo %d" % (stops, echo_on()))
        if stops > 8:
            os.kill(child, signal.SIGKILL)
            continue
        if stops == 1 and scenario == "stop-bg":
            # Continued in the background with the terminal left as it was.
            os.killpg(child, signal.SIGCONT)
            continue
        if stops == 1 and scenario == "suspend-bg":
            # The shell edits its own line while the job runs behind it.
            set_modes(False)
            os.killpg(child, signal.SIGCONT)
            time.sleep(0.5)
            continue
        if scenario == "suspend-bg":
            set_modes(True)
        os.tcsetpgrp(0, child)
        os.killpg(child, signal.SIGCONT)
        say("foreground %d" % stops)
    os.tcsetpgrp(0, os.getpgrp())
    say("exit %d echo %d" % (os.waitstatus_to_exitcode(status), echo_on()))
    time.sleep(0.2)


def run(scenario):
    pid, fd = pty.fork()
    if pid == 0:
        shell(scenario)
        os._exit(0)
    seen = b""

    def until(pattern, start=0, limit=10.0):
        nonlocal seen
        end = time.time() + limit
        while seen.find(pattern, start) < 0:
            left = end - time.time()
            if left <= 0:
                return -1
            ready = select.select([fd], [], [], left)[0]
            if not ready:
                return -1
            try:
                data = os.read(fd, 4096)
            except OSError:
                return -1
            if not data:
                return -1
            seen += data
        return seen.find(pattern, start) + len(pattern)

    check(scenario + ": asked", until(b"Password: ") >= 0)
    time.sleep(0.3)
    begin = seen.find(b"@child ")
    child = int(seen[begin + 7:seen.find(b"@", begin + 7)])
    if scenario == "stop-bg":
        os.kill(child, signal.SIGSTOP)
    else:
        os.write(fd, b"\x1a")
    at = until(b"@stopped 1 ")
    check(scenario + ": stopped", at >= 0)
    at = until(b"@foreground ", at if at >= 0 else 0)
    check(scenario + ": continued in the foreground", at >= 0)
    # A job may stop once more for each job control signal it got.
    while True:
        later = until(b"@foreground ", at if at >= 0 else 0, 1.5)
        if later < 0:
            break
        at = later
    time.sleep(0.3)
    os.write(fd, b"secret\n")
    check(scenario + ": answered", until(b"answer: secret") >= 0)
    at = until(b"@exit ")
    check(scenario + ": ended", at >= 0)
    until(b"@", at if at >= 0 else 0)
    check(scenario + ": echo is back", b"@exit 0 echo 1@" in seen)
    check(scenario + ": the answer was not echoed", b"\nsecret" not in seen.replace(b"answer: secret", b""))
    if failures:
        print(scenario, "saw:", seen)
    try:
        os.kill(pid, signal.SIGKILL)
    except OSError:
        pass
    os.waitpid(pid, 0)
    os.close(fd)


for scenario in ("suspend-fg", "suspend-bg", "stop-bg"):
    run(scenario)
print("checks: %d, failures: %d" % (checks, failures))
sys.exit(1 if failures else 0)
EOF2

if timeout 120 /usr/bin/python3 -I "$work/shell.py" "$work/test-ask"; then
	echo "run-ask: PASS"
	exit 0
fi
echo "run-ask: FAIL"
exit 1
