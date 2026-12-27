/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage B: Verilator RTL test of mp1-mmc.c + sd-card.c against real mp_sdio.v.
 * Wire-level SDHC card model on sd_clk_o / sd_cmd_* / sd_dat_* supporting:
 *   CMD0, 8, 55, ACMD41, 2, 3, 9, 7, 16, ACMD51, 6, ACMD6, 12, 13, 17, 18, 24, 25
 *   1-bit and 4-bit data transfers, CRC7, 4x CRC16-CCITT, R1/R1b/R2/R3/R6/R7,
 *   DAT0 busy, and programmable fault injection.
 */

#include "bridge.h"

#include "Vmp_sdio.h"
#include "verilated.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include <drivers/generic/fdt.h>
#include <drivers/platform/mp1/mp1-mmc.h>
#include <kern/disk.h>
#include <uapi/errno.h>

int rtl_bio_last_error(void);
size_t rtl_bio_last_bytes(void);
}

namespace {

constexpr uint64_t SDIO_BASE   = 0x10020000ULL;
constexpr size_t   SDIO_SIZE   = 0x10000U;
constexpr uint32_t SDIO_CLK_HZ = 100000000U;
constexpr uint32_t CARD_BLOCKS = 2048U;

uint8_t
crc7_step(uint8_t c, bool b)
{
	bool fb = (((c >> 6) & 1U) != 0U) ^ b;
	uint8_t next = static_cast<uint8_t>((c << 1) & 0x7eU);
	if (fb)
		next ^= 0x09U;
	return next;
}

uint16_t
crc16_step(uint16_t c, bool b)
{
	bool fb = (((c >> 15) & 1U) != 0U) ^ b;
	uint16_t next = static_cast<uint16_t>(c << 1);
	if (fb)
		next ^= 0x1021U;
	return next;
}

/* ========================================================================
 * Wire-level SDHC behavioral card model
 * ======================================================================== */
struct sd_card_wire {
	std::vector<uint8_t> mem;

	/* Card state */
	bool app_cmd = false;
	bool width4 = false;
	bool prev_clk = false;
	uint16_t rca = 0x1234U;
	uint32_t cur_state = 0; /* 0=IDLE, 4=TRAN, 5=DATA, 6=RCV */

	/* Wire outputs from card */
	bool cmd_oe = false;
	bool cmd_o = true;
	bool dat_oe = false;
	uint8_t dat_o = 0x0fU;

	/* CMD RX/TX */
	enum cmd_fsm { C_IDLE, C_RX, C_NCR, C_TX, C_TX_END } c_st = C_IDLE;
	uint64_t c_rx = 0;
	unsigned c_cnt = 0;
	std::vector<uint8_t> c_rsp_bits;
	unsigned c_rsp_pos = 0;
	bool c_pending = false;
	uint8_t c_idx = 0;
	uint32_t c_arg = 0;

	/* DAT RX/TX */
	enum dat_fsm {
		D_IDLE,
		D_RD_WAIT, D_RD_START, D_RD_DATA, D_RD_CRC, D_RD_STOP, D_RD_END,
		D_WR_WAIT, D_WR_DATA, D_WR_CRC, D_WR_STOP, D_WR_TOK, D_WR_BUSY, D_WR_END,
		D_CMD12_BUSY
	} d_st = D_IDLE;
	bool d_multi = false;
	uint32_t d_lba = 0;
	unsigned d_blk_len = 512;
	std::vector<uint8_t> d_buf;
	unsigned d_bidx = 0;
	unsigned d_step = 0;
	unsigned d_cnt = 0;
	uint8_t d_byte = 0;
	uint16_t d_c[4] = {};
	uint16_t d_r[4] = {};
	bool d_wr_crc_ok = true;
	unsigned d_blks_moved = 0;

	/* Fault injection knobs (cleared on trigger) */
	int inj_no_resp_cmd = -1;
	int inj_bad_cmd_crc = -1;
	int inj_bad_dat_crc_blk = -1;
	int inj_wr_nak_blk = -1;
	int inj_wr_nak_repeats = 0;
	bool inj_busy_timeout = false;
	uint64_t faults_injected = 0;

	sd_card_wire() : mem(static_cast<size_t>(CARD_BLOCKS) * 512U, 0) {}

	void push_rsp48(uint8_t idx, uint32_t payload, bool send_crc, bool corrupt_crc) {
		c_rsp_bits.clear();
		c_rsp_bits.reserve(48);
		c_rsp_bits.push_back(0); /* start */
		c_rsp_bits.push_back(0); /* card->host */
		for (int i = 5; i >= 0; i--)
			c_rsp_bits.push_back(static_cast<uint8_t>((idx >> i) & 1U));
		for (int i = 31; i >= 0; i--)
			c_rsp_bits.push_back(static_cast<uint8_t>((payload >> i) & 1U));
		uint8_t crc = 0;
		if (send_crc) {
			for (size_t i = 0; i < 40; i++)
				crc = crc7_step(crc, c_rsp_bits[i] != 0);
			if (corrupt_crc)
				crc ^= 0x55U;
		} else {
			crc = 0x7fU;
		}
		for (int i = 6; i >= 0; i--)
			c_rsp_bits.push_back(static_cast<uint8_t>((crc >> i) & 1U));
		c_rsp_bits.push_back(1); /* stop */
	}

