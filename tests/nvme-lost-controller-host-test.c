/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the NVMe driver does with a controller that stops answering.
 *
 * src/drivers/pci/pci-nvme.c is included as it is and driven through its
 * block requests.  The controller is a small model in this file: it reads
 * the queues from memory and answers the commands, but only while it is
 * enabled and may master the bus.  One request can be left unanswered, and
 * from then on the controller can be sound, hung or gone.
 *
 * A request that carries the caller's own pages must not end before the
 * controller can no longer reach them, and a disk whose driver has given
 * its controller up must be told as gone, or its mounts never let go.
 *
 * A controller that does not leave its ready state is taken off the bus.
 * Only a settle time, and a device status without a pending transaction,
 * show that no access of it is still on the way.  The same holds for one
 * whose ready bit is clear before the disable asks for it.
 *
 * Without an argument the scenarios are listed:
 *
 *   one-timeout       one command is lost and the reset brings the queue back
 *   hung              the controller never leaves its ready state
 *   gone              registers and configuration space read as all ones
 *   gone-and-back     the same, and later the controller answers again
 *   busy-handler      a hung controller whose interrupt handler ends late
 *   resume-failed     the controller does not start after a suspend
 *   unpublished       the controller is given up while its disk is published
 *   pending-ends      a hung controller whose pending transactions end soon
 *   pending-late      the same, only after many retries
 *   pending-stays     the same, never
 *   no-express        a function without a PCI Express capability
 *   other-device      the configuration space reads as all zeros
 *   master-returns    the bus master comes back while the driver waits
 *   disable-worked    the controller stops but does not start again
 *   fell              the ready bit clears by itself, and accesses end later
 *   fell-busy         the same, and they never end
 *   cleanup-sound     the teardown of a controller that stops when asked
 *   cleanup-fell      the teardown of one whose ready bit cleared by itself
 *   cleanup-busy      the same, with accesses that outlast the first try
 *   cleanup-not-ready the teardown of one that never became ready
 *   suspend-sound     a suspend and a resume of a sound controller
 *   suspend-fell      a suspend that finds the ready bit clear
 *   suspend-busy      the same, and its accesses never end
 *   owner-stuck       another request holds a slot longer than the recovery
 *   suspend-refused   a suspend of a controller that was given up
 *   stopped-clock     the settle wait with a clock that stands still
 *   slow-stop         the ready bit drops later than the attach would wait
 *   slow-start        the ready bit comes back later than the attach would wait
 *   patient-waiter    another thread's recovery outlasts a command's timeout
 *   after-shutdown    a recovery that runs after a shutdown claimed the controller
 *   shutdown-sound    a shutdown of a sound controller
 *   shutdown-fell     a shutdown of one whose ready bit cleared by itself
 *   shutdown-busy     the same, and its accesses never end
 *   late-gate         a request let in after a recovery longer than a command,
 *                     with a flush ahead of it
 *   answer-repeated   writes and flushes the controller answers with an error
 *   answer-pipeline   the same for one command of a longer write
 *   gone-bridge       a controller that is gone, alone below its bridge
 *   pending-bridge    pending transactions that never end, alone below a bridge
 *   bridge-unneeded   a hung controller that shows enough by itself
 *   bridge-shared     a controller that is gone, with another function beside it
 *   bridge-gone       the bridge's configuration reads as all ones
 *   bridge-zero       the bridge's configuration reads as all zeros
 *   bridge-stuck      the bridge's bus master bit does not clear
 *   bridge-returns    the bridge's bus master bit comes back during the wait
 *   watched-suspend   a suspend whose bounded waits add up to more than the
 *                     sleep's watch gives one step
 *   watched-resume    the same for a resume
 *
 * Build and run it with tests/nvme-lost-controller-host-test.sh.  The last
 * line of a scenario that passes is "NAME: PASS".
 */

#include "../src/drivers/pci/pci-nvme.c"
#include <stdio.h>

