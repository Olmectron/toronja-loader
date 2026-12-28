// The translator: a guest function as x86-64 code, for a PC. emit.cpp is the same for AArch64, and both start from the same analysis
// (program.cpp); this one is a good deal simpler, on purpose:
//   - The guest's registers and flags stay in the CPU struct: an instruction loads what it reads and stores what it writes. A PC's
//     processor forwards a store to the next load in a few cycles and runs at ten times or more the 3DS's clock, so what the console needs
//     (registers of its own, brought up to date around each call) isn't worth its price here. Everything being always up to date, code that
//     keeps to no calling convention (Program::safe) needs next to nothing special either.
//   - Only the flags something reads later are stored (Program::liveness), and none when the next instruction is the branch that reads them.
//   - What is rare (the parallel adds, saturated halves, vectors of the VFP's short kind) goes to the runtime's interpreter for that one
//     instruction (RT_STEP): the registers are already where it looks for them.
//
// The code's own convention: rbx is the CPU struct + 128 (one byte reaches all of it), rsi the guest's memory, rdi the address of
// rt_preempt_flag, all three kept by every function called; edx says how a function is entered (0, IN_ANOTHER, or a return point's
// number). A frame is always 0x28 bytes, the 32 that Windows' convention gives to a called function and the return address of the guest
// (lr0): one unwind record serves for the whole text. The runtime comes in through each function's entry, 12 bytes before it, which goes
// through the code emit_enter makes. The convention towards the runtime is Windows' on every system (cpu.h, GUEST_ABI).
#ifdef TRANSLATOR_X64
#include <algorithm>
#include <bit>

#include "emit.h"
#include "x64.h"

namespace translator {
namespace {
using namespace x64;

constexpr s32 BIAS = 128;
constexpr Mem cpu(u32 at) { return {EBX, (s32)at - BIAS}; }
constexpr Mem NF_ = cpu(64), ZF_ = cpu(68), CF_ = cpu(72), VF_ = cpu(76), QF_ = cpu(80), FPSCR = cpu(88), PC = cpu(92), TLS = cpu(224), PAD = cpu(228);
constexpr Mem s_(u32 n) { return cpu(96 + 4 * n); }
constexpr Mem LR0 = {ESP, 0x20};
constexpr u32 FRAME = 0x28, IN_ANOTHER = 0x80000000;
constexpr u32 sreg(u32 v, u32 x) { return v * 2 + x; }
constexpr Mem guest(u32 r, s32 off = 0) { return {ESI, off, (int)r}; }

// why a function can't be translated
struct Unsupported {};

struct Fn {
    Program &p;
    const Walk &w;
    const u32 index, key;
    const bool safe;

    // the code: the body, and the stubs its unlikely branches go to, which follow it
    enum Jump : u8 { JMP_, JCC, FAR };  // e9 and a distance, 0f 8x and a distance (made short when they can be), a distance alone (to a table)
    struct Part : Asm {
        struct Fix {
            u32 at;    // where the instruction begins; FAR: where its 4 bytes are
            u32 to;    // the label
            u32 from;  // FAR: the label the distance is from; NOWHERE: from the end of the 4 bytes
            Jump kind;
        };
        std::vector<Fix> fixes;
        std::vector<Ref> refs;
    } body, cold;
    Part *a = &body;
    std::vector<u32> labels;  // where each is: its byte, with COLD or'ed in for the stubs
    static constexpr u32 COLD = 1u << 31, NOWHERE = ~0u;
    u32 ret = 0;
    std::vector<u32> resumes;  // safe: the instructions (by number in the list) calls return to
    std::vector<u8> lo;        // the flags live after each instruction
    std::vector<u8> target;    // whether anything but the instruction before goes to each

    // the host's flags as the last instruction left them, for the branch right after it
    enum Host : u8 { NONE, LOGIC, SUM, DIFF } host = NONE;
    int next_cond = -1;  // that branch's condition, and the flags live after it
    u32 next_live = 0;
    bool need_lr0 = false;

    Fn(Program &p, const Walk &w, u32 index) : p(p), w(w), index(index), key(w.key), safe(p.is_safe(w.start)) {}

    // ------------------------------------------------------------ text
    u32 label() { return labels.push_back(NOWHERE), labels.size() - 1; }
    void put(u32 l) { labels[l] = a->text.size() | (a == &cold ? COLD : 0); }
    void jmp(u32 l) { a->fixes.push_back({(u32)a->text.size(), l, NOWHERE, JMP_}), a->byte(0xE9), a->word(0); }
    void jcc(Cc c, u32 l) { a->fixes.push_back({(u32)a->text.size(), l, NOWHERE, JCC}), a->byte(0x0F), a->byte(0x80 | c), a->word(0); }
    void far(u32 l, u32 from) { a->fixes.push_back({(u32)a->text.size(), l, from, FAR}), a->word(0); }
    void ref(Ref::Kind kind, u32 to) { a->refs.push_back({(u32)a->text.size(), to, kind}), a->word(0); }
    template <class Work> void aside(Work work) { a = &cold, work(), a = &body; }  // (never one inside another)
    u32 L(u32 addr) const {  // the label of the instruction at addr
        const int k = w.at(p.img, addr);
        if (k < 0) throw Unsupported();
        return k;
    }

    static u32 pcval(const Ins &i, u32 extra = 0) { return i.thumb ? i.addr + 4 : (i.addr & ~3u) + 8 + extra; }
    static Mem g(u32 n) {  // where guest register n is; 15: what a write to pc goes to
        if (n > 15) throw Unsupported();
        return n == 15 ? PC : cpu(4 * n);
    }
    void get(const Ins &i, u32 r, u32 n, u32 extra = 0) { n == 15 ? a->movi(r, pcval(i, extra)) : a->mov(r, g(n)); }
    void op(const Ins &i, Alu o, u32 r, u32 n, u32 extra = 0) { n == 15 ? a->alui(o, r, pcval(i, extra)) : a->alu(o, r, g(n)); }
    void set(u32 n, u32 r) { a->mov(g(n), r); }

    // ------------------------------------------------------------ calls of the runtime
    void arg_cpu() { a->lea(ECX, {EBX, -BIAS}, true); }
    void runtime(Import f) { a->byte(0xFF), a->byte(0x15), ref(Ref::RUNTIME, f); }
    void step(const Ins &i) {  // the interpreter, for this instruction alone
        if (i.kind != OP) throw Unsupported();
        arg_cpu(), a->movi(EDX, i.addr | i.thumb), runtime(RT_STEP);
    }

    // ------------------------------------------------------------ flags
    void carry_in(bool borrow) {  // the host's carry from the guest's (borrow: the other way round, as sbb wants it)
        a->alu8i(CMP, CF_, 1);
        if (!borrow) a->byte(0xF5);  // cmc
    }
    static bool host_has(Host h, u32 cond) {
        constexpr u16 all = 0x3FFF, hi_ls = 3 << 8, nz = 3 | 3 << 4;
        return (h == DIFF ? all : h == SUM ? all & ~hi_ls : h == LOGIC ? nz : 0) >> cond & 1;
    }
    static Cc host_cc(Host h, u32 cond) {
        constexpr Cc diff[] = {cE, cNE, cAE, cB, cS, cNS, cO, cNO, cA, cBE, cGE, cL, cG, cLE};
        return h == SUM && (cond == 2 || cond == 3) ? (Cc)(diff[cond] ^ 1) : diff[cond];
    }
    // the live flags from the host's, which an instruction just set; the branch that follows takes them from there
    void set_flags(Host h, u32 live) {
        if (next_cond >= 0 && host_has(h, next_cond)) host = h, live &= next_live;
        if (live & NF) a->setcc(cS, NF_);
        if (live & ZF) a->setcc(cE, ZF_);
        if (h == LOGIC) return;
        if (live & CF) a->setcc(h == DIFF ? cAE : cB, CF_);
        if (live & VF) a->setcc(cO, VF_);
    }
    void branch_if(u32 cond, u32 l) {
        if (host != NONE) return jcc(host_cc(host, cond), l);
        const bool no = cond & 1;
        switch (cond >> 1) {
        case 0: case 1: case 2: case 3: {
            constexpr Mem f[] = {ZF_, CF_, NF_, VF_};
            return a->alu8i(CMP, f[cond >> 1], 0), jcc(no ? cE : cNE, l);
        }
        case 4: return a->ext(Asm::ZX8, EAX, CF_), a->alu8(CMP, EAX, ZF_), jcc(no ? cBE : cA, l);
        case 5: return a->ext(Asm::ZX8, EAX, NF_), a->alu8(CMP, EAX, VF_), jcc(no ? cNE : cE, l);
        default: return a->ext(Asm::ZX8, EAX, NF_), a->alu8(XOR, EAX, VF_), a->alu8(OR, EAX, ZF_), jcc(no ? cNE : cE, l);
        }
    }

