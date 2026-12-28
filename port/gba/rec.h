// What the two translators (rec_gba.cpp, rec_gb.cpp) share: memory for code, writing instructions into it, and a table of blocks.
#pragma once
#include "common.h"

#include "../translator/a64.h"

#include <stdlib.h>

namespace gbx {
namespace A = translator::a64;

// ---- memory for code. What is written at rw runs at rx (code_end sends it there)
struct CodeMem {
    u8 *rw = nullptr, *rx = nullptr;
    size_t size = 0;
    int mode = 0;  // 0: written through rw while rx runs; 1: rx unmapped meanwhile (the Switch's older way); 2: rw is a copy (the Switch 2)
    void *host = nullptr;
    size_t from = 0;  // where it begins in the piece the system gave
    int piece = 0;
};
bool code_alloc(CodeMem &m);
void code_keep(CodeMem &m, size_t size);  // the rest is for others
void code_free(CodeMem &m);
bool code_alone();  // only one may run while another writes there (the whole memory changes from one to the other)
void code_quit();  // at the program's end
void code_begin(CodeMem &m);
void code_end(CodeMem &m, size_t at, size_t n);
void code_here(const CodeMem &m, size_t n);  // this thread is about to run what another one wrote: nothing older of there may be left in its core

// ---- a table by key (an address, with something in its low bits): open addressing
struct KeyMap {
    struct E {
        u32 key, v;
    };
    std::vector<E> t;
    u32 used = 0;
    static constexpr u32 none = ~0u;
    KeyMap() { clear(); }
    void clear() { t.assign(1024, {none, 0}), used = 0; }
    static u32 hash(u32 k) { return (u32)((k * 0x9e3779b97f4a7c15ull) >> 32); }
    const u32 *find(u32 key) const {
        const u32 m = (u32)t.size() - 1;
        for (u32 i = hash(key) & m;; i = (i + 1) & m) {
            if (t[i].key == key) return t[i].v == none ? nullptr : &t[i].v;
            if (t[i].key == none) return nullptr;
        }
    }
    void put(u32 key, u32 v) {  // (v none: taken away)
        if (used * 2 >= t.size()) {
            std::vector<E> old(t.size() * 2, {none, 0});
            old.swap(t);
            used = 0;
            for (const E &e : old)
                if (e.key != none && e.v != none) put(e.key, e.v);
        }
        const u32 m = (u32)t.size() - 1;
        for (u32 i = hash(key) & m;; i = (i + 1) & m) {
            if (t[i].key == none) t[i].key = key, used++;
            if (t[i].key == key) return void(t[i].v = v);
        }
    }
};

// ---- instructions, a word after another from `at`
struct Asm {
    u32 *w = nullptr;  // the code memory (rw)
    u32 at = 0, limit = 0;

    void e(u32 x) { w[at++] = x; }
    void mov_const(u32 d, u32 v) {
        if (v <= 0xffff) e(A::movz(d, v));
        else if (!(v & 0xffff)) e(A::movz(d, v >> 16, 1));
        else if (~v <= 0xffff) e(A::movn(d, ~v));
        else if (A::bitmask(v) != ~0u) e(A::logic_imm(A::ORR, d, A::ZR, v));
        else e(A::movz(d, v & 0xffff)), e(A::movk(d, v >> 16, 1));
    }
    void limm(u32 op, u32 d, u32 n, u32 v) {
        if (A::bitmask(v) == ~0u) abort();
        e(A::logic_imm(op, d, n, v));
    }
    // a branch whose place isn't known yet: the instruction's index, bound later
    u32 bcond(u32 cond) { return e(A::BCOND | cond), at - 1; }
    u32 cbz(u32 r, bool x = false) { return e(A::CBZ | (x ? A::X : 0) | r), at - 1; }
    u32 cbnz(u32 r) { return e(A::CBNZ | r), at - 1; }
    u32 tbz(u32 r, u32 bit) { return e(0x36000000 | (bit >> 5) << 31 | (bit & 31) << 19 | r), at - 1; }
    u32 tbnz(u32 r, u32 bit) { return e(0x37000000 | (bit >> 5) << 31 | (bit & 31) << 19 | r), at - 1; }
    u32 jump() { return e(A::B_), at - 1; }
    void bind(u32 from, u32 to) {
        const s32 d = (s32)to - (s32)from;
        u32 x = w[from];
        if ((x & 0x7c000000) == 0x14000000) x = (x & 0xfc000000) | (d & 0x3ffffff);
        else if ((x & 0x7e000000) == 0x36000000) x = (x & ~(0x3fffu << 5)) | (d & 0x3fff) << 5;
        else x = (x & ~(0x7ffffu << 5)) | (d & 0x7ffff) << 5;
        w[from] = x;
    }
    void bind(u32 from) { bind(from, at); }
    void go(u32 to) { e(A::B_), bind(at - 1, to); }
    void call(u32 to) { e(A::BL), bind(at - 1, to); }
    void ldr_index(u32 d, u32 base, u32 i) { e(0xF8607800 | i << 16 | base << 5 | d); }  // ldr xd, [xbase, xi, lsl #3]
    void bfix(u32 d, u32 n, u32 bits) { e(0xB3400000 | (bits - 1) << 10 | n << 5 | d); }  // the low bits of d, from n's
    // x21 (the budget) by a constant
    void add_x(u32 d, u32 n, s32 v) {
        if (v > 0) {
            if (v >= 4096) e(A::add_imm(A::ADD | A::X, d, n, (u32)v & ~4095u)), n = d;
            if (v & 4095) e(A::add_imm(A::ADD | A::X, d, n, (u32)v & 4095));
        } else if (v < 0) {
            v = -v;
            if (v >= 4096) e(A::add_imm(A::SUB | A::X, d, n, (u32)v & ~4095u)), n = d;
            if (v & 4095) e(A::add_imm(A::SUB | A::X, d, n, (u32)v & 4095));
        }
    }
};

std::vector<u32> learned_read(const std::string &path, u32 id);  // the keys a past session learned
void learned_write(const std::string &path, u32 id, const std::vector<u32> &keys);

}  // namespace gbx
