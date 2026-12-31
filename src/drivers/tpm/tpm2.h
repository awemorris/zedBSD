/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM 2.0 driver's own definitions.
 *
 *   tpm-acpi.c  finds the chip in the ACPI firmware, chooses the interface,
 *               attaches
 *   tpm-tis.c   the FIFO interface's registers
 *   tpm-crb.c   the command and response buffer interface's registers
 *   tpm2.c      what does not depend on the interface: which commands a
 *               program may send, the wait and the cancelling of a command,
 *               the kernel's own commands, the state and the power
 *
 * The layers call downwards only: the security node (drivers/generic/
 * security.c) calls tpm2.c through tpm2_security_ops, and tpm2.c calls an
 * interface through tpm_interface_ops.  An interface moves bytes and waits
 * for single register bits; it neither reads a command nor waits for one to
 * be carried out.
 *
 * Every register is read and written through kern_mmio_*() (drivers/kapi/
 * device-io.h), and every wait goes through clock_ticks() and tpm_pause(),
 * so that a model of the registers and its own clock can take their place in
 * a test on the build machine.
 */

#ifndef DRIVERS_TPM_TPM2_H
#define DRIVERS_TPM_TPM2_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/security.h>

struct drv_acpi_node;
struct tpm_chip;

/*
 * The header of a command (tag, whole size, command code) and of a response
 * (tag, whole size, response code), every field big endian, and the tags.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.5.2
 * and 6.9; Part 1, revision 1.59, section 18.2.
 */
#define TPM_HEADER_SIZE			10U
#define TPM_ST_NO_SESSIONS		0x8001U
#define TPM_ST_SESSIONS			0x8002U

/*
 * The commands a program may send, all of them; a code with the vendor bit
 * or any other is refused.  A command a later program needs is added here
 * together with that program.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.5.2.
 */
#define TPM_CC_CREATE_PRIMARY		0x00000131U
#define TPM_CC_CREATE			0x00000153U
#define TPM_CC_LOAD			0x00000157U
#define TPM_CC_SIGN			0x0000015dU
#define TPM_CC_FLUSH_CONTEXT		0x00000165U
#define TPM_CC_START_AUTH_SESSION	0x00000176U
#define TPM_CC_GET_CAPABILITY		0x0000017aU

/*
 * The commands only the kernel sends, and the two arguments they take.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.5.2
 * and 6.10.
 */
#define TPM_CC_STARTUP			0x00000144U
#define TPM_CC_SHUTDOWN			0x00000145U
#define TPM_SU_CLEAR			0x0000U
#define TPM_SU_STATE			0x0001U

/*
 * The handles.  The top 8 bits of a handle are its type.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 7.2 and
 * 7.4.
 */
#define TPM_RH_OWNER			0x40000001U
#define TPM_RH_NULL			0x40000007U
#define TPM_HT_SHIFT			24U
#define TPM_HT_HMAC_SESSION		0x02U
#define TPM_HT_POLICY_SESSION		0x03U
#define TPM_HT_TRANSIENT		0x80U

/*
 * What the kernel asks TPM2_GetCapability for: the loaded handles (the
 * property is the first handle of a type) and the numbered properties.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.12 and
 * 6.13.
 */
#define TPM_CAP_HANDLES			0x00000001U
#define TPM_CAP_TPM_PROPERTIES		0x00000006U
#define TPM_HANDLES_LOADED_SESSION	0x02000000U
#define TPM_HANDLES_TRANSIENT		0x80000000U
#define TPM_PT_MANUFACTURER		0x00000105U
#define TPM_PT_FIRMWARE_VERSION_1	0x0000010bU
#define TPM_PT_FIRMWARE_VERSION_2	0x0000010cU
#define TPM_PT_MAX_COMMAND_SIZE		0x0000011eU
#define TPM_PT_MAX_RESPONSE_SIZE	0x0000011fU

