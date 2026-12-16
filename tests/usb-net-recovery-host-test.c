/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the USB network adapter recovery decisions on the host.
 *
 * The expected values below are worked out by hand from the rules in
 * include/drivers/usb/usb-net-recovery.h: which refusal needs a restart,
 * when an attempt is due, when a recovery ends and which attempts are
 * told.  They are not taken from the output of the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-net-recovery-host-test.c -o build/tmp/usb-net-recovery-host-test
 *   build/tmp/usb-net-recovery-host-test
 *
 * The last line is "usb-net-recovery-host-test: PASS".
 */

#include <drivers/usb/usb-net-recovery.h>

#include <stdio.h>
#include <string.h>

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* Records one check of the table below. */
static void
check(
	const char *name,
	unsigned long long got,
	unsigned long long want)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL %s: got %llu want %llu\n", name, got, want);
}

/*
 * R1: the classification of a refused submission.
 *
 * 0 is accepted.  EBUSY, ENOMEM, EAGAIN and ENOBUFS are a short resource, so
 * WAIT.  ENETDOWN is DOWN.  EPIPE, EIO, ENODEV, ETIMEDOUT and EINVAL are
 * RECOVER.
 */
static void
test_refusal(void)
{
	check("R1 0", drv_usb_net_refusal(0), DRV_USB_NET_REFUSAL_NONE);
	check("R1 EBUSY", drv_usb_net_refusal(EBUSY), DRV_USB_NET_REFUSAL_WAIT);
	check("R1 ENOMEM", drv_usb_net_refusal(ENOMEM), DRV_USB_NET_REFUSAL_WAIT);
	check("R1 EAGAIN", drv_usb_net_refusal(EAGAIN), DRV_USB_NET_REFUSAL_WAIT);
	check("R1 ENOBUFS", drv_usb_net_refusal(ENOBUFS), DRV_USB_NET_REFUSAL_WAIT);
	check("R1 ENETDOWN", drv_usb_net_refusal(ENETDOWN), DRV_USB_NET_REFUSAL_DOWN);
	check("R1 EPIPE", drv_usb_net_refusal(EPIPE), DRV_USB_NET_REFUSAL_RECOVER);
	check("R1 EIO", drv_usb_net_refusal(EIO), DRV_USB_NET_REFUSAL_RECOVER);
	check("R1 ENODEV", drv_usb_net_refusal(ENODEV), DRV_USB_NET_REFUSAL_RECOVER);
	check("R1 ETIMEDOUT", drv_usb_net_refusal(ETIMEDOUT), DRV_USB_NET_REFUSAL_RECOVER);
	check("R1 EINVAL", drv_usb_net_refusal(EINVAL), DRV_USB_NET_REFUSAL_RECOVER);
}

/*
 * R2: the first ask makes the recovery wanted and due at once; the second
 * ask changes neither the due time nor the answer of "newly".
 */
static void
test_ask(void)
{
	struct drv_usb_net_recovery recovery;
	int newly;

	memset(&recovery, 0, sizeof(recovery));
	recovery.tries = 7;

	newly = drv_usb_net_recovery_ask(&recovery, 100);
	check("R2 first newly", (unsigned long long)newly, 1);
	check("R2 first wanted", recovery.wanted, 1);
	check("R2 first tries", recovery.tries, 0);
	check("R2 first due", recovery.due, 100);
	check("R2 first asked", recovery.asked, 1);

	recovery.asked = 0;
	newly = drv_usb_net_recovery_ask(&recovery, 200);
	check("R2 second newly", (unsigned long long)newly, 0);
	check("R2 second wanted", recovery.wanted, 1);
	check("R2 second due", recovery.due, 100);
	check("R2 second asked", recovery.asked, 1);
}

/*
 * R3: the state.  Nothing wanted is IDLE.  With the due time at 100, tick
 * 99 is LATER and ticks 100 and 101 are DUE.
 */
static void
test_state(void)
{
	struct drv_usb_net_recovery recovery;

	memset(&recovery, 0, sizeof(recovery));
	check("R3 idle", drv_usb_net_recovery_state(&recovery, 1000), DRV_USB_NET_RECOVERY_IDLE);

	recovery.wanted = 1;
	recovery.due = 100;
	check("R3 99", drv_usb_net_recovery_state(&recovery, 99), DRV_USB_NET_RECOVERY_LATER);
	check("R3 100", drv_usb_net_recovery_state(&recovery, 100), DRV_USB_NET_RECOVERY_DUE);
	check("R3 101", drv_usb_net_recovery_state(&recovery, 101), DRV_USB_NET_RECOVERY_DUE);
}

/*
 * R4: take.
 *
 * Nothing wanted gives 0.  An interface that is no longer up gives 0 and
 * zeroes everything.  Before the due time it gives 0 and changes nothing.
 * At and after the due time it gives 1, counts the attempt and clears asked;
 * a second take gives attempt 2.  The count stops at UINT_MAX.
 */
