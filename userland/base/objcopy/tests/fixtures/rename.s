	.text
	.globl	f
	.type	f, @function
f:
	ret
	.size	f, . - f

	.globl	h
	.type	h, @function
h:
	ret
	.size	h, . - h

	.globl	k
	.type	k, @function
k:
	ret
	.size	k, . - k

	.data
	.globl	table
	.align	8
table:
	.quad	f
	.quad	h
	.quad	k
