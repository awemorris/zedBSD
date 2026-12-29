/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compares two riscv64 relocatable objects -- one compiled without
 * instruction compression and one with it -- by decoding every instruction
 * in their executable sections with rvdec and verifying that both objects
 * carry the same instruction sequence (modulo branch/jump target offsets,
 * alignment c.nop padding, and equivalent commutative/move forms).
 *
 * Usage: rvccmp PLAIN.o COMPRESSED.o
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "riscv64/rv.h"
#include "tests/rvdec.h"

/*
 * One decoded instruction extracted from an executable section.
 */
struct rvccmp_entry {
	struct rvdec_inst inst;
	uint64_t offset;
	int is_cnop;
};

/*
 * Mapping symbol boundary ($x for code, $d for data) within a section.
 */
struct rvccmp_mark {
	uint64_t offset;
	int is_code;
	uint32_t sym_index;
};

static int rvccmp_load_obj(const char *path, struct zc_obj *obj);
static int rvccmp_compare_sections(const struct zc_obj *plain, const struct zc_obj *comp, uint32_t sec_idx, const char *path_plain, const char *path_comp);
static int rvccmp_extract_insts(const struct zc_obj *obj, uint32_t sec_idx, int allow_rvc, struct zc_vec *entries);
static int rvccmp_compare_marks(const void *left, const void *right);
static int rvccmp_same_inst(const struct rvdec_inst *orig, const struct rvdec_inst *comp);
static int rvccmp_is_nop_inst(const struct rvdec_inst *inst);
static int rvccmp_is_branch_or_jump(const char *mnemonic);

/*
 * Compares the decoded instruction streams of PLAIN.o and COMPRESSED.o.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_obj plain;
	struct zc_obj comp;
	uint32_t sec_idx;
	const struct zc_obj_section *sec;
	int status;

	/* Requires two object paths. */
	if (argc != 3) {
		fprintf(stderr, "usage: rvccmp PLAIN.o COMPRESSED.o\n");
		return 2;
	}

	/* Loads both relocatable objects. */
	status = rvccmp_load_obj(argv[1], &plain);
	if (status != 0)
		return 2;
	status = rvccmp_load_obj(argv[2], &comp);
	if (status != 0) {
		zc_obj_free(&plain);
		return 2;
	}

	/* Uncompressed object must never carry the RVC flag. */
	if ((plain.elf_flags & ZC_EF_RISCV_RVC) != 0U) {
		fprintf(stderr, "%s: unexpected EF_RISCV_RVC flag\n", argv[1]);
		zc_obj_free(&plain);
		zc_obj_free(&comp);
		return 1;
	}

	/* Must have the same section count and matching executable sections. */
	if (plain.sections.count != comp.sections.count) {
		fprintf(stderr, "%s vs %s: section count mismatch\n", argv[1], argv[2]);
		zc_obj_free(&plain);
		zc_obj_free(&comp);
		return 1;
	}

	for (sec_idx = 1U;
	     sec_idx < (uint32_t)plain.sections.count;
	     sec_idx++) {
		sec = zc_obj_section_at(&plain, sec_idx);
		if (sec->type != ZC_SHT_PROGBITS || (sec->flags & ZC_SHF_EXECINSTR) == 0)
			continue;
		status = rvccmp_compare_sections(&plain, &comp, sec_idx, argv[1], argv[2]);
		if (status != 0) {
			zc_obj_free(&plain);
			zc_obj_free(&comp);
			return 1;
		}
	}

	zc_obj_free(&plain);
	zc_obj_free(&comp);
	return 0;
}

/* Reads one ELF64 riscv64 object from path into obj. */
static int
rvccmp_load_obj(
	const char *path,
	struct zc_obj *obj)
{
	struct zc_buf raw;
	struct zc_diag diag;
	int err;
	int status;

	zc_buf_init(&raw);
	err = zc_file_read(path, &raw);
	if (err != 0) {
		fprintf(stderr, "rvccmp: cannot read %s: %s\n", path, strerror(err));
		zc_buf_free(&raw);
		return -1;
	}

	zc_obj_init(obj, NULL);
	zc_diag_init(&diag, "rvccmp", stderr);
	status = zc_elf_read(raw.data, raw.length, path, &zc_target_riscv64, obj, &diag);
	zc_buf_free(&raw);
	if (status != 0) {
		zc_obj_free(obj);
		return -1;
	}

	return 0;
}

