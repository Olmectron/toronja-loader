// The DS's two processors' code translated to the console's own (AArch64) as it runs, a block at a time: a run of instructions up to
// a branch becomes a piece of host code, kept by its address, and the blocks jump to one another. What isn't translated (the rare
// instructions, I/O, the BIOS's calls) is the interpreter's, called an instruction at a time from the block (arm.cpp).
//
// In a block: x19 the processor (Cpu), x20 its page table, x21 its budget, w22-w29 the guest's r0-r7 (the others stay in Cpu::r), and
// the host's flags are the guest's N Z C V (Cpu::cpsr's top four bits are stale until the block leaves). A memory access looks the
// page up in the table; a page that isn't plain memory, or a write to a page translated code came from (Cpu's jc.ptw has none of
// those), goes to the interpreter, which runs the whole instruction.
//
// Code that changes (a game's overlays): a write to a page with translated code ends the blocks it touches (jit_write).
// On a PC the same, in x86-64: jit_x64.h has what is written, the rest is here.
// DS_JITCHECK (the PC runner): every block also run by the interpreter and the two compared.
#ifdef DS_JIT
#include "ds.h"

#ifdef __x86_64__
#include "../translator/x64.h"
#else
#include "../translator/a64.h"
#endif

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include <memory>
#include <functional>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#elif defined(__SWITCH__)
#include <switch.h>
#ifdef __SWITCH2__
#include <kaihen.h>  // (its provider of libnx's Jit, kaihen-jit.o, linked in: tools/switch/build_ds.py)
#endif
#else
#include <sys/mman.h>
#endif

