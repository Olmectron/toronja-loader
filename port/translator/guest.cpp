#if defined(RECOMP_UNIVERSAL) || defined(TRANSLATOR_PC)
#include "guest.h"

#include <algorithm>
#include <cstring>

#include "cro.h"

namespace translator {

const u8 cond_reads[16] = {ZF, ZF, CF, CF, NF, NF, VF, VF, CF | ZF, CF | ZF, NF | VF, NF | VF, ZF | NF | VF, ZF | NF | VF, 0, 0};

void Image::set(const u8 *code, u32 code_size, u32 text, u32 text_size, u32 text_pages, u32 ro, u32 ro_size, u32 data, u32 data_size,
                const Range *added, u32 added_count) {
    auto add = [&](u32 addr, u32 size, bool writable, bool is_text) {
        const u32 off = addr - text;
        segs.push_back({addr, size, code + std::min(off, code_size), off >= code_size ? 0 : std::min(size, code_size - off), writable, is_text, 0});
    };
    entry = text;
    add(text, text_size, false, true);
    // what follows the text's last instruction in its last page, when it isn't zeros: code a patch put there (image.py text_tail)
    const u32 hi = std::min(code_size, text_pages * 0x1000);
    u32 end = hi;
    while (end > text_size && !code[end - 1]) end--;
    if (end > text_size) add(text + text_size, (end - text_size + 3) & ~3u, false, true);
    add(ro, ro_size, false, false);
    u32 at = data;
    for (u32 k = 0; k < added_count; k++) {
        if (added[k].lo < at || added[k].hi > data + data_size || added[k].lo >= added[k].hi) continue;
        if (added[k].lo > at) add(at, added[k].lo - at, true, false);
        add(added[k].lo, added[k].hi - added[k].lo, false, true);
        at = added[k].hi;
    }
    if (at < data + data_size) add(at, data + data_size - at, true, false);
    number();
}

void Image::number() {
    std::sort(segs.begin(), segs.end(), [](const Segment &a, const Segment &b) { return a.addr < b.addr; });
    slots = 0;
    for (Segment &s : segs)
        if (s.text) s.slot = slots, slots += (s.size / 2 + 3) & ~1u;
}

void Image::add(const CroSet &cros) {
    for (Segment &s : segs)  // (the words that change: in a copy)
        own.emplace_back(s.data, s.data + s.len), s.data = own.back().data();
    for (const Cro &m : cros.mods)
        for (size_t k = 0; k < m.segs.size(); k++) {
            const auto &[off, size, type] = m.segs[k];
            if (!size) continue;
            own.emplace_back(size);
            if (type != 3 && off < m.d.size()) memcpy(own.back().data(), &m.d[off], std::min<size_t>(size, m.d.size() - off));
            segs.push_back({m.seg_addr[k], size, own.back().data(), size, type >= 2, !type, 0});
        }
    number();
    for (const auto &[a, v] : cros.patches) {
        const Segment *s = seg_of(a);
        if (s && a - s->addr + 4 <= s->len) memcpy(const_cast<u8 *>(s->data) + (a - s->addr), &v, 4);
    }
    changing = cros.changing;
}

bool Image::read32(u32 a, u32 &v) const {
    const Segment *s = seg_of(a);
    if (!s || a - s->addr + 4 > s->len) return false;
    return memcpy(&v, s->data + (a - s->addr), 4), true;
}

bool Image::read16(u32 a, u32 &v) const {
    const Segment *s = seg_of(a);
    if (!s || a - s->addr + 2 > s->len) return false;
    const u8 *p = s->data + (a - s->addr);
    return v = p[0] | p[1] << 8, true;
}

bool Image::read8(u32 a, u32 &v) const {
    const Segment *s = seg_of(a);
    if (!s || a - s->addr >= s->len) return false;
    return v = s->data[a - s->addr], true;
}

bool Image::ro_read(u32 a, u32 &v) const {
    if (a & 3) return false;
    const Segment *s = seg_of(a);
    return s && !s->writable && read32(a, v) && !changing.count(a) && !switching.count(a);
}

namespace {

struct Dec {
    Ins &i;
    const u32 w;
    void R(int n) {
        if (n < 15) i.rd |= 1ull << n;
    }
    void W(int n) {
        if (n == 15) i.kind = JMP;
        else if (n < 15) i.wr |= 1ull << n;
    }
    void RS(int n) {
        if (n < 32) i.rd |= 1ull << (16 + n);
    }
    void WS(int n) {
        if (n < 32) i.wr |= 1ull << (16 + n);
    }
    void RV(bool dbl, int n) {
        if (dbl) RS(2 * n), RS(2 * n + 1);
        else RS(n);
    }
    void WV(bool dbl, int n) {
        if (dbl) WS(2 * n), WS(2 * n + 1);
        else WS(n);
    }
    u32 at(int lo, int n) const { return w >> lo & ((1u << n) - 1); }
    void udf() { i.kind = UDF; }

