// The AArch64 half of shader_jit.h: each piece of a shader program as instructions.
#pragma once
#include "../../../../port/translator/a64.h"

namespace gpu {
namespace A = translator::a64;
namespace {
struct JitCode {
    enum : u32 { U = 19, UB = 20, UI = 21, OUT = 22, BUDGET = 23 };  // the unit, the bools, the integers, its output bank, loops left
    static constexpr u32 k_most = 120000;
    std::vector<u32> code;
    struct Lit {
        u32 at;
        u8 b[16];
    };
    std::vector<Lit> lits;
    std::vector<std::unique_ptr<ShaderProgram>> &ones;  // the instructions left to the interpreter, each a program of its own
    explicit JitCode(std::vector<std::unique_ptr<ShaderProgram>> &o) : ones(o) {}

    void w(u32 x) { code.push_back(x); }
    u32 here() const { return (u32)code.size(); }
    static u32 branch(u32 ins, s32 words) {  // its distance put in
        if ((ins & 0x7c000000) == 0x14000000) return ins | (words & 0x03ffffff);
        return ins | (words & 0x7ffff) << 5;
    }
    void land(u32 at) { code[at] = branch(code[at], (s32)here() - (s32)at); }

    static u32 off(size_t field) { return (u32)field; }
#define JU(f) off(offsetof(ShaderUnit, f))
    void ldr_w(u32 t, u32 n, u32 o) { w(A::mem_at(A::LDR, t, n, o)); }
    void str_w(u32 t, u32 n, u32 o) { w(A::mem_at(A::STR, t, n, o)); }
    void ldrb(u32 t, u32 n, u32 o) { w(0x39400000 | o << 10 | n << 5 | t); }
    void strb(u32 t, u32 n, u32 o) { w(0x39000000 | o << 10 | n << 5 | t); }
    void ldr_q(u32 t, u32 n, u32 reg) { w(0x3DC00000 | reg << 10 | n << 5 | t); }
    void str_q(u32 t, u32 n, u32 reg) { w(0x3D800000 | reg << 10 | n << 5 | t); }
    void lit_q(u32 t, const u8 *b) {
        Lit l{here(), {}};
        memcpy(l.b, b, 16);
        lits.push_back(l);
        w(0x9C000000 | t);
    }
    void dup(u32 d, u32 n, u32 lane) { w(0x4E040400 | lane << 19 | n << 5 | d); }        // dup vd.4s, vn.s[lane]
    void lane_s(u32 d, u32 n, u32 lane) { w(0x5E040400 | lane << 19 | n << 5 | d); }  // mov sd, vn.s[lane]
    void v3(u32 op, u32 d, u32 n, u32 m) { w(op | m << 16 | n << 5 | d); }
    enum : u32 { VFADD = 0x4E20D400, VFMUL = 0x6E20DC00, VFCMEQ = 0x4E20E400, VFCMGE = 0x6E20E400, VFCMGT = 0x6EA0E400, VAND = 0x4E201C00, VBIC = 0x4E601C00,
                 VBSL = 0x6E601C00, VTBL = 0x4E000000 };
    void v2(u32 op, u32 d, u32 n) { w(op | n << 5 | d); }
    enum : u32 { VFNEG = 0x6EA0F800, VFRINTM = 0x4E219800 };
    void call(const void *fn) {
        const u64 a = (u64)(uintptr_t)fn;
        w(A::X | A::movz(16, a & 0xffff));
        for (u32 h = 1; h < 4; h++)
            if (a >> (16 * h) & 0xffff) w(A::X | A::movk(16, a >> (16 * h) & 0xffff, h));
        w(0xD63F0000 | 16 << 5);  // blr x16
    }
    void mov_x(u32 d, u32 m) { w(A::X | A::mov(d, m)); }
    void out_bank() {  // OUT: where the outputs of this bank begin
        ldr_w(0, U, JU(out_bank));
        w(A::X | A::add_imm(A::ADD, OUT, U, REG_OUT * 16));
        w(A::X | A::dp(A::ADD, OUT, OUT, 0, A::LSL, 4));
    }

