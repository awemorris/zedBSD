#!/bin/sh
# Mutation check of tests/panic-state-host-test.c.
#
#   sh tests/panic-state-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/kern/panic.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/panic-state-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of panic.c and runs the test.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/tests"
	cp "$ROOT/src/kern/panic.c" "$WORK/$id/src/kern/panic.c"
	cp "$ROOT/tests/panic-state-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/panic.c"
	if cmp -s "$ROOT/src/kern/panic.c" "$WORK/$id/src/kern/panic.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! clang -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/panic-state-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run.log"))"
	fi
}

# M1: a CPU that entered as a non-owner before records again.
mutate M1 's/if \(panic_bit_set\(panic_entered_bits, hal_cpu_current\(\)\) != 0U\)/if (0)/'
# M2: a stopped CPU outside the asked mask is counted.
mutate M2 's/if \(cpu == self \|\| !hal_cpu_mask_test\(asked, cpu\)\)/if (cpu == self)/'
# M3: the wait for the others never ends early.
mutate M3 's/panic_stopped_count\(&asked, self\) < others\)/1)/'
# M4: the wait for the others is skipped.
mutate M4 's/counted = kern_rtc_read_counter\(&start, &frequency\) && frequency != 0U;/counted = 0;/'
# M5: the caller is printed before the record.
mutate M5 's/\tif \(reboot && !handed\)\n\t\tpanic_puts\(record\);\n//; s/(\tpanic_puts\(caller\);\n)/$1\tif (reboot && !handed)\n\t\tpanic_puts(record);\n/'
# M6: the nested halt stops only this CPU, through the printing path.
mutate M6 's/\t\thal_cpu_panic_all\(\);\n\t\}\n\n\t\/\* The stop or the wait/\t\tpanic_halt_here();\n\t}\n\n\t\/* The stop or the wait/'
# M7: a nested entry at the stop stage goes on instead of resetting.
mutate M7 's/case KERN_PANIC_STAGE_STOP:\n\tcase KERN_PANIC_STAGE_WAIT:/case KERN_PANIC_STAGE_WAIT:/'
# M8: the stage goes back to REPORT before the wait.
mutate M8 's/(\tpanic_stage = KERN_PANIC_STAGE_WAIT;\n)/$1\tpanic_stage = KERN_PANIC_STAGE_REPORT;\n/'
# M9: a fault test that does not fault panics with the test's own text.
mutate M9 's/panic\.test=fault: the load did not fault/test panic requested by panic.test=/'
# M10: a missing counter is not said at start up.
mutate M10 's/else if \(!panic_counter_runs\(\)\)/else if (0)/'
# M11: a reboot policy does not look for the counter.
mutate M11 's/return panic_counter_runs\(\);\n\}/return 1;\n}/'
# M12: the countdown is not printed.
mutate M12 's/\t\t\tif \(left != shown\) \{/\t\t\tif (0) {/'
# M13: a CPU that parks is not marked.
mutate M13 's/\(void\)panic_bit_set\(panic_parked_bits, hal_cpu_current\(\)\);\n\thal_cpu_park/hal_cpu_park/'
# M14: the owner parks on a stop request.
mutate M14 's/if \(atomic_raw_load_acquire\(&panic_owner\) == \(unsigned\)hal_cpu_current\(\) \+ 1U\)\n\t\treturn;/;/'
# M15: kernel_fatal_handler() does not check for an unset policy.
mutate M15 's/\tif \(panic_policy\.action == KERN_PANIC_ACTION_UNSET\)\n\t\thal_cpu_park\(\);\n//'
# M16: the handler always keeps the stop's line in the ring.
mutate M16 's/if \(owner != PANIC_ENTRY_TAKEN_BACK && kern_log_console_current\(\) == NULL\)\n\t\tkern_log_record_fatal\(record\);/kern_log_record_fatal(record);/'
# M17: the handler never keeps the stop's line in the ring.
mutate M17 's/if \(owner != PANIC_ENTRY_TAKEN_BACK && kern_log_console_current\(\) == NULL\)\n\t\tkern_log_record_fatal\(record\);/(void)record;/'
# M18: the handler does not show the console the first time.
mutate M18 's/\tkern_text_reveal_fatal\(\);\n(\n\t\/\* From here the HAL.s characters[^\n]*\n\tkern_text_fatal_draw_begin\(\);\n\n\t\/\* A screen that missed)/$1/'
# M19: the handler draws the ring again even when the boot was loud and nothing was skipped.
mutate M19 's/\(was_quiet \|\| kern_text_try_dropped\(\) \|\| kern_log_debug_hidden\(\)\) && kern_log_console_current\(\) != NULL/kern_log_console_current() != NULL/'
# M20: the handler reads whether the boot was quiet after showing the console.
mutate M20 's/\twas_quiet = kern_log_quiet\(\);\n\n(.*?)\tkern_text_reveal_fatal\(\);\n/$1\tkern_text_reveal_fatal();\n\twas_quiet = kern_log_quiet();\n/s'
# M21: the handler does not mark the stop request.
mutate M21 's/\tatomic_raw_store_release\(&panic_stop_request, 1U\);\n\n\t\/\* Resets after the wait when the policy and the platform allow it; the HAL/\n\t\/* Resets after the wait when the policy and the platform allow it; the HAL/'
# M22: the handler asks the other CPUs to stop although the HAL did.
mutate M22 's/\t\tpanic_finish_stopped\(\);\n\n\t\/\* Otherwise this CPU/\t\tpanic_finish();\n\n\t\/* Otherwise this CPU/'
# M23: the handler resets instead of parking when the machine stays stopped.
mutate M23 's/\t\/\* Otherwise this CPU stays stopped too\. \*\/\n\tpanic_stage = KERN_PANIC_STAGE_HALTING;\n\thal_cpu_park\(\);/\tpanic_reset_now();/'
# M24: a CPU that is not the owner goes on to show the console.
mutate M24 's/\tif \(!owner\)\n\t\tpanic_takeover\(record\);\n\n\t\/\* Reads whether/\n\t\/* Reads whether/'
# M25: the second showing before the countdown is left out.
mutate M25 's/(for a CPU that opened its interrupts after the first showing\. \*\/\n)\tif \(panic_quiet == 0U\)\n\t\tkern_text_reveal_fatal\(\);\n/$1/'
# M26: a stop without a site is not named.
mutate M26 's/(kernel_fatal_handler\(.*?)site = "\?";/$1site = "";/s'
# M27: a stop without a message is not named.
mutate M27 's/(kernel_fatal_handler\(.*?)reason = "unknown";/$1reason = "";/s'
# M28: the handler's reboot does not wait.
mutate M28 's/(for a CPU that opened its interrupts after the first showing\. \*\/\n.*?)\tpanic_wait\(\);\n/$1/s'
# M29: the handler draws the ring again before a console was published.
mutate M29 's/\(was_quiet \|\| kern_text_try_dropped\(\) \|\| kern_log_debug_hidden\(\)\) && kern_log_console_current\(\) != NULL/(was_quiet || kern_text_try_dropped())/'
# M30: a CPU that took over does not wait the slack.
mutate M30 's/#define PANIC_TAKEOVER_SLACK_SECONDS 5U/#define PANIC_TAKEOVER_SLACK_SECONDS 0U/'
# M31: a CPU that took over resets without waiting.
mutate M31 's/\tif \(!panic_takeover_wait\(seconds\)\)\n\t\tpanic_park_self\(\);\n/\t(void)seconds;\n/'
# M32: a CPU that took over resets although the policy halts.
mutate M32 's/(panic_takeover\(\n\tconst char \*record\)\n\{\n\tuint32_t seconds;\n.*?)\tif \(!panic_can_reboot\(\)\)\n\t\tpanic_park_self\(\);\n/$1/s'
# M33: a CPU that took over resets when the counter stops answering during the wait.
mutate M33 's/\tif \(!panic_takeover_wait\(seconds\)\)\n\t\tpanic_park_self\(\);\n/\t(void)panic_takeover_wait(seconds);\n/'
# M34: the takeover writes the owner's stage.
mutate M34 's/(panic_takeover_reset\(void\)\n\{\n)/$1\tpanic_stage = KERN_PANIC_STAGE_RESET;\n/'
# M35: the takeover does not leave its lines on the screen for a while.
mutate M35 's/\t\t\(void\)panic_takeover_wait\(PANIC_TAKEOVER_SHOW_SECONDS\);\n//'
# M36: the takeover does not show the console.
mutate M36 's/\t\tkern_text_reveal_fatal\(\);\n\t\tpanic_puts\(record\);\n\t\tpanic_puts\("panic: the CPU/\t\tpanic_puts(record);\n\t\tpanic_puts("panic: the CPU/'
# M37: the takeover does not draw its own line.
mutate M37 's/\t\tpanic_puts\(record\);\n\t\tpanic_puts\("panic: the CPU/\t\tpanic_puts("panic: the CPU/'
# M38: the takeover draws its lines in the other order.
mutate M38 's/\t\tpanic_puts\(record\);\n(\t\tpanic_puts\("panic: the CPU[^\n]*\n)/$1\t\tpanic_puts(record);\n/'
# M39: the takeover draws although the owner's report had gone wrong.
mutate M39 's/\tif \(panic_quiet == 0U\) \{\n\t\tkern_text_reveal_fatal\(\);\n\t\tpanic_puts\(record\);/\tif (1) {\n\t\tkern_text_reveal_fatal();\n\t\tpanic_puts(record);/'
# M40: the takeover parks when the counter fails while its lines are shown.
mutate M40 's/\t\t\(void\)panic_takeover_wait\(PANIC_TAKEOVER_SHOW_SECONDS\);/\t\tif (!panic_takeover_wait(PANIC_TAKEOVER_SHOW_SECONDS))\n\t\t\tpanic_park_self();/'
# M41: the handler does not look for the takeover's mark first.
mutate M41 's/\tif \(takeover != 0U && takeover == \(unsigned\)hal_cpu_current\(\) \+ 1U\)\n\t\tpanic_takeover_reset\(\);\n//'
# M42: the mark is set after the lines are drawn.
mutate M42 's/(\tatomic_raw_store_release\(&panic_takeover_cpu, \(unsigned\)hal_cpu_current\(\) \+ 1U\);\n)//; s/(\t\t\(void\)panic_takeover_wait\(PANIC_TAKEOVER_SHOW_SECONDS\);\n\t\}\n)/$1\tatomic_raw_store_release(&panic_takeover_cpu, (unsigned)hal_cpu_current() + 1U);\n/'
# M43: the handler resets on any mark, not only its own CPU's.
mutate M43 's/takeover != 0U && takeover == \(unsigned\)hal_cpu_current\(\) \+ 1U/takeover != 0U/'
# M44: the mark is not set when the owner's report had gone wrong.
mutate M44 's/(\tatomic_raw_store_release\(&panic_takeover_cpu, \(unsigned\)hal_cpu_current\(\) \+ 1U\);\n)(.*?\tif \(panic_quiet == 0U\) \{\n)/$2$1/s'
# M45: the hal test goes through KERN_FATAL() instead of calling the HAL.
mutate M45 's/\thal_fatal\(__FILE__, __LINE__, "test panic requested by panic.test=,hal"\);/\tKERN_FATAL("test panic requested by panic.test=,hal");/'
# M46: the hal test's message is the fatal test's.
mutate M46 's/"test panic requested by panic.test=,hal"\);/"test panic requested by panic.test="\);/'
# M47: every kind of test calls the HAL directly.
mutate M47 's/if \(panic_policy.test_kind == KERN_PANIC_TEST_HAL\) \{/if (panic_policy.test_kind != KERN_PANIC_TEST_FAULT) {/'
# M48: kern_panic_started() always says no.
mutate M48 's/return atomic_raw_load_acquire\(&panic_owner\) != 0U;/return 0;/'