    // the value of a register shifted by a constant; whether it has a carry out
    bool shift(int rm, int t, int n, bool need_c = false) {
        if (t != 1 || n || need_c) R(rm);  // (lsr #32 is 0 whatever the register holds)
        if (t == 3 && n == 0) i.flags_rd |= CF;
        return t || n;
    }

    void dp() {
        const int op = at(21, 4), rn = at(16, 4), rd = at(12, 4);
        const bool test = op >= 8 && op <= 11, logical = (op & 7) < 2 || op >= 12;
        const bool S = at(20, 1) && !(rd == 15 && !test), need_c = S && logical;
        bool carry = false;
        if (at(25, 1)) {
            carry = at(8, 4);
        } else if (!at(4, 1)) {
            carry = shift(w & 15, at(5, 2), at(7, 5), need_c);
        } else {
            R(w & 15), R(at(8, 4));
            if (need_c) i.flags_rd |= CF;
            carry = true;
        }
        if (op != 13 && op != 15) R(rn);
        if (op >= 5 && op <= 7) i.flags_rd |= CF;
        if (S) i.flags_wr |= logical ? (NF | ZF | (carry ? CF : 0)) : ALL;
        if (!test) W(rd);
        if (i.kind == JMP && op == 13 && !at(25, 1) && !(w & 0xFF0) && (w & 15) == 14) i.ret = true;
    }

    void ldst(const Image &img) {
        const bool I = at(25, 1), P = at(24, 1), U = at(23, 1), b = at(22, 1), wb = at(21, 1), L = at(20, 1);
        const int rn = at(16, 4), rd = at(12, 4);
        if (!I && rn == 15 && P && !wb && L) {
            i.lit = i.addr + 8 + (U ? (w & 0xFFF) : 0u - (w & 0xFFF)), i.has_lit = true;
            u32 v;
            if (!b && img.ro_read(i.lit, v)) return W(rd);
        }
        if (I) shift(w & 15, at(5, 2), at(7, 5));
        R(rn);
        if (!L) R(rd), i.save = !b && rn == 13;
        if (!P || wb) W(rn);
        if (L) {
            W(rd);
            if (rd == 15 && rn == 13 && !P) i.ret = true;
        }
    }

    void extra_ldst() {
        const bool P = at(24, 1), wb = at(21, 1), L = at(20, 1);
        const int rn = at(16, 4), rd = at(12, 4), sh = at(5, 2);
        if (sh >= 2 && !L && rd == 15) return udf();
        if (!at(22, 1)) R(w & 15);
        R(rn);
        if (!P || wb) W(rn);
        if (L) W(rd);
        else if (sh == 1) R(rd);
        else if (sh == 2) W(rd), W(rd + 1);
        else R(rd), R(rd + 1);
    }

    void ldm() {
        const bool wb = at(21, 1), L = at(20, 1);
        const int rn = at(16, 4);
        const u32 regs = w & 0xFFFF;
        if (!regs) return udf();
        R(rn);
        for (int r = 0; r < 16; r++)
            if (regs >> r & 1) L ? W(r) : R(r);
        if (wb && !(L && regs >> rn & 1)) W(rn);
        if (L && regs >> 15 && rn == 13) i.ret = true;
        i.save = !L && wb && rn == 13;
    }

