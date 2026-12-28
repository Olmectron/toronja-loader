// The translated code's other form, for PCs: x86-64 (jit.cpp has the rest, and the console's AArch64). Included there, in its place.
//
// In a block: rbx the processor (Cpu), r12 its page table, r14 the one for writes, r13 its budget, rbp its exits (jc.slots). The guest's
// registers stay in Cpu::r, and its N Z C V are a byte each in jc.flag (Cpu::cpsr's top four bits are stale until the block leaves). What
// is called takes edx, r8d and r9d, and gives eax; rax, rcx, rdx and r8 to r11 are free in between.
constexpr u32 CPU = X::EBX, SLOTS = X::EBP, PT = 12, BUD = 13, PTW = 14;
constexpr u32 AX = X::EAX, CX = X::ECX, DX = X::EDX, R8 = X::R8, R9 = X::R9, R10 = X::R10, R11 = X::R11;
enum { B_V, B_C, B_Z, B_N };  // jc.flag's bytes

struct Em {
    X::Asm a;
    struct StubRef { u32 at, stub; };
    std::vector<StubRef> stubs;
    struct Slow { std::vector<u32> from; std::function<void()> body; };
    std::vector<Slow> slow;
    bool arm9 = true;
    Cpu *c = nullptr;
    enum Host { H_NONE, H_SUB, H_ADD, H_NZ } host = H_NONE;  // the processor's flags are the last instruction's: after a difference, a sum, or N and Z only

    size_t size() const { return a.text.size(); }
    u32 here() const { return (u32)a.text.size(); }
    static X::Mem at(u32 off) { return {(u8)CPU, (s32)off}; }
    static X::Mem reg(u32 r) { return at(r * 4); }
    static X::Mem flag(u32 b) { return at(OFF(jc.flag) + b); }
    void begin(u32 cost) { a.alui(X::SUB, BUD, cost, true); }

    // a branch whose place isn't known yet: where its distance goes, bound later
    u32 jcc(X::Cc cc) { return a.byte(0x0F), a.byte(0x80 | cc), a.word(0), here() - 4; }
    u32 jump() { return a.byte(0xE9), a.word(0), here() - 4; }
    void bind(u32 at, u32 to) {
        const s32 d = (s32)to - (s32)(at + 4);
        memcpy(&a.text[at], &d, 4);
    }
    void bind(u32 at) { bind(at, here()); }
    void back_to(u32 at) { bind(jump(), at); }
    void to_stub(u32 stub, bool call = false) { a.byte(call ? 0xE8 : 0xE9), stubs.push_back({here(), stub}), a.word(0); }
    void to_stub_if(X::Cc cc, u32 stub) { a.byte(0x0F), a.byte(0x80 | cc), stubs.push_back({here(), stub}), a.word(0); }
    void test8(u32 r, u32 v) { a.rr(0xF6, 0, r), a.byte(v); }  // (al to dl)
    void jump_to(const X::Mem &m) { a.rm(0xFF, 4, m); }

    void load(const Op &o, u32 d, u32 r) {
        if (r == 15) a.movi(d, o.pc_read);
        else a.mov(d, reg(r));
    }
    // cpsr with the flags in it, in d (uses r11)
    void whole_cpsr(u32 d) {
        a.rm(0x69, R11, at(OFF(jc.flag))), a.word(1u << 28 | 1u << 21 | 1u << 14 | 1u << 7);  // (the four bytes to the top four bits)
        a.mov(d, at(OFF(cpsr)));
        a.alui(X::AND, R11, 0xf0000000);
        a.alui(X::AND, d, 0x0fffffff);
        a.alu(X::OR, d, R11);
    }
    void sync_out(bool flags) {
        if (flags) whole_cpsr(CX), a.mov(at(OFF(cpsr)), CX);
        a.mov(at(OFF(budget)), BUD, true);
        a.mov(CX, at(OFF(jc.total)), true);
        a.alu(X::SUB, CX, BUD, true);
        a.mov(at(OFF(cycles)), CX, true);
    }
    void sync_in(bool flags) {
        if (flags) {
            static const struct Spread {
                u32 v[16];
                Spread() {
                    for (u32 i = 0; i < 16; i++) v[i] = (i & 1) | (i >> 1 & 1) << 8 | (i >> 2 & 1) << 16 | (i >> 3) << 24;
                }
            } spread;
            const u64 p = (u64)(uintptr_t)spread.v;
            a.mov(CX, at(OFF(cpsr)));
            a.shift(X::SHR, CX, 28);
            a.byte(0x49), a.byte(0xBB), a.word((u32)p), a.word((u32)(p >> 32));  // mov r11, p
            a.mov(CX, X::Mem{(u8)R11, 0, (int)CX, 2});
            a.mov(at(OFF(jc.flag)), CX);
        }
        a.mov(BUD, at(OFF(budget)), true);
        a.mov(CX, at(OFF(cycles)), true);
        a.alu(X::ADD, CX, BUD, true);
        a.mov(at(OFF(jc.total)), CX, true);
    }

