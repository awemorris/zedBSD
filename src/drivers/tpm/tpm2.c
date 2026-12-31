/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the TPM 2.0 driver does whatever the interface is (tpm2.h): the
 * commands a program may send, the wait and the cancelling of a command, the
 * kernel's own commands, the chip's condition and the power.
 */

#include "tpm2.h"

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/thread.h>
#include <uapi/errno.h>

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * Where the fields of a command or a response are: the tag, the whole size,
 * the command or response code, and behind the header a command's handles, 4
 * bytes each.
 *
 * Values referenced: TPM 2.0 Library Part 1, revision 1.59, section 18.2.
 */
#define TPM_TAG_AT			0U
#define TPM_SIZE_AT			2U
#define TPM_CODE_AT			6U
#define TPM_HANDLE_SIZE			4U

/* A format-one response code, and the bits that stay when the parameter's, handle's or session's number is taken off. */
#define TPM_RC_FORMAT_ONE		0x080U
#define TPM_RC_FORMAT_ONE_MASK		0x0bfU

/* The sizes of the kernel's own commands. */
#define TPM_STARTUP_SIZE		12U
#define TPM_SHUTDOWN_SIZE		12U
#define TPM_FLUSH_CONTEXT_SIZE		14U
#define TPM_GET_CAPABILITY_SIZE		22U

/*
 * A response to TPM2_GetCapability: the header, moreData (1 byte), the
 * capability, the count, then the list; a handle is 4 bytes, a property with
 * its value 8.
 *
 * Values referenced: TPM 2.0 Library Part 3, revision 1.59, section 30.2.
 */
#define TPM_CAP_MORE_AT			10U
#define TPM_CAP_NAME_AT			11U
#define TPM_CAP_COUNT_AT		15U
#define TPM_CAP_LIST_AT			19U
#define TPM_CAP_HANDLE_ENTRY		4U
#define TPM_CAP_PROPERTY_ENTRY		8U

/*
 * The handles asked for in one TPM2_GetCapability while unloading, and the
 * most such questions for one type of handle, so that a chip whose list never
 * ends does not hold the driver.  A chip has room for only a few of each.
 */
#define TPM_FLUSH_HANDLES		16U
#define TPM_FLUSH_ROUNDS		8U

/* How long tpm_pause() spins before it sleeps, in microseconds. */
#define TPM_SPIN_US			200U

static int tpm2_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, uint64_t deadline);
static int tpm2_flush(void *context, uint64_t deadline);
static int tpm2_recover(void *context, uint64_t deadline);
static int tpm2_suspend(void *context, uint64_t deadline);
static int tpm2_resume(void *context, int *lost, uint64_t deadline);
static void tpm2_shutdown(void *context, uint64_t deadline);
static int tpm2_check_handles(uint32_t code, const uint8_t *command, size_t size);
static int tpm2_wait_done(struct tpm_chip *chip);
static void tpm2_give_up(struct tpm_chip *chip);
static int tpm2_interface_error(struct tpm_chip *chip, int error);
static void tpm2_set_condition(struct tpm_chip *chip, uint32_t condition);
static int tpm2_begin(struct tpm_chip *chip, struct security_info *info, uint64_t deadline);
static uint32_t tpm2_message_size(uint32_t reported);
static int tpm2_kernel_command(struct tpm_chip *chip, const uint8_t *command, size_t size, unsigned wait, uint64_t deadline, size_t *response_size, uint32_t *code);
static int tpm2_startup(struct tpm_chip *chip, uint16_t type, unsigned wait, uint64_t deadline, uint32_t *code);
static int tpm2_send_shutdown(struct tpm_chip *chip, uint16_t type, uint64_t deadline);
static int tpm2_get_capability(struct tpm_chip *chip, uint32_t capability, uint32_t property, uint32_t count, unsigned wait, uint64_t deadline, uint32_t *code, uint32_t *returned);
static int tpm2_property(struct tpm_chip *chip, uint32_t property, unsigned wait, uint64_t deadline, uint32_t *code, uint32_t *value);
static int tpm2_unload(struct tpm_chip *chip, unsigned wait, uint64_t deadline);
static int tpm2_unload_type(struct tpm_chip *chip, uint32_t first, unsigned wait, uint64_t deadline);
static int tpm2_flush_context(struct tpm_chip *chip, uint32_t handle, unsigned wait, uint64_t deadline);
static int tpm2_handle_listed(uint32_t first, uint32_t handle);
static uint16_t tpm2_get16(const uint8_t *at);
static uint32_t tpm2_get32(const uint8_t *at);
static void tpm2_put16(uint8_t *at, uint16_t value);
static void tpm2_put32(uint8_t *at, uint32_t value);

