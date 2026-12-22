// The PICA's shader programs the CPU runs, as AArch64 code made on the console (included by shader.cpp, whose decoded instructions and
// interpreter it goes by).
//
// A geometry shader has no path to the GPU here, and the interpreter takes a hundred cycles and more an instruction: a game that draws
// every character and shadow through one had 40 % of a Switch 2's GPU thread in it, and dropped from 30 to 20 fps on a Switch
// (2026-12-20). A build made for one game can bring its programs as C (tools/pica_to_c.py); the loader that plays any game can't, so it
// translates them the first time each runs.
//
// The translation walks the program as the interpreter would, with its stacks of calls, ifs and loops known beforehand: each pair of a
// place and what the stacks hold there is a piece of code of its own, so a call is written out in its caller. What isn't known until it
// runs, the conditions and the loops' counts, is what the code tests. The registers stay in the ShaderUnit, as in the interpreter.
// The first runs of each program are also made by the interpreter, on copies, and one that comes out different is the interpreter's from
// then on (shader_jit).
#pragma once
#include <cstddef>
#include <map>

#include "../../../../port/translator/a64.h"

#ifdef __SWITCH__
#include <switch.h>
#ifdef __SWITCH2__
extern "C" {  // kaiHEN's libkaihen (kaihen.h): its loader service writes what is sent under the code's address
typedef struct {
    u64 offset, size;
} KaihenJitRange;
Result kaihenJitPublishRanges(Jit *j, const KaihenJitRange *ranges, u32 count);
}
#endif
#else
#include <sys/mman.h>
#endif