    void mul() {
        const int op = at(21, 3), rd = at(16, 4), rn = at(12, 4);
        if (op == 3) return udf();
        R(w & 15), R(at(8, 4));
        if (op == 1 || op == 2) R(rn);
        if (op == 2 || op == 5 || op == 7) R(rd), R(rn);
        if (op != 2 && at(20, 1)) i.flags_wr |= NF | ZF;
        if (op >= 2) W(rn);
        W(rd);
    }

    void misc() {
        const int op = at(21, 2), op2 = at(4, 4), rd = at(12, 4), rn = at(16, 4), rm = w & 15;
        if (op2 == 0) {
            if (op & 1) return R_msr(rm);
            if (!at(22, 1)) i.flags_rd |= ALL;
            return W(rd);
        }
        if (op == 1 && (op2 == 1 || op2 == 2)) {
            R(rm), i.kind = JMP, i.ret = op2 == 1 && rm == 14;
        } else if (op2 == 1 && op == 3) {
            R(rm), W(rd);
        } else if (op2 == 3 && op == 1) {
            R(rm), i.kind = ICALL, i.wr |= 1 << 14, i.link = i.addr + 4;
        } else if (op2 == 5) {
            R(rm), R(rn), W(rd);
        } else if ((op2 & 9) == 8) {
            R(rm), R(at(8, 4));
            if (op == 0 || (op == 1 && !at(5, 1))) R(rd);
            if (op == 2) R(rn), R(rd), W(rd);
            W(rn);
        } else {
            udf();
        }
    }

    void R_msr(int rm) {  // rm -1: a constant
        if (at(22, 1)) return;
        if (rm >= 0) R(rm);
        if (at(19, 1)) i.flags_wr |= ALL;
    }

    void sync() {
        const int op = at(20, 5), rd = at(12, 4), rm = w & 15;
        if (op != 0x10 && op != 0x14 && op < 0x18) return udf();
        R(at(16, 4));
        if (op < 0x18 || !(op & 1)) R(rm);
        if (op == 0x1A) R(rm + 1);
        W(rd);
        if (op == 0x1B) W(rd + 1);
    }

    void media() {
        const int op1 = at(20, 8), op2 = at(5, 3), rn = at(16, 4), rd = at(12, 4), rs = at(8, 4), rm = w & 15;
        const bool ext = op1 == 0x68 || (op1 >= 0x6A && op1 <= 0x6C) || op1 == 0x6E || op1 == 0x6F;
        const bool sat = op1 == 0x6A || op1 == 0x6B || op1 == 0x6E || op1 == 0x6F;
        if (op1 >= 0x61 && op1 <= 0x67 && op1 & 3 && op2 != 5 && op2 != 6) {
            R(rn), R(rm), W(rd);
        } else if (op1 == 0x68 && !(op2 & 1)) {
            R(rn), R(rm), W(rd);
        } else if (ext && op2 == 3) {
            R(rm), R(rn), W(rd);
        } else if (op1 == 0x68 && op2 == 5) {
            R(rn), R(rm), W(rd);
        } else if ((sat && !(op2 & 1)) || ((op1 == 0x6A || op1 == 0x6E) && op2 == 1) || (op1 == 0x6B && (op2 == 1 || op2 == 5)) ||
                   (op1 == 0x6F && op2 == 5)) {
            R(rm), W(rd);
        } else if ((op1 == 0x70 && op2 < 4) || (op1 == 0x75 && (op2 < 2 || op2 >= 6)) || (op1 == 0x78 && op2 == 0)) {
            R(rm), R(rs), R(rd), W(rn);
        } else if (op1 == 0x74 && op2 < 4) {
            R(rm), R(rs), R(rd), R(rn), W(rd), W(rn);
        } else {
            udf();
        }
    }

    static int sreg(int v, int b) { return v << 1 | b; }