/* The operations of every chip's node. */
const struct drv_security_ops tpm2_security_ops = {
	.check = tpm2_check,
	.transmit = tpm2_transmit,
	.flush = tpm2_flush,
	.recover = tpm2_recover,
	.suspend = tpm2_suspend,
	.resume = tpm2_resume,
	.shutdown = tpm2_shutdown
};

/*
 * Tells whether a program may send the command.
 */
int
tpm2_check(
	void *context,
	const uint8_t *command,
	size_t size)
{
	uint32_t declared;
	uint32_t code;
	uint16_t tag;
	int error;

	UNUSED_PARAMETER(context);

	/* A command begins with a header. */
	if (size < TPM_HEADER_SIZE)
		return EINVAL;

	/* The header says as much as there is. */
	declared = tpm2_get32(command + TPM_SIZE_AT);
	if (declared != size)
		return EINVAL;

	/* A command has sessions or has none. */
	tag = tpm2_get16(command + TPM_TAG_AT);
	if (tag != TPM_ST_NO_SESSIONS &&
	    tag != TPM_ST_SESSIONS)
		return EINVAL;

	/* The command and what it works on are on the list. */
	code = tpm2_get32(command + TPM_CODE_AT);
	error = tpm2_check_handles(code, command, size);
	if (error != 0)
		return error;

	/* Succeeded: the program may send it. */
	return 0;
}

/*
 * Sends one command and takes its response.
 */
int
tpm2_command(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	unsigned wait,
	uint64_t deadline)
{
	size_t received;
	uint32_t code;
	int error;

	/* There is no response until one was taken. */
	*response_size = 0U;

	/* What every wait of this command ends at. */
	chip->deadline = deadline;
	chip->wait = wait;

	/* Nothing is begun for a process that dies, or while the system stops the chip. */
	error = tpm_interrupted(chip);
	if (error != 0)
		return error;

	/* Takes the locality and brings the chip to where it takes a command. */
	error = chip->interface->request(chip);
	if (error != 0) {
		error = tpm2_interface_error(chip, error);
		return error;
	}

	/* Writes the command, waits until the chip carried it out and reads the response. */
	received = 0U;
	error = chip->interface->send(chip, command, size);
	if (error != 0)
		error = tpm2_interface_error(chip, error);
	if (error == 0)
		error = tpm2_wait_done(chip);
	if (error == 0) {
		error = chip->interface->receive(chip, response, capacity, &received);
		if (error != 0)
			error = tpm2_interface_error(chip, error);
	}

	/* The locality goes back, whatever became of the command; a response not taken is dropped. */
	chip->interface->idle(chip);
	if (error != 0)
		return error;

	/* A response holds at least a header. */
	if (received < TPM_HEADER_SIZE)
		return EIO;

	/* A chip that says it failed stays failed; its response still goes to the caller. */
	code = tpm2_code(response, received);
	if (code == TPM_RC_FAILURE)
		tpm2_set_condition(chip, SECURITY_STATE_FAILED);

	/* Succeeded: the response is in the buffer. */
	*response_size = received;
	return 0;
}

/*
 * Gives a response's code without the parameter's number.
 */
uint32_t
tpm2_code(
	const uint8_t *response,
	size_t size)
{
	uint32_t code;

	/* A response without a whole header carries no code to trust. */
	if (size < TPM_HEADER_SIZE)
		return TPM_RC_FAILURE;

	/* A format-one code names the parameter, handle or session it is about: taken off. */
	code = tpm2_get32(response + TPM_CODE_AT);
	if ((code & TPM_RC_FORMAT_ONE) != 0U)
		code &= TPM_RC_FORMAT_ONE_MASK;

	/* Reports the code to compare. */
	return code;
}

/*
 * Starts a chip and fills its node's information.
 */
int
tpm2_start(
	struct tpm_chip *chip,
	struct security_info *info,
	uint64_t deadline)
{
	int error;

	/* What is known before the chip answers. */
	(void)kern_memset(info, 0, sizeof(*info));
	info->kind = SECURITY_KIND_TPM2;
	info->start_method = chip->start_method;
	info->link = SECURITY_LINK_CRB;
	if (chip->start_method == TPM_START_FIFO)
		info->link = SECURITY_LINK_FIFO;

	/* A node takes commands of these sizes even when the chip never told its own. */
	info->max_command = SECURITY_MESSAGE_MAX;
	info->max_response = SECURITY_MESSAGE_MAX;

	/* The chip is ready until something says otherwise. */
	chip->condition = SECURITY_STATE_READY;

	/* A chip that does not answer as it should begins as STUCK, unless it said it failed. */
	error = tpm2_begin(chip, info, deadline);
	if (error != 0)
		tpm2_set_condition(chip, SECURITY_STATE_STUCK);
	info->state = chip->condition;

	/* Succeeded: the node can be published, whatever state the chip begins in. */
	return 0;
}

