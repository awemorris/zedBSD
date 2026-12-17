/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 codec as a codec driver of the Intel ACE controller.
 *
 * Each operation is a thin wrapper of the codec's own functions: it turns the
 * controller's neutral types into the codec's and calls the function the
 * controller used to call by name.  The vendor properties of the codec's
 * ACPI function, which tell which amplifiers sit under it, are read here from
 * the controller's property array, and the codec lends its SPI master to
 * those amplifiers as a control bus.
 *
 * Procedure referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_spi_probe: the sidecar properties).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"
#include "cs42l43-fn.h"
#include "cs42l43-regs.h"

/*
 * The _ADR of the codec's smart-amplifier function, which carries the vendor
 * properties of the amplifiers beneath the codec.
 *
 * Value(s) referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_find_xu_node, func_smart_amp).
 */
#define FN_SMART_AMP_FUNCTION	1U

/* The most amplifiers the codec's property list may name. */
#define FN_SIDECARS_MAX		4U

/* The largest value a vendor property of the amplifier list may have. */
#define FN_PROP_MAX		0xFFFFFFFFU

/* The size of the buffer a property name is formatted into. */
#define FN_NAME_MAX		48U

/* The file the codec's patch is read from and the largest the file may be. */
#define FN_PATCH_PATH		"/lib/firmware/cs42l43.bin"
#define FN_PATCH_MAX		0x100000U

/*
 * The sign bit and the range of the 9-bit signed volume step of the codec.
 */
#define FN_STEP_SIGN		0x100
#define FN_STEP_RANGE		0x200

/*
 * The data ports of the codec the controller streams through: the headphone
 * and the speaker share the playback port, the two microphones the capture
 * port.
 */
static const struct ace_fn_port fn_ports[] = {
	{ 5U, 0U, 2U, 16U, ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER },
	{ 1U, 1U, 2U, 16U, ACE_FN_ENDPOINT_HEADSET_MIC | ACE_FN_ENDPOINT_INTERNAL_MIC }
};

/*
 * The data of one codec: the codec itself, the control bus it lends and the
 * amplifier list the vendor properties gave.
 *
 * One instance stands for one codec on the bus.  The controller allocates it
 * with the size the operations record states.  The amplifier list is copied
 * out of the property array at creation, so the array is not kept.
 */
struct cs42l43_fn {
	struct cs42l43 codec;
	struct ace_ctrl_bus spi;
	unsigned child_count;
	uint32_t child_type[FN_SIDECARS_MAX];
	uint32_t child_mask[FN_SIDECARS_MAX];
	unsigned child_cal_valid[FN_SIDECARS_MAX];
	unsigned child_cal_index[FN_SIDECARS_MAX];
};

/* Forward declarations of the static functions. */
static int fn_create(void *priv, const struct ace_fn_env *env);
static int fn_children(void *priv, struct ace_fn_child *out, unsigned max, unsigned *count);
static const struct ace_ctrl_bus *fn_child_bus(void *priv);
static void fn_bind(void *priv, struct sdw_bus *bus, unsigned dev_num);
static int fn_probe(void *priv);
static int fn_children_init(void *priv, unsigned count);
static int fn_boot(void *priv, const struct ace_fw_image *patch, const struct ace_cancel *cancel);
static int fn_reset_seen(void *priv, uint32_t *relid);
static int fn_clock_get(void *priv, const struct ace_cancel *cancel);
static void fn_clock_put(void *priv);
static int fn_route_set(void *priv, enum ace_out out, enum ace_in in, const struct ace_cancel *cancel);
static int fn_mute(void *priv, int mute);
static int fn_volume_set(void *priv, const struct audio_volume *volume);
static int fn_speaker_level(unsigned percent, int *quarter_db);
static int fn_alert(void *priv, unsigned *plug_changed);
static int fn_jack_read(void *priv, enum ace_jack *jack);
static void fn_power_off(void *priv);
static int fn_prop(const struct ace_fn_env *env, const char *key, unsigned *found, uint64_t *value);
static int fn_out_convert(enum ace_out out, enum cs42l43_out *converted);
static int fn_in_convert(enum ace_in in, enum cs42l43_in *converted);

/*
 * The operations of the CS42L43 codec's driver.
 *
 * The table lists the codec's data port records and the way the controller
 * reaches the codec; the data's size is the one the controller allocates.
 */
