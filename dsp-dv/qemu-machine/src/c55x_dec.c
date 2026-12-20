/*
 * TMS320C55x v3.x instruction decoder and disassembler (no CPU state).
 *
 * Formats: TI SWPU067E Table 6-1 (generated table c55x_optab.inc). Rules applied here, all
 * checked against Icom's DV-DSP program (docs/research/c55x_core.md 4.2):
 *  - Smem/Lmem modes that need a constant (*abs16(#k16), *(#k23), port(#k16), *CDP(#K16),
 *    *+CDP(#K16), *ARn(#K16), *+ARn(#K16)) append 2 or 3 bytes AFTER the opcode bytes
 *    (e.g. F4 51 EF FF 1C 0A = AND #0xEFFF, port(#0x1C0A)).
 *  - The qualifier bytes 0x98 mmap(), 0x99 readport(), 0x9A writeport(), 0x9C .LR and
 *    0x9D .CR FOLLOW the instruction they qualify (F4 06 F9 1F 98 = AND #0xF91F,
 *    mmap(@ST1_55)).
 *  - A packet is one instruction, or two when the second one has its parallel-enable bit E set
 *    (or is the second-position XCC 0x9E/0x9F); at most 6 bytes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
/* speed: no zeroing of locals / stack guards from QEMU's hardening flags (see c55x_core.c) */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC optimize("no-stack-protector", "trivial-auto-var-init=uninitialized")
#endif
#include <string.h>
#include "c55x_core.h"

#include "c55x_optab.inc"

#define N_ROWS (sizeof(c55_optab) / sizeof(c55_optab[0]))

C55_FAST const C55OpDesc *c55_op_desc(uint16_t op)
{
    return op < N_ROWS ? &c55_optab[op] : NULL;
}

C55_FAST const char *c55_op_syntax(uint16_t op)
{
    return op < N_ROWS ? c55_optab[op].syn : "(invalid)";
}

/* extension bytes needed by an Smem/Lmem byte AAAAAAAI ([MN] Table 6-2) */
C55_FAST static int smem_ext(uint8_t a)
{
    if (!(a & 1)) {
        return 0;                       /* @dma */
    }
    if ((a & 0x1F) == 0x11) {           /* xxx1 0001: absolute / CDP modes */
        switch (a >> 5) {
        case 0: return 2;               /* *abs16(#k16) */
        case 1: return 3;               /* *(#k23) */
        case 2: return 2;               /* port(#k16) */
        case 6: case 7: return 2;       /* *CDP(#K16), *+CDP(#K16) */
        default: return 0;              /* *CDP, *CDP+, *CDP- */
        }
    }
    if (!(a & 0x10) && ((a & 0x0F) == 0x0D || (a & 0x0F) == 0x0F)) {
        return 2;                       /* *ARn(#K16), *+ARn(#K16) */
    }
    return 0;
}

C55_FAST static int is_qual(uint8_t b)
{
    return b == 0x98 || b == 0x99 || b == 0x9A || b == 0x9C || b == 0x9D;
}

static int c55_decode1(const uint8_t *b, int avail, C55Insn *d);