/* Compares one executable section between plain and comp. */
static int
rvccmp_compare_sections(
	const struct zc_obj *plain,
	const struct zc_obj *comp,
	uint32_t sec_idx,
	const char *path_plain,
	const char *path_comp)
{
	const struct zc_obj_section *sec_p;
	const struct zc_obj_section *sec_c;
	struct zc_vec list_p;
	struct zc_vec list_c;
	const struct rvccmp_entry *ep;
	const struct rvccmp_entry *ec;
	const struct rvccmp_entry *ep2;
	const struct rvccmp_entry *ec2;
	size_t idx_p;
	size_t idx_c;
	int status;

	sec_p = zc_obj_section_at(plain, sec_idx);
	sec_c = zc_obj_section_at(comp, sec_idx);
	if (strcmp(sec_p->name, sec_c->name) != 0 ||
	    sec_c->type != sec_p->type ||
	    sec_c->flags != sec_p->flags) {
		fprintf(stderr, "%s vs %s: section %s header mismatch\n", path_plain, path_comp, sec_p->name);
		return -1;
	}

	zc_vec_init(&list_p, sizeof(struct rvccmp_entry));
	zc_vec_init(&list_c, sizeof(struct rvccmp_entry));
	status = rvccmp_extract_insts(plain, sec_idx, 0, &list_p);
	if (status != 0) {
		fprintf(stderr, "%s(%s): failed to decode uncompressed instructions\n", path_plain, sec_p->name);
		zc_vec_free(&list_p);
		zc_vec_free(&list_c);
		return -1;
	}
	status = rvccmp_extract_insts(comp, sec_idx, 1, &list_c);
	if (status != 0) {
		fprintf(stderr, "%s(%s): failed to decode compressed instructions\n", path_comp, sec_c->name);
		zc_vec_free(&list_p);
		zc_vec_free(&list_c);
		return -1;
	}

	/* Walks both decoded streams 1-to-1, ignoring alignment nop/c.nop padding and resolved call offsets. */
	idx_p = 0;
	idx_c = 0;
	while (idx_p < list_p.count && idx_c < list_c.count) {
		ep = zc_vec_at(&list_p, idx_p);
		ec = zc_vec_at(&list_c, idx_c);
		if (rvccmp_is_nop_inst(&ep->inst) && rvccmp_is_nop_inst(&ec->inst)) {
			idx_p++;
			idx_c++;
			continue;
		}
		if (rvccmp_is_nop_inst(&ec->inst)) {
			idx_c++;
			continue;
		}
		if (rvccmp_is_nop_inst(&ep->inst)) {
			idx_p++;
			continue;
		}
		/* Resolved local call/tail (auipc r, hi20; jalr rd, lo12(r)) has shrunk PC-relative offset. */
		if (strcmp(ep->inst.mnemonic, "auipc") == 0 &&
		    strcmp(ec->inst.mnemonic, "auipc") == 0 &&
		    memcmp(&ep->inst.op[0], &ec->inst.op[0], sizeof(ep->inst.op[0])) == 0 &&
		    idx_p + 1U < list_p.count &&
		    idx_c + 1U < list_c.count) {
			ep2 = zc_vec_at(&list_p, idx_p + 1U);
			ec2 = zc_vec_at(&list_c, idx_c + 1U);
			if (strcmp(ep2->inst.mnemonic, "jalr") == 0 &&
			    strcmp(ec2->inst.mnemonic, "jalr") == 0 &&
			    memcmp(&ep2->inst.op[0], &ec2->inst.op[0], sizeof(ep2->inst.op[0])) == 0 &&
			    ep2->inst.op[1].kind == RV_OPD_MEM &&
			    ec2->inst.op[1].kind == RV_OPD_MEM &&
			    ep2->inst.op[1].reg == ep->inst.op[0].reg &&
			    ec2->inst.op[1].reg == ec->inst.op[0].reg) {
				idx_p += 2U;
				idx_c += 2U;
				continue;
			}
		}
		if (!rvccmp_same_inst(&ep->inst, &ec->inst)) {
			fprintf(stderr, "%s vs %s (%s): mismatch at plain+0x%lx (%s) vs comp+0x%lx (%s)\n",
				path_plain,
				path_comp,
				sec_p->name,
				(unsigned long)ep->offset,
				ep->inst.mnemonic,
				(unsigned long)ec->offset,
				ec->inst.mnemonic);
			zc_vec_free(&list_p);
			zc_vec_free(&list_c);
			return -1;
		}
		idx_p++;
		idx_c++;
	}

	/* Trailing alignment nop/c.nop padding is allowed on either side. */
	while (idx_p < list_p.count) {
		ep = zc_vec_at(&list_p, idx_p);
		if (!rvccmp_is_nop_inst(&ep->inst))
			break;
		idx_p++;
	}
	while (idx_c < list_c.count) {
		ec = zc_vec_at(&list_c, idx_c);
		if (!rvccmp_is_nop_inst(&ec->inst))
			break;
		idx_c++;
	}

	if (idx_p != list_p.count || idx_c != list_c.count) {
		fprintf(stderr, "%s vs %s (%s): instruction count mismatch (%lu vs %lu)\n",
			path_plain,
			path_comp,
			sec_p->name,
			(unsigned long)idx_p,
			(unsigned long)idx_c);
		zc_vec_free(&list_p);
		zc_vec_free(&list_c);
		return -1;
	}

	zc_vec_free(&list_p);
	zc_vec_free(&list_c);
	return 0;
}

