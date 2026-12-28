#if (defined(RECOMP_UNIVERSAL) || defined(TRANSLATOR_PC)) && !defined(TRANSLATOR_X64)
#include "emit.h"

#include <algorithm>
#include <bit>

#include "a64.h"

namespace translator {
namespace {
using namespace a64;

// where things live (a64.py): guest r0-r15 in w registers (15: tpc, what a write to pc goes to)
constexpr u8 GR[16] = {9, 10, 11, 12, 21, 22, 23, 24, 25, 26, 27, 28, 13, 29, 14, 15};
constexpr u32 TPC = 15, CPU = 19, MEM = 20;
enum : u32 { O_NF = 64, O_CF = 72, O_QF = 80, O_GE = 84, O_FPSCR = 88, O_PC = 92, O_S = 96, O_TLS = 224, O_PAD = 228 };  // struct CPU
enum : u32 { F_LR0 = 96, F_R14 = 100, F_NZCV = 104, F_PFLAG = 112, F_SPILL = 120, F_DSAVE = 160, F_VSPILL = 224, FRAME = 352 };  // the frame
enum : u32 { IN_ANOTHER = 0x80000000 };  // the entry number of a tail call

constexpr bool callee_saved(int v) { return v >= 8 && v < 16; }
constexpr u32 sreg(u32 v, u32 x) { return v * 2 + x; }

// why a function can't be translated
struct Unsupported {};

struct Fn {
    Program &p;
    const Walk &w;
    const u32 index, key;
    const bool safe;  // it keeps to no calling convention: every register goes through the CPU at each call (Program::find_safe_ranges)

    // the code: the body, and the stubs its unlikely branches go to, which follow it
    struct Part {
        std::vector<u32> text;
        std::vector<std::pair<u32, u32>> jumps;  // (the word, the label it goes to)
        std::vector<Ref> refs;
    } body, cold, head;
    Part *out = &body;
    std::vector<u32> labels;  // where each is: its word, with COLD or'ed in for the stubs
    static constexpr u32 COLD = 1u << 31, NOWHERE = ~0u;
    u32 ret = 0;
    std::vector<u32> resumes;  // safe: the instructions (by number in the list) calls return to

    u32 regs = 0, vregs = 0, out_mask_r = 0, out_mask_v = 0;
    bool uses_flags = false, uses_mem = false, back_edges = false, calls = false;
    u32 saved = 1, dsaved = 0;  // the pairs the prologue stores
    s8 hs[32];                  // guest S register -> host v register; -1: none
    u32 vmem = 0;               // guest S registers kept in the frame, when there are more than hosts for them
    std::vector<u8> lo;

    Fn(Program &p, const Walk &w, u32 index) : p(p), w(w), index(index), key(w.key), safe(p.is_safe(w.start)) { std::fill(hs, hs + 32, -1); }

    // ------------------------------------------------------------ text
    void e(u32 word) { out->text.push_back(word); }
    u32 label() { return labels.push_back(NOWHERE), labels.size() - 1; }
    void put(u32 l) { labels[l] = out->text.size() | (out == &cold ? COLD : 0); }
    void jump(u32 word, u32 l) { out->jumps.push_back({(u32)out->text.size(), l}), e(word); }
    void b(u32 l) { jump(B_, l); }
    void cbz(u32 r, u32 l) { jump(CBZ | r, l); }
    void cbnz(u32 r, u32 l) { jump(CBNZ | r, l); }
    void bcond(u32 c, u32 l) { jump(BCOND | c, l); }
    void ref(u32 word, Ref::Kind kind, u32 to) { out->refs.push_back({(u32)out->text.size(), to, kind}), e(word); }
    void got(u32 x, u32 what) {
        ref(ADRP | x, Ref::GOT_PAGE, what);
        ref(ldrx(x, x, 0), Ref::GOT_LOW, what);
    }
    u32 L(u32 a) const {  // the label of the instruction at a
        const int k = w.at(p.img, a);
        if (k < 0) throw Unsupported();
        return k;
    }

    void mov_imm(u32 r, u32 v) {
        if (v < 0x10000) e(movz(r, v));
        else if (!(v & 0xFFFF)) e(movz(r, v >> 16, 1));
        else if (~v < 0x10000) e(movn(r, ~v));
        else if (!(~v & 0xFFFF)) e(movn(r, ~v >> 16, 1));
        else if (bitmask(v) != ~0u) e(logic_imm(ORR, r, ZR, v));
        else e(movz(r, v & 0xFFFF)), e(movk(r, v >> 16, 1));
    }
    static u32 pcval(const Ins &i, u32 extra = 0) { return i.thumb ? i.addr + 4 : (i.addr & ~3u) + 8 + extra; }
    // a host register holding guest register n's value (pc: its value in tmp)
    u32 src(const Ins &i, u32 n, u32 tmp, u32 extra = 0) {
        if (n != 15) return GR[n];
        const u32 v = pcval(i, extra);
        return v ? mov_imm(tmp, v), tmp : ZR;
    }
    static u32 dst(u32 n) {
        if (n > 15) throw Unsupported();
        return GR[n];
    }
    void wset(u32 n, u32 s) {
        if (dst(n) != s) e(mov(dst(n), s));
    }
    void ldr_cpu(u32 r, u32 at) { e(mem_at(LDR, r, CPU, at)); }
    void str_cpu(u32 r, u32 at) { e(mem_at(STR, r, CPU, at)); }

    // ------------------------------------------------------------ flags
    void flags_store() {
        constexpr u32 cc[] = {MI, EQ, HS, VS};
        for (u32 k = 0; k < 4; k++) e(cset(16, cc[k])), str_cpu(16, O_NF + 4 * k);
    }
    void flags_load() {
        e(pair(LDR, 16, 17, CPU, O_NF));
        e(shift_imm(LSL, 16, 16, 31));
        e(dp(ORR, 16, 16, 17, LSL, 30));
        e(pair(LDR, 17, 8, CPU, O_CF));
        e(dp(ORR, 16, 16, 17, LSL, 29));
        e(dp(ORR, 16, 16, 8, LSL, 28));
        e(msr_nzcv(16));
    }
    enum { OLD = -1, IN_W17 = 2 };  // a carry: as it was, 0, 1, or in w17
    // flags from a logical result: N and Z from res, C from carry, V as it was. Only the live ones matter.
    void merge_flags(u32 res, u32 live, int carry, bool wide = false) {
        if (!(live & (NF | ZF)) && !(live & CF && carry != OLD)) return;
        const u32 keep = (live & CF && carry == OLD ? 0x20000000 : 0) | (live & VF ? 0x10000000 : 0);
        const u32 test = dp(ANDS, ZR, res, res) | (wide ? X : 0);
        if (!keep && !(live & CF)) return e(test);
        if (keep) e(mrs_nzcv(8));
        e(test), e(mrs_nzcv(7));
        if (keep) e(logic_imm(AND, 8, 8, keep)), e(dp(ORR, 7, 7, 8));
        if (live & CF && carry == 1) e(logic_imm(ORR, 7, 7, 0x20000000));
        else if (live & CF && carry == IN_W17) e(dp(ORR, 7, 7, 17, LSL, 29));
        e(msr_nzcv(7));
    }

    // ------------------------------------------------------------ memory
    // one load or store: data register, guest address register
    void access(u32 op, u32 data, u32 addr) {
        uses_mem = true;
        const u32 back = label(), far = label();
        e(shift_imm(LSR, 8, addr, 29));
        cbnz(8, far);
        e(mem_w(op, data, MEM, addr));
        put(back);
        out = &cold;
        put(far);
        e(logic_imm(AND, 8, addr, 0x7ff0)), e(logic_imm(ORR, 8, 8, 0x20000000));
        e(mem_x(op, data, MEM, 8));
        b(back);
        out = &body;
    }
    // n consecutive words at the guest address in base (not w17, w8, w7): data[k] is the register for the one at 4 * k
    void multi(u32 op, const u8 *data, u32 base, u32 n) {
        uses_mem = true;
        const u32 back = label(), far = label();
        if (n > 1) {
            e(add_imm(ADD, 17, base, 4 * (n - 1)));
            e(dp(ORR, 17, 17, base));
            e(shift_imm(LSR, 8, 17, 29));
        } else {
            e(shift_imm(LSR, 8, base, 29));
        }
        cbnz(8, far);
        e(X | add_ext(ADD, 17, MEM, base, UXTW));
        for (u32 k = 0; k < n;) {
            if (k + 1 < n && data[k] != data[k + 1] && 4 * k <= 252) e(pair(op, data[k], data[k + 1], 17, 4 * k)), k += 2;
            else e(mem_at(op, data[k], 17, 4 * k)), k++;
        }
        put(back);
        out = &cold;
        put(far);
        for (u32 k = 0; k < n; k++) {
            e(add_imm(ADD, 17, base, 4 * k)), e(shift_imm(LSR, 7, 17, 29));
            e(CBZ | 3 << 5 | 7);  // (over the next two)
            e(logic_imm(AND, 17, 17, 0x7ff0)), e(logic_imm(ORR, 17, 17, 0x20000000));
            e(mem_x(op, data[k], MEM, 17));
        }
        b(back);
        out = &body;
    }
    void multi2(u32 op, u32 a, u32 b) {
        const u8 data[2] = {(u8)a, (u8)b};
        multi(op, data, 16, 2);
    }

