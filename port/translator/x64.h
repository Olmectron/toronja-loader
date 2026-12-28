// The translator: x86-64 instructions as bytes, the few that emit_x64.cpp uses. Only what every x86-64 processor has (SSE2, no more).
#pragma once
#include <cstdint>
#include <vector>

namespace translator::x64 {

using u8 = uint8_t;
using u32 = uint32_t;
using s32 = int32_t;

enum Reg : u8 { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, R8, R9, R10, R11 };
enum Cc : u8 { cO, cNO, cB, cAE, cE, cNE, cBE, cA, cS, cNS, cP, cNP, cL, cGE, cLE, cG };
// two-operand arithmetic: `op r, r/m` is the byte << 3 | 3, `op r/m, imm` has it as its digit
enum Alu : u8 { ADD, OR, ADC, SBB, AND, SUB, XOR, CMP };
enum Shift : u8 { ROL, ROR, RCL, RCR, SHL, SHR, SAR = 7 };

struct Mem {
    u8 base;
    s32 disp = 0;
    int index = -1;
    u8 scale = 0;  // (1 << scale)
};

struct Asm {
    std::vector<u8> text;

    void byte(u32 b) { text.push_back((u8)b); }
    void word(u32 v) {
        for (int k = 0; k < 4; k++) byte(v >> 8 * k);
    }
    // an instruction's bytes but for its operands: prefix (0: none), REX, 0F when op has 0x100, 0F 38 when it has 0x200
    void lead(u32 prefix, u32 op, bool wide, u32 reg, u32 index, u32 base, bool byte_reg = false) {
        if (prefix) byte(prefix);
        const u32 rex = (wide ? 8 : 0) | (reg >> 3) << 2 | (index >> 3) << 1 | base >> 3;
        if (rex || byte_reg) byte(0x40 | rex);
        if (op & 0x300) byte(0x0F);
        if (op & 0x200) byte(0x38);
        byte(op);
    }
    void rr(u32 op, u32 reg, u32 rm, bool wide = false, u32 prefix = 0) { lead(prefix, op, wide, reg, 0, rm), byte(0xC0 | (reg & 7) << 3 | (rm & 7)); }
    void rm(u32 op, u32 reg, const Mem &m, bool wide = false, u32 prefix = 0) {
        lead(prefix, op, wide, reg, m.index < 0 ? 0 : m.index, m.base);
        const bool sib = m.index >= 0 || (m.base & 7) == ESP, none = !m.disp && (m.base & 7) != EBP, small = m.disp == (int8_t)m.disp;
        byte((none ? 0 : small ? 0x40 : 0x80) | (reg & 7) << 3 | (sib ? 4 : m.base & 7));
        if (sib) byte(m.scale << 6 | (m.index < 0 ? 4 : m.index & 7) << 3 | (m.base & 7));
        if (none) return;
        small ? byte(m.disp) : word(m.disp);
    }

