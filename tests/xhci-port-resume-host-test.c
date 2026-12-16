/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the xHCI return-from-U3 decisions, the warm reset choice and the
 * command ring restart arithmetic on the host.
 *
 * After a sleep a USB 3 root port has up to 500 ms to leave U3, a USB 2 port
 * signals Resume for 20 ms and then has 20 ms to reach U0, and a port whose
 * link falls to a state it does not come back from, whose device goes away,
 * or whose time is up is lost.  A SuperSpeed link that is Inactive or in
 * Compliance is given a warm reset, and a SuperSpeed hot reset that fails is
 * followed by one.  The command ring is emptied at the halt and CRCR is
 * written on 64 bytes.  The expected values below are written from those
 * rules and from the register layout of the xHCI specification, not taken
 * from the output of the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/xhci-port-resume-host-test.c \
 *      -o build/tmp/xhci-port-resume-host-test
 *   build/tmp/xhci-port-resume-host-test
 *
 * The last line is "xhci-port-resume-host-test: PASS".
 */

#include <drivers/pci/pci-xhci-control.h>

#include <stdio.h>
#include <string.h>

/* The register layout, written out from the specification. */
#define CCS 0x00000001U
#define PED 0x00000002U
#define PR 0x00000010U
#define PP 0x00000200U
#define LWS 0x00010000U
#define CSC 0x00020000U
#define PEC 0x00040000U
#define WRC 0x00080000U
#define OCC 0x00100000U
#define PRC 0x00200000U
#define PLC 0x00400000U
#define CEC 0x00800000U
#define WPR 0x80000000U
#define PLS(n) ((uint32_t)(n) << 5)
#define SPEED(n) ((uint32_t)(n) << 10)

/* The link states, from Table 5-27. */
#define U0 0U
#define U1 1U
#define U2 2U
#define U3 3U
#define DISABLED 4U
#define RXDETECT 5U
#define INACTIVE 6U
#define POLLING 7U
#define RECOVERY 8U
#define HOT_RESET 9U
#define COMPLIANCE 10U
#define TEST 11U
#define RESUME 15U

/* The speed ids: 4 is SuperSpeed, 3 is High Speed. */
#define SS 4U
#define HS 3U

/* The steps, short. */
#define NONE DRV_XHCI_RESUME_STEP_NONE
#define WRITE_RESUME DRV_XHCI_RESUME_STEP_WRITE_RESUME
#define WRITE_U0 DRV_XHCI_RESUME_STEP_WRITE_U0
#define DONE DRV_XHCI_RESUME_STEP_DONE
#define LOST DRV_XHCI_RESUME_STEP_LOST

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* Records one check of the table below. */
static void
check(
	const char *name,
	unsigned long got,
	unsigned long want)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL %s: got %lu want %lu\n", name, got, want);
}

/* Builds a PORTSC of a connected and enabled port in a link state. */
static uint32_t
enabled(
	unsigned speed,
	unsigned link)
{
	return CCS | PED | PP | PLS(link) | SPEED(speed);
}

/* Starts a port and returns what to do; the state is kept for the next call. */
static enum drv_xhci_port_resume_step
begin(
	struct drv_xhci_port_resume *state,
	unsigned super,
	uint32_t portsc,
	uint64_t now)
{
	memset(state, 0xa5, sizeof(*state));
	return drv_xhci_port_resume_begin(state, super, portsc, now);
}

/* T1: the value that writes a link state. */
static void
test_link_value(void)
{
	uint32_t all;
	uint32_t value;

	/* Every bit set, as a port with every change pending would read. */
	all = 0xffffffffU;
	value = drv_xhci_port_link_value(all, 15U);
	check("T1 PED is not written", value & PED, 0);
	check("T1 CSC is not written", value & CSC, 0);
	check("T1 PEC is not written", value & PEC, 0);
	check("T1 WRC is not written", value & WRC, 0);
	check("T1 OCC is not written", value & OCC, 0);
	check("T1 PRC is not written", value & PRC, 0);
	check("T1 PLC is not written", value & PLC, 0);
	check("T1 CEC is not written", value & CEC, 0);
	check("T1 PR is not written", value & PR, 0);
	check("T1 WPR is not written", value & WPR, 0);
	check("T1 PP is kept", value & PP, PP);
	check("T1 PIC is kept", value & 0x0000c000U, 0x0000c000U);
	check("T1 wake enables are kept", value & 0x0e000000U, 0x0e000000U);
	check("T1 LWS is set", value & LWS, LWS);
	check("T1 link is written", value & 0x1e0U, PLS(15U));

	/* A port in U3 told U0 gets the strobe and the new state only. */
	value = drv_xhci_port_link_value(enabled(SS, U3), U0);
	check("T1 U3 to U0", value, PP | LWS);
}

