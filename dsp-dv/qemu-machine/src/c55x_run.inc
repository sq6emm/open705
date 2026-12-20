/* C55x packet loop: interrupts, single/block repeat, XCC/XCCPART. Included by c55x_core.c. */

C55_FAST static inline bool is_xcc_first(uint16_t op)
{
    return op == I_XCC_235 || op == I_XCCPART_236;
}

C55_FAST static inline bool is_xcc_second(uint16_t op)
{
    return op == I_XCC_242 || op == I_XCC_244 || op == I_XCCPART_243 || op == I_XCCPART_245;
}

C55_FAST static inline bool is_xccpart(uint16_t op)
{
    return op == I_XCCPART_236 || op == I_XCCPART_243 || op == I_XCCPART_245;
}

/* XCCPART with a false condition: only the execute phase is suppressed ([MN] XCC [2]); the
 * address generators still update their pointers. Model: run the instruction with memory
 * writes suppressed, then keep only the pointer changes made by address generation. */
C55_FAST static void exec_partial(CPU *c, const C55Insn *d, XCtx *x)
{
    C55Regs pre = c->r;
    c->ea_mod = 0;
    c->suppress_wr = true;
    XCtx tmp = *x;
    exec_one(c, d, &tmp);
    c->suppress_wr = false;
    uint32_t m = c->ea_mod, post_xar[8], post_xcdp = c->r.xcdp;
    if (m) {
        memcpy(post_xar, c->r.xar, sizeof(post_xar));
    }
    c->r = pre;
    for (int n = 0; m && n < 8; n++) {
        if (m & (1u << n)) c->r.xar[n] = post_xar[n];
    }
    if (m & (1u << 8)) c->r.xcdp = post_xcdp;
}

/* execute instruction d under the conditional state cond_ok/part */
C55_FAST static void exec_cond(CPU *c, const C55Insn *d, XCtx *x, bool ok, bool part)
{
    if (ok) exec_one(c, d, x);
    else if (part) exec_partial(c, d, x);
}

/* block repeat end test after the packet at pc ([MN] RPTB: REAx = address of the last
 * instruction (packet) of the loop; BRCx decremented when not 0) */
C55_FAST static bool block_end(CPU *c, uint32_t pc)
{
    while (c->brlev > 0) {
        int lv = c->brlev - 1;
        uint32_t rea = lv ? c->r.rea1 : c->r.rea0;
        if (pc != rea) return false;
        uint16_t *brc = lv ? &c->r.brc1 : &c->r.brc0;
        if (*brc) {
            (*brc)--;
            c->pc = lv ? c->r.rsa1 : c->r.rsa0;
            return true;
        }
        c->brlev--;
        if (!c->brlev) c->r.st1 &= ~ST1_BRAF;
    }
    return false;
}

/* B / BCC family (not CALL / RET / interrupts, which save and restore the loop context) */
#ifdef C55_PAIR7_DEBUG
/* debug builds: C55_PAIR7=hex,hex,... = the 4+3-byte pairs executed as pairs */
C55_FAST static bool c55_pair7_ok(uint32_t pc)
{
    const char *e = getenv("C55_PAIR7");
    char *q;
    while (e && *e) {
        if (strtoul(e, &q, 16) == pc) return true;
        e = *q == ',' ? q + 1 : NULL;
    }
    return false;
}
#endif

C55_FAST static inline bool is_call_op(uint16_t op)
{
    return op == I_CALL_004 || op == I_CALL_143 || op == I_CALL_224 || op == I_CALLCC_141 ||
           op == I_CALLCC_145;
}

C55_FAST static inline bool is_jump(uint16_t op)
{
    switch (op) {
    case I_BCC_002: case I_BCC_144: case I_BCC_139: case I_BCC_140: case I_B_003: case I_B_102:
    case I_B_142: case I_BCC_146: case I_BCC_413: case I_B_220:
        return true;
    default:
        return false;
    }
}

/* A taken branch to an address outside [RSAn, REAn] ends that block-repeat loop (both
 * levels when it leaves both) [G: [CPU]/[MN] only describe the normal end (BRCn = 0) and
 * BRAF in C54CM mode. TI-built code breaks out of RPTB loops with BCC, e.g. Icom's loader
 * 0xE461..0xE46F (counting non-FF bytes, "break" when the count reaches 0) and then starts
 * the same RPTB again; if the loop stayed active that RPTB would be taken as a nested
 * level-1 loop with BRC1 = BRS1 and run once.] */