/* Soft-dual parallelism ([MN] 2.4). The encoding is not published by TI; reconstructed from
 * Icom's code (docs/research/c55x_status.md "Soft-dual encoding"). Two forms, told apart by
 * byte 3 (an Smem opcode is >= 0xA0, the MAR selector is 0001 oooo):
 *
 * Form 1, two memory instructions whose operands qualify as Xmem / Ymem [C for MOV||MOV,
 * byte order of the trailing bytes C from 035a69/035aa3, which only decode this way]:
 *   byte 0  1000 aaaa       aaaa = high nibble of instruction A's first byte
 *   byte 1  XXXMMMYY        Xmem (A's operand) / Ymem (B's operand)
 *   byte 2  YMMM bbbb       bbbb = low nibble of instruction A's first byte
 *   byte 3  instruction B's first byte, then A's bytes after its Smem byte, then B's bytes
 *           after its Smem byte.
 *   e.g. 8A 41 8C A9 = MOV *AR2, AR4 || MOV *AR3, AR1 (loader 0xE404);
 *        8E 00 9E EB 10 18 = SUB dual(*AR0), AC0, AC1 || MOV AC1, dbl(*AR1+) (app 0x35AA3).
 *
 * Form 2, a memory instruction with any Smem operand || a MAR instruction ([MN] 2.4.1: AADD /
 * AMOV / ASUB TAx, TAy or k8, TAx "may be combined ... with any other memory reference
 * instructions (not limited to Xmem/Ymem)") [C from Icom's code, see c55x_status.md]:
 *   byte 0  1000 aaaa       high nibble of A's first byte
 *   byte 1  AAAAAAAI        A's Smem operand (full Smem byte, any mode)
 *   byte 2  FDDD bbbb       FDDD = the MAR's destination TAy/TAx, bbbb = low nibble of A
 *   byte 3  0001 oooo       oooo = the MAR's operation, the low nibble of the third byte of
 *                           the 0x14 MAR rows (bit 3 DAG Y, bit 2 k8 form, 00 AADD / 01 AMOV /
 *                           10 ASUB)
 *   then A's bytes after its Smem byte (and its Smem extension [G]), then the MAR's second
 *   byte (FSSSxxxx, XACS0001 or k8).
 *   e.g. 8A 3F 9A 1C 08 = MOV *AR1(short(#7)), AR2 || AADD #8, AR1 and
 *        8C 1F 8A 14 08 = MOV AR2, *AR0(short(#7)) || AADD #8, AR0 (struct copy, app 0x3B5AE). */
C55_FAST static int decode_softdual(const uint8_t *b, int avail, C55Insn *d)
{
    if (avail < 4 || (b[0] & 0x0F) < 0x0A) {
        return 0;
    }
    uint8_t a0 = (uint8_t)(((b[0] & 0x0F) << 4) | (b[2] & 0x0F));
    uint8_t bb[8], ab[8];
    C55Insn ia, ib;
    int form = (b[3] & 0xF0) == 0x10 ? 2 : 1;
    memset(ab, 0, sizeof(ab));
    memset(bb, 0, sizeof(bb));
    ab[0] = a0;
    ab[1] = form == 2 ? b[1] : 0x01;        /* form 1: placeholder Smem *AR0 */
    for (int i = 4; i < avail && i - 2 < 8; i++) ab[i - 2] = b[i];
    if (c55_decode1(ab, 8, &ia) <= 0) {
        return 0;
    }
    if (form == 1 && ia.smem != 0x01) {
        return 0;
    }
    /* A's bytes in the stream after byte 3: opcode rest (+ extension in form 2) */
    int arest = ia.base_len - 2 + (form == 2 ? ia.extlen : 0);
    int pos = 4 + arest, len;
    memset(ab + 2 + arest, 0, sizeof(ab) - 2 - arest);  /* no trailing qualifier bytes */
    if (form == 1) {
        bb[0] = b[3];
        bb[1] = 0x01;
        for (int i = pos; i < avail && i - pos + 2 < 8; i++) bb[i - pos + 2] = b[i];
        if (c55_decode1(bb, 8, &ib) <= 0 || ib.smem != 0x01) {
            return 0;
        }
        len = pos + ib.base_len - 2;
        memset(bb + ib.base_len, 0, sizeof(bb) - ib.base_len);
    } else {
        if ((b[3] & 3) == 3 || pos >= avail) {
            return 0;
        }
        bb[0] = 0x14;                       /* 0001 010E MAR row, E = 0 */
        bb[1] = b[pos];
        bb[2] = (uint8_t)((b[2] & 0xF0) | (b[3] & 0x0F));
        if (c55_decode1(bb, 3, &ib) != 3) {
            return 0;
        }
        len = pos + 1;
    }
    if (len > avail || len > 6) {
        return 0;
    }
    memset(d, 0, sizeof(*d));
    d->op = I_SOFTDUAL;
    d->len = (uint8_t)len;
    d->base_len = (uint8_t)len;
    d->sdform = (uint8_t)form;
    if (form == 1) {
        d->xar = b[1] >> 5;
        d->xmod = (b[1] >> 2) & 7;
        d->yar = (uint8_t)(((b[1] & 3) << 1) | (b[2] >> 7));
        d->ymod = (b[2] >> 4) & 7;
    }
    memcpy(d->sdA, ab, 8);
    memcpy(d->sdB, bb, 8);
    return len;
}

