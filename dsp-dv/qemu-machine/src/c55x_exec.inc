/* C55x instruction semantics, one case per TI SWPU067E Table 6-1 row (c55x_optab.inc).
 * Included by c55x_core.c. Each case names the row; the semantic notes refer to the
 * instruction page in [MN] chapter 5 ("Description" text). [G] marks a reading that is not
 * spelled out in the page and is checked by tests. */

#define RG(i)   (d->reg[i])
#define XR(i)   (d->xreg[i])
#define ACS(i)  (d->acs[i])
#define ACD(i)  (d->acd[i])
#define TS(i)   (d->ts[i])
#define TD(i)   (d->td[i])

/* target of a PC-relative branch: relative to the next packet ([C]: CALL L16 at 0x6dcb in a
 * 5-byte pair, offset 0xFF68 -> 0x6d38) */
#define REL(off) ((x->next + (int32_t)(off)) & 0xFFFFFF)

C55_FAST static inline void branch(XCtx *x, uint32_t t, int cyc)
{
    x->branched = true;
    x->target = t & 0xFFFFFF;
    x->cyc += cyc;
}

/* 40-bit D-unit view of a FSSS register: AC as is, T/AR sign extended per SXMD */
C55_FAST static inline int64_t dsrc(CPU *c, int r)
{
    return is_ac(r) ? acv(c, r) : ext16(c, reg16(c, r), false);
}

/* XSSS/XDDD extended registers: AC0-3, XSP, XSSP, XDP, XCDP, XAR0-7 (23 bits) */
C55_FAST static uint32_t xget(CPU *c, int r)
{
    switch (r) {
    case 0: case 1: case 2: case 3: return (uint32_t)c->r.ac[r] & 0x7FFFFF;
    case 4: return c->r.xsp;
    case 5: return c->r.xssp;
    case 6: return c->r.xdp;
    case 7: return c->r.xcdp;
    default: return c->r.xar[r - 8];
    }
}

C55_FAST static void xset(CPU *c, int r, uint32_t v)
{
    v &= 0x7FFFFF;
    switch (r) {
    case 0: case 1: case 2: case 3: c->r.ac[r] = v; break;  /* [G] zero extended */
    case 4: c->r.xsp = v; c->r.xssp = (v & 0x7F0000) | (c->r.xssp & 0xFFFF); c->sp_init = true; break;
    case 5: c->r.xssp = v; c->r.xsp = (v & 0x7F0000) | (c->r.xsp & 0xFFFF); c->ssp_init = true; break;
    case 6: c->r.xdp = v; break;
    case 7: c->r.xcdp = v; break;
    default: c->r.xar[r - 8] = v; break;
    }
}

/* dual 16-bit result ([MN] ADD dual(Lmem) 5-35.., ADDSUB 5-42..): HI(ACn) = rh (bits 39-16,
 * overflow at bit 31 = outside signed 16 bits), LO(ACn) = rl (overflow at bit 15); SATD
 * saturates each part; any overflow sets ACOVn; CARRY from bit 31 (hcarry); C54CM = 1: no
 * saturation and only the high-part overflow is reported [G: the C54CM = 1, C16 = 0 "single
 * 32-bit operation" is not modelled] */
C55_FAST static void dual16_store(CPU *c, int n, int64_t rh, int64_t rl, bool hcarry)
{
    bool c54 = (c->r.st1 & ST1_C54CM) != 0;
    bool satd = (c->r.st1 & ST1_SATD) && !c54;
    bool ovf = false;
    if (rh < -32768 || rh > 32767) {
        ovf = true;
        if (satd) rh = rh < 0 ? -32768 : 32767;
    }
    if ((rl < -32768 || rl > 32767) && !c54) {
        ovf = true;
        if (satd) rl = rl < 0 ? -32768 : 32767;
    }
    if (ovf) set_acov(c, n);
    set_carry(c, hcarry);
    c->r.ac[n] = (((uint64_t)rh & 0xFFFFFFull) << 16) | (uint16_t)rl;
}

/* AADD / ASUB on TAx in the DAGEN: an ARn with ARnLC = 1 is modified circularly ("the circular
 * buffer management controls the result"), 16-bit arithmetic (ARnH kept) [G: the AADD T0, AR0
 * example 5-4 shows a 23-bit result, the ASUB example 5-87 a 16-bit one] */
C55_FAST static void a_modify(CPU *c, int r, int32_t delta)
{
    if (r < 8) {
        set_reg16(c, r, (uint16_t)(reg16(c, r) + delta));
        return;
    }
    int n = r - 8;
    uint16_t v = ar16(c, n);
    bool circ = (c->r.st2 >> n) & 1;
    set_ar16(c, n, circ ? circ_step(v, delta, circ_bk(c, n)) : (uint16_t)(v + delta));
}

/* POP into a register ([MN] POP): an accumulator only gets bits 15-0 ("ACx(39-16) ...
 * unchanged") */
C55_FAST static inline void pop_into(CPU *c, int r, uint16_t v)
{
    if (is_ac(r)) c->r.ac[r] = (c->r.ac[r] & ~0xFFFFull) | v;
    else set_reg16(c, r, v);
}

/* destination write of a 16-bit result into a FSSS register (A unit for T/AR) */
C55_FAST static inline void set_dst16(CPU *c, int r, uint16_t v)
{
    if (is_ac(r)) set_acraw(c, r, ext16(c, v, false));
    else set_reg16(c, r, v);
}

/* Smem helpers */
C55_FAST static inline uint16_t smem_rd(CPU *c, const C55Insn *d)
{
    EA e = smem_ea(c, d, 0);
    return ea_read(c, e);
}

C55_FAST static inline void smem_wr(CPU *c, const C55Insn *d, uint16_t v)
{
    EA e = smem_ea(c, d, 0);
    ea_write(c, e, v);
}

/* register-bit address (Baddr): bit number ([CPU] 6.7: @bitoffset, or an indirect operand whose
 * generated address (16 LSBs, BSA added when circular) is the bit number); lmem = bit pair */
C55_FAST static int baddr_bit(CPU *c, const C55Insn *d, int lmem)
{
    if (!(d->smem & 1)) return d->smem >> 1;
    EA e = smem_ea(c, d, lmem);
    return (int)(e.a & 0xFFFF);
}

/* bit number used in a register: ACx the 6 LSBs (valid 0-39), TAx the 4 LSBs ([MN] BSET Baddr) */
static inline int rbit_num(int r, int b) { return is_ac(r) ? (b & 0x3F) : (b & 15); }

/* register bit ops on a FSSS register (40-bit AC or 16-bit); b already reduced by rbit_num */
C55_FAST static inline bool rbit_get(CPU *c, int r, int b)
{
    if (is_ac(r)) return b < 40 && ((c->r.ac[r] >> b) & 1);
    return b < 16 && ((reg16(c, r) >> b) & 1);
}

C55_FAST static inline void rbit_set(CPU *c, int r, int b, int op)     /* 0 clear, 1 set, 2 toggle */
{
    if (is_ac(r)) {
        if (b >= 40) return;      /* "the selected register bit value does not change" */
        uint64_t m = 1ull << b;
        c->r.ac[r] = op == 0 ? c->r.ac[r] & ~m : op == 1 ? c->r.ac[r] | m : c->r.ac[r] ^ m;
    } else {
        if (b >= 16) return;
        uint16_t v = reg16(c, r), m = (uint16_t)(1u << b);
        set_reg16(c, r, op == 0 ? v & ~m : op == 1 ? v | m : v ^ m);
    }
}

