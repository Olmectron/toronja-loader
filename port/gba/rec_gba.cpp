// The Advance's code (ARM and Thumb) translated to the console's own (AArch64).
//
// Before a game starts its whole cartridge is: from where it begins, following every call and branch, the tables of jumps, and every word of
// the image that points to a function. What that search misses is translated when it is first reached, and remembered for the next start
// (learned). Code in memory, which games copy there to be fast, is translated as it is reached, and again when it is written over.
//
// A block is a run of instructions up to one that surely leaves it; branches that may not be taken leave it from its middle. In it: x19 the
// machine, x20 the page table for reading, x21 the cycles left to the next event, w22 to w29 the game's r0 to r7 (the rest stay in the
// machine), and the host's flags are the game's N Z C V. Costs are the interpreter's own: a block takes its instructions' on entering, and
// each access takes its page's. A block that might not end before the next event isn't entered: the interpreter goes up to it. So both ways
// a game's every cycle is the same, which is what the PC runner checks.
#include "gba.h"
#include "rec.h"

#include <stddef.h>
#include <time.h>

#include <algorithm>

namespace gbx {

bool rec_strict = true;  // (linked consoles compare their machines)

namespace {

enum { K_CONST, K_DP, K_MUL, K_MULL, K_MRS, K_MEM, K_MULTI, K_BRANCH, K_BX, K_BL2, K_INTERP };
enum { FN = 8, FZ = 4, FC = 2, FV = 1 };
enum { F_LD32, F_LD16, F_LDS16, F_LD8, F_LDS8, F_LDM, F_ST32, F_ST16, F_ST8, F_STM, F_EXEC, F_COUNT, H_RDP = F_COUNT, H_WRP, H_SLOT, H_SLOT_KEY, H_JT };

struct Op {
    u8 kind = K_INTERP, cond = 14, op = 0, rd = 0, rn = 0, rm = 0, rs = 0, sh = 0, amt = 0, size = 4;
    bool s = false, imm = false, load = false, pre = true, up = true, wb = false, sx = false, link = false;
    bool ends = false;       // it goes elsewhere (if its condition holds)
    bool on = false;         // the next instruction is reached by a jump: another block's start
    bool bad = false;        // not an instruction
    bool interwork = false, thumb = false, to_thumb = false, acc = false, sgn = false, prefix = false;
    bool sreg = false;       // the second operand shifted by a register's amount (rs)
    s8 imm_carry = -1;
    u8 fl_w = 0, fl_r = 0, fl_need = 0;
    u8 len = 4;
    u32 immv = 0, list = 0, target = 0, raw = 0, addr = 0, pc_read = 0;
    s32 start_off = 0, wb_off = 0;
    s32 cost = 0, most = 0;  // cycles: known, and what its accesses may add
    s32 ahead = 0;           // those of the block that come after it
    s32 half = 0;            // of a branch that is two instructions: the first's (an event may come between them)
};

Op interp(Op o, bool jumps, bool bad = false) {
    o.kind = K_INTERP, o.ends = true, o.on = !jumps, o.bad = bad;
    o.cond = 14;  // (the interpreter looks at it)
    return o;
}

// ---------------------------------------------------------------- what an instruction is
Op decode_arm(u32 w, u32 addr) {
    Op o;
    o.raw = w, o.addr = addr, o.pc_read = addr + 8;
    const u32 pc8 = addr + 8;
    o.cond = w >> 28;
    if (o.cond == 15) return interp(o, false, true);
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, rm = w & 15;
    switch ((w >> 25) & 7) {
    case 0:
        if ((w & 0x0ffffff0) == 0x012fff10) {
            if (rm == 15) return interp(o, true);
            o.kind = K_BX, o.rm = rm, o.interwork = true, o.ends = true;
            return o;
        }
        if ((w & 0x0fc000f0) == 0x00000090 || (w & 0x0f8000f0) == 0x00800090) {
            const u32 op = (w >> 21) & 15, rs = (w >> 8) & 15;
            const bool s = (w >> 20) & 1;
            if (rn == 15 || rd == 15 || rm == 15 || rs == 15) return interp(o, false);
            o.s = s, o.fl_w = s ? FN | FZ : 0, o.acc = op & 1, o.rd = rn, o.rn = rd, o.rm = rm, o.rs = rs;  // (rd is the field at 16)
            o.kind = op <= 1 ? K_MUL : K_MULL, o.sgn = op & 2;
            return o;
        }
        if ((w & 0x90) == 0x90) {
            if (!(w & 0x60)) return interp(o, false, (w & 0x0fb00ff0) != 0x01000090);  // swp
            const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, immf = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
            const u32 sh = (w >> 5) & 3;
            if (rd == 15 || (rn == 15 && (!pre || wb)) || (!immf && rm == 15) || (!load && sh != 1)) return interp(o, load && rd == 15, !load && sh != 1);
            o.kind = K_MEM, o.load = load, o.pre = pre, o.up = up, o.rn = rn, o.rd = rd;
            o.size = load && sh == 2 ? 1 : 2, o.sx = load && sh >= 2;
            if (immf) o.imm = true, o.immv = ((w >> 4) & 0xf0) | (w & 15);
            else o.rm = rm;
            o.wb = (!pre || wb) && !(load && rn == rd);
            return o;
        }
        if ((w & 0x0fbf0fff) == 0x010f0000 && rd != 15) {
            o.kind = K_MRS, o.rd = rd, o.op = (w >> 22) & 1, o.fl_r = o.op ? 0 : 15;
            return o;
        }
        if ((w & 0x0f900000) == 0x01000000) return interp(o, false, (w & 0x0fb0fff0) != 0x0120f000 && (w & 0x0fbf0fff) != 0x010f0000);  // msr
        break;
    case 1:
        if ((w & 0x0f900000) == 0x03000000) return interp(o, false, (w & 0x0fb0f000) != 0x0320f000);
        break;
    case 2:
    case 3: {
        const bool reg = (w >> 25) & 1, pre = (w >> 24) & 1, up = (w >> 23) & 1, byte = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
        const bool to_pc = load && rd == 15;
        if (reg && (w & 0x10)) return interp(o, false, true);
        const u32 sh = (w >> 5) & 3, amt = (w >> 7) & 31;
        if (reg && (rm == 15 || (sh == 3 && amt == 0))) return interp(o, to_pc);
        if ((rn == 15 && (!pre || wb)) || (to_pc && byte)) return interp(o, to_pc);
        o.kind = K_MEM, o.load = load, o.pre = pre, o.up = up, o.rn = rn, o.rd = rd, o.size = byte ? 1 : 4;
        if (reg) o.rm = rm, o.sh = sh, o.amt = amt;
        else o.imm = true, o.immv = w & 0xfff;
        o.wb = (!pre || wb) && !(load && rn == rd);
        o.ends = to_pc;
        return o;
    }
    case 4: {
        const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, sbit = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
        const u32 list = w & 0xffff;
        const bool to_pc = load && (list & 0x8000), base_in = (list >> rn) & 1;
        if (!list || sbit || rn == 15 || (load && wb && base_in && rn >= 8) || (!load && wb && base_in)) return interp(o, to_pc || (load && !list));
        const s32 n = __builtin_popcount(list);
        o.kind = K_MULTI, o.load = load, o.rn = rn, o.list = list, o.wb = wb && !(load && base_in);
        o.start_off = (up ? 0 : -4 * n) + (pre == up ? 4 : 0);
        o.wb_off = up ? 4 * n : -4 * n;
        o.ends = to_pc;
        return o;
    }
    case 5:
        o.kind = K_BRANCH, o.link = o.on = (w >> 24) & 1, o.target = pc8 + ((u32)((s32)(w << 8) >> 6)), o.ends = true;
        return o;
    case 6: return interp(o, false, true);
    default: return interp(o, false, !(w & 0x01000000));  // the BIOS's calls
    }
    // data processing
    const u32 op = (w >> 21) & 15;
    const bool s = (w >> 20) & 1, immf = (w >> 25) & 1, test = op >= 8 && op <= 11;
    const bool sreg = !immf && (w & 0x10);  // a register's amount: the pc reads 12 ahead there
    if (rd == 15 && !test && s) return interp(o, true);  // (an exception's return)
    if (sreg && (rd == 15 || rn == 15 || rm == 15 || ((w >> 8) & 15) == 15)) return interp(o, rd == 15 && !test);
    if (rd == 15 && !test) {
        if (op == 13 && !immf && !(w & 0xff0) && rm != 15) {  // mov pc, rm
            o.kind = K_BX, o.rm = rm, o.ends = true;
            return o;
        }
        o.ends = true;
    }
    o.kind = K_DP, o.op = op, o.s = s, o.rd = rd, o.rn = rn;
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
    if (sreg && carry_out) o.fl_r |= FC;  // (by nothing: the carry as it was)
    return o;
}

Op decode_thumb(u32 h, u32 addr) {
    Op o;
    o.raw = h, o.addr = addr, o.pc_read = addr + 4, o.thumb = o.to_thumb = true, o.len = 2;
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
                o.fl_r = FC;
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
                if (h & 0x80) return interp(o, true, true);
                o.ends = true;
                if (rs == 15) {
                    o.kind = K_BRANCH, o.target = pc4 & ~3u, o.to_thumb = false;  // bx pc
                    return o;
                }
                o.kind = K_BX, o.rm = rs, o.interwork = true;
                return o;
            }
        }
    case 9: mem(true, 4, false, (h >> 8) & 7, 15), o.imm = true, o.immv = (h & 0xff) * 4, o.pc_read = pc4 & ~2u; return o;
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
    case 20: o.kind = K_CONST, o.rd = (h >> 8) & 7, o.immv = (pc4 & ~2u) + (h & 0xff) * 4; return o;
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
            o.ends = load && extra;
            return o;
        }
        return interp(o, false, true);
    case 24:
    case 25: {
        const u32 rb = (h >> 8) & 7, list = h & 0xff;
        const bool load = h & 0x800;
        if (!list || (!load && (list & ((1u << rb) - 1)) && (list >> rb & 1))) return interp(o, load && !list);
        o.kind = K_MULTI, o.load = load, o.rn = rb, o.list = list, o.wb = !(load && (list >> rb & 1)), o.wb_off = 4 * __builtin_popcount(list);
        return o;
    }
    case 26:
    case 27: {
        const u32 cond = (h >> 8) & 15;
        if (cond >= 14) return interp(o, false, cond == 14);  // the BIOS's calls
        o.kind = K_BRANCH, o.cond = cond, o.target = pc4 + ((u32)(s32)(s8)(h & 0xff) << 1), o.ends = true;
        return o;
    }
    case 28: o.kind = K_BRANCH, o.target = pc4 + ((u32)((s32)(h << 21) >> 20)), o.ends = true; return o;
    case 30:  // bl's first half: the link register holds part of the address
        o.kind = K_CONST, o.rd = 14, o.immv = pc4 + ((u32)((s32)(h << 21) >> 9)), o.prefix = true;
        return o;
    case 31:  // the second half. With the first one before it in the block, a branch (see read_block)
        o.kind = K_BL2, o.immv = (h & 0x7ff) << 1, o.link = o.on = o.ends = true;
        return o;
    default: return interp(o, false, true);
    }
}