	void push_rsp136(const uint8_t bytes15[15]) {
		c_rsp_bits.clear();
		c_rsp_bits.reserve(136);
		c_rsp_bits.push_back(0);
		c_rsp_bits.push_back(0);
		for (int i = 0; i < 6; i++)
			c_rsp_bits.push_back(1);
		uint8_t crc = 0;
		for (int b = 0; b < 15; b++) {
			for (int i = 7; i >= 0; i--) {
				uint8_t bit = static_cast<uint8_t>((bytes15[b] >> i) & 1U);
				c_rsp_bits.push_back(bit);
				crc = crc7_step(crc, bit != 0);
			}
		}
		for (int i = 6; i >= 0; i--)
			c_rsp_bits.push_back(static_cast<uint8_t>((crc >> i) & 1U));
		c_rsp_bits.push_back(1);
	}

	void load_block(uint32_t lba) {
		d_buf.resize(512);
		if (lba < CARD_BLOCKS) {
			std::memcpy(d_buf.data(), mem.data() + static_cast<size_t>(lba) * 512U, 512U);
		} else {
			std::memset(d_buf.data(), 0xff, 512U);
		}
		d_blk_len = 512;
	}

	void handle_command(uint8_t idx, uint32_t arg) {
		bool is_app = app_cmd;
		app_cmd = false;

		if (inj_no_resp_cmd == static_cast<int>(idx)) {
			inj_no_resp_cmd = -1;
			faults_injected++;
			c_st = C_IDLE;
			return;
		}
		bool bad_crc = false;
		if (inj_bad_cmd_crc == static_cast<int>(idx)) {
			inj_bad_cmd_crc = -1;
			faults_injected++;
			bad_crc = true;
		}

		uint32_t r1 = (cur_state << 9) | 0x00000100U; /* READY_FOR_DATA */

		if (is_app) {
			if (idx == 41U) {
				/* ACMD41 -> R3: busy=1 (ready), CCS=1 (SDHC), 3.3V window */
				push_rsp48(0x3fU, 0xc0ff8000U, false, false);
				c_cnt = 2; c_st = C_NCR;
				return;
			}
			if (idx == 6U) {
				/* ACMD6: SET_BUS_WIDTH */
				width4 = ((arg & 3U) == 2U);
				push_rsp48(6U, r1 | 0x20U, true, bad_crc);
				c_cnt = 2; c_st = C_NCR;
				return;
			}
			if (idx == 51U) {
				/* ACMD51: SEND_SCR (8 bytes: SD_SPEC=2, 1-bit & 4-bit supported) */
				push_rsp48(51U, r1 | 0x20U, true, bad_crc);
				c_cnt = 2; c_st = C_NCR;
				d_buf = {0x02, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
				d_blk_len = 8;
				d_multi = false;
				d_blks_moved = 0;
				d_cnt = 4;
				d_st = D_RD_WAIT;
				return;
			}
			push_rsp48(idx, r1 | 0x20U, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		}

		switch (idx) {
		case 0U: /* GO_IDLE_STATE */
			width4 = false;
			cur_state = 0;
			d_st = D_IDLE;
			c_st = C_IDLE;
			return;
		case 8U: /* SEND_IF_COND -> R7 */
			push_rsp48(8U, arg & 0xfffU, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 55U: /* APP_CMD */
			app_cmd = true;
			push_rsp48(55U, r1 | 0x20U, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 2U: { /* ALL_SEND_CID -> R2 */
			uint8_t cid[15] = {0x03, 'M', 'P', 'S', 'D', '1', '0', '0', 0x10, 0, 0, 0, 1, 0x01, 0xa0};
			push_rsp136(cid);
			c_cnt = 2; c_st = C_NCR;
			return;
		}
		case 3U: /* SEND_RELATIVE_ADDR -> R6 */
			cur_state = 3;
			push_rsp48(3U, (static_cast<uint32_t>(rca) << 16) | 0x0500U, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 9U: { /* SEND_CSD (CSD v2.0, C_SIZE = (CARD_BLOCKS/1024)-1) -> R2 */
			uint32_t c_size = (CARD_BLOCKS / 1024U) - 1U;
			uint8_t csd[15] = {};
			csd[0] = 0x40; /* CSD_STRUCTURE = 1 (SDHC v2.0) */
			csd[1] = 0x0e;
			csd[2] = 0x00;
			csd[3] = 0x32; /* TRAN_SPEED = 25 MHz */
			csd[4] = 0x5b; /* CCC */
			csd[5] = 0x59; /* READ_BL_LEN = 9 (512B) */
			csd[6] = 0x00;
			csd[7] = static_cast<uint8_t>((c_size >> 16) & 0x3fU);
			csd[8] = static_cast<uint8_t>((c_size >> 8) & 0xffU);
			csd[9] = static_cast<uint8_t>(c_size & 0xffU);
			csd[10] = 0x7f;
			csd[11] = 0x80;
			csd[12] = 0x0a;
			csd[13] = 0x40;
			csd[14] = 0x00;
			push_rsp136(csd);
			c_cnt = 2; c_st = C_NCR;
			return;
		}
		case 7U: /* SELECT_CARD -> R1b */
			cur_state = ((arg >> 16) == rca) ? 4U : 3U;
			push_rsp48(7U, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 16U: /* SET_BLOCKLEN */
			push_rsp48(16U, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 6U: /* SWITCH_FUNC (64B status block) */
			push_rsp48(6U, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			d_buf.assign(64, 0);
			d_buf[13] = 0x03; /* Group 1 supports default + high-speed */
			d_buf[16] = static_cast<uint8_t>(arg & 0x0fU);
			d_blk_len = 64;
			d_multi = false;
			d_blks_moved = 0;
			d_cnt = 4;
			d_st = D_RD_WAIT;
			return;
		case 12U: /* STOP_TRANSMISSION -> R1b */
			cur_state = 4;
			d_multi = false;
			push_rsp48(12U, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			d_cnt = inj_busy_timeout ? 200000U : 8U;
			inj_busy_timeout = false;
			d_st = D_CMD12_BUSY;
			return;
		case 13U: /* SEND_STATUS */
			push_rsp48(13U, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		case 17U: /* READ_SINGLE_BLOCK */
		case 18U: /* READ_MULTIPLE_BLOCK */
			cur_state = 5;
			push_rsp48(idx, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			d_multi = (idx == 18U);
			d_lba = arg;
			d_blks_moved = 0;
			load_block(d_lba);
			d_cnt = 4;
			d_st = D_RD_WAIT;
			return;
		case 24U: /* WRITE_BLOCK */
		case 25U: /* WRITE_MULTIPLE_BLOCK */
			cur_state = 6;
			push_rsp48(idx, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			d_multi = (idx == 25U);
			d_lba = arg;
			d_blk_len = 512;
			d_blks_moved = 0;
			d_buf.assign(512, 0);
			d_st = D_WR_WAIT;
			return;
		default:
			push_rsp48(idx, r1, true, bad_crc);
			c_cnt = 2; c_st = C_NCR;
			return;
		}
	}

	void on_posedge(bool host_cmd_oe, bool host_cmd_o, bool host_dat_oe, uint8_t host_dat_o) {
		bool cmd_line = host_cmd_oe ? host_cmd_o : (cmd_oe ? cmd_o : true);
		uint8_t dat_line = host_dat_oe ? host_dat_o : (dat_oe ? dat_o : 0x0fU);

		/* CMD RX from host */
		if (c_st == C_IDLE) {
			if (host_cmd_oe && !cmd_line) {
				c_rx = 0;
				c_cnt = 1;
				c_st = C_RX;
			}
		} else if (c_st == C_RX) {
			c_rx = (c_rx << 1) | (cmd_line ? 1ULL : 0ULL);
			if (c_cnt == 47U) {
				c_idx = static_cast<uint8_t>((c_rx >> 40) & 0x3fU);
				c_arg = static_cast<uint32_t>((c_rx >> 8) & 0xffffffffULL);
				c_pending = true;
				c_st = C_IDLE;
			} else {
				c_cnt++;
			}
		}

		/* DAT write capture from host */
		if (d_st == D_WR_WAIT) {
			bool start_bit = width4 ? (dat_line == 0x0U) : ((dat_line & 1U) == 0U);
			if (host_dat_oe && start_bit) {
				d_bidx = 0;
				d_step = 0;
				d_byte = 0;
				for (int i = 0; i < 4; i++)
					d_c[i] = 0;
				d_st = D_WR_DATA;
			}
		} else if (d_st == D_WR_DATA) {
			if (width4) {
				for (int i = 0; i < 4; i++)
					d_c[i] = crc16_step(d_c[i], ((dat_line >> i) & 1U) != 0U);
				if (d_step == 0U) {
					d_byte = static_cast<uint8_t>(dat_line << 4);
					d_step = 1U;
				} else {
					d_buf[d_bidx] = static_cast<uint8_t>(d_byte | (dat_line & 0x0fU));
					d_step = 0U;
					if (++d_bidx == d_blk_len) {
						d_cnt = 0;
						for (int i = 0; i < 4; i++)
							d_r[i] = 0;
						d_st = D_WR_CRC;
					}
				}
			} else {
				bool bit = (dat_line & 1U) != 0U;
				d_c[0] = crc16_step(d_c[0], bit);
				d_byte = static_cast<uint8_t>((d_byte << 1) | (bit ? 1U : 0U));
				if (++d_step == 8U) {
					d_buf[d_bidx] = d_byte;
					d_step = 0U;
					if (++d_bidx == d_blk_len) {
						d_cnt = 0;
						d_r[0] = 0;
						d_st = D_WR_CRC;
					}
				}
			}
		} else if (d_st == D_WR_CRC) {
			if (width4) {
				for (int i = 0; i < 4; i++)
					d_r[i] = static_cast<uint16_t>((d_r[i] << 1) | ((dat_line >> i) & 1U));
			} else {
				d_r[0] = static_cast<uint16_t>((d_r[0] << 1) | (dat_line & 1U));
			}
			if (++d_cnt == 16U)
				d_st = D_WR_STOP;
		} else if (d_st == D_WR_STOP) {
			bool crc_ok = width4
				? (d_r[0] == d_c[0] && d_r[1] == d_c[1] && d_r[2] == d_c[2] && d_r[3] == d_c[3])
				: (d_r[0] == d_c[0]);
			if (inj_wr_nak_blk == static_cast<int>(d_blks_moved)) {
				if (inj_wr_nak_repeats > 0)
					inj_wr_nak_repeats--;
				else
					inj_wr_nak_blk = -1;
				faults_injected++;
				crc_ok = false;
			}
			d_wr_crc_ok = crc_ok;
			if (crc_ok && d_lba < CARD_BLOCKS) {
				std::memcpy(mem.data() + static_cast<size_t>(d_lba) * 512U, d_buf.data(), 512U);
			}
			d_cnt = 0;
			d_st = D_WR_TOK;
		}
	}

	void on_negedge(bool host_dat_oe) {
		if (c_pending) {
			c_pending = false;
			handle_command(c_idx, c_arg);
		}

		/* CMD TX to host */
		if (c_st == C_NCR) {
			cmd_oe = false;
			cmd_o = true;
			if (c_cnt <= 1U) {
				c_rsp_pos = 0;
				c_st = C_TX;
			} else {
				c_cnt--;
			}
		} else if (c_st == C_TX) {
			cmd_oe = true;
			cmd_o = (c_rsp_bits[c_rsp_pos] != 0U);
			if (++c_rsp_pos >= c_rsp_bits.size())
				c_st = C_TX_END;
		} else if (c_st == C_TX_END) {
			cmd_oe = false;
			cmd_o = true;
			c_st = C_IDLE;
		} else {
			cmd_oe = false;
			cmd_o = true;
		}

		/* DAT TX / busy to host */
		switch (d_st) {
		case D_RD_WAIT:
			dat_oe = false;
			dat_o = 0x0fU;
			if (d_cnt <= 1U)
				d_st = D_RD_START;
			else
				d_cnt--;
			break;
		case D_RD_START:
			dat_oe = true;
			dat_o = width4 ? 0x00U : 0x0eU;
			d_bidx = 0;
			d_step = 0;
			for (int i = 0; i < 4; i++)
				d_c[i] = 0;
			d_st = D_RD_DATA;
			break;
		case D_RD_DATA:
			dat_oe = true;
			if (width4) {
				uint8_t nib = (d_step == 0U)
					? static_cast<uint8_t>((d_buf[d_bidx] >> 4) & 0x0fU)
					: static_cast<uint8_t>(d_buf[d_bidx] & 0x0fU);
				dat_o = nib;
				for (int i = 0; i < 4; i++)
					d_c[i] = crc16_step(d_c[i], ((nib >> i) & 1U) != 0U);
				if (d_step == 0U) {
					d_step = 1U;
				} else {
					d_step = 0U;
					if (++d_bidx == d_blk_len) {
						if (inj_bad_dat_crc_blk == static_cast<int>(d_blks_moved)) {
							inj_bad_dat_crc_blk = -1;
							faults_injected++;
							d_c[0] ^= 0x0001U;
						}
						d_cnt = 15U;
						d_st = D_RD_CRC;
					}
				}
			} else {
				uint8_t bit = static_cast<uint8_t>((d_buf[d_bidx] >> (7U - d_step)) & 1U);
				dat_o = static_cast<uint8_t>(0x0eU | bit);
				d_c[0] = crc16_step(d_c[0], bit != 0U);
				if (++d_step == 8U) {
					d_step = 0U;
					if (++d_bidx == d_blk_len) {
						if (inj_bad_dat_crc_blk == static_cast<int>(d_blks_moved)) {
							inj_bad_dat_crc_blk = -1;
							faults_injected++;
							d_c[0] ^= 0x0001U;
						}
						d_cnt = 15U;
						d_st = D_RD_CRC;
					}
				}
			}
			break;
		case D_RD_CRC:
			dat_oe = true;
			if (width4) {
				uint8_t v = 0;
				for (int i = 0; i < 4; i++)
					v |= static_cast<uint8_t>(((d_c[i] >> d_cnt) & 1U) << i);
				dat_o = v;
			} else {
				dat_o = static_cast<uint8_t>(0x0eU | ((d_c[0] >> d_cnt) & 1U));
			}
			if (d_cnt == 0U)
				d_st = D_RD_STOP;
			else
				d_cnt--;
			break;
		case D_RD_STOP:
			dat_oe = true;
			dat_o = 0x0fU;
			d_blks_moved++;
			if (d_multi) {
				d_lba++;
				load_block(d_lba);
				d_cnt = 4;
				d_st = D_RD_WAIT;
			} else {
				cur_state = 4;
				d_st = D_RD_END;
			}
			break;
		case D_RD_END:
			dat_oe = false;
			dat_o = 0x0fU;
			d_st = D_IDLE;
			break;
		case D_WR_TOK:
			if (!host_dat_oe) {
				/* CRC status token: start(0), 3-bit code (010=OK, 101=NAK), end(1) */
				uint8_t tok[5] = {
					uint8_t{0},
					static_cast<uint8_t>(d_wr_crc_ok ? 0U : 1U),
					static_cast<uint8_t>(d_wr_crc_ok ? 1U : 0U),
					static_cast<uint8_t>(d_wr_crc_ok ? 0U : 1U),
					uint8_t{1}
				};
				dat_oe = true;
				dat_o = static_cast<uint8_t>(0x0eU | tok[d_cnt]);
				if (++d_cnt == 5U) {
					if (inj_busy_timeout) {
						d_cnt = 26000000U;
						inj_busy_timeout = false;
						faults_injected++;
					} else {
						d_cnt = 8U;
					}
					d_st = D_WR_BUSY;
				}
			}
			break;
		case D_WR_BUSY:
			dat_oe = true;
			if (d_cnt > 0U) {
				dat_o = 0x0eU; /* DAT0 low = busy */
				d_cnt--;
			} else {
				dat_o = 0x0fU;
				d_blks_moved++;
				if (d_multi && d_wr_crc_ok) {
					d_lba++;
					d_st = D_WR_WAIT;
				} else {
					cur_state = 4;
					d_st = D_WR_END;
				}
			}
			break;
		case D_CMD12_BUSY:
			dat_oe = true;
			if (d_cnt > 0U) {
				dat_o = 0x0eU;
				d_cnt--;
			} else {
				dat_o = 0x0fU;
				d_st = D_WR_END;
			}
			break;
		case D_WR_END:
			dat_oe = false;
			dat_o = 0x0fU;
			d_st = D_IDLE;
			break;
		default:
			dat_oe = false;
			dat_o = 0x0fU;
			break;
		}
	}

	void step(Vmp_sdio *dut) {
		bool clk_now = (dut->sd_clk_o != 0);
		if (!prev_clk && clk_now) {
			on_posedge(dut->sd_cmd_oe != 0, dut->sd_cmd_o != 0,
				   dut->sd_dat_oe != 0, static_cast<uint8_t>(dut->sd_dat_o & 0x0fU));
		} else if (prev_clk && !clk_now) {
			on_negedge(dut->sd_dat_oe != 0);
		}
		prev_clk = clk_now;

		/* Drive wired pull-up inputs back into mp_sdio */
		dut->sd_cmd_i = (dut->sd_cmd_oe ? (dut->sd_cmd_o != 0)
						: (cmd_oe ? cmd_o : true)) ? 1 : 0;
		dut->sd_dat_i = dut->sd_dat_oe ? (dut->sd_dat_o & 0x0fU)
					       : (dat_oe ? (dat_o & 0x0fU) : 0x0fU);
	}
};

Vmp_sdio *g_dut = nullptr;
sd_card_wire g_card;
bool g_watch_drop = true;
uint64_t g_cmd_drop_seen = 0;

void
tick_one()
{
	g_card.step(g_dut);
	g_dut->clk = 1;
	g_dut->eval();
	g_dut->clk = 0;
	g_dut->eval();
}

void
sdio_step(uint64_t cycles)
{
	for (uint64_t i = 0; i < cycles; i++)
		tick_one();
}

uint32_t
sdio_read32(uint32_t offset)
{
	g_dut->s_axi_araddr = offset & 0xffffU;
	g_dut->s_axi_arprot = 0;
	g_dut->s_axi_arvalid = 1;
	g_dut->s_axi_rready = 1;

	int guard = 0;
	while (!g_dut->s_axi_arready) {
		tick_one();
		if (++guard > 2000) {
			std::fprintf(stderr, "FAIL [sdio]: AXI ARREADY timeout\n");
			std::exit(1);
		}
	}
	tick_one();
	g_dut->s_axi_arvalid = 0;

	guard = 0;
	while (!g_dut->s_axi_rvalid) {
		tick_one();
		if (++guard > 2000) {
			std::fprintf(stderr, "FAIL [sdio]: AXI RVALID timeout\n");
			std::exit(1);
		}
	}
	uint32_t data = g_dut->s_axi_rdata;
	tick_one();
	g_dut->s_axi_rready = 0;

	/* Model realistic CPU MMIO cadence (~300 ns = 30 cycles at 100 MHz) */
	rtl_advance_cycles(30);

	if (g_watch_drop && offset == 0x18U && (data & 0x00008000U) != 0U)
		g_cmd_drop_seen++;
	return data;
}

void
sdio_write32(uint32_t offset, uint32_t value, uint8_t strb)
{
	g_dut->s_axi_awaddr = offset & 0xffffU;
	g_dut->s_axi_awprot = 0;
	g_dut->s_axi_awvalid = 1;
	g_dut->s_axi_wdata = value;
	g_dut->s_axi_wstrb = strb & 0x0fU;
	g_dut->s_axi_wvalid = 1;
	g_dut->s_axi_bready = 1;

	bool aw_done = false, w_done = false;
	int guard = 0;
	while (!aw_done || !w_done) {
		if (!aw_done && g_dut->s_axi_awready)
			aw_done = true;
		if (!w_done && g_dut->s_axi_wready)
			w_done = true;
		tick_one();
		if (aw_done)
			g_dut->s_axi_awvalid = 0;
		if (w_done)
			g_dut->s_axi_wvalid = 0;
		if (++guard > 2000) {
			std::fprintf(stderr, "FAIL [sdio]: AXI AW/W timeout\n");
			std::exit(1);
		}
	}

	guard = 0;
	while (!g_dut->s_axi_bvalid) {
		tick_one();
		if (++guard > 2000) {
			std::fprintf(stderr, "FAIL [sdio]: AXI BVALID timeout\n");
			std::exit(1);
		}
	}
	tick_one();
	g_dut->s_axi_bready = 0;

	rtl_advance_cycles(30);
}

bool
sdio_irq_level()
{
	return g_dut->irq_o != 0;
}

int
disk_submit(struct disk *disk, enum bio_op op, uint64_t lba, uint32_t count, void *buf)
{
	struct bio bio;
	std::memset(&bio, 0, sizeof(bio));
	bio.b_op = op;
	bio.b_disk = disk;
	bio.b_block = lba;
	bio.b_mapped_block = lba;
	bio.b_block_count = count;
	bio.b_data = buf;
	(void)disk->d_ops->submit(disk, &bio);
	int err = rtl_bio_last_error();
	if (err == 0 && rtl_bio_last_bytes() != static_cast<size_t>(count) * 512U) {
		std::fprintf(stderr, "FAIL [sdio]: short transfer %zu != %zu\n",
			     rtl_bio_last_bytes(), static_cast<size_t>(count) * 512U);
		std::exit(1);
	}
	if (rtl_fake_preempt_depth() != 0 || rtl_fake_locks_held() != 0) {
		std::fprintf(stderr, "FAIL [sdio]: leaked preempt=%d locks=%d\n",
			     rtl_fake_preempt_depth(), rtl_fake_locks_held());
		std::exit(1);
	}
	return err;
}

void
fill_pattern(std::vector<uint8_t> &buf, uint8_t seed)
{
	for (size_t i = 0; i < buf.size(); i++)
		buf[i] = static_cast<uint8_t>((i * 37U + seed * 13U + (i >> 8)) & 0xffU);
}

bool
verify_rw(struct disk *disk, uint32_t lba, uint32_t count, uint8_t seed)
{
	std::vector<uint8_t> wbuf(static_cast<size_t>(count) * 512U);
	std::vector<uint8_t> rbuf(static_cast<size_t>(count) * 512U, 0xaa);
	fill_pattern(wbuf, seed);

	int err = disk_submit(disk, BIO_WRITE, lba, count, wbuf.data());
	if (err != 0) {
		std::fprintf(stderr, "FAIL [sdio]: write lba=%u cnt=%u err=%d\n", lba, count, err);
		return false;
	}
	err = disk_submit(disk, BIO_READ, lba, count, rbuf.data());
	if (err != 0) {
		std::fprintf(stderr, "FAIL [sdio]: read lba=%u cnt=%u err=%d\n", lba, count, err);
		return false;
	}
	if (wbuf != rbuf) {
		std::fprintf(stderr, "FAIL [sdio]: data mismatch lba=%u cnt=%u\n", lba, count);
		return false;
	}
	return true;
}

/* Hook for 1 ms FIFO-full stall scenario */
bool g_stall_armed = false;
unsigned g_data_reads_seen = 0;

void
fifo_full_1ms_hook(uint32_t offset, bool is_write, uint32_t value)
{
	(void)value;
	if (!g_stall_armed || is_write || offset != 0x34U)
		return;
	if (++g_data_reads_seen == 16U) {
		g_stall_armed = false;
		/* Hold CPU away for 1 ms (100,000 cycles @ 100 MHz): RX FIFO fills and
		 * mp_sdio stretches sd_clk_o via rx_stall without losing any byte! */
		rtl_advance_us(1000);
	}
}

} // namespace

int
main(int argc, char **argv)
{
	Verilated::commandArgs(argc, argv);
	g_dut = new Vmp_sdio;

	g_dut->clk = 0;
	g_dut->rst_n = 0;
	g_dut->sd_cmd_i = 1;
	g_dut->sd_dat_i = 0x0f;
	g_dut->s_axi_awvalid = 0;
	g_dut->s_axi_wvalid = 0;
	g_dut->s_axi_bready = 0;
	g_dut->s_axi_arvalid = 0;
	g_dut->s_axi_rready = 0;
	for (int i = 0; i < 10; i++)
		tick_one();
	g_dut->rst_n = 1;
	for (int i = 0; i < 4; i++)
		tick_one();

	struct rtl_bridge_ops ops = {
		sdio_read32,
		sdio_write32,
		sdio_step,
		sdio_irq_level,
	};
	rtl_bridge_init(SDIO_BASE, SDIO_SIZE, &ops);
	rtl_fake_reset_stats();

	/* 1. Attach */
	uint8_t fdt_blob[1024];
	size_t fdt_len = rtl_fdt_build_sdio(fdt_blob, sizeof(fdt_blob),
					    SDIO_BASE, SDIO_SIZE,
					    SDIO_CLK_HZ, 25000000U, 4U);
	struct drv_fdt fdt;
	if (drv_fdt_open(&fdt, fdt_blob, fdt_len) != 0) {
		std::fprintf(stderr, "FAIL [sdio]: drv_fdt_open\n");
		return 1;
	}
	struct disk *disk = nullptr;
	int err = drv_mp1_mmc_attach(&fdt, &disk);
	if (err != 0 || disk == nullptr) {
		std::fprintf(stderr, "FAIL [sdio]: drv_mp1_mmc_attach=%d\n", err);
		return 1;
	}
	if (!g_card.width4) {
		std::fprintf(stderr, "FAIL [sdio]: card did not switch to 4-bit mode\n");
		return 1;
	}
	std::printf("PASS [sdio]: attach (4-bit SDHC, %u blocks)\n", CARD_BLOCKS);

	/* 2. 1 / 32 / 100 block write+read verification */
	if (!verify_rw(disk, 0U,   1U,   0x11U)) return 1;
	if (!verify_rw(disk, 10U,  32U,  0x22U)) return 1;
	if (!verify_rw(disk, 64U,  100U, 0x33U)) return 1;
	std::printf("PASS [sdio]: 1 / 32 / 100 block read/write verified\n");

	/* 3. Error injection & recovery (sd-card retries + mp1-mmc stop_engine) */
	std::vector<uint8_t> ref32(32U * 512U);
	std::vector<uint8_t> tmp(32U * 512U, 0x55);
	fill_pattern(ref32, 0x40U);
	if (disk_submit(disk, BIO_WRITE, 10U, 32U, ref32.data()) != 0) {
		std::fprintf(stderr, "FAIL [sdio]: setup write for error recovery tests\n");
		return 1;
	}

	/* 3a. No response (CMD18 timeout) -> retry recovers cleanly */
	uint64_t f0 = g_card.faults_injected;
	g_card.inj_no_resp_cmd = 18;
	err = disk_submit(disk, BIO_READ, 10U, 32U, tmp.data());
	if (g_card.faults_injected != f0 + 1U || err != 0 || tmp != ref32) {
		std::fprintf(stderr, "FAIL [sdio]: CMD18 timeout recovery faults=%llu err=%d match=%d\n",
			     static_cast<unsigned long long>(g_card.faults_injected - f0), err,
			     (tmp == ref32) ? 1 : 0);
		return 1;
	}

	/* 3b. Response CRC error -> retry recovers cleanly */
	f0 = g_card.faults_injected;
	std::fill(tmp.begin(), tmp.end(), 0x55);
	g_card.inj_bad_cmd_crc = 18;
	err = disk_submit(disk, BIO_READ, 10U, 32U, tmp.data());
	if (g_card.faults_injected != f0 + 1U || err != 0 || tmp != ref32) {
		std::fprintf(stderr, "FAIL [sdio]: CMD18 bad CRC recovery faults=%llu err=%d match=%d\n",
			     static_cast<unsigned long long>(g_card.faults_injected - f0), err,
			     (tmp == ref32) ? 1 : 0);
		return 1;
	}

	/* 3c. Data CRC error on block 3 of 32-block read -> retry recovers cleanly */
	f0 = g_card.faults_injected;
	std::fill(tmp.begin(), tmp.end(), 0x55);
	g_card.inj_bad_dat_crc_blk = 3;
	err = disk_submit(disk, BIO_READ, 10U, 32U, tmp.data());
	if (g_card.faults_injected != f0 + 1U || err != 0 || tmp != ref32) {
		std::fprintf(stderr, "FAIL [sdio]: read DAT CRC recovery faults=%llu err=%d match=%d\n",
			     static_cast<unsigned long long>(g_card.faults_injected - f0), err,
			     (tmp == ref32) ? 1 : 0);
		return 1;
	}

	/* 3d. Write CRC NAK on block 2 of 8-block write -> retry recovers cleanly */
	std::vector<uint8_t> wr8(8U * 512U);
	std::vector<uint8_t> rd8(8U * 512U, 0xcc);
	fill_pattern(wr8, 0x44U);
	f0 = g_card.faults_injected;
	g_card.inj_wr_nak_blk = 2;
	err = disk_submit(disk, BIO_WRITE, 20U, 8U, wr8.data());
	if (g_card.faults_injected != f0 + 1U || err != 0) {
		std::fprintf(stderr, "FAIL [sdio]: write NAK recovery faults=%llu err=%d\n",
			     static_cast<unsigned long long>(g_card.faults_injected - f0), err);
		return 1;
	}
	if (disk_submit(disk, BIO_READ, 20U, 8U, rd8.data()) != 0 || rd8 != wr8) {
		std::fprintf(stderr, "FAIL [sdio]: post-write-NAK readback mismatch\n");
		return 1;
	}

	/* 3e. Write busy timeout (>25M SD clks -> hardware DAT_TIMEOUT) -> retry recovers cleanly */
	std::vector<uint8_t> wr1(512U);
	std::vector<uint8_t> rd1(512U, 0xdd);
	fill_pattern(wr1, 0x45U);
	f0 = g_card.faults_injected;
	g_card.inj_busy_timeout = true;
	err = disk_submit(disk, BIO_WRITE, 28U, 1U, wr1.data());
	if (g_card.faults_injected != f0 + 1U || err != 0) {
		std::fprintf(stderr, "FAIL [sdio]: write busy timeout recovery faults=%llu err=%d\n",
			     static_cast<unsigned long long>(g_card.faults_injected - f0), err);
		return 1;
	}
	if (disk_submit(disk, BIO_READ, 28U, 1U, rd1.data()) != 0 || rd1 != wr1) {
		std::fprintf(stderr, "FAIL [sdio]: post-busy-timeout readback mismatch\n");
		return 1;
	}
	std::printf("PASS [sdio]: error recovery (CMD timeout, CMD CRC, DAT CRC, WR NAK, busy timeout)\n");

	/* 4. FIFO full held for 1 ms without losing a single byte */
	std::vector<uint8_t> expect32(32U * 512U);
	std::vector<uint8_t> got32(32U * 512U, 0xee);
	fill_pattern(expect32, 0x77U);
	if (disk_submit(disk, BIO_WRITE, 200U, 32U, expect32.data()) != 0) {
		std::fprintf(stderr, "FAIL [sdio]: setup write for 1ms FIFO-full test\n");
		return 1;
	}
	g_data_reads_seen = 0;
	g_stall_armed = true;
	rtl_bridge_set_mmio_hook(fifo_full_1ms_hook);
	err = disk_submit(disk, BIO_READ, 200U, 32U, got32.data());
	rtl_bridge_set_mmio_hook(nullptr);
	if (err != 0 || g_stall_armed || expect32 != got32) {
		std::fprintf(stderr, "FAIL [sdio]: 1ms FIFO-full read err=%d armed=%d match=%d\n",
			     err, g_stall_armed ? 1 : 0, (expect32 == got32) ? 1 : 0);
		return 1;
	}
	std::printf("PASS [sdio]: 1 ms RX FIFO-full stall lossless (32 blocks)\n");

	/* 5. Next write after persistent-NAK stop_engine has exact payload (zero stale TX FIFO bytes) */
	g_card.inj_wr_nak_blk = 0;
	g_card.inj_wr_nak_repeats = 16;
	std::vector<uint8_t> poison(8U * 512U, 0xa5);
	err = disk_submit(disk, BIO_WRITE, 300U, 8U, poison.data());
	g_card.inj_wr_nak_blk = -1;
	g_card.inj_wr_nak_repeats = 0;
	if (err == 0) {
		std::fprintf(stderr, "FAIL [sdio]: expected error on persistent NAK before stop_engine check\n");
		return 1;
	}
	if (!verify_rw(disk, 300U, 8U, 0x99U)) return 1;
	std::printf("PASS [sdio]: post-stop_engine write payload clean\n");

	if (g_cmd_drop_seen != 0) {
		std::fprintf(stderr, "FAIL [sdio]: STATUS.CMD_BUSY_DROP asserted %llu times\n",
			     static_cast<unsigned long long>(g_cmd_drop_seen));
		return 1;
	}

	g_dut->final();
	delete g_dut;
	return 0;
}