/*
 * Tells whether something of the command's TPM_WAIT_* ends it before its
 * deadline.
 */
int
tpm_interrupted(
	struct tpm_chip *chip)
{
	enum signal_fatal fatal;
	int error;

	/* The power's commands are the stop itself and end with their deadline only. */
	if (chip->wait == TPM_WAIT_POWER)
		return 0;

	/* A program's command is not waited for once its process is sure to end. */
	if (chip->wait == TPM_WAIT_USER) {
		fatal = signal_fatal_pending(curthread);
		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;
	}

	/* The sleep and the shutdown; a chip without a node has neither yet. */
	if (chip->node == NULL)
		return 0;
	error = drv_security_stopping(chip->node);

	/* Reports what the node says, 0 to go on. */
	return error;
}

/*
 * Waits a little between two looks at a register.
 */
void
tpm_pause(
	uint64_t started)
{
	uint64_t now;
	uint64_t spin;

	/* Most waits end at once, so the first moments are spent spinning. */
	now = clock_ticks();
	spin = kern_us_to_ticks(TPM_SPIN_US);
	if (now - started < spin) {
		atomic_spin_hint();
		return;
	}

	/* A longer wait gives the processor away. */
	kern_thread_sleep_until(now + 1U);
}

/*
 * Sends a program's command and takes its response.
 */
static int
tpm2_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	uint64_t deadline)
{
	int error;

	/* The command ends with the program's wait. */
	error = tpm2_command(context, command, size, response, capacity, response_size, TPM_WAIT_USER, deadline);
	if (error != 0)
		return error;

	/* Succeeded: the program has the response. */
	return 0;
}

/*
 * Unloads every key and session left in the chip.
 */
static int
tpm2_flush(
	void *context,
	uint64_t deadline)
{
	int error;

	/* Every command of this looks first whether the system stops the chip. */
	error = tpm2_unload(context, TPM_WAIT_KERNEL, deadline);
	if (error != 0)
		return error;

	/* Succeeded: the chip holds nothing of anyone. */
	return 0;
}

/*
 * Brings a chip that did not answer back to where it takes a command.
 */
static int
tpm2_recover(
	void *context,
	uint64_t deadline)
{
	struct tpm_chip *chip;
	uint32_t code;
	uint32_t manufacturer;
	int error;

	chip = context;

	/* A failure lasts until a restart. */
	if (chip->condition == SECURITY_STATE_FAILED)
		return ENXIO;

	/* The first question takes the locality anew and makes the chip ready, which ends what it still ran. */
	error = tpm2_property(chip, TPM_PT_MANUFACTURER, TPM_WAIT_KERNEL, deadline, &code, &manufacturer);
	if (error != 0 && code == TPM_RC_INITIALIZE) {
		error = tpm2_startup(chip, TPM_SU_CLEAR, TPM_WAIT_KERNEL, deadline, &code);
		if (error != 0)
			return error;
		error = tpm2_property(chip, TPM_PT_MANUFACTURER, TPM_WAIT_KERNEL, deadline, &code, &manufacturer);
	}
	if (error != 0)
		return error;

	/* It took a command again. */
	tpm2_set_condition(chip, SECURITY_STATE_READY);

	/* Succeeded: the chip answers again. */
	return 0;
}

/*
 * Saves the chip's state before the system sleeps, so that it can be taken up
 * again after a wake that cost the chip its power.
 */
static int
tpm2_suspend(
	void *context,
	uint64_t deadline)
{
	struct tpm_chip *chip;
	int error;

	chip = context;

	/* Nothing counts as saved until the chip has said so. */
	chip->state_saved = 0;

	/* A chip that failed is told nothing. */
	if (chip->condition == SECURITY_STATE_FAILED)
		return ENXIO;

	/* Nor is one that did not answer before. */
	if (chip->condition != SECURITY_STATE_READY)
		return EIO;

	/* Tells it to keep its state. */
	error = tpm2_send_shutdown(chip, TPM_SU_STATE, deadline);
	if (error != 0)
		return error;

	/* The wake asks for the saved state. */
	chip->state_saved = 1;

	/* Succeeded: the chip kept its state. */
	return 0;
}

/*
 * Starts the chip after the sleep and tells whether its state was lost.
 *
 * Procedure referenced: TPM 2.0 Library Part 3, revision 1.59, sections 9.3
 * and 9.4.
 */