// ---------------------------------------------------------------- the state
struct Block {
    u32 key;    // its address; bit 0 Thumb
    u32 entry;  // its first word in the code memory
    u32 bound;  // it is entered with at least these cycles left
};
struct Late {  // a block made while the game runs
    u32 lo = 0, hi = 0;   // the bytes of memory it was made from (0: of the cartridge)
    std::vector<u32> in;  // the exits (slots) that come here
};
struct JtEntry {
    u32 key, pad;
    u64 code;
};
struct CodePage {
    std::vector<u32> blocks;
    u8 count[512];  // by halfword: the blocks made from it
};
constexpr u32 k_slots = 1u << 17, k_jt = 1u << 16, k_max_ops = 64, k_banned = ~0u - 1;
enum { S_ENTER, S_EXIT, S_HEAD, S_SLOT, S_MISS, S_DYN, S_DYN_THUMB, S_DYN_ARM, S_INTERP, S_FN, S_COUNT = S_FN + F_EXEC };

struct Fix {
    u32 at, key, block;
};

}  // namespace

struct GbaRec : Asm {
    Gba &g;
    CodeMem mem;
    u32 stub[S_COUNT];
    void (*enter)(Gba *, void *) = nullptr;
    std::vector<Block> blocks;
    std::vector<Late> late;      // of blocks[fixed + i]
    u32 fixed = 0, fixed_at = 0, fixed_slots = 0;
    KeyMap map;
    std::vector<u64> slot;
    std::vector<u32> slot_key;
    u32 nslots = 0;
    std::vector<JtEntry> jt;
    CodePage page[(0x40000 + 0x8000) >> 10] = {};
    struct Kill {
        u32 key, n, frame;
    };
    std::vector<Kill> kills;
    u64 ban_until = 0;
    bool arrived = false;  // where the program is, by a jump: not in the middle of a run, after an interrupt or an event
    std::vector<u32> banned;
    std::vector<Fix> fixes;
    std::vector<u32> learned;
    std::string learned_path;
    std::vector<u64> starts[2];  // (during the search: a bit an instruction, ARM and Thumb)
    bool searching = false;
    u64 n_enter = 0, n_late = 0, n_kill = 0, n_flush = 0, n_lost = 0;
    std::vector<Op> ops;
    struct Slow {
        u32 from[4], nf, back, to_pc;
        const Op *o;
        u32 ea, addr, v;
    };
    std::vector<Slow> slow;