/* status register bit set/clear: BSET/BCLR k4, STx_55 ([MN] BCLR/BSET) */
C55_FAST static void st_bit(CPU *c, int st, int k, bool set)
{
    uint16_t m = (uint16_t)(1u << k);
    switch (st) {
    case 0: c->r.st0 = set ? c->r.st0 | m : c->r.st0 & ~m; break;
    case 1: set_st1(c, set ? c->r.st1 | m : c->r.st1 & ~m); break;
    case 2: if (k == 9 || k == 13 || k == 14) break;
            c->r.st2 = set ? c->r.st2 | m : c->r.st2 & ~m; break;
    default: if (k >= 8 && k <= 11) break;
             c->r.st3 = set ? c->r.st3 | m : c->r.st3 & ~m; break;
    }
}

/* logical / signed shifts of an accumulator ([MN] SFTL, SFTS, SFTSC) */
/* D-unit logical shift ([MN] 1.3.6.2, SFTL): M40 = 0 works on bits 31-0 and clears the guard
 * bits; CARRY = the shifted-out bit (bit 31/39 left, bit 0 right; count 0 clears CARRY) */
C55_FAST static void sftl(CPU *c, int dst, int src, int sh)
{
    bool w40 = m40(c);
    int width = w40 ? 40 : 32;
    uint64_t m = w40 ? M40B : 0xFFFFFFFFull;
    uint64_t v = c->r.ac[src] & m;
    bool out = false;
    if (sh > 0) {
        out = sh <= width && ((v >> (width - sh)) & 1);
        v = sh >= width ? 0 : (v << sh) & m;
    } else if (sh < 0) {
        int s = -sh;
        out = s <= width && ((v >> (s - 1)) & 1);
        v = s >= width ? 0 : v >> s;
    }
    set_carry(c, out);
    c->r.ac[dst] = v;
}

/* SFTS / SFTSC ACx, sh, ACy ([MN] 5-565..): signed shift per 1.3.6.1, overflow detection and
 * SATD saturation per M40; C54CM = 1: as if M40 = 1, no overflow detection; SFTSC: CARRY = the
 * shifted-out bit (count 0 clears CARRY) */
C55_FAST static void sfts(CPU *c, int dst, int src, int sh, bool upd_carry)
{
    bool c54 = (c->r.st1 & ST1_C54CM) != 0;
    bool w40 = c54 || m40(c);
    int width = w40 ? 40 : 32;
    __int128 r = sshift((int64_t)c->r.ac[src], sh, w40, sxmd(c));
    int64_t inp = (int64_t)sshift((int64_t)c->r.ac[src], 0, w40, sxmd(c));
    if (upd_carry) {
        bool out = false;
        if (sh > 0) out = sh <= width && ((inp >> (width - sh)) & 1);
        else if (sh < 0) out = (inp >> (-sh - 1 > 63 ? 63 : -sh - 1)) & 1;
        set_carry(c, out);
    }
    if (c54) {
        set_acraw(c, dst, (int64_t)(uint64_t)r);
        return;
    }
    if (!fits128(r, w40)) {
        set_acov(c, dst);
        if (c->r.st1 & ST1_SATD) {
            set_acraw(c, dst, satv(r < 0 ? INT64_MIN : INT64_MAX, w40));
            return;
        }
    }
    set_acraw(c, dst, (int64_t)(uint64_t)r);
}

/* store forms MOV [rnd(]HI(ACx << sh)[)] / saturate (C55x store shifter, [MN] MOV ACx -> Smem) */
/* value stored by the accumulator-store forms ([MN] 5-391..): ACx shifted in the D-unit shifter
 * "according to SXMD" (signed with SXMD = 1, the 40-bit value unsigned with SXMD = 0), optional
 * rnd (RDM), saturate (32-bit; uns: 00 FFFF FFFFh when bits 39-32 are not zero), then bits 31-16
 * (hi) or 15-0. C54CM = 1 and SST = 1 force saturate (uns if SXMD = 0, rnd on the rnd forms). */
C55_FAST static uint16_t store_val(CPU *c, int ac, int sh, bool hi, bool rnd, bool sat, bool uns, bool rnd_ok)
{
    if ((c->r.st1 & ST1_C54CM) && (c->r.st3 & ST3_SST)) {
        sat = true;
        uns = !sxmd(c);
        rnd = rnd || rnd_ok;
    }
    __int128 v = sxmd(c) ? (__int128)acv(c, ac) : (__int128)(c->r.ac[ac] & M40B);
    if (sh >= 0) v <<= (sh > 64 ? 64 : sh);
    else v >>= (-sh > 64 ? 64 : -sh);
    if (rnd) {
        if (c->r.st2 & ST2_RDM) {
            int64_t lo = (int64_t)(v & 0xFFFF);
            if (lo > 0x8000 || (lo == 0x8000 && (v & 0x10000))) v += 0x8000;
        } else {
            v += 0x8000;
        }
    }
    if (sat) {
        if (uns) {
            if (((uint64_t)v & M40B) >> 32) v = 0xFFFFFFFF;
        } else if (!fits128(v, false)) {
            v = v < 0 ? -((__int128)1 << 31) : ((__int128)1 << 31) - 1;
        }
    }
    return hi ? (uint16_t)(uint64_t)(v >> 16) : (uint16_t)(uint64_t)v;
}

/* MOV ... << shift, ACx loads: signed shift of the (extended) operand, then rounding /
 * overflow per M40 / SATD; C54CM = 1: as if M40 = 1, no overflow detection ([MN] MOV) */
C55_FAST static void load_shifted(CPU *c, int n, int64_t v, int sh, bool rnd)
{
    bool c54 = (c->r.st1 & ST1_C54CM) != 0;
    __int128 r = sshift(v, sh, c54 || m40(c), sxmd(c));
    if (c54) {
        int64_t x = (int64_t)(uint64_t)r;
        if (rnd) x = rnd40(c, x);
        set_acraw(c, n, x);
        return;
    }
    if (rnd) {
        if (c->r.st2 & ST2_RDM) {
            int64_t lo = (int64_t)(r & 0xFFFF);
            if (lo > 0x8000 || (lo == 0x8000 && (r & 0x10000))) r += 0x8000;
        } else {
            r += 0x8000;
        }
    }
    if (!fits128(r, m40(c))) {
        set_acov(c, n);
        if (c->r.st1 & ST1_SATD) r = r < 0 ? satv(INT64_MIN, m40(c)) : satv(INT64_MAX, m40(c));
    }
    if (rnd) r &= ~(__int128)0xFFFF;
    set_acraw(c, n, (int64_t)(uint64_t)r);
}

C55_FAST static inline uint16_t store_hi(CPU *c, int ac, int sh, bool rnd, bool sat, bool uns)
{
    return store_val(c, ac, sh, true, rnd, sat, uns, true);
}

/* MOV ACx << #SHIFTW, Smem / MOV ACx << Tx, Smem: low part */
C55_FAST static inline uint16_t store_lo(CPU *c, int ac, int sh)
{
    return store_val(c, ac, sh, false, false, false, false, false);
}

/* shift count from Tx (tcount(): C54CM = 0 saturates to -32..31, C54CM = 1 uses the 6 LSBs) */
C55_FAST static inline int tshift(CPU *c, int tn)
{
    return tcount(c, c->r.t[tn], -1);
}

/* 16-bit K / Smem operand of an accumulator instruction: sign extended per SXMD ([MN] 1.3.11) */
#define EXTK(v) ext16(c, (uint16_t)(v), false)

/* one MAC unit operation on an accumulator value read before the instruction:
 * kind 0 MPY, 1 MAC, 2 MAS, 3 MAC with ACx >> 16, 4 MAS with ACx >> 16 */
C55_FAST static void mac_unit(CPU *c, int ac, int64_t acc_in, int kind, int64_t a, int64_t b, bool rnd, bool g)
{
    /* a, b: 17-bit multiplier inputs extended by the caller (Xmem/Ymem and the Cmem of the
     * Xmem-Ymem-Cmem rows per uns / SXMD; HI/LO(Cmem) and Smem/Lmem of the HI/LO rows sign
     * extended unless uns ([MN] dual MAC pages)) */
    int64_t p = mul(c, a, b);
    int64_t acc;
    switch (kind) {
    case 0: acc = 0; break;
    case 3: case 4: acc = acc_in >> 16; break;
    default: acc = acc_in; break;
    }
    mac_store(c, ac, acc, p, kind == 2 || kind == 4, rnd, g);
}

