/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x regulatory tables.
 *
 * Declared in mt792x-regd.h.  The one table here is the world rule set: the
 * channels every country allows, with the channels that may only be listened
 * on (passive) and the ones that need radar detection marked.  Everything
 * else, the scan profile, the firmware's channel domain, the transmit power
 * limits and the link width, is derived from it, so they cannot disagree.
 * Channels that need radar detection are left out of all of them unless the
 * caller asks for them.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <kern/kcrt.h>

#include "mt792x-regd.h"

/*
 * The transmit power every listed channel is held to, in half dBm: the
 * rules of the world set allow 20 dBm.
 *
 * Values referenced: Linux 7.2 net/wireless/reg.c (world_regdom, the eirp of
 * each 2.4 GHz and 5 GHz rule: 20 dBm; reg.c is ISC licensed).
 */
#define REGD_POWER_WORLD_HALF_DBM 40

/*
 * The firmware's flag word of a channel in the channel domain: bit 0
 * disabled, bit 1 do not initiate radiation, bit 3 radar detection required.
 *
 * Values referenced: Linux 7.2 include/net/cfg80211.h (enum
 * ieee80211_channel_flags: IEEE80211_CHAN_DISABLED, IEEE80211_CHAN_NO_IR,
 * IEEE80211_CHAN_RADAR; the header is GPL-2.0-only and only these bit values
 * are used).
 */
#define REGD_DOMAIN_DISABLED 0x01U
#define REGD_DOMAIN_NO_INITIATE 0x02U
#define REGD_DOMAIN_RADAR 0x08U

/* The firmware's alpha2 of the world rule set. */
#define REGD_ALPHA2_FIRST '0'
#define REGD_ALPHA2_SECOND '0'

/* The widest width code this module knows (WLAN_LINK_WIDTH_160). */
#define REGD_WIDTH_CODE_MAX 3U

/* The distance in channel numbers between two neighbouring 20 MHz channels. */
#define REGD_CHANNEL_STEP 4

/*
 * The world rule set, channel by channel.
 *
 * Each rule of the reference set gives the channels in its frequency range
 * the flags and the width noted here.  The widest width of a channel is the
 * rule's own width, or, for a rule that asks for automatic bandwidth, the
 * span of the contiguous rules around it.
 *   - 2.4 GHz channels 1..11: no flags, 40 MHz.
 *   - Channels 12..13: no initiating radiation; automatic bandwidth, which
 *     spans the whole 2.4 GHz band, so the widest 2.4 GHz channel (40 MHz).
 *   - Channel 14: for 802.11b only (no OFDM), so it is disabled here.
 *   - 5 GHz channels 36..48: no initiating radiation; automatic bandwidth
 *     joins the rules of 36..48 and 52..64 into 5170..5330 MHz, 160 MHz.
 *   - Channels 52..64: no initiating radiation, radar detection, automatic
 *     bandwidth (the same 160 MHz span).
 *   - Channels 100..144: no initiating radiation, radar detection, 160 MHz.
 *   - Channels 149..165: no initiating radiation, 80 MHz.
 *   - Channels 169..177: no rule, so disabled.
 * The frequency of a channel is its center frequency in MHz.
 *
 * Values referenced: Linux 7.2 net/wireless/reg.c (world_regdom: the
 * frequency ranges, widths and flags of the 2.4 GHz and 5 GHz rules, and
 * reg_get_max_bandwidth_from_range, the automatic bandwidth span; reg.c is
 * ISC licensed).
 */
static const struct mt792x_regd_channel regd_world_table[] = {
	{ WLAN_BAND_2GHZ,   1, 2412, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   2, 2417, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   3, 2422, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   4, 2427, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   5, 2432, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   6, 2437, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   7, 2442, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   8, 2447, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,   9, 2452, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,  10, 2457, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,  11, 2462, 0, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,  12, 2467, MT792X_REGD_PASSIVE, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,  13, 2472, MT792X_REGD_PASSIVE, 1, 40, { 0, 0 } },
	{ WLAN_BAND_2GHZ,  14, 2484, MT792X_REGD_DISABLED, 0, 0, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  36, 5180, MT792X_REGD_PASSIVE, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  40, 5200, MT792X_REGD_PASSIVE, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  44, 5220, MT792X_REGD_PASSIVE, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  48, 5240, MT792X_REGD_PASSIVE, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  52, 5260, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  56, 5280, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  60, 5300, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ,  64, 5320, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 100, 5500, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 104, 5520, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 108, 5540, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 112, 5560, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 116, 5580, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 120, 5600, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 124, 5620, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 128, 5640, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 132, 5660, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 136, 5680, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 140, 5700, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 144, 5720, MT792X_REGD_PASSIVE | MT792X_REGD_RADAR, 3, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 149, 5745, MT792X_REGD_PASSIVE, 2, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 153, 5765, MT792X_REGD_PASSIVE, 2, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 157, 5785, MT792X_REGD_PASSIVE, 2, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 161, 5805, MT792X_REGD_PASSIVE, 2, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 165, 5825, MT792X_REGD_PASSIVE, 2, 40, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 169, 5845, MT792X_REGD_DISABLED, 0, 0, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 173, 5865, MT792X_REGD_DISABLED, 0, 0, { 0, 0 } },
	{ WLAN_BAND_5GHZ, 177, 5885, MT792X_REGD_DISABLED, 0, 0, { 0, 0 } },
};