C55_FAST static void loop_exit_check(CPU *c, uint32_t target)
{
    while (c->brlev > 0) {
        int lv = c->brlev - 1;
        uint32_t rsa = lv ? c->r.rsa1 : c->r.rsa0, rea = lv ? c->r.rea1 : c->r.rea0;
        if (target >= rsa && target <= rea) break;
        c->brlev--;
    }
    if (!c->brlev) c->r.st1 &= ~ST1_BRAF;
}

/* Further iterations of a single repeat (RPT / RPTADD / RPTSUB, not RPTCC) of a plain packet,
 * without the per-packet checks of c55_core_run, for as long as nothing can happen between two
 * iterations: no peripheral event due, no interrupt or NMI pending (an instruction that sets
 * one ends the fast loop at once), no stop request. The state is then exactly as if the general
 * loop had run them: the next iteration (rptc already decremented) is left to it. */
C55_FAST static void rpt_fast(CPU *c, const C55Insn *p1, const C55Insn *p2, uint32_t pc, uint32_t npc,
                     uint64_t start, uint64_t budget)
{
    for (;;) {
        if (c->cycles - start >= budget || c->halted || c->stop_req || c->cycles >= c->ev_at ||
            c->nmi_pending || (c->r.ifr0 & c->r.ier0) || (c->r.ifr1 & c->r.ier1) || c->idle ||
            c->xcc_skip || c->xccpart_false) {
            return;
        }
        XCtx x = { npc, false, 0, 0, false };
        if (p2) {
            exec_pair(c, p1, p2, &x);
        } else {
            exec_one(c, p1, &x);
        }
        c->insns++;
        c->cycles += 1 + x.cyc;
        if (x.branched) {
            c->pc = x.target & 0xFFFFFF;
            if (c->brlev && (is_jump(p1->op) || (p2 && is_jump(p2->op)))) {
                loop_exit_check(c, c->pc);
            }
            return;
        }
        /* as in c55_core_run */
        if (c->rpt_active && c->rpt_pc == pc) {
            bool again = c->rptcc ? (c->r.rptc & 0xFF) && cond_eval(c, c->rptcc_cond)
                                  : c->r.rptc != 0;
            if (again) {
                c->r.rptc--;
                if (c->rptcc) {
                    return;             /* (not reached by Icom's code) the general loop */
                }
                continue;
            }
            c->rpt_active = false;
        }
        c->pc = npc;
        block_end(c, pc);
        return;
    }
}

/* ---- loop passes ----
 * A backward jump to T marks T as a loop head. At the next packet boundary at T (after the
 * boundary's own checks: run end, peripheral event, interrupts) a pass from T starts: the core
 * state is saved, and every RAM word the pass changes is logged with its old value. Anything
 * that reaches outside the core marks the pass unclean (sk_track = false): an interrupt or
 * NMI taken, a peripheral event, an I/O write, an I/O read of a register the peripherals do
 * not declare pure (io_pure: no side effect, no time dependence), an MMR or EMIF access, XF,
 * IDLE, a log overflow; so does the start of a run (the host may change the DSP's inputs
 * between runs).
 * When the pass comes back to T clean, with the same core state and every logged word back at
 * its old value, the machine (core + memory + what it read from the peripherals) is in the
 * state it was in at the pass start, and nothing outside it changed: the next pass is the same
 * pass again, packet for packet, P cycles and I packets long, and so is every pass after it
 * until something outside the core happens. The only outside things that can happen while the
 * core runs are at packet boundaries at or after ev_at (the peripherals' next deadline; an
 * I2S frame deadline is ev_at - 1 when a pure I/O read would run the peripherals there) and
 * the run's end (start + budget). So n whole passes whose boundaries all lie below
 * lim = min(ev_at - 1, start + budget) are added as cycles += n P, insns += n I: the state
 * at T after them is exactly the state that running them gives. The boundary at T after the
 * skip is checked normally by the loop. This never changes what the program does or when;
 * it only saves the host the passes of a program waiting in a loop for its next interrupt. */