    explicit GbaRec(Gba &g_) : g(g_) {}

    // ---- the code to translate
    bool in_rom(u32 a) const { return a >> 25 == 4 && (a & 0x1ffffff) + 4 <= g.rom_size; }
    static bool constant(u32 a) { return a >> 24 >= 8 || a < 0x4000; }
    Op decode(u32 key) const {
        const u32 a = key & ~1u;
        const u8 *p = gba_code(g, a);
        if (!p) {
            Op o;
            o.addr = a, o.thumb = key & 1;
            return interp(o, true, true);
        }
        return key & 1 ? decode_thumb(ld<u16>(p), a) : decode_arm(ld<u32>(p), a);
    }
    bool is_start(u32 key) const {
        const u32 i = (key & 0x1ffffff) >> 1;
        return in_rom(key & ~1u) && (starts[key & 1][i >> 6] >> (i & 63) & 1);
    }
    s32 refill(const Op &o) const { return g.refill[o.addr >> 24 & 15][o.thumb]; }

    // a block's instructions into ops; the cycles it takes on entering, and those it needs
    void read_block(u32 key, s32 &total, s32 &bound) {
        ops.clear();
        u32 a = key & ~1u;
        const bool thumb = key & 1, fixed_code = constant(a);
        const u32 page_end = (a | 1023) + 1;
        s32 sum = 0;
        for (;;) {
            Op o = decode(a | (thumb ? 1 : 0));
            const u32 r = a >> 24 & 15;
            o.cost = g.cost[r][thumb][thumb ? thumb_cost_class((u16)o.raw) : arm_cost_class(o.raw)];
            if (o.kind == K_BL2 && !ops.empty() && ops.back().prefix) {
                Op first = ops.back();
                ops.pop_back();
                sum -= first.cost;
                o.kind = K_BRANCH, o.target = (first.immv + o.immv) & ~1u, o.cost += first.cost, o.half = first.cost, o.to_thumb = true;
            }
            if (o.kind == K_MEM && o.load && o.rn == 15 && o.imm && o.rd != 15 && !o.wb && fixed_code && o.cond == 14) {  // a constant kept by the code
                const u32 at = o.up ? o.pc_read + o.immv : o.pc_read - o.immv;
                const u8 *p = constant(at) ? gba_code(g, at) : nullptr;
                if (p && o.size == 4 && !(at & 3) && at >> 24 == a >> 24 && at >= 0x4000) o.kind = K_CONST, o.immv = ld<u32>(p), o.cost += g.data32[r];
            }
            if (o.kind == K_MEM) o.most = o.size == 4 ? std::max<s32>(9, g.data32[8]) : 9;
            if (o.kind == K_MULTI) o.most = __builtin_popcount(o.list) * std::max<s32>(6, g.data32[8]);
            ops.push_back(o);
            sum += o.cost + o.most;
            a += o.len;
            if (o.ends && o.cond == 14) break;
            if (ops.size() >= k_max_ops || sum > 220 || (!fixed_code && a >= page_end) || (searching && is_start(a | (thumb ? 1 : 0)))) break;
        }
        const Op &last = ops.back();
        s32 after = last.ends && last.cond == 14 && last.kind != K_INTERP ? refill(last) : 0;
        total = after;
        for (size_t i = ops.size(); i-- > 0;) ops[i].ahead = total, total += ops[i].cost;
        bound = sum - last.cost - last.most + last.half + 1;
        u8 need = 15;
        for (size_t i = ops.size(); i-- > 0;) {
            Op &o = ops[i];
            if (o.ends) need = 15;
            o.fl_need = o.fl_w & need;
            if (o.cond == 14) need &= ~o.fl_w;
            else need |= 15;  // (its condition reads some)
            if (o.kind != K_DP || !o.sreg || o.fl_need) need |= o.fl_r;
            // (a store may end the block there: flags that what follows would replace are then the old ones, which only a check can tell)
            if (o.kind == K_INTERP || (rec_strict && !o.load && (o.kind == K_MEM || o.kind == K_MULTI))) need = 15;
        }
    }

    // ---------------------------------------------------------------- writing it
    static constexpr u32 CPU = 19, PT = 20, BUD = 21, G0 = 22;
#define OFF(f) ((u32)offsetof(ArmCpu, f))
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


    // ---- leaving
    // cycles taken for what the block won't get to, given back; the jump's own cost taken
    void settle(const Op &o) { add_x(BUD, BUD, o.ahead - refill(o)); }
    void to_block(u32 key) { fixes.push_back({at, key, 0}), e(A::B_); }
    void set_thumb_bit(bool t) {
        e(A::mem_at(A::LDR, 9, CPU, OFF(cpsr)));
        limm(t ? A::ORR : A::AND, 9, 9, t ? 0x20 : ~0x20u);
        e(A::mem_at(A::STR, 9, CPU, OFF(cpsr)));
    }
    void exit_dyn(const Op &o, bool interwork) {  // to the address in w0
        settle(o);
        go(stub[interwork ? S_DYN : o.thumb ? S_DYN_THUMB : S_DYN_ARM]);
    }

