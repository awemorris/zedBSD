/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi NVM of the two-image devices (8000 and 9000 families).
 *
 * The initialization image of these devices hands out the module's NVM one
 * section at a time: the driver asks for up to 2 KiB of one section at one
 * offset and reads on until an answer is shorter than asked.  The reader
 * here builds each request, takes each answer into one 32 KiB store and
 * keeps where every section lies.  The parser then reads the version, the
 * radio configuration (the antennas), the SKU (bands and amendments), the
 * location-aware-regulatory flag, the channel flags and the station address
 * out of the stored sections, into the same NVM description the newer
 * devices' NVM query fills.
 *
 * The station address comes from the MAC-override section when that holds a
 * usable one; otherwise, when the HW section exists, the caller reads it
 * from the device's WFMP registers (the parser says so), and without either
 * the NVM has none.
 *
 * Ownership: the store belongs to its caller; the functions keep no state of
 * their own and take no lock.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_NVM_H
#define KERN_DRIVERS_INTEL_WIFI_NVM_H

#include "intel-wifi-protocol.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The NVM access command: its opcode in the classic group, the length of its
 * request, the length of its answer's header, the most bytes one request
 * asks for, and the most bytes the store holds.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (NVM_ACCESS_CMD), fw/api/nvm-reg.h (the request and answer
 * layouts, version 2), mvm/nvm.c (IWL_NVM_DEFAULT_CHUNK_SIZE) and
 * cfg/8000.c and cfg/9000.c (eeprom_size, OTP_LOW_IMAGE_SIZE_32K).
 */
#define INTEL_WIFI_NVM_ACCESS_OPCODE		0x88U
#define INTEL_WIFI_NVM_ACCESS_SIZE		8U
#define INTEL_WIFI_NVM_ANSWER_HEADER_SIZE	8U
#define INTEL_WIFI_NVM_CHUNK_SIZE		2048U
#define INTEL_WIFI_NVM_STORE_SIZE		32768U

/* The longest answer to one request. */
#define INTEL_WIFI_NVM_ANSWER_MAX \
	(INTEL_WIFI_NVM_ANSWER_HEADER_SIZE + INTEL_WIFI_NVM_CHUNK_SIZE)

/*
 * The section types the reader asks for, and the number of types.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * nvm-reg.h (the section types) and cfg/8000.c and cfg/9000.c
 * (nvm_hw_section_num 10).
 */
#define INTEL_WIFI_NVM_SECTION_SW		1U
#define INTEL_WIFI_NVM_SECTION_REGULATORY	3U
#define INTEL_WIFI_NVM_SECTION_CALIBRATION	4U
#define INTEL_WIFI_NVM_SECTION_PRODUCTION	5U
#define INTEL_WIFI_NVM_SECTION_HW		10U
#define INTEL_WIFI_NVM_SECTION_MAC_OVERRIDE	11U
#define INTEL_WIFI_NVM_SECTION_PHY_SKU		12U
#define INTEL_WIFI_NVM_SECTION_TYPES		13U

/* The number of channels whose flags the regulatory section lists. */
#define INTEL_WIFI_NVM_CHANNELS			51U

/* The results of the NVM reader and parser. */
enum intel_wifi_nvm_result {
	INTEL_WIFI_NVM_OK = 0,
	INTEL_WIFI_NVM_INVALID = 1,
	INTEL_WIFI_NVM_DONE = 2,
	INTEL_WIFI_NVM_MALFORMED = 3,
	INTEL_WIFI_NVM_FULL = 4,
	INTEL_WIFI_NVM_MISSING = 5,
	INTEL_WIFI_NVM_ORDER = 6
};

/* Where the station address comes from. */
enum intel_wifi_nvm_address_source {
	INTEL_WIFI_NVM_ADDRESS_NONE = 0,
	INTEL_WIFI_NVM_ADDRESS_OVERRIDE = 1,
	INTEL_WIFI_NVM_ADDRESS_WFMP = 2
};

/* Where one section lies in the store: present is set once it was read. */
struct intel_wifi_nvm_section {
	uint32_t offset;
	uint32_t length;
	uint8_t present;
};

/*
 * The sections read so far and the request in flight.
 *
 * section is indexed by the section type.  step is the position in the read
 * order, chunk_offset the offset of the next request in that section and
 * used the bytes of the finished sections.  asked is set between a request
 * and its answer.
 */
struct intel_wifi_nvm_store {
	uint8_t bytes[INTEL_WIFI_NVM_STORE_SIZE];
	struct intel_wifi_nvm_section section[INTEL_WIFI_NVM_SECTION_TYPES];
	uint32_t used;
	uint32_t chunk_offset;
	uint32_t requests;
	uint8_t step;
	uint8_t asked;
};

/*
 * What the parser needs besides the sections: the antennas the firmware
 * file allows (its PHY SKU), and whether the firmware supports
 * location-aware regulatory.
 */
struct intel_wifi_nvm_parse_input {
	uint8_t firmware_tx_chains;
	uint8_t firmware_rx_chains;
	uint8_t lar_supported;
};

/*
 * What the parser read: the NVM description, the raw version, radio
 * configuration and SKU words, the location-aware-regulatory flag of the
 * NVM, and the station address with its source.  address is filled only
 * when address_source is OVERRIDE.
 */
struct intel_wifi_nvm_parsed {
	struct intel_wifi_protocol_nvm nvm;
	uint32_t version;
	uint32_t radio_config;
	uint32_t sku;
	uint8_t lar_enabled;
	uint8_t address_source;
	uint8_t address[6];
};

/*
 * Empties the store and starts the read at its first section.
 */
void drv_intel_wifi_nvm_store_reset(struct intel_wifi_nvm_store *store);

/*
 * Builds the next read request.
 *
 * Reports OK with the request in payload, DONE when every section was read,
 * FULL when the next answer could overflow the store, and ORDER when the
 * last request has no answer yet.
 */
int drv_intel_wifi_nvm_next_request(struct intel_wifi_nvm_store *store, uint8_t payload[INTEL_WIFI_NVM_ACCESS_SIZE]);

/*
 * Takes the answer to the last request.
 *
 * A failed status at offset 0, or any failed status other than "no more
 * data" past offset 0, drops the section; "no more data" past offset 0 and a
 * short answer end it.  Reports MALFORMED for an answer shorter than its
 * header or its data, longer than asked, or at another offset, and ORDER
 * when no request is in flight.
 */
int drv_intel_wifi_nvm_answer(struct intel_wifi_nvm_store *store, const uint8_t *payload, size_t length);

/*
 * Parses the stored sections of a family 8000 or 9000 NVM.
 *
 * Reports MISSING when a required section is absent or too short, when the
 * module has no 2.4 GHz band, no antenna or no station address source, or
 * when no 2.4 GHz channel is usable without location-aware regulatory.
 */
int drv_intel_wifi_nvm_parse(const struct intel_wifi_nvm_store *store, const struct intel_wifi_nvm_parse_input *input, struct intel_wifi_nvm_parsed *parsed);

#endif
