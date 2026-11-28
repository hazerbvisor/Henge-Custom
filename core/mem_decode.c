#include "memop.h"

#include <string.h>

/* Decoding follows the "Loads and Stores" encoding index of the Arm ARM. */

static inline int64_t sext(uint64_t v, int bits) {
    return (int64_t)(v << (64 - bits)) >> (64 - bits);
}

static int decode_vector(uint32_t insn, HvMemOp *op) {
    uint32_t q = (insn >> 30) & 1, l = (insn >> 22) & 1, size = (insn >> 10) & 3;
    int single = (insn >> 24) & 1, post = (insn >> 23) & 1;
    op->kind = single ? HV_MEM_VEC_SINGLE : HV_MEM_VEC_MULTI;
    op->vec = 1;
    op->vq = q;
    op->load = l;
    op->store = !l;
    if (!post && op->rm != 0) return -1;
    if (single) {
        uint32_t opcode = (insn >> 13) & 7, s = (insn >> 12) & 1, r = (insn >> 21) & 1;
        uint32_t scale = opcode >> 1;
        op->selem = (((opcode & 1) << 1) | r) + 1;
        switch (scale) {
        case 3:
            if (!l || s) return -1;
            op->index = 0xff;
            op->size = size;
            break;
        case 0:
            op->index = q << 3 | s << 2 | size;
            op->size = 0;
            break;
        case 1:
            if (size & 1) return -1;
            op->index = q << 2 | s << 1 | size >> 1;
            op->size = 1;
            break;
        default:
            if (size & 2) return -1;
            if (!(size & 1)) {
                op->index = q << 1 | s;
                op->size = 2;
            } else {
                if (s) return -1;
                op->index = q;
                op->size = 3;
            }
            break;
        }
        op->bytes = op->selem << op->size;
    } else {
        if ((insn >> 21) & 1) return -1;
        static const uint8_t rpt[16] = {1, 0, 4, 0, 1, 0, 3, 1, 1, 0, 2, 0, 0, 0, 0, 0};
        static const uint8_t selem[16] = {4, 0, 1, 0, 3, 0, 1, 1, 2, 0, 1, 0, 0, 0, 0, 0};
        uint32_t opcode = (insn >> 12) & 0xf;
        if (!rpt[opcode]) return -1;
        if (size == 3 && !q && selem[opcode] > 1) return -1;
        op->rpt = rpt[opcode];
        op->selem = selem[opcode];
        op->size = size;
        op->bytes = (uint32_t)op->rpt * op->selem * (q ? 16 : 8);
    }
    if (post) {
        op->mode = HV_ADDR_POST;
        op->imm = op->bytes; /* used when Rm is 31; otherwise Xm is the amount */
    } else {
        op->mode = HV_ADDR_BASE;
        op->rm = 31;
    }
    return 0;
}

static int decode_exclusive(uint32_t insn, HvMemOp *op) {
    uint32_t size = insn >> 30, o2 = (insn >> 23) & 1, l = (insn >> 22) & 1, o1 = (insn >> 21) & 1;
    op->mode = HV_ADDR_BASE;
    op->align = 1;
    op->size = size;
    op->rm = 31;
    if (!o2 && !o1) {
        op->kind = HV_MEM_EXCL;
        op->load = l;
        op->store = !l;
        op->bytes = 1u << size;
        return 0;
    }
    if (!o2 && o1) {
        op->size = 2 + (size & 1);
        op->bytes = 2u << op->size;
        if (size >> 1) {
            op->kind = HV_MEM_EXCL;
            op->load = l;
            op->store = !l;
            op->rt2 = (insn >> 10) & 0x1f;
            return 0;
        }
        if ((op->rs & 1) || (op->rt & 1)) return -1;
        op->kind = HV_MEM_CASP;
        op->load = op->store = 1;
        return 0;
    }
    if (o2 && !o1) {
        op->kind = HV_MEM_ORDERED;
        op->load = l;
        op->store = !l;
        op->bytes = 1u << size;
        return 0;
    }
    op->kind = HV_MEM_CAS;
    op->load = op->store = 1;
    op->bytes = 1u << size;
    return 0;
}

