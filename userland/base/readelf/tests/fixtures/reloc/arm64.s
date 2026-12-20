# Relocations of an arm64 object: a call, an absolute 64-bit word and a
# PC-relative 32-bit word.
#
# bl g at offset 0 of .text is R_AARCH64_CALL26.  In .data the quad x at offset
# 0 is R_AARCH64_ABS64 and the word x-. at offset 8 is R_AARCH64_PREL32.

	.text
	.globl	f
f:
	bl	g
	ret

	.data
	.globl	d
d:
	.quad	x
	.long	x-.
