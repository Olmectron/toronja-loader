// The translator (translate.h): the guest program and its instructions. The same steps as third_party/3dsrecomp/tools/recomp (image.py,
// arm.py, thumb.py, flags.py), which explains each of them; tools/switch/test_translator.py checks that both give the same code.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "translate.h"

namespace translator {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s32 = int32_t;
using s64 = int64_t;

inline u32 ror(u32 v, u32 n) { return n &= 31, n ? v >> n | v << (32 - n) : v; }
inline s32 sx(u32 v, int bits) { return (s32)(v << (32 - bits)) >> (32 - bits); }

enum Kind : u8 { OP, B, CALL, ICALL, JMP, SVC, UDF };  // ins.py
enum : u8 { NF = 1, ZF = 2, CF = 4, VF = 8, ALL = 15 };
extern const u8 cond_reads[16];

struct Ins {
    u32 addr = 0, word = 0;
    u32 target = 0;  // B, CALL (bit 0: Thumb)
    u32 link = 0;    // CALL, ICALL: where it returns
    u32 imm = 0;     // SVC
    u32 lit = 0;     // the literal it loads (has_lit)
    s32 table = -2;  // JMP: its switch's targets (Program::tables); -1 none, -2 not looked at yet
    u32 size = 4;  // (a call can return past data that follows it)
    u8 cond = 14;
    Kind kind = OP;
    u8 flags_rd = 0, flags_wr = 0;  // what the work itself reads and writes (rw adds what the condition reads)
    bool thumb = false, ret = false, has_lit = false;
    bool save = false;  // it saves registers on the stack (gen.py's convention_facts)
    u64 rd = 0, wr = 0;  // registers read and written: r0-r14 in bits 0-14, s0-s31 in bits 16-47

    bool falls_through() const { return cond != 14 || kind == OP || kind == CALL || kind == ICALL || kind == SVC; }
    u8 reads_flags() const { return flags_rd | cond_reads[cond]; }
    u32 regs() const { return (u32)((rd | wr) & 0x7FFF); }
    u32 vregs() const { return (u32)((rd | wr) >> 16); }
};

struct Segment {
    u32 addr, size;
    const u8 *data;
    u32 len;  // of data (a data segment's zeros aren't there)
    bool writable, text;
    u32 slot;  // text: the number of its first halfword (Program's arrays go by them)
};

struct CroSet;

struct Image {
    std::vector<Segment> segs;  // by address
    u32 entry = 0;
    u32 slots = 0;  // halfwords of text in all
    std::unordered_set<u32> changing;     // words that depend on which modules are loaded
    std::unordered_map<u32, u32> switching;  // words changed while the game runs, and the other word each can hold (Source::switching)
    std::vector<std::vector<u8>> own;     // data of segments that isn't the caller's
    std::vector<Range> vec;  // where FPSCR's LEN may be set (Program::find_vfp_vectors)

    // one program: its code.bin (text, rodata, data one after another, each at its page) and their sizes
    void set(const u8 *code, u32 code_size, u32 text, u32 text_size, u32 text_pages, u32 ro, u32 ro_size, u32 data, u32 data_size,
             const Range *added = nullptr, u32 added_count = 0);  // (added: code in the data)
    void add(const CroSet &cros);  // its modules, and what loading them changes in the program
    const Segment *seg_of(u32 a) const {
        size_t lo = 0, hi = segs.size();  // the last segment that begins at a or before
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) / 2;
            segs[mid].addr <= a ? lo = mid : hi = mid;
        }
        return hi && a - segs[lo].addr < segs[lo].size ? &segs[lo] : nullptr;
    }
    bool read32(u32 a, u32 &v) const;
    bool read16(u32 a, u32 &v) const;
    bool read8(u32 a, u32 &v) const;
    bool ro_read(u32 a, u32 &v) const;  // a word that never changes
    bool in_text(u32 a) const {
        const Segment *s = seg_of(a);
        return s && s->text;
    }
    u32 slot(u32 a) const {  // of an address in the text; ~0: it isn't
        const Segment *s = seg_of(a);
        return s && s->text ? s->slot + (a - s->addr) / 2 : ~0u;
    }
    bool in_vec(u32 a) const {
        for (const Range &r : vec)
            if (r.has(a)) return true;
        return false;
    }

private:
    void number();
};

void decode_arm(Ins &i, u32 addr, u32 w, const Image &img);
void decode_thumb(Ins &i, u32 addr, u32 hw, u32 hw2, const Image &img);

// one arithmetic VFP instruction as its scalar steps, with a version for each vector length where FPSCR may hold one (arm.py vec_cases)
inline int vfp_bank(bool dbl) { return dbl ? 4 : 8; }
inline int vfp_step(int r, int k, int bank) { return (r & ~(bank - 1)) | ((r + k) & (bank - 1)); }

}  // namespace translator
