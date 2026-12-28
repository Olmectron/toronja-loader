// The Game Boy's code (SM83) translated to the console's own (AArch64): what rec_gba.cpp does for the Advance's, with banks. A block is known by
// its bank and address, and each bank has a table of where its blocks are; the two banks in view say which tables the jumps look in.
// Before a game starts its code is followed from where it begins, into other banks where the code itself says which. The rest is translated
// when first reached, and remembered. Code in memory (a few instructions, in most games) is the interpreter's.
//
// In a block: x19 the machine, x20 its table of pages, x21 the cycles left to the next event, w22 A, w23 BC, w24 DE, w25 HL, w26 SP, and
// the flags apart: w27 is 0 when Z is set, w28 is C, w29's bit 4 is H; N stays in the machine. Each is made only if something may read it.
#include "gb.h"
#include "rec.h"

#include <stddef.h>
#include <time.h>

#include <algorithm>

namespace gbx {

namespace {
enum { FZ = 8, FN = 4, FH = 2, FC = 1, FALL = 15 };
enum { F_RD, F_POP, F_WR, F_PUSH, F_STEP, F_COUNT, H_LO = F_COUNT, H_HI, H_CODE };
enum { S_ENTER, S_EXIT, S_HEAD, S_DYN, S_STEP, S_FN, S_COUNT = S_FN + F_STEP };

struct Op {
    u32 addr, op, cb, imm, len;
    u32 cost;         // cycles (a branch: not taken)
    u32 more;         // and if it is
    u32 ahead;        // those of the block after it
    u8 fl_w, fl_r, need;
    bool ends;        // surely leaves the block
    bool step;        // the interpreter's
};
constexpr u32 k_none = ~0u;
}  // namespace

struct GbRec : Asm {
    Gb &g;
    CodeMem mem;
    u32 stub[S_COUNT];
    void (*enter)(Gb *, void *) = nullptr;
    std::vector<u32> where;    // by bank and address: the block's first word, 0 none
    std::vector<u64> starts;   // (the search's)
    bool searching = false, low_moves = false, full = false, arrived = false;
    std::vector<u32> learned;
    std::string learned_path;
    u64 n_enter = 0, n_late = 0, n_blocks = 0;
    std::vector<Op> ops;
    struct Slow {
        u32 from, from2, back, fn, ea, v, d, pc, ahead;
    };
    std::vector<Slow> slow;
    struct Fix {
        u32 at, key, pc;
    };
    std::vector<Fix> fixes;

    explicit GbRec(Gb &g_) : g(g_) {}

    // ---- reading: a place is bank << 14 | address in it; 0x4000 to 0x7fff of a bank and 0 to 0x3fff of bank 0 (or another, seen low)
    // (a key: bank << 16 | address as the program sees it)
    u32 place(u32 key) const { return (key >> 16) << 14 | (key & 0x3fff); }
    u8 byte(u32 key) const { return g.rom[place(key) % g.rom_size]; }
    static bool same_side(u32 a, u32 b) { return ((a ^ b) & 0xc000) == 0; }
    // the tables: a bank seen low and seen high are different code
    u32 slot(u32 key) const { return (key >> 16) * 0x8000 + (key & 0x7fff); }