    void vfp_dp(bool vec) {
        const bool dbl = at(8, 1), op = at(6, 1);
        const int opc1 = w >> 20 & 0xB, Vd = at(12, 4), Vn = at(16, 4), Vm = w & 15, Db = at(22, 1), Nb = at(7, 1), Mb = at(5, 1);
        int d = Vd, n = Vn, m = Vm;
        if (dbl) {
            const bool cvt = opc1 == 0xB && op, s_dst = cvt && (Vn == 7 || Vn == 12 || Vn == 13), s_src = cvt && Vn == 8;
            if ((Db && !s_dst) || (Mb && !s_src) || (Nb && opc1 != 0xB)) return udf();
        } else {
            d = sreg(Vd, Db), n = sreg(Vn, Nb), m = sreg(Vm, Mb);
        }
        const int bank = vfp_bank(dbl);
        auto elems = [&](bool unary, bool reads_d) {
            auto one = [&](int dk, int nk, int mk) {
                if (!unary) RV(dbl, nk);
                RV(dbl, mk);
                if (reads_d) RV(dbl, dk);
                WV(dbl, dk);
            };
            one(d, n, m);
            if (!vec || d < bank) return;
            for (int stride = 1; stride <= 2; stride++)
                for (int ln = 2; ln * stride <= bank; ln++)
                    for (int k = 0; k < ln; k++)
                        one(vfp_step(d, k * stride, bank), vfp_step(n, k * stride, bank), m < bank ? m : vfp_step(m, k * stride, bank));
        };
        if (opc1 != 0xB) {
            if (opc1 > 8 || (opc1 == 8 && op)) return udf();
            return elems(false, opc1 < 2);
        }
        const int opc2 = Vn, opc3 = at(6, 2);
        if (!(opc3 & 1)) return udf();
        if (opc2 < 2) return elems(true, false);
        if (opc2 == 4 || opc2 == 5) {
            RV(dbl, d);
            if (opc2 == 4) RV(dbl, m);
        } else if (opc2 == 7 && opc3 == 3) {
            if (dbl) RV(true, Vm), WS(sreg(Vd, Db));
            else RS(m), WV(true, Vd);
        } else if (opc2 == 8) {
            RS(sreg(Vm, Mb)), WV(dbl, dbl ? Vd : d);
        } else if (opc2 == 12 || opc2 == 13) {
            RV(dbl, m), WS(sreg(Vd, Db));
        } else {
            udf();
        }
    }

    void vfp_xfer() {
        const bool L = at(20, 1);
        const int opc1 = at(21, 3), rt = at(12, 4), cp = at(8, 4), Vn = at(16, 4), N = at(7, 1);
        if ((cp == 10 && opc1 == 0) || (cp == 11 && opc1 < 2)) {
            const int sn = cp == 10 ? sreg(Vn, N) : 2 * Vn + opc1;
            if (!L) return R(rt), WS(sn);
            if (cp == 10 && rt == 15) return;
            RS(sn), W(rt);
        } else if (cp == 10 && opc1 == 7) {
            if (!L) {
                if (Vn == 1) R(rt);
            } else if (Vn == 1 && rt == 15) {
                i.flags_wr |= ALL;
            } else {
                W(rt);
            }
        } else {
            udf();
        }
    }

    void vfp_ldst() {
        const bool P = at(24, 1), U = at(23, 1), wb = at(21, 1), L = at(20, 1), dbl = at(8, 1);
        const int rn = at(16, 4), Vd = at(12, 4), imm8 = w & 0xFF, first = dbl ? 2 * Vd : sreg(Vd, at(22, 1));
        const bool one = P && !wb;
        const int n = one ? (dbl ? 2 : 1) : dbl ? imm8 & ~1 : imm8;
        if (!one && (!n || first + n > 32 || P == U)) return udf();
        R(rn);
        for (int k = 0; k < n; k++) L ? WS(first + k) : RS(first + k);
        if (one) return;
        if (wb) W(rn);
        i.save = !L && rn == 13 && wb;
    }