static void
test_take(void)
{
	struct drv_usb_net_recovery recovery;
	unsigned tries;
	int run;

	memset(&recovery, 0, sizeof(recovery));
	tries = 99;
	run = drv_usb_net_recovery_take(&recovery, 1, 1000, &tries);
	check("R4 idle run", (unsigned long long)run, 0);
	check("R4 idle tries untouched", tries, 99);

	recovery.wanted = 1;
	recovery.asked = 1;
	recovery.tries = 3;
	recovery.due = 50;
	run = drv_usb_net_recovery_take(&recovery, 0, 1000, &tries);
	check("R4 down run", (unsigned long long)run, 0);
	check("R4 down wanted", recovery.wanted, 0);
	check("R4 down asked", recovery.asked, 0);
	check("R4 down tries", recovery.tries, 0);
	check("R4 down due", recovery.due, 0);

	recovery.wanted = 1;
	recovery.asked = 1;
	recovery.tries = 3;
	recovery.due = 100;
	run = drv_usb_net_recovery_take(&recovery, 1, 99, &tries);
	check("R4 early run", (unsigned long long)run, 0);
	check("R4 early tries", recovery.tries, 3);
	check("R4 early asked", recovery.asked, 1);
	check("R4 early wanted", recovery.wanted, 1);

	run = drv_usb_net_recovery_take(&recovery, 1, 100, &tries);
	check("R4 due run", (unsigned long long)run, 1);
	check("R4 due tries out", tries, 4);
	check("R4 due tries", recovery.tries, 4);
	check("R4 due asked", recovery.asked, 0);

	run = drv_usb_net_recovery_take(&recovery, 1, 500, &tries);
	check("R4 again run", (unsigned long long)run, 1);
	check("R4 again tries out", tries, 5);

	recovery.tries = UINT_MAX;
	run = drv_usb_net_recovery_take(&recovery, 1, 500, &tries);
	check("R4 top run", (unsigned long long)run, 1);
	check("R4 top tries out", tries, UINT_MAX);
	check("R4 top tries", recovery.tries, UINT_MAX);
}

/*
 * R5: settle with interval I.
 *
 * A success with nothing asked ends the recovery and zeroes everything.  A
 * success with an ask keeps it wanted and due now + I.  A failure keeps it
 * wanted, due now + I, tries unchanged.  A sum that would overflow stops at
 * UINT64_MAX.
 */
static void
test_settle(void)
{
	struct drv_usb_net_recovery recovery;
	int done;

	memset(&recovery, 0, sizeof(recovery));
	recovery.wanted = 1;
	recovery.asked = 0;
	recovery.tries = 2;
	recovery.due = 40;
	done = drv_usb_net_recovery_settle(&recovery, 0, 1000, 5000);
	check("R5 ok done", (unsigned long long)done, 1);
	check("R5 ok wanted", recovery.wanted, 0);
	check("R5 ok asked", recovery.asked, 0);
	check("R5 ok tries", recovery.tries, 0);
	check("R5 ok due", recovery.due, 0);

	recovery.wanted = 1;
	recovery.asked = 1;
	recovery.tries = 2;
	recovery.due = 40;
	done = drv_usb_net_recovery_settle(&recovery, 0, 1000, 5000);
	check("R5 asked done", (unsigned long long)done, 0);
	check("R5 asked wanted", recovery.wanted, 1);
	check("R5 asked due", recovery.due, 6000);

	recovery.wanted = 1;
	recovery.asked = 0;
	recovery.tries = 2;
	recovery.due = 40;
	done = drv_usb_net_recovery_settle(&recovery, EIO, 1000, 5000);
	check("R5 fail done", (unsigned long long)done, 0);
	check("R5 fail wanted", recovery.wanted, 1);
	check("R5 fail due", recovery.due, 6000);
	check("R5 fail tries", recovery.tries, 2);

	done = drv_usb_net_recovery_settle(&recovery, EIO, UINT64_MAX - 1, 5);
	check("R5 overflow done", (unsigned long long)done, 0);
	check("R5 overflow due", recovery.due, UINT64_MAX);
}

/*
 * R6: which attempts are told.  Attempt 0 is not, 1 is, 2 to 9 are not,
 * 10 is, 11 is not, 20 is.
 */
static void
test_tell(void)
{
	unsigned tries;

	check("R6 0", (unsigned long long)drv_usb_net_recovery_tell(0), 0);
	check("R6 1", (unsigned long long)drv_usb_net_recovery_tell(1), 1);
	for (tries = 2; tries <= 9; tries++)
		check("R6 2..9", (unsigned long long)drv_usb_net_recovery_tell(tries), 0);
	check("R6 10", (unsigned long long)drv_usb_net_recovery_tell(10), 1);
	check("R6 11", (unsigned long long)drv_usb_net_recovery_tell(11), 0);
	check("R6 20", (unsigned long long)drv_usb_net_recovery_tell(20), 1);
}