    // Source k into vd: the lanes in `need` as the instruction sees them (the others are anything)
    void src(u32 d, const DInst &I, int k, u32 need) {
        if (I.rel == k) {
            ldr_w(0, U, JU(addr) + (I.aidx - 1) * 4);
            w(A::add_imm(A::ADD, 1, 0, 128));
            w(A::add_imm(A::SUBS, A::ZR, 1, 255));
            w(A::csel(0, 0, A::ZR, A::LS));
            w(A::add_imm(A::ADD, 0, 0, I.src[k] - REG_UNI));
            w(A::logic_imm(A::AND, 0, 0, 0x7f));
            w(A::add_imm(A::SUBS, A::ZR, 0, 96));
            w(A::add_imm(A::ADD, 0, 0, REG_UNI));
            w(A::movz(1, REG_ONE));
            w(A::csel(0, 0, 1, A::LO));
            w(0x3CE07800 | 0 << 16 | U << 5 | d);  // ldr qd, [u, x0, lsl 4]
        } else {
            ldr_q(d, U, I.src[k]);
        }
        bool same = true, one = true;
        int s = -1;
        for (u32 i = 0; i < 4; i++) {
            if (!(need >> i & 1)) continue;
            same &= I.sel[k][i] == i;
            if (s < 0) s = I.sel[k][i];
            one &= I.sel[k][i] == s;
        }
        if (!same && one && s >= 0) dup(d, d, (u32)s);
        else if (!same) {
            u8 t[16];
            for (u32 i = 0; i < 16; i++) t[i] = need >> (i / 4) & 1 ? I.tbl[k][i] : (u8)i;
            lit_q(16, t);
            v3(VTBL, d, d, 16);
        }
        if (I.neg[k][0]) v2(VFNEG, d, d);
    }
    // v0 = v0 * v1, 0 times infinity 0 (pmul); v4 to v6 used
    void pmul_v() {
        v3(VFCMEQ, 4, 0, 0);
        v3(VFCMEQ, 5, 1, 1);
        v3(VFMUL, 0, 0, 1);
        v3(VAND, 4, 4, 5);
        v3(VFCMEQ, 6, 0, 0);
        v3(VBIC, 4, 4, 6);
        v3(VBIC, 0, 0, 4);
    }
    static u32 mask_of(const DInst &I) {
        u32 m = 0;
        for (u32 i = 0; i < 4; i++)
            if (I.mask[i]) m |= 1u << i;
        return m;
    }
    void write(const DInst &I) {  // v0, the lanes of the mask
        const u32 m = mask_of(I), base = I.dst_out ? OUT : U, reg = I.dst_out ? I.dst - REG_OUT : I.dst;
        if (!m) return;
        if (m != 15) {
            ldr_q(1, base, reg);
            for (u32 i = 0; i < 4; i++)
                if (m >> i & 1) w(A::ins_s(1, i, 0, i));
        }
        str_q(m == 15 ? 0 : 1, base, reg);
    }
    void cond(const DInst &I) {  // w0: whether it holds
        const bool x = I.fop != 3, y = I.fop != 2;
        if (x) ldrb(0, U, JU(cond));
        if (x && !I.refx) w(A::logic_imm(A::EOR, 0, 0, 1));
        if (y) ldrb(x ? 1 : 0, U, JU(cond) + 1);
        if (y && !I.refy) w(A::logic_imm(A::EOR, x ? 1 : 0, x ? 1 : 0, 1));
        if (x && y) w(A::dp(I.fop == 0 ? A::ORR : A::AND, 0, 0, 1));
    }
    static constexpr u32 slot(u32 loop, u32 f) { return 64 + loop * 12 + f * 4; }  // in the frame: a loop's count, step and first value

