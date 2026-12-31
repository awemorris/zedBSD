/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the pipes the firmware left lit (display/firmware-pipes.c):
 * which pipe is taken as the built-in panel's, what is read of each pipe
 * without writing, and how the other lit pipes are stopped.  The stop is
 * checked as a list of the register writes and of the calls in the order
 * they happen: nothing of the panel's pipe A or of port A is touched, a
 * machine with one lit pipe writes nothing at all, a Type-C port is given
 * back after its PHY is stopped, and the PICA's hold the stop takes is
 * let go on every path.
 *
 * display/tc.c and display/power-well.c are the driver's own; the
 * transcoder, InfoFrame, PHY and AUX functions are stand-ins that record
 * their calls, and the registers are a model.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
 *       -I include -I src -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-firmware-pipes-test.c \
 *       src/drivers/gpu/xe/display/firmware-pipes.c \
 *       src/drivers/gpu/xe/display/tc.c \
 *       src/drivers/gpu/xe/display/power-well.c \
 *       -o build/tmp/host-xe-firmware-pipes-test
 *   build/tmp/host-xe-firmware-pipes-test
 */

#include "mmio.h"
#include "display/cx0.h"
#include "display/de-regs.h"
#include "display/dp-aux.h"
#include "display/firmware-pipes.h"
#include "display/hdmi.h"
#include "display/outputs.h"
#include "display/pipe.h"
#include "display/ports.h"
#include "display/power-well.h"

#include <kern/klog.h>
#include <kern/lock.h>

#include <uapi/errno.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The registers the model keeps: the wells' words, the PICA's well and the model's stand-in for the ports' first buffer control. */
#define MODEL_WELL_KVMR		0x45408U
#define MODEL_WELL_DEBUG	0x4540cU
#define MODEL_PICA_CONTROL	0x16fe04U
#define MODEL_BUFFER		0x160000U
#define MODEL_BUFFER_STRIDE	0x100U
#define MODEL_REGISTERS		0x180000U

/* The request bits of a well word (the odd bits). */
#define MODEL_REQUESTS		0xaaaaaaaaU

/* The Type-C bits of a port's first buffer control: Thunderbolt's IO, the ownership, the power request and its state. */
#define MODEL_TC_TBT		0x00000800U
#define MODEL_TC_OWNERSHIP	0x00000040U
#define MODEL_TC_REQUEST	0x00000020U
#define MODEL_TC_STATE		0x00000010U

/* A plane and a transcoder that are on, and a DDI function that drives a DDI. */
#define MODEL_PLANE_ON		0x80000000U
#define MODEL_TRANSCODER_ON	0x80000000U
#define MODEL_DDI_ON(ddi)	(0x80000000U | (((ddi) + 1U) << 27))

/* The bits of a port in DisplayPort alternate mode, as the firmware holds it. */
#define ALT_BUFFER		(MODEL_TC_OWNERSHIP | MODEL_TC_REQUEST | MODEL_TC_STATE)

/* The most events one check records. */
#define MODEL_EVENTS		256U

/* What one recorded event is. */
enum model_kind {
	MODEL_WRITE = 0,
	MODEL_TRANSCODER_OFF,
	MODEL_AVI,
	MODEL_BUFFER_OFF,
	MODEL_CLOCK,
	MODEL_CX0_INIT,
	MODEL_CX0_OFF,
	MODEL_AUX_INIT,
	MODEL_AUX_POWER
};

/* One write or one stand-in's call, in the order they happen. */
struct model_event {
	enum model_kind kind;
	uint32_t a;
	uint32_t b;
};

/* How many checks ran and how many failed. */
static unsigned checks;
static unsigned failures;

/* The register file, and the events the model took. */
static uint32_t model[MODEL_REGISTERS / 4U];
static struct model_event events[MODEL_EVENTS];
static unsigned event_count;

/* Failures the model injects: the PHY's preparation fails, or the TCSS power never goes off. */
static int fail_phy_init;
static int fail_power_off;