static int
tpm2_resume(
	void *context,
	int *lost,
	uint64_t deadline)
{
	struct tpm_chip *chip;
	uint32_t code;
	uint16_t type;
	int stuck;
	int reset;
	int error;

	chip = context;

	/* Nothing is lost until the chip shows that it was; the mark of the saved state is used once. */
	*lost = 0;
	type = TPM_SU_CLEAR;
	if (chip->state_saved)
		type = TPM_SU_STATE;
	chip->state_saved = 0;

	/* What a chip that did not answer holds is not known: it counts as lost. */
	stuck = 0;
	if (chip->condition == SECURITY_STATE_STUCK)
		stuck = 1;

	/* A failure lasts until a restart. */
	if (chip->condition == SECURITY_STATE_FAILED)
		return ENXIO;

	/* Starts the chip the way the sleep left it. */
	reset = 0;
	error = tpm2_startup(chip, type, TPM_WAIT_POWER, deadline, &code);

	/* A chip that kept nothing of what was saved is started afresh. */
	if (error != 0 &&
	    type == TPM_SU_STATE &&
	    code == TPM_RC_VALUE) {
		reset = 1;
		error = tpm2_startup(chip, TPM_SU_CLEAR, TPM_WAIT_POWER, deadline, &code);
	}

	/* It did not start: a chip that failed stays so, another one is for the node to decide. */
	if (error != 0) {
		if (chip->condition == SECURITY_STATE_FAILED)
			return ENXIO;
		return error;
	}

	/* A chip that had to be started lost what was loaded; so did one that was STUCK. */
	if (code == TPM_RC_SUCCESS || reset || stuck)
		*lost = 1;
	tpm2_set_condition(chip, SECURITY_STATE_READY);

	/* Succeeded: the chip takes commands again. */
	return 0;
}

/*
 * Tells the chip that the power goes away, so that it does not count the loss
 * of its power as a wrong try.
 */
static void
tpm2_shutdown(
	void *context,
	uint64_t deadline)
{
	struct tpm_chip *chip;

	chip = context;

	/* Only a chip that answers is told. */
	if (chip->condition != SECURITY_STATE_READY)
		return;

	/* The answer changes nothing: the machine goes down either way. */
	(void)tpm2_send_shutdown(chip, TPM_SU_CLEAR, deadline);
}

/*
 * Tells whether a command code and the handles behind the header are on the
 * list (tpm2.h).  EPERM when not, EINVAL when the command is too short for
 * its handles.
 */
static int
tpm2_check_handles(
	uint32_t code,
	const uint8_t *command,
	size_t size)
{
	uint32_t handles;
	uint32_t first;
	uint32_t second;
	int listed;

	/* How many handles the command has. */
	switch (code) {
	case TPM_CC_START_AUTH_SESSION:
		handles = 2U;
		break;
	case TPM_CC_CREATE_PRIMARY:
	case TPM_CC_CREATE:
	case TPM_CC_LOAD:
	case TPM_CC_SIGN:
	case TPM_CC_FLUSH_CONTEXT:
		handles = 1U;
		break;
	case TPM_CC_GET_CAPABILITY:
		handles = 0U;
		break;
	default:
		return EPERM;
	}

	/* The handles are all there. */
	if (size < TPM_HEADER_SIZE + handles * TPM_HANDLE_SIZE)
		return EINVAL;

	/* A command without handles has nothing more to check. */
	if (handles == 0U)
		return 0;

	/* The first handle and, when there is one, the second. */
	first = tpm2_get32(command + TPM_HEADER_SIZE);
	second = 0U;
	if (handles > 1U)
		second = tpm2_get32(command + TPM_HEADER_SIZE + TPM_HANDLE_SIZE);

	/* What each command may work on. */
	switch (code) {
	case TPM_CC_CREATE_PRIMARY:
		if (first != TPM_RH_OWNER)
			return EPERM;
		break;
	case TPM_CC_START_AUTH_SESSION:
		if ((first >> TPM_HT_SHIFT) != TPM_HT_TRANSIENT)
			return EPERM;
		if (second != TPM_RH_NULL)
			return EPERM;
		break;
	case TPM_CC_FLUSH_CONTEXT:
		listed = tpm2_handle_listed(TPM_HANDLES_LOADED_SESSION, first);
		if (listed)
			break;
		listed = tpm2_handle_listed(TPM_HANDLES_TRANSIENT, first);
		if (!listed)
			return EPERM;
		break;
	default:
		if ((first >> TPM_HT_SHIFT) != TPM_HT_TRANSIENT)
			return EPERM;
		break;
	}

	/* Succeeded: every handle is allowed. */
	return 0;
}

