#!/bin/sh
# Mutation check of tests/nvme-lost-controller-host-test.c.
#
#   sh tests/nvme-lost-controller-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the driver; the scenarios
# named for it must FAIL.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The unmutated copy must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/nvme-lost-controller-mut.XXXXXX") || exit 1
fi
TREE=$WORK/tree
NVME=src/drivers/pci/pci-nvme.c
TEST=tests/nvme-lost-controller-host-test.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/drivers/pci" "$TREE/tests"
cp -R "$ROOT/include" "$TREE/include"
cp "$ROOT/$NVME" "$TREE/$NVME"
cp "$ROOT/$TEST" "$TREE/$TEST"

# run_test NAME: runs the whole test against the copy; its status is the test's.
run_test() {
	TREE=$TREE sh "$ROOT/tests/nvme-lost-controller-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID PERL-EXPRESSION SCENARIO...: applies the expression to the copy
# of the driver, runs the test, and expects each SCENARIO to fail.
mutate() {
	id=$1
	expr=$2
	shift 2
	n=$((n + 1))
	perl -0pi -e "$expr" "$TREE/$NVME"
	if cmp -s "$ROOT/$NVME" "$TREE/$NVME"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run_test "$id"
	missed=""
	for name in "$@"; do
		grep -q "^$name: FAIL" "$WORK/$id.log" || missed="$missed $name"
	done
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ -n "$missed" ]; then
		echo "$id: SURVIVED (not failed:$missed)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($*)"
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$NVME" "$TREE/$NVME"
}

if ! run_test unmutated; then
	echo "the unmutated copy does not pass (see $WORK/unmutated.log)"
	exit 1
fi
echo "unmutated: PASS"

# The disk is not told as gone.
mutate never-told 's/\n\t\tdisk_media_gone\(disk\);\n\t\}\n\}/\n\t\t(void)disk;\n\t}\n}/' \
    hung gone gone-and-back busy-handler resume-failed
# It is told with the lock held.
mutate told-under-lock 's/(\n\twaitq_wake_all\(&controller->io_state_waitq\);\n)(\n\tspin_unlock_irqrestore\(&controller->command_lock, irq\);\n\n\t\/\* Tells it once)/$1\tif (first)\n\t\tdisk_media_gone(disk);\n$2/' \
    hung gone resume-failed
# It is told only after the request has ended.
mutate told-late 's/\n\t\tdisk_media_gone\(disk\);\n\t\}\n\}/\n\t\t(void)disk;\n\t}\n}/; s/(\n\tbio_complete\(bio, [^;]*;\n)/$1\tif (controller->quarantined)\n\t\tdisk_media_gone(disk);\n/' \
    hung
# It is told after a recovery that worked.
mutate told-after-recovery 's/(\tkern_logf\("nvme: I\/O queue recovered)/\tdisk_media_gone(controller->namespace_disk);\n$1/' \
    one-timeout
# It is told and logged at every try.
mutate told-again 's/\n\tif \(first\) \{/\n\tif (first || 1) {/' gone gone-and-back busy-handler
# The probe does not look for a quarantine that came first.
mutate probe-blind 's/\n\tif \(quarantined\)\n/\n\tif (quarantined && 0)\n/' unpublished
# The bus master off is no proof while the controller stays ready.
mutate disable-needed 's/(master_error = nvme_bus_master_disable\(controller\);\n)(\n\t\t\/\* A disable that failed)/$1\t\tif (disable_error != 0)\n\t\t\tmaster_error = EIO;\n$2/' \
    hung busy-handler
# The bus master need not read back as off.
mutate master-unproven 's/if \(master_error == 0 && settle_error == 0 && drain_error == 0\)/if ((master_error == 0 || 1) && settle_error == 0 && drain_error == 0)/' gone gone-and-back
# The interrupt handler need not have ended.
mutate handler-unproven 's/if \(master_error == 0 && settle_error == 0 && drain_error == 0\)/if (master_error == 0 && settle_error == 0 && (drain_error == 0 || 1))/' busy-handler
# The accesses of the controller are not waited for.
mutate no-settle 's/(master_error == 0\)\n\t\t\tsettle_error = )nvme_dma_settle\(controller\);/${1}0;/' \
    hung pending-ends pending-stays no-express other-device
# Pending transactions are not looked at.
mutate pending-blind 's/\(device_status & NVME_PCI_TRANSACTIONS_PENDING\) == 0U &&\n\t\t    //' \
    pending-ends pending-late pending-stays
