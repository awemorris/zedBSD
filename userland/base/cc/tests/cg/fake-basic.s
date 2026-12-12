	.bss
	.globl counter
	.type counter, @object
	.p2align 3
counter:
	.zero 8
	.size counter, 8
	.text
	.globl main
	.type main, @function
	.p2align 4
main:
.L5.0:
	fake.st [r7+8], r3
	fake.st [r7+16], r4
	fake.add r1, r1, r2
	fake.st [r7+0], r1
	fake.li r2, 3
	fake.br .L5.1
.L5.1:
	fake.ld r3, [r7+0]
	fake.li r4, 1
	fake.sub r3, r3, r4
	fake.st [r7+0], r3
	fake.out r3
	fake.cbr r3, .L5.1, .L5.2
.L5.2:
	fake.call triple
	fake.li r2, 2
	fake.mul r1, r1, r2
	fake.ld r3, [r7+8]
	fake.ld r4, [r7+16]
	fake.ret
	.size main, .-main
