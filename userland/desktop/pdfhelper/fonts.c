/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The substitute fonts keiland-pdf carries in itself, as keiland-preview
 * does: the program opens no file, so the desktop's Mahora (sans, bold and
 * mono) and its fallbacks for Chinese, Japanese and Korean text (VL Gothic
 * for Japanese, Droid Sans Fallback for the others, Gothic A1 for Hangul)
 * are put in the program by the assembler's .incbin (read-only data, paged
 * in only when used) and given to libpdf in memory, which then
 * draws the fonts a PDF does not embed (their licenses are installed with
 * the desktop's fonts).  A character none of them has is not drawn.
 *
 * The paths are the repository's, as the builds compile from its top
 * (zedBSD's make, the Linux build, the host tests); a change of a font
 * does not rebuild this file by itself.
 */

#include "userland/desktop/pdfhelper/serve.h"

#include <pdf.h>

/*
 * The fonts' bytes, each from its start symbol to its end symbol, in the
 * program's read-only data.
 */
__asm__(
	".pushsection .rodata\n"
	".balign 16\n"
	"pdfh_font_sans:\n"
	".incbin \"userland/desktop/fonts/mahora/Mahora-Regular.ttf\"\n"
	"pdfh_font_sans_end:\n"
	".balign 16\n"
	"pdfh_font_bold:\n"
	".incbin \"userland/desktop/fonts/mahora/Mahora-Bold.ttf\"\n"
	"pdfh_font_bold_end:\n"
	".balign 16\n"
	"pdfh_font_mono:\n"
	".incbin \"userland/desktop/fonts/mahora/Mahora-Mono.ttf\"\n"
	"pdfh_font_mono_end:\n"
	".balign 16\n"
	"pdfh_font_japanese:\n"
	".incbin \"userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf\"\n"
	"pdfh_font_japanese_end:\n"
	".balign 16\n"
	"pdfh_font_fallback:\n"
	".incbin \"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf\"\n"
	"pdfh_font_fallback_end:\n"
	".balign 16\n"
	"pdfh_font_hangul:\n"
	".incbin \"userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf\"\n"
	"pdfh_font_hangul_end:\n"
	".popsection\n");

/* The start and the end of each font's bytes (the assembler's symbols above, local to this file). */
extern const unsigned char pdfh_font_sans[] __asm__("pdfh_font_sans");
extern const unsigned char pdfh_font_sans_end[] __asm__("pdfh_font_sans_end");
extern const unsigned char pdfh_font_bold[] __asm__("pdfh_font_bold");
extern const unsigned char pdfh_font_bold_end[] __asm__("pdfh_font_bold_end");
extern const unsigned char pdfh_font_mono[] __asm__("pdfh_font_mono");
extern const unsigned char pdfh_font_mono_end[] __asm__("pdfh_font_mono_end");
extern const unsigned char pdfh_font_japanese[] __asm__("pdfh_font_japanese");
extern const unsigned char pdfh_font_japanese_end[] __asm__("pdfh_font_japanese_end");
extern const unsigned char pdfh_font_fallback[] __asm__("pdfh_font_fallback");
extern const unsigned char pdfh_font_fallback_end[] __asm__("pdfh_font_fallback_end");
extern const unsigned char pdfh_font_hangul[] __asm__("pdfh_font_hangul");
extern const unsigned char pdfh_font_hangul_end[] __asm__("pdfh_font_hangul_end");

/*
 * Gives libpdf the fonts carried in the program, under the names of the
 * files they are installed as.
 */
int
pdfh_fonts_register(void)
{
	int error;

	/* The sans, which stands in for a sans or serif font a document does not embed. */
	error = pdf_font_memory_add("keiland.ttf", pdfh_font_sans, (size_t)(pdfh_font_sans_end - pdfh_font_sans));
	if (error != 0)
		return error;

	/* The bold. */
	error = pdf_font_memory_add("keiland-bold.ttf", pdfh_font_bold, (size_t)(pdfh_font_bold_end - pdfh_font_bold));
	if (error != 0)
		return error;

	/* The monospaced. */
	error = pdf_font_memory_add("keiland-mono.ttf", pdfh_font_mono, (size_t)(pdfh_font_mono_end - pdfh_font_mono));
	if (error != 0)
		return error;

	/* The fallback for Japanese text. */
	error = pdf_font_memory_add("keiland-fallback-ja.ttf", pdfh_font_japanese, (size_t)(pdfh_font_japanese_end - pdfh_font_japanese));
	if (error != 0)
		return error;

	/* The fallback for the other Chinese, Japanese and Korean text. */
	error = pdf_font_memory_add("keiland-fallback.ttf", pdfh_font_fallback, (size_t)(pdfh_font_fallback_end - pdfh_font_fallback));
	if (error != 0)
		return error;

	/* The Hangul face, for Korean text. */
	error = pdf_font_memory_add("keiland-hangul.ttf", pdfh_font_hangul, (size_t)(pdfh_font_hangul_end - pdfh_font_hangul));
	if (error != 0)
		return error;

	/* Succeeded: the fonts are libpdf's to draw with. */
	return 0;
}