    // ---- leaving the block
    void set_thumb_bit(bool t) {
        if (t) a.alui(X::OR, at(OFF(cpsr)), 0x20);
        else a.alui(X::AND, at(OFF(cpsr)), ~0x20u);
    }
    // to a known address (key: bit 0 Thumb): through the slot, which holds the block once it is made
    void exit_static(u32 key, bool idle) {
        CpuJit &cj = g->cj[arm9 ? 0 : 1];
        const u32 slot = cj.nslots++;
        c->jc.slots[slot] = g->stub[S_MISS], c->jc.slot_key[slot] = key;
        a.movi(R10, slot);
        if (idle && !g->nochain) return to_stub(S_IDLE);
        if (g->nochain) return to_stub(S_STOP);
        a.test(BUD, BUD, true);
        to_stub_if(X::cS, S_STOP);
        jump_to({(u8)SLOTS, (s32)(slot * 8)});
    }
    // to the address in eax
    void exit_dyn(bool interwork, bool to_thumb) {
        if (interwork) {
            a.mov(CX, AX);
            a.alui(X::AND, CX, 1);
            a.alui(X::AND, at(OFF(cpsr)), ~0x20u);
            a.mov(DX, CX);
            a.shift(X::SHL, DX, 5);
            a.rm(X::OR << 3 | 1, DX, at(OFF(cpsr)));
            a.shift(X::SHR, DX, 4);
            a.alui(X::XOR, DX, 3);
            a.not_(DX);
            a.alu(X::AND, AX, DX);
            a.mov(reg(15), AX);
            a.alu(X::OR, AX, CX);
        } else if (to_thumb) {
            a.alui(X::AND, AX, ~1u);
            a.mov(reg(15), AX);
            a.alui(X::OR, AX, 1);
        } else {
            a.alui(X::AND, AX, ~3u);
            a.mov(reg(15), AX);
        }
        to_stub(S_DYN);
    }

    // ---- calls: edx, r8d and r9d the arguments, eax what they give. full: the flags too are in the CPSR meanwhile
    void call(u32 fn, bool full = false) {
        a.mov(AX, at(OFF(jc.fn) + 8 * fn), true);
        to_stub(full ? S_FULL : S_CALL, true);
    }
    // after a call that says whether to leave (an interrupt, a wait, the code dropped): on at the next instruction
    void leave_if(const Op &o) {
        a.test(AX, AX);
        const u32 on = jcc(X::cE);
        a.movi(reg(15), o.addr + (o.thumb ? 2 : 4));
        to_stub(S_EXIT);
        bind(on);
    }