    void vfp_xfer64() {
        const bool L = at(20, 1);
        const int rt2 = at(16, 4), rt = at(12, 4), cp = at(8, 4), Vm = w & 15, a = cp == 11 ? 2 * Vm : sreg(Vm, at(5, 1));
        if (L) RS(a), RS(a + 1), W(rt), W(rt2);
        else R(rt), R(rt2), WS(a), WS(a + 1);
    }

    void cp15() {
        const bool L = at(20, 1);
        const int crn = at(16, 4), rt = at(12, 4);
        if (L && ((crn == 13 && !(w & 15) && at(5, 3) == 3 && !at(21, 3)) || crn == 0)) W(rt);
        else if (L || crn != 7) udf();
    }

    void uncond() {
        i.cond = 14;
        if (at(25, 3) == 5) {
            i.target = (i.addr + 8 + (sx(w & 0xFFFFFF, 24) << 2 | at(24, 1) << 1)) | 1;
            i.kind = CALL, i.link = i.addr + 4, i.wr |= 1 << 14;
            return;
        }
        if ((w & 0x0D700000) == 0x05500000 || w == 0xF57FF01F || (w & 0xFFFFFFF0) == 0xF57FF040 || (w & 0xFFFFFFF0) == 0xF57FF050 ||
            (w & 0xFFFFFFF0) == 0xF57FF060 || (w & 0xFFF10020) == 0xF1000000 || (w & 0xFFFFFDFF) == 0xF1010000)
            return;
        udf();
    }

    void arm(const Image &img) {
        i.cond = w >> 28;
        if (i.cond == 15) return uncond();
        const bool misc_space = at(23, 2) == 2 && !at(20, 1);
        switch (at(25, 3)) {
        case 0:
            if ((w & 0x90) == 0x90) return at(5, 2) ? extra_ldst() : at(24, 1) ? sync() : mul();
            return misc_space ? misc() : dp();
        case 1:
            if (!misc_space) return dp();
            if (!at(21, 1)) return udf();
            if (at(16, 4) || at(22, 1)) R_msr(-1);
            return;
        case 2: return ldst(img);
        case 3: return at(4, 1) ? media() : ldst(img);
        case 4: return ldm();
        case 5:
            i.target = i.addr + 8 + ((u32)sx(w & 0xFFFFFF, 24) << 2);
            if (at(24, 1)) i.kind = CALL, i.link = i.addr + 4, i.wr |= 1 << 14;
            else i.kind = B;
            return;
        case 6:
            if (at(8, 4) != 10 && at(8, 4) != 11) return udf();
            return at(21, 7) == 0x62 ? vfp_xfer64() : vfp_ldst();
        default:
            if (at(24, 1)) return i.kind = SVC, i.imm = w & 0xFFFFFF, (void)0;
            if (at(8, 4) == 10 || at(8, 4) == 11) return at(4, 1) ? vfp_xfer() : vfp_dp(img.in_vec(i.addr));
            return at(8, 4) == 15 && at(4, 1) ? cp15() : udf();
        }
    }

