// The PICA's shader programs the CPU runs, as AArch64 code made on the console, or a PC's x86-64 (included by shader.cpp, whose decoded
// instructions and interpreter it goes by).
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

#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
#include <switch.h>
#ifdef __SWITCH2__
extern "C" {  // kaiHEN's libkaihen (kaihen.h): its loader service writes what is sent under the code's address
typedef struct {
    u64 offset, size;
} KaihenJitRange;
Result kaihenJitPublishRanges(Jit *j, const KaihenJitRange *ranges, u32 count);
}
#endif
#elif !defined(_WIN32)
#include <sys/mman.h>
#endif

namespace gpu {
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
#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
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
#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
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
#elif defined(_WIN32)
    if (!(jm.rw = jm.rx = (u8 *)desktop_code_memory(JIT_SIZE))) return false;
#else
    void *p = mmap(nullptr, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
    jm.rw = jm.rx = (u8 *)p;
#endif
    return true;
}

template <class T> const u8 *jit_put(const std::vector<T> &code) {
    const size_t n = code.size() * sizeof(T);
    if (n > JIT_SIZE) return nullptr;
    if (jm.used + n > JIT_SIZE) jm.used = 0, jm.gen++;
    const size_t at = jm.used;
    jm.used = (at + n + 63) & ~(size_t)63;
#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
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
}  // namespace
}  // namespace gpu
#ifdef __aarch64__
#include "shader_jit_a64.h"
#else
#include "shader_jit_x64.h"
#endif
namespace gpu {
namespace {
struct JitCompiler {
    // where the program is and what its stacks hold: as shader_run's, less what only a run knows (the loops' counts, in the frame)
    struct State {
        u16 pc = 0;
        u8 ncall = 0, nif = 0, nloop = 0, pad = 0;  // (compared as bytes: none left over)
        u16 call[4][2] = {}, ife[8][2] = {}, loop[4][2] = {};
        bool operator<(const State &o) const { return memcmp(this, &o, sizeof *this) < 0; }
    };
    const ShaderProgram *P;
    JitCode c;
    std::map<State, u32> labels;  // where each is, or ~0u
    struct Fix {
        u32 at;
        State to;
    };
    std::vector<Fix> fixes;
    std::vector<State> todo;
    std::vector<u32> exits;  // branches to the end
    bool fail = false;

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
            exits.push_back(c.turn());
        }
        fixes.push_back({c.jump(), s});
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
                c.loop_step(l);
                State out = s;
                out.pc = s.loop[l][1];
                out.nloop--;
                out.loop[l][0] = out.loop[l][1] = 0;
                if (!brk) {
                    const u32 done = c.loop_count(l);
                    State again = s;
                    again.pc = s.loop[l][0];
                    go(again, nullptr, nullptr);
                    c.land(done);
                }
                if (s.nloop > 1) c.loop_leave(l);
                go(out, next, has);
                return;
            }
        }
        s.pc = (u16)pc;
        go(s, next, has);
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
        switch (I.op) {
        case OP_END:
            exits.push_back(c.jump());
            return false;
        case OP_NOP: break;
        case OP_BREAK: after(s, pc, pc, true, &next, &has); return has;
        case OP_BREAKC: {
            const u32 no = c.if_not(I, 0);
            after(s, pc, pc, true, nullptr, nullptr);
            c.land(no);
            break;
        }
        case OP_JMPC: case OP_JMPU: {
            const u32 no = c.if_not(I, I.op == OP_JMPC ? 0 : 2);
            after(s, pc, (u32)I.fdst - 1, false, nullptr, nullptr);
            c.land(no);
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
            const u32 no = c.if_not(I, I.op == OP_CALLC ? 0 : 1);
            after(in, pc, (u32)I.fdst - 1, false, nullptr, nullptr);
            c.land(no);
            break;
        }
        case OP_IFU: case OP_IFC: {
            State in = s;
            if (in.nif == 8) return fail = true, false;
            in.ife[in.nif][0] = I.fdst, in.ife[in.nif][1] = (u16)(I.fdst + I.fnum);
            in.nif++;
            const u32 no = c.if_not(I, I.op == OP_IFC ? 0 : 1);
            after(in, pc, pc, false, nullptr, nullptr);
            c.land(no);
            after(s, pc, (u32)I.fdst - 1, false, &next, &has);
            return has;
        }
        case OP_LOOP: {
            if (s.nloop == 4) return fail = true, false;
            c.loop_begin(I, s.nloop);
            s.loop[s.nloop][0] = (u16)(pc + 1), s.loop[s.nloop][1] = (u16)(I.fdst + 1);
            s.nloop++;
            break;
        }
        case OP_EMIT:
            c.emit();
            break;
        case OP_SETEMIT:
            c.setemit((I.vid & 3u) | (I.prim ? 4u : 0) | (I.wind ? 8u : 0));
            break;
        default: c.arith(I); break;
        }
        after(s, pc, pc, false, &next, &has);
        return has;
    }

    bool compile(u32 entry) {
        c.begin();
        State s;
        s.pc = (u16)entry;
        labels[s] = ~0u;
        todo.push_back(s);
        while (!todo.empty() && !fail) {
            s = todo.back();
            todo.pop_back();
            for (;;) {
                labels[s] = c.here();
                State next;
                if (labels.size() > 6000 || c.code.size() > JitCode::k_most) return false;
                if (!step(s, next) || fail) break;
                s = next;
            }
        }
        if (fail) return false;
        for (u32 at : exits) c.land(at);
        c.end();
        for (const Fix &f : fixes) c.put(f.at, labels[f.to]);
        c.finish();
        return true;
    }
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
        JitCompiler c{p, JitCode(j.ones)};
        if (!c.compile(entry)) {
            LOG("[vtx] shader program at %u: left to the interpreter\n", entry);
            return nullptr;
        }
        j.fn = (JitFn)(uintptr_t)jit_put(c.c.code);
        if (!j.fn) return nullptr;
        j.bad = false;
        j.gen = jm.gen;
        if (!j.runs) LOG("[vtx] shader program at %u runs as native code: %u %s, made here\n", entry, (u32)c.c.code.size(), sizeof c.c.code[0] == 4 ? "instructions" : "bytes");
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
#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
    jitClose(&jm.jit);
#elif !defined(_WIN32)
    munmap(jm.rw, JIT_SIZE);
#endif
    jm.rw = jm.rx = nullptr;
}
}  // namespace gpu