void abort(void);
void _Exit(int);
void *aligned_alloc(size_t, size_t);
void *calloc(size_t, size_t);
void free(void *);
int strcmp(const char *, const char *);
char *strstr(const char *, const char *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The time limits, in ticks, and when a scenario that still waits is looked at. */
#define TEST_COMMAND_TICKS	300U
#define TEST_READY_TICKS	50U
#define TEST_RESUME_TICKS	100U
#define TEST_RESET_TICKS	200U
#define TEST_LIMIT_TICKS	60000U

/* The Do Not Retry bit above a status, the wait before a later try, and the pages of a full command. */
#define TEST_DO_NOT_RETRY	0x4000U
#define TEST_REPEAT_TICKS	100U
#define TEST_COMMAND_PAGES	64U

/* What the sleep's watch gives one step, in ticks of the driver's own limits. */
#define TEST_WATCH_TICKS	60000U

/* The least time the bus master stays off before an access can count as over. */
#define TEST_SETTLE_TICKS	100U

/* Pending transactions that never end. */
#define TEST_PENDING_FOREVER	UINT64_MAX

/* The places in the configuration space the driver may read, and what is in them. */
#define TEST_VENDOR_OFFSET	0x00U
#define TEST_VENDOR		0x1b36U
#define TEST_CAPABILITY		0x50U
#define TEST_EXPRESS_CAPABILITY	0x70U
#define TEST_DEVICE_STATUS	(TEST_EXPRESS_CAPABILITY + 0x0aU)
#define TEST_PENDING		0x0020U

/* The register window of the model, in bytes. */
#define TEST_WINDOW		0x2000U

/* What happens to the controller when it leaves a command unanswered. */
enum fate {
	FATE_SOUND,
	FATE_HUNG,
	FATE_FELL,
	FATE_GONE
};

/* What is above the controller: no bridge, one of its own, one it shares, or one that does not obey. */
enum bridge_kind {
	BRIDGE_NONE,
	BRIDGE_OWN,
	BRIDGE_SHARED,
	BRIDGE_GONE,
	BRIDGE_ZERO,
	BRIDGE_STUCK,
	BRIDGE_RETURNS
};

/* One queue pair as the model walks it. */
struct model_queue {
	struct drv_nvme_command *submission;
	struct drv_nvme_completion *completion;
	unsigned depth;
	unsigned head;
	unsigned tail;
	unsigned phase;
};

/* The controller behind the registers. */
struct model {
	enum fate state;
	enum fate fate;
	unsigned drop;
	int enabled;
	struct model_queue admin;
	struct model_queue io;
};

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The controller's model, its register window, and the two words of its configuration space the driver uses. */
static struct model model;
static uint32_t registers[TEST_WINDOW / sizeof(uint32_t)];
static uint16_t command_word;
static uint16_t message_control;

/* The bridge above the controller and its command register; its address stands for its device. */
static enum bridge_kind bridge;
static uint16_t bridge_command = NVME_PCI_COMMAND_MASTER;

/* How often the bridge was written and named in the log. */
static unsigned bridge_writes;
static unsigned bridge_logged;

/* When the bridge was closed, and when a write it let through before arrives; 0 without one. */
static uint64_t bridge_off;
static uint64_t late_write;

/* What a scenario changes in the model after the setup. */
static uint64_t pending_ticks;
static int no_express;
static int config_zero;
static int master_returns;
static int never_ready;

/* How long after the enable bit changes the model lets the ready bit follow, and when it will. */
static uint64_t stop_delay;
static uint64_t start_delay;
static uint64_t stop_at;
static uint64_t start_at;

/* Whether the model leaves a shutdown unanswered, how long an admin command takes, and when it is answered. */
static int shutdown_ignored;
static uint64_t admin_delay;
static uint64_t admin_at;

/* When the driver last told the sleep's watch of a step, and the longest time without that. */
static uint64_t watch_told;
static uint64_t watch_longest;

/* When another request's slot is given back, and another thread's recovery ends; 0 without one. */
static uint64_t owner_ends;
static uint64_t recovery_ends;

/* When another request's recovery starts and ends, and when the flush after it ends; 0 without one. */
static uint64_t gate_start;
static uint64_t gate_online;
static uint64_t gate_open;

/* The tick a stopped clock stands at, 0 while it runs. */
static uint64_t stopped_at;

/* When the bus master was first turned off, and what a request's end saw. */
static uint64_t first_off;
static uint64_t ticks_at_end;
static int pending_at_end;

/* How often the driver read the device status and turned the bus master on. */
static unsigned status_reads;
static unsigned master_ons;

/* Whether an access was still on the way when the bus master was last turned on. */
static int pending_at_on;

/* How many pieces of DMA memory the driver gave back. */
static unsigned frees;

/* The driver's state of the controller, its disk, and the page a request moves. */
static struct nvme_controller controller_state;
static struct disk medium;
static uint8_t request_page[4096] __attribute__((aligned(4096)));

/* The time, which passes whenever it is read, and whether the model runs right now. */
static uint64_t ticks;
static int model_running;

/* How many spinlocks are held. */
static int held;

/* What a scenario does when the limit passes with a request that has not ended; NULL when it must end. */
static void (*at_limit)(void);

/* When the interrupt handler that is still running ends, 0 without one. */
static uint64_t handler_ends;

/* Whether the controller is given up inside disk_create(). */
static int give_up_in_create;

/* How the last request ended, and what was true at that moment. */
static unsigned request_ended;
static int request_error;
static int master_at_end;
static int revoked_at_end;

/* How often the disk was told as gone, the bus master was turned off, and a failed recovery was logged. */
static unsigned gone_told;
static unsigned master_offs;
static unsigned failures_logged;

/* How many write-backs of its own the driver told the disk layer of. */
static unsigned covered_told;

/* The status the model answers a flush with, for how many of them, and how many it got. */
static uint16_t flush_status;
static unsigned flush_times = UINT32_MAX;
static unsigned flushes_seen;

/* The same for the writes, after the first write_skip of them. */
static uint16_t write_status;
static unsigned write_times;
static unsigned write_skip;
static unsigned writes_seen;

/* How many pages a write carries, and the bytes the last request moved. */
static unsigned request_page_count = 1U;
static size_t request_moved;

/* When the unanswered command was sent, from which the waits are counted. */
static uint64_t dropped_at;

static void scenario_one_timeout(void);
static void scenario_hung(void);
static void scenario_gone(void);
static void scenario_gone_and_back(void);
static void scenario_busy_handler(void);
static void scenario_resume_failed(void);
static void scenario_unpublished(void);
static void scenario_pending_ends(void);
static void scenario_pending_late(void);
static void scenario_pending_stays(void);
static void scenario_no_express(void);
static void scenario_other_device(void);
static void scenario_master_returns(void);
static void scenario_disable_worked(void);
static void scenario_fell(void);
static void scenario_fell_busy(void);
static void scenario_cleanup_sound(void);
static void scenario_cleanup_fell(void);
static void scenario_cleanup_busy(void);
static void scenario_cleanup_not_ready(void);
static void scenario_suspend_sound(void);
static void scenario_suspend_fell(void);
static void scenario_suspend_busy(void);
static void own_controller(void);
static void publish(void);
static void fall(uint64_t pending);
static void scenario_owner_stuck(void);
static void scenario_suspend_refused(void);
static void scenario_stopped_clock(void);
static void scenario_slow_stop(void);
static void scenario_slow_start(void);
static void scenario_patient_waiter(void);
static void scenario_after_shutdown(void);
static void scenario_shutdown_sound(void);
static void scenario_shutdown_fell(void);
static void scenario_shutdown_busy(void);
static void scenario_late_gate(void);
static void scenario_suspend_covers(void);
static void scenario_flush_answered(void);
static void scenario_flush_lost(void);
static void scenario_answer_repeated(void);
static void scenario_answer_pipeline(void);
static void answer_writes(uint16_t status, unsigned skip, unsigned times);
static void scenario_gone_bridge(void);
static void scenario_pending_bridge(void);
static void scenario_bridge_unneeded(void);
static void scenario_bridge_shared(void);
static void scenario_bridge_gone(void);
static void scenario_bridge_zero(void);
static void scenario_bridge_stuck(void);
static void scenario_bridge_returns(void);
static void expect_cut_off(void);
static void bridge_proves_nothing(enum bridge_kind kind);
static void scenario_watched_suspend(void);
static void scenario_watched_resume(void);
static void make_slow(void);
static void expect_watched(uint64_t started);
static void still_shared(void);
static void expect_recovered(void);
static void wait_forever(void);
static int pending_now(void);
static void still_gone(void);
static void setup(void);
static int request(void);
static int request_flush(void);
static void expect_refused(void);
static void expect_patient(void);
static void time_passes(unsigned amount);
static void model_step(void);
static void model_reset(void);
static void model_admin(struct drv_nvme_command *command);
static void model_identify(struct drv_nvme_command *command);
static void model_answer(struct model_queue *queue, unsigned queue_id, uint16_t command_id, uint16_t status);
static uint32_t *model_register(size_t offset);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "one-timeout", scenario_one_timeout },
	{ "hung", scenario_hung },
	{ "gone", scenario_gone },
	{ "gone-and-back", scenario_gone_and_back },
	{ "busy-handler", scenario_busy_handler },
	{ "resume-failed", scenario_resume_failed },
	{ "unpublished", scenario_unpublished },
	{ "pending-ends", scenario_pending_ends },
	{ "pending-late", scenario_pending_late },
	{ "pending-stays", scenario_pending_stays },
	{ "no-express", scenario_no_express },
	{ "other-device", scenario_other_device },
	{ "master-returns", scenario_master_returns },
	{ "disable-worked", scenario_disable_worked },
	{ "fell", scenario_fell },
	{ "fell-busy", scenario_fell_busy },
	{ "cleanup-sound", scenario_cleanup_sound },
	{ "cleanup-fell", scenario_cleanup_fell },
	{ "cleanup-busy", scenario_cleanup_busy },
	{ "cleanup-not-ready", scenario_cleanup_not_ready },
	{ "suspend-sound", scenario_suspend_sound },
	{ "suspend-fell", scenario_suspend_fell },
	{ "suspend-busy", scenario_suspend_busy },
	{ "owner-stuck", scenario_owner_stuck },
	{ "suspend-refused", scenario_suspend_refused },
	{ "stopped-clock", scenario_stopped_clock },
	{ "slow-stop", scenario_slow_stop },
	{ "slow-start", scenario_slow_start },
	{ "patient-waiter", scenario_patient_waiter },
	{ "after-shutdown", scenario_after_shutdown },
	{ "shutdown-sound", scenario_shutdown_sound },
	{ "shutdown-fell", scenario_shutdown_fell },
	{ "shutdown-busy", scenario_shutdown_busy },
	{ "late-gate", scenario_late_gate },
	{ "suspend-covers", scenario_suspend_covers },
	{ "flush-answered", scenario_flush_answered },
	{ "flush-lost", scenario_flush_lost },
	{ "answer-repeated", scenario_answer_repeated },
	{ "answer-pipeline", scenario_answer_pipeline },
	{ "gone-bridge", scenario_gone_bridge },
	{ "pending-bridge", scenario_pending_bridge },
	{ "bridge-unneeded", scenario_bridge_unneeded },
	{ "bridge-shared", scenario_bridge_shared },
	{ "bridge-gone", scenario_bridge_gone },
	{ "bridge-zero", scenario_bridge_zero },
	{ "bridge-stuck", scenario_bridge_stuck },
	{ "bridge-returns", scenario_bridge_returns },
	{ "watched-suspend", scenario_watched_suspend },
	{ "watched-resume", scenario_watched_resume }
};

/* The name of the scenario that runs, for the line that says it passed. */
static const char *scenario_name;

/*
 * Runs the scenario named by the argument, or lists them.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;

	/* Finds the scenario, or prints every name without an argument. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
		} else if (strcmp(argv[1], scenarios[index].name) == 0) {
			scenario_name = argv[1];
			scenarios[index].run();
			printf("%s: PASS\n", scenario_name);
			return 0;
		}
	}

	/* Refuses a name that is not in the list. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names were listed. */
	return 0;
}

/* One lost command costs a reset and nothing else: the disk stays. */
static void
scenario_one_timeout(void)
{
	int error;

	setup();

	/* The request is run again after the reset and succeeds. */
	model.drop = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);

	/* The disk was not given up, and works on. */
	CHECK(gone_told == 0);
	CHECK(failures_logged == 0);
	CHECK(controller_state.quarantined == 0);
	error = request();
	CHECK(error == 0);
	CHECK(request_error == 0);

	/* A reset that worked needed no look at the device status. */
	CHECK(status_reads == 0);
}