    // ------------------------------------------------------------ operand 2 of data processing
    // ecx = rm shifted as an immediate shift says; with want_c the carry out to C
    void shifted(const Ins &i, u32 rm, u32 t, u32 n, bool want_c) {
        get(i, ECX, rm);
        auto c = [&] {
            if (want_c) a->setcc(cB, CF_);
        };
        if (t == 3) {
            if (n) a->shift(ROR, ECX, n);
            else carry_in(false), a->shift(RCR, ECX, 1);
            return c();
        }
        if (!n && t == 0) return;
        if (n) return a->shift(t == 0 ? SHL : t == 1 ? SHR : SAR, ECX, n), c();
        if (want_c) a->bti(ECX, 31), c();  // (by 32)
        t == 1 ? a->movi(ECX, 0) : a->shift(SAR, ECX, 31);
    }
    // ecx = rm shifted by a register's low byte: in 64 bits with the value on top but for LSL's, so that amounts to 63 need no case
    void regshift(const Ins &i, u32 rm, u32 t, u32 rs, bool want_c) {
        get(i, EDX, rm, 4);
        if (rs == 15) a->movi(ECX, pcval(i, 4) & 0xFF);
        else a->ext(Asm::ZX8, ECX, g(rs));
        if (want_c) a->mov(R8, ECX);
        if (t == 3) {
            a->shift_cl(ROR, EDX);
        } else {
            a->movi(EAX, 63), a->alu(CMP, ECX, EAX), a->cmov(cA, ECX, EAX);
            if (t) a->shift(SHL, EDX, 32, true);
            a->shift_cl(t == 0 ? SHL : t == 1 ? SHR : SAR, EDX, true);
        }
        if (want_c) {
            const u32 same = label();
            a->test(R8, R8), jcc(cE, same);
            a->bti(EDX, t ? 31 : 32, !t), a->setcc(cB, CF_);
            put(same);
        }
        if (t == 1 || t == 2) a->shift(SHR, EDX, 32, true);
        a->mov(ECX, EDX);
    }

    // ------------------------------------------------------------ instructions
    void constant(u32 rd, u32 v, u32 lf) {  // rd = v, with N and Z
        a->movi(g(rd), v);
        if (lf & NF) a->movi8(NF_, v >> 31);
        if (lf & ZF) a->movi8(ZF_, !v);
    }
    void ins_dp(const Ins &i, u32 w, u32 live) {
        const u32 op = w >> 21 & 15, rn = w >> 16 & 15, rd = w >> 12 & 15, rm = w & 15;
        const bool test = op >= 8 && op <= 11, logical = (op & 7) < 2 || op >= 12;
        const bool S = w >> 20 & 1 && !(rd == 15 && !test);
        const u32 lf = S ? live : 0;
        if (test && !lf) return;  // a compare whose flags nothing reads
        const bool want_c = logical && lf & CF;
        enum { IMM, REG, IN_ECX } kind;
        u32 v = 0, extra = 0;
        if (w >> 25 & 1) {
            kind = IMM, v = ror(w & 0xFF, (w >> 8 & 15) * 2);
            if (want_c && w >> 8 & 15) a->movi8(CF_, v >> 31);
        } else if (w >> 4 & 1) {
            kind = IN_ECX, extra = 4;
            regshift(i, rm, w >> 5 & 3, w >> 8 & 15, want_c);
        } else if (w >> 5 & 0x7F) {
            kind = IN_ECX;
            shifted(i, rm, w >> 5 & 3, w >> 7 & 31, want_c);
        } else if (rm == 15) {
            kind = IMM, v = pcval(i);
        } else {
            kind = REG;
        }
        auto second = [&](Alu o, u32 r) { kind == IMM ? a->alui(o, r, v) : kind == REG ? a->alu(o, r, g(rm)) : a->alu(o, r, ECX); };
        auto load2 = [&](u32 r) { kind == IMM ? a->movi(r, v) : kind == REG ? a->mov(r, g(rm)) : a->mov(r, ECX); };
        auto done = [&](Host h) {
            if (!test) set(rd, EAX);
            if (lf) set_flags(h, lf);
        };
        constexpr Alu alus[] = {AND, XOR, SUB, SUB, ADD, ADC, SBB, SBB, AND, XOR, CMP, ADD, OR, OR, AND, OR};
        const Alu o = alus[op];
        if (op == 13 || op == 15) {  // mov mvn
            if (kind == IMM) return constant(rd, op == 13 ? v : ~v, lf);
            load2(EAX);
            if (op == 15) a->not_(EAX);
            if (lf & (NF | ZF)) a->test(EAX, EAX);
            return done(LOGIC);
        }
        if (kind == IMM && rd == rn && rd != 15 && !test && op != 3 && op != 7 && op != 5 && op != 6) {  // in place
            a->alui(o, g(rd), op == 14 ? ~v : v);
            if (lf) set_flags(logical ? LOGIC : o == SUB ? DIFF : SUM, lf);
            return;
        }
        if (op == 10 && kind == IMM && rn != 15) return a->alui(CMP, g(rn), v), set_flags(DIFF, lf);
        if (op == 3 || op == 7) {  // rsb rsc
            load2(EAX);
            if (op == 7) carry_in(true);
            this->op(i, o, EAX, rn, extra);
            return done(DIFF);
        }
        get(i, EAX, rn, extra);
        if (op == 5 || op == 6) carry_in(op == 6);
        if (op == 14 && kind != IMM) {
            if (kind == REG) a->mov(ECX, g(rm));
            a->not_(ECX), a->alu(AND, EAX, ECX);
        } else if (op == 14) {
            a->alui(AND, EAX, ~v);
        } else {
            second(o, EAX);
        }
        done(logical ? LOGIC : o == SUB || o == SBB || o == CMP ? DIFF : SUM);
    }

    void load(u32 op, const Mem &m) { op == 0 ? a->mov(EDX, m) : a->ext((Asm::Ext)op, EDX, m); }
    void store(u32 op, const Mem &m) { op == 0 ? a->mov(m, EDX) : op == Asm::ZX8 ? a->store8(m, EDX) : a->store16(m, EDX); }

    void ins_ldst(const Ins &i, u32 w) {
        const bool I = w >> 25 & 1, P = w >> 24 & 1, U = w >> 23 & 1, W = w >> 21 & 1, is_load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, rd = w >> 12 & 15, off = w & 0xFFF, size = w >> 22 & 1 ? Asm::ZX8 : 0;
        u32 v;
        if (!I && rn == 15 && P && !W && is_load && !size && p.img.ro_read(i.addr + 8 + (U ? off : 0u - off), v)) return a->movi(g(rd), v);
        const bool plain = I && !(w >> 5 & 0x7F) && (w & 15) != 15, zero = !I && !off;
        if (I && !plain) shifted(i, w & 15, w >> 5 & 3, w >> 7 & 31, false);
        get(i, EAX, rn);
        const Alu o = U ? ADD : SUB;
        auto move = [&] { !I ? a->alui(o, EAX, off) : plain ? a->alu(o, EAX, g(w & 15)) : a->alu(o, EAX, ECX); };
        s32 at = 0;
        if (P && !zero) {
            if (!I && rn == 13 && !W) at = U ? off : -(s32)off;  // (the stack is never at the ends of memory, where the sum would wrap)
            else move();
        }
        if (is_load) load(size, guest(EAX, at));
        else get(i, EDX, rd), store(size, guest(EAX, at));
        if (!P && !zero) move(), set(rn, EAX);
        else if (P && W && !zero) set(rn, EAX);
        if (is_load) set(rd, EDX);
    }

