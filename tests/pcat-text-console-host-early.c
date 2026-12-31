/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The early console's side of the kernel text console's host test: the real
 * hardware layer console (src/hal/x86_64/bsp-pcat/cons.c, built with
 * KERN_CONSOLE_OUTPUT_TEST) draws on the test's framebuffer and gives the
 * record the kernel takes over, with what it calls outside itself stubbed.
 */

#include <stddef.h>
#include <stdint.h>

void asm_outb(uint16_t port, uint8_t data);
void hal_irq_mask(int irq);
void *hal_get_arch_handoff(const char *name);
const void *bsp_boot_framebuffer(void);
const void *bsp_boot_text_screen(void);
void hal_putc(int character);
void pcat_console_output_test_set_cpu(uint32_t cpu);
void pcat_console_output_test_reset_screen(uint32_t *pixels, unsigned width, unsigned height);
const void *pcat_console_output_test_early_screen(void);
const void *early_console_screen(uint32_t *pixels, unsigned width, unsigned height, const char *text);

/* Puts the early console over the framebuffer, writes the text and returns its record. */
const void *
early_console_screen(
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	const char *text)
{
	pcat_console_output_test_set_cpu(0);
	pcat_console_output_test_reset_screen(pixels, width, height);
	for (; *text != '\0'; text++)
		hal_putc((unsigned char)*text);
	return pcat_console_output_test_early_screen();
}

void
asm_outb(
	uint16_t port,
	uint8_t data)
{
	(void)port;
	(void)data;
}

void
hal_irq_mask(
	int irq)
{
	(void)irq;
}

void *
hal_get_arch_handoff(
	const char *name)
{
	(void)name;
	return NULL;
}

const void *
bsp_boot_framebuffer(void)
{
	return NULL;
}

const void *
bsp_boot_text_screen(void)
{
	return NULL;
}