/* T2: the first look at a port after the sleep. */
static void
test_begin(void)
{
	struct drv_xhci_port_resume state;

	check("T2 SS U3", begin(&state, 1, enabled(SS, U3), 100), WRITE_U0);
	check("T2 SS U3 phase", state.phase, DRV_XHCI_RESUME_PHASE_EXIT);
	check("T2 SS U3 deadline", state.deadline_ms, 600);
	check("T2 SS U3 started", state.started_ms, 100);
	check("T2 SS U3 super", state.super, 1);

	check("T2 HS U3", begin(&state, 0, enabled(HS, U3), 100), WRITE_RESUME);
	check("T2 HS U3 phase", state.phase, DRV_XHCI_RESUME_PHASE_SIGNAL);
	check("T2 HS U3 deadline", state.deadline_ms, 120);
	check("T2 HS U3 super", state.super, 0);

	check("T2 HS Resume", begin(&state, 0, enabled(HS, RESUME), 100), NONE);
	check("T2 HS Resume phase", state.phase, DRV_XHCI_RESUME_PHASE_SIGNAL);
	check("T2 HS Resume deadline", state.deadline_ms, 120);

	check("T2 SS Resume", begin(&state, 1, enabled(SS, RESUME), 100), NONE);
	check("T2 SS Resume phase", state.phase, DRV_XHCI_RESUME_PHASE_EXIT);
	check("T2 SS Resume deadline", state.deadline_ms, 600);

	check("T2 SS Recovery", begin(&state, 1, enabled(SS, RECOVERY), 100), NONE);
	check("T2 SS Recovery phase", state.phase, DRV_XHCI_RESUME_PHASE_EXIT);

	check("T2 SS U0", begin(&state, 1, enabled(SS, U0), 100), DONE);
	check("T2 SS U0 phase", state.phase, DRV_XHCI_RESUME_PHASE_END);
	check("T2 HS U0", begin(&state, 0, enabled(HS, U0), 100), DONE);
	check("T2 SS U1", begin(&state, 1, enabled(SS, U1), 100), DONE);
	check("T2 SS U2", begin(&state, 1, enabled(SS, U2), 100), DONE);

	check("T2 HS U2 is lost", begin(&state, 0, enabled(HS, U2), 100), LOST);
	check("T2 HS U2 phase", state.phase, DRV_XHCI_RESUME_PHASE_END);
	check("T2 HS U1 is lost", begin(&state, 0, enabled(HS, U1), 100), LOST);

	check("T2 no connection", begin(&state, 1, PP | PLS(RXDETECT), 100), LOST);
	check("T2 no connection in U3", begin(&state, 1, PED | PP | PLS(U3), 100), LOST);
	check("T2 connection change", begin(&state, 1, enabled(SS, U3) | CSC, 100), LOST);
	check("T2 register gone", begin(&state, 1, 0xffffffffU, 100), LOST);
	check("T2 Inactive", begin(&state, 1, enabled(SS, INACTIVE), 100), LOST);
	check("T2 RxDetect", begin(&state, 1, CCS | PED | PLS(RXDETECT), 100), LOST);
	check("T2 Polling", begin(&state, 1, enabled(SS, POLLING), 100), LOST);
	check("T2 Compliance", begin(&state, 1, enabled(SS, COMPLIANCE), 100), LOST);
	check("T2 Disabled", begin(&state, 1, enabled(SS, DISABLED), 100), LOST);
	check("T2 HS Disabled", begin(&state, 0, enabled(HS, DISABLED), 100), LOST);

	/* A U0 link with no enable is not a port that came back. */
	check("T2 U0 not enabled", begin(&state, 1, CCS | PP | PLS(U0), 100), LOST);
}

/* Follows a port through a list of times and PORTSC values; returns the step of the last one. */
static enum drv_xhci_port_resume_step
follow(
	struct drv_xhci_port_resume *state,
	uint64_t now,
	uint32_t portsc)
{
	return drv_xhci_port_resume_poll(state, portsc, now);
}