const struct ace_codec_ops cs42l43_fn_ops = {
	"cs42l43",
	sizeof(struct cs42l43_fn),
	fn_ports,
	sizeof(fn_ports) / sizeof(fn_ports[0]),
	1U,
	1U,
	SDW_PR_INT1_IMPL_DEF,
	FN_PATCH_PATH,
	FN_PATCH_MAX,
	fn_create,
	fn_children,
	fn_child_bus,
	fn_bind,
	fn_probe,
	fn_children_init,
	fn_boot,
	fn_reset_seen,
	fn_clock_get,
	fn_clock_put,
	fn_route_set,
	fn_mute,
	fn_volume_set,
	fn_speaker_level,
	fn_alert,
	fn_jack_read,
	fn_power_off
};

/*
 * Creates the codec's data: reads the amplifier list out of the properties.
 *
 * The amplifier count must be at most FN_SIDECARS_MAX and every value must
 * fit 32 bits, or the firmware's list is not believed.  The properties are
 * lent for the call, so everything needed later is copied.
 */
static int
fn_create(
	void *priv,
	const struct ace_fn_env *env)
{
	struct cs42l43_fn *fn;
	char name[FN_NAME_MAX];
	uint64_t value;
	unsigned found;
	unsigned count;
	unsigned index;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* Starts from an empty record and a control bus that reaches this codec. */
	kern_memset(fn, 0, sizeof(*fn));
	fn->spi = cs42l43_spi_ctrl_bus;
	fn->spi.context = &fn->codec;

	/* Reads how many amplifiers there are; none are listed when the property is absent. */
	error = ace_fn_prop_find(env->props, env->prop_count, FN_SMART_AMP_FUNCTION,
				 "01fa-sidecar-instances", FN_SIDECARS_MAX, &value, &found);
	if (error != 0)
		return EINVAL;
	count = 0;
	if (found != 0U)
		count = (unsigned)value;

	/* Reads each amplifier's type, chip select mask and calibration index. */
	for (index = 0;
	     index < count;
	     index++) {
		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-sidecar-type", index);
		error = fn_prop(env, name, &found, &value);
		if (error != 0)
			return error;
		fn->child_type[index] = (uint32_t)value;

		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-spi-ss-gpio-mask", index);
		error = fn_prop(env, name, &found, &value);
		if (error != 0)
			return error;
		fn->child_mask[index] = (uint32_t)value;

		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-cal-data-index", index);
		error = fn_prop(env, name, &found, &value);
		if (error != 0)
			return error;
		fn->child_cal_valid[index] = found;
		fn->child_cal_index[index] = (unsigned)value;
	}

	/* The list is complete only now, so a failure above leaves none. */
	fn->child_count = count;

	/* Reads the speaker identifier only to refuse a value out of range, as the amplifiers will read it later. */
	error = fn_prop(env, "01fa-spk-id-val", &found, &value);
	if (error != 0)
		return error;

	/* Succeeded: the codec's data holds the amplifier list. */
	return 0;
}

/*
 * Gives the amplifiers the codec's vendor properties list.
 *
 * Each amplifier's chip select is its number, the order of the list.
 */
static int
fn_children(
	void *priv,
	struct ace_fn_child *out,
	unsigned max,
	unsigned *count)
{
	struct cs42l43_fn *fn;
	unsigned index;
	unsigned total;

	fn = (struct cs42l43_fn *)priv;

	/* Gives as many as the caller has room for. */
	total = fn->child_count;
	if (total > max)
		total = max;

	for (index = 0;
	     index < total;
	     index++) {
		out[index].number = index;
		out[index].type = fn->child_type[index];
		out[index].select = index;
		out[index].select_mask = fn->child_mask[index];
		out[index].cal_valid = fn->child_cal_valid[index];
		out[index].cal_index = fn->child_cal_index[index];
	}
	*count = total;

	/* Succeeded: the list is stored. */
	return 0;
}

/*
 * Gives the control bus through which the amplifiers reach the codec's SPI
 * master.
 */
static const struct ace_ctrl_bus *
fn_child_bus(
	void *priv)
{
	struct cs42l43_fn *fn;

	fn = (struct cs42l43_fn *)priv;

	/* The bus lives in the codec's data. */
	return &fn->spi;
}

/*
 * Binds the codec to a bus and a device number.
 */