static void check(int condition, const char *what);
static void record(enum model_kind kind, uint32_t a, uint32_t b);
static void model_settle(void);
static void model_reset(void);
static unsigned count_kind(enum model_kind kind);
static unsigned first_of(enum model_kind kind);
static unsigned last_of(enum model_kind kind);
static unsigned writes_between(uint32_t low, uint32_t high);
static int event_is(unsigned index, enum model_kind kind, uint32_t a, uint32_t b);
static unsigned pica_off_place(unsigned *count);
static struct xe_firmware_pipe lit(unsigned ddi);
static struct xe_firmware_pipe dark(void);
static unsigned panel_of(struct xe_firmware_pipe first, struct xe_firmware_pipe second);
static void test_panel(void);
static void test_read(void);
static void test_framebuffer(void);
static void board_ports(struct xe_ports *ports);
static void run_stop(const struct xe_firmware_pipe *pipes, const struct xe_ports *ports, uint32_t first_buffer, uint32_t second_buffer, struct xe_de_power *power);
static void test_stop_alt(void);
static void test_stop_alone(void);
static void test_stop_thunderbolt(void);
static void test_stop_without_ports(void);
static void test_stop_port_b(void);
static void test_stop_shared_port(void);
static void test_stop_without_plane(void);
static void test_stop_two_type_c(void);
static void test_stop_failing_ports(void);

int
main(void)
{
	test_panel();
	test_read();
	test_framebuffer();
	test_stop_alt();
	test_stop_alone();
	test_stop_thunderbolt();
	test_stop_without_ports();
	test_stop_port_b();
	test_stop_shared_port();
	test_stop_without_plane();
	test_stop_two_type_c();
	test_stop_failing_ports();

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/*
 * Stand-ins for what the files call outside themselves.
 */

/* Prints what the driver logs. */
void
kern_logf(
	const char *format,
	...)
{
	va_list list;

	va_start(list, format);
	vfprintf(stderr, format, list);
	va_end(list);
}

/* Prints what the driver logs for debugging. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list list;

	(void)log_class;
	va_start(list, format);
	vfprintf(stderr, format, list);
	va_end(list);
}

/* A lock that does nothing: the test has one thread. */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/* Takes nothing. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 1UL;
}

/* Gives nothing back. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/* A mutex that only remembers that it is held. */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0U;
	return 0;
}

/* Holds the mutex. */
void
mutex_lock(
	struct mutex *mutex)
{
	mutex->locked = 1U;
}

/* Lets the mutex go. */
void
mutex_unlock(
	struct mutex *mutex)
{
	mutex->locked = 0U;
}

/* Reports whether the mutex is held. */
int
mutex_owned(
	struct mutex *mutex)
{
	return (int)mutex->locked;
}

/* The outputs are not part of this test. */
void
drv_xe_outputs_lock(
	struct xe_device *device)
{
	(void)device;
}

/* The outputs are not part of this test. */
void
drv_xe_outputs_unlock(
	struct xe_device *device)
{
	(void)device;
}

/* Places a port's buffer control in the model. */
uint32_t
drv_xe_cx0_register(
	uint32_t traits,
	unsigned ddi,
	unsigned which)
{
	(void)traits;
	(void)which;
	return MODEL_BUFFER + ddi * MODEL_BUFFER_STRIDE;
}

/* Records a PHY's preparation, and fails it when asked to. */
int
drv_xe_cx0_init(
	struct xe_cx0 *phy,
	struct xe_de *de,
	unsigned ddi,
	unsigned owned,
	unsigned reversal)
{
	(void)de;
	(void)reversal;
	memset(phy, 0, sizeof(*phy));
	phy->ddi = ddi;
	record(MODEL_CX0_INIT, ddi, owned);
	if (fail_phy_init)
		return EINVAL;
	return 0;
}

/* Records a PHY's disable. */
void
drv_xe_cx0_disable(
	struct xe_cx0 *phy)
{
	record(MODEL_CX0_OFF, phy->ddi, 0U);
}

/* Records an AUX channel's preparation. */
int
drv_xe_aux_init(
	struct xe_aux *aux,
	struct xe_de *de,
	unsigned channel)
{
	(void)de;
	memset(aux, 0, sizeof(*aux));
	aux->channel = channel;
	record(MODEL_AUX_INIT, channel, 0U);
	return 0;
}

/* Records an AUX channel's power. */
void
drv_xe_aux_power(
	struct xe_aux *aux,
	int on)
{
	record(MODEL_AUX_POWER, aux->channel, (uint32_t)on);
}