/* T3: ports with a time and a PORTSC for each look. */
static void
test_follow(void)
{
	struct drv_xhci_port_resume state;
	enum drv_xhci_port_resume_step step;
	uint64_t now;

	/* (a) A USB 3 link that comes back after 150 ms, where 20 ms would have given it up. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3a at 1 ms", follow(&state, 1001, enabled(SS, U3)), NONE);
	check("T3a at 20 ms", follow(&state, 1020, enabled(SS, U3)), NONE);
	check("T3a at 21 ms", follow(&state, 1021, enabled(SS, RECOVERY)), NONE);
	check("T3a at 149 ms", follow(&state, 1149, enabled(SS, RECOVERY)), NONE);
	check("T3a at 150 ms", follow(&state, 1150, enabled(SS, U0)), DONE);
	check("T3a phase", state.phase, DRV_XHCI_RESUME_PHASE_END);

	/* (b) A USB 3 link that stays in U3: lost at 500 ms exactly. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3b at 499 ms", follow(&state, 1499, enabled(SS, U3)), NONE);
	check("T3b at 500 ms", follow(&state, 1500, enabled(SS, U3)), LOST);
	check("T3b phase", state.phase, DRV_XHCI_RESUME_PHASE_END);

	/* A decided port stays decided. */
	check("T3b after the end", follow(&state, 1501, enabled(SS, U0)), NONE);

	/* (c) A USB 2 port: Resume for 20 ms, then U0, then 20 ms for the link. */
	check("T3c begin", begin(&state, 0, enabled(HS, U3), 1000), WRITE_RESUME);
	check("T3c at 19 ms", follow(&state, 1019, enabled(HS, RESUME)), NONE);
	check("T3c at 20 ms", follow(&state, 1020, enabled(HS, RESUME)), WRITE_U0);
	check("T3c phase", state.phase, DRV_XHCI_RESUME_PHASE_EXIT);
	check("T3c deadline", state.deadline_ms, 1040);
	check("T3c at 21 ms", follow(&state, 1021, enabled(HS, RESUME)), NONE);
	check("T3c at 22 ms", follow(&state, 1022, enabled(HS, U0)), DONE);

	/* A USB 2 port whose U0 does not come: lost 20 ms after the write. */
	begin(&state, 0, enabled(HS, U3), 1000);
	follow(&state, 1020, enabled(HS, RESUME));
	check("T3c late at 1039", follow(&state, 1039, enabled(HS, RESUME)), NONE);
	check("T3c late at 1040", follow(&state, 1040, enabled(HS, RESUME)), LOST);

	/* (d) The device goes away while waiting. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3d CCS clear", follow(&state, 1050, PP | PLS(RXDETECT)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3d CCS clear in Recovery", follow(&state, 1050, PED | PP | PLS(RECOVERY)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3d CSC", follow(&state, 1050, enabled(SS, RECOVERY) | CSC), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3d register gone", follow(&state, 1050, 0xffffffffU), LOST);

	/* (e) The link falls to a state it does not come back from. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Inactive", follow(&state, 1050, enabled(SS, INACTIVE)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Compliance", follow(&state, 1050, enabled(SS, COMPLIANCE)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e RxDetect", follow(&state, 1050, enabled(SS, RXDETECT)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Polling", follow(&state, 1050, enabled(SS, POLLING)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Disabled", follow(&state, 1050, enabled(SS, DISABLED)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Hot Reset", follow(&state, 1050, enabled(SS, HOT_RESET)), LOST);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3e Test", follow(&state, 1050, enabled(SS, TEST)), LOST);

	/* (f) The link is U0 but the port is not enabled. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3f U0 not enabled", follow(&state, 1050, CCS | PP | PLS(U0)), LOST);

	/* A USB 3 port that comes back in U1 or U2 is back; a USB 2 port in U2 is not. */
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3 SS U1", follow(&state, 1050, enabled(SS, U1)), DONE);
	begin(&state, 1, enabled(SS, U3), 1000);
	check("T3 SS U2", follow(&state, 1050, enabled(SS, U2)), DONE);
	begin(&state, 0, enabled(HS, U3), 1000);
	follow(&state, 1020, enabled(HS, RESUME));
	check("T3 HS U2", follow(&state, 1030, enabled(HS, U2)), NONE);

	/* A port that was started by the device (Recovery) and comes to U0 is back. */
	begin(&state, 1, enabled(SS, RECOVERY), 1000);
	check("T3 SS device wake", follow(&state, 1030, enabled(SS, U0)), DONE);

	/* A walk with a step of 1 ms ends in the deadline and never goes on. */
	begin(&state, 1, enabled(SS, U3), 0);
	step = NONE;
	for (now = 1; now <= 600 && step == NONE; now++)
		step = follow(&state, now, enabled(SS, U3));
	check("T3 walk step", step, LOST);
	check("T3 walk ends at 500", now - 1, 500);
}

