# Relocations of a 32-bit PowerPC object: a call, an absolute 32-bit word and
# a PC-relative word.
#
# bl g at offset 0 of .text is R_PPC_REL24.  In .data the word x at offset 0 is
# R_PPC_ADDR32 and the word x-. at offset 4 is R_PPC_REL32.

	.text
	.globl	f
f:
	bl	g
	blr

	.data
	.globl	d
d:
	.long	x
	.long	x-.