/*
 * Waits until the chip carried the command out.  At the command's deadline
 * (ETIMEDOUT), or when tpm_interrupted() says so, the command is cancelled and
 * that is the answer.  The response is looked for once even when the deadline
 * has passed.
 */
static int
tpm2_wait_done(
	struct tpm_chip *chip)
{
	uint64_t started;
	uint64_t now;
	int finished;
	int ended;
	int error;

	/* Looks for the response, pausing between two looks. */
	started = clock_ticks();
	for (;;) {
		finished = 0;
		error = chip->interface->done(chip, &finished);
		if (error != 0) {
			error = tpm2_interface_error(chip, error);
			return error;
		}
		if (finished)
			break;

		/* The process dies, the system stops the chip, or the command took too long. */
		ended = tpm_interrupted(chip);
		now = clock_ticks();
		if (ended == 0 && now >= chip->deadline)
			ended = ETIMEDOUT;
		if (ended != 0) {
			tpm2_give_up(chip);
			return ended;
		}

		tpm_pause(started);
	}

	/* Succeeded: the response is there. */
	return 0;
}

/*
 * Cancels the command under way and waits up to TPM_TIMEOUT_B_MS for it to
 * end; its response is left for idle() to drop.  A chip that does not end it
 * is STUCK.
 */
static void
tpm2_give_up(
	struct tpm_chip *chip)
{
	uint64_t started;
	uint64_t end;
	uint64_t now;
	int finished;
	int error;

	/* The wait below tells what came of the asking. */
	(void)chip->interface->cancel(chip);

	/* The end is the chip's to make; the time is read before the last look. */
	started = clock_ticks();
	end = started + kern_ms_to_ticks(TPM_TIMEOUT_B_MS);
	for (;;) {
		now = clock_ticks();
		finished = 0;
		error = chip->interface->done(chip, &finished);
		if (error != 0) {
			(void)tpm2_interface_error(chip, error);
			break;
		}
		if (finished)
			return;
		if (now > end)
			break;

		tpm_pause(started);
	}

	/* The chip did not end it; a broken one stays FAILED. */
	tpm2_set_condition(chip, SECURITY_STATE_STUCK);
}

/*
 * Gives the errno of an interface's step that failed: ENXIO means the chip is
 * broken, and a wait that ended early for a signal or a stop answers with
 * that instead of ETIMEDOUT.
 */
static int
tpm2_interface_error(
	struct tpm_chip *chip,
	int error)
{
	int ended;

	/* A broken chip ends its use until a restart. */
	if (error == ENXIO) {
		tpm2_set_condition(chip, SECURITY_STATE_FAILED);
		return ENXIO;
	}

	/* Why the wait ended. */
	if (error == ETIMEDOUT) {
		ended = tpm_interrupted(chip);
		if (ended != 0)
			return ended;
	}

	/* The interface's own. */
	return error;
}

/*
 * Keeps a chip's condition and tells its node, once it has one.  A failure
 * lasts until a restart.
 */
static void
tpm2_set_condition(
	struct tpm_chip *chip,
	uint32_t condition)
{
	/* Nothing takes a failure back. */
	if (chip->condition == SECURITY_STATE_FAILED)
		return;

	chip->condition = condition;

	/* Before the node is there, the chip's information carries it. */
	if (chip->node != NULL)
		drv_security_condition(chip->node, condition);
}

/*
 * Talks to a chip for the first time: reads what it is, starts it if the
 * firmware did not, and unloads what the firmware left in it.
 *
 * Procedure referenced: TPM 2.0 Library Part 3, revision 1.59, section 9.3
 * (TPM2_Startup answers TPM_RC_INITIALIZE once it was made, and every other
 * command answers that before it).
 */