    Op decode(u32 key) const {
        Op o = {};
        const u32 a = key & 0xffff;
        o.addr = a, o.op = byte(key), o.len = gb_length[o.op];
        for (u32 i = 1; i < o.len; i++) o.imm |= (u32)byte((key & ~0xffffu) | ((a + i) & 0x7fff)) << (8 * (i - 1));
        const u32 op = o.op, y = op >> 3 & 7, z = op & 7;
        auto cost = [&](u32 c) { o.cost = c; };
        if (!same_side(a, a + o.len - 1) || a + o.len > 0x8000) return o.step = o.ends = true, o;
        if (op >= 0x40 && op < 0xc0) {
            if (op == 0x76) return o.step = o.ends = true, o;
            cost(z == 6 || (op < 0x80 && y == 6) ? 2 : 1);
            if (op >= 0x80) o.fl_w = FALL, o.fl_r = y == 1 || y == 3 ? FC : 0;
            return o;
        }
        if (op < 0x40) {
            switch (z) {
            case 0:
                if (op == 0) return cost(1), o;
                if (op == 0x08 || op == 0x10) return o.step = o.ends = true, o;
                if (op == 0x18) return cost(3), o.ends = true, o;
                return cost(2), o.more = 1, o.fl_r = y & 2 ? FC : FZ, o;
            case 1: return op & 8 ? (cost(2), o.fl_w = FN | FH | FC, o) : (cost(3), o);
            case 2: return cost(2), o;
            case 3: return cost(2), o;
            case 4: case 5: return cost(y == 6 ? 3 : 1), o.fl_w = FZ | FN | FH, o;
            case 6: return cost(y == 6 ? 3 : 2), o;
            default:
                if (y == 4) return o.step = o.ends = true, o;  // daa
                cost(1);
                o.fl_w = y < 4 ? FALL : y == 5 ? FN | FH : FN | FH | FC, o.fl_r = y == 2 || y == 3 || y == 7 ? FC : 0;
                return o;
            }
        }
        switch (z) {
        case 0:
            if (op < 0xe0) return cost(2), o.more = 3, o.fl_r = y & 2 ? FC : FZ, o;
            if (op == 0xe0 || op == 0xf0) return cost(3), o;
            return cost(op == 0xe8 ? 4 : 3), o.fl_w = FALL, o;
        case 1:
            if (op == 0xc9) return cost(4), o.ends = true, o;
            if (op == 0xd9) return o.step = o.ends = true, o;
            if (op == 0xe9) return cost(1), o.ends = true, o;
            if (op == 0xf9) return cost(2), o;
            return cost(3), o.fl_w = op == 0xf1 ? FALL : 0, o;
        case 2:
            if (op == 0xe2 || op == 0xf2) return cost(2), o;
            if (op == 0xea || op == 0xfa) return cost(4), o;
            return cost(3), o.more = 1, o.fl_r = y & 2 ? FC : FZ, o;
        case 3:
            if (op == 0xc3) return cost(4), o.ends = true, o;
            if (op == 0xf3) return cost(1), o;
            if (op != 0xcb) return o.step = o.ends = true, o;
            o.cb = o.imm;
            {
                const u32 k = o.cb >> 6, b = o.cb >> 3 & 7;
                cost((o.cb & 7) != 6 ? 2 : k == 1 ? 3 : 4);
                if (k == 0) o.fl_w = FALL, o.fl_r = b == 2 || b == 3 ? FC : 0;
                if (k == 1) o.fl_w = FZ | FN | FH;
            }
            return o;
        case 4:
            if (op >= 0xe0) return o.step = o.ends = true, o;
            return cost(3), o.more = 3, o.fl_r = y & 2 ? FC : FZ, o;
        case 5:
            if (op == 0xcd) return cost(6), o.ends = true, o;
            if (op & 8) return o.step = o.ends = true, o;
            return cost(4), o.fl_r = op == 0xf5 ? FALL : 0, o;
        case 6: return cost(2), o.fl_w = FALL, o.fl_r = y == 1 || y == 3 ? FC : 0, o;
        default: return cost(4), o.ends = true, o;  // rst
        }
    }
    // where a branch goes, as a key (k_none: only the program will know)
    u32 target(u32 from, u32 to) const {
        if (to >= 0x8000) return k_none;
        if (((from ^ to) & 0x4000) == 0) return (from & ~0xffffu) | to;
        if (to >= 0x4000) return g.rom_banks == 2 ? 0x10000 | to : k_none;
        return low_moves ? k_none : to;
    }
    static u32 branch_to(const Op &o) {
        const u32 op = o.op;
        if (op == 0x18 || (op < 0x40 && (op & 7) == 0)) return (o.addr + 2 + (u32)(s32)(s8)o.imm) & 0xffff;
        if ((op & 0xc7) == 0xc7) return op & 0x38;
        return o.imm;
    }
    static bool branches(const Op &o) {  // to a known address
        const u32 op = o.op;
        return !o.step && (op == 0x18 || (op < 0x40 && (op & 7) == 0 && op >= 0x20) || op == 0xc3 || op == 0xcd || (op & 0xc7) == 0xc7 ||
                           ((op & 0xe7) == 0xc2) || ((op & 0xe7) == 0xc4));
    }
    static bool calls(const Op &o) { return o.op == 0xcd || (o.op & 0xe7) == 0xc4 || (o.op & 0xc7) == 0xc7; }

    bool is_start(u32 key) const {
        const u32 s = slot(key);
        return starts[s >> 6] >> (s & 63) & 1;
    }
    void read_block(u32 key, u32 &total, u32 &bound) {
        ops.clear();
        u32 a = key;
        total = bound = 0;
        for (;;) {
            Op o = decode(a);
            ops.push_back(o);
            total += o.cost;
            if (o.more) bound = std::max(bound, total + o.more);
            a += o.len;
            if (o.ends) break;
            if (!same_side(key, a) || total > 100 || (searching && is_start(a))) break;
        }
        bound = std::max({bound, total + ops.back().step, 1u});  // (the interpreter's instruction starts before the event too)
        u32 after = 0;
        u8 need = FALL;
        for (size_t i = ops.size(); i-- > 0;) {
            Op &o = ops[i];
            o.ahead = after, after += o.cost;
            if (o.more || o.step || (rec_strict && may_store(o))) need = FALL;
            o.need = o.fl_w & need;
            need = (u8)((need & ~o.fl_w) | o.fl_r);
        }
    }
    static bool may_store(const Op &o) {
        const u32 op = o.op;
        return (op >= 0x70 && op < 0x78) || (op < 0x40 && ((op & 0xf) == 2 || op == 0x34 || op == 0x35 || op == 0x36)) || op == 0xe0 || op == 0xe2 ||
               op == 0xea || (op & 0xcf) == 0xc5 || (op == 0xcb && (o.cb & 7) == 6 && o.cb >> 6 != 1);
    }

