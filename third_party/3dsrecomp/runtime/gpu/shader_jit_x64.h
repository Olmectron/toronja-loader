// The x86-64 half of shader_jit.h: each piece of a shader program as instructions, for a processor with SSE4.1.
#pragma once
#include "../../../../port/translator/x64.h"

namespace gpu {
namespace X = translator::x64;
namespace {
struct JitCode {
    // kept over calls: the unit, its output bank, the bools, the integers, the loops left
    enum : u32 { U = X::EBX, OUT = X::EBP, UB = 12, UI = 13, BUDGET = 14, RSP = X::ESP };
#ifdef _WIN32
    enum : u32 { ARG0 = X::ECX, ARG1 = X::EDX, ARG2 = X::R8 };
#else
    enum : u32 { ARG0 = X::EDI, ARG1 = X::ESI, ARG2 = X::EDX };
#endif
    static constexpr u32 k_most = 700000, FRAME = 96;
    X::Asm a;
    std::vector<u8> &code = a.text;
    enum Lit : u32 { SIGN, ONES, LITS };
    std::vector<std::pair<u32, Lit>> lits;  // where a constant's distance goes
    std::vector<std::unique_ptr<ShaderProgram>> &ones;  // the instructions left to the interpreter, each a program of its own
    explicit JitCode(std::vector<std::unique_ptr<ShaderProgram>> &o) : ones(o) {}

    u32 here() const { return (u32)code.size(); }
    void put(u32 at, u32 to) {  // a distance, from the end of its own four bytes
        const u32 v = to - (at + 4);
        memcpy(&code[at], &v, 4);
    }
    void land(u32 at) { put(at, here()); }
    u32 jump() { return a.byte(0xE9), a.word(0), here() - 4; }
    u32 jump_if(X::Cc c) { return a.byte(0x0F), a.byte(0x80 | c), a.word(0), here() - 4; }

#define JU(f) X::Mem{(u8)U, (s32)offsetof(ShaderUnit, f)}
#define JUI(f, i) X::Mem{(u8)U, (s32)offsetof(ShaderUnit, f) + (s32)(i) * (s32)sizeof(ShaderUnit::f[0])}
    enum : u32 { MOVUPS = 0x110, STUPS = 0x111, MOVAPS = 0x128, ANDPS = 0x154, ANDNPS = 0x155, XORPS = 0x157, ADDPS = 0x158, MULPS = 0x159, MINPS = 0x15D, MAXPS = 0x15F };
    enum Cmp : u32 { EQ, LT, LE, UNORD, NEQ, ORD = 7 };
    void ps(u32 op, u32 x, u32 y) { a.rr(op, x, y); }
    void ps_lit(u32 op, u32 x, Lit l) {  // with a constant of its own, in memory after the code
        a.byte(0x0F), a.byte(op), a.byte(x << 3 | 5);
        lits.push_back({here(), l});
        a.word(0);
    }
    void cmpps(u32 x, u32 y, Cmp c) { a.rr(0x1C2, x, y), a.byte(c); }
    void pshufd(u32 x, u32 y, u32 lanes) { a.rr(0x170, x, y, false, 0x66), a.byte(lanes); }
    void sse41(u32 op, u32 x, u32 y, u32 imm) { a.byte(0x66), a.byte(0x0F), a.byte(0x3A), a.byte(op), a.byte(0xC0 | x << 3 | y), a.byte(imm); }
    void blend(u32 x, u32 y, u32 lanes) { sse41(0x0C, x, y, lanes); }
    void pointer(u32 r, const void *p) {
        const u64 v = (u64)(uintptr_t)p;
        a.byte(0x48 | r >> 3), a.byte(0xB8 | (r & 7)), a.word((u32)v), a.word((u32)(v >> 32));
    }
    void call(const void *fn) { pointer(X::EAX, fn), a.byte(0xFF), a.byte(0xD0); }
    void out_bank() {  // OUT: where the outputs of this bank begin
        a.mov(X::EAX, JU(out_bank));
        a.shift(X::SHL, X::EAX, 4);
        a.lea(OUT, {(u8)U, REG_OUT * 16, X::EAX}, true);
    }