namespace gpu {
namespace A = translator::a64;
void (*shader_jit_emit)(ShaderUnit &u);  // EMIT, the emitter's way (vertex.cpp); none: as the interpreter does it

namespace {
typedef ShaderFn JitFn;
struct JitProg {
    JitFn fn = nullptr;
    u32 gen = 0, runs = 0;
    bool bad = false;
    std::vector<std::unique_ptr<ShaderProgram>> ones;  // the instructions left to the interpreter, each a program of its own
};

// ---------------------------------------------------------------- memory for the code
constexpr size_t JIT_SIZE = 1u << 20;
struct JitMemory {
    u8 *rw = nullptr, *rx = nullptr;
    size_t used = 0;
    u32 gen = 1;  // the memory full, it starts again: code of another generation is gone
    bool tried = false;
#ifdef __SWITCH__
    Jit jit;
#endif
} jm;
std::map<std::pair<const ShaderProgram *, u32>, JitProg> jit_progs;
struct {  // the last one run, usually the next one too
    const ShaderProgram *p = nullptr;
    u32 entry = 0;
    JitProg *j = nullptr;
} jit_last;

bool jit_memory() {
    if (jm.tried) return jm.rw != nullptr;
    jm.tried = true;
#ifdef __SWITCH__
    Result rc = jitCreate(&jm.jit, JIT_SIZE);
    if (R_SUCCEEDED(rc)) {
        rc = jitTransitionToExecutable(&jm.jit);
        if (R_FAILED(rc)) jitClose(&jm.jit);
    }
    if (R_FAILED(rc)) {
        LOG("[vtx] no memory for code (%08x): shader programs stay with the interpreter\n", (unsigned)rc);
        return false;
    }
    jm.rw = (u8 *)jitGetRwAddr(&jm.jit), jm.rx = (u8 *)jitGetRxAddr(&jm.jit);
#else
    void *p = mmap(nullptr, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
    jm.rw = jm.rx = (u8 *)p;
#endif
    return true;
}

const u8 *jit_put(const std::vector<u32> &code) {
    const size_t n = code.size() * 4;
    if (n > JIT_SIZE) return nullptr;
    if (jm.used + n > JIT_SIZE) jm.used = 0, jm.gen++;
    const size_t at = jm.used;
    jm.used = (at + n + 63) & ~(size_t)63;
#ifdef __SWITCH__
#ifdef __SWITCH2__
    memcpy(jm.rw + at, code.data(), n);
    const KaihenJitRange r = {at, n};
    if (const Result rc = kaihenJitPublishRanges(&jm.jit, &r, 1); R_FAILED(rc)) {
        LOG("[vtx] the code of a shader program wasn't taken: %08x\n", (unsigned)rc);
        return nullptr;
    }
#else
    if (jm.jit.type != JitType_CodeMemory && R_FAILED(jitTransitionToWritable(&jm.jit))) return nullptr;
    memcpy(jm.rw + at, code.data(), n);
    armDCacheFlush(jm.rw + at, n);
    if (jm.jit.type != JitType_CodeMemory && R_FAILED(jitTransitionToExecutable(&jm.jit))) return nullptr;
    armICacheInvalidate(jm.rx + at, n);
#endif
#else
    memcpy(jm.rw + at, code.data(), n);
    __builtin___clear_cache((char *)jm.rx + at, (char *)jm.rx + at + n);
#endif
    return jm.rx + at;
}

// ---------------------------------------------------------------- what the code calls
void jit_emit_plain(ShaderUnit &u) {
    Emitter *e = u.emitter;
    if (e && e->vertex_id < 3) {
        u32 oi = 0;
        for (u32 reg = 0; reg < 16; reg++)
            if (e->output_mask & (1u << reg)) e->buf[e->vertex_id][oi++] = u.r[REG_OUT + u.out_bank + reg];
        if (e->prim_emit && e->emit_prim) e->emit_prim(e);
    }
    u.out_bank ^= 16;
}
void jit_c_emit(ShaderUnit *u) { (shader_jit_emit ? shader_jit_emit : jit_emit_plain)(*u); }
void jit_c_setemit(ShaderUnit *u, u32 v) {
    if (!u->emitter) return;
    u->emitter->vertex_id = v & 3;
    u->emitter->prim_emit = v >> 2 & 1;
    u->emitter->winding = v >> 3 & 1;
}
void jit_c_one(ShaderUnit *u, const ShaderProgram *p) {
    static const bool b[16] = {};
    static const u8 i[4][4] = {};
    shader_run(p, *u, b, i, 0);
}

// ---------------------------------------------------------------- the translator
struct JitCompiler {
    // where the program is and what its stacks hold: as shader_run's, less what only a run knows (the loops' counts, in the frame)
    struct State {
        u16 pc = 0;
        u8 ncall = 0, nif = 0, nloop = 0, pad = 0;  // (compared as bytes: none left over)
        u16 call[4][2] = {}, ife[8][2] = {}, loop[4][2] = {};
        bool operator<(const State &o) const { return memcmp(this, &o, sizeof *this) < 0; }
    };
    enum : u32 { U = 19, UB = 20, UI = 21, OUT = 22, BUDGET = 23 };  // the unit, the bools, the integers, its output bank, loops left
    const ShaderProgram *P;
    JitProg &prog;
    std::vector<u32> code;
    std::map<State, u32> labels;  // where each is, or ~0u
    struct Fix {
        u32 at;
        State to;
    };
    std::vector<Fix> fixes;
    std::vector<State> todo;
    struct Lit {
        u32 at;
        u8 b[16];
    };
    std::vector<Lit> lits;
    std::vector<u32> exits;  // branches to the end
    bool fail = false;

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

    // On to a state: its code next if it has none yet and may come next, else a branch there
    void go(const State &s, State *next, bool *has) {
        auto it = labels.find(s);
        if (it == labels.end()) {
            labels[s] = ~0u;
            if (next && !*has) {
                *next = s, *has = true;
                return;
            }
            todo.push_back(s);
        } else if (it->second != ~0u) {  // back to code already written: no more turns than the interpreter's patience
            w(A::add_imm(A::SUBS, BUDGET, BUDGET, 1));
            exits.push_back(here());
            w(A::BCOND | A::LE);
        }
        fixes.push_back({here(), s});
        w(A::B_);
    }
    // After the instruction at old, pc where it goes: shader_run's own end of a turn, its stacks known
    void after(State s, u32 old, u32 pc, bool brk, State *next, bool *has) {
        pc++;
        if (s.ncall | s.nif | s.nloop) {
            u32 nx = old + 1;
            for (u32 i = 0; i < 4; i++) {
                if (s.ncall == 0 || s.call[s.ncall - 1][0] != nx) break;
                if (i < 3) pc = s.call[s.ncall - 1][1], nx = pc;
                s.ncall--;
                s.call[s.ncall][0] = s.call[s.ncall][1] = 0;
            }
            if (s.nif && s.ife[s.nif - 1][0] == old + 1) {
                pc = s.ife[s.nif - 1][1];
                s.nif--;
                s.ife[s.nif][0] = s.ife[s.nif][1] = 0;
            }
            if (s.nloop && (s.loop[s.nloop - 1][1] == old + 1 || brk)) {
                const u32 l = s.nloop - 1;
                ldr_w(0, U, JU(addr) + 8);
                ldr_w(1, A::SP, slot(l, 1));
                w(A::dp(A::ADD, 0, 0, 1));
                str_w(0, U, JU(addr) + 8);
                State out = s;
                out.pc = s.loop[l][1];
                out.nloop--;
                out.loop[l][0] = out.loop[l][1] = 0;
                if (!brk) {
                    ldr_w(0, A::SP, slot(l, 0));
                    w(A::add_imm(A::SUBS, 1, 0, 1));
                    str_w(1, A::SP, slot(l, 0));
                    const u32 done = here();
                    w(A::CBZ | 0);
                    State again = s;
                    again.pc = s.loop[l][0];
                    go(again, nullptr, nullptr);
                    land(done);
                }
                if (s.nloop > 1) {
                    ldr_w(0, A::SP, slot(l, 2));
                    str_w(0, U, JU(addr) + 8);
                }
                go(out, next, has);
                return;
            }
        }
        s.pc = (u16)pc;
        go(s, next, has);
    }

    void one(const DInst &I) {  // left to the interpreter
        auto p = std::make_unique<ShaderProgram>();
        p->ins.push_back(I);
        mov_x(0, U);
        const u64 a = (u64)(uintptr_t)p.get();
        w(A::X | A::movz(1, a & 0xffff));
        for (u32 h = 1; h < 4; h++) w(A::X | A::movk(1, a >> (16 * h) & 0xffff, h));
        call((const void *)jit_c_one);
        prog.ones.push_back(std::move(p));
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

    // the instruction at s, and where the program goes from it: the state to go on with, if it's not written yet
    bool step(State s, State &next) {
        bool has = false;
        static const DInst end = [] {
            DInst d;
            memset(&d, 0, sizeof d);
            d.op = OP_END;
            return d;
        }();
        const u32 pc = s.pc;
        const DInst &I = pc < P->ins.size() ? P->ins[pc] : end;
        auto if_not = [&](const DInst &I, int what) {  // a branch taken when it doesn't hold. 0: the conditions, 1: its bool, 2: (JMPU) the bool asked for
            if (what == 0) {
                cond(I);
                w(A::CBZ | 0);
            } else {
                ldrb(0, UB, I.bid);
                w((what == 2 && (I.fnum & 1) ? A::CBNZ : A::CBZ) | 0);
            }
            return here() - 1;
        };
        switch (I.op) {
        case OP_END:
            exits.push_back(here());
            w(A::B_);
            return false;
        case OP_NOP: break;
        case OP_BREAK: after(s, pc, pc, true, &next, &has); return has;
        case OP_BREAKC: {
            const u32 no = if_not(I, 0);
            after(s, pc, pc, true, nullptr, nullptr);
            land(no);
            break;
        }
        case OP_JMPC: case OP_JMPU: {
            const u32 no = if_not(I, I.op == OP_JMPC ? 0 : 2);
            after(s, pc, (u32)I.fdst - 1, false, nullptr, nullptr);
            land(no);
            break;
        }
        case OP_CALL: case OP_CALLC: case OP_CALLU: {
            State in = s;
            if (in.ncall == 4) return fail = true, false;
            in.call[in.ncall][0] = (u16)(I.fdst + I.fnum), in.call[in.ncall][1] = (u16)(pc + 1);
            in.ncall++;
            if (I.op == OP_CALL) {
                after(in, pc, (u32)I.fdst - 1, false, &next, &has);
                return has;
            }
            const u32 no = if_not(I, I.op == OP_CALLC ? 0 : 1);
            after(in, pc, (u32)I.fdst - 1, false, nullptr, nullptr);
            land(no);
            break;
        }
        case OP_IFU: case OP_IFC: {
            State in = s;
            if (in.nif == 8) return fail = true, false;
            in.ife[in.nif][0] = I.fdst, in.ife[in.nif][1] = (u16)(I.fdst + I.fnum);
            in.nif++;
            const u32 no = if_not(I, I.op == OP_IFC ? 0 : 1);
            after(in, pc, pc, false, nullptr, nullptr);
            land(no);
            after(s, pc, (u32)I.fdst - 1, false, &next, &has);
            return has;
        }
        case OP_LOOP: {
            if (s.nloop == 4) return fail = true, false;
            ldrb(0, UI, I.iid * 4u);
            ldrb(1, UI, I.iid * 4u + 1);
            ldrb(2, UI, I.iid * 4u + 2);
            str_w(0, A::SP, slot(s.nloop, 0));
            str_w(2, A::SP, slot(s.nloop, 1));
            str_w(1, A::SP, slot(s.nloop, 2));
            str_w(1, U, JU(addr) + 8);
            s.loop[s.nloop][0] = (u16)(pc + 1), s.loop[s.nloop][1] = (u16)(I.fdst + 1);
            s.nloop++;
            break;
        }
        case OP_EMIT:
            mov_x(0, U);
            call((const void *)jit_c_emit);
            out_bank();
            break;
        case OP_SETEMIT:
            mov_x(0, U);
            w(A::movz(1, (I.vid & 3u) | (I.prim ? 4u : 0) | (I.wind ? 8u : 0)));
            call((const void *)jit_c_setemit);
            break;
        default: arith(I); break;
        }
        after(s, pc, pc, false, &next, &has);
        return has;
    }

    bool compile(u32 entry) {
        // the frame: x19 to x23 and the return address, then the loops' slots
        w(0xA9B87BFD);  // stp x29, x30, [sp, -128]!
        w(A::pair8(false, false, 19, 20, A::SP, 16));
        w(A::pair8(false, false, 21, 22, A::SP, 32));
        w(A::strx(23, A::SP, 48));
        mov_x(U, 0), mov_x(UB, 1), mov_x(UI, 2);
        w(A::movz(BUDGET, 1, 1));  // 65536 turns
        out_bank();
        State s;
        s.pc = (u16)entry;
        labels[s] = ~0u;
        todo.push_back(s);
        while (!todo.empty() && !fail) {
            s = todo.back();
            todo.pop_back();
            for (;;) {
                labels[s] = here();
                State next;
                if (labels.size() > 6000 || code.size() > 120000) return false;
                if (!step(s, next) || fail) break;
                s = next;
            }
        }
        if (fail) return false;
        for (u32 at : exits) land(at);
        w(A::ldrx(23, A::SP, 48));
        w(A::pair8(false, true, 21, 22, A::SP, 32));
        w(A::pair8(false, true, 19, 20, A::SP, 16));
        w(0xA8C87BFD);  // ldp x29, x30, [sp], 128
        w(A::RET);
        for (const Fix &f : fixes) code[f.at] = branch(code[f.at], (s32)labels[f.to] - (s32)f.at);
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
            code[l.at] = branch(code[l.at], (s32)it->second - (s32)l.at);
        }
        return true;
    }
#undef JU
};

// The first runs of a program, made by both on copies: whether what they leave is the same
u64 jit_emitted;
void jit_hash_emit(Emitter *e) {
    u64 h = jit_emitted * 31 + e->winding;
    for (const auto &v : e->buf)
        for (const V4 &r : v)
            for (float f : r.v) {
                u32 x;
                memcpy(&x, &f, 4);
                h = (h ^ (f == f ? x : 0x7fc00000u)) * 0x100000001b3ull;
            }
    jit_emitted = h;
}
bool jit_same(const ShaderProgram *p, JitFn fn, const ShaderUnit &u, const bool *b, const u8 (*i)[4], u32 entry) {
    static ShaderUnit c[2];
    static Emitter e[2];
    u64 h[2];
    for (u32 k = 0; k < 2; k++) {
        c[k] = u;
        if (u.emitter) {
            e[k] = *u.emitter;
            e[k].emit_prim = jit_hash_emit;
            c[k].emitter = &e[k];
        }
        jit_emitted = 0;
        if (k) fn(&c[k], b, i);
        else shader_run(p, c[k], b, i, entry);
        h[k] = jit_emitted;
    }
    auto same = [](const V4 &x, const V4 &y) {
        for (u32 l = 0; l < 4; l++)
            if (memcmp(&x.v[l], &y.v[l], 4) && (x.v[l] == x.v[l] || y.v[l] == y.v[l])) return false;
        return true;
    };
    for (u32 r = 0; r < REG_COUNT; r++)
        if (!same(c[0].r[r], c[1].r[r])) return false;
    return h[0] == h[1] && !memcmp(c[0].addr, c[1].addr, sizeof c[0].addr) && !memcmp(c[0].cond, c[1].cond, sizeof c[0].cond) &&
           c[0].out_bank == c[1].out_bank;
}
}  // namespace

ShaderFn shader_jit(const ShaderProgram *p, const ShaderUnit &u, const bool *b, const u8 (*i)[4], u32 entry) {
    if (p != jit_last.p || entry != jit_last.entry || !jit_last.j) jit_last = {p, entry, &jit_progs[{p, entry}]};
    JitProg &j = *jit_last.j;
    if (j.bad) return nullptr;
    if (!j.fn || j.gen != jm.gen) {
        j.bad = true;
        if (!jit_memory()) return nullptr;
        j.ones.clear();
        JitCompiler c{p, j};
        if (!c.compile(entry)) {
            LOG("[vtx] shader program at %u: left to the interpreter\n", entry);
            return nullptr;
        }
        j.fn = (JitFn)(uintptr_t)jit_put(c.code);
        if (!j.fn) return nullptr;
        j.bad = false;
        j.gen = jm.gen;
        if (!j.runs) LOG("[vtx] shader program at %u runs as native code: %u instructions, made here\n", entry, (u32)c.code.size());
    }
    if (j.runs < 64) {
        j.runs++;
        if (!jit_same(p, j.fn, u, b, i, entry)) {
            LOG("[vtx] shader program at %u: its native code's result was another, left to the interpreter\n", entry);
            j.bad = true;
            return nullptr;
        }
    }
    return j.fn;
}

void shader_jit_forget(const ShaderProgram *p) {  // (a program freed: another may come to its address)
    jit_last = {};
    for (auto it = jit_progs.lower_bound({p, 0}); it != jit_progs.end() && it->first.first == p;) it = jit_progs.erase(it);
}

void shader_jit_close() {
    jit_last = {};
    jit_progs.clear();
    jm.tried = false, jm.used = 0;
    if (!jm.rw) return;
#ifdef __SWITCH__
    jitClose(&jm.jit);
#else
    munmap(jm.rw, JIT_SIZE);
#endif
    jm.rw = jm.rx = nullptr;
}
}  // namespace gpu
