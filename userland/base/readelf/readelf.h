/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the name tables of the zedBSD readelf command.
 *
 * Every function turns one number of an ELF file into the name the
 * specifications give it, with the prefix of the family (EM_, SHT_, PT_, DT_,
 * STT_, STB_, STV_) removed; a relocation type keeps its R_X86_64_ prefix.
 * A value the tables do not know yields NULL, and the caller prints the
 * number itself.
 */

#ifndef USERLAND_BASE_READELF_READELF_H
#define USERLAND_BASE_READELF_READELF_H

#include <stdint.h>

/*
 * Names a machine, the value of e_machine.
 *
 * The result is the description of the machine ("Advanced Micro Devices
 * X86-64", "Intel 80386", "AArch64", "RISC-V", "PowerPC", "PowerPC64",
 * "MC68000"), not the EM_ constant.
 */
const char *readelf_name_machine(uint16_t machine);

/*
 * Names a section type, the value of sh_type.
 */
const char *readelf_name_section_type(uint32_t type);

/*
 * Names a segment type, the value of p_type.
 */
const char *readelf_name_segment_type(uint32_t type);

/*
 * Names a dynamic array tag, the value of d_tag.
 */
const char *readelf_name_dynamic_tag(int64_t tag);

/*
 * Names a relocation type of a machine, the low half of r_info.
 *
 * Every machine the tool describes has a table (i386, m68k, PowerPC, PowerPC64,
 * x86_64, AArch64 and RISC-V); a machine of any other number yields NULL.
 */
const char *readelf_name_relocation(uint16_t machine, uint32_t type);

/*
 * Names a symbol type, the low half of st_info.
 */
const char *readelf_name_symbol_type(unsigned type);

/*
 * Names a symbol binding, the high half of st_info.
 */
const char *readelf_name_symbol_bind(unsigned bind);

/*
 * Names a symbol visibility, the low two bits of st_other.
 */
const char *readelf_name_visibility(unsigned visibility);

#endif
