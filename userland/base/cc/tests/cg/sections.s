	.bss
	.globl bss_obj
	.type bss_obj, @object
	.p2align 3
bss_obj:
	.zero 16
	.size bss_obj, 16
	.section .rodata.str,"a",@progbits
	.type str_lit, @object
	.p2align 0
str_lit:
	.byte 0x61,0x62,0x00,0x00
	.size str_lit, 4
	.section .rodata,"a",@progbits
	.globl ro_table
	.type ro_table, @object
	.p2align 2
ro_table:
	.byte 0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08
	.size ro_table, 8
	.section .data.rel.ro,"aw",@progbits
	.globl ro_ptrs
	.type ro_ptrs, @object
	.p2align 3
ro_ptrs:
	.quad bss_obj
	.size ro_ptrs, 8
	.data
	.globl data_obj
	.type data_obj, @object
	.p2align 2
data_obj:
	.byte 0x2a,0x00,0x00,0x00
	.size data_obj, 4
	.section .tbss,"awT",@nobits
	.globl tls_zero
	.type tls_zero, @tls_object
	.p2align 2
tls_zero:
	.zero 4
	.size tls_zero, 4
	.section .tdata,"awT",@progbits
	.globl tls_init
	.type tls_init, @tls_object
	.p2align 2
tls_init:
	.byte 0x07,0x00,0x00,0x00
	.size tls_init, 4
	.section .mydata,"aw",@progbits
	.globl named_rw
	.type named_rw, @object
	.p2align 2
named_rw:
	.byte 0x01,0x00,0x00,0x00
	.size named_rw, 4
	.section .myro,"a",@progbits
	.globl named_ro
	.type named_ro, @object
	.p2align 2
named_ro:
	.byte 0x01,0x00,0x00,0x00
	.size named_ro, 4
	.section .mybss,"aw",@progbits
	.globl named_zero
	.type named_zero, @object
	.p2align 3
named_zero:
	.zero 8
	.size named_zero, 8
	.section .init_text,"ax",@progbits
	.globl fn_in_section
	.type fn_in_section, @function
	.p2align 4
fn_in_section:
	.size fn_in_section, .-fn_in_section
	.text
	.globl fn_plain
	.type fn_plain, @function
	.p2align 4
fn_plain:
	.size fn_plain, .-fn_plain
