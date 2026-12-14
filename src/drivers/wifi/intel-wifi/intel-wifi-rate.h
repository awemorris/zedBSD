/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi transmit rates, independent of how the firmware encodes them.
 *
 * The firmware describes a rate as a 32-bit word whose layout changed
 * between firmware generations.  The driver decodes every word into this
 * one description and encodes from it, so the rate control and the log
 * never read a firmware word themselves.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RATE_H
#define KERN_DRIVERS_INTEL_WIFI_RATE_H

#include <stdint.h>

/* The modulation families of a rate. */
enum intel_wifi_rate_kind {
	INTEL_WIFI_RATE_CCK = 1,
	INTEL_WIFI_RATE_OFDM = 2,
	INTEL_WIFI_RATE_HT = 3,
	INTEL_WIFI_RATE_VHT = 4,
	INTEL_WIFI_RATE_HE = 5
};

/*
 * The legacy rates, as the index legacy_index holds and as the bit order of
 * a legacy rate set: 1, 2, 5.5 and 11 Mbit/s (CCK), then 6, 9, 12, 18, 24,
 * 36, 48 and 54 Mbit/s (OFDM).
 */
#define INTEL_WIFI_RATE_LEGACY_COUNT 12U
#define INTEL_WIFI_RATE_LEGACY_FIRST_OFDM 4U

/*
 * The formats of a firmware rate word, and the value a conversion reports
 * for a word it cannot express in the older format.
 *
 * Format 2 is the word the decoders of the driver read; format 3 moved the
 * MCS and the stream count of HT, VHT, HE and EHT rates
 * (drv_intel_wifi_rate_to_v2() converts).
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (the rate_n_flags versions
 * 2 and 3).
 */
#define INTEL_WIFI_RATE_WORD_FORMAT_V2 2U
#define INTEL_WIFI_RATE_WORD_FORMAT_V3 3U
#define INTEL_WIFI_RATE_WORD_UNKNOWN 0xffffffffU

/* The antennas of a rate, as the mask antennas holds. */
#define INTEL_WIFI_RATE_ANTENNA_A 0x01U
#define INTEL_WIFI_RATE_ANTENNA_B 0x02U

/*
 * One transmit rate.
 *
 * For CCK and OFDM only legacy_index (see above) and antennas mean anything.
 * For HT, VHT and HE, mcs is the per-stream MCS (0-7 for HT, 0-9 for VHT,
 * 0-11 for HE), nss the number of spatial streams, width the channel width
 * code (0: 20, 1: 40, 2: 80, 3: 160 MHz) and guard_ns the guard interval in
 * nanoseconds (800 or 400; for HE also 1600 or 3200, with he_ltf the HE-LTF
 * size 1, 2 or 4).  ldpc and stbc say whether that coding is used.  A value
 * owns nothing.
 */
struct intel_wifi_rate {
	uint8_t kind;
	uint8_t legacy_index;
	uint8_t mcs;
	uint8_t nss;
	uint8_t width;
	uint8_t antennas;
	uint8_t ldpc;
	uint8_t stbc;
	uint16_t guard_ns;
	uint8_t he_ltf;
	uint8_t reserved;
};

#endif