    // ------------------------------------------------------------ operand 2 of data processing
    // the value of rm shifted as an immediate shift says, in a register; with want_c the carry out in w17 (OLD if unchanged)
    u32 shifted(const Ins &i, u32 rm, u32 t, u32 n, u32 d, bool want_c, int &carry) {
        const u32 x = src(i, rm, 6);
        carry = OLD;
        auto c = [&](u32 bit) {
            if (want_c) e(ubfx(17, x, bit, 1)), carry = IN_W17;
        };
        if (t == LSL) {
            if (!n) return x;
            c(32 - n), e(shift_imm(LSL, d, x, n));
        } else if (t == LSR) {
            c(n ? n - 1 : 31);
            if (!n) return ZR;
            e(shift_imm(LSR, d, x, n));
        } else if (t == ASR) {
            c(n ? n - 1 : 31), e(shift_imm(ASR, d, x, n ? n : 31));
        } else if (n) {
            c(n - 1), e(shift_imm(ROR, d, x, n));
        } else {  // rrx
            e(cset(8, HS));
            if (want_c) e(logic_imm(AND, 17, x, 1)), carry = IN_W17;
            e(extr(d, 8, x, 1));
        }
        return d;
    }
    // the value of rm shifted by a register (its low byte) in w16; with want_c the carry out in w17 (the old C when the amount is 0)
    void regshift(const Ins &i, u32 rm, u32 t, u32 rs, bool want_c, bool live) {
        const u32 x = src(i, rm, 6, 4), s = src(i, rs, 5, 4);
        const bool save = live || want_c;  // the compares below use the host flags
        auto bit = [&] { e(logic_imm(AND, 2, 2, 1)); };
        auto cmp4 = [&](u32 v) { e(add_imm(SUBS, ZR, 4, v)); };
        auto old_at_0 = [&] { cmp4(0), e(csel(17, 17, 2, EQ)); };
        if (save) e(mrs_nzcv(7));
        e(logic_imm(AND, 4, s, 0xff));
        if (want_c) e(ubfx(17, 7, 29, 1));
        if (t == LSL) {
            e(X | dp(LSLV, 3, x, 4));
            if (want_c) {
                e(dp(SUB, 2, ZR, 4)), e(add_imm(ADD, 2, 2, 32)), e(dp(LSRV, 2, x, 2)), bit();
                cmp4(32), e(csel(2, 2, ZR, LS));
                old_at_0();
            }
            cmp4(63), e(csel(16, 3, ZR, LS));
        } else if (t == LSR) {
            e(X | dp(LSRV, 3, x, 4));
            if (want_c) {
                e(add_imm(SUB, 2, 4, 1)), e(X | dp(LSRV, 2, x, 2)), bit();
                cmp4(32), e(csel(2, 2, ZR, LS));
                old_at_0();
            }
            cmp4(63), e(csel(16, 3, ZR, LS));
        } else if (t == ASR) {
            e(movz(3, 31)), cmp4(31), e(csel(3, 4, 3, LS));
            if (want_c) {
                e(add_imm(SUB, 2, 3, 1)), cmp4(32), e(csel(2, 2, 3, LO)), e(dp(ASRV, 2, x, 2)), bit();
                old_at_0();
            }
            e(dp(ASRV, 16, x, 3));
        } else {
            if (want_c) {
                e(logic_imm(AND, 3, 4, 31)), e(add_imm(SUB, 2, 3, 1)), e(logic_imm(AND, 2, 2, 31)), e(dp(LSRV, 2, x, 2)), bit();
                old_at_0();
            }
            e(dp(RORV, 16, x, 4));
        }
        if (save) e(msr_nzcv(7));
    }

    // ------------------------------------------------------------ instructions
    void ins_dp(const Ins &i, u32 w, u32 live) {
        const u32 op = w >> 21 & 15, rn = w >> 16 & 15, rd = w >> 12 & 15;
        const bool test = op >= 8 && op <= 11, logical = (op & 7) < 2 || op >= 12;
        const bool S = w >> 20 & 1 && !(rd == 15 && !test);
        const bool regsh = !(w >> 25 & 1) && w >> 4 & 1;
        const u32 lf = S ? live : 0;
        if (test && !lf) return;  // a compare whose flags nothing reads
        const bool want_c = logical && lf & CF;
        int carry = OLD;
        // operand 2: a constant, or a register, which the operation itself may shift
        bool imm = false;
        u32 v = 0, r = 0, bt = LSL, bn = 0;
        if (w >> 25 & 1) {
            imm = true, v = ror(w & 0xFF, (w >> 8 & 15) * 2);
            if (S && logical && w >> 8 & 15) carry = v >> 31;
        } else if (regsh) {
            // (adc, sbc and rsc read the carry after the shift's own compares, also where nothing reads the flags later)
            regshift(i, w & 15, w >> 5 & 3, w >> 8 & 15, want_c, live || (op >= 5 && op <= 7));
            r = 16, carry = want_c ? IN_W17 : OLD;
        } else {
            const u32 rm = w & 15, t = w >> 5 & 3, n = w >> 7 & 31;
            bool direct = !want_c && rm != 15 && (n || t == LSL) && !(t == ROR && !logical);
            if (op == 3 || (op >= 5 && op <= 7)) direct = direct && !n && t == LSL;  // (no shifted form, or not of this operand)
            if (direct) r = GR[rm], bt = t, bn = n;
            else r = shifted(i, rm, t, n, 16, want_c, carry);
        }
        const u32 a = op != 13 && op != 15 ? src(i, rn, 5, regsh ? 4 : 0) : 0;
        const u32 d = test ? ZR : dst(rd);
        auto reg = [&] {  // operand 2 as a plain register
            if (imm) return v ? mov_imm(16, v), 16u : ZR;
            if (bn) return e(shift_imm(bt, 16, r, bn)), 16u;
            return r;
        };
        auto shifted_op = [&](u32 o, u32 d, u32 n) { e(dp(o, d, n, r, bt, bn)); };
        const u32 s = lf ? ADDS - ADD : 0;
        if (op == 2 || op == 4 || op == 10 || op == 11) {  // sub add cmp cmn
            const bool sub = !(op & 1) && op != 4;
            const u32 o = sub ? SUB : ADD;
            if (!imm) shifted_op(o | s, d, a);
            else if (add_imm_ok(v)) e(add_imm(o | s, d, a, v));
            else if (!s && add_imm_ok(0u - v)) e(add_imm(sub ? ADD : SUB, d, a, 0u - v));
            else e(dp(o | s, d, a, reg()));
            return;
        }
        if (op == 3 || (op >= 5 && op <= 7)) {  // rsb adc sbc rsc
            const u32 x = reg();
            e(op == 3 ? dp(SUB | s, d, x, a) : op == 5 ? dp(ADC | s, d, a, x) : op == 6 ? dp(SBC | s, d, a, x) : dp(SBC | s, d, x, a));
            return;
        }
        const u32 res = test ? 16 : d;
        const bool simple = lf && !(lf & (CF | VF));  // only N, Z wanted: the host's ands
        if (op == 0 || op == 8 || op == 14) {  // and tst bic
            const u32 o = op != 14 ? (simple ? ANDS : AND) : simple ? BICS : BIC;
            const u32 m = op != 14 ? v : ~v;
            if (!imm) shifted_op(o, res, a);
            else if (bitmask(m) != ~0u) e(logic_imm(simple ? ANDS : AND, res, a, m));
            else e(dp(o, res, a, reg()));
            if (simple) return;
        } else if (op == 1 || op == 9 || op == 12) {  // eor teq orr
            const u32 o = op != 12 ? EOR : ORR;
            if (!imm) shifted_op(o, res, a);
            else if (bitmask(v) != ~0u) e(logic_imm(o, res, a, v));
            else e(dp(o, res, a, reg()));
        } else if (op == 13) {  // mov
            if (imm) v ? mov_imm(res, v) : e(mov(res, ZR));
            else if (bn) e(shift_imm(bt, res, r, bn));
            else if (r != res) e(mov(res, r));
        } else {  // mvn
            if (imm) mov_imm(res, ~v);
            else shifted_op(ORN, res, ZR);
        }
        merge_flags(res, lf, want_c ? carry : OLD);
    }

    void ins_ldst(const Ins &i, u32 w) {
        const bool I = w >> 25 & 1, P = w >> 24 & 1, U = w >> 23 & 1, byte = w >> 22 & 1, W = w >> 21 & 1, load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, rd = w >> 12 & 15, off = w & 0xFFF;
        u32 v;
        if (!I && rn == 15 && P && !W && load && !byte && p.img.ro_read(i.addr + 8 + (U ? off : 0u - off), v)) {
            v ? mov_imm(dst(rd), v) : e(mov(dst(rd), ZR));
            return;
        }
        const u32 base = src(i, rn, 5);
        u32 r = 0, bt = LSL, bn = 0;
        if (I) {
            const u32 rm = w & 15, t = w >> 5 & 3, n = w >> 7 & 31;
            int none;
            if (rm != 15 && t < 3 && (n || t == LSL)) r = GR[rm], bt = t, bn = n;
            else r = shifted(i, rm, t, n, 4, false, none);
        }
        const bool zero = !I && !off;
        auto moved = [&](u32 d) { e(I ? dp(U ? ADD : SUB, d, base, r, bt, bn) : add_imm(U ? ADD : SUB, d, base, off)); };
        u32 ea = base;
        if (P && !zero) moved(16), ea = 16;
        auto writeback = [&] {
            if (P && W && !zero) wset(rn, 16);
            else if (!P && !zero) moved(dst(rn));
        };
        if (load) {
            const u32 to = !zero && (!P || W) ? 0 : dst(rd);
            access(byte ? LDRB : LDR, to, ea);
            writeback();
            if (to != dst(rd)) wset(rd, to);
        } else {
            access(byte ? STRB : STR, src(i, rd, 0), ea);
            writeback();
        }
    }

