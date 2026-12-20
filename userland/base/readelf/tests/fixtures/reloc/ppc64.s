# Relocations of a 64-bit PowerPC object: a call, an absolute 64-bit word and
# a PC-relative 32-bit word.
#
# bl g at offset 0 of .text is R_PPC64_REL24.  In .data the quad x at offset 0
# is R_PPC64_ADDR64 and the word x-. at offset 8 is R_PPC64_REL32.

	.text
	.globl	f
f:
	bl	g
	blr

	.data
	.globl	d
d:
	.quad	x
	.long	x-.
