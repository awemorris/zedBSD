# A shared library that calls into the stub C library.
	.text
	.globl	lf
	.type	lf, @function
lf:
	call	g
	ret
	.size	lf, . - lf
