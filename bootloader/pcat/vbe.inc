/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Legacy-BIOS VBE 2.0+ linear-framebuffer selection for amd64 loaders.
 * Included by bootzbsd.S while it is still in real mode.
 */

.set VBE_CONTROLLER_INFO_SIZE, 512
.set VBE_MODE_INFO_SIZE,       256
.set VBE_MODE_SUPPORTED,       0x0001
.set VBE_MODE_GRAPHICS,        0x0010
.set VBE_MODE_LINEAR,          0x0080
.set VBE_MEMORY_DIRECT_COLOR,  6

/*
 * Prefer a conservative 32-bpp mode.  1024x768, 800x600, and 640x480 are
 * deliberately the only accepted geometries so the early console always has
 * at least 80x25 cells and the graphics ABI receives a familiar mode.
 */
vbe_setup_framebuffer:
	pushal
	pushw %ds
	pushw %es
	movw %cs, %ax
	movw %ax, %ds
	movw %ax, %es
	movw $vbe_controller_info, %di
	movl $0x32454256, (%di)       /* "VBE2" */
	movw $0x4f00, %ax
	int $0x10
	movw %cs, %dx
	movw %dx, %ds
	cmpw $0x004f, %ax
	jne vbe_setup_done
	cmpl $0x41534556, vbe_controller_info /* "VESA" */
	jne vbe_setup_done
	cmpw $0x0200, vbe_controller_info + 4
	jb vbe_setup_done
	movw vbe_controller_info + 0x0e, %ax
	movw %ax, vbe_mode_list_offset
	movw vbe_controller_info + 0x10, %ax
	movw %ax, vbe_mode_list_segment
	movw $512, vbe_modes_left
	movb $0, vbe_best_rank

vbe_mode_loop:
	cmpw $0, vbe_modes_left
	je vbe_mode_scan_done
	decw vbe_modes_left
	movw vbe_mode_list_segment, %ax
	movw %ax, %es
	movw vbe_mode_list_offset, %si
	movw %es:(%si), %dx
	addw $2, %si
	movw %si, vbe_mode_list_offset
	cmpw $0xffff, %dx
	je vbe_mode_scan_done
	movw %dx, vbe_candidate_mode
	movw %ds, %ax
	movw %ax, %es
	movw $vbe_mode_info, %di
	movw %dx, %cx
	movw $0x4f01, %ax
	int $0x10
	movw %cs, %dx
	movw %dx, %ds
	cmpw $0x004f, %ax
	jne vbe_mode_loop
	movw vbe_mode_info, %ax
	andw $VBE_MODE_SUPPORTED | VBE_MODE_GRAPHICS | VBE_MODE_LINEAR, %ax
	cmpw $VBE_MODE_SUPPORTED | VBE_MODE_GRAPHICS | VBE_MODE_LINEAR, %ax
	jne vbe_mode_loop
	cmpb $1, vbe_mode_info + 0x18 /* NumberOfPlanes */
	jne vbe_mode_loop
	cmpb $32, vbe_mode_info + 0x19 /* BitsPerPixel */
	jne vbe_mode_loop
	cmpb $VBE_MEMORY_DIRECT_COLOR, vbe_mode_info + 0x1b
	jne vbe_mode_loop
	cmpb $8, vbe_mode_info + 0x1f /* RedMaskSize */
	jne vbe_mode_loop
	cmpb $8, vbe_mode_info + 0x21 /* GreenMaskSize */
	jne vbe_mode_loop
	cmpb $8, vbe_mode_info + 0x23 /* BlueMaskSize */
	jne vbe_mode_loop

	movb $0, vbe_candidate_rank
	movw vbe_mode_info + 0x12, %ax
	movw vbe_mode_info + 0x14, %dx
	cmpw $1024, %ax
	jne 1f
	cmpw $768, %dx
	jne vbe_mode_loop
	movb $3, vbe_candidate_rank
	jmp 3f
1:	cmpw $800, %ax
	jne 2f
	cmpw $600, %dx
	jne vbe_mode_loop
	movb $2, vbe_candidate_rank
	jmp 3f
2:	cmpw $640, %ax
	jne vbe_mode_loop
	cmpw $480, %dx
	jne vbe_mode_loop
	movb $1, vbe_candidate_rank
3:	movb vbe_candidate_rank, %al
	cmpb vbe_best_rank, %al
	jbe vbe_mode_loop

	/* Prefer the VBE 3 linear pitch, falling back to the VBE 2 pitch. */
	movzwl vbe_mode_info + 0x32, %eax
	testl %eax, %eax
	jnz 4f
	movzwl vbe_mode_info + 0x10, %eax