C55_FAST int c55_decode(const uint8_t *b, int avail, C55Insn *d)
{
    if (avail >= 1 && (b[0] & 0xF8) == 0x88) {
        int n = decode_softdual(b, avail, d);
        if (n <= 0) {
            memset(d, 0, sizeof(*d));
            d->op = I_INVALID;
        }
        return n;
    }
    return c55_decode1(b, avail, d);
}

C55_FAST static int c55_decode1(const uint8_t *b, int avail, C55Insn *d)
{
    memset(d, 0, sizeof(*d));
    d->op = I_INVALID;
    if (avail < 1) {
        return 0;
    }
    uint64_t w = 0;
    for (int i = 0; i < 6; i++) {
        w = (w << 8) | (i < avail ? b[i] : 0);
    }
    unsigned s = c55_opidx_start[b[0]], e = c55_opidx_start[b[0] + 1];
    const C55OpDesc *od = NULL;
    for (unsigned i = s; i < e; i++) {
        const C55OpDesc *t = &c55_optab[c55_opidx[i]];
        if (t->len <= avail && (w & t->mask) == t->val) {
            od = t;
            break;
        }
    }
    if (!od) {
        return 0;
    }
    d->op = od->id;
    d->base_len = od->len;
    bool has_smem = false;
    for (int i = 0; i < od->nf; i++) {
        const C55Field *f = &od->f[i];
        uint32_t v = (uint32_t)((w >> (48 - f->start - f->width)) & ((1ull << f->width) - 1));
        switch (f->kind) {
        case C55F_E: d->e = v; break;
        case C55F_REG: if (d->nreg < 2) d->reg[d->nreg++] = v; break;
        case C55F_XREG: case C55F_XAC: if (d->nxreg < 2) d->xreg[d->nxreg++] = v; break;
        case C55F_ACS: if (d->nacs < 2) d->acs[d->nacs++] = v; break;
        case C55F_ACD: if (d->nacd < 2) d->acd[d->nacd++] = v; break;
        case C55F_TS: if (d->nts < 2) d->ts[d->nts++] = v; break;
        case C55F_TD: if (d->ntd < 2) d->td[d->ntd++] = v; break;
        case C55F_SMEM: d->smem = v; has_smem = true; break;
        case C55F_XAR: d->xar = v; break;
        case C55F_XMOD: d->xmod = v; break;
        case C55F_YAR: d->yar = v; break;
        case C55F_YMOD: d->ymod = v; break;
        case C55F_CMEM: d->cmem = v; break;
        case C55F_COND: d->cond = v; break;
        case C55F_RELOP: d->relop = v; break;
        case C55F_k: d->k = (d->k << f->width) | v; d->klen += f->width; break;
        case C55F_K: d->K = (int32_t)(((uint32_t)d->K << f->width) | v); d->Klen += f->width; break;
        case C55F_l: d->l = (d->l << f->width) | v; break;
        case C55F_L: d->L = (int32_t)(((uint32_t)d->L << f->width) | v); d->Llen += f->width; break;
        case C55F_P: d->P = (d->P << f->width) | v; d->Plen += f->width; break;
        case C55F_D: d->D = (d->D << f->width) | v; break;
        case C55F_SHIFTW: d->shiftw = (int8_t)((v & 0x20) ? (int)v - 64 : (int)v); break;
        case C55F_SHFT: d->shft = v; break;
        case C55F_RND: d->rnd = v; break;
        case C55F_G: d->g = v; break;
        case C55F_u: if (d->nu < 2) d->u[d->nu++] = v; break;
        case C55F_U: d->U = v; break;
        case C55F_t: d->t = v; break;
        case C55F_r: d->r = v; break;
        case C55F_v: d->v = v; break;
        case C55F_n: d->n = v; break;
        }
    }
    /* sign-extend the signed fields */
    if (d->Klen && d->Klen < 32) {
        d->K = (int32_t)((uint32_t)d->K << (32 - d->Klen)) >> (32 - d->Klen);
    }
    if (d->Llen && d->Llen < 32) {
        d->L = (int32_t)((uint32_t)d->L << (32 - d->Llen)) >> (32 - d->Llen);
    }
    int len = od->len;
    if (has_smem) {
        d->extlen = smem_ext(d->smem);
        if (len + d->extlen > avail) {
            d->op = I_INVALID;
            return 0;
        }
        for (int i = 0; i < d->extlen; i++) {
            d->ext = (d->ext << 8) | b[len + i];
        }
        len += d->extlen;
    }
    /* XCC in the second position of a pair: implied parallel bit */
    if (b[0] == 0x9E || b[0] == 0x9F) {
        d->e = 1;
    }
    /* trailing qualifier bytes */
    while (len < avail && len < 6 && is_qual(b[len]) && !is_qual(b[0])) {
        switch (b[len]) {
        case 0x98: d->q_mmap = 1; break;
        case 0x99: d->q_port = 1; break;    /* readport() */
        case 0x9A: d->q_port = 2; break;    /* writeport() */
        case 0x9C: d->q_lr = 1; break;
        case 0x9D: d->q_cr = 1; break;
        }
        len++;
    }
    d->len = len;
    return len;
}