/* T4: the choice of reset and its completion. */
static void
test_reset(void)
{
	/* The link that needs a warm reset. */
	check("T4 Inactive is warm", drv_xhci_port_reset_kind(enabled(SS, INACTIVE)), DRV_XHCI_PORT_RESET_WARM);
	check("T4 Compliance is warm", drv_xhci_port_reset_kind(enabled(SS, COMPLIANCE)), DRV_XHCI_PORT_RESET_WARM);
	check("T4 U3 is hot", drv_xhci_port_reset_kind(enabled(SS, U3)), DRV_XHCI_PORT_RESET_HOT);
	check("T4 U0 is hot", drv_xhci_port_reset_kind(enabled(SS, U0)), DRV_XHCI_PORT_RESET_HOT);
	check("T4 RxDetect is hot", drv_xhci_port_reset_kind(CCS | PLS(RXDETECT)), DRV_XHCI_PORT_RESET_HOT);
	check("T4 Polling is hot", drv_xhci_port_reset_kind(CCS | PLS(POLLING)), DRV_XHCI_PORT_RESET_HOT);

	/* The warm reset follows a SuperSpeed hot reset that failed, once. */
	check("T4 SS hot failed", drv_xhci_port_reset_try_warm(1, 0, CCS | PP | PLS(INACTIVE)), 1);
	check("T4 SS hot failed in U3", drv_xhci_port_reset_try_warm(1, 0, enabled(SS, U3)), 1);
	check("T4 warm already done", drv_xhci_port_reset_try_warm(1, 1, CCS | PP | PLS(INACTIVE)), 0);
	check("T4 USB 2 has no warm reset", drv_xhci_port_reset_try_warm(0, 0, enabled(HS, U0)), 0);
	check("T4 device gone", drv_xhci_port_reset_try_warm(1, 0, PP | PLS(RXDETECT)), 0);
	check("T4 connection changed", drv_xhci_port_reset_try_warm(1, 0, CCS | PP | CSC), 0);
	check("T4 register gone", drv_xhci_port_reset_try_warm(1, 0, 0xffffffffU), 0);

	/* The warm reset value keeps the power and starts WPR only. */
	check("T4 warm value", drv_xhci_port_warm_reset_value(0xffffffffU), PP | WPR);
	check("T4 warm value no power", drv_xhci_port_warm_reset_value(0), PP | WPR);

	/* The completion of a hot reset, which must not change. */
	check("T4 hot done", drv_xhci_port_reset_status(CCS | PED | PRC | PP), DRV_XHCI_PORT_RESET_SUCCESS);
	check("T4 hot running", drv_xhci_port_reset_status(CCS | PR | PP), DRV_XHCI_PORT_RESET_WAIT);
	check("T4 hot done with PR", drv_xhci_port_reset_status(CCS | PED | PR | PRC), DRV_XHCI_PORT_RESET_WAIT);
	check("T4 hot not enabled", drv_xhci_port_reset_status(CCS | PRC), DRV_XHCI_PORT_RESET_WAIT);
	check("T4 hot no change", drv_xhci_port_reset_status(CCS | PED), DRV_XHCI_PORT_RESET_WAIT);
	check("T4 hot not in U0", drv_xhci_port_reset_status(CCS | PED | PRC | PLS(U3)), DRV_XHCI_PORT_RESET_WAIT);
	check("T4 hot gone", drv_xhci_port_reset_status(PRC | PED), DRV_XHCI_PORT_RESET_DISCONNECTED);
	check("T4 hot CSC", drv_xhci_port_reset_status(CCS | PED | PRC | CSC), DRV_XHCI_PORT_RESET_DISCONNECTED);
	check("T4 hot invalid", drv_xhci_port_reset_status(0xffffffffU), DRV_XHCI_PORT_RESET_INVALID);

	/* The completion of a warm reset: WRC with or without PRC. */
	check("T4 warm done WRC", drv_xhci_port_reset_status(CCS | PED | WRC | PP), DRV_XHCI_PORT_RESET_SUCCESS);
	check("T4 warm done WRC PRC", drv_xhci_port_reset_status(CCS | PED | WRC | PRC | PP), DRV_XHCI_PORT_RESET_SUCCESS);
	check("T4 warm not enabled", drv_xhci_port_reset_status(CCS | WRC | PP), DRV_XHCI_PORT_RESET_WAIT);
}