    void ins_extra(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, I = w >> 22 & 1, W = w >> 21 & 1, is_load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, rd = w >> 12 & 15, sh = w >> 5 & 3, off = (w >> 4 & 0xF0) | (w & 15);
        const bool zero = I && !off;
        const Alu o = U ? ADD : SUB;
        auto move = [&] { I ? a->alui(o, EAX, off) : op(i, o, EAX, w & 15); };
        get(i, EAX, rn);
        if (P && !zero) move();
        auto writeback = [&] {
            if (P && W) set(rn, EAX);
            else if (!P && !zero) move(), set(rn, EAX);
        };
        if (!is_load && sh == 2) {  // ldrd
            const Mem lo = g(rd), hi = g(rd + 1);
            a->mov(EDX, guest(EAX)), a->mov(ECX, guest(EAX, 4));
            writeback();
            a->mov(lo, EDX), a->mov(hi, ECX);
        } else if (!is_load && sh == 3) {  // strd
            g(rd + 1);
            get(i, EDX, rd), a->mov(guest(EAX), EDX), get(i, EDX, rd + 1), a->mov(guest(EAX, 4), EDX);
            writeback();
        } else if (is_load) {
            load(sh == 1 ? Asm::ZX16 : sh == 2 ? Asm::SX8 : Asm::SX16, guest(EAX));
            writeback();
            set(rd, EDX);
        } else {
            get(i, EDX, rd), store(Asm::ZX16, guest(EAX));
            writeback();
        }
    }

    void ins_ldm(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, W = w >> 21 & 1, is_load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, list = w & 0xFFFF, n = std::popcount(list);
        s32 at = U ? (P ? 4 : 0) : (P ? 0 : 4) - 4 * (s32)n;
        get(i, EAX, rn);
        for (u32 r = 0; r < 16; r++) {
            if (!(list >> r & 1)) continue;
            if (is_load) a->mov(EDX, guest(EAX, at)), set(r, EDX);
            else get(i, EDX, r), a->mov(guest(EAX, at), EDX);
            at += 4;
        }
        if (W && !(is_load && list >> rn & 1)) a->alui(U ? ADD : SUB, g(rn), 4 * n);
    }

    void nz64(u32 lf) {  // N and Z of edx:eax
        if (lf & NF) a->bti(EDX, 31), a->setcc(cB, NF_);
        if (lf & ZF) a->mov(ECX, EAX), a->alu(OR, ECX, EDX), a->setcc(cE, ZF_);
    }
    void ins_mul(const Ins &i, u32 w, u32 live) {
        const u32 op = w >> 21 & 7, rd = w >> 16 & 15, rn = w >> 12 & 15, rs = w >> 8 & 15, rm = w & 15;
        const u32 lf = w >> 20 & 1 ? live & (NF | ZF) : 0;
        if (rs == 15 || rm == 15) return step(i);
        a->mov(EAX, g(rm));
        if (op < 2) {
            a->imul(EAX, g(rs));
            if (op) this->op(i, ADD, EAX, rn);
            set(rd, EAX);
            if (lf) a->test(EAX, EAX), a->setcc(cS, NF_), a->setcc(cE, ZF_);
            return;
        }
        if (op == 3) throw Unsupported();
        const Mem lo = g(rn), hi = g(rd);
        a->mul(g(rs), op >= 4 && op & 2);
        if (op == 2) a->alu(ADD, EAX, lo), a->alui(ADC, EDX, 0), a->alu(ADD, EAX, hi), a->alui(ADC, EDX, 0);  // umaal
        else if (op & 1) a->alu(ADD, EAX, lo), a->alu(ADC, EDX, hi);
        a->mov(lo, EAX), a->mov(hi, EDX);
        if (lf && op >= 4) nz64(lf);
    }

    void set_q() { a->movi(QF_, 1); }
    void acc_q(const Ins &i, u32 n) {  // eax += register n, with the Q flag on overflow
        const u32 ok = label();
        op(i, ADD, EAX, n), jcc(cNO, ok), set_q(), put(ok);
    }

    void ins_misc(const Ins &i, u32 w) {
        const u32 op = w >> 21 & 3, op2 = w >> 4 & 15, rd = w >> 12 & 15, rn = w >> 16 & 15, rm = w & 15;
        if (!op2) return op & 1 ? step(i) : w >> 22 & 1 ? a->movi(g(rd), 0x10) : step(i);  // msr mrs
        if ((op2 == 1 || op2 == 2) && op == 1) return get(i, EAX, rm), set(15, EAX);  // bx bxj
        if (op2 == 1 && op == 3) {  // clz
            if (rm == 15) return step(i);
            a->movi(ECX, 63), a->bsr(EAX, g(rm)), a->cmov(cE, EAX, ECX), a->alui(XOR, EAX, 31);
            return set(rd, EAX);
        }
        if (op2 == 3 && op == 1) {  // blx
            get(i, EAX, rm), set(15, EAX);
            return a->movi(g(14), i.thumb ? i.addr + 2 | 1 : i.addr + 4);
        }
        if (op2 == 5 && op < 2) {  // qadd qsub
            const u32 ok = label();
            get(i, EAX, rm), this->op(i, op ? SUB : ADD, EAX, rn), jcc(cNO, ok);
            a->shift(SAR, EAX, 31), a->alui(XOR, EAX, 0x80000000), set_q();
            put(ok);
            return set(rd, EAX);
        }
        if (op2 == 5) return step(i);
        if ((op2 & 9) != 8) throw Unsupported();
        // smlaxy / smulwy smlawy / smlalxy / smulxy
        const bool top_m = w >> 5 & 1, top_s = w >> 6 & 1;
        const u32 rs = w >> 8 & 15;
        if (rm == 15 || rs == 15) return step(i);
        auto half = [&](u32 r, u32 n, bool top) {
            Mem m = g(n);
            m.disp += 2 * top, a->ext(Asm::SX16, r, m);
        };
        half(ECX, rs, top_s);
        if (op == 1) {
            a->movsxd(EAX, g(rm)), a->movsxd(ECX, ECX), a->imul(EAX, ECX, true), a->shift(SAR, EAX, 16, true);
            if (!top_m) acc_q(i, rd);
            return set(rn, EAX);
        }
        half(EAX, rm, top_m), a->imul(EAX, ECX);
        if (op == 2) {
            const Mem lo = g(rd), hi = g(rn);
            a->byte(0x99);  // cdq
            a->alu(ADD, EAX, lo), a->alu(ADC, EDX, hi), a->mov(lo, EAX), a->mov(hi, EDX);
            return;
        }
        if (op == 0) acc_q(i, rd);
        set(rn, EAX);
    }

    void ins_sync(const Ins &i, u32 w) {
        const u32 op = w >> 20 & 0x1F, rn = w >> 16 & 15, rd = w >> 12 & 15, rm = w & 15;
        if (op == 0x10 || op == 0x14) {  // swp swpb
            const u32 size = op == 0x14 ? Asm::ZX8 : 0;
            get(i, EAX, rn), get(i, ECX, rm), load(size, guest(EAX));
            size ? a->store8(guest(EAX), ECX) : a->mov(guest(EAX), ECX);
            return set(rd, EDX);
        }
        if (op < 0x18) throw Unsupported();
        const u32 size = op >= 0x1E ? Asm::ZX16 : op >= 0x1C ? Asm::ZX8 : 0;
        const bool two = op == 0x1A || op == 0x1B;
        get(i, EAX, rn);
        if (op & 1) {
            load(size, guest(EAX));
            if (two) a->mov(ECX, guest(EAX, 4)), a->mov(g(rd + 1), ECX);
            return set(rd, EDX);
        }
        get(i, EDX, rm), store(size, guest(EAX));
        if (two) g(rm + 1), get(i, EDX, rm + 1), a->mov(guest(EAX, 4), EDX);
        a->movi(g(rd), 0);
    }