/* Records a transcoder's disable. */
void
drv_xe_pipe_transcoder_disable(
	struct xe_de *de,
	unsigned transcoder)
{
	(void)de;
	record(MODEL_TRANSCODER_OFF, transcoder, 0U);
}

/* Records an InfoFrame's change. */
void
drv_xe_hdmi_avi(
	struct xe_de *de,
	unsigned transcoder,
	int enable)
{
	(void)de;
	record(MODEL_AVI, transcoder, (uint32_t)enable);
}

/* Records a DDI buffer's disable. */
void
drv_xe_pipe_transcoder_buffer_off(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi)
{
	(void)de;
	record(MODEL_BUFFER_OFF, transcoder, ddi);
}

/* Records a transcoder's clock selection. */
void
drv_xe_pipe_transcoder_clock(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi,
	int on)
{
	(void)de;
	(void)on;
	record(MODEL_CLOCK, transcoder, ddi);
}

/*
 * ==== The registers' model ====
 */

uint32_t
drv_xe_mmio_read32(
	const struct xe_mmio *mmio,
	uint32_t offset)
{
	(void)mmio;
	if (offset >= MODEL_REGISTERS)
		return 0xffffffffU;
	return model[offset / 4U];
}

void
drv_xe_mmio_write32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t value)
{
	uint32_t held;

	(void)mmio;
	if (offset >= MODEL_REGISTERS)
		return;
	record(MODEL_WRITE, offset, value);
	model[offset / 4U] = value;
	if (offset == XE_DE_WELL_FIRMWARE || offset == XE_DE_WELL_DRIVER || offset == MODEL_WELL_KVMR || offset == MODEL_WELL_DEBUG)
		model_settle();

	/* A port's TCSS power state follows its request at once, unless it is stuck on. */
	if (offset >= MODEL_BUFFER && offset < MODEL_BUFFER + 8U * MODEL_BUFFER_STRIDE) {
		held = model[offset / 4U] & ~MODEL_TC_STATE;
		if ((held & MODEL_TC_REQUEST) != 0U)
			held |= MODEL_TC_STATE;
		if (fail_power_off)
			held |= MODEL_TC_STATE;
		model[offset / 4U] = held;
	}
}

int
drv_xe_mmio_wait32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t mask,
	uint32_t expected,
	unsigned timeout_us,
	int may_sleep,
	uint32_t *last)
{
	uint32_t value;

	(void)timeout_us;
	(void)may_sleep;
	value = drv_xe_mmio_read32(mmio, offset);
	if (last != NULL)
		*last = value;
	if ((value & mask) == expected)
		return 0;
	return ETIMEDOUT;
}

void
drv_xe_mmio_init(
	struct xe_mmio *mmio,
	volatile uint8_t *base,
	size_t size,
	uint32_t window_base,
	uint32_t window_length)
{
	mmio->base = base;
	mmio->size = size;
	mmio->window_base = window_base;
	mmio->window_length = window_length;
}

/* The wells' states follow the requests of the four requesters, and show in all four words. */
static void
model_settle(void)
{
	uint32_t requests;
	uint32_t state;
	unsigned index;

	/* The requests of every requester. */
	requests = model[XE_DE_WELL_FIRMWARE / 4U];
	requests |= model[XE_DE_WELL_DRIVER / 4U];
	requests |= model[MODEL_WELL_KVMR / 4U];
	requests |= model[MODEL_WELL_DEBUG / 4U];

	/* A requested well is on. */
	state = 0U;
	for (index = 0U; index < 16U; index++) {
		if ((requests & XE_DE_WELL_REQUEST(index)) != 0U)
			state |= XE_DE_WELL_STATE(index);
	}

	model[XE_DE_WELL_FIRMWARE / 4U] = (model[XE_DE_WELL_FIRMWARE / 4U] & MODEL_REQUESTS) | state;
	model[XE_DE_WELL_DRIVER / 4U] = (model[XE_DE_WELL_DRIVER / 4U] & MODEL_REQUESTS) | state;
	model[MODEL_WELL_KVMR / 4U] = (model[MODEL_WELL_KVMR / 4U] & MODEL_REQUESTS) | state;
	model[MODEL_WELL_DEBUG / 4U] = (model[MODEL_WELL_DEBUG / 4U] & MODEL_REQUESTS) | state;
}

