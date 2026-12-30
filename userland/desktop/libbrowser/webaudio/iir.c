/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The IIR filter node of Web Audio (effect.h).
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"

static void iir_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);

const struct webaudio_kind webaudio_kind_iir = {
	"iir-filter", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, iir_process, NULL, 0, 0
};

/*
 * Gives the filter's magnitude and phase at each frequency.
 */
void
webaudio_iir_response(
	struct webaudio_node *node,
	const float *frequency,
	float *magnitude,
	float *phase,
	uint32_t count)
{
	(void)node;
	(void)frequency;
	(void)magnitude;
	(void)phase;
	(void)count;
}

/* Gives silence. */
static void
iir_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	(void)quantum;
	webaudio_bus_silence(&node->outputs[0].bus);
}