# M49: the handler draws again only for a quiet boot, not for a skipped character.
mutate M49 's/\(was_quiet \|\| kern_text_try_dropped\(\) \|\| kern_log_debug_hidden\(\)\)/was_quiet/'
# M50: the handler draws again only for a skipped character, not for a quiet boot.
mutate M50 's/\(was_quiet \|\| kern_text_try_dropped\(\) \|\| kern_log_debug_hidden\(\)\)/kern_text_try_dropped()/'
# M52: the handler asks for fifteen lines.
mutate M52 's/kern_log_replay_fatal\(panic_putc, PANIC_REPLAY_LINES/kern_log_replay_fatal(panic_putc, PANIC_REPLAY_LINES - 1U/'
# M53: the handler asks for fewer bytes.
mutate M53 's/PANIC_REPLAY_BYTES\);/PANIC_REPLAY_BYTES - 1U);/'
# M54: the handler draws the ring again with a routine that is not the panic path's.
mutate M54 's/kern_log_replay_fatal\(panic_putc,/kern_log_replay_fatal(NULL,/'
# M55: the handler begins the fatal drawing after the ring is drawn again.
mutate M55 's/(\tkern_text_fatal_draw_begin\(\);\n)(\n\t\/\* A screen that missed[^\n]*\n[^\n]*\n[^\n]*\n)/$2$1/'
# M56: the handler does not begin the fatal drawing.
mutate M56 's/\tkern_text_fatal_draw_begin\(\);\n(\n\t\/\* A screen that missed)/$1/'
# M57: kern_fatal does not begin the fatal drawing.
mutate M57 's/\tkern_text_fatal_draw_begin\(\);\n(\n\t\/\*\n\t \* Before a console is published only the HAL)/$1/'
# M58: kern_panic_fault does not begin the fatal drawing.
mutate M58 's/\tkern_text_fatal_draw_begin\(\);\n(\n\t\/\* Resets after the wait when the policy and the platform allow it\. \*\/\n\tif \(panic_can_reboot\(\)\) \{\n\t\t\/\*\n\t\t \* Before a console is published the HAL prints)/$1/'
# M59: the handler begins the fatal drawing before the console is shown.
mutate M59 's/(\tkern_text_reveal_fatal\(\);\n)(\n[^\n]*\n)(\tkern_text_fatal_draw_begin\(\);\n)(\n\t\/\* A screen that missed)/$3$2$1$4/'
# M60: kern_fatal begins the fatal drawing before the console is shown.
mutate M60 's/(\tkern_text_reveal_fatal\(\);\n)(\n[^\n]*\n)(\tkern_text_fatal_draw_begin\(\);\n)(\n\t\/\*\n\t \* Before a console is published only the HAL)/$3$2$1$4/'
# M61: kern_fatal begins the fatal drawing after the HAL's stop is left to (the halt policy).
mutate M61 's/\tkern_text_fatal_draw_begin\(\);\n(\n\t\/\*\n\t \* Before a console is published only the HAL)/$1/; s/(\tpanic_stop_others\(\);\n)(\thal_fatal\(file, line, message\);)/$1\tkern_text_fatal_draw_begin();\n$2/'