/* Empties the registers, the events and the injected failures. */
static void
model_reset(void)
{
	memset(model, 0, sizeof(model));
	memset(events, 0, sizeof(events));
	event_count = 0U;
}

/*
 * ==== The checks' tools ====
 */

/* Records a check's outcome. */
static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Records one event. */
static void
record(
	enum model_kind kind,
	uint32_t a,
	uint32_t b)
{
	if (event_count >= MODEL_EVENTS) {
		printf("FAIL too many events\n");
		exit(1);
	}

	events[event_count].kind = kind;
	events[event_count].a = a;
	events[event_count].b = b;
	event_count++;
}

/* Counts the events of one kind. */
static unsigned
count_kind(
	enum model_kind kind)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < event_count; index++) {
		if (events[index].kind == kind)
			count++;
	}

	return count;
}

/* Reports the place of the first event of a kind, or MODEL_EVENTS. */
static unsigned
first_of(
	enum model_kind kind)
{
	unsigned index;

	for (index = 0U; index < event_count; index++) {
		if (events[index].kind == kind)
			return index;
	}

	return MODEL_EVENTS;
}

/* Reports the place of the last event of a kind, or MODEL_EVENTS. */
static unsigned
last_of(
	enum model_kind kind)
{
	unsigned index;

	for (index = event_count; index != 0U; index--) {
		if (events[index - 1U].kind == kind)
			return index - 1U;
	}

	return MODEL_EVENTS;
}

/* Counts the writes to a range of registers. */
static unsigned
writes_between(
	uint32_t low,
	uint32_t high)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < event_count; index++) {
		if (events[index].kind != MODEL_WRITE)
			continue;
		if (events[index].a >= low && events[index].a <= high)
			count++;
	}

	return count;
}

/* Checks that one recorded event is the expected one. */
static int
event_is(
	unsigned index,
	enum model_kind kind,
	uint32_t a,
	uint32_t b)
{
	if (index >= event_count)
		return 0;
	if (events[index].kind != kind)
		return 0;
	if (events[index].a != a)
		return 0;
	if (events[index].b != b)
		return 0;
	return 1;
}

/* Reports the place of the last write to the PICA's well, and how many there were. */
static unsigned
pica_off_place(
	unsigned *count)
{
	unsigned index;
	unsigned place;

	*count = 0U;
	place = 0U;
	for (index = 0U; index < event_count; index++) {
		if (events[index].kind != MODEL_WRITE)
			continue;
		if (events[index].a != MODEL_PICA_CONTROL)
			continue;
		(*count)++;
		place = index;
	}

	return place;
}

/*
 * ==== The choice of the panel's pipe ====
 */

/* A pipe lit on a port. */
static struct xe_firmware_pipe
lit(
	unsigned ddi)
{
	struct xe_firmware_pipe pipe;

	pipe.plane_on = 1U;
	pipe.transcoder_on = 1U;
	pipe.ddi = ddi;
	return pipe;
}

/* A dark pipe. */
static struct xe_firmware_pipe
dark(void)
{
	struct xe_firmware_pipe pipe;

	pipe.plane_on = 0U;
	pipe.transcoder_on = 0U;
	pipe.ddi = XE_PORT_NONE;
	return pipe;
}

/* Chooses among two lit or dark pipes and two dark ones. */
static unsigned
panel_of(
	struct xe_firmware_pipe first,
	struct xe_firmware_pipe second)
{
	struct xe_firmware_pipe pipes[4];
	unsigned panel;

	pipes[0] = first;
	pipes[1] = second;
	pipes[2] = dark();
	pipes[3] = dark();
	panel = drv_xe_firmware_pipes_panel(pipes, 4U);
	return panel;
}

/* F1 to F6: the pipe the panel is taken to be on. */
static void
test_panel(void)
{
	unsigned panel;

	panel = panel_of(lit(XE_PORT_A), dark());
	check(panel == 0U, "F1: one pipe on port A");
	panel = panel_of(lit(XE_PORT_A), lit(XE_PORT_TC1));
	check(panel == 0U, "F2: port A on pipe A, an external on pipe B");
	panel = panel_of(lit(XE_PORT_TC1), lit(XE_PORT_A));
	check(panel == 1U, "F3: the external on pipe A, port A on pipe B");
	panel = panel_of(lit(XE_PORT_TC1), dark());
	check(panel == XE_FIRMWARE_PIPE_NONE, "F4: an external alone");
	panel = panel_of(lit(XE_PORT_NONE), dark());
	check(panel == 0U, "F5: one pipe naming no port");
	panel = panel_of(lit(XE_PORT_NONE), lit(XE_PORT_TC1));
	check(panel == XE_FIRMWARE_PIPE_NONE, "F5: no port named, and a second pipe");
	panel = panel_of(lit(XE_PORT_A), lit(XE_PORT_A));
	check(panel == XE_FIRMWARE_PIPE_NONE, "F6: two pipes on port A");
}

