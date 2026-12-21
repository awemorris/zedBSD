	.text
	.globl	_start
	.type	_start, @function
_start:
	ret
	.size	_start, . - _start
	.quad	lbl

	.section .debug_str,"G",@progbits,ws.sig,comdat
	.byte	2
lbl:
	.byte	3
