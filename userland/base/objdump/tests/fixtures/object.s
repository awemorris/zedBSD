# The object the section, symbol, relocation, contents and code tests read.
#
# The .text section is f: a call to the undefined function g and a return
# (5 + 1 = 6 bytes: e8 00 00 00 00 c3, with a PLT32 relocation for g at
# offset 1 and the addend -4).  The .data section holds the three characters
# "ABC" and a zero byte.  The .rodata section holds 17 characters, one byte
# more than a row of the contents.  The .bss section is 16 bytes.

	.text
	.globl	f
	.type	f, @function
f:
	call	g
	ret
	.size	f, . - f

	.data
	.globl	d
	.type	d, @object
d:
	.ascii	"ABC"
	.byte	0
	.size	d, . - d

	.section .rodata,"a",@progbits
	.ascii	"0123456789abcdefg"

	.bss
	.zero	16