    // ---- data processing
    struct Opnd { enum { IMM, MEM, REG } kind; u32 v; };  // (MEM: a guest's register; REG: one of the processor's, free to change)
    void get(u32 d, const Opnd &b) {
        if (b.kind == Opnd::IMM) a.movi(d, b.v);
        else if (b.kind == Opnd::MEM) a.mov(d, reg(b.v));
        else if (b.v != d) a.mov(d, b.v);
    }
    void alu(X::Alu op, u32 d, const Opnd &b) {
        if (b.kind == Opnd::IMM) a.alui(op, d, b.v);
        else if (b.kind == Opnd::MEM) a.alu(op, d, reg(b.v));
        else a.alu(op, d, b.v);
    }
    Opnd plain(const Op &o, u32 r) { return r == 15 ? Opnd{Opnd::IMM, o.pc_read} : Opnd{Opnd::MEM, r}; }
    void carry_to_cf(bool inverted) {  // the guest's C, or its opposite, in the carry flag
        a.alu8i(X::CMP, flag(B_C), 1);
        if (!inverted) a.byte(0xF5);  // cmc
    }
    // the second operand (in edx or ecx when shifted); the shifter's carry put in C when asked for, if it gives one
    Opnd operand2(const Op &o, bool want_carry) {
        if (o.imm) {
            if (want_carry && o.imm_carry >= 0) a.movi8(flag(B_C), o.imm_carry);
            return {Opnd::IMM, o.immv};
        }
        if (o.sreg) {
            // the amount: the register's low byte. 32 and more shift everything out, which 64-bit shifts do up to 63
            load(o, DX, o.rm);
            if (o.rs == 15) a.movi(CX, o.pc_read & 0xff);
            else a.ext(X::Asm::ZX8, CX, reg(o.rs));
            u32 bit = 31;
            if (o.sh == 3) {
                a.shift_cl(X::ROR, DX);
            } else {
                a.movi(R8, 63);
                a.alu(X::CMP, CX, R8);
                a.cmov(X::cA, CX, R8);
                if (o.sh == 0) {
                    a.shift_cl(X::SHL, DX, true), bit = 32;
                } else {
                    a.shift(X::SHL, DX, 32, true);
                    a.shift_cl(o.sh == 1 ? X::SHR : X::SAR, DX, true);
                }
            }
            if (want_carry) {  // (an amount of 0 leaves the carry as it was)
                a.test(CX, CX);
                const u32 none = jcc(X::cE);
                a.bti(DX, bit, true);
                a.setcc(X::cB, flag(B_C));
                bind(none);
            }
            if (o.sh == 1 || o.sh == 2) a.shift(X::SHR, DX, 32, true);
            return {Opnd::REG, DX};
        }
        if (o.sh == 0 && o.amt == 0) return plain(o, o.rm);
        load(o, CX, o.rm);
        if (o.sh == 3 && o.amt == 0) {  // rrx
            carry_to_cf(false);
            a.shift(X::RCR, CX, 1);
            if (want_carry) a.setcc(X::cB, flag(B_C));
            return {Opnd::REG, CX};
        }
        if (!o.amt) {  // (by 32)
            if (o.sh == 1) {
                if (want_carry) a.bti(CX, 31), a.setcc(X::cB, flag(B_C));
                return {Opnd::IMM, 0};
            }
            a.shift(X::SAR, CX, 31);
            if (want_carry) a.bti(CX, 0), a.setcc(X::cB, flag(B_C));
            return {Opnd::REG, CX};
        }
        static const X::Shift k_shift[4] = {X::SHL, X::SHR, X::SAR, X::ROR};
        a.shift(k_shift[o.sh], CX, o.amt);  // (its carry flag is the last bit out, and a rotation's the top bit: as the guest's)
        if (want_carry) a.setcc(X::cB, flag(B_C));
        return {Opnd::REG, CX};
    }
    void store_flags(u32 need, Host kind) {
        if (need & FN) a.setcc(X::cS, flag(B_N));
        if (need & FZ) a.setcc(X::cE, flag(B_Z));
        if (kind != H_NZ) {
            if (need & FC) a.setcc(kind == H_SUB ? X::cAE : X::cB, flag(B_C));
            if (need & FV) a.setcc(X::cO, flag(B_V));
        }
        host = kind;
    }
    // (a result for the pc is left in eax)
    void emit_dp(const Op &o) {
        const u32 op = o.op;
        const bool test = op >= 8 && op <= 11, arith = (op >= 2 && op <= 7) || op == 10 || op == 11;
        const bool sf = o.s && o.fl_need;
        if (test && !sf) return;
        if (arith) {
            Opnd b = operand2(o, false), n = plain(o, o.rn);
            const bool sub = op != 4 && op != 5 && op != 11, with_c = op >= 5 && op <= 7;
            if (op == 3 || op == 7) std::swap(b, n);
            const X::Alu hop = op == 10 ? X::CMP : with_c ? (sub ? X::SBB : X::ADC) : sub ? X::SUB : X::ADD;
            if (b.kind == Opnd::IMM && n.kind == Opnd::MEM && !with_c && (op == 10 || (!test && o.rd == n.v))) {
                a.alui(hop, reg(n.v), b.v);
            } else {
                u32 d = AX;
                if (n.kind == Opnd::REG) d = n.v;  // (reversed)
                else get(AX, n);
                if (with_c) carry_to_cf(sub);
                alu(hop, d, b);
                if (!test) {
                    if (o.rd == 15) get(AX, {Opnd::REG, d});
                    else a.mov(reg(o.rd), d);
                }
            }
            if (sf) store_flags(o.fl_need, sub ? H_SUB : H_ADD);
            return;
        }
        Opnd b = operand2(o, sf && (o.fl_need & FC));
        if (op == 13 || op == 15) {
            if (b.kind == Opnd::IMM) {
                const u32 v = op == 13 ? b.v : ~b.v;
                if (o.rd == 15) a.movi(AX, v);
                else a.movi(reg(o.rd), v);
                if (sf && (o.fl_need & FN)) a.movi8(flag(B_N), v >> 31);
                if (sf && (o.fl_need & FZ)) a.movi8(flag(B_Z), v == 0);
                return;
            }
            const u32 d = o.rd == 15 || b.kind == Opnd::MEM ? AX : b.v;
            get(d, b);
            if (op == 15) a.not_(d);
            if (o.rd != 15) a.mov(reg(o.rd), d);
            if (sf) a.test(d, d), store_flags(o.fl_need, H_NZ);
            return;
        }
        load(o, AX, o.rn);
        if (op == 14) {
            if (b.kind == Opnd::IMM) b.v = ~b.v;
            else if (b.kind == Opnd::MEM) get(CX, b), b = {Opnd::REG, CX}, a.not_(CX);
            else a.not_(b.v);
        }
        alu(op == 1 || op == 9 ? X::XOR : op == 12 ? X::OR : X::AND, AX, b);
        if (!test && o.rd != 15) a.mov(reg(o.rd), AX);
        if (sf) store_flags(o.fl_need, H_NZ);
    }
    void emit_mul(const Op &o) {
        load(o, AX, o.rm);
        if (o.rs == 15) a.movi(CX, o.pc_read), a.imul(AX, CX);
        else a.imul(AX, reg(o.rs));
        if (o.acc) alu(X::ADD, AX, plain(o, o.rn));
        a.mov(reg(o.rd), AX);
        if (o.s && o.fl_need) a.test(AX, AX), store_flags(o.fl_need, H_NZ);
    }
    void pair(u32 lo, u32 hi) {  // the two registers as one number in rdx (uses rcx)
        a.mov(CX, reg(lo));
        a.mov(DX, reg(hi));
        a.shift(X::SHL, DX, 32, true);
        a.alu(X::OR, DX, CX, true);
    }
    void emit_mull(const Op &o) {  // rd high, rn low
        if (o.sgn) a.movsxd(AX, reg(o.rm)), a.movsxd(CX, reg(o.rs));
        else a.mov(AX, reg(o.rm)), a.mov(CX, reg(o.rs));
        a.imul(AX, CX, true);
        if (o.acc) pair(o.rn, o.rd), a.alu(X::ADD, AX, DX, true);
        if (o.s && o.fl_need) a.test(AX, AX, true), store_flags(o.fl_need, H_NZ), host = H_NONE;
        a.mov(reg(o.rn), AX);
        a.shift(X::SHR, AX, 32, true);
        a.mov(reg(o.rd), AX);
    }

