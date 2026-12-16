/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects of an X9 (Lunar Lake) ACPI namespace that the audio driver
 * reads, as the platform firmware's own text form of their values.
 *
 * The values are copied from an evaluation of the audio controller's device
 * and its SoundWire manager, link, peripheral and function objects on the
 * machine.  Only the objects the driver reads, and the few that stand beside
 * them to be skipped, are listed; every value is kept exactly as evaluated.
 * This file is included by acpimodel.c only.
 */

#ifndef ACE_TEST_ACPIMODEL_X9_H
#define ACE_TEST_ACPIMODEL_X9_H

/*
 * One object of the fixture: the path of the device it belongs to, its
 * name, and its value as fragments of text that are joined before parsing.
 * A method is a name the model lists as a method node.
 */
struct x9_object {
	const char *device;
	const char *name;
	int method;
	const char *const *text;
};

static const char *const x9_text_1[] = {
	"Integer 0x1F0003",
	NULL
};

static const char *const x9_text_2[] = {
	"Integer 0x3",
	NULL
};

static const char *const x9_text_3[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [1] { ",
	"Package [2] { String \"nhlt-version\", String \"1.8-0\" } } }",
	NULL
};

static const char *const x9_text_4[] = {
	"Integer 0x10000000",
	NULL
};

static const char *const x9_text_5[] = {
	"Integer 0x40000000",
	NULL
};

static const char *const x9_text_6[] = {
	"Package [2] { String \"PRP00001\", String \"PNP0A05\" }",
	NULL
};

static const char *const x9_text_7[] = {
	"Integer 0xF",
	NULL
};

static const char *const x9_text_8[] = {
	"Package [4] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [3] { ",
	"Package [2] { String \"mipi-sdw-sw-interface-revision\", Integer 0x10000 }, Package [2] { ",
	"String \"mipi-sdw-manager-list\", Integer 0xF }, Package [2] { String ",
	"\"mipi-sdw-master-count\", Integer 0x4 } }, Buffer [16] E6 E3 B8 DB 86 58 A6 4B 87 95 13 19 ",
	"F5 2A 96 6B, Package [4] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String ",
	"\"LNK0\" }, Package [2] { String \"mipi-sdw-link-1-subproperties\", String \"LNK1\" }, Package ",
	"[2] { String \"mipi-sdw-link-2-subproperties\", String \"LNK2\" }, Package [2] { String ",
	"\"mipi-sdw-link-3-subproperties\", String \"LNK3\" } } }",
	NULL
};

static const char *const x9_text_9[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [14] { ",
	"Package [2] { String \"intel-quirk-mask\", Integer 0x0 }, Package [2] { String ",
	"\"intel-sdw-ip-clock\", Integer 0x249F000 }, Package [2] { String \"intel-sdw-doais\", ",
	"Integer 0x3 }, Package [2] { String \"intel-sdw-dods\", Integer 0x1 }, Package [2] { String ",
	"\"intel-autonomous-clock-stop\", Integer 0x0 }, Package [2] { String \"intel-sdw-lane-mask\", ",
	"Integer 0x1 }, Package [2] { String \"mipi-sdw-clock-stop-mode0-supported\", Integer 0x1 }, ",
	"Package [2] { String \"mipi-sdw-clock-stop-mode1-supported\", Integer 0x1 }, Package [2] { ",
	"String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x927C00 } }, ",
	"Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, Package [2] { ",
	"String \"mipi-sdw-default-frame-row-size\", Integer 0x32 }, Package [2] { String ",
	"\"mipi-sdw-default-frame-col-size\", Integer 0x4 }, Package [2] { String ",
	"\"mipi-sdw-dynamic-frame-shape\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-command-error-threshold\", Integer 0x10 } } }",
	NULL
};

static const char *const x9_text_10[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [14] { ",
	"Package [2] { String \"intel-quirk-mask\", Integer 0x2 }, Package [2] { String ",
	"\"intel-sdw-ip-clock\", Integer 0x249F000 }, Package [2] { String \"intel-sdw-doais\", ",
	"Integer 0x3 }, Package [2] { String \"intel-sdw-dods\", Integer 0x1 }, Package [2] { String ",
	"\"intel-autonomous-clock-stop\", Integer 0x0 }, Package [2] { String \"intel-sdw-lane-mask\", ",
	"Integer 0x0 }, Package [2] { String \"mipi-sdw-clock-stop-mode0-supported\", Integer 0x1 }, ",
	"Package [2] { String \"mipi-sdw-clock-stop-mode1-supported\", Integer 0x1 }, Package [2] { ",
	"String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x927C00 } }, ",
	"Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, Package [2] { ",
	"String \"mipi-sdw-default-frame-row-size\", Integer 0x32 }, Package [2] { String ",
	"\"mipi-sdw-default-frame-col-size\", Integer 0x4 }, Package [2] { String ",
	"\"mipi-sdw-dynamic-frame-shape\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-command-error-threshold\", Integer 0x10 } } }",
	NULL
};

static const char *const x9_text_11[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [14] { ",
	"Package [2] { String \"intel-quirk-mask\", Integer 0x2 }, Package [2] { String ",
	"\"intel-sdw-ip-clock\", Integer 0x249F000 }, Package [2] { String \"intel-sdw-doais\", ",
	"Integer 0x3 }, Package [2] { String \"intel-sdw-dods\", Integer 0x1 }, Package [2] { String ",
	"\"intel-autonomous-clock-stop\", Integer 0x0 }, Package [2] { String \"intel-sdw-lane-mask\", ",
	"Integer 0x0 }, Package [2] { String \"mipi-sdw-clock-stop-mode0-supported\", Integer 0x1 }, ",
	"Package [2] { String \"mipi-sdw-clock-stop-mode1-supported\", Integer 0x1 }, Package [2] { ",
	"String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x927C00 } }, ",
	"Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, Package [2] { ",
	"String \"mipi-sdw-default-frame-row-size\", Integer 0x32 }, Package [2] { String ",
	"\"mipi-sdw-default-frame-col-size\", Integer 0x4 }, Package [2] { String ",
	"\"mipi-sdw-dynamic-frame-shape\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-command-error-threshold\", Integer 0x10 } } }",
	NULL
};

static const char *const x9_text_12[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [14] { ",
	"Package [2] { String \"intel-quirk-mask\", Integer 0x2 }, Package [2] { String ",
	"\"intel-sdw-ip-clock\", Integer 0x249F000 }, Package [2] { String \"intel-sdw-doais\", ",
	"Integer 0x3 }, Package [2] { String \"intel-sdw-dods\", Integer 0x1 }, Package [2] { String ",
	"\"intel-autonomous-clock-stop\", Integer 0x0 }, Package [2] { String \"intel-sdw-lane-mask\", ",
	"Integer 0x0 }, Package [2] { String \"mipi-sdw-clock-stop-mode0-supported\", Integer 0x1 }, ",
	"Package [2] { String \"mipi-sdw-clock-stop-mode1-supported\", Integer 0x1 }, Package [2] { ",
	"String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x927C00 } }, ",
	"Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, Package [2] { ",
	"String \"mipi-sdw-default-frame-row-size\", Integer 0x32 }, Package [2] { String ",
	"\"mipi-sdw-default-frame-col-size\", Integer 0x4 }, Package [2] { String ",
	"\"mipi-sdw-dynamic-frame-shape\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-command-error-threshold\", Integer 0x10 } } }",
	NULL
};

static const char *const x9_text_13[] = {
	"Integer 0x3001FA424301",
	NULL
};

static const char *const x9_text_14[] = {
	"Package [4] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [12] { ",
	"Package [2] { String \"mipi-sdw-sw-interface-revision\", Integer 0x20001 }, Package [2] { ",
	"String \"mipi-sdw-sdca-interface-revision\", Integer 0x902 }, Package [2] { String ",
	"\"mipi-sdw-wake-up-unavailable\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-test-mode-supported\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-clock-stop-mode1-supported\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-simplified-clockstopprepare-sm-supported\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-paging-supported\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-source-port-list\", Integer 0x1E }, Package [2] { String ",
	"\"mipi-sdw-sink-port-list\", Integer 0x60 }, Package [2] { String ",
	"\"mipi-sdw-dp-0-supported\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-sdca-interrupt-register-list\", Integer 0xF }, Package [2] { String ",
	"\"mipi-sdw-commit-register-supported\", Integer 0x1 } }, Buffer [16] E6 E3 B8 DB 86 58 A6 ",
	"4B 87 95 13 19 F5 2A 96 6B, Package [7] { Package [2] { String ",
	"\"mipi-sdw-dp-0-subproperties\", String \"PDP0\" }, Package [2] { String ",
	"\"mipi-sdw-dp-1-source-subproperties\", String \"PDP1\" }, Package [2] { String ",
	"\"mipi-sdw-dp-2-source-subproperties\", String \"PDPN\" }, Package [2] { String ",
	"\"mipi-sdw-dp-3-source-subproperties\", String \"PDPN\" }, Package [2] { String ",
	"\"mipi-sdw-dp-4-source-subproperties\", String \"PDP4\" }, Package [2] { String ",
	"\"mipi-sdw-dp-5-sink-subproperties\", String \"PDPN\" }, Package [2] { String ",
	"\"mipi-sdw-dp-6-sink-subproperties\", String \"PDPN\" } } }",
	NULL
};

static const char *const x9_text_15[] = {
	"Package [4] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [8] { ",
	"Package [2] { String \"mipi-sdw-port-wordlength-configs\", Package [3] { Integer 0x8, ",
	"Integer 0x10, Integer 0x18 } }, Package [2] { String \"mipi-sdw-port-bra-mode-list\", ",
	"Integer 0x1 }, Package [2] { String \"mipi-sdw-bra-flow-controlled\", Integer 0x1 }, ",
	"Package [2] { String \"mipi-sdw-bra-imp-def-response-supported\", Integer 0x1 }, Package ",
	"[2] { String \"mipi-sdw-bra-role-supported\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdw-simplified-channelprepare-sm\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-imp-def-dp0-interrupts-supported\", Integer 0x0 }, Package [2] { String ",
	"\"mipi-sdw-imp-def-bpt-supported\", Integer 0x0 } }, Buffer [16] E6 E3 B8 DB 86 58 A6 4B 87 ",
	"95 13 19 F5 2A 96 6B, Package [1] { Package [2] { String \"mipi-sdw-port-bra-mode-0\", ",
	"String \"BRA0\" } } }",
	NULL
};

static const char *const x9_text_16[] = {
	"Integer 0x1",
	NULL
};

static const char *const x9_text_17[] = {
	"Package [6] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [6] { ",
	"Package [2] { String \"mipi-sdw-sw-interface-revision\", Integer 0x20001 }, Package [2] { ",
	"String \"mipi-sdca-function-topology-features\", Integer 0x60 }, Package [2] { String ",
	"\"mipi-sdca-control-list\", Integer 0x3F000000101F2 }, Package [2] { String ",
	"\"mipi-sdca-entity-id-list\", Package [13] { Integer 0x8, Integer 0x6, Integer 0x4, Integer ",
	"0x10, Integer 0x1, Integer 0x7, Integer 0x9, Integer 0xA, Integer 0xB, Integer 0x2, ",
	"Integer 0xC, Integer 0x11, Integer 0x12 } }, Package [2] { String ",
	"\"mipi-sdca-function-busy-max-delay\", Integer 0x1388 }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-list\", Package [8] { Integer 0x1, Integer 0x21, Integer 0x23, ",
	"Integer 0x25, Integer 0x26, Integer 0x29, Integer 0xF0, Integer 0xF1 } } }, Buffer [16] ",
	"E6 E3 B8 DB 86 58 A6 4B 87 95 13 19 F5 2A 96 6B, Package [35] { Package [2] { String ",
	"\"mipi-sdca-control-0x1-subproperties\", String \"C001\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x4-subproperties\", String \"C004\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x5-subproperties\", String \"C005\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x6-subproperties\", String \"C006\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x7-subproperties\", String \"C007\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x8-subproperties\", String \"C008\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x10-subproperties\", String \"C010\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x2C-subproperties\", String \"C02C\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x2D-subproperties\", String \"C02D\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x2E-subproperties\", String \"C02E\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x2F-subproperties\", String \"C02F\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x30-subproperties\", String \"C030\" }, Package [2] { String ",
	"\"mipi-sdca-control-0x31-subproperties\", String \"C031\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x1-subproperties\", String \"E001\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x2-subproperties\", String \"E002\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x4-subproperties\", String \"E004\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x6-subproperties\", String \"E006\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x7-subproperties\", String \"E007\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x8-subproperties\", String \"E008\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x9-subproperties\", String \"E009\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0xA-subproperties\", String \"E00A\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0xB-subproperties\", String \"E00B\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0xC-subproperties\", String \"E00C\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x10-subproperties\", String \"E010\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x11-subproperties\", String \"E011\" }, Package [2] { String ",
	"\"mipi-sdca-entity-id-0x12-subproperties\", String \"E012\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x1-subproperties\", String \"CL29\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x21-subproperties\", String \"CL21\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x23-subproperties\", String \"CL23\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x25-subproperties\", String \"CL25\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x26-subproperties\", String \"CL26\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0x29-subproperties\", String \"CL29\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0xF0-subproperties\", String \"CLF0\" }, Package [2] { String ",
	"\"mipi-sdca-cluster-id-0xF1-subproperties\", String \"CLF1\" }, Package [2] { String ",
	"\"mipi-sdca-function-expansion-subproperties\", String \"EXT0\" } }, Buffer [16] D0 2D B1 ED ",
	"3D 36 85 40 A3 D2 49 52 2C A1 60 C4, Package [1] { Package [2] { String ",
	"\"mipi-sdca-function-initialization-table\", String \"BUF0\" } } }",
	NULL
};

static const char *const x9_text_18[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [14] { ",
	"Package [2] { String \"01fa-spk-id-val\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-sidecar-instances\", Integer 0x2 }, Package [2] { String ",
	"\"01fa-sidecar-0-sidecar-type\", Integer 0x3556 }, Package [2] { String ",
	"\"01fa-sidecar-0-spi-ss-gpio-mask\", Integer 0x100 }, Package [2] { String ",
	"\"01fa-sidecar-0-parallelize-sidecar-fw-download\", Integer 0x1 }, Package [2] { String ",
	"\"01fa-sidecar-0-cal-data-index\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-sidecar-1-sidecar-type\", Integer 0x3556 }, Package [2] { String ",
	"\"01fa-sidecar-1-spi-ss-gpio-mask\", Integer 0x80000000 }, Package [2] { String ",
	"\"01fa-sidecar-1-parallelize-sidecar-fw-download\", Integer 0x1 }, Package [2] { String ",
	"\"01fa-sidecar-1-cal-data-index\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdca-function-expansion-subsystem-id\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-chip-id\", Integer 0x4243 }, Package [2] { String \"01fa-ssid-ex\", Integer 0x7 }, ",
	"Package [2] { String \"01fa-xu-features\", Integer 0xA } } }",
	NULL
};

static const char *const x9_text_19[] = {
	"Integer 0x3",
	NULL
};

static const char *const x9_text_20[] = {
	"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [15] { ",
	"Package [2] { String \"01fa-spk-id-val\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-sidecar-instances\", Integer 0x2 }, Package [2] { String ",
	"\"01fa-sidecar-0-sidecar-type\", Integer 0x3556 }, Package [2] { String ",
	"\"01fa-sidecar-0-spi-ss-gpio-mask\", Integer 0x100 }, Package [2] { String ",
	"\"01fa-sidecar-0-parallelize-sidecar-fw-download\", Integer 0x1 }, Package [2] { String ",
	"\"01fa-sidecar-0-cal-data-index\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-sidecar-1-sidecar-type\", Integer 0x3556 }, Package [2] { String ",
	"\"01fa-sidecar-1-spi-ss-gpio-mask\", Integer 0x80000000 }, Package [2] { String ",
	"\"01fa-sidecar-1-parallelize-sidecar-fw-download\", Integer 0x1 }, Package [2] { String ",
	"\"01fa-sidecar-1-cal-data-index\", Integer 0x1 }, Package [2] { String ",
	"\"mipi-sdca-function-expansion-subsystem-id\", Integer 0x0 }, Package [2] { String ",
	"\"01fa-chip-id\", Integer 0x4243 }, Package [2] { String \"01fa-ssid-ex\", Integer 0x7 }, ",
	"Package [2] { String \"01fa-supported-jack-types-mask\", Integer 0xFA }, Package [2] { ",
	"String \"01fa-xu-features\", Integer 0xA } } }",
	NULL
};

static const char *const x9_text_21[] = {
	"Integer 0x4",
	NULL
};

/* The objects, in the order the namespace lists them. */
static const struct x9_object x9_objects[] = {
	{ "\\_SB_.PC00.HDAS", "_ADR", 0, x9_text_1 },
	{ "\\_SB_.PC00.HDAS", "_S0W", 0, x9_text_2 },
	{ "\\_SB_.PC00.HDAS", "_DSD", 0, x9_text_3 },
	{ "\\_SB_.PC00.HDAS.IDA_", "_ADR", 0, x9_text_4 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "_ADR", 0, x9_text_5 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "_CID", 0, x9_text_6 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "_STA", 1, x9_text_7 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "_DSD", 0, x9_text_8 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "LNK0", 0, x9_text_9 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "LNK1", 0, x9_text_10 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "LNK2", 0, x9_text_11 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW", "LNK3", 0, x9_text_12 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6", "_ADR", 0, x9_text_13 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6", "_DSD", 0, x9_text_14 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6", "PDP0", 0, x9_text_15 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF01", "_ADR", 0, x9_text_16 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF01", "_DSD", 0, x9_text_17 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF01", "EXT0", 0, x9_text_18 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF03", "_ADR", 0, x9_text_19 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF03", "EXT0", 0, x9_text_20 },
	{ "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF04", "_ADR", 0, x9_text_21 }
};

/* Methods of the manager device that the driver never evaluates; they are listed so that a walk sees them. */
static const char *const x9_manager_methods[] = { "QCFG", "XCFG", "DCFG", "SDWU", "_INI" };

#endif