namespace ds {
#ifdef __x86_64__
namespace X = translator::x64;
#else
namespace A = translator::a64;
#endif

bool jit_wanted = true;  // (a frontend's choice, before reset)
#ifdef DS_JITCHECK
bool jit_logging;
u64 jit_io_touch;
struct Undo { u32 a, size, old; Cpu *c; };
static std::vector<Undo> undo;
void jit_log_write(Cpu &c, u32 a, u32 size) {
    u32 old = 0;
    if (u8 *p = c.pt[a >> 12]) memcpy(&old, p + (a & 0xfff), size);
    undo.push_back({a, size, old, &c});
}
#endif

extern "C" u32 jit_interp_arm(Cpu *c, u32 w);
extern "C" u32 jit_interp_thumb(Cpu *c, u32 h);

namespace {

enum { K_NOP, K_DP, K_MUL, K_MULL, K_CLZ, K_MRS, K_MEM, K_MULTI, K_B, K_BX, K_MSR, K_CP, K_SWI, K_SMUL, K_QADD, K_DUAL, K_SWP, K_BL2, K_INTERP };
enum { F_ARM, F_THUMB, F_SWI, F_LD32, F_LD16, F_LDS16, F_LD8, F_LDS8, F_ST32, F_ST16, F_ST8, F_LDM, F_STM, F_MSR, F_CP, F_CPW, F_SWP, F_LDMU, F_STMU, F_RETURN, F_COUNT };
enum { FN = 8, FZ = 4, FC = 2, FV = 1 };

struct Op {
    u8 kind = K_INTERP, cond = 14, op = 0, rd = 0, rn = 0, rm = 0, rs = 0, sh = 0, amt = 0, size = 4;
    bool s = false, imm = false, load = false, pre = true, up = true, wb = false, sx = false, link = false, ends = false;
    bool interwork = false, thumb = false, to_thumb = false, base_const = false, acc = false, sgn = false, prefix = false;
    bool user = false;  // a list of the user mode's registers
    bool wb_in = false;  // its base in the list, and written back all the same
    bool back = false;  // an exception's return
    bool sreg = false;  // the second operand shifted by a register's amount (rs)
    s8 imm_carry = -1;
    u8 fl_w = 0, fl_r = 0, fl_need = 0;
    u32 immv = 0, list = 0, target = 0, raw = 0, addr = 0, pc_read = 0;
    s32 start_off = 0, wb_off = 0;
};

// a load whose base is in its list, with writeback: the ARMv5 writes it back if it's the only one or not the last, the ARMv4 never
bool base_back(u32 list, u32 rn, bool arm9) { return arm9 && ((list >> (rn + 1)) || list == 1u << rn); }
Op interp(Op o, bool ends) {
    o.kind = K_INTERP, o.ends = ends;
    return o;
}

// ---------------------------------------------------------------- what an instruction is
Op decode_arm(u32 w, u32 addr, bool arm9) {
    Op o;
    o.raw = w, o.addr = addr, o.pc_read = addr + 8;
    const u32 pc8 = addr + 8, cond = w >> 28;
    if (cond == 15) {
        if (arm9 && (w & 0x0e000000) == 0x0a000000) {  // blx imm
            o.kind = K_B, o.link = true, o.to_thumb = true, o.ends = true;
            o.target = pc8 + (((u32)((s32)(w << 8) >> 6)) | ((w >> 23) & 2));
            return o;
        }
        if ((w & 0x0d70f000) == 0x0550f000) return o.kind = K_NOP, o;
        return interp(o, false);
    }
    o.cond = cond;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, rm = w & 15;
    switch ((w >> 25) & 7) {
    case 0:
        if ((w & 0x0ffffff0) == 0x012fff10 || (w & 0x0ffffff0) == 0x012fff30) {  // bx, blx reg
            if (rm == 15) return interp(o, true);
            o.kind = K_BX, o.rm = rm, o.interwork = true, o.link = (w & 0x20) != 0, o.ends = true;
            return o;
        }
        if ((w & 0x0fff0ff0) == 0x016f0f10) {
            if (rd == 15 || rm == 15) return interp(o, rd == 15);
            o.kind = K_CLZ, o.rd = rd, o.rm = rm;
            return o;
        }
        if ((w & 0x0fc000f0) == 0x00000090 || (w & 0x0f8000f0) == 0x00800090) {
            const u32 op = (w >> 21) & 15, rs = (w >> 8) & 15;
            const bool s = (w >> 20) & 1;
            if (rn == 15 || rd == 15 || rm == 15 || rs == 15) return interp(o, false);
            if (op <= 1) {
                o.kind = K_MUL, o.rd = rn, o.rn = rd, o.rm = rm, o.rs = rs, o.acc = op == 1, o.s = s;  // (rd is the field at 16)
                if (s) o.fl_w = FN | FZ;
                return o;
            }
            if (op >= 4) {
                o.s = s, o.fl_w = s ? FN | FZ : 0;
                o.kind = K_MULL, o.rd = rn /*high*/, o.rn = rd /*low*/, o.rm = rm, o.rs = rs, o.acc = op & 1, o.sgn = op & 2;
                return o;
            }
            return interp(o, false);
        }
        if ((w & 0x0fb00ff0) == 0x01000090) {  // swp
            if (rn == 15 || rd == 15 || rm == 15) return interp(o, false);
            o.kind = K_SWP, o.rd = rd, o.rn = rn, o.rm = rm, o.size = (w >> 22) & 1 ? 1 : 4;
            return o;
        }
        if ((w & 0x0e000090) == 0x00000090 && (w & 0x60)) {
            const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, immf = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
            const u32 sh = (w >> 5) & 3;
            if (rd == 15 || (rn == 15 && (!pre || wb)) || (!immf && rm == 15)) return interp(o, load && rd == 15);
            if (!load && sh != 1) {  // ldrd, strd
                if (!arm9) return interp(o, false);
                if ((!pre || wb) && (rn & 14) == (rd & 14)) return interp(o, false);
                o.kind = K_DUAL, o.load = sh == 2, o.pre = pre, o.up = up, o.rn = rn, o.rd = rd & 14, o.wb = !pre || wb;
                if (immf) o.imm = true, o.immv = ((w >> 4) & 0xf0) | (w & 15);
                else o.rm = rm;
                return o;
            }
            o.kind = K_MEM, o.load = load, o.pre = pre, o.up = up, o.rn = rn, o.rd = rd;
            o.size = load && sh == 2 ? 1 : 2, o.sx = load && sh >= 2;
            if (immf) o.imm = true, o.immv = ((w >> 4) & 0xf0) | (w & 15);
            else o.rm = rm;
            o.wb = (!pre || wb) && !(load && rn == rd);
            return o;
        }
        if (arm9 && ((w & 0x0f900ff0) == 0x01000050 || (w & 0x0f900090) == 0x01000080)) {
            const u32 rs = (w >> 8) & 15;
            const bool sat = (w & 0x0f900ff0) == 0x01000050;
            if (rn == 15 || rd == 15 || rm == 15 || (!sat && rs == 15)) return interp(o, false);
            o.op = (w >> 21) & 3, o.rm = rm, o.rs = rs;
            if (sat) o.kind = K_QADD, o.rd = rd, o.rn = rn;
            else o.kind = K_SMUL, o.rd = rn, o.rn = rd, o.immv = (w >> 5) & 3;  // (the halves: bit 0 rm's, bit 1 rs's)
            return o;
        }
        if ((w & 0x0fbf0fff) == 0x010f0000) {  // mrs
            if (rd == 15) return interp(o, false);
            o.kind = K_MRS, o.rd = rd, o.op = (w >> 22) & 1, o.fl_r = o.op ? 0 : 15;
            return o;
        }
        if ((w & 0x0fb0fff0) == 0x0120f000) {  // msr
            if (rm == 15) return interp(o, false);
            o.kind = K_MSR, o.rm = rm, o.op = ((w >> 16) & 15) | ((w >> 18) & 16);
            return o;
        }
        break;
    case 1:
        if ((w & 0x0fb0f000) == 0x0320f000) {
            const u32 rot = ((w >> 8) & 15) * 2, b = w & 0xff;
            o.kind = K_MSR, o.imm = true, o.immv = rot ? (b >> rot) | (b << (32 - rot)) : b, o.op = ((w >> 16) & 15) | ((w >> 18) & 16);
            return o;
        }
        break;
    case 2:
    case 3: {
        const bool reg = (w >> 25) & 1, pre = (w >> 24) & 1, up = (w >> 23) & 1, byte = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
        const bool to_pc = load && rd == 15;
        if (reg && (w & 0x10)) return interp(o, false);
        const u32 sh = (w >> 5) & 3, amt = (w >> 7) & 31;
        if (reg && (rm == 15 || (sh == 3 && amt == 0))) return interp(o, to_pc);
        if ((rn == 15 && (!pre || wb)) || (to_pc && byte)) return interp(o, to_pc);
        o.kind = K_MEM, o.load = load, o.pre = pre, o.up = up, o.rn = rn, o.rd = rd, o.size = byte ? 1 : 4;
        if (reg) o.rm = rm, o.sh = sh, o.amt = amt;
        else o.imm = true, o.immv = w & 0xfff;
        o.wb = (!pre || wb) && !(load && rn == rd);
        if (to_pc) o.ends = true, o.interwork = arm9;
        return o;
    }
    case 4: {
        const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, sbit = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
        const u32 list = w & 0xffff;
        const bool to_pc = load && (list & 0x8000), base_in = (list >> rn) & 1;
        if (list && sbit && !to_pc && rn != 15 && !(list & 0x8000) && (!wb || rn < 8)) {
            const s32 n = __builtin_popcount(list);
            o.kind = K_MULTI, o.user = true, o.load = load, o.rn = rn, o.list = list;
            o.start_off = (up ? 0 : -4 * n) + (pre == up ? 4 : 0);
            o.wb = wb, o.wb_off = up ? 4 * n : -4 * n;
            if (wb && load && base_in) o.wb = false, o.wb_in = base_back(list, rn, arm9);
            return o;
        }
        if (!list || sbit || rn == 15 || (load && wb && base_in && rn >= 8) || (!load && !arm9 && wb && base_in)) return interp(o, to_pc);
        const s32 n = __builtin_popcount(list);
        o.kind = K_MULTI, o.load = load, o.rn = rn, o.list = list, o.wb = wb;
        o.start_off = (up ? 0 : -4 * n) + (pre == up ? 4 : 0);
        o.wb_off = up ? 4 * n : -4 * n;
        if (wb && load && base_in) o.wb = false, o.wb_in = base_back(list, rn, arm9);
        if (to_pc) o.ends = true, o.interwork = arm9;
        return o;
    }
    case 5:
        o.kind = K_B, o.link = (w >> 24) & 1, o.target = pc8 + ((u32)((s32)(w << 8) >> 6)), o.ends = true;
        return o;
    case 6:
        return o.kind = K_NOP, o;
    default:
        if (w & 0x01000000) return o.kind = K_SWI, o.immv = (w >> 16) & 0xff, o;
        if (w & 0x10) {  // the coprocessor
            const bool load = (w >> 20) & 1, sys = arm9 && ((w >> 8) & 15) == 15;
            const u32 op2 = (w >> 5) & 7;
            // (most writes are to the caches, which aren't here)
            if (load ? rd == 15 : !(sys && ((rn == 1 && rm == 0) || (rn == 9 && rm == 1) || (rn == 7 && rm == 0 && op2 == 4)))) return o.kind = K_NOP, o;
            if (!load && rd == 15) return interp(o, false);
            if (!sys) return o.kind = K_DP, o.op = 13, o.rd = rd, o.imm = true, o.immv = 0, o;
            o.kind = K_CP, o.load = load, o.rd = rd;
            return o;
        }
        return o.kind = K_NOP, o;
    }
    // data processing
    const u32 op = (w >> 21) & 15;
    const bool s = (w >> 20) & 1, immf = (w >> 25) & 1, test = op >= 8 && op <= 11;
    const bool sreg = !immf && (w & 0x10);  // a register's amount: the pc reads 12 ahead there
    if (sreg && (rd == 15 || rn == 15 || rm == 15 || ((w >> 8) & 15) == 15)) return interp(o, rd == 15 && !test);
    if (test && !s) return interp(o, false);
    if (rd == 15 && !test) {
        if (op == 13 && !s && !immf && !(w & 0xff0) && rm != 15) {  // mov pc, rm
            o.kind = K_BX, o.rm = rm, o.ends = true;
            return o;
        }
        o.back = s;  // (an exception's return)
        o.ends = true;
    }
    o.kind = K_DP, o.op = op, o.s = s && !o.back, o.rd = rd, o.rn = rn;
    bool carry_out = false;
    if (immf) {
        const u32 rot = ((w >> 8) & 15) * 2;
        u32 b = w & 0xff;
        if (rot) b = (b >> rot) | (b << (32 - rot)), o.imm_carry = b >> 31, carry_out = true;
        o.imm = true, o.immv = b;
    } else if (sreg) {
        o.rm = rm, o.sh = (w >> 5) & 3, o.rs = (w >> 8) & 15, o.sreg = true, carry_out = true;
    } else {
        o.rm = rm, o.sh = (w >> 5) & 3, o.amt = (w >> 7) & 31;
        if (o.sh == 3 && o.amt == 0) o.fl_r = FC;  // rrx
        carry_out = o.sh || o.amt;
    }
    const bool arith = (op >= 2 && op <= 7) || op == 10 || op == 11;
    if (s) o.fl_w = arith ? 15 : (FN | FZ | (carry_out ? FC : 0));
    if (op >= 5 && op <= 7) o.fl_r = FC;
    if (o.ends) o.fl_w = 0;
    return o;
}

Op decode_thumb(u32 h, u32 addr, bool arm9) {
    Op o;
    o.raw = h, o.addr = addr, o.pc_read = addr + 4, o.thumb = o.to_thumb = true;
    const u32 pc4 = addr + 4;
    auto dp = [&](u32 op, bool s, u32 rd, u32 rn) { o.kind = K_DP, o.op = op, o.s = s, o.rd = rd, o.rn = rn; };
    auto flags = [&](bool carry_out) {
        const u32 op = o.op;
        const bool arith = (op >= 2 && op <= 7) || op == 10 || op == 11;
        o.fl_w = arith ? 15 : (FN | FZ | (carry_out ? FC : 0));
        if (op >= 5 && op <= 7) o.fl_r = FC;
    };
    auto mem = [&](bool load, u32 size, bool sx, u32 rd, u32 rn) { o.kind = K_MEM, o.load = load, o.size = size, o.sx = sx, o.rd = rd, o.rn = rn; };
    switch (h >> 11) {
    case 0:
    case 1:
    case 2:
        dp(13, true, h & 7, 0), o.rm = (h >> 3) & 7, o.sh = h >> 11, o.amt = (h >> 6) & 31;
        flags(o.sh || o.amt);
        return o;
    case 3:
        dp((h & 0x200) ? 2 : 4, true, h & 7, (h >> 3) & 7);
        if (h & 0x400) o.imm = true, o.immv = (h >> 6) & 7;
        else o.rm = (h >> 6) & 7;
        flags(false);
        return o;
    case 4: dp(13, true, (h >> 8) & 7, 0), o.imm = true, o.immv = h & 0xff, flags(false); return o;
    case 5: dp(10, true, 0, (h >> 8) & 7), o.imm = true, o.immv = h & 0xff, flags(false); return o;
    case 6: dp(4, true, (h >> 8) & 7, (h >> 8) & 7), o.imm = true, o.immv = h & 0xff, flags(false); return o;
    case 7: dp(2, true, (h >> 8) & 7, (h >> 8) & 7), o.imm = true, o.immv = h & 0xff, flags(false); return o;
    case 8:
        if (!(h & 0x400)) {
            const u32 rd = h & 7, rs = (h >> 3) & 7, op = (h >> 6) & 15;
            static const s8 map[16] = {0, 1, -1, -1, -1, 5, 6, -1, 8, 3, 10, 11, 12, -2, 14, 15};
            if (map[op] == -1) {  // a shift by a register
                dp(13, true, rd, 0), o.rm = rd, o.rs = rs, o.sreg = true, o.sh = op == 7 ? 3 : op - 2;
                flags(true);
                return o;
            }
            if (map[op] == -2) {
                o.kind = K_MUL, o.rd = rd, o.rm = rd, o.rs = rs, o.s = true, o.fl_w = FN | FZ;
                return o;
            }
            dp(map[op], true, rd, rd), o.rm = rs;
            if (op == 9) o.rn = rs, o.imm = true, o.immv = 0;  // neg: 0 - rs
            flags(false);
            return o;
        } else {
            const u32 op = (h >> 8) & 3, rd = (h & 7) | ((h >> 4) & 8), rs = (h >> 3) & 15;
            switch (op) {
            case 0:
                dp(4, false, rd, rd), o.rm = rs, o.ends = rd == 15;
                return o;
            case 1:
                dp(10, true, 0, rd), o.rm = rs, flags(false);
                return o;
            case 2:
                if (rd == 15) {
                    if (rs == 15) return interp(o, true);
                    o.kind = K_BX, o.rm = rs, o.ends = true;
                    return o;
                }
                dp(13, false, rd, 0), o.rm = rs;
                return o;
            default:
                if ((h & 0x80) && !arm9) return interp(o, false);
                if (rs == 15) {
                    if (h & 0x80) return interp(o, true);
                    o.kind = K_B, o.target = pc4 & ~3u, o.to_thumb = false, o.ends = true;  // bx pc
                    return o;
                }
                o.kind = K_BX, o.rm = rs, o.interwork = true, o.link = (h & 0x80) != 0, o.ends = true;
                return o;
            }
        }
    case 9: mem(true, 4, false, (h >> 8) & 7, 0), o.base_const = true, o.target = (pc4 & ~2u) + (h & 0xff) * 4; return o;
    case 10:
    case 11: {
        static const u8 size[8] = {4, 2, 1, 1, 4, 2, 1, 2};
        const u32 k = (h >> 9) & 7;
        mem(k >= 3, size[k], k == 3 || k == 7, h & 7, (h >> 3) & 7), o.rm = (h >> 6) & 7;
        return o;
    }
    case 12: case 13: mem(h & 0x800, 4, false, h & 7, (h >> 3) & 7), o.imm = true, o.immv = ((h >> 6) & 31) * 4; return o;
    case 14: case 15: mem(h & 0x800, 1, false, h & 7, (h >> 3) & 7), o.imm = true, o.immv = (h >> 6) & 31; return o;
    case 16: case 17: mem(h & 0x800, 2, false, h & 7, (h >> 3) & 7), o.imm = true, o.immv = ((h >> 6) & 31) * 2; return o;
    case 18: case 19: mem(h & 0x800, 4, false, (h >> 8) & 7, 13), o.imm = true, o.immv = (h & 0xff) * 4; return o;
    case 20: dp(13, false, (h >> 8) & 7, 0), o.imm = true, o.immv = (pc4 & ~2u) + (h & 0xff) * 4; return o;
    case 21: dp(4, false, (h >> 8) & 7, 13), o.imm = true, o.immv = (h & 0xff) * 4; return o;
    case 22:
    case 23:
        if ((h & 0xff00) == 0xb000) {
            dp((h & 0x80) ? 2 : 4, false, 13, 13), o.imm = true, o.immv = (h & 0x7f) * 4;
            return o;
        }
        if ((h & 0xf600) == 0xb400) {
            const bool load = h & 0x800, extra = (h >> 8) & 1;
            const u32 list = (h & 0xff) | (extra ? (load ? 0x8000u : 0x4000u) : 0);
            if (!list) return interp(o, false);
            const s32 n = __builtin_popcount(list);
            o.kind = K_MULTI, o.load = load, o.rn = 13, o.list = list, o.wb = true;
            o.start_off = load ? 0 : -4 * n, o.wb_off = load ? 4 * n : -4 * n;
            if (load && extra) o.ends = true, o.interwork = arm9;
            return o;
        }
        if ((h & 0xff00) == 0xbe00) return o.kind = K_NOP, o;
        return interp(o, false);
    case 24:
    case 25: {
        const u32 rb = (h >> 8) & 7, list = h & 0xff;
        const bool load = h & 0x800;
        if (!list || (!load && !arm9 && (list & ((1u << rb) - 1)) && (list >> rb & 1))) return interp(o, false);
        o.kind = K_MULTI, o.load = load, o.rn = rb, o.list = list, o.wb = true, o.wb_off = 4 * __builtin_popcount(list);
        if (load && (list >> rb & 1)) o.wb = false, o.wb_in = base_back(list, rb, arm9);
        return o;
    }
    case 26:
    case 27: {
        const u32 cond = (h >> 8) & 15;
        if (cond == 15) return o.kind = K_SWI, o.immv = h & 0xff, o;
        if (cond == 14) return interp(o, false);
        o.kind = K_B, o.cond = cond, o.target = pc4 + ((u32)(s32)(s8)(h & 0xff) << 1), o.ends = true;
        return o;
    }
    case 28: o.kind = K_B, o.target = pc4 + ((u32)((s32)(h << 21) >> 20)), o.ends = true; return o;
    case 30:  // bl's first half: the link register holds part of the address
        dp(13, false, 14, 0), o.imm = true, o.immv = pc4 + ((u32)((s32)(h << 21) >> 9)), o.prefix = true;
        return o;
    default:  // 29 (blx), 31 (bl): the second half. With the first one before it in the block, a branch (see build)
        if (!(h & 0x1000) && !arm9) return interp(o, true);
        o.kind = K_BL2, o.immv = (h & 0x7ff) << 1, o.to_thumb = (h & 0x1000) != 0, o.ends = true;
        return o;
    }
}

// ---------------------------------------------------------------- the state
struct Block {
    u32 key, n;
    void *code;
    const u8 *page;
    u32 lo, hi;  // the bytes of its page it was made from
    Cpu *cpu;
    std::vector<u32> in;  // the exits (slots) that come here
    std::vector<u8> was;  // ended by a write: the bytes it was made from (kill)
};
struct Page {
    std::vector<Block *> blocks;
    u8 count[2048];  // by halfword: the blocks made from it
};
struct JtEntry {
    u32 key, pad;
    void *code;
};
struct CpuJit {
    std::unordered_map<u32, Block *> map;
    std::unordered_map<u32, std::vector<Block *>> ended;  // those a write ended, by key: they are good again if their bytes come back
    u32 nslots = 0;
};
constexpr u32 k_slots = 1u << 18, k_jt = 1u << 16, k_max_ops = 32;
constexpr size_t k_code_size = 24u << 20;
enum { S_EXIT, S_MISS, S_STOP, S_IDLE, S_DYN, S_ARM, S_THUMB, S_FULL, S_CALL, S_COUNT };

struct State {
    u8 *rw = nullptr, *rx = nullptr;
    size_t used = 0, base = 0;
    // How code gets there. 0: written through rw while rx runs (the Switch's code memory). 1: rx unmapped while rw is written (its older
    // way). 2: rw is a copy, and what is written is sent to kaiHEN's loader service, which writes it under rx (the Switch 2)
    int mode = 0;
    std::unordered_map<const u8 *, Page> pages;
    std::vector<std::unique_ptr<Block>> all;
    CpuJit cj[2];
    u8 *stub[S_COUNT] = {};
    void (*enter)(Cpu *, void *) = nullptr;
    bool vram_code = false;  // blocks made from video memory, which is mapped elsewhere often
    bool flushed = false, check = false, nochain = false;
    u64 n_blocks = 0, n_flush = 0, n_kill = 0, n_again = 0, n_data_writes = 0, n_enter = 0, n_interp[2] = {}, n_fallback = 0, n_calls = 0, n_bad = 0, n_checked = 0;
    u64 hist[2][256] = {};
    Ds *d = nullptr;
};
State *g;

#define OFF(f) ((u32)offsetof(Cpu, f))

// ---------------------------------------------------------------- memory for code
bool code_alloc(State &s) {
#ifdef __SWITCH__
    static Jit jit;
    const Result rc = jitCreate(&jit, k_code_size);
    if (R_FAILED(rc)) {
        log("[jit] no memory for code here (jitCreate: %08x): the interpreter runs the game\n", (unsigned)rc);
        return false;
    }
#ifdef __SWITCH2__
    s.mode = 2;
#else
    s.mode = jit.type == JitType_CodeMemory ? 0 : 1;
#endif
    s.rw = (u8 *)jitGetRwAddr(&jit), s.rx = (u8 *)jitGetRxAddr(&jit);
    const Result rc2 = jitTransitionToExecutable(&jit);
    log("[jit] code memory: %u MB, type %d, executable %08x\n", (unsigned)(k_code_size >> 20), (int)jit.type, (unsigned)rc2);
    if (R_FAILED(rc2)) return false;
    static Jit *keep = &jit;
    (void)keep;
    s.d->c9.jc.host = &jit;
    return true;
#elif defined(_WIN32)
    s.rw = s.rx = (u8 *)VirtualAlloc(nullptr, k_code_size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    return s.rx != nullptr;
#else
    void *p = mmap(nullptr, k_code_size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
    s.rw = s.rx = (u8 *)p;
    return true;
#endif
}
void code_begin(State &s) {
#ifdef __SWITCH__
    if (s.mode == 1) jitTransitionToWritable((Jit *)s.d->c9.jc.host);
#endif
}
void code_end(State &s, size_t at, size_t n) {
#ifdef __SWITCH__
    if (s.mode == 1) {  // (libnx flushes no cache on this path)
        armDCacheFlush(s.rw + at, n);
        jitTransitionToExecutable((Jit *)s.d->c9.jc.host);
        armICacheInvalidate(s.rx + at, n);
        return;
    }
#ifdef __SWITCH2__
    const KaihenJitRange r = {at, n};
    const Result rc = kaihenJitPublishRanges((Jit *)s.d->c9.jc.host, &r, 1);  // (and this thread's instruction cache)
    static int told;
    if (R_FAILED(rc) && told++ < 4) log("[jit] kaiHEN didn't take the code: %08x\n", (unsigned)rc);
    return;
#endif
    armDCacheFlush(s.rw + at, n);
    armICacheInvalidate(s.rx + at, n);
#else
    __builtin___clear_cache((char *)s.rx + at, (char *)s.rx + at + n);
#endif
}

// ---------------------------------------------------------------- the emitter
#ifdef __x86_64__
#include "jit_x64.h"
#else
constexpr u32 CPU = 19, PT = 20, BUD = 21, G0 = 22;
struct Em {
    std::vector<u32> w;
    struct StubRef { u32 at, stub; };
    std::vector<StubRef> stubs;
    struct Slow { std::vector<u32> from; std::function<void()> body; };
    std::vector<Slow> slow;
    bool arm9 = true;
    Cpu *c = nullptr;
    std::vector<u32> stop_refs;  // tbnz to the block's own stop veneer

    u32 here() const { return (u32)w.size(); }
    size_t size() const { return w.size() * 4; }
    void begin(u32 cost) { e(A::add_imm(A::SUB, BUD, BUD, cost) | A::X); }
    void e(u32 x) { w.push_back(x); }
    void mov_const(u32 d, u32 v) {
        if (v <= 0xffff) e(A::movz(d, v));
        else if (!(v & 0xffff)) e(A::movz(d, v >> 16, 1));
        else if (~v <= 0xffff) e(A::movn(d, ~v));
        else e(A::movz(d, v & 0xffff)), e(A::movk(d, v >> 16, 1));
    }
    void limm(u32 op, u32 d, u32 n, u32 v) {
        if (A::bitmask(v) == ~0u) abort();
        e(A::logic_imm(op, d, n, v));
    }
    // a branch whose place isn't known yet: the instruction's index, bound later
    u32 bcond(u32 cond) { e(A::BCOND | cond); return here() - 1; }
    u32 cbz(u32 r, bool x = false) { e(A::CBZ | (x ? A::X : 0) | r); return here() - 1; }
    u32 cbnz(u32 r) { e(A::CBNZ | r); return here() - 1; }
    u32 tbnz(u32 r, u32 bit) { e(0x37000000 | (bit >> 5) << 31 | (bit & 31) << 19 | r); return here() - 1; }
    u32 jump() { e(A::B_); return here() - 1; }
    void bind(u32 at, u32 to) {
        const s32 d = (s32)to - (s32)at;
        u32 &x = w[at];
        if ((x & 0x7c000000) == 0x14000000) x |= d & 0x3ffffff;
        else if ((x & 0x7e000000) == 0x36000000) x |= (d & 0x3fff) << 5;
        else x |= (d & 0x7ffff) << 5;
    }
    void bind(u32 at) { bind(at, here()); }
    void to_stub(u32 stub, bool call = false) { stubs.push_back({here(), stub}), e(call ? A::BL : A::B_); }

    // the guest's registers
    u32 rin(const Op &o, u32 r, u32 tmp) {
        if (r < 8) return G0 + r;
        if (r == 15) return mov_const(tmp, o.pc_read), tmp;
        e(A::mem_at(A::LDR, tmp, CPU, r * 4));
        return tmp;
    }
    static u32 rout(u32 r, u32 tmp) { return r < 8 ? G0 + r : tmp; }
    void rdone(u32 r, u32 host) {
        if (r >= 8) e(A::mem_at(A::STR, host, CPU, r * 4));
    }
    void set_reg(u32 r, u32 host) {
        if (r < 8) {
            if (G0 + r != host) e(A::mov(G0 + r, host));
        } else {
            e(A::mem_at(A::STR, host, CPU, r * 4));
        }
    }

    void sync_out(bool regs = true) {
        if (regs) for (u32 i = 0; i < 8; i += 2) e(A::pair(A::STR, G0 + i, G0 + i + 1, CPU, i * 4));
        e(A::mrs_nzcv(9));
        e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
        limm(A::AND, 10, 10, 0x0fffffff);
        e(A::dp(A::ORR, 10, 10, 9));
        e(A::mem_at(A::STR, 10, CPU, OFF(cpsr)));
        e(A::strx(BUD, CPU, OFF(budget)));
        e(A::ldrx(9, CPU, OFF(jc.total)));
        e(A::dp(A::SUB | A::X, 9, 9, BUD));
        e(A::strx(9, CPU, OFF(cycles)));
    }
    void sync_in(bool regs = true) {
        if (regs) for (u32 i = 0; i < 8; i += 2) e(A::pair(A::LDR, G0 + i, G0 + i + 1, CPU, i * 4));
        e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
        limm(A::AND, 10, 10, 0xf0000000);
        e(A::msr_nzcv(10));
        e(A::ldrx(BUD, CPU, OFF(budget)));
        e(A::ldrx(9, CPU, OFF(cycles)));
        e(A::dp(A::ADD | A::X, 9, 9, BUD));
        e(A::strx(9, CPU, OFF(jc.total)));
    }

    // ---- leaving the block
    void set_thumb_bit(bool t) {
        e(A::mem_at(A::LDR, 9, CPU, OFF(cpsr)));
        if (t) limm(A::ORR, 9, 9, 0x20);
        else limm(A::AND, 9, 9, ~0x20u);
        e(A::mem_at(A::STR, 9, CPU, OFF(cpsr)));
    }
    // to a known address (key: bit 0 Thumb): through the slot, which holds the block once it is made
    void exit_static(u32 key, bool idle) {
        CpuJit &cj = g->cj[arm9 ? 0 : 1];
        const u32 slot = cj.nslots++;
        c->jc.slots[slot] = g->stub[S_MISS], c->jc.slot_key[slot] = key;
        mov_const(10, slot);
        if (idle && !g->nochain) return to_stub(S_IDLE);
        if (g->nochain) return to_stub(S_STOP);
        stop_refs.push_back(tbnz(BUD, 63));
        e(A::ldrx(9, CPU, OFF(jc.slots)));
        e(0xF8607800 | 10 << 16 | 9 << 5 | 9);  // ldr x9, [x9, x10, lsl #3]
        e(A::BR | 9 << 5);
    }
    // to the address in w0
    void exit_dyn(const Op &o, bool interwork, bool to_thumb) {
        if (interwork) {
            e(A::mem_at(A::LDR, 9, CPU, OFF(cpsr)));
            e(A::bfi(9, 0, 5, 1));
            e(A::mem_at(A::STR, 9, CPU, OFF(cpsr)));
            limm(A::AND, 10, 0, 1);
            e(A::movz(11, 3));
            e(A::dp(A::SUB, 11, 11, 10, A::LSL, 1));
            e(A::dp(A::BIC, 12, 0, 11));
            e(A::mem_at(A::STR, 12, CPU, OFF(r[15])));
            e(A::dp(A::ORR, 0, 12, 10));
        } else if (to_thumb) {
            limm(A::AND, 12, 0, ~1u);
            e(A::mem_at(A::STR, 12, CPU, OFF(r[15])));
            limm(A::ORR, 0, 12, 1);
        } else {
            limm(A::AND, 0, 0, ~3u);
            e(A::mem_at(A::STR, 0, CPU, OFF(r[15])));
        }
        (void)o;
        to_stub(S_DYN);
    }
    void call_interp(const Op &o) {
        mov_const(0, o.raw);
        mov_const(1, o.addr);
        to_stub(o.thumb ? S_THUMB : S_ARM, true);
    }

    // ---- data processing
    struct Opnd { bool imm; u32 v, reg, sh, amt; };
    // the second operand; the shifter's carry in w12 when asked for (carry: whether it gave one)
    Opnd operand2(const Op &o, bool want_carry, bool &carry) {
        carry = false;
        if (o.imm) {
            if (want_carry && o.imm_carry >= 0) e(A::movz(12, o.imm_carry)), carry = true;
            return {true, o.immv, 0, 0, 0};
        }
        const u32 rm = rin(o, o.rm, 10);
        if (o.sreg) {
            // the amount: the register's low byte. 32 and more shift everything out, which the host's 64-bit shifts do up to 63
            const u32 rs = rin(o, o.rs, 15);
            limm(A::AND, 15, rs, 0xff);
            if (o.sh == 3) {
                e(A::dp(A::RORV, 10, rm, 15));
                if (want_carry) e(A::shift_imm(A::LSR, 12, 10, 31));
            } else {
                e(A::dp(A::ORR, 16, 15, 15, A::LSR, 1));
                e(A::ubfx(16, 16, 6, 1));
                e(A::dp(A::SUB, 16, A::ZR, 16));
                e(A::dp(A::ORR, 17, 15, 16));
                limm(A::AND, 17, 17, 63);
                if (o.sh == 0) {
                    e(A::mov(10, rm));
                    e(A::dp(A::LSLV | A::X, 10, 10, 17));
                    if (want_carry) e(A::bfm(0xD3400000, 12, 10, 32, 32));  // ubfx x12, x10, #32, #1
                } else {
                    e(A::lslx(10, rm, 32));
                    e(A::dp((o.sh == 1 ? A::LSRV : A::ASRV) | A::X, 10, 10, 17));
                    if (want_carry) e(A::ubfx(12, 10, 31, 1));
                    e(A::lsrx(10, 10, 32));
                }
            }
            if (want_carry) {
                // (an amount of 0 leaves the carry as it was)
                e(A::dp(A::SUB, 13, A::ZR, 15));
                e(A::dp(A::ORR, 13, 13, 15));
                e(A::shift_imm(A::LSR, 13, 13, 31));
                if (o.sh == 3) e(A::dp(A::AND, 12, 12, 13));
                e(A::mrs_nzcv(16));
                e(A::ubfx(14, 16, 29, 1));
                e(A::dp(A::BIC, 14, 14, 13));
                e(A::dp(A::ORR, 12, 12, 14));
                carry = true;
            }
            return {false, 0, 10, A::LSL, 0};
        }
        if (o.sh == 0 && o.amt == 0) return {false, 0, rm, A::LSL, 0};
        if (o.sh == 3 && o.amt == 0) {  // rrx
            e(A::mrs_nzcv(16));
            e(A::ubfx(16, 16, 29, 1));
            if (want_carry) e(A::ubfx(12, rm, 0, 1)), carry = true;
            e(A::extr(10, 16, rm, 1));
            return {false, 0, 10, A::LSL, 0};
        }
        const u32 amt = o.amt ? o.amt : 32;
        if (want_carry) {
            e(o.sh == 0 ? A::ubfx(12, rm, 32 - amt, 1) : A::ubfx(12, rm, amt - 1, 1));
            carry = true;
        }
        if (amt == 32) {
            if (o.sh == 1) return {true, 0, 0, 0, 0};
            return {false, 0, rm, A::ASR, 31};
        }
        return {false, 0, rm, o.sh, amt};
    }
    u32 plain(Opnd &b, u32 tmp) {  // in a register, unshifted
        if (b.imm) {
            if (b.v == 0) return A::ZR;
            return mov_const(tmp, b.v), tmp;
        }
        if (b.amt == 0) return b.reg;
        e(A::shift_imm(b.sh, tmp, b.reg, b.amt));
        return tmp;
    }
    // N and Z from a result, C from w12 if given, the rest kept
    void flags_nz(u32 res, bool carry, bool wide = false) {
        e(A::mrs_nzcv(16));
        e(A::dp(A::ANDS | (wide ? A::X : 0), A::ZR, res, res));
        e(A::mrs_nzcv(17));
        limm(A::AND, 16, 16, carry ? 0x10000000 : 0x30000000);
        if (carry) e(A::dp(A::ORR, 16, 16, 12, A::LSL, 29));
        e(A::dp(A::ORR, 16, 16, 17));
        e(A::msr_nzcv(16));
    }
    void emit_dp(const Op &o) {
        const u32 op = o.op;
        const bool test = op >= 8 && op <= 11, arith = (op >= 2 && op <= 7) || op == 10 || op == 11;
        const bool sf = o.s && o.fl_need;
        if (test && !sf) return;
        if (arith) {
            bool unused;
            Opnd b = operand2(o, false, unused);
            const u32 a = rin(o, o.rn, 9);
            const u32 d = test ? (u32)A::ZR : rout(o.rd, 11);
            switch (op) {
            case 2: case 4: case 10: case 11: {
                const bool sub = op == 2 || op == 10;
                const u32 hop = sub ? (sf ? A::SUBS : A::SUB) : (sf ? A::ADDS : A::ADD);
                if (b.imm && A::add_imm_ok(b.v) && !(d == A::ZR && !sf)) e(A::add_imm(hop, d, a, b.v));
                else if (b.imm) e(A::dp(hop, d, a, plain(b, 10)));
                else if (b.sh == A::ROR && b.amt) e(A::dp(hop, d, a, plain(b, 10)));
                else e(A::dp(hop, d, a, b.reg, b.sh, b.amt));
                break;
            }
            case 3: e(A::dp(sf ? A::SUBS : A::SUB, d, plain(b, 10), a)); break;
            case 5: e(A::dp(sf ? A::ADCS : A::ADC, d, a, plain(b, 10))); break;
            case 6: e(A::dp(sf ? A::SBCS : A::SBC, d, a, plain(b, 10))); break;
            default: e(A::dp(sf ? A::SBCS : A::SBC, d, plain(b, 10), a)); break;
            }
            if (!test) rdone(o.rd, d);
            return;
        }
        bool carry = false;
        Opnd b = operand2(o, sf && (o.fl_need & FC), carry);
        const u32 d = test ? 11u : rout(o.rd, 11);
        if (op == 13 || op == 15) {
            if (b.imm) mov_const(d, op == 13 ? b.v : ~b.v);
            else e(A::dp(op == 13 ? A::ORR : A::ORN, d, A::ZR, b.reg, b.sh, b.amt));
        } else {
            const u32 a = rin(o, o.rn, 9);
            const u32 hop = op == 0 || op == 8 ? A::AND : op == 1 || op == 9 ? A::EOR : op == 12 ? A::ORR : A::BIC;
            if (b.imm) {
                const u32 v = op == 14 ? ~b.v : b.v, iop = op == 14 ? (u32)A::AND : hop;
                if (A::bitmask(v) != ~0u) e(A::logic_imm(iop, d, a, v));
                else mov_const(10, v), e(A::dp(iop, d, a, 10));
            } else {
                e(A::dp(hop, d, a, b.reg, b.sh, b.amt));
            }
        }
        if (sf) flags_nz(d, carry);
        if (!test) rdone(o.rd, d);
    }
    void emit_mul(const Op &o) {
        const u32 m = rin(o, o.rm, 9), s = rin(o, o.rs, 10);
        const u32 a = o.acc ? rin(o, o.rn, 12) : (u32)A::ZR;
        const u32 d = rout(o.rd, 11);
        e(A::madd(d, m, s, a));
        if (o.s && o.fl_need) flags_nz(d, false);
        rdone(o.rd, d);
    }
    void emit_mull(const Op &o) {  // rd high, rn low
        const u32 m = rin(o, o.rm, 9), s = rin(o, o.rs, 10);
        u32 a = A::ZR;
        if (o.acc) {
            const u32 lo = rin(o, o.rn, 12), hi = rin(o, o.rd, 13);
            e(A::mov(14, lo));  // (zero above)
            e(A::dp(A::ORR | A::X, 14, 14, hi, A::LSL, 32));
            a = 14;
        }
        e(A::mull(o.sgn, 0, m, s, a));
        if (o.s && o.fl_need) flags_nz(0, false, true);
        e(A::lsrx(1, 0, 32));
        set_reg(o.rn, 0);
        set_reg(o.rd, 1);
    }

    // ---- memory
    // the page of the address in `ea` into x10 (the slow path if there is none), its offset there into w11
    void page_of(u32 ea, bool write, u32 mask, Slow &sl) {
        u32 table = PT;
        if (write) e(A::ldrx(16, CPU, OFF(jc.ptw))), table = 16;
        e(A::shift_imm(A::LSR, 10, ea, 12));
        e(0xF8607800 | 10 << 16 | table << 5 | 10);  // ldr x10, [table, x10, lsl #3]
        sl.from.push_back(cbz(10, true));
        limm(A::AND, 11, ea, mask);
    }
    // ---- calls: w1 to w3 the arguments, w0 what they give. The guest's registers below r8 stay in the host's, the rest of the state
    // (flags and time too) is in its place meanwhile
    void call(u32 fn) {
        e(A::ldrx(16, CPU, OFF(jc.fn) + 8 * fn));
        to_stub(S_CALL, true);
    }
    // after a call that says whether to leave (an interrupt, a wait, the code dropped): on at the next instruction
    void leave_if(const Op &o) {
        const u32 on = cbz(0);
        mov_const(9, o.addr + (o.thumb ? 2 : 4));
        e(A::mem_at(A::STR, 9, CPU, OFF(r[15])));
        to_stub(S_EXIT);
        bind(on);
    }
    void back_to(u32 at) { bind(jump(), at); }
    struct Where { u32 ea, addr; };  // the address used, and the one a writeback leaves
    Where address(const Op &o) {
        if (o.base_const) return mov_const(9, o.target), Where{9, 9};
        const u32 base = rin(o, o.rn, 13);
        u32 addr = base;
        if (o.imm) {
            if (o.immv) e(A::add_imm(o.up ? A::ADD : A::SUB, 14, base, o.immv)), addr = 14;
        } else {
            const u32 rm = rin(o, o.rm, 10);
            const u32 amt = o.amt ? o.amt : (o.sh == 1 || o.sh == 2 ? 32u : 0u);
            const u32 hop = o.up ? A::ADD : A::SUB;
            if (amt == 32 && o.sh == 1) {
                // (lsr #32: nothing added)
            } else if (o.sh == 3 && amt) {
                e(A::shift_imm(A::ROR, 15, rm, amt)), e(A::dp(hop, 14, base, 15)), addr = 14;
            } else {
                e(A::dp(hop, 14, base, rm, o.sh, amt == 32 ? 31 : amt)), addr = 14;
            }
        }
        return {o.pre ? addr : base, addr};
    }
    void emit_mem(const Op &o) {
        Slow sl;
        const Where at = address(o);
        const u32 ea = at.ea, addr = at.addr;
        const u32 mask = o.size == 4 ? 0xffc : o.size == 2 ? 0xffe : 0xfff;
        if (o.load) {
            if (o.size == 4 && !o.base_const) sl.from.push_back(tbnz(ea, 0)), sl.from.push_back(tbnz(ea, 1));  // (read rotated)
            if (o.size == 2 && !arm9) sl.from.push_back(tbnz(ea, 0));
            page_of(ea, false, mask, sl);
            const u32 d = o.wb || o.rd == 15 ? 0u : rout(o.rd, 0);
            const u32 mop = o.size == 4 ? A::LDR : o.size == 2 ? (o.sx ? A::LDRSH : A::LDRH) : (o.sx ? A::LDRSB : A::LDRB);
            e(A::mem_x(mop, d, 10, 11));
            if (o.wb) set_reg(o.rn, addr);
            const u32 to_pc = here();
            if (o.rd == 15) exit_dyn(o, o.interwork, false);
            else set_reg(o.rd, d);
            const u32 back = here();
            sl.body = [=, this] {
                if (ea != 1) e(A::mov(1, ea));
                if (o.wb) set_reg(o.rn, addr);
                call(o.size == 4 ? F_LD32 : o.size == 2 ? (o.sx ? F_LDS16 : F_LD16) : (o.sx ? F_LDS8 : F_LD8));
                if (o.rd == 15) return back_to(to_pc);
                set_reg(o.rd, 0);
                back_to(back);
            };
        } else {
            u32 v;
            if (o.rd == 15) mov_const(0, o.pc_read + 4), v = 0;
            else v = rin(o, o.rd, 0);
            page_of(ea, true, mask, sl);
            e(A::mem_x(o.size == 4 ? A::STR : o.size == 2 ? A::STRH : A::STRB, v, 10, 11));
            if (o.wb) set_reg(o.rn, addr);
            const u32 back = here();
            sl.body = [=, this] {
                e(A::mov(2, v));
                e(A::mov(1, ea));
                if (o.wb) set_reg(o.rn, addr);
                call(o.size == 4 ? F_ST32 : o.size == 2 ? F_ST16 : F_ST8);
                leave_if(o);
                back_to(back);
            };
        }
        slow.push_back(std::move(sl));
    }
    void buffer(u32 d) { e(A::add_imm(A::ADD | A::X, d, CPU, OFF(jc.buf))); }
    void store_list(const Op &o) {  // to [x10]
        u32 at = 0;
        for (u32 i = 0; i < 16; i++) {
            if (!(o.list >> i & 1)) continue;
            if (i < 8) e(A::mem_at(A::STR, G0 + i, 10, at));
            else if (i == 15) mov_const(14, o.addr + 12), e(A::mem_at(A::STR, 14, 10, at));
            else e(A::mem_at(A::LDR, 14, CPU, i * 4)), e(A::mem_at(A::STR, 14, 10, at));
            at += 4;
        }
    }
    void list_base(const Op &o) {  // the writeback: the base still in its register, or in w13
        if (!o.wb || (o.load && (o.list >> o.rn & 1))) return;
        const u32 hop = o.wb_off > 0 ? A::ADD : A::SUB;
        if (o.rn < 8) e(A::add_imm(hop, G0 + o.rn, G0 + o.rn, (u32)abs(o.wb_off)));
        else e(A::add_imm(hop, 13, 13, (u32)abs(o.wb_off))), e(A::mem_at(A::STR, 13, CPU, o.rn * 4));
    }
    void emit_user_multi(const Op &o) {  // by way of the buffer: r8 on from where that mode keeps them
        const u32 base = rin(o, o.rn, 13);
        if (o.start_off) e(A::add_imm(o.start_off > 0 ? A::ADD : A::SUB, 1, base, (u32)abs(o.start_off)));
        else e(A::mov(1, base));
        // (a base among what it stores: the ARM7 stores the new one, unless it's the first)
        const bool early = o.wb && (o.load || (!arm9 && (o.list & ((1u << o.rn) - 1))));
        if (early) list_base(o);
        if (!o.load) {
            Op low = o;
            low.list = o.list & 0xff;
            if (low.list) buffer(10), store_list(low);
            if (o.wb && !early) list_base(o);
            mov_const(2, o.list);
            call(F_STMU);
            return leave_if(o);
        }
        if (o.wb_in) e(A::add_imm(o.wb_off > 0 ? A::ADD : A::SUB, 9, base, (u32)abs(o.wb_off))), e(A::mem_at(A::STR, 9, CPU, OFF(jc.buf) + 60));
        mov_const(2, o.list);
        call(F_LDMU);
        u32 at = OFF(jc.buf);
        for (u32 i = 0; i < 8; i++)
            if (o.list >> i & 1) e(A::mem_at(A::LDR, G0 + i, CPU, at)), at += 4;
        if (o.wb_in) e(A::mem_at(A::LDR, G0 + o.rn, CPU, OFF(jc.buf) + 60));
    }
    void emit_multi(const Op &o) {
        if (o.user) return emit_user_multi(o);
        Slow sl;
        const u32 n = __builtin_popcount(o.list);
        const u32 base = rin(o, o.rn, 13);
        u32 ea = base;
        if (o.start_off) e(A::add_imm(o.start_off > 0 ? A::ADD : A::SUB, 9, base, (u32)abs(o.start_off))), ea = 9;
        page_of(ea, !o.load, 0xffc, sl);
        e(A::add_imm(A::ADD, 12, 11, 4 * n - 1));
        sl.from.push_back(tbnz(12, 12));  // (over the page's end)
        e(A::dp(A::ADD | A::X, 10, 10, 11));
        const u32 body = here();
        if (o.load) {
            if (o.wb_in) e(A::add_imm(o.wb_off > 0 ? A::ADD : A::SUB, 15, base, (u32)abs(o.wb_off)));
            u32 at = 0;
            for (u32 i = 0; i < 16; i++) {
                if (!(o.list >> i & 1)) continue;
                if (i < 8) e(A::mem_at(A::LDR, G0 + i, 10, at));
                else if (i == 15) e(A::mem_at(A::LDR, 0, 10, at));
                else e(A::mem_at(A::LDR, 14, 10, at)), e(A::mem_at(A::STR, 14, CPU, i * 4));
                at += 4;
            }
            if (o.wb_in) e(A::mov(G0 + o.rn, 15));
        } else {
            store_list(o);
        }
        list_base(o);
        if (o.load && (o.list & 0x8000)) exit_dyn(o, o.interwork, o.thumb);
        const u32 back = here();
        sl.body = [=, this] {
            e(A::mov(1, ea));
            e(A::movz(2, n));
            if (o.load) {
                call(F_LDM);
                if (o.rn >= 8) e(A::mem_at(A::LDR, 13, CPU, o.rn * 4));
                buffer(10);
                back_to(body);
            } else {
                buffer(10);
                store_list(o);
                list_base(o);
                call(F_STM);
                leave_if(o);
                back_to(back);
            }
        };
        slow.push_back(std::move(sl));
    }
    void emit_dual(const Op &o) {
        const Where at = address(o);
        e(A::mov(1, at.ea));
        e(A::movz(2, 2));
        if (!o.load)
            for (u32 i = 0; i < 2; i++) e(A::mem_at(A::STR, rin(o, o.rd + i, 0), CPU, OFF(jc.buf) + 4 * i));
        if (o.wb) set_reg(o.rn, at.addr);
        call(o.load ? F_LDM : F_STM);
        if (!o.load) return leave_if(o);
        for (u32 i = 0; i < 2; i++) e(A::mem_at(A::LDR, 0, CPU, OFF(jc.buf) + 4 * i)), set_reg(o.rd + i, 0);
    }
    void emit_msr(const Op &o) {
        u32 v = 1;
        if (o.imm) mov_const(1, o.immv);
        else v = rin(o, o.rm, 1);
        Slow sl;
        const u32 fields = o.op;
        if (fields == 1) {  // the mode kept, and no interrupt let in or none waiting: nothing else happens
            e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
            e(A::dp(A::EOR, 11, 10, v));
            limm(A::AND, 12, 11, 0x3f);
            sl.from.push_back(cbnz(12));
            const u32 off = tbnz(v, 7);
            e(A::mem_at(A::LDR, 12, CPU, OFF(ie)));
            e(A::mem_at(A::LDR, 13, CPU, OFF(iflags)));
            e(A::dp(A::AND, 12, 12, 13));
            sl.from.push_back(cbnz(12));
            bind(off);
            e(A::bfi(10, v, 0, 8));
            e(A::mem_at(A::STR, 10, CPU, OFF(cpsr)));
        } else {
            sl.from.push_back(jump());
        }
        const u32 back = here();
        sl.body = [=, this] {
            if (v != 1) e(A::mov(1, v));
            e(A::movz(2, fields));
            call(F_MSR);
            leave_if(o);
            back_to(back);
        };
        slow.push_back(std::move(sl));
    }

    // ---- the ARMv5E's multiplies and saturating sums
    void set_q() {
        e(A::mem_at(A::LDR, 12, CPU, OFF(cpsr)));
        limm(A::ORR, 12, 12, 0x08000000);
        e(A::mem_at(A::STR, 12, CPU, OFF(cpsr)));
    }
    u32 fits(u32 r) {  // a branch taken when the 64 bits are a 32-bit number
        e(A::sxtw(12, r));
        e(A::dp(A::EOR | A::X, 12, 12, r));
        return cbz(12, true);
    }
    void emit_smul(const Op &o) {
        auto half = [&](u32 d, u32 r, bool top) { e(top ? A::shift_imm(A::ASR, d, r, 16) : A::sxth(d, r)); };
        const bool x = o.immv & 1, y = o.immv & 2;
        half(10, rin(o, o.rs, 10), y);
        if (o.op == 1) {
            e(A::mull(true, 9, rin(o, o.rm, 9), 10));
            e(A::asrx(9, 9, 16));
            if (x) return set_reg(o.rd, 9);
        } else {
            half(9, rin(o, o.rm, 9), x);
            e(A::madd(9, 9, 10, A::ZR));
            if (o.op == 3) return set_reg(o.rd, 9);
            e(A::sxtw(9, 9));
        }
        if (o.op == 2) {
            const u32 lo = rin(o, o.rn, 12), hi = rin(o, o.rd, 13);
            e(A::mov(14, lo));
            e(A::dp(A::ORR | A::X, 14, 14, hi, A::LSL, 32));
            e(A::dp(A::ADD | A::X, 0, 14, 9));
            e(A::lsrx(1, 0, 32));
            set_reg(o.rn, 0);
            set_reg(o.rd, 1);
            return;
        }
        e(A::sxtw(12, rin(o, o.rn, 12)));
        e(A::dp(A::ADD | A::X, 11, 9, 12));
        const u32 ok = fits(11);
        set_q();
        bind(ok);
        set_reg(o.rd, 11);
    }
    void saturate(u32 r) {
        const u32 ok = fits(r);
        e(A::asrx(r, r, 63));
        limm(A::EOR, r, r, 0x7fffffff);
        set_q();
        bind(ok);
    }
    void emit_qadd(const Op &o) {
        e(A::sxtw(9, rin(o, o.rm, 9)));
        e(A::sxtw(10, rin(o, o.rn, 10)));
        if (o.op & 2) {
            e(A::dp(A::ADD | A::X, 10, 10, 10));
            saturate(10);
            e(A::sxtw(10, 10));
        }
        e(A::dp((o.op & 1 ? A::SUB : A::ADD) | A::X, 11, 9, 10));
        saturate(11);
        set_reg(o.rd, 11);
    }

    void emit_op(const Op &o, bool idle) {
        u32 skip = ~0u;
        if (o.cond != 14) skip = bcond(o.cond ^ 1);
        switch (o.kind) {
        case K_NOP: break;
        case K_DP:
            emit_dp(o);
            if (o.back) {
                e(A::mov(1, 11));
                call(F_RETURN);
                to_stub(S_DYN);
                break;
            }
            if (o.ends) e(A::mov(0, 11)), exit_dyn(o, false, o.thumb);  // (a sum to the pc: a table of jumps)
            break;
        case K_MUL: emit_mul(o); break;
        case K_MULL: emit_mull(o); break;
        case K_CLZ: {
            const u32 d = rout(o.rd, 11);
            e(A::rr(A::CLZ, d, rin(o, o.rm, 9)));
            rdone(o.rd, d);
            break;
        }
        case K_MRS: {
            const u32 d = rout(o.rd, 11);
            if (o.op) {
                e(A::mem_at(A::LDR, d, CPU, OFF(spsr)));
                rdone(o.rd, d);
                break;
            }
            e(A::mrs_nzcv(9));
            e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
            limm(A::AND, 10, 10, 0x0fffffff);
            e(A::dp(A::ORR, d, 10, 9));
            rdone(o.rd, d);
            break;
        }
        case K_MEM: emit_mem(o); break;
        case K_MULTI: emit_multi(o); break;
        case K_DUAL: emit_dual(o); break;
        case K_MSR: emit_msr(o); break;
        case K_SMUL: emit_smul(o); break;
        case K_QADD: emit_qadd(o); break;
        case K_CP:
            if (!o.load) e(A::mov(2, rin(o, o.rd, 2)));
            mov_const(1, o.raw);
            call(o.load ? F_CP : F_CPW);
            if (o.load) set_reg(o.rd, 0);
            else leave_if(o);
            break;
        case K_SWP: {
            const u32 v = rin(o, o.rm, 2), a = rin(o, o.rn, 1);
            if (v != 2) e(A::mov(2, v));
            if (a != 1) e(A::mov(1, a));
            e(A::movz(3, o.size));
            call(F_SWP);
            set_reg(o.rd, 0);
            break;
        }
        case K_SWI: {  // the BIOS
            mov_const(1, o.immv);
            mov_const(2, o.addr);
            e(A::movz(3, o.thumb ? 2 : 4));
            e(A::ldrx(16, CPU, OFF(jc.fn) + 8 * F_SWI));
            to_stub(S_FULL, true);
            const u32 on = cbz(0);
            to_stub(S_EXIT);
            bind(on);
            break;
        }
        case K_B:
            if (o.link) mov_const(9, o.thumb ? (o.addr + 2) | 1 : o.addr + 4), e(A::mem_at(A::STR, 9, CPU, 14 * 4));
            if (o.to_thumb != o.thumb) set_thumb_bit(o.to_thumb);
            exit_static(o.target | (o.to_thumb ? 1 : 0), idle);
            break;
        case K_BL2:
            e(A::mem_at(A::LDR, 0, CPU, 14 * 4));
            if (o.immv) e(A::add_imm(A::ADD, 0, 0, o.immv));
            mov_const(9, (o.addr + 2) | 1), e(A::mem_at(A::STR, 9, CPU, 14 * 4));
            if (!o.to_thumb) set_thumb_bit(false);
            exit_dyn(o, false, o.to_thumb);
            break;
        case K_BX:
            e(A::mov(0, rin(o, o.rm, 0)));
            if (o.link) mov_const(9, o.thumb ? (o.addr + 2) | 1 : o.addr + 4), e(A::mem_at(A::STR, 9, CPU, 14 * 4));
            exit_dyn(o, o.interwork, o.thumb);
            break;
        default:
            call_interp(o);
            if (o.ends) {
                to_stub(S_EXIT);
            } else {
                const u32 on = cbz(0);
                to_stub(S_EXIT);
                bind(on);
            }
            break;
        }
        if (skip != ~0u) bind(skip);
    }
    void finish() {
        // the slow paths: out of the block's way
        for (Slow &sl : slow) {
            for (u32 f : sl.from) bind(f);
            sl.body();
        }
        if (!stop_refs.empty()) {
            for (u32 f : stop_refs) bind(f);
            to_stub(S_STOP);
        }
    }
};

// ---------------------------------------------------------------- the code around the blocks
void place(State &s, Em &em, u8 *at_rw, u8 *at_rx) {
    for (const Em::StubRef &r : em.stubs) {
        const s64 d = (s.stub[r.stub] - (at_rx + 4 * (s64)r.at)) / 4;
        em.w[r.at] |= (u32)d & 0x3ffffff;
    }
    memcpy(at_rw, em.w.data(), em.w.size() * 4);
}

void make_stubs(State &s, Cpu &any) {
    Em m;
    m.c = &any;
    std::vector<std::pair<u32, u32>> local;  // (a branch, the stub it goes to)
    u32 at[S_COUNT];
    auto go = [&](u32 stub) { local.push_back({m.jump(), stub}); };
    // enter(Cpu *, code)
    m.e(0xA9BA7BFD);  // stp x29, x30, [sp, #-96]!
    for (u32 i = 0; i < 5; i++) m.e(A::pair8(false, false, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
    m.e(A::mov(CPU, 0) | A::X);
    m.e(A::ldrx(PT, CPU, OFF(pt)));
    m.e(A::mov(17, 1) | A::X);
    m.sync_in();
    m.e(A::BR | 17 << 5);
    at[S_EXIT] = m.here();
    m.sync_out();
    for (u32 i = 0; i < 5; i++) m.e(A::pair8(false, true, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
    m.e(0xA8C67BFD);  // ldp x29, x30, [sp], #96
    m.e(A::RET);
    at[S_MISS] = m.here();
    m.e(A::mem_at(A::STR, 10, CPU, OFF(jc.link)));
    at[S_STOP] = m.here();
    m.e(A::ldrx(9, CPU, OFF(jc.slot_key)));
    m.e(0xB8607800 | 10 << 16 | 9 << 5 | 9);  // ldr w9, [x9, x10, lsl #2]
    m.limm(A::AND, 9, 9, ~1u);
    m.e(A::mem_at(A::STR, 9, CPU, OFF(r[15])));
    go(S_EXIT);
    at[S_IDLE] = m.here();
    m.e(A::movz(9, 1));
    m.e(A::mem_at(A::STR, 9, CPU, OFF(jc.idle)));
    go(S_STOP);
    at[S_DYN] = m.here();
    if (s.nochain) {
        go(S_EXIT);
    } else {
        local.push_back({m.tbnz(BUD, 63), S_EXIT});
        m.e(A::ldrx(9, CPU, OFF(jc.jt)));
        m.e(A::ubfx(10, 0, 1, 16));
        m.e(A::dp(A::ADD | A::X, 9, 9, 10, A::LSL, 4));
        m.e(A::mem_at(A::LDR, 11, 9, 0));
        m.e(A::dp(A::EOR, 11, 11, 0));
        local.push_back({m.cbnz(11), S_EXIT});
        m.e(A::ldrx(9, 9, 8));
        m.e(A::BR | 9 << 5);
    }
    for (u32 t = 0; t < 2; t++) {
        at[S_ARM + t] = m.here();
        m.e(A::mem_at(A::STR, 1, CPU, OFF(r[15])));
        m.e(0xF81F0FFE);  // str x30, [sp, #-16]!
        m.e(A::mov(1, 0));
        m.sync_out();
        m.e(A::mov(0, CPU) | A::X);
        m.e(A::ldrx(16, CPU, OFF(jc.fn) + 8 * t));
        m.e(0xD63F0000 | 16 << 5);  // blr x16
        m.sync_in();
        m.e(0xF84107FE);  // ldr x30, [sp], #16
        m.e(A::RET);
    }
    for (bool full : {true, false}) {
        at[full ? S_FULL : S_CALL] = m.here();
        m.e(0xF81F0FFE);  // str x30, [sp, #-16]!
        m.sync_out(full);
        m.e(A::mov(0, CPU) | A::X);
        m.e(0xD63F0000 | 16 << 5);  // blr x16
        m.sync_in(full);
        m.e(0xF84107FE);  // ldr x30, [sp], #16
        m.e(A::RET);
    }
    for (auto &l : local) m.bind(l.first, at[l.second]);
    code_begin(s);
    memcpy(s.rw, m.w.data(), m.w.size() * 4);
    for (u32 i = 0; i < S_COUNT; i++) s.stub[i] = s.rx + 4 * at[i];
    s.base = s.used = (m.w.size() * 4 + 63) & ~(size_t)63;
    code_end(s, 0, s.used);
    s.enter = (void (*)(Cpu *, void *))s.rx;
}
#endif

// ---------------------------------------------------------------- the pages code came from
template <class F> void each_view(Ds &d, const u8 *page, F f) {
    for (Cpu *c : {&d.c9, &d.c7}) {
        for (u32 p = 0; p < 0x7000; p++)
            if (c->pt[p] == page) f(*c, p);
        for (u32 p = 0xc000; p < 0xd000 && d.dsi; p++)  // (a DSi's main memory, again)
            if (c->pt[p] == page) f(*c, p);
        for (u32 p = 0xffff0; p < 0x100000; p++)
            if (c->pt[p] == page) f(*c, p);
    }
}
void protect(State &s, const u8 *page) {
    each_view(*s.d, page, [](Cpu &c, u32 p) { c.jc.ptw[p] = nullptr; });
}
void unprotect(State &s, const u8 *page) {
    each_view(*s.d, page, [](Cpu &c, u32 p) { c.jc.ptw[p] = c.pt[p]; });
}

void kill(State &s, Block *b) {
    Cpu &c = *b->cpu;
    s.cj[c.arm9 ? 0 : 1].map.erase(b->key);
    JtEntry &e = ((JtEntry *)c.jc.jt)[(b->key >> 1) & (k_jt - 1)];
    if (e.key == b->key) e.key = ~0u;
    for (u32 slot : b->in) c.jc.slots[slot] = s.stub[S_MISS];
    b->in.clear();
    s.n_kill++;
    // (some games change an instruction of theirs and put it back, dozens of times a frame. What is translated stays where it is until all is
    // dropped, and with the same bytes there again it isn't made again: `again`)
    if (!b->was.empty()) return;
    std::vector<Block *> &v = s.cj[c.arm9 ? 0 : 1].ended[b->key];
    if (v.size() < 8) b->was.assign(b->page + b->lo, b->page + b->hi), v.push_back(b);
}

void flush_all(State &s) {
    for (auto &p : s.pages) unprotect(s, p.first);
    s.pages.clear();
    s.all.clear();
    for (int k = 0; k < 2; k++) {
        Cpu &c = k ? s.d->c7 : s.d->c9;
        s.cj[k].map.clear(), s.cj[k].ended.clear();
        s.cj[k].nslots = 0;
        JtEntry *jt = (JtEntry *)c.jc.jt;
        for (u32 i = 0; i < k_jt; i++) jt[i].key = ~0u;
    }
    s.used = s.base;
    s.flushed = true, s.vram_code = false;
    s.n_flush++;
}

bool exit_needed(Cpu &c) {
    // (checked against the interpreter, which runs the block whole: an interrupt waits for the block's end)
    return c.halted || (!g->check && c.ime && irq_pending(c) && !(c.cpsr & 0x80)) || g->flushed || (c.arm9 && c.ds->cut);
}

// A short jump back that may be a loop waiting for something (cpu_run's): nothing between the two that changes a register from its
// own value, stores, or calls. Such an exit goes through the dispatcher, which compares the registers as the interpreter does.
bool may_wait(Cpu &c, u32 target, u32 from, bool thumb) {
    if (target > from || from - target > 32) return false;
    const u8 *page = c.ptx[target >> 12];
    if (!page || (target >> 12) != (from >> 12)) return false;
    for (u32 a = target; a < from; a += thumb ? 2 : 4) {
        Op o;
        if (thumb) {
            u16 h;
            memcpy(&h, page + (a & 0xfff), 2);
            o = decode_thumb(h, a, c.arm9);
        } else {
            u32 w;
            memcpy(&w, page + (a & 0xfff), 4);
            o = decode_arm(w, a, c.arm9);
        }
        switch (o.kind) {
        case K_NOP: break;
        case K_DP:
            if (o.op >= 8 && o.op <= 11) break;
            if (o.prefix || o.ends) return false;
            if (o.op != 13 && o.op != 15 && o.rd == o.rn) return false;
            if (!o.imm && o.rd == o.rm && (o.sh || o.amt || o.op != 13)) return false;
            break;
        case K_CLZ: break;
        case K_MEM:
            if (!o.load || o.wb || o.rd == 15) return false;
            break;
        default: return false;
        }
    }
    return true;
}

// a block takes its place: found by its key, and by a write to what it was made from
void attach(State &s, CpuJit &cj, Block *b) {
    cj.map[b->key] = b;
    auto it = s.pages.find(b->page);
    if (it == s.pages.end()) {
        it = s.pages.emplace(b->page, Page()).first;
        memset(it->second.count, 0, sizeof it->second.count);
        protect(s, b->page);
    }
    it->second.blocks.push_back(b);
    for (u32 h = b->lo / 2; h < (b->hi + 1) / 2 && h < 2048; h++)
        if (it->second.count[h] < 255) it->second.count[h]++;
}
// one that a write ended, whose bytes are there again
Block *again(State &s, CpuJit &cj, u32 key, const u8 *page) {
    const auto it = cj.ended.find(key);
    if (it == cj.ended.end()) return nullptr;
    for (Block *b : it->second)
        if (b->page == page && !memcmp(page + b->lo, b->was.data(), b->was.size())) return attach(s, cj, b), s.n_again++, b;
    return nullptr;
}

Block *compile(Cpu &c, u32 key) {
    State &s = *g;
    CpuJit &cj = s.cj[c.arm9 ? 0 : 1];
    const u32 pc = key & ~1u;
    const bool thumb = key & 1;
    if (c.trace_calls) return nullptr;
    const bool vram = pc >= 0x06000000 && pc < 0x07000000;  // (the ARM7 may have its code there)
    if (!(pc < 0x04000000 || vram || (c.arm9 && pc >= 0xffff0000))) return nullptr;
    const u8 *page = c.ptx[pc >> 12];
    if (!page) return nullptr;
    if (Block *b = again(s, cj, key, page)) return b;
    if (s.used + 0x8000 > k_code_size || cj.nslots + 2 * k_max_ops + 8 > k_slots) flush_all(s);

    s.vram_code = s.vram_code || vram;
    Op ops[k_max_ops + 2];
    u32 n = 0, a = pc;
    const u32 step = thumb ? 2 : 4;
    while ((a & 0xfff) + step <= 0x1000 || !n) {
        if ((a >> 12) != (pc >> 12)) break;
        Op o;
        if (thumb) {
            u16 h;
            memcpy(&h, page + (a & 0xfff), 2);
            o = decode_thumb(h, a, c.arm9);
            if ((h >> 11) == 31 || ((h >> 11) == 29 && c.arm9)) {
                if (n && ops[n - 1].prefix) {  // bl, blx: the two halves
                    const u32 t = ops[n - 1].immv + ((h & 0x7ff) << 1);
                    o = Op();
                    o.raw = h, o.addr = a, o.pc_read = a + 4, o.thumb = true;
                    o.kind = K_B, o.link = true, o.ends = true;
                    o.to_thumb = (h >> 11) == 31, o.target = o.to_thumb ? t & ~1u : t & ~3u;
                }
            }
        } else {
            if (a & 2) return nullptr;
            u32 w;
            memcpy(&w, page + (a & 0xfff), 4);
            o = decode_arm(w, a, c.arm9);
        }
        ops[n++] = o;
        a += step;
        if (o.ends) break;
        if (n >= k_max_ops && !o.prefix) break;
        if (n >= k_max_ops + 1) break;
    }
    if (!n) return nullptr;
    // which flags each instruction must leave
    u32 live = 15;
    for (u32 i = n; i-- > 0;) {
        Op &o = ops[i];
        o.fl_need = o.fl_w & live;
        if (o.kind == K_INTERP || o.kind == K_MSR || o.kind == K_SWI || o.back) live = 15;
        else if (o.cond != 14) live = 15;
        else live = (live & ~o.fl_w) | o.fl_r;
    }
    Em em;
    em.arm9 = c.arm9, em.c = &c;
    em.begin((int)cost_of(c, n));  // (cpu_run's cost)
    const Op &last = ops[n - 1];
    for (u32 i = 0; i < n; i++) {
        const Op &o = ops[i];
        const bool idle = o.kind == K_B && !o.link && o.to_thumb == o.thumb && may_wait(c, o.target, o.addr, thumb);
        em.emit_op(o, idle);
    }
    if (!(last.ends && last.cond == 14)) em.exit_static(a | (thumb ? 1 : 0), false);
    em.finish();

    const size_t size = em.size();
    code_begin(s);
    place(s, em, s.rw + s.used, s.rx + s.used);
    code_end(s, s.used, size);
    auto b = std::make_unique<Block>();
    b->key = key, b->n = n, b->code = s.rx + s.used, b->page = page, b->lo = pc & 0xfff, b->hi = a - (pc & ~0xfffu), b->cpu = &c;
    s.used += (size + 15) & ~(size_t)15;
    Block *out = b.get();
    attach(s, cj, out);
    s.all.push_back(std::move(b));
    s.n_blocks++;
    return out;
}

void interp_some(Cpu &c) {
    for (int n = 0; n < 16 && !c.halted; n++) cpu_step(c);
    const s64 cost = cost_of(c, 16);
    c.budget -= cost, c.cycles += cost;
    g->n_interp[c.arm9 ? 0 : 1]++;
}

#ifdef DS_JITCHECK
// the block by the interpreter first, then (what it wrote undone) by its translation, and the two compared
bool run_checked(Cpu &c, Block *b) {
    State &s = *g;
    static Cpu before, want;
    memcpy((void *)&before, (void *)&c, sizeof c);
    const u32 key = b->key, count = b->n;
    const u64 io0 = jit_io_touch;
    undo.clear();
    jit_logging = true;
    bool clean = true;
    for (u32 i = 0; i < count; i++) {
        cpu_step(c);
        if (c.halted || c.budget <= 0 || jit_io_touch != io0 || s.flushed) { clean = false; break; }
    }
    jit_logging = false;
    // (a call to the BIOS takes time of its own, and translated code may stop after it: nothing to compare)
    const u8 *code = c.ptx[key >> 12];
    for (u32 i = 0; code && i < count; i++) {
        u32 w = 0;
        if (key & 1) memcpy(&w, code + (key & 0xffe) + 2 * i, 2), clean = clean && w >> 8 != 0xdf;
        else memcpy(&w, code + (key & 0xffc) + 4 * i, 4), clean = clean && (w >> 24 & 15) != 15;
    }
    if (!clean || (c.cpsr & 0x1f) != (before.cpsr & 0x1f) || s.cj[c.arm9 ? 0 : 1].map.count(key) == 0) {
        // (I/O, a wait, another mode, or it wrote over itself: the interpreter's result stands; the rest of the block is its too)
        const s64 cost = cost_of(c, count);
        c.budget -= cost, c.cycles += cost;
        return false;
    }
    memcpy((void *)&want, (void *)&c, sizeof c);
    struct Wrote { u32 a, size, v; };
    std::vector<Wrote> wrote;
    for (const Undo &u : undo) {
        u32 v = 0;
        if (u8 *p = c.pt[u.a >> 12]) memcpy(&v, p + (u.a & 0xfff), u.size);
        wrote.push_back({u.a, u.size, v});
    }
    for (size_t i = undo.size(); i-- > 0;)
        if (u8 *p = c.pt[undo[i].a >> 12]) memcpy(p + (undo[i].a & 0xfff), &undo[i].old, undo[i].size);
    memcpy((void *)&c, (void *)&before, sizeof c);
    c.jc.link = -1, c.jc.idle = 0;
    s.enter(&c, b->code);
    c.jc.held = 0;
    bool same = c.cpsr == want.cpsr;
    for (int i = 0; i < 16; i++) same = same && c.r[i] == want.r[i];
    const char *what = "registers";
    for (const Wrote &w : wrote) {
        u32 v = 0;
        if (u8 *p = c.pt[w.a >> 12]) memcpy(&v, p + (w.a & 0xfff), w.size);
        if (v != w.v) same = false, what = "memory";
    }
    s.n_checked++;
    if (!same && s.n_bad++ < 30) {
        fprintf(stderr, "[jitcheck] ARM%d block %08x (%s, %u instructions): %s differ\n", c.arm9 ? 9 : 7, b->key & ~1u,
                (b->key & 1) ? "Thumb" : "ARM", b->n, what);
        const u8 *page = c.ptx[b->key >> 12];
        for (u32 i = 0, a = b->key & ~1u; i < b->n; i++, a += (b->key & 1) ? 2 : 4) {
            u32 w = 0;
            memcpy(&w, page + (a & 0xfff), (b->key & 1) ? 2 : 4);
            fprintf(stderr, "    %08x: %0*x\n", a, (b->key & 1) ? 4 : 8, w);
        }
        fprintf(stderr, "    before:");
        for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", before.r[i]);
        fprintf(stderr, " cpsr %08x\n    interp:", before.cpsr);
        for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", want.r[i]);
        fprintf(stderr, " cpsr %08x\n    jit:   ", want.cpsr);
        for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", c.r[i]);
        fprintf(stderr, " cpsr %08x\n", c.cpsr);
        for (const Wrote &w : wrote) {
            u32 v = 0;
            if (u8 *p = c.pt[w.a >> 12]) memcpy(&v, p + (w.a & 0xfff), w.size);
            if (v != w.v) fprintf(stderr, "    [%08x] interp %x, jit %x\n", w.a, w.v, v);
        }
    }
    // (the interpreter's result stands)
    for (const Wrote &w : wrote)
        if (u8 *p = c.pt[w.a >> 12]) memcpy(p + (w.a & 0xfff), &w.v, w.size);
    const s64 budget = before.budget - cost_of(c, count);
    const u64 cycles = before.cycles + cost_of(c, count);
    memcpy((void *)&c, (void *)&want, sizeof c);
    c.budget = budget, c.cycles = cycles;
    return true;
}
#endif

}  // namespace

extern "C" u32 jit_interp_arm(Cpu *c, u32 w) {
    g->n_fallback++, g->hist[0][(w >> 20) & 0xff]++;
    cpu_exec_arm(*c, w);
    return exit_needed(*c);
}
extern "C" u32 jit_interp_thumb(Cpu *c, u32 h) {
    g->n_fallback++, g->hist[1][h >> 8]++;
    cpu_exec_thumb(*c, h);
    return exit_needed(*c);
}

// ---------------------------------------------------------------- what translated code calls
// A load that made something happen (an interrupt raised by reading a FIFO...): the block runs on to its end and stops there, its
// time taken away meanwhile.
static inline void leave_soon(Cpu &c) {
    if (__builtin_expect(c.budget >= 0 && exit_needed(c), 0)) c.jc.held += c.budget + 1, c.budget = -1;
}
#define CALLED g->n_calls++
static u32 f_ld32(Cpu *c, u32 a) {
    CALLED;
    u32 v = rd32(*c, a);
    if (const u32 rot = (a & 3) * 8) v = (v >> rot) | (v << (32 - rot));
    return leave_soon(*c), v;
}
static u32 f_ld16(Cpu *c, u32 a) {
    CALLED;
    u32 v = rd16(*c, a);
    if (!c->arm9 && (a & 1)) v = (v >> 8) | (v << 24);
    return leave_soon(*c), v;
}
static u32 f_lds16(Cpu *c, u32 a) {
    CALLED;
    const u32 v = !c->arm9 && (a & 1) ? (u32)(s32)(s8)rd8(*c, a) : (u32)(s32)(s16)rd16(*c, a);
    return leave_soon(*c), v;
}
static u32 f_ld8(Cpu *c, u32 a) {
    CALLED;
    const u32 v = rd8(*c, a);
    return leave_soon(*c), v;
}
static u32 f_lds8(Cpu *c, u32 a) { return (u32)(s32)(s8)f_ld8(c, a); }
static u32 f_st32(Cpu *c, u32 a, u32 v) {
    CALLED;
    if (c->arm9 && a >> 6 == 0x04000400 >> 6) gpu3d_write(*c->ds, a & ~3u, v, 4);  // (the 3D's FIFO: thousands of them a frame in some games)
    else wr32(*c, a, v);
    return exit_needed(*c);
}
static u32 f_st16(Cpu *c, u32 a, u32 v) { return CALLED, wr16(*c, a, (u16)v), exit_needed(*c); }
static u32 f_st8(Cpu *c, u32 a, u32 v) { return CALLED, wr8(*c, a, (u8)v), exit_needed(*c); }
static void f_ldm(Cpu *c, u32 a, u32 n) {
    CALLED;
    for (u32 i = 0; i < n; i++) c->jc.buf[i] = rd32(*c, a + 4 * i);
    leave_soon(*c);
}
static u32 f_stm(Cpu *c, u32 a, u32 n) {
    CALLED;
    for (u32 i = 0; i < n; i++) wr32(*c, a + 4 * i, c->jc.buf[i]);
    return exit_needed(*c);
}
static u32 &user_reg(Cpu &c, u32 i) {
    const u32 m = c.cpsr & 0x1f;
    if (m == 0x11 && i < 13) return c.usr8[i - 8];
    if (m == 0x10 || m == 0x1f || i < 13) return c.r[i];
    return i == 13 ? c.bank13[0] : c.bank14[0];
}
static void f_ldmu(Cpu *c, u32 a, u32 list) {
    CALLED;
    for (u32 i = 0, n = 0; i < 15; i++) {
        if (!(list >> i & 1)) continue;
        const u32 v = rd32(*c, a + 4 * n);
        if (i < 8) c->jc.buf[n] = v;
        else user_reg(*c, i) = v;
        n++;
    }
    leave_soon(*c);
}
static u32 f_stmu(Cpu *c, u32 a, u32 list) {
    CALLED;
    for (u32 i = 0, n = 0; i < 15; i++) {
        if (!(list >> i & 1)) continue;
        wr32(*c, a + 4 * n, i < 8 ? c->jc.buf[n] : user_reg(*c, i));
        n++;
    }
    return exit_needed(*c);
}
static u32 f_return(Cpu *c, u32 to) {
    CALLED;
    cpu_return(*c, to);
    leave_soon(*c);
    return c->r[15] | ((c->cpsr >> 5) & 1);
}
static u32 f_msr(Cpu *c, u32 v, u32 fields) { return CALLED, cpu_msr(*c, v, fields), exit_needed(*c); }
static u32 f_cp(Cpu *c, u32 w) { return CALLED, cpu_cp(*c, w, 0); }
static u32 f_cpw(Cpu *c, u32 w, u32 v) { return CALLED, cpu_cp(*c, w, v), exit_needed(*c); }
static u32 f_swp(Cpu *c, u32 a, u32 v, u32 size) {
    CALLED;
    u32 old;
    if (size == 1) {
        old = rd8(*c, a), wr8(*c, a, (u8)v);
    } else {
        old = rd32(*c, a);
        if (const u32 rot = (a & 3) * 8) old = (old >> rot) | (old << (32 - rot));
        wr32(*c, a, v);
    }
    return leave_soon(*c), old;
}
static u32 f_swi(Cpu *c, u32 n, u32 addr, u32 len) {
    CALLED;
    c->r[15] = addr + len;
    if (!bios_swi(*c, n)) return c->r[15] = addr, 1;
    return exit_needed(*c) || c->budget <= 0 || c->r[15] != addr + len;
}

// a write to a page translated code came from (wr*_io, mem.cpp), before it is made
// The video memory's banks somewhere else, with code made from them (the ARM7's wireless code in some games): the blocks whose place holds
// another page now are ended, and good again when it is back. Not all that is translated: some games move a bank every frame
static void vram_moved(State &s) {
    const u8 *const v0 = s.d->vram;
    constexpr u32 k_vram = 656 / 4;
    bool code[k_vram] = {};
    for (u32 v = 0; v < k_vram; v++) {
        const auto it = s.pages.find(v0 + v * 0x1000);
        if (it == s.pages.end()) continue;
        const u8 *const page = it->first;
        Page &p = it->second;
        for (size_t i = 0; i < p.blocks.size();) {
            Block *b = p.blocks[i];
            if (b->cpu->ptx[b->key >> 12] == page) {
                i++;
                continue;
            }
            for (u32 h = b->lo / 2; h < (b->hi + 1) / 2 && h < 2048; h++)
                if (p.count[h]) p.count[h]--;
            kill(s, b);
            p.blocks[i] = p.blocks.back();
            p.blocks.pop_back();
        }
        code[v] = !p.blocks.empty();
        if (!code[v]) s.pages.erase(it);
    }
    // (the tables for writes were just copied: those that still have code are the slow way again)
    for (Cpu *c : {&s.d->c9, &s.d->c7})
        for (u32 p = 0x6000; p < 0x7000; p++)
            if (const u64 v = (u64)(c->pt[p] - v0) / 0x1000; c->pt[p] && v < k_vram && code[v]) c->jc.ptw[p] = nullptr;
}

void jit_write(Cpu &c, u32 a, u32 size) {
    State &s = *g;
    const u8 *page = c.pt[a >> 12];
    auto it = s.pages.find(page);
    if (it == s.pages.end()) {
        c.jc.ptw[a >> 12] = c.pt[a >> 12];
        return;
    }
    Page &p = it->second;
    const u32 lo = a & 0xfff, hi = lo + size;
    bool hit = false;
    for (u32 h = lo / 2; h < (hi + 1) / 2 && h < 2048; h++) hit = hit || p.count[h];
    if (!hit) {
        s.n_data_writes++;
        return;
    }
    for (size_t i = 0; i < p.blocks.size();) {
        Block *b = p.blocks[i];
        if (b->lo < hi && lo < b->hi) {
            for (u32 h = b->lo / 2; h < (b->hi + 1) / 2 && h < 2048; h++)
                if (p.count[h]) p.count[h]--;
            kill(s, b);
            p.blocks[i] = p.blocks.back();
            p.blocks.pop_back();
        } else {
            i++;
        }
    }
    if (p.blocks.empty()) {
        unprotect(s, page);
        s.pages.erase(it);
    }
}

// the page tables were made again (map_memory): the write tables follow, and what was translated is dropped
void jit_mapped(Ds &d, bool vram_only) {
    if (!g || !d.c9.jc.on) return;
    if (vram_only) {
        for (Cpu *c : {&d.c9, &d.c7}) memcpy(c->jc.ptw + 0x6000, c->pt + 0x6000, 0x1000 * sizeof(u8 *));
        if (g->vram_code) vram_moved(*g);
        return;
    }
    g->pages.clear();  // (nothing to give back: the tables are copied whole)
    for (Cpu *c : {&d.c9, &d.c7}) memcpy(c->jc.ptw, c->pt, sizeof(u8 *) << 20);
    flush_all(*g);
}

void jit_init(Ds &d) {
    if (g) {
        if (d.c9.jc.on) jit_mapped(d, false);
        return;
    }
    static State st;
    st.d = &d;
    const bool want = jit_wanted && !getenv("DS_NOJIT");
    for (Cpu *c : {&d.c9, &d.c7}) c->jc.ptw = c->pt, c->jc.on = false;
    if (!want) return;
    g = &st;
    st.check = getenv("DS_JITCHECK") != nullptr;
    st.nochain = st.check || getenv("DS_JITNOCHAIN");
    if (!code_alloc(st)) {
        g = nullptr;
        return;
    }
    for (Cpu *c : {&d.c9, &d.c7}) {
        c->jc.ptw = (u8 **)calloc(sizeof(u8 *), 1u << 20);
        c->jc.slots = (void **)calloc(sizeof(void *), k_slots);
        c->jc.slot_key = (u32 *)calloc(sizeof(u32), k_slots);
        c->jc.jt = calloc(sizeof(JtEntry), k_jt);
        void *fn[F_COUNT] = {(void *)jit_interp_arm, (void *)jit_interp_thumb, (void *)f_swi, (void *)f_ld32, (void *)f_ld16, (void *)f_lds16,
                             (void *)f_ld8, (void *)f_lds8, (void *)f_st32, (void *)f_st16, (void *)f_st8, (void *)f_ldm, (void *)f_stm,
                             (void *)f_msr, (void *)f_cp, (void *)f_cpw, (void *)f_swp, (void *)f_ldmu, (void *)f_stmu, (void *)f_return};
        memcpy(c->jc.fn, fn, sizeof fn);
        c->jc.on = true;
    }
    make_stubs(st, d.c9);
    flush_all(st);
    log("[jit] the game's code is translated as it runs%s\n", st.check ? " (and checked against the interpreter)" : "");
}

void jit_quit(Ds &d) {
    if (!g) return;
#ifdef __SWITCH__
    const Result rc = jitClose((Jit *)d.c9.jc.host);
    log("[jit] code memory given back: %08x\n", (unsigned)rc);
#elif defined(_WIN32)
    VirtualFree(g->rw, 0, MEM_RELEASE);
#else
    munmap(g->rw, k_code_size);
#endif
    for (Cpu *c : {&d.c9, &d.c7}) {
        free(c->jc.ptw), free(c->jc.slots), free(c->jc.slot_key), free(c->jc.jt);
        c->jc.ptw = c->pt, c->jc.on = false;
    }
    *g = State{};  // (a second DS may be started again)
    g = nullptr;
}

void jit_stats(Ds &d) {
    if (!g) return;
    State &s = *g;
    (void)d;
    log("[jit] %llu blocks (%zu KB of code), %llu ended by writes (%llu good again), %llu times all dropped; %llu entries, %llu instructions left to the "
        "interpreter, %llu calls for I/O and the BIOS, %llu runs of it outside translated code (ARM9 %llu); %llu data writes to pages with code\n",
        (unsigned long long)s.n_blocks, s.used >> 10, (unsigned long long)s.n_kill, (unsigned long long)s.n_again, (unsigned long long)s.n_flush,
        (unsigned long long)s.n_enter, (unsigned long long)s.n_fallback, (unsigned long long)s.n_calls, (unsigned long long)(s.n_interp[0] + s.n_interp[1]),
        (unsigned long long)s.n_interp[0], (unsigned long long)s.n_data_writes);
    if (s.check) log("[jit] checked %llu blocks: %llu differ\n", (unsigned long long)s.n_checked, (unsigned long long)s.n_bad);
#ifndef DS_PROF
    if (getenv("DS_JITSTAT"))
#endif
        for (int t = 0; t < 2; t++)
            for (int k = 0; k < 8; k++) {
                int best = 0;
                for (int i = 1; i < 256; i++)
                    if (s.hist[t][i] > s.hist[t][best]) best = i;
                if (!s.hist[t][best]) break;
                log("[jit] left to the interpreter: %s %02x: %llu\n", t ? "Thumb, top byte" : "ARM, bits 27-20", best,
                    (unsigned long long)s.hist[t][best]);
                s.hist[t][best] = 0;
            }
}

void jit_run(Cpu &c) {
    State &s = *g;
    CpuJit &cj = s.cj[c.arm9 ? 0 : 1];
    if (c.idle) {
        c.cycles += c.budget;
        c.budget = 0;
        return;
    }
    s32 pending = -1;
    u64 flushes = s.n_flush;
    while (c.budget > 0) {
        if (__builtin_expect(c.arm9 && c.ds->cut, 0)) {  // (the ARM7's turn: the rest of this one isn't used)
            c.ds->cut_left = c.budget, c.budget = 0;
            return;
        }
        if (c.halted) {
            if (irq_pending(c)) c.halted = false;
            else {
                c.cycles += c.budget;
                c.budget = 0;
                return;
            }
        }
        if (c.ime && irq_pending(c) && !(c.cpsr & 0x80)) take_irq(c), c.idle_pc = 0, pending = -1;
        const u32 key = c.r[15] | ((c.cpsr >> 5) & 1);
        JtEntry &e = ((JtEntry *)c.jc.jt)[(key >> 1) & (k_jt - 1)];
        void *code;
#ifdef DS_JITCHECK
        const bool known = false;
#else
        const bool known = e.key == key && pending < 0;
#endif
        Block *b = nullptr;
        if (known) {
            code = e.code;
        } else {
            auto it = cj.map.find(key);
            if (it != cj.map.end()) b = it->second;
            else b = compile(c, key);
            if (!b) {
                pending = -1;
                interp_some(c);
                continue;
            }
            code = b->code;
        }
#ifdef DS_JITCHECK
        if (s.check) {
            s.flushed = false;
            run_checked(c, b);
            continue;
        }
#endif
        if (flushes != s.n_flush) flushes = s.n_flush, pending = -1;
        if (b && pending >= 0 && c.jc.slot_key[pending] == key) c.jc.slots[pending] = b->code, b->in.push_back((u32)pending);
        e.code = code, e.key = key;
        c.jc.link = -1, c.jc.idle = 0, s.flushed = false;
        s.n_enter++;
        s.enter(&c, code);
        c.budget += c.jc.held, c.jc.held = 0;
        pending = c.jc.link;
        if (c.jc.idle) {
            u32 h = c.cpsr;
            for (int i = 0; i < 15; i++) h = h * 0x9e3779b1u + c.r[i];
            if (c.idle_pc == c.r[15] && c.idle_hash == h && c.idle_writes == c.writes) {
                c.idle_pc = 0;
                c.idle = true;
                if (c.budget > 0) c.cycles += c.budget, c.budget = 0;
                return;
            }
            c.idle_pc = c.r[15], c.idle_hash = h, c.idle_writes = c.writes;
        }
    }
}

}  // namespace ds
#endif
