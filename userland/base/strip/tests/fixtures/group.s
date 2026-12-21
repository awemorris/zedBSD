	.text
	.globl	_start
	.type	_start, @function
_start:
	ret
	.size	_start, . - _start

	.section .debug_info,"G",@progbits,wi.sig,comdat
wi.sig:
	.long	0x11
	.quad	_start

	.section .text.f,"axG",@progbits,f,comdat
	.globl	f
	.weak	f
	.type	f, @function
f:
	ret
	.size	f, . - f