static int
tpm2_begin(
	struct tpm_chip *chip,
	struct security_info *info,
	uint64_t deadline)
{
	uint32_t code;
	uint32_t manufacturer;
	uint32_t firmware;
	uint32_t size;
	int error;

	/* The first question tells whether the firmware started the chip. */
	error = tpm2_property(chip, TPM_PT_MANUFACTURER, TPM_WAIT_POWER, deadline, &code, &manufacturer);
	if (error != 0 && code == TPM_RC_INITIALIZE) {
		error = tpm2_startup(chip, TPM_SU_CLEAR, TPM_WAIT_POWER, deadline, &code);
		if (error != 0)
			return error;
		error = tpm2_property(chip, TPM_PT_MANUFACTURER, TPM_WAIT_POWER, deadline, &code, &manufacturer);
	}
	if (error != 0)
		return error;

	chip->manufacturer = manufacturer;
	info->manufacturer = manufacturer;

	/* The firmware's version, both halves. */
	error = tpm2_property(chip, TPM_PT_FIRMWARE_VERSION_1, TPM_WAIT_POWER, deadline, &code, &firmware);
	if (error != 0)
		return error;
	info->firmware[0] = firmware;

	error = tpm2_property(chip, TPM_PT_FIRMWARE_VERSION_2, TPM_WAIT_POWER, deadline, &code, &firmware);
	if (error != 0)
		return error;
	info->firmware[1] = firmware;

	/* The largest command and response. */
	error = tpm2_property(chip, TPM_PT_MAX_COMMAND_SIZE, TPM_WAIT_POWER, deadline, &code, &size);
	if (error != 0)
		return error;
	info->max_command = tpm2_message_size(size);

	error = tpm2_property(chip, TPM_PT_MAX_RESPONSE_SIZE, TPM_WAIT_POWER, deadline, &code, &size);
	if (error != 0)
		return error;
	info->max_response = tpm2_message_size(size);

	/* What the firmware left loaded belongs to nobody any more. */
	error = tpm2_unload(chip, TPM_WAIT_POWER, deadline);
	if (error != 0)
		return error;

	/* Succeeded: the chip is started and empty. */
	return 0;
}

/* Brings a size the chip reports into what the node takes; a size below a header is taken as the largest. */
static uint32_t
tpm2_message_size(
	uint32_t reported)
{
	/* A size the chip cannot mean, or more than the node carries. */
	if (reported < TPM_HEADER_SIZE ||
	    reported > SECURITY_MESSAGE_MAX)
		return SECURITY_MESSAGE_MAX;

	/* The chip's own. */
	return reported;
}

/*
 * Sends one of the kernel's own commands, again while the chip says "later"
 * (at most TPM_STARTUP_RETRY_MS), and gives its response in the chip's
 * scratch buffer and its code in *code.  Returns the interface's errors only.
 */
static int
tpm2_kernel_command(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size,
	unsigned wait,
	uint64_t deadline,
	size_t *response_size,
	uint32_t *code)
{
	uint64_t started;
	uint64_t retry_end;
	uint64_t now;
	int error;

	/* The repeating ends with its own time or with the deadline. */
	started = clock_ticks();
	retry_end = started + kern_ms_to_ticks(TPM_STARTUP_RETRY_MS);
	if (retry_end > deadline)
		retry_end = deadline;

	/* Sends until the chip answers with something else than "later". */
	for (;;) {
		error = tpm2_command(chip, command, size, chip->scratch, sizeof(chip->scratch), response_size, wait, deadline);
		if (error != 0)
			return error;

		*code = tpm2_code(chip->scratch, *response_size);
		if (*code != TPM_RC_RETRY &&
		    *code != TPM_RC_YIELDED &&
		    *code != TPM_RC_TESTING)
			break;

		/* The last "later" is the answer. */
		now = clock_ticks();
		if (now >= retry_end)
			break;

		tpm_pause(started);
	}

	/* Succeeded: the chip answered. */
	return 0;
}

/*
 * Sends TPM2_Startup; a chip that was started already is as good.  *code gets
 * the chip's answer, TPM_RC_SUCCESS when there was none.
 */
static int
tpm2_startup(
	struct tpm_chip *chip,
	uint16_t type,
	unsigned wait,
	uint64_t deadline,
	uint32_t *code)
{
	uint8_t command[TPM_STARTUP_SIZE];
	size_t response_size;
	int error;

	/* Nothing was answered yet. */
	*code = TPM_RC_SUCCESS;

	/* The command: the header and the kind of start. */
	tpm2_put16(command + TPM_TAG_AT, TPM_ST_NO_SESSIONS);
	tpm2_put32(command + TPM_SIZE_AT, sizeof(command));
	tpm2_put32(command + TPM_CODE_AT, TPM_CC_STARTUP);
	tpm2_put16(command + TPM_HEADER_SIZE, type);

	error = tpm2_kernel_command(chip, command, sizeof(command), wait, deadline, &response_size, code);
	if (error != 0)
		return error;

	/* Anything but success and "already started" leaves the chip unstarted. */
	if (*code != TPM_RC_SUCCESS &&
	    *code != TPM_RC_INITIALIZE)
		return EIO;

	/* Succeeded: the chip takes commands. */
	return 0;
}

/*
 * Sends TPM2_Shutdown.  Nothing is sent once the deadline is there, since the
 * cancelling would then only add to the time that is over.
 */