static const char *const regn[16] = {
    "AC0", "AC1", "AC2", "AC3", "T0", "T1", "T2", "T3",
    "AR0", "AR1", "AR2", "AR3", "AR4", "AR5", "AR6", "AR7"
};
static const char *const xregn[16] = {
    "AC0", "AC1", "AC2", "AC3", "XSP", "XSSP", "XDP", "XCDP",
    "XAR0", "XAR1", "XAR2", "XAR3", "XAR4", "XAR5", "XAR6", "XAR7"
};

C55_FAST static void smem_str(const C55Insn *d, char *o, size_t n)
{
    uint8_t a = d->smem;
    if (!(a & 1)) {
        snprintf(o, n, "@0x%02x", a >> 1);
        return;
    }
    int p = a >> 5;
    if ((a & 0x1F) == 0x11) {
        static const char *const sp[8] = {
            "*abs16(#0x%04x)", "*(#0x%06x)", "port(#0x%04x)", "*CDP", "*CDP+", "*CDP-",
            "*CDP(#%d)", "*+CDP(#%d)"
        };
        int v = (p >= 6) ? (int16_t)d->ext : (int)d->ext;
        snprintf(o, n, sp[p], v);
        return;
    }
    static const char *const m0[8] = {
        "*AR%d", "*AR%d+", "*AR%d-", "*(AR%d+T0)", "*(AR%d-T0)", "*AR%d(T0)", "*AR%d(#%d)", "*+AR%d(#%d)"
    };
    static const char *const m1[8] = {
        "?", "*(AR%d+T1)|*AR%d(short(#1))", "*(AR%d-T1)|short(#2)", "*AR%d(T1)|short(#3)",
        "*+AR%d|short(#4)", "*-AR%d|short(#5)", "*(AR%d+T0B)|short(#6)", "*(AR%d-T0B)|short(#7)"
    };
    int mode = (a >> 1) & 7;
    if (!(a & 0x10)) {
        snprintf(o, n, m0[mode], p, (int16_t)d->ext);
    } else {
        snprintf(o, n, m1[mode], p, p);
    }
}

/* condition field CCCCCCC ([MN] Table 6-2 / Table 1-3) as text */
C55_FAST void c55_cond_str(uint8_t cc, char *o, size_t n)
{
    static const char *const rel[6] = { "==0", "!=0", "<0", "<=0", ">0", ">=0" };
    static const char *const f6[16] = {
        "OV(AC0)", "OV(AC1)", "OV(AC2)", "OV(AC3)", "TC1", "TC2", "CARRY", "?67",
        "TC1&TC2", "TC1&!TC2", "!TC1&TC2", "!TC1&!TC2", "?6c", "?6d", "?6e", "?6f"
    };
    static const char *const f7[16] = {
        "!OV(AC0)", "!OV(AC1)", "!OV(AC2)", "!OV(AC3)", "!TC1", "!TC2", "!CARRY", "?77",
        "TC1|TC2", "TC1|!TC2", "!TC1|TC2", "!TC1|!TC2", "TC1^TC2", "TC1^!TC2", "!TC1^TC2", "!TC1^!TC2"
    };
    int g = (cc >> 4) & 7, r = cc & 15;
    if (g < 6) snprintf(o, n, "%s%s", regn[r], rel[g]);
    else snprintf(o, n, "%s", g == 6 ? f6[r] : f7[r]);
}