    void one(const DInst &I) {  // left to the interpreter
        auto p = std::make_unique<ShaderProgram>();
        p->ins.push_back(I);
        mov_x(0, U);
        const u64 a = (u64)(uintptr_t)p.get();
        w(A::X | A::movz(1, a & 0xffff));
        for (u32 h = 1; h < 4; h++) w(A::X | A::movk(1, a >> (16 * h) & 0xffff, h));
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
            if (I.op == OP_ADD) v3(VFADD, 0, 0, 1);
            else if (I.op == OP_MUL || I.op == OP_MAD) {
                pmul_v();
                if (I.op == OP_MAD) src(2, I, 2, m), v3(VFADD, 0, 0, 2);
            } else if (I.op == OP_MAX || I.op == OP_MIN) {
                if (I.op == OP_MAX) v3(VFCMGT, 2, 0, 1);
                else v3(VFCMGT, 2, 1, 0);
                v3(VBSL, 2, 0, 1);
                v3(0x4EA01C00, 0, 2, 2);  // mov v0, v2
            } else {
                if (I.op == OP_SGE) v3(VFCMGE, 0, 0, 1);
                else v3(VFCMGT, 0, 1, 0);
                w(0x4F03F600 | 1);  // fmov v1.4s, 1.0
                v3(VAND, 0, 0, 1);
            }
            break;
        case OP_FLR:
            if (!m) return;
            src(0, I, 0, m);
            v2(VFRINTM, 0, 0);
            break;
        case OP_DP3: case OP_DP4: case OP_DPH: {
            if (!m) return;
            const u32 need = I.op == OP_DP3 ? 7 : 15;
            src(0, I, 0, I.op == OP_DP4 ? 15 : 7);
            if (I.op == OP_DPH) {
                w(0x1E2E1000 | 3);  // fmov s3, 1.0
                w(A::ins_s(0, 3, 3, 0));
            }
            src(1, I, 1, need);
            pmul_v();
            w(0x4F000400 | 2);  // movi v2.4s, 0: summed one by one from 0, as the interpreter
            for (u32 i = 0; i < (I.op == OP_DP3 ? 3u : 4u); i++) {
                lane_s(3, 0, i);
                w(A::rrr(A::FADD, 2, 2, 3));
            }
            dup(0, 2, 0);
            break;
        }
        case OP_RCP: case OP_RSQ:
            if (!m) return;
            src(0, I, 0, 1);
            if (I.op == OP_RSQ) w(A::rr(A::FSQRT, 0, 0));
            w(0x1E2E1000 | 1);  // fmov s1, 1.0
            w(A::rrr(A::FDIV, 0, 1, 0));
            dup(0, 0, 0);
            break;
        case OP_MOVA:
            src(0, I, 0, m & 3);
            for (u32 i = 0; i < 2; i++) {
                if (!(m >> i & 1)) continue;
                lane_s(1, 0, i);
                w(A::rr(A::FCVTZS, 0, 1));  // (NaN to 0 and out of range to the nearest, as to_s32)
                str_w(0, U, JU(addr) + 4 * i);
            }
            return;
        case OP_CMP: {
            static const u32 k_cond[6] = {A::EQ, A::NE, A::MI, A::LS, A::GT, A::GE};  // (all but != false with a NaN)
            const u32 need = (I.cmpx < 6 ? 1 : 0) | (I.cmpy < 6 ? 2 : 0);
            if (!need) return;
            src(0, I, 0, need);
            src(1, I, 1, need);
            for (u32 i = 0; i < 2; i++) {
                if (!(need >> i & 1)) continue;
                lane_s(2, 0, i);
                lane_s(3, 1, i);
                w(A::rrr(A::FCMP, 0, 2, 3));
                w(A::cset(0, k_cond[i ? I.cmpy : I.cmpx]));
                strb(0, U, JU(cond) + i);
            }
            return;
        }
        default: one(I); return;  // DST, LITP, EX2, LG2
        }
        write(I);
    }