static int
tpm2_send_shutdown(
	struct tpm_chip *chip,
	uint16_t type,
	uint64_t deadline)
{
	uint8_t command[TPM_SHUTDOWN_SIZE];
	size_t response_size;
	uint64_t now;
	uint32_t code;
	int error;

	/* No time is left for a command. */
	now = clock_ticks();
	if (now >= deadline)
		return ETIMEDOUT;

	/* The command: the header and the kind of shutdown. */
	tpm2_put16(command + TPM_TAG_AT, TPM_ST_NO_SESSIONS);
	tpm2_put32(command + TPM_SIZE_AT, sizeof(command));
	tpm2_put32(command + TPM_CODE_AT, TPM_CC_SHUTDOWN);
	tpm2_put16(command + TPM_HEADER_SIZE, type);

	error = tpm2_kernel_command(chip, command, sizeof(command), TPM_WAIT_POWER, deadline, &response_size, &code);
	if (error != 0)
		return error;

	/* A chip that refused did not take it. */
	if (code != TPM_RC_SUCCESS)
		return EIO;

	/* Succeeded: the chip took it. */
	return 0;
}

/*
 * Sends TPM2_GetCapability and checks the response's form: the capability
 * asked for, no more entries than asked for, and all of them there.  The list
 * is in the chip's scratch buffer, *returned entries of it.  *code gets the
 * chip's answer, TPM_RC_SUCCESS when there was none.  EIO for a refusal or a
 * response of another form.
 */
static int
tpm2_get_capability(
	struct tpm_chip *chip,
	uint32_t capability,
	uint32_t property,
	uint32_t count,
	unsigned wait,
	uint64_t deadline,
	uint32_t *code,
	uint32_t *returned)
{
	uint8_t command[TPM_GET_CAPABILITY_SIZE];
	size_t response_size;
	size_t entry;
	uint32_t name;
	int error;

	/* Nothing was answered yet. */
	*code = TPM_RC_SUCCESS;
	*returned = 0U;

	/* The command: the capability, the first property and how many. */
	tpm2_put16(command + TPM_TAG_AT, TPM_ST_NO_SESSIONS);
	tpm2_put32(command + TPM_SIZE_AT, sizeof(command));
	tpm2_put32(command + TPM_CODE_AT, TPM_CC_GET_CAPABILITY);
	tpm2_put32(command + TPM_HEADER_SIZE, capability);
	tpm2_put32(command + TPM_HEADER_SIZE + 4U, property);
	tpm2_put32(command + TPM_HEADER_SIZE + 8U, count);

	error = tpm2_kernel_command(chip, command, sizeof(command), wait, deadline, &response_size, code);
	if (error != 0)
		return error;

	/* The chip refused. */
	if (*code != TPM_RC_SUCCESS)
		return EIO;

	/* The fixed part is there. */
	if (response_size < TPM_CAP_LIST_AT)
		return EIO;

	/* It answers the question that was asked. */
	name = tpm2_get32(chip->scratch + TPM_CAP_NAME_AT);
	if (name != capability)
		return EIO;

	/* No more entries than were asked for. */
	*returned = tpm2_get32(chip->scratch + TPM_CAP_COUNT_AT);
	if (*returned > count)
		return EIO;

	/* Every entry it counts is in the response. */
	entry = TPM_CAP_PROPERTY_ENTRY;
	if (capability == TPM_CAP_HANDLES)
		entry = TPM_CAP_HANDLE_ENTRY;
	if (response_size < TPM_CAP_LIST_AT + *returned * entry)
		return EIO;

	/* Succeeded: the list can be read. */
	return 0;
}

/* Reads one numbered property of the chip. */
static int
tpm2_property(
	struct tpm_chip *chip,
	uint32_t property,
	unsigned wait,
	uint64_t deadline,
	uint32_t *code,
	uint32_t *value)
{
	uint32_t returned;
	uint32_t name;
	int error;

	/* Asks for this one property. */
	error = tpm2_get_capability(chip, TPM_CAP_TPM_PROPERTIES, property, 1U, wait, deadline, code, &returned);
	if (error != 0)
		return error;

	/* The chip gives the next one it has when it has not this one. */
	if (returned != 1U)
		return EIO;
	name = tpm2_get32(chip->scratch + TPM_CAP_LIST_AT);
	if (name != property)
		return EIO;

	/* Succeeded: the value follows the property's number. */
	*value = tpm2_get32(chip->scratch + TPM_CAP_LIST_AT + 4U);
	return 0;
}

/* Unloads every key and every session of the chip. */
static int
tpm2_unload(
	struct tpm_chip *chip,
	unsigned wait,
	uint64_t deadline)
{
	int error;

	/* The keys. */
	error = tpm2_unload_type(chip, TPM_HANDLES_TRANSIENT, wait, deadline);
	if (error != 0)
		return error;

	/* The sessions, the HMAC and the policy ones together. */
	error = tpm2_unload_type(chip, TPM_HANDLES_LOADED_SESSION, wait, deadline);
	if (error != 0)
		return error;

	/* Succeeded: nothing is loaded. */
	return 0;
}