    void ins_extra(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, I = w >> 22 & 1, W = w >> 21 & 1, load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, rd = w >> 12 & 15, sh = w >> 5 & 3, off = (w >> 4 & 0xF0) | (w & 15);
        const u32 r = I ? 0 : src(i, w & 15, 4), base = src(i, rn, 5);
        const bool zero = I && !off;
        auto moved = [&](u32 d) { e(I ? add_imm(U ? ADD : SUB, d, base, off) : dp(U ? ADD : SUB, d, base, r)); };
        if (P && !zero) moved(16);
        else e(mov(16, base));
        auto writeback = [&] {
            if (P && W) wset(rn, 16);
            else if (!P && !zero) moved(dst(rn));
        };
        if (!load && sh == 2) {  // ldrd
            multi2(LDR, 0, 1);
            writeback();
            wset(rd, 0), wset(rd + 1, 1);
        } else if (!load && sh == 3) {  // strd
            u32 a = src(i, rd, 0), b = (dst(rd + 1), src(i, rd + 1, 1));
            if (a == ZR || b == ZR || a == b) e(mov(0, a)), e(mov(1, b)), a = 0, b = 1;
            multi2(STR, a, b);
            writeback();
        } else if (load) {
            access(sh == 1 ? LDRH : sh == 2 ? LDRSB : LDRSH, 0, 16);
            writeback();
            wset(rd, 0);
        } else {
            access(STRH, src(i, rd, 0), 16);
            writeback();
        }
    }

    void ins_ldm(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, W = w >> 21 & 1, load = w >> 20 & 1;
        const u32 rn = w >> 16 & 15, list = w & 0xFFFF, n = std::popcount(list), base = src(i, rn, 5);
        u8 data[16];
        if (U) e(add_imm(ADD, 16, base, P ? 4 : 0));
        else e(P || n > 1 ? add_imm(SUB, 16, base, 4 * n - (P ? 0 : 4)) : add_imm(ADD, 16, base, 0));
        u32 k = 0;
        for (u32 r = 0; r < 16; r++) {
            if (!(list >> r & 1)) continue;
            if (r == 15 && !load) mov_imm(0, pcval(i)), data[k++] = 0;
            else data[k++] = GR[r];
        }
        multi(load ? LDR : STR, data, 16, n);
        if (W && !(load && list >> rn & 1)) e(add_imm(U ? ADD : SUB, dst(rn), base, 4 * n));
    }

    void ins_mul(const Ins &i, u32 w, u32 live) {
        const u32 op = w >> 21 & 7, rd = w >> 16 & 15, rn = w >> 12 & 15, rs = w >> 8 & 15, rm = w & 15;
        const u32 m = src(i, rm, 6), s = src(i, rs, 5);
        const u32 lf = w >> 20 & 1 ? live : 0;
        if (op < 2) {
            const u32 n = op ? src(i, rn, 4) : ZR;
            e(madd(16, m, s, n));
            merge_flags(16, lf, OLD);
            wset(rd, 16);
        } else if (op == 2) {  // umaal
            const u32 n = src(i, rn, 4), d = src(i, rd, 3);
            e(mull(false, 16, m, s, n));
            e(X | dp(ADD, 16, 16, d));
            e(lsrx(17, 16, 32));
            wset(rn, 16), wset(rd, 17);
        } else if (op >= 4) {
            const bool sgn = op & 2;
            if (op & 1) {
                const u32 l = src(i, rn, 4), h = src(i, rd, 3);
                e(mov(17, l)), e(X | dp(ORR, 17, 17, h, LSL, 32));
                e(mull(sgn, 16, m, s, 17));
            } else {
                e(mull(sgn, 16, m, s));
            }
            merge_flags(16, lf, OLD, true);
            e(lsrx(17, 16, 32));
            wset(rn, 16), wset(rd, 17);
        } else {
            throw Unsupported();
        }
    }

    // saturation: what doesn't fit sets the Q flag in the CPU (the host's flags stay as they are)
    void set_q(u32 tmp) { e(movz(tmp, 1)), str_cpu(tmp, O_QF); }
    void sat32(u32 r) {  // a 64-bit value saturated to 32 bits signed (w2 used)
        const u32 ok = label();
        e(sxtw(2, r)), e(X | dp(EOR, 2, 2, r)), jump(X | CBZ | 2, ok);
        e(asrx(r, r, 63)), e(logic_imm(EOR, r, r, 0x7fffffff));
        set_q(2);
        put(ok);
    }
    void sat(u32 r, u32 bits, bool uns) {  // a 32-bit one to `bits` bits (w2 used)
        if (bits == 32) return;
        const u32 ok = label();
        if (bits) e(uns ? ubfx(2, r, 0, bits) : sbfx(2, r, 0, bits)), e(dp(EOR, 2, 2, r)), cbz(2, ok);
        else cbz(r, ok);
        if (!uns) {
            e(shift_imm(ASR, r, r, 31));
            if (bits > 1) e(logic_imm(EOR, r, r, (1u << (bits - 1)) - 1));
        } else if (bits) {
            e(dp(ORN, r, ZR, r)), e(shift_imm(ASR, r, r, 31)), e(logic_imm(AND, r, r, (1u << bits) - 1));
        } else {
            e(mov(r, ZR));
        }
        set_q(2);
        put(ok);
    }
    void q_if_wide() {  // the Q flag when x16 doesn't fit in 32 bits signed
        const u32 ok = label();
        e(sxtw(2, 16)), e(X | dp(EOR, 2, 2, 16)), jump(X | CBZ | 2, ok);
        set_q(2);
        put(ok);
    }
    void acc_q(u32 acc) {  // w16 += acc, with the Q flag on overflow
        e(sxtw(17, acc)), e(X | add_ext(ADD, 16, 17, 16, SXTW));
        q_if_wide();
    }

    void ins_misc(const Ins &i, u32 w) {
        const u32 op = w >> 21 & 3, op2 = w >> 4 & 15, rd = w >> 12 & 15, rn = w >> 16 & 15, rm = w & 15;
        if (!op2) {
            if (op & 1) return msr(w, src(i, rm, 6));
            if (w >> 22 & 1) return mov_imm(dst(rd), 0x10);
            e(mrs_nzcv(16));  // mrs
            ldr_cpu(17, O_QF), e(dp(ORR, 16, 16, 17, LSL, 27));
            ldr_cpu(17, O_GE), e(dp(ORR, 16, 16, 17, LSL, 16));
            return e(logic_imm(ORR, dst(rd), 16, 0x10));
        }
        if ((op2 == 1 || op2 == 2) && op == 1) return wset(15, src(i, rm, 6));  // bx bxj
        if (op2 == 1 && op == 3) {
            const u32 m = src(i, rm, 6);
            return e(rr(CLZ, dst(rd), m));
        }
        if (op2 == 3 && op == 1) {  // blx
            wset(15, src(i, rm, 6));
            return mov_imm(GR[14], i.thumb ? i.addr + 2 | 1 : i.addr + 4);
        }
        if (op2 == 5) {  // qadd qsub qdadd qdsub: rm op rn (doubled first in the last two), saturated
            const u32 m = src(i, rm, 6), n = src(i, rn, 5);
            e(sxtw(17, n));
            if (op & 2) e(lslx(17, 17, 1)), sat32(17);
            e(sxtw(16, m));
            e(X | add_ext(op & 1 ? SUB : ADD, 16, 16, 17, SXTW));
            sat32(16);
            return wset(rd, 16);
        }
        if ((op2 & 9) != 8) throw Unsupported();
        // smlaxy / smulwy smlawy / smlalxy / smulxy
        const bool top_m = w >> 5 & 1, top_s = w >> 6 & 1;
        const u32 m = src(i, rm, 6), s = src(i, w >> 8 & 15, 5);
        auto half = [&](u32 d, u32 r, bool top) { e(top ? shift_imm(ASR, d, r, 16) : sxth(d, r)); };
        half(2, m, top_m), half(3, s, top_s);
        if (op == 1) {
            e(mull(true, 16, m, 3)), e(asrx(16, 16, 16));
            if (!top_m) acc_q(src(i, rd, 4));
            return wset(rn, 16);
        }
        if (op == 2) {
            const u32 l = src(i, rd, 4), h = src(i, rn, 1);
            e(mov(17, l)), e(X | dp(ORR, 17, 17, h, LSL, 32));
            e(madd(16, 2, 3, ZR)), e(X | add_ext(ADD, 16, 17, 16, SXTW)), e(lsrx(17, 16, 32));
            wset(rd, 16), wset(rn, 17);
            return;
        }
        e(madd(16, 2, 3, ZR));
        if (op == 0) acc_q(src(i, rd, 4));
        wset(rn, 16);
    }

    void msr(u32 w, u32 val) {
        const u32 mask = w >> 16 & 15;
        if (w >> 22 & 1) return;
        if (mask & 8) {
            if (val == ZR) e(X | mov(16, ZR)), str_cpu(ZR, O_QF);
            else e(logic_imm(AND, 16, val, 0xf0000000)), e(ubfx(17, val, 27, 1)), str_cpu(17, O_QF);
            e(msr_nzcv(16));
        }
        if (mask & 4) {
            if (val == ZR) str_cpu(ZR, O_GE);
            else e(ubfx(17, val, 16, 4)), str_cpu(17, O_GE);
        }
    }

    void ins_sync(const Ins &i, u32 w) {
        const u32 op = w >> 20 & 0x1F, rn = w >> 16 & 15, rd = w >> 12 & 15, rm = w & 15;
        e(mov(16, src(i, rn, 5)));
        if (op == 0x10 || op == 0x14) {  // swp swpb
            access(op == 0x14 ? LDRB : LDR, 0, 16);
            access(op == 0x14 ? STRB : STR, src(i, rm, 1), 16);
            return wset(rd, 0);
        }
        if (op < 0x18) throw Unsupported();
        constexpr u32 ops[] = {STR, LDR, STR, LDR, STRB, LDRB, STRH, LDRH};
        const u32 o = ops[op & 7];
        const bool two = op == 0x1A || op == 0x1B;
        if (op & 1) {
            if (two) multi2(LDR, 0, 1), wset(rd, 0), wset(rd + 1, 1);
            else access(o, 0, 16), wset(rd, 0);
            return;
        }
        if (two) {
            e(mov(0, src(i, rm, 0)));
            dst(rm + 1);
            e(mov(1, src(i, rm + 1, 1)));
            multi2(STR, 0, 1);
        } else {
            access(o, src(i, rm, 0), 16);
        }
        e(mov(dst(rd), ZR));
    }