/*
 * The response codes the driver tells apart, as tpm2_code() gives them.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.6.3.
 */
#define TPM_RC_SUCCESS			0x000U
#define TPM_RC_VALUE			0x084U
#define TPM_RC_INITIALIZE		0x100U
#define TPM_RC_FAILURE			0x101U
#define TPM_RC_YIELDED			0x908U
#define TPM_RC_CANCELED			0x909U
#define TPM_RC_TESTING			0x90aU
#define TPM_RC_RETRY			0x922U

/*
 * The longest the chip may take to change one register bit, in
 * milliseconds.  A waits for the locality and for the burst count, B for the
 * FIFO's commandReady and for a cancelled command, C for the CRB's requests.
 *
 * Values referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, Table 23.
 */
#define TPM_TIMEOUT_A_MS		750U
#define TPM_TIMEOUT_B_MS		2000U
#define TPM_TIMEOUT_C_MS		200U
#define TPM_TIMEOUT_D_MS		30U

/*
 * The time the attachment's commands are given (the end of a cancelled one is
 * waited for past it), and how long TPM2_Startup is repeated while the chip
 * says "later".
 */
#define TPM_ATTACH_MS			2000U
#define TPM_STARTUP_RETRY_MS		750U

/* The size of one locality's registers, and the largest command or response of the kernel's own. */
#define TPM_REGISTERS_SIZE		4096U
#define TPM_KERNEL_MESSAGE_MAX		512U

/*
 * Where the command and response buffer interface has its control area inside
 * a locality's registers, and the area's size.  TPM_START_ACPI has the area
 * alone.
 *
 * Values referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, Table 32.
 */
#define TPM_CONTROL_OFFSET		0x040U
#define TPM_CONTROL_SIZE		0x030U

/*
 * The start methods of the firmware's table the driver knows.  2 and 8 also
 * call the device's _DSM for every command.
 *
 * Values referenced: TCG ACPI Specification, version 1.4, Table 8.
 */
#define TPM_START_ACPI			2U
#define TPM_START_FIFO			6U
#define TPM_START_CRB			7U
#define TPM_START_CRB_ACPI		8U

/*
 * What ends the wait for a command besides its deadline (tpm2_command()).
 *
 *   USER    a program's command: a fatal signal of the process (EINTR) and
 *           drv_security_stopping()
 *   KERNEL  the unloading and the recovery around a claim:
 *           drv_security_stopping() only, since they also run while the
 *           process dies
 *   POWER   the attachment, the sleep, the wake and the shutdown: nothing
 */
#define TPM_WAIT_USER			1U
#define TPM_WAIT_KERNEL			2U
#define TPM_WAIT_POWER			3U

/*
 * One way to the chip's registers.  request and idle bracket each command:
 * locality 0 is taken for one command and given back after it.
 *
 *   request  takes locality 0 and brings the chip to where it takes a
 *            command.  When it fails it gives back what it took.
 *   send     writes the whole command and starts it; EINVAL for one larger
 *            than the chip's buffer
 *   done     tells in *finished whether the response is there; never waits
 *   receive  reads the whole response.  The size in its header is checked
 *            against the 10 bytes of a header and against capacity before
 *            any more is read: EIO below, EMSGSIZE above.
 *   cancel   asks the chip to give the command up and returns at once,
 *            except where the firmware's method waits for the end of the
 *            command (TPM_START_ACPI, TPM_START_CRB_ACPI)
 *   idle     ends the command, whatever became of it, and gives the locality
 *            back.  Called once after every request that returned 0.
 *
 * Every wait of these ends at the earlier of its own time and the chip's
 * deadline, and when tpm_interrupted() says so.
 *
 * Each returns 0, ETIMEDOUT when a register bit did not change in that time,
 * EIO for an answer against the specification, or ENXIO when the interface
 * itself says that the chip is broken.
 */
