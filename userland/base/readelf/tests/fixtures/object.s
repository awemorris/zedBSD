# The object the symbol, relocation and note tests read.
#
# The .text section is f (a call, a RIP-relative load and a return: 5 + 7 + 1 =
# 13 bytes), the hidden function hid and the weak function w, 1 byte each.
# The .data section is two 8-byte pointers.  The relocations are therefore:
# a PLT32 for g at offset 1 and a PC32 for x at offset 8 of .text, and a 64
# for h at offset 0 and a 64 against the .text section symbol (the label L2,
# offset 12) at offset 8 of .data.

	.text
	.globl	f
	.type	f, @function
f:
	call	g
	movq	x(%rip), %rax
L2:
	ret
	.size	f, . - f

	.globl	hid
	.hidden	hid
	.type	hid, @function
hid:
	ret
	.size	hid, . - hid

	.weak	w
	.type	w, @function
w:
	ret
	.size	w, . - w

	.data
	.align	8
	.globl	d
	.type	d, @object
d:
	.quad	h
	.quad	L2
	.size	d, . - d

	.bss
	.zero	16

	.comm	cm, 8, 8

	.set	abssym, 0x1234
	.globl	abssym

	.section .long_name_section_exceeding_20,"a",@progbits
	.byte	1

	.section .note.test,"a",@note
	.long	4
	.long	4
	.long	7
	.ascii	"ZED\0"
	.long	0x11223344