# The settle time is not waited out.
mutate no-settle-time 's/now - started >= minimum\)/(now - started >= minimum || 1))/' hung
# The function need not name itself.
mutate vendor-blind 's/if \(vendor != expected_vendor\)/if (vendor != expected_vendor && 0)/' other-device
# The bus master is not looked at again.
mutate master-unwatched 's/if \(\(command & NVME_PCI_COMMAND_MASTER\) != 0U\)\n/if ((command & NVME_PCI_COMMAND_MASTER) != 0U && 0)\n/' \
    master-returns
# A function without the capability counts as quiet.
mutate no-capability-proof 's/(NVME_PCI_EXPRESS_CAPABILITY, &capability\);\n\tif \(error != 0\)\n\t\treturn )error;/${1}0;/' \
    no-express
# A reset that stopped the controller is settled too.
mutate settle-after-disable 's/controller->stop_unproven != 0\) && master_error == 0\)/controller->stop_unproven != 0 || 1) && master_error == 0)/' after-shutdown
# A recovery does not wait after a disable that showed nothing.
mutate fell-blind 's/if \(controller->stop_unproven != 0\)( \{\n\t\terror = nvme_dma_settle)/if (controller->stop_unproven != 0 \&\& 0)$1/' fell
# Neither does a recovery that failed.
mutate fell-blind-after-failure 's/\|\| controller->stop_unproven != 0\) && master_error == 0\)/|| (controller->stop_unproven != 0 \&\& 0)) \&\& master_error == 0)/' disable-worked
# A teardown does not wait after a disable that showed nothing.
mutate cleanup-blind 's/error = nvme_bus_stop\(context\);/error = nvme_bus_master_disable(context);/' \
    cleanup-fell cleanup-busy cleanup-not-ready
# A shutdown does not wait after a disable that showed nothing.
mutate shutdown-blind 's/disable_error != 0 \|\| controller->stop_unproven != 0\)\)\n/disable_error != 0 || (controller->stop_unproven != 0 \&\& 0)))\n/' \
    shutdown-fell shutdown-busy
# A wait that failed gives the pages back all the same.
mutate shutdown-settle-blind 's/    settle_error == 0 && drain_error == 0 && controller->io_slot_count/    drain_error == 0 \&\& controller->io_slot_count/' \
    shutdown-busy
# A teardown waits although the ready bit answered.
mutate cleanup-always 's/if \(controller->stop_unproven == 0\)/if (controller->stop_unproven == 0 \&\& 0)/' cleanup-sound
# A wait that ran out counts as the end of the accesses.
mutate bus-stop-blind 's/(Waits for the old ones to end\. \*\/\n\terror = nvme_dma_settle\(controller\);\n\tif \(error != 0)\)/$1 \&\& 0)/' \
    cleanup-busy suspend-busy
# The start after a suspend does not wait.
mutate resume-blind 's/if \(controller->stop_unproven != 0\)( \{\n\t\terror = nvme_bus_stop)/if (controller->stop_unproven != 0 \&\& 0)$1/' \
    suspend-fell suspend-busy
# A bridge that another function needs is closed.
mutate bridge-count-blind 's/if \(count != 1U\)/if (count != 1U && 0)/' bridge-shared
# The bridge is closed although the controller showed enough.
mutate bridge-always 's/if \(master_error != 0 \|\| settle_error != 0\)/if (master_error != 0 || settle_error != 0 || 1)/' \
    bridge-unneeded
# The writes the bridge had taken are not waited for.
mutate bridge-no-wait 's/if \(now - started >= minimum\)(\n\t\t\tbreak;\n\n\t\t\/\* A clock)/if (now - started >= minimum || 1)$1/' \
    gone-bridge pending-bridge
# The bridge need not answer as closed.
mutate bridge-unread 's/(nvme_upstream_is_off\(bridge\);\n\tif \(error != 0)\)/$1 && 0)/g' \
    bridge-gone bridge-zero bridge-stuck bridge-returns
# The bridge is not looked at after the wait.
mutate bridge-read-once 's/(stayed closed all the time\. \*\/\n\terror = nvme_upstream_is_off\(bridge\);\n\tif \(error != 0)\)/$1 && 0)/' \
    bridge-returns
# The bridge need not name itself.
mutate bridge-vendor-blind 's/(bridge proves nothing\. \*\/\n\tif \(vendor != expected_vendor)\)/$1 && 0)/' \
    bridge-zero
# The bridge is opened again.
mutate bridge-reopened 's/(\tdrv_pci_device_address\(bridge, &address\);\n)/\t(void)drv_pci_device_set_bus_master(bridge, true);\n$1/' \
    gone-bridge
