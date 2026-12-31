/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB Audio Class (UAC 1.0 and 2.0) descriptor parser.
 *
 * Parses AudioControl topology (terminals, Feature Units, Clock Sources)
 * and AudioStreaming alternate settings (Format Type I, discrete and
 * continuous sample rates, data and feedback endpoints) without touching
 * USB core state.
 */

#include <drivers/usb/usb-audio-desc.h>

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>

/* Minimum descriptor lengths from UAC 1.0 and UAC 2.0 specifications. */
#define UAC1_AC_HEADER_MIN		8U
#define UAC2_AC_HEADER_MIN		9U
#define UAC1_INPUT_TERMINAL_MIN		12U
#define UAC2_INPUT_TERMINAL_MIN		17U
#define UAC1_OUTPUT_TERMINAL_MIN	9U
#define UAC2_OUTPUT_TERMINAL_MIN	12U
#define UAC1_FEATURE_UNIT_MIN		7U
#define UAC2_FEATURE_UNIT_MIN		6U
#define UAC_MIXER_SELECTOR_MIN		6U
#define UAC2_CLOCK_SOURCE_MIN		8U
#define UAC2_CLOCK_SELECTOR_MIN		7U
#define UAC2_CLOCK_MULTIPLIER_MIN	7U
#define UAC1_AS_GENERAL_MIN		7U
#define UAC2_AS_GENERAL_MIN		16U
#define UAC1_FORMAT_TYPE_I_MIN		11U
#define UAC1_FORMAT_TYPE_I_CONT_MIN	14U
#define UAC2_FORMAT_TYPE_I_MIN		6U
#define UAC1_EP_GENERAL_MIN		7U
#define UAC2_EP_GENERAL_MIN		8U

/* Maximum depth when walking topology or clock chains to prevent cycles. */
#define UAC_GRAPH_DEPTH_MAX		16U