/*
 * Unloads the loaded handles of one type, first being the first handle of
 * it.  A chip whose list is longer than TPM_FLUSH_ROUNDS answers hold, or
 * never shrinks, gives EIO.
 */
static int
tpm2_unload_type(
	struct tpm_chip *chip,
	uint32_t first,
	unsigned wait,
	uint64_t deadline)
{
	uint32_t handles[TPM_FLUSH_HANDLES];
	uint32_t returned;
	uint32_t code;
	uint32_t index;
	unsigned round;
	uint8_t more;
	int listed;
	int error;

	/* Each question gives the first handles left, since the earlier ones are gone. */
	for (round = 0U; round < TPM_FLUSH_ROUNDS; round++) {
		error = tpm2_get_capability(chip, TPM_CAP_HANDLES, first, TPM_FLUSH_HANDLES, wait, deadline, &code, &returned);
		if (error != 0)
			return error;

		/* Copies the list, which the commands below write over. */
		more = chip->scratch[TPM_CAP_MORE_AT];
		for (index = 0U; index < returned; index++) {
			handles[index] = tpm2_get32(chip->scratch + TPM_CAP_LIST_AT + index * TPM_CAP_HANDLE_ENTRY);

			/* A handle of another type is not unloaded. */
			listed = tpm2_handle_listed(first, handles[index]);
			if (!listed)
				return EIO;
		}

		/* Unloads each of them. */
		for (index = 0U; index < returned; index++) {
			error = tpm2_flush_context(chip, handles[index], wait, deadline);
			if (error != 0)
				return error;
		}

		/* The chip had no more. */
		if (more == 0U)
			return 0;
	}

	/* The list did not end. */
	return EIO;
}

/* Unloads one key or session. */
static int
tpm2_flush_context(
	struct tpm_chip *chip,
	uint32_t handle,
	unsigned wait,
	uint64_t deadline)
{
	uint8_t command[TPM_FLUSH_CONTEXT_SIZE];
	size_t response_size;
	uint32_t code;
	int error;

	/* The command: the header and the handle. */
	tpm2_put16(command + TPM_TAG_AT, TPM_ST_NO_SESSIONS);
	tpm2_put32(command + TPM_SIZE_AT, sizeof(command));
	tpm2_put32(command + TPM_CODE_AT, TPM_CC_FLUSH_CONTEXT);
	tpm2_put32(command + TPM_HEADER_SIZE, handle);

	error = tpm2_kernel_command(chip, command, sizeof(command), wait, deadline, &response_size, &code);
	if (error != 0)
		return error;

	/* A key or session that cannot be unloaded stays in the next one's way. */
	if (code != TPM_RC_SUCCESS)
		return EIO;

	/* Succeeded: the chip forgot it. */
	return 0;
}

/*
 * Tells whether a handle belongs to the list that begins at first: a
 * transient object, or a session of either kind.
 */
static int
tpm2_handle_listed(
	uint32_t first,
	uint32_t handle)
{
	uint32_t type;

	/* The keys. */
	type = handle >> TPM_HT_SHIFT;
	if (first == TPM_HANDLES_TRANSIENT) {
		if (type == TPM_HT_TRANSIENT)
			return 1;
		return 0;
	}

	/* The sessions. */
	if (type == TPM_HT_HMAC_SESSION)
		return 1;
	if (type == TPM_HT_POLICY_SESSION)
		return 1;

	return 0;
}

/* Reads a big-endian 16-bit word. */
static uint16_t
tpm2_get16(
	const uint8_t *at)
{
	uint16_t value;

	/* The first byte is the high one. */
	value = (uint16_t)(((uint16_t)at[0] << 8) | (uint16_t)at[1]);

	return value;
}

/* Reads a big-endian 32-bit word. */
static uint32_t
tpm2_get32(
	const uint8_t *at)
{
	uint32_t value;

	/* The first byte is the highest one. */
	value = ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | (uint32_t)at[3];

	return value;
}

/* Writes a big-endian 16-bit word. */
static void
tpm2_put16(
	uint8_t *at,
	uint16_t value)
{
	/* The first byte is the high one. */
	at[0] = (uint8_t)(value >> 8);
	at[1] = (uint8_t)value;
}

/* Writes a big-endian 32-bit word. */
static void
tpm2_put32(
	uint8_t *at,
	uint32_t value)
{
	/* The first byte is the highest one. */
	at[0] = (uint8_t)(value >> 24);
	at[1] = (uint8_t)(value >> 16);
	at[2] = (uint8_t)(value >> 8);
	at[3] = (uint8_t)value;
}