/* F7 and F8: what the read makes of the registers, and that it writes nothing. */
static void
test_read(void)
{
	struct xe_mmio mmio;
	struct xe_de de;
	struct xe_firmware_pipe pipes[4];

	memset(&mmio, 0, sizeof(mmio));
	model_reset();
	drv_xe_mmio_init(&mmio, NULL, 0U, 0U, 0U);
	drv_xe_de_init(&de, &mmio, NULL);
	memset(pipes, 0xa5, sizeof(pipes));

	/* Pipe A on TC1, pipe B on port A, pipe C unpowered, pipe D with a transcoder that names no port. */
	model[XE_DE_PLANE_CONTROL / 4U] = MODEL_PLANE_ON;
	model[XE_DE_TRANSCODER_CONFIG / 4U] = MODEL_TRANSCODER_ON;
	model[XE_DE_DDI_FUNCTION / 4U] = MODEL_DDI_ON(XE_PORT_TC1);
	model[(XE_DE_PLANE_CONTROL + 0x1000U) / 4U] = MODEL_PLANE_ON;
	model[(XE_DE_TRANSCODER_CONFIG + 0x1000U) / 4U] = MODEL_TRANSCODER_ON;
	model[(XE_DE_DDI_FUNCTION + 0x1000U) / 4U] = MODEL_DDI_ON(XE_PORT_A);
	model[(XE_DE_PLANE_CONTROL + 0x2000U) / 4U] = 0xffffffffU;
	model[(XE_DE_TRANSCODER_CONFIG + 0x2000U) / 4U] = MODEL_TRANSCODER_ON;
	model[(XE_DE_DDI_FUNCTION + 0x2000U) / 4U] = MODEL_DDI_ON(XE_PORT_B);
	model[(XE_DE_TRANSCODER_CONFIG + 0x3000U) / 4U] = MODEL_TRANSCODER_ON;
	model[(XE_DE_DDI_FUNCTION + 0x3000U) / 4U] = 0x80000000U;

	drv_xe_firmware_pipes_read(&de, pipes, 4U);

	check(pipes[0].plane_on != 0U && pipes[0].transcoder_on != 0U && pipes[0].ddi == XE_PORT_TC1, "F7: TC1 read as DDI 3");
	check(pipes[1].ddi == XE_PORT_A, "F7: port A read as DDI 0");
	check(pipes[2].plane_on == 0U && pipes[2].transcoder_on == 0U && pipes[2].ddi == XE_PORT_NONE, "F7: an unpowered pipe shows nothing");
	check(pipes[3].plane_on == 0U && pipes[3].transcoder_on != 0U && pipes[3].ddi == XE_PORT_NONE, "F7: no port in the DDI function");
	check(event_count == 0U, "F8: the read writes nothing");
}

/* F9: with a second lit plane, the panel's plane must show the loader's framebuffer. */
static void
test_framebuffer(void)
{
	int taken;

	taken = drv_xe_firmware_pipes_framebuffer(0U, 1U, 1U, 0x200000U, 0U);
	check(taken != 0, "F9: the only lit plane is taken as it is");
	taken = drv_xe_firmware_pipes_framebuffer(0U, 2U, 1U, 0x200000U, 0U);
	check(taken == 0, "F9: the first of two planes on another framebuffer is refused");
	taken = drv_xe_firmware_pipes_framebuffer(0U, 2U, 1U, 0x200000U, 0x200040U);
	check(taken != 0, "F9: the first of two planes on the framebuffer's page is taken");
	taken = drv_xe_firmware_pipes_framebuffer(1U, 2U, 1U, 0x200000U, 0U);
	check(taken == 0, "F9: a second plane on another framebuffer is refused");
	taken = drv_xe_firmware_pipes_framebuffer(1U, 2U, 1U, 0U, 0U);
	check(taken != 0, "F9: a second plane on the framebuffer is taken");
	taken = drv_xe_firmware_pipes_framebuffer(1U, 2U, 0U, 0x200000U, 0U);
	check(taken != 0, "F9: a plane whose pages are not known is taken");
}

