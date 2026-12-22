# A program whose code names addresses that symbols are at or after: a call
# to the start of a function, a jump to a label inside another, and a
# RIP-relative load four bytes into an object of the data.
	.text
	.globl	_start
	.type	_start, @function
_start:
	call	b
	leaq	d+4(%rip), %rax
	ret
	.size	_start, . - _start

	.type	b, @function
b:
	jmp	c
	nop
c:
	ret
	.size	b, . - b

	.data
	.align	8
	.type	d, @object
d:
	.quad	0
	.quad	0
	.size	d, . - d