/* Decodes all code regions ($x) in sec_idx into entries. */
static int
rvccmp_extract_insts(
	const struct zc_obj *obj,
	uint32_t sec_idx,
	int allow_rvc,
	struct zc_vec *entries)
{
	const struct zc_obj_section *sec;
	const struct zc_obj_symbol *sym;
	struct zc_vec marks;
	struct rvccmp_mark *mark;
	struct rvccmp_entry entry;
	uint32_t i;
	size_t m;
	uint64_t pos;
	uint64_t region_end;
	int is_code;
	uint16_t half;
	uint32_t word;

	sec = zc_obj_section_at(obj, sec_idx);
	zc_vec_init(&marks, sizeof(struct rvccmp_mark));

	/* Collects $x and $d mapping symbols for sec_idx. */
	for (i = 1U; i < (uint32_t)obj->symbols.count; i++) {
		sym = zc_obj_symbol_at(obj, i);
		if (sym->section != sec_idx)
			continue;
		if (strncmp(sym->name, "$x", 2) == 0 && (sym->name[2] == '\0' || sym->name[2] == '.')) {
			mark = zc_vec_push(&marks);
			mark->offset = sym->value;
			mark->is_code = 1;
			mark->sym_index = i;
		} else if (strncmp(sym->name, "$d", 2) == 0 && (sym->name[2] == '\0' || sym->name[2] == '.')) {
			mark = zc_vec_push(&marks);
			mark->offset = sym->value;
			mark->is_code = 0;
			mark->sym_index = i;
		}
	}
	if (marks.count > 1U)
		qsort(marks.items, marks.count, sizeof(struct rvccmp_mark), rvccmp_compare_marks);

	pos = 0U;
	m = 0U;
	is_code = 1;
	while (pos < sec->data.length) {
		while (m < marks.count && ((const struct rvccmp_mark *)zc_vec_at(&marks, m))->offset <= pos) {
			is_code = ((const struct rvccmp_mark *)zc_vec_at(&marks, m))->is_code;
			m++;
		}
		region_end = sec->data.length;
		if (m < marks.count) {
			region_end = ((const struct rvccmp_mark *)zc_vec_at(&marks, m))->offset;
			if (region_end > sec->data.length)
				region_end = sec->data.length;
		}
		if (is_code == 0) {
			pos = region_end;
			continue;
		}
		while (pos < region_end) {
			if (region_end - pos < 2U) {
				zc_vec_free(&marks);
				return -1;
			}
			half = (uint16_t)zc_get_le(sec->data.data + pos, 2);
			memset(&entry, 0, sizeof(entry));
			entry.offset = pos;
			if ((half & 0x3U) != 0x3U) {
				if (allow_rvc == 0) {
					zc_vec_free(&marks);
					return -1;
				}
				if (rvdec_decode16(half, &word, &entry.inst) != 0) {
					zc_vec_free(&marks);
					return -1;
				}
				entry.is_cnop = (half == 0x0001U);
				*(struct rvccmp_entry *)zc_vec_push(entries) = entry;
				pos += 2U;
			} else {
				if (region_end - pos < 4U) {
					zc_vec_free(&marks);
					return -1;
				}
				word = (uint32_t)zc_get_le(sec->data.data + pos, 4);
				if (rvdec_decode(word, &entry.inst) != 0) {
					zc_vec_free(&marks);
					return -1;
				}
				*(struct rvccmp_entry *)zc_vec_push(entries) = entry;
				pos += 4U;
			}
		}
	}

	zc_vec_free(&marks);
	return 0;
}