/* The number of channels of the world table. */
#define REGD_WORLD_COUNT (sizeof(regd_world_table) / sizeof(regd_world_table[0]))

static int regd_is_listed(const struct mt792x_regd_channel *channel, unsigned options);
static int regd_count_listed(unsigned options, int band_only, uint8_t band);
static uint32_t regd_domain_flags(uint32_t flags);
static int regd_block_contains(int center, unsigned count, int primary);
static int regd_block_allows(unsigned options, uint8_t band, int center, unsigned width_code, uint8_t radio_max_width_code);

/*
 * Returns the world table and its length.
 *
 * The table is constant; the caller must not change it.
 */
int
drv_mt792x_regd_world(
	const struct mt792x_regd_channel **table,
	size_t *count)
{
	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (count == NULL)
		return EINVAL;

	/* Hands out the table and its length. */
	*table = regd_world_table;
	*count = REGD_WORLD_COUNT;

	/* Succeeded: the world table is written out. */
	return 0;
}

/*
 * Builds the scan profile of the WLAN layer.
 *
 * The profile lists the listed channels in table order; the firmware scans
 * each channel by itself, and a channel that may not be probed is scanned
 * passively.
 */
int
drv_mt792x_regd_scan_profile(
	unsigned options,
	struct wlan_scan_profile *profile)
{
	size_t index;
	size_t written;
	int listed;
	int total;

	/* Refuses a missing profile. */
	if (profile == NULL)
		return EINVAL;

	/* Refuses a table that would not fit the profile before writing anything. */
	total = regd_count_listed(options, 0, 0);
	if (total > (int)WLAN_SCAN_CHANNEL_MAX)
		return ENOBUFS;

	/* Clears the profile. */
	kern_memset(profile, 0, sizeof(*profile));

	/* Lists each channel the options allow. */
	written = 0;
	for (index = 0; index < REGD_WORLD_COUNT; index++) {
		listed = regd_is_listed(&regd_world_table[index], options);
		if (listed == 0)
			continue;

		profile->channels[written].channel = regd_world_table[index].channel;
		profile->channels[written].center_frequency_mhz = regd_world_table[index].frequency_mhz;
		profile->channels[written].flags = WLAN_SCAN_CHANNEL_OFFLOADED_DWELL;

		/* A channel that may be probed is also scanned actively. */
		if ((regd_world_table[index].flags & MT792X_REGD_PASSIVE) == 0)
			profile->channels[written].flags |= WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED;

		written++;
	}
	profile->channel_count = (uint32_t)written;

	/* Succeeded: the profile lists the channels. */
	return 0;
}

/*
 * Builds the firmware's channel domain.
 *
 * The channels are the ones of the scan profile; each one's flag word is the
 * firmware's encoding of the table's flags.
 */
int
drv_mt792x_regd_domain(
	unsigned options,
	struct mt792x_domain *domain)
{
	size_t index;
	size_t written;
	int listed;
	int total;

	/* Refuses a missing domain. */
	if (domain == NULL)
		return EINVAL;

	/* Refuses a table that would not fit the domain before writing anything. */
	total = regd_count_listed(options, 0, 0);
	if (total > (int)MT792X_DOMAIN_CHANNEL_MAX)
		return ENOBUFS;

	/* Clears the domain and names the world rule set. */
	kern_memset(domain, 0, sizeof(*domain));
	domain->alpha2[0] = REGD_ALPHA2_FIRST;
	domain->alpha2[1] = REGD_ALPHA2_SECOND;

