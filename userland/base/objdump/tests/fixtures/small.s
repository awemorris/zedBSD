# A function of three bytes: two no-operation instructions and a return
# (90 90 c3).
	.text
	.globl	main
	.type	main, @function
main:
	nop
	nop
	ret
	.size	main, . - main