/* Sorts mapping symbols by offset, preserving symbol table order on ties. */
static int
rvccmp_compare_marks(
	const void *left,
	const void *right)
{
	const struct rvccmp_mark *a;
	const struct rvccmp_mark *b;

	a = left;
	b = right;
	if (a->offset < b->offset)
		return -1;
	if (a->offset > b->offset)
		return 1;
	if (a->sym_index < b->sym_index)
		return -1;
	if (a->sym_index > b->sym_index)
		return 1;

	return 0;
}

/* Tells whether two decoded instructions have the same semantics (ignoring branch/jump target offsets). */
static int
rvccmp_same_inst(
	const struct rvdec_inst *orig,
	const struct rvdec_inst *comp)
{
	unsigned index;
	int commutative;

	if (strcmp(orig->mnemonic, comp->mnemonic) == 0 && orig->operand_count == comp->operand_count) {
		if (rvccmp_is_branch_or_jump(orig->mnemonic)) {
			for (index = 0U; index + 1U < orig->operand_count; index++) {
				if (memcmp(&orig->op[index], &comp->op[index], sizeof(orig->op[index])) != 0)
					return 0;
			}
			return 1;
		}
		if (orig->operand_count == 3U &&
		    memcmp(&orig->op[0], &comp->op[0], sizeof(orig->op[0])) == 0) {
			if (memcmp(&orig->op[1], &comp->op[1], sizeof(orig->op[1])) == 0 &&
			    memcmp(&orig->op[2], &comp->op[2], sizeof(orig->op[2])) == 0)
				return 1;
			commutative = (strcmp(orig->mnemonic, "add") == 0 ||
				       strcmp(orig->mnemonic, "xor") == 0 ||
				       strcmp(orig->mnemonic, "or") == 0 ||
				       strcmp(orig->mnemonic, "and") == 0 ||
				       strcmp(orig->mnemonic, "addw") == 0);
			if (commutative &&
			    memcmp(&orig->op[1], &comp->op[2], sizeof(orig->op[1])) == 0 &&
			    memcmp(&orig->op[2], &comp->op[1], sizeof(orig->op[2])) == 0)
				return 1;
			return 0;
		}
		for (index = 0U; index < orig->operand_count; index++) {
			if (memcmp(&orig->op[index], &comp->op[index], sizeof(orig->op[index])) != 0)
				return 0;
		}
		return 1;
	}

	/* c.mv expands to addi rd, rs, 0; add rd, zero, rs and add rd, rs, zero are equivalent. */
	if (strcmp(orig->mnemonic, "add") == 0 &&
	    strcmp(comp->mnemonic, "addi") == 0 &&
	    orig->operand_count == 3U &&
	    comp->operand_count == 3U &&
	    memcmp(&orig->op[0], &comp->op[0], sizeof(orig->op[0])) == 0 &&
	    comp->op[2].kind == RV_OPD_IMM &&
	    comp->op[2].expr.value == 0) {
		if (orig->op[1].kind == RV_OPD_XREG &&
		    orig->op[1].reg == RV_X0 &&
		    memcmp(&orig->op[2], &comp->op[1], sizeof(orig->op[2])) == 0)
			return 1;
		if (orig->op[2].kind == RV_OPD_XREG &&
		    orig->op[2].reg == RV_X0 &&
		    memcmp(&orig->op[1], &comp->op[1], sizeof(orig->op[1])) == 0)
			return 1;
	}

	return 0;
}

/* Tells whether inst is addi x0, x0, 0 (nop). */
static int
rvccmp_is_nop_inst(
	const struct rvdec_inst *inst)
{
	if (strcmp(inst->mnemonic, "addi") == 0 &&
	    inst->operand_count == 3U &&
	    inst->op[0].kind == RV_OPD_XREG &&
	    inst->op[0].reg == RV_X0 &&
	    inst->op[1].kind == RV_OPD_XREG &&
	    inst->op[1].reg == RV_X0 &&
	    inst->op[2].kind == RV_OPD_IMM &&
	    inst->op[2].expr.value == 0)
		return 1;

	return 0;
}

/* Tells whether mnemonic is a branch or direct jump whose last operand is an offset. */
static int
rvccmp_is_branch_or_jump(
	const char *mnemonic)
{
	if (strcmp(mnemonic, "beq") == 0 ||
	    strcmp(mnemonic, "bne") == 0 ||
	    strcmp(mnemonic, "blt") == 0 ||
	    strcmp(mnemonic, "bge") == 0 ||
	    strcmp(mnemonic, "bltu") == 0 ||
	    strcmp(mnemonic, "bgeu") == 0 ||
	    strcmp(mnemonic, "jal") == 0)
		return 1;

	return 0;
}