    // ---- memory
    // the page of the address in edx into rax (the slow path if there is none), its offset there into ecx
    void page_of(bool write, u32 mask, Slow &sl) {
        a.mov(AX, DX);
        a.shift(X::SHR, AX, 12);
        a.mov(AX, X::Mem{(u8)(write ? PTW : PT), 0, (int)AX, 3}, true);
        a.test(AX, AX, true);
        sl.from.push_back(jcc(X::cE));
        a.mov(CX, DX);
        a.alui(X::AND, CX, mask);
    }
    void add(u32 d, s32 v) {
        if (v) a.alui(X::ADD, d, (u32)v);
    }
    // the address used in edx, and the one a writeback leaves in r10d
    void address(const Op &o) {
        if (o.base_const) return a.movi(DX, o.target);
        load(o, DX, o.rn);
        if (o.imm) {
            const s32 by = o.up ? (s32)o.immv : -(s32)o.immv;
            if (o.pre) add(DX, by);
            if (o.wb) a.mov(R10, DX);
            if (o.wb && !o.pre) add(R10, by);
            return;
        }
        load(o, CX, o.rm);
        const u32 amt = o.amt ? o.amt : (o.sh == 1 || o.sh == 2 ? 32u : 0u);
        if (o.pre && o.up && o.sh == 0 && amt <= 3) {
            a.lea(DX, X::Mem{(u8)DX, 0, (int)CX, (u8)amt});
            if (o.wb) a.mov(R10, DX);
            return;
        }
        static const X::Shift k_shift[4] = {X::SHL, X::SHR, X::SAR, X::ROR};
        const bool none = amt == 32 && o.sh == 1;
        if (amt && !none) a.shift(k_shift[o.sh], CX, amt == 32 ? 31 : amt);
        a.mov(R10, DX);
        if (!none) a.alu(o.up ? X::ADD : X::SUB, R10, CX);
        if (o.pre) a.mov(DX, R10);
    }
    void emit_mem(const Op &o) {
        Slow sl;
        address(o);
        const u32 mask = o.size == 4 ? 0xffc : o.size == 2 ? 0xffe : 0xfff;
        if (o.load) {
            if (o.wb) a.mov(reg(o.rn), R10);
            if (o.size == 4 && !o.base_const) test8(DX, 3), sl.from.push_back(jcc(X::cNE));  // (read rotated)
            if (o.size == 2 && !arm9) test8(DX, 1), sl.from.push_back(jcc(X::cNE));
            page_of(false, mask, sl);
            const X::Mem m{(u8)AX, 0, (int)CX, 0};
            if (o.size == 4) a.mov(AX, m);
            else a.ext(o.size == 2 ? (o.sx ? X::Asm::SX16 : X::Asm::ZX16) : (o.sx ? X::Asm::SX8 : X::Asm::ZX8), AX, m);
            const u32 back = here();
            if (o.rd == 15) exit_dyn(o.interwork, false);
            else a.mov(reg(o.rd), AX);
            sl.body = [=, this] {
                call(o.size == 4 ? F_LD32 : o.size == 2 ? (o.sx ? F_LDS16 : F_LD16) : (o.sx ? F_LDS8 : F_LD8));
                back_to(back);
            };
        } else {
            if (o.rd == 15) a.movi(R8, o.pc_read + 4);
            else a.mov(R8, reg(o.rd));
            if (o.wb) a.mov(reg(o.rn), R10);
            page_of(true, mask, sl);
            const X::Mem m{(u8)AX, 0, (int)CX, 0};
            if (o.size == 4) a.mov(m, R8);
            else if (o.size == 2) a.store16(m, R8);
            else a.store8(m, R8);
            const u32 back = here();
            sl.body = [=, this] {
                call(o.size == 4 ? F_ST32 : o.size == 2 ? F_ST16 : F_ST8);
                leave_if(o);
                back_to(back);
            };
        }
        slow.push_back(std::move(sl));
    }
    void buffer(u32 d) { a.lea(d, at(OFF(jc.buf)), true); }
    void store_list(const Op &o, u32 list, u32 to) {
        s32 k = 0;
        for (u32 i = 0; i < 16; i++) {
            if (!(list >> i & 1)) continue;
            if (i == 15) a.movi(X::Mem{(u8)to, k}, o.addr + 12);
            else a.mov(CX, reg(i)), a.mov(X::Mem{(u8)to, k}, CX);
            k += 4;
        }
    }
    void list_base(const Op &o) {  // the writeback
        if (!o.wb || (o.load && (o.list >> o.rn & 1))) return;
        a.alui(X::ADD, reg(o.rn), (u32)o.wb_off);
    }
    void emit_user_multi(const Op &o) {  // by way of the buffer: r8 on from where that mode keeps them
        a.mov(DX, reg(o.rn));
        if (o.wb_in) a.mov(AX, DX), add(AX, o.wb_off), a.mov(at(OFF(jc.buf) + 60), AX);
        add(DX, o.start_off);
        // (a base among what it stores: the ARM7 stores the new one, unless it's the first)
        const bool early = o.wb && (o.load || (!arm9 && (o.list & ((1u << o.rn) - 1))));
        if (early) list_base(o);
        if (!o.load) {
            if (o.list & 0xff) buffer(AX), store_list(o, o.list & 0xff, AX);
            if (o.wb && !early) list_base(o);
            a.movi(R8, o.list);
            call(F_STMU);
            return leave_if(o);
        }
        a.movi(R8, o.list);
        call(F_LDMU);
        u32 from = OFF(jc.buf);
        for (u32 i = 0; i < 8; i++)
            if (o.list >> i & 1) a.mov(CX, at(from)), a.mov(reg(i), CX), from += 4;
        if (o.wb_in) a.mov(CX, at(OFF(jc.buf) + 60)), a.mov(reg(o.rn), CX);
    }
    void emit_multi(const Op &o) {
        if (o.user) return emit_user_multi(o);
        Slow sl;
        const u32 n = __builtin_popcount(o.list);
        a.mov(DX, reg(o.rn));
        add(DX, o.start_off);
        page_of(!o.load, 0xffc, sl);
        if (n > 1) {
            a.lea(R9, X::Mem{(u8)CX, (s32)(4 * n - 1)});
            a.bti(R9, 12);
            sl.from.push_back(jcc(X::cB));  // (over the page's end)
        }
        a.alu(X::ADD, AX, CX, true);
        const u32 body = here();
        if (o.load) {
            if (o.wb_in) a.mov(R11, reg(o.rn)), add(R11, o.wb_off);
            s32 k = 0;
            for (u32 i = 0; i < 16; i++) {
                if (!(o.list >> i & 1)) continue;
                const X::Mem m{(u8)AX, k};
                if (i == 15) a.mov(AX, m);
                else a.mov(CX, m), a.mov(reg(i), CX);
                k += 4;
            }
            if (o.wb_in) a.mov(reg(o.rn), R11);
        } else {
            store_list(o, o.list, AX);
        }
        list_base(o);
        if (o.load && (o.list & 0x8000)) exit_dyn(o.interwork, o.thumb);
        const u32 back = here();
        sl.body = [=, this] {
            if (o.load) {
                a.movi(R8, n);
                call(F_LDM);
                buffer(AX);
                back_to(body);
            } else {
                buffer(AX);
                store_list(o, o.list, AX);
                list_base(o);
                a.movi(R8, n);
                call(F_STM);
                leave_if(o);
                back_to(back);
            }
        };
        slow.push_back(std::move(sl));
    }
    void emit_dual(const Op &o) {
        address(o);
        if (!o.load)
            for (u32 i = 0; i < 2; i++) load(o, AX, o.rd + i), a.mov(at(OFF(jc.buf) + 4 * i), AX);
        if (o.wb) a.mov(reg(o.rn), R10);
        a.movi(R8, 2);
        call(o.load ? F_LDM : F_STM);
        if (!o.load) return leave_if(o);
        for (u32 i = 0; i < 2; i++) a.mov(AX, at(OFF(jc.buf) + 4 * i)), a.mov(reg(o.rd + i), AX);
    }
    void emit_msr(const Op &o) {
        if (o.imm) a.movi(DX, o.immv);
        else load(o, DX, o.rm);
        if (o.op != 1) {
            a.movi(R8, o.op);
            call(F_MSR, true);
            return leave_if(o);
        }
        // the mode kept, and no interrupt let in or none waiting: nothing else happens
        Slow sl;
        a.mov(AX, at(OFF(cpsr)));
        a.alu(X::XOR, AX, DX);
        test8(AX, 0x3f);
        sl.from.push_back(jcc(X::cNE));
        test8(DX, 0x80);
        const u32 off = jcc(X::cNE);
        a.mov(CX, at(OFF(ie)));
        a.rm(X::AND << 3 | 3, CX, at(OFF(iflags)));
        sl.from.push_back(jcc(X::cNE));
        bind(off);
        a.store8(at(OFF(cpsr)), DX);
        const u32 back = here();
        sl.body = [=, this] {
            a.movi(R8, o.op);
            call(F_MSR, true);
            leave_if(o);
            back_to(back);
        };
        slow.push_back(std::move(sl));
    }