struct tpm_interface_ops {
	int (*request)(struct tpm_chip *chip);
	int (*send)(struct tpm_chip *chip, const uint8_t *command, size_t size);
	int (*done)(struct tpm_chip *chip, int *finished);
	int (*receive)(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);
	int (*cancel)(struct tpm_chip *chip);
	void (*idle)(struct tpm_chip *chip);
};

/*
 * One TPM 2.0.  Allocated when the chip is found and never freed: the part
 * is soldered to the board, and the node has no unregister.  The security
 * node's operations mutex guards every member after the attachment.
 */
struct tpm_chip {
	const struct tpm_interface_ops *interface;

	/* Locality 0, one page, mapped uncached; NULL for TPM_START_ACPI, whose chip shows no locality. */
	volatile uint8_t *registers;

	/* The CRB's control area, inside registers or mapped alone; NULL for the FIFO. */
	volatile uint8_t *control;

	/* The CRB's two buffers, read from the registers once; they may be inside registers or apart from each other. */
	volatile uint8_t *command_window;
	volatile uint8_t *response_window;
	size_t command_window_size;
	size_t response_window_size;

	/* The firmware's device, for TPM_START_ACPI and TPM_START_CRB_ACPI only, else NULL. */
	struct drv_acpi_node *device;

	uint32_t start_method;
	uint32_t manufacturer;

	/* TPM2_Shutdown(STATE) went through before the sleep, so TPM2_Startup(STATE) comes after it. */
	int state_saved;

	/* SECURITY_STATE_READY, STUCK or FAILED; told to the node as soon as there is one. */
	uint32_t condition;

	/* The published node, NULL during the attachment. */
	struct drv_security *node;

	/* The command under way: its deadline (a clock_ticks() time) and the TPM_WAIT_* that may end it sooner. */
	uint64_t deadline;
	unsigned wait;

	/* The kernel's own commands and their responses. */
	uint8_t scratch[TPM_KERNEL_MESSAGE_MAX];
};

/*
 * What the firmware's TPM2 table says.  control is the address of the CRB's
 * control area, or of the FIFO's registers (0 for the usual place).
 * log_address and log_size are 0 when the table has no log.
 */
struct tpm_table {
	uint32_t start_method;
	uint64_t control;
	uint64_t log_address;
	uint32_t log_size;
};

/* The operations the security node calls; its context is a struct tpm_chip. */
extern const struct drv_security_ops tpm2_security_ops;

/* The two interfaces. */
extern const struct tpm_interface_ops tpm_tis_interface;
extern const struct tpm_interface_ops tpm_crb_interface;

/*
 * Tells whether a program may send the command (drv_security_ops check).
 * Reads the bytes only.
 *
 * EINVAL: shorter than a header, a size that is not the header's, a tag
 * other than the two above, or too short for its handles.  EPERM: a command
 * code other than the seven above, or a handle other than these, which stand
 * right behind the header, 4 bytes each:
 *
 *   TPM2_CreatePrimary     TPM_RH_OWNER only
 *   TPM2_StartAuthSession  tpmKey: transient only
 *                          bind: TPM_RH_NULL only
 *   TPM2_Create, TPM2_Load the parent: transient only
 *   TPM2_Sign              the key: transient only
 *   TPM2_FlushContext      transient, HMAC session or policy session
 *   TPM2_GetCapability     has none
 *
 * bind is TPM_RH_NULL only because it may name any entity without an
 * authorization, the one of the lockout hierarchy too: a session bound with
 * a wrong value fails later against that entity, and one such failure can
 * lock the chip's own administration out for a day or more.
 *
 * This keeps a client to what it promised.  It is no wall against root,
 * which is trusted.
 */
int tpm2_check(void *context, const uint8_t *command, size_t size);