# A controller that was given up is started again.
mutate restart-after-give-up 's/if \(quarantined \|\| shut_down\) \{/if ((quarantined && 0) || shut_down) {/' gone-and-back owner-stuck
# A controller that a shutdown claimed is started again.
mutate restart-after-shutdown 's/if \(quarantined \|\| shut_down\) \{/if (quarantined || (shut_down && 0)) {/' after-shutdown
# The recovery waits for the stop only as long as the attach would.
mutate short-recovery-stop 's/nvme_controller_disable\(controller, controller->reset_timeout_ticks\)/nvme_controller_disable(controller, controller->ready_timeout_ticks)/g' \
    slow-stop
# The recovery waits for the start only as long as the attach would.
mutate short-recovery-start 's/nvme_controller_enable\(controller, controller->reset_timeout_ticks\)/nvme_controller_enable(controller, controller->ready_timeout_ticks)/' \
    slow-start
# A disable that failed is waited for twice.
mutate disable-twice 's/if \(disable_error == 0\)\n(\t\t\tdisable_error = nvme_controller_disable)/if (disable_error == 0 || 1)\n$1/' hung
# A waiter gives up when a command would.
mutate short-waiter 's/deadline = clock_ticks\(\) \+ 3U \* \(controller->command_timeout_ticks \+ controller->reset_timeout_ticks\);/deadline = clock_ticks() + controller->command_timeout_ticks;/' \
    patient-waiter
# The resume waits as long as a recovery.
mutate long-resume 's/controller->resume_timeout_ticks\)/controller->reset_timeout_ticks)/g' resume-failed
# A clock that stands still has no bound.
mutate no-spin-limit 's/if \(spins >= NVME_DMA_SETTLE_SPINS\)/if (spins >= NVME_DMA_SETTLE_SPINS && 0)/' stopped-clock
# A failed recovery is tried again at once.
mutate no-patience 's/now >= controller->io_recovery_retry &&\n\t\t    //' gone busy-handler
# It is never tried again.
mutate no-second-try 's/controller->io_recovery_retry = retry;/controller->io_recovery_retry = retry + UINT32_MAX;/' \
    gone gone-and-back busy-handler
# The bound taken before waiting out a recovery is kept.
mutate stale-admission-bound 's/\t\tdeadline = clock_ticks\(\) \+ controller->command_timeout_ticks;\n(\t\tirq = spin_lock_irqsave)/$1/' \
    late-gate
# The errno a status stands for elsewhere is what a flush fails with.
mutate flush-status-errno 's/operation == BIO_FLUSH\)\n\t\t\terror = EIO;/operation == BIO_FLUSH)\n\t\t\terror = slot->error;/' \
    flush-answered
# A flush the controller never answered fails as one it did.
mutate flush-lost-final 's/error != 0 && slot->state == NVME_IO_SLOT_CQ_DONE &&\n\t\t    operation/error != 0 && operation/' \
    flush-lost
# No answer is ever worth a second try.
mutate answer-final 's/\*repeat = slot->repeat;/*repeat = NVME_IO_REPEAT_NO;/' \
    answer-repeated answer-pipeline flush-answered
# The Do Not Retry bit is not looked at.
mutate do-not-retry-blind 's/NVME_STATUS_DO_NOT_RETRY\) != 0U/NVME_STATUS_DO_NOT_RETRY) == 1U/' \
    answer-repeated answer-pipeline flush-answered
# A flush that failed on the medium is given again.
mutate flush-repeated 's/operation == BIO_FLUSH && \*repeat == NVME_IO_REPEAT_NOW/operation == BIO_FLUSH \&\& *repeat == NVME_IO_REPEAT_NO/' \
    flush-answered
# A controller that was not ready is asked again without a wait.
mutate repeat-at-once 's/repeat == NVME_IO_REPEAT_LATER\)\n/repeat == NVME_IO_REPEAT_LATER \&\& 0)\n/' answer-repeated
# The answer of a write's command is not passed on.
mutate repeat-forgotten 's/\t\t\t\t\*repeat = chunk_repeat;/\t\t\t\t(void)chunk_repeat;/' answer-repeated answer-pipeline
# The tries have no end.
mutate repeat-unbounded 's/if \(retries >= NVME_IO_TIMEOUT_RETRIES\)/if (retries >= 40U)/' answer-repeated flush-answered
# The start after a failed suspend does not begin a step of the sleep's watch.
mutate watch-start 's/its waits are over\. \*\/\n\tkern_sleep_progress\(\);/its waits are over. *\//' watched-suspend
# A command of a suspend or a resume does not begin one.
mutate watch-command 's/if \(controller->suspended\)\n\t\tkern_sleep_progress\(\);/if (0)\n\t\tkern_sleep_progress();/' \
    watched-suspend watched-resume

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
