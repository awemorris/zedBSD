# Relocations of a riscv64 object: a call, an absolute 64-bit word and a
# PC-relative 32-bit word.
#
# call g is an auipc and a jalr at offset 0 of .text, one relocation of the
# pair at the auipc: R_RISCV_CALL_PLT.  In .data the quad x at offset 0 is
# R_RISCV_64 and the word x-. at offset 8 is R_RISCV_32_PCREL.

	.text
	.globl	f
f:
	call	g
	ret

	.data
	.globl	d
d:
	.quad	x
	.long	x-.