    // ---------------------------------------------------------------- writing it
    static constexpr u32 CPU = 19, PT = 20, BUD = 21, RA = 22, BC = 23, DE = 24, HL = 25, RSP = 26, Z = 27, C = 28, H = 29;
#define OFF(f) ((u32)offsetof(GbCpu, f))
    void byte_of(u32 d, u32 n) { e(A::ubfx(d, n, 0, 8)); }
    u32 get(u32 r, u32 tmp) {  // (not (HL))
        if (r == 7) return RA;
        const u32 p = BC + (r >> 1);
        e(A::ubfx(tmp, p, r & 1 ? 0 : 8, 8));
        return tmp;
    }
    void put(u32 r, u32 v) {  // the low eight bits of v
        if (r == 7) return byte_of(RA, v);
        e(A::bfi(BC + (r >> 1), v, r & 1 ? 0 : 8, 8));
    }
    void put_const(u32 r, u32 v) {
        if (r == 7) return mov_const(RA, v);
        mov_const(9, v), put(r, 9);
    }
    static u32 pair(u32 k) { return k == 3 ? RSP : BC + k; }
    void set_n(u32 v) {
        if (v) mov_const(9, 1);
        e(A::mem_at(A::STR, v ? 9 : A::ZR, CPU, OFF(n)));
    }

    // ---- memory
    void slow_call(u32 fn, u32 pc, u32 ahead) { call(stub[S_FN + fn]), e(pc), e(ahead); }
    void load(const Op &o, u32 d, u32 ea, u32 later) {  // later: this instruction's cycles after the access
        if (ea != 1) e(A::mov(1, ea));
        e(A::shift_imm(A::LSR, 10, 1, 8));
        ldr_index(10, PT, 10);
        Slow s = {cbz(10, true), 0, 0, F_RD, 1, 0, d, o.addr + o.len, o.ahead + later};
        e(A::mem_x(A::LDRB, d, 10, 1));
        s.back = at;
        slow.push_back(s);
    }
    void store(const Op &o, u32 ea, u32 v) {
        if (ea != 1) e(A::mov(1, ea));
        e(A::shift_imm(A::LSR, 10, 1, 8));
        e(A::add_imm(A::ADD, 10, 10, 256));
        ldr_index(10, PT, 10);
        Slow s = {cbz(10, true), 0, 0, F_WR, 1, v, 0, o.addr + o.len, o.ahead};
        e(A::mem_x(A::STRB, v, 10, 1));
        s.back = at;
        slow.push_back(s);
    }
    static u32 hram_at(u32 a) { return (u32)offsetof(GbState, hram) + (a - 0xff80); }
    void load_const(const Op &o, u32 a) {  // into A
        if (a >= 0xff80) return e(0x39400000 | hram_at(a) << 10 | CPU << 5 | RA);  // ldrb
        mov_const(1, a);
        if (a >= 0xff00) return slow_call(F_RD, o.addr + o.len, o.ahead), byte_of(RA, 0);
        load(o, RA, 1, 0);
    }
    void store_const(const Op &o, u32 a) {
        if (a >= 0xff80 && a < 0xffff) return e(0x39000000 | hram_at(a) << 10 | CPU << 5 | RA);  // strb
        mov_const(1, a);
        if (a >= 0xff00 || a < 0x8000) return e(A::mov(2, RA)), slow_call(F_WR, o.addr + o.len, o.ahead);
        store(o, 1, RA);
    }
    void push(u32 v, u32 pc, u32 ahead) {  // (pc: where the program is after it)
        e(A::add_imm(A::SUB, 1, RSP, 2));
        e(A::uxth(RSP, 1));
        e(A::shift_imm(A::LSR, 10, RSP, 8));
        e(A::add_imm(A::ADD, 10, 10, 256));
        ldr_index(10, PT, 10);
        Slow s = {cbz(10, true), 0, 0, F_PUSH, RSP, v, 0, pc, ahead};
        limm(A::AND, 11, RSP, 0xff);
        e(A::add_imm(A::SUBS, A::ZR, 11, 0xff));
        s.from2 = bcond(A::EQ);
        e(A::mem_x(A::STRH, v, 10, RSP));
        s.back = at;
        slow.push_back(s);
    }
    void pop(u32 d, u32 pc, u32 ahead) {
        e(A::shift_imm(A::LSR, 10, RSP, 8));
        ldr_index(10, PT, 10);
        Slow s = {cbz(10, true), 0, 0, F_POP, RSP, 0, d, pc, ahead};
        limm(A::AND, 11, RSP, 0xff);
        e(A::add_imm(A::SUBS, A::ZR, 11, 0xff));
        s.from2 = bcond(A::EQ);
        e(A::mem_x(A::LDRH, d, 10, RSP));
        s.back = at;
        slow.push_back(s);
        e(A::add_imm(A::ADD, RSP, RSP, 2));
        e(A::uxth(RSP, RSP));
    }
    void slow_path(const Slow &s) {
        bind(s.from);
        if (s.from2) bind(s.from2);
        if (s.ea != 1) e(A::mov(1, s.ea));
        if (s.fn == F_WR || s.fn == F_PUSH) e(A::mov(2, s.v));
        slow_call(s.fn, s.pc, s.ahead);
        if (s.fn == F_RD || s.fn == F_POP) e(A::mov(s.d, 0));
        go(s.back);
    }

