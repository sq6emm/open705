/* C55x instruction semantics, part 2: dual / single memory operand rows (Table 6-1 rows
 * 180..439). Included inside exec_one()'s switch (c55x_exec.inc). */

    /* ---------------- dual memory moves ---------------- */
    case I_MOV_180: {           /* MOV dbl(Xmem), dbl(Ymem) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 1), ya = xy_ea(c, d, d->yar, d->ymod, 1);
        lwrite(c, ya, lread(c, xa));
        break;
    }
    case I_MOV_181: {           /* MOV Xmem, Ymem */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        dwrite(c, ya, dread(c, xa));
        break;
    }
    case I_MOV_182: {           /* MOV ACx, Xmem, Ymem: Xmem = ACx(15-0), Ymem = ACx(31-16) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        dwrite(c, xa, (uint16_t)c->r.ac[ACS(0)]);
        dwrite(c, ya, (uint16_t)(c->r.ac[ACS(0)] >> 16));
        break;
    }
    case I_ADD_183: case I_SUB_184: case I_MOV_185: {
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xw = dread(c, xa), yw = dread(c, ya);
        if (d->op == I_MOV_185) {
            /* ACx = Ymem << 16 | Xmem: HI = Ymem sign extended to 24 bits per SXMD, "overflow
             * detection is performed at bit 31" (only with SXMD = 0), SATD (not C54CM) -> 7FFFh */
            int64_t hi = ext16(c, yw, false);
            if (hi > 32767) {
                set_acov(c, ACD(0));
                if ((c->r.st1 & ST1_SATD) && !(c->r.st1 & ST1_C54CM)) hi = 0x7FFF;
            }
            set_acraw(c, ACD(0), hi * 65536 + xw);
            break;
        }
        /* ACx = (Xmem << 16) +/- (Ymem << 16): both through the intermediary shift */
        __int128 xv = shift_stage(c, ext16(c, xw, false), 16, ACD(0));
        __int128 yv = shift_stage(c, ext16(c, yw, false), 16, ACD(0));
        if (d->op == I_ADD_183) dadd(c, ACD(0), xv, yv, true);
        else dsub(c, ACD(0), xv, yv, true);
        break;
    }

    /* ---------------- dual MAC (Xmem, Ymem, Cmem) ---------------- */
    case I_MPY_186: dual_mac(c, d, 0, 0, false); break;
    case I_MAC_187: dual_mac(c, d, 1, 0, false); break;
    case I_MAS_188: dual_mac(c, d, 2, 0, false); break;
    case I_AMAR_189: dual_mac(c, d, -1, 0, false); break;
    case I_MAC_190: dual_mac(c, d, 1, 1, false); break;
    case I_MAS_191: dual_mac(c, d, 2, 1, false); break;
    case I_MAC_192: dual_mac(c, d, 3, 1, false); break;
    case I_AMAR_193: dual_mac(c, d, -1, 1, false); break;
    case I_MAS_194: dual_mac(c, d, 2, 3, false); break;
    case I_AMAR_195: dual_mac(c, d, -1, 3, false); break;
    case I_MPY_196: dual_mac(c, d, 0, 3, false); break;
    case I_MAC_197: dual_mac(c, d, 3, 3, false); break;
    case I_AMAR_198: dual_mac(c, d, -1, 2, false); break;
    case I_MAS_199: dual_mac(c, d, 2, 2, false); break;
    case I_AMAR_200:
        (void)xy_ea(c, d, d->xar, d->xmod, 0); (void)xy_ea(c, d, d->yar, d->ymod, 0); (void)cmem_ea(c, d, 0);
        break;
    case I_FIRSADD_201: case I_FIRSSUB_202: {
        /* FIRSADD Xmem, Ymem, Cmem, ACx, ACy: ACy = ACy + ACx(32-16) * Cmem ::
         * ACx = (Xmem << 16) +/- (Ymem << 16) ([MN] FIRSADD) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint32_t ca = cmem_ea(c, d, 0);
        int ax = ACD(0), ay = ACD(1);
        int64_t p = mul(c, ac17(c, ax), ms16(dread(c, ca), false));
        int64_t yacc = acv(c, ay);
        uint16_t xw = dread(c, xa), yw = dread(c, ya);
        mac_store(c, ay, yacc, p, 0, false, false);    /* no rounding ([MN] FIRSADD) */
        __int128 xv = shift_stage(c, ext16(c, xw, false), 16, ax), yv = shift_stage(c, ext16(c, yw, false), 16, ax);
        if (d->op == I_FIRSADD_201) dadd(c, ax, xv, yv, true); else dsub(c, ax, xv, yv, true);
        break;
    }
    case I_MPYM_203: case I_MACM_204: case I_MACM_205: case I_MASM_206: {
        /* MPYM/MACM/MASM[R][40] [T3 = ][uns(]Xmem[)], [uns(]Ymem[)], [ACx,] ACy */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xv = dread(c, xa), yv = dread(c, ya);
        int64_t p = mul(c, mx16(c, xv, d->u[0]), mx16(c, yv, d->u[1]));
        int src = d->nacs ? ACS(0) : ACD(0);
        int64_t acc = d->op == I_MPYM_203 ? 0 : d->op == I_MACM_205 ? acv(c, src) >> 16 : acv(c, src);
        mac_store(c, ACD(0), acc, p, d->op == I_MASM_206, d->rnd, d->g);
        /* [T3 = ] is written after the operands are read (Tx = T3 uses the old T3) [G] */
        if (d->U) c->r.t[3] = xv;
        break;
    }
    case I_MASM_207: case I_MACM_208: {
        /* MASM/MACM[R] [T3 = ]Xmem, Tx, ACx :: MOV Ymem << #16, ACy */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xv = dread(c, xa), yv = dread(c, ya);
        uint16_t tv = c->r.t[TS(0)];
        int64_t p = mul(c, ms16(xv, false), ms16(tv, false));
        mac_store(c, ACD(0), acv(c, ACD(0)), p, d->op == I_MASM_207, d->rnd, false);
        dstore(c, ACD(1), ext16(c, yv, false) * 65536, m40(c), false);   /* as MOV Smem << #16, ACx */
        if (d->U) c->r.t[3] = xv;
        break;
    }
    case I_LMS_209: {
        /* LMS Xmem, Ymem, ACx, ACy: ACy = ACy + Xmem * Ymem :: ACx = rnd(ACx + (Xmem << 16)) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xv = dread(c, xa), yv = dread(c, ya);
        int ax = ACD(0), ay = ACD(1);
        int64_t p = mul(c, ms16(xv, false), ms16(yv, false));
        int64_t ox = acv(c, ax);
        mac_store(c, ay, acv(c, ay), p, 0, false, false);
        /* ACx = round(ACx + (Xmem << #16)): intermediary shift, CARRY, always rounded; C54CM = 1
         * keeps bits 15-0 */
        __int128 b = shift_stage(c, ext16(c, xv, false), 16, ax);
        bool w = m40(c);
        uint64_t mk = w ? M40B : 0xFFFFFFFFull;
        set_carry(c, ((((uint64_t)ox & mk) + ((uint64_t)b & mk)) >> (w ? 40 : 32)) & 1);
        dstore_x(c, ax, (int64_t)(ox + b), w, true, false, (c->r.st1 & ST1_C54CM) != 0);
        break;
    }
    case I_LMSF_215: {
        /* LMSF Xmem, Ymem, ACx, ACy [G]: ACy = ACy + Xmem * Ymem :: ACx = ACx + (Xmem << 16) (no rnd) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xv = dread(c, xa), yv = dread(c, ya);
        int ax = ACS(0), ay = ACD(0);
        int64_t p = mul(c, ms16(xv, false), ms16(yv, false));
        int64_t ox = acv(c, ax);
        mac_store(c, ay, acv(c, ay), p, 0, false, false);
        mac_store(c, ax, ox, ext16(c, xv, false) * 65536, 0, false, false);
        break;
    }
    case I_SQDST_210: case I_ABDST_211: {
        /* SQDST: ACy = ACy + ACx(32-16)^2 :: ACx = (Xmem << 16) - (Ymem << 16);
         * ABDST: ACy = ACy + |ACx(32-16)| :: ACx = (Xmem << 16) - (Ymem << 16) */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        int ax = ACD(0), ay = ACD(1);
        int64_t yacc = acv(c, ay);
        uint16_t xw = dread(c, xa), yw = dread(c, ya);
        if (d->op == I_SQDST_210) {
            mac_store(c, ay, yacc, mul(c, ac17(c, ax), ac17(c, ax)), 0, false, false);
        } else {
            int64_t av = ac17(c, ax);
            dadd(c, ay, yacc, (av < 0 ? -av : av) * 65536, true);
        }
        __int128 xv = shift_stage(c, ext16(c, xw, false), 16, ax), yv = shift_stage(c, ext16(c, yw, false), 16, ax);
        dsub(c, ax, xv, yv, true);
        break;
    }
    case I_MPYM_212: case I_MACM_213: case I_MASM_214: {
        /* MPYM/MACM/MASM[R] [T3 = ]Xmem, Tx, ACy :: MOV HI(ACx << T2), Ymem */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xv = dread(c, xa);
        uint16_t st = store_val(c, ACS(0), tshift(c, 2), true, false, false, false, false);
        int64_t p = mul(c, ms16(xv, false), ms16(c->r.t[TS(0)], false));
        int64_t acc = d->op == I_MPYM_212 ? 0 : acv(c, ACD(0));
        mac_store(c, ACD(0), acc, p, d->op == I_MASM_214, d->rnd, false);
        dwrite(c, ya, st);
        if (d->U) c->r.t[3] = xv;
        break;
    }
    case I_ADD_216: case I_SUB_217: case I_MOV_218: {
        /* ADD/SUB Xmem << #16, ACx, ACy :: MOV HI(ACy << T2), Ymem ; MOV Xmem << #16, ACy :: MOV HI(ACx << T2), Ymem */
        uint32_t xa = xy_ea(c, d, d->xar, d->xmod, 0), ya = xy_ea(c, d, d->yar, d->ymod, 0);
        uint16_t xw = dread(c, xa);
        int store_ac = d->op == I_MOV_218 ? ACS(0) : ACD(0);
        uint16_t st = store_val(c, store_ac, tshift(c, 2), true, false, false, false, false);
        if (d->op == I_MOV_218) dstore(c, ACD(0), ext16(c, xw, false) * 65536, m40(c), false);
        else {
            __int128 xv = shift_stage(c, ext16(c, xw, false), 16, ACD(0));
            if (d->op == I_ADD_216) dadd(c, ACD(0), acv(c, ACS(0)), xv, true);
            else dsub(c, ACD(0), xv, acv(c, ACS(0)), true);
        }
        dwrite(c, ya, st);
        break;
    }
    case I_MOV_219:             /* MOV xsrc, xdst */
        if (XR(0) < 4 && XR(1) < 4) dstore(c, XR(1), acv(c, XR(0)), m40(c), false);   /* "assembled as MOV src, dst" */
        else if (XR(1) < 4) c->r.ac[XR(1)] = xget(c, XR(0));    /* "upper bits of ACx are filled with 0" */
        else xset(c, XR(1), xget(c, XR(0)));                    /* ACx: the lower 23 bits */
        break;

    /* ---------------- CPU 3.x dual MAC with HI/LO(Cmem) ---------------- */
    case I_MPY_221: dual_mac(c, d, 0, 0, true); break;
    case I_MPY_222: dual_mac(c, d, 1, 0, true); break;
    case I_MPY_223: dual_mac(c, d, 2, 0, true); break;
    case I_MAC_225: dual_mac(c, d, 1, 1, true); break;
    case I_MAC_226: dual_mac(c, d, 2, 1, true); break;
    case I_MAC_227: dual_mac(c, d, 3, 1, true); break;
    case I_MAC_228: dual_mac(c, d, 3, 3, true); break;
    case I_MAC_229: dual_mac(c, d, 2, 3, true); break;
    case I_MAC_230: dual_mac(c, d, 0, 3, true); break;
    case I_MAS_234: dual_mac(c, d, 2, 2, true); break;

    /* ---------------- single memory operand: loads ---------------- */
    case I_MOV_246: {           /* MOV Smem, dst */
        uint16_t v = smem_rd(c, d);
        set_dst16(c, RG(0), v);
        break;
    }
    case I_MOV_247: dstore(c, ACD(0), ext16(c, smem_rd(c, d), false) * 65536, m40(c), false); break;   /* overflow per M40 / SATD */
    case I_AMAR_248: (void)smem_ea(c, d, 0); break;
    case I_PSH_249: { uint16_t v = smem_rd(c, d); dpush(c, v); break; }
    case I_DELAY_250: {         /* DELAY Smem: Smem+1 = Smem */
        EA e = smem_ea(c, d, 0);
        uint16_t v = ea_read(c, e);
        EA e2 = e; e2.a = e.io ? (uint16_t)(e.a + 1) : (e.a + 1) & 0x7FFFFF;
        ea_write(c, e2, v);
        break;
    }
    case I_PSH_251: {           /* PSH dbl(Lmem): LSW pushed first, MSW on top [G] */
        EA e = smem_ea(c, d, 1);
        uint32_t v = lread(c, e.a);
        dpush(c, (uint16_t)v);
        dpush(c, (uint16_t)(v >> 16));
        break;
    }
    case I_POP_252: {           /* MSW = [SP], LSW = [SP + 1] */
        EA e = smem_ea(c, d, 1);
        uint16_t hi = dpop(c), lo = dpop(c);
        lwrite(c, e.a, ((uint32_t)hi << 16) | lo);
        break;
    }
    case I_POP_253: {           /* the Smem address is generated before SP moves (SP direct with CPL = 1) */
        EA e = smem_ea(c, d, 0);
        ea_write(c, e, dpop(c));
        break;
    }
    case I_MOV_254: smem_wr(c, d, (uint16_t)(c->r.ac[ACS(0)] >> 16)); break;     /* MOV HI(ACx), Smem */
    case I_MOV_255: {           /* MOV src, Smem */
        /* the address (and its pointer modification) first, then the source: [CPU] Table 1-4
         * "MOV *ARx+, AC0: ARx is read and updated in the AD phase", "MOV ARx, ACx: ARx ... is
         * read in the X phase", so MOV AR0, *(AR0+T1) stores the modified AR0 (checker: the
         * open "pointer update vs register read" rows 255 / 336, round 7) */
        EA e = smem_ea(c, d, 0);
        ea_write(c, e, reg16(c, RG(0)));
        break;
    }

    /* ---------------- single memory: multiply ---------------- */
    case I_MPY_256: case I_MAC_257: case I_MAS_258: {   /* MPY/MAC/MAS[R] Smem, uns(Cmem), ACx */
        uint16_t sv = smem_rd(c, d);
        uint16_t cv = dread(c, cmem_ea(c, d, 0));
        int64_t p = mul(c, ms16(sv, false), ms16(cv, true));
        int64_t acc = d->op == I_MPY_256 ? 0 : acv(c, ACD(0));
        mac_store(c, ACD(0), acc, p, d->op == I_MAS_258, d->rnd, false);
        break;
    }
    case I_MACM_259: {          /* MACM[R]Z [T3 = ]Smem, Cmem, ACx :: DELAY Smem */
        EA e = smem_ea(c, d, 0);
        uint16_t sv = ea_read(c, e);
        uint16_t cv = dread(c, cmem_ea(c, d, 0));
        mac_store(c, ACD(0), acv(c, ACD(0)), mul(c, ms16(sv, false), ms16(cv, false)), 0, d->rnd, false);
        EA e2 = e; e2.a = (e.a + 1) & 0x7FFFFF;
        ea_write(c, e2, sv);
        if (d->U) c->r.t[3] = sv;
        break;
    }
    case I_MPYM_260: case I_MACM_261: case I_MASM_262: {    /* [T3 = ]Smem, Cmem, ACx */
        uint16_t sv = smem_rd(c, d);
        uint16_t cv = dread(c, cmem_ea(c, d, 0));
        int64_t acc = d->op == I_MPYM_260 ? 0 : acv(c, ACD(0));
        mac_store(c, ACD(0), acc, mul(c, ms16(sv, false), ms16(cv, false)), d->op == I_MASM_262, d->rnd, false);
        if (d->U) c->r.t[3] = sv;
        break;
    }
    case I_MACM_263: case I_MASM_264: case I_SQAM_265: case I_SQSM_266: case I_MPYM_267: case I_SQRM_268: {
        /* MACM/MASM [T3=]Smem, [ACx,] ACy: ACy = ACy +/- Smem * ACx(32-16);
         * SQAM/SQSM: ACy = ACx +/- Smem^2; MPYM: ACy = Smem * ACx(32-16); SQRM: ACx = Smem^2 */
        uint16_t sv = smem_rd(c, d);
        int src = d->nacs ? ACS(0) : ACD(0);
        int64_t p;
        int64_t acc = 0;
        int sub = 0;
        switch (d->op) {
        case I_MACM_263: p = mul(c, ms16(sv, false), ac17(c, src)); acc = acv(c, ACD(0)); break;
        case I_MASM_264: p = mul(c, ms16(sv, false), ac17(c, src)); acc = acv(c, ACD(0)); sub = 1; break;
        case I_SQAM_265: p = mul(c, ms16(sv, false), ms16(sv, false)); acc = acv(c, src); break;
        case I_SQSM_266: p = mul(c, ms16(sv, false), ms16(sv, false)); acc = acv(c, src); sub = 1; break;
        case I_MPYM_267: p = mul(c, ms16(sv, false), ac17(c, src)); break;
        default: p = mul(c, ms16(sv, false), ms16(sv, false)); break;
        }
        mac_store(c, ACD(0), acc, p, sub, d->rnd, false);
        if (d->U) c->r.t[3] = sv;
        break;
    }
    case I_MPYM_269: {          /* MPYM[R][U] [T3 = ]Smem, Tx, ACx */
        uint16_t sv = smem_rd(c, d);
        /* U: an unsigned x unsigned multiply (both operands zero extended to 17 bits) and "the
         * 32-bit result is zero extended to 40 bits" ([MN] MPYM [9]). The description says the
         * operands are sign extended, but the instruction summary formula is
         * "ACx = rnd(uns(Tx * Smem))" and the example "MPYMU *AR3, T0, AC0 ... stored as an
         * unsigned result". TI-built code needs unsigned operands: Icom's 32 x 16 multiply
         * helper 0xaa0a (PSH AC1 || MOV AC0,T0; MPYM *SP, AC0, AC0 = lo x sign(c);
         * MAC AC1, T0, AC0, AC1 = hi x c + correction; MPYMU *SP, T0, AC0; ADD AC1 << #16,
         * AC0) is exact only with lo and c both unsigned in MPYMU (the -lo correction of the
         * first MPYM cancels the extra lo << 16 of an unsigned negative c). With signed operands
         * every low half with bit 15 set came out wrong: the DV TX mic filters (0x14b16)
         * produced an asymmetric, then unstable signal and the AMBE encoder saw noise [C] */
        int64_t p = mul(c, ms16(sv, d->u[0] != 0), ms16(c->r.t[TS(0)], d->u[0] != 0));
        if (d->u[0]) p = (int64_t)((uint64_t)p & 0xFFFFFFFFull);
        mac_store(c, ACD(0), 0, p, 0, d->rnd, false);
        if (d->U) c->r.t[3] = sv;
        break;
    }
    case I_MACM_270: case I_MASM_271: {     /* MACM/MASM[R] [T3=]Smem, Tx, [ACx,] ACy */
        uint16_t sv = smem_rd(c, d);
        mac_store(c, ACD(0), acv(c, ACS(0)), mul(c, ms16(sv, false), ms16(c->r.t[TS(0)], false)),
                  d->op == I_MASM_271, d->rnd, false);
        if (d->U) c->r.t[3] = sv;
        break;
    }

    /* ---------------- single memory: ALU ---------------- */
    case I_ADD_272: case I_SUB_273: case I_SUB_274: {
        uint16_t sv = smem_rd(c, d);
        int s = RG(1), t = RG(0);
        if (is_ac(t)) {
            int64_t m = ext16(c, sv, false), r = dsrc(c, s);
            if (d->op == I_ADD_272) dadd(c, t, r, m, true);
            else if (d->op == I_SUB_273) dsub(c, t, r, m, true);    /* dst = src - Smem */
            else dsub(c, t, m, r, true);                            /* dst = Smem - src */
        } else {
            int32_t m = (int16_t)sv, r = (int16_t)reg16(c, s);
            int32_t v = d->op == I_ADD_272 ? r + m : d->op == I_SUB_273 ? r - m : m - r;
            set_reg16(c, t, asat(c, v));
        }
        break;
    }
    case I_AND_275: case I_OR_276: case I_XOR_277: {
        uint16_t sv = smem_rd(c, d);
        int s = RG(1), t = RG(0);
        if (is_ac(t)) {
            uint64_t v = is_ac(s) ? c->r.ac[s] : reg16(c, s);
            c->r.ac[t] = (d->op == I_AND_275 ? (v & sv) : d->op == I_OR_276 ? (v | sv) : (v ^ sv)) & M40B;
        } else {
            uint16_t v = reg16(c, s);
            set_reg16(c, t, (uint16_t)(d->op == I_AND_275 ? (v & sv) : d->op == I_OR_276 ? (v | sv) : (v ^ sv)));
        }
        break;
    }
    case I_BTST_278: case I_BTST_279: {
        uint16_t sv = smem_rd(c, d);
        set_tc(c, d->op == I_BTST_279, (sv >> (d->k & 15)) & 1);
        break;
    }
    case I_MOV_280: { uint16_t v = smem_rd(c, d); c->r.xdp = (c->r.xdp & 0x7F0000) | v; break; }
    case I_MOV_281: set_cdp16(c, smem_rd(c, d)); break;
    case I_MOV_282: case I_MOV_283: case I_MOV_284: case I_MOV_285: case I_MOV_286:
        c->r.bsa[d->op - I_MOV_282] = smem_rd(c, d); break;
    case I_MOV_287: set_sp16(c, smem_rd(c, d)); break;
    case I_MOV_288: set_ssp16(c, smem_rd(c, d)); break;
    case I_MOV_289: c->r.bk03 = smem_rd(c, d); break;
    case I_MOV_290: c->r.bk47 = smem_rd(c, d); break;
    case I_MOV_291: c->r.bkc = smem_rd(c, d); break;
    case I_MOV_292: { uint16_t v = smem_rd(c, d); c->r.xdp = ((uint32_t)(v & 0x7F) << 16) | (c->r.xdp & 0xFFFF); break; }
    case I_MOV_293: c->r.pdp = smem_rd(c, d) & 0x1FF; break;
    case I_MOV_294: c->r.csr = smem_rd(c, d); break;
    case I_MOV_295: c->r.brc0 = smem_rd(c, d); break;
    case I_MOV_296: c->r.brc1 = smem_rd(c, d); c->r.brs1 = c->r.brc1; break;
    case I_MOV_297: c->r.trn0 = smem_rd(c, d); break;
    case I_MOV_298: c->r.trn1 = smem_rd(c, d); break;
    case I_ADD_299: case I_SUB_300: {       /* ADD/SUB Smem << Tx, [ACx,] ACy */
        __int128 m = shift_stage(c, ext16(c, smem_rd(c, d), false), tshift(c, TS(0)), ACD(0));
        if (d->op == I_ADD_299) dadd(c, ACD(0), acv(c, ACS(0)), m, true);
        else dsub(c, ACD(0), acv(c, ACS(0)), m, true);
        break;
    }
    case I_ADDSUB2CC_301: {
        /* ADDSUB2CC Smem, ACx, Tx, TC1, TC2, ACy ([MN]): TC2=1 -> ACy = ACx;
         * else TC1 = 1: ACy = ACx + (Smem << Tx), TC1 = 0: ACy = ACx - (Smem << Tx) [G] */
        /* TC2 = 1: shift 16, else by Tx; TC1 = 1 adds, TC1 = 0 subtracts ([MN] ADDSUB2CC) */
        int64_t sv = ext16(c, smem_rd(c, d), false);
        __int128 m = shift_stage(c, sv, get_tc(c, 1) ? 16 : tshift(c, TS(0)), ACD(0));
        if (get_tc(c, 0)) dadd(c, ACD(0), acv(c, ACS(0)), m, true);
        else dsub(c, ACD(0), acv(c, ACS(0)), m, true);
        break;
    }
    case I_MOV_302:             /* MOV [rnd(]Smem << Tx[)], ACx */
        load_shifted(c, ACD(0), ext16(c, smem_rd(c, d), false), tshift(c, TS(0)), d->rnd);
        break;
    case I_ADDSUBCC_303: case I_ADDSUBCC_304: case I_ADDSUBCC_305: {
        /* ADDSUBCC Smem, ACx, TCx, ACy: TCx = 1 -> ACy = ACx + (Smem << 16) else ACx - (Smem << 16);
         * the TC1,TC2 form: TC2 = 1 -> ACy = ACx ([MN]) */
        int64_t sv = ext16(c, smem_rd(c, d), false);
        if (d->op == I_ADDSUBCC_305 && get_tc(c, 1)) {     /* "ACy = ACx": 40-bit move, overflow per M40 */
            dstore(c, ACD(0), acv(c, ACS(0)), m40(c), false);
            break;
        }
        __int128 m = shift_stage(c, sv, 16, ACD(0));
        bool tc = get_tc(c, d->op == I_ADDSUBCC_304);
        if (tc) dadd(c, ACD(0), acv(c, ACS(0)), m, true); else dsub(c, ACD(0), acv(c, ACS(0)), m, true);
        break;
    }
    case I_SUBC_306: {
        /* SUBC Smem, [ACx,] ACy ([MN]): if ACx - (Smem << 15) >= 0: ACy = (that << 1) + 1 else ACy = ACx << 1 */
        /* overflow and CARRY always at bit 31, no saturation; the test is the sign (bit 39) of
         * the 40-bit difference [G: overflow detected on the shifted value, example 5-632] */
        int64_t m = ext16(c, smem_rd(c, d), false) * 32768;
        int64_t a = acv(c, ACS(0));
        int64_t diff = a - m;
        set_carry(c, ((uint64_t)a & 0xFFFFFFFFull) >= ((uint64_t)m & 0xFFFFFFFFull));
        int64_t v = !(((uint64_t)diff >> 39) & 1) ? diff * 2 + 1 : a * 2;
        if (!fits(v, false)) set_acov(c, ACD(0));
        set_acraw(c, ACD(0), v);
        break;
    }
    case I_ADD_307: case I_SUB_308: {   /* ADD/SUB Smem << #16, [ACx,] ACy: CARRY only set / only cleared */
        __int128 m = shift_stage(c, ext16(c, smem_rd(c, d), false), 16, ACD(0));
        bool cy = carry(c);
        if (d->op == I_ADD_307) { dadd(c, ACD(0), acv(c, ACS(0)), m, true); if (cy) set_carry(c, true); }
        else { dsub(c, ACD(0), acv(c, ACS(0)), m, true); if (!cy) set_carry(c, false); }
        break;
    }
    case I_SUB_309: {           /* SUB ACx, Smem << #16, ACy: ACy = (Smem << 16) - ACx */
        __int128 m = shift_stage(c, ext16(c, smem_rd(c, d), false), 16, ACD(0));
        dsub(c, ACD(0), m, acv(c, ACS(0)), true);
        break;
    }
    case I_ADDSUB_310: case I_SUBADD_311: {
        /* dual 16-bit: ADDSUB Tx, Smem, ACx: HI(ACx) = Smem + Tx :: LO(ACx) = Smem - Tx ([MN]) */
        uint16_t sw = smem_rd(c, d), tw = c->r.t[TS(0)];
        int64_t sh = ext16(c, sw, false), th = ext16(c, tw, false);
        bool add = d->op == I_ADDSUB_310;
        int64_t hi = add ? sh + th : sh - th;
        int64_t lo = add ? (int16_t)sw - (int16_t)tw : (int16_t)sw + (int16_t)tw;
        bool hc = add ? ((((uint64_t)sh & 0xFFFF) + ((uint64_t)th & 0xFFFF)) >> 16) != 0
                      : ((uint64_t)sh & 0xFFFF) >= ((uint64_t)th & 0xFFFF);
        dual16_store(c, ACD(0), hi, lo, hc);
        break;
    }
    case I_MOV_312: case I_MOV_313: {   /* MOV [uns(]high/low_byte(Smem)[)], dst */
        uint16_t sv = smem_rd(c, d);
        uint8_t b = d->op == I_MOV_312 ? (uint8_t)(sv >> 8) : (uint8_t)sv;
        int t = RG(0);
        if (is_ac(t)) set_acraw(c, t, (d->u[0] || !sxmd(c)) ? (int64_t)b : (int64_t)(int8_t)b);
        else set_reg16(c, t, (uint16_t)(d->u[0] ? b : (int16_t)(int8_t)b));
        break;
    }
    case I_MOV_314: set_acraw(c, ACD(0), ext16(c, smem_rd(c, d), d->u[0])); break;
    case I_ADD_315: case I_SUB_316: case I_ADD_317: case I_SUB_318: {
        int64_t m = ext16(c, smem_rd(c, d), d->u[0]);
        int64_t cin = (d->op == I_ADD_315) ? carry(c) : (d->op == I_SUB_316) ? !carry(c) : 0;
        if (d->op == I_ADD_315 || d->op == I_ADD_317) dadd(c, ACD(0), acv(c, ACS(0)), m + cin, true);
        else dsub(c, ACD(0), acv(c, ACS(0)), m + cin, true);
        break;
    }
    case I_BTST_319: {          /* BTST src, Smem, TCx: bit number = src(3-0) */
        uint16_t sv = smem_rd(c, d);
        set_tc(c, d->t, (sv >> (reg16(c, RG(0)) & 15)) & 1);
        break;
    }
    case I_MOV_320: case I_MOV_321: {   /* MOV low/high_byte(Smem) << #SHIFTW, ACx */
        uint16_t sv = smem_rd(c, d);
        int8_t b = d->op == I_MOV_320 ? (int8_t)sv : (int8_t)(sv >> 8);
        int64_t v = sxmd(c) ? (int64_t)b : (int64_t)(uint8_t)b;
        load_shifted(c, ACD(0), v, d->shiftw, false);
        break;
    }
    case I_BTSTSET_322: case I_BTSTSET_323: case I_BTSTCLR_324: case I_BTSTCLR_325:
    case I_BTSTNOT_326: case I_BTSTNOT_327: {
        EA e = smem_ea(c, d, 0);
        uint16_t v = ea_read(c, e), m = (uint16_t)(1u << (d->k & 15));
        int idx = d->op - I_BTSTSET_322;
        set_tc(c, idx & 1, (v & m) != 0);
        v = idx < 2 ? (v | m) : idx < 4 ? (v & ~m) : (v ^ m);
        ea_write(c, e, v);
        break;
    }
    case I_BSET_328: case I_BCLR_329: case I_BNOT_330: {
        EA e = smem_ea(c, d, 0);
        uint16_t v = ea_read(c, e), m = (uint16_t)(1u << (reg16(c, RG(0)) & 15));
        v = d->op == I_BSET_328 ? (v | m) : d->op == I_BCLR_329 ? (v & ~m) : (v ^ m);
        ea_write(c, e, v);
        break;
    }
    case I_PSH_331: {           /* PSH src, Smem: [SP] = src, [SP + 1] = Smem */
        uint16_t sv = smem_rd(c, d);
        dpush(c, sv);
        dpush(c, reg16(c, RG(0)));
        break;
    }
    case I_POP_332: {           /* POP dst, Smem: dst = [SP], Smem = [SP + 1] */
        EA e = smem_ea(c, d, 0);
        uint16_t a = dpop(c), b = dpop(c);
        pop_into(c, RG(0), a);
        ea_write(c, e, b);
        break;
    }
    case I_MOV_333: case I_MOV_334: {   /* MOV src, high/low_byte(Smem) */
        EA e = smem_ea(c, d, 0);
        uint16_t v = ea_read(c, e), s = reg16(c, RG(0)) & 0xFF;
        v = d->op == I_MOV_333 ? (uint16_t)((v & 0x00FF) | (s << 8)) : (uint16_t)((v & 0xFF00) | s);
        ea_write(c, e, v);
        break;
    }
    case I_MOV_335: smem_wr(c, d, (uint16_t)c->r.xdp); break;
    case I_MOV_336: {           /* MOV CDP, Smem: as MOV src, Smem (AD update, X read) */
        EA e = smem_ea(c, d, 0);
        ea_write(c, e, cdp16(c));
        break;
    }
    case I_MOV_337: case I_MOV_338: case I_MOV_339: case I_MOV_340: case I_MOV_341:
        smem_wr(c, d, c->r.bsa[d->op - I_MOV_337]); break;
    case I_MOV_342: smem_wr(c, d, sp16(c)); break;
    case I_MOV_343: smem_wr(c, d, ssp16(c)); break;
    case I_MOV_344: smem_wr(c, d, c->r.bk03); break;
    case I_MOV_345: smem_wr(c, d, c->r.bk47); break;
    case I_MOV_346: smem_wr(c, d, c->r.bkc); break;
    case I_MOV_347: smem_wr(c, d, (uint16_t)(c->r.xdp >> 16)); break;
    case I_MOV_348: smem_wr(c, d, c->r.pdp); break;
    case I_MOV_349: smem_wr(c, d, c->r.csr); break;
    case I_MOV_350: smem_wr(c, d, c->r.brc0); break;
    case I_MOV_351: smem_wr(c, d, c->r.brc1); break;
    case I_MOV_352: smem_wr(c, d, c->r.trn0); break;
    case I_MOV_353: smem_wr(c, d, c->r.trn1); break;
    case I_MOV_354: smem_wr(c, d, (uint16_t)d->K); break;
    case I_MOV_355: smem_wr(c, d, store_lo(c, ACS(0), tshift(c, TS(0)))); break;
    case I_MOV_356: smem_wr(c, d, store_hi(c, ACS(0), tshift(c, TS(0)), d->rnd, false, false)); break;
    case I_MOV_357: smem_wr(c, d, store_hi(c, ACS(0), tshift(c, TS(0)), d->rnd, true, d->u[0])); break;
    case I_MOV_358: smem_wr(c, d, store_hi(c, ACS(0), 0, d->rnd, false, false)); break;
    case I_MOV_359: smem_wr(c, d, store_hi(c, ACS(0), 0, d->rnd, true, d->u[0])); break;
    case I_MOV_360: smem_wr(c, d, store_lo(c, ACS(0), d->shiftw)); break;
    case I_MOV_361: smem_wr(c, d, store_val(c, ACS(0), d->shiftw, true, false, false, false, false)); break;
    case I_MOV_362: {           /* MOV RETA, dbl(Lmem): CFCT:RETA(23-16) MSW, RETA(15-0) LSW [G] */
        EA e = smem_ea(c, d, 1);
        lwrite(c, e.a, ((uint32_t)c->r.cfct << 24) | (c->r.reta & 0xFFFFFF));
        break;
    }
    case I_MOV_363: { EA e = smem_ea(c, d, 1); lwrite(c, e.a, (uint32_t)c->r.ac[ACS(0)]); break; }
    case I_MOV_364: {           /* MOV [uns(]saturate(ACx)[)], dbl(Lmem) */
        EA e = smem_ea(c, d, 1);
        uint16_t hi = store_val(c, ACS(0), 0, true, false, true, d->u[0], false);
        uint16_t lo = store_val(c, ACS(0), 0, false, false, true, d->u[0], false);
        lwrite(c, e.a, ((uint32_t)hi << 16) | lo);
        break;
    }
    case I_MOV_365: {           /* MOV pair(TAx), dbl(Lmem): TAx -> MSW, TA(x+1) -> LSW */
        EA e = smem_ea(c, d, 1);
        lwrite(c, e.a, ((uint32_t)reg16(c, RG(0)) << 16) | reg16(c, (RG(0) + 1) & 15));
        break;
    }
    case I_MOV_366: {           /* MOV ACx >> #1, dual(Lmem): HI(Lmem) = ACx(31-16) >> 1, LO = ACx(15-0) >> 1 */
        EA e = smem_ea(c, d, 1);
        uint64_t v = c->r.ac[ACS(0)];
        /* bits 31 / 15 sign extended per SXMD */
        int32_t hi = sxmd(c) ? (int16_t)(v >> 16) : (uint16_t)(v >> 16);
        int32_t lo = sxmd(c) ? (int16_t)v : (uint16_t)v;
        lwrite(c, e.a, ((uint32_t)(uint16_t)(hi >> 1) << 16) | (uint16_t)(lo >> 1));
        break;
    }
    case I_BSET_367: rbit_set(c, RG(0), rbit_num(RG(0), baddr_bit(c, d, 0)), 1); break;
    case I_BCLR_368: rbit_set(c, RG(0), rbit_num(RG(0), baddr_bit(c, d, 0)), 0); break;
    case I_BTSTP_369: {         /* BTSTP Baddr, src: TC1 = bit, TC2 = bit+1 (bit-pair access) */
        int b = rbit_num(RG(0), baddr_bit(c, d, 1));
        set_tc(c, 0, rbit_get(c, RG(0), b));
        set_tc(c, 1, rbit_get(c, RG(0), b + 1));
        break;
    }
    case I_BNOT_370: rbit_set(c, RG(0), rbit_num(RG(0), baddr_bit(c, d, 0)), 2); break;
    case I_BTST_371: set_tc(c, d->t, rbit_get(c, RG(0), rbit_num(RG(0), baddr_bit(c, d, 0)))); break;
    case I_AMAR_372: {          /* AMAR Smem, XAdst: XAdst = effective address */
        EA e = smem_ea(c, d, 0);
        xset(c, XR(0), e.a);
        break;
    }
    case I_MOV_373: case I_MOV_374: {   /* MOV dbl(Lmem), pair(HI/LO(ACx)) */
        EA e = smem_ea(c, d, 1);
        uint32_t v = lread(c, e.a);
        int a = ACD(0);
        if (d->op == I_MOV_373) {
            /* each half as MOV Smem << #16, ACx: low bits cleared, overflow per M40 / SATD */
            dstore(c, a, ext16(c, (uint16_t)(v >> 16), false) * 65536, m40(c), false);
            dstore(c, a + 1, ext16(c, (uint16_t)v, false) * 65536, m40(c), false);
        } else {
            /* [G] bits 39-16 per the SXMD extension of each half */
            set_acraw(c, a, ext16(c, (uint16_t)(v >> 16), false));
            set_acraw(c, a + 1, ext16(c, (uint16_t)v, false));
        }
        break;
    }
    case I_MOV_375: case I_MOV_376: {   /* MOV pair(HI/LO(ACx)), dbl(Lmem) */
        EA e = smem_ea(c, d, 1);
        int a = ACS(0);
        int sh = d->op == I_MOV_375 ? 16 : 0;
        lwrite(c, e.a, ((uint32_t)(uint16_t)(c->r.ac[a] >> sh) << 16) | (uint16_t)(c->r.ac[a + 1] >> sh));
        break;
    }
    case I_ADD_377: case I_SUB_378: case I_SUB_379: {
        EA e = smem_ea(c, d, 1);
        uint32_t w = lread(c, e.a);
        int64_t m = sxmd(c) ? SX32(w) : (int64_t)w;     /* dbl(Lmem) extended per SXMD */
        if (d->op == I_ADD_377) dadd(c, ACD(0), acv(c, ACS(0)), m, true);
        else if (d->op == I_SUB_378) dsub(c, ACD(0), acv(c, ACS(0)), m, true);
        else dsub(c, ACD(0), m, acv(c, ACS(0)), true);
        break;
    }
    case I_MOV_380: {           /* MOV dbl(Lmem), RETA */
        EA e = smem_ea(c, d, 1);
        uint32_t v = lread(c, e.a);
        c->r.reta = v & 0xFFFFFF;
        c->r.cfct = (uint8_t)(v >> 24);
        break;
    }
    case I_MOV_381: {           /* MOV[40] dbl(Lmem), ACx */
        EA e = smem_ea(c, d, 1);
        uint32_t w = lread(c, e.a);
        /* sign extended per SXMD; overflow per M40 ("40": M40 locally set) and SATD (possible
         * only with SXMD = 0) [G: where the overflow is detected is not stated] */
        dstore(c, ACD(0), sxmd(c) ? SX32(w) : (int64_t)w, d->g || m40(c), false);
        break;
    }
    case I_MOV_382: {           /* MOV dbl(Lmem), pair(TAx) */
        EA e = smem_ea(c, d, 1);
        uint32_t v = lread(c, e.a);
        set_reg16(c, RG(0), (uint16_t)(v >> 16));
        set_reg16(c, (RG(0) + 1) & 15, (uint16_t)v);
        break;
    }
    case I_MOV_383: { EA e = smem_ea(c, d, 1); xset(c, XR(0), lread(c, e.a)); break; }
    case I_MOV_384: {           /* MOV XAsrc, dbl(Lmem); opcode byte 0xEB (erratum, optable.py) */
        EA e = smem_ea(c, d, 1);
        if (XR(0) < 4) {        /* XSSS 0000-0011 is no XAsrc: RETA store of the same pattern [G] */
            lwrite(c, e.a, ((uint32_t)c->r.cfct << 24) | (c->r.reta & 0xFFFFFF));
        } else {
            lwrite(c, e.a, xget(c, XR(0)));
        }
        break;
    }
    case I_ADD_385: case I_SUB_386: case I_SUB_387: case I_SUB_388: case I_ADD_389:
    case I_SUB_390: case I_ADDSUB_391: case I_SUBADD_392: {
        /* dual 16-bit arithmetic on HI/LO of Lmem ([MN] dual(Lmem)) */
        EA e = smem_ea(c, d, 1);
        uint32_t lv = lread(c, e.a);
        /* high parts: ACx(39-16) (24 bits) or Tx / Lmem MSW extended per SXMD ("duplicated and
         * sign extended to 24 bits according to SXMD"); low parts 16-bit signed */
        int64_t mh = ext16(c, (uint16_t)(lv >> 16), false), ml = (int16_t)lv;
        int64_t xh, xl, rh, rl;
        if (d->op <= I_SUB_387) {
            xh = (int64_t)((uint64_t)c->r.ac[ACS(0)] << 24) >> 40; xl = (int16_t)c->r.ac[ACS(0)];
        } else {
            xh = ext16(c, c->r.t[TS(0)], false); xl = (int16_t)c->r.t[TS(0)];
        }
        bool hcarry;
#define HC(a, b, sub) ((sub) ? (((uint64_t)(a) & 0xFFFF) >= ((uint64_t)(b) & 0xFFFF)) : \
                       ((((uint64_t)(a) & 0xFFFF) + ((uint64_t)(b) & 0xFFFF)) >> 16) != 0)
        switch (d->op) {
        case I_ADD_385: rh = xh + mh; rl = xl + ml; hcarry = HC(xh, mh, 0); break;
        case I_SUB_386: rh = xh - mh; rl = xl - ml; hcarry = HC(xh, mh, 1); break;
        case I_SUB_387: rh = mh - xh; rl = ml - xl; hcarry = HC(mh, xh, 1); break;
        case I_SUB_388: rh = xh - mh; rl = xl - ml; hcarry = HC(xh, mh, 1); break;   /* Tx - Lmem */
        case I_ADD_389: rh = mh + xh; rl = ml + xl; hcarry = HC(mh, xh, 0); break;
        case I_SUB_390: rh = mh - xh; rl = ml - xl; hcarry = HC(mh, xh, 1); break;   /* Lmem - Tx */
        case I_ADDSUB_391: rh = mh + xh; rl = ml - xl; hcarry = HC(mh, xh, 0); break;
        default: rh = mh - xh; rl = ml + xl; hcarry = HC(mh, xh, 1); break;
        }
