#!/bin/sh
# Mutation check of tests/kern-irq-depth-host-test.c.
#
#   sh tests/kern-irq-depth-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of the kernel sources the
# test covers; tests/kern-irq-depth-host-test.sh must FAIL for it (in at
# least one of its builds or form checks).  Prints `Mn: KILLED` or
# `Mn: SURVIVED`; exits 1 if any mutation survived, did not apply or did not
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/kern-irq-depth-mut}
FILES="src/kern/dev/irq.c src/kern/clock.c src/kern/sched/sched.c tests/kern-irq-depth-host-test.c"
mkdir -p "$WORK"
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the test.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	tree=$WORK/$id/tree
	mkdir -p "$tree"
	for f in $FILES; do
		mkdir -p "$tree/$(dirname "$f")"
		cp "$ROOT/$f" "$tree/$f"
	done
	perl -0pi -e "$expr" "$tree/$file"
	if cmp -s "$ROOT/$file" "$tree/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	TREE=$tree CCS=${CCS:-clang} sh "$ROOT/tests/kern-irq-depth-host-test.sh" "$WORK/$id/run" >"$WORK/$id/log" 2>&1
	if grep -q "BUILD FAILED\|NOT FOUND" "$WORK/$id/log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif grep -q ": FAIL" "$WORK/$id/log"; then
		echo "$id: KILLED ($(grep -c ': FAIL' "$WORK/$id/log") checks failed)"
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi
}

# M1: the trampoline does not take the depth out.
mutate M1 src/kern/dev/irq.c 's/(\t\thal_irq_send_eoi\(acknowledge\);\n\n\t\/\* Counts the handler out\. \*\/\n)\tkern_irq_exit\(\);/$1/'
# M2: the timer entry counts the depth out after the switch, not before.
mutate M2 src/kern/clock.c 's/\tkern_irq_exit\(\);\n\tsched_switch_act\(action\);\n\}\n\n\/\*\n \* Chooses/\tsched_switch_act(action);\n\tkern_irq_exit();\n}\n\n\/*\n * Chooses/'
# M3: the notification entry counts the depth out after the switch.
mutate M3 src/kern/clock.c 's/\tkern_irq_exit\(\);\n\tsched_switch_act\(action\);\n\}\n\n\/\*\n \* Proves/\tsched_switch_act(action);\n\tkern_irq_exit();\n}\n\n\/*\n * Proves/'
# M4..M7: one of the four entries does not put a switch off.
mutate M4 src/kern/sched/sched.c 's/\tif \(sched_switch_deferred\(cpu, SCHED_DEFER_YIELD\)\) \{/\tif (0) {/'
mutate M5 src/kern/sched/sched.c 's/\tif \(sched_switch_deferred\(cpu, SCHED_DEFER_PREEMPT\)\) \{/\tif (0) {/'
mutate M6 src/kern/sched/sched.c 's/(\/\* Inside an interrupt the move waits; the next tick decides it again\. \*\/\n)\tif \(sched_switch_deferred\(cpu, SCHED_DEFER_MOVE\)\) \{(\n\t\tspin_unlock\(&cpu->lock\);\n\t\tif \(enabled\)\n\t\t\thal_irq_enable\(\);\n\t\treturn 0;)/$1\tif (0) {$2/'
mutate M7 src/kern/sched/sched.c 's/(\/\* Inside an interrupt the move waits; the next tick decides it again\. \*\/\n)\tif \(sched_switch_deferred\(cpu, SCHED_DEFER_MOVE\)\) \{(\n\t\tspin_unlock\(&cpu->lock\);\n\t\tif \(enabled\)\n\t\t\thal_irq_enable\(\);\n\t\treturn;)/$1\tif (0) {$2/'
# M8: the self-repair does not take the depth off the CPU.
mutate M8 src/kern/dev/irq.c 's/\tatomic_raw_store_relaxed\(&irq_depth\[cpu\], 0U\);\n//'
# M9: the depth is not given back where the thread runs again.
mutate M9 src/kern/dev/irq.c 's/\t\(void\)atomic_raw_fetch_add_relaxed\(\n\t    &irq_depth\[hal_cpu_current\(\)\], depth\);\n//'
# M10: the switch does not keep the depth in the thread.
mutate M10 src/kern/sched/sched.c 's/\t\tcurrent->irq_depth_saved = depth;\n//'
# M11: the trampoline runs a removed registration's handler.
mutate M11 src/kern/dev/irq.c 's/if \(atomic_raw_load_acquire\(&record->valid\) != 0U\)\n\t\trecord->handler/if (1)\n\t\trecord->handler/'
# M12: a removed registration's record is freed.
mutate M12 src/kern/dev/irq.c 's/(\tif \(status != HAL_OK\)\n\t\tatomic_raw_store_release\(&record->valid, was_valid\);\n\trecord->busy = 0U;\n\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n)(\tif \(status != HAL_OK\)\n\t\treturn irq_error\(status\);)/$1\tif (status == HAL_OK)\n\t\tkern_free(record);\n$2/'
# M13: a registration does not use the record of the removed one.
mutate M13 src/kern/dev/irq.c 's/(\t\trecord = )irq_record_find_locked\(irq, handler, argument\);\n(\t\tif \(record == NULL && fresh != NULL\))/$1NULL;\n$2/'
# M14: kern_irq_detach_msi_sync() does not free the record.
mutate M14 src/kern/dev/irq.c 's/\tirq_record_count--;\n\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\tkern_free\(record\);/\tspin_unlock_irqrestore(&irq_table_lock, flags);/'
# M15: kern_irq_unregister_msi() does not end the registrations.
mutate M15 src/kern/dev/irq.c 's/\t\tif \(status == HAL_OK\)\n\t\t\tatomic_raw_store_release\(&record->valid, 0U\);\n//'
# M16: kern_in_interrupt() reads CPU 0's depth.
mutate M16 src/kern/dev/irq.c 's/depth = atomic_raw_load_relaxed\(&irq_depth\[hal_cpu_current\(\)\]\);/depth = atomic_raw_load_relaxed(&irq_depth[0]);/'
# M17: a switch is never put off.
mutate M17 src/kern/sched/sched.c 's/\tif \(!kern_in_interrupt\(\)\)\n\t\treturn 0;/\treturn 0;/'
# M18: a put-off yield leaves no mark.
mutate M18 src/kern/sched/sched.c 's/\t\tcpu->yield_due = 1;\n\t\tcpu->need_resched = 1;\n//'
# M19: the timer entry does not count the depth in.
mutate M19 src/kern/clock.c 's/\tkern_irq_enter\(\);\n\thal_irq_send_eoi\(acknowledge\);\n\n\t\/\* A CPU that a panic on another one asked to stop does not go on\. \*\/\n\tkern_panic_check_stop\(\);\n\n\t\/\* CPU 0 counts the interrupt/\thal_irq_send_eoi(acknowledge);\n\n\t\/* A CPU that a panic on another one asked to stop does not go on. *\/\n\tkern_panic_check_stop();\n\n\t\/* CPU 0 counts the interrupt/'
# M20: a spill that found no place does not yield.
mutate M20 src/kern/sched/sched.c 's/\t\tif \(!moved\)\n\t\t\tsched_yield\(\);\n\t\tbreak;/\t\t(void)moved;\n\t\tbreak;/'
# M21: a debug build does not stop on a switch inside an interrupt.
mutate M21 src/kern/dev/irq.c 's/#ifdef CONFIG_VM_COMMIT_VERIFY\n\tHAL_FATAL\("thread switch inside an interrupt"\);\n#endif\n//'
# M22: the trampoline passes a record whose handler is not the driver's (the argument is lost).
mutate M22 src/kern/dev/irq.c 's/record->handler\(irq, \(kern_irq_ack_t\)acknowledge,\n\t\t\t\trecord->argument\);/record->handler(irq, (kern_irq_ack_t)acknowledge,\n\t\t\t\trecord);/'