    void ins_media(const Ins &i, u32 w) {
        const u32 op1 = w >> 20 & 0xFF, op2 = w >> 5 & 7, rn = w >> 16 & 15, rd = w >> 12 & 15, rs = w >> 8 & 15, rm = w & 15;
        const u32 sh = w >> 7 & 31, rot = (w >> 10 & 3) * 8;
        const bool extend = op1 == 0x6A || op1 == 0x6B || op1 == 0x6E || op1 == 0x6F;
        if (extend && op2 == 3) {  // sxtb sxth uxtb uxth, with add
            const Asm::Ext e = op1 == 0x6A ? Asm::SX8 : op1 == 0x6B ? Asm::SX16 : op1 == 0x6E ? Asm::ZX8 : Asm::ZX16;
            if (rm != 15 && !(rot == 24 && (op1 & 1))) {
                Mem m = g(rm);
                m.disp += rot / 8, a->ext(e, EAX, m);
            } else {
                get(i, EAX, rm);
                if (rot) a->shift(ROR, EAX, rot);
                a->ext(e, EAX, EAX);
            }
            if (rn != 15) a->alu(ADD, EAX, g(rn));
            return set(rd, EAX);
        }
        if (op1 == 0x68 && !(op2 & 1)) {  // pkh
            get(i, EAX, rn), get(i, ECX, rm);
            const bool tb = w >> 6 & 1;
            if (tb) a->shift(SAR, ECX, sh ? sh : 31);
            else if (sh) a->shift(SHL, ECX, sh);
            a->alui(AND, EAX, tb ? 0xFFFF0000 : 0xFFFF), a->alui(AND, ECX, tb ? 0xFFFF : 0xFFFF0000), a->alu(OR, EAX, ECX);
            return set(rd, EAX);
        }
        if ((op1 == 0x6B && (op2 == 1 || op2 == 5)) || (op1 == 0x6F && op2 == 5)) {  // rev rev16 revsh
            get(i, EAX, rm), a->bswap(EAX);
            if (op1 == 0x6F) a->shift(SAR, EAX, 16);
            else if (op2 == 5) a->shift(ROL, EAX, 16);
            return set(rd, EAX);
        }
        if (op1 == 0x75 && (op2 < 2 || op2 >= 6) && rm != 15 && rs != 15) {  // smmul smmla smmls (with r: rounding)
            a->movsxd(EAX, g(rm)), a->movsxd(ECX, g(rs)), a->imul(EAX, ECX, true);
            if (op2 >= 6 || rd != 15) {
                get(i, EDX, rd), a->shift(SHL, EDX, 32, true);
                a->alu(op2 >= 6 ? SUB : ADD, EDX, EAX, true), a->mov(EAX, EDX, true);
            }
            if (op2 & 1) a->movi(ECX, 0x80000000), a->alu(ADD, EAX, ECX, true);
            a->shift(SHR, EAX, 32, true);
            return set(rn, EAX);
        }
        if (extend && !(op2 & 1)) {  // ssat usat
            const bool uns = op1 & 4;
            const u32 n = (w >> 16 & 31) + !uns;
            get(i, EAX, rm);
            if (w >> 6 & 1) a->shift(SAR, EAX, sh ? sh : 31);
            else if (sh) a->shift(SHL, EAX, sh);
            if (n < 32) {
                const u32 hi = uns ? (1u << n) - 1 : (1u << (n - 1)) - 1, low = uns ? 0 : ~hi, ok = label();
                a->mov(EDX, EAX);
                a->movi(ECX, hi), a->alu(CMP, EAX, ECX), a->cmov(cG, EAX, ECX);
                a->movi(ECX, low), a->alu(CMP, EAX, ECX), a->cmov(cL, EAX, ECX);
                a->alu(CMP, EDX, EAX), jcc(cE, ok), set_q(), put(ok);
            }
            return set(rd, EAX);
        }
        if ((op1 == 0x70 || op1 == 0x74) && op2 < 4 && rm != 15 && rs != 15) {  // smlad smlsd smuad smusd / smlald smlsld (x: rm's halves crossed)
            const Mem m = g(rm), s = g(rs);
            const u32 x = op2 & 1 ? 2 : 0;
            a->ext(Asm::SX16, EAX, m), a->ext(Asm::SX16, ECX, {s.base, s.disp + (s32)x}), a->imul(EAX, ECX);
            a->ext(Asm::SX16, EDX, {m.base, m.disp + 2}), a->ext(Asm::SX16, ECX, {s.base, s.disp + 2 - (s32)x}), a->imul(EDX, ECX);
            a->movsxd(EAX, EAX), a->movsxd(EDX, EDX), a->alu(op2 & 2 ? SUB : ADD, EAX, EDX, true);
            if (op1 == 0x70) {
                if (rd != 15) a->movsxd(ECX, g(rd)), a->alu(ADD, EAX, ECX, true);
                const u32 ok = label();
                a->movsxd(ECX, EAX), a->alu(CMP, ECX, EAX, true), jcc(cE, ok), set_q(), put(ok);
                return set(rn, EAX);
            }
            const Mem lo = g(rd), hi = g(rn);
            a->mov(EDX, EAX, true), a->shift(SHR, EDX, 32, true);
            a->alu(ADD, EAX, lo), a->alu(ADC, EDX, hi), a->mov(lo, EAX), a->mov(hi, EDX);
            return;
        }
        if (op1 == 0x6C && op2 == 3 && rn == 15) {  // uxtb16
            get(i, EAX, rm);
            if (rot) a->shift(ROR, EAX, rot);
            a->alui(AND, EAX, 0xFF00FF);
            return set(rd, EAX);
        }
        step(i);
    }

    void ins_cp15(const Ins &, u32 w) {
        const bool is_load = w >> 20 & 1;
        const u32 opc1 = w >> 21 & 7, crn = w >> 16 & 15, rt = w >> 12 & 15, opc2 = w >> 5 & 7, crm = w & 15;
        if (is_load && crn == 13 && !crm && opc2 == 3 && !opc1) a->mov(EAX, TLS), set(rt, EAX);
        else if (is_load && !crn) a->movi(g(rt), 0x410fb025);
        else if (is_load || crn != 7) throw Unsupported();
    }

    // ------------------------------------------------------------ VFP: s registers, a d one being two of them side by side
    static Mem v(u32 n, bool dbl) {
        if (dbl) n *= 2;
        if (n > 31) throw Unsupported();
        return s_(n);
    }
    void sign(u32 d, u32 m, bool dbl, bool negate) {  // vneg, vabs
        Mem from = v(m, dbl), to = v(d, dbl);
        if (dbl) a->mov(ECX, from), from.disp += 4;
        a->mov(EAX, from), negate ? a->alui(XOR, EAX, 0x80000000) : a->alui(AND, EAX, 0x7FFFFFFF);
        if (dbl) a->mov(to, ECX), to.disp += 4;
        a->mov(to, EAX);
    }
    void flip(u32 x, bool dbl) {  // xmm x = -x (xmm2 and eax used)
        if (dbl) a->movi(EAX, 0x80000000), a->shift(SHL, EAX, 32, true), a->movqx(2, EAX);
        else a->movi(EAX, 0x80000000), a->movdx(2, EAX);
        a->xorps(x, 2);
    }
    void vfp_op(u32 opc1, bool op, bool dbl, u32 d, u32 n, u32 m) {
        const Mem D = v(d, dbl), N = v(n, dbl), M = v(m, dbl);
        a->fld(0, N, dbl);
        if (opc1 < 2) {  // vmla vmls / vnmls vnmla
            a->sse(Asm::FMUL, 0, M, dbl), a->fld(1, D, dbl);
            if (opc1) flip(1, dbl);
            a->sse(op ? Asm::FSUB : Asm::FADD, 1, 0, dbl);
            return a->fst(D, 1, dbl);
        }
        if (opc1 == 8 && op) throw Unsupported();
        a->sse(opc1 == 2 ? Asm::FMUL : opc1 == 8 ? Asm::FDIV : op ? Asm::FSUB : Asm::FADD, 0, M, dbl);
        if (opc1 == 2 && op) flip(0, dbl);
        a->fst(D, 0, dbl);
    }