    void thumb(u32 hw2) {
        const int rd = w & 7, rm = at(3, 3);
        const u32 top = w >> 12;
        if (w >> 13 == 0) {
            const int op = at(11, 2);
            R(rm);
            if (op == 3) {
                if (!at(10, 1)) R(at(6, 3));
                i.flags_wr = ALL;
            } else {
                i.flags_wr = NF | ZF | (op || at(6, 5) ? CF : 0);
            }
            return W(rd);
        }
        if (w >> 13 == 1) {
            const int op = at(11, 2), r = at(8, 3);
            if (op) R(r);
            i.flags_wr = op ? ALL : NF | ZF;
            if (op != 1) W(r);
            return;
        }
        if (w >> 10 == 0x10) {
            const int op = at(6, 4);
            const bool shift = (op >= 2 && op <= 4) || op == 7;
            R(rm);
            if (op != 9) R(rd);
            if (shift || op == 5 || op == 6) i.flags_rd = CF;
            i.flags_wr = shift ? NF | ZF | CF : (op == 5 || op == 6 || (op >= 9 && op <= 11)) ? ALL : NF | ZF;
            if (op != 8 && op != 10 && op != 11) W(rd);
            return;
        }
        if (w >> 10 == 0x11) {
            const int op = at(8, 2), hd = (at(4, 4) & 8) | rd, hm = at(3, 4);
            R(hm);
            if (op == 0) return R(hd), W(hd);
            if (op == 1) return R(hd), i.flags_wr = ALL, (void)0;
            if (op == 2) return W(hd), i.ret = hd == 15 && hm == 14, (void)0;
            if (at(7, 1)) i.kind = ICALL, i.link = i.addr + 2, i.wr |= 1 << 14;
            else i.kind = JMP, i.ret = hm == 14;
            return;
        }
        if (w >> 11 == 9) return i.lit = ((i.addr + 4) & ~3u) + (w & 0xFF) * 4, i.has_lit = true, W(at(8, 3));
        if (top == 5) return R(rm), R(at(6, 3)), at(9, 3) < 3 ? R(rd) : W(rd);
        if (w >> 13 == 3 || top == 8) return R(rm), at(11, 1) ? W(rd) : R(rd);
        if (top == 9) return R(13), at(11, 1) ? W(at(8, 3)) : R(at(8, 3));
        if (top == 10) {
            if (at(11, 1)) R(13);
            return W(at(8, 3));
        }
        if (top == 11) {
            const int sub = at(8, 4);
            if (sub == 0) return R(13), W(13);
            if (sub == 2) return R(rm), W(rd);
            if (sub == 10) return at(6, 2) == 2 ? udf() : (R(rm), W(rd));
            if (at(9, 2) == 2) {
                R(13), W(13);
                const bool pop = at(11, 1);
                for (int r = 0; r < 8; r++)
                    if (w >> r & 1) pop ? W(r) : R(r);
                if (at(8, 1)) pop ? (W(15), i.ret = true, (void)0) : R(14);
                i.save = !pop;
                return;
            }
            if (sub != 14 && ((w & 0xFFE8) == 0xB660 || (w & 0xFFF7) == 0xB650)) return;
            return udf();
        }
        if (top == 12) {
            const int rn = at(8, 3);
            const bool L = at(11, 1);
            if (!(w & 0xFF)) return udf();
            R(rn);
            for (int r = 0; r < 8; r++)
                if (w >> r & 1) L ? W(r) : R(r);
            if (!(L && w >> rn & 1)) W(rn);
            return;
        }
        if (top == 13) {
            const int c = at(8, 4);
            if (c == 15) return i.kind = SVC, i.imm = w & 0xFF, (void)0;
            if (c == 14) return udf();
            i.cond = c, i.kind = B, i.target = i.addr + 4 + ((u32)sx(w & 0xFF, 8) << 1);
            return;
        }
        if (w >> 11 == 28) return i.kind = B, i.target = i.addr + 4 + ((u32)sx(w & 0x7FF, 11) << 1), (void)0;
        if (w >> 11 == 30 && (hw2 >> 11 == 31 || hw2 >> 11 == 29)) {
            const u32 t = i.addr + 4 + ((u32)sx(w & 0x7FF, 11) << 12) + ((hw2 & 0x7FF) << 1);
            i.size = 4, i.kind = CALL, i.link = i.addr + 4, i.wr |= 1 << 14;
            i.target = hw2 >> 11 == 31 ? t | 1 : t & ~3u;
            return;
        }
        udf();
    }
};

}  // namespace

void decode_arm(Ins &i, u32 addr, u32 w, const Image &img) {
    i = Ins();
    i.addr = addr, i.word = w;
    Dec{i, w}.arm(img);
}

void decode_thumb(Ins &i, u32 addr, u32 hw, u32 hw2, const Image &img) {
    i = Ins();
    i.addr = addr, i.word = hw, i.size = 2, i.thumb = true;
    Dec{i, hw}.thumb(hw2);
    (void)img;
}

}  // namespace translator
#endif