    // ---- the ARMv5E's multiplies and saturating sums
    u32 fits(u32 r) {  // a branch taken when the 64 bits are a 32-bit number
        a.movsxd(DX, r);
        a.alu(X::CMP, DX, r, true);
        return jcc(X::cE);
    }
    void set_q() { a.alui(X::OR, at(OFF(cpsr)), 0x08000000); }
    void emit_smul(const Op &o) {
        const bool x = o.immv & 1, y = o.immv & 2;
        a.ext(X::Asm::SX16, CX, at(o.rs * 4 + (y ? 2 : 0)));
        if (o.op == 1) {
            a.movsxd(AX, reg(o.rm));
            a.movsxd(CX, CX);
            a.imul(AX, CX, true);
            a.shift(X::SAR, AX, 16, true);
            if (x) return a.mov(reg(o.rd), AX);
        } else {
            a.ext(X::Asm::SX16, AX, at(o.rm * 4 + (x ? 2 : 0)));
            a.imul(AX, CX);
            if (o.op == 3) return a.mov(reg(o.rd), AX);
            a.movsxd(AX, AX);
        }
        if (o.op == 2) {
            pair(o.rn, o.rd);
            a.alu(X::ADD, AX, DX, true);
            a.mov(reg(o.rn), AX);
            a.shift(X::SHR, AX, 32, true);
            a.mov(reg(o.rd), AX);
            return;
        }
        a.movsxd(CX, reg(o.rn));
        a.alu(X::ADD, AX, CX, true);
        const u32 ok = fits(AX);
        set_q();
        bind(ok);
        a.mov(reg(o.rd), AX);
    }
    void saturate(u32 r) {
        const u32 ok = fits(r);
        a.shift(X::SAR, r, 63, true);
        a.alui(X::XOR, r, 0x7fffffff);
        set_q();
        bind(ok);
    }
    void emit_qadd(const Op &o) {
        a.movsxd(AX, reg(o.rm));
        a.movsxd(CX, reg(o.rn));
        if (o.op & 2) {
            a.alu(X::ADD, CX, CX, true);
            saturate(CX);
            a.movsxd(CX, CX);
        }
        a.alu(o.op & 1 ? X::SUB : X::ADD, AX, CX, true);
        saturate(AX);
        a.mov(reg(o.rd), AX);
    }

