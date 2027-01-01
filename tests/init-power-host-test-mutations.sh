#!/bin/sh
# Mutation check of tests/init-power-host-test.c.
#
#   sh tests/init-power-host-test-mutations.sh [WORKDIR]
#
# Each M mutation changes one thing in a copy of init's main.c; the test must
# run and FAIL for it.  Each G mutation takes one mock out of a copy of the
# test; the check of the objects must refuse it, and nothing is linked (the
# script is run with GATE_ONLY=1, so a check that does not work cannot run a
# program that would act on the host).  Prints `ID: KILLED` or `ID: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.  Nothing is removed: the copies stay under WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/init-power-mut}
survived=0
n=0
main_c=$ROOT/userland/base/init/main.c
test_c=$ROOT/tests/init-power-host-test.c

# copy_with ID SOURCE PERL-EXPRESSION: makes a changed copy; reports whether it changed.
copy_with() {
	mkdir -p "$WORK/$1" || exit 1
	cp "$2" "$WORK/$1/$(basename "$2")" || exit 1
	perl -0pi -e "$3" "$WORK/$1/$(basename "$2")" || exit 1
	! cmp -s "$2" "$WORK/$1/$(basename "$2")"
}

# verdict ID RESULT EXPECTED: the last line of the run must be the expected kind of failure.
verdict() {
	case $2 in
	$3) echo "$1: KILLED ($2)" ;;
	*) echo "$1: SURVIVED ($2)"; survived=$((survived + 1)) ;;
	esac
}

# mutate ID PERL-EXPRESSION: a change of main.c that the test must fail for.
mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$main_c" "$2"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && INIT_MAIN_C="$WORK/$1/main.c" sh tests/init-power-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL'
}

# gate_mutate ID PERL-EXPRESSION: a test that lost a mock must be refused before it is linked.
gate_mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$test_c" "$2"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && GATE_ONLY=1 TEST_C="$WORK/$1/init-power-host-test.c" sh tests/init-power-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL (gate*'
}

# M1: SIGUSR1 is not taken.
mutate M1 's/\t\(void\)sigaction\(SIGUSR1, &action, NULL\);\n//'
# M2: SIGUSR1 halts instead of powering off.
mutate M2 's/(else if \(number == SIGUSR1\)\n\t\taction_requested = )INIT_ACTION_POWEROFF;/$1INIT_ACTION_HALT;/'
# M3: SIGUSR1 is answered before the emergency's return, so it changes what init does then.
mutate M3 's/\n\telse if \(number == SIGUSR1\)\n\t\taction_requested = INIT_ACTION_POWEROFF;//; s/(\t\/\* Once the emergency began)/\tif (number == SIGUSR1)\n\t\taction_requested = INIT_ACTION_POWEROFF;\n\n$1/'
# M4: init writes the volumes out itself before it asks the kernel.
mutate M4 's/(\tstop_other_processes\(\);\n)/$1\tsync();\n/'
# M5: init syncs before every new try, whatever the last one met.
mutate M5 's/\t\tif \(system_descriptor < 0\)\n\t\t\tsync\(\);\n/\t\tsync();\n/'
# M6: init never syncs, even when the kernel cannot be asked.
mutate M6 's/if \(system_descriptor < 0\)\n\t\t\tsync\(\);/if (system_descriptor == -2)\n\t\t\tsync();/'
# M7: the sync for a device that did not open comes before the message, which loses the error.
mutate M7 's/\t\tif \(system_descriptor < 0\)\n\t\t\tsync\(\);\n\n// or die "no match\n"; s/(system_descriptor = open\("\/dev\/system", O_RDONLY\);\n)/$1\t\tif (system_descriptor < 0)\n\t\t\tsync();\n/ or die "no match\n"'
# M8: SA_RESTART is set on the signal action.
mutate M8 's/action\.sa_flags = 0;/action.sa_flags = SA_RESTART;/'
# M9: the press that wakes the machine turns the power off.
mutate M9 's/\t\tif \(power_button_sleeping\)/\t\tif (0)/'
# M10: its release after the sleep turns the power off.
mutate M10 's/\t\tif \(event\.time_ns < power_button_quiet_ns\)/\t\tif (0)/'
# M11: the button is passed over for longer after a sleep.
mutate M11 's/#define WAKE_QUIET_MS 2000U/#define WAKE_QUIET_MS 2001U/'
# M12: a sleep given up is not taken as ended.
mutate M12 's/(\t\/\* The other news is)/\tdiffers = strncmp(event->subject, "sleep.end", sizeof(event->subject));\n\tif (differs != 0)\n\t\treturn;\n\n$1/'
# M13: a lost end of a sleep leaves the button unheard.
mutate M13 's/\t\tif \(event\.class_bit == KERN_SYSTEM_EVENT_OVERFLOW\)\n\t\t\tpower_button_sleeping = 0;\n//'
# M14: what the desktop's answer leaves unread is init's later.
mutate M14 's/\tpressed = power_button_pressed\(\);\n\tif \(!pressed\)\n\t\treturn;\n//; s/(\tif \(shown\)\n\t\treturn;\n)/$1\tpressed = power_button_pressed();\n\tif (!pressed)\n\t\treturn;\n/'

# G1: kill reaches the real call.
gate_mutate G1 's/#define kill test_kill\n/#define kill(pid, number) ((void)test_kill, kill(pid, number))\n/'
# G2: open reaches the real call.
gate_mutate G2 's/#define open test_open\n/#define open(...) ((void)test_open, open(__VA_ARGS__))\n/'
# G3: a call that starts a shell, which has no mock at all.
gate_mutate G3 's/\z/\nFILE *probe_shell(void);\nFILE *probe_shell(void) { return popen("", "r"); }\n/'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