/*
 * ==== The stop ====
 */

/* The external ports the VBT would name: port B (not Type-C) and TC1 and TC2. */
static void
board_ports(
	struct xe_ports *ports)
{
	memset(ports, 0, sizeof(*ports));
	ports->count = 3U;
	ports->port[0].ddi = XE_PORT_B;
	ports->port[0].tc = XE_PORT_NO_TC;
	ports->port[0].aux = XE_AUX_B;
	ports->port[1].ddi = XE_PORT_TC1;
	ports->port[1].tc = 0U;
	ports->port[1].aux = XE_AUX_USBC1;
	ports->port[2].ddi = XE_PORT_TC1 + 1U;
	ports->port[2].tc = 1U;
	ports->port[2].aux = XE_AUX_USBC1 + 1U;
}

/*
 * Runs a stop over pipes A to C with pipe A the panel's, the pipes'
 * wells the driver's and TC1's and TC2's buffer control holding the
 * given words.
 */
static void
run_stop(
	const struct xe_firmware_pipe *pipes,
	const struct xe_ports *ports,
	uint32_t first_buffer,
	uint32_t second_buffer,
	struct xe_de_power *power)
{
	static struct xe_mmio mmio;
	static struct xe_de de;
	uint32_t wells;

	memset(&mmio, 0, sizeof(mmio));
	model_reset();
	wells = XE_DE_WELL_REQUEST(XE_DE_WELL_PIPE_A) | XE_DE_WELL_REQUEST(XE_DE_WELL_PIPE_A + 1U) | XE_DE_WELL_REQUEST(XE_DE_WELL_PIPE_A + 2U);
	model[XE_DE_WELL_DRIVER / 4U] = wells;
	model_settle();
	model[(MODEL_BUFFER + XE_PORT_TC1 * MODEL_BUFFER_STRIDE) / 4U] = first_buffer;
	model[(MODEL_BUFFER + (XE_PORT_TC1 + 1U) * MODEL_BUFFER_STRIDE) / 4U] = second_buffer;

	drv_xe_mmio_init(&mmio, NULL, 0U, 0U, 0U);
	drv_xe_de_power_init(power, &mmio, 0U);
	drv_xe_de_init(&de, &mmio, power);
	power->wells_taken = (1U << XE_DE_WELL_PIPE_A) | (1U << (XE_DE_WELL_PIPE_A + 1U)) | (1U << (XE_DE_WELL_PIPE_A + 2U));

	drv_xe_firmware_pipes_stop(&de, pipes, 3U, 0U, ports);
}