    // ---- where the program goes
    u32 jump() { return w(A::B_), here() - 1; }  // (its place, for land or put)
    void put(u32 at, u32 to) { code[at] = branch(code[at], (s32)to - (s32)at); }
    u32 if_not(const DInst &I, int what) {  // a branch taken when it doesn't hold. 0: the conditions, 1: its bool, 2: (JMPU) the bool asked for
        if (what == 0) {
            cond(I);
            w(A::CBZ | 0);
        } else {
            ldrb(0, UB, I.bid);
            w((what == 2 && (I.fnum & 1) ? A::CBNZ : A::CBZ) | 0);
        }
        return here() - 1;
    }
    u32 turn() {  // one of its turns gone: a branch taken when none is left
        w(A::add_imm(A::SUBS, BUDGET, BUDGET, 1));
        w(A::BCOND | A::LE);
        return here() - 1;
    }
    void loop_begin(const DInst &I, u32 l) {
        ldrb(0, UI, I.iid * 4u);
        ldrb(1, UI, I.iid * 4u + 1);
        ldrb(2, UI, I.iid * 4u + 2);
        str_w(0, A::SP, slot(l, 0));
        str_w(2, A::SP, slot(l, 1));
        str_w(1, A::SP, slot(l, 2));
        str_w(1, U, JU(addr) + 8);
    }
    void loop_step(u32 l) {
        ldr_w(0, U, JU(addr) + 8);
        ldr_w(1, A::SP, slot(l, 1));
        w(A::dp(A::ADD, 0, 0, 1));
        str_w(0, U, JU(addr) + 8);
    }
    u32 loop_count(u32 l) {  // a branch taken when it was the last round
        ldr_w(0, A::SP, slot(l, 0));
        w(A::add_imm(A::SUBS, 1, 0, 1));
        str_w(1, A::SP, slot(l, 0));
        w(A::CBZ | 0);
        return here() - 1;
    }
    void loop_leave(u32 l) {  // (one inside another)
        ldr_w(0, A::SP, slot(l, 2));
        str_w(0, U, JU(addr) + 8);
    }
    void emit() {
        mov_x(0, U);
        call((const void *)jit_c_emit);
        out_bank();
    }
    void setemit(u32 v) {
        mov_x(0, U);
        w(A::movz(1, v));
        call((const void *)jit_c_setemit);
    }
    void begin() {
        // the frame: x19 to x23 and the return address, then the loops' slots
        w(0xA9B87BFD);  // stp x29, x30, [sp, -128]!
        w(A::pair8(false, false, 19, 20, A::SP, 16));
        w(A::pair8(false, false, 21, 22, A::SP, 32));
        w(A::strx(23, A::SP, 48));
        mov_x(U, 0), mov_x(UB, 1), mov_x(UI, 2);
        w(A::movz(BUDGET, 1, 1));  // 65536 turns
        out_bank();
    }
    void end() {
        w(A::ldrx(23, A::SP, 48));
        w(A::pair8(false, true, 21, 22, A::SP, 32));
        w(A::pair8(false, true, 19, 20, A::SP, 16));
        w(0xA8C87BFD);  // ldp x29, x30, [sp], 128
        w(A::RET);
    }
    void finish() {  // the constants, after the code
        while (code.size() % 4) w(A::NOP);
        std::map<std::array<u8, 16>, u32> pool;
        for (const Lit &l : lits) {
            std::array<u8, 16> k;
            memcpy(k.data(), l.b, 16);
            auto it = pool.find(k);
            if (it == pool.end()) {
                it = pool.emplace(k, here()).first;
                u32 v[4];
                memcpy(v, l.b, 16);
                for (u32 x : v) w(x);
            }
            put(l.at, it->second);
        }
    }
#undef JU
};
}  // namespace
}  // namespace gpu