/*
 * R7: a whole recovery with a 5000 tick interval.
 *
 * Ask at 0; take at 0 is attempt 1; it fails at 10, so the next is due at
 * 5010: LATER at 10 and 5009, DUE at 5010.  Attempt 2 at 5010 succeeds and
 * nothing asked meanwhile, so the state is IDLE.
 */
static void
test_sequence(void)
{
	struct drv_usb_net_recovery recovery;
	unsigned tries;
	int run;
	int done;

	memset(&recovery, 0, sizeof(recovery));
	drv_usb_net_recovery_ask(&recovery, 0);

	run = drv_usb_net_recovery_take(&recovery, 1, 0, &tries);
	check("R7 take 1 run", (unsigned long long)run, 1);
	check("R7 take 1 tries", tries, 1);

	done = drv_usb_net_recovery_settle(&recovery, EIO, 10, 5000);
	check("R7 settle 1", (unsigned long long)done, 0);
	check("R7 state 10", drv_usb_net_recovery_state(&recovery, 10), DRV_USB_NET_RECOVERY_LATER);
	check("R7 state 5009", drv_usb_net_recovery_state(&recovery, 5009), DRV_USB_NET_RECOVERY_LATER);
	check("R7 state 5010", drv_usb_net_recovery_state(&recovery, 5010), DRV_USB_NET_RECOVERY_DUE);

	run = drv_usb_net_recovery_take(&recovery, 1, 5010, &tries);
	check("R7 take 2 run", (unsigned long long)run, 1);
	check("R7 take 2 tries", tries, 2);

	done = drv_usb_net_recovery_settle(&recovery, 0, 5020, 5000);
	check("R7 settle 2", (unsigned long long)done, 1);
	check("R7 idle", drv_usb_net_recovery_state(&recovery, 5020), DRV_USB_NET_RECOVERY_IDLE);
}

/*
 * R8: an ask made while an attempt runs is not lost.
 *
 * Ask at 0, take at 0, ask again at 5 (the attempt is running), settle with
 * success at 10: the recovery is not over (0), it stays wanted, and it is
 * LATER at 10 and 5009; it can be taken again at its due time 5010.
 */
static void
test_ask_during_attempt(void)
{
	struct drv_usb_net_recovery recovery;
	unsigned tries;
	int run;
	int done;

	memset(&recovery, 0, sizeof(recovery));
	drv_usb_net_recovery_ask(&recovery, 0);
	run = drv_usb_net_recovery_take(&recovery, 1, 0, &tries);
	check("R8 take 1 run", (unsigned long long)run, 1);

	drv_usb_net_recovery_ask(&recovery, 5);
	done = drv_usb_net_recovery_settle(&recovery, 0, 10, 5000);
	check("R8 settle", (unsigned long long)done, 0);
	check("R8 wanted", recovery.wanted, 1);
	check("R8 state 10", drv_usb_net_recovery_state(&recovery, 10), DRV_USB_NET_RECOVERY_LATER);

	run = drv_usb_net_recovery_take(&recovery, 1, 5009, &tries);
	check("R8 take early", (unsigned long long)run, 0);
	run = drv_usb_net_recovery_take(&recovery, 1, 5010, &tries);
	check("R8 take due", (unsigned long long)run, 1);
	check("R8 take due tries", tries, 2);
}

/* R9: a reset recovery is idle, whatever it was. */
static void
test_reset(void)
{
	struct drv_usb_net_recovery recovery;

	recovery.wanted = 1;
	recovery.asked = 1;
	recovery.tries = 9;
	recovery.due = 12345;
	drv_usb_net_recovery_reset(&recovery);
	check("R9 state", drv_usb_net_recovery_state(&recovery, 100000), DRV_USB_NET_RECOVERY_IDLE);
	check("R9 asked", recovery.asked, 0);
	check("R9 tries", recovery.tries, 0);
	check("R9 due", recovery.due, 0);
}

/* R10: the constants are five seconds and every tenth attempt. */
static void
test_constants(void)
{
	check("R10 ms", DRV_USB_NET_RECOVERY_MS, 5000);
	check("R10 every", DRV_USB_NET_RECOVERY_TELL_EVERY, 10);
}

int
main(void)
{
	test_refusal();
	test_ask();
	test_state();
	test_take();
	test_settle();
	test_tell();
	test_sequence();
	test_ask_during_attempt();
	test_reset();
	test_constants();

	printf("usb-net-recovery-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("usb-net-recovery-host-test: FAIL\n");
		return 1;
	}

	printf("usb-net-recovery-host-test: PASS\n");
	return 0;
}