/* G1 to G3: the panel on pipe A, a DisplayPort alternate mode sink on TC1 on pipe B. */
static void
test_stop_alt(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	uint32_t buffer;
	uint32_t tc_buffer;
	uint32_t control;
	uint32_t surface;
	unsigned index;
	unsigned port_a;
	unsigned pipe_a;
	int ordered;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = dark();
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	/* G1: the plane, the transcoder, the InfoFrame, the buffer, the clock, the port, the well. */
	tc_buffer = MODEL_BUFFER + XE_PORT_TC1 * MODEL_BUFFER_STRIDE;
	control = XE_DE_PLANE_CONTROL + XE_DE_PLANE_PIPE_STRIDE;
	surface = XE_DE_PLANE_SURFACE + XE_DE_PLANE_PIPE_STRIDE;
	ordered = 1;
	ordered &= event_is(0U, MODEL_WRITE, control, 0U);
	ordered &= event_is(1U, MODEL_WRITE, surface, 0U);
	ordered &= event_is(2U, MODEL_TRANSCODER_OFF, 1U, 0U);
	ordered &= event_is(3U, MODEL_AVI, 1U, 0U);
	ordered &= event_is(4U, MODEL_BUFFER_OFF, 1U, XE_PORT_TC1);
	ordered &= event_is(5U, MODEL_CLOCK, 1U, XE_PORT_TC1);
	ordered &= event_is(6U, MODEL_CX0_INIT, XE_PORT_TC1, XE_CX0_BOTH_LANES);
	ordered &= event_is(7U, MODEL_CX0_OFF, XE_PORT_TC1, 0U);
	ordered &= event_is(8U, MODEL_AUX_INIT, XE_AUX_USBC1, 0U);
	ordered &= event_is(9U, MODEL_AUX_POWER, XE_AUX_USBC1, 0U);
	ordered &= event_is(10U, MODEL_WRITE, tc_buffer, MODEL_TC_REQUEST | MODEL_TC_STATE);
	ordered &= event_is(11U, MODEL_WRITE, tc_buffer, MODEL_TC_STATE);
	ordered &= event_is(12U, MODEL_WRITE, MODEL_PICA_CONTROL, 0U);
	ordered &= event_count == 14U;
	ordered &= events[13].kind == MODEL_WRITE && events[13].a == XE_DE_WELL_DRIVER;
	check(ordered != 0, "G1: the steps in the order of a lit output's end");

	/* G2: nothing of pipe A or of port A. */
	pipe_a = writes_between(0x60000U, 0x60fffU) + writes_between(0x70000U, 0x70fffU);
	check(pipe_a == 0U, "G2: no write to pipe A's registers");
	port_a = 0U;
	for (index = 0U; index < event_count; index++) {
		if (events[index].kind == MODEL_BUFFER_OFF && events[index].b == XE_PORT_A)
			port_a++;
		if (events[index].kind == MODEL_CLOCK && events[index].b == XE_PORT_A)
			port_a++;
		if (events[index].kind == MODEL_CX0_INIT && events[index].a == XE_PORT_A)
			port_a++;
		if (events[index].kind == MODEL_TRANSCODER_OFF && events[index].a == 0U)
			port_a++;
		if (events[index].kind == MODEL_AVI && events[index].a == 0U)
			port_a++;
	}
	check(port_a == 0U, "G2: port A and transcoder A are not touched");

	/* G3: TC1 given back, pipe B's well gone, pipe A's and C's kept. */
	buffer = model[tc_buffer / 4U];
	check((buffer & (MODEL_TC_OWNERSHIP | MODEL_TC_REQUEST)) == 0U, "G3: TC1's ownership and power request are gone");
	check(power.wells_taken == ((1U << XE_DE_WELL_PIPE_A) | (1U << (XE_DE_WELL_PIPE_A + 2U))), "G3: only pipe B's well is let go");
}

/* G4: one lit pipe on port A: nothing is written and nothing is called. */
static void
test_stop_alone(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = dark();
	pipes[2] = dark();
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	check(event_count == 0U, "G4: a machine with one lit pipe is not touched");
}

/* G5: a Thunderbolt port: the pipe and the buffer stop, the PHY and the TC are left alone. */
static void
test_stop_thunderbolt(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	uint32_t tc_buffer;
	unsigned phy_calls;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = dark();
	board_ports(&ports);
	run_stop(pipes, &ports, MODEL_TC_TBT | ALT_BUFFER, ALT_BUFFER, &power);

	tc_buffer = MODEL_BUFFER + XE_PORT_TC1 * MODEL_BUFFER_STRIDE;
	check(count_kind(MODEL_TRANSCODER_OFF) == 1U && count_kind(MODEL_AVI) == 1U, "G5: the pipe stops");
	check(count_kind(MODEL_BUFFER_OFF) == 1U && count_kind(MODEL_CLOCK) == 1U, "G5: the buffer and the clock stop");
	check(writes_between(XE_DE_WELL_DRIVER, XE_DE_WELL_DRIVER) == 1U, "G5: the pipe's well goes");
	phy_calls = count_kind(MODEL_CX0_INIT) + count_kind(MODEL_CX0_OFF) + count_kind(MODEL_AUX_INIT) + count_kind(MODEL_AUX_POWER);
	check(phy_calls == 0U, "G5: the PHY and the AUX are left alone");
	check(writes_between(tc_buffer, tc_buffer) == 0U, "G5: the TC's buffer control is not written");
	check(writes_between(MODEL_PICA_CONTROL, MODEL_PICA_CONTROL) == 0U, "G5: the PICA is not touched");
}