    // general registers, 32 bits but with `wide`
    void mov(u32 d, u32 s, bool wide = false) {
        if (d != s || !wide) rr(0x8B, d, s, wide);
    }
    void mov(u32 d, const Mem &s, bool wide = false) { rm(0x8B, d, s, wide); }
    void mov(const Mem &d, u32 s, bool wide = false) { rm(0x89, s, d, wide); }
    void movi(u32 d, u32 v) { lead(0, 0xB8 | (d & 7), false, 0, 0, d), word(v); }
    void movi(const Mem &d, u32 v) { rm(0xC7, 0, d), word(v); }
    void movi8(const Mem &d, u32 v) { rm(0xC6, 0, d), byte(v); }
    void lea(u32 d, const Mem &m, bool wide = false) { rm(0x8D, d, m, wide); }
    void alu(Alu op, u32 d, u32 s, bool wide = false) { rr(op << 3 | 3, d, s, wide); }
    void alu(Alu op, u32 d, const Mem &s) { rm(op << 3 | 3, d, s); }
    void alui(Alu op, u32 d, u32 v, bool wide = false) {
        if ((s32)v == (int8_t)v) rr(0x83, op, d, wide), byte(v);
        else if (d == EAX && !wide) byte(op << 3 | 5), word(v);
        else rr(0x81, op, d, wide), word(v);
    }
    void alui(Alu op, const Mem &d, u32 v) {
        if ((s32)v == (int8_t)v) rm(0x83, op, d), byte(v);
        else rm(0x81, op, d), word(v);
    }
    void alu8i(Alu op, const Mem &d, u32 v) { rm(0x80, op, d), byte(v); }
    void alu8(Alu op, u32 d, const Mem &s) { rm(op << 3 | 2, d, s); }  // (d: al, cl or dl)
    void test(u32 a, u32 b, bool wide = false) { rr(0x85, b, a, wide); }
    void testi(const Mem &a, u32 v) { rm(0xF7, 0, a), word(v); }
    void not_(u32 d) { rr(0xF7, 2, d); }
    void neg(u32 d) { rr(0xF7, 3, d); }
    void shift(Shift op, u32 d, u32 by, bool wide = false) {
        if (by == 1) rr(0xD1, op, d, wide);
        else rr(0xC1, op, d, wide), byte(by);
    }
    void shift_cl(Shift op, u32 d, bool wide = false) { rr(0xD3, op, d, wide); }
    void setcc(Cc c, const Mem &d) { rm(0x190 | c, 0, d); }
    void cmov(Cc c, u32 d, u32 s, bool wide = false) { rr(0x140 | c, d, s, wide); }
    void cmov(Cc c, u32 d, const Mem &s) { rm(0x140 | c, d, s); }
    void imul(u32 d, u32 s, bool wide = false) { rr(0x1AF, d, s, wide); }
    void imul(u32 d, const Mem &s) { rm(0x1AF, d, s); }
    void mul(const Mem &s, bool sgn) { rm(0xF7, sgn ? 5 : 4, s); }  // edx:eax = eax * s
    void movsxd(u32 d, u32 s) { rr(0x63, d, s, true); }
    void movsxd(u32 d, const Mem &s) { rm(0x63, d, s, true); }
    void bti(u32 r, u32 bit, bool wide = false) { rr(0x1BA, 4, r, wide), byte(bit); }
    void bsr(u32 d, const Mem &s) { rm(0x1BD, d, s); }
    void bswap(u32 d) { lead(0, 0x1C8 | (d & 7), false, 0, 0, d); }
    enum Ext : u32 { ZX8 = 0x1B6, ZX16 = 0x1B7, SX8 = 0x1BE, SX16 = 0x1BF };
    void ext(Ext op, u32 d, u32 s) { rr(op, d, s); }  // (s: eax to edx for the 8-bit ones)
    void ext(Ext op, u32 d, const Mem &s) { rm(op, d, s); }
    void store8(const Mem &d, u32 s) { rm(0x88, s, d); }  // (al to dl)
    void store16(const Mem &d, u32 s) { rm(0x89, s, d, false, 0x66); }
    void ret() { byte(0xC3); }

    // SSE: one float, or one double with `dbl`
    static u32 p(bool dbl) { return dbl ? 0xF2 : 0xF3; }
    enum Sse : u32 { FADD = 0x158, FMUL = 0x159, FSUB = 0x15C, FDIV = 0x15E, FSQRT = 0x151 };
    void fld(u32 x, const Mem &m, bool dbl) { rm(0x110, x, m, false, p(dbl)); }
    void fst(const Mem &m, u32 x, bool dbl) { rm(0x111, x, m, false, p(dbl)); }
    void sse(Sse op, u32 x, const Mem &m, bool dbl) { rm(op, x, m, false, p(dbl)); }
    void sse(Sse op, u32 x, u32 y, bool dbl) { rr(op, x, y, false, p(dbl)); }
    void xorps(u32 x, u32 y) { rr(0x157, x, y); }
    void ucomis(u32 x, const Mem &m, bool dbl) { rm(0x12E, x, m, false, dbl ? 0x66 : 0); }
    void ucomis(u32 x, u32 y, bool dbl) { rr(0x12E, x, y, false, dbl ? 0x66 : 0); }
    void from_int(u32 x, u32 r, bool dbl) { rr(0x12A, x, r, true, p(dbl)); }        // cvtsi2ss / sd, from 64 bits
    void to_int(u32 r, const Mem &m, bool dbl) { rm(0x12C, r, m, true, p(dbl)); }   // cvttss2si / sd, to 64 bits
    void change(u32 x, const Mem &m, bool dbl) { rm(0x15A, x, m, false, p(dbl)); }  // cvtss2sd, cvtsd2ss: from the kind `dbl` says
    void movd(u32 r, u32 x) { rr(0x17E, x, r, false, 0x66); }
    void movdx(u32 x, u32 r) { rr(0x16E, x, r, false, 0x66); }
    void movqx(u32 x, u32 r) { rr(0x16E, x, r, true, 0x66); }
};

}  // namespace translator::x64