    // ---- sums
    void alu(u32 op, u32 v, u8 need) {
        const bool sum = op < 4 || op == 7;
        if (sum) {
            const bool sub = op >= 2;
            e(A::dp(sub ? A::SUB : A::ADD, 11, RA, v));
            if (op == 1 || op == 3) e(A::dp(sub ? A::SUB : A::ADD, 11, 11, C));
            if (need & FC) e(A::ubfx(C, 11, 8, 1));
            if (need & FH) e(A::dp(A::EOR, H, RA, v)), e(A::dp(A::EOR, H, H, 11));
            if (need & FN) set_n(sub);
            if (op == 7) {
                if (need & FZ) byte_of(Z, 11);
                return;
            }
            byte_of(RA, 11);
        } else {
            e(A::dp(op == 4 ? A::AND : op == 5 ? A::EOR : A::ORR, RA, RA, v));
            if (need & FC) e(A::movz(C, 0));
            if (need & FH) e(A::movz(H, op == 4 ? 16 : 0));
            if (need & FN) set_n(0);
        }
        if (need & FZ) e(A::mov(Z, RA));
    }
    void inc(u32 v, bool down, u8 need) {  // w11 the result
        e(A::add_imm(down ? A::SUB : A::ADD, 11, v, 1));
        if (need & FH) e(A::dp(A::EOR, H, v, 11));
        if (need & FN) set_n(down);
        if (need & FZ) byte_of(Z, 11);
    }
    void shift(u32 b, u32 v, u8 need, bool z) {  // v into w11
        const bool nc = need & FC;
        const bool left = b == 0 || b == 2 || b == 4;
        if (b == 6) {  // swap
            e(A::shift_imm(A::LSR, 11, v, 4));
            e(A::bfi(11, v, 4, 4));
            if (nc) e(A::movz(C, 0));
        } else {
            switch (b) {
            case 0: e(A::shift_imm(A::LSR, 11, v, 7)), e(A::dp(A::ORR, 11, 11, v, A::LSL, 1)); break;
            case 1: e(A::shift_imm(A::LSR, 11, v, 1)), e(A::bfi(11, v, 7, 1)); break;
            case 2: e(A::dp(A::ORR, 11, C, v, A::LSL, 1)); break;
            case 3: e(A::shift_imm(A::LSR, 11, v, 1)), e(A::dp(A::ORR, 11, 11, C, A::LSL, 7)); break;
            case 4: e(A::shift_imm(A::LSL, 11, v, 1)); break;
            case 5: e(A::sxtb(11, v)), e(A::ubfx(11, 11, 1, 8)); break;
            default: e(A::shift_imm(A::LSR, 11, v, 1)); break;
            }
            if (nc) e(A::ubfx(C, v, left ? 7 : 0, 1));
        }
        if (need & FH) e(A::movz(H, 0));
        if (need & FN) set_n(0);
        if (need & FZ) z ? byte_of(Z, 11) : e(A::movz(Z, 1));
    }

    // ---- leaving
    void to_block(u32 from, u32 to) {
        const u32 key = target(from, to);
        if (key == k_none) return mov_const(0, to), go(stub[S_DYN]);
        fixes.push_back({at, key, to}), e(A::B_);
    }
    void join() {
        for (const Fix &f : fixes) {
            const u32 w = where[slot(f.key)];
            if (w) {
                bind(f.at, w);
                continue;
            }
            bind(f.at, at);
            mov_const(0, f.pc);
            go(stub[S_DYN]);
        }
        fixes.clear();
    }