/* G6: no VBT: the PHY and the TC are still given back, no AUX channel is known. */
static void
test_stop_without_ports(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	uint32_t tc_buffer;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = dark();
	memset(&ports, 0, sizeof(ports));
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	tc_buffer = MODEL_BUFFER + XE_PORT_TC1 * MODEL_BUFFER_STRIDE;
	check(count_kind(MODEL_CX0_OFF) == 1U, "G6: the PHY is disabled");
	check((model[tc_buffer / 4U] & (MODEL_TC_OWNERSHIP | MODEL_TC_REQUEST)) == 0U, "G6: the TC is given back");
	check(count_kind(MODEL_AUX_INIT) == 0U && count_kind(MODEL_AUX_POWER) == 0U, "G6: no AUX channel is used");
}

/* G7: port B, which is not a Type-C port. */
static void
test_stop_port_b(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	unsigned tc_writes;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_B);
	pipes[2] = dark();
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	tc_writes = writes_between(MODEL_BUFFER, MODEL_BUFFER + 8U * MODEL_BUFFER_STRIDE);
	check(tc_writes == 0U && writes_between(MODEL_PICA_CONTROL, MODEL_PICA_CONTROL) == 0U, "G7: no Type-C register is written");
	check(count_kind(MODEL_CX0_OFF) == 1U, "G7: port B's PHY is disabled");
	check(count_kind(MODEL_AUX_POWER) == 1U, "G7: port B's AUX channel is let go");
}

/* G8: two pipes on one port: both transcoders stop before the buffer, the PHY is disabled once. */
static void
test_stop_shared_port(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = lit(XE_PORT_TC1);
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	check(count_kind(MODEL_TRANSCODER_OFF) == 2U, "G8: both transcoders stop");
	check(last_of(MODEL_TRANSCODER_OFF) < first_of(MODEL_BUFFER_OFF), "G8: the transcoders stop before a port's buffer");
	check(count_kind(MODEL_CX0_OFF) == 1U, "G8: the PHY is disabled once");
}

/* G9: a transcoder that runs without a plane is stopped too. */
static void
test_stop_without_plane(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[1].plane_on = 0U;
	pipes[2] = dark();
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	check(count_kind(MODEL_TRANSCODER_OFF) == 1U && count_kind(MODEL_CX0_OFF) == 1U, "G9: a pipe without a plane is stopped");
}

/* G10: two Type-C ports: the PICA's well stays until both PHYs are stopped. */
static void
test_stop_two_type_c(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	unsigned off;
	unsigned place;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = lit(XE_PORT_TC1 + 1U);
	board_ports(&ports);
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);

	place = pica_off_place(&off);
	check(count_kind(MODEL_CX0_OFF) == 2U, "G10: both PHYs are disabled");
	check(off == 1U && place > last_of(MODEL_CX0_OFF), "G10: the PICA goes off once, after both PHYs");
}

/*
 * G11: a port's stop that fails on the way (a Thunderbolt second port, a
 * PHY that cannot be prepared, a TCSS power that stays on) still lets the
 * stop's hold of the PICA's well go, once.
 */
static void
test_stop_failing_ports(void)
{
	struct xe_firmware_pipe pipes[3];
	struct xe_ports ports;
	struct xe_de_power power;
	unsigned off;

	pipes[0] = lit(XE_PORT_A);
	pipes[1] = lit(XE_PORT_TC1);
	pipes[2] = lit(XE_PORT_TC1 + 1U);
	board_ports(&ports);

	/* The second port carries Thunderbolt and is left early. */
	run_stop(pipes, &ports, ALT_BUFFER, MODEL_TC_TBT | ALT_BUFFER, &power);
	(void)pica_off_place(&off);
	check(off == 1U, "G11: a Thunderbolt second port does not keep the PICA's hold");

	/* The PHYs cannot be prepared. */
	fail_phy_init = 1;
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);
	fail_phy_init = 0;
	(void)pica_off_place(&off);
	check(count_kind(MODEL_CX0_OFF) == 0U && off == 1U, "G11: a PHY that cannot be prepared still lets the PICA go");

	/* The TCSS power never goes off. */
	fail_power_off = 1;
	run_stop(pipes, &ports, ALT_BUFFER, ALT_BUFFER, &power);
	fail_power_off = 0;
	(void)pica_off_place(&off);
	check(off == 1U, "G11: a TCSS power that stays on still lets the PICA go");
}
