	.text
	.globl	f
	.type	f, @function
f:
	pushq	%rbp
L:
	call	g
	ret
	.size	f, . - f

	.data
	.align	8
	.quad	0x1122334455667788