C55_FAST static inline void sk_save(CPU *c, struct C55SkState *s)
{
    memset(s, 0, sizeof(*s));
    memcpy(&s->r, &c->r, sizeof(c->r));
    s->ev_at = c->ev_at;
    s->rpt_pc = c->rpt_pc;
    s->rptcc_sp = c->rptcc_sp;
    s->irq_lines = c->irq_lines;
    s->brlev = c->brlev;
    s->xcc_skip = c->xcc_skip;
    s->stack_mode = c->stack_mode;
    memcpy(s->rptcc_save, c->rptcc_save, sizeof(s->rptcc_save));
    s->rpt_active = c->rpt_active;
    s->rptcc = c->rptcc;
    s->xccpart_false = c->xccpart_false;
    s->sp_init = c->sp_init;
    s->ssp_init = c->ssp_init;
    s->nmi_pending = c->nmi_pending;
    s->rptcc_cond = c->rptcc_cond;
}

C55_FAST static bool loop_head(CPU *c, uint32_t pc, uint64_t start, uint64_t budget)
{
    bool skipped = false;
    c->sk_heads++;
    if (c->sk_track && c->sk_head == pc) {
        struct C55SkState cur;
        sk_save(c, &cur);
        bool same = !memcmp(&cur, &c->sk_s, sizeof(cur));
        for (unsigned i = 0; same && i < c->sk_wn; i++) {
            same = c->ram[c->sk_wa[i]] == c->sk_wv[i];
        }
        if (same) {
            uint64_t P = c->cycles - c->sk_cyc, I = c->insns - c->sk_ins;
            uint64_t lim = start + budget;
            uint64_t evl = c->ev_at ? c->ev_at - 1 : 0;
            if (c->ev_fn && evl < lim) lim = evl;
            c->sk_clean++;
            if (P && lim > c->cycles && lim - c->cycles >= P) {
                uint64_t n = (lim - c->cycles) / P;
                c->cycles += n * P;
                c->insns += n * I;
                c->sk_skips++;
                c->sk_pass_skipped += n;
                c->sk_cyc_skipped += n * P;
                c->sk_ins_skipped += n * I;
                skipped = true;
            }
        }
    }
    /* a new pass from here */
    c->sk_head = pc;
    sk_save(c, &c->sk_s);
    c->sk_cyc = c->cycles;
    c->sk_ins = c->insns;
    c->sk_wn = 0;
    if (++c->sk_gen == 0) {
        memset(c->sk_stamp, 0, C55_RAM_WORDS * sizeof(uint32_t));
        c->sk_gen = 1;
    }
    c->sk_track = true;
    return skipped;
}