# M62: kern_fatal never hands a reset to the HAL before a console is published.
mutate M62 's/handed = reboot && kern_log_console_current\(\) == NULL;/handed = 0;/'
# M63: kern_fatal hands a reset to the HAL although a console is published.
mutate M63 's/handed = reboot && kern_log_console_current\(\) == NULL;/handed = reboot;/'
# M64: kern_fatal prints the record although the HAL prints it.
mutate M64 's/if \(reboot && !handed\)/if (reboot)/'
# M65: the HAL's entry of a handed stop is taken as a report gone wrong.
mutate M65 's/\t\tif \(hal_stop\) \{/\t\tif (0) {/'
# M66: the take-back leaves the stage at HANDED.
mutate M66 's/\t\t\tpanic_stage = KERN_PANIC_STAGE_STOP;\n\t\t\treturn PANIC_ENTRY_TAKEN_BACK;/\t\t\treturn PANIC_ENTRY_TAKEN_BACK;/'
# M67: any entry at the HANDED stage is taken back, not only the HAL's.
mutate M67 's/\t\tstep = KERN_PANIC_REENTRY_CONTINUE_QUIET;\n\t\}/\t\tpanic_stage = KERN_PANIC_STAGE_STOP;\n\t\treturn PANIC_ENTRY_TAKEN_BACK;\n\t}/'
# M68: kern_panic_fault resets by itself before a console is published.
mutate M68 's/\t\tif \(kern_log_console_current\(\) == NULL\) \{\n\t\t\tpanic_stage = KERN_PANIC_STAGE_HANDED;\n\t\t\treturn;\n\t\t\}\n//'
# M69: the handler records a stop that was handed back.
mutate M69 's/owner != PANIC_ENTRY_TAKEN_BACK && kern_log_console_current/kern_log_console_current/'
# M70: the HANDED stage has no step of its own.
mutate M70 's/\tcase KERN_PANIC_STAGE_HANDED:\n\t\treturn KERN_PANIC_REENTRY_TAKE_BACK;\n//'

# M71: diagnostics kept off the screen do not draw the ring's last lines again.
mutate M71 's/ \|\| kern_log_debug_hidden\(\)//'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