# M23: kern_irq_register() takes a NULL handler.
mutate M23 src/kern/dev/irq.c 's/\tif \(handler == NULL\)\n\t\treturn EINVAL;\n\n\t\/\* The HAL runs the trampoline, with the record as its argument\. \*\/\n\terror = irq_record_acquire\(irq,/\t\/* The HAL runs the trampoline, with the record as its argument. *\/\n\terror = irq_record_acquire(irq,/'
# M24: kern_irq_attach_msi() takes a NULL handler.
mutate M24 src/kern/dev/irq.c 's/\tif \(handler == NULL\)\n\t\treturn EINVAL;\n\n\t\/\* The HAL runs the trampoline, with the record as its argument\. \*\/\n\terror = irq_record_acquire\(mapped_irq,/\t\/* The HAL runs the trampoline, with the record as its argument. *\/\n\terror = irq_record_acquire(mapped_irq,/'
# M25: kern_irq_register_msi() takes a NULL handler.
mutate M25 src/kern/dev/irq.c 's/if \(handler == NULL \|\| mapped_irq == NULL\)/if (mapped_irq == NULL)/'
# M26: kern_irq_register_msi() takes a NULL place for the number.
mutate M26 src/kern/dev/irq.c 's/if \(handler == NULL \|\| mapped_irq == NULL\)/if (handler == NULL)/'
# M27: kern_irq_unregister_msi() ends every registration of the number, also a new one.
mutate M27 src/kern/dev/irq.c 's/\t\tif \(record->irq != mapped_irq \|\|\n\t\t    atomic_raw_load_acquire\(&record->retiring\) == 0U\)\n/\t\tif (record->irq != mapped_irq)\n/'
# M28: a refused kern_irq_unregister_msi() leaves the registrations marked.
mutate M28 src/kern/dev/irq.c 's/\t\tatomic_raw_store_release\(&record->retiring, 0U\);\n\t\}/\t}/'
# M29: kern_irq_unregister() ends the registration after the HAL, not before.
mutate M29 src/kern/dev/irq.c 's/\tatomic_raw_store_release\(&record->valid, 0U\);\n(\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\n\t\/\*[^\n]*\*\/\n\tstatus = hal_irq_unregister\(irq, irq_trampoline, record\);\n\tflags = spin_lock_irqsave\(&irq_table_lock\);\n)\tif \(status != HAL_OK\)\n\t\tatomic_raw_store_release\(&record->valid, was_valid\);/\t(void)was_valid;\n$1\tif (status == HAL_OK)\n\t\tatomic_raw_store_release(&record->valid, 0U);/'
# M30: kern_irq_detach_msi_sync() leaves the record in the table while the HAL waits.
mutate M30 src/kern/dev/irq.c 's/\tirq_record_unlink_locked\(record\);\n(\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\tstatus = hal_irq_detach_msi_sync)/$1/; s/irq_record_discard\(record, 0\);\n\n\t\/\* Succeeded: the caller may free/irq_record_discard(record, 1);\n\n\t\/* Succeeded: the caller may free/'
# M31: a refused kern_irq_detach_msi_sync() does not put the record back.
mutate M31 src/kern/dev/irq.c 's/(\/\* Still attached: the record goes back\. \*\/\n\t\tflags = spin_lock_irqsave\(&irq_table_lock\);\n)\t\tirq_record_link_locked\(record\);\n/$1/'
# M32: a new record the HAL refused is kept.
mutate M32 src/kern/dev/irq.c 's/\tif \(status != HAL_OK && created\) \{\n\t\tirq_record_discard\(record, 1\);\n\t\treturn;\n\t\}\n/\t(void)created;\n/'
# M33: a new MSI record the HAL refused is kept.
mutate M33 src/kern/dev/irq.c 's/\t\tif \(created\) \{\n\t\t\tirq_record_discard\(record, 0\);\n\t\t\treturn irq_error\(status\);\n\t\t\}\n/\t\t(void)created;\n/'
# M34: the line about a switch inside an interrupt is never asked for.
mutate M34 src/kern/dev/irq.c 's/\t\tatomic_raw_store_release\(&irq_depth_switch_pending, 1U\);\n//'
# M35: a call for a busy record is not refused (irq_record_acquire()).
mutate M35 src/kern/dev/irq.c 's/\t\t\tif \(record->busy == 0U\) \{/\t\t\tif (1) {/'
# M36: kern_irq_unregister() does not refuse a busy record.
mutate M36 src/kern/dev/irq.c 's/\tif \(record->busy != 0U\) \{\n\t\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\t\treturn EBUSY;\n\t\}\n(\trecord->busy = 1U;)/$1/'
# M37: kern_irq_detach_msi_sync() does not refuse a busy record.
mutate M37 src/kern/dev/irq.c 's/\tif \(record->busy != 0U\) \{\n\t\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\t\treturn EBUSY;\n\t\}\n(\tirq_record_unlink_locked\(record\);)/$1/'
# M38: irq_record_finish() leaves the record busy.
mutate M38 src/kern/dev/irq.c 's/\trecord->busy = 0U;\n(\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\}\n)/$1/'
# M39: kern_irq_unregister() leaves the record busy.
mutate M39 src/kern/dev/irq.c 's/\trecord->busy = 0U;\n(\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\tif \(status != HAL_OK\)\n\t\treturn irq_error\(status\);)/$1/'
# M40: kern_irq_register_msi() takes a busy record.
mutate M40 src/kern/dev/irq.c 's/\t\t\t    record->busy == 0U &&\n//'
# M41: a record made meanwhile is not freed when the found one is busy.
mutate M41 src/kern/dev/irq.c 's/\t\t\t\tkern_free\(fresh\);\n//'
# M42: a record made meanwhile is not taken out of the count.
mutate M42 src/kern/dev/irq.c 's/\t\t\t\tirq_record_count--;\n//'
# M43: a refused call does not put valid back.
mutate M43 src/kern/dev/irq.c 's/\tif \(status != HAL_OK\)\n\t\tatomic_raw_store_release\(&record->valid, was_valid\);\n(\trecord->busy = 0U;\n\tspin_unlock_irqrestore\(&irq_table_lock, flags\);\n\}\n)/\t(void)was_valid;\n$1/'
# M44: kern_irq_unregister_msi() clears retiring on another vector in the same bucket.
mutate M44 src/kern/dev/irq.c 's/\t\tif \(record->irq != mapped_irq \|\|\n\t\t    atomic_raw_load_acquire\(&record->retiring\) == 0U\)\n/\t\tif (atomic_raw_load_acquire(&record->retiring) == 0U)\n/'


echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ]