	/* Lists each channel the options allow with its firmware flags. */
	written = 0;
	for (index = 0; index < REGD_WORLD_COUNT; index++) {
		listed = regd_is_listed(&regd_world_table[index], options);
		if (listed == 0)
			continue;

		domain->channels[written].band = regd_world_table[index].band;
		domain->channels[written].channel = regd_world_table[index].channel;
		domain->channels[written].flags = regd_domain_flags(regd_world_table[index].flags);
		written++;
	}
	domain->count = (uint16_t)written;

	/* Succeeded: the domain lists the channels. */
	return 0;
}

/*
 * Finds a channel of the world table.
 *
 * Disabled channels are found too; the flags say they are disabled.
 */
const struct mt792x_regd_channel *
drv_mt792x_regd_lookup(
	uint8_t band,
	uint8_t channel)
{
	size_t index;

	/* Searches the table for the band and channel. */
	for (index = 0; index < REGD_WORLD_COUNT; index++) {
		if (regd_world_table[index].band != band)
			continue;
		if (regd_world_table[index].channel != channel)
			continue;

		/* Reports the entry. */
		return &regd_world_table[index];
	}

	/* Reports that the table has no such channel. */
	return NULL;
}

/*
 * Narrows a link's width to what the table allows.
 *
 * A width is accepted when the radio allows it and every 20 MHz channel it
 * covers is listed and allows that width.  When it is not accepted the width
 * halves, keeping the half that holds the primary channel, until it is one
 * channel wide.
 *
 * Procedure referenced: Linux 7.2 net/wireless/chan.c
 * (cfg80211_chandef_usable: every sub-channel must be usable; mac80211
 * mlme.c narrows a width until it is usable).
 */
int
drv_mt792x_regd_link_width(
	unsigned options,
	uint8_t band,
	uint8_t primary,
	uint8_t center,
	uint8_t width_code,
	uint8_t radio_max_width_code,
	uint8_t *out_width_code,
	uint8_t *out_center)
{
	const struct mt792x_regd_channel *entry;
	unsigned width;
	int center_now;
	int contained;
	int allowed;
	int listed;

	/* Refuses missing outputs, an unknown width and an unknown band. */
	if (out_width_code == NULL)
		return EINVAL;
	if (out_center == NULL)
		return EINVAL;
	if (width_code > REGD_WIDTH_CODE_MAX)
		return EINVAL;
	if (radio_max_width_code > REGD_WIDTH_CODE_MAX)
		return EINVAL;
	if (band != WLAN_BAND_2GHZ && band != WLAN_BAND_5GHZ)
		return EINVAL;

	/* Refuses a primary channel the table does not allow at all. */
	entry = drv_mt792x_regd_lookup(band, primary);
	if (entry == NULL)
		return EINVAL;
	listed = regd_is_listed(entry, options);
	if (listed == 0)
		return EINVAL;

	/* A requested block that does not hold the primary channel falls to one channel. */
	width = width_code;
	center_now = center;
	contained = regd_block_contains(center_now, 1U << width, primary);
	if (contained == 0)
		width = 0;

	/* Halves the block toward the primary channel until the table and the radio allow it. */
	while (width > 0) {
		allowed = 0;
		if (width <= radio_max_width_code)
			allowed = regd_block_allows(options, band, center_now, width, radio_max_width_code);
		if (allowed != 0)
			break;

		/* Moves to the half of the block that holds the primary channel. */
		if (primary < center_now) {
			center_now -= (int)(1U << width);
		} else {
			center_now += (int)(1U << width);
		}
		width--;
	}

	/* One channel wide is centered on the primary channel. */
	if (width == 0)
		center_now = primary;

	/* Reports the accepted width and its center. */
	*out_width_code = (uint8_t)width;
	*out_center = (uint8_t)center_now;

	/* Succeeded: the width and center are written. */
	return 0;
}

/*
 * Builds the transmit power limits of one band.
 *
 * The channels are the ones of the scan profile; the limit of each is the
 * table's power.  The command that sends them marks the final one itself.
 */
int
drv_mt792x_regd_power(
	unsigned options,
	uint8_t band,
	struct mt792x_power_limits *limits)
{
	size_t index;
	size_t written;
	int listed;
	int total;

	/* Refuses a missing output and an unknown band. */
	if (limits == NULL)
		return EINVAL;
	if (band != WLAN_BAND_2GHZ && band != WLAN_BAND_5GHZ)
		return EINVAL;

	/* Refuses a band that would not fit before writing anything. */
	total = regd_count_listed(options, 1, band);
	if (total > (int)MT792X_POWER_CHANNEL_MAX)
		return ENOBUFS;