#undef HC
        dual16_store(c, ACD(0), rh, rl, hcarry);
        break;
    }
    case I_MOV_393: {           /* MOV Cmem, Smem */
        uint16_t v = dread(c, cmem_ea(c, d, 0));
        smem_wr(c, d, v);
        break;
    }
    case I_MOV_394: {           /* MOV Smem, Cmem */
        uint16_t v = smem_rd(c, d);
        dwrite(c, cmem_ea(c, d, 0), v);
        break;
    }
    case I_MOV_395: {           /* MOV Cmem, dbl(Lmem) */
        uint32_t ca = cmem_ea(c, d, 1);
        EA e = smem_ea(c, d, 1);
        lwrite(c, e.a, lread(c, ca));
        break;
    }
    case I_MOV_396: {           /* MOV dbl(Lmem), Cmem */
        EA e = smem_ea(c, d, 1);
        uint32_t v = lread(c, e.a);
        lwrite(c, cmem_ea(c, d, 1), v);
        break;
    }
    case I_CMP_397: case I_CMP_398: {
        uint16_t v = smem_rd(c, d);
        set_tc(c, d->op == I_CMP_398, v == (uint16_t)d->K);
        break;
    }
    case I_BAND_399: case I_BAND_400: {     /* BAND Smem, k16, TCx: TCx = (Smem & k16) != 0 */
        uint16_t v = smem_rd(c, d);
        set_tc(c, d->op == I_BAND_400, (v & d->k) != 0);
        break;
    }
    case I_AND_401: case I_OR_402: case I_XOR_403: {
        EA e = smem_ea(c, d, 0);
        uint16_t v = ea_read(c, e), k = (uint16_t)d->k;
        ea_write(c, e, (uint16_t)(d->op == I_AND_401 ? (v & k) : d->op == I_OR_402 ? (v | k) : (v ^ k)));
        break;
    }
    case I_ADD_404: {
        /* ADD K16, Smem ([MN] 5-34): Smem and K16 (per SXMD) shifted to bits 31-16 and added in
         * the D-unit: overflow at bit 31 -> ACOV0, CARRY at bit 31, SATD saturates the stored
         * value to 7FFFh / 8000h; M40 not used */
        EA e = smem_ea(c, d, 0);
        int64_t a = ext16(c, ea_read(c, e), false) * 65536, b = EXTK(d->K) * 65536;
        int64_t v = a + b;
        set_carry(c, ((((uint64_t)a & 0xFFFFFFFFull) + ((uint64_t)b & 0xFFFFFFFFull)) >> 32) & 1);
        if (!fits(v, false)) {
            set_acov(c, 0);
            if (c->r.st1 & ST1_SATD) v = satv(v, false);
        }
        ea_write(c, e, (uint16_t)(v >> 16));
        break;
    }
    case I_MPYMK_405: case I_MACMK_406: {
        uint16_t sv = smem_rd(c, d);
        int64_t p = mul(c, ms16(sv, false), d->K);
        int64_t acc = d->op == I_MPYMK_405 ? 0 : acv(c, ACS(0));
        mac_store(c, ACD(0), acc, p, 0, d->rnd, false);
        if (d->U) c->r.t[3] = sv;
        break;
    }
    case I_ADD_407: case I_SUB_408: {       /* ADD/SUB [uns(]Smem[)] << #SHIFTW, [ACx,] ACy */
        __int128 m = shift_stage(c, ext16(c, smem_rd(c, d), d->u[0]), d->shiftw, ACD(0));
        if (d->op == I_ADD_407) dadd(c, ACD(0), acv(c, ACS(0)), m, true);
        else dsub(c, ACD(0), acv(c, ACS(0)), m, true);
        break;
    }
    case I_MOV_409: {
        load_shifted(c, ACD(0), ext16(c, smem_rd(c, d), d->u[0]), d->shiftw, false);
        break;
    }
    case I_MOV_410: smem_wr(c, d, store_hi(c, ACS(0), d->shiftw, d->rnd, false, false)); break;
    case I_MOV_411: smem_wr(c, d, store_hi(c, ACS(0), d->shiftw, d->rnd, true, d->u[0])); break;
    case I_MOV_412: smem_wr(c, d, (uint16_t)d->K); break;

    /* ---------------- dual MAC with one Smem/Lmem operand (0xFD) ---------------- */
    default:
        if (d->op >= I_MOV_412 + 2 && d->op < I_N_OPS && (c55_op_desc(d->op)->val >> 40) == 0xFD) {
            /* 11111101 AAAAAAAI 0hkkkkmm DDDDuug%: k = row code, h = 1 for HI/LO(Lmem) */
            static const int8_t kk[16][2] = {
                /* ACy(HI) op, ACx(LO) op: 0 MPY, 1 MAC, 2 MAS, 3 MAC>>16 */
                {0, 0}, {0, 1}, {1, 0}, {0, 2}, {2, 0}, {1, 1}, {1, 2}, {2, 1},
                {1, 3}, {3, 2}, {3, 0}, {3, 3}, {2, 2}, {-1, -1}, {-1, -1}, {-1, -1}
            };
            uint32_t code = (uint32_t)((c55_op_desc(d->op)->val >> 26) & 0x1F);
            bool lmem = (code & 0x10) != 0;
            int row = code & 0xF;
            EA e = smem_ea(c, d, lmem);
            uint16_t sh, sl;
            if (lmem) { uint32_t v = lread(c, e.a); sh = (uint16_t)(v >> 16); sl = (uint16_t)v; }
            else { sh = sl = ea_read(c, e); }
            uint32_t ca = cmem_ea(c, d, 1);
            uint16_t chi = dread(c, ca), clo = dread(c, ca ^ 1);
            /* DDDD = ACx (LO part) then ACy (HI part), as in the Xmem/Ymem rows 221-234 [G:
             * the field order is not documented] */
            int acx = ACD(0), acy = d->nacd > 1 ? ACD(1) : ACD(0);
            int64_t py = acv(c, acy), px = acv(c, acx);
            bool ud = d->u[0], uc = d->u[1];
            if (kk[row][0] >= 0) mac_unit(c, acy, py, kk[row][0], ms16(sh, ud), ms16(chi, uc), d->rnd, d->g);
            if (kk[row][1] >= 0) mac_unit(c, acx, px, kk[row][1], ms16(sl, ud), ms16(clo, uc), d->rnd, d->g);
            break;
        }
        snprintf(c->errbuf, sizeof(c->errbuf), "unimplemented %s at 0x%06x", c55_op_syntax(d->op), c->last_pc);
        if (c->log) c->log(c->opaque, c->errbuf);
        c->halted = true;
        break;
