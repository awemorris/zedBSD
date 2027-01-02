#!/bin/sh
# Mutation check of tests/init-start-host-test.c.
#
#   sh tests/init-start-host-test-mutations.sh [WORKDIR]
#
# Each M mutation changes one thing in a copy of init's main.c; the test must
# run and FAIL for it.  Each G mutation takes one mock out of a copy of the
# test; the check of the objects must refuse it, and nothing is linked (the
# script is run with GATE_ONLY=1).  Prints `ID: KILLED` or `ID: SURVIVED` and
# a last line with the count; exits 1 if any mutation survived, did not apply
# or did not build.  Nothing is removed: the copies stay under WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/init-start-mut}
survived=0
n=0
main_c=$ROOT/userland/base/init/main.c
test_c=$ROOT/tests/init-start-host-test.c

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
	result=$(cd "$ROOT" && INIT_MAIN_C="$WORK/$1/main.c" sh tests/init-start-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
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
	result=$(cd "$ROOT" && GATE_ONLY=1 TEST_C="$WORK/$1/init-start-host-test.c" sh tests/init-start-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL (gate*'
}

# M1: the readiness wait does not see the request.
mutate M1 's/(ends the wait\. \*\/\n\t\tif \()action_requested != 0/${1}0/'
# M2: the readiness wait does not serve the control socket.
mutate M2 's/\t\tserve_while_waiting\(\);\n(\t\tusleep)/$1/'
# M3: a service given up for the request is ended and failed as one that broke.
mutate M3 's/error_local1 != ECANCELED/1/'
# M4: a request ends the wait before the record that is there is read.
mutate M4 's/(\tfor \(;;\) \{\n)(\t\t\/\* Continue until the operation reaches a terminal state\. \*\/\n\t\tfor \(;;\) \{\n\t\t\tcount = read)/$1\t\tif (action_requested != 0) {\n\t\t\terrno = ECANCELED;\n\t\t\treturn -1;\n\t\t}\n$2/'
# M5: a service is started after the request.
mutate M5 's/(nothing starts any more\. \*\/\n\tif \()action_requested != 0/${1}0/'
# M6: a service that ended after the request is given its pause.
mutate M6 's|if \(action_requested == 0 &&\n\t    |if (|; s|pause_left > 0 && action_requested == 0|pause_left > 0|'
# M7: a request in the pause before a restart is not answered.
mutate M7 's|(\t\t\tsleep\(1\);\n)\t\t\tserve_while_waiting\(\);\n|$1|'
# M8: the service that another stood in for is let go after the request.
mutate M8 's/services_stopping \|\| action_requested != 0/services_stopping/'
# M9: nothing is started again at all.
mutate M9 's/if \(action_requested == 0 &&/if (0 \&\&/'
# M10: a start that comes during the readiness wait is carried out at once, not held.
mutate M10 's/case ZSV1_COMMAND_RELOAD:\n\t\t\tdispatch_request/case ZSV1_COMMAND_RELOAD:\n\t\tcase ZSV1_COMMAND_START:\n\t\t\tdispatch_request/'
# M11: the end of a service that was never ready has no deadline.
mutate M11 's/if \(milliseconds != 0\) \{/if (0) {/'
# M12: a service that ignores SIGTERM is not killed.
mutate M12 's/\t\t\(void\)kill\(service->pid, SIGKILL\);\n(\t\twaited = wait_for_child)/$1/'
# M13: the grace period is 100 ms.
mutate M13 's/waited = wait_for_child\(service->pid, &status, stop_grace_ms\(\)\);/waited = wait_for_child(service->pid, &status, 100);/g'
# M14: a system action that ends the wait also forgets the process.
mutate M14 's/if \(waited == 1\)\n\t\treturn;\n/if (waited == 1) {\n\t\tservice->pid = 0;\n\t\treturn;\n\t}\n/'
# M15: the service is ended with the stop of a running one.
mutate M15 's/(\tint waited;\n\n)(\t\/\* Asks the service to stop; one that is already gone)/$1\t(void)stop_service(service);\n\tif (1)\n\t\treturn;\n\n$2/'
# M16: a oneshot is given five seconds.
mutate M16 's/waited = wait_for_child\(child, &status, 0\);/waited = wait_for_child(child, &status, 5000);/'
# M17: a restart that comes during the wait is carried out at once.
mutate M17 's/case ZSV1_COMMAND_RELOAD:\n\t\t\tdispatch_request/case ZSV1_COMMAND_RELOAD:\n\t\tcase ZSV1_COMMAND_RESTART:\n\t\t\tdispatch_request/'
# M18: a stop that comes during the wait is carried out at once.
mutate M18 's/case ZSV1_COMMAND_RELOAD:\n\t\t\tdispatch_request/case ZSV1_COMMAND_RELOAD:\n\t\tcase ZSV1_COMMAND_STOP:\n\t\t\tdispatch_request/'
# M19: one request more than the room is held.
mutate M19 's/deferred_count < DEFERRED_MAX/deferred_count <= DEFERRED_MAX/'
# M20: connections are taken after a system action was asked for.
mutate M20 's/(\t\tif \()action_requested != 0(\)\n\t\t\treturn;\n\n\t\t\/\* Takes the next connection)/${1}0$2/'
# M21: the wait for a process does not see the request.
mutate M21 's/(ends the wait: the action stops the service\. \*\/\n\t\tif \()action_requested != 0/${1}0/'
# M22: the wait for a process does not serve the control socket.
mutate M22 's/(\/\* Answers the requests that came\. \*\/\n\t\t)serve_while_waiting\(\);\n/$1\n/'
# M23: a process that does not exit after SIGKILL stays on record.
mutate M23 's/(did not exit after SIGKILL; leaving it\\n",\n\t\t\tservice->name, \(long\)service->pid\);\n)(\t\}\n)/$1\t\treturn;\n$2/'
# M24: a failed wait for a process counts as a system action.
mutate M24 's/(if \(reaped < 0 && errno != EINTR\)\n\t\t\treturn )-1;/${1}1;/'
# M25: an end collected by the wait of a stop is not left to be decided.
mutate M25 's/services\[index\]\.end_undecided = 1;/services[index].end_undecided = 0;/'
# M26: a stop does not settle an earlier end.
mutate M26 's/(the service stays down\. \*\/\n\t)service->end_undecided = 0;/$1/'
# M27: only the stop of a service that has a process settles it.
mutate M27 's/(the service stays down\. \*\/\n\t)service->end_undecided = 0;/$1if (service->pid > 0)\n\t\tservice->end_undecided = 0;/'
# M28: a start does not settle an earlier end.
mutate M28 's/(A start settles an end that was still to be decided\. \*\/\n\t)service->end_undecided = 0;/$1/'
# M29: an end is decided for a service that has a process again.
mutate M29 's/if \(service->pid != 0\)\n\t\t\tcontinue;\n\t\tsettle_ended_service/if (0)\n\t\t\tcontinue;\n\t\tsettle_ended_service/'
# M30: the service is started again inside the wait of the stop.
mutate M30 's/(services\[index\]\.end_success = success;\n)/$1\t\tsettle_ended_service(&services[index], success);\n/'
# M31: the ends left by a stop are never decided.
mutate M31 's/settle_ended_service\(service, service->end_success\);/(void)0;/'
# M32: a service that comes up is not counted.
mutate M32 's/service->starts\+\+;//'
# M33: the count at the time of a held request is not kept.
mutate M33 's/\.starts = service_starts\(request\.service\);/.starts = service_starts(request.service) * 0U;/'
# M34: a held start of a service that no longer runs is answered as started.
mutate M34 's/if \(service->state != SERVICE_RUNNING\)\n\t\treturn 0;/if (0)\n\t\treturn 0;/'
# M35: a held start is answered as started after a system action was asked for.
mutate M35 's/(every start is refused\. \*\/\n\tif \()action_requested != 0/${1}0/'
# M36: a held stop is answered as a start that is done.
mutate M36 's/if \(deferred->request\.command != ZSV1_COMMAND_START\)/if (0)/'
# M37: the service is counted when its process is made, not when it comes up.
mutate M37 's/service->starts\+\+;//; s/(service->started_once = 1;\n)/$1\tservice->starts++;\n/'
# M38: the desktop's wait collects the ended services only after it looked for the desktop.
mutate M38 's/(decides what a stop.s wait left to decide\. \*\/\n\t\t)reap_children\(\);/$1/; s/(\/\* Answers a request or waits a little\. \*\/\n\t\t)serve_one_request/$1reap_children();\n\t\tserve_one_request/'
# M39: an end collected by a stop's wait always counts as a success.
mutate M39 's/services\[index\]\.end_success = success;/services[index].end_success = success || 1;/'
# M40: an end collected by a stop's wait never counts as a success.
mutate M40 's/services\[index\]\.end_success = success;/services[index].end_success = success && 0;/'
# M41: an end that was decided stays to be decided.
mutate M41 's/(if \(!service->end_undecided\)\n\t\t\tcontinue;\n\t\t)service->end_undecided = 0;\n/$1/'
# M42: the desktop's wait collects the ended services only after it looked for the mark.
mutate M42 's/(decides what a stop.s wait left to decide\. \*\/\n\t\t)reap_children\(\);/$1/; s/(\t\trunning = desktop_running\(\);\n)/\t\treap_children();\n$1/'
# M43: the long runs do not start the count of the quick ends anew.
mutate M43 's|service->failures = 0;|service->failures += 0;|'
# M44: a respawn service is given up like a daemon.
mutate M44 's/service->type != SERVICE_RESPAWN \|\| service->unrunnable/1/'
# M45: a program that cannot be run is started for ever.
mutate M45 's/ \|\| service->unrunnable\)/)/'
# M46: a daemon that keeps ending is never given up.
mutate M46 's/service->failures >= SERVICE_QUICK_ENDS_MAX/0/'
# M47: every end with 127 counts as a program that cannot be run.
mutate M47 's/ &&\n\t    lived < SERVICE_UNRUNNABLE_MS//'
# M48: the longer pause goes on after a system action was asked for.
mutate M48 's/pause_left > 0 && action_requested == 0/pause_left > 0/'
# M49: a service keeps the console as its standard output.
mutate M49 's/\t\tdiscard_standard_output\(\);\n//; s/static void\ndiscard_standard/static __attribute__((unused)) void\ndiscard_standard/'
# M50: the standard error goes with the standard output.
mutate M50 's/\(void\)dup2\(descriptor, STDOUT_FILENO\);/(void)dup2(descriptor, STDOUT_FILENO);\n\t(void)dup2(descriptor, STDERR_FILENO);/'
# M51: a system without the null device does not start its services.
mutate M51 's/(descriptor = open\("\/dev\/null", O_WRONLY\);\n\tif \(descriptor < 0\)\n\t\t)return;/$1_exit(126);/'

# G1: kill reaches the real call.
gate_mutate G1 's/#define kill test_kill\n/#define kill(pid, number) ((void)test_kill, kill(pid, number))\n/'
# G2: fork reaches the real call.
gate_mutate G2 's/#define fork test_fork\n/#define fork() ((void)test_fork, fork())\n/'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