    void ins_media(const Ins &i, u32 w) {
        const u32 op1 = w >> 20 & 0xFF, op2 = w >> 5 & 7, rn = w >> 16 & 15, rd = w >> 12 & 15, rs = w >> 8 & 15, rm = w & 15;
        const u32 sh = w >> 7 & 31, rot = (w >> 10 & 3) * 8;
        const bool extend = op1 == 0x6A || op1 == 0x6B || op1 == 0x6E || op1 == 0x6F;
        if (extend && op2 == 3) {  // sxtb sxth uxtb uxth, with add
            const u32 ext = op1 == 0x6A ? SXTB : op1 == 0x6B ? SXTH : op1 == 0x6E ? UXTB : UXTH;
            u32 v = src(i, rm, 6);
            if (rot) e(shift_imm(ROR, 16, v, rot)), v = 16;
            if (rn == 15) {
                e(ext == SXTB ? sxtb(dst(rd), v) : ext == SXTH ? sxth(dst(rd), v) : ubfx(dst(rd), v, 0, ext == UXTB ? 8 : 16));
            } else {
                e(add_ext(ADD, dst(rd), GR[rn], v, ext));
            }
            return;
        }
        if (op1 == 0x68 && !(op2 & 1)) {  // pkh
            const u32 n = src(i, rn, 5), m = src(i, rm, 6);
            if (w >> 6 & 1) {
                e(shift_imm(ASR, 16, m, sh ? sh : 31));
                e(logic_imm(AND, 17, n, 0xffff0000)), e(bfxil(17, 16, 0, 16));
            } else {
                e(sh ? shift_imm(LSL, 16, m, sh) : mov(16, m));
                e(logic_imm(AND, 17, 16, 0xffff0000)), e(bfxil(17, n, 0, 16));
            }
            return wset(rd, 17);
        }
        if ((op1 == 0x6B && (op2 == 1 || op2 == 5)) || (op1 == 0x6F && op2 == 5)) {  // rev rev16 revsh
            const u32 m = src(i, rm, 6);
            if (op1 == 0x6B) e(rr(op2 == 1 ? REV : REV16, dst(rd), m));
            else e(rr(REV16, 16, m)), e(sxth(dst(rd), 16));
            return;
        }
        if (op1 == 0x75 && (op2 < 2 || op2 >= 6)) {  // smmul smmla smmls (with r: rounding)
            const u32 n = src(i, rm, 6), m = src(i, rs, 5);
            e(mull(true, 16, n, m));
            if (op2 >= 6 || rd != 15) {
                e(lslx(17, src(i, rd, 4), 32));
                e(X | dp(op2 >= 6 ? SUB : ADD, 16, 17, 16));
            }
            if (op2 & 1) e(X | movz(17, 0x8000, 1)), e(X | dp(ADD, 16, 16, 17));
            e(lsrx(16, 16, 32));
            return wset(rn, 16);
        }
        const bool uns = op1 & 4;
        if (extend && !(op2 & 1)) {  // ssat usat
            const u32 v = src(i, rm, 6);
            e(w >> 6 & 1 ? shift_imm(ASR, 16, v, sh ? sh : 31) : sh ? shift_imm(LSL, 16, v, sh) : mov(16, v));
            const u32 n = w >> 16 & 31;
            sat(16, uns ? n : n + 1, uns);
            return wset(rd, 16);
        }
        if ((op1 == 0x6A || op1 == 0x6E) && op2 == 1) {  // ssat16 usat16
            const u32 v = src(i, rm, 6);
            e(sxth(16, v)), e(shift_imm(ASR, 17, v, 16));
            for (u32 r : {16, 17}) sat(r, uns ? rn : rn + 1, uns);
            e(bfi(16, 17, 16, 16));
            return wset(rd, 16);
        }
        if ((op1 == 0x68 || op1 == 0x6C) && op2 == 3) {  // sxtb16 uxtb16, with add
            u32 v = src(i, rm, 6);
            if (rot) e(shift_imm(ROR, 16, v, rot)), v = 16;
            if (op1 == 0x6C) e(logic_imm(AND, 16, v, 0xff00ff));
            else e(sbfx(17, v, 16, 8)), e(sxtb(16, v)), e(bfi(16, 17, 16, 16));
            if (rn != 15) e(rr(FMOV_SW, 0, GR[rn])), e(rr(FMOV_SW, 1, 16)), e(rrr(VADD | H4, 0, 0, 1)), e(rr(FMOV_WS, 16, 0));
            return wset(rd, 16);
        }
        if (op1 == 0x68 && op2 == 5) {  // sel: each byte of rn or rm, as its GE bit says
            const u32 n = src(i, rn, 5), m = src(i, rm, 6);
            ldr_cpu(16, O_GE);
            mov_imm(17, 0x00204081);
            e(madd(16, 16, 17, ZR)), e(logic_imm(AND, 16, 16, 0x1010101));
            e(shift_imm(LSL, 17, 16, 8)), e(dp(SUB, 16, 17, 16));
            e(dp(AND, 17, n, 16)), e(dp(BIC, 16, m, 16)), e(dp(ORR, 16, 16, 17));
            return wset(rd, 16);
        }
        if (op1 >= 0x61 && op1 <= 0x67 && op1 & 3) return ins_parallel(i, w, op1 & 7, op2);
        if ((op1 == 0x70 || op1 == 0x74) && op2 < 4) {  // smlad smlsd smuad smusd / smlald smlsld (with x: rm's halves the other way round)
            const u32 n = src(i, rm, 6), second = op2 & 2 ? SUB : ADD;
            u32 m = src(i, rs, 5);
            if (op2 & 1) e(shift_imm(ROR, 5, m, 16)), m = 5;
            e(sxth(2, n)), e(sxth(3, m)), e(madd(2, 2, 3, ZR));
            e(shift_imm(ASR, 16, n, 16)), e(shift_imm(ASR, 3, m, 16)), e(madd(3, 16, 3, ZR));
            if (op1 == 0x70) {
                e(sxtw(16, 2)), e(X | add_ext(second, 16, 16, 3, SXTW));
                if (rd != 15) e(X | add_ext(ADD, 16, 16, GR[rd], SXTW));
                q_if_wide();
                return wset(rn, 16);
            }
            const u32 l = src(i, rd, 4), h = src(i, rn, 1);
            e(mov(17, l)), e(X | dp(ORR, 17, 17, h, LSL, 32));
            e(X | add_ext(ADD, 17, 17, 2, SXTW)), e(X | add_ext(second, 17, 17, 3, SXTW));
            e(lsrx(16, 17, 32));
            wset(rd, 17), wset(rn, 16);
            return;
        }
        if (op1 == 0x78 && !op2) {  // usad8 usada8
            e(rr(FMOV_SW, 0, src(i, rm, 6)));
            e(rr(FMOV_SW, 1, src(i, rs, 5)));
            e(rrr(UABD, 0, 0, 1)), e(rr(UADDLV, 0, 0)), e(rr(FMOV_WS, 16, 0));
            if (rd != 15) e(dp(ADD, 16, 16, GR[rd]));
            return wset(rn, 16);
        }
        throw Unsupported();
    }

    // the parallel adds and subtracts: kind 1 s, 2 q, 3 sh, 5 u, 6 uq, 7 uh; op2 0 add16, 1 asx, 2 sax, 3 sub16, 4 add8, 7 sub8.
    // The host's vector forms do the lanes; the s and u ones also leave the GE bits.
    void ins_parallel(const Ins &i, u32 w, u32 kind, u32 op2) {
        if (op2 == 5 || op2 == 6) throw Unsupported();
        constexpr u32 add[] = {0, VADD, SQADD, SHADD, 0, VADD, UQADD, UHADD}, sub[] = {0, VSUB, SQSUB, SHSUB, 0, VSUB, UQSUB, UHSUB};
        e(rr(FMOV_SW, 0, src(i, w >> 16 & 15, 5)));
        e(rr(FMOV_SW, 1, src(i, w & 15, 6)));
        const u32 t = op2 >= 4 ? 0 : H4;
        const bool cross = op2 == 1 || op2 == 2;
        if (cross) e(rr(REV32 | H4, 1, 1));
        const bool subs[2] = {op2 == 1 || op2 == 3 || op2 == 7, op2 == 2};  // (for the low half, for the high one)
        auto each = [&](auto work) {  // (work leaves its lanes in v2)
            work(subs[0]), e(rr(FMOV_WS, 16, 2));
            if (cross) work(subs[1]), e(rr(FMOV_WS, 17, 2)), e(shift_imm(LSR, 17, 17, 16)), e(bfi(16, 17, 16, 16));
        };
        if (kind == 1 || kind == 5) {
            each([&](bool s) {
                if (kind == 1) e(rrr((s ? SHSUB : SHADD) | t, 2, 0, 1)), e(rr(CMGEZ | t, 2, 2));  // (halved: the exact sum's sign)
                else if (!s) e(rrr(UHADD | t, 2, 0, 1)), e(rr(CMLTZ | t, 2, 2));                  // (its top bit: the carry)
                else e(rrr(CMHS | t, 2, 0, 1));
            });
            mov_imm(17, 0x08040201);
            e(dp(AND, 16, 16, 17)), e(dp(ORR, 16, 16, 16, LSR, 16)), e(dp(ORR, 16, 16, 16, LSR, 8)), e(logic_imm(AND, 16, 16, 0xf));
            str_cpu(16, O_GE);
        }
        each([&](bool s) { e(rrr((s ? sub : add)[kind] | t, 2, 0, 1)); });
        wset(w >> 12 & 15, 16);
    }