    void ins_vfp_dp(const Ins &i, u32 w) {
        const bool dbl = w >> 8 & 1, op = w >> 6 & 1;
        const u32 opc1 = w >> 20 & 0xB, Vd = w >> 12 & 15, Vn = w >> 16 & 15, Vm = w & 15, opc3 = w >> 6 & 3;
        const u32 sd = sreg(Vd, w >> 22 & 1), sm = sreg(Vm, w >> 5 & 1);
        const u32 d = dbl ? Vd : sd, n = dbl ? Vn : sreg(Vn, w >> 7 & 1), m = dbl ? Vm : sm;
        if (opc1 == 0xB && !(opc3 & 1)) throw Unsupported();
        if (opc1 != 0xB && opc1 > 3 && opc1 != 8) throw Unsupported();
        if (opc1 != 0xB || Vn < 2) {
            u32 done = NOWHERE;
            if (d >= (u32)vfp_bank(dbl) && p.img.in_vec(i.addr)) {  // where FPSCR's LEN may be set: a vector is the interpreter's
                const u32 vec = label();
                done = label();
                a->testi(FPSCR, 0x370000), jcc(cNE, vec);
                aside([&] { put(vec), step(i), jmp(done); });
            }
            if (opc1 != 0xB) {
                vfp_op(opc1, op, dbl, d, n, m);
            } else if (Vn == 0 && opc3 == 1) {
                a->mov(EAX, v(m, dbl), dbl), a->mov(v(d, dbl), EAX, dbl);
            } else if (Vn == 0 || opc3 == 1) {
                sign(d, m, dbl, Vn);
            } else {
                a->xorps(0, 0), a->sse(Asm::FSQRT, 0, v(m, dbl), dbl), a->fst(v(d, dbl), 0, dbl);
            }
            if (done != NOWHERE) put(done);
            return;
        }
        if (Vn == 4 || Vn == 5) {  // compares
            a->fld(0, v(d, dbl), dbl);
            if (Vn == 5) a->xorps(1, 1);
            else a->fld(1, v(m, dbl), dbl);
            a->movi(EAX, 0x20000000), a->movi(ECX, 0x60000000), a->movi(EDX, 0x80000000), a->movi(R8, 0x30000000);
            a->ucomis(0, 1, dbl), a->cmov(cE, EAX, ECX), a->cmov(cB, EAX, EDX), a->cmov(cP, EAX, R8);
            a->mov(ECX, FPSCR), a->alui(AND, ECX, 0x0fffffff), a->alu(OR, ECX, EAX), a->mov(FPSCR, ECX);
        } else if (Vn == 7 && opc3 == 3) {
            const Mem to = dbl ? s_(sd) : v(Vd, true), from = dbl ? v(Vm, true) : s_(sm);
            a->xorps(0, 0), a->change(0, from, dbl), a->fst(to, 0, !dbl);
        } else if (Vn == 8) {
            w >> 7 & 1 ? a->movsxd(EAX, s_(sm)) : a->mov(EAX, s_(sm));
            a->xorps(0, 0), a->from_int(0, EAX, dbl), a->fst(v(d, dbl), 0, dbl);
        } else if (Vn == 12 || Vn == 13) {
            if (!(w >> 7 & 1)) return step(i);  // (rounded as FPSCR says)
            const u32 far = label(), done = label();
            a->to_int(EAX, v(m, dbl), dbl);
            Vn == 13 ? a->movsxd(ECX, EAX) : a->mov(ECX, EAX);
            a->alu(CMP, ECX, EAX, true), jcc(cNE, far), a->mov(s_(sd), EAX);
            put(done);
            aside([&] { put(far), step(i), jmp(done); });  // (what doesn't fit: saturated)
        } else {
            throw Unsupported();
        }
    }

    void ins_vfp_xfer(const Ins &i, u32 w) {
        const bool is_load = w >> 20 & 1, dbl = w >> 8 & 1;
        const u32 opc1 = w >> 21 & 7, rt = w >> 12 & 15, Vn = w >> 16 & 15;
        if (!opc1 || (dbl && opc1 == 1)) {
            const u32 n = dbl ? 2 * Vn + (opc1 & 1) : sreg(Vn, w >> 7 & 1);
            if (!is_load) get(i, EAX, rt), a->mov(s_(n), EAX);
            else if (dbl || rt != 15) a->mov(EAX, s_(n)), set(rt, EAX);
            return;
        }
        if (dbl || opc1 != 7) throw Unsupported();
        if (!is_load) {
            if (Vn == 1) get(i, EAX, rt), a->mov(FPSCR, EAX);
        } else if (Vn == 1 && rt == 15) {  // the compare's flags to the CPU's: all four, as what reads them isn't known here
            a->mov(EAX, FPSCR);
            constexpr Mem f[] = {NF_, ZF_, CF_, VF_};
            for (u32 k = 0; k < 4; k++)
                if (flags_live >> k & 1) a->bti(EAX, 31 - k), a->setcc(cB, f[k]);
        } else if (Vn == 1) {
            a->mov(EAX, FPSCR), set(rt, EAX);
        } else {
            a->movi(g(rt), Vn == 0 ? 0x410120b4 : Vn == 8 ? 0x40000000 : 0);
        }
    }
    u32 flags_live = 0;

    void ins_vfp_ldst(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, W = w >> 21 & 1, is_load = w >> 20 & 1, dbl = w >> 8 & 1;
        const u32 rn = w >> 16 & 15, Vd = w >> 12 & 15, bytes = (w & 0xFF) * 4, first = dbl ? 2 * Vd : sreg(Vd, w >> 22 & 1);
        const bool one = P && !W;
        const u32 count = one ? (dbl ? 2 : 1) : dbl ? (w >> 1 & 0x7F) * 2 : w & 0xFF;
        if (!count || first + count > 32 || (!one && P == U)) throw Unsupported();
        s32 at = 0;
        if (one && rn == 15) a->movi(EAX, (i.addr & ~3u) + 8 + (U ? bytes : 0u - bytes));
        else get(i, EAX, rn);
        if (one && rn != 15 && bytes) rn == 13 ? (void)(at = U ? (s32)bytes : -(s32)bytes) : a->alui(U ? ADD : SUB, EAX, bytes);
        if (!one && P) at = -(s32)bytes;
        for (u32 k = 0; k < count; k += dbl ? 2 : 1) {
            const Mem reg = s_(first + k), mem = guest(EAX, at + 4 * k);
            if (is_load) a->mov(EDX, mem, dbl), a->mov(reg, EDX, dbl);
            else a->mov(EDX, reg, dbl), a->mov(mem, EDX, dbl);
        }
        if (!one && W) a->alui(P ? SUB : ADD, g(rn), bytes);
    }

    void ins_vfp_xfer64(const Ins &i, u32 w) {
        const u32 rt2 = w >> 16 & 15, rt = w >> 12 & 15, Vm = w & 15, n = sreg(Vm, w >> 8 & 1 ? 0 : w >> 5 & 1);
        if (n > 30) throw Unsupported();
        if (w >> 20 & 1) a->mov(EAX, s_(n)), a->mov(ECX, s_(n + 1)), set(rt, EAX), set(rt2, ECX);
        else get(i, EAX, rt), get(i, ECX, rt2), a->mov(s_(n), EAX), a->mov(s_(n + 1), ECX);
    }

