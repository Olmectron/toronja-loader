// The translator: the whole program's functions and what each one needs to know of the others (gen.py's Analyzer, Emitter.solve_*)
#pragma once
#include <memory>
#include <set>

#include "cro.h"
#include "guest.h"

namespace translator {

// one function's instructions, as explore finds them
struct Walk {
    u32 key = 0, start = 0, th = 0;  // the function (bit 0: Thumb), its address, 1 for Thumb
    std::vector<Ins *> list;         // in the order found; by address after sort()
    bool ok = true;                  // whether all of it decodes as code
    void begin(u32 slots) {
        if (stamp.size() != slots) stamp.assign(slots, 0), pos.assign(slots, 0), epoch = 0;
        list.clear(), ok = true, epoch++;
    }
    int at(const Image &img, u32 a) const {  // an instruction's place in the list, or -1
        const u32 s = img.slot(a);
        return s == ~0u || stamp[s] != epoch ? -1 : (int)pos[s];
    }
    void sort(const Image &img);
    std::vector<u32> stamp, pos;  // by slot
    u32 epoch = 0;
};

struct Program {
    Image img;
    CroSet cros;
    std::vector<std::vector<u32>> tables;  // the switches' targets
    std::set<u32> setjmp;                  // gen.py's find_setjmp
    std::set<u32> extra;                   // functions known from outside (find_entries, earlier runs)
    std::vector<u32> extra_entries;
    std::vector<u32> keys;                 // every function, sorted
    std::vector<Range> safe;               // where the code keeps to no calling convention (find_safe_ranges)

    // by function (index in keys)
    std::vector<u8> flag_returning, flag_reading;
    std::vector<u64> custom_in, custom_out;  // registers passed and handed back outside the calling convention (as Ins::rd)

    bool find(const Source &src, std::string &why);  // the image and its functions: everything before solve

    void find_entries(u32 text_size);  // tools/find_entries.py: adds to extra
    void added_entries(const Range &r);
    void find_vfp_vectors();
    void find_safe_ranges(u32 text_size);  // build3ds.py's mobiclip_sites and coroutine_switches: adds to safe
    void discover();
    void whole_pieces();  // gen.py's: after discover, safe's ranges moved so that none cuts a function in two
    void solve();

    bool is_func(u32 key) const {
        const u32 s = img.slot(key & ~1u);
        return s != ~0u && marks[s] & (FUNC << (key & 1));
    }
    int index(u32 key) const;  // in keys, -1: no such function
    bool is_safe(u32 a) const {
        for (const Range &r : safe)
            if (r.has(a & ~1u)) return true;
        return false;
    }
    Ins *decode(u32 addr, u32 th);
    void explore(u32 key, Walk &w, u32 limit = 0);
    u32 prologue_saved(u32 key);
    // the flags live after each instruction (flags.py); reads: whether a function reads flags on entry
    template <class Reads> void liveness(const Walk &w, bool live_at_exit, Reads reads, std::vector<u8> &out) const;

private:
    enum : u16 { FUNC = 1, CAND = 4, REJ = 16, DONE = 64, COV = 256, LIT = 512, GAP = 1024 };  // the first four: << 1 for Thumb
    std::vector<u16> marks;       // by slot
    std::vector<Ins *> cache[2];  // ARM (one a word), Thumb (one a slot)
    std::vector<std::unique_ptr<Ins[]>> blocks;
    u32 used = 0;
    std::set<u32> pc_rel_ptrs, rel_tables;
    Walk probe;  // plausible_entry's

    struct Facts;
    void find_setjmp();
    bool mark(u32 key, u16 bit) {  // false: already so, or not in the text
        const u32 s = img.slot(key & ~1u);
        if (s == ~0u || marks[s] & bit << (key & 1)) return false;
        return marks[s] |= bit << (key & 1), true;
    }
    void fixup_arm(Ins &i);
    void fixup_thumb(Ins &i);
    int switch8_index(u32 t);
    void switch8(Ins &i, int ri);
    s32 jump_table(Ins &i, u32 th);
    bool arm_table(const Ins &i, std::vector<u32> &t);
    bool thumb_table(const Ins &i, std::vector<u32> &t);
    bool byte_table(u32 a, u32 rm, std::vector<u32> &t);
    bool writes(u32 a, u32 r);
    bool saves_lr(u32 key);
    bool follows_end(u32 key);
    bool plausible_entry(u32 key);
    void gap_candidates();
    bool head_reads_flags(u32 a, u32 th);
    void demand(Walk &w, bool returns_flags, const std::vector<u32> &reading, std::vector<u32> &calls, bool &entry);
    void facts(u32 key, Walk &w, Facts &f);
    void convention(const Walk &w, Facts &f);
    void solve_flags(std::vector<Facts> &f, Walk &w);
    void solve_convention(const std::vector<Facts> &f);
};

template <class Reads> void Program::liveness(const Walk &w, bool live_at_exit, Reads reads, std::vector<u8> &out) const {
    const u8 exit_live = live_at_exit ? ALL : 0;
    struct Step {
        u8 out, gen, keep;
        u32 first, count;  // its successors
    };
    static thread_local std::vector<Step> steps;
    static thread_local std::vector<u32> next;
    static thread_local std::vector<u8> in;
    const size_t n = w.list.size();
    steps.resize(n), next.clear(), in.assign(n, 0), out.assign(n, 0);
    for (size_t k = 0; k < n; k++) {
        const Ins &i = *w.list[k];
        Step &s = steps[k];
        s.first = next.size();
        u8 ex = 0;
        bool leaves = false;
        auto to = [&](u32 a) {
            const int b = w.at(img, a);
            if (b >= 0) next.push_back(b);
            return b >= 0;
        };
        if (i.kind == B) {
            if (i.target != w.start && is_func(i.target | w.th)) leaves = true, ex = reads(i.target | w.th) ? (u8)ALL : exit_live;
            else to(i.target);
        } else if (i.kind == JMP) {
            if (i.table >= 0)
                for (u32 t : tables[i.table])
                    if ((t & 1) == w.th) to(t & ~1u);
            leaves = true, ex = exit_live;
        } else if (i.kind == UDF) {
            leaves = true, ex = exit_live;
        }
        if (i.falls_through()) {
            const u32 a = i.addr + i.size;
            if (!to(a)) {
                if (reads(a | w.th)) ex = ALL;
                else if (!leaves) ex = exit_live;
            }
        }
        s.out = ex, s.count = next.size() - s.first;
        const u8 c = cond_reads[i.cond];
        if (i.kind == CALL && reads(i.target)) s.gen = ALL, s.keep = 0;
        else if (i.kind == CALL || i.kind == ICALL) s.gen = i.cond != 14 ? c : 0, s.keep = i.cond != 14 ? ALL : 0;
        else s.gen = i.flags_rd | c, s.keep = i.cond == 14 ? ALL & ~i.flags_wr : ALL;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            const Step &s = steps[k];
            u8 o = s.out;
            for (u32 j = 0; j < s.count; j++) o |= in[next[s.first + j]];
            const u8 i = s.gen | (o & s.keep);
            if (o != out[k] || i != in[k]) out[k] = o, in[k] = i, changed = true;
        }
    }
}

}  // namespace translator
