# A program whose code names addresses that symbols are at or after: a call
# to the start of a function, a jump to a label inside another, a RIP-relative
# load four bytes into an object of the data, and a call to a local function
# that a label after it in the table shares its address with.
	.text
	.globl	_start
	.type	_start, @function
_start:
	call	b
	leaq	d+4(%rip), %rax
	call	e
	ret
	.size	_start, . - _start

	.type	b, @function
b:
	jmp	c
	nop
c:
	ret
	.size	b, . - b

	.type	e, @function
e:
label_e:
	ret
	.size	e, . - e

	.data
	.align	8
	.type	d, @object
d:
	.quad	0
	.quad	0
	.size	d, . - d