    // a Thumb instruction's work: nearly all of them are an ARM instruction with fewer choices
    void thumb(const Ins &i, u32 live) {
        const u32 w = i.word, rd = w & 7, rm = w >> 3 & 7, r3 = w >> 6 & 7, r8 = w >> 8 & 7, imm5 = w >> 6 & 31, imm8 = w & 0xFF, top = w >> 12;
        constexpr u32 AL = 0xE0000000;
        if (w >> 11 < 3) return ins_dp(i, AL | 0x01B00000 | rd << 12 | imm5 << 7 | (w >> 11) << 5 | rm, live);  // lsls lsrs asrs
        if (w >> 11 == 3) return ins_dp(i, AL | (w >> 10 & 1) << 25 | (w >> 9 & 1 ? 0x00500000 : 0x00900000) | rm << 16 | rd << 12 | r3, live);
        if (w >> 13 == 1) {  // movs cmp adds subs
            constexpr u32 ops[] = {0x03B00000, 0x03500000, 0x02900000, 0x02500000};
            const u32 op = w >> 11 & 3;
            return ins_dp(i, AL | ops[op] | (op ? r8 << 16 : 0) | (op != 1 ? r8 << 12 : 0) | imm8, live);
        }
        if (w >> 10 == 0x10) {
            const u32 op = w >> 6 & 15;
            if ((op >= 2 && op <= 4) || op == 7) return ins_dp(i, AL | 0x01B00010 | rd << 12 | rm << 8 | (op == 7 ? 3 : op - 2) << 5 | rd, live);
            if (op == 9) return ins_dp(i, AL | 0x02700000 | rm << 16 | rd << 12, live);  // rsbs rd, rm, #0
            if (op == 13) return ins_mul(i, AL | 0x00100090 | rd << 16 | rd << 8 | rm, live);
            return ins_dp(i, AL | 1 << 20 | op << 21 | rd << 16 | rd << 12 | rm, live);
        }
        if (w >> 10 == 0x11) {
            const u32 op = w >> 8 & 3, hd = (w >> 4 & 8) | rd, hm = w >> 3 & 15;
            if (op == 3) return ins_misc(i, AL | 0x012FFF10 | (w >> 7 & 1) << 5 | hm);  // bx blx
            if (op == 1) return ins_dp(i, AL | 0x01500000 | hd << 16 | hm, live);
            ins_dp(i, AL | (op ? 0x01A00000 : 0x00800000 | hd << 16) | hd << 12 | hm, live);
            if (hd == 15) a->alui(OR, PC, 1);
            return;
        }
        if (w >> 11 == 9) {  // ldr rd, [pc, #n]
            u32 v;
            if (p.img.ro_read(i.lit, v)) return a->movi(g(r8), v);
            return a->movi(EAX, i.lit), a->mov(EDX, guest(EAX)), set(r8, EDX);
        }
        if (top == 5) {  // [rn, rm]
            const u32 op = w >> 9 & 7, at = rm << 16 | rd << 12 | r3;
            constexpr u32 ops[] = {0x07800000, 0x018000B0, 0x07C00000, 0x019000D0, 0x07900000, 0x019000B0, 0x07D00000, 0x019000F0};
            return op & 1 ? ins_extra(i, AL | ops[op] | at) : ins_ldst(i, AL | ops[op] | at);
        }
        const u32 load = (w >> 11 & 1) << 20;
        if (w >> 13 == 3) return ins_ldst(i, AL | 0x05800000 | load | (w >> 12 & 1) << 22 | rm << 16 | rd << 12 | (w >> 12 & 1 ? imm5 : imm5 * 4));
        if (top == 8) return ins_extra(i, AL | 0x01C000B0 | load | rm << 16 | rd << 12 | (imm5 * 2 & 0xF0) << 4 | (imm5 * 2 & 15));
        if (top == 9) return ins_ldst(i, AL | 0x058D0000 | load | r8 << 12 | imm8 * 4);
        if (top == 10) {
            if (!load) return a->movi(g(r8), ((i.addr + 4) & ~3u) + imm8 * 4);
            return a->mov(EAX, g(13)), a->alui(ADD, EAX, imm8 * 4), set(r8, EAX);
        }
        if (top == 11) {
            const u32 sub = w >> 8 & 15;
            if (sub == 0) return a->alui(w >> 7 & 1 ? SUB : ADD, g(13), (w & 0x7F) * 4);
            if (sub == 2) {  // sxth sxtb uxth uxtb
                constexpr u32 ops[] = {0x06BF0070, 0x06AF0070, 0x06FF0070, 0x06EF0070};
                return ins_media(i, AL | ops[w >> 6 & 3] | rd << 12 | rm);
            }
            if (sub == 10) {  // rev rev16 revsh
                constexpr u32 ops[] = {0x06BF0F30, 0x06BF0FB0, 0, 0x06FF0FB0};
                return ins_media(i, AL | ops[w >> 6 & 3] | rd << 12 | rm);
            }
            if ((w >> 9 & 3) == 2) {  // push pop
                const u32 list = imm8 | (w >> 8 & 1) << (load ? 15 : 14);
                if (list) ins_ldm(i, AL | (load ? 0x08BD0000 : 0x092D0000) | list);
            }
            return;  // (else cps, setend)
        }
        if (top == 12) return ins_ldm(i, AL | 0x08A00000 | load | r8 << 16 | imm8);
        if (w >> 11 != 30) return;  // b svc
        if (i.kind == CALL) return a->movi(g(14), i.addr + 4 | 1);
        // blx to the compiler's switch helper (Program::switch8): the offset in rI, where it goes in r12 and pc
        const u32 ri = std::countr_zero(i.rd & 0xFFF), lr = i.addr + 4 | 1;
        u32 n;
        if (!p.img.read8(lr - 1, n)) throw Unsupported();
        a->mov(EAX, g(ri)), a->movi(ECX, n), a->alu(CMP, EAX, ECX), a->cmov(cAE, EAX, ECX);
        a->ext(Asm::ZX8, EDX, guest(EAX, lr)), set(ri, EDX);
        a->lea(EAX, {EDX, (s32)lr, EDX}), set(12, EAX), set(15, EAX), a->movi(g(14), lr);
    }

    // the instruction's own work, before the control flow that emit_ins adds
    void lower(const Ins &i, u32 live) {
        const u32 w = i.word;
        flags_live = 0;
        for (u32 k = 0; k < 4; k++) flags_live |= (live >> k & 1) << k;
        if (i.thumb) return thumb(i, live);
        if (w >> 28 == 15) {
            if ((w >> 25 & 7) == 5) return a->movi(g(14), i.addr + 4);  // blx
            const u32 bar = w & 0xFFFFFFF0;
            if ((w & 0x0D700000) == 0x05500000 || w == 0xF57FF01F || bar == 0xF57FF040 || bar == 0xF57FF050 || bar == 0xF57FF060 ||
                (w & 0xFFF10020) == 0xF1000000 || (w & 0xFFFFFDFF) == 0xF1010000)
                return;  // pld clrex dsb dmb isb cps setend
            throw Unsupported();
        }
        const u32 t = w >> 25 & 7, cp = w >> 8 & 15;
        const bool misc = (w >> 23 & 3) == 2 && !(w >> 20 & 1);
        switch (t) {
        case 0:
            if ((w & 0x90) == 0x90) return w >> 5 & 3 ? ins_extra(i, w) : w >> 24 & 1 ? ins_sync(i, w) : ins_mul(i, w, live);
            return misc ? ins_misc(i, w) : ins_dp(i, w, live);
        case 1:
            if (!misc) return ins_dp(i, w, live);
            if (!(w >> 21 & 1)) throw Unsupported();
            if ((w >> 16 & 15) || w >> 22 & 1) step(i);  // msr (else nop and the other hints)
            return;
        case 3:
            if (w >> 4 & 1) return ins_media(i, w);
            [[fallthrough]];
        case 2: return ins_ldst(i, w);
        case 4: return ins_ldm(i, w);
        case 5:
            if (w >> 24 & 1) a->movi(g(14), i.addr + 4);
            return;
        case 6:
            if (cp != 10 && cp != 11) throw Unsupported();
            return (w >> 21 & 0x7F) == 0x62 ? ins_vfp_xfer64(i, w) : ins_vfp_ldst(i, w);
        }
        if (w >> 24 & 1) return;  // svc
        if (cp == 10 || cp == 11) return w >> 4 & 1 ? ins_vfp_xfer(i, w) : ins_vfp_dp(i, w);
        if (cp != 15 || !(w >> 4 & 1)) throw Unsupported();
        ins_cp15(i, w);
    }

    // ------------------------------------------------------------ calls and jumps
    void leave_frame() { a->alui(ADD, ESP, FRAME, true); }
    void tail_dispatch() {  // to what c->pc says, for good
        leave_frame(), arg_cpu(), a->alu(XOR, EDX, EDX), a->byte(0xFF), a->byte(0x25), ref(Ref::RUNTIME, RT_DISPATCH);
    }
    void pad_lr0() { a->mov(EAX, LR0), a->mov(PAD, EAX); }
    void leave(u32 to) {  // for another function, which returns where this one would
        pad_lr0(), a->movi(EDX, IN_ANOTHER), leave_frame(), a->byte(0xE9), ref(Ref::FUNC, to);
    }
    void dispatch_pc() { arg_cpu(), a->alu(XOR, EDX, EDX), runtime(RT_DISPATCH); }
    void call_func(u32 to) { a->alu(XOR, EDX, EDX), a->byte(0xE8), ref(Ref::FUNC, to); }
    void check_pc(u32 to) { a->alui(CMP, PC, to), jcc(cNE, ret); }  // back to this function's caller if it went elsewhere

