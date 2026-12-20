# The C library the linked fixtures need: two functions, g and h.
	.text
	.globl	g
	.type	g, @function
g:
	ret
	.size	g, . - g
	.globl	h
	.type	h, @function
h:
	ret
	.size	h, . - h