    void ins_cp15(u32 w) {
        const bool load = w >> 20 & 1;
        const u32 opc1 = w >> 21 & 7, crn = w >> 16 & 15, rt = w >> 12 & 15, opc2 = w >> 5 & 7, crm = w & 15;
        if (load && crn == 13 && !crm && opc2 == 3 && !opc1) ldr_cpu(dst(rt), O_TLS);
        else if (load && !crn) mov_imm(dst(rt), 0x410fb025);
        else if (load || crn != 7) throw Unsupported();
    }

    // ------------------------------------------------------------ VFP
    // host registers for the guest S registers the function uses: the ones that live through a call (all but s0-s3, which the
    // calling convention hands back) first get the callee-saved v8-v15; v0-v2 are temporaries
    void alloc_vfp() {
        const int over = std::popcount(vregs) - 29;
        if (over > 0) {  // the ones fewest instructions name stay in the frame
            u32 uses[32] = {};
            for (const Ins *i : w.list)
                for (u32 m = i->vregs(); m; m &= m - 1) uses[std::countr_zero(m)]++;
            for (int k = 0; k < over; k++) {
                int least = -1;
                for (int v = 0; v < 32; v++)
                    if (vregs & ~vmem & 1u << v && (least < 0 || uses[v] < uses[least])) least = v;
                vmem |= 1u << least;
            }
        }
        int callee = 8, caller = 3;
        auto give = [&](int v) {
            if (!(vregs & ~vmem & 1u << v)) return;
            if ((v >= 4 && callee < 16) || caller == 32) hs[v] = callee++;
            else hs[v] = caller++, caller += caller == 8 ? 8 : 0;
        };
        for (int v = 16; v < 32; v++) give(v);
        for (int v = 4; v < 16; v++) give(v);
        for (int v = 0; v < 4; v++) give(v);
    }
    u32 S(u32 n) const {
        if (n > 31 || hs[n] < 0) throw Unsupported();
        return hs[n];
    }
    u32 dget(u32 n, u32 t) {  // guest d register n into host temporary t
        e(ins_s(t, 0, S(2 * n), 0)), e(ins_s(t, 1, S(2 * n + 1), 0));
        return t;
    }
    void dput(u32 n, u32 t) { e(rr(FMOV, S(2 * n), t)), e(dup_s1(S(2 * n + 1), t)); }

    void vframe(u32 op, u32 h, u32 v) { e(mem_at(op, h, SP, F_VSPILL + 4 * v)); }
    void vfp_spill(bool load) {  // what the caller-saved host registers keep through a call
        for (u32 v = 4; v < 32; v++)
            if (hs[v] >= 0 && !callee_saved(hs[v])) vframe(load ? LDRS : STRS, hs[v], v);
    }
    // work() with the guest S registers in need all in host registers: each one the frame holds takes the place of one that isn't
    // needed, for as long as that lasts
    template <class Work> void vswap(u32 need, Work work) {
        struct {
            u8 v, o, h;
        } lent[3];
        u32 n = 0, o = 0;
        for (u32 m = vmem & need; m; m &= m - 1) {
            while (hs[o] < 0 || need >> o & 1) o++;
            auto &l = lent[n++] = {(u8)std::countr_zero(m), (u8)o, (u8)hs[o]};
            hs[l.v] = l.h, hs[l.o] = -1;
            vframe(STRS, l.h, l.o), vframe(LDRS, l.h, l.v);
        }
        work();
        for (u32 k = 0; k < n; k++) {
            const auto &l = lent[k];
            vframe(STRS, l.h, l.v), vframe(LDRS, l.h, l.o);
            hs[l.v] = -1, hs[l.o] = l.h;
        }
    }
    // work() for a transfer or a load or store, which uses no VFP temporary: the S registers the frame holds in v0-v2
    template <class Work> void vtemps(const Ins &i, Work work) {
        const u32 mem = vmem & i.vregs();
        u32 t = 0;
        for (u32 m = mem; m; m &= m - 1, t++) hs[std::countr_zero(m)] = t, vframe(LDRS, t, std::countr_zero(m));
        work();
        t = 0;
        for (u32 m = mem; m; m &= m - 1, t++) vframe(STRS, t, std::countr_zero(m)), hs[std::countr_zero(m)] = -1;
    }

    enum { MOVE = 16 };  // vfp_elem's opc1 for vmov vabs vneg vsqrt (op 0-3)
    void vfp_elem(u32 opc1, u32 op, bool dbl, u32 d, u32 n, u32 m) {
        const u32 D = dbl ? a64::D : 0;
        if (opc1 == MOVE) {
            constexpr u32 fn[] = {FMOV, FABS, FNEG, FSQRT};
            if (dbl) dget(m, 1), e(rr(fn[op] | D, 2, 1)), dput(d, 2);
            else e(rr(fn[op], S(d), S(m)));
            return;
        }
        u32 a, b, r = 2;
        if (dbl) {
            a = dget(n, 0), b = dget(m, 1);
            if (opc1 < 2) dget(d, 2);
        } else {
            a = S(n), b = S(m), r = S(d);
        }
        if (opc1 < 2) {  // vmla vmls / vnmls vnmla
            e(rrr(FMUL | D, 0, a, b));
            if (opc1) e(rr(FNEG | D, 1, r));
            e(rrr((op ? FSUB : FADD) | D, r, opc1 ? 1 : r, 0));
        } else if (opc1 == 2) {
            e(rrr((op ? FNMUL : FMUL) | D, r, a, b));
        } else if (opc1 == 3) {
            e(rrr((op ? FSUB : FADD) | D, r, a, b));
        } else if (opc1 == 8 && !op) {
            e(rrr(FDIV | D, r, a, b));
        } else {
            throw Unsupported();
        }
        if (dbl) dput(d, 2);
    }
    // vfp_elem, and in a stretch of code that may set FPSCR's LEN a version for each length and stride
    void vfp_steps(const Ins &i, u32 opc1, u32 op, bool dbl, u32 d, u32 n, u32 m) {
        const int bank = vfp_bank(dbl);
        auto one = [&](u32 d, u32 n, u32 m) {
            u32 need = 0;
            for (u32 r : {d, opc1 == MOVE ? d : n, m}) need |= dbl ? 3u << (2 * (r & 15)) : 1u << r;
            vswap(need, [&] { vfp_elem(opc1, op, dbl, d, n, m); });
        };
        if ((int)d < bank || !p.img.in_vec(i.addr)) return one(d, n, m);
        const u32 done = label();
        ldr_cpu(16, O_FPSCR);
        mov_imm(17, 0x370000), e(dp(AND, 16, 16, 17));
        for (int stride = 1; stride < 3; stride++)
            for (int len = 2; len * stride <= bank; len++) {  // (a length of one is the scalar operation, whatever the stride)
                const u32 other = label();
                mov_imm(17, (stride == 2 ? 0x300000 : 0) | (len - 1) << 16), e(dp(EOR, 17, 16, 17)), cbnz(17, other);
                for (int k = 0; k < len; k++)
                    one(vfp_step(d, k * stride, bank), vfp_step(n, k * stride, bank), (int)m < bank ? m : vfp_step(m, k * stride, bank));
                b(done);
                put(other);
            }
        one(d, n, m);
        put(done);
    }

    void ins_vfp_dp(const Ins &i, u32 w, u32 live) {
        const bool dbl = w >> 8 & 1;
        const u32 opc1 = w >> 20 & 0xB, Vd = w >> 12 & 15, Vn = w >> 16 & 15, Vm = w & 15;
        const u32 d = dbl ? Vd : sreg(Vd, w >> 22 & 1), n = dbl ? Vn : sreg(Vn, w >> 7 & 1), m = dbl ? Vm : sreg(Vm, w >> 5 & 1);
        if (opc1 != 0xB) return vfp_steps(i, opc1, w >> 6 & 1, dbl, d, n, m);
        const u32 opc3 = w >> 6 & 3;
        if (!(opc3 & 1)) throw Unsupported();
        if (Vn < 2) return vfp_steps(i, MOVE, 2 * Vn + (opc3 != 1), dbl, d, m, m);
        vswap(i.vregs(), [&] { ins_vfp_cvt(w, live, dbl, Vn, opc3); });
    }

    void ins_vfp_cvt(u32 w, u32 live, bool dbl, u32 opc2, u32 opc3) {  // compares and conversions
        const u32 Vd = w >> 12 & 15, Vm = w & 15, sd = sreg(Vd, w >> 22 & 1), sm = sreg(Vm, w >> 5 & 1), D = dbl ? a64::D : 0;
        if (opc2 == 4 || opc2 == 5) {
            const u32 a = dbl ? dget(Vd, 0) : S(sd), b = opc2 == 5 ? 0 : dbl ? dget(Vm, 1) : S(sm);
            if (live) e(mrs_nzcv(7));
            e(opc2 == 5 ? FCMPZ | D | a << 5 : FCMP | D | b << 16 | a << 5);
            e(mrs_nzcv(16));  // (AArch64's fcmp gives the VFP's NZCV for each outcome)
            if (live) e(msr_nzcv(7));
            ldr_cpu(17, O_FPSCR);
            e(logic_imm(AND, 17, 17, 0x0fffffff)), e(dp(ORR, 17, 17, 16));
            str_cpu(17, O_FPSCR);
        } else if (opc2 == 7 && opc3 == 3) {
            if (dbl) dget(Vm, 1), e(rr(FCVT_SD, S(sd), 1));
            else e(rr(FCVT_DS, 2, S(sm))), dput(Vd, 2);
        } else if (opc2 == 8) {
            e(rr(FMOV_WS, 16, S(sm)));
            const u32 cv = w >> 7 & 1 ? SCVTF : UCVTF;
            if (dbl) e(rr(cv | D, 2, 16)), dput(Vd, 2);
            else e(rr(cv, S(sd), 16));
        } else if (opc2 == 12 || opc2 == 13) {
            const u32 uns = opc2 == 12 ? 0x10000 : 0, from = dbl ? dget(Vm, 1) : S(sm);
            auto to = [&](u32 op) { e(rr((op + uns) | D, 16, from)); };
            if (w >> 7 & 1) {
                to(FCVTZS);
            } else {  // round as FPSCR's RMode says (nearest, +inf, -inf, zero)
                const u32 done = label();
                ldr_cpu(17, O_FPSCR);
                e(ubfx(17, 17, 22, 2));
                bool first = true;
                for (u32 op : {FCVTNS, FCVTPS, FCVTMS}) {
                    const u32 other = label();
                    if (!first) e(add_imm(SUB, 17, 17, 1));
                    first = false;
                    cbnz(17, other), to(op), b(done);
                    put(other);
                }
                to(FCVTZS);
                put(done);
            }
            e(rr(FMOV_SW, S(sd), 16));
        } else {
            throw Unsupported();
        }
    }