    void in_safe(u32 l) {  // to l when what c->pc says is in a safe range
        for (const Range &r : p.safe) {
            a->mov(EAX, PC), a->alui(AND, EAX, ~1u), a->alui(SUB, EAX, r.lo), a->alui(CMP, EAX, r.hi - r.lo), jcc(cB, l);
        }
    }
    // the rest of a call into code that switches stacks: it may come back through the runtime any number of times before it is back here
    void until_back(const Ins &i, bool or_gone) {
        const u32 loop = label(), back = label();
        put(loop);
        a->mov(EAX, PC), a->alui(CMP, EAX, i.link | w.th), jcc(cE, back);
        if (or_gone) a->alu(CMP, EAX, LR0), jcc(cE, ret);  // (it left this function)
        dispatch_pc(), jmp(loop);
        put(back);
    }
    void call(const Ins &i) {
        if (i.kind == CALL) {
            if (p.is_func(i.target)) call_func(i.target);
            else a->movi(PC, i.target), dispatch_pc();
            if (!safe && p.is_func(i.target) && p.is_safe(i.target)) return until_back(i, true);
            return check_pc(i.link | w.th);
        }
        if (safe || p.safe.empty()) return dispatch_pc(), check_pc(i.link | w.th);
        const u32 l = label(), done = label();
        in_safe(l);
        dispatch_pc(), check_pc(i.link | w.th), jmp(done);
        put(l), dispatch_pc(), until_back(i, false);
        put(done);
    }

    void loop_back(const Ins &i) {  // a branch back: give way if the runtime asks
        const u32 l = label();
        a->alui(CMP, Mem{EDI}, 0), jcc(cNE, l);
        jmp(L(i.target));
        aside([&] {
            put(l), a->movi(PC, i.target | w.th), arg_cpu(), runtime(RT_PREEMPT), jmp(L(i.target));
        });
    }

    void jump_table(const std::vector<u32> &all) {
        std::vector<u32> ts;
        for (u32 t : all)
            if ((t & 1) == w.th) ts.push_back(t & ~1u);
        std::sort(ts.begin(), ts.end());
        ts.erase(std::unique(ts.begin(), ts.end()), ts.end());
        if (ts.empty()) return;
        const u32 unit = w.th ? 2 : 4, first = ts[0], span = (ts.back() - first) / unit + 1, miss = label();
        a->mov(EAX, PC);
        bool even = true;
        for (u32 t : ts) even = even && !((t - first) % unit);
        if (ts.size() > 3 && span <= 8 * ts.size() + 32 && even) {
            const u32 tab = label();
            a->alui(SUB, EAX, first | w.th), a->shift(ROR, EAX, w.th ? 1 : 2), a->alui(CMP, EAX, span), jcc(cAE, miss);
            a->byte(0x48), a->byte(0x8D), a->byte(0x0D), far(tab, NOWHERE);  // lea rcx, [rip + the table]
            a->movsxd(EAX, {ECX, 0, EAX, 2}), a->alu(ADD, EAX, ECX, true), a->byte(0xFF), a->byte(0xE0);  // jmp rax
            aside([&] {
                put(tab);
                for (u32 k = 0, n = 0; k < span; k++) far(ts[n] == first + unit * k ? L(ts[n++]) : miss, tab);
            });
        } else {
            auto find = [&](auto &find, u32 from, u32 n) -> void {  // the targets one by one, or by halves when there are many
                while (n > 8) {
                    const u32 mid = n / 2, below = label();
                    a->alui(CMP, EAX, ts[from + mid] | w.th), jcc(cE, L(ts[from + mid])), jcc(cB, below);
                    find(find, from + mid + 1, n - mid - 1);
                    put(below);
                    n = mid;
                }
                for (u32 k = 0; k < n; k++) a->alui(CMP, EAX, ts[from + k] | w.th), jcc(cE, L(ts[from + k]));
                jmp(miss);
            };
            find(find, 0, ts.size());
        }
        put(miss);
    }

    void emit_ins(const Ins &i, u32 live) {
        const bool to_other = i.kind == translator::B && i.target != w.start && p.is_func(i.target | w.th);
        if (i.kind == translator::B && i.cond != 14 && !to_other && i.target > i.addr) {
            branch_if(i.cond, L(i.target));
            host = NONE;
            return;
        }
        u32 skip = NOWHERE;
        if (i.cond != 14) skip = label(), branch_if(i.cond ^ 1, skip);
        host = NONE;
        if (i.kind != UDF) lower(i, live);
        switch (i.kind) {
        case OP: break;
        case translator::B:
            if (to_other) leave(i.target | w.th);
            else if (i.target <= i.addr) loop_back(i);
            else jmp(L(i.target));
            break;
        case CALL:
        case ICALL: call(i); break;
        case JMP:
            if (i.table >= 0) jump_table(p.tables[i.table]);
            if (!i.ret) a->mov(EAX, PC), a->alu(CMP, EAX, LR0), jcc(cE, ret), tail_dispatch();
            else jmp(ret);
            break;
        case SVC:
            a->movi(PC, i.addr + i.size);
            arg_cpu(), a->movi(EDX, i.imm), runtime(RT_SVC);
            break;
        case UDF: arg_cpu(), a->movi(EDX, i.addr | w.th), a->movi(R8, i.word), runtime(RT_UNDEFINED); break;
        }
        if (skip != NOWHERE) put(skip);
    }

    // ------------------------------------------------------------ the function
    void facts() {  // where the guest's return address is needed, and what is jumped to
        const u32 n = w.list.size();
        target.assign(n, 0);
        auto to = [&](u32 addr) {
            if (const int k = w.at(p.img, addr); k >= 0) target[k] = 1;
        };
        to(w.start);
        for (u32 k = 0; k < n; k++) {
            const Ins &i = *w.list[k];
            if (i.kind == translator::B) {
                if (i.target != w.start && p.is_func(i.target | w.th)) need_lr0 = true;
                else to(i.target);
            }
            if (i.kind == JMP) {
                need_lr0 |= !i.ret;
                if (i.table >= 0)
                    for (u32 t : p.tables[i.table]) to(t & ~1u);
            }
            need_lr0 |= i.kind == CALL && !safe && p.is_safe(i.target);
            if (!i.falls_through()) continue;
            const int f = w.at(p.img, i.addr + i.size);
            if (f < 0) need_lr0 = true;
            else if (f != (int)k + 1) target[f] = 1;
        }
        for (u32 k : resumes) target[k] = 1;
    }
    bool switched(const Ins &i) const {
        const auto it = p.img.switching.find(i.addr);
        return it != p.img.switching.end() && !i.thumb && i.kind == OP && translator::switchable(i.word) && translator::switchable(it->second);
    }
    void look_ahead(u32 k) {  // whether the next instruction is a branch only this one comes before
        next_cond = -1;
        const Ins &i = *w.list[k];
        if (i.cond != 14 || i.kind != OP || k + 1 >= w.list.size() || target[k + 1] || w.list[k + 1]->addr != i.addr + i.size || switched(i)) return;
        const Ins &b = *w.list[k + 1];
        if (b.kind == translator::B && b.cond < 14) next_cond = b.cond, next_live = lo[k + 1];
    }

    void prologue() {
        a->alui(SUB, ESP, FRAME, true);
        if (need_lr0) a->mov(EAX, g(14)), a->alui(CMP, EDX, IN_ANOTHER), a->cmov(cE, EAX, PAD), a->mov(LR0, EAX);
        if (resumes.empty()) return;
        const u32 start = label(), tab = label();  // where to go on: edx is 0, IN_ANOTHER or a return point's number
        a->test(EDX, EDX), jcc(cLE, start);
        a->byte(0x48), a->byte(0x8D), a->byte(0x0D), far(tab, NOWHERE);
        a->movsxd(EAX, {ECX, -4, EDX, 2}), a->alu(ADD, EAX, ECX, true), a->byte(0xFF), a->byte(0xE0);
        aside([&] {
            put(tab);
            for (u32 k : resumes) far(k, tab);
        });
        put(start);
    }