    // ---- memory
    struct Where { u32 ea, addr; };  // the address used, and the one a writeback leaves
    Where address(const Op &o) {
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

    void slow_call(const Op &o, u32 fn) {  // w1, w2 its arguments, w0 what it gives
        call(stub[S_FN + fn]);
        e(o.addr + o.len), e((u32)o.ahead);
    }
    // the page of the address in `ea` into x10 (the slow path if there is none)
    void page_of(u32 ea, bool write, Slow &sl) {
        u32 table = PT;
        if (write) e(A::ldrx(16, CPU, OFF(host) + 8 * H_WRP)), table = 16;
        e(A::shift_imm(A::LSR, 10, ea, k_page));
        ldr_index(10, table, 10);
        sl.from[sl.nf++] = cbz(10, true);
    }
    void emit_mem(const Op &o) {
        Slow sl = {};
        const Where wh = address(o);
        const u32 ea = wh.ea, addr = wh.addr;
        sl.o = &o, sl.ea = ea, sl.addr = addr;
        if (o.size == 4) e(A::logic_imm(A::AND, 11, ea, 3)), sl.from[sl.nf++] = cbnz(11);  // (read rotated)
        if (o.size == 2) sl.from[sl.nf++] = tbnz(ea, 0);
        u32 v = 0;
        if (!o.load) {
            if (o.rd == 15) mov_const(0, o.pc_read + 4);
            else v = rin(o, o.rd, 0);
        }
        page_of(ea, !o.load, sl);
        if (!o.load && o.size == 1) sl.from[sl.nf++] = tbnz(10, 9);
        e(o.size == 4 ? A::ubfx(12, 10, 4, 5) : A::ubfx(12, 10, 0, 4));
        e(A::dp(A::SUB | A::X, BUD, BUD, 12));
        bfix(10, ea, k_page);
        if (o.load) {
            const u32 d = o.wb || o.rd == 15 ? 0u : rout(o.rd, 0);
            const u32 mop = o.size == 4 ? A::LDR : o.size == 2 ? (o.sx ? A::LDRSH : A::LDRH) : (o.sx ? A::LDRSB : A::LDRB);
            e(A::mem_x(mop, d, 10, A::ZR));
            if (o.wb) set_reg(o.rn, addr);
            sl.to_pc = at;
            if (o.rd == 15) exit_dyn(o, false);
            else set_reg(o.rd, d);
        } else {
            e(A::mem_x(o.size == 4 ? A::STR : o.size == 2 ? A::STRH : A::STRB, v, 10, A::ZR));
            if (o.wb) set_reg(o.rn, addr);
        }
        sl.back = at, sl.v = v;
        slow.push_back(sl);
    }
    void buffer(u32 d) { e(A::add_imm(A::ADD | A::X, d, CPU, OFF(buf))); }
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
    void emit_multi(const Op &o) {
        Slow sl = {};
        const u32 n = __builtin_popcount(o.list);
        const u32 base = rin(o, o.rn, 13);
        u32 ea = base;
        if (o.start_off) e(A::add_imm(o.start_off > 0 ? A::ADD : A::SUB, 9, base, (u32)abs(o.start_off))), ea = 9;
        page_of(ea, !o.load, sl);
        limm(A::AND, 11, ea, 0x3fc);
        e(A::add_imm(A::ADD, 12, 11, 4 * n - 1));
        sl.from[sl.nf++] = tbnz(12, k_page);  // (over the page's end)
        e(A::ubfx(12, 10, 4, 5));
        if (n & (n - 1)) e(A::movz(14, n)), e(0x9B008000 | 14 << 16 | BUD << 10 | 12 << 5 | BUD);  // msub x21, x12, x14, x21
        else e(A::dp(A::SUB | A::X, BUD, BUD, 12, A::LSL, (u32)__builtin_ctz(n)));
        bfix(10, 11, k_page);
        sl.o = &o, sl.ea = ea, sl.to_pc = at;
        if (o.load) {
            u32 off = 0;
            for (u32 i = 0; i < 16; i++) {
                if (!(o.list >> i & 1)) continue;
                if (i < 8) e(A::mem_at(A::LDR, G0 + i, 10, off));
                else if (i == 15) e(A::mem_at(A::LDR, 0, 10, off));
                else e(A::mem_at(A::LDR, 14, 10, off)), e(A::mem_at(A::STR, 14, CPU, i * 4));
                off += 4;
            }
        } else {
            store_list(o);
        }
        list_base(o);
        if (o.load && (o.list & 0x8000)) exit_dyn(o, false);
        sl.back = at;
        slow.push_back(sl);
    }
    void slow_path(const Slow &sl) {
        const Op &o = *sl.o;
        for (u32 i = 0; i < sl.nf; i++) bind(sl.from[i]);
        if (o.kind == K_MULTI) {
            if (sl.ea != 1) e(A::mov(1, sl.ea));
            e(A::movz(2, __builtin_popcount(o.list)));
            if (o.load) {
                slow_call(o, F_LDM);
                if (o.rn >= 8) e(A::mem_at(A::LDR, 13, CPU, o.rn * 4));
                buffer(10);
                return go(sl.to_pc);
            }
            buffer(10);
            store_list(o);
            list_base(o);
            slow_call(o, F_STM);
            return go(sl.back);
        }
        if (!o.load) e(A::mov(2, sl.v));
        e(A::mov(1, sl.ea));
        if (o.wb) set_reg(o.rn, sl.addr);
        if (o.load) {
            slow_call(o, o.size == 4 ? F_LD32 : o.size == 2 ? (o.sx ? F_LDS16 : F_LD16) : (o.sx ? F_LDS8 : F_LD8));
            if (o.rd == 15) return go(sl.to_pc);
            set_reg(o.rd, 0);
        } else {
            slow_call(o, o.size == 4 ? F_ST32 : o.size == 2 ? F_ST16 : F_ST8);
        }
        go(sl.back);
    }

    void emit_op(const Op &o) {
        u32 skip = ~0u;
        if (o.cond != 14) skip = bcond(o.cond ^ 1);
        switch (o.kind) {
        case K_CONST:
            if (o.rd < 8) mov_const(G0 + o.rd, o.immv);
            else mov_const(9, o.immv), set_reg(o.rd, 9);
            break;
        case K_DP:
            emit_dp(o);
            if (o.ends) e(A::mov(0, 11)), exit_dyn(o, false);  // (a sum to the pc: a table of jumps)
            break;
        case K_MUL: emit_mul(o); break;
        case K_MULL: emit_mull(o); break;
        case K_MRS: {
            const u32 d = rout(o.rd, 11);
            e(A::mem_at(A::LDR, d, CPU, o.op ? OFF(spsr) : OFF(cpsr)));
            if (!o.op) {
                e(A::mrs_nzcv(9));
                limm(A::AND, 10, d, 0x0fffffff);
                e(A::dp(A::ORR, d, 10, 9));
            }
            rdone(o.rd, d);
            break;
        }
        case K_MEM: emit_mem(o); break;
        case K_MULTI: emit_multi(o); break;
        case K_BRANCH:
            if (o.link) mov_const(9, o.thumb ? (o.addr + 2) | 1 : o.addr + 4), e(A::mem_at(A::STR, 9, CPU, 14 * 4));
            if (o.to_thumb != o.thumb) set_thumb_bit(o.to_thumb);
            settle(o);
            to_block(o.target | (o.to_thumb ? 1 : 0));
            break;
        case K_BL2:
            e(A::mem_at(A::LDR, 0, CPU, 14 * 4));
            if (o.immv) e(A::add_imm(A::ADD, 0, 0, o.immv & ~4095u)), e(A::add_imm(A::ADD, 0, 0, o.immv & 4095));
            mov_const(9, (o.addr + 2) | 1), e(A::mem_at(A::STR, 9, CPU, 14 * 4));
            exit_dyn(o, false);
            break;
        case K_BX:
            e(A::mov(0, rin(o, o.rm, 0)));
            exit_dyn(o, o.interwork);
            break;
        default:
            call(stub[S_INTERP]);
            e(o.addr), e(o.raw);
            break;
        }
        if (skip != ~0u) bind(skip);
    }

    // a block written at `at`; its place in `blocks`
    u32 write_block(u32 key) {
        s32 total, bound;
        read_block(key, total, bound);
        slow.clear();
        call(stub[S_HEAD]);
        e(key & ~1u);
        const u32 entry = at;
        add_x(9, BUD, -bound);
        bind(tbnz(9, 63), entry - 2);
        add_x(BUD, BUD, -total);
        for (const Op &o : ops) emit_op(o);
        const Op &last = ops.back();
        if (!(last.ends && last.cond == 14)) to_block((last.addr + last.len) | (key & 1));
        for (const Slow &sl : slow) slow_path(sl);
        const u32 n = (u32)blocks.size();
        blocks.push_back({key, entry, (u32)bound});
        map.put(key, n);
        return n;
    }
    static constexpr u32 k_room = 8192;  // words: the most a block may take

    // the branches between blocks: straight to those of the cartridge that are there, the rest through a slot
    void join() {
        for (const Fix &f : fixes) {
            const u32 *b = map.find(f.key);
            if (b && *b != k_banned && constant(f.key)) {
                bind(f.at, blocks[*b].entry);
                continue;
            }
            bind(f.at, at);
            const u32 s = nslots++;
            slot[s] = rx(stub[S_MISS]), slot_key[s] = f.key;
            mov_const(10, s);
            go(stub[S_SLOT]);
        }
        fixes.clear();
    }
    u64 rx(u32 word) const { return (u64)(uintptr_t)(mem.rx + 4 * (size_t)word); }

    // ---------------------------------------------------------------- the code around the blocks
    void out(bool regs) {
        if (regs)
            for (u32 i = 0; i < 8; i += 2) e(A::pair(A::STR, G0 + i, G0 + i + 1, CPU, i * 4));
        e(A::mrs_nzcv(9));
        e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
        limm(A::AND, 10, 10, 0x0fffffff);
        e(A::dp(A::ORR, 10, 10, 9));
        e(A::mem_at(A::STR, 10, CPU, OFF(cpsr)));
        e(A::strx(BUD, CPU, OFF(budget)));
    }
    void leave_code() {
        for (u32 i = 0; i < 5; i++) e(A::pair8(false, true, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
        e(0xA8C67BFD);  // ldp x29, x30, [sp], #96
        e(A::RET);
    }
    void make_stubs() {
        at = 0;
        stub[S_ENTER] = at;  // enter(machine, code)
        e(0xA9BA7BFD);  // stp x29, x30, [sp, #-96]!
        for (u32 i = 0; i < 5; i++) e(A::pair8(false, false, 19 + 2 * i, 20 + 2 * i, A::SP, 16 + 16 * i));
        e(A::mov(CPU, 0) | A::X);
        e(A::ldrx(PT, CPU, OFF(host) + 8 * H_RDP));
        for (u32 i = 0; i < 8; i += 2) e(A::pair(A::LDR, G0 + i, G0 + i + 1, CPU, i * 4));
        e(A::mem_at(A::LDR, 10, CPU, OFF(cpsr)));
        limm(A::AND, 10, 10, 0xf0000000);
        e(A::msr_nzcv(10));
        e(A::ldrx(BUD, CPU, OFF(budget)));
        e(A::BR | 1 << 5);
        stub[S_EXIT] = at;
        out(true);
        leave_code();
        stub[S_HEAD] = at;  // a block's own address follows the call
        e(A::mem_at(A::LDR, 9, 30, 0));
        e(A::mem_at(A::STR, 9, CPU, OFF(r[15])));
        go(stub[S_EXIT]);
        stub[S_SLOT] = at;
        e(A::ldrx(9, CPU, OFF(host) + 8 * H_SLOT));
        ldr_index(9, 9, 10);
        e(A::BR | 9 << 5);
        stub[S_MISS] = at;
        e(A::add_imm(A::ADD, 9, 10, 1));
        e(A::mem_at(A::STR, 9, CPU, OFF(link)));
        e(A::ldrx(9, CPU, OFF(host) + 8 * H_SLOT_KEY));
        e(0xB8607800 | 10 << 16 | 9 << 5 | 9);  // ldr w9, [x9, x10, lsl #2]
        limm(A::AND, 9, 9, ~1u);
        e(A::mem_at(A::STR, 9, CPU, OFF(r[15])));
        go(stub[S_EXIT]);
        // to the address in w0
        const u32 common = at;
        e(A::ldrx(9, CPU, OFF(host) + 8 * H_JT));
        e(A::ubfx(10, 0, 1, 16));
        e(A::dp(A::ADD | A::X, 9, 9, 10, A::LSL, 4));
        e(A::mem_at(A::LDR, 11, 9, 0));
        e(A::dp(A::EOR, 11, 11, 0));
        bind(cbnz(11), stub[S_EXIT]);
        e(A::ldrx(9, 9, 8));
        e(A::BR | 9 << 5);
        stub[S_DYN] = at;
        e(A::mem_at(A::LDR, 9, CPU, OFF(cpsr)));
        e(A::bfi(9, 0, 5, 1));
        e(A::mem_at(A::STR, 9, CPU, OFF(cpsr)));
        const u32 odd = tbnz(0, 0);
        stub[S_DYN_ARM] = at;
        limm(A::AND, 0, 0, ~3u);
        e(A::mem_at(A::STR, 0, CPU, OFF(r[15])));
        go(common);
        bind(odd);
        stub[S_DYN_THUMB] = at;
        limm(A::AND, 12, 0, ~1u);
        e(A::mem_at(A::STR, 12, CPU, OFF(r[15])));
        limm(A::ORR, 0, 12, 1);
        go(common);
        stub[S_INTERP] = at;  // its address and itself follow the call; the block ends with it
        e(A::pair(A::LDR, 10, 11, 30, 0));
        e(A::mem_at(A::STR, 10, CPU, OFF(r[15])));
        e(A::mem_at(A::STR, 11, CPU, OFF(raw)));
        out(true);
        e(A::mov(0, CPU) | A::X);
        e(A::ldrx(16, CPU, OFF(host) + 8 * F_EXEC));
        e(0xD63F0000 | 16 << 5);  // blr x16
        leave_code();
        // the memory that isn't plain: the next instruction's address and the cycles after this one follow the call
        u32 body[2];
        for (int store = 0; store < 2; store++) {
            body[store] = at;
            e(0x28C10000 | 11 << 10 | 30 << 5 | 10);  // ldp w10, w11, [x30], #8
            e(A::mem_at(A::STR, 10, CPU, OFF(r[15])));
            e(A::mem_at(A::STR, 11, CPU, OFF(ahead)));
            e(A::strx(BUD, CPU, OFF(budget)));
            e(A::mrs_nzcv(9));
            e(0xA9BF0000 | 30 << 10 | 31 << 5 | 9);  // stp x9, x30, [sp, #-16]!
            e(A::mov(0, CPU) | A::X);
            e(A::add_imm(A::ADD | A::X, 17, CPU, OFF(host)));
            ldr_index(16, 17, 16);
            e(0xD63F0000 | 16 << 5);
            e(0xA8C10000 | 30 << 10 | 31 << 5 | 9);  // ldp x9, x30, [sp], #16
            e(A::ldrx(BUD, CPU, OFF(budget)));
            e(A::msr_nzcv(9));
            if (store) e(A::mem_at(A::LDR, 11, CPU, OFF(ahead))), e(A::mem_at(A::LDR, 10, CPU, OFF(leave)));
            e(A::mem_at(A::STR, A::ZR, CPU, OFF(ahead)));
            if (store) {
                const u32 off = cbnz(10);
                e(A::RET);
                bind(off);
                e(A::dp(A::ADD | A::X, BUD, BUD, 11));
                go(stub[S_EXIT]);
            } else {
                e(A::RET);
            }
        }
        for (u32 f = 0; f < F_EXEC; f++) stub[S_FN + f] = at, e(A::movz(16, f)), go(body[f >= F_ST32]);
    }

    // ---------------------------------------------------------------- the search
    std::vector<u32> todo;
    void add_start(u32 key) {
        const u32 a = key & ~1u;
        if (!in_rom(a) || (!(key & 1) && (a & 2))) return;
        const u32 i = (a & 0x1ffffff) >> 1;
        u64 &w = starts[key & 1][i >> 6];
        if (w >> (i & 63) & 1) return;
        w |= 1ull << (i & 63);
        todo.push_back(0x08000000 | (a & 0x1ffffff) | (key & 1));
    }
    u32 rom32(u32 a) const { return ld<u32>(g.rom + (a & 0x1ffffff)); }
    void table(u32 from, u32 at_, u32 bit) {  // of jumps: addresses near the code
        for (u32 k = 0; k < 1024 && in_rom(at_ + 4 * k); k++) {
            const u32 t = rom32(at_ + 4 * k);
            if (!in_rom(t) || (t & (bit ? 1 : 3)) || t - from + 0x10000 > 0x20000) return;
            add_start(t | bit);
        }
    }
    void follow(u32 key) {
        u32 a = key & ~1u;
        const u32 bit = key & 1;
        u32 consts[8] = {}, nc = 0;
        Op before;
        for (;;) {
            if (!in_rom(a) || (a != (key & ~1u) && is_start(a | bit))) return;
            Op o = decode(a | bit);
            if (o.bad) return;
            if (o.kind == K_BL2 && before.prefix) o.kind = K_BRANCH, o.target = (before.immv + o.immv) & ~1u;
            if (o.kind == K_MEM && o.load && o.rn == 15 && o.imm && o.size == 4) {
                const u32 at_ = o.up ? o.pc_read + o.immv : o.pc_read - o.immv;
                if (in_rom(at_)) consts[nc++ & 7] = rom32(at_);
            }
            if (o.kind == K_BRANCH) add_start(o.target | (o.to_thumb ? 1 : 0));
            if (o.kind == K_BX && !o.interwork && bit)
                for (u32 c : consts)
                    if (c && !(c & 3) && in_rom(c) && c - a + 0x10000 <= 0x20000) table(a, c, 1);
            if (o.kind == K_MEM && o.rd == 15 && o.load && !o.imm && o.rn == 15) table(a, o.pc_read, 0);
            a += o.len;
            if (o.on) add_start(a | bit);
            if (o.ends && o.cond == 14) return;
            before = o;
        }
    }
    bool plausible(u32 key) const {  // does it read as a function, to its end?
        u32 a = key & ~1u;
        for (int n = 0; n < 400; n++) {
            if (!in_rom(a)) return false;
            const Op o = decode(a | (key & 1));
            if (o.bad || !o.raw) return false;
            a += o.len;
            if (o.ends && o.cond == 14 && !o.on) return true;
        }
        return false;
    }
    void search() {
        for (auto &s : starts) s.assign((g.rom_size >> 7) + 2, 0);
        auto run = [&] {
            while (!todo.empty()) {
                const u32 k = todo.back();
                todo.pop_back();
                follow(k);
            }
        };
        add_start(0x08000000);
        for (u32 k : learned) add_start(k);
        run();
        // how far the code goes
        u32 end = 0;
        for (u32 i = 0; i < starts[1].size(); i++)
            if (starts[0][i] | starts[1][i]) end = i * 128 + 0x10000;
        for (u32 i = 0; i + 4 <= g.rom_size; i += 4) {
            const u32 v = ld<u32>(g.rom + i);
            if (v >> 25 != 4 || !(v & 1) || !in_rom(v & ~1u)) continue;
            const u32 h = ld<u16>(g.rom + (v & 0x1fffffe));
            const bool push = (h & 0xfe00) == 0xb400;
            if (!push && (v & 0x1ffffff) > end) continue;
            if (is_start(v) || !plausible(v)) continue;
            add_start(v);
            run();
        }
    }

    bool open(const std::string &path) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        learned_path = path;
        learned = learned_read(path, ld<u32>(g.rom + 0xac));
        if (!code_alloc(mem)) return false;
        w = (u32 *)mem.rw, limit = (u32)(mem.size / 4);
        slot.resize(k_slots), slot_key.resize(k_slots), jt.resize(k_jt);
        code_begin(mem);
        make_stubs();
        search();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        const double s1 = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        searching = true;
        write_block(0x18), write_block(0x28);  // (the BIOS's own few)
        const u32 room = limit - (8u << 20) / 4;  // (the end is for what comes later)
        u64 n_ops = 0;
        bool full = false;
        for (size_t i = 0; i < starts[0].size() && !full; i++)
            for (u32 t = 0; t < 2; t++)
                for (u64 m = starts[t][i]; m && !full; m &= m - 1) {
                    u32 key = 0x08000000 | (u32)(i * 128 + 2 * __builtin_ctzll(m)) | t;
                    // (a long run is cut in several blocks: the rest are written after it)
                    while (!map.find(key)) {
                        if (at + k_room + fixes.size() * 3 > room || nslots + k_room > k_slots) {
                            full = true;
                            break;
                        }
                        write_block(key);
                        n_ops += ops.size();
                        const Op &last = ops.back();
                        if (last.ends && last.cond == 14) break;
                        key = (last.addr + last.len) | t;
                        if (!in_rom(key & ~1u) || is_start(key)) break;
                    }
                }
        join();
        searching = false;
        for (auto &s : starts) std::vector<u64>().swap(s);
        code_end(mem, 0, at * 4);
        code_keep(mem, (size_t)at * 4 + (10u << 20)), limit = (u32)(mem.size / 4);
        fixed = (u32)blocks.size(), fixed_at = at, fixed_slots = nslots;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        const double s2 = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        log("[rec] %u blocks, %llu instructions, %u KB of code in %.2f s (%.2f s of it looking for them); %u known from before%s\n", fixed,
            (unsigned long long)n_ops, at >> 8, s2, s1, (u32)learned.size(), full ? "; it doesn't all fit" : "");
        enter = (void (*)(Gba *, void *))(mem.rx + 4 * stub[S_ENTER]);
        install();
        forget();
        return true;
    }

    void install();  // the machine's pointers to all this
    void clear_jt() {
        for (JtEntry &x : jt) x = {~0u, 0, 0};
    }

    // ---------------------------------------------------------------- while the game runs
    static int page_index(u32 a) { return a >> 24 == 2 ? (a & 0x3ffff) >> 10 : a >> 24 == 3 ? 256 + ((a & 0x7fff) >> 10) : -1; }
    void protect(int p, bool on) {
        const bool ew = p < 256;
        const u32 base = (ew ? 0x02000000 : 0x03000000) >> 10, step = ew ? 256 : 32, off = ew ? p : p - 256;
        for (u32 i = off; i < 1u << 14; i += step) g.wrp[base + i] = on ? 0 : g.rdp[base + i];
    }
    void unlink(u32 n) {
        Block &b = blocks[n];
        map.put(b.key, KeyMap::none);
        JtEntry &x = jt[b.key >> 1 & (k_jt - 1)];
        if (x.key == b.key) x.key = ~0u;
        for (u32 s : late[n - fixed].in) slot[s] = rx(stub[S_MISS]);
        late[n - fixed].in.clear();
    }
    void kill(u32 n, int p) {
        Late &l = late[n - fixed];
        const u32 key = blocks[n].key;
        unlink(n);
        n_kill++;
        for (u32 i = l.lo >> 1 & 511, k = (l.hi - l.lo) >> 1; k; i++, k--) page[p].count[i]--;
        l.lo = l.hi = 0;
        // code written over again and again within a moment: better read than translated each time
        const u32 frame = (u32)g.s.frames;
        for (Kill &k : kills)
            if (k.key == key) {
                k.n = frame - k.frame < 8 ? k.n + 1 : 1, k.frame = frame;
                if (k.n > 8) map.put(key, k_banned), banned.push_back(key);
                return;
            }
        if (kills.size() > 256) kills.clear();
        kills.push_back({key, 1, frame});
    }
    void wrote(u32 a, u32 size) {
        const int p = page_index(a);
        if (p < 0) return;
        CodePage &pg = page[p];
        const u32 lo = a & 0x3ff, first = lo >> 1, last = (lo + size - 1) >> 1;
        bool hit = false;
        for (u32 i = first; i <= last; i++) hit |= pg.count[i] != 0;
        if (hit) {
            for (size_t i = 0; i < pg.blocks.size();) {
                const u32 n = pg.blocks[i];
                const Late &l = late[n - fixed];
                const u32 bl = l.lo & 0x3ff, bh = bl + (l.hi - l.lo);
                if (bl < lo + size && lo < bh) kill(n, p), pg.blocks[i] = pg.blocks.back(), pg.blocks.pop_back();
                else i++;
            }
            g.s.c.leave = 1;
        }
        if (pg.blocks.empty()) protect(p, false);
    }
    void forget() {  // everything that isn't the cartridge's
        for (u32 n = fixed; n < blocks.size(); n++) unlink(n);
        blocks.resize(fixed), late.clear();
        for (u32 k : banned) map.put(k, KeyMap::none);
        banned.clear(), kills.clear();
        at = fixed_at, nslots = fixed_slots;
        for (u32 i = 0; i < nslots; i++) slot[i] = rx(stub[S_MISS]);
        for (int p = 0; p < 288; p++)
            if (!page[p].blocks.empty()) page[p].blocks.clear(), memset(page[p].count, 0, sizeof page[p].count), protect(p, false);
        clear_jt();
    }
    u32 make(u32 key) {
        if (at + k_room > limit || nslots + 256 > k_slots) forget(), n_flush++;
        const u32 from = at;
        code_begin(mem);
        const u32 n = write_block(key);
        join();
        code_end(mem, from * 4, (at - from) * 4);
        n_late++;
        Late l;
        const int p = page_index(key);
        if (p >= 0) {
            l.lo = ops.front().addr, l.hi = ops.back().addr + ops.back().len;
            CodePage &pg = page[p];
            if (pg.blocks.empty()) protect(p, true);
            pg.blocks.push_back(n);
            for (u32 i = l.lo >> 1 & 511, k = (l.hi - l.lo) >> 1; k; i++, k--) pg.count[i]++;
        } else if (key >> 25 == 4) {
            learned.push_back(key);
        }
        late.push_back(l);
        return n;
    }

    void run() {
        ArmCpu &c = g.s.c;
        if (g.s.frames >= ban_until) {
            ban_until = g.s.frames + 512;
            for (u32 k : banned) map.put(k, KeyMap::none);
            banned.clear(), kills.clear();
        }
        const bool one = g.after;
        if (!one) arrived = false;
        do {
            const u32 pc = c.r[15], key = pc | (c.cpsr >> 5 & 1);
            const u32 link = c.link;
            c.link = 0;
            const u32 *f = map.find(key);
            u32 n = f ? *f : KeyMap::none;
            if (n == KeyMap::none) {
                if (!arrived) {  // the next block isn't far
                    arm_step(g), g.n_interp++;
                    arrived = c.r[15] != pc + ((key & 1) ? 2 : 4);
                    continue;
                }
                const u32 r = key >> 24;
                if (r != 6 && gba_code(g, key & ~1u)) {
                    const u64 flushes = n_flush;
                    n = make(key);
                    if (flushes != n_flush) continue;
                }
            }
            if (n >= k_banned) {
                n_lost++;
                arm_step(g), g.n_interp++;
                continue;
            }
            const Block &b = blocks[n];
            if (!one) {
                if (link && slot_key[link - 1] == key) {
                    slot[link - 1] = rx(b.entry);
                    if (n >= fixed) late[n - fixed].in.push_back(link - 1);
                }
                jt[key >> 1 & (k_jt - 1)] = {key, 0, rx(b.entry)};
            }
            if ((s64)b.bound > c.budget) {  // up to the event
                while (c.budget > 0 && !c.leave) arm_step(g), g.n_interp++;
                break;
            }
            n_enter++;
            enter(&g, mem.rx + 4 * (size_t)b.entry);
            arrived = true;
        } while (c.budget > 0 && !c.leave && !one);
    }
};

// ---------------------------------------------------------------- what the translated code calls
namespace {
u32 f_ld32(Gba *g, u32 a) {
    const u32 v = gba_rd32(*g, a), rot = (a & 3) * 8;
    return rot ? v >> rot | v << (32 - rot) : v;
}
u32 f_ld16(Gba *g, u32 a) {
    const u32 v = gba_rd16(*g, a);
    return a & 1 ? v >> 8 | v << 24 : v;
}
u32 f_lds16(Gba *g, u32 a) { return a & 1 ? (u32)(s32)(s8)gba_rd8(*g, a) : (u32)(s32)(s16)gba_rd16(*g, a); }
u32 f_ld8(Gba *g, u32 a) { return gba_rd8(*g, a); }
u32 f_lds8(Gba *g, u32 a) { return (u32)(s32)(s8)gba_rd8(*g, a); }
void f_ldm(Gba *g, u32 a, u32 n) {
    for (u32 i = 0; i < n; i++) g->s.c.buf[i] = gba_rd32(*g, a + 4 * i);
}
void f_stm(Gba *g, u32 a, u32 n) {
    u32 v[16];
    memcpy(v, g->s.c.buf, sizeof v);
    for (u32 i = 0; i < n; i++) gba_wr32(*g, a + 4 * i, v[i]);
}
void f_st32(Gba *g, u32 a, u32 v) { gba_wr32(*g, a, v); }
void f_st16(Gba *g, u32 a, u32 v) { gba_wr16(*g, a, v & 0xffff); }
void f_st8(Gba *g, u32 a, u32 v) { gba_wr8(*g, a, v & 0xff); }
void f_exec(Gba *g) { arm_exec(*g, g->s.c.raw, g->s.c.cpsr & T_BIT); }
}  // namespace

void GbaRec::install() {
    const void *const fn[F_COUNT] = {(void *)f_ld32, (void *)f_ld16, (void *)f_lds16, (void *)f_ld8, (void *)f_lds8, (void *)f_ldm,
                                     (void *)f_st32, (void *)f_st16, (void *)f_st8,   (void *)f_stm, (void *)f_exec};
    u64 *h = g.s.c.host;
    for (int i = 0; i < F_COUNT; i++) h[i] = (u64)(uintptr_t)fn[i];
    h[H_RDP] = (u64)(uintptr_t)g.rdp, h[H_WRP] = (u64)(uintptr_t)g.wrp;
    h[H_SLOT] = (u64)(uintptr_t)slot.data(), h[H_SLOT_KEY] = (u64)(uintptr_t)slot_key.data(), h[H_JT] = (u64)(uintptr_t)jt.data();
    g.s.c.link = 0;
}

void rec_gba_open(Gba &g, const std::string &learned) {
    rec_gba_close(g);
    GbaRec *r = new GbaRec(g);
    if (r->open(learned)) g.rec = r;
    else delete r;
}
void rec_gba_close(Gba &g) {
    if (!g.rec) return;
    if (g.rec->n_late) learned_write(g.rec->learned_path, ld<u32>(g.rom + 0xac), g.rec->learned);
    code_free(g.rec->mem);
    delete g.rec;
    g.rec = nullptr;
}
void rec_gba_wrote(Gba &g, u32 a, u32 size) {
    if (g.rec) g.rec->wrote(a, size);
}
void rec_gba_forget(Gba &g) {
    if (g.rec) g.rec->forget(), g.rec->install();
}
void rec_gba_here(Gba &g) {
    if (g.rec) code_here(g.rec->mem, (size_t)g.rec->at * 4);
}
bool rec_gba_run(Gba &g) {
    if (!g.rec) return false;
    g.rec->run();
    return true;
}
void rec_gba_dump(Gba &g, u32 key, const char *path) {
    const u32 *b = g.rec ? g.rec->map.find(key) : nullptr;
    FILE *f = b ? fopen(path, "wb") : nullptr;
    if (!f) return;
    fwrite(g.rec->w + g.rec->blocks[*b].entry - 2, 4, 400, f);
    fclose(f);
}
void rec_gba_stats(Gba &g) {
    if (!g.rec) return;
    const GbaRec &r = *g.rec;
    log("[rec] %llu entries, %llu blocks made late (%u of the cartridge), %llu written over, %llu times emptied, %llu instructions with no block\n",
        (unsigned long long)r.n_enter, (unsigned long long)r.n_late, (u32)r.learned.size(), (unsigned long long)r.n_kill, (unsigned long long)r.n_flush,
        (unsigned long long)r.n_lost);
}

}  // namespace gbx