    void ins_vfp_xfer(const Ins &i, u32 w) {
        const bool load = w >> 20 & 1, dbl = w >> 8 & 1;
        const u32 opc1 = w >> 21 & 7, rt = w >> 12 & 15, Vn = w >> 16 & 15;
        if (!opc1 || (dbl && opc1 == 1)) {
            const u32 n = dbl ? 2 * Vn + (opc1 & 1) : sreg(Vn, w >> 7 & 1);
            if (!load) {
                const u32 t = src(i, rt, 16);
                e(rr(FMOV_SW, S(n), t));
            } else if (dbl || rt != 15) {
                e(rr(FMOV_WS, dst(rt), S(n)));
            }
            return;
        }
        if (dbl || opc1 != 7) throw Unsupported();
        if (!load) {
            if (Vn == 1) str_cpu(src(i, rt, 16), O_FPSCR);
        } else if (Vn == 1) {
            if (rt == 15) ldr_cpu(16, O_FPSCR), e(logic_imm(AND, 16, 16, 0xf0000000)), e(msr_nzcv(16));
            else ldr_cpu(dst(rt), O_FPSCR);
        } else if (Vn == 0) {
            mov_imm(dst(rt), 0x410120b4);
        } else if (Vn == 8) {
            mov_imm(dst(rt), 0x40000000);
        } else {
            e(mov(dst(rt), ZR));
        }
    }

    void ins_vfp_ldst(const Ins &i, u32 w) {
        const bool P = w >> 24 & 1, U = w >> 23 & 1, W = w >> 21 & 1, load = w >> 20 & 1, dbl = w >> 8 & 1;
        const u32 rn = w >> 16 & 15, Vd = w >> 12 & 15, bytes = (w & 0xFF) * 4, op = load ? LDRS : STRS;
        const u32 first = dbl ? 2 * Vd : sreg(Vd, w >> 22 & 1);
        if (P && !W) {
            if (rn == 15) mov_imm(16, (i.addr & ~3u) + 8 + (U ? bytes : 0u - bytes));
            else e(add_imm(U ? ADD : SUB, 16, GR[rn], bytes));
            if (dbl) multi2(op, S(first), S(first + 1));
            else access(op, S(first), 16);
            return;
        }
        const u32 n = dbl ? w >> 1 & 0x7F : w & 0xFF;
        const u32 count = dbl ? 2 * n : n;
        if (!count || first + count > 32 || P == U) throw Unsupported();
        const u32 base = src(i, rn, 5);
        e(P ? add_imm(SUB, 16, base, bytes) : mov(16, base));
        u8 data[32];
        for (u32 k = 0; k < count; k++) data[k] = S(first + k);
        multi(op, data, 16, count);
        if (W && P) wset(rn, 16);
        else if (W) e(add_imm(ADD, dst(rn), base, bytes));
    }