/* T5: the numbers. */
static void
test_constants(void)
{
	check("T5 U3 entry", DRV_XHCI_U3_ENTRY_MS, 100);
	check("T5 U3 exit", DRV_XHCI_U3_EXIT_MS, 500);
	check("T5 resume signal", DRV_XHCI_RESUME_SIGNAL_MS, 20);
	check("T5 resume exit", DRV_XHCI_RESUME_EXIT_MS, 20);
	check("T5 resume recovery", DRV_XHCI_RESUME_RECOVERY_MS, 10);
	check("T5 PRESERVE", DRV_XHCI_PORTSC_PRESERVE, 0x0e00c3e0U);
	check("T5 LWS", DRV_XHCI_PORTSC_LWS, LWS);
	check("T5 WPR", DRV_XHCI_PORTSC_WPR, WPR);
	check("T5 WRC", DRV_XHCI_PORTSC_WRC, WRC);
}

/* T6: the CRCR value is on 64 bytes. */
static void
test_crcr(void)
{
	uint64_t base;
	uint64_t value;
	unsigned index;

	/* A ring that sits on 64 bytes, as the allocator gives it. */
	base = 0x123456780000ULL;

	/* After the ring is emptied the next command is at the top. */
	value = drv_xhci_crcr_value(base, 0, 1);
	check("T6 top", value, base | 1U);
	value = drv_xhci_crcr_value(base, 0, 0);
	check("T6 top cycle 0", value, base);

	/* Whatever the index, bits 5:1 are reserved and are written as zero. */
	for (index = 0; index < 255U; index++) {
		value = drv_xhci_crcr_value(base, index, 1);
		check("T6 reserved bits are zero", value & 0x3eU, 0);
		check("T6 cycle", value & 1U, 1);

		/* The pointer is the 64 bytes at or below the TRB. */
		check("T6 pointer", value & ~(uint64_t)0x3fU,
		    (base + (uint64_t)(index / 4U) * 64U));
	}

	/* The old way of writing it left bits 5:4 set for an index that is not a multiple of four. */
	for (index = 1; index < 255U; index++) {
		uint64_t old_value;

		old_value = (base + (uint64_t)index * 16U) | 1U;
		if (index % 4U != 0)
			check("T6 the old value was not on 64 bytes", (old_value & 0x30U) != 0, 1);
		else
			check("T6 the old value was right on a multiple of four", (old_value & 0x30U), 0);
	}
}

/* T7: the command ring is emptied at the halt. */
static void
test_ring_clear(void)
{
	unsigned char ring[4096];
	unsigned enqueue;
	unsigned cycle;
	unsigned index;
	unsigned zero;

	/* A ring the controller left with commands and a wrap behind them. */
	memset(ring, 0xff, sizeof(ring));
	enqueue = 137;
	cycle = 0;
	drv_xhci_command_ring_clear(ring, sizeof(ring), &enqueue, &cycle);

	/* Every byte is zero. */
	zero = 0;
	for (index = 0; index < sizeof(ring); index++)
		if (ring[index] == 0)
			zero++;
	check("T7 every byte is zero", zero, sizeof(ring));
	check("T7 enqueue", enqueue, 0);
	check("T7 cycle", cycle, 1);

	/* The value written to CRCR then is the top of the ring with cycle one. */
	check("T7 CRCR", drv_xhci_crcr_value(0x40000000ULL, enqueue, cycle), 0x40000001ULL);

	/* A short ring is emptied up to its size and no further. */
	memset(ring, 0xff, sizeof(ring));
	drv_xhci_command_ring_clear(ring, 64, &enqueue, &cycle);
	check("T7 last cleared byte", ring[63], 0);
	check("T7 first byte after", ring[64], 0xff);
}

/* Runs every table. */
int
main(void)
{
	test_link_value();
	test_begin();
	test_follow();
	test_reset();
	test_constants();
	test_crcr();
	test_ring_clear();

	printf("xhci-port-resume-host-test: %u checks, %u failed\n", checks,
	    failures);
	if (failures != 0) {
		printf("xhci-port-resume-host-test: FAIL\n");
		return 1;
	}

	printf("xhci-port-resume-host-test: PASS\n");
	return 0;
}