4:	testl $3, %eax
	jnz vbe_mode_loop
	movzwl vbe_mode_info + 0x12, %edx
	shll $2, %edx
	cmpl %edx, %eax
	jb vbe_mode_loop
	movl vbe_mode_info + 0x28, %edx
	testl %edx, %edx
	jz vbe_mode_loop

	/* Determine the byte order represented by a little-endian uint32_t pixel. */
	movl $2, %ecx                         /* ZBL6_FRAMEBUFFER_BGRX8888 */
	cmpb $16, vbe_mode_info + 0x20
	jne 5f
	cmpb $8, vbe_mode_info + 0x22
	jne vbe_mode_loop
	cmpb $0, vbe_mode_info + 0x24
	jne vbe_mode_loop
	jmp 6f
5:	movl $1, %ecx                         /* ZBL6_FRAMEBUFFER_RGBX8888 */
	cmpb $0, vbe_mode_info + 0x20
	jne vbe_mode_loop
	cmpb $8, vbe_mode_info + 0x22
	jne vbe_mode_loop
	cmpb $16, vbe_mode_info + 0x24
	jne vbe_mode_loop
6:	movb vbe_candidate_rank, %al
	movb %al, vbe_best_rank
	movw vbe_candidate_mode, %dx
	movw %dx, vbe_best_mode
	movw vbe_mode_info + 0x12, %dx
	movw %dx, vbe_best_width
	movw vbe_mode_info + 0x14, %dx
	movw %dx, vbe_best_height
	movl vbe_mode_info + 0x28, %edx
	movl %edx, vbe_best_base
	movl %ecx, vbe_best_format
	movzwl vbe_mode_info + 0x32, %eax
	testl %eax, %eax
	jnz 7f
	movzwl vbe_mode_info + 0x10, %eax
7:	movl %eax, %edx
	shrl $2, %edx
	movl %edx, vbe_best_stride
	movzwl vbe_mode_info + 0x14, %edx
	imull %edx, %eax
	jo vbe_mode_loop
	movl vbe_mode_info + 0x28, %ebx
	addl %eax, %ebx
	jc vbe_mode_loop
	movl %eax, vbe_best_size
	cmpb $3, vbe_best_rank
	jne vbe_mode_loop

vbe_mode_scan_done:
	cmpb $0, vbe_best_rank
	je vbe_setup_done
	movw vbe_best_mode, %bx
	orw $0x4000, %bx                    /* request the linear framebuffer */
	movw $0x4f02, %ax
	int $0x10
	movw %cs, %dx
	movw %dx, %ds
	cmpw $0x004f, %ax
	jne vbe_setup_done
	orw $0x0008, long_handoff + ZBL6_HANDOFF_FLAGS_OFFSET
	movl vbe_best_base, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_BASE_OFFSET
	movl $0, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_BASE_OFFSET + 4
	movl vbe_best_size, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_SIZE_OFFSET
	movl $0, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_SIZE_OFFSET + 4
	movzwl vbe_best_width, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_WIDTH_OFFSET
	movzwl vbe_best_height, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_HEIGHT_OFFSET
	movl vbe_best_stride, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_STRIDE_OFFSET
	movl vbe_best_format, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_FORMAT_OFFSET

vbe_setup_done:
	popw %es
	popw %ds
	popal
	retl

/*
 * Install the same early high-half framebuffer window used by the UEFI
 * transition.  GS must already carry the loader's flat unreal-mode cache.
 */
vbe_map_framebuffer:
	testw $0x0008, long_handoff + ZBL6_HANDOFF_FLAGS_OFFSET
	jz 2f
	movl $0x00053000 + 511 * 8, %edi
	movl $0x00055003, %gs:(%edi)
	movl $0, %gs:4(%edi)
	movl long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_BASE_OFFSET, %eax
	movl %eax, %edx
	andl $0x001fffff, %edx
	andl $0xffe00000, %eax
	orl $0x00000093, %eax              /* present, writable, uncached, 2 MiB */
	movl %eax, %ebx
	movl long_handoff + ZBL6_HANDOFF_FRAMEBUFFER_SIZE_OFFSET, %eax
	addl %edx, %eax
	addl $0x001fffff, %eax
	shrl $21, %eax
	movl %eax, %ecx
	movl $0x00055000 + 16 * 8, %edi
1:	movl %ebx, %gs:(%edi)
	movl $0, %gs:4(%edi)
	addl $0x00200000, %ebx
	addl $8, %edi
	loop 1b
2:	retl

.balign 4
vbe_mode_list_offset:  .word 0
vbe_mode_list_segment: .word 0
vbe_modes_left:        .word 0
vbe_candidate_mode:    .word 0
vbe_best_mode:         .word 0
vbe_best_width:        .word 0
vbe_best_height:       .word 0
vbe_best_rank:         .byte 0
vbe_candidate_rank:    .byte 0
.balign 4
vbe_best_base:         .long 0
vbe_best_size:         .long 0
vbe_best_stride:       .long 0
vbe_best_format:       .long 0
vbe_controller_info:   .space VBE_CONTROLLER_INFO_SIZE
vbe_mode_info:         .space VBE_MODE_INFO_SIZE