int hv_mem_decode(uint32_t insn, HvMemOp *op) {
    memset(op, 0, sizeof *op);
    op->rt = insn & 0x1f;
    op->rn = (insn >> 5) & 0x1f;
    op->rt2 = (insn >> 10) & 0x1f;
    op->rm = op->rs = (insn >> 16) & 0x1f;
    uint32_t size = insn >> 30, v = (insn >> 26) & 1;

    if ((insn & 0x3b000000) == 0x18000000) { /* load register (literal) */
        op->kind = HV_MEM_LITERAL;
        op->mode = HV_ADDR_LITERAL;
        op->load = 1;
        op->vec = v;
        op->rm = 31;
        op->imm = sext((insn >> 5) & 0x7ffff, 19) * 4;
        if (v) {
            if (size == 3) return -1;
            op->size = 2 + size;
        } else {
            if (size == 3) return -1; /* PRFM is dropped before here */
            op->size = size == 1 ? 3 : 2;
            if (size == 2) op->sign = 64;
        }
        op->bytes = 1u << op->size;
        return 0;
    }
    if ((insn & 0xbe000000) == 0x0c000000) { /* SIMD structures */
        if (!v) return -1;
        return decode_vector(insn, op);
    }
    if ((insn & 0x3f000000) == 0x08000000) { /* exclusive, ordered, compare and swap */
        if (v) return -1;
        return decode_exclusive(insn, op);
    }
    if ((insn & 0x3f200c00) == 0x19000000) { /* LDAPUR/STLUR (RCpc, unscaled) */
        uint32_t opc = (insn >> 22) & 3;
        op->kind = HV_MEM_ORDERED;
        op->mode = HV_ADDR_OFFSET;
        op->imm = sext((insn >> 12) & 0x1ff, 9);
        op->size = size;
        op->rm = 31;
        op->bytes = 1u << size;
        op->store = opc == 0;
        op->load = opc != 0;
        if (opc == 2) {
            if (size == 3) return -1;
            op->sign = 64;
        } else if (opc == 3) {
            if (size >= 2) return -1;
            op->sign = 32;
        }
        return 0;
    }
    if ((insn & 0x38000000) == 0x28000000) { /* register pairs */
        uint32_t opc = insn >> 30, l = (insn >> 22) & 1, mode = (insn >> 23) & 3;
        op->kind = HV_MEM_PAIR;
        op->vec = v;
        op->load = l;
        op->store = !l;
        op->rm = 31;
        if (opc == 3) return -1;
        if (v) {
            op->size = 2 + opc;
        } else if (opc == 1) {
            if (!l || mode == 0) return -1; /* STGP (MTE) is not exposed */
            op->size = 2;
            op->sign = 64;
        } else {
            op->size = opc ? 3 : 2;
        }
        op->imm = sext((insn >> 15) & 0x7f, 7) << op->size;
        op->mode = mode == 1 ? HV_ADDR_POST : mode == 3 ? HV_ADDR_PRE : HV_ADDR_OFFSET;
        op->bytes = 2u << op->size;
        return 0;
    }
    if ((insn & 0x38000000) != 0x38000000) return -1;

    /* Single register: unsigned offset, imm9 forms, register offset, atomics, LDRA*. */
    uint32_t opc = (insn >> 22) & 3;
    op->kind = HV_MEM_SINGLE;
    op->vec = v;
    op->rm = 31;
    int atomic = !((insn >> 24) & 1) && ((insn >> 21) & 1) && ((insn >> 10) & 3) == 0;
    int ldra = !((insn >> 24) & 1) && ((insn >> 21) & 1) && ((insn >> 10) & 1);
    if (atomic) {
        if (v) return -1;
        uint32_t o3 = (insn >> 15) & 1, aop = (insn >> 12) & 7, a = (insn >> 23) & 1, r = (insn >> 22) & 1;
        op->mode = HV_ADDR_BASE;
        op->size = size;
        op->bytes = 1u << size;
        op->align = 1;
        if (o3 && aop == 4 && a && !r && op->rs == 31) { /* LDAPR */
            op->kind = HV_MEM_ORDERED;
            op->load = 1;
            return 0;
        }
        if (o3 && aop != 0) return -1; /* LD64B and friends */
        op->kind = HV_MEM_ATOMIC;
        op->atomic_op = o3 << 3 | aop;
        op->load = op->store = 1;
        return 0;
    }
    if (ldra) {
        if (v || size != 3) return -1;
        op->kind = HV_MEM_LDRA;
        op->load = 1;
        op->size = 3;
        op->bytes = 8;
        op->imm = sext(((insn >> 22) & 1) << 9 | ((insn >> 12) & 0x1ff), 10) * 8;
        op->mode = (insn >> 11) & 1 ? HV_ADDR_PRE : HV_ADDR_OFFSET;
        return 0;
    }
    if (v) {
        if (opc & 2) {
            if (size != 0) return -1;
            op->size = 4;
        } else {
            op->size = size;
        }
        op->load = opc & 1;
        op->store = !(opc & 1);
    } else {
        op->size = size;
        if (opc == 0) {
            op->store = 1;
        } else if (opc == 1) {
            op->load = 1;
        } else if (opc == 2) {
            if (size == 3) return -1; /* PRFM forms are dropped before here */
            op->load = 1;
            op->sign = 64;
        } else {
            if (size >= 2) return -1;
            op->load = 1;
            op->sign = 32;
        }
    }
    op->bytes = 1u << op->size;
    if ((insn >> 24) & 1) {
        op->mode = HV_ADDR_OFFSET;
        op->imm = (int64_t)((insn >> 10) & 0xfff) << op->size;
        return 0;
    }
    if ((insn >> 21) & 1) { /* register offset */
        uint32_t option = (insn >> 13) & 7;
        if (((insn >> 10) & 3) != 2 || !(option & 2)) return -1;
        op->mode = HV_ADDR_REG;
        op->rm = (insn >> 16) & 0x1f;
        op->ext = option;
        op->shift = (insn >> 12) & 1 ? op->size : 0;
        return 0;
    }
    op->imm = sext((insn >> 12) & 0x1ff, 9);
    switch ((insn >> 10) & 3) {
    case 0: op->mode = HV_ADDR_OFFSET; break;
    case 1: op->mode = HV_ADDR_POST; break;
    case 2:
        if (v) return -1;
        op->mode = HV_ADDR_OFFSET;
        op->unpriv = 1;
        break;
    default: op->mode = HV_ADDR_PRE; break;
    }
    return 0;
}