	/* Clears the limits; the last-command mark stays zero. */
	kern_memset(limits, 0, sizeof(*limits));
	limits->band = band;

	/* Lists each listed channel of the band with its limit. */
	written = 0;
	for (index = 0; index < REGD_WORLD_COUNT; index++) {
		if (regd_world_table[index].band != band)
			continue;
		listed = regd_is_listed(&regd_world_table[index], options);
		if (listed == 0)
			continue;

		limits->channels[written].channel = regd_world_table[index].channel;
		limits->channels[written].limit_half_dbm = regd_world_table[index].max_power_half_dbm;
		written++;
	}
	limits->count = (uint8_t)written;

	/* Succeeded: the limits list the channels. */
	return 0;
}

/*
 * Tells whether a channel is listed under the options.
 *
 * Disabled channels never are; channels that need radar detection are only
 * when the options ask for them.
 */
static int
regd_is_listed(
	const struct mt792x_regd_channel *channel,
	unsigned options)
{
	/* A disabled channel is never listed. */
	if ((channel->flags & MT792X_REGD_DISABLED) != 0)
		return 0;

	/* A radar channel is listed only when the options include radar channels. */
	if ((channel->flags & MT792X_REGD_RADAR) != 0) {
		if ((options & MT792X_REGD_INCLUDE_RADAR) == 0)
			return 0;
	}

	/* Reports a listed channel. */
	return 1;
}

/* Counts the listed channels, of one band when band_only is nonzero. */
static int
regd_count_listed(
	unsigned options,
	int band_only,
	uint8_t band)
{
	size_t index;
	int count;
	int listed;

	/* Counts every channel that is listed and in the band asked for. */
	count = 0;
	for (index = 0; index < REGD_WORLD_COUNT; index++) {
		if (band_only != 0 && regd_world_table[index].band != band)
			continue;
		listed = regd_is_listed(&regd_world_table[index], options);
		if (listed != 0)
			count++;
	}

	/* Reports the number of listed channels. */
	return count;
}

/* Converts the table's flags to the firmware's flag word. */
static uint32_t
regd_domain_flags(
	uint32_t flags)
{
	uint32_t word;

	/* Maps each table flag to its firmware bit. */
	word = 0;
	if ((flags & MT792X_REGD_DISABLED) != 0)
		word |= REGD_DOMAIN_DISABLED;
	if ((flags & MT792X_REGD_PASSIVE) != 0)
		word |= REGD_DOMAIN_NO_INITIATE;
	if ((flags & MT792X_REGD_RADAR) != 0)
		word |= REGD_DOMAIN_RADAR;

	/* Reports the firmware's word. */
	return word;
}

/*
 * Tells whether a block of count 20 MHz channels around center holds a channel.
 *
 * The channels of a block are four channel numbers apart and symmetric about
 * the center.
 */
static int
regd_block_contains(
	int center,
	unsigned count,
	int primary)
{
	unsigned index;
	int member;

	/* Compares each member of the block with the channel. */
	for (index = 0; index < count; index++) {
		member = center + (int)(index * REGD_CHANNEL_STEP) - (int)(count - 1U) * (REGD_CHANNEL_STEP / 2);
		if (member == primary)
			return 1;
	}

	/* Reports that the block does not hold the channel. */
	return 0;
}

/*
 * Tells whether the table and the radio allow a block of one width.
 *
 * Every 20 MHz channel of the block must be listed under the options and
 * allow at least the width.
 */
static int
regd_block_allows(
	unsigned options,
	uint8_t band,
	int center,
	unsigned width_code,
	uint8_t radio_max_width_code)
{
	const struct mt792x_regd_channel *entry;
	unsigned count;
	unsigned index;
	int member;
	int listed;

	/* The radio must allow the width at all. */
	if (width_code > radio_max_width_code)
		return 0;

	/* Checks each 20 MHz channel the block covers. */
	count = 1U << width_code;
	for (index = 0; index < count; index++) {
		member = center + (int)(index * REGD_CHANNEL_STEP) - (int)(count - 1U) * (REGD_CHANNEL_STEP / 2);

		/* A channel outside the table's numbers cannot be listed. */
		if (member < 1 || member > 255)
			return 0;

		entry = drv_mt792x_regd_lookup(band, (uint8_t)member);
		if (entry == NULL)
			return 0;

		listed = regd_is_listed(entry, options);
		if (listed == 0)
			return 0;

		/* The channel must allow at least this width. */
		if (entry->max_width_code < width_code)
			return 0;
	}

	/* Reports that every channel of the block allows the width. */
	return 1;
}