/* dual-MAC row: operation k1 on (Xmem, Cmem) into ACx and k2 on (Ymem, Cmem) into ACy
 * (k = -1: none). hilo: CPU 3.x forms with HI(Cmem)/LO(Cmem) (Cmem is a long word). In the
 * HI/LO rows the first operation listed is the Ymem/HI one. */
C55_FAST static void dual_mac(CPU *c, const C55Insn *d, int kx, int ky, bool hilo)
{
    uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0);
    uint32_t ya = xy_ea(c, d, d->yar, d->ymod, 0);
    uint32_t ca = cmem_ea(c, d, hilo ? 1 : 0);
    uint16_t xv = dread(c, xa), yv = dread(c, ya);
    uint16_t cx, cy;
    if (hilo) { cx = dread(c, ca ^ 1); cy = dread(c, ca); }
    else { cx = cy = dread(c, ca); }
    bool ud = d->u[0], uc = d->u[1];
    int acx = ACD(0), acy = d->nacd > 1 ? ACD(1) : ACD(0);
    int64_t px = acv(c, acx), py = acv(c, acy);
    if (kx >= 0) mac_unit(c, acx, px, kx, mx16(c, xv, ud), hilo ? ms16(cx, uc) : mx16(c, cx, uc), d->rnd, d->g);
    if (ky >= 0) mac_unit(c, acy, py, ky, mx16(c, yv, ud), hilo ? ms16(cy, uc) : mx16(c, cy, uc), d->rnd, d->g);
}