    // a branch taken when the condition does not hold
    u32 unless(u32 cond) {
        static const u8 k_sub[14] = {X::cE, X::cNE, X::cAE, X::cB, X::cS, X::cNS, X::cO, X::cNO, X::cA, X::cBE, X::cGE, X::cL, X::cG, X::cLE};
        static const u8 k_add[14] = {X::cE, X::cNE, X::cB, X::cAE, X::cS, X::cNS, X::cO, X::cNO, 0xff, 0xff, X::cGE, X::cL, X::cG, X::cLE};
        const u8 cc = host == H_SUB ? k_sub[cond] : host == H_ADD ? k_add[cond] : host == H_NZ && (cond < 2 || cond == 4 || cond == 5) ? k_sub[cond] : 0xff;
        if (cc != 0xff) return jcc((X::Cc)(cc ^ 1));
        const bool odd = cond & 1;
        if (cond < 8) {
            static const u8 k_byte[4] = {B_Z, B_C, B_N, B_V};
            a.alu8i(X::CMP, flag(k_byte[cond >> 1]), 0);
            return jcc(odd ? X::cNE : X::cE);
        }
        a.rm(0x8A, AX, flag(cond < 10 ? B_C : B_N));  // mov al, ...
        if (cond < 10) return a.alu8(X::CMP, AX, flag(B_Z)), jcc(odd ? X::cA : X::cBE);
        if (cond < 12) return a.alu8(X::CMP, AX, flag(B_V)), jcc(odd ? X::cE : X::cNE);
        a.alu8(X::XOR, AX, flag(B_V));
        a.alu8(X::OR, AX, flag(B_Z));
        return jcc(odd ? X::cE : X::cNE);
    }
    void emit_op(const Op &o, bool idle) {
        u32 skip = ~0u;
        if (o.cond != 14) skip = unless(o.cond);
        host = H_NONE;
        switch (o.kind) {
        case K_NOP: break;
        case K_DP:
            emit_dp(o);
            if (o.back) {
                a.mov(DX, AX);
                call(F_RETURN, true);
                to_stub(S_DYN);
                break;
            }
            if (o.ends) exit_dyn(false, o.thumb);  // (a sum to the pc: a table of jumps)
            break;
        case K_MUL: emit_mul(o); break;
        case K_MULL: emit_mull(o); break;
        case K_CLZ:
            a.bsr(AX, reg(o.rm));
            a.movi(CX, 63);
            a.cmov(X::cE, AX, CX);
            a.alui(X::XOR, AX, 31);
            a.mov(reg(o.rd), AX);
            break;
        case K_MRS:
            if (o.op) a.mov(CX, at(OFF(spsr)));
            else whole_cpsr(CX);
            a.mov(reg(o.rd), CX);
            break;
        case K_MEM: emit_mem(o); break;
        case K_MULTI: emit_multi(o); break;
        case K_DUAL: emit_dual(o); break;
        case K_MSR: emit_msr(o); break;
        case K_SMUL: emit_smul(o); break;
        case K_QADD: emit_qadd(o); break;
        case K_CP:
            if (!o.load) load(o, R8, o.rd);
            a.movi(DX, o.raw);
            call(o.load ? F_CP : F_CPW);
            if (o.load) a.mov(reg(o.rd), AX);
            else leave_if(o);
            break;
        case K_SWP:
            load(o, R8, o.rm);
            load(o, DX, o.rn);
            a.movi(R9, o.size);
            call(F_SWP);
            a.mov(reg(o.rd), AX);
            break;
        case K_SWI: {  // the BIOS
            a.movi(DX, o.immv);
            a.movi(R8, o.addr);
            a.movi(R9, o.thumb ? 2 : 4);
            call(F_SWI, true);
            a.test(AX, AX);
            to_stub_if(X::cNE, S_EXIT);
            break;
        }
        case K_B:
            if (o.link) a.movi(reg(14), o.thumb ? (o.addr + 2) | 1 : o.addr + 4);
            if (o.to_thumb != o.thumb) set_thumb_bit(o.to_thumb);
            exit_static(o.target | (o.to_thumb ? 1 : 0), idle);
            break;
        case K_BL2:
            a.mov(AX, reg(14));
            add(AX, (s32)o.immv);
            a.movi(reg(14), (o.addr + 2) | 1);
            if (!o.to_thumb) set_thumb_bit(false);
            exit_dyn(false, o.to_thumb);
            break;
        case K_BX:
            load(o, AX, o.rm);
            if (o.link) a.movi(reg(14), o.thumb ? (o.addr + 2) | 1 : o.addr + 4);
            exit_dyn(o.interwork, o.thumb);
            break;
        default:
            a.movi(reg(15), o.addr);
            a.movi(DX, o.raw);
            call(o.thumb ? F_THUMB : F_ARM, true);
            if (o.ends) {
                to_stub(S_EXIT);
            } else {
                a.test(AX, AX);
                to_stub_if(X::cNE, S_EXIT);
            }
            break;
        }
        if (skip != ~0u) bind(skip), host = H_NONE;
    }
    void finish() {
        // the slow paths: out of the block's way
        for (Slow &sl : slow) {
            for (u32 f : sl.from) bind(f);
            sl.body();
        }
    }
};