C55_FAST uint64_t c55_core_run(C55Core *c, uint64_t budget)
{
    uint64_t start = c->cycles;
    c->stop_req = false;
    c->sk_track = false;
    c->sk_arm = false;
    const bool stats = c->prof || c->count_ops;     /* (host settings, fixed during a run) */
#ifdef C55_PCHIST
    const bool sk_en = false;
#else
    const bool sk_en = c->sk_stamp && !c->sk_off && !c->prof && !c->count_ops;
#endif
    while (c->cycles - start < budget && !c->halted && !c->stop_req) {
        if (c->cycles >= c->ev_at && c->ev_fn) {
            c->sk_track = false;
            c->ev_fn(c->opaque);
            if (c->clkoff) {
                c->idle = true;     /* SYSCLK stopped ([TRM] 1.5.3.2.1 SYSCLKDIS) */
                return c->cycles - start;
            }
        }
        /* NMI ([CPU] 5.3.3): not maskable by INTM / IER; same packet boundaries as below */
        if (c->nmi_pending && !c->xcc_skip && !c->xccpart_false &&
            c->sp_init && c->ssp_init) {
            c->nmi_pending = false;
            take_irq(c, 1, c->pc);
            continue;
        }
        /* interrupts between packets (a single repeat is interruptible between iterations:
         * loop_ctx / CFCT), not before a conditionally executed packet */
        if (((c->r.ifr0 & c->r.ier0) | (c->r.ifr1 & c->r.ier1)) &&
#ifdef C55_RPT_UNINT
            !c->rpt_active &&
#endif
            !c->xcc_skip && !c->xccpart_false) {
            if (!(c->r.st1 & ST1_INTM) && c->sp_init && c->ssp_init) {
                int n = irq_select(c);
                if (n >= 0) {
                    irq_ack(c, n);
                    take_irq(c, n, c->pc);
                    continue;
                }
            } else if (c->idle) {
                c->idle = false;    /* IDLE with INTM = 1: wake up, continue after IDLE [G] */
            }
        }
        if (c->idle) {
            return c->cycles - start;
        }
        uint32_t pc = c->pc;
        if (c->sk_arm) {
            c->sk_arm = false;
            if (pc == c->sk_t && loop_head(c, pc, start, budget)) {
                continue;               /* passes skipped: the boundary checks at the new time */
            }
        }
        const C55Insn *p1, *p2 = NULL;
        C55Insn i1s, i2s;           /* copies for packets outside the decode cache */
        uint32_t npc;
        uint16_t pk = pc < C55_RAM_WORDS * 2 ? c->pkt[pc] : 0;
        if (pk) {
            /* packet cache hit: both decodes are valid (any write to bytes pc..pc+15 clears
             * the entry, c55_invalidate) */
            p1 = &c->dcache[pc];
            if (pk & C55_PKT_PAIR) {
                p2 = &c->dcache[pc + p1->len];
            }
            npc = pc + (pk & 0xFF);
        } else {
            const C55Insn *d1 = fetch(c, pc);
            if (d1->op == I_INVALID) {
                snprintf(c->errbuf, sizeof(c->errbuf), "invalid opcode at 0x%06x: %02x %02x %02x %02x",
                         pc, c55_pfetch8(c, pc), c55_pfetch8(c, pc + 1), c55_pfetch8(c, pc + 2), c55_pfetch8(c, pc + 3));
                if (c->log) c->log(c->opaque, c->errbuf);
                c->halted = true;
                break;
            }
            /* fetch() of a byte address outside the cache returns one static buffer */
            bool cached = pc < C55_RAM_WORDS * 2 - 8 && d1 == &c->dcache[pc];
            if (!cached) {
                i1s = *d1;
                d1 = &i1s;
            }
            p1 = d1;
            npc = pc + d1->len;
            /* a following instruction with E = 1 runs in parallel. [MN] 1.5 says the pair may
             * not exceed 6 bytes, but TI-built code has 22 pairs of a 4-byte and a 3-byte
             * instruction (e.g. 0x1113a ADD K16,T1,T2 || AND #0xff,T2,AC2 in the header
             * convolutional encoder, which is only correct with parallel semantics: AC2 must
             * take T2 before the ADD) [C]. This includes a CALL as the first instruction (3
             * sites), where the second one sets up the callee's input: 0x173aa CALL 0x17c8b ||
             * AND #1,AR1,T0 (the argument T0), 0x14b68 CALL 0xaa0a || OR #0,AC3,AC1 (the
             * multiplicand w of the b0*w product in the biquad 0x14b16) [C] */
            const C55Insn *t = fetch(c, npc);
            bool tcached = npc < C55_RAM_WORDS * 2 - 8 && t == &c->dcache[npc];
#ifdef C55_PAIR6
            if (t->op != I_INVALID && t->e && d1->len + t->len <= 6) {
#elif defined(C55_PAIR7_DEBUG)
            if (t->op != I_INVALID && t->e && (d1->len + t->len <= 6 ||
                (d1->len + t->len == 7 && c55_pair7_ok(pc)))) {
#else
            if (t->op != I_INVALID && t->e && d1->len + t->len <= 7) {
#endif
                if (!tcached) {
                    i2s = *t;
                    t = &i2s;
                }
                p2 = t;
                npc += t->len;
            }
            if (cached && tcached) {
                bool xcc = is_xcc_first(d1->op) ||
                           (p2 && (p2->op == I_XCC_244 || p2->op == I_XCCPART_245 || is_xcc_second(p2->op)));
                c->pkt[pc] = (uint16_t)(C55_PKT_VALID | (p2 ? C55_PKT_PAIR : 0) |
                                        (xcc ? C55_PKT_XCC : 0) | (npc - pc));
            }
        }
        bool pair = p2 != NULL;
        XCtx x = { npc, false, 0, 0, false };
        c->last_pc = pc;
#ifdef C55_PCHIST
        c->pchr[c->pchi & 4095] = c->r.reta;
        c->pchs[c->pchi & 4095] = (c->r.xsp & 0xFFFF) | (c->r.xssp << 16);
        c->pch[c->pchi++ & 4095] = pc;
        if (c->tap_fn && pc == c->tap_pc) c->tap_fn(c);
        {
            /* C55_HALT_BELOW=hex: stop when the PC drops below this byte address */
            static long hb = -2;
            if (hb == -2) { const char *e = getenv("C55_HALT_BELOW"); hb = e ? strtol(e, NULL, 16) : -1; }
            if ((long)pc < hb) {
                snprintf(c->errbuf, sizeof(c->errbuf), "pc 0x%06x below C55_HALT_BELOW", pc);
                c->halted = true;
                break;
            }
            /* host check of every packet address (c55x_run: C55_VALIDPC) */
            if (c->pcchk_fn && !c->pcchk_fn(c, pc)) {
                c->halted = true;
                break;
            }
        }
#endif
        if (stats && c->prof && pc < C55_RAM_WORDS * 2) c->prof[pc]++;
        bool ok = true, part = false, plain = false;
        if ((pk & (C55_PKT_VALID | C55_PKT_XCC)) == C55_PKT_VALID && !c->xcc_skip && !c->xccpart_false) {
            /* the common case: a cached packet without XCC, not conditional (the general
             * branches below would end in the same two calls) */
            if (pair) exec_pair(c, p1, p2, &x); else exec_one(c, p1, &x);
            plain = true;
        } else if (c->xcc_skip) {
            c->xcc_skip = 0;
            ok = false;
        } else if (c->xccpart_false) {
            c->xccpart_false = false;
            ok = false;
            part = true;
        }
        if (plain) {
            /* done above */
        } else if (is_xcc_first(p1->op)) {
            /* XCC cond [|| instruction]: the paired instruction, else the next packet */
            bool t = ok ? cond_eval(c, p1->cond) : false;
            if (pair) {
                exec_cond(c, p2, &x, t, !t && is_xccpart(p1->op));
            } else if (!t) {
                if (is_xccpart(p1->op)) c->xccpart_false = true; else c->xcc_skip = 1;
            }
        } else if (pair && (p2->op == I_XCC_244 || p2->op == I_XCCPART_245)) {
            /* 0x9F: "previous_instruction || XCC cond" ([MN] XCC): the previous instruction runs
             * unconditionally, the condition controls the next packet */
            if (ok) {
                exec_one(c, p1, &x);
                if (!cond_eval(c, p2->cond)) {
                    if (is_xccpart(p2->op)) c->xccpart_false = true; else c->xcc_skip = 1;
                }
            } else if (part) {
                exec_partial(c, p1, &x);
            }
        } else if (pair && is_xcc_second(p2->op)) {
            /* 0x9E: "XCC cond || instruction", encoded after the instruction it controls
             * [G: TI gives the syntax, not the byte order; Icom's code needs this reading, e.g.
             * "MOV #1,T0 || XCCPART !TC1; RET" (0xEE04) returns (wr != rd), and the other
             * reading would make the XCC control a RET / BCC / XCC, which [MN] forbids] */
            bool t = ok ? cond_eval(c, p2->cond) : false;
            exec_cond(c, p1, &x, t, !t && is_xccpart(p2->op));
        } else if (!ok) {
            if (part) {
                exec_partial(c, p1, &x);
                if (pair) exec_partial(c, p2, &x);
            }
        } else if (pair) {
            exec_pair(c, p1, p2, &x);
            plain = true;
        } else {
            exec_one(c, p1, &x);
            plain = true;
        }
#ifdef C55_PCHIST
        c->prev_op = pair && (p2->op == I_B_220 || p2->op == I_CALL_224) ? p2->op : p1->op;
#endif
        c->insns++;
        c->cycles += 1 + x.cyc;
        if (stats && c->count_ops) {
            c->opcount[p1->op & 511]++;
            if (pair) c->opcount[p2->op & 511]++;
        }
        if (x.branched) {
            c->pc = x.target & 0xFFFFFF;
            bool jmp = is_jump(p1->op) || (pair && is_jump(p2->op));
            if (c->brlev && jmp) {
                loop_exit_check(c, c->pc);
            }
            if (sk_en && jmp && c->pc <= pc) {
                c->sk_arm = true;       /* a loop head: see "loop passes" */
                c->sk_t = c->pc;
            }
            continue;
        }
        /* single repeat of the packet at rpt_pc */
        if (c->rpt_active && c->rpt_pc == pc) {
            bool again = false;
            if (c->rptcc) {
                again = (c->r.rptc & 0xFF) && cond_eval(c, c->rptcc_cond);
            } else {
                again = c->r.rptc != 0;
            }
            if (again) {
                c->r.rptc--;
#ifndef C55_PCHIST
                if (plain && !c->rptcc && !stats) {
                    rpt_fast(c, p1, p2, pc, npc, start, budget);
                }
#endif
                continue;
            }
            c->rpt_active = false;
        }
        c->pc = npc;
        if (c->brlev) block_end(c, pc);
    }
    return c->cycles - start;
}
