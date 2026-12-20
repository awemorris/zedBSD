# A program linked as a position-independent executable against the stub C
# library: the entry point calls g and holds a pointer to h.
	.text
	.globl	_start
	.type	_start, @function
_start:
	call	g
	ret
	.size	_start, . - _start

	.data
	.align	8
	.globl	hp
	.type	hp, @object
hp:
	.quad	h
	.size	hp, . - hp