/* the two sub-instructions of a soft-dual header (sd = 1: Xmem, 2: Ymem) */
C55_FAST void c55_softdual_split(const C55Insn *h, C55Insn *a, C55Insn *b)
{
    c55_decode1(h->sdA, 8, a);
    c55_decode1(h->sdB, 8, b);
    if (h->sdform == 2) {
        return;                 /* A keeps its own Smem operand, B is a MAR instruction */
    }
    a->sd = 1;
    b->sd = 2;
    a->xar = b->xar = h->xar;
    a->xmod = b->xmod = h->xmod;
    a->yar = b->yar = h->yar;
    a->ymod = b->ymod = h->ymod;
    a->extlen = b->extlen = 0;
}

C55_FAST void c55_disas(const C55Insn *d, uint32_t pc, char *buf, size_t n)
{
    if (d->op == I_INVALID) {
        snprintf(buf, n, "(invalid)");
        return;
    }
    if (d->op == I_SOFTDUAL) {
        C55Insn a, b;
        char ba[96], bb[96];
        c55_softdual_split(d, &a, &b);
        c55_disas(&a, pc, ba, sizeof(ba));
        c55_disas(&b, pc, bb, sizeof(bb));
        if (d->sdform == 2) {
            snprintf(buf, n, "SOFTDUAL2 { %s || %s }", ba, bb);
        } else {
            snprintf(buf, n, "SOFTDUAL X=*AR%d/m%d Y=*AR%d/m%d { %s || %s }", d->xar, d->xmod, d->yar, d->ymod, ba, bb);
        }
        return;
    }
    char sm[48] = "";
    if (c55_optab[d->op].syn && strstr(c55_optab[d->op].syn, "mem")) {
        smem_str(d, sm, sizeof(sm));
    }
    int o = snprintf(buf, n, "%s%s", d->e ? "|| " : "", c55_optab[d->op].syn);
    if (d->nreg && o < (int)n) o += snprintf(buf + o, n - o, " [%s%s%s]", regn[d->reg[0]],
                                              d->nreg > 1 ? "," : "", d->nreg > 1 ? regn[d->reg[1]] : "");
    if (d->nxreg && o < (int)n) o += snprintf(buf + o, n - o, " [%s%s%s]", xregn[d->xreg[0]],
                                               d->nxreg > 1 ? "," : "", d->nxreg > 1 ? xregn[d->xreg[1]] : "");
    if (d->nacs && o < (int)n) o += snprintf(buf + o, n - o, " S=AC%d", d->acs[0]);
    if (d->nacd && o < (int)n) o += snprintf(buf + o, n - o, " D=AC%d%s", d->acd[0], d->nacd > 1 ? (d->acd[1] == 0 ? ",AC0" : d->acd[1] == 1 ? ",AC1" : d->acd[1] == 2 ? ",AC2" : ",AC3") : "");
    if (d->nts && o < (int)n) o += snprintf(buf + o, n - o, " Ts=T%d", d->ts[0]);
    if (d->ntd && o < (int)n) o += snprintf(buf + o, n - o, " Td=T%d", d->td[0]);
    if (sm[0] && o < (int)n) o += snprintf(buf + o, n - o, " M=%s", sm);
    if (d->klen && o < (int)n) o += snprintf(buf + o, n - o, " k=0x%x", d->k);
    if (d->Klen && o < (int)n) o += snprintf(buf + o, n - o, " K=%d", d->K);
    if (d->Llen && o < (int)n) o += snprintf(buf + o, n - o, " ->0x%06x", (unsigned)(pc + d->len + d->L) & 0xFFFFFF);
    if (d->Plen && o < (int)n) o += snprintf(buf + o, n - o, " P=0x%x", d->P);
    if (o < (int)n && c55_optab[d->op].syn && strstr(c55_optab[d->op].syn, "cond")) {
        char cs[24];
        c55_cond_str(d->cond, cs, sizeof(cs));
        o += snprintf(buf + o, n - o, " if(%s)", cs);
    }
    if (o < (int)n && c55_optab[d->op].syn && strstr(c55_optab[d->op].syn, "RELOP")) {
        static const char *const ro[4] = { "==", "<", ">=", "!=" };
        o += snprintf(buf + o, n - o, " %s", ro[d->relop & 3]);
    }
    if (o < (int)n && (d->q_mmap || d->q_port || d->q_lr || d->q_cr)) {
        snprintf(buf + o, n - o, "%s%s%s%s", d->q_mmap ? " mmap" : "", d->q_port == 1 ? " readport" : d->q_port == 2 ? " writeport" : "",
                 d->q_lr ? " .LR" : "", d->q_cr ? " .CR" : "");
    }
}
