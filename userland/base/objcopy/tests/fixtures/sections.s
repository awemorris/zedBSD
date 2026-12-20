	.text
	.globl	f
	.type	f, @function
f:
	ret
	.size	f, . - f

	.section .comment,"MS",@progbits,1
	.asciz	"zedBSD"

	.data
	.globl	d
	.align	8
d:
	.quad	f
	.quad	7

	.section .extra,"aw",@progbits
	.globl	e
	.align	8
e:
	.quad	5