static void
fn_bind(
	void *priv,
	struct sdw_bus *bus,
	unsigned dev_num)
{
	struct cs42l43_fn *fn;

	fn = (struct cs42l43_fn *)priv;

	/* The codec keeps the bus and the number the bus gave it. */
	cs42l43_bind(&fn->codec, bus, dev_num);
}

/*
 * Reads the codec's identity.
 */
static int
fn_probe(
	void *priv)
{
	struct cs42l43_fn *fn;
	struct cs42l43_identity identity;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The identity is read for the codec's own state; the controller wants only the verdict. */
	error = cs42l43_probe(&fn->codec, &identity);
	if (error != 0)
		return error;

	/* Succeeded: the codec is identified. */
	return 0;
}

/*
 * Sets up the SPI master the amplifiers are reached through.
 *
 * With no amplifier listed there is nothing to set up: the machine has no
 * speaker amplifier and the log says so.
 */
static int
fn_children_init(
	void *priv,
	unsigned count)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* A machine with no amplifier has no master to set up. */
	if (count == 0U) {
		kern_logf("cs35l56: no amplifier is listed\n");

		return ENOENT;
	}

	/* The codec's SPI master carries every frame to the amplifiers. */
	error = cs42l43_spi_init(&fn->codec);
	if (error != 0) {
		kern_logf("cs42l43: spi master setup failed: %d\n", error);

		return error;
	}

	/* Succeeded: the master is ready. */
	return 0;
}

/*
 * Boots the codec, with the patch when it needs one.
 */
static int
fn_boot(
	void *priv,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The codec decides from the processor state whether the patch is used. */
	error = cs42l43_boot(&fn->codec, patch, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the codec is ready. */
	return 0;
}

/*
 * Reads the reset indicator, which is 0 when the codec chip was reset.
 */
static int
fn_reset_seen(
	void *priv,
	uint32_t *relid)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The indicator is the codec's own register. */
	error = cs42l43_relid(&fn->codec, relid);
	if (error != 0)
		return error;

	/* Succeeded: *relid is the indicator. */
	return 0;
}

/*
 * Takes a reference on the codec's clock.
 */
static int
fn_clock_get(
	void *priv,
	const struct ace_cancel *cancel)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The first holder starts the clock. */
	error = cs42l43_pll_get(&fn->codec, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the clock runs. */
	return 0;
}

/*
 * Drops a reference on the codec's clock.
 */
static void
fn_clock_put(
	void *priv)
{
	struct cs42l43_fn *fn;

	fn = (struct cs42l43_fn *)priv;

	/* The last holder stops the clock. */
	cs42l43_pll_put(&fn->codec);
}

/*
 * Selects the output and the input of the codec.
 */
static int
fn_route_set(
	void *priv,
	enum ace_out out,
	enum ace_in in,
	const struct ace_cancel *cancel)
{
	struct cs42l43_fn *fn;
	enum cs42l43_out codec_out;
	enum cs42l43_in codec_in;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* Turns the neutral choices into the codec's own. */
	error = fn_out_convert(out, &codec_out);
	if (error != 0)
		return error;
	error = fn_in_convert(in, &codec_in);
	if (error != 0)
		return error;

	/* Writes the route. */
	error = cs42l43_route_set(&fn->codec, codec_out, codec_in, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the route is selected. */
	return 0;
}

/*
 * Mutes or unmutes the codec's outputs.
 */
static int
fn_mute(
	void *priv,
	int mute)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The outputs follow. */
	error = cs42l43_mute(&fn->codec, mute);
	if (error != 0)
		return error;

	/* Succeeded: the outputs are as asked. */
	return 0;
}

/*
 * Sets the volume of the codec's current output.
 */
static int
fn_volume_set(
	void *priv,
	const struct audio_volume *volume)
{
	struct cs42l43_fn *fn;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The codec converts the percentages itself. */
	error = cs42l43_volume_set(&fn->codec, volume);
	if (error != 0)
		return error;

	/* Succeeded: the registers hold the volume. */
	return 0;
}

/*
 * Works out the level of a speaker amplifier from a percentage.
 *
 * The codec turns a percentage into a 9-bit step of half decibels with the
 * speaker's limit of 0 dB applied; the amplifier takes the same level in
 * quarter decibels, so the answer is twice the step.
 */
