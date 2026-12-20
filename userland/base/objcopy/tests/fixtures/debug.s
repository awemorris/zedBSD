	.text
	.globl	f
	.type	f, @function
f:
	ret
	.size	f, . - f

	.section .debug_info,"",@progbits
	.long	0x11
	.quad	f

	.data
	.globl	d
	.align	8
d:
	.quad	f