    void emit_op(const Op &o, u32 key) {
        const u32 op = o.op, y = op >> 3 & 7, z = op & 7, from = (key & ~0xffffu) | o.addr, next = o.addr + o.len;
        if (o.step) {
            call(stub[S_STEP]);
            e(o.addr), e(0);
            return;
        }
        u32 skip = 0;
        if (o.more) {  // a branch with a condition: over it if it doesn't hold
            const u32 k = y & 3;
            skip = k == 0 ? cbz(Z) : k == 1 ? cbnz(Z) : k == 2 ? cbnz(C) : cbz(C);
            add_x(BUD, BUD, (s32)o.ahead - (s32)o.more);
        }
        const u32 ahead = o.more ? 0 : o.ahead;
        if (op >= 0x40 && op < 0x80) {
            if (z == 6) load(o, 0, HL, 0), put(y, 0);
            else if (y == 6) store(o, HL, get(z, 11));
            else if (y != z) {
                if (z == 7) put(y, RA);
                else if (y == 7) get(z, 9), e(A::mov(RA, 9));
                else get(z, 9), put(y, 9);
            }
            return;
        }
        if (op >= 0x80 && op < 0xc0) {
            if (z == 6) return load(o, 0, HL, 0), alu(y, 0, o.need);
            if (z == 7 && y == 5) {  // xor a
                e(A::movz(RA, 0));
                if (o.need & FC) e(A::movz(C, 0));
                if (o.need & FH) e(A::movz(H, 0));
                if (o.need & FN) set_n(0);
                if (o.need & FZ) e(A::movz(Z, 0));
                return;
            }
            return alu(y, get(z, 10), o.need);
        }
        if (op < 0x40) {
            switch (z) {
            case 0:
                if (op) to_block(from, branch_to(o));
                break;
            case 1: {
                const u32 p = pair(op >> 4);
                if (!(op & 8)) return mov_const(p, o.imm);
                e(A::dp(A::ADD, 11, HL, p));
                if (o.need & FH) e(A::dp(A::EOR, H, HL, p)), e(A::dp(A::EOR, H, H, 11)), e(A::shift_imm(A::LSR, H, H, 8));
                if (o.need & FC) e(A::shift_imm(A::LSR, C, 11, 16));
                if (o.need & FN) set_n(0);
                return e(A::uxth(HL, 11));
            }
            case 2: {
                const u32 p = op < 0x10 ? BC : op < 0x20 ? DE : HL;
                e(A::mov(1, p));
                if (op >= 0x20) e(A::add_imm(op >= 0x30 ? A::SUB : A::ADD, HL, HL, 1)), e(A::uxth(HL, HL));
                return op & 8 ? load(o, RA, 1, 0) : store(o, 1, RA);
            }
            case 3: {
                const u32 p = pair(op >> 4);
                e(A::add_imm(op & 8 ? A::SUB : A::ADD, p, p, 1));
                return e(A::uxth(p, p));
            }
            case 4:
            case 5:
                if (y == 6) return load(o, 0, HL, 1), inc(0, z == 5, o.need), byte_of(11, 11), store(o, HL, 11);
                return inc(get(y, 10), z == 5, o.need), put(y, 11);
            case 6:
                if (y == 6) return mov_const(11, o.imm), store(o, HL, 11);
                return put_const(y, o.imm);
            default:
                if (y < 4) return shift(y, RA, o.need, false), byte_of(RA, 11);
                if (y == 5) {
                    limm(A::EOR, RA, RA, 0xff);
                    if (o.need & FH) e(A::movz(H, 16));
                    if (o.need & FN) set_n(1);
                    return;
                }
                if (o.need & FC) y == 6 ? e(A::movz(C, 1)) : limm(A::EOR, C, C, 1);
                if (o.need & FH) e(A::movz(H, 0));
                if (o.need & FN) set_n(0);
                return;
            }
            if (skip) bind(skip);
            return;
        }
        switch (z) {
        case 0:
            if (op == 0xe0) return store_const(o, 0xff00 | o.imm);
            if (op == 0xf0) return load_const(o, 0xff00 | o.imm);
            if (op < 0xe0) {  // ret, if
                pop(0, next, 1);
                go(stub[S_DYN]);
                break;
            }
            {
                const u32 v = (u32)(s32)(s8)o.imm;
                if (o.need & FC) byte_of(9, RSP), e(A::add_imm(A::ADD, 9, 9, o.imm)), e(A::shift_imm(A::LSR, 9, 9, 8));
                mov_const(10, v);
                e(A::dp(A::ADD, 11, RSP, 10));
                if (o.need & FH) e(A::dp(A::EOR, H, RSP, 10)), e(A::dp(A::EOR, H, H, 11));
                if (o.need & FC) e(A::mov(C, 9));
                if (o.need & FN) set_n(0);
                if (o.need & FZ) e(A::movz(Z, 1));
                return e(A::uxth(op == 0xe8 ? RSP : HL, 11));
            }
        case 1:
            if (op == 0xc9) return pop(0, next, 1), go(stub[S_DYN]);
            if (op == 0xe9) return e(A::mov(0, HL)), go(stub[S_DYN]);
            if (op == 0xf9) return e(A::mov(RSP, HL));
            if (op != 0xf1) return pop(pair(op >> 4 & 3), next, ahead);
            pop(0, next, ahead);
            e(A::ubfx(RA, 0, 8, 8));
            if (o.need & FZ) e(A::ubfx(Z, 0, 7, 1)), limm(A::EOR, Z, Z, 1);
            if (o.need & FN) e(A::ubfx(9, 0, 6, 1)), e(A::mem_at(A::STR, 9, CPU, OFF(n)));
            if (o.need & FH) e(A::shift_imm(A::LSR, H, 0, 1));
            if (o.need & FC) e(A::ubfx(C, 0, 4, 1));
            return;
        case 2:
            if (op == 0xe2 || op == 0xf2) {
                byte_of(1, BC);
                limm(A::ORR, 1, 1, 0xff00);
                if (op == 0xe2) e(A::mov(2, RA)), slow_call(F_WR, next, ahead);
                else slow_call(F_RD, next, ahead), byte_of(RA, 0);
                return;
            }
            if (op == 0xea) return store_const(o, o.imm);
            if (op == 0xfa) return load_const(o, o.imm);
            to_block(from, o.imm);
            break;
        case 3:
            if (op == 0xc3) return to_block(from, o.imm);
            if (op == 0xf3) return e(A::mem_at(A::STR, A::ZR, CPU, OFF(ime))), e(A::mem_at(A::STR, A::ZR, CPU, OFF(ime_soon)));
            {
                const u32 k = o.cb >> 6, b = o.cb >> 3 & 7, r = o.cb & 7;
                u32 v = 0;
                if (r == 6) load(o, 0, HL, k == 1 ? 0 : 1);
                else v = get(r, 10);
                if (k == 0) {
                    shift(b, v, o.need, true);
                } else if (k == 1) {
                    if (o.need & FZ) e(A::ubfx(Z, v, b, 1));
                    if (o.need & FH) e(A::movz(H, 16));
                    if (o.need & FN) set_n(0);
                    return;
                } else {
                    limm(k == 2 ? A::AND : A::ORR, 11, v, k == 2 ? ~(1u << b) : 1u << b);
                }
                if (r == 6) byte_of(11, 11), store(o, HL, 11);
                else put(r, 11);
                return;
            }
        case 5:
            if (op != 0xcd) {
                if (op != 0xf5) return push(pair(op >> 4 & 3), next, ahead);
                e(A::dp(A::SUBS, A::ZR, Z, A::ZR));
                e(A::cset(9, A::EQ));
                e(A::mem_at(A::LDR, 10, CPU, OFF(n)));
                e(A::dp(A::ORR, 9, 10, 9, A::LSL, 1));
                e(A::ubfx(10, H, 4, 1));
                e(A::dp(A::ORR, 9, 10, 9, A::LSL, 1));
                e(A::dp(A::ORR, 9, C, 9, A::LSL, 1));
                e(A::shift_imm(A::LSL, 9, 9, 4));
                e(A::dp(A::ORR, 2, 9, RA, A::LSL, 8));
                return push(2, next, ahead);
            }
            [[fallthrough]];
        case 4:
        case 7:
            mov_const(2, next);
            push(2, branch_to(o), ahead);
            to_block(from, branch_to(o));
            break;
        case 6: mov_const(10, o.imm); return alu(y, 10, o.need);
        }
        if (skip) bind(skip);
    }

