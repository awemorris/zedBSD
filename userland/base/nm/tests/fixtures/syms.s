	.text
	.globl	f
	.type	f, @function
f:
	call	u
	ret
	.size	f, . - f
	.globl	g
	.type	g, @function
g:
	ret
	.size	g, . - g

	.data
	.globl	d
	.type	d, @object
	.align	8
d:
	.quad	0
	.size	d, 8
	.type	l, @object
l:
	.long	0
	.size	l, 4
