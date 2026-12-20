# Relocations of an m68k object: a PC-relative call, an absolute call, an
# absolute 32-bit word and a PC-relative word.
#
# bsr.l g is the word 61FF and a 4-byte displacement: the field is at offset 2
# of .text (R_68K_PC32).  jsr g is the word 4EB9 and a 4-byte address: the
# instruction starts at 6 and its field is at offset 8 (R_68K_32).  In .data
# the word x at offset 0 is R_68K_32 and the word x-. at offset 4 is
# R_68K_PC32.

	.text
	.globl	f
f:
	bsr.l	g
	jsr	g
	rts

	.data
	.globl	d
d:
	.long	x
	.long	x-.