    // Source k into x: the lanes in `need` as the instruction sees them (the others are anything)
    void src(u32 x, const DInst &I, int k, u32 need) {
        if (I.rel == k) {
            a.mov(X::EAX, JUI(addr, I.aidx - 1));
            a.lea(X::ECX, {X::EAX, 128});
            a.alu(X::XOR, X::EDX, X::EDX);
            a.alui(X::CMP, X::ECX, 255);
            a.cmov(X::cA, X::EAX, X::EDX);
            a.alui(X::ADD, X::EAX, I.src[k] - REG_UNI);
            a.alui(X::AND, X::EAX, 0x7f);
            a.movi(X::ECX, REG_ONE - REG_UNI);
            a.alui(X::CMP, X::EAX, 96);
            a.cmov(X::cAE, X::EAX, X::ECX);
            a.shift(X::SHL, X::EAX, 4);
            a.rm(MOVUPS, x, {(u8)U, REG_UNI * 16, X::EAX});
        } else a.rm(MOVUPS, x, {(u8)U, (s32)I.src[k] * 16});
        u32 lanes = 0;
        bool same = true;
        for (u32 i = 0; i < 4; i++) {
            const u32 from = need >> i & 1 ? I.sel[k][i] : i;
            same &= from == i, lanes |= from << 2 * i;
        }
        if (!same) pshufd(x, x, lanes);
        if (I.neg[k][0]) ps_lit(XORPS, x, SIGN);
    }
    // x0 = x0 * x1, 0 times infinity 0 (pmul); x4 and x5 used
    void pmul_v() {
        ps(MOVAPS, 4, 0), cmpps(4, 1, ORD);
        ps(MULPS, 0, 1);
        ps(MOVAPS, 5, 0), cmpps(5, 5, UNORD);
        ps(ANDPS, 4, 5);
        ps(ANDNPS, 4, 0);
        ps(MOVAPS, 0, 4);
    }
    static u32 mask_of(const DInst &I) {
        u32 m = 0;
        for (u32 i = 0; i < 4; i++)
            if (I.mask[i]) m |= 1u << i;
        return m;
    }
    void write(const DInst &I) {  // x0, the lanes of the mask
        const u32 m = mask_of(I);
        const X::Mem to = I.dst_out ? X::Mem{(u8)OUT, ((s32)I.dst - REG_OUT) * 16} : X::Mem{(u8)U, (s32)I.dst * 16};
        if (!m) return;
        if (m != 15) a.rm(MOVUPS, 1, to), blend(1, 0, m);
        a.rm(STUPS, m == 15 ? 0 : 1, to);
    }
    void one(const DInst &I) {  // left to the interpreter
        auto p = std::make_unique<ShaderProgram>();
        p->ins.push_back(I);
        a.mov(ARG0, U, true);
        pointer(ARG1, p.get());
        call((const void *)jit_c_one);
        ones.push_back(std::move(p));
    }

    void arith(const DInst &I) {
        const u32 m = mask_of(I);
        switch (I.op) {
        case OP_MOV:
            if (!m) return;
            src(0, I, 0, m);
            break;
        case OP_ADD: case OP_MUL: case OP_MAX: case OP_MIN: case OP_SGE: case OP_SLT: case OP_MAD:
            if (!m) return;
            src(0, I, 0, m);
            src(1, I, 1, m);
            if (I.op == OP_ADD) ps(ADDPS, 0, 1);
            else if (I.op == OP_MUL || I.op == OP_MAD) {
                pmul_v();
                if (I.op == OP_MAD) src(2, I, 2, m), ps(ADDPS, 0, 2);
            } else if (I.op == OP_MAX) ps(MAXPS, 0, 1);  // (the second when neither is more, as the interpreter)
            else if (I.op == OP_MIN) ps(MINPS, 0, 1);
            else {
                if (I.op == OP_SGE) cmpps(1, 0, LE), ps(MOVAPS, 0, 1);
                else cmpps(0, 1, LT);
                ps_lit(ANDPS, 0, ONES);
            }
            break;
        case OP_FLR:
            if (!m) return;
            src(0, I, 0, m);
            sse41(0x08, 0, 0, 1);  // roundps, down
            break;
        case OP_DP3: case OP_DP4: case OP_DPH: {
            if (!m) return;
            src(0, I, 0, I.op == OP_DP4 ? 15 : 7);
            if (I.op == OP_DPH) ps_lit(MOVAPS, 3, ONES), blend(0, 3, 8);
            src(1, I, 1, I.op == OP_DP3 ? 7 : 15);
            pmul_v();
            ps(XORPS, 2, 2);  // (summed one by one from 0, as the interpreter)
            a.sse(X::Asm::FADD, 2, 0, false);
            for (u32 i = 1; i < (I.op == OP_DP3 ? 3u : 4u); i++) pshufd(3, 0, i), a.sse(X::Asm::FADD, 2, 3, false);
            pshufd(0, 2, 0);
            break;
        }
        case OP_RCP: case OP_RSQ:
            if (!m) return;
            src(0, I, 0, 1);
            if (I.op == OP_RSQ) a.sse(X::Asm::FSQRT, 0, 0, false);
            ps_lit(MOVAPS, 1, ONES);
            a.sse(X::Asm::FDIV, 1, 0, false);
            pshufd(0, 1, 0);
            break;
        case OP_MOVA:
            src(0, I, 0, m & 3);
            for (u32 i = 0; i < 2; i++) {
                if (!(m >> i & 1)) continue;
                pshufd(1, 0, i);
                a.rr(0x12C, X::EDX, 1, false, 0xF3);  // cvttss2si: 80000000 for what doesn't fit
                a.alui(X::CMP, X::EDX, 0x80000000u);
                const u32 fits = jump_if(X::cNE);
                a.movi(X::ECX, 0x7fffffff);  // (NaN to 0 and out of range to the nearest, as to_s32)
                a.xorps(2, 2);
                a.ucomis(1, 2, false);
                a.cmov(X::cA, X::EDX, X::ECX);
                a.movi(X::ECX, 0);
                a.cmov(X::cP, X::EDX, X::ECX);
                land(fits);
                a.mov(JUI(addr, i), X::EDX);
            }
            return;
        case OP_CMP: {
            const u32 need = (I.cmpx < 6 ? 1 : 0) | (I.cmpy < 6 ? 2 : 0);
            if (!need) return;
            src(0, I, 0, need);
            src(1, I, 1, need);
            for (u32 i = 0; i < 2; i++) {
                if (!(need >> i & 1)) continue;
                static const Cmp k_cmp[6] = {EQ, NEQ, LT, LE, LT, LE};  // (the last two with the sources changed over)
                const u32 how = i ? I.cmpy : I.cmpx, over = how >= 4;
                ps(MOVAPS, 2, over);
                cmpps(2, over ^ 1, k_cmp[how]);
                a.rr(0x150, X::EAX, 2);  // movmskps
                if (i) a.shift(X::SHR, X::EAX, i);
                a.alui(X::AND, X::EAX, 1);
                a.store8(JUI(cond, i), X::EAX);
            }
            return;
        }
        default: one(I); return;  // DST, LITP, EX2, LG2
        }
        write(I);
    }