static int
fn_speaker_level(
	unsigned percent,
	int *quarter_db)
{
	uint32_t code;
	int step;
	int error;

	/* The code of the speaker's volume step. */
	error = cs42l43_volume_code(CS42L43_OUT_SPEAKER, percent, &code);
	if (error != 0)
		return error;

	/* The step is a 9-bit signed number. */
	step = (int)(code & CS42L43_HPPATHVOL_STEP_MASK);
	if (step >= FN_STEP_SIGN)
		step -= FN_STEP_RANGE;

	/* One step is half a decibel, which is two quarter decibels. */
	*quarter_db = 2 * step;

	/* Succeeded: *quarter_db is the level. */
	return 0;
}

/*
 * Serves the codec's request for service and tells whether a plug changed.
 */
static int
fn_alert(
	void *priv,
	unsigned *plug_changed)
{
	struct cs42l43_fn *fn;
	struct cs42l43_events events;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The codec reads and clears its own causes. */
	kern_memset(&events, 0, sizeof(events));
	error = cs42l43_alert_service(&fn->codec, &events);
	if (error != 0)
		return error;

	/* A plug or an unplug at the jack makes the jack be read again; the end of a detect does not. */
	*plug_changed = 0;
	if (events.tip_plug != 0U || events.tip_unplug != 0U)
		*plug_changed = 1;

	/* Succeeded: the causes are served. */
	return 0;
}

/*
 * Reads what is plugged into the jack.
 */
static int
fn_jack_read(
	void *priv,
	enum ace_jack *jack)
{
	struct cs42l43_fn *fn;
	enum cs42l43_jack codec_jack;
	int error;

	fn = (struct cs42l43_fn *)priv;

	/* The codec runs the detection. */
	error = cs42l43_jack_state(&fn->codec, &codec_jack);
	if (error != 0)
		return error;

	/* Turns the codec's answer into the neutral one. */
	switch (codec_jack) {
	case CS42L43_PLUG_NONE:
		*jack = ACE_JACK_NONE;
		break;
	case CS42L43_PLUG_HEADPHONE:
		*jack = ACE_JACK_HEADPHONE;
		break;
	case CS42L43_PLUG_HEADSET:
		*jack = ACE_JACK_HEADSET;
		break;
	default:
		*jack = ACE_JACK_UNKNOWN;
		break;
	}

	/* Succeeded: *jack is what the codec saw. */
	return 0;
}

/*
 * Powers the codec down.
 */
static void
fn_power_off(
	void *priv)
{
	struct cs42l43_fn *fn;

	fn = (struct cs42l43_fn *)priv;

	/* Stops the clock and the jack bias. */
	cs42l43_power_off(&fn->codec);
}

/*
 * Reads one property of the amplifier function from the lent array.
 *
 * An absent property gives found 0 and a value of 0; a value above 32 bits
 * is refused as the list is then not believed.
 */
static int
fn_prop(
	const struct ace_fn_env *env,
	const char *key,
	unsigned *found,
	uint64_t *value)
{
	int error;

	/* Looks the property up in the amplifier function's records. */
	*value = 0;
	error = ace_fn_prop_find(env->props, env->prop_count, FN_SMART_AMP_FUNCTION, key,
				 FN_PROP_MAX, value, found);
	if (error != 0)
		return EINVAL;

	/* Succeeded: found tells whether the property exists. */
	return 0;
}

/*
 * Turns the neutral output choice into the codec's.
 */
static int
fn_out_convert(
	enum ace_out out,
	enum cs42l43_out *converted)
{
	/* Names the codec's output for each of the neutral ones. */
	switch (out) {
	case ACE_OUT_NONE:
		*converted = CS42L43_OUT_NONE;
		break;
	case ACE_OUT_HEADPHONE:
		*converted = CS42L43_OUT_HEADPHONE;
		break;
	case ACE_OUT_SPEAKER:
		*converted = CS42L43_OUT_SPEAKER;
		break;
	case ACE_OUT_BOTH:
		*converted = CS42L43_OUT_BOTH;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: *converted is the codec's output. */
	return 0;
}

/*
 * Turns the neutral input choice into the codec's.
 */
static int
fn_in_convert(
	enum ace_in in,
	enum cs42l43_in *converted)
{
	/* Names the codec's input for each of the neutral ones. */
	switch (in) {
	case ACE_IN_NONE:
		*converted = CS42L43_IN_NONE;
		break;
	case ACE_IN_INTERNAL_MIC:
		*converted = CS42L43_IN_INTERNAL_MIC;
		break;
	case ACE_IN_HEADSET_MIC:
		*converted = CS42L43_IN_HEADSET_MIC;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: *converted is the codec's input. */
	return 0;
}