    void ins_vfp_xfer64(const Ins &i, u32 w) {
        const u32 rt2 = w >> 16 & 15, rt = w >> 12 & 15, Vm = w & 15, a = sreg(Vm, w >> 8 & 1 ? 0 : w >> 5 & 1);
        if (w >> 20 & 1) {
            e(rr(FMOV_WS, 16, S(a))), e(rr(FMOV_WS, 17, S(a + 1)));
            wset(rt, 16), wset(rt2, 17);
        } else {
            const u32 x = src(i, rt, 16);
            e(rr(FMOV_SW, S(a), x));
            const u32 y = src(i, rt2, 17);
            e(rr(FMOV_SW, S(a + 1), y));
        }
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
            if (hd == 15) e(logic_imm(ORR, TPC, TPC, 1));
            return;
        }
        if (w >> 11 == 9) {  // ldr rd, [pc, #n]
            u32 v;
            if (p.img.ro_read(i.lit, v)) return v ? mov_imm(GR[r8], v) : e(mov(GR[r8], ZR));
            return mov_imm(16, i.lit), access(LDR, GR[r8], 16);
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
        if (top == 10) return load ? e(add_imm(ADD, GR[r8], GR[13], imm8 * 4)) : mov_imm(GR[r8], ((i.addr + 4) & ~3u) + imm8 * 4);
        if (top == 11) {
            const u32 sub = w >> 8 & 15;
            if (sub == 0) return e(add_imm(w >> 7 & 1 ? SUB : ADD, GR[13], GR[13], (w & 0x7F) * 4));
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
        if (i.kind == CALL) return mov_imm(GR[14], i.addr + 4 | 1);
        // blx to the compiler's switch helper (Program::switch8): the offset in rI, where it goes in r12 and pc
        const u32 ri = std::countr_zero(i.rd & 0xFFF), lr = i.addr + 4 | 1;
        u32 n;
        if (!p.img.read8(lr - 1, n)) throw Unsupported();
        e(movz(16, n)), e(dp(SUBS, ZR, GR[ri], 16)), e(csel(16, GR[ri], 16, LO));
        mov_imm(17, lr), e(dp(ADD, 16, 17, 16));
        access(LDRB, GR[ri], 16);
        e(dp(ADD, GR[12], 17, GR[ri], LSL, 1)), e(mov(GR[14], 17)), e(mov(TPC, GR[12]));
    }

    // the instruction's own work, before the control flow that emit_ins adds
    void lower(const Ins &i, u32 live) {
        const u32 w = i.word;
        if (i.thumb) return thumb(i, live);
        if (w >> 28 == 15) {
            if ((w >> 25 & 7) == 5) return mov_imm(GR[14], i.addr + 4);  // blx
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
            if ((w >> 16 & 15) || w >> 22 & 1) {  // (else nop and the other hints)
                const u32 v = ror(w & 0xFF, (w >> 8 & 15) * 2);
                if (v) mov_imm(6, v);
                msr(w, v ? 6 : ZR);
            }
            return;
        case 3:
            if (w >> 4 & 1) return ins_media(i, w);
            [[fallthrough]];
        case 2: return ins_ldst(i, w);
        case 4: return ins_ldm(i, w);
        case 5:
            if (w >> 24 & 1) mov_imm(GR[14], i.addr + 4);
            return;
        case 6:
            if (cp != 10 && cp != 11) throw Unsupported();
            return vtemps(i, [&] { (w >> 21 & 0x7F) == 0x62 ? ins_vfp_xfer64(i, w) : ins_vfp_ldst(i, w); });
        }
        if (w >> 24 & 1) return;  // svc
        if (cp == 10 || cp == 11) return w >> 4 & 1 ? vtemps(i, [&] { ins_vfp_xfer(i, w); }) : ins_vfp_dp(i, w, live);
        if (cp != 15 || !(w >> 4 & 1)) throw Unsupported();
        ins_cp15(w);
    }

    // ------------------------------------------------------------ the registers and the CPU struct (gen.py's SO, SI, SOC, SIC, SOR)
    void sync_regs(u32 which, bool load) {
        which &= regs;
        const u32 op = load ? LDR : STR;
        for (u32 r = 0; r < 15; r++) {
            if (!(which >> r & 1)) continue;
            if (which >> (r + 1) & 1) e(pair(op, GR[r], GR[r + 1], CPU, 4 * r)), r++;
            else e(mem_at(op, GR[r], CPU, 4 * r));
        }
    }
    void sync_vregs(u32 which, bool load) {
        which &= vregs;
        for (u32 m = which & vmem; m; m &= m - 1) {  // (the ones in the frame, through a temporary)
            const u32 v = std::countr_zero(m), frame = F_VSPILL + 4 * v, cpu = O_S + 4 * v;
            e(load ? mem_at(LDRS, 0, CPU, cpu) : mem_at(LDRS, 0, SP, frame));
            e(load ? mem_at(STRS, 0, SP, frame) : mem_at(STRS, 0, CPU, cpu));
        }
        const u64 m = which & ~vmem;
        const u32 op = load ? LDRS : STRS;
        for (u32 v = 0; v < 32; v++) {
            if (!(m >> v & 1)) continue;
            if (m >> (v + 1) & 1) e(pair(op, hs[v], hs[v + 1], CPU, O_S + 4 * v)), v++;
            else e(mem_at(op, hs[v], CPU, O_S + 4 * v));
        }
    }
    void SO() {
        sync_regs(~0u, false);
        if (uses_flags) flags_store();
        sync_vregs(~0u, false);
    }
    void SI() {
        sync_regs(~0u, true);
        if (uses_flags) flags_load();
        sync_vregs(~0u, true);
    }
    void SOR() {
        if (safe) return SO();
        sync_regs(0xF | out_mask_r, false);
        if (uses_flags && p.flag_returning[index]) flags_store();
        sync_vregs(0xFFFF000F | out_mask_v, false);
    }

    void restore() {
        for (u32 k = 0; k < 6; k++)
            if (saved >> k & 1) e(pair8(false, true, 19 + 2 * k, 20 + 2 * k, SP, 16 * k));
        for (u32 k = 0; k < 4; k++)
            if (dsaved >> k & 1) e(pair8(true, true, 8 + 2 * k, 9 + 2 * k, SP, F_DSAVE + 16 * k));
        e(X | add_imm(ADD, SP, SP, FRAME));
    }
    void args(u32 entry) {
        e(X | mov(0, CPU));
        entry ? mov_imm(1, entry) : e(mov(1, ZR));
    }
    void tail(Ref::Kind kind, u32 to, u32 entry) {  // leave for another function
        args(entry);
        restore();
        ref(B_, kind, to);
    }
    void runtime(Import f) { ref(BL, Ref::RUNTIME, f); }
    void store_lr0_pad() { e(mem_at(LDR, 16, SP, F_LR0)), str_cpu(16, O_PAD); }

    // Between safe code and the rest (gen.py's leaves_safe, KEEP, BACK): what follows the calling convention leaves the CPU's r4-r11 and sp
    // stale, and safe code reads every register back from there. So it puts its own there after such a call; what the callee hands
    // back on purpose stays
    static constexpr u32 KEPT = 0x2FF0;
    bool leaves(u32 t) const { return safe && !p.is_safe(t); }
    void keep(int target = -1) { sync_regs(target < 0 ? KEPT : KEPT & ~(u32)(p.custom_out[target] & 0xFFFF), false); }
    void if_safe(u32 l) {  // to l when what w15 says is in a safe range
        for (const Range &r : p.safe) {
            mov_imm(16, r.lo), e(logic_imm(AND, 17, TPC, ~1u)), e(dp(SUB, 16, 17, 16));
            mov_imm(17, r.hi - r.lo), e(dp(SUBS, ZR, 16, 17)), bcond(LO, l);
        }
    }
    void leave(u32 to) {  // for another function
        if (!leaves(to)) return store_lr0_pad(), SO(), tail(Ref::FUNC, to, IN_ANOTHER);
        SO(), args(0), ref(BL, Ref::FUNC, to), keep(p.index(to)), b(ret);
    }
    void dispatch_tpc() { args(0), runtime(RT_DISPATCH); }
    // Whoever calls this function reads some of r4-r11 back from the CPU after it (custom_out). What it leaves into through a register
    // isn't known to be read so, and leaves its own values there: it is called instead, and this function's put back after it. A game of
    // 2012 whose failed checks were followed by their file's name, read as code that writes r5, drew a layout that wasn't there.
    bool hands_back() const { return !safe && out_mask_r & KEPT; }
    void check_pc(u32 to, u32 l) { ldr_cpu(16, O_PC), mov_imm(17, to), e(dp(EOR, 16, 16, 17)), cbnz(16, l); }  // to l if it went elsewhere

    void safe_call(const Ins &i) {  // a call in safe code
        SO();
        if (i.kind == ICALL) {
            const u32 l = label(), done = label();
            str_cpu(TPC, O_PC), if_safe(l);
            dispatch_tpc(), keep(), b(done);
            put(l), dispatch_tpc();
            put(done);
        } else if (p.is_func(i.target)) {
            args(0), ref(BL, Ref::FUNC, i.target);
            if (leaves(i.target)) keep(p.index(i.target));
        } else {
            mov_imm(16, i.target), str_cpu(16, O_PC), dispatch_tpc();
        }
        SI();
        check_pc(i.link | w.th, ret);
    }
    // the rest of a call into safe code: it may come back through the runtime any number of times before it is back here
    void until_back(const Ins &i, bool or_gone) {
        const u32 loop = label(), back = label();
        put(loop);
        ldr_cpu(16, O_PC), mov_imm(17, i.link | w.th), e(dp(EOR, 16, 16, 17)), cbz(16, back);
        if (or_gone) ldr_cpu(16, O_PC), e(mem_at(LDR, 17, SP, F_LR0)), e(dp(EOR, 16, 16, 17)), cbz(16, ret);  // (it left this function)
        dispatch_tpc(), b(loop);
        put(back);
        SI();
    }
    void call(const Ins &i, u32 live) {
        if (safe) return safe_call(i);
        if (i.kind == CALL && p.is_func(i.target) && p.is_safe(i.target)) {
            SO(), args(0), ref(BL, Ref::FUNC, i.target);
            return until_back(i, true);
        }
        if (i.kind == CALL) return emit_call(i, live, p.is_func(i.target) ? DIRECT : BY_PC);
        if (p.safe.empty()) return emit_call(i, live, BY_REGISTER);
        const u32 l = label(), done = label();
        if (live) e(mrs_nzcv(7));
        if_safe(l);
        if (live) e(msr_nzcv(7));
        emit_call(i, live, BY_REGISTER);
        b(done);
        put(l);
        if (live) e(msr_nzcv(7));
        SO(), str_cpu(TPC, O_PC), dispatch_tpc();
        until_back(i, false);
        put(done);
    }

    enum How { DIRECT, BY_REGISTER, BY_PC };  // a call: of a function of the program, of what w15 says, of an address with no function
    void emit_call(const Ins &i, u32 live, How how) {
        const bool full = how == BY_PC;
        const int target = how == DIRECT ? p.index(i.target) : -1;
        const bool returns = target >= 0 && p.flag_returning[target], keep_flags = live && !returns;
        if (keep_flags) e(mrs_nzcv(16)), e(strx(16, SP, F_NZCV));
        if (regs >> 14 & 1) e(mem_at(STR, GR[14], SP, F_R14));
        if (!full) vfp_spill(false);
        if (full || returns || (target >= 0 && p.flag_reading[target])) SO();
        else sync_regs(0x700F, false), sync_vregs(0xFFFF, false);
        const u64 in = target >= 0 ? p.custom_in[target] : 0, back = target >= 0 ? p.custom_out[target] : 0;
        sync_regs((in | back) & 0xFFFF, false), sync_vregs((in | back) >> 16, false);
        if (how == BY_PC) mov_imm(16, i.target), str_cpu(16, O_PC);
        else if (how == BY_REGISTER) str_cpu(TPC, O_PC);
        args(0);
        if (how == DIRECT) ref(BL, Ref::FUNC, i.target);
        else runtime(RT_DISPATCH);
        if (full) {
            SI();
        } else {
            sync_regs(0x100F, true), sync_vregs(0xF, true);
            if (regs >> 14 & 1) e(mem_at(LDR, GR[14], SP, F_R14));
            vfp_spill(true);
            sync_regs(back & 0xFFFF, true), sync_vregs(back >> 16, true);
        }
        check_pc(i.link | w.th, ret);
        if (full) return;
        if (returns && uses_flags) flags_load();
        else if (keep_flags) e(ldrx(16, SP, F_NZCV)), e(msr_nzcv(16));
    }

    void loop_back(const Ins &i) {  // a branch back: give way if the runtime asks
        const u32 l = label();
        e(ldrx(16, SP, F_PFLAG)), e(mem_at(LDR, 16, 16, 0));
        cbnz(16, l);
        b(L(i.target));
        // (the registers stay where they are: only pc goes to the CPU; the call keeps the guest's caller-saved ones in the frame)
        out = &cold;
        put(l);
        auto spill = [&](bool load) {
            auto v = [&] {
                for (u32 v = 0; v < 32; v++)
                    if (hs[v] >= 0 && !callee_saved(hs[v])) vframe(load ? LDRS : STRS, hs[v], v);
            };
            if (!load) v();
            for (u32 n = 0; n < 7; n++) e(mem_at(load ? LDR : STR, 9 + n, SP, F_SPILL + 4 * n));
            if (load) v();
        };
        e(mrs_nzcv(16)), e(strx(16, SP, F_NZCV));
        spill(false);
        e(movz(16, (i.target | w.th) & 0xFFFF)), e(movk(16, i.target >> 16, 1)), str_cpu(16, O_PC);
        e(X | mov(0, CPU)), runtime(RT_PREEMPT);
        spill(true);
        e(ldrx(16, SP, F_NZCV)), e(msr_nzcv(16));
        b(L(i.target));
        out = &body;
    }

    void jump_table(const std::vector<u32> &all, u32 live) {
        std::vector<u32> ts;
        bool even = true;
        for (u32 t : all)
            if ((t & 1) == w.th) ts.push_back(t & ~1u), even = even && !(t & 2);
        std::sort(ts.begin(), ts.end());
        ts.erase(std::unique(ts.begin(), ts.end()), ts.end());
        if (ts.empty()) return;
        if (live) e(mrs_nzcv(7));
        const u32 first = ts[0], span = (ts.back() - first) / 4 + 1, miss = label();
        if (span <= 4 * ts.size() + 32 && even && !w.th) {
            const u32 tab = label();
            mov_imm(16, first), e(dp(SUB, 16, TPC, 16)), e(shift_imm(ROR, 16, 16, 2));
            mov_imm(17, span), e(dp(SUBS, ZR, 16, 17)), bcond(HS, miss);
            if (live) e(msr_nzcv(7));
            jump(ADR | 17, tab), e(X | dp(ADD, 17, 17, 16, LSL, 2)), e(BR | 17 << 5);
            put(tab);
            for (u32 k = 0, n = 0; k < span; k++) b(ts[n] == first + 4 * k ? L(ts[n++]) : miss);
        } else {
            std::vector<std::pair<u32, u32>> hit;  // (label, target)
            auto is = [&](u32 t) {
                const u32 h = label();
                mov_imm(16, t | w.th), e(dp(SUBS, ZR, TPC, 16)), bcond(EQ, h);
                hit.push_back({h, t});
            };
            auto find = [&](auto &find, u32 a, u32 n) -> void {  // the targets one by one, or by halves when there are many
                while (n > 24) {
                    const u32 mid = n / 2;
                    is(ts[a + mid]);
                    const u32 below = label();
                    bcond(LO, below);
                    find(find, a + mid + 1, n - mid - 1);
                    put(below);
                    n = mid;
                }
                for (u32 k = 0; k < n; k++) is(ts[a + k]);
                b(miss);
            };
            find(find, 0, ts.size());
            for (const auto &[h, t] : hit) {
                put(h);
                if (live) e(msr_nzcv(7));
                b(L(t));
            }
        }
        put(miss);
        if (live) e(msr_nzcv(7));
    }

    // an instruction that can be one of two while the game runs: always run, registers only, no flags, nothing of pc
    static bool switchable(u32 w) { return translator::switchable(w); }
    void emit_ins(const Ins &i, u32 live) {
        u32 skip = NOWHERE;
        if (i.cond != 14) skip = label(), bcond(i.cond ^ 1, skip);
        if (i.kind != UDF) lower(i, live);
        switch (i.kind) {
        case OP: break;
        case B:
            if (i.target != w.start && p.is_func(i.target | w.th)) leave(i.target | w.th);
            else if (i.target <= i.addr) loop_back(i);
            else b(L(i.target));
            break;
        case CALL:
        case ICALL: call(i, live); break;
        case JMP:
            if (i.table >= 0) jump_table(p.tables[i.table], live);
            if (!i.ret) {
                const u32 other = label();
                e(mem_at(LDR, 16, SP, F_LR0)), e(dp(EOR, 16, 16, TPC)), cbnz(16, other);
                str_cpu(TPC, O_PC), SOR(), b(ret);
                put(other);
                str_cpu(TPC, O_PC), SO();
                if (safe) {
                    const u32 l = label();
                    if_safe(l);
                    dispatch_tpc(), keep(), b(ret);
                    put(l);
                }
                if (hands_back()) dispatch_tpc(), sync_regs(out_mask_r & KEPT, false), b(ret);
                else tail(Ref::RUNTIME, RT_DISPATCH, 0);
            } else {
                str_cpu(TPC, O_PC), SOR(), b(ret);
            }
            break;
        case SVC:
            SO();
            mov_imm(16, i.addr + i.size), str_cpu(16, O_PC);
            e(X | mov(0, CPU)), mov_imm(1, i.imm), runtime(RT_SVC);
            SI();
            break;
        case UDF:
            SO();
            e(X | mov(0, CPU)), mov_imm(1, i.addr | w.th), mov_imm(2, i.word), runtime(RT_UNDEFINED);
            SI();
            break;
        }
        if (skip != NOWHERE) put(skip);
    }

    // ------------------------------------------------------------ the function
    void frame_facts() {  // gen.py's: what it keeps where
        bool goes_on = false, any_call = false;
        const u64 mine = safe ? 0 : p.custom_out[index];
        for (const Ins *i : w.list) {
            regs |= i->regs(), vregs |= i->vregs();
            uses_flags |= i->cond != 14 || i->flags_rd || i->flags_wr;
            goes_on |= (i->kind == B && i->target != w.start && p.is_func(i->target | w.th)) || (i->falls_through() && w.at(p.img, i->addr + i->size) < 0);
            any_call |= i->kind == CALL || i->kind == ICALL;
            calls |= i->kind == CALL || i->kind == ICALL || i->kind == SVC || i->kind == UDF;
            back_edges |= i->kind == B && i->target <= i->addr && (i->target == w.start || !p.is_func(i->target | w.th));
        }
        const u32 pushed = p.prologue_saved(key);
        if (safe) {
            if (p.safe[0].hi != ~0u) regs |= KEPT;  // (keep)
            calls = true;
        } else if (any_call) {  // callees leave the CPU's r4-r11 and sp stale: what calls keeps its own
            regs |= 1 << 13;
            if (goes_on || !pushed) regs |= 0xFF0;
        }
        out_mask_r = mine & 0xFFFF, out_mask_v = mine >> 16;
        regs |= out_mask_r, vregs |= out_mask_v;
        if (hands_back())
            for (const Ins *i : w.list) calls |= i->kind == JMP && !i->ret;
        unloaded = goes_on || safe ? 0 : pushed & ~(u32)((p.custom_in[index] | mine) & 0xFFFF);
        alloc_vfp();
        for (u32 r = 4; r < 14; r++)
            if (regs >> r & 1 && r != 12) saved |= 1 << (GR[r] - 19) / 2;
        for (int h : hs)
            if (callee_saved(h)) dsaved |= 1 << (h - 8) / 2;
        if (calls || back_edges) saved |= 1 << 5;
    }
    u32 unloaded = 0;

    void prologue() {
        e(X | add_imm(SUB, SP, SP, FRAME));
        for (u32 k = 0; k < 6; k++)
            if (saved >> k & 1) e(pair8(false, false, 19 + 2 * k, 20 + 2 * k, SP, 16 * k));
        for (u32 k = 0; k < 4; k++)
            if (dsaved >> k & 1) e(pair8(true, false, 8 + 2 * k, 9 + 2 * k, SP, F_DSAVE + 16 * k));
        e(X | mov(CPU, 0));
        if (uses_mem) got(MEM, G_MEM), e(ldrx(MEM, MEM, 0));
        if (back_edges) got(16, PREEMPT_FLAG), e(strx(16, SP, F_PFLAG));
        // where it returns to: r14, or what the function that left into this one had
        ldr_cpu(16, O_PAD), ldr_cpu(17, 4 * 14);
        e(movz(2, 0x8000, 1)), e(dp(SUBS, ZR, 1, 2)), e(csel(16, 16, 17, EQ));
        e(mem_at(STR, 16, SP, F_LR0));
        sync_regs(~unloaded, true);
        for (u32 r = 4; r < 12; r++)
            if (regs & unloaded & 1u << r) e(mov(GR[r], ZR));
        sync_vregs(~0u, true);
        if (uses_flags) safe || p.flag_returning[index] || p.flag_reading[index] ? flags_load() : e(msr_nzcv(ZR));
        if (resumes.empty()) return;
        const u32 start = label();  // where to go on: w1 is 0, IN_ANOTHER or a return point's number
        cbz(1, start), e(shift_imm(LSR, 16, 1, 31)), cbnz(16, start);
        e(ADR | 3 << 5 | 17), e(X | dp(ADD, 17, 17, 1, LSL, 2)), e(BR | 17 << 5);  // (into the branches right here)
        b(start);
        for (u32 k : resumes) b(k);
        labels[start] = 0;  // (the body's beginning)
    }

    void emit() {
        if (w.list.empty()) throw Unsupported();
        frame_facts();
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
        if (w.list[0]->addr != w.start) b(L(w.start));
        int falls = -1;  // the instruction the last one goes on to
        for (u32 k = 0; k < w.list.size(); k++) {
            const Ins &i = *w.list[k];
            if (falls >= 0 && falls != (int)k) b(falls);
            put(k);
            if (const auto it = p.img.switching.find(i.addr);
                it != p.img.switching.end() && !i.thumb && i.kind == OP && switchable(i.word) && switchable(it->second)) {
                // a switched instruction: both translated, and the one the word in memory says is run
                Ins j;
                decode_arm(j, i.addr, it->second, p.img);
                const u32 other = label(), done = label();
                mov_imm(16, i.addr), access(LDR, 17, 16);
                mov_imm(16, i.word), e(dp(EOR, 16, 16, 17)), cbnz(16, other);
                emit_ins(i, lo[k]);
                b(done);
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
            const bool is_func = p.is_func(next | w.th);
            if (is_func && leaves(next)) {
                leave(next | w.th);
                continue;
            }
            store_lr0_pad(), SO();
            if (!is_func) {  // (the text ends, or what follows isn't code)
                mov_imm(16, next | w.th), str_cpu(16, O_PC), tail(Ref::RUNTIME, RT_DISPATCH, 0);
            } else if (!safe && i.kind == CALL && p.setjmp.count(i.target)) {
                got(1, next | w.th), e(X | mov(0, CPU)), runtime(RT_JMP_TAIL), b(ret);
            } else {
                tail(Ref::FUNC, next | w.th, IN_ANOTHER);
            }
        }
        if (falls >= 0) b(falls);
        put(ret);
        restore(), e(RET);
        out = &head;
        prologue();
    }

    // the three parts one after another at the end of the program's text
    void join(Code &to) {
        const u32 at_body = to.text.size() + head.text.size(), at_cold = at_body + body.text.size();
        auto add = [&](const Part &part) {
            const u32 at = to.text.size();
            to.text.insert(to.text.end(), part.text.begin(), part.text.end());
            for (const auto &[k, l] : part.jumps) {
                if (labels[l] == NOWHERE) throw Unsupported();
                const s32 d = (s32)((labels[l] & COLD ? at_cold + (labels[l] & ~COLD) : at_body + labels[l]) - (at + k));
                u32 &x = to.text[at + k];
                if ((x & 0x7C000000) == B_) {
                    x |= d & 0x3FFFFFF;
                } else {  // (19 bits: b.cond, cbz, cbnz, and adr, whose last two bits are 0)
                    if (d < -(1 << 18) || d >= 1 << 18) throw Unsupported();
                    x |= (d & 0x7FFFF) << 5;
                }
            }
            for (Ref r : part.refs) r.at += at, to.refs.push_back(r);
        };
        add(head), add(body), add(cold);
    }
};

}  // namespace

void emit_function(Program &p, u32 k, Walk &w, Code &out) {
    while (out.text.size() & 3) out.text.push_back(NOP);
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
        out.text.insert(out.text.end(), {movz(16, p.keys[k] & 0xFFFF), movk(16, p.keys[k] >> 16, 1), mem_at(STR, 16, 0, O_PC), mov(1, ZR)});
        out.refs.push_back({(u32)out.text.size(), RT_DISPATCH, Ref::RUNTIME});
        out.text.push_back(B_);
        out.interpreted.push_back(k);
    }
}

}  // namespace translator
#endif