    // ---- where the program goes
    u32 if_not(const DInst &I, int what) {  // a branch taken when it doesn't hold. 0: the conditions, 1: its bool, 2: (JMPU) the bool asked for
        if (what) {
            a.alu8i(X::CMP, {(u8)UB, (s32)I.bid}, 0);
            return jump_if(what == 2 && (I.fnum & 1) ? X::cNE : X::cE);
        }
        const bool x = I.fop != 3, y = I.fop != 2;
        const u32 r = x ? X::ECX : X::EAX;
        if (x) a.ext(X::Asm::ZX8, X::EAX, JUI(cond, 0));
        if (x && !I.refx) a.alui(X::XOR, X::EAX, 1);
        if (y) a.ext(X::Asm::ZX8, r, JUI(cond, 1));
        if (y && !I.refy) a.alui(X::XOR, r, 1);
        if (x && y) a.alu(I.fop == 0 ? X::OR : X::AND, X::EAX, X::ECX);
        a.test(X::EAX, X::EAX);
        return jump_if(X::cE);
    }
    u32 turn() { return a.alui(X::SUB, BUDGET, 1), jump_if(X::cLE); }  // one of its turns gone: a branch taken when none is left
    static X::Mem slot(u32 loop, u32 f) { return {(u8)RSP, (s32)(32 + loop * 12 + f * 4)}; }  // in the frame: a loop's count, step and first value
    void loop_begin(const DInst &I, u32 l) {
        static const u8 k_f[3] = {0, 2, 1};
        for (u32 k = 0; k < 3; k++) a.ext(X::Asm::ZX8, X::EAX, {(u8)UI, (s32)(I.iid * 4u + k_f[k])}), a.mov(slot(l, k), X::EAX);
        a.mov(JUI(addr, 2), X::EAX);
    }
    void loop_step(u32 l) { a.mov(X::EAX, slot(l, 1)), a.rm(0x01, X::EAX, JUI(addr, 2)); }  // (add [addr], eax)
    u32 loop_count(u32 l) {  // a branch taken when it was the last round
        a.alui(X::SUB, slot(l, 0), 1);
        return jump_if(X::cB);
    }
    void loop_leave(u32 l) { a.mov(X::EAX, slot(l, 2)), a.mov(JUI(addr, 2), X::EAX); }  // (one inside another)
    void emit() {
        a.mov(ARG0, U, true);
        call((const void *)jit_c_emit);
        out_bank();
    }
    void setemit(u32 v) {
        a.mov(ARG0, U, true);
        a.movi(ARG1, v);
        call((const void *)jit_c_setemit);
    }
    void push(u32 r) {
        if (r >= 8) a.byte(0x41);
        a.byte(0x50 | (r & 7));
    }
    void pop(u32 r) {
        if (r >= 8) a.byte(0x41);
        a.byte(0x58 | (r & 7));
    }
    void begin() {
        push(U), push(OUT), push(UB), push(UI), push(BUDGET);
        a.alui(X::SUB, RSP, FRAME, true);
        a.mov(U, ARG0, true), a.mov(UB, ARG1, true), a.mov(UI, ARG2, true);
        a.movi(BUDGET, 65536);
        out_bank();
    }
    void end() {
        a.alui(X::ADD, RSP, FRAME, true);
        pop(BUDGET), pop(UI), pop(UB), pop(OUT), pop(U);
        a.ret();
    }
    void finish() {  // the constants, after the code (whose own place is a multiple of 64)
        while (code.size() % 16) a.byte(0xCC);
        const u32 pool = here();
        for (u32 v : {0x80000000u, 0x3f800000u})
            for (int k = 0; k < 4; k++) a.word(v);
        for (const auto &[at, l] : lits) put(at, pool + 16 * l);
    }
#undef JU
#undef JUI
};
}  // namespace
}  // namespace gpu