static void uac_memzero(void *dst, size_t len);
static uint16_t uac_get_le16(const uint8_t *p);
static uint32_t uac_get_le24(const uint8_t *p);
static uint32_t uac_get_le32(const uint8_t *p);
static int uac_parse_ac_one(enum uac_version version, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_ac_header(enum uac_version version, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_input_terminal(enum uac_version version, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_output_terminal(enum uac_version version, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_feature_unit(enum uac_version version, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_mixer_or_selector(enum uac_unit_type type, const uint8_t *d, size_t len, struct uac_control_desc *out);
static int uac_parse_clock_entity(uint8_t subtype, const uint8_t *d, size_t len, struct uac_control_desc *out);
static uint32_t uac1_decode_fu_bits(uint32_t raw);
static uint32_t uac2_decode_fu_bits(uint32_t raw);
static int uac_parse_as_one(enum uac_version version, const uint8_t *d, size_t len, struct uac_as_alt *out);
static const struct uac_unit *uac_find_unit(const struct uac_control_desc *ac, uint8_t id);
static uint8_t uac_resolve_clock(const struct uac_control_desc *ac, uint8_t clock_id);
static int uac_find_playback_fu(const struct uac_control_desc *ac, uint8_t unit_id, uint8_t target_id, unsigned depth, uint8_t *fu_id);
static int uac_find_capture_fu(const struct uac_control_desc *ac, uint8_t unit_id, unsigned depth, uint8_t *fu_id);
static void uac_fill_fu(const struct uac_unit *unit, uint8_t channels, struct uac_feature_unit *fu);

/*
 * Parses an array of class-specific AudioControl descriptors.
 */
int
uac_desc_parse_ac(
	enum uac_version version,
	const void *const *descs,
	const size_t *lengths,
	unsigned count,
	struct uac_control_desc *out)
{
	unsigned index;
	const uint8_t *d;
	size_t len;
	int error;

	/* Refuses missing input or output. */
	if (descs == NULL || lengths == NULL || out == NULL)
		return EINVAL;

	/* Starts from an empty topology of this specification version. */
	uac_memzero(out, sizeof(*out));
	out->version = version;

	/* Inspects each extra descriptor belonging to the AudioControl interface. */
	for (index = 0U; index < count; index++) {
		d = descs[index];
		len = lengths[index];

		/* A descriptor too short to carry a subtype says nothing. */
		if (d == NULL || len < 3U)
			continue;

		/* Only class-specific interface descriptors describe the topology. */
		if (d[1] != UAC_CS_INTERFACE)
			continue;

		/* Records the entity it describes. */
		error = uac_parse_ac_one(version, d, len, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: topology and stream interface list populated. */
	return 0;
}

/*
 * Parses a contiguous buffer of class-specific AudioControl descriptors.
 */
int
uac_desc_parse_ac_block(
	enum uac_version version,
	const uint8_t *buf,
	size_t len,
	struct uac_control_desc *out)
{
	size_t offset;
	uint8_t dlen;
	int error;

	/* Refuses missing input or output. */
	if (buf == NULL || out == NULL)
		return EINVAL;

	/* Starts from an empty topology of this specification version. */
	uac_memzero(out, sizeof(*out));
	out->version = version;

	/* Walks length-prefixed descriptors until the buffer is exhausted. */
	offset = 0U;
	while (offset + 2U <= len) {
		dlen = buf[offset];

		/* A length that cannot be followed ends the walk. */
		if (dlen < 2U || offset + dlen > len)
			break;

		/* Records the entity a class-specific interface descriptor describes. */
		if (dlen >= 3U && buf[offset + 1U] == UAC_CS_INTERFACE) {
			error = uac_parse_ac_one(version, &buf[offset], dlen, out);
			if (error != 0)
				return error;
		}

		/* Steps to the next descriptor. */
		offset += dlen;
	}

	/* Succeeded: contiguous AudioControl block parsed. */
	return 0;
}

/*
 * Parses class-specific descriptors of one AudioStreaming alternate setting.
 */
int
uac_desc_parse_as_alt(
	enum uac_version version,
	uint8_t iface_num,
	uint8_t alt_num,
	const void *const *descs,
	const size_t *lengths,
	unsigned count,
	struct uac_as_alt *out)
{
	unsigned index;
	const uint8_t *d;
	size_t len;
	int error;

	/* Refuses missing input or output. */
	if (descs == NULL || lengths == NULL || out == NULL)
		return EINVAL;

	/* Starts from an empty alternate setting with its identity. */
	uac_memzero(out, sizeof(*out));
	out->interface_number = iface_num;
	out->alternate_setting = alt_num;

	/* Parses each class-specific interface or endpoint descriptor in the alt. */
	for (index = 0U; index < count; index++) {
		d = descs[index];
		len = lengths[index];

		/* A descriptor too short to carry a subtype says nothing. */
		if (d == NULL || len < 3U)
			continue;

		/* Adds what it says about the format or the endpoint. */
		error = uac_parse_as_one(version, d, len, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: alternate format descriptor state populated. */
	return 0;
}

/*
 * Attaches a standard isochronous endpoint descriptor to an AudioStreaming alt.
 */
void
uac_desc_add_ep(
	struct uac_as_alt *alt,
	uint8_t addr,
	uint8_t attr,
	uint16_t max_pkt,
	uint8_t interval,
	uint8_t synch_addr)
{
	uint8_t xfer_type;
	uint8_t usage;

	/* Ignores a missing alternate. */
	if (alt == NULL)
		return;

	/* Only isochronous endpoints carry audio or its feedback. */
	xfer_type = attr & UAC_EP_ATTR_TYPE_MASK;
	if (xfer_type != UAC_EP_ATTR_ISOCHRONOUS)
		return;

	/* Separates explicit feedback IN endpoints from audio data endpoints. */
	usage = (attr >> UAC_EP_ATTR_USAGE_SHIFT) & UAC_EP_ATTR_USAGE_MASK;
	if (usage == UAC_EP_USAGE_FEEDBACK) {
		alt->sync_ep_address = addr;
		alt->sync_ep_max_packet = max_pkt;
		alt->sync_ep_interval = interval;
		return;
	}

	/* The first endpoint carries the data; a later IN one is feedback. */
	if (alt->ep_address == 0U) {
		alt->ep_address = addr;
		alt->ep_attributes = attr;
		alt->ep_max_packet = max_pkt;
		alt->ep_interval = interval;

		/* UAC 1.0 names the feedback endpoint in the data endpoint. */
		if (synch_addr != 0U && alt->sync_ep_address == 0U)
			alt->sync_ep_address = synch_addr;
	} else if (alt->sync_ep_address == 0U && (addr & 0x80U) != 0U) {
		/* Some devices omit bmUsageType=Feedback and rely on bSynchAddress. */
		alt->sync_ep_address = addr;
		alt->sync_ep_max_packet = max_pkt;
		alt->sync_ep_interval = interval;
	}

	/* Succeeded: the alternate records the endpoint. */
	return;
}

/*
 * Resolves stream direction, Feature Unit, and UAC 2.0 Clock Source.
 */
int
uac_desc_resolve_path(
	const struct uac_control_desc *ac,
	struct uac_as_alt *alt)
{
	const struct uac_unit *term;
	const struct uac_unit *other;
	const struct uac_unit *fu_unit;
	unsigned index;
	uint8_t fu_id;
	int error;

	/* Refuses a missing topology or alternate. */
	if (ac == NULL || alt == NULL)
		return EINVAL;

	/* An alternate that names no terminal has no path. */
	if (alt->terminal_link == 0U)
		return ENOENT;

	/* Finds the USB Streaming terminal the alternate feeds or reads. */
	term = uac_find_unit(ac, alt->terminal_link);
	if (term == NULL)
		return ENOENT;

	/* No Feature Unit is on the path until one is found. */
	fu_id = 0U;

	/* Input USB Streaming terminal means playback; Output USB Streaming means capture. */
	if (term->type == UAC_UNIT_INPUT_TERMINAL) {
		alt->capture = 0U;

		/* UAC 2.0 names the clock at the terminal. */
		if (ac->version == UAC_VERSION_2 && term->clock_id != 0U)
			alt->clock_id = uac_resolve_clock(ac, term->clock_id);

		/* Looks for an Output Terminal that this stream reaches. */
		for (index = 0U; index < ac->unit_count; index++) {
			other = &ac->units[index];

			/* Only an Output Terminal ends a playback path. */
			if (other->type != UAC_UNIT_OUTPUT_TERMINAL)
				continue;

			/* The first path found names the Feature Unit. */
			error = uac_find_playback_fu(ac, other->id, term->id, 0U, &fu_id);
			if (error == 0) {
				/* A stream terminal without a clock borrows the output's. */
				if (alt->clock_id == 0U && ac->version == UAC_VERSION_2 && other->clock_id != 0U)
					alt->clock_id = uac_resolve_clock(ac, other->clock_id);

				break;
			}
		}
	} else if (term->type == UAC_UNIT_OUTPUT_TERMINAL) {
		alt->capture = 1U;

		/* UAC 2.0 names the clock at the terminal. */
		if (ac->version == UAC_VERSION_2 && term->clock_id != 0U)
			alt->clock_id = uac_resolve_clock(ac, term->clock_id);

		/* A capture path without a Feature Unit only lacks the controls. */
		(void)uac_find_capture_fu(ac, term->source_id, 0U, &fu_id);
	} else {
		/* Any other entity is not a stream's end. */
		return ENOENT;
	}

	/* Takes the controls of the Feature Unit on the path. */
	if (fu_id != 0U) {
		fu_unit = uac_find_unit(ac, fu_id);
		if (fu_unit != NULL)
			uac_fill_fu(fu_unit, alt->channels, &alt->fu);
	}

	/* Succeeded: direction, clock source, and Feature Unit resolved. */
	return 0;
}

/*
 * Parses a UAC 2.0 Layout 3 Parameter Block of sample rate ranges.
 */
int
uac_desc_parse_clock_ranges(
	const uint8_t *buf,
	size_t len,
	struct uac_as_alt *alt)
{
	uint16_t num_ranges;
	uint16_t index;
	size_t offset;
	uint32_t rmin;
	uint32_t rmax;
	uint32_t rres;

	/* Refuses a block too short to say how many ranges it holds. */
	if (buf == NULL || alt == NULL || len < 2U)
		return EINVAL;

	/* Replaces whatever rates the alternate had. */
	num_ranges = uac_get_le16(buf);
	alt->rate_count = 0U;
	alt->continuous_rates = 0U;
	alt->min_rate = 0U;
	alt->max_rate = 0U;

	/* Each Layout 3 subrange is 12 bytes: dMIN(4), dMAX(4), dRES(4). */
	offset = 2U;
	for (index = 0U; index < num_ranges; index++) {
		/* A truncated block ends the list early. */
		if (offset + 12U > len)
			break;

		/* Reads one subrange. */
		rmin = uac_get_le32(&buf[offset]);
		rmax = uac_get_le32(&buf[offset + 4U]);
		rres = uac_get_le32(&buf[offset + 8U]);
		offset += 12U;

		/* One rate, a continuous span, or a stepped span kept by its ends. */
		if (rmin == rmax) {
			/* Records the single rate while there is room. */
			if (alt->rate_count < UAC_RATES_MAX) {
				alt->rates[alt->rate_count] = rmin;
				alt->rate_count++;
			}
		} else if (rmin < rmax && rres == 0U) {
			alt->continuous_rates = 1U;
			alt->min_rate = rmin;
			alt->max_rate = rmax;
		} else if (rmin < rmax && alt->rate_count < UAC_RATES_MAX) {
			alt->rates[alt->rate_count] = rmin;
			alt->rate_count++;

			/* Records the upper end while there is room. */
			if (alt->rate_count < UAC_RATES_MAX) {
				alt->rates[alt->rate_count] = rmax;
				alt->rate_count++;
			}
		}
	}

	/* A block that yields no rate leaves the alternate unusable. */
	if (alt->rate_count == 0U && alt->continuous_rates == 0U)
		return ENOENT;

	/* Succeeded: sample rates extracted from UAC 2.0 clock range block. */
	return 0;
}

/*
 * Reports whether an AudioStreaming alternate supports the given sample rate.
 */
int
uac_desc_alt_supports_rate(
	const struct uac_as_alt *alt,
	uint32_t rate)
{
	unsigned index;

	/* No alternate or no rate supports nothing. */
	if (alt == NULL || rate == 0U)
		return 0;

	/* A continuous span covers every rate inside it. */
	if (alt->continuous_rates != 0U &&
	    rate >= alt->min_rate &&
	    rate <= alt->max_rate)
		return 1;

	/* Looks for the rate among the discrete ones. */
	for (index = 0U; index < alt->rate_count; index++) {
		/* The alternate lists this rate. */
		if (alt->rates[index] == rate)
			return 1;
	}

	/* Not supported by this alternate. */
	return 0;
}

/* Zeroes a byte range without external libc dependencies. */
static void
uac_memzero(
	void *dst,
	size_t len)
{
	uint8_t *p;
	size_t i;

	/* Clears every byte of the range. */
	p = (uint8_t *)dst;
	for (i = 0U; i < len; i++)
		p[i] = 0U;

	/* Succeeded: the range is zero. */
	return;
}

/* Reads a 16-bit little-endian integer. */
static uint16_t
uac_get_le16(
	const uint8_t *p)
{
	/* The low byte comes first. */
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Reads a 24-bit little-endian integer. */
static uint32_t
uac_get_le24(
	const uint8_t *p)
{
	/* Three bytes, the lowest first. */
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

/* Reads a 32-bit little-endian integer. */
static uint32_t
uac_get_le32(
	const uint8_t *p)
{
	/* Four bytes, the lowest first. */
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

/* Dispatches one AudioControl class-specific descriptor by bDescriptorSubtype. */
static int
uac_parse_ac_one(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	uint8_t subtype;
	int error;

	/* Hands the descriptor to the parser of its kind; an unknown one is skipped. */
	error = 0;
	subtype = d[2];
	switch (subtype) {
	case UAC_AC_HEADER:
		error = uac_parse_ac_header(version, d, len, out);
		break;
	case UAC_AC_INPUT_TERMINAL:
		error = uac_parse_input_terminal(version, d, len, out);
		break;
	case UAC_AC_OUTPUT_TERMINAL:
		error = uac_parse_output_terminal(version, d, len, out);
		break;
	case UAC_AC_FEATURE_UNIT:
		error = uac_parse_feature_unit(version, d, len, out);
		break;
	case UAC_AC_MIXER_UNIT:
		error = uac_parse_mixer_or_selector(UAC_UNIT_MIXER, d, len, out);
		break;
	case UAC_AC_SELECTOR_UNIT:
		error = uac_parse_mixer_or_selector(UAC_UNIT_SELECTOR, d, len, out);
		break;
	case UAC_AC_CLOCK_SOURCE:
	case UAC_AC_CLOCK_SELECTOR:
	case UAC_AC_CLOCK_MULTIPLIER:
		/* Only UAC 2.0 has clock entities. */
		if (version == UAC_VERSION_2)
			error = uac_parse_clock_entity(subtype, d, len, out);

		break;
	default:
		break;
	}

	/* Reports a malformed descriptor. */
	if (error != 0)
		return error;

	/* Succeeded: the descriptor is recorded or skipped. */
	return 0;
}

/* Parses an AudioControl Header descriptor (UAC 1.0 or UAC 2.0). */
static int
uac_parse_ac_header(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	uint8_t count;
	uint8_t index;

	/* UAC 1.0 lists its streaming interfaces in the header. */
	if (version == UAC_VERSION_1) {
		/* Refuses a truncated header. */
		if (len < UAC1_AC_HEADER_MIN)
			return EINVAL;

		/* Records the specification release. */
		out->bcd_adc = uac_get_le16(&d[3]);

		/* Records each listed interface the descriptor really holds. */
		count = d[7];
		for (index = 0U; index < count; index++) {
			/* A count past the descriptor's end stops the list. */
			if (8U + (size_t)index >= len)
				break;

			/* Keeps the number while there is room. */
			if (out->stream_interface_count < UAC_INTERFACES_MAX) {
				out->stream_interfaces[out->stream_interface_count] = d[8U + index];
				out->stream_interface_count++;
			}
		}

		/* Succeeded: UAC 1.0 header and its interface list parsed. */
		return 0;
	}

	/* Refuses a truncated header. */
	if (len < UAC2_AC_HEADER_MIN)
		return EINVAL;

	/* Records the specification release. */
	out->bcd_adc = uac_get_le16(&d[3]);

	/* Succeeded: UAC 2.0 AudioControl header parsed. */
	return 0;
}

/* Parses an Input Terminal descriptor. */
static int
uac_parse_input_terminal(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	struct uac_unit *unit;

	/* Refuses a truncated descriptor of either version. */
	if (version == UAC_VERSION_1 && len < UAC1_INPUT_TERMINAL_MIN)
		return EINVAL;
	else if (version == UAC_VERSION_2 && len < UAC2_INPUT_TERMINAL_MIN)
		return EINVAL;

	/* A topology larger than the table drops the rest. */
	if (out->unit_count >= UAC_UNITS_MAX)
		return 0;

	/* Takes the next entry. */
	unit = &out->units[out->unit_count];
	out->unit_count++;

	/* Records the terminal and, for UAC 2.0, its clock. */
	unit->id = d[3];
	unit->type = UAC_UNIT_INPUT_TERMINAL;
	unit->terminal_type = uac_get_le16(&d[4]);

	/* Only UAC 2.0 names a clock here. */
	if (version == UAC_VERSION_2)
		unit->clock_id = d[7];

	/* Succeeded: Input Terminal recorded. */
	return 0;
}

/* Parses an Output Terminal descriptor. */
static int
uac_parse_output_terminal(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	struct uac_unit *unit;

	/* Refuses a truncated descriptor of either version. */
	if (version == UAC_VERSION_1 && len < UAC1_OUTPUT_TERMINAL_MIN)
		return EINVAL;
	else if (version == UAC_VERSION_2 && len < UAC2_OUTPUT_TERMINAL_MIN)
		return EINVAL;

	/* A topology larger than the table drops the rest. */
	if (out->unit_count >= UAC_UNITS_MAX)
		return 0;

	/* Takes the next entry. */
	unit = &out->units[out->unit_count];
	out->unit_count++;

	/* Records the terminal, what feeds it and, for UAC 2.0, its clock. */
	unit->id = d[3];
	unit->type = UAC_UNIT_OUTPUT_TERMINAL;
	unit->terminal_type = uac_get_le16(&d[4]);
	unit->source_id = d[7];

	/* Only UAC 2.0 names a clock here. */
	if (version == UAC_VERSION_2)
		unit->clock_id = d[8];

	/* Succeeded: Output Terminal recorded. */
	return 0;
}

/* Parses a Feature Unit descriptor for UAC 1.0 or UAC 2.0. */
static int
uac_parse_feature_unit(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	struct uac_unit *unit;
	uint8_t ctrl_size;
	size_t offset;
	unsigned ch;
	uint32_t raw;

	/* Refuses a truncated descriptor of either version. */
	if (version == UAC_VERSION_1 && len < UAC1_FEATURE_UNIT_MIN)
		return EINVAL;
	else if (version == UAC_VERSION_2 && len < UAC2_FEATURE_UNIT_MIN)
		return EINVAL;

	/* A topology larger than the table drops the rest. */
	if (out->unit_count >= UAC_UNITS_MAX)
		return 0;

	/* Takes the next entry. */
	unit = &out->units[out->unit_count];
	out->unit_count++;

	/* Records the unit and what feeds it. */
	unit->id = d[3];
	unit->type = UAC_UNIT_FEATURE;
	unit->source_id = d[4];

	/* UAC 1.0 sizes its bmaControls itself; UAC 2.0 fixes them at four bytes. */
	if (version == UAC_VERSION_1) {
		ctrl_size = d[5];

		/* A unit with no control bytes offers no controls. */
		if (ctrl_size == 0U)
			return 0;

		/* Decodes the master channel's controls. */
		offset = 6U;
		if (offset + ctrl_size <= len) {
			raw = d[offset];

			/* A two-byte control word carries its high byte next. */
			if (ctrl_size >= 2U)
				raw |= (uint32_t)d[offset + 1U] << 8;

			/* Records what the master channel offers. */
			unit->master_controls = uac1_decode_fu_bits(raw);
		}

		/* Decodes the controls of each tracked channel the descriptor holds. */
		for (ch = 0U; ch < UAC_CHANNELS_MAX; ch++) {
			offset += ctrl_size;

			/* The descriptor holds no more channels. */
			if (offset + ctrl_size > len)
				break;

			/* Reads this channel's control word, one or two bytes. */
			raw = d[offset];
			if (ctrl_size >= 2U)
				raw |= (uint32_t)d[offset + 1U] << 8;

			/* Records what the channel offers. */
			unit->channel_controls[ch] = uac1_decode_fu_bits(raw);
		}

		/* Succeeded: UAC 1.0 Feature Unit recorded. */
		return 0;
	}

	/* UAC 2.0 uses 4-byte bmaControls starting at offset 5 (excluding iFeature). */
	offset = 5U;
	if (offset + 4U <= len - 1U) {
		raw = uac_get_le32(&d[offset]);
		unit->master_controls = uac2_decode_fu_bits(raw);
	}

	/* Decodes the controls of each tracked channel the descriptor holds. */
	for (ch = 0U; ch < UAC_CHANNELS_MAX; ch++) {
		offset += 4U;

		/* The descriptor holds no more channels. */
		if (offset + 4U > len - 1U)
			break;

		/* Records what the channel offers. */
		raw = uac_get_le32(&d[offset]);
		unit->channel_controls[ch] = uac2_decode_fu_bits(raw);
	}

	/* Succeeded: Feature Unit recorded. */
	return 0;
}

/* Parses a Mixer or Selector Unit so topology traversal can cross it. */
static int
uac_parse_mixer_or_selector(
	enum uac_unit_type type,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	struct uac_unit *unit;
	uint8_t pins;
	uint8_t index;

	/* Refuses a truncated descriptor. */
	if (len < UAC_MIXER_SELECTOR_MIN)
		return EINVAL;

	/* A topology larger than the table drops the rest. */
	if (out->unit_count >= UAC_UNITS_MAX)
		return 0;

	/* Takes the next entry. */
	unit = &out->units[out->unit_count];
	out->unit_count++;

	/* Records the unit and each input pin the descriptor holds. */
	unit->id = d[3];
	unit->type = type;
	pins = d[4];
	for (index = 0U; index < pins; index++) {
		/* A pin count past the descriptor's end stops the list. */
		if (5U + (size_t)index >= len)
			break;

		/* Keeps the source while there is room. */
		if (unit->source_count < UAC_UNIT_SOURCES_MAX) {
			unit->source_ids[unit->source_count] = d[5U + index];
			unit->source_count++;
		}
	}

	/* The first source stands for the unit where one is enough. */
	if (unit->source_count > 0U)
		unit->source_id = unit->source_ids[0];

	/* Succeeded: Mixer or Selector Unit recorded. */
	return 0;
}

/* Parses a UAC 2.0 Clock Source, Clock Selector, or Clock Multiplier. */
static int
uac_parse_clock_entity(
	uint8_t subtype,
	const uint8_t *d,
	size_t len,
	struct uac_control_desc *out)
{
	struct uac_unit *unit;

	/* A topology larger than the table drops the rest. */
	if (out->unit_count >= UAC_UNITS_MAX)
		return 0;

	/* A Clock Source is where a clock chain ends. */
	if (subtype == UAC_AC_CLOCK_SOURCE) {
		/* Refuses a truncated descriptor. */
		if (len < UAC2_CLOCK_SOURCE_MIN)
			return EINVAL;

		/* Records the source and its frequency controls. */
		unit = &out->units[out->unit_count];
		out->unit_count++;
		unit->id = d[3];
		unit->type = UAC_UNIT_CLOCK_SOURCE;
		unit->master_controls = d[5];

		/* Succeeded: Clock Source recorded. */
		return 0;
	}

	/* A Clock Selector is followed through its first input. */
	if (subtype == UAC_AC_CLOCK_SELECTOR) {
		/* Refuses a truncated descriptor. */
		if (len < UAC2_CLOCK_SELECTOR_MIN)
			return EINVAL;

		/* Records the selector and that input. */
		unit = &out->units[out->unit_count];
		out->unit_count++;
		unit->id = d[3];
		unit->type = UAC_UNIT_CLOCK_SELECTOR;

		/* Takes the first input pin when the descriptor holds one. */
		if (d[4] > 0U && 5U < len)
			unit->source_id = d[5];

		/* Succeeded: Clock Selector recorded. */
		return 0;
	}

	/* Refuses a truncated Clock Multiplier. */
	if (len < UAC2_CLOCK_MULTIPLIER_MIN)
		return EINVAL;

	/* Records the multiplier and its input. */
	unit = &out->units[out->unit_count];
	out->unit_count++;
	unit->id = d[3];
	unit->type = UAC_UNIT_CLOCK_MULTIPLIER;
	unit->source_id = d[6];

	/* Succeeded: UAC 2.0 clock entity recorded. */
	return 0;
}

/* Maps UAC 1.0 Feature Unit bmaControls bits to normalized capability flags. */
static uint32_t
uac1_decode_fu_bits(
	uint32_t raw)
{
	uint32_t caps;

	/* A UAC 1.0 control that is present can also be written. */
	caps = 0U;
	if ((raw & 0x01U) != 0U)
		caps |= UAC_FU_CAP_MUTE | UAC_FU_CAP_MUTE_RW;

	/* Bit 1 is the volume control. */
	if ((raw & 0x02U) != 0U)
		caps |= UAC_FU_CAP_VOLUME | UAC_FU_CAP_VOLUME_RW;

	/* Reports the normalized capabilities. */
	return caps;
}

/* Maps UAC 2.0 Feature Unit 2-bit control fields to normalized capability flags. */
static uint32_t
uac2_decode_fu_bits(
	uint32_t raw)
{
	uint32_t caps;
	uint32_t mute_bits;
	uint32_t vol_bits;

	/* Splits the mute and volume fields. */
	caps = 0U;
	mute_bits = raw & 0x03U;
	vol_bits = (raw >> 2) & 0x03U;

	/* A field of 1 is read-only, 3 is read and write. */
	if (mute_bits == 0x01U || mute_bits == 0x03U)
		caps |= UAC_FU_CAP_MUTE;

	/* Only the value 3 lets the host write it. */
	if (mute_bits == 0x03U)
		caps |= UAC_FU_CAP_MUTE_RW;

	/* The volume field uses the same encoding. */
	if (vol_bits == 0x01U || vol_bits == 0x03U)
		caps |= UAC_FU_CAP_VOLUME;

	/* Only the value 3 lets the host write it. */
	if (vol_bits == 0x03U)
		caps |= UAC_FU_CAP_VOLUME_RW;

	/* Reports the normalized capabilities. */
	return caps;
}

/* Parses one AudioStreaming CS_INTERFACE or CS_ENDPOINT descriptor. */
static int
uac_parse_as_one(
	enum uac_version version,
	const uint8_t *d,
	size_t len,
	struct uac_as_alt *out)
{
	uint8_t dtype;
	uint8_t subtype;
	uint8_t freq_type;
	uint8_t index;
	uint32_t bm_formats;
	uint16_t format_tag;

	/* Reads the descriptor's type and subtype. */
	dtype = d[1];
	subtype = d[2];

	/* The class endpoint descriptor says whether the rate is set per endpoint. */
	if (dtype == UAC_CS_ENDPOINT && subtype == UAC_EP_GENERAL) {
		/* The two versions lay the descriptor out differently. */
		if (version == UAC_VERSION_1) {
			/* Refuses a truncated descriptor. */
			if (len < UAC1_EP_GENERAL_MIN)
				return EINVAL;

			/* Records the sampling frequency control. */
			if ((d[3] & 0x01U) != 0U)
				out->ep_freq_control = 1U;
		} else {
			/* Refuses a truncated descriptor. */
			if (len < UAC2_EP_GENERAL_MIN)
				return EINVAL;
		}

		/* Succeeded: endpoint descriptor parsed. */
		return 0;
	}

	/* Nothing else but class interface descriptors matters. */
	if (dtype != UAC_CS_INTERFACE)
		return 0;

	/* AS General links the alternate to a terminal and names its format. */
	if (subtype == UAC_AS_GENERAL) {
		/* The two versions name the format differently. */
		if (version == UAC_VERSION_1) {
			/* Refuses a truncated descriptor. */
			if (len < UAC1_AS_GENERAL_MIN)
				return EINVAL;

			/* Records the terminal and whether the tag is PCM. */
			out->terminal_link = d[3];
			format_tag = uac_get_le16(&d[5]);
			if (format_tag == UAC1_FORMAT_PCM)
				out->is_pcm = 1U;
		} else {
			/* Refuses a truncated descriptor. */
			if (len < UAC2_AS_GENERAL_MIN)
				return EINVAL;

			/* Records the terminal, whether PCM is offered, and the channels. */
			out->terminal_link = d[3];
			bm_formats = uac_get_le32(&d[6]);
			if (d[5] == UAC_FORMAT_TYPE_I && (bm_formats & UAC2_FORMAT_PCM_BIT) != 0U)
				out->is_pcm = 1U;

			/* UAC 2.0 gives the channel count here. */
			out->channels = d[10];
		}

		/* Succeeded: AS General parsed. */
		return 0;
	}

	/* The format descriptor gives the sample layout and, for UAC 1.0, the rates. */
	if (subtype == UAC_AS_FORMAT_TYPE) {
		/* Only Type I formats are PCM. */
		if (len < 4U || d[3] != UAC_FORMAT_TYPE_I)
			return 0;

		/* UAC 2.0 carries only the sample layout here. */
		if (version == UAC_VERSION_2) {
			/* Refuses a truncated descriptor. */
			if (len < UAC2_FORMAT_TYPE_I_MIN)
				return EINVAL;

			/* Records the sample layout. */
			out->subslot_size = d[4];
			out->bit_resolution = d[5];

			/* Succeeded: UAC 2.0 sample layout recorded. */
			return 0;
		}

		/* Refuses a truncated descriptor. */
		if (len < UAC1_FORMAT_TYPE_I_MIN)
			return EINVAL;

		/* Records the channel count and sample layout. */
		out->channels = d[4];
		out->subslot_size = d[5];
		out->bit_resolution = d[6];
		freq_type = d[7];

		/* A frequency type of zero gives a continuous span, otherwise a list. */
		if (freq_type == 0U) {
			/* Refuses a span cut short. */
			if (len < UAC1_FORMAT_TYPE_I_CONT_MIN)
				return EINVAL;

			/* Records the span's ends. */
			out->continuous_rates = 1U;
			out->min_rate = uac_get_le24(&d[8]);
			out->max_rate = uac_get_le24(&d[11]);
		} else {
			/* Records each listed rate the descriptor really holds. */
			for (index = 0U; index < freq_type; index++) {
				/* A list cut short ends early. */
				if (8U + ((size_t)index + 1U) * 3U > len)
					break;

				/* Keeps the rate while there is room. */
				if (out->rate_count < UAC_RATES_MAX) {
					out->rates[out->rate_count] = uac_get_le24(&d[8U + (size_t)index * 3U]);
					out->rate_count++;
				}
			}
		}
	}

	/* Succeeded: AudioStreaming descriptor parsed. */
	return 0;
}

/* Finds a unit or terminal by its bUnitID / bTerminalID. */
static const struct uac_unit *
uac_find_unit(
	const struct uac_control_desc *ac,
	uint8_t id)
{
	unsigned index;

	/* ID zero names no entity. */
	if (id == 0U)
		return NULL;

	/* Looks for the entity carrying the ID. */
	for (index = 0U; index < ac->unit_count; index++) {
		/* This entity carries the ID. */
		if (ac->units[index].id == id)
			return &ac->units[index];
	}

	/* Reports that the topology has no such entity. */
	return NULL;
}

/* Follows UAC 2.0 Clock Selector / Multiplier chains to the underlying Clock Source. */
static uint8_t
uac_resolve_clock(
	const struct uac_control_desc *ac,
	uint8_t clock_id)
{
	const struct uac_unit *unit;
	unsigned depth;

	/* Follows the chain a bounded number of steps, so a loop cannot hang. */
	for (depth = 0U; depth < UAC_GRAPH_DEPTH_MAX; depth++) {
		/* A broken chain leads to no clock. */
		unit = uac_find_unit(ac, clock_id);
		if (unit == NULL)
			return 0U;

		/* The source is the clock. */
		if (unit->type == UAC_UNIT_CLOCK_SOURCE)
			return unit->id;

		/* A selector or multiplier passes its input's clock on. */
		if (unit->type == UAC_UNIT_CLOCK_SELECTOR ||
		    unit->type == UAC_UNIT_CLOCK_MULTIPLIER) {
			clock_id = unit->source_id;
			continue;
		}

		/* Anything else is not a clock. */
		return 0U;
	}

	/* Reports that the chain ran past the depth limit. */
	return 0U;
}

/* Walks upstream from an Output Terminal to target_id, recording the nearest Feature Unit. */
static int
uac_find_playback_fu(
	const struct uac_control_desc *ac,
	uint8_t unit_id,
	uint8_t target_id,
	unsigned depth,
	uint8_t *fu_id)
{
	const struct uac_unit *unit;
	unsigned index;
	uint8_t candidate;
	int error;

	/* The stream's terminal ends the walk. */
	if (unit_id == target_id)
		return 0;

	/* A walk too deep is taken as a loop. */
	if (depth >= UAC_GRAPH_DEPTH_MAX)
		return ENOENT;

	/* A broken chain leads nowhere. */
	unit = uac_find_unit(ac, unit_id);
	if (unit == NULL)
		return ENOENT;

	/* A mixer or selector is crossed through whichever input reaches the stream. */
	if (unit->type == UAC_UNIT_MIXER || unit->type == UAC_UNIT_SELECTOR) {
		/* Tries each input until one leads to the stream. */
		for (index = 0U; index < unit->source_count; index++) {
			candidate = 0U;
			error = uac_find_playback_fu(ac, unit->source_ids[index], target_id, depth + 1U, &candidate);
			if (error == 0) {
				/* Keeps a Feature Unit already found further down. */
				if (*fu_id == 0U)
					*fu_id = candidate;

				/* Succeeded: this input reaches the stream. */
				return 0;
			}
		}

		/* No input reaches the stream. */
		return ENOENT;
	}

	/* A unit with no source ends the walk short of the stream. */
	if (unit->source_id == 0U)
		return ENOENT;

	/* Walks on upstream. */
	candidate = 0U;
	error = uac_find_playback_fu(ac, unit->source_id, target_id, depth + 1U, &candidate);
	if (error != 0)
		return ENOENT;

	/* A Feature Unit here is nearer than any further up. */
	if (unit->type == UAC_UNIT_FEATURE)
		*fu_id = unit->id;
	else
		*fu_id = candidate;

	/* Succeeded: the stream is upstream of this unit. */
	return 0;
}

/* Walks upstream from a USB Streaming Output Terminal to find the capture Feature Unit. */
static int
uac_find_capture_fu(
	const struct uac_control_desc *ac,
	uint8_t unit_id,
	unsigned depth,
	uint8_t *fu_id)
{
	const struct uac_unit *unit;
	int error;

	/* A walk too deep or without a source leads nowhere. */
	if (depth >= UAC_GRAPH_DEPTH_MAX || unit_id == 0U)
		return ENOENT;

	/* A broken chain leads nowhere. */
	unit = uac_find_unit(ac, unit_id);
	if (unit == NULL)
		return ENOENT;

	/* The first Feature Unit upstream is the capture's. */
	if (unit->type == UAC_UNIT_FEATURE) {
		*fu_id = unit->id;
		return 0;
	}

	/* Reaching the microphone ends the path without one. */
	if (unit->type == UAC_UNIT_INPUT_TERMINAL)
		return 0;

	/* Walks on upstream. */
	error = uac_find_capture_fu(ac, unit->source_id, depth + 1U, fu_id);
	if (error != 0)
		return error;

	/* Succeeded: the path reaches its input. */
	return 0;
}

/* Copies normalized Feature Unit capabilities into the stream descriptor. */
static void
uac_fill_fu(
	const struct uac_unit *unit,
	uint8_t channels,
	struct uac_feature_unit *fu)
{
	/* Records which unit the controls are sent to. */
	uac_memzero(fu, sizeof(*fu));
	fu->unit_id = unit->id;
	fu->channels = channels;

	/* Prefers the master mute, else the per-channel one. */
	if ((unit->master_controls & UAC_FU_CAP_MUTE) != 0U) {
		fu->has_mute = 1U;
		fu->master_mute = 1U;

		/* Writable only when the descriptor says so. */
		if ((unit->master_controls & UAC_FU_CAP_MUTE_RW) != 0U)
			fu->mute_rw = 1U;
	} else if ((unit->channel_controls[0] & UAC_FU_CAP_MUTE) != 0U) {
		fu->has_mute = 1U;
		fu->master_mute = 0U;

		/* Writable only when the descriptor says so. */
		if ((unit->channel_controls[0] & UAC_FU_CAP_MUTE_RW) != 0U)
			fu->mute_rw = 1U;
	}

	/* Prefers the master volume, else the per-channel one. */
	if ((unit->master_controls & UAC_FU_CAP_VOLUME) != 0U) {
		fu->has_volume = 1U;
		fu->master_volume = 1U;

		/* Writable only when the descriptor says so. */
		if ((unit->master_controls & UAC_FU_CAP_VOLUME_RW) != 0U)
			fu->volume_rw = 1U;
	} else if ((unit->channel_controls[0] & UAC_FU_CAP_VOLUME) != 0U) {
		fu->has_volume = 1U;
		fu->master_volume = 0U;

		/* Writable only when the descriptor says so. */
		if ((unit->channel_controls[0] & UAC_FU_CAP_VOLUME_RW) != 0U)
			fu->volume_rw = 1U;
	}

	/* Succeeded: the stream knows its volume and mute controls. */
	return;
}
