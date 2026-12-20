# Relocations of an i386 object: a call, a call through the procedure
# linkage table, an absolute 32-bit word and a PC-relative word.
#
# The call to g is E8 and a 4-byte field, which starts at offset 1 of .text
# (R_386_PC32); the call to h@PLT starts at 5, so its field is at offset 6
# (R_386_PLT32).  In .data the word x at offset 0 is R_386_32 and the word
# x-. at offset 4 is R_386_PC32.  An i386 relocation table has no addends.

	.text
	.globl	f
f:
	call	g
	call	h@PLT
	ret

	.data
	.globl	d
d:
	.long	x
	.long	x-.