/* A hung controller is cut off the bus, which ends the request, and its disk is told as gone. */
static void
scenario_hung(void)
{
	int error;

	setup();

	/* The request ends with its own timeout. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);

	/* Its pages came back only once the controller could not write to them, and the disk was gone by then. */
	CHECK(master_at_end == 0);
	CHECK(revoked_at_end == 1);

	/* Not before the bus master had been off for the settle time. */
	CHECK(ticks_at_end - first_off >= TEST_SETTLE_TICKS);

	/* The disable that failed was waited for once, not twice. */
	CHECK(ticks_at_end - dropped_at <
	    TEST_COMMAND_TICKS + TEST_RESET_TICKS + TEST_SETTLE_TICKS + 100U);

	/* The rest is refused, and nothing is told twice. */
	expect_refused();
	expect_patient();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A controller that is gone proves nothing, so the request waits, asleep; the disk is told as gone. */
static void
scenario_gone(void)
{
	setup();

	/* The request is still waiting when the limit passes. */
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = still_gone;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* Looks at the request that waits for a controller that is gone, and ends the scenario. */
static void
still_gone(void)
{
	CHECK(request_ended == 0);
	CHECK(gone_told == 1);
	CHECK(medium.d_media_revoked == 1);

	/* The recovery is tried again, once a timeout, and logged once. */
	CHECK(master_offs >= 3U);
	expect_patient();
	CHECK(failures_logged == 1);

	/* The request's thread never comes back, so the program ends here. */
	printf("%s: PASS\n", scenario_name);
	fflush(NULL);
	_Exit(0);
}

/* A controller that answers again later lets the waiting request go, and its disk stays gone. */
static void
scenario_gone_and_back(void)
{
	int error;

	setup();

	/* The request ends after the controller came back, half way to the limit. */
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = model_reset;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(ticks - dropped_at >= TEST_LIMIT_TICKS);

	/* The medium cannot be trusted any more. */
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);

	/* A controller that was given up is not started again. */
	CHECK(master_ons == 0);
}

/* The proof takes the end of the interrupt handler as well as the bus master. */
static void
scenario_busy_handler(void)
{
	int error;

	setup();

	/* The handler ends long after the first recovery failed. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	handler_ends = ticks + 20U * TEST_COMMAND_TICKS;
	controller_state.irq_busy = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(handler_ends == 0);
	CHECK(master_at_end == 0);

	/*
	 * The waits between the tries were slept through: a try at a hung
	 * controller lasts the recovery's bound and the next one is a command's
	 * timeout later.
	 */
	CHECK(master_offs <=
	    (ticks - dropped_at) / (TEST_COMMAND_TICKS + TEST_RESET_TICKS) + 1U);
	expect_refused();
	expect_patient();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A controller that does not start after a suspend is given up like any other. */
static void
scenario_resume_failed(void)
{
	uint64_t started;
	int error;

	setup();

	/* The controller hangs in the suspend. */
	model.state = FATE_HUNG;
	started = ticks;
	error = nvme_resume_start(&controller_state);
	CHECK(error != 0);

	/* The resume waited its own bound, not the recovery's. */
	CHECK(ticks - started < TEST_RESUME_TICKS + 50U);

	/* Its disk is told as gone. */
	expect_refused();
	CHECK(gone_told == 1);
}

/* A controller given up before the driver knows its disk still tells that the disk is gone. */
static void
scenario_unpublished(void)
{
	give_up_in_create = 1;
	setup();
	CHECK(controller_state.namespace_disk == &medium);
	CHECK(gone_told == 1);
	expect_refused();
}

/* The request ends only once the pending transactions have ended. */
static void
scenario_pending_ends(void)
{
	int error;

	setup();

	/* They end a little after the settle time. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	pending_ticks = 120U;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(pending_at_end == 0);
	CHECK(master_at_end == 0);
	CHECK(ticks_at_end - first_off >= pending_ticks);

	/* One wait, within one recovery, was enough. */
	CHECK(master_offs == 1);
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* Pending transactions that outlast a recovery are waited for by a later one. */
static void
scenario_pending_late(void)
{
	int error;

	setup();

	/* They end after the first recoveries have given up. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	pending_ticks = 12000U;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(pending_at_end == 0);
	CHECK(ticks_at_end - first_off >= pending_ticks);
	CHECK(master_offs >= 2U);

	/* The disk was told as gone once, and the failure logged once. */
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* Pending transactions that never end keep the request waiting. */
static void
scenario_pending_stays(void)
{
	setup();
	pending_ticks = TEST_PENDING_FOREVER;
	wait_forever();
}

/* Without the capability nothing shows that no access is on the way. */
static void
scenario_no_express(void)
{
	setup();
	no_express = 1;
	wait_forever();
}

/* A configuration space that does not name the device proves nothing. */
static void
scenario_other_device(void)
{
	setup();
	config_zero = 1;
	wait_forever();
}

/* A bus master that is on again takes the proof away. */
static void
scenario_master_returns(void)
{
	setup();
	master_returns = 1;
	wait_forever();
}

/* A controller that does not start again is given up once its accesses have had their time. */
static void
scenario_disable_worked(void)
{
	int error;

	setup();

	/* The reset stops it, and the enable after it times out. */
	model.drop = 1;
	never_ready = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(status_reads >= 1U);
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A controller that left its ready state by itself is brought back once its accesses have ended. */
static void
scenario_fell(void)
{
	setup();

	/* The accesses end long after the settle time, within the wait's bound. */
	model.drop = 1;
	model.fate = FATE_FELL;
	pending_ticks = 2000U;
	expect_recovered();
	CHECK(pending_at_end == 0);
	CHECK(ticks_at_end - first_off >= pending_ticks);

	/* The controller works on. */
	expect_recovered();
}

/* Accesses of such a controller that never end keep the request waiting. */
static void
scenario_fell_busy(void)
{
	setup();
	model.drop = 1;
	model.fate = FATE_FELL;
	pending_ticks = TEST_PENDING_FOREVER;
	at_limit = still_gone;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* The teardown of a controller that stops when asked gives the memory back without a wait. */
static void
scenario_cleanup_sound(void)
{
	uint64_t started;
	int error;

	setup();
	own_controller();

	/* The ready bit answers the disable, so the device status is not read. */
	started = ticks;
	error = nvme_cleanup(&controller_state);
	CHECK(error == 0);
	CHECK(frees != 0);
	CHECK(status_reads == 0);
	CHECK(ticks - started < TEST_SETTLE_TICKS);
}

/* The teardown of a controller that left its ready state by itself waits for its accesses. */
static void
scenario_cleanup_fell(void)
{
	int error;

	setup();
	own_controller();

	/* The memory goes back after the accesses, which drv_dma_free_coherent() checks. */
	fall(2000U);
	error = nvme_cleanup(&controller_state);
	CHECK(error == 0);
	CHECK(frees != 0);
	CHECK(ticks - first_off >= pending_ticks);
}

/* A teardown whose wait ran out keeps the memory, and a later one gives it back. */
static void
scenario_cleanup_busy(void)
{
	uint64_t started;
	int error;

	setup();
	own_controller();

	/* The accesses outlast the first wait, which has a bound of its own. */
	fall(8000U);
	started = ticks;
	error = nvme_cleanup(&controller_state);
	CHECK(error == ETIMEDOUT);
	CHECK(frees == 0);
	CHECK(controller_state.admin_submission != NULL);
	CHECK(ticks - started < NVME_DMA_SETTLE_LIMIT_MS + 200U);

	/* They end within the second one. */
	error = nvme_cleanup(&controller_state);
	CHECK(error == 0);
	CHECK(frees != 0);
	CHECK(ticks - first_off >= pending_ticks);
}

/* The teardown of a controller that was enabled and never became ready, as a failed attach does it. */
static void
scenario_cleanup_not_ready(void)
{
	uint64_t started;
	int error;

	setup();
	own_controller();

	/* The controller is started again and its ready bit stays clear. */
	error = nvme_controller_disable(&controller_state, TEST_READY_TICKS);
	CHECK(error == 0);
	never_ready = 1;
	error = nvme_controller_enable(&controller_state, TEST_READY_TICKS);
	CHECK(error == ETIMEDOUT);

	/* The teardown waits for its accesses, and not much longer. */
	pending_ticks = 120U;
	started = ticks;
	error = nvme_cleanup(&controller_state);
	CHECK(error == 0);
	CHECK(frees != 0);
	CHECK(ticks - first_off >= pending_ticks);
	CHECK(ticks - started < pending_ticks + 50U);
}

/* A suspend and a resume of a sound controller wait for nothing more than its ready bit. */
static void
scenario_suspend_sound(void)
{
	int error;

	setup();
	publish();

	/* The controller stops and starts again. */
	error = nvme_suspend(controller_state.pci);
	CHECK(error == 0);
	error = nvme_resume(controller_state.pci);
	CHECK(error == 0);
	CHECK(status_reads == 0);
	expect_recovered();
}

/* A suspend that fails and starts a slow controller again tells the watch of its steps. */
static void
scenario_watched_suspend(void)
{
	uint64_t started;
	int error;

	setup();
	publish();
	make_slow();

	/* An admitted request ends late, the shutdown goes unanswered, and the controller is slow to stop. */
	controller_state.io_owned++;
	request_ended = 0;
	owner_ends = ticks + NVME_COMMAND_TIMEOUT_MS - 1000U;
	shutdown_ignored = 1;
	stop_delay = NVME_RESUME_READY_MAX_MS - 1000U;
	started = ticks;
	watch_told = ticks;
	error = nvme_suspend(controller_state.pci);
	CHECK(error == ETIMEDOUT);
	expect_watched(started);

	/* The disk works on. */
	admin_delay = 0;
	expect_recovered();
}

/* A resume of a slow controller tells the watch of its steps. */
static void
scenario_watched_resume(void)
{
	uint64_t started;
	int error;

	setup();
	publish();
	make_slow();
	error = nvme_suspend(controller_state.pci);
	CHECK(error == 0);

	/* A reset in D0 left it enabled, so that it is stopped first. */
	started = ticks;
	watch_told = ticks;
	watch_longest = 0;
	error = nvme_resume(controller_state.pci);
	CHECK(error == 0);
	expect_watched(started);
	admin_delay = 0;
	expect_recovered();
}

/* Gives the controller the driver's own limits and makes it use most of each. */
static void
make_slow(void)
{
	/* The limits the attach takes from a controller that allows itself the most. */
	controller_state.ready_timeout_ticks = NVME_TIMEOUT_POLICY_MAX_MS;
	controller_state.resume_timeout_ticks = NVME_RESUME_READY_MAX_MS;
	controller_state.command_timeout_ticks = NVME_COMMAND_TIMEOUT_MS;
	stop_delay = NVME_TIMEOUT_POLICY_MAX_MS - 1000U;
	start_delay = NVME_RESUME_READY_MAX_MS - 1000U;
	admin_delay = NVME_COMMAND_TIMEOUT_MS - 10000U;
}

/* Checks that a part of the sleep took longer than the watch gives a step, and that no step of it did. */
static void
expect_watched(
	uint64_t started)
{
	CHECK(ticks - started > TEST_WATCH_TICKS);

	/* The end of the part is a step's end too. */
	kern_sleep_progress();
	CHECK(watch_longest < TEST_WATCH_TICKS);
}

/* A suspend that finds the ready bit clear starts the controller again after its accesses. */
static void
scenario_suspend_fell(void)
{
	int error;

	setup();
	publish();

	/* The shutdown goes unanswered, so the suspend fails and the controller runs on. */
	fall(2000U);
	error = nvme_suspend(controller_state.pci);
	CHECK(error == ETIMEDOUT);
	CHECK(master_ons == 1);
	CHECK(pending_at_on == 0);
	CHECK(ticks - first_off >= pending_ticks);

	/* The disk works on. */
	expect_recovered();
}

/* Such a controller whose accesses never end is not started again, within a bounded time. */
static void
scenario_suspend_busy(void)
{
	uint64_t started;
	int error;

	setup();
	publish();

	/* The queue memory stays as it is, and the disk is given up. */
	fall(TEST_PENDING_FOREVER);
	started = ticks;
	error = nvme_suspend(controller_state.pci);
	CHECK(error != 0);
	CHECK(master_ons == 0);
	CHECK(ticks - started < TEST_READY_TICKS + NVME_DMA_SETTLE_LIMIT_MS + 200U);
	expect_refused();
	CHECK(gone_told == 1);
}

/* A recovery given up for another request's slot does not start the controller again. */
static void
scenario_owner_stuck(void)
{
	int error;

	setup();

	/* The other slot is given back a few command timeouts later. */
	controller_state.io_owned++;
	model.drop = 1;
	owner_ends = ticks + 5U * TEST_COMMAND_TICKS;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(owner_ends == 0);
	CHECK(master_ons == 0);
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A suspend of a controller that was given up is refused and touches nothing. */
static void
scenario_suspend_refused(void)
{
	uint32_t configuration;
	uint16_t command;
	int error;

	setup();

	/* The hung controller is given up, as in the hung scenario. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);

	/* The suspend finds it through the registry. */
	controller_state.pci = (struct drv_pci_device *)(void *)&model;
	nvme_publish_controller(&controller_state);
	configuration = *model_register(DRV_NVME_REG_CC);
	command = command_word;
	error = nvme_suspend(controller_state.pci);
	CHECK(error == EBUSY);
	CHECK(controller_state.suspended == 0);
	CHECK(*model_register(DRV_NVME_REG_CC) == configuration);
	CHECK(command_word == command);
}

/* A suspend writes the controller's cache back, and tells the disk layer so. */
static void
scenario_suspend_covers(void)
{
	int error;

	setup();
	controller_state.pci = (struct drv_pci_device *)(void *)&model;
	nvme_publish_controller(&controller_state);
	error = nvme_suspend(controller_state.pci);
	CHECK(error == 0);
	CHECK(covered_told == 1);
}

/* A clock that stands still does not keep the settle wait for ever. */
static void
scenario_stopped_clock(void)
{
	int error;

	setup();

	/* The wait is entered as the recovery would, with the bus master off. */
	error = nvme_bus_master_disable(&controller_state);
	CHECK(error == 0);
	stopped_at = ticks;
	error = nvme_dma_settle(&controller_state);
	CHECK(error == ETIMEDOUT);
}

/* A controller that stops slowly, within the recovery's bound, is brought back. */
static void
scenario_slow_stop(void)
{
	setup();
	model.drop = 1;
	stop_delay = 150U;
	expect_recovered();
}

/* One that starts slowly is brought back too. */
static void
scenario_slow_start(void)
{
	setup();
	model.drop = 1;
	start_delay = 150U;
	expect_recovered();
}

/* A request that waits for another thread's recovery outlasts a command's timeout. */
static void
scenario_patient_waiter(void)
{
	int error;

	setup();

	/* The other recovery ends a little after a command would have timed out. */
	controller_state.io_recovery_needed = 1;
	controller_state.io_recovery_busy = 1;
	recovery_ends = ticks + 350U;
	error = nvme_io_ensure_online(&controller_state);
	CHECK(error == 0);
	CHECK(recovery_ends == 0);
}

/* A recovery that runs after the shutdown claimed the controller leaves it stopped. */
static void
scenario_after_shutdown(void)
{
	int error;

	setup();

	/* The shutdown's claim is what the flag stands for. */
	controller_state.shut_down = 1;
	model.drop = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(master_ons == 0);
	CHECK((*model_register(DRV_NVME_REG_CC) & DRV_NVME_CC_ENABLE) == 0);

	/* A disable that the ready bit answered needs no look at the device status. */
	CHECK(status_reads == 0);
}

/* A sound controller is shut down without a look at the device status. */
static void
scenario_shutdown_sound(void)
{
	uint64_t count;

	setup();
	publish();
	own_controller();
	controller_state.lifecycle.bar_mapped = 1;
	controller_state.bar_mapped = 1;
	count = controller_state.io_dma_quiesce_count;
	nvme_shutdown(controller_state.pci);
	CHECK(controller_state.quarantined == 0);
	CHECK(controller_state.io_dma_quiesce_count == count + 1U);
	CHECK(status_reads == 0);
}

/* The pages of the commands go back only once the accesses have ended. */
static void
scenario_shutdown_fell(void)
{
	uint64_t count;

	setup();
	publish();
	own_controller();
	controller_state.lifecycle.bar_mapped = 1;
	controller_state.bar_mapped = 1;
	count = controller_state.io_dma_quiesce_count;
	fall(2000U);
	nvme_shutdown(controller_state.pci);
	CHECK(controller_state.io_dma_quiesce_count == count + 1U);
	CHECK(ticks - first_off >= pending_ticks);
}

/* Accesses that do not end keep the pages, and hold the shutdown for a bounded time. */
static void
scenario_shutdown_busy(void)
{
	uint64_t count;
	uint64_t started;

	setup();
	publish();
	own_controller();
	controller_state.lifecycle.bar_mapped = 1;
	controller_state.bar_mapped = 1;
	count = controller_state.io_dma_quiesce_count;
	fall(TEST_PENDING_FOREVER);
	started = ticks;
	nvme_shutdown(controller_state.pci);
	CHECK(controller_state.io_dma_quiesce_count == count);
	CHECK(controller_state.quarantined == 1);
	CHECK(ticks - started < NVME_DMA_SETTLE_LIMIT_MS + 1000U);
}

/*
 * A request stopped at the slot wait by another request's recovery that
 * outlasts a command's timeout still succeeds, with a flush ahead of it
 * once the queue is back.
 */
static void
scenario_late_gate(void)
{
	unsigned index;
	int error;

	setup();

	/* Every slot is taken, so the write waits for one. */
	for (index = 0; index < controller_state.io_slot_count; index++)
		controller_state.io_slots[index].state = NVME_IO_SLOT_ACTIVE;
	controller_state.io_slot_free_hint = 0;

	/* The other recovery starts, outlasts a command, and lets a flush in first. */
	gate_start = ticks + 50U;
	gate_online = gate_start + TEST_COMMAND_TICKS + 100U;
	gate_open = gate_online + 20U;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);
	CHECK(gate_open == 0);
}

/* Expects one lost command to be recovered from, with nothing told as lost. */
static void
expect_recovered(void)
{
	int error;

	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);
	CHECK(gone_told == 0);
	CHECK(failures_logged == 0);
	CHECK(controller_state.quarantined == 0);
}

/* Records what an attach that got as far as the queues has to undo. */
static void
own_controller(void)
{
	controller_state.lifecycle.controller_claimed = 1;
	controller_state.lifecycle.master_disable_required = 1;
	controller_state.lifecycle.dma_allocated = 1;
	controller_state.lifecycle.irq_may_be_busy = 1;
}

/* Puts the controller in the registry, where a suspend finds it by its function. */
static void
publish(void)
{
	controller_state.pci = (struct drv_pci_device *)(void *)&model;
	nvme_publish_controller(&controller_state);
}

/* Clears the ready bit as a controller that stops by itself does, with accesses that end later. */
static void
fall(
	uint64_t pending)
{
	model.state = FATE_FELL;
	*model_register(DRV_NVME_REG_CSTS) = 0;
	pending_ticks = pending;
}

/* Loses a command of a hung controller, and expects the request to wait for good. */
static void
wait_forever(void)
{
	model.drop = 1;
	model.fate = FATE_HUNG;
	at_limit = still_gone;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* Brings the controller and its disk up through the driver's own probe. */
static void
setup(void)
{
	struct nvme_controller *controller;
	unsigned type;
	int error;

	/* Describes the controller the attach found. */
	controller = &controller_state;
	controller->registers = (volatile uint8_t *)registers;
	controller->capability = 63U;
	controller->page_size = 4096U;
	controller->queue_depth = 8U;
	controller->submission_doorbell = DRV_NVME_REG_DOORBELL_BASE;
	controller->completion_doorbell = DRV_NVME_REG_DOORBELL_BASE + 4U;
	controller->io_submission_doorbell = DRV_NVME_REG_DOORBELL_BASE + 8U;
	controller->io_completion_doorbell = DRV_NVME_REG_DOORBELL_BASE + 12U;
	controller->ready_timeout_ms = TEST_READY_TICKS;
	controller->ready_timeout_ticks = TEST_READY_TICKS;
	controller->resume_timeout_ticks = TEST_RESUME_TICKS;
	controller->reset_timeout_ticks = TEST_RESET_TICKS;
	controller->command_timeout_ticks = TEST_COMMAND_TICKS;
	controller->irq_allocated = 1;
	type = DRV_PCI_IRQ_MSI;
	controller->irq.type = type;
	message_control = NVME_PCI_MSI_ENABLE;

	/* Takes the queues and starts the controller. */
	error = nvme_dma_allocate(controller);
	CHECK(error == 0);
	error = nvme_admin_queue_memory_reset(controller);
	CHECK(error == 0);
	error = nvme_controller_enable(controller, controller->ready_timeout_ticks);
	CHECK(error == 0);

	/* Reads the namespace and publishes its disk. */
	error = nvme_probe_namespace(controller);
	CHECK(error == 0);

	/* A sound disk takes a request. */
	if (!give_up_in_create) {
		error = request();
		CHECK(error == 0);
		CHECK(request_error == 0);
		CHECK(gone_told == 0);
		master_offs = 0;
		master_ons = 0;
		status_reads = 0;
		first_off = 0;
	}
}

/*
 * An error the controller answers to a flush is the answer, and the disk
 * layer reads that the disk was given it and failed, whatever the status
 * means for a read or a write.  Only a controller that was not ready for the
 * flush is given it again, and not when it says that it fails again.
 */
static void
scenario_flush_answered(void)
{
	static const uint16_t statuses[] = {
		0x01U, 0x02U, 0x06U, 0x07U, 0x0bU, 0x20U, 0x100U, 0x280U, 0x286U,
		0x21U | TEST_DO_NOT_RETRY, 0x22U | TEST_DO_NOT_RETRY, 0x82U | TEST_DO_NOT_RETRY
	};
	static const uint16_t waiting[] = {
		0x21U, 0x22U, 0x82U
	};
	unsigned index;
	int error;

	setup();
	for (index = 0; index < sizeof(statuses) / sizeof(statuses[0]); index++) {
		flush_status = statuses[index];
		flushes_seen = 0;
		error = request_flush();
		CHECK(error == 0);
		CHECK(request_ended == 1);
		CHECK(request_error == EIO);
		CHECK(flushes_seen == 1);
	}

	/* One that stays unready fails the flush after a bounded number of tries. */
	for (index = 0; index < sizeof(waiting) / sizeof(waiting[0]); index++) {
		flush_status = waiting[index];
		flushes_seen = 0;
		error = request_flush();
		CHECK(error == 0);
		CHECK(request_ended == 1);
		CHECK(request_error == EIO);
		CHECK(flushes_seen == 4);
	}

	/* One that becomes ready is flushed. */
	flush_status = 0x21U;
	flush_times = 2U;
	flushes_seen = 0;
	error = request_flush();
	CHECK(error == 0);
	CHECK(request_error == 0);
	CHECK(flushes_seen == 3);

	/* The controller was not reset for it, and its next flush works. */
	CHECK(master_offs == 0);
	flush_status = 0;
	error = request_flush();
	CHECK(error == 0);
	CHECK(request_error == 0);
}

/* A flush the controller never answered is given again after the reset. */
static void
scenario_flush_lost(void)
{
	int error;

	setup();
	model.drop = 1;
	flushes_seen = 0;
	error = request_flush();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);
	CHECK(flushes_seen == 1);
	CHECK(gone_told == 0);
}

/*
 * A write the controller answers with an error is given again when the
 * status lets it, at once or after a wait, and a bounded number of times.
 */
static void
scenario_answer_repeated(void)
{
	uint64_t started;
	int error;

	setup();

	/* A write fault that passes costs nothing but the second write. */
	answer_writes(0x280U, 0U, 1U);
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);
	CHECK(writes_seen == 2U);

	/* One that stays is reported after four writes. */
	answer_writes(0x280U, 0U, UINT32_MAX);
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == EIO);
	CHECK(writes_seen == 4U);

	/* One that the controller says fails again is not given again. */
	answer_writes(0x280U | TEST_DO_NOT_RETRY, 0U, UINT32_MAX);
	error = request();
	CHECK(error == 0);
	CHECK(request_error == EIO);
	CHECK(writes_seen == 1U);

	/* Nor is one that a write protected namespace refuses. */
	answer_writes(0x20U, 0U, UINT32_MAX);
	error = request();
	CHECK(error == 0);
	CHECK(request_error == EROFS);
	CHECK(writes_seen == 1U);

	/* A controller that is not ready yet is given some time. */
	answer_writes(0x82U, 0U, 2U);
	started = ticks;
	error = request();
	CHECK(error == 0);
	CHECK(request_error == 0);
	CHECK(writes_seen == 3U);
	CHECK(ticks - started >= 2U * TEST_REPEAT_TICKS);

	/* None of this resets the controller. */
	CHECK(master_offs == 0);
	CHECK(gone_told == 0);
}

/* A longer write whose second command fails once is written whole. */
static void
scenario_answer_pipeline(void)
{
	int error;

	setup();

	/* Three commands: two full ones and one page. */
	request_page_count = 2U * TEST_COMMAND_PAGES + 1U;
	answer_writes(0x280U, 1U, 1U);
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);
	CHECK(request_moved == (size_t)request_page_count * 4096U);
	CHECK(writes_seen >= 5U);
	CHECK(writes_seen <= 6U);

	/* One whose second command stays bad reports only the bytes before it. */
	answer_writes(0x280U | TEST_DO_NOT_RETRY, 1U, UINT32_MAX);
	error = request();
	CHECK(error == 0);
	CHECK(request_error == EIO);
	CHECK(request_moved == (size_t)TEST_COMMAND_PAGES * 4096U);
	CHECK(master_offs == 0);
}

/* Makes the model answer writes with a status: times of them, after the first skip. */
static void
answer_writes(
	uint16_t status,
	unsigned skip,
	unsigned times)
{
	write_status = status;
	write_skip = skip;
	write_times = times;
	writes_seen = 0;
}

/* A controller that is gone is cut off at its own bridge, which ends the request. */
static void
scenario_gone_bridge(void)
{
	setup();
	bridge = BRIDGE_OWN;
	model.drop = 1;
	model.fate = FATE_GONE;
	expect_cut_off();
}

/* So is one whose pending transactions never end. */
static void
scenario_pending_bridge(void)
{
	setup();
	bridge = BRIDGE_OWN;
	model.drop = 1;
	model.fate = FATE_HUNG;
	pending_ticks = TEST_PENDING_FOREVER;
	expect_cut_off();
}

/* A controller that shows enough by itself leaves its bridge alone. */
static void
scenario_bridge_unneeded(void)
{
	int error;

	setup();
	bridge = BRIDGE_OWN;

	/* The request ends as it does without a bridge. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(bridge_writes == 0);
}

/* A bridge that another function needs is not written at all. */
static void
scenario_bridge_shared(void)
{
	setup();
	bridge = BRIDGE_SHARED;
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = still_shared;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* Looks at the bridge another function needs, then at the waiting request. */
static void
still_shared(void)
{
	CHECK(bridge_writes == 0);
	still_gone();
}

/* A bridge that reads as all ones proves nothing. */
static void
scenario_bridge_gone(void)
{
	bridge_proves_nothing(BRIDGE_GONE);
}

/* Nor does one that reads as all zeros. */
static void
scenario_bridge_zero(void)
{
	bridge_proves_nothing(BRIDGE_ZERO);
}

/* Nor one whose bus master bit stays set. */
static void
scenario_bridge_stuck(void)
{
	bridge_proves_nothing(BRIDGE_STUCK);
}

/* Nor one that is open again after the wait. */
static void
scenario_bridge_returns(void)
{
	bridge_proves_nothing(BRIDGE_RETURNS);
}

/* Loses a command of a gone controller below such a bridge, and expects the request to wait for good. */
static void
bridge_proves_nothing(
	enum bridge_kind kind)
{
	setup();
	bridge = kind;
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = still_gone;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* Expects the request to end only behind the closed bridge, which stays closed. */
static void
expect_cut_off(void)
{
	int error;

	/* The request ends with its own timeout, once. */
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(revoked_at_end == 1);

	/* The bridge was closed once and named once, and stayed closed. */
	CHECK(bridge_writes == 1);
	CHECK(bridge_logged == 1);
	CHECK((bridge_command & NVME_PCI_COMMAND_MASTER) == 0);

	/* The pages came back only after the settle time, with no write left on the way. */
	CHECK(ticks_at_end - bridge_off >= TEST_SETTLE_TICKS);
	CHECK(late_write == 0);

	/* The rest is refused, and the bridge is not written again. */
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
	CHECK(bridge_writes == 1);
}

/* Flushes the disk and reports what the submission answered. */
static int
request_flush(void)
{
	struct bio bio;
	int error;

	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = BIO_FLUSH;
	bio.b_disk = &medium;

	/* Runs it to its end. */
	request_ended = 0;
	request_error = 0;
	error = nvme_disk_submit(&medium, &bio);
	CHECK(held == 0);
	return error;
}

/* Writes pages of the caller's own memory to the disk and reports what the submission answered. */
static int
request(void)
{
	static uint64_t pages[2U * TEST_COMMAND_PAGES + 1U];
	struct bio bio;
	unsigned index;
	int error;

	/* Describes a write whose data is pages the controller reads itself. */
	for (index = 0; index < request_page_count; index++)
		pages[index] = (uint64_t)(uintptr_t)request_page;
	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = BIO_WRITE;
	bio.b_disk = &medium;
	bio.b_mapped_block = 8U;
	bio.b_block_count = 8U * request_page_count;
	bio.b_pages = pages;
	bio.b_page_count = request_page_count;

	/* Runs it to its end. */
	request_ended = 0;
	request_error = 0;
	error = nvme_disk_submit(&medium, &bio);
	CHECK(held == 0);
	return error;
}

/* Checks that the disk refuses every later request at once. */
static void
expect_refused(void)
{
	unsigned index;
	int error;

	/* None of them gets as far as the controller. */
	for (index = 0; index < 3U; index++) {
		error = request();
		CHECK(error == ENXIO);
		CHECK(request_ended == 0);
	}
}

/* Checks that the recovery was not tried more than once in a command's timeout. */
static void
expect_patient(void)
{
	uint64_t timeouts;

	timeouts = (ticks - dropped_at) / TEST_COMMAND_TICKS;
	CHECK(master_offs <= timeouts + 1U);
}

/*
 * The controller's model.
 */

/* Lets time pass, runs the model, and ends the scenario that waits too long. */
static void
time_passes(
	unsigned amount)
{
	void (*look)(void);
	unsigned index;

	ticks += amount;

	/* A write the bridge let through arrives while the request still holds its pages. */
	if (late_write != 0 && ticks >= late_write) {
		late_write = 0;
		CHECK(request_ended == 0);
	}

	/* The late interrupt handler ends. */
	if (handler_ends != 0 && ticks >= handler_ends) {
		handler_ends = 0;
		controller_state.irq_busy = 0;
	}

	/* Another request's recovery starts: the slots come free and the waiters are stopped. */
	if (gate_start != 0 && ticks >= gate_start) {
		gate_start = 0;
		controller_state.io_fault = ETIMEDOUT;
		controller_state.io_recovery_needed = 1;
		controller_state.io_recovery_busy = 1;
		controller_state.stopping = 1;
		for (index = 0; index < controller_state.io_slot_count; index++)
			controller_state.io_slots[index].state = NVME_IO_SLOT_FREE;
		waitq_wake_all(&controller_state.io_state_waitq);
	}

	/* It ends with the queue online again and a flush admitted ahead. */
	if (gate_online != 0 && ticks >= gate_online) {
		gate_online = 0;
		controller_state.io_fault = 0;
		controller_state.io_recovery_needed = 0;
		controller_state.io_recovery_busy = 0;
		controller_state.stopping = 0;
		controller_state.io_flush_active = 1;
		waitq_wake_all(&controller_state.io_state_waitq);
	}

	/* That flush ends. */
	if (gate_open != 0 && ticks >= gate_open) {
		gate_open = 0;
		controller_state.io_flush_active = 0;
		waitq_wake_all(&controller_state.io_state_waitq);
	}

	/* The other thread's recovery ends and wakes the waiters. */
	if (recovery_ends != 0 && ticks >= recovery_ends) {
		recovery_ends = 0;
		controller_state.io_recovery_busy = 0;
		controller_state.io_recovery_needed = 0;
		waitq_wake_all(&controller_state.io_state_waitq);
	}

	/* The other request gives its slot back, while this one still waits. */
	if (owner_ends != 0 && ticks >= owner_ends) {
		owner_ends = 0;
		CHECK(request_ended == 0);
		controller_state.io_owned--;
		waitq_wake_all(&controller_state.io_state_waitq);
	}

	/* The model runs where an interrupt could be taken. */
	if (held != 0 || model_running)
		return;
	model_running = 1;
	model_step();
	model_running = 0;

	/* A request that waits past the limit is the scenario's to judge, once. */
	if (dropped_at != 0 && ticks - dropped_at >= TEST_LIMIT_TICKS) {
		look = at_limit;
		at_limit = NULL;
		if (look != NULL)
			look();

		/* One that nobody expects to wait still, a second limit later, is stuck. */
		CHECK(ticks - dropped_at < 2U * TEST_LIMIT_TICKS || request_ended != 0);
	}
}

/* Does what the controller would have done since the last step. */
static void
model_step(void)
{
	struct drv_nvme_command *command;
	unsigned index;
	uint16_t status;
	int answered;

	/* A controller that is gone answers every read with all ones. */
	if (model.state == FATE_GONE) {
		for (index = 0; index < sizeof(registers) / sizeof(registers[0]); index++)
			registers[index] = UINT32_MAX;
		return;
	}

	/* A hung one does nothing. */
	if (model.state == FATE_HUNG)
		return;

	/* One that fell does nothing until the enable bit is off. */
	if (model.state == FATE_FELL &&
	    (*model_register(DRV_NVME_REG_CC) & DRV_NVME_CC_ENABLE) != 0)
		return;

	/* The enable bit off resets it. */
	if ((*model_register(DRV_NVME_REG_CC) & DRV_NVME_CC_ENABLE) == 0) {
		/* One that is slow to stop keeps its ready bit a while. */
		if (model.enabled && stop_delay != 0) {
			if (stop_at == 0)
				stop_at = ticks + stop_delay;
			if (ticks < stop_at)
				return;
		}

		stop_at = 0;
		model_reset();
		return;
	}

	/* One that does not start again stays without its ready bit. */
	if (never_ready && !model.enabled)
		return;

	/* One that is slow to start sets its ready bit a while later. */
	if (!model.enabled && start_delay != 0) {
		if (start_at == 0)
			start_at = ticks + start_delay;
		if (ticks < start_at)
			return;
		start_at = 0;
	}

	/* The enable bit on starts it with the admin queue the registers name. */
	if (!model.enabled) {
		model.enabled = 1;
		model.admin.submission = (void *)(uintptr_t)*(uint64_t *)(void *)model_register(DRV_NVME_REG_ASQ);
		model.admin.completion = (void *)(uintptr_t)*(uint64_t *)(void *)model_register(DRV_NVME_REG_ACQ);
		model.admin.depth = (*model_register(DRV_NVME_REG_AQA) & 0xfffU) + 1U;
		model.admin.phase = 1;
		*model_register(DRV_NVME_REG_CSTS) = DRV_NVME_CSTS_READY;
	}

	/* A normal shutdown asked for completes at once. */
	if ((*model_register(DRV_NVME_REG_CC) & DRV_NVME_CC_SHN_MASK) != 0U && !shutdown_ignored)
		*model_register(DRV_NVME_REG_CSTS) |= NVME_CSTS_SHST_COMPLETE;

	/* It reaches the queues only while it may master the bus. */
	if ((command_word & NVME_PCI_COMMAND_MASTER) == 0)
		return;

	/* Runs the admin commands. */
	answered = 0;
	while (model.admin.head != *model_register(DRV_NVME_REG_DOORBELL_BASE)) {
		/* One that is slow takes its time for each. */
		if (admin_delay != 0) {
			if (admin_at == 0)
				admin_at = ticks + admin_delay;
			if (ticks < admin_at)
				break;
			admin_at = 0;
		}

		command = &model.admin.submission[model.admin.head];
		model.admin.head = (model.admin.head + 1U) % model.admin.depth;
		model_admin(command);
		model_answer(&model.admin, 0, (uint16_t)(command->cdw0 >> 16), 0);
		answered = 1;
	}

	/* Runs the I/O commands, and meets its fate at the one it leaves unanswered. */
	while (model.io.depth != 0 && model.io.head != *model_register(DRV_NVME_REG_DOORBELL_BASE + 8U)) {
		command = &model.io.submission[model.io.head];
		model.io.head = (model.io.head + 1U) % model.io.depth;
		if (model.drop != 0) {
			model.drop--;
			model.state = model.fate;
			dropped_at = ticks;

			/* One that falls clears its ready bit with the command. */
			if (model.state == FATE_FELL)
				*model_register(DRV_NVME_REG_CSTS) = 0;
			break;
		}

		/* A flush moves nothing; a write moves the caller's page. */
		status = 0;
		if ((command->cdw0 & 0xffU) == DRV_NVME_NVM_FLUSH) {
			flushes_seen++;
			if (flush_times != 0) {
				status = flush_status;
				if (flush_times != UINT32_MAX)
					flush_times--;
			}
		} else {
			CHECK(command->prp1 == (uint64_t)(uintptr_t)request_page);
			writes_seen++;
			if (write_skip != 0) {
				write_skip--;
			} else if (write_times != 0) {
				status = write_status;
				if (write_times != UINT32_MAX)
					write_times--;
			}
		}
		model_answer(&model.io, NVME_IO_QUEUE_ID, (uint16_t)(command->cdw0 >> 16), status);
		answered = 1;
	}

	/* Raises its interrupt for the answers. */
	if (answered && (message_control & NVME_PCI_MSI_ENABLE) != 0)
		(void)nvme_irq(&controller_state);
}

/* Puts the controller back to the state after a reset, answering again whatever it was before. */
static void
model_reset(void)
{
	/* One that was gone also lost its configuration. */
	if (model.state == FATE_GONE) {
		command_word = 0;
		message_control = 0;
		*model_register(DRV_NVME_REG_CC) = 0;
	}

	/* The queues and the status start over. */
	model.state = FATE_SOUND;
	model.enabled = 0;
	kern_memset(&model.admin, 0, sizeof(model.admin));
	kern_memset(&model.io, 0, sizeof(model.io));
	*model_register(DRV_NVME_REG_CSTS) = 0;
	*model_register(DRV_NVME_REG_DOORBELL_BASE) = 0;
	*model_register(DRV_NVME_REG_DOORBELL_BASE + 8U) = 0;
}

/* Does what one admin command asks. */
static void
model_admin(
	struct drv_nvme_command *command)
{
	/* The opcode says which. */
	switch (command->cdw0 & 0xffU) {
	case DRV_NVME_ADMIN_IDENTIFY:
		model_identify(command);
		break;
	case DRV_NVME_ADMIN_SET_FEATURES:
		break;
	case DRV_NVME_ADMIN_CREATE_IO_CQ:
		model.io.completion = (void *)(uintptr_t)command->prp1;
		model.io.phase = 1;
		break;
	case DRV_NVME_ADMIN_CREATE_IO_SQ:
		model.io.submission = (void *)(uintptr_t)command->prp1;
		model.io.depth = (command->cdw10 >> 16) + 1U;
		break;
	default:
		CHECK(!"an admin command the model does not know");
		break;
	}
}

/* Describes the controller, its one namespace, or that namespace's size. */
static void
model_identify(
	struct drv_nvme_command *command)
{
	uint8_t *page;

	page = (uint8_t *)(uintptr_t)command->prp1;

	/* The selector says which page. */
	switch (command->cdw10 & 0xffU) {
	case DRV_NVME_IDENTIFY_CONTROLLER:
		/* Queue entries of 64 and 16 bytes, one namespace. */
		page[512] = 0x66U;
		page[513] = 0x44U;
		page[516] = 1U;
		break;
	case DRV_NVME_IDENTIFY_ACTIVE_LIST:
		page[0] = 1U;
		break;
	case DRV_NVME_IDENTIFY_NAMESPACE:
		/* 65536 blocks of 512 bytes, all of them usable. */
		page[2] = 1U;
		page[10] = 1U;
		page[130] = 9U;
		break;
	default:
		CHECK(!"an identify page the model does not know");
		break;
	}
}

/* Writes the completion of one command: its status, the type above the code, 0 for a success. */
static void
model_answer(
	struct model_queue *queue,
	unsigned queue_id,
	uint16_t command_id,
	uint16_t status)
{
	struct drv_nvme_completion *entry;

	/* The phase bit, written last, makes the entry new. */
	entry = &queue->completion[queue->tail];
	entry->result = 0;
	entry->reserved = 0;
	entry->submission_head = (uint16_t)queue->head;
	entry->submission_id = (uint16_t)queue_id;
	entry->command_id = command_id;
	entry->status = (uint16_t)((status << 1) | queue->phase);

	/* The phase turns over at the end of the queue. */
	queue->tail++;
	if (queue->tail == queue->depth) {
		queue->tail = 0;
		queue->phase ^= 1U;
	}
}

/* Finds one register of the window. */
static uint32_t *
model_register(
	size_t offset)
{
	return &registers[offset / sizeof(uint32_t)];
}

/* Says whether transactions of the function are still pending. */
static int
pending_now(void)
{
	/* A controller that leaves no command unanswered has none. */
	if (pending_ticks == 0)
		return 0;

	/* They end that long after the bus master was first turned off. */
	if (first_off == 0)
		return 1;

	return ticks - first_off < pending_ticks;
}

/*
 * The PCI bus: a controller that is gone reads as all ones and takes no write.
 */

int
drv_pci_device_config_read16(
	struct drv_pci_device *device,
	unsigned offset,
	uint16_t *value)
{
	/* The bridge answers for itself. */
	if (device == (struct drv_pci_device *)(void *)&bridge) {
		CHECK(offset == TEST_VENDOR_OFFSET || offset == NVME_PCI_COMMAND);

		/* Something opens it again a while after it was closed. */
		if (bridge == BRIDGE_RETURNS && ticks - bridge_off >= 50U)
			bridge_command |= NVME_PCI_COMMAND_MASTER;

		if (bridge == BRIDGE_GONE)
			*value = UINT16_MAX;
		else if (bridge == BRIDGE_ZERO)
			*value = 0;
		else if (offset == TEST_VENDOR_OFFSET)
			*value = TEST_VENDOR;
		else
			*value = bridge_command;

		return 0;
	}

	/* Only these registers are the driver's to read. */
	CHECK(offset == TEST_VENDOR_OFFSET ||
	    offset == NVME_PCI_COMMAND ||
	    offset == TEST_CAPABILITY + NVME_PCI_MESSAGE_CONTROL ||
	    offset == TEST_DEVICE_STATUS);
	if (offset == TEST_DEVICE_STATUS)
		status_reads++;

	if (model.state == FATE_GONE)
		*value = UINT16_MAX;
	else if (config_zero)
		*value = 0;
	else if (offset == TEST_VENDOR_OFFSET)
		*value = TEST_VENDOR;
	else if (offset == NVME_PCI_COMMAND)
		*value = command_word;
	else if (offset == TEST_DEVICE_STATUS)
		*value = pending_now() ? TEST_PENDING : 0;
	else
		*value = message_control;

	return 0;
}

uint16_t
drv_pci_device_vendor(
	const struct drv_pci_device *device)
{
	(void)device;
	return TEST_VENDOR;
}

int
drv_pci_device_set_driver_data(
	struct drv_pci_device *device,
	void *data)
{
	(void)device;
	(void)data;
	return 0;
}

int
drv_pci_device_config_write16(
	struct drv_pci_device *device,
	unsigned offset,
	uint16_t value)
{
	(void)device;
	CHECK(offset == TEST_CAPABILITY + NVME_PCI_MESSAGE_CONTROL);
	if (model.state != FATE_GONE)
		message_control = value;

	return 0;
}

int
drv_pci_device_find_capability(
	struct drv_pci_device *device,
	uint8_t id,
	unsigned *offset)
{
	(void)device;
	CHECK(id == NVME_PCI_MSI_CAPABILITY || id == 0x10U);
	if (id == NVME_PCI_MSI_CAPABILITY) {
		*offset = TEST_CAPABILITY;
	} else {
		if (no_express)
			return ENOENT;
		*offset = TEST_EXPRESS_CAPABILITY;
	}

	return model.state == FATE_GONE ? ENOENT : 0;
}

int
drv_pci_device_set_bus_master(
	struct drv_pci_device *device,
	bool on)
{
	/* The bridge is only ever closed by the driver. */
	if (device == (struct drv_pci_device *)(void *)&bridge) {
		CHECK(!on);
		bridge_writes++;

		/* One that does not obey keeps what it had. */
		if (bridge == BRIDGE_GONE || bridge == BRIDGE_ZERO || bridge == BRIDGE_STUCK)
			return 0;

		/* A write it had taken before is still on the way for a while. */
		bridge_command &= (uint16_t)~NVME_PCI_COMMAND_MASTER;
		bridge_off = ticks;
		late_write = ticks + 80U;
		return 0;
	}

	if (on) {
		master_ons++;
		pending_at_on = pending_now();
	} else {
		master_offs++;
		if (first_off == 0)
			first_off = ticks;
	}

	/* A write to a controller that is gone is lost. */
	if (model.state == FATE_GONE)
		return 0;
	command_word &= (uint16_t)~NVME_PCI_COMMAND_MASTER;
	if (on)
		command_word |= NVME_PCI_COMMAND_MASTER;

	return 0;
}

struct drv_pci_bus *
drv_pci_device_bus(
	const struct drv_pci_device *device)
{
	(void)device;
	return (struct drv_pci_bus *)(void *)&bridge_command;
}

struct drv_pci_device *
drv_pci_bus_bridge(
	const struct drv_pci_bus *bus)
{
	(void)bus;
	if (bridge == BRIDGE_NONE)
		return NULL;

	return (struct drv_pci_device *)(void *)&bridge;
}

int
drv_pci_bus_foreach_device(
	struct drv_pci_bus *bus,
	drv_pci_device_iterator_t function,
	void *argument)
{
	unsigned functions;
	unsigned index;
	int error;

	(void)bus;

	/* The controller, and on a shared bridge one function more. */
	functions = 1U;
	if (bridge == BRIDGE_SHARED)
		functions = 2U;

	/* Visits them until one ends the walk. */
	for (index = 0; index < functions; index++) {
		error = function((struct drv_pci_device *)(void *)&model, argument);
		if (error != 0)
			return error;
	}

	return 0;
}

void
drv_pci_device_address(
	const struct drv_pci_device *device,
	struct drv_pci_address *address)
{
	(void)device;
	kern_memset(address, 0, sizeof(*address));
}

struct drv_dma_device *
drv_pci_device_dma(
	struct drv_pci_device *device)
{
	(void)device;
	return (void *)&model;
}

/*
 * DMA memory: a bus address is the pointer.
 */

int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t size,
	size_t alignment,
	struct drv_dma_buffer *buffer)
{
	(void)device;
	size = (size + alignment - 1U) & ~(alignment - 1U);
	buffer->address = aligned_alloc(alignment, size);
	CHECK(buffer->address != NULL);
	buffer->device_address = (uint64_t)(uintptr_t)buffer->address;
	buffer->size = size;
	return 0;
}

void
drv_dma_free_coherent(
	struct drv_dma_device *device,
	struct drv_dma_buffer *buffer)
{
	(void)device;

	/* No access may be on the way to memory that goes back. */
	CHECK(pending_now() == 0);
	free(buffer->address);
	buffer->address = NULL;
	frees++;
}

int
drv_dma_physical_address(
	struct drv_dma_device *device,
	uint64_t paddr,
	size_t size,
	unsigned device_address_bits,
	uint64_t *bus_address)
{
	(void)device;
	(void)size;
	(void)device_address_bits;
	*bus_address = paddr;
	return 0;
}

int
drv_dma_device_is_coherent(
	const struct drv_dma_device *device)
{
	(void)device;
	return 1;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *memory)
{
	free(memory);
}

/*
 * The disk layer.
 */

struct disk *
disk_alloc(void)
{
	return &medium;
}

int
disk_alloc_nvme_name(
	struct disk *disk,
	unsigned controller,
	uint32_t namespace_id)
{
	(void)disk;
	(void)controller;
	(void)namespace_id;
	return 0;
}

void
disk_set_identity(
	struct disk *disk,
	const struct disk_identity *identity)
{
	(void)disk;
	(void)identity;
}

void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	(void)disk;
	(void)kind;
}

int
disk_create(
	struct disk *disk)
{
	(void)disk;

	/* A request of the new disk may already meet a failure that lasts. */
	if (give_up_in_create)
		nvme_io_quarantine(&controller_state, EIO, 0);

	return 0;
}

void
disk_flush_succeeded(
	struct disk *disk)
{
	CHECK(disk == &medium);
	covered_told++;
}

void
disk_media_gone(
	struct disk *disk)
{
	/* It takes locks of its own and posts events, so no spinlock may be held. */
	CHECK(held == 0);

	/* Without a disk there is nothing to do. */
	if (disk == NULL)
		return;
	CHECK(disk == &medium);
	disk->d_media_revoked = 1;
	gone_told++;
}

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	(void)bio;
	request_moved = transferred;
	request_ended++;
	request_error = error;
	master_at_end = (command_word & NVME_PCI_COMMAND_MASTER) != 0;
	revoked_at_end = medium.d_media_revoked != 0;
	ticks_at_end = ticks;
	pending_at_end = pending_now();
}

/*
 * The rest of the kernel, for the one thread that runs here.
 */

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(held > 0);
	held--;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	queue->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

/* Sleeps until a wake or the deadline, with the condition lock let go. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	int error;

	(void)condition_lock;
	(void)flags;
	CHECK(held == 1);
	held--;

	/* Time passes until something ends the sleep. */
	error = 0;
	while (queue->sequence == observed) {
		if (deadline != 0 && ticks >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		time_passes(1);
	}

	held++;
	return error;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
}

int
kern_thread_in_idle(void)
{
	return 0;
}

void
kern_thread_yield(void)
{
	/* Something turns the bus master on again while the driver waits. */
	if (master_returns && master_offs != 0)
		command_word |= NVME_PCI_COMMAND_MASTER;

	time_passes(1);
}

uint64_t
clock_ticks(void)
{
	/* A stopped clock gives the same tick at every read. */
	if (stopped_at != 0)
		return stopped_at;

	time_passes(1);
	return ticks;
}

/* A tick is a millisecond here. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t amount)
{
	return amount;
}

/* The sleep's watch: keeps the longest time between two steps the driver told of. */
void
kern_sleep_progress(void)
{
	if (ticks - watch_told > watch_longest)
		watch_longest = ticks - watch_told;
	watch_told = ticks;
}

bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	(void)counter;
	(void)frequency_hz;
	return false;
}

void *
kern_boot_handoff(
	const char *name)
{
	(void)name;
	return NULL;
}

void
kern_compiler_barrier(void)
{
}

void
kern_io_barrier(void)
{
}

void
kern_io_read_barrier(void)
{
}

void
kern_io_write_barrier(void)
{
}

void
kern_logf(
	const char *format,
	...)
{
	if (strstr(format, "I/O recovery failed") != NULL)
		failures_logged++;
	if (strstr(format, "no longer passes its accesses") != NULL)
		bridge_logged++;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}