/*
 * Sends one command and takes its response: request, send, the wait for
 * done, receive, idle.  wait is TPM_WAIT_*; deadline is a clock_ticks()
 * time.
 *
 * At the deadline, or when something of wait asks for it, the command is
 * given up: one that the chip carries out is cancelled and its end waited for
 * up to TPM_TIMEOUT_B_MS, past the deadline too.  The response is dropped and
 * the answer is ETIMEDOUT, EINTR, or what drv_security_stopping() said
 * (EAGAIN, ENXIO).  A chip that does not end the cancelled command is STUCK.
 * ENXIO of the interface and a response code TPM_RC_FAILURE make the chip
 * FAILED.
 *
 * The interface's waits end at the same times, so a stop is answered at the
 * latest TPM_TIMEOUT_B_MS after it was asked for, except where the firmware's
 * method waits for the end of the command (TPM_START_ACPI,
 * TPM_START_CRB_ACPI).
 */
int tpm2_command(struct tpm_chip *chip, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned wait, uint64_t deadline);

/*
 * Gives a response's code in the form to compare with the values above: the
 * parameter bit and the parameter's, handle's or session's number of a
 * format-one code (bit 7 set) are taken off, any other code is as it is.
 */
uint32_t tpm2_code(const uint8_t *response, size_t size);

/*
 * Starts a chip whose interface was found and fills the fixed part of its
 * node's information and the state it begins with: reads the manufacturer,
 * the firmware's version and the largest sizes, sends TPM2_Startup(CLEAR) if
 * the firmware did not, and unloads the keys and sessions the firmware left.
 * A chip that does not answer by the deadline begins as STUCK, one that says
 * it is broken as FAILED; both are 0 here, since their node is published.
 */
int tpm2_start(struct tpm_chip *chip, struct security_info *info, uint64_t deadline);

/*
 * Tells whether something of the command's TPM_WAIT_* ends it before its
 * deadline: 0, EINTR for a fatal signal of the process, or what
 * drv_security_stopping() said.  An interface's waits look at it too.
 */
int tpm_interrupted(struct tpm_chip *chip);

/*
 * Waits a little between two looks at a register: spins shortly during the
 * first 200 microseconds since started (a clock_ticks() time), and sleeps one
 * tick after that.  Thread context, no spinlock held.
 */
void tpm_pause(uint64_t started);

/*
 * Tells whether the mapped registers belong to a chip with the FIFO
 * interface: ENODEV when nothing is there (the vendor and device word all
 * ones or all zeros), EOPNOTSUPP when the interface's type is another one.
 * Never writes to the register that selects the interface.
 */
int tpm_tis_probe(struct tpm_chip *chip);

/*
 * Tells whether the mapped registers, or the control area alone, belong to a
 * chip with the command and response buffer interface, reads where its two
 * buffers are, once, and maps the ones outside the registers' page.  page is
 * the physical address of chip->registers, unused when that is NULL.  Takes
 * locality 0 for the reading and gives it back.  Never writes to the register
 * that selects the interface.
 *
 * ENODEV when nothing is there, EOPNOTSUPP for another interface, ETIMEDOUT
 * when the locality was not given, EIO for a buffer that cannot be one, or
 * the mapping's error.  A failure leaves nothing mapped.
 */
int tpm_crb_probe(struct tpm_chip *chip, uint64_t page);

/*
 * Unmaps the buffers tpm_crb_probe() mapped outside the registers' page, and
 * forgets both.  Harmless on a chip that has none.
 */
void tpm_crb_release(struct tpm_chip *chip);

/*
 * Reads the firmware's table (the whole table, its header included) without
 * touching anything else.  EINVAL for one shorter than 52 bytes.
 */
int tpm_acpi_table_decode(const uint8_t *data, size_t size, struct tpm_table *table);

/*
 * Starts the command in the CRB's buffer through the device's _DSM
 * (TPM_START_ACPI, TPM_START_CRB_ACPI).  EIO when the firmware says no.
 * Takes the firmware interpreter's lock under the node's operations mutex.
 */
int tpm_acpi_start(struct tpm_chip *chip);

#endif