    void write_block(u32 key) {
        u32 total, bound;
        read_block(key, total, bound);
        slow.clear();
        call(stub[S_HEAD]);
        e(key & 0xffff);
        const u32 entry = at;
        e(A::add_imm(A::SUB | A::X, 9, BUD, bound));
        bind(tbnz(9, 63), entry - 2);
        if (total) e(A::add_imm(A::SUB | A::X, BUD, BUD, total));
        for (const Op &o : ops) emit_op(o, key);
        const Op &last = ops.back();
        if (!last.ends) to_block((key & ~0xffffu) | last.addr, last.addr + last.len);
        for (const Slow &s : slow) slow_path(s);
        where[slot(key)] = entry;
        n_blocks++;
    }
    static constexpr u32 k_room = 8192;

    // ---------------------------------------------------------------- the code around the blocks
    static constexpr u32 k_saved = 8;  // a, bc, de, hl, sp in the machine's order, then z, h, c
    void state(bool out) {
        const u32 at_[k_saved] = {OFF(a), OFF(bc), OFF(de), OFF(hl), OFF(sp), OFF(z), OFF(c), OFF(h)};
        for (u32 i = 0; i < k_saved; i++) e(A::mem_at(out ? A::STR : A::LDR, RA + i, CPU, at_[i]));
        e(out ? A::strx(BUD, CPU, OFF(budget)) : A::ldrx(BUD, CPU, OFF(budget)));
    }
    void leave_code() {
        for (u32 i = 0; i < 5; i++) e(A::pair8(false, true, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
        e(0xA8C67BFD);  // ldp x29, x30, [sp], #96
        e(A::RET);
    }
    void make_stubs() {
        at = 0;
        e(A::NOP);  // (word 0 is no block)
        stub[S_ENTER] = at;
        e(0xA9BA7BFD);  // stp x29, x30, [sp, #-96]!
        for (u32 i = 0; i < 5; i++) e(A::pair8(false, false, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
        e(A::mov(CPU, 0) | A::X);
        e(A::mov(17, 1) | A::X);
        mov_const(9, (u32)((const u8 *)g.rd - (const u8 *)&g));
        e(A::dp(A::ADD | A::X, PT, CPU, 9));
        state(false);
        e(A::BR | 17 << 5);
        stub[S_HEAD] = at;  // it doesn't fit before the event: its address follows the call
        e(A::mem_at(A::LDR, 9, 30, 0));
        e(A::mem_at(A::STR, 9, CPU, OFF(pc)));
        e(A::movz(9, 1));
        e(A::mem_at(A::STR, 9, CPU, OFF(raw)));
        stub[S_EXIT] = at;
        state(true);
        leave_code();
        stub[S_DYN] = at;  // to the address in w0
        e(A::mem_at(A::STR, 0, CPU, OFF(pc)));
        bind(tbnz(0, 15), stub[S_EXIT]);
        const u32 high = tbnz(0, 14);
        e(A::ldrx(9, CPU, OFF(host) + 8 * H_LO));
        const u32 on = jump();
        bind(high);
        e(A::ldrx(9, CPU, OFF(host) + 8 * H_HI));
        bind(on);
        e(0xB8607800 | 0 << 16 | 9 << 5 | 9);  // ldr w9, [x9, x0, lsl #2]
        bind(cbz(9), stub[S_EXIT]);
        e(A::ldrx(10, CPU, OFF(host) + 8 * H_CODE));
        e(A::dp(A::ADD | A::X, 9, 10, 9, A::LSL, 2));
        e(A::BR | 9 << 5);
        stub[S_STEP] = at;  // an instruction of the interpreter's, and out: its address follows
        e(A::mem_at(A::LDR, 9, 30, 0));
        e(A::mem_at(A::STR, 9, CPU, OFF(pc)));
        state(true);
        e(A::mov(0, CPU) | A::X);
        e(A::ldrx(16, CPU, OFF(host) + 8 * F_STEP));
        e(0xD63F0000 | 16 << 5);
        leave_code();
        u32 body[2];
        for (int st = 0; st < 2; st++) {
            body[st] = at;
            e(0x28C10000 | 11 << 10 | 30 << 5 | 10);  // ldp w10, w11, [x30], #8
            e(A::mem_at(A::STR, 10, CPU, OFF(pc)));
            e(A::mem_at(A::STR, 11, CPU, OFF(ahead)));
            e(A::strx(BUD, CPU, OFF(budget)));
            e(0xF81F0C00 | 31 << 5 | 30);  // str x30, [sp, #-16]!
            e(A::mov(0, CPU) | A::X);
            e(A::add_imm(A::ADD | A::X, 17, CPU, OFF(host)));
            ldr_index(16, 17, 16);
            e(0xD63F0000 | 16 << 5);
            e(0xF8410400 | 31 << 5 | 30);  // ldr x30, [sp], #16
            e(A::ldrx(BUD, CPU, OFF(budget)));
            if (st) e(A::mem_at(A::LDR, 11, CPU, OFF(ahead))), e(A::mem_at(A::LDR, 10, CPU, OFF(leave)));
            e(A::mem_at(A::STR, A::ZR, CPU, OFF(ahead)));
            if (st) {
                const u32 off = cbnz(10);
                e(A::RET);
                bind(off);
                e(A::dp(A::ADD | A::X, BUD, BUD, 11));
                go(stub[S_EXIT]);
            } else {
                e(A::RET);
            }
        }
        for (u32 f = 0; f < F_STEP; f++) stub[S_FN + f] = at, e(A::movz(16, f)), go(body[f >= F_WR]);
    }

    // ---------------------------------------------------------------- the search
    std::vector<u32> todo;
    void add_start(u32 key) {
        if (key == k_none || (key >> 16) >= g.rom_banks || is_start(key)) return;
        const u32 s = slot(key);
        starts[s >> 6] |= 1ull << (s & 63);
        todo.push_back(key);
    }
    void follow(u32 key) {
        u32 a = key, bank = 0;
        int va = -1;  // what A surely holds
        for (;;) {
            if (!same_side(key, a) || (a != key && is_start(a))) return;
            const Op o = decode(a);
            if (o.op == 0xff || (!o.op && !byte(a + 1) && !byte(a + 2))) return;  // (not code)
            if (branches(o)) {
                const u32 to = branch_to(o);
                u32 t = target(a, to);
                if (t == k_none && to >= 0x4000 && to < 0x8000 && bank) t = bank << 16 | to;
                add_start(t);
            }
            if (o.op == 0x3e) va = (int)o.imm;
            else if (o.op == 0xea && o.imm >= 0x2000 && o.imm < 0x4000 && va > 0) bank = (u32)va;
            else if (o.op != 0xea && o.op != 0xe0 && (o.op & 0xcf) != 0xc5 && (o.op & 0xcf) != 0x01) va = -1;
            a += o.len;
            if (o.step && o.op != 0x10 && o.op != 0x76 && o.op != 0x27 && o.op != 0x08 && o.op != 0xfb) return;
            if (calls(o) || o.step) {
                if (same_side(key, a)) add_start(a);
                if (o.op != 0xcd && (o.op & 0xc7) != 0xc7 && !o.step) continue;
                return;
            }
            if (o.ends) return;
        }
    }

    bool open(const std::string &path) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        learned_path = path, learned = learned_read(path, id());
        if (!code_alloc(mem)) return false;
        w = (u32 *)mem.rw, limit = (u32)(mem.size / 4);
        low_moves = g.mbc == MBC_1 && (g.multi || g.rom_banks > 32);
        where.assign((size_t)g.rom_banks * 0x8000, 0), starts.assign((size_t)g.rom_banks * 0x200, 0);
        code_begin(mem);
        make_stubs();
        for (u32 a : {0x100, 0x40, 0x48, 0x50, 0x58, 0x60}) add_start(a);
        for (u32 k : learned) add_start(k);
        while (!todo.empty()) {
            const u32 k = todo.back();
            todo.pop_back();
            follow(k);
        }
        searching = true;
        u64 n_ops = 0;
        for (size_t i = 0; i < starts.size() && !full; i++)
            for (u64 m = starts[i]; m && !full; m &= m - 1) {
                const u32 s = (u32)(i * 64 + __builtin_ctzll(m));
                u32 key = (s >> 15) << 16 | (s & 0x7fff);
                while (!where[slot(key)]) {  // (a long run is cut in several)
                    if (at + k_room + fixes.size() * 3 > limit / 4 * 3) {
                        full = true;
                        break;
                    }
                    write_block(key);
                    n_ops += ops.size();
                    const Op &last = ops.back();
                    const u32 next = (key & ~0xffffu) | (last.addr + last.len);
                    if (last.ends || !same_side(key, next) || is_start(next)) break;
                    key = next;
                }
            }
        join();
        searching = false, full = false;
        std::vector<u64>().swap(starts);
        code_end(mem, 0, at * 4);
        code_keep(mem, (size_t)at * 4 + (6u << 20)), limit = (u32)(mem.size / 4);
        enter = (void (*)(Gb *, void *))(mem.rx + 4 * stub[S_ENTER]);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        log("[rec] %llu blocks, %llu instructions, %u KB of code in %.2f s; %u known from before\n", (unsigned long long)n_blocks,
            (unsigned long long)n_ops, at >> 8, (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9, (u32)learned.size());
        return true;
    }
    u32 id() const { return ld<u32>(g.rom + 0x14c) ^ ld<u32>(g.rom + 0x134); }
    void install();
    void mapped() {
        u64 *h = g.s.c.host;
        h[H_LO] = (u64)(uintptr_t)(where.data() + (size_t)(g.s.rom_lo % g.rom_banks) * 0x8000);
        h[H_HI] = (u64)(uintptr_t)(where.data() + (size_t)(g.s.rom_hi % g.rom_banks) * 0x8000);
    }

    void run() {
        GbCpu &c = g.s.c;
        const bool one = g.after;
        if (!one) arrived = false;
        do {
            const u32 pc = c.pc;
            if (pc >= 0x8000 || c.halt_bug) {
                gb_step(g), g.n_interp++;
                arrived = c.pc != pc + 1 && c.pc != pc + 2 && c.pc != pc + 3;
                continue;
            }
            const u32 key = (pc & 0x4000 ? g.s.rom_hi : g.s.rom_lo) % g.rom_banks << 16 | pc;
            u32 at_ = where[slot(key)];
            if (!at_) {
                if (!arrived || full) {
                    gb_step(g), g.n_interp++;
                    arrived = c.pc != pc + gb_length[g.rd[pc >> 8][pc]];
                    continue;
                }
                if (at + k_room > limit) {
                    full = true;
                    continue;
                }
                const u32 from = at;
                code_begin(mem);
                write_block(key);
                join();
                code_end(mem, from * 4, (at - from) * 4);
                learned.push_back(key), n_late++;
                at_ = where[slot(key)];
            }
            c.raw = 0, n_enter++;
            enter(&g, mem.rx + 4 * (size_t)at_);
            arrived = true;
            if (c.raw) {  // up to the event
                while (c.budget > 0 && !c.leave && (!one || c.raw)) gb_step(g), g.n_interp++, c.raw = 0;
            }
        } while (c.budget > 0 && !c.leave && !one);
    }
};

namespace {
u32 f_rd(Gb *g, u32 a) { return gb_rd(*g, a); }
void f_wr(Gb *g, u32 a, u32 v) { gb_wr(*g, a, v & 0xff); }
u32 f_pop(Gb *g, u32 sp) {
    g->s.c.ahead++;
    const u32 l = gb_rd(*g, sp);
    g->s.c.ahead--;
    return l | gb_rd(*g, (sp + 1) & 0xffff) << 8;
}
void f_push(Gb *g, u32 sp, u32 v) {  // (sp: already moved)
    g->s.c.ahead++, g->s.c.budget--;
    gb_wr(*g, (sp + 1) & 0xffff, v >> 8 & 0xff);
    g->s.c.ahead--, g->s.c.budget++;
    gb_wr(*g, sp, v & 0xff);
}
void f_step(Gb *g) { gb_step(*g); }
}  // namespace

void GbRec::install() {
    u64 *h = g.s.c.host;
    const void *const fn[F_COUNT] = {(void *)f_rd, (void *)f_pop, (void *)f_wr, (void *)f_push, (void *)f_step};
    for (int i = 0; i < F_COUNT; i++) h[i] = (u64)(uintptr_t)fn[i];
    h[H_CODE] = (u64)(uintptr_t)mem.rx;
    mapped();
}

void rec_gb_open(Gb &g, const std::string &learned) {
    rec_gb_close(g);
    GbRec *r = new GbRec(g);
    if (r->open(learned)) g.rec = r, r->install();
    else delete r;
}
void rec_gb_close(Gb &g) {
    if (!g.rec) return;
    if (g.rec->n_late) learned_write(g.rec->learned_path, g.rec->id(), g.rec->learned);
    code_free(g.rec->mem);
    delete g.rec;
    g.rec = nullptr;
}
void rec_gb_here(Gb &g) {
    if (g.rec) code_here(g.rec->mem, (size_t)g.rec->at * 4);
}
bool rec_gb_run(Gb &g) {
    if (!g.rec) return false;
    g.rec->run();
    return true;
}
void rec_gb_mapped(Gb &g) {
    if (g.rec) g.rec->install();
}
void rec_gb_stats(Gb &g) {
    if (g.rec) log("[rec] %llu entries, %llu blocks made late\n", (unsigned long long)g.rec->n_enter, (unsigned long long)g.rec->n_late);
}
void rec_gb_dump(Gb &g, u32 pc, const char *path) {
    if (!g.rec || pc >= 0x8000) return;
    const u32 key = (pc & 0x4000 ? g.s.rom_hi : g.s.rom_lo) % g.rom_banks << 16 | pc, a = g.rec->where[g.rec->slot(key)];
    FILE *f = a ? fopen(path, "wb") : nullptr;
    if (!f) return;
    fwrite(g.rec->w + a, 4, 300, f);
    fclose(f);
}

}  // namespace gbx
