	.text
	.globl	_start
	.type	_start, @function
_start:
	ret
	.size	_start, . - _start

	.section .debug_info,"",@progbits
	.long	0x11
	.quad	_start