C55_FAST static void exec_one(CPU *c, const C55Insn *d, XCtx *x)
{
    switch (d->op) {
    /* ---------------- program control ---------------- */
    case I_RPTCC_000:
        c->r.rptc = d->k & 0xFF;
        c->rpt_active = true;
        c->rpt_pc = x->next;
        c->rptcc = true;
        c->rptcc_cond = d->cond;
        break;
    case I_RETCC_001:
        if (cond_eval(c, d->cond)) { do_ret(c); branch(x, c->pc, 4); }
        break;
    case I_BCC_002: case I_BCC_144:
        if (cond_eval(c, d->cond)) branch(x, REL(d->L), 5);
        break;
    case I_BCC_139:
        if (cond_eval(c, d->cond)) branch(x, REL(d->l), 5);
        break;
    case I_BCC_140:
        if (cond_eval(c, d->cond)) branch(x, d->P, 5);
        break;
    case I_B_003: case I_B_102:
        branch(x, REL(d->L), 5);
        break;
    case I_B_142:
        branch(x, d->P, 5);
        break;
    case I_CALL_004:
        do_call(c, REL(d->L), x->next); branch(x, c->pc, 5);
        break;
    case I_CALL_143:
        do_call(c, d->P, x->next); branch(x, c->pc, 5);
        break;
    case I_CALLCC_141:
        if (cond_eval(c, d->cond)) { do_call(c, d->P, x->next); branch(x, c->pc, 5); }
        break;
    case I_CALLCC_145:
        if (cond_eval(c, d->cond)) { do_call(c, REL(d->L), x->next); branch(x, c->pc, 5); }
        break;
    case I_BCC_146: {           /* BCC[U] L8, src RELOP K8 */
        int r = RG(0);
        int64_t a;
        if (d->u[0]) a = is_ac(r) ? (int64_t)((uint64_t)c->r.ac[r] & (m40(c) ? M40B : 0xFFFFFFFFull)) : (int64_t)reg16(c, r);
        else a = is_ac(r) ? ac_cmpval(c, r) : (int64_t)(int16_t)reg16(c, r);
        int64_t k = d->u[0] ? (int64_t)(uint8_t)d->K : (int64_t)d->K;
        if (relop(d->relop, a, k)) branch(x, REL(d->L), 5);
        break;
    }
    case I_BCC_413: {           /* BCC L16, ARn_mod != #0: test ARn before the modification [G] */
        int n = d->smem >> 5;
        uint16_t v = ar16(c, n);
        (void)smem_ea(c, d, 0);
        if (v != 0) branch(x, REL(d->L), 5);
        break;
    }
    case I_B_220:
        branch(x, (uint32_t)c->r.ac[ACS(0)] & 0xFFFFFF, 6);
        break;
    case I_CALL_224:
        do_call(c, (uint32_t)c->r.ac[ACS(0)] & 0xFFFFFF, x->next); branch(x, c->pc, 6);
        break;
    case I_RET_100:
        do_ret(c); branch(x, c->pc, 4);
        break;
    case I_RETI_101:
        do_reti(c); branch(x, c->pc, 4);
        break;
    case I_RPT_005: case I_RPT_104:
        c->r.rptc = (uint16_t)d->k;
        c->rpt_active = true; c->rpt_pc = x->next; c->rptcc = false;
        break;
    case I_RPT_096:
        c->r.rptc = c->r.csr;
        c->rpt_active = true; c->rpt_pc = x->next; c->rptcc = false;
        break;
    case I_RPTADD_097:
        c->r.rptc = c->r.csr;
        c->r.csr = (uint16_t)(c->r.csr + reg16(c, RG(0)));
        c->rpt_active = true; c->rpt_pc = x->next; c->rptcc = false;
        break;
    case I_RPTADD_098:
        c->r.rptc = c->r.csr;
        c->r.csr = (uint16_t)(c->r.csr + d->k);
        c->rpt_active = true; c->rpt_pc = x->next; c->rptcc = false;
        break;
    case I_RPTSUB_099:
        c->r.rptc = c->r.csr;
        c->r.csr = (uint16_t)(c->r.csr - d->k);
        c->rpt_active = true; c->rpt_pc = x->next; c->rptcc = false;
        break;
    case I_RPTB_006: case I_RPTBLOCAL_103: {
        uint32_t rea = REL(d->l);
        if (c->brlev == 0 || (c->r.st1 & ST1_C54CM)) {
            c->r.rsa0 = x->next; c->r.rea0 = rea; c->brlev = 1;
        } else {
            c->r.brc1 = c->r.brs1;
            c->r.rsa1 = x->next; c->r.rea1 = rea; c->brlev = 2;
        }
        c->r.st1 |= ST1_BRAF;
        break;
    }
    case I_XCC_235: case I_XCC_242: case I_XCC_244:
    case I_XCCPART_236: case I_XCCPART_243: case I_XCCPART_245:
        /* handled in the packet loop (exec_packet) */
        break;
    case I_INTR_232:
        take_irq(c, d->k & 31, x->next); branch(x, c->pc, 0);
        break;
    case I_TRAP_233: {
        /* [MN] TRAP: like INTR but INTM is not changed [G: as on C55x] */
        uint16_t intm = c->r.st1 & ST1_INTM;
        take_irq(c, d->k & 31, x->next);
        c->r.st1 = (c->r.st1 & ~ST1_INTM) | intm;
        branch(x, c->pc, 0);
        break;
    }
    case I_RESET_231:
        /* software reset ([CPU] 5.5.2): IFR0/1, ST0-2, T2, SATA */
        c->r.ifr0 = c->r.ifr1 = 0;
        c->r.st0 = ST0_TC1 | ST0_TC2 | ST0_CARRY;
        set_st1(c, ST1_XF | ST1_INTM | ST1_SXMD | ST1_C54CM);
        c->r.st2 = 0x6000 | ST2_DBGM;
        c->r.st3 &= ~ST3_SATA;
        c->r.t[2] = 0;
        c->r.xdp &= ~0xFF80u;
        {
            uint32_t va = ((uint32_t)c->r.ivpd << 8);
            branch(x, ((uint32_t)c55_pfetch8(c, va + 1) << 16) | ((uint32_t)c55_pfetch8(c, va + 2) << 8) | c55_pfetch8(c, va + 3), 6);
        }
        break;
    case I_IDLE_174:
        c->sk_track = false;
        c->idle = c->idle_req ? c->idle_req(c->opaque) : true;
        break;
    case I_NOP_060:
        break;
    case I_NOP16_441:           /* 2-byte NOP ([MN] NOP [2]; encoding from SPRU280, optable.py) */
        break;
    case I_ESTOP_440:           /* emulation stop (not in Table 6-1, see optable.py) [G] */
        if (c->log) {
            c->log(c->opaque, "c55x: ESTOP (abort / C$$EXIT) reached");
        }
        break;
    case I_SOFTDUAL: {          /* soft-dual pair: both read before either writes */
        C55Insn ta, tb;
        const C55Insn *a, *b;
        sd_split(c, d, &a, &b, &ta, &tb);
        exec_pair(c, a, b, x);
        break;
    }
    case I_MMAP_237: case I_PORT_238: case I_PORT_239: case I_QLR_240: case I_QCR_241: case I_LK_077:
        break;      /* qualifier bytes are folded into the instruction by the decoder */

    /* ---------------- accumulator shift / logic with SHIFTW ---------------- */
    case I_AND_007: case I_OR_008: case I_XOR_009: {
        /* "When M40 = 0 and C54CM = 0, input operands ACx(31-0) are zero extended to 40 bits.
         * Otherwise, ACx(39-0) is used as is"; logical shift, CARRY not affected ([MN] AND) */
        bool w40 = m40(c) || (c->r.st1 & ST1_C54CM);
        uint64_t mk = w40 ? M40B : 0xFFFFFFFFull;
        int width = w40 ? 40 : 32;
        uint64_t v = c->r.ac[ACS(0)] & mk;
        int sh = d->shiftw;
        v = sh >= 0 ? (sh >= width ? 0 : (v << sh) & mk) : (-sh >= width ? 0 : v >> -sh);
        uint64_t y = c->r.ac[ACD(0)];
        c->r.ac[ACD(0)] = (d->op == I_AND_007 ? (y & v) : d->op == I_OR_008 ? (y | v) : (y ^ v)) & M40B;
        break;
    }
    case I_ADD_010: dadd(c, ACD(0), acv(c, ACD(0)), shift_stage(c, acv(c, ACS(0)), d->shiftw, ACD(0)), true); break;
    case I_SUB_011: dsub(c, ACD(0), acv(c, ACD(0)), shift_stage(c, acv(c, ACS(0)), d->shiftw, ACD(0)), true); break;
    case I_SFTS_012: sfts(c, ACD(0), ACS(0), d->shiftw, false); break;
    case I_SFTSC_013: sfts(c, ACD(0), ACS(0), d->shiftw, true); break;
    case I_SFTL_014: sftl(c, ACD(0), ACS(0), d->shiftw); break;
    case I_EXP_015: case I_MANT_016: {
        /* [MN] EXP: Tx = number of redundant sign bits of ACx - 8 (0 if ACx = 0);
         * MANT::NEXP: Tx = 8 - sign bits (= -EXP), ACy = ACx shifted to align it; ACx = 0 -> Tx =
         * 8000h ([MN] 5-273) */
        int64_t v = acv(c, ACS(0));
        int n = 0;
        uint64_t u = (uint64_t)v & M40B;
        int sgn = (u >> 39) & 1;
        for (int b = 38; b >= 0 && (int)((u >> b) & 1) == sgn; b--) n++;
        if (d->op == I_EXP_015) {
            c->r.t[TD(0)] = v == 0 ? 0 : (uint16_t)(int16_t)(n - 8);
        } else if (v == 0) {
            c->r.t[TD(0)] = 0x8000;
            set_acraw(c, ACD(0), 0);    /* [G] ACy for ACx = 0 not given */
        } else {
            int e = 8 - n;
            c->r.t[TD(0)] = (uint16_t)(int16_t)e;
            set_acraw(c, ACD(0), e >= 0 ? v >> e : (int64_t)((uint64_t)v << -e));
        }
        break;
    }
    case I_BCNT_017: {
        /* Tx = number of 1 bits of (ACx & ACy); TCx = parity [MN] BCNT */
        uint64_t v = c->r.ac[ACS(0)] & c->r.ac[ACS(1)] & M40B;
        int n = __builtin_popcountll(v);
        c->r.t[TD(0)] = (uint16_t)n;
        set_tc(c, d->t, n & 1);
        break;
    }
    case I_MAXDIFF_018: case I_MINDIFF_020: case I_DMAXDIFF_019: case I_DMINDIFF_021: {
        /* [MN] MAXDIFF ACx, ACy, ACz, ACw: ACw = ACy - ACx; ACz = max(ACx, ACy) (dual 16-bit) [G] */
        int ax = ACD(0), ay = ACS(0), az = ACS(1), aw = ACD(1);
        bool mx = d->op == I_MAXDIFF_018 || d->op == I_DMAXDIFF_019;
        bool dual = d->op == I_MAXDIFF_018 || d->op == I_MINDIFF_020;
        if (dual) {
            int64_t res_w = 0, res_z = 0;
            for (int h = 0; h < 2; h++) {
                int16_t xv = (int16_t)(c->r.ac[ax] >> (16 * h)), yv = (int16_t)(c->r.ac[ay] >> (16 * h));
                int32_t diff = yv - xv;
                int16_t sel = mx ? (xv > yv ? xv : yv) : (xv < yv ? xv : yv);
                res_w |= (int64_t)(uint16_t)diff << (16 * h);
                res_z |= (int64_t)(uint16_t)sel << (16 * h);
                if (h == 0) set_tc(c, 0, mx ? (xv > yv) : (xv < yv));
                else set_tc(c, 1, mx ? (xv > yv) : (xv < yv));
            }
            c->r.ac[aw] = (uint64_t)res_w | ((uint64_t)(res_w & 0x80000000 ? 0xFF : 0) << 32);
            c->r.ac[az] = (uint64_t)res_z | ((uint64_t)(res_z & 0x80000000 ? 0xFF : 0) << 32);
        } else {
            int64_t xv = acv(c, ax), yv = acv(c, ay);
            bool selx = mx ? xv > yv : xv < yv;
            ac_store(c, aw, yv - xv, false);
            set_acraw(c, az, selx ? xv : yv);
            uint16_t *trn = d->r ? &c->r.trn1 : &c->r.trn0;
            *trn = (uint16_t)((*trn >> 1) | (selx ? 0x8000 : 0));
            set_carry(c, selx);
        }
        break;
    }

    /* ---------------- compare ---------------- */
    case I_CMP_022: case I_CMPAND_023: case I_CMPAND_024: case I_CMPOR_025: case I_CMPOR_026: {
        int s = RG(0), t = RG(1);
        int64_t a, b;
        bool uns = d->u[0];
        if (is_ac(s) && is_ac(t)) {
            a = uns ? (int64_t)(c->r.ac[s] & (m40(c) ? M40B : 0xFFFFFFFFull)) : ac_cmpval(c, s);
            b = uns ? (int64_t)(c->r.ac[t] & (m40(c) ? M40B : 0xFFFFFFFFull)) : ac_cmpval(c, t);
        } else if (!is_ac(s) && !is_ac(t)) {
            a = uns ? (int64_t)reg16(c, s) : (int64_t)(int16_t)reg16(c, s);
            b = uns ? (int64_t)reg16(c, t) : (int64_t)(int16_t)reg16(c, t);
        } else {
            /* mixed: 16-bit register compared with the 16 LSBs of the accumulator [G] */
            a = uns ? (int64_t)reg16(c, s) : (int64_t)(int16_t)reg16(c, s);
            b = uns ? (int64_t)reg16(c, t) : (int64_t)(int16_t)reg16(c, t);
        }
        bool r = relop(d->relop, a, b);
        int tcx = d->t & 1;             /* destination TCx */
        if (d->op == I_CMP_022) {
            set_tc(c, tcx, r);
        } else {
            int tcy = (d->t >> 1) & 1;  /* source TCy */
            bool y = get_tc(c, tcy);
            if (d->op == I_CMPAND_024 || d->op == I_CMPOR_026) y = !y;
            set_tc(c, tcx, (d->op == I_CMPAND_023 || d->op == I_CMPAND_024) ? (r && y) : (r || y));
        }
        break;
    }
    case I_ROL_027: case I_ROR_028: {
        /* [MN] ROL/ROR BitOut, src, BitIn, dst: vv bit0 selects BitOut (0 CARRY, 1 TC2),
         * bit1 selects BitIn [G: bit order from Table 6-2 "vv"] */
        int s = RG(0), t = RG(1);
        bool in = (d->v & 2) ? get_tc(c, 1) : carry(c);
        bool out;
        if (is_ac(t)) {         /* AC destination: 32 / 40 bits per M40; a TAx source zero extended */
            bool w40 = m40(c);
            int width = w40 ? 40 : 32;
            uint64_t m = w40 ? M40B : 0xFFFFFFFFull;
            uint64_t v = (is_ac(s) ? c->r.ac[s] : (uint64_t)reg16(c, s)) & m;
            if (d->op == I_ROL_027) { out = (v >> (width - 1)) & 1; v = ((v << 1) | in) & m; }
            else { out = v & 1; v = (v >> 1) | ((uint64_t)in << (width - 1)); }
            if (is_ac(t)) c->r.ac[t] = v; else set_reg16(c, t, (uint16_t)v);
        } else {                /* TAx destination: 16 bits (ACx source: bits 15-0) */
            uint16_t v = reg16(c, s);
            if (d->op == I_ROL_027) { out = v >> 15; v = (uint16_t)((v << 1) | in); }
            else { out = v & 1; v = (uint16_t)((v >> 1) | (in << 15)); }
            set_reg16(c, t, v);
        }
        if (d->v & 1) set_tc(c, 1, out); else set_carry(c, out);
        break;
    }

    /* ---------------- address register arithmetic (AD phase) ---------------- */
    case I_AADD_029: case I_AADD_035:
        a_modify(c, RG(1), (int16_t)reg16(c, RG(0))); break;
    case I_AMOV_030: case I_AMOV_036:
        set_reg16(c, RG(1), reg16(c, RG(0))); break;
    case I_ASUB_031: case I_ASUB_037:
        a_modify(c, RG(1), -(int32_t)(int16_t)reg16(c, RG(0))); break;
    case I_AADD_032: case I_AADD_038:
        a_modify(c, RG(0), (int32_t)d->P); break;
    case I_AMOV_033: case I_AMOV_039:
        set_reg16(c, RG(0), (uint16_t)d->P); break;
    case I_ASUB_034: case I_ASUB_040:
        a_modify(c, RG(0), -(int32_t)d->P); break;
    case I_AADD_041: case I_AADD_044:
        xset(c, XR(1), xget(c, XR(1)) + xget(c, XR(0))); break;
    case I_AMOV_042: case I_AMOV_045:
        xset(c, XR(1), xget(c, XR(0))); break;
    case I_ASUB_043: case I_ASUB_046:
        xset(c, XR(1), xget(c, XR(1)) - xget(c, XR(0))); break;
    case I_AMOV_156:
        set_reg16(c, RG(0), (uint16_t)d->D); break;     /* AMOV D16, TAx */
    case I_AADD_105:
        set_sp16(c, (uint16_t)(sp16(c) + d->K));
        if (c->stack_mode == 2) set_ssp16(c, (uint16_t)(ssp16(c) + d->K));
        break;

    /* ---------------- immediate loads of control registers ---------------- */
    case I_MOV_047: c->r.xdp = ((d->k & 0x7F) << 16) | (c->r.xdp & 0xFFFF); break;
    case I_MOV_048: c->r.pdp = d->k & 0x1FF; break;
    case I_MOV_049: c->r.bk03 = d->k & 0xFFF; break;
    case I_MOV_050: c->r.bk47 = d->k & 0xFFF; break;
    case I_MOV_051: c->r.bkc = d->k & 0xFFF; break;
    case I_MOV_052: c->r.csr = d->k & 0xFFF; break;
    case I_MOV_053: c->r.brc0 = d->k & 0xFFF; break;
    case I_MOV_054: c->r.brc1 = d->k & 0xFFF; c->r.brs1 = c->r.brc1; break;
    case I_MOV_157: c->r.xdp = (c->r.xdp & 0x7F0000) | (d->k & 0xFFFF); break;
    case I_MOV_158: set_ssp16(c, (uint16_t)d->k); break;
    case I_MOV_159: set_cdp16(c, (uint16_t)d->k); break;
    case I_MOV_160: case I_MOV_161: case I_MOV_162: case I_MOV_163: case I_MOV_164:
        c->r.bsa[d->op - I_MOV_160] = (uint16_t)d->k; break;
    case I_MOV_165: set_sp16(c, (uint16_t)d->k); break;

    /* ---------------- logic with immediates ---------------- */
    case I_AND_055: case I_OR_056: case I_XOR_057: {
        int s = RG(1), t = RG(0);       /* FDDDFSSS: dst first */
        uint64_t k = d->k;
        if (is_ac(t)) {
            uint64_t v = is_ac(s) ? c->r.ac[s] : reg16(c, s);
            v = d->op == I_AND_055 ? (v & k) : d->op == I_OR_056 ? (v | k) : (v ^ k);
            c->r.ac[t] = v & M40B;
        } else {
            uint16_t v = reg16(c, s);
            v = (uint16_t)(d->op == I_AND_055 ? (v & k) : d->op == I_OR_056 ? (v | k) : (v ^ k));
            set_reg16(c, t, v);
        }
        break;
    }
    case I_AND_177: case I_OR_178: case I_XOR_179: {
        int s = RG(1), t = RG(0);
        uint64_t k = d->k & 0xFFFF;
        if (is_ac(t)) {
            uint64_t v = is_ac(s) ? c->r.ac[s] : reg16(c, s);
            v = d->op == I_AND_177 ? (v & k) : d->op == I_OR_178 ? (v | k) : (v ^ k);
            c->r.ac[t] = v & M40B;
        } else {
            uint16_t v = reg16(c, s);
            v = (uint16_t)(d->op == I_AND_177 ? (v & k) : d->op == I_OR_178 ? (v | k) : (v ^ k));
            set_reg16(c, t, v);
        }
        break;
    }
    case I_AND_149: case I_OR_150: case I_XOR_151: case I_AND_170: case I_OR_171: case I_XOR_172: {
        int sh = (d->op >= I_AND_170) ? 16 : d->shft;
        uint64_t k = ((uint64_t)(d->k & 0xFFFF) << sh) & M40B;
        uint64_t v = c->r.ac[ACS(0)];
        /* k16 << #SHFT forms: ACx(31-0) zero extended when M40 = C54CM = 0 [G: literal reading] */
        if (d->op < I_AND_170 && !m40(c) && !(c->r.st1 & ST1_C54CM)) v &= 0xFFFFFFFFull;
        int kind = (d->op == I_AND_149 || d->op == I_AND_170) ? 0 : (d->op == I_OR_150 || d->op == I_OR_171) ? 1 : 2;
        c->r.ac[ACD(0)] = (kind == 0 ? (v & k) : kind == 1 ? (v | k) : (v ^ k)) & M40B;
        break;
    }

    /* ---------------- multiply with immediates ---------------- */
    case I_MPYK_058: case I_MPYK_166: {
        /* [MN] MPYK K, [ACx,] ACy: ACy = ACx(32-16) * K */
        int64_t p = mul(c, ac17(c, ACS(0)), d->K);
        mac_store(c, ACD(0), 0, p, 0, d->rnd, false);
        break;
    }
    case I_MACK_059: case I_MACK_167: {
        /* MACK Tx, K, [ACx,] ACy: ACy = ACx + Tx * K */
        int64_t p = mul(c, ms16(c->r.t[TS(0)], false), d->K);
        mac_store(c, ACD(0), acv(c, ACS(0)), p, 0, d->rnd, false);
        break;
    }

    /* ---------------- register moves / arithmetic ---------------- */
    case I_MOV_061: {           /* MOV src, dst (FSSSFDDD) */
        int s = RG(0), t = RG(1);
        if (is_ac(t)) dstore(c, t, dsrc(c, s), m40(c), false);    /* 40-bit move, overflow per M40 ([MN] 5-377) */
        else set_reg16(c, t, reg16(c, s));
        break;
    }
    case I_ADD_062: case I_SUB_063: {
        int s = RG(0), t = RG(1);
        if (is_ac(t)) {
            if (d->op == I_ADD_062) dadd(c, t, acv(c, t), dsrc(c, s), true);
            else dsub(c, t, acv(c, t), dsrc(c, s), true);
        } else {
            int32_t a = (int16_t)reg16(c, t), b = (int16_t)reg16(c, s);
            set_reg16(c, t, asat(c, d->op == I_ADD_062 ? a + b : a - b));
        }
        break;
    }
    case I_AND_064: case I_OR_065: case I_XOR_066: {
        int s = RG(0), t = RG(1);
        if (is_ac(t)) {
            uint64_t v = is_ac(s) ? c->r.ac[s] : reg16(c, s), y = c->r.ac[t];
            c->r.ac[t] = (d->op == I_AND_064 ? (y & v) : d->op == I_OR_065 ? (y | v) : (y ^ v)) & M40B;
        } else {
            uint16_t v = reg16(c, s), y = reg16(c, t);
            set_reg16(c, t, (uint16_t)(d->op == I_AND_064 ? (y & v) : d->op == I_OR_065 ? (y | v) : (y ^ v)));
        }
        break;
    }
    case I_MAX_067: case I_MIN_068: {
        int s = RG(0), t = RG(1);
        bool mx = d->op == I_MAX_067;
        if (is_ac(t)) {
            /* M40 = 0: src(31-0) compared to dst(31-0); C54CM = 1: "always compares the source
             * operand (src) with AC1" on 40 bits, dst = AC1 when AC1 is the extremum; CARRY
             * cleared when src is taken ([MN] MAX/MIN) */
            bool c54 = (c->r.st1 & ST1_C54CM) != 0;
            int ref = c54 ? 1 : t;
            int64_t av = dsrc(c, s), bv = acv(c, ref);
            int64_t a = (m40(c) || c54) ? av : SX32(av), b = (m40(c) || c54) ? bv : SX32(bv);
            bool takes = mx ? a > b : a < b;
            set_carry(c, !takes);
            set_acraw(c, t, takes ? av : bv);
        } else {
            int16_t a = (int16_t)reg16(c, s), b = (int16_t)reg16(c, t);
            if (mx ? a > b : a < b) set_reg16(c, t, (uint16_t)a);
        }
        break;
    }
    case I_ABS_069: {
        int s = RG(0), t = RG(1);
        if (is_ac(t)) {
            /* [MN] ABS (5-10): "The operation is performed on 40 bits in the D-unit ALU ... If
             * M40 = 0, the sign of the source register is extracted at bit position 31. If
             * src(31) = 1, the source register content is negated"; overflow per M40, SATD;
             * "If the result ... stored in the destination register is 0, CARRY is set";
             * C54CM = 1: "as if M40 ... locally set to 1". (Before round 7 the source was
             * sign extended from bit 31 first, which cleared the guard bits: checker pair mode
             * found it with AC3 = 50 BCD7 3DAE, M40 = 0: TI gives AF 4328 C252.) */
            int64_t v = dsrc(c, s);
            bool c54 = (c->r.st1 & ST1_C54CM) != 0;
            bool neg = (c54 || m40(c)) ? v < 0 : ((v >> 31) & 1) != 0;
            ac_store(c, t, neg ? -v : v, c54);
            set_carry(c, (c->r.ac[t] & M40B) == 0);
        } else {
            int32_t v = (int16_t)reg16(c, s);
            set_reg16(c, t, asat(c, v < 0 ? -v : v));
        }
        break;
    }
    case I_NEG_070: {
        int s = RG(0), t = RG(1);
        if (is_ac(t)) {
            int64_t v = dsrc(c, s);
            set_carry(c, v == 0);       /* [G] */
            ac_store(c, t, -v, false);
        } else {
            set_reg16(c, t, asat(c, -(int32_t)(int16_t)reg16(c, s)));
        }
        break;
    }
    case I_NOT_071: {
        int s = RG(0), t = RG(1);
        /* [MN] NOT (5-485): "If an auxiliary or temporary register is the source (src) operand
         * of the instruction, the 16 LSBs of the auxiliary or temporary register are zero
         * extended" (before round 7: extended per SXMD, the checker's open row 71) */
        if (is_ac(t)) c->r.ac[t] = ~(is_ac(s) ? c->r.ac[s] : (uint64_t)reg16(c, s)) & M40B;
        else set_reg16(c, t, (uint16_t)~reg16(c, s));
        break;
    }
    case I_PSH_072:             /* PSH src1, src2: SP -= 2, [SP] = src1, [SP + 1] = src2 ([MN] example 5-507) */
        dpush(c, reg16(c, RG(1)));
        dpush(c, reg16(c, RG(0)));
        break;
    case I_POP_073: {           /* POP dst1, dst2: dst1 = [SP], dst2 = [SP + 1] */
        uint16_t a = dpop(c), b = dpop(c);
        pop_into(c, RG(0), a);
        pop_into(c, RG(1), b);
        break;
    }
    case I_MOV_074: set_dst16(c, RG(0), (uint16_t)d->k); break;
    case I_MOV_075:             /* MOV -k4, dst: negated, sign extended to 40 bits (no SXMD dependence) */
        if (is_ac(RG(0))) set_acraw(c, RG(0), -(int64_t)d->k);
        else set_reg16(c, RG(0), (uint16_t)-(int)d->k);
        break;
    case I_ADD_076: case I_SUB_078: {
        int t = RG(0);
        if (is_ac(t)) {
            if (d->op == I_ADD_076) dadd(c, t, acv(c, t), d->k, true);
            else dsub(c, t, acv(c, t), d->k, true);
        } else {
            int32_t a = (int16_t)reg16(c, t);
            set_reg16(c, t, asat(c, d->op == I_ADD_076 ? a + (int)d->k : a - (int)d->k));
        }
        break;
    }
    case I_MOV_079: set_reg16(c, RG(0), (uint16_t)(c->r.ac[ACS(0)] >> 16)); break;     /* MOV HI(ACx), TAx */
    case I_SFTS_080: case I_SFTS_081: {
        int t = RG(0);
        int sh = d->op == I_SFTS_081 ? 1 : -1;
        if (is_ac(t)) sfts(c, t, t, sh, false);
        else {
            int32_t v = (int16_t)reg16(c, t);
            set_reg16(c, t, sh > 0 ? asat(c, v * 2) : (uint16_t)(v >> 1));
        }
        break;
    }
    case I_MOV_082: set_reg16(c, RG(0), sp16(c)); break;
    case I_MOV_083: set_reg16(c, RG(0), ssp16(c)); break;
    case I_MOV_084: set_reg16(c, RG(0), cdp16(c)); break;
    case I_MOV_085: set_reg16(c, RG(0), c->r.brc0); break;
    case I_MOV_086: set_reg16(c, RG(0), c->r.brc1); break;
    case I_MOV_087: set_reg16(c, RG(0), c->r.rptc); break;
    case I_BCLR_088: case I_BSET_089: case I_BCLR_090: case I_BSET_091:
    case I_BCLR_092: case I_BSET_093: case I_BCLR_094: case I_BSET_095: {
        int idx = d->op - I_BCLR_088;
        st_bit(c, idx >> 1, d->k & 15, idx & 1);
        break;
    }
    case I_SFTL_106: case I_SFTL_107: {
        int t = RG(0);
        int sh = d->op == I_SFTL_106 ? 1 : -1;
        if (is_ac(t)) sftl(c, t, t, sh);
        else {                  /* 16-bit logical shift, CARRY = the shifted-out bit */
            uint16_t v = reg16(c, t);
            set_carry(c, sh > 0 ? (v >> 15) & 1 : v & 1);
            set_reg16(c, t, sh > 0 ? (uint16_t)(v << 1) : (uint16_t)(v >> 1));
        }
        break;
    }
    case I_POP_108: pop_into(c, RG(0), dpop(c)); break;
    case I_POP_109: {           /* POP dbl(ACx): ACx(31-16) = [SP], ACx(15-0) = [SP + 1]; guard bits kept */
        uint16_t hi = dpop(c), lo = dpop(c);
        c->r.ac[ACD(0)] = (c->r.ac[ACD(0)] & 0xFF00000000ull) | ((uint64_t)hi << 16) | lo;
        break;
    }
    case I_PSH_110: dpush(c, reg16(c, RG(0))); break;
    case I_PSH_111:
        dpush(c, (uint16_t)c->r.ac[ACS(0)]);
        dpush(c, (uint16_t)(c->r.ac[ACS(0)] >> 16));
        break;
    case I_POPBOTH_112: {       /* xdst(15-0) = [SP], xdst(31-16) = [SSP] ([MN] POPBOTH) */
        uint16_t s, dd;
        pop2(c, &s, &dd);
        if (XR(0) < 4) {        /* an accumulator keeps bits 39-32 */
            c->r.ac[XR(0)] = (c->r.ac[XR(0)] & 0xFF00000000ull) | ((uint64_t)s << 16) | dd;
        } else {                /* a 23-bit register takes the 7 LSBs of the system-stack word */
            xset(c, XR(0), ((uint32_t)(s & 0x7F) << 16) | dd);
        }
        break;
    }
    case I_PSHBOTH_113: {       /* [SP] = xsrc(15-0), [SSP] = xsrc(31-16) (23-bit registers: 7 bits) */
        uint32_t v = XR(0) < 4 ? (uint32_t)c->r.ac[XR(0)] : xget(c, XR(0));
        push2(c, (uint16_t)(v >> 16), (uint16_t)v);
        break;
    }
    case I_MOV_114: {           /* MOV TAx, HI(ACx) */
        int a = ACD(0);
        /* ACx = TAx sign extended per SXMD, << 16; overflow per M40 / SATD. ACx(15-0) = 0:
         * [MN] does not mention the low part but says "the 16 LSBs of the source register are
         * sign extended to 40 bits" (a 40-bit value is moved). TI-built code relies on it:
         * 0x329ac..0x329bf builds AC0 and AC2 with MOV TAx,HI(ACx), subtracts them in 40 bits
         * and keeps HI(AC2) (a borrow from stale low bits would change it); 0x340d0 normalizes
         * MOV T0,HI(AC0) with MANT::NEXP. Measured (c55x_status.md round 6): Icom's AMBE decoder
         * output tracks an independent decoder (mbelib) with envelope correlation 0.86 with the
         * low part cleared, 0.57 with it kept [C] */
        int64_t v = ext16(c, reg16(c, RG(0)), false) * 65536;
        if (!fits(v, m40(c))) {
            set_acov(c, a);
            if (c->r.st1 & ST1_SATD) { set_acraw(c, a, satv(v, m40(c))); break; }
        }
        set_acraw(c, a, v);
        break;
    }
    case I_MOV_115: set_sp16(c, reg16(c, RG(0))); break;
    case I_MOV_116: set_ssp16(c, reg16(c, RG(0))); break;
    case I_MOV_117: set_cdp16(c, reg16(c, RG(0))); break;
    case I_MOV_118: c->r.csr = reg16(c, RG(0)); break;
    case I_MOV_119: c->r.brc1 = reg16(c, RG(0)); c->r.brs1 = c->r.brc1; break;
    case I_MOV_120: c->r.brc0 = reg16(c, RG(0)); break;

    /* ---------------- accumulator arithmetic ---------------- */
    case I_ADD_121: {
        /* ADD[R]V [ACx,] ACy: ACy = rnd(ACy + |ACx|), computed in the MAC: ACx(32-16) times
         * 00001h or 1FFFFh by bit 32, the result in the low part of ACy; affects ACOVy only
         * ([MN] ADDV 5-54) */
        int64_t h = ac17(c, ACS(0));
        mac_store(c, ACD(0), acv(c, ACD(0)), mul(c, h, h < 0 ? -1 : 1), 0, d->rnd, false);
        break;
    }
    case I_SQA_122: case I_SQS_123: {   /* ACy = ACy +/- ACx(32-16)^2 [G: accumulates into ACy] */
        int64_t h = ac17(c, ACS(0));
        int64_t p = mul(c, h, h);
        mac_store(c, ACD(0), acv(c, ACD(0)), p, d->op == I_SQS_123, d->rnd, false);
        break;
    }
    case I_MPY_124: {           /* MPY[R] [ACx,] ACy: ACy = ACy(32-16) * ACx(32-16) */
        int64_t p = mul(c, ac17(c, ACD(0)), ac17(c, ACS(0)));
        mac_store(c, ACD(0), 0, p, 0, d->rnd, false);
        break;
    }
    case I_SQR_125: {
        int64_t h = ac17(c, ACS(0));
        mac_store(c, ACD(0), 0, mul(c, h, h), 0, d->rnd, false);
        break;
    }
    case I_ROUND_126:
        /* [MN] ROUND: overflow per M40 / SATD; C54CM = 1 keeps bits 15-0 */
        dstore_x(c, ACD(0), acv(c, ACS(0)), m40(c), true, false, (c->r.st1 & ST1_C54CM) != 0);
        break;
    case I_SAT_127:
        /* SAT[R] [ACx,] ACy: overflow checked at bit 31 and always saturated (regardless of SATD
         * and M40); C54CM = 1 keeps bits 15-0 of a rounded result ([MN] SAT 5-554) */
        dstore_x(c, ACD(0), acv(c, ACS(0)), false, d->rnd, true, (c->r.st1 & ST1_C54CM) != 0);
        break;
    case I_MAC_128: {           /* MAC[R] ACx, Tx, ACy[, ACy]: ACy = ACy + ACx(32-16) * Tx */
        int64_t p = mul(c, ac17(c, ACS(0)), ms16(c->r.t[TS(0)], false));
        mac_store(c, ACD(0), acv(c, ACD(0)), p, 0, d->rnd, false);
        break;
    }
    case I_MAS_129: {           /* MAS[R] Tx, [ACx,] ACy: ACy = ACy - ACx(32-16) * Tx */
        int64_t p = mul(c, ac17(c, ACS(0)), ms16(c->r.t[TS(0)], false));
        mac_store(c, ACD(0), acv(c, ACD(0)), p, 1, d->rnd, false);
        break;
    }
    case I_MPY_130: {           /* MPY[R] Tx, [ACx,] ACy: ACy = ACx(32-16) * Tx */
        int64_t p = mul(c, ac17(c, ACS(0)), ms16(c->r.t[TS(0)], false));
        mac_store(c, ACD(0), 0, p, 0, d->rnd, false);
        break;
    }
    case I_MAC_131: {           /* MAC[R] ACy, Tx, ACx, ACy: ACy = ACx + ACy(32-16) * Tx */
        int64_t p = mul(c, ac17(c, ACD(0)), ms16(c->r.t[TS(0)], false));
        mac_store(c, ACD(0), acv(c, ACS(0)), p, 0, d->rnd, false);
        break;
    }
    case I_ADD_132: dadd(c, ACD(0), acv(c, ACD(0)), shift_stage(c, acv(c, ACS(0)), tshift(c, TS(0)), ACD(0)), true); break;
    case I_SUB_133: dsub(c, ACD(0), acv(c, ACD(0)), shift_stage(c, acv(c, ACS(0)), tshift(c, TS(0)), ACD(0)), true); break;
    case I_SFTCC_134: {
        /* [MN] SFTCC ACx, TCx: if ACx(31) != ACx(30) or ACx == 0 -> TCx = 1 (normalized/0) else shift left 1 [G] */
        int a = ACD(0);
        uint64_t v = c->r.ac[a];
        if (v == 0) { set_tc(c, d->t, true); break; }
        bool b31 = (v >> 31) & 1, b30 = (v >> 30) & 1;
        if (b31 != b30) set_tc(c, d->t, true);
        else {                  /* bits 31-0 shifted, guard bits kept [G: not described] */
            set_tc(c, d->t, false);
            c->r.ac[a] = (v & 0xFF00000000ull) | ((v << 1) & 0xFFFFFFFFull);
        }
        break;
    }
    case I_SFTL_135: sftl(c, ACD(0), ACS(0), tshift(c, TS(0))); break;
    /* "a destination accumulator overflow is reported when such saturation occurs" */
    case I_SFTS_136: sfts(c, ACD(0), ACS(0), tcount(c, c->r.t[TS(0)], ACD(0)), false); break;
    case I_SFTSC_137: sfts(c, ACD(0), ACS(0), tcount(c, c->r.t[TS(0)], ACD(0)), true); break;
    case I_SWAP_138: {
        uint32_t k = d->k & 0x3F;
#define SW16(a, b) do { uint16_t _t = (a); (a) = (b); (b) = _t; } while (0)
        switch (k) {
        case 0x00: { uint64_t t = c->r.ac[0]; c->r.ac[0] = c->r.ac[2]; c->r.ac[2] = t; break; }
        case 0x01: { uint64_t t = c->r.ac[1]; c->r.ac[1] = c->r.ac[3]; c->r.ac[3] = t; break; }
        case 0x04: SW16(c->r.t[0], c->r.t[2]); break;
        case 0x05: SW16(c->r.t[1], c->r.t[3]); break;
        case 0x08: { uint16_t a0 = ar16(c, 0); set_ar16(c, 0, ar16(c, 2)); set_ar16(c, 2, a0); break; }
        case 0x09: { uint16_t a1 = ar16(c, 1); set_ar16(c, 1, ar16(c, 3)); set_ar16(c, 3, a1); break; }
        case 0x0C: { uint16_t a = ar16(c, 4); set_ar16(c, 4, c->r.t[0]); c->r.t[0] = a; break; }
        case 0x0D: { uint16_t a = ar16(c, 5); set_ar16(c, 5, c->r.t[1]); c->r.t[1] = a; break; }
        case 0x0E: { uint16_t a = ar16(c, 6); set_ar16(c, 6, c->r.t[2]); c->r.t[2] = a; break; }
        case 0x0F: { uint16_t a = ar16(c, 7); set_ar16(c, 7, c->r.t[3]); c->r.t[3] = a; break; }
        case 0x10: { uint64_t t = c->r.ac[0]; c->r.ac[0] = c->r.ac[2]; c->r.ac[2] = t;
                     t = c->r.ac[1]; c->r.ac[1] = c->r.ac[3]; c->r.ac[3] = t; break; }
        case 0x14: SW16(c->r.t[0], c->r.t[2]); SW16(c->r.t[1], c->r.t[3]); break;
        case 0x18: { uint16_t a0 = ar16(c, 0), a1 = ar16(c, 1);
                     set_ar16(c, 0, ar16(c, 2)); set_ar16(c, 2, a0); set_ar16(c, 1, ar16(c, 3)); set_ar16(c, 3, a1); break; }
        case 0x1C: { uint16_t a4 = ar16(c, 4), a5 = ar16(c, 5);
                     set_ar16(c, 4, c->r.t[0]); c->r.t[0] = a4; set_ar16(c, 5, c->r.t[1]); c->r.t[1] = a5; break; }
        case 0x1E: { uint16_t a6 = ar16(c, 6), a7 = ar16(c, 7);
                     set_ar16(c, 6, c->r.t[2]); c->r.t[2] = a6; set_ar16(c, 7, c->r.t[3]); c->r.t[3] = a7; break; }
        case 0x2C: { for (int i = 0; i < 4; i++) { uint16_t a = ar16(c, 4 + i); set_ar16(c, 4 + i, c->r.t[i]); c->r.t[i] = a; } break; }
        case 0x38: { uint16_t a0 = ar16(c, 0); set_ar16(c, 0, ar16(c, 1)); set_ar16(c, 1, a0); break; }
        default: break;
        }
#undef SW16
        break;
    }

    /* ---------------- immediates into accumulators ---------------- */
    /* K16 sign extended per SXMD, then the intermediary signed shift ([MN] ADD K16 << #SHFT) */
    case I_ADD_147: dadd(c, ACD(0), acv(c, ACS(0)), shift_stage(c, EXTK(d->K), d->shft, ACD(0)), true); break;
    case I_SUB_148: dsub(c, ACD(0), acv(c, ACS(0)), shift_stage(c, EXTK(d->K), d->shft, ACD(0)), true); break;
    case I_MOV_152:             /* "Affects none": no overflow handling */
        set_acraw(c, ACD(0), (int64_t)sshift(EXTK(d->K), d->shft, m40(c) || (c->r.st1 & ST1_C54CM), sxmd(c)));
        break;
    case I_BFXTR_153: case I_BFXPA_154: {
        /* BFXTR k16, ACx, dst: extract the ACx bits selected by k16 and pack them to the LSBs;
         * BFXPA: expand ACx LSBs to the positions of k16's 1 bits ([MN]) */
        uint16_t m = (uint16_t)d->k, v = (uint16_t)c->r.ac[ACS(0)], r = 0;
        if (d->op == I_BFXTR_153) {
            int o = 0;
            for (int b = 0; b < 16; b++) if (m & (1u << b)) { r |= ((v >> b) & 1) << o; o++; }
        } else {
            int o = 0;
            for (int b = 0; b < 16; b++) if (m & (1u << b)) { r |= ((v >> o) & 1) << b; o++; }
        }
        set_dst16(c, RG(0), r);
        if (is_ac(RG(0))) c->r.ac[RG(0)] = r;
        break;
    }
    case I_MOV_155: set_dst16(c, RG(0), (uint16_t)d->K); break;
    case I_ADD_168: dadd(c, ACD(0), acv(c, ACS(0)), shift_stage(c, EXTK(d->K), 16, ACD(0)), true); break;
    case I_SUB_169: dsub(c, ACD(0), acv(c, ACS(0)), shift_stage(c, EXTK(d->K), 16, ACD(0)), true); break;
    case I_MOV_173: dstore(c, ACD(0), EXTK(d->K) * 65536, m40(c), false); break;   /* overflow per M40 / SATD */
    case I_ADD_175: case I_SUB_176: {
        int s = RG(1), t = RG(0);
        if (is_ac(t)) {
            /* 40-bit D-unit operation, "K16 is sign extended to 40 bits according to SXMD" */
            if (d->op == I_ADD_175) dadd(c, t, dsrc(c, s), EXTK(d->K), true);
            else dsub(c, t, dsrc(c, s), EXTK(d->K), true);
        } else {
            int32_t a = (int16_t)reg16(c, s);
            set_reg16(c, t, asat(c, d->op == I_ADD_175 ? a + d->K : a - d->K));
        }
        break;
    }

#include "c55x_exec_b.inc"
    }
}