// ---------------------------------------------------------------- the code around the blocks
void place(State &s, Em &em, u8 *at_rw, u8 *at_rx) {
    for (const Em::StubRef &r : em.stubs) {
        const s32 d = (s32)(s.stub[r.stub] - (at_rx + r.at + 4));
        memcpy(&em.a.text[r.at], &d, 4);
    }
    memcpy(at_rw, em.a.text.data(), em.size());
}

void make_stubs(State &s, Cpu &any) {
    Em m;
    X::Asm &a = m.a;
    m.c = &any;
    std::vector<std::pair<u32, u32>> local;  // (a branch, the stub it goes to)
    u32 at[S_COUNT] = {};
    auto go = [&](u32 stub) { local.push_back({m.jump(), stub}); };
    auto go_if = [&](X::Cc c, u32 stub) { local.push_back({m.jcc(c), stub}); };
    static const u8 k_kept[6] = {X::EBX, X::EBP, 12, 13, 14, 15};
    // enter(Cpu *, code)
    for (u32 r : k_kept) a.lead(0, 0x50 | (r & 7), false, 0, 0, r);  // push
    a.alui(X::SUB, X::ESP, 40, true);  // (what is called has 32 bytes to use there on Windows, and the stack on a multiple of 16)
#ifdef _WIN32
    a.mov(CPU, X::ECX, true), a.mov(AX, X::EDX, true);
#else
    a.mov(CPU, X::EDI, true), a.mov(AX, X::ESI, true);
#endif
    a.mov(PT, Em::at(OFF(pt)), true);
    a.mov(PTW, Em::at(OFF(jc.ptw)), true);
    a.mov(SLOTS, Em::at(OFF(jc.slots)), true);
    m.sync_in(true);
    a.rr(0xFF, 4, AX);  // jmp rax
    at[S_EXIT] = m.here();
    m.sync_out(true);
    a.alui(X::ADD, X::ESP, 40, true);
    for (int i = 5; i >= 0; i--) a.lead(0, 0x58 | (k_kept[i] & 7), false, 0, 0, k_kept[i]);  // pop
    a.ret();
    at[S_MISS] = m.here();
    a.mov(Em::at(OFF(jc.link)), R10);
    at[S_STOP] = m.here();
    a.mov(CX, Em::at(OFF(jc.slot_key)), true);
    a.mov(CX, X::Mem{(u8)CX, 0, (int)R10, 2});
    a.alui(X::AND, CX, ~1u);
    a.mov(Em::reg(15), CX);
    go(S_EXIT);
    at[S_IDLE] = m.here();
    a.movi(Em::at(OFF(jc.idle)), 1);
    go(S_STOP);
    at[S_DYN] = m.here();
    if (s.nochain) {
        go(S_EXIT);
    } else {
        a.test(BUD, BUD, true);
        go_if(X::cS, S_EXIT);
        a.mov(DX, AX);
        a.shift(X::SHR, DX, 1);
        a.ext(X::Asm::ZX16, DX, DX);
        a.shift(X::SHL, DX, 4);
        a.mov(CX, Em::at(OFF(jc.jt)), true);
        a.alu(X::ADD, DX, CX, true);
        a.alu(X::CMP, AX, X::Mem{(u8)DX, 0});
        go_if(X::cNE, S_EXIT);
        m.jump_to({(u8)DX, 8});
    }
    for (bool full : {true, false}) {
        at[full ? S_FULL : S_CALL] = m.here();
        a.alui(X::SUB, X::ESP, 40, true);
        m.sync_out(full);
#ifdef _WIN32
        a.mov(X::ECX, CPU, true);
#else
        a.mov(X::ESI, X::EDX), a.mov(X::EDX, R8), a.mov(X::ECX, R9), a.mov(X::EDI, CPU, true);
#endif
        a.rr(0xFF, 2, AX);  // call rax
        m.sync_in(full);
        a.alui(X::ADD, X::ESP, 40, true);
        a.ret();
    }
    for (auto &l : local) m.bind(l.first, at[l.second]);
    memcpy(s.rw, a.text.data(), m.size());
    for (u32 i = 0; i < S_COUNT; i++) s.stub[i] = s.rx + at[i];
    s.base = s.used = (m.size() + 63) & ~(size_t)63;
    s.enter = (void (*)(Cpu *, void *))s.rx;
}