    void emit() {
        if (w.list.empty()) throw Unsupported();
        p.liveness(w, p.flag_returning[index], [&](u32 k) {
            const int n = p.index(k);
            return n >= 0 && p.flag_reading[n];
        }, lo);
        labels.assign(w.list.size(), NOWHERE);
        ret = label();
        if (safe) {
            for (const Ins *i : w.list)
                if (i->kind == CALL || i->kind == ICALL)
                    if (const int k = w.at(p.img, i->addr + i->size); k >= 0) resumes.push_back(k);
            std::sort(resumes.begin(), resumes.end());
            resumes.erase(std::unique(resumes.begin(), resumes.end()), resumes.end());
        }
        facts();
        prologue();
        if (w.list[0]->addr != w.start) jmp(L(w.start));
        int falls = -1;  // the instruction the last one goes on to
        for (u32 k = 0; k < w.list.size(); k++) {
            const Ins &i = *w.list[k];
            if (falls >= 0 && falls != (int)k) jmp(falls);
            put(k);
            look_ahead(k);
            if (switched(i)) {  // both translated, and the one the word in memory says is run
                Ins j;
                decode_arm(j, i.addr, p.img.switching.find(i.addr)->second, p.img);
                const u32 other = label(), done = label();
                a->movi(EAX, i.addr), a->alui(CMP, guest(EAX), i.word), jcc(cNE, other);
                emit_ins(i, lo[k]);
                jmp(done);
                put(other);
                emit_ins(j, lo[k]);
                put(done);
            } else {
                emit_ins(i, lo[k]);
            }
            falls = -1;
            if (!i.falls_through()) continue;
            const u32 next = i.addr + i.size;
            falls = w.at(p.img, next);
            if (falls >= 0) continue;
            if (!p.is_func(next | w.th)) {  // (the text ends, or what follows isn't code)
                pad_lr0(), a->movi(PC, next | w.th), tail_dispatch();
            } else if (!safe && i.kind == CALL && p.setjmp.count(i.target)) {
                pad_lr0(), arg_cpu(), a->byte(0x48), a->byte(0x8D), a->byte(0x15), ref(Ref::ENTRY, next | w.th);  // lea rdx, its entry
                runtime(RT_JMP_TAIL), jmp(ret);
            } else {
                leave(next | w.th);
            }
        }
        if (falls >= 0) jmp(falls);
        put(ret);
        leave_frame(), a->ret();
    }

    // the two parts one after another at the end of the program's text, each jump as short as it can be
    void join(Code &to) {
        const u32 split = body.text.size();
        auto place = [&](u32 l) {
            if (labels[l] == NOWHERE) throw Unsupported();
            return labels[l] & COLD ? split + (labels[l] & ~COLD) : labels[l];
        };
        std::vector<u8> all = std::move(body.text);
        all.insert(all.end(), cold.text.begin(), cold.text.end());
        std::vector<Part::Fix> fixes = std::move(body.fixes);
        for (Part::Fix f : cold.fixes) f.at += split, fixes.push_back(f);
        std::vector<Ref> refs = std::move(body.refs);
        for (Ref r : cold.refs) r.at += split, refs.push_back(r);
        // (distances only get smaller as jumps do: one look at the long ones is enough)
        std::vector<std::pair<u32, u32>> moved;  // (from this byte on, this many bytes less)
        std::vector<u8> tight(fixes.size());
        u32 less = 0;
        for (size_t k = 0; k < fixes.size(); k++) {
            const Part::Fix &f = fixes[k];
            if (f.kind == FAR) continue;
            const u32 size = f.kind == JMP_ ? 5 : 6;
            const s32 d = (s32)(place(f.to) - (f.at + size));
            if (d < -120 || d > 120) continue;
            tight[k] = 1, less += size - 2, moved.push_back({f.at + size, less});
        }
        const u32 base = to.text.size();
        auto now = [&](u32 at) {  // where a byte ends up
            auto it = std::upper_bound(moved.begin(), moved.end(), at, [](u32 v, const auto &m) { return v < m.first; });
            return base + at - (it == moved.begin() ? 0 : (it - 1)->second);
        };
        to.text.resize(base + all.size() - less);
        u8 *out = to.text.data() + base;
        u32 from = 0;
        auto copy = [&](u32 end) { out = std::copy(all.begin() + from, all.begin() + end, out), from = end; };
        for (size_t k = 0; k < fixes.size(); k++) {
            const Part::Fix &f = fixes[k];
            const u32 size = f.kind == FAR ? 4 : f.kind == JMP_ ? 5 : 6, goal = now(place(f.to));
            copy(f.at);
            if (tight[k]) {
                const u8 op = f.kind == JMP_ ? 0xEB : all[f.at + 1] - 0x10;
                *out++ = op, *out++ = (u8)(goal - now(f.at + size));
                from = f.at + size;
                continue;
            }
            copy(f.at + size);
            const u32 d = goal - (f.kind == FAR && f.from != NOWHERE ? now(place(f.from)) : now(f.at + size));
            for (int b = 0; b < 4; b++) out[b - 4] = d >> 8 * b;
        }
        copy(all.size());
        for (Ref r : refs) r.at = now(r.at), to.refs.push_back(r);
    }
};

void entry(Code &out) {  // the 12 bytes the runtime comes in through: lea rax, [what follows]; jmp the common code
    while (out.text.size() % 16 != 4) out.text.push_back(0xCC);
    out.text.insert(out.text.end(), {0x48, 0x8D, 0x05, 5, 0, 0, 0, 0xE9});
    out.refs.push_back({(u32)out.text.size(), 0, Ref::ENTER});
    out.text.insert(out.text.end(), 4, 0);
}

}  // namespace

void emit_function(Program &p, u32 k, Walk &w, Code &out) {
    entry(out);
    const size_t text = out.text.size(), refs = out.refs.size();
    out.start.push_back(text);
    try {
        p.explore(p.keys[k], w);
        w.sort(p.img);
        Fn fn(p, w, k);
        fn.emit();
        fn.join(out);
        for (u32 n = 0; n < fn.resumes.size(); n++) out.resumes.push_back({w.list[fn.resumes[n]]->addr | w.th, k, n + 1});
    } catch (const Unsupported &) {
        out.text.resize(text), out.refs.resize(refs);
        // c->pc = its address; the runtime finds no code for it and interprets it
        Asm a;
        a.movi(PC, p.keys[k]), a.lea(ECX, {EBX, -BIAS}, true), a.alu(XOR, EDX, EDX), a.byte(0xFF), a.byte(0x25);
        out.text.insert(out.text.end(), a.text.begin(), a.text.end());
        out.refs.push_back({(u32)out.text.size(), RT_DISPATCH, Ref::RUNTIME});
        out.text.insert(out.text.end(), 4, 0);
        out.interpreted.push_back(k);
    }
}

// Entered as entry() does, from the runtime: rcx the CPU, edx how, rax the function. Its three pushes and 32 bytes are what its unwind
// record says (module.cpp)
void emit_enter(Code &out) {
    while (out.text.size() % 16) out.text.push_back(0xCC);
    Asm a;
    auto slot = [&](u32 r, u32 what) {  // r = what the word at an address the module keeps says
        a.byte(0x48), a.byte(0x8B), a.byte(r << 3 | 5);
        out.refs.push_back({(u32)(out.text.size() + a.text.size()), what, Ref::SLOT}), a.word(0);
    };
    a.byte(0x53), a.byte(0x56), a.byte(0x57);  // push rbx, rsi, rdi
    a.alui(SUB, ESP, 0x20, true);
    a.lea(EBX, {ECX, BIAS}, true);
    slot(ESI, G_MEM), a.mov(ESI, Mem{ESI}, true), slot(EDI, PREEMPT_FLAG);
    a.byte(0xFF), a.byte(0xD0);  // call rax
    a.alui(ADD, ESP, 0x20, true);
    a.byte(0x5F), a.byte(0x5E), a.byte(0x5B), a.ret();
    out.text.insert(out.text.end(), a.text.begin(), a.text.end());
}

}  // namespace translator
#endif
